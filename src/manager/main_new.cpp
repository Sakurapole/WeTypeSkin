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

    // GUI mode: modern ImGUI + tray interface
    wetype_skin::WeTypeSkinApp app;
    if (!app.Initialize(hInstance, start_hidden)) {
        MessageBoxW(nullptr, L"Failed to initialize WeType Skin Manager UI", L"Error", MB_ICONERROR);
        return 1;
    }

    return app.RunMessageLoop();
}
