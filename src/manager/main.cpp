#include "common/skin_ipc.h"
#include "ssf/ssf_parser.h"
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

using namespace wetype_skin;

constexpr int IDC_BTN_BROWSE  = 1001;
constexpr int IDC_BTN_APPLY   = 1002;
constexpr int IDC_BTN_DISABLE = 1003;
constexpr int IDC_CMB_SKINS   = 1004;
constexpr UINT_PTR IDT_WATCHDOG = 2001;

HINSTANCE g_hInst = nullptr;
HWND g_hwndMain = nullptr;
HWND g_hwndCombo = nullptr;
HWND g_hwndStatus = nullptr;
HWND g_hwndPreview = nullptr;
HFONT g_uiFont = nullptr;

std::wstring g_appDir;
std::vector<std::wstring> g_skinFiles;
std::wstring g_currentSsfPath;
SsfSkin g_previewSkin;
bool g_hasPreviewSkin = false;

// IPC & Hook state
HANDLE g_hSharedMap = nullptr;
SharedSkinConfig* g_pSharedCfg = nullptr;
HANDLE g_hReloadEvent = nullptr;
uint32_t g_generation = 1;

HMODULE g_hHookDll = nullptr;
HOOKPROC g_pHookProc = nullptr;
HHOOK g_hInstalledHook = nullptr;
DWORD g_hookedThreadId = 0;
DWORD g_hookedPid = 0;

// D2D preview resources
ID2D1Factory* g_d2dFactory = nullptr;
ID2D1HwndRenderTarget* g_previewRT = nullptr;
IDWriteFactory* g_dwFactory = nullptr;

bool InitSharedIpc() {
    g_hSharedMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(SharedSkinConfig), kSharedMemName);
    if (!g_hSharedMap) return false;

    g_pSharedCfg = static_cast<SharedSkinConfig*>(
        MapViewOfFile(g_hSharedMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedSkinConfig)));
    if (!g_pSharedCfg) return false;

    if (g_pSharedCfg->magic != kSharedSkinMagic) {
        std::memset(g_pSharedCfg, 0, sizeof(SharedSkinConfig));
        g_pSharedCfg->magic = kSharedSkinMagic;
        g_pSharedCfg->version = 1;
        g_pSharedCfg->generation = 1;
        g_pSharedCfg->enabled = 0;
    } else {
        g_generation = g_pSharedCfg->generation;
    }

    g_hReloadEvent = CreateEventW(nullptr, FALSE, FALSE, kReloadEventName);
    return true;
}

// Locate wetype_renderer.exe UI thread via its candidate or renderer message window
struct EnumRendererCtx {
    HWND bestHwnd = nullptr;
    DWORD threadId = 0;
    DWORD pid = 0;
};

BOOL CALLBACK EnumRendererWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumRendererCtx*>(lParam);
    wchar_t cls[128] = {};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) return TRUE;

    if (wcscmp(cls, kWeTypeCandidateClass) == 0 ||
        wcscmp(cls, kWeTypeDecorationClass) == 0 ||
        wcsstr(cls, L"WeType.NativeCandidate") != nullptr ||
        wcscmp(cls, L"wetype.renderer.window") == 0) {
        DWORD pid = 0;
        DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
        if (tid != 0) {
            ctx->bestHwnd = hwnd;
            ctx->threadId = tid;
            ctx->pid = pid;
            if (wcscmp(cls, kWeTypeCandidateClass) == 0) {
                return FALSE; // Exact candidate window thread found
            }
        }
    }
    return TRUE;
}

bool FindWeTypeRendererThread(HWND& outHwnd, DWORD& outTid, DWORD& outPid) {
    HWND hCand = FindWindowW(kWeTypeCandidateClass, nullptr);
    if (hCand) {
        outHwnd = hCand;
        outTid = GetWindowThreadProcessId(hCand, &outPid);
        return outTid != 0;
    }
    EnumRendererCtx ctx{};
    EnumWindows(EnumRendererWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.threadId != 0) {
        outHwnd = ctx.bestHwnd;
        outTid = ctx.threadId;
        outPid = ctx.pid;
        return true;
    }
    return false;
}

