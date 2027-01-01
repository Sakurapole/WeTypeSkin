#include "hook/skin_background.h"
#include <wrl/client.h>
#include <cmath>
#include <cstring>

namespace wetype_skin {
namespace {

struct Axis {
    uint32_t source[4];
    float destination[4];
    bool tile;
};

Axis SplitAxis(uint32_t length, uint32_t output, const NineSliceRule& rule, float scale) {
    const auto first = static_cast<uint32_t>(rule.first);
    const auto last = static_cast<uint32_t>(rule.second);
    const float left = std::round(first * scale);
    const float right = output - std::round(last * scale);
    if (first >= length || last >= length - first || left >= right) {
        return {{0, 0, length, length}, {0, 0, float(output), float(output)}, false};
    }
    return {{0, first, length - last, length}, {0, left, right, float(output)}, rule.mode == 1};
}

struct Layer {
    const SkinImage& image;
    const NineSliceRule& horizontal;
    const NineSliceRule& vertical;
    uint32_t top, width, height;
};

bool DrawLayer(ID2D1DCRenderTarget* target, const Layer& layer, float scale) {
    using Microsoft::WRL::ComPtr;
    const auto& image = layer.image;
    const auto x = SplitAxis(image.width, layer.width, layer.horizontal, scale);
    const auto y = SplitAxis(image.height, layer.height, layer.vertical, scale);
    const auto properties = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    // Wrapping the middle slice also handles 1-pixel repeating patterns in a
    // single draw, independent of the output size. Clamp all other edges.
    for (int row = 0; row < 3; ++row) {
        const auto h = y.source[row + 1] - y.source[row];
        if (!h) continue;
        for (int col = 0; col < 3; ++col) {
            const auto w = x.source[col + 1] - x.source[col];
            if (!w) continue;
            const auto rect = D2D1::RectF(x.destination[col], layer.top + y.destination[row],
                                          x.destination[col + 1], layer.top + y.destination[row + 1]);
            const auto* start = image.pixels.data() + (size_t(y.source[row]) * image.width + x.source[col]) * 4;
            ComPtr<ID2D1Bitmap> bitmap;
            if (FAILED(target->CreateBitmap(D2D1::SizeU(w, h), start, image.width * 4,
                                            properties, bitmap.GetAddressOf()))) return false;
            const bool wrapX = col == 1 && x.tile;
            const bool wrapY = row == 1 && y.tile;
            if (!wrapX && !wrapY) {
                target->DrawBitmap(bitmap.Get(), rect);
                continue;
            }
            ComPtr<ID2D1BitmapBrush> brush;
            if (FAILED(target->CreateBitmapBrush(bitmap.Get(), brush.GetAddressOf()))) return false;
            if (wrapX) brush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
            if (wrapY) brush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
            brush->SetTransform(D2D1::Matrix3x2F::Scale(wrapX ? scale : (rect.right - rect.left) / w,
                                                       wrapY ? scale : (rect.bottom - rect.top) / h) *
                                D2D1::Matrix3x2F::Translation(rect.left, rect.top));
            target->FillRectangle(rect, brush.Get());
        }
    }
    return true;
}

} // namespace

void SkinBackground::Paint(const BackgroundLayout& layout, ID2D1DCRenderTarget* target,
                           HDC dc, uint8_t* destination) {
    if (cached_ == layout) {
        std::memcpy(destination, pixels_.data(), pixels_.size());
        return;
    }
    const auto& scheme = *layout.scheme;
    const auto paintLayers = [&](auto paint) {
        if (!scheme.isSplit) {
            return paint(Layer{scheme.pic, scheme.layoutH, scheme.layoutV, 0, layout.width, layout.height});
        }
        const auto top = layout.pinyinHeight;
        if (top && layout.pinyinWidth && scheme.pinyinPic.Valid() &&
            !paint(Layer{scheme.pinyinPic, scheme.pinyinLayoutH, scheme.pinyinLayoutV,
                         0, layout.pinyinWidth, top})) return false;
        return top == layout.height ||
               paint(Layer{scheme.zhongwenPic, scheme.zhongwenLayoutH, scheme.zhongwenLayoutV,
                           top, layout.width, layout.height - top});
    };

    const RECT rect{0, 0, static_cast<LONG>(layout.width), static_cast<LONG>(layout.height)};
    bool rendered = false;
    if (target && SUCCEEDED(target->BindDC(dc, &rect))) {
        target->SetDpi(96, 96);
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        const bool ok = paintLayers([&](const Layer& layer) {
            return DrawLayer(target, layer, layout.scale);
        });
        rendered = SUCCEEDED(target->EndDraw()) && ok;
    }

    const size_t bytes = size_t(layout.width) * layout.height * 4;
    if (rendered) {
        GdiFlush();
        pixels_.assign(destination, destination + bytes);
    } else {
        // Preserve the existing software renderer for unavailable devices.
        pixels_.assign(bytes, 0);
        std::vector<uint8_t> part;
        paintLayers([&](const Layer& layer) {
            RenderNineSliceBGRA(layer.image, layer.horizontal, layer.vertical,
                                layout.scale, layer.width, layer.height, part);
            for (uint32_t row = 0; row < layer.height; ++row) {
                std::memcpy(pixels_.data() + size_t(layer.top + row) * layout.width * 4,
                            part.data() + size_t(row) * layer.width * 4, layer.width * 4);
            }
            return true;
        });
        std::memcpy(destination, pixels_.data(), bytes);
    }
    cached_ = layout;
}

} // namespace wetype_skin
