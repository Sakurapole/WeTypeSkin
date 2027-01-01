#include "ssf/ssf_parser.h"
#include "ssf/zlib_tiny.h"
#include <bcrypt.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace wetype_skin {
namespace {

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (128LL * 1024 * 1024)) {
        CloseHandle(hFile);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD readBytes = 0;
    BOOL ok = ReadFile(hFile, out.data(), static_cast<DWORD>(out.size()), &readBytes, nullptr);
    CloseHandle(hFile);
    return ok && readBytes == out.size();
}

// Decrypt Sogou .ssf ('Skin\x03\x00\x00\x00' + AES-128-CBC + Zlib)
bool DecryptSogouSsfPayload(const uint8_t* ct, size_t ctLen, std::vector<uint8_t>& outDecompressed) {
    static const uint8_t kKey[16] = {
        0x52,0x36,0x46,0x1A,0xD3,0x85,0xC3,0xB8,
        0x94,0x02,0xA9,0x16,0x09,0xE8,0x7E,0x28
    };
    static const uint8_t kIv[16] = {
        0xE0,0x70,0xAD,0x35,0xD0,0x90,0xAA,0x03,
        0x8A,0x51,0xFD,0x05,0xDF,0x8C,0x5D,0x0F
    };

    size_t alignedLen = (ctLen / 16) * 16;
    if (alignedLen < 16) return false;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;

    NTSTATUS st = BCryptSetProperty(
        hAlg, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
        sizeof(BCRYPT_CHAIN_MODE_CBC), 0);

    struct KeyBlob {
        BCRYPT_KEY_DATA_BLOB_HEADER hdr;
        uint8_t key[16];
    } blob{};
    blob.hdr.dwMagic = BCRYPT_KEY_DATA_BLOB_MAGIC;
    blob.hdr.dwVersion = BCRYPT_KEY_DATA_BLOB_VERSION1;
    blob.hdr.cbKeyData = 16;
    std::memcpy(blob.key, kKey, 16);

    if (st == 0) {
        st = BCryptImportKey(hAlg, nullptr, BCRYPT_KEY_DATA_BLOB, &hKey,
                             nullptr, 0, reinterpret_cast<PUCHAR>(&blob), sizeof(blob), 0);
    }

    std::vector<uint8_t> decrypted(alignedLen);
    uint8_t ivCopy[16];
    std::memcpy(ivCopy, kIv, 16);
    ULONG cbResult = 0;
    if (st == 0) {
        st = BCryptDecrypt(hKey, const_cast<PUCHAR>(ct), static_cast<ULONG>(alignedLen),
                           nullptr, ivCopy, 16, decrypted.data(), static_cast<ULONG>(alignedLen),
                           &cbResult, 0);
    }
    if (hKey) BCryptDestroyKey(hKey);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0 || cbResult < 8) return false;

    uint32_t zSize = 0;
    std::memcpy(&zSize, decrypted.data(), 4);
    size_t zOff = 4;
    if (zSize == 0 || zOff + zSize > cbResult) {
        zSize = static_cast<uint32_t>(cbResult - zOff);
    }
    return InflateZlib(decrypted.data() + zOff, zSize, outDecompressed);
}

