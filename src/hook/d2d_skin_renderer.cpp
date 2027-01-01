#include "hook/d2d_skin_renderer.h"
#include "hook/skin_background.h"
#include "hook/wetype_proto_parser.h"
#include "common/skin_ipc.h"
#include "ssf/ssf_parser.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace wetype_skin {
namespace {

HMODULE g_hSelfMod = nullptr;
std::atomic<DWORD> g_rendererThread{0};
std::atomic<bool> g_changingConfig{false};
bool g_inInternalDraw = false;
bool g_skinEnabled = false; // only accessed by the renderer UI thread
uint32_t g_loadedGeneration = 0;
SsfSkin g_activeSkin;
SkinBackground g_background;

HANDLE g_hSharedMap = nullptr;
SharedSkinConfig* g_pSharedCfg = nullptr;
LONG g_loadedSequence = 0;
HANDLE g_managerProcess = nullptr;

HWND g_hwndCandidate = nullptr;
HWND g_hwndDecoration = nullptr;
HWND g_hwndBackdrop = nullptr;
constexpr UINT_PTR kCaretTimer = 1;
constexpr UINT_PTR kOwnerTimer = 2;

bool OnRendererThread() {
    return g_rendererThread.load(std::memory_order_acquire) == GetCurrentThreadId();
}

// Live IPC state extracted from wetype_renderer.exe Named Pipe traffic
std::mutex g_ipcMutex;
std::wstring g_ipcPinyinText;
uint32_t g_ipcFocusedIndex = 0;

struct PendingPipeRead {
    HANDLE hFile = nullptr;
    const uint8_t* buffer = nullptr;
    DWORD capacity = 0;
    uint64_t epoch = 0;
    uint64_t id = 0;
};
// Odd epochs accept reads. A completion can outlive disable and even re-enable.
std::atomic<uint64_t> g_pipeEpoch{0};
std::mutex g_pipeReadMutex;
std::unordered_map<LPOVERLAPPED, PendingPipeRead> g_pendingPipeReads;
uint64_t g_nextReadId = 0;

// Reusable DIB surface for custom layered drawing
struct DibSurface {
    HDC hdc = nullptr;
    HBITMAP hbmp = nullptr;
    HGDIOBJ oldObj = nullptr;
    uint8_t* bits = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    ~DibSurface() { Release(); }

    void Release() {
        if (hdc) {
            if (oldObj) SelectObject(hdc, oldObj);
            DeleteDC(hdc);
            hdc = nullptr;
            oldObj = nullptr;
        }
        if (hbmp) {
            DeleteObject(hbmp);
            hbmp = nullptr;
        }
        bits = nullptr;
        width = height = 0;
    }

    bool Ensure(uint32_t w, uint32_t h) {
        if (w == 0 || h == 0) return false;
        if (hdc && hbmp && width == w && height == h) return true;
        Release();
        HDC screenDc = GetDC(nullptr);
        hdc = CreateCompatibleDC(screenDc);
        ReleaseDC(nullptr, screenDc);
        if (!hdc) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* pvBits = nullptr;
        hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
        if (!hbmp || !pvBits) {
            Release();
            return false;
        }
        oldObj = SelectObject(hdc, hbmp);
        bits = static_cast<uint8_t*>(pvBits);
        width = w;
        height = h;
        return true;
    }
};

DibSurface g_candDib;
DibSurface g_backdropDib;
Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> g_backgroundTarget;
Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> g_ourDCRT;
IDWriteFactory* g_dwriteFactory = nullptr;
bool g_fontValidated = false;
bool g_customFontExists = false;
Microsoft::WRL::ComPtr<IDWriteTextFormat> g_pinyinFormat;

// Captured draw commands per ID2D1RenderTarget
struct CapturedTextItem {
    D2D1_POINT_2F origin{};
    D2D1_MATRIX_3X2_F transform{};
    IDWriteTextLayout* layout = nullptr;
    D2D1_COLOR_F color{0, 0, 0, 1};
    bool hasSolidBrush = false;
    D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_NONE;
    float pxLeft = 0.0f;
    float pxTop = 0.0f;
    float pxWidth = 0.0f;
    float pxHeight = 0.0f;
};

struct CapturedGeometryItem {
    ID2D1Geometry* geometry = nullptr;
    D2D1_MATRIX_3X2_F transform{};
    D2D1_COLOR_F color{0, 0, 0, 1};
    bool hasSolidBrush = false;
    D2D1_RECT_F worldBounds{0, 0, 0, 0};
};

struct CapturedRoundedRectItem {
    D2D1_ROUNDED_RECT rrect{};
    D2D1_MATRIX_3X2_F transform{};
    D2D1_COLOR_F color{0, 0, 0, 0};
    bool hasSolidBrush = false;
    float pxLeft = 0.0f;
    float pxRight = 0.0f;
    float pxWidth = 0.0f;
    float pxHeight = 0.0f;
};

struct CapturedFrame {
    float dpiX = 96.0f;
    float dpiY = 96.0f;
    D2D1_SIZE_F rtSize{0, 0};
    std::vector<CapturedTextItem> texts;
    std::vector<CapturedGeometryItem> geoms;
    std::vector<CapturedRoundedRectItem> rrects;
    std::vector<size_t> candidateIndices;
    std::vector<int> clusters;

    void Clear() {
        for (auto& t : texts) {
            if (t.layout) t.layout->Release();
        }
        for (auto& g : geoms) {
            if (g.geometry) g.geometry->Release();
        }
        texts.clear();
        geoms.clear();
        rrects.clear();
        candidateIndices.clear();
        clusters.clear();
    }
    ~CapturedFrame() { Clear(); }
};

std::unordered_map<ID2D1RenderTarget*, std::unique_ptr<CapturedFrame>> g_rtFrames;
std::unordered_map<HDC, ID2D1RenderTarget*> g_hdcToRt;
ID2D1RenderTarget* g_lastTextRt = nullptr;

bool IsWeTypeHighlightGreen(const D2D1_COLOR_F& c) {
    return (c.g > 0.42f) && (c.g - c.r > 0.18f) && (c.g >= c.b);
}

bool ExtractBrushColor(ID2D1Brush* brush, D2D1_COLOR_F& outColor) {
    if (!brush) return false;
    ID2D1SolidColorBrush* solid = nullptr;
    if (SUCCEEDED(brush->QueryInterface(__uuidof(ID2D1SolidColorBrush), reinterpret_cast<void**>(&solid))) && solid) {
        outColor = solid->GetColor();
        outColor.a *= solid->GetOpacity();
        solid->Release();
        return true;
    }
    return false;
}

bool IsWindowOfClass(HWND hwnd, const wchar_t* targetClass) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    wchar_t cls[128] = {};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) return false;
    return wcscmp(cls, targetClass) == 0;
}

void EnsureDWriteAndValidateFont() {
    if (!g_dwriteFactory) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(&g_dwriteFactory));
    }
    if (g_fontValidated) return;
    g_fontValidated = true;
    g_customFontExists = false;
    if (!g_dwriteFactory || g_activeSkin.fontCh.empty()) return;

    IDWriteFontCollection* sysFonts = nullptr;
    if (SUCCEEDED(g_dwriteFactory->GetSystemFontCollection(&sysFonts, FALSE)) && sysFonts) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(sysFonts->FindFamilyName(g_activeSkin.fontCh.c_str(), &idx, &exists)) && exists) {
            g_customFontExists = true;
        }
        sysFonts->Release();
    }
}

