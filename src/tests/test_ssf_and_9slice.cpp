#include "ssf/ssf_parser.h"
#include "ssf/zlib_tiny.h"
#include "hook/wetype_proto_parser.h"
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <cstdio>
#include <cmath>
#include <iostream>
#include <vector>

using namespace wetype_skin;

static bool SaveBgraAsPng(const std::wstring& outPath, uint32_t w, uint32_t h, const uint8_t* bgraPremul) {
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))) {
        return false;
    }
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;

    if (SUCCEEDED(fac->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(w, h)))
    {
        // Un-premultiply for standard straight-alpha PNG output
        std::vector<uint8_t> straight(static_cast<size_t>(w) * h * 4);
        for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
            uint8_t b = bgraPremul[i * 4 + 0];
            uint8_t g = bgraPremul[i * 4 + 1];
            uint8_t r = bgraPremul[i * 4 + 2];
            uint8_t a = bgraPremul[i * 4 + 3];
            if (a > 0) {
                b = static_cast<uint8_t>(std::min<uint32_t>(255, (uint32_t(b) * 255 + a / 2) / a));
                g = static_cast<uint8_t>(std::min<uint32_t>(255, (uint32_t(g) * 255 + a / 2) / a));
                r = static_cast<uint8_t>(std::min<uint32_t>(255, (uint32_t(r) * 255 + a / 2) / a));
            }
            straight[i * 4 + 0] = b;
            straight[i * 4 + 1] = g;
            straight[i * 4 + 2] = r;
            straight[i * 4 + 3] = a;
        }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WritePixels(h, w * 4, static_cast<UINT>(straight.size()), straight.data())) &&
            SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    fac->Release();
    return ok;
}

static bool RenderSimulatedCandidatePng(
    const SsfSkin& skin,
    const std::wstring& pinyinText,
    const std::wstring& firstCand,
    const std::wstring& restCands,
    float candContentW,
    const std::wstring& outPngPath)
{
    const SkinScheme* sc = skin.BestHorizontalScheme();
    if (!sc || !sc->pic.Valid()) return false;

    float pl = static_cast<float>(sc->pinyinMarge.left);
    float pr = static_cast<float>(sc->pinyinMarge.right);
    float pt = static_cast<float>(sc->pinyinMarge.top);
    float pb = static_cast<float>(sc->pinyinMarge.bottom);
    float zl = static_cast<float>(sc->zhongwenMarge.left);
    float zr = static_cast<float>(sc->zhongwenMarge.right);
    float zt = static_cast<float>(sc->zhongwenMarge.top);
    float zb = static_cast<float>(sc->zhongwenMarge.bottom);

    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw));

    IDWriteTextFormat* fmt = nullptr;
    dw->CreateTextFormat(skin.fontCh.c_str(), nullptr,
                         DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                         static_cast<float>(skin.fontSize), L"zh-CN", &fmt);

    // Measure exact DirectWrite width of full candidate row & pinyin row
    std::wstring fullCand = firstCand + restCands;
    IDWriteTextLayout* fullLayout = nullptr;
    dw->CreateTextLayout(fullCand.c_str(), static_cast<UINT32>(fullCand.size()), fmt, 3000.0f, 100.0f, &fullLayout);
    DWRITE_TEXT_METRICS fullTm{};
    fullLayout->GetMetrics(&fullTm);
    fullLayout->Release();
    candContentW = std::max(candContentW, fullTm.widthIncludingTrailingWhitespace + 12.0f);

    IDWriteTextLayout* pyLayout = nullptr;
    dw->CreateTextLayout(pinyinText.c_str(), static_cast<UINT32>(pinyinText.size()), fmt, 3000.0f, 100.0f, &pyLayout);
    DWRITE_TEXT_METRICS pyTm{};
    pyLayout->GetMetrics(&pyTm);
    pyLayout->Release();

    float pyH = skin.fontSize * 1.22f;
    float zwTop = pt + pyH + pb + zt;

    uint32_t skinW = static_cast<uint32_t>(std::ceil(std::max({
        static_cast<float>(sc->pic.width),
        pl + pyTm.widthIncludingTrailingWhitespace + pr,
        zl + candContentW + zr
    })));
    uint32_t skinH = static_cast<uint32_t>(std::ceil(std::max<float>(static_cast<float>(sc->pic.height), zwTop + pyH + zb)));

    std::vector<uint8_t> sliced;
    RenderNineSliceBGRA(sc->pic, sc->layoutH, sc->layoutV, 1.0f, skinW, skinH, sliced);

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(skinW);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(skinH);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = nullptr;
    HBITMAP hbmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
    HGDIOBJ oldObj = SelectObject(memDc, hbmp);
    std::memcpy(pvBits, sliced.data(), sliced.size());

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ID2D1DCRenderTarget* rt = nullptr;
    d2d->CreateDCRenderTarget(&props, &rt);

    RECT subRc{0, 0, static_cast<LONG>(skinW), static_cast<LONG>(skinH)};
    rt->BindDC(memDc, &subRc);
    rt->BeginDraw();

    ID2D1SolidColorBrush* bPy = nullptr;
    ID2D1SolidColorBrush* bFirst = nullptr;
    ID2D1SolidColorBrush* bNorm = nullptr;
    rt->CreateSolidColorBrush(skin.pinyinColor, &bPy);
    rt->CreateSolidColorBrush(skin.zhongwenFirstColor, &bFirst);
    rt->CreateSolidColorBrush(skin.zhongwenColor, &bNorm);

    // Draw Pinyin at (pl, pt)
    rt->DrawTextW(pinyinText.c_str(), static_cast<UINT32>(pinyinText.size()), fmt,
                  D2D1::RectF(pl, pt, float(skinW), float(skinH)), bPy);

    // Measure firstCand exact width using IDWriteTextLayout
    IDWriteTextLayout* firstLayout = nullptr;
    dw->CreateTextLayout(firstCand.c_str(), static_cast<UINT32>(firstCand.size()), fmt, 1000.0f, 100.0f, &firstLayout);
    DWRITE_TEXT_METRICS tm{};
    firstLayout->GetMetrics(&tm);

    rt->DrawTextLayout(D2D1::Point2F(zl, zwTop), firstLayout, bFirst);
    rt->DrawTextW(restCands.c_str(), static_cast<UINT32>(restCands.size()), fmt,
                  D2D1::RectF(zl + tm.widthIncludingTrailingWhitespace, zwTop, float(skinW), float(skinH)), bNorm);

    firstLayout->Release();
    bNorm->Release();
    bFirst->Release();
    bPy->Release();
    fmt->Release();
    rt->EndDraw();

    bool saved = SaveBgraAsPng(outPngPath, skinW, skinH, static_cast<const uint8_t*>(pvBits));

    rt->Release();
    dw->Release();
    d2d->Release();
    SelectObject(memDc, oldObj);
    DeleteObject(hbmp);
    DeleteDC(memDc);
    return saved;
}

