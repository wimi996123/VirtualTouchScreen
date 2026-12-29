#include "d3d11_renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace vscreen::host {
namespace {

struct Vertex {
    float position[2];
    float uv[2];
};

struct FrameConstants {
    float dest[4];
    float client[4];
    uint32_t format;
    uint32_t linear;
    uint32_t width;
    uint32_t height;
    uint32_t pad[4];
};
static_assert(sizeof(FrameConstants) % 16 == 0, "constant buffer alignment");

std::wstring HResultText(HRESULT hr)
{
    wchar_t buffer[64] = {};
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]),
                  L"HRESULT 0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
}

std::wstring BlobText(ID3DBlob *blob)
{
    if (!blob || !blob->GetBufferPointer()) {
        return L"(no compiler message)";
    }
    const char *text = static_cast<const char *>(blob->GetBufferPointer());
    const int wide_length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (wide_length <= 1) {
        return L"(compiler message was not valid UTF-8)";
    }
    std::wstring result(static_cast<size_t>(wide_length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), wide_length);
    return result;
}

DXGI_FORMAT TextureFormat(proto::PixelFormat format)
{
    switch (format) {
    case proto::PixelFormat::Rgb565: return DXGI_FORMAT_R16_UINT;
    case proto::PixelFormat::Rgb888: return DXGI_FORMAT_R8_UINT;
    case proto::PixelFormat::Xrgb8888:
    case proto::PixelFormat::Argb8888:
    default: return DXGI_FORMAT_R32_UINT;
    }
}

} // namespace

D3D11Renderer::~D3D11Renderer()
{
    Shutdown();
}

bool D3D11Renderer::Initialize(const RendererOptions &options,
                               std::wstring *error)
{
    Shutdown();
    options_ = options;
    if (!options_.hwnd || options_.width == 0 || options_.height == 0) {
        if (error) {
            *error = L"renderer received an invalid window/size";
        }
        return false;
    }
    if (!CreateDevice(error) || !CreateSwapChain(error) ||
        !CreateShaders(error) || !CreateSourceTexture(error) ||
        !CreateRenderTarget(error)) {
        Shutdown();
        return false;
    }
    return true;
}

bool D3D11Renderer::CreateDevice(std::wstring *error)
{
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL selected = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
        static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
        D3D11_SDK_VERSION, device_.GetAddressOf(), &selected,
        context_.GetAddressOf());
    if (SUCCEEDED(hr)) {
        hardware_ = true;
        warp_ = false;
    } else if (options_.allow_warp) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
            static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
            D3D11_SDK_VERSION, device_.GetAddressOf(), &selected,
            context_.GetAddressOf());
        if (SUCCEEDED(hr)) {
            hardware_ = false;
            warp_ = true;
        }
    }
    if (FAILED(hr)) {
        if (error) {
            *error = L"D3D11CreateDevice failed (" + HResultText(hr) +
                     L")" +
                     (options_.allow_warp
                          ? L" even with WARP fallback"
                          : L"; WARP fallback is disabled");
        }
        return false;
    }

    ComPtr<IDXGIDevice> dxgi_device;
    if (FAILED(device_->QueryInterface(__uuidof(IDXGIDevice),
                                       reinterpret_cast<void **>(
                                           dxgi_device.GetAddressOf())))) {
        if (error) {
            *error = L"ID3D11Device is not an IDXGIDevice";
        }
        return false;
    }
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_device->GetAdapter(adapter.GetAddressOf()))) {
        if (error) {
            *error = L"IDXGIDevice::GetAdapter failed";
        }
        return false;
    }
    DXGI_ADAPTER_DESC description{};
    if (FAILED(adapter->GetDesc(&description))) {
        if (error) {
            *error = L"IDXGIAdapter::GetDesc failed";
        }
        return false;
    }
    adapter_name_ = description.Description;
    backend_name_ = adapter_name_ + (hardware_ ? L" · D3D11 硬件"
                                               : L" · WARP 软件渲染");
    return true;
}

