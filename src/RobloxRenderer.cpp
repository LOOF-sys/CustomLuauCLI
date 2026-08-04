#include "RobloxRenderer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#endif

namespace roblox
{
#if defined(_WIN32)
namespace
{
using Microsoft::WRL::ComPtr;
using namespace DirectX;

struct Vertex
{
    XMFLOAT3 position;
    XMFLOAT4 color;
};

struct ConstantBuffer
{
    XMFLOAT4X4 transform;
};

struct HitRegion
{
    std::shared_ptr<Instance> instance;
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
    int zIndex = 0;
    bool gui = false;
};

[[nodiscard]] const Value* property(const std::shared_ptr<Instance>& instance, std::string_view name)
{
    return instance ? instance->property(name) : nullptr;
}

[[nodiscard]] double numberProperty(const std::shared_ptr<Instance>& instance, std::string_view name, double fallback)
{
    if (const Value* value = property(instance, name))
        return valueToNumber(*value, fallback);
    return fallback;
}

[[nodiscard]] bool boolProperty(const std::shared_ptr<Instance>& instance, std::string_view name, bool fallback)
{
    if (const Value* value = property(instance, name))
        return valueToBoolean(*value, fallback);
    return fallback;
}

[[nodiscard]] Color3 colorProperty(const std::shared_ptr<Instance>& instance, std::string_view name, Color3 fallback)
{
    if (const Value* value = property(instance, name))
        return valueToColor3(*value, fallback);
    return fallback;
}

[[nodiscard]] Vector3 vector3Property(const std::shared_ptr<Instance>& instance, std::string_view name, Vector3 fallback)
{
    if (const Value* value = property(instance, name))
        return valueToVector3(*value, fallback);
    return fallback;
}

[[nodiscard]] CFrame cframeProperty(const std::shared_ptr<Instance>& instance, std::string_view name, CFrame fallback)
{
    if (const Value* value = property(instance, name))
        return valueToCFrame(*value, fallback);
    return fallback;
}

[[nodiscard]] UDim2 udim2Property(const std::shared_ptr<Instance>& instance, std::string_view name, UDim2 fallback)
{
    if (const Value* value = property(instance, name))
        return valueToUDim2(*value, fallback);
    return fallback;
}

[[nodiscard]] Vector2 vector2Property(const std::shared_ptr<Instance>& instance, std::string_view name, Vector2 fallback)
{
    if (const Value* value = property(instance, name))
        return valueToVector2(*value, fallback);
    return fallback;
}

[[nodiscard]] XMFLOAT4 colorWithTransparency(Color3 color, double transparency)
{
    return {
        static_cast<float>(std::clamp(color.r, 0.0, 1.0)),
        static_cast<float>(std::clamp(color.g, 0.0, 1.0)),
        static_cast<float>(std::clamp(color.b, 0.0, 1.0)),
        static_cast<float>(1.0 - std::clamp(transparency, 0.0, 1.0)),
    };
}

void appendQuad(
    std::vector<Vertex>& vertices,
    float left,
    float top,
    float right,
    float bottom,
    float width,
    float height,
    const XMFLOAT4& color,
    float z
)
{
    const auto x = [width](float value) { return value / width * 2.0f - 1.0f; };
    const auto y = [height](float value) { return 1.0f - value / height * 2.0f; };
    const Vertex a{{x(left), y(top), z}, color};
    const Vertex b{{x(right), y(top), z}, color};
    const Vertex c{{x(right), y(bottom), z}, color};
    const Vertex d{{x(left), y(bottom), z}, color};
    vertices.insert(vertices.end(), {a, b, c, a, c, d});
}

[[nodiscard]] Vector3 transformLocal(const CFrame& frame, const Vector3& local)
{
    return transformPoint(frame, local);
}

void appendCube(
    std::vector<Vertex>& vertices,
    const CFrame& frame,
    const Vector3& size,
    const XMFLOAT4& color
)
{
    const double x = size.x * 0.5;
    const double y = size.y * 0.5;
    const double z = size.z * 0.5;
    const std::array<Vector3, 8> local = {
        Vector3{-x,-y,-z}, Vector3{x,-y,-z}, Vector3{x,y,-z}, Vector3{-x,y,-z},
        Vector3{-x,-y,z}, Vector3{x,-y,z}, Vector3{x,y,z}, Vector3{-x,y,z},
    };
    std::array<XMFLOAT3, 8> points{};
    for (std::size_t i = 0; i < local.size(); ++i)
    {
        const Vector3 world = transformLocal(frame, local[i]);
        points[i] = {static_cast<float>(world.x), static_cast<float>(world.y), static_cast<float>(world.z)};
    }
    static constexpr std::array<unsigned, 36> indices = {
        0,2,1, 0,3,2, 4,5,6, 4,6,7,
        0,1,5, 0,5,4, 3,7,6, 3,6,2,
        1,2,6, 1,6,5, 0,4,7, 0,7,3,
    };
    for (unsigned index : indices)
        vertices.push_back({points[index], color});
}

} // namespace

struct DirectXRenderer::Impl
{
    explicit Impl(DataModel& model)
        : dataModel(model)
    {
    }

