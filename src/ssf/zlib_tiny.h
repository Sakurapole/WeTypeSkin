#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>
#include <unordered_map>

namespace wetype_skin {

// Decompress raw RFC 1951 DEFLATE stream
bool InflateRaw(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out);

// Decompress RFC 1950 ZLIB wrapped stream
bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out);

// Extract all files from an in-memory ZIP archive (keys normalized to lowercase UTF-16 filename)
bool ExtractZipFromMemory(
    const uint8_t* zipData,
    size_t zipLen,
    std::unordered_map<std::wstring, std::vector<uint8_t>>& outFiles);

} // namespace wetype_skin
