#include "manager/renderer_arch.h"
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    using namespace wetype_skin;
    if (argc != 2) return 1;
    if (ProcessMachine(GetCurrentProcess()) != kManagerMachine ||
        RendererArchitectureError(kManagerMachine) ||
        RendererArchitectureError(IMAGE_FILE_MACHINE_UNKNOWN)) {
        std::cerr << "[FAIL] current process architecture mismatch\n";
        return 1;
    }

    constexpr USHORT other = kManagerMachine == IMAGE_FILE_MACHINE_ARM64
        ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_ARM64;
    if (!RendererArchitectureError(other) || !RendererArchitectureError(IMAGE_FILE_MACHINE_I386)) {
        std::cerr << "[FAIL] incompatible renderer accepted\n";
        return 1;
    }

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
