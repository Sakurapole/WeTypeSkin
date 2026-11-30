#include "ssf/zlib_tiny.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace wetype_skin {
namespace {

struct BitReader {
    const uint8_t* data;
    size_t size;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool EnsureBits(int n) {
        while (bitCount < n) {
            if (bytePos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
            bitCount += 8;
        }
        return true;
    }

    uint32_t PeekBits(int n) {
        return bitBuf & ((1u << n) - 1u);
    }

    void DropBits(int n) {
        bitBuf >>= n;
        bitCount -= n;
    }

    bool ReadBits(int n, uint32_t& out) {
        if (n == 0) { out = 0; return true; }
        if (!EnsureBits(n)) return false;
        out = PeekBits(n);
        DropBits(n);
        return true;
    }

    void AlignToByte() {
        int drop = bitCount & 7;
        DropBits(drop);
    }

    bool ReadAlignedBytes(uint8_t* dst, size_t count) {
        AlignToByte();
        while (bitCount > 0 && count > 0) {
            *dst++ = static_cast<uint8_t>(bitBuf & 0xFF);
            bitBuf >>= 8;
            bitCount -= 8;
            --count;
        }
        if (bytePos + count > size) return false;
        if (count > 0) {
            std::memcpy(dst, data + bytePos, count);
            bytePos += count;
        }
        return true;
    }
};

struct HuffmanTree {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> counts{};
    std::vector<uint16_t> symbols;

    bool Build(const uint8_t* lengths, int numSyms) {
        counts.fill(0);
        int total = 0;
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            if (lengths[i] > 0) {
                counts[lengths[i]]++;
                total++;
            }
        }
        symbols.assign(numSyms, 0);
        if (total == 0) return true;

