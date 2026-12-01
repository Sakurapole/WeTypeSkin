#pragma once

#include <cwctype>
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

inline std::wstring NormalizeWindowsPath(std::wstring path) {
    for (wchar_t& character : path) {
        if (character == L'/') character = L'\\';
        character = static_cast<wchar_t>(std::towlower(character));
    }
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}

inline bool AutostartCommandTargetsInstallation(
    const std::wstring& command_line, const std::wstring& installation_path) {
    if (command_line.empty() || installation_path.empty()) return false;

    std::wstring executable_path;
    if (command_line.front() == L'"') {
        const size_t closing_quote = command_line.find(L'"', 1);
        if (closing_quote == std::wstring::npos) return false;
        executable_path = command_line.substr(1, closing_quote - 1);
    } else {
        const size_t argument_start = command_line.find_first_of(L" \t");
        executable_path = command_line.substr(0, argument_start);
    }

    const std::wstring normalized_executable = NormalizeWindowsPath(executable_path);
    std::wstring normalized_installation = NormalizeWindowsPath(installation_path);
    if (normalized_executable.empty() || normalized_installation.empty()) return false;
    if (normalized_installation.back() != L'\\') normalized_installation.push_back(L'\\');
    return normalized_executable == normalized_installation + L"wetypeskinmgr.exe";
}

} // namespace wetype_skin
