#include "app_controller.h"
#include "tray_manager.h"
#include "imgui_renderer.h"
#include "common/skin_ipc.h"
#include "config_manager.h"
#include "preview_utils.h"
#include "renderer_hook.h"
#include "skin_library.h"
#include "ssf/ssf_parser.h"
#include <imgui.h>
#include <imgui_impl_win32.h>

// The backend header intentionally hides this declaration to avoid requiring
// Win32 types from consumers; this translation unit already includes windows.h.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#include <windows.h>
#include <commdlg.h>
#include <vector>
#include <algorithm>
#include <cstring>

// Helper macros for getting parameters from LPARAM/WPARAM
#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

namespace wetype_skin {

namespace {

WeTypeSkinApp* g_app_instance = nullptr;

std::string Utf8FromWide(const std::wstring& value) {
    if (value.empty()) return {};

    const int input_length = static_cast<int>(value.size());
    int output_length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), input_length,
        nullptr, 0, nullptr, nullptr);
    if (output_length <= 0) {
        output_length = WideCharToMultiByte(
            CP_UTF8, 0, value.data(), input_length, nullptr, 0, nullptr, nullptr);
    }
    if (output_length <= 0) return {};

    std::string result(static_cast<size_t>(output_length), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.data(), input_length, result.data(), output_length,
        nullptr, nullptr);
    return result;
}

// Window procedure trampoline
LRESULT CALLBACK WindowProcTrampoline(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CREATE) {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }

    WeTypeSkinApp* app = reinterpret_cast<WeTypeSkinApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (app) {
        return app->OnWindowMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

// Global state for skin management (from original main.cpp)
struct AppState {
    std::wstring app_dir;
    std::vector<std::wstring> skin_files;
    std::wstring current_ssf_path;
    SsfSkin preview_skin;
    bool has_preview_skin = false;
    std::wstring status_message = L"就绪：请选择一个皮肤文件";
    int selected_skin_index = -1;
    std::unique_ptr<ConfigManager> config;
    uint32_t preview_width = 0;
    uint32_t preview_height = 0;
    float preview_pinyin_x = 20.0f;
    float preview_pinyin_y = 20.0f;
    float preview_candidate_x = 20.0f;
    float preview_candidate_y = 70.0f;

    // IPC & Hook state
    HANDLE h_shared_map = nullptr;
    SharedSkinConfig* p_shared_cfg = nullptr;
    uint32_t generation = 1;
    bool autostart = false;
    std::wstring requested_path;
    ULONGLONG confirm_deadline = 0;
    ULONGLONG next_notification = 0;

    RendererHook hook;
    HANDLE host_process = nullptr;
    HANDLE host_stop = nullptr;
    HWND renderer_window = nullptr;
    DWORD hooked_thread_id = 0;
    DWORD hooked_pid = 0;
};

static AppState g_state;

namespace {

constexpr UINT_PTR kHookWatchdogTimerId = 0x5754;

struct RendererWindowContext {
    HWND hwnd = nullptr;
    DWORD thread_id = 0;
    DWORD process_id = 0;
};

BOOL CALLBACK EnumRendererWindows(HWND hwnd, LPARAM parameter) {
    auto* context = reinterpret_cast<RendererWindowContext*>(parameter);
    wchar_t class_name[128] = {};
    if (GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name))) <= 0) {
        return TRUE;
    }

    const bool fallback = !context->hwnd && wcscmp(class_name, L"wetype.renderer.window") == 0;
    if (wcsstr(class_name, L"WeType.NativeCandidate") || fallback) {
        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(hwnd, &process_id);
        USHORT machine{};
        if (fallback && !QueryRendererMachine(process_id, machine)) return TRUE;
        if (thread_id != 0) {
            context->hwnd = hwnd;
            context->thread_id = thread_id;
            context->process_id = process_id;
            if (wcscmp(class_name, kWeTypeCandidateClass) == 0) return FALSE;
        }
    }
    return TRUE;
}