void CreateRenderTargets(ID2D1Factory* hostFactory) {
    // Accelerate scaling on a cache miss. Text goes straight to the CPU-backed
    // layered-window DIBs to avoid two GPU readbacks on every keystroke.
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_HARDWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    hostFactory->CreateDCRenderTarget(&props, g_backgroundTarget.ReleaseAndGetAddressOf());
    props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    hostFactory->CreateDCRenderTarget(&props, g_ourDCRT.ReleaseAndGetAddressOf());
}

// ============================================================================
// Original function pointers (IAT + COM VTable)
// ============================================================================
using PFN_UpdateLayeredWindow       = BOOL(WINAPI*)(HWND, HDC, POINT*, SIZE*, HDC, POINT*, COLORREF, BLENDFUNCTION*, DWORD);
using PFN_ShowWindow                = BOOL(WINAPI*)(HWND, int);
using PFN_SetWindowPos              = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
using PFN_ReadFile                  = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
using PFN_GetOverlappedResult       = BOOL(WINAPI*)(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);
using PFN_GetQueuedCompletionStatus = BOOL(WINAPI*)(HANDLE, LPDWORD, PULONG_PTR, LPOVERLAPPED*, DWORD);

PFN_UpdateLayeredWindow       Orig_UpdateLayeredWindow       = nullptr;
PFN_ShowWindow                Orig_ShowWindow                = nullptr;
PFN_SetWindowPos              Orig_SetWindowPos              = nullptr;
PFN_ReadFile                  Orig_ReadFile                  = nullptr;
PFN_GetOverlappedResult       Orig_GetOverlappedResult       = nullptr;
PFN_GetQueuedCompletionStatus Orig_GetQueuedCompletionStatus = nullptr;

using PFN_RT_BeginDraw       = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*);
using PFN_RT_DrawTextLayout  = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, D2D1_POINT_2F, IDWriteTextLayout*, ID2D1Brush*, D2D1_DRAW_TEXT_OPTIONS);
using PFN_RT_FillGeometry    = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, ID2D1Geometry*, ID2D1Brush*, ID2D1Brush*);
using PFN_RT_FillRoundedRect = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, const D2D1_ROUNDED_RECT*, ID2D1Brush*);
using PFN_DCRT_BindDC        = HRESULT(STDMETHODCALLTYPE*)(ID2D1DCRenderTarget*, const HDC, const RECT*);

PFN_RT_BeginDraw       Orig_RT_BeginDraw       = nullptr;
PFN_RT_DrawTextLayout  Orig_RT_DrawTextLayout  = nullptr;
PFN_RT_FillGeometry    Orig_RT_FillGeometry    = nullptr;
PFN_RT_FillRoundedRect Orig_RT_FillRoundedRect = nullptr;
PFN_DCRT_BindDC        Orig_DCRT_BindDC        = nullptr;

// ============================================================================
// Named Pipe IPC Packet Inspection (Extracts Inline Pinyin & Focused Index)
// ============================================================================
void ProcessIncomingPipeData(const PendingPipeRead& read, DWORD bytesTransferred) {
    if (!read.buffer || bytesTransferred > read.capacity || bytesTransferred < 4 ||
        bytesTransferred > 2 * 1024 * 1024 || read.epoch != g_pipeEpoch.load()) return;
    ParsedWeTypeIpcState parsed{};
    if (ParseWeTypeIpcBuffer(read.buffer, bytesTransferred, parsed) && parsed.hasUpdate) {
        std::lock_guard<std::mutex> lk(g_ipcMutex);
        if (read.epoch != g_pipeEpoch.load()) return;
        if (parsed.hasPinyin) {
            g_ipcPinyinText = std::move(parsed.pinyinText);
        }
        if (parsed.hasFocusedIndex) {
            g_ipcFocusedIndex = parsed.focusedIndex;
        }
    }
}

// A synchronous ReadFile completion may also be reported through the port.
// Only the first observer can consume the request and inspect its buffer.
PendingPipeRead TakePendingRead(LPOVERLAPPED key, HANDLE file, uint64_t id = 0) {
    std::lock_guard<std::mutex> lock(g_pipeReadMutex);
    auto found = g_pendingPipeReads.find(key);
    if (found == g_pendingPipeReads.end() || (file && found->second.hFile != file) ||
        (id && found->second.id != id)) return {};
    const auto read = found->second;
    g_pendingPipeReads.erase(found);
    return read;
}

BOOL WINAPI Hook_ReadFile(
    HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
    LPDWORD lpNumberOfBytesRead, LPOVERLAPPED lpOverlapped)
{
    const uint64_t epoch = g_pipeEpoch.load();
    if (!(epoch & 1) || !lpBuffer || nNumberOfBytesToRead < 4 || !hFile || hFile == INVALID_HANDLE_VALUE) {
        return Orig_ReadFile(hFile, lpBuffer, nNumberOfBytesToRead, lpNumberOfBytesRead, lpOverlapped);
    }
    const DWORD saved = GetLastError();
    const bool isPipe = GetFileType(hFile) == FILE_TYPE_PIPE;
    PendingPipeRead read{hFile, static_cast<const uint8_t*>(lpBuffer), nNumberOfBytesToRead, epoch};
    if (isPipe && lpOverlapped) {
        std::lock_guard<std::mutex> lock(g_pipeReadMutex);
        if (epoch == g_pipeEpoch.load()) {
            // Some handles use a completion API we do not observe. Discard
            // orphaned buffer references instead of accumulating them forever.
            if (g_pendingPipeReads.size() >= 1024) g_pendingPipeReads.clear();
            read.id = ++g_nextReadId;
            g_pendingPipeReads[lpOverlapped] = read;
        }
    }
    SetLastError(saved);
    BOOL ok = Orig_ReadFile(hFile, lpBuffer, nNumberOfBytesToRead, lpNumberOfBytesRead, lpOverlapped);
    const DWORD lastErr = GetLastError();
    if (isPipe && (ok || lastErr != ERROR_IO_PENDING)) {
        if (lpOverlapped && read.id) read = TakePendingRead(lpOverlapped, hFile, read.id);
        if (ok && read.buffer && read.epoch == g_pipeEpoch.load()) {
            DWORD transferred = 0;
            if (lpNumberOfBytesRead) transferred = *lpNumberOfBytesRead;
            else if (lpOverlapped) transferred = static_cast<DWORD>(lpOverlapped->InternalHigh);
            ProcessIncomingPipeData(read, transferred);
        }
    }
    SetLastError(lastErr);
    return ok;
}

BOOL WINAPI Hook_GetOverlappedResult(
    HANDLE hFile, LPOVERLAPPED lpOverlapped,
    LPDWORD lpNumberOfBytesTransferred, BOOL bWait)
{
    BOOL ok = Orig_GetOverlappedResult(hFile, lpOverlapped, lpNumberOfBytesTransferred, bWait);
    DWORD lastErr = GetLastError();

    if ((g_pipeEpoch.load() & 1) && lpOverlapped && (ok || lastErr != ERROR_IO_INCOMPLETE)) {
        const auto read = TakePendingRead(lpOverlapped, hFile);
        if (ok && read.buffer && lpNumberOfBytesTransferred) {
            ProcessIncomingPipeData(read, *lpNumberOfBytesTransferred);
        }
    }
    SetLastError(lastErr);
    return ok;
}

BOOL WINAPI Hook_GetQueuedCompletionStatus(
    HANDLE CompletionPort, LPDWORD lpNumberOfBytesTransferred,
    PULONG_PTR lpCompletionKey, LPOVERLAPPED* lpOverlapped, DWORD dwMilliseconds)
{
    BOOL ok = Orig_GetQueuedCompletionStatus(CompletionPort, lpNumberOfBytesTransferred,
                                             lpCompletionKey, lpOverlapped, dwMilliseconds);
    DWORD lastErr = GetLastError();

    if ((g_pipeEpoch.load() & 1) && lpOverlapped && *lpOverlapped) {
        const auto read = TakePendingRead(*lpOverlapped, nullptr);
        if (ok && read.buffer && lpNumberOfBytesTransferred) {
            ProcessIncomingPipeData(read, *lpNumberOfBytesTransferred);
        }
    }
    SetLastError(lastErr);
    return ok;
}

