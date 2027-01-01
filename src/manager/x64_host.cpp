#include "renderer_hook.h"

using namespace wetype_skin;

namespace {

bool ReadRequest(SharedSkinConfig& request) {
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedMemName);
    if (!map) return false;
    const auto* config = static_cast<const SharedSkinConfig*>(
        MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(SharedSkinConfig)));
    const bool valid = config && ReadSkinConfig(*config, request);
    if (config) UnmapViewOfFile(config);
    CloseHandle(map);
    return valid && request.enabled && request.renderer_thread && request.renderer_window;
}

bool MatchesRenderer(const SharedSkinConfig& request) {
    DWORD pid = 0;
    if (GetWindowThreadProcessId(request.renderer_window, &pid) != request.renderer_thread) return false;
    wchar_t name[128]{};
    if (!GetClassNameW(request.renderer_window, name, static_cast<int>(std::size(name)))) return false;
    if (!wcsstr(name, L"WeType.NativeCandidate") && wcscmp(name, L"wetype.renderer.window")) return false;
    USHORT machine{};
    return QueryRendererMachine(pid, machine) && machine == kManagerMachine;
}

} // namespace

// The ARM64 manager owns all configuration and UI. This process keeps the
// matching window hook alive and sleeps until disable or manager termination.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    static_assert(kManagerMachine == IMAGE_FILE_MACHINE_AMD64);
    SharedSkinConfig request{};
    if (!ReadRequest(request) || !MatchesRenderer(request)) return ERROR_INVALID_DATA;
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, HostStopEventName(request.manager_pid).c_str());
    if (!stop) return GetLastError();
    HANDLE manager = OpenProcess(SYNCHRONIZE, FALSE, request.manager_pid);
    if (!manager) {
        const DWORD error = GetLastError();
        CloseHandle(stop);
        return error;
    }
    HANDLE events[]{manager, stop};
    RendererHook hook;
    DWORD result = hook.Install(request.renderer_thread);
    if (result == ERROR_SUCCESS) {
        SendNotifyMessageW(request.renderer_window, WM_NULL, 0, 0);
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_FAILED) result = GetLastError();
    }
    CloseHandle(manager);
    CloseHandle(stop);
    return result;
}
