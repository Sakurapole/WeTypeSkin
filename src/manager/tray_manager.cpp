#include "tray_manager.h"
#include "common/skin_ipc.h"
#include "startup_options.h"
#include <shellapi.h>
#include <shlwapi.h>
#include <winreg.h>

namespace wetype_skin {

TrayManager::TrayManager(HWND hwndParent) : hwnd_parent_(hwndParent), tray_icon_id_(TRAY_ICON_ID) {}

TrayManager::~TrayManager() {
    RemoveTrayIcon();
}

bool TrayManager::AddTrayIcon(const std::wstring& tooltip) {
    if (!hwnd_parent_ || icon_visible_) return false;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_parent_;
    nid.uID = tray_icon_id_;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY_MESSAGE;

    // Load application icon (use default if none available)
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    if (!tooltip.empty()) {
        wcsncpy_s(nid.szTip, tooltip.c_str(), _TRUNCATE);
    }

    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        icon_visible_ = true;
        if (nid.hIcon) DestroyIcon(nid.hIcon);
        return true;
    }

    if (nid.hIcon) DestroyIcon(nid.hIcon);
    return false;
}

void TrayManager::RemoveTrayIcon() {
    if (!hwnd_parent_ || !icon_visible_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_parent_;
    nid.uID = tray_icon_id_;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    icon_visible_ = false;
}

void TrayManager::ShowMainWindow() {
    if (!hwnd_parent_) return;
    ShowWindow(hwnd_parent_, SW_SHOW);
    SetForegroundWindow(hwnd_parent_);
    if (IsIconic(hwnd_parent_)) {
        ShowWindow(hwnd_parent_, SW_RESTORE);
    }
}

void TrayManager::HideToTray() {
    if (!hwnd_parent_) return;
    ShowWindow(hwnd_parent_, SW_HIDE);
}

void TrayManager::UpdateTrayIcon(const std::wstring& tooltip) {
    if (!hwnd_parent_ || !icon_visible_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_parent_;
    nid.uID = tray_icon_id_;
    nid.uFlags = NIF_TIP;

    if (!tooltip.empty()) {
        wcsncpy_s(nid.szTip, tooltip.c_str(), _TRUNCATE);
    }

    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

std::wstring TrayManager::GetExecutablePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    if (GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf))) > 0) {
        return buf;
    }
    return {};
}

bool TrayManager::IsAutoStartEnabled() {
    HKEY hKey = nullptr;
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    wchar_t value[MAX_PATH * 2] = {};
    DWORD size = sizeof(value);
    bool enabled = RegQueryValueExW(hKey, L"WeTypeSkinMgr", nullptr, nullptr,
                                     reinterpret_cast<LPBYTE>(value), &size) == ERROR_SUCCESS;

    RegCloseKey(hKey);
    return enabled;
}

bool TrayManager::SetAutoStartEnabled(bool enabled) {
    HKEY hKey = nullptr;
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    bool success = false;
    if (enabled) {
        std::wstring exePath = GetExecutablePath();
        if (!exePath.empty()) {
            const std::wstring command_line = BuildAutostartCommandLine(exePath);
            success = RegSetValueExW(hKey, L"WeTypeSkinMgr", 0, REG_SZ,
                                     reinterpret_cast<const BYTE*>(command_line.c_str()),
                                     static_cast<DWORD>((command_line.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        }
    } else {
        success = RegDeleteValueW(hKey, L"WeTypeSkinMgr") == ERROR_SUCCESS ||
                  GetLastError() == ERROR_FILE_NOT_FOUND; // OK if key doesn't exist
    }

    RegCloseKey(hKey);
    return success;
}

bool TrayManager::RemoveAutoStart() {
    return SetAutoStartEnabled(false);
}

bool TrayManager::RemoveAutoStartForInstallation(const std::wstring& installation_path) {
    HKEY hKey = nullptr;
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return true;
    }

    wchar_t value[MAX_PATH * 4] = {};
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LONG query_result = RegQueryValueExW(
        hKey, L"WeTypeSkinMgr", nullptr, &type,
        reinterpret_cast<LPBYTE>(value), &size);

    bool success = query_result == ERROR_FILE_NOT_FOUND;
    if (query_result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        if (AutostartCommandTargetsInstallation(value, installation_path)) {
            const LONG delete_result = RegDeleteValueW(hKey, L"WeTypeSkinMgr");
            success = delete_result == ERROR_SUCCESS || delete_result == ERROR_FILE_NOT_FOUND;
        } else {
            success = true;
        }
    }

    RegCloseKey(hKey);
    return success;
}

} // namespace wetype_skin
