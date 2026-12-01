#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace wetype_skin {

inline bool AddUniqueSkinPath(std::vector<std::wstring>& paths,
                              const std::wstring& path) {
    if (path.empty()) return false;
    const auto existing = std::find_if(paths.begin(), paths.end(),
        [&path](const std::wstring& candidate) {
            return _wcsicmp(candidate.c_str(), path.c_str()) == 0;
        });
    if (existing != paths.end()) return false;
    paths.push_back(path);
    return true;
}

} // namespace wetype_skin
