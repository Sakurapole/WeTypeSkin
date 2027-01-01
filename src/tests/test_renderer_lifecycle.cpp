#include "common/skin_ipc.h"
#include <iostream>
#include <thread>

using namespace wetype_skin;

namespace {

bool TestDisable(SharedSkinConfig& config, const wchar_t* library, const wchar_t* skin,
                 HANDLE port, bool missedNotification) {
    HMODULE module = LoadLibraryW(library);
    if (!module) return false;
    auto callback = reinterpret_cast<HOOKPROC>(GetProcAddress(module, "WeTypeSkinCallWndProc"));
    if (!callback) return false;
    CWPSTRUCT message{};
    message.message = WM_NULL;
    if (!missedNotification) {
        PublishSkinConfig(config, GetCurrentThreadId(), std::wstring(skin) + L"\\missing.ssf", 1);
        callback(HC_ACTION, 0, reinterpret_cast<LPARAM>(&message));
        if (config.failed_sequence != config.sequence || config.applied_sequence == config.sequence) return false;
    }
    PublishSkinConfig(config, GetCurrentThreadId(), skin, config.generation + 1);
    callback(HC_ACTION, 0, reinterpret_cast<LPARAM>(&message));
    if (config.applied_sequence != config.sequence || config.failed_sequence == config.sequence) return false;
    HWND backdrop = FindWindowW(kSkinBackdropClass, nullptr);
    if (!backdrop || GetWindowThreadProcessId(backdrop, nullptr) != GetCurrentThreadId()) return false;

    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready) return false;
    bool completed = false;
    std::thread worker([&] {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        LPOVERLAPPED request = nullptr;
        SetEvent(ready);
        completed = GetQueuedCompletionStatus(port, &bytes, &key, &request, 5000) &&
                    bytes == 123 && key == 42;
    });
    const bool started = WaitForSingleObject(ready, 1000) == WAIT_OBJECT_0;
    Sleep(50); // Let the worker enter the blocking Windows call before disabling.
    PublishSkinConfig(config, 0, {}, config.generation + 1);
    if (missedNotification) SendMessageW(backdrop, WM_TIMER, 2, 0);
    else callback(HC_ACTION, 0, reinterpret_cast<LPARAM>(&message));
    FreeLibrary(module);
    const bool retired = !IsWindow(backdrop) && GetModuleHandleW(library) == module;
    PostQueuedCompletionStatus(port, 123, 42, nullptr);
    worker.join();
    CloseHandle(ready);
    return started && retired && completed;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // Exercise the real DLL inside this test process only. Keep the required
    // layered-window import in the executable without creating a candidate UI.
    if (argc != 3 || UpdateLayeredWindow(nullptr, nullptr, nullptr, nullptr, nullptr,
                                         nullptr, 0, nullptr, 0)) return 1;
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                    sizeof(SharedSkinConfig), kSharedMemName);
    if (!map) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 77; // Manager already running.
    auto* config = static_cast<SharedSkinConfig*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(SharedSkinConfig)));
    HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    if (!config || !port) return 1;
    const bool passed = TestDisable(*config, argv[1], argv[2], port, false) &&
                        TestDisable(*config, argv[1], argv[2], port, true);
    CloseHandle(port);
    UnmapViewOfFile(config);
    CloseHandle(map);
    if (!passed) std::cerr << "[FAIL] renderer activation, delayed I/O return or reactivation\n";
    return passed ? 0 : 1;
}
