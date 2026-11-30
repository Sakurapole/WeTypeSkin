#pragma once
#include <windows.h>
#include <string>
#include <memory>

namespace wetype_skin {

// Configuration manager - handles persistent app settings
class ConfigManager {
public:
    explicit ConfigManager(const std::wstring& app_dir);

    // Get/Set configuration values
    bool GetBool(const std::wstring& section, const std::wstring& key, bool default_val = false);
    void SetBool(const std::wstring& section, const std::wstring& key, bool value);

    int GetInt(const std::wstring& section, const std::wstring& key, int default_val = 0);
    void SetInt(const std::wstring& section, const std::wstring& key, int value);

    std::wstring GetString(const std::wstring& section, const std::wstring& key,
                          const std::wstring& default_val = L"");
    void SetString(const std::wstring& section, const std::wstring& key,
                   const std::wstring& value);

    // Windows preferences
    bool GetWindowPlacement(WINDOWPLACEMENT& placement);
    void SetWindowPlacement(const WINDOWPLACEMENT& placement);

    // Clear all settings
    void Clear();

private:
    std::wstring config_file_;
    static constexpr wchar_t kConfigFileName[] = L"settings.ini";
};

// Error reporting and logging
class ErrorLog {
public:
    static void LogError(const std::wstring& category, const std::wstring& message);
    static void LogWarning(const std::wstring& category, const std::wstring& message);
    static void LogInfo(const std::wstring& category, const std::wstring& message);

    static std::wstring GetLastSystemError();

private:
    static void LogToFile(const std::wstring& level, const std::wstring& category,
                         const std::wstring& message);
    static std::wstring GetLogFilePath();
};

} // namespace wetype_skin
