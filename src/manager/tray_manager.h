#pragma once
#include <windows.h>
#include <string>

namespace wetype_skin {

// Tray icon manager - handles system tray integration and autostart
class TrayManager {
public:
    explicit TrayManager(HWND hwndParent);
    ~TrayManager();

    // Create and show tray icon
    bool AddTrayIcon(const std::wstring& tooltip);

    // Remove tray icon
    void RemoveTrayIcon();

    // Show/hide main window
    void ShowMainWindow();
    void HideToTray();

    // Check and update tray icon state
    void UpdateTrayIcon(const std::wstring& tooltip);

    // Autostart registry helpers
    static bool IsAutoStartEnabled();
    static bool SetAutoStartEnabled(bool enabled);
    static bool RemoveAutoStart();
    static bool RemoveAutoStartForInstallation(const std::wstring& installation_path);

    // Get module executable path
    static std::wstring GetExecutablePath();

private:
    HWND hwnd_parent_ = nullptr;
    UINT tray_icon_id_ = 0;
    bool icon_visible_ = false;

    static constexpr UINT WM_TRAY_MESSAGE = WM_APP + 1;
    static constexpr UINT TRAY_ICON_ID = 1001;

    friend LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
};

} // namespace wetype_skin
