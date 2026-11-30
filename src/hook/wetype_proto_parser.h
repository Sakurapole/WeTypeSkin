#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace wetype_skin {

struct ParsedWeTypeIpcState {
    bool hasUpdate = false;
    bool hasPinyin = false;
    std::wstring pinyinText;
    bool hasFocusedIndex = false;
    uint32_t focusedIndex = 0;
};

namespace detail {

inline bool ReadVarint(const uint8_t* buf, size_t len, size_t& pos, uint64_t& out) {
    out = 0;
    int shift = 0;
    while (pos < len && shift < 64) {
        uint8_t b = buf[pos++];
        out |= static_cast<uint64_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) return true;
        shift += 7;
    }
    return false;
}

inline bool SkipField(const uint8_t* buf, size_t len, size_t& pos, uint32_t wireType) {
    uint64_t v = 0;
    switch (wireType) {
    case 0: // Varint
        return ReadVarint(buf, len, pos, v);
    case 1: // 64-bit
        if (pos + 8 > len) return false;
        pos += 8;
        return true;
    case 2: // Length-delimited
        if (!ReadVarint(buf, len, pos, v) || v > len - pos) return false;
        pos += static_cast<size_t>(v);
        return true;
    case 5: // 32-bit
        if (pos + 4 > len) return false;
        pos += 4;
        return true;
    default:
        return false;
    }
}

inline std::wstring Utf8ToWide(const uint8_t* s, size_t n) {
    if (n == 0) return {};
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                   reinterpret_cast<const char*>(s), static_cast<int>(n), nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring out(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(s), static_cast<int>(n), out.data(), wlen);
    return out;
}

// CandidateWordSyllable: field 3 = string syllable
inline std::wstring ParseSyllableMsg(const uint8_t* buf, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return {};
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 3 && wt == 2) {
            uint64_t slen = 0;
            if (!ReadVarint(buf, len, pos, slen) || slen > len - pos) return {};
            return Utf8ToWide(buf + pos, static_cast<size_t>(slen));
        }
        if (!SkipField(buf, len, pos, wt)) return {};
    }
    return {};
}

// CandidateWord: field 1 = value, field 5 = repeated CandidateWordSyllable
inline void ParseFirstCandidateWord(const uint8_t* buf, size_t len, std::wstring& outJoinedSyllables) {
    size_t pos = 0;
    std::vector<std::wstring> syls;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) break;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 5 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) break;
            std::wstring s = ParseSyllableMsg(buf + pos, static_cast<size_t>(mlen));
            if (!s.empty()) syls.push_back(std::move(s));
            pos += static_cast<size_t>(mlen);
        } else {
            if (!SkipField(buf, len, pos, wt)) break;
        }
    }
    if (!syls.empty()) {
        outJoinedSyllables.clear();
        for (size_t i = 0; i < syls.size(); ++i) {
            if (i > 0) outJoinedSyllables += L'\'';
            outJoinedSyllables += syls[i];
        }
    }
}

// CandidateList: field 1 = repeated CandidateWord, field 2 = uint32 focused_index
inline bool ParseCandidateList(const uint8_t* buf, size_t len, ParsedWeTypeIpcState& st, std::wstring& outFallbackSyllables) {
    size_t pos = 0;
    int candCount = 0;
    uint32_t focused = 0;
    bool sawFocused = false;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 1 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            if (candCount == 0) {
                ParseFirstCandidateWord(buf + pos, static_cast<size_t>(mlen), outFallbackSyllables);
            }
            ++candCount;
            pos += static_cast<size_t>(mlen);
        } else if (fnum == 2 && wt == 0) {
            uint64_t v = 0;
            if (!ReadVarint(buf, len, pos, v)) return false;
            focused = static_cast<uint32_t>(v);
            sawFocused = true;
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    if (candCount > 0) {
        st.hasUpdate = true;
        st.hasFocusedIndex = true;
        st.focusedIndex = sawFocused ? focused : 0;
        return true;
    }
    return false;
}

// PendingWord: field 1 = PendingInputType (6=SEPARATOR, 7=INTERNAL_CURSOR), field 2 = exact_match_text, field 6 = selected_text, field 7 = value
inline void ParsePendingWord(const uint8_t* buf, size_t len, std::wstring& accum) {
    size_t pos = 0;
    uint64_t ptype = 1;
    std::wstring exactMatch, selectedText, val;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 1 && wt == 0) {
            if (!ReadVarint(buf, len, pos, ptype)) return;
        } else if ((fnum == 2 || fnum == 6 || fnum == 7) && wt == 2) {
            uint64_t slen = 0;
            if (!ReadVarint(buf, len, pos, slen) || slen > len - pos) return;
            std::wstring s = Utf8ToWide(buf + pos, static_cast<size_t>(slen));
            if (fnum == 2) exactMatch = std::move(s);
            else if (fnum == 6) selectedText = std::move(s);
            else val = std::move(s);
            pos += static_cast<size_t>(slen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return;
        }
    }
    if (ptype == 7) return; // WXIME_PENDING_INPUT_INTERNAL_CURSOR
    if (ptype == 6) {       // WXIME_PENDING_INPUT_SEPARATOR
        accum += val.empty() ? L"'" : val;
    } else if (ptype == 0) { // WXIME_PENDING_INPUT_SELECTED_TEXT
        accum += !selectedText.empty() ? selectedText : val;
    } else {
        accum += !val.empty() ? val : exactMatch;
    }
}