bool FindRendererThread(RendererWindowContext& context) {
    HWND candidate = FindWindowW(kWeTypeCandidateClass, nullptr);
    if (candidate) {
        context.hwnd = candidate;
        context.thread_id = GetWindowThreadProcessId(candidate, &context.process_id);
        return context.thread_id != 0;
    }
    EnumWindows(EnumRendererWindows, reinterpret_cast<LPARAM>(&context));
    return context.thread_id != 0;
}

bool IsAttached() {
    DWORD pid = 0;
    return (g_state.hook.Installed() || g_state.host_process) &&
           GetWindowThreadProcessId(g_state.renderer_window, &pid) == g_state.hooked_thread_id &&
           pid == g_state.hooked_pid;
}

void DetachHookFromRenderer() {
    g_state.confirm_deadline = 0;
    if (!g_state.renderer_window) return;
    PublishSkinConfig(*g_state.p_shared_cfg, 0, {}, ++g_state.generation);
    // Let the owner thread restore the renderer before removing its message hook.
    if (IsAttached()) {
        DWORD_PTR ignored = 0;
        SendMessageTimeoutW(g_state.renderer_window, WM_NULL, 0, 0,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &ignored);
    }
    if (g_state.host_process) {
        SetEvent(g_state.host_stop);
        WaitForSingleObject(g_state.host_process, 500);
        CloseHandle(g_state.host_process);
        CloseHandle(g_state.host_stop);
        g_state.host_process = nullptr;
        g_state.host_stop = nullptr;
    }
    g_state.hook.Reset();
    g_state.renderer_window = nullptr;
    g_state.hooked_thread_id = 0;
    g_state.hooked_pid = 0;
}

DWORD StartX64Host() {
    const auto exe = g_state.app_dir + L"\\x64\\WeTypeSkinHost.exe";
    const auto eventName = HostStopEventName(GetCurrentProcessId());
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    if (!stop) return GetLastError();
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(stop);
        return ERROR_BUSY;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                        g_state.app_dir.c_str(), &startup, &process)) {
        const DWORD error = GetLastError();
        CloseHandle(stop);
        return error;
    }
    CloseHandle(process.hThread);
    g_state.host_process = process.hProcess;
    g_state.host_stop = stop;
    return ERROR_SUCCESS;
}

void PublishRequestedSkin() {
    PublishSkinConfig(*g_state.p_shared_cfg, g_state.hooked_thread_id,
                      g_state.requested_path, ++g_state.generation, g_state.renderer_window);
}

bool AttachHookToRenderer(const RendererWindowContext& renderer, std::wstring& status) {
    USHORT machine{};
    if (!QueryRendererMachine(renderer.process_id, machine)) {
        status = L"无法检查微信输入法渲染进程";
        return false;
    }
    if (const auto* error = RendererArchitectureError(machine)) {
        status = error;
        return false;
    }
    const bool useHost = RequiresX64Host(machine);
    if (!useHost) {
        const DWORD error = g_state.hook.Install(renderer.thread_id);
        if (error != ERROR_SUCCESS) {
            status = L"加载或挂载 WeTypeSkinHook.dll 失败（错误码：" + std::to_wstring(error) + L"）";
            return false;
        }
    }
    g_state.hooked_thread_id = renderer.thread_id;
    g_state.hooked_pid = renderer.process_id;
    g_state.renderer_window = renderer.hwnd;
    PublishRequestedSkin();
    if (useHost) {
        const DWORD error = StartX64Host();
        if (error != ERROR_SUCCESS) {
            status = L"无法启动 x64 兼容组件，请检查安装目录中的 x64 文件夹（错误码：" +
                     std::to_wstring(error) + L"）";
            return false;
        }
    }
    return true;
}

} // namespace

WeTypeSkinApp::WeTypeSkinApp() = default;

WeTypeSkinApp::~WeTypeSkinApp() {
    KillTimer(hwnd_main_, kHookWatchdogTimerId);
    DetachHookFromRenderer();
    if (g_state.p_shared_cfg) UnmapViewOfFile(g_state.p_shared_cfg);
    if (g_state.h_shared_map) CloseHandle(g_state.h_shared_map);
    if (tray_) {
        tray_.reset();
    }
    if (imgui_) {
        imgui_->Shutdown();
        imgui_.reset();
    }
    if (hwnd_main_) {
        DestroyWindow(hwnd_main_);
    }
}

