#include "hook/d2d_skin_renderer.h"
#include <windows.h>

namespace {
HMODULE g_hDll = nullptr;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK WeTypeSkinCallWndProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && lParam != 0) {
        const auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (cwp->message == WM_NULL) {
            wetype_skin::SyncRendererConfig(g_hDll);
        } else if (cwp->message == WM_SHOWWINDOW || cwp->message == WM_DESTROY) {
            wetype_skin::OnCandidateWndProcMessage(cwp->hwnd, cwp->message, cwp->wParam, cwp->lParam);
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hDll = hModule;
        // The statically linked CRT needs thread attach/detach notifications.
    }
    return TRUE;
}