        std::array<int, kMaxBits + 1> offsets{};
        int sum = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            offsets[b] = sum;
            sum += counts[b];
        }
        for (int i = 0; i < numSyms; ++i) {
            int len = lengths[i];
            if (len > 0) {
                symbols[offsets[len]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    bool Decode(BitReader& br, int& outSym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int count = counts[len];
            if (code - count < first) {
                outSym = symbols[index + (code - first)];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

} // namespace

bool InflateRaw(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) {
    static constexpr int kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static constexpr int kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
        3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static constexpr int kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
        257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static constexpr int kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
        7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static constexpr int kCodeLenOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    BitReader br{src, srcLen};
    uint32_t bfinal = 0;

    do {
        uint32_t btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) return false;

        if (btype == 0) {
            uint8_t hdr[4] = {};
            if (!br.ReadAlignedBytes(hdr, 4)) return false;
            uint16_t len  = static_cast<uint16_t>(hdr[0] | (hdr[1] << 8));
            uint16_t nlen = static_cast<uint16_t>(hdr[2] | (hdr[3] << 8));
            if (static_cast<uint16_t>(~nlen) != len) return false;
            size_t oldSz = out.size();
            out.resize(oldSz + len);
            if (!br.ReadAlignedBytes(out.data() + oldSz, len)) return false;
        } else if (btype == 1 || btype == 2) {
            HuffmanTree litLenTree, distTree;
            if (btype == 1) {
                uint8_t litLens[288];
                for (int i = 0; i <= 143; ++i) litLens[i] = 8;
                for (int i = 144; i <= 255; ++i) litLens[i] = 9;
                for (int i = 256; i <= 279; ++i) litLens[i] = 7;
                for (int i = 280; i <= 287; ++i) litLens[i] = 8;
                uint8_t distLens[32];
                std::fill(std::begin(distLens), std::end(distLens), 5);
                if (!litLenTree.Build(litLens, 288) || !distTree.Build(distLens, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.ReadBits(5, hlit) || !br.ReadBits(5, hdist) || !br.ReadBits(4, hclen)) return false;
                hlit += 257;
                hdist += 1;
                hclen += 4;
                if (hlit > 286 || hdist > 30) return false;

                uint8_t codeLengths[19] = {};
                for (uint32_t i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!br.ReadBits(3, v)) return false;
                    codeLengths[kCodeLenOrder[i]] = static_cast<uint8_t>(v);
                }
                HuffmanTree codeTree;
                if (!codeTree.Build(codeLengths, 19)) return false;

                std::vector<uint8_t> allLens(hlit + hdist, 0);
                uint32_t idx = 0;
                while (idx < hlit + hdist) {
                    int sym = 0;
                    if (!codeTree.Decode(br, sym)) return false;
                    if (sym < 16) {
                        allLens[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        uint32_t rep = 0;
                        if (!br.ReadBits(2, rep)) return false;
                        rep += 3;
                        uint8_t prev = allLens[idx - 1];
                        if (idx + rep > allLens.size()) return false;
                        for (uint32_t r = 0; r < rep; ++r) allLens[idx++] = prev;
                    } else if (sym == 17) {
                        uint32_t rep = 0;
                        if (!br.ReadBits(3, rep)) return false;
                        rep += 3;
                        if (idx + rep > allLens.size()) return false;
                        idx += rep;
                    } else if (sym == 18) {
                        uint32_t rep = 0;
                        if (!br.ReadBits(7, rep)) return false;
                        rep += 11;
                        if (idx + rep > allLens.size()) return false;
                        idx += rep;
                    } else {
                        return false;
                    }
                }
                if (!litLenTree.Build(allLens.data(), static_cast<int>(hlit)) ||
                    !distTree.Build(allLens.data() + hlit, static_cast<int>(hdist))) {
                    return false;
                }
            }

            while (true) {
                int sym = 0;
                if (!litLenTree.Decode(br, sym)) return false;
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int lenIdx = sym - 257;
                    if (lenIdx < 0 || lenIdx >= 29) return false;
                    uint32_t extraLen = 0;
                    if (!br.ReadBits(kLenExtra[lenIdx], extraLen)) return false;
                    size_t matchLen = static_cast<size_t>(kLenBase[lenIdx] + extraLen);

                    int distSym = 0;
                    if (!distTree.Decode(br, distSym) || distSym < 0 || distSym >= 30) return false;
                    uint32_t extraDist = 0;
                    if (!br.ReadBits(kDistExtra[distSym], extraDist)) return false;
                    size_t matchDist = static_cast<size_t>(kDistBase[distSym] + extraDist);

                    if (matchDist > out.size()) return false;
                    size_t startPos = out.size() - matchDist;
                    out.reserve(out.size() + matchLen);
                    for (size_t k = 0; k < matchLen; ++k) {
                        out.push_back(out[startPos + k]);
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    return true;
}

bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) {
    if (srcLen < 6) return false;
    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0F) != 8) return false;
    if (((static_cast<uint16_t>(cmf) << 8) + flg) % 31 != 0) return false;
    size_t offset = (flg & 0x20) ? 6 : 2;
    if (offset >= srcLen) return false;
    return InflateRaw(src + offset, srcLen - offset, out);
}

static std::wstring DecodeZipFilename(const uint8_t* bytes, uint16_t len, bool isUtf8) {
    if (len == 0) return {};
    UINT cp = isUtf8 ? CP_UTF8 : 936; // Sogou ZIP entries without UTF-8 flag use GBK (CP936)
    int wlen = MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(bytes), len, nullptr, 0);
    if (wlen <= 0) {
        wlen = MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<const char*>(bytes), len, nullptr, 0);
        cp = CP_ACP;
    }
    std::wstring res(wlen, L'\0');
    MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(bytes), len, res.data(), wlen);
    // Keep basename lowercase for skin.ini lookup
    auto slash = res.find_last_of(L"\\/");
    if (slash != std::wstring::npos) res = res.substr(slash + 1);
    std::transform(res.begin(), res.end(), res.begin(), ::towlower);
    return res;
}

bool ExtractZipFromMemory(
    const uint8_t* zipData,
    size_t zipLen,
    std::unordered_map<std::wstring, std::vector<uint8_t>>& outFiles)
{
    if (zipLen < 22) return false;
    // Locate End of Central Directory (EOCD: 0x06054b50)
    size_t maxComment = std::min<size_t>(zipLen - 22, 65535);
    size_t eocdPos = std::string::npos;
    for (size_t back = 0; back <= maxComment; ++back) {
        size_t pos = zipLen - 22 - back;
        if (zipData[pos] == 0x50 && zipData[pos + 1] == 0x4B &&
            zipData[pos + 2] == 0x05 && zipData[pos + 3] == 0x06) {
            eocdPos = pos;
            break;
        }
    }
    if (eocdPos == std::string::npos) return false;

    uint16_t totalEntries = 0;
    uint32_t cdSize = 0, cdOffset = 0;
    std::memcpy(&totalEntries, zipData + eocdPos + 10, 2);
    std::memcpy(&cdSize, zipData + eocdPos + 12, 4);
    std::memcpy(&cdOffset, zipData + eocdPos + 16, 4);

    if (static_cast<size_t>(cdOffset) + cdSize > zipLen) return false;

    size_t pos = cdOffset;
    for (uint16_t i = 0; i < totalEntries && pos + 46 <= zipLen; ++i) {
        uint32_t sig = 0;
        std::memcpy(&sig, zipData + pos, 4);
        if (sig != 0x02014B50) break;

        uint16_t flags = 0, method = 0, nameLen = 0, extraLen = 0, commentLen = 0;
        uint32_t compSize = 0, uncompSize = 0, localHdrOff = 0;
        std::memcpy(&flags, zipData + pos + 8, 2);
        std::memcpy(&method, zipData + pos + 10, 2);
        std::memcpy(&compSize, zipData + pos + 20, 4);
        std::memcpy(&uncompSize, zipData + pos + 24, 4);
        std::memcpy(&nameLen, zipData + pos + 28, 2);
        std::memcpy(&extraLen, zipData + pos + 30, 2);
        std::memcpy(&commentLen, zipData + pos + 32, 2);
        std::memcpy(&localHdrOff, zipData + pos + 42, 4);

        if (pos + 46 + nameLen > zipLen) break;
        bool isUtf8 = (flags & (1u << 11)) != 0;
        std::wstring fname = DecodeZipFilename(zipData + pos + 46, nameLen, isUtf8);
        pos += 46 + nameLen + extraLen + commentLen;

        if (fname.empty() || uncompSize == 0 && compSize == 0) continue;
        if (static_cast<size_t>(localHdrOff) + 30 > zipLen) continue;

        uint32_t lsig = 0;
        uint16_t lnameLen = 0, lextraLen = 0;
        std::memcpy(&lsig, zipData + localHdrOff, 4);
        if (lsig != 0x04034B50) continue;
        std::memcpy(&lnameLen, zipData + localHdrOff + 26, 2);
        std::memcpy(&lextraLen, zipData + localHdrOff + 28, 2);

        size_t dataOff = static_cast<size_t>(localHdrOff) + 30 + lnameLen + lextraLen;
        if (dataOff + compSize > zipLen) continue;

        std::vector<uint8_t> content;
        if (method == 0) {
            content.assign(zipData + dataOff, zipData + dataOff + compSize);
            outFiles[fname] = std::move(content);
        } else if (method == 8) {
            content.reserve(uncompSize);
            if (InflateRaw(zipData + dataOff, compSize, content)) {
                outFiles[fname] = std::move(content);
            }
        }
    }
    return !outFiles.empty();
}

} // namespace wetype_skin