    ~Impl()
    {
        if (window)
            DestroyWindow(window);
    }

    DataModel& dataModel;
    EventSink eventSink;
    FrameSink frameSink;
    HWND window = nullptr;
    bool closeRequested = false;
    bool ready = false;
    UINT width = 1280;
    UINT height = 720;
    std::chrono::steady_clock::time_point previousFrame{};

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swapChain;
    ComPtr<ID3D11RenderTargetView> renderTarget;
    ComPtr<ID3D11Texture2D> depthTexture;
    ComPtr<ID3D11DepthStencilView> depthView;
    ComPtr<ID3D11DepthStencilState> depthEnabled;
    ComPtr<ID3D11DepthStencilState> depthDisabled;
    ComPtr<ID3D11BlendState> blendState;
    ComPtr<ID3D11VertexShader> vertexShader;
    ComPtr<ID3D11PixelShader> pixelShader;
    ComPtr<ID3D11InputLayout> inputLayout;
    ComPtr<ID3D11Buffer> vertexBuffer;
    ComPtr<ID3D11Buffer> constantBuffer;
    std::size_t vertexCapacity = 0;
    std::vector<HitRegion> hitRegions;

    static LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<Impl*>(create->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self)
            return DefWindowProcW(window, message, wParam, lParam);

        switch (message)
        {
        case WM_CLOSE:
            self->closeRequested = true;
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            self->window = nullptr;
            PostQuitMessage(0);
            return 0;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED)
            {
                self->width = std::max<UINT>(1, LOWORD(lParam));
                self->height = std::max<UINT>(1, HIWORD(lParam));
                self->resize();
            }
            return 0;
        case WM_LBUTTONDOWN:
            self->onClick(static_cast<float>(GET_X_LPARAM(lParam)), static_cast<float>(GET_Y_LPARAM(lParam)), false);
            return 0;
        case WM_RBUTTONDOWN:
            self->onClick(static_cast<float>(GET_X_LPARAM(lParam)), static_cast<float>(GET_Y_LPARAM(lParam)), true);
            return 0;
        default:
            return DefWindowProcW(window, message, wParam, lParam);
        }
    }

    bool initialize(std::string& error)
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        const wchar_t* className = L"CustomLuauRobloxRenderer";
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW;
        windowClass.lpfnWndProc = &windowProcedure;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
        windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        windowClass.lpszClassName = className;
        if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        {
            error = "RegisterClassExW failed";
            return false;
        }

        RECT rectangle{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        AdjustWindowRect(&rectangle, WS_OVERLAPPEDWINDOW, FALSE);
        window = CreateWindowExW(
            0,
            className,
            L"Custom Luau - Offline Roblox DataModel",
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            rectangle.right - rectangle.left,
            rectangle.bottom - rectangle.top,
            nullptr,
            nullptr,
            instance,
            this
        );
        if (!window)
        {
            error = "CreateWindowExW failed";
            return false;
        }

        DXGI_SWAP_CHAIN_DESC descriptor{};
        descriptor.BufferDesc.Width = width;
        descriptor.BufferDesc.Height = height;
        descriptor.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        descriptor.SampleDesc.Count = 1;
        descriptor.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        descriptor.BufferCount = 2;
        descriptor.OutputWindow = window;
        descriptor.Windowed = TRUE;
        descriptor.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        D3D_FEATURE_LEVEL selected{};
        const std::array<D3D_FEATURE_LEVEL, 3> levels = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0,
        };
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        HRESULT result = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            levels.data(),
            static_cast<UINT>(levels.size()),
            D3D11_SDK_VERSION,
            &descriptor,
            swapChain.GetAddressOf(),
            device.GetAddressOf(),
            &selected,
            context.GetAddressOf()
        );
        if (FAILED(result))
        {
            // The debug runtime and 11.1 feature level are optional; retry with a conservative configuration.
            context.Reset();
            device.Reset();
            swapChain.Reset();
            flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
            const std::array<D3D_FEATURE_LEVEL, 2> fallback = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
            result = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                fallback.data(), static_cast<UINT>(fallback.size()), D3D11_SDK_VERSION,
                &descriptor, swapChain.GetAddressOf(), device.GetAddressOf(), &selected, context.GetAddressOf());
        }
        if (FAILED(result))
        {
            // Headless VMs and systems without a usable hardware adapter can still
            // render through the Windows Advanced Rasterization Platform (WARP).
            context.Reset();
            device.Reset();
            swapChain.Reset();
            const std::array<D3D_FEATURE_LEVEL, 2> fallback = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
            result = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                fallback.data(), static_cast<UINT>(fallback.size()), D3D11_SDK_VERSION,
                &descriptor, swapChain.GetAddressOf(), device.GetAddressOf(), &selected, context.GetAddressOf());
        }
        if (FAILED(result))
        {
            error = "D3D11CreateDeviceAndSwapChain failed (HRESULT " + std::to_string(static_cast<unsigned long>(result)) + ")";
            return false;
        }

        if (!resize(error) || !createPipeline(error))
            return false;

        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
        previousFrame = std::chrono::steady_clock::now();
        ready = true;
        return true;
    }

    bool resize(std::string& error)
    {
        if (!device || !swapChain)
            return true;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        renderTarget.Reset();
        depthView.Reset();
        depthTexture.Reset();
        HRESULT result = swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(result))
        {
            error = "IDXGISwapChain::ResizeBuffers failed";
            return false;
        }

        ComPtr<ID3D11Texture2D> backBuffer;
        result = swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()));
        if (FAILED(result) || FAILED(device->CreateRenderTargetView(backBuffer.Get(), nullptr, renderTarget.GetAddressOf())))
        {
            error = "unable to create the Direct3D render target";
            return false;
        }

        D3D11_TEXTURE2D_DESC depthDescriptor{};
        depthDescriptor.Width = width;
        depthDescriptor.Height = height;
        depthDescriptor.MipLevels = 1;
        depthDescriptor.ArraySize = 1;
        depthDescriptor.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        depthDescriptor.SampleDesc.Count = 1;
        depthDescriptor.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(device->CreateTexture2D(&depthDescriptor, nullptr, depthTexture.GetAddressOf())) ||
            FAILED(device->CreateDepthStencilView(depthTexture.Get(), nullptr, depthView.GetAddressOf())))
        {
            error = "unable to create the Direct3D depth buffer";
            return false;
        }
        return true;
    }

    void resize()
    {
        std::string ignored;
        (void)resize(ignored);
    }

    bool createPipeline(std::string& error)
    {
        static constexpr const char* shader = R"hlsl(
cbuffer Constants : register(b0)
{
    row_major float4x4 Transform;
};
struct VSInput { float3 Position : POSITION; float4 Color : COLOR; };
struct VSOutput { float4 Position : SV_POSITION; float4 Color : COLOR; };
VSOutput VSMain(VSInput input)
{
    VSOutput output;
    output.Position = mul(float4(input.Position, 1.0), Transform);
    output.Color = input.Color;
    return output;
}
float4 PSMain(VSOutput input) : SV_TARGET
{
    return input.Color;
}
)hlsl";

        ComPtr<ID3DBlob> vertexCode;
        ComPtr<ID3DBlob> pixelCode;
        ComPtr<ID3DBlob> diagnostics;
        HRESULT result = D3DCompile(shader, std::strlen(shader), "embedded", nullptr, nullptr, "VSMain", "vs_4_0", 0, 0,
            vertexCode.GetAddressOf(), diagnostics.GetAddressOf());
        if (FAILED(result))
        {
            error = diagnostics ? static_cast<const char*>(diagnostics->GetBufferPointer()) : "vertex shader compilation failed";
            return false;
        }
        diagnostics.Reset();
        result = D3DCompile(shader, std::strlen(shader), "embedded", nullptr, nullptr, "PSMain", "ps_4_0", 0, 0,
            pixelCode.GetAddressOf(), diagnostics.GetAddressOf());
        if (FAILED(result))
        {
            error = diagnostics ? static_cast<const char*>(diagnostics->GetBufferPointer()) : "pixel shader compilation failed";
            return false;
        }

        if (FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, vertexShader.GetAddressOf())) ||
            FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, pixelShader.GetAddressOf())))
        {
            error = "unable to create Direct3D shaders";
            return false;
        }

        const std::array<D3D11_INPUT_ELEMENT_DESC, 2> elements = {{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        }};
        if (FAILED(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
            vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), inputLayout.GetAddressOf())))
        {
            error = "unable to create Direct3D input layout";
            return false;
        }

        D3D11_BUFFER_DESC constantDescriptor{};
        constantDescriptor.ByteWidth = sizeof(ConstantBuffer);
        constantDescriptor.Usage = D3D11_USAGE_DYNAMIC;
        constantDescriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        constantDescriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateBuffer(&constantDescriptor, nullptr, constantBuffer.GetAddressOf())))
        {
            error = "unable to create Direct3D constant buffer";
            return false;
        }

        D3D11_DEPTH_STENCIL_DESC depthDescriptor{};
        depthDescriptor.DepthEnable = TRUE;
        depthDescriptor.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        depthDescriptor.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(device->CreateDepthStencilState(&depthDescriptor, depthEnabled.GetAddressOf())))
        {
            error = "unable to create depth state";
            return false;
        }
        depthDescriptor.DepthEnable = FALSE;
        depthDescriptor.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        if (FAILED(device->CreateDepthStencilState(&depthDescriptor, depthDisabled.GetAddressOf())))
        {
            error = "unable to create overlay depth state";
            return false;
        }

        D3D11_BLEND_DESC blendDescriptor{};
        blendDescriptor.RenderTarget[0].BlendEnable = TRUE;
        blendDescriptor.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendDescriptor.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendDescriptor.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDescriptor.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blendDescriptor.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        blendDescriptor.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendDescriptor.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&blendDescriptor, blendState.GetAddressOf())))
        {
            error = "unable to create blend state";
            return false;
        }
        return true;
    }

    bool ensureVertexCapacity(std::size_t vertices)
    {
        if (vertices <= vertexCapacity)
            return true;
        vertexCapacity = std::max<std::size_t>(vertices, std::max<std::size_t>(4096, vertexCapacity * 2));
        D3D11_BUFFER_DESC descriptor{};
        descriptor.ByteWidth = static_cast<UINT>(vertexCapacity * sizeof(Vertex));
        descriptor.Usage = D3D11_USAGE_DYNAMIC;
        descriptor.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        vertexBuffer.Reset();
        return SUCCEEDED(device->CreateBuffer(&descriptor, nullptr, vertexBuffer.GetAddressOf()));
    }

    void updateTransform(const XMMATRIX& matrix)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return;
        auto* buffer = static_cast<ConstantBuffer*>(mapped.pData);
        XMStoreFloat4x4(&buffer->transform, matrix);
        context->Unmap(constantBuffer.Get(), 0);
    }

    void drawVertices(const std::vector<Vertex>& vertices, const XMMATRIX& transform, bool depth)
    {
        if (vertices.empty() || !ensureVertexCapacity(vertices.size()))
            return;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return;
        std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(Vertex));
        context->Unmap(vertexBuffer.Get(), 0);

        const UINT stride = sizeof(Vertex);
        const UINT offset = 0;
        context->IASetVertexBuffers(0, 1, vertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetInputLayout(inputLayout.Get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vertexShader.Get(), nullptr, 0);
        context->PSSetShader(pixelShader.Get(), nullptr, 0);
        updateTransform(transform);
        context->VSSetConstantBuffers(0, 1, constantBuffer.GetAddressOf());
        context->OMSetDepthStencilState(depth ? depthEnabled.Get() : depthDisabled.Get(), 0);
        context->Draw(static_cast<UINT>(vertices.size()), 0);
    }

    void appendGuiTree(
        const std::shared_ptr<Instance>& parent,
        float parentX,
        float parentY,
        float parentWidth,
        float parentHeight,
        std::vector<Vertex>& vertices
    )
    {
        for (const std::shared_ptr<Instance>& child : parent->children())
        {
            if (DataModel::isLayerCollector(child->className()))
            {
                if (boolProperty(child, "Enabled", true))
                    appendGuiTree(child, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), vertices);
                continue;
            }
            if (!DataModel::isGuiObject(child->className()))
                continue;
            if (!boolProperty(child, "Visible", true))
                continue;

            const UDim2 position = udim2Property(child, "Position", {});
            const UDim2 size = udim2Property(child, "Size", UDim2{{0.0, 100}, {0.0, 100}});
            const Vector2 anchor = vector2Property(child, "AnchorPoint", {});
            const float objectWidth = static_cast<float>(size.x.scale * parentWidth + size.x.offset);
            const float objectHeight = static_cast<float>(size.y.scale * parentHeight + size.y.offset);
            const float x = parentX + static_cast<float>(position.x.scale * parentWidth + position.x.offset) - static_cast<float>(anchor.x) * objectWidth;
            const float y = parentY + static_cast<float>(position.y.scale * parentHeight + position.y.offset) - static_cast<float>(anchor.y) * objectHeight;
            const int zIndex = static_cast<int>(numberProperty(child, "ZIndex", 1.0));

            child->setProperty("AbsolutePosition", Vector2{x, y});
            child->setProperty("AbsoluteSize", Vector2{objectWidth, objectHeight});
            const Color3 color = colorProperty(child, "BackgroundColor3", {0.3, 0.3, 0.3});
            const double transparency = numberProperty(child, "BackgroundTransparency", child->className().starts_with("Text") ? 1.0 : 0.0);
            if (transparency < 1.0 && objectWidth > 0.0f && objectHeight > 0.0f)
            {
                const float z = std::clamp(static_cast<float>(zIndex) / 10000.0f, -0.9f, 0.9f);
                appendQuad(vertices, x, y, x + objectWidth, y + objectHeight,
                    static_cast<float>(width), static_cast<float>(height), colorWithTransparency(color, transparency), z);
            }
            if (DataModel::isGuiButton(child->className()))
                hitRegions.push_back({child, x, y, x + objectWidth, y + objectHeight, zIndex, true});
            appendGuiTree(child, x, y, objectWidth, objectHeight, vertices);
        }
    }

    XMMATRIX viewProjection() const
    {
        Vector3 cameraPosition{20.0, 16.0, -20.0};
        Vector3 target{};
        if (std::shared_ptr<Instance> workspace = dataModel.workspace())
        {
            if (const Value* current = workspace->property("CurrentCamera"))
            {
                if (const auto* reference = std::get_if<InstanceRef>(current))
                {
                    if (const std::shared_ptr<Instance> camera = reference->value.lock())
                    {
                        const CFrame frame = cframeProperty(camera, "CFrame", CFrame{{0.0, 10.0, -20.0}});
                        cameraPosition = frame.position;
                        target = transformPoint(frame, {0.0, 0.0, 1.0});
                    }
                }
            }
        }
        const XMMATRIX view = XMMatrixLookAtLH(
            XMVectorSet(static_cast<float>(cameraPosition.x), static_cast<float>(cameraPosition.y), static_cast<float>(cameraPosition.z), 1.0f),
            XMVectorSet(static_cast<float>(target.x), static_cast<float>(target.y), static_cast<float>(target.z), 1.0f),
            XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
        const XMMATRIX projection = XMMatrixPerspectiveFovLH(XM_PIDIV4,
            static_cast<float>(width) / static_cast<float>(height), 0.1f, 2000.0f);
        return view * projection;
    }

    void collectParts(std::vector<Vertex>& vertices, const XMMATRIX& viewProjectionMatrix)
    {
        for (const std::shared_ptr<Instance>& instance : dataModel.allInstances())
        {
            if (!DataModel::isRenderablePart(instance->className()))
                continue;
            if (numberProperty(instance, "Transparency", 0.0) >= 1.0)
                continue;
            const CFrame frame = cframeProperty(instance, "CFrame", CFrame{vector3Property(instance, "Position", {})});
            const Vector3 size = vector3Property(instance, "Size", {4.0, 1.0, 2.0});
            const Color3 color = colorProperty(instance, "Color", {0.64, 0.64, 0.64});
            appendCube(vertices, frame, size, colorWithTransparency(color, numberProperty(instance, "Transparency", 0.0)));

            XMVECTOR projected = XMVector3Project(
                XMVectorSet(static_cast<float>(frame.position.x), static_cast<float>(frame.position.y), static_cast<float>(frame.position.z), 1.0f),
                0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f,
                XMMatrixIdentity(), XMMatrixIdentity(), viewProjectionMatrix);
            XMFLOAT3 point{};
            XMStoreFloat3(&point, projected);
            if (point.z >= 0.0f && point.z <= 1.0f)
            {
                const float radius = std::max(8.0f, static_cast<float>(std::max({size.x, size.y, size.z}) * 8.0));
                hitRegions.push_back({instance, point.x - radius, point.y - radius, point.x + radius, point.y + radius, 0, false});
            }
        }
    }

    void render()
    {
        if (!ready || !window)
            return;
        const auto now = std::chrono::steady_clock::now();
        const double delta = std::chrono::duration<double>(now - previousFrame).count();
        previousFrame = now;
        if (frameSink)
            frameSink(delta);

        hitRegions.clear();
        std::vector<Vertex> worldVertices;
        std::vector<Vertex> guiVertices;
        const XMMATRIX vp = viewProjection();
        collectParts(worldVertices, vp);

        for (const std::shared_ptr<Instance>& root : dataModel.root()->children())
        {
            if (DataModel::isLayerCollector(root->className()))
                appendGuiTree(root, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), guiVertices);
            else
            {
                for (const std::shared_ptr<Instance>& descendant : root->descendants())
                    if (DataModel::isLayerCollector(descendant->className()))
                        appendGuiTree(descendant, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), guiVertices);
            }
        }
        std::stable_sort(hitRegions.begin(), hitRegions.end(), [](const HitRegion& left, const HitRegion& right) {
            return left.zIndex < right.zIndex;
        });

        const std::array<float, 4> clear = {0.055f, 0.065f, 0.08f, 1.0f};
        context->ClearRenderTargetView(renderTarget.Get(), clear.data());
        context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
        context->OMSetRenderTargets(1, renderTarget.GetAddressOf(), depthView.Get());
        D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        context->RSSetViewports(1, &viewport);
        const std::array<float, 4> blendFactor{};
        context->OMSetBlendState(blendState.Get(), blendFactor.data(), 0xffffffffu);
        drawVertices(worldVertices, vp, true);
        drawVertices(guiVertices, XMMatrixIdentity(), false);
        (void)swapChain->Present(1, 0);
    }

    void onClick(float x, float y, bool rightButton)
    {
        for (auto iterator = hitRegions.rbegin(); iterator != hitRegions.rend(); ++iterator)
        {
            if (x < iterator->left || x > iterator->right || y < iterator->top || y > iterator->bottom)
                continue;
            if (!eventSink)
                return;
            if (iterator->gui)
            {
                eventSink({iterator->instance, rightButton ? "MouseButton2Down" : "MouseButton1Down", x, y});
                eventSink({iterator->instance, rightButton ? "MouseButton2Click" : "MouseButton1Click", x, y});
                if (!rightButton)
                    eventSink({iterator->instance, "Activated", x, y});
            }
            else
            {
                bool sentDetector = false;
                for (const std::shared_ptr<Instance>& child : iterator->instance->children())
                {
                    if (child->className() == "ClickDetector")
                    {
                        eventSink({child, rightButton ? "RightMouseClick" : "MouseClick", x, y});
                        sentDetector = true;
                    }
                }
                if (!sentDetector && !rightButton)
                    eventSink({iterator->instance, "Activated", x, y});
            }
            return;
        }
    }

    void pumpOnce()
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!closeRequested && window)
            render();
    }

    void run()
    {
        while (!closeRequested && window)
            pumpOnce();
    }
};

