#pragma once
#include <windows.h>

namespace wetype_skin {

// Initialize IAT + Direct2D COM VTable hooks inside wetype_renderer.exe UI thread
void EnsureRendererHooksInstalled(HMODULE hSelfModule);

// Unhook everything and destroy backdrop window cleanly on detach
void UninstallRendererHooks();

// Poll shared config / reload event on UI thread
void CheckAndReloadSkinConfig();

// Notify window visibility changes observed in WH_CALLWNDPROC
void OnCandidateWndProcMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

} // namespace wetype_skin