bool D3D11Renderer::CreateSwapChain(std::wstring *error)
{
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_->QueryInterface(__uuidof(IDXGIDevice),
                                       reinterpret_cast<void **>(
                                           dxgi_device.GetAddressOf()))) ||
        FAILED(dxgi_device->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetParent(__uuidof(IDXGIFactory2),
                                  reinterpret_cast<void **>(
                                      factory.GetAddressOf())))) {
        if (error) {
            *error = L"cannot obtain IDXGIFactory2";
        }
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    // 0 表示使用窗口当前客户区；渲染线程会按实际客户区调用 ResizeBuffers。
    desc.Width = 0;
    desc.Height = 0;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = 0;
    HRESULT hr = factory->CreateSwapChainForHwnd(
        device_.Get(), options_.hwnd, &desc, nullptr, nullptr,
        swap_chain_.GetAddressOf());
    if (FAILED(hr)) {
        if (error) {
            *error = L"CreateSwapChainForHwnd failed (" + HResultText(hr) + L")";
        }
        return false;
    }
    factory->MakeWindowAssociation(options_.hwnd, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

bool D3D11Renderer::CreateShaders(std::wstring *error)
{
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
    ComPtr<ID3DBlob> vs_blob;
    ComPtr<ID3DBlob> ps_blob;
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompileFromFile(options_.shader_path.c_str(), nullptr,
                                    nullptr, "VSMain", "vs_5_0", flags, 0,
                                    vs_blob.GetAddressOf(),
                                    errors.GetAddressOf());
    if (FAILED(hr)) {
        if (error) {
            *error = L"compile VSMain failed (" + HResultText(hr) + L"): " +
                     BlobText(errors.Get());
        }
        return false;
    }
    errors.Reset();
    hr = D3DCompileFromFile(options_.shader_path.c_str(), nullptr, nullptr,
                            "PSMain", "ps_5_0", flags, 0,
                            ps_blob.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr)) {
        if (error) {
            *error = L"compile PSMain failed (" + HResultText(hr) + L"): " +
                     BlobText(errors.Get());
        }
        return false;
    }
    if (FAILED(device_->CreateVertexShader(vs_blob->GetBufferPointer(),
                                           vs_blob->GetBufferSize(), nullptr,
                                           vertex_shader_.GetAddressOf())) ||
        FAILED(device_->CreatePixelShader(ps_blob->GetBufferPointer(),
                                          ps_blob->GetBufferSize(), nullptr,
                                          pixel_shader_.GetAddressOf()))) {
        if (error) {
            *error = L"Create*Shader failed";
        }
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
         D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateInputLayout(
            layout, static_cast<UINT>(sizeof(layout) / sizeof(layout[0])),
            vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
            input_layout_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateInputLayout failed";
        }
        return false;
    }

    const Vertex vertices[4] = {
        {0.0f, 0.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    D3D11_BUFFER_DESC vertex_desc{};
    vertex_desc.ByteWidth = sizeof(vertices);
    vertex_desc.Usage = D3D11_USAGE_IMMUTABLE;
    vertex_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vertex_data{};
    vertex_data.pSysMem = vertices;
    if (FAILED(device_->CreateBuffer(&vertex_desc, &vertex_data,
                                     vertex_buffer_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateBuffer(vertex) failed";
        }
        return false;
    }

    D3D11_BUFFER_DESC constant_desc{};
    constant_desc.ByteWidth = sizeof(FrameConstants);
    constant_desc.Usage = D3D11_USAGE_DYNAMIC;
    constant_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constant_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&constant_desc, nullptr,
                                     constant_buffer_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateBuffer(constants) failed";
        }
        return false;
    }

    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(
            &rasterizer, rasterizer_state_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateRasterizerState failed";
        }
        return false;
    }
    return true;
}

bool D3D11Renderer::CreateSourceTexture(std::wstring *error)
{
    const uint32_t bpp = proto::BytesPerPixel(options_.format);
    if (bpp == 0) {
        if (error) {
            *error = L"unsupported pixel format";
        }
        return false;
    }
    texture_height_ = options_.height;
    texture_width_ = options_.format == proto::PixelFormat::Rgb888
                         ? options_.width * 3u
                         : options_.width;
    target_pitch_ = proto::Align4(options_.width * bpp);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = texture_width_;
    desc.Height = texture_height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = TextureFormat(options_.format);
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr,
                                        source_texture_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateTexture2D(source) failed";
        }
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = desc.Format;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MostDetailedMip = 0;
    srv.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(
            source_texture_.Get(), &srv, source_view_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateShaderResourceView failed";
        }
        return false;
    }
    return true;
}

