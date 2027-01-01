#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include <functional>
#include <vector>
#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;
struct ID3D11ShaderResourceView;
struct ID3D11RenderTargetView;

namespace wetype_skin {

// ImGUI renderer wrapper - handles D3D11 initialization and ImGUI rendering
class ImGuiRenderer {
public:
    explicit ImGuiRenderer(HWND hwnd);
    ~ImGuiRenderer();

    // Initialize D3D11 and ImGUI
    bool Initialize();

    // Shutdown ImGUI and D3D11
    void Shutdown();

    // Begin frame, run callback, end frame and present
    void Render(std::function<void()> ui_callback);

    // Handle window resize
    void OnWindowResize(uint32_t width, uint32_t height);

    // Get device context for custom rendering if needed
    ID3D11DeviceContext* GetDeviceContext() const;

    // Get swap chain for advanced operations
    IDXGISwapChain* GetSwapChain() const;

    // Upload a BGRA preview image for ImGui::Image. The pixels are copied.
    bool UpdatePreviewTexture(const std::vector<uint8_t>& bgra_pixels,
                              uint32_t width, uint32_t height);
    void ClearPreviewTexture();
    void* GetPreviewTexture() const;

    bool IsInitialized() const { return initialized_; }

private:
    HWND hwnd_ = nullptr;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGISwapChain* swap_chain_ = nullptr;
    ID3D11RenderTargetView* render_target_ = nullptr;
    ID3D11ShaderResourceView* preview_texture_ = nullptr;
    bool initialized_ = false;

    bool CreateDeviceAndSwapChain();
    bool CreateRenderTarget();
    void ReleaseRenderTarget();
    void CleanupDeviceAndSwapChain();
};

} // namespace wetype_skin