bool ExtractSogouChunkArchive(
    const uint8_t* buf,
    size_t len,
    std::unordered_map<std::wstring, std::vector<uint8_t>>& outFiles)
{
    if (len < 8) return false;
    uint32_t totalSz = 0, idxSz = 0;
    std::memcpy(&totalSz, buf, 4);
    std::memcpy(&idxSz, buf + 4, 4);
    if (idxSz == 0 || (idxSz % 4) != 0 || 8 + static_cast<size_t>(idxSz) > len) return false;

    uint32_t numFiles = idxSz / 4;
    for (uint32_t i = 0; i < numFiles; ++i) {
        uint32_t off = 0;
        std::memcpy(&off, buf + 8 + i * 4, 4);
        if (static_cast<size_t>(off) + 4 > len) continue;

        uint32_t nameByteLen = 0;
        std::memcpy(&nameByteLen, buf + off, 4);
        if (nameByteLen == 0 || (nameByteLen % 2) != 0 || static_cast<size_t>(off) + 4 + nameByteLen + 4 > len) continue;

        // A packed filename can start at an odd offset. Copy to aligned UTF-16 storage.
        std::wstring fname(nameByteLen / sizeof(wchar_t), L'\0');
        std::memcpy(fname.data(), buf + off + 4, nameByteLen);
        auto slash = fname.find_last_of(L"\\/");
        if (slash != std::wstring::npos) fname = fname.substr(slash + 1);
        std::transform(fname.begin(), fname.end(), fname.begin(), ::towlower);

        size_t contentOff = static_cast<size_t>(off) + 4 + nameByteLen;
        uint32_t contentLen = 0;
        std::memcpy(&contentLen, buf + contentOff, 4);
        if (contentOff + 4 + contentLen > len) continue;

        outFiles[fname].assign(buf + contentOff + 4, buf + contentOff + 4 + contentLen);
    }
    return !outFiles.empty();
}