// ============================================================================
// Backdrop Window Management
// ============================================================================
struct Caret {
    RECT bounds{};
    bool visible = false;
    std::vector<uint32_t> saved;

    void Stop() {
        if (g_hwndBackdrop && !saved.empty()) KillTimer(g_hwndBackdrop, kCaretTimer);
        saved.clear();
        visible = false;
    }

    void Toggle() {
        const auto& c = g_activeSkin.pinyinColor;
        const uint32_t color = 0xff000000u | (uint32_t(c.r * 255 + 0.5f) << 16) |
                               (uint32_t(c.g * 255 + 0.5f) << 8) | uint32_t(c.b * 255 + 0.5f);
        auto* bits = reinterpret_cast<uint32_t*>(g_backdropDib.bits);
        size_t index = 0;
        for (LONG y = bounds.top; y < bounds.bottom; ++y) {
            auto* row = bits + size_t(y) * g_backdropDib.width;
            for (LONG x = bounds.left; x < bounds.right; ++x) {
                if (visible) row[x] = saved[index];
                else {
                    saved[index] = row[x];
                    row[x] = color;
                }
                ++index;
            }
        }
        visible = !visible;
    }

    void Start(float x, float top, float bottom, float scale) {
        const LONG width = std::max(1L, std::lround(scale));
        const LONG left = std::lround(x) - width / 2;
        const RECT line{left, std::lround(top), left + width, std::lround(bottom)};
        const RECT surface{0, 0, LONG(g_backdropDib.width), LONG(g_backdropDib.height)};
        RECT next{};
        if (!IntersectRect(&next, &line, &surface)) {
            Stop();
            return;
        }
        // Repainting the same position must not keep postponing the blink.
        const bool moved = saved.empty() || !EqualRect(&bounds, &next);
        const bool draw = moved || visible;
        bounds = next;
        saved.resize(size_t(bounds.right - bounds.left) * (bounds.bottom - bounds.top));
        visible = false;
        if (draw) Toggle();
        if (moved) SetTimer(g_hwndBackdrop, kCaretTimer, 500, nullptr);
    }
};
Caret g_caret;

void HideBackdropWindow() {
    g_caret.Stop();
    if (g_hwndBackdrop && IsWindowVisible(g_hwndBackdrop)) ShowWindow(g_hwndBackdrop, SW_HIDE);
    std::lock_guard<std::mutex> lk(g_ipcMutex);
    g_ipcPinyinText.clear();
    g_ipcFocusedIndex = 0;
}

LRESULT CALLBACK BackdropWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg != WM_TIMER) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (g_changingConfig || g_inInternalDraw) return 0;
    if (wParam == kOwnerTimer) {
        // Also retire the hooks if the manager exited without a final notification.
        SyncRendererConfig(g_hSelfMod);
        if (g_skinEnabled && IsWindowVisible(hwnd) && !IsWindowVisible(g_hwndCandidate)) HideBackdropWindow();
    } else if (wParam == kCaretTimer && g_skinEnabled && !g_caret.saved.empty()) {
        if (!g_hwndCandidate || !IsWindowVisible(g_hwndCandidate)) {
            HideBackdropWindow();
            return 0;
        }
        g_caret.Toggle();
        POINT origin{};
        SIZE size{LONG(g_backdropDib.width), LONG(g_backdropDib.height)};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UPDATELAYEREDWINDOWINFO info{};
        info.cbSize = sizeof(info);
        info.psize = &size;
        info.hdcSrc = g_backdropDib.hdc;
        info.pptSrc = &origin;
        info.pblend = &blend;
        info.dwFlags = ULW_ALPHA;
        info.prcDirty = &g_caret.bounds;
        if (!UpdateLayeredWindowIndirect(hwnd, &info)) {
            UpdateLayeredWindow(hwnd, nullptr, nullptr, &size, g_backdropDib.hdc, &origin, 0, &blend, ULW_ALPHA);
        }
    }
    return 0;
}

HWND EnsureBackdropWindow() {
    if (g_hwndBackdrop && IsWindow(g_hwndBackdrop)) return g_hwndBackdrop;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = BackdropWndProc;
    wc.hInstance = g_hSelfMod;
    wc.lpszClassName = kSkinBackdropClass;
    RegisterClassExW(&wc);

    g_hwndBackdrop = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kSkinBackdropClass,
        L"WeType SSF Skin Backdrop",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, g_hSelfMod, nullptr);

    if (g_hwndBackdrop && !SetTimer(g_hwndBackdrop, kOwnerTimer, 1000, nullptr)) {
        DestroyWindow(g_hwndBackdrop);
        g_hwndBackdrop = nullptr;
    }
    return g_hwndBackdrop;
}

// ============================================================================
// Direct2D VTable Hooks
// ============================================================================
HRESULT STDMETHODCALLTYPE Hook_DCRT_BindDC(ID2D1DCRenderTarget* pThis, const HDC hDC, const RECT* pSubRect) {
    HRESULT hr = Orig_DCRT_BindDC(pThis, hDC, pSubRect);
    if (OnRendererThread() && g_skinEnabled && !g_inInternalDraw && SUCCEEDED(hr) && hDC) {
        if (g_hdcToRt.size() >= 128) g_hdcToRt.clear();
        g_hdcToRt[hDC] = pThis;
    }
    return hr;
}

void STDMETHODCALLTYPE Hook_RT_BeginDraw(ID2D1RenderTarget* pThis) {
    Orig_RT_BeginDraw(pThis);
    if (!OnRendererThread() || g_inInternalDraw || !g_skinEnabled) return;

    // Render targets can be replaced on device or display changes. Bound
    // retained layouts and geometry even if the host keeps creating targets.
    if (g_rtFrames.size() >= 32 && !g_rtFrames.contains(pThis)) {
        g_rtFrames.clear();
        g_lastTextRt = nullptr;
    }
    auto& frame = g_rtFrames[pThis];
    if (!frame) frame = std::make_unique<CapturedFrame>();
    frame->Clear();
    pThis->GetDpi(&frame->dpiX, &frame->dpiY);
    frame->rtSize = pThis->GetSize();

    if (!g_ourDCRT) {
        ID2D1Factory* hostFac = nullptr;
        pThis->GetFactory(&hostFac);
        if (hostFac) {
            CreateRenderTargets(hostFac);
            hostFac->Release();
        }
    }
}

void STDMETHODCALLTYPE Hook_RT_DrawTextLayout(
    ID2D1RenderTarget* pThis,
    D2D1_POINT_2F origin,
    IDWriteTextLayout* textLayout,
    ID2D1Brush* defaultFillBrush,
    D2D1_DRAW_TEXT_OPTIONS options)
{
    Orig_RT_DrawTextLayout(pThis, origin, textLayout, defaultFillBrush, options);
    if (!OnRendererThread() || g_inInternalDraw || !g_skinEnabled || !textLayout) return;

    auto it = g_rtFrames.find(pThis);
    if (it == g_rtFrames.end() || !it->second) return;

    CapturedTextItem item{};
    item.origin = origin;
    pThis->GetTransform(&item.transform);
    item.layout = textLayout;
    item.layout->AddRef();
    item.hasSolidBrush = ExtractBrushColor(defaultFillBrush, item.color);
    item.options = options;

    DWRITE_TEXT_METRICS tm{};
    if (SUCCEEDED(textLayout->GetMetrics(&tm))) {
        float dpiRatioX = (it->second->dpiX > 0.0f) ? (it->second->dpiX / 96.0f) : 1.0f;
        float dpiRatioY = (it->second->dpiY > 0.0f) ? (it->second->dpiY / 96.0f) : 1.0f;
        float dipX = origin.x * item.transform._11 + origin.y * item.transform._21 + item.transform._31 + tm.left;
        float dipY = origin.x * item.transform._12 + origin.y * item.transform._22 + item.transform._32 + tm.top;
        item.pxLeft   = dipX * dpiRatioX;
        item.pxTop    = dipY * dpiRatioY;
        item.pxWidth  = tm.widthIncludingTrailingWhitespace * std::abs(item.transform._11) * dpiRatioX;
        item.pxHeight = tm.height * std::abs(item.transform._22) * dpiRatioY;
    }

    it->second->texts.push_back(item);
    g_lastTextRt = pThis;
}