bool WeTypeSkinApp::Initialize(HINSTANCE hInstance, bool start_hidden) {
    hinstance_ = hInstance;
    g_app_instance = this;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Initialize IPC
    g_state.app_dir = GetModuleDir(nullptr);
    g_state.config = std::make_unique<ConfigManager>(g_state.app_dir);
    g_state.h_shared_map = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(SharedSkinConfig), kSharedMemName);

    if (!g_state.h_shared_map) return false;

    g_state.p_shared_cfg = static_cast<SharedSkinConfig*>(
        MapViewOfFile(g_state.h_shared_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedSkinConfig)));

    if (!g_state.p_shared_cfg) return false;

    PublishSkinConfig(*g_state.p_shared_cfg, 0, {}, g_state.generation);

    // Create main window
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProcTrampoline;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WeTypeSkinMgr_ModernUI";

    if (!RegisterClassExW(&wc)) return false;

    hwnd_main_ = CreateWindowExW(
        0, wc.lpszClassName,
        L"WeType Skin Manager - 异形皮肤引擎",
        WS_OVERLAPPEDWINDOW | WS_MINIMIZEBOX,
         CW_USEDEFAULT, CW_USEDEFAULT, 1200, 1040,
        nullptr, nullptr, hInstance, this);

    if (!hwnd_main_) return false;

    // Initialize ImGUI renderer
    imgui_ = std::make_unique<ImGuiRenderer>(hwnd_main_);
    if (!imgui_->Initialize()) {
        return false;
    }

    // Initialize tray manager
    tray_ = std::make_unique<TrayManager>(hwnd_main_);
    if (!tray_->AddTrayIcon(L"WeType Skin Manager")) {
        return false;
    }
    // Migrate existing users from the old registry value (bare EXE path) to
    // the quiet startup command line without changing whether autostart is on.
    g_state.autostart = TrayManager::IsAutoStartEnabled();
    if (g_state.autostart) {
        TrayManager::SetAutoStartEnabled(true);
    }

    // Load disk config and skins
    bool enabled = false;
    std::wstring ssf_path;
    if (LoadDiskConfig(g_state.app_dir, enabled, ssf_path, g_state.generation)) {
        g_state.current_ssf_path = ssf_path;
    }

    ScanSkinsAndUpdateUI();
    if (enabled) {
        if (g_state.has_preview_skin && _wcsicmp(ssf_path.c_str(), g_state.current_ssf_path.c_str()) == 0) {
            ApplySelectedSkin();
        } else {
            DisableSkin();
            SetStatus(L"上次使用的皮肤无法加载，请重新选择");
        }
    }

    ShowWindow(hwnd_main_, start_hidden ? SW_HIDE : SW_SHOW);
    UpdateWindow(hwnd_main_);

    return true;
}

int WeTypeSkinApp::RunMessageLoop() {
    MSG msg{};
    while (!should_quit_) {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);

            if (msg.message == WM_QUIT) {
                should_quit_ = true;
                break;
            }
        } else if (pending_frames_ && IsWindowVisible(hwnd_main_) && !IsIconic(hwnd_main_)) {
            --pending_frames_;
            imgui_->Render([this]() { RenderMainUI(); });
        } else {
            WaitMessage();
        }
    }
    return 0;
}

