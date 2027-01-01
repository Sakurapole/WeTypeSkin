#pragma once

#include "common/skin_ipc.h"
#include "renderer_arch.h"

namespace wetype_skin {

inline bool QueryRendererMachine(DWORD pid, USHORT& machine) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t image[MAX_PATH * 2]{};
    DWORD length = static_cast<DWORD>(std::size(image));
    const bool queried = QueryFullProcessImageNameW(process, 0, image, &length) != FALSE;
    const wchar_t* name = queried ? wcsrchr(image, L'\\') : nullptr;
    const bool renderer = name && _wcsicmp(name + 1, L"wetype_renderer.exe") == 0;
    if (renderer) machine = ProcessMachine(process);
    CloseHandle(process);
    return renderer;
}

inline std::wstring HostStopEventName(DWORD managerPid) {
    return L"Local\\WeTypeSkinHostStop_" + std::to_wstring(managerPid);
}

// Owned either by the manager itself or by its matching x64 companion.
class RendererHook {
public:
    RendererHook() = default;
    RendererHook(const RendererHook&) = delete;
    RendererHook& operator=(const RendererHook&) = delete;
    ~RendererHook() { Reset(); }

    bool Installed() const { return hook_ != nullptr; }

    DWORD Install(DWORD threadId) {
        if (!threadId || hook_) return ERROR_INVALID_PARAMETER;
        const auto path = GetModuleDir(nullptr) + L"\\WeTypeSkinHook.dll";
        module_ = LoadLibraryW(path.c_str());
        if (!module_) return GetLastError();
        const auto callback = reinterpret_cast<HOOKPROC>(GetProcAddress(module_, "WeTypeSkinCallWndProc"));
        if (callback) hook_ = SetWindowsHookExW(WH_CALLWNDPROC, callback, module_, threadId);
        if (hook_) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        Reset();
        return error;
    }

    void Reset() {
        if (hook_) UnhookWindowsHookEx(hook_);
        if (module_) FreeLibrary(module_);
        hook_ = nullptr;
        module_ = nullptr;
    }

private:
    HMODULE module_ = nullptr;
    HHOOK hook_ = nullptr;
};

} // namespace wetype_skin