std::wstring DecodeTextAuto(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return {};
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2);
    }
    // Heuristic: UTF-16LE without BOM (alternating 0x00 bytes on ASCII '[', '=')
    if (bytes.size() >= 4 && bytes[1] == 0x00 && (bytes[0] == '[' || bytes[0] == ';')) {
        return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data()), bytes.size() / 2);
    }
    size_t off = 0;
    bool utf8Bom = (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF);
    if (utf8Bom) off = 3;

    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                   reinterpret_cast<const char*>(bytes.data() + off),
                                   static_cast<int>(bytes.size() - off), nullptr, 0);
    UINT cp = CP_UTF8;
    if (wlen <= 0) {
        cp = 936; // GBK / GB18030
        wlen = MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(bytes.data()),
                                   static_cast<int>(bytes.size()), nullptr, 0);
        off = 0;
    }
    if (wlen <= 0) return {};
    std::wstring out(wlen, L'\0');
    MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(bytes.data() + off),
                        static_cast<int>(bytes.size() - off), out.data(), wlen);
    return out;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace(s[a])) ++a;
    while (b > a && std::iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

std::vector<int> ParseIntList(const std::wstring& val) {
    std::vector<int> res;
    std::wstringstream ss(val);
    std::wstring item;
    while (std::getline(ss, item, L',')) {
        item = Trim(item);
        if (!item.empty()) {
            try { res.push_back(std::stoi(item, nullptr, 0)); }
            catch (...) { res.push_back(0); }
        }
    }
    return res;
}

// Sogou skin.ini stores colors in Win32 COLORREF (0x00BBGGRR)
D2D1_COLOR_F ParseSogouColorRef(const std::wstring& val, D2D1_COLOR_F fallback) {
    std::wstring s = Trim(val);
    if (s.empty()) return fallback;
    try {
        uint32_t c = 0;
        if (s[0] == L'#') {
            // #RRGGBB
            c = std::stoul(s.substr(1), nullptr, 16);
            float r = ((c >> 16) & 0xFF) / 255.0f;
            float g = ((c >> 8) & 0xFF) / 255.0f;
            float b = (c & 0xFF) / 255.0f;
            return {r, g, b, 1.0f};
        }
        c = std::stoul(s, nullptr, 0);
        float r = (c & 0xFF) / 255.0f;
        float g = ((c >> 8) & 0xFF) / 255.0f;
        float b = ((c >> 16) & 0xFF) / 255.0f;
        return {r, g, b, 1.0f};
    } catch (...) {
        return fallback;
    }
}

NineSliceRule ParseNineSlice(const std::wstring& val) {
    NineSliceRule r{};
    auto nums = ParseIntList(val);
    if (nums.size() >= 3) {
        r.mode = nums[0];
        r.first = std::max(0, nums[1]);
        r.second = std::max(0, nums[2]);
    }
    return r;
}

SkinMargins ParseMargins(const std::wstring& val) {
    SkinMargins m{};
    auto nums = ParseIntList(val);
    if (nums.size() >= 4) {
        m.top = nums[0];
        m.bottom = nums[1];
        m.left = nums[2];
        m.right = nums[3];
    }
    return m;
}

bool DecodeWicImageFromMemory(IWICImagingFactory* pFactory, const std::vector<uint8_t>& raw,
                              const std::wstring& extHint, SkinImage& outImg)
{
    if (!pFactory || raw.size() < 8) return false;
    IWICStream* pStream = nullptr;
    if (FAILED(pFactory->CreateStream(&pStream))) return false;
    HRESULT hr = pStream->InitializeFromMemory(const_cast<BYTE*>(raw.data()), static_cast<DWORD>(raw.size()));
    IWICBitmapDecoder* pDecoder = nullptr;
    if (SUCCEEDED(hr)) {
        hr = pFactory->CreateDecoderFromStream(pStream, nullptr, WICDecodeMetadataCacheOnDemand, &pDecoder);
    }
    IWICBitmapFrameDecode* pFrame = nullptr;
    if (SUCCEEDED(hr)) {
        hr = pDecoder->GetFrame(0, &pFrame);
    }
    UINT w = 0, h = 0;
    if (SUCCEEDED(hr)) {
        hr = pFrame->GetSize(&w, &h);
    }

    WICPixelFormatGUID srcFmt{};
    if (SUCCEEDED(hr)) pFrame->GetPixelFormat(&srcFmt);
    bool is24Bmp = (extHint.find(L".bmp") != std::wstring::npos) &&
                   (raw.size() >= 30 && raw[0] == 'B' && raw[1] == 'M' && raw[28] == 24);

    IWICFormatConverter* pConv = nullptr;
    if (SUCCEEDED(hr)) hr = pFactory->CreateFormatConverter(&pConv);
    if (SUCCEEDED(hr)) {
        // Decode to straight BGRA first so we can handle 24bpp BMP magenta color-key if present, then premultiply
        hr = pConv->Initialize(pFrame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        outImg.width = w;
        outImg.height = h;
        outImg.pixels.resize(static_cast<size_t>(w) * h * 4);
        hr = pConv->CopyPixels(nullptr, w * 4, static_cast<UINT>(outImg.pixels.size()), outImg.pixels.data());
        if (SUCCEEDED(hr)) {
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                uint8_t b = outImg.pixels[i * 4 + 0];
                uint8_t g = outImg.pixels[i * 4 + 1];
                uint8_t r = outImg.pixels[i * 4 + 2];
                uint8_t a = outImg.pixels[i * 4 + 3];
                if (is24Bmp && r == 255 && g == 0 && b == 255) {
                    b = g = r = a = 0;
                } else {
                    // Premultiply for Direct2D & UpdateLayeredWindow
                    b = static_cast<uint8_t>((static_cast<uint32_t>(b) * a + 127) / 255);
                    g = static_cast<uint8_t>((static_cast<uint32_t>(g) * a + 127) / 255);
                    r = static_cast<uint8_t>((static_cast<uint32_t>(r) * a + 127) / 255);
                }
                outImg.pixels[i * 4 + 0] = b;
                outImg.pixels[i * 4 + 1] = g;
                outImg.pixels[i * 4 + 2] = r;
                outImg.pixels[i * 4 + 3] = a;
            }
        }
    }

    if (pConv) pConv->Release();
    if (pFrame) pFrame->Release();
    if (pDecoder) pDecoder->Release();
    if (pStream) pStream->Release();
    return SUCCEEDED(hr) && outImg.Valid();
}

} // namespace