void WeTypeSkinApp::OnTrayMessage(UINT uMsg) {
    if (!tray_) return;

    switch (uMsg) {
    case WM_LBUTTONUP:
        tray_->ShowMainWindow();
        break;

    case WM_RBUTTONUP: {
        // Shell_NotifyIcon passes the icon id in wParam, not the cursor
        // position. Resolve the current screen coordinates explicitly; using
        // GET_X/Y_LPARAM(wParam) places the menu near y=0.
        POINT cursor_position{};
        if (!GetCursorPos(&cursor_position)) {
            break;
        }

        HMENU hMenu = CreatePopupMenu();
        AppendMenuW(hMenu, MF_STRING, 1, L"Show");
        AppendMenuW(hMenu, MF_STRING, 2, L"Settings");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        g_state.autostart = TrayManager::IsAutoStartEnabled();
        AppendMenuW(hMenu, MF_STRING, 3, g_state.autostart ? L"Disable Autostart" : L"Enable Autostart");
        AppendMenuW(hMenu, MF_STRING, 4, L"Disable Skin");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hMenu, MF_STRING, 5, L"Exit");

        SetForegroundWindow(hwnd_main_);
        int cmd = TrackPopupMenu(
            hMenu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_RIGHTBUTTON,
            cursor_position.x, cursor_position.y, 0, hwnd_main_, nullptr);
        // Required by the shell after TrackPopupMenu so the owning window
        // receives the expected activation cleanup message.
        PostMessageW(hwnd_main_, WM_NULL, 0, 0);
        DestroyMenu(hMenu);

        switch (cmd) {
        case 1:
            tray_->ShowMainWindow();
            break;
        case 2:
            // Show settings dialog (future)
            break;
        case 3:
            if (TrayManager::SetAutoStartEnabled(!g_state.autostart)) g_state.autostart = !g_state.autostart;
            pending_frames_ = 2;
            break;
        case 4:
            DisableSkin();
            break;
        case 5:
            should_quit_ = true;
            PostQuitMessage(0);
            break;
        }
        break;
    }
    }
}