bool D3D11Renderer::CreateRenderTarget(std::wstring *error)
{
    ComPtr<ID3D11Texture2D> back_buffer;
    if (FAILED(swap_chain_->GetBuffer(
            0, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(back_buffer.GetAddressOf())))) {
        if (error) {
            *error = L"swap chain GetBuffer failed";
        }
        return false;
    }
    if (FAILED(device_->CreateRenderTargetView(
            back_buffer.Get(), nullptr, render_target_.GetAddressOf()))) {
        if (error) {
            *error = L"CreateRenderTargetView failed";
        }
        return false;
    }
    return true;
}

bool D3D11Renderer::Resize(uint32_t client_width, uint32_t client_height,
                           std::wstring *error)
{
    if (!swap_chain_ || client_width == 0 || client_height == 0) {
        return true;
    }
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    render_target_.Reset();
    const HRESULT hr = swap_chain_->ResizeBuffers(
        0, client_width, client_height, DXGI_FORMAT_UNKNOWN, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (error) {
            *error = L"device lost while resizing swap chain";
        }
        return false;
    }
    if (FAILED(hr)) {
        if (error) {
            *error = L"ResizeBuffers failed (" + HResultText(hr) + L")";
        }
        return false;
    }
    return CreateRenderTarget(error);
}

bool D3D11Renderer::UploadDirty(const uint8_t *staging, uint32_t staging_pitch,
                                const std::vector<proto::DirtyRect> &dirty,
                                uint64_t *uploaded_bytes, std::wstring *error)
{
    const uint32_t bpp = proto::BytesPerPixel(options_.format);
    const uint32_t texels_per_pixel =
        options_.format == proto::PixelFormat::Rgb888 ? 3u : 1u;
    if (!staging || staging_pitch != target_pitch_) {
        if (error) {
            *error = L"staging buffer pitch mismatch";
        }
        return false;
    }
    for (const proto::DirtyRect &rect : dirty) {
        if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
            static_cast<uint32_t>(rect.x) + static_cast<uint32_t>(rect.width) >
                options_.width ||
            static_cast<uint32_t>(rect.y) + static_cast<uint32_t>(rect.height) >
                options_.height) {
            continue;
        }
        D3D11_BOX box{};
        box.left = static_cast<UINT>(rect.x) * texels_per_pixel;
        box.right = static_cast<UINT>(rect.x + rect.width) * texels_per_pixel;
        box.top = static_cast<UINT>(rect.y);
        box.bottom = static_cast<UINT>(rect.y + rect.height);
        box.front = 0;
        box.back = 1;
        const uint8_t *source =
            staging + static_cast<size_t>(rect.y) * staging_pitch +
            static_cast<size_t>(rect.x) * bpp;
        context_->UpdateSubresource(source_texture_.Get(), 0, &box, source,
                                    staging_pitch, 0);
        if (uploaded_bytes) {
            *uploaded_bytes += static_cast<uint64_t>(rect.width) * rect.height *
                               bpp;
        }
    }
    return true;
}