bool LoadSsfSkin(const std::wstring& path, SsfSkin& outSkin, std::wstring* outError) {
    outSkin = SsfSkin{};
    outSkin.sourcePath = path;

    std::unordered_map<std::wstring, std::vector<uint8_t>> files;
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (outError) *outError = L"皮肤文件不存在: " + path;
        return false;
    }

    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((path + L"\\*").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    std::vector<uint8_t> data;
                    if (ReadWholeFile(path + L"\\" + fd.cFileName, data)) {
                        files[ToLower(fd.cFileName)] = std::move(data);
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    } else {
        std::vector<uint8_t> raw;
        if (!ReadWholeFile(path, raw) || raw.size() < 8) {
            if (outError) *outError = L"无法读取 .ssf 文件";
            return false;
        }
        if (raw[0] == 'P' && raw[1] == 'K') {
            if (!ExtractZipFromMemory(raw.data(), raw.size(), files)) {
                if (outError) *outError = L"解析 ZIP 格式 .ssf 失败";
                return false;
            }
        } else if (std::memcmp(raw.data(), "Skin", 4) == 0) {
            std::vector<uint8_t> unpacked;
            if (!DecryptSogouSsfPayload(raw.data() + 8, raw.size() - 8, unpacked)) {
                if (outError) *outError = L"解密搜狗加密 .ssf 载荷失败";
                return false;
            }
            bool ok = false;
            if (unpacked.size() >= 4 && unpacked[0] == 'P' && unpacked[1] == 'K') {
                ok = ExtractZipFromMemory(unpacked.data(), unpacked.size(), files);
            } else {
                ok = ExtractSogouChunkArchive(unpacked.data(), unpacked.size(), files);
            }
            if (!ok) {
                if (outError) *outError = L"解包搜狗 .ssf 内部归档失败";
                return false;
            }
        } else {
            if (outError) *outError = L"不支持的 .ssf 文件头格式";
            return false;
        }
    }

    auto iniIt = files.find(L"skin.ini");
    if (iniIt == files.end()) {
        for (auto& kv : files) {
            if (kv.first.size() > 4 && kv.first.substr(kv.first.size() - 4) == L".ini") {
                iniIt = files.find(kv.first);
                break;
            }
        }
    }
    if (iniIt == files.end()) {
        if (outError) *outError = L"皮肤包内未找到 skin.ini";
        return false;
    }

    std::wstring iniText = DecodeTextAuto(iniIt->second);
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> sections;
    std::wstring curSec;
    std::wstringstream ss(iniText);
    std::wstring line;
    while (std::getline(ss, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        if (line.front() == L'[' && line.back() == L']') {
            curSec = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }
        auto eq = line.find(L'=');
        if (eq != std::wstring::npos && !curSec.empty()) {
            std::wstring k = ToLower(Trim(line.substr(0, eq)));
            std::wstring v = Trim(line.substr(eq + 1));
            sections[curSec][k] = v;
        }
    }

    auto getVal = [&](const std::wstring& sec, const std::wstring& key) -> std::wstring {
        auto sit = sections.find(sec);
        if (sit == sections.end()) return {};
        auto kit = sit->second.find(key);
        return (kit == sit->second.end()) ? std::wstring{} : kit->second;
    };

    outSkin.skinName    = getVal(L"general", L"skin_name");
    outSkin.skinVersion = getVal(L"general", L"skin_version");
    outSkin.skinAuthor  = getVal(L"general", L"skin_author");
    outSkin.skinInfo    = getVal(L"general", L"skin_info");

    if (auto fs = getVal(L"display", L"font_size"); !fs.empty()) {
        try { outSkin.fontSize = std::clamp(std::stoi(fs), 10, 42); } catch (...) {}
    }
    if (auto fc = getVal(L"display", L"font_ch"); !fc.empty()) outSkin.fontCh = fc;
    if (auto fe = getVal(L"display", L"font_en"); !fe.empty()) outSkin.fontEn = fe;

    outSkin.pinyinColor        = ParseSogouColorRef(getVal(L"display", L"pinyin_color"), outSkin.pinyinColor);
    outSkin.zhongwenFirstColor = ParseSogouColorRef(getVal(L"display", L"zhongwen_first_color"), outSkin.zhongwenFirstColor);
    outSkin.zhongwenColor      = ParseSogouColorRef(getVal(L"display", L"zhongwen_color"), outSkin.zhongwenColor);
    outSkin.compHintColor      = ParseSogouColorRef(getVal(L"display", L"comphint_color"), outSkin.compHintColor);

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool needUninit = SUCCEEDED(hrCom);
    IWICImagingFactory* pWic = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pWic));

    auto loadImg = [&](std::wstring imgName, SkinImage& dst) -> bool {
        imgName = ToLower(Trim(imgName));
        if (imgName.empty()) return false;
        // Strip optional frame count suffix if any (e.g. "skin1.png,1")
        auto comma = imgName.find(L',');
        if (comma != std::wstring::npos) imgName = Trim(imgName.substr(0, comma));
        auto fit = files.find(imgName);
        if (fit == files.end()) return false;
        return DecodeWicImageFromMemory(pWic, fit->second, imgName, dst);
    };

    auto parseSingleScheme = [&](const std::wstring& secName, SkinScheme& sc) {
        if (sections.find(secName) == sections.end()) return;
        sc.isSplit = false;
        sc.picName = getVal(secName, L"pic");
        sc.layoutH = ParseNineSlice(getVal(secName, L"layout_horizontal"));
        sc.layoutV = ParseNineSlice(getVal(secName, L"layout_vertical"));
        sc.pinyinMarge = ParseMargins(getVal(secName, L"pinyin_marge"));
        sc.zhongwenMarge = ParseMargins(getVal(secName, L"zhongwen_marge"));
        if (auto anc = ParseIntList(getVal(secName, L"anchor")); anc.size() >= 2) {
            sc.anchorX = anc[0];
            sc.anchorY = anc[1];
        }
        if (auto sep = getVal(secName, L"separator"); !sep.empty()) {
            auto comma = sep.find(L',');
            sc.hasSeparator = true;
            sc.separatorColor = ParseSogouColorRef(sep.substr(0, comma), sc.separatorColor);
        }
        sc.valid = loadImg(sc.picName, sc.pic);
    };

    auto parseSplitScheme = [&](const std::wstring& secName, SkinScheme& sc) {
        if (sections.find(secName) == sections.end()) return;
        sc.isSplit = true;
        sc.pinyinPicName = getVal(secName, L"pinyin_pic");
        sc.pinyinLayoutH = ParseNineSlice(getVal(secName, L"pinyin_layout_horizontal"));
        sc.pinyinLayoutV = ParseNineSlice(getVal(secName, L"pinyin_layout_vertical"));
        sc.zhongwenPicName = getVal(secName, L"zhongwen_pic");
        sc.zhongwenLayoutH = ParseNineSlice(getVal(secName, L"zhongwen_layout_horizontal"));
        sc.zhongwenLayoutV = ParseNineSlice(getVal(secName, L"zhongwen_layout_vertical"));
        sc.pinyinMarge = ParseMargins(getVal(secName, L"pinyin_marge"));
        sc.zhongwenMarge = ParseMargins(getVal(secName, L"zhongwen_marge"));
        loadImg(sc.pinyinPicName, sc.pinyinPic);
        sc.valid = loadImg(sc.zhongwenPicName, sc.zhongwenPic);
    };

    parseSingleScheme(L"scheme_h1", outSkin.schemeH1);
    parseSplitScheme(L"scheme_h2", outSkin.schemeH2);
    parseSingleScheme(L"scheme_v1", outSkin.schemeV1);
    parseSplitScheme(L"scheme_v2", outSkin.schemeV2);

    if (pWic) pWic->Release();
    if (needUninit) CoUninitialize();

    if (!outSkin.BestHorizontalScheme() && !outSkin.BestVerticalScheme()) {
        if (outError) *outError = L"皮肤包内未找到有效的候选框贴图 (Scheme_H1/H2/V1/V2)";
        return false;
    }
    return true;
}