LRESULT WeTypeSkinApp::OnWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_SETFOCUS) g_state.autostart = TrayManager::IsAutoStartEnabled();
    // ImGui can split press/release events and popup layout across frames.
    if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
        (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_MOUSELEAVE ||
        msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_SHOWWINDOW ||
        msg == WM_SIZE || msg == WM_PAINT || msg == WM_DPICHANGED) {
        pending_frames_ = 3;
    }
    // Forward input messages to ImGui before handling application-specific messages.
    // Without this call the UI is rendered but all widgets are non-interactive.
    if (imgui_ && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wParam == kHookWatchdogTimerId && !g_state.requested_path.empty()) {
            if (!IsAttached()) {
                TryApplySkin();
            } else if (g_state.host_process && WaitForSingleObject(g_state.host_process, 0) != WAIT_TIMEOUT) {
                DWORD error = 0;
                GetExitCodeProcess(g_state.host_process, &error);
                DisableSkin();
                SetStatus(L"x64 兼容组件已退出，请检查 x64 文件夹后重试（错误码：" +
                          std::to_wstring(error) + L"）");
            } else if (g_state.confirm_deadline) {
                CheckActivation();
            }
        }
        return 0;

    case WM_SIZE: {
        if (imgui_) {
            int width = GET_X_LPARAM(lParam);
            int height = GET_Y_LPARAM(lParam);
            imgui_->OnWindowResize(width, height);
        }
        break;
    }

    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_MINIMIZE) {
            if (tray_) {
                tray_->HideToTray();
                return 0; // Don't minimize to taskbar
            }
        }
        break;

    case WM_APP + 1: // WM_TRAY_MESSAGE equivalent
        // wParam is the tray icon id and lParam is the shell mouse event;
        // tray-menu coordinates are obtained with GetCursorPos above.
        OnTrayMessage(static_cast<UINT>(lParam));
        return 0;

    case WM_CLOSE:
        // Hide to tray instead of closing
        if (tray_) {
            tray_->HideToTray();
            return 0;
        }
        break;

    case WM_DESTROY:
        should_quit_ = true;
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void WeTypeSkinApp::RenderMainUI() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);

    ImGui::Begin("##MainWindow", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);

    // Skin selection card --------------------------------------------------
    ImGui::BeginChild("SkinSelectionCard", ImVec2(0, 136), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextUnformatted("选择皮肤");
    ImGui::TextDisabled("选择一个 .ssf 文件，预览信息会立即更新");
    ImGui::Spacing();

    if (g_state.skin_files.empty()) {
        g_state.selected_skin_index = -1;
    } else if (g_state.selected_skin_index < 0 ||
               g_state.selected_skin_index >= static_cast<int>(g_state.skin_files.size())) {
        g_state.selected_skin_index = 0;
        OnSkinComboChanged(g_state.selected_skin_index);
    }

    const float browse_width = 132.0f;
    ImGui::SetNextItemWidth(-browse_width - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::Combo("##SkinSelector", &g_state.selected_skin_index,
                     [](void*, int idx, const char** out_text) {
                         if (idx >= 0 && idx < static_cast<int>(g_state.skin_files.size())) {
                             static std::string label;
                             const auto& file = g_state.skin_files[idx];
                             const size_t found = file.find_last_of(L"\\/");
                             const std::wstring filename =
                                 (found != std::wstring::npos) ? file.substr(found + 1) : file;
                             label = Utf8FromWide(filename);
                             *out_text = label.c_str();
                             return true;
                         }
                         return false;
                     },
                     nullptr, static_cast<int>(g_state.skin_files.size()))) {
        OnSkinComboChanged(g_state.selected_skin_index);
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.950f, 0.980f, 1.000f, 1.0f));
    const bool browse_clicked = ImGui::Button("浏览 .ssf", ImVec2(browse_width, 0));
    ImGui::PopStyleColor();
    if (browse_clicked) {
        BrowseSkinFile();
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Preview card ---------------------------------------------------------
    ImGui::BeginChild("PreviewCard", ImVec2(0, -182), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextUnformatted("皮肤预览");
    ImGui::TextDisabled("当前选中皮肤的效果与基本信息");
    ImGui::Separator();

    if (g_state.has_preview_skin) {
        if (imgui_ && imgui_->GetPreviewTexture() != nullptr) {
            const float image_width = static_cast<float>(g_state.preview_width);
            const float image_height = static_cast<float>(g_state.preview_height);
            ImGui::BeginChild("PreviewCanvas", ImVec2(0, image_height + 18.0f), true,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::SetCursorPosX(std::max(0.0f,
                (ImGui::GetContentRegionAvail().x - image_width) * 0.5f));
            const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
            ImGui::Image(reinterpret_cast<ImTextureID>(imgui_->GetPreviewTexture()),
                         ImVec2(image_width, image_height));

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const auto to_color = [](const D2D1_COLOR_F& color) {
                return ImGui::ColorConvertFloat4ToU32(
                    ImVec4(color.r, color.g, color.b, 1.0f));
            };
            draw_list->AddText(ImVec2(canvas_pos.x + g_state.preview_pinyin_x,
                                      canvas_pos.y + g_state.preview_pinyin_y),
                               to_color(g_state.preview_skin.pinyinColor), "ce si");
            draw_list->AddText(ImVec2(canvas_pos.x + g_state.preview_candidate_x,
                                      canvas_pos.y + g_state.preview_candidate_y),
                               to_color(g_state.preview_skin.zhongwenFirstColor), "1测试");
            draw_list->AddText(ImVec2(canvas_pos.x + g_state.preview_candidate_x + 58.0f,
                                      canvas_pos.y + g_state.preview_candidate_y),
                               to_color(g_state.preview_skin.zhongwenColor), "2测速   3册子   4册丝   5测丝");
            ImGui::EndChild();
            ImGui::Spacing();
        }

        if (ImGui::BeginTable("SkinMetadata", 2,
                              ImGuiTableFlags_SizingStretchProp |
                                  ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 110.0f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

            const std::string skin_name = Utf8FromWide(g_state.preview_skin.skinName);
            const std::string skin_author = Utf8FromWide(g_state.preview_skin.skinAuthor);
            const std::string font_name = Utf8FromWide(g_state.preview_skin.fontCh);

            auto metadata_row = [](const char* label, const char* value) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("%s", label);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextWrapped("%s", value);
            };
            metadata_row("名称", skin_name.c_str());
            metadata_row("作者", skin_author.c_str());
            metadata_row("字体", font_name.c_str());

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("字号");
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%d px", g_state.preview_skin.fontSize);
            ImGui::EndTable();
        }
    } else {
        ImGui::Spacing();
        ImGui::TextDisabled("尚未加载皮肤");
        ImGui::TextWrapped("请从上方选择皮肤，或点击“浏览 .ssf”打开文件。");
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Action and status card ----------------------------------------------
    ImGui::BeginChild("ActionCard", ImVec2(0, 148), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextUnformatted("操作");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 156.0f);
    bool autostart = g_state.autostart;
    if (ImGui::Checkbox("启用开机自启", &autostart)) {
        const bool saved = TrayManager::SetAutoStartEnabled(autostart);
        if (saved) g_state.autostart = autostart;
        SetStatus(saved ? (autostart ? L"已启用开机自启" : L"已禁用开机自启")
                        : L"保存开机自启设置失败");
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.950f, 0.980f, 1.000f, 1.0f));
    const bool apply_clicked = ImGui::Button("应用皮肤", ImVec2(150, 40));
    ImGui::PopStyleColor();
    if (apply_clicked) {
        ApplySelectedSkin();
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.925f, 0.941f, 0.965f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.855f, 0.890f, 0.941f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.780f, 0.835f, 0.910f, 1.0f));
    if (ImGui::Button("禁用皮肤", ImVec2(150, 40))) {
        DisableSkin();
    }
    ImGui::PopStyleColor(3);

    ImGui::Separator();
    const std::string status = Utf8FromWide(g_state.status_message);
    ImGui::TextWrapped("状态：%s", status.c_str());
    ImGui::EndChild();

    ImGui::End();
}

void WeTypeSkinApp::ScanSkinsAndUpdateUI() {
    g_state.skin_files.clear();

    auto scan_dir = [](const std::wstring& dir) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((dir + L"\\*.ssf").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    g_state.skin_files.push_back(dir + L"\\" + fd.cFileName);
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    };

    scan_dir(g_state.app_dir + L"\\skins");
    scan_dir(g_state.app_dir + L"\\..\\skins");

    if (g_state.config) {
        const int saved_count = std::clamp(
            g_state.config->GetInt(L"SkinLibrary", L"Count", 0), 0, 4096);
        for (int index = 0; index < saved_count; ++index) {
            const std::wstring path = g_state.config->GetString(
                L"SkinLibrary", L"Path" + std::to_wstring(index));
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                AddUniqueSkinPath(g_state.skin_files, path);
            }
        }
    }

    // Older installations can have only active_skin.ini and no library yet.
    if (!g_state.current_ssf_path.empty() &&
        GetFileAttributesW(g_state.current_ssf_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        AddUniqueSkinPath(g_state.skin_files, g_state.current_ssf_path);
    }
    if (!g_state.skin_files.empty()) {
        g_state.selected_skin_index = 0;
        if (!g_state.current_ssf_path.empty()) {
            for (size_t index = 0; index < g_state.skin_files.size(); ++index) {
                if (_wcsicmp(g_state.skin_files[index].c_str(),
                             g_state.current_ssf_path.c_str()) == 0) {
                    g_state.selected_skin_index = static_cast<int>(index);
                    break;
                }
            }
        }
        OnSkinComboChanged(g_state.selected_skin_index);
    } else {
        g_state.selected_skin_index = -1;
        g_state.has_preview_skin = false;
        g_state.current_ssf_path.clear();
        if (imgui_) imgui_->ClearPreviewTexture();
        g_state.preview_width = 0;
        g_state.preview_height = 0;
        SetStatus(L"未找到 .ssf 皮肤文件，请点击“浏览 .ssf...”选择");
    }
}

void WeTypeSkinApp::OnSkinComboChanged(int selected_index) {
    if (selected_index < 0 || selected_index >= static_cast<int>(g_state.skin_files.size())) {
        return;
    }

    std::wstring err;
    SsfSkin skin;
    if (!LoadSsfSkin(g_state.skin_files[selected_index], skin, &err)) {
        g_state.has_preview_skin = false;
        if (imgui_) imgui_->ClearPreviewTexture();
        g_state.preview_width = 0;
        g_state.preview_height = 0;
        SetStatus(L"加载皮肤失败：" + err);
        return;
    }

    g_state.preview_skin = std::move(skin);
    g_state.has_preview_skin = true;
    g_state.current_ssf_path = g_state.skin_files[selected_index];
    UpdatePreviewImage();
    SetStatus(L"已加载皮肤：" + g_state.preview_skin.skinName);
}

void WeTypeSkinApp::BrowseSkinFile() {
    wchar_t file_buffer[MAX_PATH * 2] = {};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_main_;
    dialog.lpstrFilter = L"搜狗输入法皮肤 (*.ssf)\0*.ssf\0所有文件 (*.*)\0*.*\0";
    dialog.lpstrFile = file_buffer;
    dialog.nMaxFile = static_cast<DWORD>(std::size(file_buffer));
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&dialog)) {
        if (CommDlgExtendedError() != 0) {
            SetStatus(L"打开文件对话框失败，错误码：" +
                      std::to_wstring(CommDlgExtendedError()));
        }
        return;
    }

    const std::wstring selected_path = file_buffer;
    const bool added = AddUniqueSkinPath(g_state.skin_files, selected_path);
    if (added) {
        SaveSkinLibrary();
    }

    const auto selected = std::find_if(g_state.skin_files.begin(), g_state.skin_files.end(),
        [&selected_path](const std::wstring& path) {
            return _wcsicmp(path.c_str(), selected_path.c_str()) == 0;
        });
    g_state.selected_skin_index = static_cast<int>(selected - g_state.skin_files.begin());
    OnSkinComboChanged(g_state.selected_skin_index);
}