void STDMETHODCALLTYPE Hook_RT_FillGeometry(
    ID2D1RenderTarget* pThis,
    ID2D1Geometry* geometry,
    ID2D1Brush* brush,
    ID2D1Brush* opacityBrush)
{
    Orig_RT_FillGeometry(pThis, geometry, brush, opacityBrush);
    if (!OnRendererThread() || g_inInternalDraw || !g_skinEnabled || !geometry || opacityBrush) return;

    auto it = g_rtFrames.find(pThis);
    if (it == g_rtFrames.end() || !it->second) return;

    CapturedGeometryItem gi{};
    gi.geometry = geometry;
    gi.geometry->AddRef();
    pThis->GetTransform(&gi.transform);
    gi.hasSolidBrush = ExtractBrushColor(brush, gi.color);
    geometry->GetBounds(&gi.transform, &gi.worldBounds);
    it->second->geoms.push_back(gi);
}

void STDMETHODCALLTYPE Hook_RT_FillRoundedRect(
    ID2D1RenderTarget* pThis,
    const D2D1_ROUNDED_RECT* roundedRect,
    ID2D1Brush* brush)
{
    Orig_RT_FillRoundedRect(pThis, roundedRect, brush);
    if (!OnRendererThread() || g_inInternalDraw || !g_skinEnabled || !roundedRect) return;

    auto it = g_rtFrames.find(pThis);
    if (it == g_rtFrames.end() || !it->second) return;

    float rw = roundedRect->rect.right - roundedRect->rect.left;
    float rh = roundedRect->rect.bottom - roundedRect->rect.top;
    // Exclude full-window card background, keep active selection pills & hover pills
    if (rw > 6.0f && rh > 6.0f &&
        (rw < it->second->rtSize.width * 0.85f || rh < it->second->rtSize.height * 0.75f)) {
        CapturedRoundedRectItem rr{};
        rr.rrect = *roundedRect;
        pThis->GetTransform(&rr.transform);
        rr.hasSolidBrush = ExtractBrushColor(brush, rr.color);

        float dpiRatioX = (it->second->dpiX > 0.0f) ? (it->second->dpiX / 96.0f) : 1.0f;
        float dpiRatioY = (it->second->dpiY > 0.0f) ? (it->second->dpiY / 96.0f) : 1.0f;
        float dipLeft  = roundedRect->rect.left * rr.transform._11 + rr.transform._31;
        float dipRight = roundedRect->rect.right * rr.transform._11 + rr.transform._31;
        rr.pxLeft   = dipLeft * dpiRatioX;
        rr.pxRight  = dipRight * dpiRatioX;
        rr.pxWidth  = (dipRight - dipLeft) * dpiRatioX;
        rr.pxHeight = rh * std::abs(rr.transform._22) * dpiRatioY;
        it->second->rrects.push_back(rr);
    }
}

// ============================================================================
// Core Irregular .ssf Frame Compositor inside UpdateLayeredWindow
// ============================================================================
bool CheckDrawResult(HRESULT hr) {
    if (SUCCEEDED(hr)) return true;
    // Recreate on the next host BeginDraw. Never present a previous frame's DIB.
    g_ourDCRT.Reset();
    return false;
}

