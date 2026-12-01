#include "hook/d2d_skin_renderer.h"
#include "hook/wetype_proto_parser.h"
#include "common/skin_ipc.h"
#include "ssf/ssf_parser.h"
#include <d2d1.h>
#include <dwrite.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace wetype_skin {
namespace {

HMODULE g_hSelfMod = nullptr;
bool g_hooksInstalled = false;
bool g_skinEnabled = false;
uint32_t g_loadedGeneration = 0;
std::wstring g_loadedSsfPath;
SsfSkin g_activeSkin;

HANDLE g_hSharedMap = nullptr;
const SharedSkinConfig* g_pSharedCfg = nullptr;
HANDLE g_hReloadEvent = nullptr;

HWND g_hwndCandidate = nullptr;
HWND g_hwndDecoration = nullptr;
HWND g_hwndBackdrop = nullptr;
UINT_PTR g_backdropTimerId = 0;

// Live IPC state extracted from wetype_renderer.exe Named Pipe traffic
std::mutex g_ipcMutex;
std::wstring g_ipcPinyinText;
uint32_t g_ipcFocusedIndex = 0;

struct PendingPipeRead {
    HANDLE hFile = nullptr;
    const uint8_t* buffer = nullptr;
};
std::mutex g_pipeReadMutex;
std::unordered_map<LPOVERLAPPED, PendingPipeRead> g_pendingPipeReads;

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
        if (hdc && hbmp && width == w && height == h) {
            std::memset(bits, 0, static_cast<size_t>(w) * h * 4);
            return true;
        }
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
        std::memset(bits, 0, static_cast<size_t>(w) * h * 4);
        return true;
    }
};

DibSurface g_candDib;
DibSurface g_backdropDib;
ID2D1Factory* g_hostD2DFactory = nullptr;
ID2D1DCRenderTarget* g_ourDCRT = nullptr;
IDWriteFactory* g_dwriteFactory = nullptr;
bool g_fontValidated = false;
bool g_customFontExists = false;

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
    }
    ~CapturedFrame() { Clear(); }
};

std::mutex g_captureMutex;
std::unordered_map<ID2D1RenderTarget*, std::unique_ptr<CapturedFrame>> g_rtFrames;
std::unordered_map<HDC, ID2D1RenderTarget*> g_hdcToRt;
ID2D1RenderTarget* g_lastTextRt = nullptr;
thread_local bool g_inInternalDraw = false;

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

bool EnsureOurRenderTarget(ID2D1Factory* hostFactory) {
    if (g_ourDCRT && g_hostD2DFactory == hostFactory) return true;
    if (g_ourDCRT) {
        g_ourDCRT->Release();
        g_ourDCRT = nullptr;
    }
    if (g_hostD2DFactory) {
        g_hostD2DFactory->Release();
        g_hostD2DFactory = nullptr;
    }
    if (!hostFactory) return false;
    g_hostD2DFactory = hostFactory;
    g_hostD2DFactory->AddRef();

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    return SUCCEEDED(g_hostD2DFactory->CreateDCRenderTarget(&props, &g_ourDCRT)) && g_ourDCRT != nullptr;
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

PFN_UpdateLayeredWindow       Orig_UpdateLayeredWindow       = ::UpdateLayeredWindow;
PFN_ShowWindow                Orig_ShowWindow                = ::ShowWindow;
PFN_SetWindowPos              Orig_SetWindowPos              = ::SetWindowPos;
PFN_ReadFile                  Orig_ReadFile                  = ::ReadFile;
PFN_GetOverlappedResult       Orig_GetOverlappedResult       = ::GetOverlappedResult;
PFN_GetQueuedCompletionStatus Orig_GetQueuedCompletionStatus = ::GetQueuedCompletionStatus;

using PFN_RT_BeginDraw       = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*);
using PFN_RT_EndDraw         = HRESULT(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, D2D1_TAG*, D2D1_TAG*);
using PFN_RT_DrawTextLayout  = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, D2D1_POINT_2F, IDWriteTextLayout*, ID2D1Brush*, D2D1_DRAW_TEXT_OPTIONS);
using PFN_RT_FillGeometry    = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, ID2D1Geometry*, ID2D1Brush*, ID2D1Brush*);
using PFN_RT_FillRoundedRect = void(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, const D2D1_ROUNDED_RECT*, ID2D1Brush*);
using PFN_DCRT_BindDC        = HRESULT(STDMETHODCALLTYPE*)(ID2D1DCRenderTarget*, const HDC, const RECT*);

