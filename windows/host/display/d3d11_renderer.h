#ifndef VSCREEN_HOST_D3D11_RENDERER_H
#define VSCREEN_HOST_D3D11_RENDERER_H

#include "com_ptr.h"
#include "touch_mapper.h"
#include "vscreen_protocol.h"

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>

#include <cstdint>
#include <string>
#include <vector>

namespace vscreen::host {

enum class RenderResult {
    Ok,
    Occluded,
    DeviceLost,
    Error,
};

struct RendererOptions {
    HWND hwnd = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    proto::PixelFormat format = proto::PixelFormat::Xrgb8888;
    bool allow_warp = false;
    std::wstring shader_path;
};

/*
 * D3D11 渲染器。所有方法必须由拥有它的渲染线程调用；窗口线程不得直接
 * 访问 GPU 资源。构造函数/析构函数之外不抛异常。
 */
class D3D11Renderer {
public:
    D3D11Renderer() = default;
    ~D3D11Renderer();
    D3D11Renderer(const D3D11Renderer &) = delete;
    D3D11Renderer &operator=(const D3D11Renderer &) = delete;

    bool Initialize(const RendererOptions &options, std::wstring *error);
    void Shutdown();
    bool Resize(uint32_t client_width, uint32_t client_height,
                std::wstring *error);

    /*
     * staging 使用 target_pitch 行跨度；dirty 指定的区域已经复制到 staging。
     * 返回 Occluded 时调用方应停止消费 dirty，直到 TestPresent 恢复。
     */
    RenderResult Render(const uint8_t *staging, uint32_t staging_pitch,
                        const std::vector<proto::DirtyRect> &dirty,
                        const touch::Viewport &viewport, bool linear_filter,
                        uint64_t *uploaded_bytes, std::wstring *error);

    bool TestPresent();

    bool initialized() const
    {
        return device_.Get() != nullptr && swap_chain_.Get() != nullptr;
    }
    bool hardware() const { return hardware_; }
    const std::wstring &adapter_name() const { return adapter_name_; }
    const std::wstring &backend_name() const { return backend_name_; }
    uint32_t texture_width() const { return texture_width_; }
    uint32_t texture_height() const { return texture_height_; }
    uint32_t target_pitch() const { return target_pitch_; }

private:
    bool CreateDevice(std::wstring *error);
    bool CreateSwapChain(std::wstring *error);
    bool CreateShaders(std::wstring *error);
    bool CreateSourceTexture(std::wstring *error);
    bool CreateRenderTarget(std::wstring *error);
    bool UploadDirty(const uint8_t *staging, uint32_t staging_pitch,
                     const std::vector<proto::DirtyRect> &dirty,
                     uint64_t *uploaded_bytes, std::wstring *error);
    void Draw(const touch::Viewport &viewport, bool linear_filter,
              std::wstring *error);

    RendererOptions options_{};
    bool hardware_ = false;
    bool warp_ = false;
    std::wstring adapter_name_;
    std::wstring backend_name_;

    uint32_t texture_width_ = 0;
    uint32_t texture_height_ = 0;
    uint32_t target_pitch_ = 0;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swap_chain_;
    ComPtr<ID3D11RenderTargetView> render_target_;
    ComPtr<ID3D11Texture2D> source_texture_;
    ComPtr<ID3D11ShaderResourceView> source_view_;
    ComPtr<ID3D11VertexShader> vertex_shader_;
    ComPtr<ID3D11PixelShader> pixel_shader_;
    ComPtr<ID3D11InputLayout> input_layout_;
    ComPtr<ID3D11Buffer> vertex_buffer_;
    ComPtr<ID3D11Buffer> constant_buffer_;
    ComPtr<ID3D11RasterizerState> rasterizer_state_;
};

} // namespace vscreen::host

#endif
