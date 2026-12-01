#pragma once

#include "ssf/ssf_parser.h"
#include <algorithm>
#include <cstdint>

namespace wetype_skin {

struct PreviewCanvasSize {
    uint32_t width = 0;
    uint32_t height = 0;
};

inline PreviewCanvasSize ComputePreviewCanvasSize(const SkinImage& image,
                                                  uint32_t max_width,
                                                  uint32_t max_height) {
    if (!image.Valid() || max_width == 0 || max_height == 0) return {};
    const double width_scale = static_cast<double>(max_width) / image.width;
    const double height_scale = static_cast<double>(max_height) / image.height;
    const double scale = std::min(width_scale, height_scale);
    return {
        std::max<uint32_t>(1, static_cast<uint32_t>(image.width * scale + 0.5)),
        std::max<uint32_t>(1, static_cast<uint32_t>(image.height * scale + 0.5)),
    };
}

inline bool BuildSkinPreviewImage(const SsfSkin& skin, SkinImage& output,
                                  uint32_t target_width = 0,
                                  uint32_t target_height = 0) {
    const SkinScheme* scheme = skin.BestHorizontalScheme();
    if (!scheme) return false;

    const uint32_t font_size = static_cast<uint32_t>(std::clamp(skin.fontSize, 10, 42));
    const uint32_t py_height = static_cast<uint32_t>(font_size * 1.22f + 0.5f);
    const uint32_t candidate_width = font_size * 7;

    if (!scheme->isSplit) {
        if (!scheme->pic.Valid()) return false;
        const uint32_t natural_width = std::max(scheme->pic.width,
            static_cast<uint32_t>(std::max(0, scheme->pinyinMarge.left +
                scheme->pinyinMarge.right)) + candidate_width);
        const uint32_t natural_height = std::max(scheme->pic.height,
            static_cast<uint32_t>(std::max(0, scheme->pinyinMarge.top +
                scheme->pinyinMarge.bottom + scheme->zhongwenMarge.top +
                scheme->zhongwenMarge.bottom)) + py_height * 2);
        const uint32_t width = target_width ? std::max(target_width, natural_width) : natural_width;
        const uint32_t height = target_height ? std::max(target_height, natural_height) : natural_height;
        if (width > 4096 || height > 4096) return false;
        output.width = width;
        output.height = height;
        RenderNineSliceBGRA(scheme->pic, scheme->layoutH, scheme->layoutV,
                            1.0f, width, height, output.pixels);
        return output.Valid();
    }

    if (!scheme->zhongwenPic.Valid()) return false;
    const uint32_t left_right = static_cast<uint32_t>(std::max({
        0, scheme->pinyinMarge.left + scheme->pinyinMarge.right,
        scheme->zhongwenMarge.left + scheme->zhongwenMarge.right}));
    const uint32_t natural_width = std::max({scheme->zhongwenPic.width,
        scheme->pinyinPic.Valid() ? scheme->pinyinPic.width : 0u,
        left_right + candidate_width});
    const uint32_t py_box_height = scheme->pinyinPic.Valid()
        ? std::max(scheme->pinyinPic.height,
                   static_cast<uint32_t>(std::max(0, scheme->pinyinMarge.top +
                       scheme->pinyinMarge.bottom)) + py_height)
        : 0u;
    const uint32_t zh_box_height = std::max(scheme->zhongwenPic.height,
        static_cast<uint32_t>(std::max(0, scheme->zhongwenMarge.top +
            scheme->zhongwenMarge.bottom)) + py_height);
    const uint32_t natural_height = py_box_height + zh_box_height;
    const uint32_t width = target_width ? std::max(target_width, natural_width) : natural_width;
    const uint32_t height = target_height ? std::max(target_height, natural_height) : natural_height;
    if (width == 0 || height == 0 || width > 4096 || height > 4096) return false;
    const uint32_t rendered_zh_height = height - py_box_height;

    output.width = width;
    output.height = height;
    output.pixels.assign(static_cast<size_t>(width) * height * 4, 0);
    std::vector<uint8_t> layer;
    if (py_box_height > 0) {
        RenderNineSliceBGRA(scheme->pinyinPic, scheme->pinyinLayoutH,
                            scheme->pinyinLayoutV, 1.0f, width, py_box_height, layer);
        for (uint32_t y = 0; y < py_box_height; ++y) {
            std::copy_n(layer.data() + static_cast<size_t>(y) * width * 4,
                        static_cast<size_t>(width) * 4,
                        output.pixels.data() + static_cast<size_t>(y) * width * 4);
        }
    }
    RenderNineSliceBGRA(scheme->zhongwenPic, scheme->zhongwenLayoutH,
                        scheme->zhongwenLayoutV, 1.0f, width, rendered_zh_height, layer);
    for (uint32_t y = 0; y < rendered_zh_height; ++y) {
        std::copy_n(layer.data() + static_cast<size_t>(y) * width * 4,
                    static_cast<size_t>(width) * 4,
                    output.pixels.data() + static_cast<size_t>(py_box_height + y) * width * 4);
    }
    return output.Valid();
}

} // namespace wetype_skin
