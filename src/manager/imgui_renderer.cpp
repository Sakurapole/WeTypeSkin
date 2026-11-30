#include "imgui_renderer.h"
#include <d3d11.h>
#include <dxgi.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include <array>

namespace wetype_skin {

ImGuiRenderer::ImGuiRenderer(HWND hwnd) : hwnd_(hwnd) {}

ImGuiRenderer::~ImGuiRenderer() {
    Shutdown();
}

bool ImGuiRenderer::Initialize() {
    if (initialized_) return true;

    if (!CreateDeviceAndSwapChain()) {
        return false;
    }

    // Setup ImGUI context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Load a Windows CJK font so UTF-8 Chinese labels and skin metadata render
    // as glyphs instead of replacement boxes. The common simplified range is
    // intentionally only about 2,500 characters and omits valid UI words such
    // as “浏览” and “渲染”, so use the full CJK range for correctness.
    // Keep system-font fallback order
    // portable across common Windows installations.
    const std::array<const char*, 4> cjk_font_paths = {
        "C:\\Windows\\Fonts\\simhei.ttf",
        "C:\\Windows\\Fonts\\msyh.ttf",
        "C:\\Windows\\Fonts\\Deng.ttf",
        "C:\\Windows\\Fonts\\SourceHanSansCN-Normal.ttf",
    };
    ImFont* cjk_font = nullptr;
    for (const char* path : cjk_font_paths) {
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;

        ImFontConfig font_config{};
        font_config.OversampleH = 2;
        font_config.OversampleV = 1;
        cjk_font = io.Fonts->AddFontFromFileTTF(
            path, 16.0f, &font_config, io.Fonts->GetGlyphRangesChineseFull());
        if (cjk_font) break;
    }
    if (!cjk_font) {
        io.Fonts->AddFontDefault();
    }

    // Light product-style theme: cool gray canvas, white surfaces, blue primary actions.
    ImGui::StyleColorsLight();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(20.0f, 18.0f);
    style.FramePadding = ImVec2(12.0f, 8.0f);
    style.ItemSpacing = ImVec2(10.0f, 10.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.WindowRounding = 0.0f;
    style.ChildRounding = 10.0f;
    style.FrameRounding = 7.0f;
    style.GrabRounding = 7.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 8.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;

    const ImVec4 canvas = ImVec4(0.945f, 0.961f, 0.980f, 1.0f);
    const ImVec4 surface = ImVec4(1.000f, 1.000f, 1.000f, 1.0f);
    const ImVec4 border = ImVec4(0.835f, 0.875f, 0.925f, 1.0f);
    const ImVec4 text = ImVec4(0.118f, 0.161f, 0.216f, 1.0f);
    const ImVec4 secondary = ImVec4(0.365f, 0.439f, 0.525f, 1.0f);
    const ImVec4 primary = ImVec4(0.145f, 0.388f, 0.922f, 1.0f);
    const ImVec4 primary_hover = ImVec4(0.098f, 0.322f, 0.820f, 1.0f);
    const ImVec4 primary_active = ImVec4(0.075f, 0.255f, 0.675f, 1.0f);
    const ImVec4 input = ImVec4(0.973f, 0.980f, 0.992f, 1.0f);
    style.Colors[ImGuiCol_WindowBg] = canvas;
    style.Colors[ImGuiCol_ChildBg] = surface;
    style.Colors[ImGuiCol_PopupBg] = surface;
    style.Colors[ImGuiCol_Border] = border;
    style.Colors[ImGuiCol_FrameBg] = input;
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.925f, 0.953f, 0.992f, 1.0f);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.875f, 0.922f, 0.988f, 1.0f);
    style.Colors[ImGuiCol_Text] = text;
    style.Colors[ImGuiCol_TextDisabled] = secondary;
    style.Colors[ImGuiCol_Button] = primary;
    style.Colors[ImGuiCol_ButtonHovered] = primary_hover;
    style.Colors[ImGuiCol_ButtonActive] = primary_active;
    style.Colors[ImGuiCol_Header] = ImVec4(0.875f, 0.922f, 0.988f, 1.0f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.820f, 0.886f, 0.980f, 1.0f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.760f, 0.847f, 0.969f, 1.0f);
    style.Colors[ImGuiCol_CheckMark] = primary;

    // Setup platform/renderer backends
    if (!ImGui_ImplWin32_Init(hwnd_)) {
        CleanupDeviceAndSwapChain();
        return false;
    }

    if (!ImGui_ImplDX11_Init(device_, context_)) {
        ImGui_ImplWin32_Shutdown();
        CleanupDeviceAndSwapChain();
        return false;
    }

    initialized_ = true;
    return true;
}

void ImGuiRenderer::Shutdown() {
    if (!initialized_) return;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceAndSwapChain();
    initialized_ = false;
}

bool ImGuiRenderer::CreateDeviceAndSwapChain() {
    if (!hwnd_) return false;

    RECT rect{};
    GetClientRect(hwnd_, &rect);
    UINT width = rect.right - rect.left;
    UINT height = rect.bottom - rect.top;

    if (width == 0 || height == 0) {
        width = 800;
        height = 600;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = width;
    sd.BufferDesc.Height = height;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd_;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;

    D3D_FEATURE_LEVEL featureLevels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL featureLevel;
    UINT createDeviceFlags = 0;
#ifdef _DEBUG
    createDeviceFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
        featureLevels, 2, D3D11_SDK_VERSION, &sd, &swap_chain_, &device_, &featureLevel, &context_);

    if (FAILED(hr)) {
        return false;
    }

    return true;
}

void ImGuiRenderer::CleanupDeviceAndSwapChain() {
    if (context_) {
        context_->ClearState();
        context_->Release();
        context_ = nullptr;
    }
    if (swap_chain_) {
        swap_chain_->Release();
        swap_chain_ = nullptr;
    }
    if (device_) {
        device_->Release();
        device_ = nullptr;
    }
}

void ImGuiRenderer::Render(std::function<void()> ui_callback) {
    if (!initialized_ || !device_ || !context_ || !swap_chain_) return;

    // Start ImGui frame
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    // Run UI callback
    if (ui_callback) {
        ui_callback();
    }

    // Rendering
    ImGui::Render();

    // Clear render target
    float clearColor[4] = {0.945f, 0.961f, 0.980f, 1.00f};
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Resource* backBuffer = nullptr;

    if (SUCCEEDED(swap_chain_->GetBuffer(0, __uuidof(ID3D11Resource), (LPVOID*)&backBuffer))) {
        if (SUCCEEDED(device_->CreateRenderTargetView(backBuffer, nullptr, &rtv))) {
            context_->OMSetRenderTargets(1, &rtv, nullptr);
            context_->ClearRenderTargetView(rtv, clearColor);
            rtv->Release();
        }
        backBuffer->Release();
    }

    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    swap_chain_->Present(1, 0); // VSync enabled
}

void ImGuiRenderer::OnWindowResize(uint32_t width, uint32_t height) {
    if (!initialized_ || !swap_chain_ || !context_ || !device_) return;

    if (width == 0 || height == 0) return;

    // Release old render target
    context_->OMSetRenderTargets(0, nullptr, nullptr);

    // Resize swap chain
    swap_chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);

    ImGui_ImplDX11_InvalidateDeviceObjects();
    ImGui_ImplDX11_CreateDeviceObjects();
}

ID3D11DeviceContext* ImGuiRenderer::GetDeviceContext() const {
    return context_;
}

IDXGISwapChain* ImGuiRenderer::GetSwapChain() const {
    return swap_chain_;
}

} // namespace wetype_skin
