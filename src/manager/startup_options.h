#pragma once

#include <string>

namespace wetype_skin {

inline bool ShouldStartHidden(int argc, wchar_t* const* argv) {
    if (argv == nullptr) return false;
    for (int index = 1; index < argc; ++index) {
        if (argv[index] != nullptr && std::wstring(argv[index]) == L"--autostart") {
            return true;
        }
    }
    return false;
}

inline std::wstring BuildAutostartCommandLine(const std::wstring& executable_path) {
    return L"\"" + executable_path + L"\" --autostart";
}

} // namespace wetype_skin