void WeTypeSkinApp::SaveSkinLibrary() {
    if (!g_state.config) return;
    g_state.config->SetInt(L"SkinLibrary", L"Count",
                           static_cast<int>(g_state.skin_files.size()));
    for (size_t index = 0; index < g_state.skin_files.size(); ++index) {
        g_state.config->SetString(L"SkinLibrary", L"Path" + std::to_wstring(index),
                                  g_state.skin_files[index]);
    }
}

void WeTypeSkinApp::UpdatePreviewImage() {
    if (!imgui_ || !g_state.has_preview_skin) return;
    SkinImage preview_image;
    if (!BuildSkinPreviewImage(g_state.preview_skin, preview_image, 900)) {
        imgui_->ClearPreviewTexture();
        g_state.preview_width = 0;
        g_state.preview_height = 0;
        g_state.preview_pinyin_x = 20.0f;
        g_state.preview_pinyin_y = 20.0f;
        g_state.preview_candidate_x = 20.0f;
        g_state.preview_candidate_y = 70.0f;
        return;
    }

    const uint32_t image_width = preview_image.width;
    const uint32_t image_height = preview_image.height;
    if (imgui_->UpdatePreviewTexture(preview_image.pixels, image_width, image_height)) {
        g_state.preview_width = image_width;
        g_state.preview_height = image_height;
        const SkinScheme* scheme = g_state.preview_skin.BestHorizontalScheme();
        const float scale = 1.0f;
        if (scheme && scheme->isSplit) {
            const float pyHeight = static_cast<float>(
                std::max(scheme->pinyinPic.height,
                    static_cast<uint32_t>(std::max(0, scheme->pinyinMarge.top +
                        scheme->pinyinMarge.bottom)) +
                    static_cast<uint32_t>(g_state.preview_skin.fontSize * 1.22f + 0.5f)));
            g_state.preview_pinyin_x = scheme->pinyinMarge.left * scale;
            g_state.preview_pinyin_y = scheme->pinyinMarge.top * scale;
            g_state.preview_candidate_x = scheme->zhongwenMarge.left * scale;
            g_state.preview_candidate_y = pyHeight * scale +
                                          scheme->zhongwenMarge.top * scale;
        } else if (scheme) {
            const float fontHeight = g_state.preview_skin.fontSize * 1.22f * scale;
            g_state.preview_pinyin_x = scheme->pinyinMarge.left * scale;
            g_state.preview_pinyin_y = scheme->pinyinMarge.top * scale;
            g_state.preview_candidate_x = scheme->zhongwenMarge.left * scale;
            g_state.preview_candidate_y =
                (scheme->pinyinMarge.top + scheme->pinyinMarge.bottom +
                 scheme->zhongwenMarge.top) * scale + fontHeight;
        }
    }
}