// PendingList: field 1 = repeated PendingWord
inline bool ParsePendingList(const uint8_t* buf, size_t len, std::wstring& outPinyin) {
    size_t pos = 0;
    std::wstring accum;
    int count = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 1 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            ParsePendingWord(buf + pos, static_cast<size_t>(mlen), accum);
            ++count;
            pos += static_cast<size_t>(mlen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    if (count > 0 && !accum.empty()) {
        outPinyin = std::move(accum);
        return true;
    }
    return false;
}

// RendererDetail (CommandV1.field 3 or RespBodyV1.field 3):
//   field 2 = CandidateList, field 8 = bool has_pending_data, field 38 = string pending_text
inline bool ParseRendererDetail(const uint8_t* buf, size_t len, ParsedWeTypeIpcState& st) {
    size_t pos = 0;
    std::wstring pendingTxt;
    std::wstring fallbackSyl;
    bool okCand = false;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 2 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            okCand = ParseCandidateList(buf + pos, static_cast<size_t>(mlen), st, fallbackSyl) || okCand;
            pos += static_cast<size_t>(mlen);
        } else if (fnum == 38 && wt == 2) {
            uint64_t slen = 0;
            if (!ReadVarint(buf, len, pos, slen) || slen > len - pos) return false;
            pendingTxt = Utf8ToWide(buf + pos, static_cast<size_t>(slen));
            pos += static_cast<size_t>(slen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    if (!pendingTxt.empty()) {
        st.hasUpdate = true;
        st.hasPinyin = true;
        st.pinyinText = std::move(pendingTxt);
        return true;
    }
    if (okCand && !fallbackSyl.empty() && !st.hasPinyin) {
        st.hasPinyin = true;
        st.pinyinText = std::move(fallbackSyl);
    }
    return okCand;
}

// RespBodyV1.Detail (RespBodyV1.field 2):
//   field 2 = CandidateList, field 3 = PendingList
inline bool ParseRespDetail(const uint8_t* buf, size_t len, ParsedWeTypeIpcState& st) {
    size_t pos = 0;
    std::wstring pendingTxt;
    std::wstring fallbackSyl;
    bool okAny = false;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (fnum == 2 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            okAny = ParseCandidateList(buf + pos, static_cast<size_t>(mlen), st, fallbackSyl) || okAny;
            pos += static_cast<size_t>(mlen);
        } else if (fnum == 3 && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            if (ParsePendingList(buf + pos, static_cast<size_t>(mlen), pendingTxt)) {
                okAny = true;
            }
            pos += static_cast<size_t>(mlen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    if (!pendingTxt.empty()) {
        st.hasUpdate = true;
        st.hasPinyin = true;
        st.pinyinText = std::move(pendingTxt);
    } else if (okAny && !fallbackSyl.empty() && !st.hasPinyin) {
        st.hasPinyin = true;
        st.pinyinText = std::move(fallbackSyl);
    }
    return okAny;
}

// Parse inner body (either CommandV1 or RespBodyV1)
inline bool ParseInnerBodyV1(const uint8_t* buf, size_t len, ParsedWeTypeIpcState& st) {
    size_t pos = 0;
    bool matched = false;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if ((fnum == 2 || fnum == 3) && wt == 2) {
            uint64_t mlen = 0;
            if (!ReadVarint(buf, len, pos, mlen) || mlen > len - pos) return false;
            if (fnum == 2) {
                matched = ParseRespDetail(buf + pos, static_cast<size_t>(mlen), st) || matched;
            }
            if (fnum == 3) {
                matched = ParseRendererDetail(buf + pos, static_cast<size_t>(mlen), st) || matched;
            }
            pos += static_cast<size_t>(mlen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    return matched;
}

// Parse outer Command / CommandBase / RespBase or direct CommandV1 / RespBodyV1
inline bool TryParseRootPacket(const uint8_t* buf, size_t len, ParsedWeTypeIpcState& st, int depth = 0) {
    if (len < 4 || len > 4 * 1024 * 1024 || depth > 2) return false;

    // First try direct CommandV1 / RespBodyV1
    if (ParseInnerBodyV1(buf, len, st)) return true;

    // Otherwise scan length-delimited submessages (e.g. CommandBase.cmd, RespBase.resp, Command.input/output)
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ReadVarint(buf, len, pos, tag) || tag == 0) return false;
        uint32_t fnum = static_cast<uint32_t>(tag >> 3);
        uint32_t wt   = static_cast<uint32_t>(tag & 7);
        if (wt == 2 && fnum >= 1 && fnum <= 16) {
            uint64_t dlen = 0;
            if (!ReadVarint(buf, len, pos, dlen) || dlen > len - pos) return false;
            if (dlen >= 4 && TryParseRootPacket(buf + pos, static_cast<size_t>(dlen), st, depth + 1)) {
                return true;
            }
            pos += static_cast<size_t>(dlen);
        } else {
            if (!SkipField(buf, len, pos, wt)) return false;
        }
    }
    return false;
}

} // namespace detail

inline bool ParseWeTypeIpcBuffer(const uint8_t* data, size_t len, ParsedWeTypeIpcState& outState) {
    if (!data || len < 4) return false;
    outState = ParsedWeTypeIpcState{};
    if (detail::TryParseRootPacket(data, len, outState)) return true;
    // Handle optional 4-byte or 8-byte length prefix framing
    if (len > 6 && detail::TryParseRootPacket(data + 4, len - 4, outState)) return true;
    if (len > 10 && detail::TryParseRootPacket(data + 8, len - 8, outState)) return true;
    return false;
}

} // namespace wetype_skin