void CleanupOldRuntimeDlls() {
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((g_appDir + L"\\WeTypeSkinHook_rt_*.dll").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            DeleteFileW((g_appDir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
}

bool AttachHookToRenderer(std::wstring* outMsg = nullptr) {
    if (!g_hHookDll) {
        CleanupOldRuntimeDlls();
        std::wstring srcDll = g_appDir + L"\\WeTypeSkinHook.dll";
        wchar_t rtName[128] = {};
        wsprintfW(rtName, L"\\WeTypeSkinHook_rt_%u.dll", GetTickCount());
        std::wstring rtDll = g_appDir + rtName;
        if (!CopyFileW(srcDll.c_str(), rtDll.c_str(), FALSE)) {
            rtDll = srcDll;
        }
        g_hHookDll = LoadLibraryW(rtDll.c_str());
        if (!g_hHookDll) {
            if (outMsg) *outMsg = L"未能加载 WeTypeSkinHook.dll: " + srcDll;
            return false;
        }
        g_pHookProc = reinterpret_cast<HOOKPROC>(GetProcAddress(g_hHookDll, "WeTypeSkinCallWndProc"));
        if (!g_pHookProc) {
            if (outMsg) *outMsg = L"WeTypeSkinHook.dll 缺少导出函数 WeTypeSkinCallWndProc";
            return false;
        }
    }

    HWND targetHwnd = nullptr;
    DWORD tid = 0, pid = 0;
    if (!FindWeTypeRendererThread(targetHwnd, tid, pid)) {
        if (g_hInstalledHook) {
            UnhookWindowsHookEx(g_hInstalledHook);
            g_hInstalledHook = nullptr;
            g_hookedThreadId = 0;
            g_hookedPid = 0;
        }
        if (outMsg) *outMsg = L"等待微信输入法渲染进程 (wetype_renderer.exe) 启动（敲击任意拼音即可唤醒）...";
        return false;
    }

    if (g_hInstalledHook && g_hookedThreadId == tid) {
        // Trigger immediate config sync on target thread
        DWORD_PTR dummy = 0;
        SendMessageTimeoutW(targetHwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 150, &dummy);
        if (outMsg) {
            wchar_t buf[256];
            wsprintfW(buf, L"已挂载 wetype_renderer.exe (PID: %u, UI Thread: %u) — 异形皮肤实时生效中", pid, tid);
            *outMsg = buf;
        }
        return true;
    }

    if (g_hInstalledHook) {
        UnhookWindowsHookEx(g_hInstalledHook);
        g_hInstalledHook = nullptr;
    }

    g_hInstalledHook = SetWindowsHookExW(WH_CALLWNDPROC, g_pHookProc, g_hHookDll, tid);
    if (!g_hInstalledHook) {
        if (outMsg) {
            wchar_t buf[256];
            wsprintfW(buf, L"SetWindowsHookExW 挂载失败 (Error=%u, PID=%u)", GetLastError(), pid);
            *outMsg = buf;
        }
        return false;
    }

    g_hookedThreadId = tid;
    g_hookedPid = pid;
    DWORD_PTR dummy = 0;
    SendMessageTimeoutW(targetHwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 200, &dummy);

    if (outMsg) {
        wchar_t buf[256];
        wsprintfW(buf, L"成功挂载 wetype_renderer.exe (PID: %u, Thread: %u)", pid, tid);
        *outMsg = buf;
    }
    return true;
}

void DetachHookFromRenderer() {
    if (g_pSharedCfg) {
        g_pSharedCfg->enabled = 0;
        g_pSharedCfg->generation = ++g_generation;
        SaveDiskConfig(g_appDir, false, g_currentSsfPath, g_generation);
    }
    if (g_hReloadEvent) SetEvent(g_hReloadEvent);

    HWND targetHwnd = nullptr;
    DWORD tid = 0, pid = 0;
    if (FindWeTypeRendererThread(targetHwnd, tid, pid) && targetHwnd) {
        DWORD_PTR dummy = 0;
        SendMessageTimeoutW(targetHwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 150, &dummy);
        InvalidateRect(targetHwnd, nullptr, FALSE);
    }
    if (g_hInstalledHook) {
        UnhookWindowsHookEx(g_hInstalledHook);
        g_hInstalledHook = nullptr;
        g_hookedThreadId = 0;
        g_hookedPid = 0;
    }
}

void BroadcastSkinApply(bool enable, const std::wstring& ssfPath) {
    ++g_generation;
    SaveDiskConfig(g_appDir, enable, ssfPath, g_generation);
    if (g_pSharedCfg) {
        g_pSharedCfg->enabled = enable ? 1 : 0;
        wcsncpy_s(g_pSharedCfg->ssf_path, ssfPath.c_str(), _TRUNCATE);
        MemoryBarrier();
        g_pSharedCfg->generation = g_generation;
    }
    if (g_hReloadEvent) SetEvent(g_hReloadEvent);

    std::wstring status;
    if (enable) {
        AttachHookToRenderer(&status);
    } else {
        DetachHookFromRenderer();
        status = L"已恢复微信输入法原生候选框外观";
    }
    if (g_hwndStatus) SetWindowTextW(g_hwndStatus, status.c_str());
}

void LoadPreviewSkinFile(const std::wstring& path) {
    std::wstring err;
    SsfSkin skin;
    if (LoadSsfSkin(path, skin, &err)) {
        g_currentSsfPath = path;
        g_previewSkin = std::move(skin);
        g_hasPreviewSkin = true;
        std::wstring info = L"已解析皮肤：「" + g_previewSkin.skinName + L"」 作者：" +
                            (g_previewSkin.skinAuthor.empty() ? L"未知" : g_previewSkin.skinAuthor) +
                            L" | 字体：" + g_previewSkin.fontCh;
        if (g_hwndStatus) SetWindowTextW(g_hwndStatus, info.c_str());
    } else {
        g_hasPreviewSkin = false;
        if (g_hwndStatus) SetWindowTextW(g_hwndStatus, (L"解析失败: " + err).c_str());
    }
    if (g_hwndPreview) InvalidateRect(g_hwndPreview, nullptr, FALSE);
}

void ScanSkinsFolder() {
    g_skinFiles.clear();
    if (g_hwndCombo) SendMessageW(g_hwndCombo, CB_RESETCONTENT, 0, 0);

    auto scanDir = [&](const std::wstring& dir) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((dir + L"\\*.ssf").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    std::wstring full = dir + L"\\" + fd.cFileName;
                    g_skinFiles.push_back(full);
                    if (g_hwndCombo) SendMessageW(g_hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(fd.cFileName));
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    };

    scanDir(g_appDir + L"\\skins");
    scanDir(g_appDir + L"\\..\\skins");

    if (!g_skinFiles.empty()) {
        if (g_hwndCombo) SendMessageW(g_hwndCombo, CB_SETCURSEL, 0, 0);
        LoadPreviewSkinFile(g_skinFiles[0]);
    }
}

void PaintSkinPreview(HWND hwnd) {
    PAINTSTRUCT ps{};
    BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    uint32_t w = std::max<LONG>(1, rc.right - rc.left);
    uint32_t h = std::max<LONG>(1, rc.bottom - rc.top);

    if (!g_d2dFactory) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2dFactory);
    }
    if (!g_dwFactory) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(&g_dwFactory));
    }
    if (g_d2dFactory && !g_previewRT) {
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.dpiX = 96.0f;
        rtProps.dpiY = 96.0f;
        g_d2dFactory->CreateHwndRenderTarget(
            rtProps,
            D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h)),
            &g_previewRT);
    }

    if (g_previewRT) {
        g_previewRT->Resize(D2D1::SizeU(w, h));
        g_previewRT->BeginDraw();
        g_previewRT->Clear(D2D1::ColorF(0.95f, 0.96f, 0.98f, 1.0f));

        // Checkerboard subtle grid to highlight irregular alpha transparency
        ID2D1SolidColorBrush* gridBrush = nullptr;
        g_previewRT->CreateSolidColorBrush(D2D1::ColorF(0.90f, 0.92f, 0.95f, 1.0f), &gridBrush);
        if (gridBrush) {
            for (uint32_t y = 0; y < h; y += 16) {
                for (uint32_t x = ((y / 16) % 2) * 16; x < w; x += 32) {
                    g_previewRT->FillRectangle(D2D1::RectF(float(x), float(y), float(x + 16), float(y + 16)), gridBrush);
                }
            }
            gridBrush->Release();
        }

        if (g_hasPreviewSkin && g_dwFactory) {
            const SkinScheme* sc = g_previewSkin.BestHorizontalScheme();
            if (sc && !sc->isSplit && sc->pic.Valid()) {
                IDWriteTextFormat* fmt = nullptr;
                g_dwFactory->CreateTextFormat(
                    g_previewSkin.fontCh.c_str(), nullptr,
                    DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    static_cast<float>(g_previewSkin.fontSize), L"zh-CN", &fmt);

                std::wstring pyStr = L"xin'lv'gong'ming";
                std::wstring c1 = L"1 心律共鸣";
                std::wstring cRest = L"   2 微信   3 输入法   4 异形皮肤";
                float c1W = g_previewSkin.fontSize * 5.2f;
                float candSampleW = 340.0f;
                if (fmt) {
                    IDWriteTextLayout* tl1 = nullptr;
                    IDWriteTextLayout* tlAll = nullptr;
                    std::wstring fullCand = c1 + cRest;
                    if (SUCCEEDED(g_dwFactory->CreateTextLayout(c1.c_str(), UINT32(c1.size()), fmt, 2000.0f, 100.0f, &tl1)) && tl1) {
                        DWRITE_TEXT_METRICS m1{};
                        tl1->GetMetrics(&m1);
                        c1W = m1.widthIncludingTrailingWhitespace;
                        tl1->Release();
                    }
                    if (SUCCEEDED(g_dwFactory->CreateTextLayout(fullCand.c_str(), UINT32(fullCand.size()), fmt, 2000.0f, 100.0f, &tlAll)) && tlAll) {
                        DWRITE_TEXT_METRICS mAll{};
                        tlAll->GetMetrics(&mAll);
                        candSampleW = mAll.widthIncludingTrailingWhitespace + 12.0f;
                        tlAll->Release();
                    }
                }

                uint32_t skinW = std::max<uint32_t>(sc->pic.width,
                    static_cast<uint32_t>(std::ceil(sc->zhongwenMarge.left + candSampleW + sc->zhongwenMarge.right)));
                float pyH = g_previewSkin.fontSize * 1.22f;
                float zwTop = sc->pinyinMarge.top + pyH + sc->pinyinMarge.bottom + sc->zhongwenMarge.top;
                uint32_t skinH = std::max<uint32_t>(sc->pic.height,
                    static_cast<uint32_t>(std::ceil(zwTop + pyH + sc->zhongwenMarge.bottom)));

                std::vector<uint8_t> bgra;
                RenderNineSliceBGRA(sc->pic, sc->layoutH, sc->layoutV, 1.0f, skinW, skinH, bgra);

                float fitScale = std::min({1.0f, (w - 24.0f) / skinW, (h - 24.0f) / skinH});
                float ox = (w - skinW * fitScale) * 0.5f;
                float oy = (h - skinH * fitScale) * 0.5f;

                ID2D1Bitmap* bmp = nullptr;
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
                if (SUCCEEDED(g_previewRT->CreateBitmap(D2D1::SizeU(skinW, skinH), bgra.data(), skinW * 4, &bp, &bmp)) && bmp) {
                    g_previewRT->SetTransform(D2D1::Matrix3x2F::Scale(fitScale, fitScale) * D2D1::Matrix3x2F::Translation(ox, oy));
                    g_previewRT->DrawBitmap(bmp, D2D1::RectF(0, 0, float(skinW), float(skinH)));

                    ID2D1SolidColorBrush* bPy = nullptr;
                    ID2D1SolidColorBrush* bFirst = nullptr;
                    ID2D1SolidColorBrush* bNorm = nullptr;
                    g_previewRT->CreateSolidColorBrush(g_previewSkin.pinyinColor, &bPy);
                    g_previewRT->CreateSolidColorBrush(g_previewSkin.zhongwenFirstColor, &bFirst);
                    g_previewRT->CreateSolidColorBrush(g_previewSkin.zhongwenColor, &bNorm);

                    if (fmt && bPy && bFirst && bNorm) {
                        g_previewRT->DrawTextW(pyStr.c_str(), UINT32(pyStr.size()), fmt,
                            D2D1::RectF(float(sc->pinyinMarge.left), float(sc->pinyinMarge.top), float(skinW), float(skinH)), bPy);

                        float cx = float(sc->zhongwenMarge.left);
                        g_previewRT->DrawTextW(c1.c_str(), UINT32(c1.size()), fmt,
                            D2D1::RectF(cx, zwTop, float(skinW), float(skinH)), bFirst);
                        g_previewRT->DrawTextW(cRest.c_str(), UINT32(cRest.size()), fmt,
                            D2D1::RectF(cx + c1W, zwTop, float(skinW), float(skinH)), bNorm);
                    }
                    if (bNorm) bNorm->Release();
                    if (bFirst) bFirst->Release();
                    if (bPy) bPy->Release();
                    g_previewRT->SetTransform(D2D1::Matrix3x2F::Identity());
                    bmp->Release();
                }
                if (fmt) fmt->Release();
            }
        }

        if (g_previewRT->EndDraw() == D2DERR_RECREATE_TARGET) {
            g_previewRT->Release();
            g_previewRT = nullptr;
        }
    }
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK PreviewSubWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT) {
        PaintSkinPreview(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        DragAcceptFiles(hwnd, TRUE);
        g_uiFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

        HWND hLbl = CreateWindowExW(0, L"STATIC", L"选择或拖入搜狗皮肤 (.ssf)：",
                                    WS_CHILD | WS_VISIBLE, 18, 18, 200, 24, hwnd, nullptr, g_hInst, nullptr);
        g_hwndCombo = CreateWindowExW(0, L"COMBOBOX", L"",
                                      WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                                      215, 14, 330, 240, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CMB_SKINS)), g_hInst, nullptr);
        HWND hBrowse = CreateWindowExW(0, L"BUTTON", L"浏览 .ssf...",
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       555, 13, 105, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_BROWSE)), g_hInst, nullptr);

        WNDCLASSEXW pwc{};
        pwc.cbSize = sizeof(pwc);
        pwc.lpfnWndProc = PreviewSubWndProc;
        pwc.hInstance = g_hInst;
        pwc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        pwc.lpszClassName = L"WeTypeSkinPreviewCanvas";
        RegisterClassExW(&pwc);

        g_hwndPreview = CreateWindowExW(WS_EX_CLIENTEDGE, L"WeTypeSkinPreviewCanvas", L"",
                                        WS_CHILD | WS_VISIBLE, 18, 54, 642, 356, hwnd, nullptr, g_hInst, nullptr);

        HWND hApply = CreateWindowExW(0, L"BUTTON", L"启用 / 热切换当前皮肤",
                                      WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                      18, 422, 210, 36, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_APPLY)), g_hInst, nullptr);
        HWND hDisable = CreateWindowExW(0, L"BUTTON", L"恢复微信输入法原生外观",
                                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                        240, 422, 190, 36, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_DISABLE)), g_hInst, nullptr);

        g_hwndStatus = CreateWindowExW(0, L"STATIC", L"就绪：可点击「启用 / 热切换当前皮肤」实时接管候选框渲染",
                                       WS_CHILD | WS_VISIBLE, 18, 468, 642, 24, hwnd, nullptr, g_hInst, nullptr);

        for (HWND c : {hLbl, g_hwndCombo, hBrowse, hApply, hDisable, g_hwndStatus}) {
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
        }

        ScanSkinsFolder();
        SetTimer(hwnd, IDT_WATCHDOG, 600, nullptr);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (id == IDC_CMB_SKINS && code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(g_hwndCombo, CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel < static_cast<int>(g_skinFiles.size())) {
                LoadPreviewSkinFile(g_skinFiles[sel]);
            }
        } else if (id == IDC_BTN_BROWSE) {
            wchar_t fileBuf[MAX_PATH * 2] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFilter = L"搜狗输入法皮肤 (*.ssf)\0*.ssf\0所有文件 (*.*)\0*.*\0";
            ofn.lpstrFile = fileBuf;
            ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                g_skinFiles.push_back(fileBuf);
                std::wstring base = PathFindFileNameW(fileBuf);
                int idx = static_cast<int>(SendMessageW(g_hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(base.c_str())));
                SendMessageW(g_hwndCombo, CB_SETCURSEL, idx, 0);
                LoadPreviewSkinFile(fileBuf);
            }
        } else if (id == IDC_BTN_APPLY) {
            if (g_hasPreviewSkin && !g_currentSsfPath.empty()) {
                BroadcastSkinApply(true, g_currentSsfPath);
            }
        } else if (id == IDC_BTN_DISABLE) {
            BroadcastSkinApply(false, L"");
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP hDrop = reinterpret_cast<HDROP>(wParam);
        wchar_t dropped[MAX_PATH * 2] = {};
        if (DragQueryFileW(hDrop, 0, dropped, static_cast<UINT>(std::size(dropped))) > 0) {
            g_skinFiles.push_back(dropped);
            std::wstring base = PathFindFileNameW(dropped);
            int idx = static_cast<int>(SendMessageW(g_hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(base.c_str())));
            SendMessageW(g_hwndCombo, CB_SETCURSEL, idx, 0);
            LoadPreviewSkinFile(dropped);
            if (g_hasPreviewSkin) {
                BroadcastSkinApply(true, dropped);
            }
        }
        DragFinish(hDrop);
        return 0;
    }
    case WM_TIMER: {
        if (wParam == IDT_WATCHDOG && g_pSharedCfg && g_pSharedCfg->enabled) {
            std::wstring msg;
            AttachHookToRenderer(&msg);
            if (g_hwndStatus && !msg.empty()) SetWindowTextW(g_hwndStatus, msg.c_str());
        }
        return 0;
    }
    case WM_DESTROY: {
        KillTimer(hwnd, IDT_WATCHDOG);
        DetachHookFromRenderer();
        if (g_previewRT) { g_previewRT->Release(); g_previewRT = nullptr; }
        if (g_dwFactory) { g_dwFactory->Release(); g_dwFactory = nullptr; }
        if (g_d2dFactory) { g_d2dFactory->Release(); g_d2dFactory = nullptr; }
        if (g_uiFont) { DeleteObject(g_uiFont); g_uiFont = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    g_hInst = hInstance;
    g_appDir = GetModuleDir(nullptr);
    InitSharedIpc();

    // Headless CLI support: WeTypeSkinMgr.exe --verify <path.ssf>
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && wcscmp(argv[1], L"--verify") == 0) {
        SsfSkin s;
        std::wstring err;
        bool ok = LoadSsfSkin(argv[2], s, &err);
        LocalFree(argv);
        CoUninitialize();
        return ok ? 0 : 2;
    }
    if (argv) LocalFree(argv);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WeTypeSkinMgrMainWnd";
    RegisterClassExW(&wc);

    g_hwndMain = CreateWindowExW(
        0, wc.lpszClassName,
        L"微信输入法 .ssf 异形皮肤引擎 (WeType 3.0 Direct2D 接管)",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 695, 540,
        nullptr, nullptr, hInstance, nullptr);

    ShowWindow(g_hwndMain, nCmdShow);
    UpdateWindow(g_hwndMain);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_pSharedCfg) UnmapViewOfFile(g_pSharedCfg);
    if (g_hSharedMap) CloseHandle(g_hSharedMap);
    if (g_hReloadEvent) CloseHandle(g_hReloadEvent);
    if (g_hHookDll) FreeLibrary(g_hHookDll);
    CoUninitialize();
    return 0;
}