#else
struct DirectXRenderer::Impl
{
    explicit Impl(DataModel& model)
        : dataModel(model)
    {
    }

    DataModel& dataModel;
    EventSink eventSink;
    FrameSink frameSink;
    bool closeRequested = false;
};
#endif

DirectXRenderer::DirectXRenderer(DataModel& dataModel)
    : impl_(std::make_unique<Impl>(dataModel))
{
}

DirectXRenderer::~DirectXRenderer() = default;

void DirectXRenderer::setEventSink(EventSink sink)
{
    impl_->eventSink = std::move(sink);
}

void DirectXRenderer::setFrameSink(FrameSink sink)
{
    impl_->frameSink = std::move(sink);
}

bool DirectXRenderer::initialize(std::string& error)
{
#if defined(_WIN32)
    return impl_->initialize(error);
#else
    error = "the DirectX 11 renderer is available only in Windows builds";
    return false;
#endif
}

bool DirectXRenderer::initialized() const noexcept
{
#if defined(_WIN32)
    return impl_->ready;
#else
    return false;
#endif
}

void DirectXRenderer::run()
{
#if defined(_WIN32)
    impl_->run();
#endif
}

void DirectXRenderer::pumpOnce()
{
#if defined(_WIN32)
    impl_->pumpOnce();
#endif
}

void DirectXRenderer::requestClose()
{
    impl_->closeRequested = true;
#if defined(_WIN32)
    if (impl_->window)
        PostMessageW(impl_->window, WM_CLOSE, 0, 0);
#endif
}
} // namespace roblox
