#pragma once
#include <windows.h>

namespace wetype_skin {

// The manager sends WM_NULL to apply or retire a generation on the UI thread.
void SyncRendererConfig(HMODULE hSelfModule);

// Notify window visibility changes observed in WH_CALLWNDPROC
void OnCandidateWndProcMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

} // namespace wetype_skin
