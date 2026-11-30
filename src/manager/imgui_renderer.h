#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include <functional>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;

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

    bool IsInitialized() const { return initialized_; }

private:
    HWND hwnd_ = nullptr;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGISwapChain* swap_chain_ = nullptr;
    bool initialized_ = false;

    bool CreateDeviceAndSwapChain();
    void CleanupDeviceAndSwapChain();
};

} // namespace wetype_skin