void** g_dcrtVtable = nullptr;
PFN_RT_BeginDraw       Orig_RT_BeginDraw       = nullptr;
PFN_RT_EndDraw         Orig_RT_EndDraw         = nullptr;
PFN_RT_DrawTextLayout  Orig_RT_DrawTextLayout  = nullptr;
PFN_RT_FillGeometry    Orig_RT_FillGeometry    = nullptr;
PFN_RT_FillRoundedRect Orig_RT_FillRoundedRect = nullptr;
PFN_DCRT_BindDC        Orig_DCRT_BindDC        = nullptr;

// ============================================================================
// Named Pipe IPC Packet Inspection (Extracts Inline Pinyin & Focused Index)
// ============================================================================
void ProcessIncomingPipeData(const void* buf, DWORD bytesTransferred) {
    if (!buf || bytesTransferred < 4 || bytesTransferred > 2 * 1024 * 1024) return;
    ParsedWeTypeIpcState parsed{};
    if (ParseWeTypeIpcBuffer(static_cast<const uint8_t*>(buf), bytesTransferred, parsed) && parsed.hasUpdate) {
        std::lock_guard<std::mutex> lk(g_ipcMutex);
        if (parsed.hasPinyin) {
            g_ipcPinyinText = std::move(parsed.pinyinText);
        }
        if (parsed.hasFocusedIndex) {
            g_ipcFocusedIndex = parsed.focusedIndex;
        }
    }
}

BOOL WINAPI Hook_ReadFile(
    HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
    LPDWORD lpNumberOfBytesRead, LPOVERLAPPED lpOverlapped)
{
    bool isPipe = false;
    if (g_skinEnabled && hFile && hFile != INVALID_HANDLE_VALUE && lpBuffer) {
        DWORD savedErr = GetLastError();
        isPipe = (GetFileType(hFile) == FILE_TYPE_PIPE);
        SetLastError(savedErr);
    }

    if (isPipe && lpOverlapped) {
        std::lock_guard<std::mutex> lk(g_pipeReadMutex);
        g_pendingPipeReads[lpOverlapped] = PendingPipeRead{hFile, static_cast<const uint8_t*>(lpBuffer)};
    }

    BOOL ok = Orig_ReadFile(hFile, lpBuffer, nNumberOfBytesToRead, lpNumberOfBytesRead, lpOverlapped);
    DWORD lastErr = GetLastError();

    if (isPipe) {
        if (ok) {
            DWORD transferred = 0;
            if (lpNumberOfBytesRead) {
                transferred = *lpNumberOfBytesRead;
            } else if (lpOverlapped) {
                transferred = static_cast<DWORD>(lpOverlapped->InternalHigh);
            }
            if (transferred > 0) {
                ProcessIncomingPipeData(lpBuffer, transferred);
            }
            if (lpOverlapped) {
                std::lock_guard<std::mutex> lk(g_pipeReadMutex);
                g_pendingPipeReads.erase(lpOverlapped);
            }
        } else if (lastErr != ERROR_IO_PENDING && lpOverlapped) {
            std::lock_guard<std::mutex> lk(g_pipeReadMutex);
            g_pendingPipeReads.erase(lpOverlapped);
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

    if (g_skinEnabled && lpOverlapped && (ok || lastErr != ERROR_IO_INCOMPLETE)) {
        const uint8_t* buf = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_pipeReadMutex);
            auto it = g_pendingPipeReads.find(lpOverlapped);
            if (it != g_pendingPipeReads.end()) {
                buf = it->second.buffer;
                g_pendingPipeReads.erase(it);
            }
        }
        if (ok && buf && lpNumberOfBytesTransferred && *lpNumberOfBytesTransferred > 0) {
            ProcessIncomingPipeData(buf, *lpNumberOfBytesTransferred);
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

    if (g_skinEnabled && lpOverlapped && *lpOverlapped) {
        const uint8_t* buf = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_pipeReadMutex);
            auto it = g_pendingPipeReads.find(*lpOverlapped);
            if (it != g_pendingPipeReads.end()) {
                buf = it->second.buffer;
                g_pendingPipeReads.erase(it);
            }
        }
        if (ok && buf && lpNumberOfBytesTransferred && *lpNumberOfBytesTransferred > 0) {
            ProcessIncomingPipeData(buf, *lpNumberOfBytesTransferred);
        }
    }

    SetLastError(lastErr);
    return ok;
}

