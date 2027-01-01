#pragma once

#include <windows.h>
#include <iterator>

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
    if (GetProcessInformation(process, ProcessMachineTypeInfo, &info, sizeof(info)) &&
        info.ProcessMachine != IMAGE_FILE_MACHINE_UNKNOWN) {
        return info.ProcessMachine;
    }
#endif
    USHORT guest = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT native = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!IsWow64Process2(process, &guest, &native)) return IMAGE_FILE_MACHINE_UNKNOWN;
    if (guest != IMAGE_FILE_MACHINE_UNKNOWN) return guest;
    // On ARM64, IsWow64Process2 can return UNKNOWN for an emulated x64
    // process as well as a native one. Check the executable in that case.
    if (native != IMAGE_FILE_MACHINE_ARM64) return native;
    wchar_t path[MAX_PATH * 2]{};
    DWORD length = static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(process, 0, path, &length)) return IMAGE_FILE_MACHINE_UNKNOWN;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return IMAGE_FILE_MACHINE_UNKNOWN;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 headers{};
    DWORD read = 0;
    const bool valid = ReadFile(file, &dos, sizeof(dos), &read, nullptr) && read == sizeof(dos) &&
        dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 &&
        SetFilePointer(file, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        ReadFile(file, &headers, sizeof(headers), &read, nullptr) && read == sizeof(headers) &&
        headers.Signature == IMAGE_NT_SIGNATURE;
    CloseHandle(file);
    return valid ? headers.FileHeader.Machine : IMAGE_FILE_MACHINE_UNKNOWN;
}

inline bool RequiresX64Host(USHORT machine) {
    return kManagerMachine == IMAGE_FILE_MACHINE_ARM64 && machine == IMAGE_FILE_MACHINE_AMD64;
}

inline const wchar_t* RendererArchitectureError(USHORT machine) {
    if (machine == kManagerMachine || RequiresX64Host(machine)) return nullptr;
    if (machine == IMAGE_FILE_MACHINE_UNKNOWN) return L"无法确定微信输入法渲染进程架构，请稍后重试";
    if (machine == IMAGE_FILE_MACHINE_ARM64) return L"微信输入法渲染进程为 ARM64，请安装 ARM64 版皮肤管理器";
    return L"暂不支持该架构的微信输入法渲染进程";
}

} // namespace wetype_skin