BOOL RenderSkinnedCandidateFrame(
    HWND hwndCand,
    HDC hdcDst,
    POINT* pptDst,
    SIZE* psize,
    HDC hdcSrc,
    COLORREF crKey,
    BLENDFUNCTION* pblend)
{
    RECT wndRect{};
    GetWindowRect(hwndCand, &wndRect);
    POINT candPos = pptDst ? *pptDst : POINT{wndRect.left, wndRect.top};
    SIZE candSz   = psize  ? *psize  : SIZE{wndRect.right - wndRect.left, wndRect.bottom - wndRect.top};
    if (candSz.cx <= 0 || candSz.cy <= 0) return FALSE;

    CapturedFrame* frame = nullptr;
    {
        auto hit = g_hdcToRt.find(hdcSrc);
        if (hit != g_hdcToRt.end()) {
            auto fit = g_rtFrames.find(hit->second);
            if (fit != g_rtFrames.end()) frame = fit->second.get();
        }
        if ((!frame || frame->texts.empty()) && g_lastTextRt) {
            auto fit = g_rtFrames.find(g_lastTextRt);
            if (fit != g_rtFrames.end() && fit->second && !fit->second->texts.empty()) {
                frame = fit->second.get();
            }
        }
    }

    if (!frame || frame->texts.empty() || !g_ourDCRT) return FALSE;

    EnsureDWriteAndValidateFont();

    UINT winDpi = GetDpiForWindow(hwndCand);
    if (winDpi == 0) winDpi = 96;
    float uiScale = static_cast<float>(winDpi) / 96.0f;
    float dpiRatioX = (frame->dpiX > 0.0f) ? (frame->dpiX / 96.0f) : 1.0f;
    float dpiRatioY = (frame->dpiY > 0.0f) ? (frame->dpiY / 96.0f) : 1.0f;

    // Partition captured texts into Pinyin row vs Candidate row(s)
    float minTop = 1e9f, maxTop = -1e9f;
    for (const auto& t : frame->texts) {
        minTop = std::min(minTop, t.pxTop);
        maxTop = std::max(maxTop, t.pxTop);
    }

    bool hasSeparatePinyinRow = (maxTop - minTop) > (12.0f * uiScale);
    float pinyinThresholdY = minTop + 10.0f * uiScale;

    // The second distinct candidate row is enough to select a vertical skin.
    bool isVertical = false;
    bool foundRow = false;
    float firstRow = 0;
    for (const auto& t : frame->texts) {
        if (hasSeparatePinyinRow && t.pxTop <= pinyinThresholdY) continue;
        if (!foundRow) {
            firstRow = t.pxTop;
            foundRow = true;
        } else if (std::abs(t.pxTop - firstRow) > 10.0f * uiScale) {
            isVertical = true;
            break;
        }
    }

    const SkinScheme* scheme = isVertical ? g_activeSkin.BestVerticalScheme() : g_activeSkin.BestHorizontalScheme();
    if (!scheme) return FALSE;

    // Snapshot latest inline Pinyin & focusedIndex from Named Pipe IPC
    std::wstring ipcPinyin;
    uint32_t ipcFocusedIdx = 0;
    {
        std::lock_guard<std::mutex> lk(g_ipcMutex);
        if (!hasSeparatePinyinRow) ipcPinyin = g_ipcPinyinText;
        ipcFocusedIdx = g_ipcFocusedIndex;
    }

    // Measure Pinyin bounds and Candidate bounds in physical pixels of hwndCand
    float pyLeft = 1e9f, pyRight = 0.0f, pyTop = 1e9f, pyHeight = 20.0f * uiScale;
    float zwLeft = 1e9f, zwRight = 0.0f, zwTop = 1e9f, zwBottom = 0.0f;
    int pyCount = 0, zwCount = 0;

    for (const auto& t : frame->texts) {
        if (hasSeparatePinyinRow && t.pxTop <= pinyinThresholdY) {
            pyLeft   = std::min(pyLeft, t.pxLeft);
            pyRight  = std::max(pyRight, t.pxLeft + t.pxWidth);
            pyTop    = std::min(pyTop, t.pxTop);
            pyHeight = std::max(pyHeight, t.pxHeight);
            ++pyCount;
        } else {
            zwLeft   = std::min(zwLeft, t.pxLeft);
            zwRight  = std::max(zwRight, t.pxLeft + t.pxWidth);
            zwTop    = std::min(zwTop, t.pxTop);
            zwBottom = std::max(zwBottom, t.pxTop + t.pxHeight);
            ++zwCount;
        }
    }

    // Include expand/page icon geometries & full interactive candidate bar width
    for (const auto& g : frame->geoms) {
        float gwPx = (g.worldBounds.right - g.worldBounds.left) * dpiRatioX;
        if (gwPx > 0.0f && gwPx <= 36.0f * uiScale) {
            float gxRight = g.worldBounds.right * dpiRatioX;
            if (gxRight <= candSz.cx + 4.0f) zwRight = std::max(zwRight, gxRight);
        }
    }
    zwRight = std::max(zwRight, static_cast<float>(candSz.cx) - 8.0f * uiScale);

    if (zwCount == 0) {
        zwLeft = 12.0f * uiScale;
        zwRight = candSz.cx - 12.0f * uiScale;
        zwTop = pyTop;
        zwBottom = pyTop + pyHeight;
    }

    // Build synthetic IDWriteTextLayout for inline Pinyin when WeType uses TSF inline preedit (pyCount == 0)
    Microsoft::WRL::ComPtr<IDWriteTextLayout> synthPyLayout;
    float synthPyWidthPx = 0.0f;
    if (pyCount == 0 && !ipcPinyin.empty() && g_dwriteFactory) {
        const wchar_t* fontName = g_customFontExists ? g_activeSkin.fontCh.c_str() : L"Microsoft YaHei";
        float dipFontSz = (g_activeSkin.fontSize * uiScale) / dpiRatioY;
        if (!g_pinyinFormat || g_pinyinFormat->GetFontSize() != dipFontSz) {
            g_dwriteFactory->CreateTextFormat(
                fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, dipFontSz, L"zh-CN", g_pinyinFormat.ReleaseAndGetAddressOf());
        }
        if (g_pinyinFormat && SUCCEEDED(g_dwriteFactory->CreateTextLayout(
                ipcPinyin.c_str(), static_cast<UINT32>(ipcPinyin.size()),
                g_pinyinFormat.Get(), 3000.0f, 100.0f, synthPyLayout.GetAddressOf()))) {
            DWRITE_TEXT_METRICS ptm{};
            if (SUCCEEDED(synthPyLayout->GetMetrics(&ptm))) {
                synthPyWidthPx = ptm.widthIncludingTrailingWhitespace * dpiRatioX;
                pyHeight = std::max(pyHeight, ptm.height * dpiRatioY);
            }
        }
    }

    float pyContentW = (pyCount > 0) ? std::max(24.0f * uiScale, pyRight - pyLeft)
                                     : std::max(24.0f * uiScale, synthPyWidthPx);
    float zwContentW = std::max(60.0f * uiScale, zwRight - zwLeft);
    float zwContentH = std::max(22.0f * uiScale, zwBottom - zwTop);

    float pl = scheme->pinyinMarge.left * uiScale;
    float pr = scheme->pinyinMarge.right * uiScale;
    float pt = scheme->pinyinMarge.top * uiScale;
    float pb = scheme->pinyinMarge.bottom * uiScale;

    float zl = scheme->zhongwenMarge.left * uiScale;
    float zr = scheme->zhongwenMarge.right * uiScale;
    float zt = scheme->zhongwenMarge.top * uiScale;
    float zb = scheme->zhongwenMarge.bottom * uiScale;

    float ssfPinyinH = std::max(pyHeight, g_activeSkin.fontSize * 1.22f * uiScale);
    float ssfZhongwenTop = pt + ssfPinyinH + pb + zt;

    const SkinImage& mainPic = scheme->isSplit ? scheme->zhongwenPic : scheme->pic;
    uint32_t skinW = static_cast<uint32_t>(std::ceil(std::max({
        mainPic.width * uiScale,
        pl + pyContentW + pr,
        zl + zwContentW + zr
    })));
    uint32_t skinH = static_cast<uint32_t>(std::ceil(std::max(
        mainPic.height * uiScale,
        ssfZhongwenTop + zwContentH + zb
    )));
    skinW = std::clamp<uint32_t>(skinW, 64, 3840);
    skinH = std::clamp<uint32_t>(skinH, 32, 2160);

    // Anchor backdrop so hwndCand's Candidate row sits at exact (zl, ssfZhongwenTop)
    int backdropX = candPos.x + static_cast<int>(std::lround(zwLeft - zl));
    int backdropY = candPos.y + static_cast<int>(std::lround(zwTop - ssfZhongwenTop));

    // Determine active/selected candidate horizontal range [selLeftPx, selRightPx]
    bool hasSelSpan = false;
    float selLeftPx = 0.0f, selRightPx = 0.0f;

    // Signal 1: Active selection pill in FillRoundedRectangle (green solid brush or gradient brush)
    for (const auto& rr : frame->rrects) {
        if (rr.pxWidth > 16.0f * uiScale && rr.pxWidth < candSz.cx * 0.75f && rr.pxHeight >= 14.0f * uiScale) {
            if (!rr.hasSolidBrush || IsWeTypeHighlightGreen(rr.color) || rr.color.a >= 0.65f) {
                hasSelSpan = true;
                selLeftPx = rr.pxLeft - 4.0f * uiScale;
                selRightPx = rr.pxRight + 4.0f * uiScale;
                break;
            }
        }
    }
    // Signal 2: Active selection pill in FillGeometry (wide pill geometry rather than small icon)
    if (!hasSelSpan) {
        for (const auto& g : frame->geoms) {
            float gwPx = (g.worldBounds.right - g.worldBounds.left) * dpiRatioX;
            float ghPx = (g.worldBounds.bottom - g.worldBounds.top) * dpiRatioY;
            if (gwPx > 24.0f * uiScale && gwPx < candSz.cx * 0.75f && ghPx >= 14.0f * uiScale) {
                if (!g.hasSolidBrush || IsWeTypeHighlightGreen(g.color) || g.color.a >= 0.65f) {
                    hasSelSpan = true;
                    selLeftPx  = g.worldBounds.left * dpiRatioX - 4.0f * uiScale;
                    selRightPx = g.worldBounds.right * dpiRatioX + 4.0f * uiScale;
                    break;
                }
            }
        }
    }

    // Collect candidate text indices sorted left-to-right (or top-to-bottom in vertical mode)
    auto& candIndices = frame->candidateIndices;
    candIndices.clear();
    for (size_t i = 0; i < frame->texts.size(); ++i) {
        if (hasSeparatePinyinRow && frame->texts[i].pxTop <= pinyinThresholdY) continue;
        candIndices.push_back(i);
    }
    std::sort(candIndices.begin(), candIndices.end(), [&](size_t a, size_t b) {
        if (isVertical && std::abs(frame->texts[a].pxTop - frame->texts[b].pxTop) > 8.0f * uiScale) {
            return frame->texts[a].pxTop < frame->texts[b].pxTop;
        }
        return frame->texts[a].pxLeft < frame->texts[b].pxLeft;
    });

    // Signal 3: White-on-pill luminance contrast vs dark unselected candidates
    int brightCount = 0, darkCount = 0;
    for (size_t idx : candIndices) {
        const auto& c = frame->texts[idx].color;
        float lum = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
        if (lum > 0.85f) ++brightCount;
        else if (lum < 0.45f) ++darkCount;
    }
    bool useBrightContrast = (!hasSelSpan && brightCount >= 1 && darkCount >= 1);

    // Signal 4: Cluster candidate items (e.g. "1" + "显示") for focusedIndex fallback
    auto& itemCluster = frame->clusters;
    itemCluster.assign(frame->texts.size(), -1);
    int clusterId = -1;
    float prevRight = -1e9f, prevTop = -1e9f;
    for (size_t idx : candIndices) {
        const auto& t = frame->texts[idx];
        bool sameCluster = false;
        if (clusterId >= 0) {
            if (isVertical) {
                sameCluster = std::abs(t.pxTop - prevTop) <= 8.0f * uiScale;
            } else {
                sameCluster = (t.pxLeft - prevRight) <= (10.0f * uiScale);
            }
        }
        if (!sameCluster) ++clusterId;
        itemCluster[idx] = clusterId;
        prevRight = t.pxLeft + t.pxWidth;
        prevTop = t.pxTop;
    }
    int targetCluster = (clusterId >= 0 && static_cast<int>(ipcFocusedIdx) <= clusterId)
                            ? static_cast<int>(ipcFocusedIdx) : 0;

    // 1. Render 9-slice irregular .ssf skin + Pinyin row onto Backdrop Layered Window
    HWND hwndBg = g_hwndBackdrop;
    if (!hwndBg || !g_backdropDib.Ensure(skinW, skinH)) return FALSE;
    {
        BackgroundLayout layout{scheme, g_loadedGeneration, uiScale, skinW, skinH};
        if (scheme->isSplit) {
            const float pyWidth = std::max(scheme->pinyinPic.width * uiScale, pl + pyContentW + pr);
            layout.pinyinWidth = static_cast<uint32_t>(std::clamp(std::ceil(pyWidth), 0.0f, float(skinW)));
            layout.pinyinHeight = static_cast<uint32_t>(std::clamp(std::ceil(pt + ssfPinyinH + pb), 0.0f, float(skinH)));
        }
        auto* scaler = g_backgroundTarget ? g_backgroundTarget.Get() : g_ourDCRT.Get();
        g_background.Paint(layout, scaler, g_backdropDib.hdc, g_backdropDib.bits);

        // Draw Pinyin text onto Backdrop at exact (pl, pt) — either from native row or IPC inline Pinyin
        if (pyCount > 0 || synthPyLayout != nullptr) {
            RECT bgSubRect{0, 0, static_cast<LONG>(skinW), static_cast<LONG>(skinH)};
            g_ourDCRT->SetDpi(frame->dpiX, frame->dpiY);
            if (!CheckDrawResult(g_ourDCRT->BindDC(g_backdropDib.hdc, &bgSubRect))) return FALSE;
            {
                g_ourDCRT->BeginDraw();
                ID2D1SolidColorBrush* pyBrush = nullptr;
                g_ourDCRT->CreateSolidColorBrush(g_activeSkin.pinyinColor, &pyBrush);
                g_ourDCRT->SetTransform(D2D1::Matrix3x2F::Identity());

                if (pyBrush) {
                    if (pyCount > 0) {
                        for (const auto& t : frame->texts) {
                            if (!(hasSeparatePinyinRow && t.pxTop <= pinyinThresholdY)) continue;
                            if (g_customFontExists) {
                                DWRITE_TEXT_RANGE rng{0, 65535};
                                t.layout->SetFontFamilyName(g_activeSkin.fontCh.c_str(), rng);
                            }
                            D2D1_POINT_2F drawPt{(pl + (t.pxLeft - pyLeft)) / dpiRatioX,
                                                 (pt + (t.pxTop - pyTop)) / dpiRatioY};
                            g_ourDCRT->DrawTextLayout(drawPt, t.layout, pyBrush, t.options);
                        }
                    } else if (synthPyLayout) {
                        D2D1_POINT_2F drawPt{pl / dpiRatioX, pt / dpiRatioY};
                        g_ourDCRT->DrawTextLayout(drawPt, synthPyLayout.Get(), pyBrush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                    }
                }
                if (pyBrush) pyBrush->Release();
                if (!CheckDrawResult(g_ourDCRT->EndDraw())) return FALSE;
                GdiFlush();
                const float caretX = pl + (pyCount ? std::max(0.0f, pyRight - pyLeft) : pyContentW);
                g_caret.Start(caretX, pt + uiScale, pt + ssfPinyinH, uiScale);
            }
        } else {
            g_caret.Stop();
        }

        POINT ptBgDst{backdropX, backdropY};
        SIZE szBg{static_cast<LONG>(skinW), static_cast<LONG>(skinH)};
        POINT ptZero{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;

        if (!Orig_UpdateLayeredWindow(hwndBg, nullptr, &ptBgDst, &szBg, g_backdropDib.hdc,
                                      &ptZero, 0, &bf, ULW_ALPHA)) return FALSE;
        if (!IsWindowVisible(hwndBg) || GetWindow(hwndBg, GW_HWNDPREV) != hwndCand) {
            SetWindowPos(hwndBg, hwndCand, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE);
        }
    }

    // 2. Render Candidate row texts + hover pill + small icons onto transparent hwndCand surface
    if (!g_candDib.Ensure(static_cast<uint32_t>(candSz.cx), static_cast<uint32_t>(candSz.cy))) return FALSE;
    {
        RECT candRect{0, 0, candSz.cx, candSz.cy};
        g_ourDCRT->SetDpi(frame->dpiX, frame->dpiY);
        if (!CheckDrawResult(g_ourDCRT->BindDC(g_candDib.hdc, &candRect))) return FALSE;
        {
            g_ourDCRT->BeginDraw();
            g_ourDCRT->Clear(D2D1::ColorF(0, 0, 0, 0));

            ID2D1SolidColorBrush* firstBrush = nullptr;
            ID2D1SolidColorBrush* normBrush  = nullptr;
            ID2D1SolidColorBrush* hoverBrush = nullptr;
            g_ourDCRT->CreateSolidColorBrush(g_activeSkin.zhongwenFirstColor, &firstBrush);
            g_ourDCRT->CreateSolidColorBrush(g_activeSkin.zhongwenColor, &normBrush);

            D2D1_COLOR_F hoverCol = g_activeSkin.zhongwenFirstColor;
            hoverCol.a = 0.14f;
            g_ourDCRT->CreateSolidColorBrush(hoverCol, &hoverBrush);

            if (hoverBrush) {
                for (const auto& rr : frame->rrects) {
                    if (rr.hasSolidBrush && rr.color.a > 0.01f && rr.color.a < 0.45f) {
                        g_ourDCRT->SetTransform(rr.transform);
                        g_ourDCRT->FillRoundedRectangle(&rr.rrect, hoverBrush);
                    }
                }
            }

            for (size_t i = 0; i < frame->texts.size(); ++i) {
                const auto& t = frame->texts[i];
                if (hasSeparatePinyinRow && t.pxTop <= pinyinThresholdY) {
                    continue;
                }
                if (g_customFontExists) {
                    DWRITE_TEXT_RANGE rng{0, 65535};
                    t.layout->SetFontFamilyName(g_activeSkin.fontCh.c_str(), rng);
                }

                bool isSelected = IsWeTypeHighlightGreen(t.color);
                if (!isSelected && hasSelSpan) {
                    float cx = t.pxLeft + t.pxWidth * 0.5f;
                    isSelected = (cx >= selLeftPx && cx <= selRightPx);
                } else if (!isSelected && useBrightContrast) {
                    float lum = 0.299f * t.color.r + 0.587f * t.color.g + 0.114f * t.color.b;
                    isSelected = (lum > 0.85f);
                } else if (!isSelected && !hasSelSpan && !useBrightContrast) {
                    isSelected = (itemCluster[i] == targetCluster);
                }

                ID2D1SolidColorBrush* useBrush = isSelected ? firstBrush : normBrush;
                if (useBrush) {
                    g_ourDCRT->SetTransform(t.transform);
                    g_ourDCRT->DrawTextLayout(t.origin, t.layout, useBrush, t.options);
                }
            }

            // Replay only small UI icons (expand chevron, vmode/panel button), skip pill backgrounds
            if (normBrush) {
                for (const auto& g : frame->geoms) {
                    float gwPx = (g.worldBounds.right - g.worldBounds.left) * dpiRatioX;
                    float ghPx = (g.worldBounds.bottom - g.worldBounds.top) * dpiRatioY;
                    if (gwPx > 0.5f && gwPx <= 34.0f * uiScale && ghPx > 0.5f && ghPx <= 34.0f * uiScale) {
                        g_ourDCRT->SetTransform(g.transform);
                        g_ourDCRT->FillGeometry(g.geometry, normBrush, nullptr);
                    }
                }
            }

            if (hoverBrush) hoverBrush->Release();
            if (normBrush) normBrush->Release();
            if (firstBrush) firstBrush->Release();
            if (!CheckDrawResult(g_ourDCRT->EndDraw())) return FALSE;
        }

        POINT ptZero{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = pblend ? pblend->SourceConstantAlpha : 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        return Orig_UpdateLayeredWindow(hwndCand, hdcDst, &candPos, &candSz, g_candDib.hdc, &ptZero, crKey, &bf, ULW_ALPHA);
    }
}

// ============================================================================
// Win32 IAT Hooks (UpdateLayeredWindow / ShowWindow / SetWindowPos)
// ============================================================================
BOOL WINAPI Hook_UpdateLayeredWindow(
    HWND hWnd, HDC hdcDst, POINT* pptDst, SIZE* psize,
    HDC hdcSrc, POINT* pptSrc, COLORREF crKey, BLENDFUNCTION* pblend, DWORD dwFlags)
{
    if (OnRendererThread() && g_skinEnabled && !g_inInternalDraw) {
        if (IsWindowOfClass(hWnd, kWeTypeDecorationClass)) {
            g_hwndDecoration = hWnd;
            ShowWindow(hWnd, SW_HIDE);
            return TRUE;
        }
        if (IsWindowOfClass(hWnd, kWeTypeCandidateClass)) {
            g_hwndCandidate = hWnd;
            g_inInternalDraw = true;
            const BOOL rendered = RenderSkinnedCandidateFrame(hWnd, hdcDst, pptDst, psize, hdcSrc, crKey, pblend);
            g_inInternalDraw = false;
            if (rendered) return TRUE;
            HideBackdropWindow();
        }
    }
    return Orig_UpdateLayeredWindow(hWnd, hdcDst, pptDst, psize, hdcSrc, pptSrc, crKey, pblend, dwFlags);
}

BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    if (!OnRendererThread() || !g_skinEnabled) return Orig_ShowWindow(hWnd, nCmdShow);
    if (IsWindowOfClass(hWnd, kWeTypeDecorationClass) && nCmdShow != SW_HIDE) {
        g_hwndDecoration = hWnd;
        return Orig_ShowWindow(hWnd, SW_HIDE);
    }
    BOOL res = Orig_ShowWindow(hWnd, nCmdShow);
    if (hWnd == g_hwndCandidate || IsWindowOfClass(hWnd, kWeTypeCandidateClass)) {
        g_hwndCandidate = hWnd;
        if (nCmdShow == SW_HIDE) {
            HideBackdropWindow();
        }
    }
    return res;
}

BOOL WINAPI Hook_SetWindowPos(HWND hWnd, HWND hWndInsertAfter, int X, int Y, int cx, int cy, UINT uFlags) {
    if (!OnRendererThread() || !g_skinEnabled) {
        return Orig_SetWindowPos(hWnd, hWndInsertAfter, X, Y, cx, cy, uFlags);
    }
    if (IsWindowOfClass(hWnd, kWeTypeDecorationClass) && (uFlags & SWP_SHOWWINDOW)) {
        uFlags = (uFlags & ~SWP_SHOWWINDOW) | SWP_HIDEWINDOW;
    }
    BOOL res = Orig_SetWindowPos(hWnd, hWndInsertAfter, X, Y, cx, cy, uFlags);
    if (hWnd == g_hwndCandidate || IsWindowOfClass(hWnd, kWeTypeCandidateClass)) {
        g_hwndCandidate = hWnd;
        if (uFlags & SWP_HIDEWINDOW) {
            HideBackdropWindow();
        }
    }
    return res;
}

// ============================================================================
// PE IAT Patcher & COM VTable Patcher
// ============================================================================
struct InstalledSlot {
    void** slot;
    void* previous;
    void* replacement;
};
std::vector<InstalledSlot> g_installedSlots;

void RestoreSlots() {
    for (const auto& entry : g_installedSlots) {
        DWORD protection = 0;
        if (VirtualProtect(entry.slot, sizeof(void*), PAGE_READWRITE, &protection)) {
            // Another component may have replaced the slot since installation.
            InterlockedCompareExchangePointer(entry.slot, entry.previous, entry.replacement);
            VirtualProtect(entry.slot, sizeof(void*), protection, &protection);
        }
    }
    g_installedSlots.clear();
}

template <typename Fn>
bool PatchSlot(void** slot, Fn replacement, Fn& original) {
    auto previous = reinterpret_cast<Fn>(*slot);
    // Workers from a previous activation may still be using the original
    // function. Never change it or overwrite a different component's hook.
    if (!previous || previous == replacement || (original && previous != original)) return false;
    DWORD protection = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) return false;
    if (!original) original = previous;
    void* hook = reinterpret_cast<void*>(replacement);
    void* expected = reinterpret_cast<void*>(previous);
    const bool installed = InterlockedCompareExchangePointer(slot, hook, expected) == expected;
    VirtualProtect(slot, sizeof(void*), protection, &protection);
    if (installed) g_installedSlots.push_back({slot, expected, hook});
    return installed;
}

template <typename Fn>
bool PatchModuleIAT(HMODULE hMod, const char* dllName, const char* funcName, Fn newFunc, Fn& original) {
    if (!hMod) return false;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + impDir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* modName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(modName, dllName) != 0) continue;

        if (!desc->OriginalFirstThunk) return false;
        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
        auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
            auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(byName->Name), funcName) == 0) {
                return PatchSlot(reinterpret_cast<void**>(&iatThunk->u1.Function), newFunc, original);
            }
        }
    }
    return false;
}