int wmain(int argc, wchar_t* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    if (argc < 3) {
        std::printf("Usage: test_ssf_and_9slice.exe <skin.ssf> <out_dir>\n");
        return 1;
    }

    SsfSkin skin;
    std::wstring err;
    if (!LoadSsfSkin(argv[1], skin, &err)) {
        std::fwprintf(stderr, L"[FAIL] LoadSsfSkin error: %ls\n", err.c_str());
        return 1;
    }

    auto toHex = [](const D2D1_COLOR_F& c) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                      int(std::round(c.r * 255)), int(std::round(c.g * 255)), int(std::round(c.b * 255)));
        return std::string(buf);
    };

    int u8NameLen = WideCharToMultiByte(CP_UTF8, 0, skin.skinName.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string u8Name(u8NameLen > 0 ? u8NameLen - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, skin.skinName.c_str(), -1, u8Name.data(), u8NameLen, nullptr, nullptr);

    std::printf("[PASS] Loaded SSF Skin: %s (font_size=%d)\n", u8Name.c_str(), skin.fontSize);
    std::printf("  Colors: pinyin=%s, first=%s, normal=%s\n",
                toHex(skin.pinyinColor).c_str(),
                toHex(skin.zhongwenFirstColor).c_str(),
                toHex(skin.zhongwenColor).c_str());

    if (!skin.schemeH1.valid) {
        std::fprintf(stderr, "[FAIL] Scheme_H1 invalid\n");
        return 1;
    }
    std::printf("  Scheme_H1 pic: %ux%u, H=(%d,%d,%d), V=(%d,%d,%d)\n",
                skin.schemeH1.pic.width, skin.schemeH1.pic.height,
                skin.schemeH1.layoutH.mode, skin.schemeH1.layoutH.first, skin.schemeH1.layoutH.second,
                skin.schemeH1.layoutV.mode, skin.schemeH1.layoutV.first, skin.schemeH1.layoutV.second);

    // Also test RFC 1950 Zlib inflate self-test vector ("hello wetype ssf" compressed with zlib)
    const uint8_t zTest[] = {
        0x78, 0x9c, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0x28, 0x4f,
        0x2d, 0xa9, 0x2c, 0x48, 0x55, 0x28, 0x2e, 0x4e, 0x03, 0x00,
        0x36, 0xfb, 0x05, 0xff
    };
    std::vector<uint8_t> zOut;
    if (!InflateZlib(zTest, sizeof(zTest), zOut) ||
        std::string(reinterpret_cast<char*>(zOut.data()), zOut.size()) != "hello wetype ssf") {
        std::fprintf(stderr, "[FAIL] Zlib RFC1950 self-test failed\n");
        return 1;
    }
    std::printf("[PASS] Zlib RFC1950 inflate self-test OK\n");

    // Verify Protobuf IPC parser on both CommandBase(CommandV1->RendererDetail.pending_text)
    // and RespBase(RespBodyV1->Detail->PendingList)
    {
        // RendererDetail: field 2 = CandidateList { 1: CandidateWord { 1: "显示" }, 2: focused_index=0 }, field 38 (0xB2 0x02) = "xian'shi"
        const uint8_t rendererDetail[] = {
            0x12, 0x0A, 0x0A, 0x06, 0xE6, 0x98, 0xBE, 0xE7, 0xA4, 0xBA, 0x10, 0x00,
            0xB2, 0x02, 0x08, 'x','i','a','n','\'','s','h','i'
        };
        // CommandV1: field 3 (0x1A) = rendererDetail
        std::vector<uint8_t> cmdV1 = {0x1A, static_cast<uint8_t>(sizeof(rendererDetail))};
        cmdV1.insert(cmdV1.end(), std::begin(rendererDetail), std::end(rendererDetail));
        // CommandBase: field 1 (0x08) = 1, field 2 (0x12) = cmdV1
        std::vector<uint8_t> cmdBase = {0x08, 0x01, 0x12, static_cast<uint8_t>(cmdV1.size())};
        cmdBase.insert(cmdBase.end(), cmdV1.begin(), cmdV1.end());

        ParsedWeTypeIpcState st1{};
        if (!ParseWeTypeIpcBuffer(cmdBase.data(), cmdBase.size(), st1) ||
            !st1.hasPinyin || st1.pinyinText != L"xian'shi" || st1.focusedIndex != 0) {
            std::fprintf(stderr, "[FAIL] Protobuf CommandV1 pending_text self-test failed\n");
            return 1;
        }

        // RespBodyV1.Detail: field 3 (0x1A) = PendingList { 1: PendingWord {1:1, 7:"xian"}, 1: PendingWord {1:6}, 1: PendingWord {1:1, 7:"shi"} }
        const uint8_t respDetail[] = {
            0x12, 0x0A, 0x0A, 0x06, 0xE6, 0x98, 0xBE, 0xE7, 0xA4, 0xBA, 0x10, 0x02,
            0x1A, 0x17,
              0x0A, 0x08, 0x08, 0x01, 0x3A, 0x04, 'x','i','a','n',
              0x0A, 0x02, 0x08, 0x06,
              0x0A, 0x07, 0x08, 0x01, 0x3A, 0x03, 's','h','i'
        };
        std::vector<uint8_t> respV1 = {0x08, 0x64, 0x12, static_cast<uint8_t>(sizeof(respDetail))};
        respV1.insert(respV1.end(), std::begin(respDetail), std::end(respDetail));
        std::vector<uint8_t> respBase = {0x08, 0x02, 0x12, static_cast<uint8_t>(respV1.size())};
        respBase.insert(respBase.end(), respV1.begin(), respV1.end());

        ParsedWeTypeIpcState st2{};
        if (!ParseWeTypeIpcBuffer(respBase.data(), respBase.size(), st2) ||
            !st2.hasPinyin || st2.pinyinText != L"xian'shi" || st2.focusedIndex != 2) {
            std::fprintf(stderr, "[FAIL] Protobuf RespBodyV1 PendingList self-test failed\n");
            return 1;
        }
        std::printf("[PASS] Protobuf IPC Pinyin & FocusedIndex parser self-test OK\n");
    }

    std::wstring outDir = argv[2];
    CreateDirectoryW(outDir.c_str(), nullptr);
    std::wstring shortPng = outDir + L"\\preview_short_600.png";
    std::wstring longPng  = outDir + L"\\preview_stretched_820.png";

    if (!RenderSimulatedCandidatePng(skin, L"ni'hao", L"1 你好", L"   2 拟好   3 泥好", 210.0f, shortPng) ||
        !RenderSimulatedCandidatePng(skin, L"xin'lv'gong'ming'ce'shi", L"1 心律共鸣",
                                     L"   2 微信输入法   3 异形皮肤   4 九宫格拉伸   5 洛天依", 460.0f, longPng)) {
        std::fprintf(stderr, "[FAIL] Failed to render simulated candidate PNGs\n");
        return 1;
    }
    std::printf("[PASS] Rendered simulated candidate PNGs:\n  - preview_short_600.png\n  - preview_stretched_820.png\n");

    CoUninitialize();
    return 0;
}
