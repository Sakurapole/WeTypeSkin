#include "manager/startup_options.h"
#include <iostream>
#include <string>

int wmain() {
    wchar_t exe[] = L"WeTypeSkinMgr.exe";
    wchar_t autostart[] = L"--autostart";
    wchar_t unrelated[] = L"--other";
    wchar_t spaced_path[] = LR"(C:\Program Files\WeType Skin\WeTypeSkinMgr.exe)";
    wchar_t* normal_args[] = {exe};
    wchar_t* startup_args[] = {exe, autostart};
    wchar_t* unrelated_args[] = {exe, unrelated};

    if (wetype_skin::ShouldStartHidden(1, normal_args)) {
        std::wcerr << L"[FAIL] normal launch must show the main window\n";
        return 1;
    }
    if (!wetype_skin::ShouldStartHidden(2, startup_args)) {
        std::wcerr << L"[FAIL] --autostart must request hidden startup\n";
        return 1;
    }
    if (wetype_skin::ShouldStartHidden(2, unrelated_args)) {
        std::wcerr << L"[FAIL] unrelated arguments must not hide the window\n";
        return 1;
    }

    const std::wstring command = wetype_skin::BuildAutostartCommandLine(spaced_path);
    const std::wstring expected = LR"("C:\Program Files\WeType Skin\WeTypeSkinMgr.exe" --autostart)";
    if (command != expected) {
        std::wcerr << L"[FAIL] unexpected autostart command: " << command << L"\n";
        return 1;
    }

    std::wcout << L"[PASS] startup visibility and autostart command-line tests\n";
    return 0;
}
