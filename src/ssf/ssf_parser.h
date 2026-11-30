#pragma once
#include <windows.h>
#include <d2d1.h>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>

namespace wetype_skin {

struct SkinImage {
    uint32_t width = 0;
    uint32_t height = 0;
    // 32-bit premultiplied BGRA (D2D1_ALPHA_MODE_PREMULTIPLIED, DXGI_FORMAT_B8G8R8A8_UNORM)
    std::vector<uint8_t> pixels;

    bool Valid() const { return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4; }
};

struct NineSliceRule {
    int mode = 0;   // 0 = stretch, 1 = tile
    int first = 0;  // left (horizontal) or top (vertical)
    int second = 0; // right (horizontal) or bottom (vertical)
};

struct SkinMargins {
    int top = 0;
    int bottom = 0;
    int left = 0;
    int right = 0;
};

struct SkinScheme {
    bool valid = false;
    bool isSplit = false; // false = single image (H1/V1), true = split pinyin_pic + zhongwen_pic (H2/V2)

    std::wstring picName;
    SkinImage pic;
    NineSliceRule layoutH;
    NineSliceRule layoutV;

    // Split mode (H2 / V2)
    std::wstring pinyinPicName;
    SkinImage pinyinPic;
    NineSliceRule pinyinLayoutH;
    NineSliceRule pinyinLayoutV;

    std::wstring zhongwenPicName;
    SkinImage zhongwenPic;
    NineSliceRule zhongwenLayoutH;
    NineSliceRule zhongwenLayoutV;

    SkinMargins pinyinMarge;
    SkinMargins zhongwenMarge;
    int anchorX = 0;
    int anchorY = 0;

    bool hasSeparator = false;
    D2D1_COLOR_F separatorColor = {0.8f, 0.8f, 0.8f, 1.0f};
};

struct SsfSkin {
    std::wstring sourcePath;
    std::wstring skinName;
    std::wstring skinVersion;
    std::wstring skinAuthor;
    std::wstring skinInfo;

    // [Display]
    int fontSize = 16;
    std::wstring fontCh = L"Microsoft YaHei";
    std::wstring fontEn = L"Segoe UI";
    D2D1_COLOR_F pinyinColor        = {0.20f, 0.20f, 0.20f, 1.0f};
    D2D1_COLOR_F zhongwenFirstColor = {0.14f, 0.78f, 0.57f, 1.0f};
    D2D1_COLOR_F zhongwenColor      = {0.15f, 0.15f, 0.15f, 1.0f};
    D2D1_COLOR_F compHintColor      = {0.50f, 0.50f, 0.50f, 1.0f};

    SkinScheme schemeH1; // Horizontal single-image (primary irregular skin scheme)
    SkinScheme schemeH2; // Horizontal split-image fallback
    SkinScheme schemeV1; // Vertical single-image
    SkinScheme schemeV2; // Vertical split-image fallback

    const SkinScheme* BestHorizontalScheme() const {
        if (schemeH1.valid && schemeH1.pic.Valid()) return &schemeH1;
        if (schemeH2.valid && schemeH2.zhongwenPic.Valid()) return &schemeH2;
        return nullptr;
    }

    const SkinScheme* BestVerticalScheme() const {
        if (schemeV1.valid && schemeV1.pic.Valid()) return &schemeV1;
        if (schemeV2.valid && schemeV2.zhongwenPic.Valid()) return &schemeV2;
        return BestHorizontalScheme();
    }
};

// Load a Sogou .ssf file (encrypted Skin\x03, plain ZIP .ssf, or directory containing skin.ini)
bool LoadSsfSkin(const std::wstring& path, SsfSkin& outSkin, std::wstring* outError = nullptr);

// Software/CPU high-quality 9-slice renderer onto a 32-bit premultiplied BGRA target canvas
void RenderNineSliceBGRA(
    const SkinImage& src,
    const NineSliceRule& ruleH,
    const NineSliceRule& ruleV,
    float scale,
    uint32_t dstW,
    uint32_t dstH,
    std::vector<uint8_t>& outPixels);

} // namespace wetype_skin
