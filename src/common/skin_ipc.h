#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

namespace wetype_skin {

constexpr wchar_t kSharedMemName[]   = L"Local\\WeTypeSkinSharedConfig_v1";
constexpr wchar_t kReloadEventName[] = L"Local\\WeTypeSkinReloadEvent_v1";
constexpr wchar_t kConfigFileName[]  = L"active_skin.ini";

// Target window classes inside wetype_renderer.exe
constexpr wchar_t kWeTypeCandidateClass[]  = L"WeType.NativeCandidate.Direct2D.v2";
constexpr wchar_t kWeTypeDecorationClass[] = L"WeType.NativeCandidate.Decoration.v2";
constexpr wchar_t kSkinBackdropClass[]     = L"WeTypeSkin.IrregularBackdrop.v1";

#pragma pack(push, 1)
struct SharedSkinConfig {
    uint32_t magic;          // 0x5754534B ('WTSK')
    uint32_t version;        // 1
    uint32_t generation;     // Incremented on each skin change / reload
    uint32_t enabled;        // 1 = custom skin active, 0 = native rendering
    wchar_t  ssf_path[MAX_PATH * 2];
};
#pragma pack(pop)

constexpr uint32_t kSharedSkinMagic = 0x5754534B;

inline std::wstring GetModuleDir(HMODULE hMod) {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(hMod, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf);
    auto pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

inline void SaveDiskConfig(const std::wstring& dir, bool enabled, const std::wstring& ssfPath, uint32_t generation) {
    std::wstring ini = dir + L"\\" + kConfigFileName;
    WritePrivateProfileStringW(L"Skin", L"Enabled", enabled ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"Skin", L"SsfPath", ssfPath.c_str(), ini.c_str());
    wchar_t genBuf[32] = {};
    wsprintfW(genBuf, L"%u", generation);
    WritePrivateProfileStringW(L"Skin", L"Generation", genBuf, ini.c_str());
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
