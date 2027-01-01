#include "app_controller.h"
#include "tray_manager.h"
#include "ssf/ssf_parser.h"
#include "startup_options.h"
#include <shellapi.h>
#include <cstdlib>

// Headless CLI support: WeTypeSkinMgr.exe --verify <path.ssf>
// or new modern UI: WeTypeSkinMgr.exe (tray mode with ImGUI)

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool start_hidden = wetype_skin::ShouldStartHidden(argc, argv);

    // CLI mode: verify SSF file
    if (argv && argc >= 3 && wcscmp(argv[1], L"--verify") == 0) {
        wetype_skin::SsfSkin s;
        std::wstring err;
        bool ok = wetype_skin::LoadSsfSkin(argv[2], s, &err);
        LocalFree(argv);
        return ok ? 0 : 2;
    }

    if (argv && argc >= 3 && wcscmp(argv[1], L"--remove-autostart") == 0) {
        const bool removed = wetype_skin::TrayManager::RemoveAutoStartForInstallation(argv[2]);
        LocalFree(argv);
        return removed ? 0 : 3;
    }

    if (argv) LocalFree(argv);

    // The shared renderer config has one writer across both package architectures.
    HANDLE instance = CreateMutexW(nullptr, FALSE, L"Local\\WeTypeSkinManagerInstance");
    if (!instance) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(instance);
        if (HWND window = FindWindowW(L"WeTypeSkinMgr_ModernUI", nullptr)) {
            if (!start_hidden) {
                ShowWindowAsync(window, SW_RESTORE);
                SetForegroundWindow(window);
            }
        }
        return 0;
    }
    // The process owns the instance handle until its final controller teardown.
    wetype_skin::WeTypeSkinApp app;
    if (!app.Initialize(hInstance, start_hidden)) {
        MessageBoxW(nullptr, L"Failed to initialize WeType Skin Manager UI", L"Error", MB_ICONERROR);
        return 1;
    }

    return app.RunMessageLoop();
}