void WeTypeSkinApp::SetStatus(const std::wstring& message) {
    if (g_state.status_message == message) return;
    g_state.status_message = message;
    pending_frames_ = 2;
}

void WeTypeSkinApp::ApplySelectedSkin() {
    if (!g_state.has_preview_skin || g_state.current_ssf_path.empty()) {
        SetStatus(L"请先选择并加载一个有效的 .ssf 皮肤文件");
        return;
    }
    if (!g_state.p_shared_cfg) {
        SetStatus(L"皮肤配置共享内存尚未初始化");
        return;
    }

    g_state.requested_path = g_state.current_ssf_path;
    TryApplySkin();
}

void WeTypeSkinApp::TryApplySkin() {
    if (IsAttached()) {
        PublishRequestedSkin();
        SendNotifyMessageW(g_state.renderer_window, WM_NULL, 0, 0);
    } else {
        DetachHookFromRenderer();
        RendererWindowContext renderer{};
        if (!FindRendererThread(renderer)) {
            SetStatus(L"等待微信输入法候选窗出现并检查架构");
            SetTimer(hwnd_main_, kHookWatchdogTimerId, 600, nullptr);
            return;
        }
        std::wstring status;
        if (!AttachHookToRenderer(renderer, status)) {
            DisableSkin();
            SetStatus(status);
            return;
        }
        // The companion sends its own notification once it has installed the hook.
        if (!g_state.host_process) SendNotifyMessageW(g_state.renderer_window, WM_NULL, 0, 0);
    }

    // Initial image decoding can take longer than one frame. Keep the manager
    // responsive, and only persist a generation the renderer actually loaded.
    const auto now = GetTickCount64();
    g_state.confirm_deadline = now + 5000;
    g_state.next_notification = now + 1000;
    SetTimer(hwnd_main_, kHookWatchdogTimerId, 100, nullptr);
    SetStatus(L"正在加载皮肤");
}