void D3D11Renderer::Draw(const touch::Viewport &viewport, bool linear_filter,
                         std::wstring *error)
{
    ID3D11RenderTargetView *rtv = render_target_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    context_->ClearRenderTargetView(rtv, clear);

    if (!viewport.valid || viewport.content_width <= 0 ||
        viewport.content_height <= 0 || viewport.client_width <= 0 ||
        viewport.client_height <= 0) {
        return;
    }

    D3D11_VIEWPORT d3d_viewport{};
    d3d_viewport.TopLeftX = 0.0f;
    d3d_viewport.TopLeftY = 0.0f;
    d3d_viewport.Width = static_cast<float>(viewport.client_width);
    d3d_viewport.Height = static_cast<float>(viewport.client_height);
    d3d_viewport.MinDepth = 0.0f;
    d3d_viewport.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &d3d_viewport);

    FrameConstants constants{};
    constants.dest[0] = static_cast<float>(viewport.content_x);
    constants.dest[1] = static_cast<float>(viewport.content_y);
    constants.dest[2] = static_cast<float>(viewport.content_width);
    constants.dest[3] = static_cast<float>(viewport.content_height);
    constants.client[0] = static_cast<float>(viewport.client_width);
    constants.client[1] = static_cast<float>(viewport.client_height);
    constants.format = static_cast<uint32_t>(options_.format);
    constants.linear = linear_filter ? 1u : 0u;
    constants.width = options_.width;
    constants.height = options_.height;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constant_buffer_.Get(), 0,
                             D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        if (error) {
            *error = L"Map(constant buffer) failed";
        }
        return;
    }
    std::memcpy(mapped.pData, &constants, sizeof(constants));
    context_->Unmap(constant_buffer_.Get(), 0);

    const UINT stride = sizeof(Vertex);
    const UINT offset = 0;
    ID3D11Buffer *vb = vertex_buffer_.Get();
    ID3D11Buffer *cb = constant_buffer_.Get();
    ID3D11ShaderResourceView *srv = source_view_.Get();
    context_->IASetInputLayout(input_layout_.Get());
    context_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
    context_->PSSetShader(pixel_shader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &cb);
    context_->PSSetConstantBuffers(0, 1, &cb);
    context_->PSSetShaderResources(0, 1, &srv);
    context_->RSSetState(rasterizer_state_.Get());
    context_->Draw(4, 0);
    (void)error;
}

RenderResult D3D11Renderer::Render(
    const uint8_t *staging, uint32_t staging_pitch,
    const std::vector<proto::DirtyRect> &dirty, const touch::Viewport &viewport,
    bool linear_filter, uint64_t *uploaded_bytes, std::wstring *error)
{
    if (!initialized()) {
        if (error) {
            *error = L"renderer is not initialized";
        }
        return RenderResult::Error;
    }
    const HRESULT removed = device_->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        if (error) {
            *error = L"D3D11 device removed (" + HResultText(removed) + L")";
        }
        return RenderResult::DeviceLost;
    }
    if (!UploadDirty(staging, staging_pitch, dirty, uploaded_bytes, error)) {
        return RenderResult::Error;
    }
    Draw(viewport, linear_filter, error);
    const HRESULT hr = swap_chain_->Present(1, 0);
    if (hr == DXGI_STATUS_OCCLUDED) {
        return RenderResult::Occluded;
    }
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (error) {
            *error = L"device lost during Present (" + HResultText(hr) + L")";
        }
        return RenderResult::DeviceLost;
    }
    if (FAILED(hr)) {
        if (error) {
            *error = L"Present failed (" + HResultText(hr) + L")";
        }
        return RenderResult::Error;
    }
    return RenderResult::Ok;
}

bool D3D11Renderer::TestPresent()
{
    if (!swap_chain_) {
        return false;
    }
    const HRESULT hr = swap_chain_->Present(0, DXGI_PRESENT_TEST);
    return hr == S_OK;
}

void D3D11Renderer::Shutdown()
{
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    if (swap_chain_) {
        swap_chain_->SetFullscreenState(FALSE, nullptr);
    }
    rasterizer_state_.Reset();
    constant_buffer_.Reset();
    vertex_buffer_.Reset();
    input_layout_.Reset();
    pixel_shader_.Reset();
    vertex_shader_.Reset();
    source_view_.Reset();
    source_texture_.Reset();
    render_target_.Reset();
    swap_chain_.Reset();
    context_.Reset();
    device_.Reset();
    hardware_ = false;
    warp_ = false;
    adapter_name_.clear();
    backend_name_.clear();
    texture_width_ = 0;
    texture_height_ = 0;
    target_pitch_ = 0;
}

} // namespace vscreen::host
