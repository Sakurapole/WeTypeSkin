#include "hook/skin_background.h"
#include <wrl/client.h>
#include <iostream>

using namespace wetype_skin;

namespace {

SkinImage Pattern() {
    SkinImage image{4, 3};
    for (uint8_t i = 1; i <= 12; ++i) {
        image.pixels.insert(image.pixels.end(), {i, 0, 0, 255});
    }
    return image;
}

bool CheckBackground(ID2D1DCRenderTarget* target, HDC dc, uint8_t* bits) {
    SkinScheme scheme;
    scheme.pic = Pattern();
    scheme.layoutH = {1, 1, 1};
    scheme.layoutV = {0, 1, 1};
    BackgroundLayout layout{&scheme, 1, 1.0f, 8, 5};
    SkinBackground cache;
    auto paint = [&] { cache.Paint(layout, target, dc, bits); };
    const auto pixel = [&](int x, int y) { return bits[(y * 8 + x) * 4]; };
    paint();
    const auto check = [&](int x, int y, int expected) {
        const int actual = pixel(x, y);
        if (actual == expected) return true;
        std::cerr << "[FAIL] pixel " << x << ',' << y << " expected " << expected << " got " << actual << '\n';
        return false;
    };
    if (!check(0, 0, 1) || !check(7, 4, 12) || !check(3, 1, 6) || !check(4, 1, 7)) return false;

    // Text on the output cannot contaminate the cached background. A reload at
    // the same address and dimensions must pick up new source pixels.
    bits[0] = 255;
    scheme.pic.pixels[0] = 42;
    paint();
    if (!check(0, 0, 1)) return false;
    ++layout.generation;
    paint();
    if (!check(0, 0, 42)) return false;
    layout.scale = 2;
    scheme.pic.pixels[0] = 17;
    paint();
    if (!check(0, 0, 17)) return false;

    SkinScheme split;
    split.isSplit = true;
    split.pinyinPic = Pattern();
    split.zhongwenPic = Pattern();
    for (size_t i = 0; i < split.zhongwenPic.pixels.size(); i += 4) split.zhongwenPic.pixels[i] = 99;
    layout.scheme = &split;
    layout.scale = 1;
    layout.pinyinHeight = 3;
    layout.pinyinWidth = 4;
    paint();
    if (!check(0, 0, 1) || !check(4, 0, 0) || !check(0, 3, 99)) return false;
    layout.pinyinWidth = 6;
    paint();
    if (!pixel(4, 0) || !check(6, 0, 0)) return false;
    layout.pinyinHeight = 2;
    paint();
    return check(0, 2, 99);
}

} // namespace

int wmain() {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1DCRenderTarget> target;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
        FAILED(factory->CreateDCRenderTarget(&props, target.GetAddressOf()))) return 1;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 8;
    info.bmiHeader.biHeight = -5;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(nullptr);
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dc || !bitmap || !bits) return 1;
    auto previous = SelectObject(dc, bitmap);
    const bool fallback = CheckBackground(nullptr, dc, static_cast<uint8_t*>(bits));
    const bool d2d = CheckBackground(target.Get(), dc, static_cast<uint8_t*>(bits));
    target.Reset();
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    if (!fallback || !d2d) {
        std::cerr << "[FAIL] background cache: software=" << fallback << " Direct2D=" << d2d << '\n';
        return 1;
    }
    return 0;
}
