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

    const std::wstring installed_path = LR"(C:\Program Files\WeType Skin)";
    const std::wstring matching_command =
        LR"("C:\Program Files\WeType Skin\WeTypeSkinMgr.exe" --autostart)";
    const std::wstring other_install_command =
        LR"("C:\Users\Alice\AppData\Local\Programs\WeType Skin Manager\WeTypeSkinMgr.exe" --autostart)";
    const std::wstring unquoted_matching_command =
        LR"(C:\Tools\WeTypeSkin\WeTypeSkinMgr.exe --autostart)";

    if (!wetype_skin::AutostartCommandTargetsInstallation(matching_command, installed_path)) {
        std::wcerr << L"[FAIL] matching autostart command must target the installation\n";
        return 1;
    }
    if (wetype_skin::AutostartCommandTargetsInstallation(other_install_command, installed_path)) {
        std::wcerr << L"[FAIL] another installation must not match the requested cleanup path\n";
        return 1;
    }
    if (!wetype_skin::AutostartCommandTargetsInstallation(
            unquoted_matching_command, LR"(C:/Tools/WeTypeSkin/)")) {
        std::wcerr << L"[FAIL] unquoted command and slash variants must match\n";
        return 1;
    }

    std::wcout << L"[PASS] startup visibility, command-line, and scoped cleanup tests\n";
    return 0;
}
