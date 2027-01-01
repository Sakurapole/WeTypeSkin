#include "manager/renderer_arch.h"
#include "common/skin_ipc.h"
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    using namespace wetype_skin;
    if (argc != 2) return 1;
    if (ProcessMachine(GetCurrentProcess()) != kManagerMachine ||
        RendererArchitectureError(kManagerMachine) ||
        !RendererArchitectureError(IMAGE_FILE_MACHINE_UNKNOWN)) {
        std::cerr << "[FAIL] current process architecture mismatch\n";
        return 1;
    }

    if (RendererArchitectureError(IMAGE_FILE_MACHINE_AMD64) ||
        (kManagerMachine == IMAGE_FILE_MACHINE_AMD64 && !RendererArchitectureError(IMAGE_FILE_MACHINE_ARM64)) ||
        !RendererArchitectureError(IMAGE_FILE_MACHINE_I386)) {
        std::cerr << "[FAIL] incompatible renderer accepted\n";
        return 1;
    }
    if (RequiresX64Host(IMAGE_FILE_MACHINE_AMD64) != (kManagerMachine == IMAGE_FILE_MACHINE_ARM64) ||
        RequiresX64Host(IMAGE_FILE_MACHINE_ARM64) || RequiresX64Host(IMAGE_FILE_MACHINE_UNKNOWN)) return 1;

    SharedSkinConfig config{}, snapshot{};
    PublishSkinConfig(config, GetCurrentThreadId(), L"test.ssf", 4, HWND_MESSAGE);
    if (!ReadSkinConfig(config, snapshot) || !snapshot.enabled ||
        snapshot.renderer_thread != GetCurrentThreadId() || snapshot.renderer_window != HWND_MESSAGE ||
        snapshot.generation != 4 ||
        snapshot.applied_sequence == snapshot.sequence || wcscmp(snapshot.ssf_path, L"test.ssf")) return 1;
    InterlockedIncrement(&config.sequence);
    if (ReadSkinConfig(config, snapshot)) return 1;
    PublishSkinConfig(config, 0, {}, 5);
    if (!ReadSkinConfig(config, snapshot) || snapshot.enabled || snapshot.ssf_path[0] != 0) return 1;

    HMODULE hook = LoadLibraryW(argv[1]);
    if (!hook) {
        std::cerr << "[FAIL] cannot load hook DLL: " << GetLastError() << "\n";
        return 1;
    }
    const bool exported = GetProcAddress(hook, "WeTypeSkinCallWndProc") != nullptr;
    FreeLibrary(hook);
    if (!exported) {
        std::cerr << "[FAIL] hook entry point missing\n";
        return 1;
    }
    return 0;
}