static inline void SampleBilinearPremul(
    const SkinImage& src, float sx, float sy, uint8_t outPx[4])
{
    sx = std::clamp(sx, 0.0f, static_cast<float>(src.width - 1));
    sy = std::clamp(sy, 0.0f, static_cast<float>(src.height - 1));
    int x0 = static_cast<int>(sx);
    int y0 = static_cast<int>(sy);
    int x1 = std::min<int>(x0 + 1, src.width - 1);
    int y1 = std::min<int>(y0 + 1, src.height - 1);
    float fx = sx - x0;
    float fy = sy - y0;

    const uint8_t* p00 = &src.pixels[(static_cast<size_t>(y0) * src.width + x0) * 4];
    const uint8_t* p10 = &src.pixels[(static_cast<size_t>(y0) * src.width + x1) * 4];
    const uint8_t* p01 = &src.pixels[(static_cast<size_t>(y1) * src.width + x0) * 4];
    const uint8_t* p11 = &src.pixels[(static_cast<size_t>(y1) * src.width + x1) * 4];

    for (int c = 0; c < 4; ++c) {
        float top = p00[c] + (p10[c] - p00[c]) * fx;
        float bot = p01[c] + (p11[c] - p01[c]) * fx;
        int val = static_cast<int>(top + (bot - top) * fy + 0.5f);
        outPx[c] = static_cast<uint8_t>(std::clamp(val, 0, 255));
    }
}