bool InstallD2DVtableHooks() {
    ID2D1Factory* tmpFac = nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&tmpFac))) || !tmpFac) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1DCRenderTarget* tmpRT = nullptr;
    HRESULT hr = tmpFac->CreateDCRenderTarget(&props, &tmpRT);
    bool installed = false;
    if (SUCCEEDED(hr) && tmpRT) {
        void** table = *reinterpret_cast<void***>(tmpRT);
        installed = PatchSlot(&table[19], Hook_RT_FillRoundedRect, Orig_RT_FillRoundedRect) &&
                    PatchSlot(&table[23], Hook_RT_FillGeometry, Orig_RT_FillGeometry) &&
                    PatchSlot(&table[28], Hook_RT_DrawTextLayout, Orig_RT_DrawTextLayout) &&
                    PatchSlot(&table[48], Hook_RT_BeginDraw, Orig_RT_BeginDraw) &&
                    PatchSlot(&table[57], Hook_DCRT_BindDC, Orig_DCRT_BindDC);
        tmpRT->Release();
    }
    tmpFac->Release();
    return installed;
}

bool InstallRendererHooks(HMODULE self) {
    wchar_t path[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)))) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    if (!name || _wcsicmp(name + 1, L"wetype_renderer.exe") != 0) return false;

    // Removing a window hook cannot unwind an I/O worker blocked in the OS.
    // Its return address must remain valid, even after the last manager exits.
    // Pin only the renderer's copy, before exposing any callbacks to the host.
    if (!g_hSelfMod && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                          GET_MODULE_HANDLE_EX_FLAG_PIN,
                                          reinterpret_cast<LPCWSTR>(self), &g_hSelfMod)) return false;
    if (!EnsureBackdropWindow()) return false;
    g_installedSlots.reserve(11);
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!InstallD2DVtableHooks() || !PatchModuleIAT(exe, "USER32.dll", "UpdateLayeredWindow",
                                                   Hook_UpdateLayeredWindow, Orig_UpdateLayeredWindow)) {
        return false;
    }
    PatchModuleIAT(exe, "USER32.dll", "ShowWindow", Hook_ShowWindow, Orig_ShowWindow);
    PatchModuleIAT(exe, "USER32.dll", "SetWindowPos", Hook_SetWindowPos, Orig_SetWindowPos);
    PatchModuleIAT(exe, "KERNEL32.dll", "ReadFile", Hook_ReadFile, Orig_ReadFile);
    PatchModuleIAT(exe, "KERNEL32.dll", "GetOverlappedResult", Hook_GetOverlappedResult, Orig_GetOverlappedResult);
    PatchModuleIAT(exe, "KERNEL32.dll", "GetQueuedCompletionStatus", Hook_GetQueuedCompletionStatus, Orig_GetQueuedCompletionStatus);
    return true;
}

