#pragma once
#include <windows.h>
#include <cstdint>
#include <iterator>
#include <string>

namespace wetype_skin {

constexpr wchar_t kSharedMemName[]   = L"Local\\WeTypeSkinSharedConfig_v2";
constexpr wchar_t kReloadEventName[] = L"Local\\WeTypeSkinReloadEvent_v1";
constexpr wchar_t kConfigFileName[]  = L"active_skin.ini";

// Target window classes inside wetype_renderer.exe
constexpr wchar_t kWeTypeCandidateClass[]  = L"WeType.NativeCandidate.Direct2D.v2";
constexpr wchar_t kWeTypeDecorationClass[] = L"WeType.NativeCandidate.Decoration.v2";
constexpr wchar_t kSkinBackdropClass[]     = L"WeTypeSkin.IrregularBackdrop.v1";

struct SharedSkinConfig {
    uint32_t magic;          // 0x5754534B ('WTSK')
    uint32_t version;
    uint32_t generation;     // Incremented on each skin change / reload
    uint32_t enabled;        // 1 = custom skin active, 0 = native rendering
    wchar_t  ssf_path[MAX_PATH * 2];
    DWORD manager_pid;
    DWORD renderer_thread;
    HWND renderer_window;
    volatile LONG sequence;
    volatile LONG applied_sequence;
    volatile LONG failed_sequence;
};

constexpr uint32_t kSharedSkinMagic = 0x5754534B;
constexpr uint32_t kSharedSkinVersion = 2;

// One manager publishes a complete snapshot. An odd sequence marks a write in
// progress. A renderer never waits for the manager on its window thread.
inline void PublishSkinConfig(SharedSkinConfig& cfg, DWORD rendererThread,
                              const std::wstring& path, uint32_t generation, HWND rendererWindow = nullptr) {
    const LONG writing = cfg.sequence | 1;
    InterlockedExchange(&cfg.sequence, writing);
    InterlockedExchange(&cfg.applied_sequence, writing);
    InterlockedExchange(&cfg.failed_sequence, writing);
    cfg.magic = kSharedSkinMagic;
    cfg.version = kSharedSkinVersion;
    cfg.manager_pid = GetCurrentProcessId();
    cfg.renderer_thread = rendererThread;
    cfg.renderer_window = rendererWindow;
    cfg.enabled = rendererThread != 0 && !path.empty();
    cfg.generation = generation;
    wcsncpy_s(cfg.ssf_path, path.c_str(), _TRUNCATE);
    InterlockedIncrement(&cfg.sequence);
}

inline bool ReadSkinConfig(const SharedSkinConfig& cfg, SharedSkinConfig& snapshot) {
    const LONG sequence = cfg.sequence;
    if (sequence & 1) return false;
    MemoryBarrier();
    snapshot = cfg;
    MemoryBarrier();
    return sequence == cfg.sequence && snapshot.magic == kSharedSkinMagic &&
           snapshot.version == kSharedSkinVersion &&
           snapshot.ssf_path[std::size(snapshot.ssf_path) - 1] == L'\0';
}

inline std::wstring GetModuleDir(HMODULE hMod) {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(hMod, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf);
    auto pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

inline bool SaveDiskConfig(const std::wstring& dir, bool enabled, const std::wstring& ssfPath, uint32_t generation) {
    const std::wstring ini = dir + L"\\" + kConfigFileName;
    // Write the entire section together so a new Enabled flag cannot be read
    // with the preceding skin's path. The API expects a double-NUL terminator.
    std::wstring values = enabled ? L"Enabled=1" : L"Enabled=0";
    values += L'\0';
    values += L"SsfPath=" + ssfPath;
    values += L'\0';
    values += L"Generation=" + std::to_wstring(generation);
    values += L'\0';
    return WritePrivateProfileSectionW(L"Skin", values.c_str(), ini.c_str()) != FALSE;
}

inline bool LoadDiskConfig(const std::wstring& dir, bool& enabled, std::wstring& ssfPath, uint32_t& generation) {
    std::wstring ini = dir + L"\\" + kConfigFileName;
    DWORD attr = GetFileAttributesW(ini.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    enabled = GetPrivateProfileIntW(L"Skin", L"Enabled", 0, ini.c_str()) != 0;
    generation = static_cast<uint32_t>(GetPrivateProfileIntW(L"Skin", L"Generation", 1, ini.c_str()));
    wchar_t buf[MAX_PATH * 2] = {};
    GetPrivateProfileStringW(L"Skin", L"SsfPath", L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    ssfPath = buf;
    return true;
}

} // namespace wetype_skin