void WeTypeSkinApp::CheckActivation() {
    if (g_state.p_shared_cfg->failed_sequence == g_state.p_shared_cfg->sequence) {
        DisableSkin();
        SetStatus(L"微信输入法渲染进程加载皮肤失败，请检查皮肤文件和渲染组件");
        return;
    }
    if (g_state.p_shared_cfg->applied_sequence != g_state.p_shared_cfg->sequence) {
        const auto now = GetTickCount64();
        if (now < g_state.confirm_deadline) {
            // A new request may arrive while a previous skin is still decoding.
            if (now >= g_state.next_notification) {
                SendNotifyMessageW(g_state.renderer_window, WM_NULL, 0, 0);
                g_state.next_notification = now + 1000;
            }
            return;
        }
        DisableSkin();
        SetStatus(L"渲染进程未确认皮肤加载，请稍后重试");
        return;
    }
    g_state.confirm_deadline = 0;
    const bool saved = SaveDiskConfig(g_state.app_dir, true, g_state.requested_path, g_state.generation);
    SetTimer(hwnd_main_, kHookWatchdogTimerId, 1500, nullptr);
    const auto active = g_state.host_process ? L"皮肤已应用，正在使用 x64 微信输入法兼容组件"
                                             : L"皮肤已应用并挂载到微信输入法渲染进程";
    SetStatus(saved ? active : L"皮肤已应用，但配置保存失败");
    if (tray_) tray_->UpdateTrayIcon(L"Skin active");
}

void WeTypeSkinApp::DisableSkin() {
    if (!g_state.p_shared_cfg) {
        SetStatus(L"皮肤配置共享内存尚未初始化");
        return;
    }

    KillTimer(hwnd_main_, kHookWatchdogTimerId);
    g_state.requested_path.clear();
    DetachHookFromRenderer();
    // Preserve the selected path so re-enabling does not lose the current skin.
    const bool saved = SaveDiskConfig(g_state.app_dir, false, g_state.current_ssf_path, g_state.generation);
    SetStatus(saved ? L"已禁用皮肤，已恢复原生候选框外观" : L"皮肤已禁用，但配置保存失败");

    if (tray_) {
        tray_->UpdateTrayIcon(L"Skin disabled");
    }
}

} // namespace wetype_skin