void CloseConfig() {
    if (g_pSharedCfg) { UnmapViewOfFile(g_pSharedCfg); g_pSharedCfg = nullptr; }
    if (g_hSharedMap) { CloseHandle(g_hSharedMap); g_hSharedMap = nullptr; }
    if (g_managerProcess) { CloseHandle(g_managerProcess); g_managerProcess = nullptr; }
    g_loadedSequence = 0;
}

// Runs on the window thread, outside DllMain and outside any drawing callback.
void RetireRenderer() {
    g_skinEnabled = false;
    if (g_pipeEpoch.load() & 1) ++g_pipeEpoch;
    RestoreSlots();
    HideBackdropWindow();
    if (g_hwndBackdrop) {
        KillTimer(g_hwndBackdrop, kOwnerTimer);
        DestroyWindow(g_hwndBackdrop);
        g_hwndBackdrop = nullptr;
        UnregisterClassW(kSkinBackdropClass, g_hSelfMod);
    }
    if (g_hwndCandidate && IsWindowVisible(g_hwndCandidate)) {
        InvalidateRect(g_hwndCandidate, nullptr, FALSE);
        if (IsWindowOfClass(g_hwndDecoration, kWeTypeDecorationClass)) {
            ShowWindow(g_hwndDecoration, SW_SHOWNOACTIVATE);
        }
    }
    g_hwndCandidate = nullptr;
    g_hwndDecoration = nullptr;
    g_rtFrames.clear();
    g_hdcToRt.clear();
    g_lastTextRt = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_pipeReadMutex);
        g_pendingPipeReads.clear();
    }
    g_ourDCRT.Reset();
    g_backgroundTarget.Reset();
    g_pinyinFormat.Reset();
    if (g_dwriteFactory) { g_dwriteFactory->Release(); g_dwriteFactory = nullptr; }
    g_candDib.Release();
    g_backdropDib.Release();
    g_activeSkin = {};
    g_background = {};
    CloseConfig();
    g_rendererThread.store(0, std::memory_order_release);
}

