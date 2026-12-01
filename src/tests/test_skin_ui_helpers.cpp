#include "manager/skin_library.h"
#include "manager/preview_utils.h"
#include "ssf/ssf_parser.h"
#include <iostream>
#include <vector>

int wmain() {
    using namespace wetype_skin;

    std::vector<std::wstring> paths;
    if (!AddUniqueSkinPath(paths, L"C:/skins/demo.ssf") ||
        AddUniqueSkinPath(paths, L"c:/SKINS/DEMO.SSF") ||
        paths.size() != 1) {
        std::wcerr << L"[FAIL] skin paths were not deduplicated case-insensitively\n";
        return 1;
    }

    SkinImage image;
    image.width = 600;
    image.height = 326;
    image.pixels.resize(static_cast<size_t>(image.width) * image.height * 4);
    const PreviewCanvasSize size = ComputePreviewCanvasSize(image, 720, 190);
    if (size.width != 350 || size.height != 190) {
        std::wcerr << L"[FAIL] preview canvas size is not bounded proportionally\n";
        return 1;
    }

    SsfSkin split_skin;
    split_skin.fontSize = 18;
    split_skin.schemeH2.valid = true;
    split_skin.schemeH2.isSplit = true;
    split_skin.schemeH2.pinyinPic.width = 100;
    split_skin.schemeH2.pinyinPic.height = 24;
    split_skin.schemeH2.pinyinPic.pixels.assign(100 * 24 * 4, 0x40);
    split_skin.schemeH2.zhongwenPic.width = 120;
    split_skin.schemeH2.zhongwenPic.height = 32;
    split_skin.schemeH2.zhongwenPic.pixels.assign(120 * 32 * 4, 0x80);
    SkinImage composed;
    if (!BuildSkinPreviewImage(split_skin, composed) || composed.height <= 32 ||
        composed.pixels[0] != 0x40 ||
        composed.pixels[static_cast<size_t>(composed.width) * 24 * 4] != 0x80) {
        std::wcerr << L"[FAIL] split pinyin/Chinese skin preview was not composed\n";
        return 1;
    }

    SkinImage wide_preview;
    if (!BuildSkinPreviewImage(split_skin, wide_preview, 840, 220) ||
        wide_preview.width != 840 || wide_preview.height != 220) {
        std::wcerr << L"[FAIL] preview did not use the requested wide canvas\n";
        return 1;
    }

    std::wcout << L"[PASS] skin library and preview helper tests\n";
    return 0;
}
