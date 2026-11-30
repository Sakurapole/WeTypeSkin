#include "config_manager.h"
#include <ctime>
#include <cstdio>
#include <sstream>

namespace wetype_skin {

ConfigManager::ConfigManager(const std::wstring& app_dir)
    : config_file_(app_dir + L"\\" + kConfigFileName) {}

bool ConfigManager::GetBool(const std::wstring& section, const std::wstring& key, bool default_val) {
    int value = GetPrivateProfileIntW(section.c_str(), key.c_str(),
                                      default_val ? 1 : 0, config_file_.c_str());
    return value != 0;
}

void ConfigManager::SetBool(const std::wstring& section, const std::wstring& key, bool value) {
    const wchar_t* val_str = value ? L"1" : L"0";
    WritePrivateProfileStringW(section.c_str(), key.c_str(), val_str, config_file_.c_str());
}

int ConfigManager::GetInt(const std::wstring& section, const std::wstring& key, int default_val) {
    return GetPrivateProfileIntW(section.c_str(), key.c_str(), default_val, config_file_.c_str());
}

void ConfigManager::SetInt(const std::wstring& section, const std::wstring& key, int value) {
    wchar_t buf[64] = {};
    wsprintfW(buf, L"%d", value);
    WritePrivateProfileStringW(section.c_str(), key.c_str(), buf, config_file_.c_str());
}

std::wstring ConfigManager::GetString(const std::wstring& section, const std::wstring& key,
                                      const std::wstring& default_val) {
    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(section.c_str(), key.c_str(), default_val.c_str(),
                             buf, static_cast<DWORD>(std::size(buf)), config_file_.c_str());
    return buf;
}

void ConfigManager::SetString(const std::wstring& section, const std::wstring& key,
                              const std::wstring& value) {
    WritePrivateProfileStringW(section.c_str(), key.c_str(), value.c_str(), config_file_.c_str());
}

bool ConfigManager::GetWindowPlacement(WINDOWPLACEMENT& placement) {
    int x = GetInt(L"Window", L"X", CW_USEDEFAULT);
    int y = GetInt(L"Window", L"Y", CW_USEDEFAULT);
    int w = GetInt(L"Window", L"Width", 800);
    int h = GetInt(L"Window", L"Height", 700);
    int show = GetInt(L"Window", L"Show", SW_SHOW);

    placement.length = sizeof(WINDOWPLACEMENT);
    placement.flags = 0;
    placement.showCmd = show;
    placement.ptMinPosition = {-1, -1};
    placement.ptMaxPosition = {-1, -1};
    placement.rcNormalPosition = {x, y, x + w, y + h};

    return true;
}

void ConfigManager::SetWindowPlacement(const WINDOWPLACEMENT& placement) {
    SetInt(L"Window", L"X", placement.rcNormalPosition.left);
    SetInt(L"Window", L"Y", placement.rcNormalPosition.top);
    SetInt(L"Window", L"Width", placement.rcNormalPosition.right - placement.rcNormalPosition.left);
    SetInt(L"Window", L"Height", placement.rcNormalPosition.bottom - placement.rcNormalPosition.top);
    SetInt(L"Window", L"Show", placement.showCmd);
}

void ConfigManager::Clear() {
    if (DeleteFileW(config_file_.c_str()) == 0 && GetLastError() != ERROR_FILE_NOT_FOUND) {
        ErrorLog::LogWarning(L"Config", L"Failed to delete config file");
    }
}

void ErrorLog::LogError(const std::wstring& category, const std::wstring& message) {
    LogToFile(L"ERROR", category, message);
}

void ErrorLog::LogWarning(const std::wstring& category, const std::wstring& message) {
    LogToFile(L"WARN", category, message);
}

void ErrorLog::LogInfo(const std::wstring& category, const std::wstring& message) {
    LogToFile(L"INFO", category, message);
}

std::wstring ErrorLog::GetLastSystemError() {
    DWORD err = GetLastError();
    wchar_t buf[256] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   buf, static_cast<DWORD>(std::size(buf)), nullptr);
    return buf;
}

void ErrorLog::LogToFile(const std::wstring& level, const std::wstring& category,
                         const std::wstring& message) {
#ifdef _DEBUG
    // Also print to debug output
    std::wstring debug_msg = L"[" + level + L"] " + category + L": " + message + L"\n";
    OutputDebugStringW(debug_msg.c_str());
#endif

    // Log to file
    std::wstring log_path = GetLogFilePath();
    if (log_path.empty()) return;

    FILE* f = nullptr;
    errno_t err = _wfopen_s(&f, log_path.c_str(), L"a");
    if (err == 0 && f) {
        time_t now = time(nullptr);
        struct tm tm_info;
        localtime_s(&tm_info, &now);
        wchar_t time_buf[32] = {};
        wcsftime(time_buf, std::size(time_buf), L"%Y-%m-%d %H:%M:%S", &tm_info);

        fwprintf(f, L"[%s] [%s] %s: %s\n", time_buf, level.c_str(), category.c_str(), message.c_str());
        fclose(f);
    }
}

std::wstring ErrorLog::GetLogFilePath() {
    wchar_t buf[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf))) == 0) {
        return {};
    }

    std::wstring path(buf);
    size_t last_slash = path.find_last_of(L"\\/");
    if (last_slash == std::wstring::npos) {
        return {};
    }

    return path.substr(0, last_slash) + L"\\WeTypeSkinMgr.log";
}

} // namespace wetype_skin
