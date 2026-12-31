#pragma once

#include <windows.h>

namespace wetype_skin {

#if defined(_M_ARM64)
inline constexpr USHORT kManagerMachine = IMAGE_FILE_MACHINE_ARM64;
#elif defined(_M_X64)
inline constexpr USHORT kManagerMachine = IMAGE_FILE_MACHINE_AMD64;
#else
#error WeType Skin Manager requires an x64 or ARM64 target
#endif

inline USHORT ProcessMachine(HANDLE process) {
    // On Windows 11 the renderer may be x64 under emulation on an ARM64 device.
#if defined(NTDDI_WIN10_CO)
    PROCESS_MACHINE_INFORMATION info{};
    if (GetProcessInformation(process, ProcessMachineTypeInfo, &info, sizeof(info))) {
        return info.ProcessMachine;
    }
#endif
    USHORT guest = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT native = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!IsWow64Process2(process, &guest, &native)) return IMAGE_FILE_MACHINE_UNKNOWN;
    return guest == IMAGE_FILE_MACHINE_UNKNOWN ? native : guest;
}

inline const wchar_t* RendererArchitectureError(USHORT machine) {
    // If Windows cannot report the architecture, preserve the usual Win32 error path.
    if (machine == kManagerMachine || machine == IMAGE_FILE_MACHINE_UNKNOWN) return nullptr;
    if (machine == IMAGE_FILE_MACHINE_AMD64) return L"微信输入法渲染进程为 x64，请安装 x64 版皮肤管理器";
    if (machine == IMAGE_FILE_MACHINE_ARM64) return L"微信输入法渲染进程为 ARM64，请安装 ARM64 版皮肤管理器";
    return L"暂不支持该架构的微信输入法渲染进程";
}

} // namespace wetype_skin