static inline float MapAxis9Slice(
    uint32_t dstPos, uint32_t dstTotal,
    uint32_t srcTotal, const NineSliceRule& rule, float scale)
{
    float sFirst  = rule.first * scale;
    float sSecond = rule.second * scale;
    if (sFirst + sSecond >= static_cast<float>(dstTotal) ||
        static_cast<uint32_t>(rule.first + rule.second) >= srcTotal) {
        return (dstTotal > 1) ? (static_cast<float>(dstPos) * (srcTotal - 1) / (dstTotal - 1)) : 0.0f;
    }

    float pos = static_cast<float>(dstPos);
    if (pos < sFirst) {
        return pos / scale;
    }
    float dstRightStart = dstTotal - sSecond;
    if (pos >= dstRightStart) {
        return (srcTotal - rule.second) + (pos - dstRightStart) / scale;
    }

    // Middle stretch or tile zone
    float midSrcLen = static_cast<float>(srcTotal - rule.first - rule.second);
    float midDstLen = dstRightStart - sFirst;
    float rel = pos - sFirst;
    if (rule.mode == 1 && midSrcLen * scale >= 1.0f) {
        // Tile mode
        float tiled = std::fmod(rel / scale, midSrcLen);
        return rule.first + tiled;
    }
    return rule.first + (midDstLen > 0.0f ? (rel * midSrcLen / midDstLen) : 0.0f);
}

void RenderNineSliceBGRA(
    const SkinImage& src,
    const NineSliceRule& ruleH,
    const NineSliceRule& ruleV,
    float scale,
    uint32_t dstW,
    uint32_t dstH,
    std::vector<uint8_t>& outPixels)
{
    outPixels.assign(static_cast<size_t>(dstW) * dstH * 4, 0);
    if (!src.Valid() || dstW == 0 || dstH == 0 || scale <= 0.01f) return;

    std::vector<float> mapX(dstW), mapY(dstH);
    for (uint32_t x = 0; x < dstW; ++x) {
        mapX[x] = MapAxis9Slice(x, dstW, src.width, ruleH, scale);
    }
    for (uint32_t y = 0; y < dstH; ++y) {
        mapY[y] = MapAxis9Slice(y, dstH, src.height, ruleV, scale);
    }

    for (uint32_t y = 0; y < dstH; ++y) {
        float sy = mapY[y];
        uint8_t* row = &outPixels[static_cast<size_t>(y) * dstW * 4];
        for (uint32_t x = 0; x < dstW; ++x) {
            SampleBilinearPremul(src, mapX[x], sy, row + x * 4);
        }
    }
}

} // namespace wetype_skin