// ============================================================================
// Backdrop Window Management
// ============================================================================
void HideBackdropWindow() {
    if (g_hwndBackdrop && IsWindow(g_hwndBackdrop)) {
        Orig_ShowWindow(g_hwndBackdrop, SW_HIDE);
    }
    std::lock_guard<std::mutex> lk(g_ipcMutex);
    g_ipcPinyinText.clear();
    g_ipcFocusedIndex = 0;
}

LRESULT CALLBACK BackdropWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_TIMER) {
        CheckAndReloadSkinConfig();
        if (!g_skinEnabled || !g_hwndCandidate || !IsWindow(g_hwndCandidate) || !IsWindowVisible(g_hwndCandidate)) {
            HideBackdropWindow();
        } else {
            // Re-run the compositor so the synthetic pinyin caret can blink
            // without requiring new input or a renderer repaint.
            InvalidateRect(g_hwndCandidate, nullptr, FALSE);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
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

    if (g_hwndBackdrop) {
        g_backdropTimerId = SetTimer(g_hwndBackdrop, 1, 60, nullptr);
    }
    return g_hwndBackdrop;
}

// ============================================================================
// Direct2D VTable Hooks
// ============================================================================
HRESULT STDMETHODCALLTYPE Hook_DCRT_BindDC(ID2D1DCRenderTarget* pThis, const HDC hDC, const RECT* pSubRect) {
    HRESULT hr = Orig_DCRT_BindDC(pThis, hDC, pSubRect);
    if (!g_inInternalDraw && SUCCEEDED(hr) && hDC) {
        std::lock_guard<std::mutex> lk(g_captureMutex);
        g_hdcToRt[hDC] = pThis;
    }
    return hr;
}

void STDMETHODCALLTYPE Hook_RT_BeginDraw(ID2D1RenderTarget* pThis) {
    Orig_RT_BeginDraw(pThis);
    if (g_inInternalDraw || !g_skinEnabled) return;

    std::lock_guard<std::mutex> lk(g_captureMutex);
    auto& frame = g_rtFrames[pThis];
    if (!frame) frame = std::make_unique<CapturedFrame>();
    frame->Clear();
    pThis->GetDpi(&frame->dpiX, &frame->dpiY);
    frame->rtSize = pThis->GetSize();

    if (!g_ourDCRT) {
        ID2D1Factory* hostFac = nullptr;
        pThis->GetFactory(&hostFac);
        if (hostFac) {
            EnsureOurRenderTarget(hostFac);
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
    if (g_inInternalDraw || !g_skinEnabled || !textLayout) return;

    std::lock_guard<std::mutex> lk(g_captureMutex);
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
    if (g_inInternalDraw || !g_skinEnabled || !geometry || opacityBrush != nullptr) return;

    std::lock_guard<std::mutex> lk(g_captureMutex);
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
    if (g_inInternalDraw || !g_skinEnabled || !roundedRect) return;

    std::lock_guard<std::mutex> lk(g_captureMutex);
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

HRESULT STDMETHODCALLTYPE Hook_RT_EndDraw(ID2D1RenderTarget* pThis, D2D1_TAG* tag1, D2D1_TAG* tag2) {
    return Orig_RT_EndDraw(pThis, tag1, tag2);
}

// ============================================================================
// Core Irregular .ssf Frame Compositor inside UpdateLayeredWindow
// ============================================================================
BOOL RenderSkinnedCandidateFrame(
    HWND hwndCand,
    HDC hdcDst,
    POINT* pptDst,
    SIZE* psize,
    HDC hdcSrc,
    COLORREF crKey,
    BLENDFUNCTION* pblend,
    DWORD dwFlags)
{
    RECT wndRect{};
    GetWindowRect(hwndCand, &wndRect);
    POINT candPos = pptDst ? *pptDst : POINT{wndRect.left, wndRect.top};
    SIZE candSz   = psize  ? *psize  : SIZE{wndRect.right - wndRect.left, wndRect.bottom - wndRect.top};
    if (candSz.cx <= 0 || candSz.cy <= 0) {
        return Orig_UpdateLayeredWindow(hwndCand, hdcDst, pptDst, psize, hdcSrc, nullptr, crKey, pblend, dwFlags);
    }

    CapturedFrame* frame = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_captureMutex);
        auto hit = g_hdcToRt.find(hdcSrc);
        if (hit != g_hdcToRt.end()) {
            auto fit = g_rtFrames.find(hit->second);
            if (fit != g_rtFrames.end()) frame = fit->second.get();
        }
        if ((!frame || frame->texts.empty()) && g_lastTextRt) {
            auto fit = g_rtFrames.find(g_lastTextRt);
            if (fit != g_rtFrames.end() && fit->second && !fit->second->texts.empty()) {
                frame = fit->second.get();
                if (hdcSrc) g_hdcToRt[hdcSrc] = g_lastTextRt;
            }
        }
    }

    if (!frame || frame->texts.empty() || !g_ourDCRT) {
        return Orig_UpdateLayeredWindow(hwndCand, hdcDst, pptDst, psize, hdcSrc, nullptr, crKey, pblend, dwFlags);
    }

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

    // Count distinct Y rows below Pinyin to detect Horizontal vs Vertical mode
    std::vector<float> candRowTops;
    for (const auto& t : frame->texts) {
        if (hasSeparatePinyinRow && t.pxTop <= pinyinThresholdY) continue;
        bool merged = false;
        for (float ry : candRowTops) {
            if (std::abs(t.pxTop - ry) <= 10.0f * uiScale) { merged = true; break; }
        }
        if (!merged) candRowTops.push_back(t.pxTop);
    }
    bool isVertical = candRowTops.size() >= 2;

    const SkinScheme* scheme = isVertical ? g_activeSkin.BestVerticalScheme() : g_activeSkin.BestHorizontalScheme();
    if (!scheme) {
        return Orig_UpdateLayeredWindow(hwndCand, hdcDst, pptDst, psize, hdcSrc, nullptr, crKey, pblend, dwFlags);
    }

    // Snapshot latest inline Pinyin & focusedIndex from Named Pipe IPC
    std::wstring ipcPinyin;
    uint32_t ipcFocusedIdx = 0;
    {
        std::lock_guard<std::mutex> lk(g_ipcMutex);
        ipcPinyin = g_ipcPinyinText;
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
    IDWriteTextFormat* synthPyFmt = nullptr;
    IDWriteTextLayout* synthPyLayout = nullptr;
    float synthPyWidthPx = 0.0f;
    if (pyCount == 0 && !ipcPinyin.empty() && g_dwriteFactory) {
        const wchar_t* fontName = g_customFontExists ? g_activeSkin.fontCh.c_str() : L"Microsoft YaHei";
        float dipFontSz = (g_activeSkin.fontSize * uiScale) / dpiRatioY;
        if (SUCCEEDED(g_dwriteFactory->CreateTextFormat(
                fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, dipFontSz, L"zh-CN", &synthPyFmt)) && synthPyFmt) {
            if (SUCCEEDED(g_dwriteFactory->CreateTextLayout(
                    ipcPinyin.c_str(), static_cast<UINT32>(ipcPinyin.size()),
                    synthPyFmt, 3000.0f, 100.0f, &synthPyLayout)) && synthPyLayout) {
                DWRITE_TEXT_METRICS ptm{};
                if (SUCCEEDED(synthPyLayout->GetMetrics(&ptm))) {
                    synthPyWidthPx = ptm.widthIncludingTrailingWhitespace * dpiRatioX;
                    pyHeight = std::max(pyHeight, ptm.height * dpiRatioY);
                }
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
    std::vector<size_t> candIndices;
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
    std::vector<int> itemCluster(frame->texts.size(), -1);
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

    g_inInternalDraw = true;

    // 1. Render 9-slice irregular .ssf skin + Pinyin row onto Backdrop Layered Window
    HWND hwndBg = EnsureBackdropWindow();
    if (hwndBg && g_backdropDib.Ensure(skinW, skinH)) {
        std::vector<uint8_t> sliced;
        if (!scheme->isSplit) {
            RenderNineSliceBGRA(scheme->pic, scheme->layoutH, scheme->layoutV, uiScale, skinW, skinH, sliced);
            std::memcpy(g_backdropDib.bits, sliced.data(), sliced.size());
        } else {
            uint32_t pyBoxH = static_cast<uint32_t>(std::ceil(pt + ssfPinyinH + pb));
            uint32_t zwBoxH = (skinH > pyBoxH) ? (skinH - pyBoxH) : 32;
            if (scheme->pinyinPic.Valid()) {
                uint32_t pyBoxW = static_cast<uint32_t>(std::ceil(std::max<float>(scheme->pinyinPic.width * uiScale, pl + pyContentW + pr)));
                pyBoxW = std::min(pyBoxW, skinW);
                RenderNineSliceBGRA(scheme->pinyinPic, scheme->pinyinLayoutH, scheme->pinyinLayoutV, uiScale, pyBoxW, pyBoxH, sliced);
                for (uint32_t y = 0; y < pyBoxH && y < skinH; ++y) {
                    std::memcpy(g_backdropDib.bits + static_cast<size_t>(y) * skinW * 4,
                                sliced.data() + static_cast<size_t>(y) * pyBoxW * 4, pyBoxW * 4);
                }
            }
            RenderNineSliceBGRA(scheme->zhongwenPic, scheme->zhongwenLayoutH, scheme->zhongwenLayoutV, uiScale, skinW, zwBoxH, sliced);
            for (uint32_t y = 0; y < zwBoxH && (pyBoxH + y) < skinH; ++y) {
                std::memcpy(g_backdropDib.bits + static_cast<size_t>(pyBoxH + y) * skinW * 4,
                            sliced.data() + static_cast<size_t>(y) * skinW * 4, skinW * 4);
            }
        }

        // Draw Pinyin text onto Backdrop at exact (pl, pt) — either from native row or IPC inline Pinyin
        if (pyCount > 0 || synthPyLayout != nullptr) {
            RECT bgSubRect{0, 0, static_cast<LONG>(skinW), static_cast<LONG>(skinH)};
            g_ourDCRT->SetDpi(frame->dpiX, frame->dpiY);
            if (SUCCEEDED(g_ourDCRT->BindDC(g_backdropDib.hdc, &bgSubRect))) {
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
                        g_ourDCRT->DrawTextLayout(drawPt, synthPyLayout, pyBrush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                    }

                    // WeType's inline preedit cursor is not always present in
                    // the captured DirectWrite frame. Draw a native-looking
                    // blinking caret at the end of the pinyin row.
                    if ((GetTickCount64() % 1000ULL) < 500ULL) {
                        float caretX = pl + pyContentW;
                        if (pyCount > 0) caretX = pl + std::max(0.0f, pyRight - pyLeft);
                        const float caretTop = pt + 1.0f * uiScale;
                        const float caretBottom = pt + ssfPinyinH;
                        g_ourDCRT->DrawLine(
                            D2D1::Point2F(caretX / dpiRatioX, caretTop / dpiRatioY),
                            D2D1::Point2F(caretX / dpiRatioX, caretBottom / dpiRatioY),
                            pyBrush, std::max(1.0f, uiScale));
                    }
                }
                if (pyBrush) pyBrush->Release();
                g_ourDCRT->EndDraw();
            }
        }

        POINT ptBgDst{backdropX, backdropY};
        SIZE szBg{static_cast<LONG>(skinW), static_cast<LONG>(skinH)};
        POINT ptZero{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;

        Orig_UpdateLayeredWindow(hwndBg, nullptr, &ptBgDst, &szBg, g_backdropDib.hdc, &ptZero, 0, &bf, ULW_ALPHA);
        Orig_SetWindowPos(hwndBg, hwndCand, backdropX, backdropY, static_cast<int>(skinW), static_cast<int>(skinH),
                          SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (synthPyLayout) synthPyLayout->Release();
    if (synthPyFmt) synthPyFmt->Release();

    // 2. Render Candidate row texts + hover pill + small icons onto transparent hwndCand surface
    BOOL result = FALSE;
    if (g_candDib.Ensure(static_cast<uint32_t>(candSz.cx), static_cast<uint32_t>(candSz.cy))) {
        RECT candRect{0, 0, candSz.cx, candSz.cy};
        g_ourDCRT->SetDpi(frame->dpiX, frame->dpiY);
        if (SUCCEEDED(g_ourDCRT->BindDC(g_candDib.hdc, &candRect))) {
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
            g_ourDCRT->EndDraw();
        }

        POINT ptZero{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = pblend ? pblend->SourceConstantAlpha : 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        result = Orig_UpdateLayeredWindow(hwndCand, hdcDst, &candPos, &candSz, g_candDib.hdc, &ptZero, crKey, &bf, ULW_ALPHA);
    } else {
        result = Orig_UpdateLayeredWindow(hwndCand, hdcDst, pptDst, psize, hdcSrc, nullptr, crKey, pblend, dwFlags);
    }

    g_inInternalDraw = false;
    return result;
}

// ============================================================================
// Win32 IAT Hooks (UpdateLayeredWindow / ShowWindow / SetWindowPos)
// ============================================================================
BOOL WINAPI Hook_UpdateLayeredWindow(
    HWND hWnd, HDC hdcDst, POINT* pptDst, SIZE* psize,
    HDC hdcSrc, POINT* pptSrc, COLORREF crKey, BLENDFUNCTION* pblend, DWORD dwFlags)
{
    CheckAndReloadSkinConfig();

    if (g_skinEnabled) {
        if (IsWindowOfClass(hWnd, kWeTypeDecorationClass)) {
            g_hwndDecoration = hWnd;
            Orig_ShowWindow(hWnd, SW_HIDE);
            return TRUE;
        }
        if (IsWindowOfClass(hWnd, kWeTypeCandidateClass)) {
            g_hwndCandidate = hWnd;
            return RenderSkinnedCandidateFrame(hWnd, hdcDst, pptDst, psize, hdcSrc, crKey, pblend, dwFlags);
        }
    }
    return Orig_UpdateLayeredWindow(hWnd, hdcDst, pptDst, psize, hdcSrc, pptSrc, crKey, pblend, dwFlags);
}

BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    if (g_skinEnabled && IsWindowOfClass(hWnd, kWeTypeDecorationClass) && nCmdShow != SW_HIDE) {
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
    if (g_skinEnabled && IsWindowOfClass(hWnd, kWeTypeDecorationClass) && (uFlags & SWP_SHOWWINDOW)) {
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
bool PatchModuleIAT(HMODULE hMod, const char* dllName, const char* funcName, void* newFunc, void** origFuncOut) {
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

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
            auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(byName->Name), funcName) == 0) {
                DWORD oldProt = 0;
                if (VirtualProtect(&iatThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    if (origFuncOut && *origFuncOut == nullptr) {
                        *origFuncOut = reinterpret_cast<void*>(iatThunk->u1.Function);
                    }
                    iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(newFunc);
                    VirtualProtect(&iatThunk->u1.Function, sizeof(void*), oldProt, &oldProt);
                    return true;
                }
            }
        }
    }
    return false;
}

template <typename Fn>
void PatchVtableSlot(void** vtbl, size_t index, Fn hookFn, Fn* origOut) {
    DWORD oldProt = 0;
    if (VirtualProtect(&vtbl[index], sizeof(void*), PAGE_READWRITE, &oldProt)) {
        if (origOut && *origOut == nullptr) {
            *origOut = reinterpret_cast<Fn>(vtbl[index]);
        }
        vtbl[index] = reinterpret_cast<void*>(hookFn);
        VirtualProtect(&vtbl[index], sizeof(void*), oldProt, &oldProt);
    }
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
    if (SUCCEEDED(hr) && tmpRT) {
        g_dcrtVtable = *reinterpret_cast<void***>(tmpRT);
        PatchVtableSlot(g_dcrtVtable, 19, Hook_RT_FillRoundedRect, &Orig_RT_FillRoundedRect);
        PatchVtableSlot(g_dcrtVtable, 23, Hook_RT_FillGeometry,    &Orig_RT_FillGeometry);
        PatchVtableSlot(g_dcrtVtable, 28, Hook_RT_DrawTextLayout,  &Orig_RT_DrawTextLayout);
        PatchVtableSlot(g_dcrtVtable, 48, Hook_RT_BeginDraw,       &Orig_RT_BeginDraw);
        PatchVtableSlot(g_dcrtVtable, 49, Hook_RT_EndDraw,         &Orig_RT_EndDraw);
        PatchVtableSlot(g_dcrtVtable, 57, Hook_DCRT_BindDC,        &Orig_DCRT_BindDC);
        tmpRT->Release();
    }
    tmpFac->Release();
    return g_dcrtVtable != nullptr;
}

} // namespace

void CheckAndReloadSkinConfig() {
    if (!g_hSharedMap) {
        g_hSharedMap = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemName);
        if (g_hSharedMap) {
            g_pSharedCfg = static_cast<const SharedSkinConfig*>(
                MapViewOfFile(g_hSharedMap, FILE_MAP_READ, 0, 0, sizeof(SharedSkinConfig)));
        }
    }
    if (!g_hReloadEvent) {
        g_hReloadEvent = OpenEventW(SYNCHRONIZE, FALSE, kReloadEventName);
    }

    bool forceDiskCheck = false;
    if (g_hReloadEvent && WaitForSingleObject(g_hReloadEvent, 0) == WAIT_OBJECT_0) {
        forceDiskCheck = true;
    }

    bool wantEnabled = g_skinEnabled;
    uint32_t targetGen = g_loadedGeneration;
    std::wstring targetPath = g_loadedSsfPath;

    if (g_pSharedCfg && g_pSharedCfg->magic == kSharedSkinMagic) {
        wantEnabled = (g_pSharedCfg->enabled != 0);
        targetGen = g_pSharedCfg->generation;
        targetPath = g_pSharedCfg->ssf_path;
    } else if (forceDiskCheck || g_loadedGeneration == 0) {
        LoadDiskConfig(GetModuleDir(g_hSelfMod), wantEnabled, targetPath, targetGen);
    }

    if (targetGen == g_loadedGeneration && wantEnabled == g_skinEnabled) {
        return;
    }

    g_loadedGeneration = targetGen;
    if (!wantEnabled || targetPath.empty()) {
        g_skinEnabled = false;
        HideBackdropWindow();
        if (g_hwndCandidate && IsWindow(g_hwndCandidate)) {
            InvalidateRect(g_hwndCandidate, nullptr, FALSE);
        }
        return;
    }

    SsfSkin newSkin;
    if (LoadSsfSkin(targetPath, newSkin, nullptr)) {
        g_activeSkin = std::move(newSkin);
        g_loadedSsfPath = targetPath;
        g_fontValidated = false;
        g_skinEnabled = true;
        if (g_hwndDecoration && IsWindow(g_hwndDecoration)) {
            Orig_ShowWindow(g_hwndDecoration, SW_HIDE);
        }
        if (g_hwndCandidate && IsWindow(g_hwndCandidate)) {
            InvalidateRect(g_hwndCandidate, nullptr, FALSE);
        }
    } else {
        g_skinEnabled = false;
        HideBackdropWindow();
    }
}

void EnsureRendererHooksInstalled(HMODULE hSelfModule) {
    if (g_hooksInstalled) return;
    g_hSelfMod = hSelfModule;

    wchar_t exePath[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    std::wstring exeLower(exePath);
    std::transform(exeLower.begin(), exeLower.end(), exeLower.begin(), ::towlower);
    if (exeLower.find(L"wetype_renderer.exe") == std::wstring::npos) {
        return;
    }

    g_hooksInstalled = true;
    HMODULE hExe = GetModuleHandleW(nullptr);
    void* origUlw  = nullptr;
    void* origSw   = nullptr;
    void* origSwp  = nullptr;
    void* origRf   = nullptr;
    void* origGor  = nullptr;
    void* origGqcs = nullptr;

    PatchModuleIAT(hExe, "USER32.dll",   "UpdateLayeredWindow",       reinterpret_cast<void*>(Hook_UpdateLayeredWindow),       &origUlw);
    PatchModuleIAT(hExe, "USER32.dll",   "ShowWindow",                reinterpret_cast<void*>(Hook_ShowWindow),                &origSw);
    PatchModuleIAT(hExe, "USER32.dll",   "SetWindowPos",              reinterpret_cast<void*>(Hook_SetWindowPos),              &origSwp);
    PatchModuleIAT(hExe, "KERNEL32.dll", "ReadFile",                  reinterpret_cast<void*>(Hook_ReadFile),                  &origRf);
    PatchModuleIAT(hExe, "KERNEL32.dll", "GetOverlappedResult",       reinterpret_cast<void*>(Hook_GetOverlappedResult),       &origGor);
    PatchModuleIAT(hExe, "KERNEL32.dll", "GetQueuedCompletionStatus", reinterpret_cast<void*>(Hook_GetQueuedCompletionStatus), &origGqcs);

    if (origUlw)  Orig_UpdateLayeredWindow       = reinterpret_cast<PFN_UpdateLayeredWindow>(origUlw);
    if (origSw)   Orig_ShowWindow                = reinterpret_cast<PFN_ShowWindow>(origSw);
    if (origSwp)  Orig_SetWindowPos              = reinterpret_cast<PFN_SetWindowPos>(origSwp);
    if (origRf)   Orig_ReadFile                  = reinterpret_cast<PFN_ReadFile>(origRf);
    if (origGor)  Orig_GetOverlappedResult       = reinterpret_cast<PFN_GetOverlappedResult>(origGor);
    if (origGqcs) Orig_GetQueuedCompletionStatus = reinterpret_cast<PFN_GetQueuedCompletionStatus>(origGqcs);

    InstallD2DVtableHooks();
    CheckAndReloadSkinConfig();
}

void OnCandidateWndProcMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM /*lParam*/) {
    if (msg == WM_SHOWWINDOW && wParam == FALSE) {
        if (hwnd == g_hwndCandidate || IsWindowOfClass(hwnd, kWeTypeCandidateClass)) {
            HideBackdropWindow();
        }
    } else if (msg == WM_DESTROY) {
        if (hwnd == g_hwndCandidate) {
            HideBackdropWindow();
            g_hwndCandidate = nullptr;
        }
    }
}

void UninstallRendererHooks() {
    if (!g_hooksInstalled) return;
    g_skinEnabled = false;

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (hExe) {
        PatchModuleIAT(hExe, "USER32.dll",   "UpdateLayeredWindow",       reinterpret_cast<void*>(Orig_UpdateLayeredWindow),       nullptr);
        PatchModuleIAT(hExe, "USER32.dll",   "ShowWindow",                reinterpret_cast<void*>(Orig_ShowWindow),                nullptr);
        PatchModuleIAT(hExe, "USER32.dll",   "SetWindowPos",              reinterpret_cast<void*>(Orig_SetWindowPos),              nullptr);
        PatchModuleIAT(hExe, "KERNEL32.dll", "ReadFile",                  reinterpret_cast<void*>(Orig_ReadFile),                  nullptr);
        PatchModuleIAT(hExe, "KERNEL32.dll", "GetOverlappedResult",       reinterpret_cast<void*>(Orig_GetOverlappedResult),       nullptr);
        PatchModuleIAT(hExe, "KERNEL32.dll", "GetQueuedCompletionStatus", reinterpret_cast<void*>(Orig_GetQueuedCompletionStatus), nullptr);
    }

    if (g_dcrtVtable) {
        if (Orig_RT_FillRoundedRect) PatchVtableSlot(g_dcrtVtable, 19, Orig_RT_FillRoundedRect, static_cast<PFN_RT_FillRoundedRect*>(nullptr));
        if (Orig_RT_FillGeometry)    PatchVtableSlot(g_dcrtVtable, 23, Orig_RT_FillGeometry,    static_cast<PFN_RT_FillGeometry*>(nullptr));
        if (Orig_RT_DrawTextLayout)  PatchVtableSlot(g_dcrtVtable, 28, Orig_RT_DrawTextLayout,  static_cast<PFN_RT_DrawTextLayout*>(nullptr));
        if (Orig_RT_BeginDraw)       PatchVtableSlot(g_dcrtVtable, 48, Orig_RT_BeginDraw,       static_cast<PFN_RT_BeginDraw*>(nullptr));
        if (Orig_RT_EndDraw)         PatchVtableSlot(g_dcrtVtable, 49, Orig_RT_EndDraw,         static_cast<PFN_RT_EndDraw*>(nullptr));
        if (Orig_DCRT_BindDC)        PatchVtableSlot(g_dcrtVtable, 57, Orig_DCRT_BindDC,        static_cast<PFN_DCRT_BindDC*>(nullptr));
        g_dcrtVtable = nullptr;
    }

    if (g_hwndBackdrop && IsWindow(g_hwndBackdrop)) {
        if (g_backdropTimerId) KillTimer(g_hwndBackdrop, g_backdropTimerId);
        DestroyWindow(g_hwndBackdrop);
        g_hwndBackdrop = nullptr;
    }

    {
        std::lock_guard<std::mutex> lk(g_captureMutex);
        g_rtFrames.clear();
        g_hdcToRt.clear();
        g_lastTextRt = nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(g_pipeReadMutex);
        g_pendingPipeReads.clear();
    }

    g_candDib.Release();
    g_backdropDib.Release();
    if (g_ourDCRT) { g_ourDCRT->Release(); g_ourDCRT = nullptr; }
    if (g_hostD2DFactory) { g_hostD2DFactory->Release(); g_hostD2DFactory = nullptr; }
    if (g_dwriteFactory) { g_dwriteFactory->Release(); g_dwriteFactory = nullptr; }

    if (g_pSharedCfg) { UnmapViewOfFile(g_pSharedCfg); g_pSharedCfg = nullptr; }
    if (g_hSharedMap) { CloseHandle(g_hSharedMap); g_hSharedMap = nullptr; }
    if (g_hReloadEvent) { CloseHandle(g_hReloadEvent); g_hReloadEvent = nullptr; }

    g_hooksInstalled = false;
}

} // namespace wetype_skin