void UpdateRenderer(HMODULE self) {
    if (!g_pSharedCfg) {
        g_hSharedMap = OpenFileMappingW(FILE_MAP_WRITE, FALSE, kSharedMemName);
        if (!g_hSharedMap) return;
        g_pSharedCfg = static_cast<SharedSkinConfig*>(
            MapViewOfFile(g_hSharedMap, FILE_MAP_WRITE, 0, 0, sizeof(SharedSkinConfig)));
        if (!g_pSharedCfg) {
            CloseConfig();
            return;
        }
    }
    const bool ownerGone = g_managerProcess && WaitForSingleObject(g_managerProcess, 0) != WAIT_TIMEOUT;
    if (g_skinEnabled && !ownerGone && g_loadedSequence == g_pSharedCfg->sequence) return;
    SharedSkinConfig next{};
    if (!ReadSkinConfig(*g_pSharedCfg, next)) {
        if (ownerGone || !g_skinEnabled) RetireRenderer();
        return;
    }
    if (!next.enabled || next.renderer_thread != GetCurrentThreadId() || !next.ssf_path[0] ||
        next.failed_sequence == next.sequence) {
        RetireRenderer();
        return;
    }
    if (g_managerProcess && (ownerGone || GetProcessId(g_managerProcess) != next.manager_pid)) {
        CloseHandle(g_managerProcess);
        g_managerProcess = nullptr;
    }
    if (!g_managerProcess) {
        g_managerProcess = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, next.manager_pid);
    }
    SsfSkin skin;
    if (!g_managerProcess || WaitForSingleObject(g_managerProcess, 0) != WAIT_TIMEOUT ||
        !LoadSsfSkin(next.ssf_path, skin, nullptr) || (!g_skinEnabled && !InstallRendererHooks(self))) {
        InterlockedExchange(&g_pSharedCfg->failed_sequence, next.sequence);
        RetireRenderer();
        return;
    }
    if (next.sequence != g_pSharedCfg->sequence) {
        RetireRenderer();
        return;
    }
    g_rendererThread.store(GetCurrentThreadId(), std::memory_order_release);
    g_caret.Stop();
    g_activeSkin = std::move(skin);
    g_pinyinFormat.Reset();
    g_background = {};
    g_fontValidated = false;
    g_loadedGeneration = next.generation;
    g_loadedSequence = next.sequence;
    if (!g_skinEnabled) ++g_pipeEpoch;
    g_skinEnabled = true;
    InterlockedExchange(&g_pSharedCfg->applied_sequence, g_loadedSequence);
    if (g_hwndCandidate && IsWindow(g_hwndCandidate)) InvalidateRect(g_hwndCandidate, nullptr, FALSE);
}

} // namespace

void SyncRendererConfig(HMODULE self) {
    const DWORD owner = g_rendererThread.load(std::memory_order_acquire);
    if (owner && owner != GetCurrentThreadId()) return;
    if (g_changingConfig.exchange(true)) return;
    if (!g_inInternalDraw) UpdateRenderer(self);
    g_changingConfig.store(false);
}

void OnCandidateWndProcMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM /*lParam*/) {
    if (!OnRendererThread() || !g_skinEnabled) return;
    if (msg == WM_SHOWWINDOW && !wParam && hwnd == g_hwndCandidate) {
        HideBackdropWindow();
    } else if (msg == WM_DESTROY) {
        if (hwnd == g_hwndCandidate) {
            HideBackdropWindow();
            g_hwndCandidate = nullptr;
        }
        if (hwnd == g_hwndDecoration) g_hwndDecoration = nullptr;
    }
}

} // namespace wetype_skin
