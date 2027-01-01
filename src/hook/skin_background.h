#pragma once

#include "ssf/ssf_parser.h"

namespace wetype_skin {

struct BackgroundLayout {
    const SkinScheme* scheme;
    uint32_t generation;
    float scale;
    uint32_t width;
    uint32_t height;
    uint32_t pinyinWidth = 0;
    uint32_t pinyinHeight = 0;

    bool operator==(const BackgroundLayout&) const = default;
};

// Only static pixels belong here. Text and the blinking caret are drawn on the
// destination DIB after the background has been saved.
class SkinBackground {
public:
    void Paint(const BackgroundLayout& layout, ID2D1DCRenderTarget* target,
               HDC dc, uint8_t* destination);

private:
    BackgroundLayout cached_{};
    std::vector<uint8_t> pixels_;
};

} // namespace wetype_skin
