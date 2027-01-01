#pragma once
#include <windows.h>
#include <memory>
#include <string>

namespace wetype_skin {

class TrayManager;
class ImGuiRenderer;

// Main application controller - manages window, tray, ImGUI, and IPC
class WeTypeSkinApp {
public:
    WeTypeSkinApp();
    ~WeTypeSkinApp();

    // Initialize application (window, tray, ImGUI, IPC)
    bool Initialize(HINSTANCE hInstance, bool start_hidden = false);

    // Main message loop - run until quit requested
    int RunMessageLoop();

    // Handle tray icon message
    void OnTrayMessage(UINT uMsg);

    // Handle main window message
    LRESULT OnWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

private:
    HINSTANCE hinstance_ = nullptr;
    HWND hwnd_main_ = nullptr;

    std::unique_ptr<TrayManager> tray_;
    std::unique_ptr<ImGuiRenderer> imgui_;

    // State
    unsigned pending_frames_ = 2;
    bool should_quit_ = false;

    // UI rendering callback
    void RenderMainUI();

    // Skin management
    void ScanSkinsAndUpdateUI();
    void SaveSkinLibrary();
    void UpdatePreviewImage();
    void ApplySelectedSkin();
    void TryApplySkin();
    void CheckActivation();
    void DisableSkin();
    void OnSkinComboChanged(int selected_index);
    void BrowseSkinFile();
    void SetStatus(const std::wstring& message);
};

} // namespace wetype_skin
