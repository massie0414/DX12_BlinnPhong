// =============================================================================
// DX12_BlinnPhong - DirectX 12 による鏡面反射 (Blinn-Phong) のサンプル
//
//   ・Win32 ウィンドウ + DirectX 12 の最小構成 (d3dx12.h 等の外部ヘッダー不要)
//   ・光沢度の異なる 5 つの球と床を、周回する点光源でライティング
//   ・キー操作で Blinn-Phong / Phong / 拡散のみ / 鏡面のみ を切り替え
//
//   シェーダーはビルド時に FXC でコンパイルされ、バイトコードが
//   ヘッダーファイル ($(IntDir)BlinnPhongVS.h 等) として埋め込まれる。
// =============================================================================
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h> // CommandLineToArgvW
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

// ビルド時に生成されるシェーダーバイトコード
#include "BlinnPhongVS.h" // g_BlinnPhongVS
#include "BlinnPhongPS.h" // g_BlinnPhongPS

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
// -----------------------------------------------------------------------------
// 定数
// -----------------------------------------------------------------------------
constexpr UINT        kFrameCount      = 2;
constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kRtvFormat        = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; // ガンマ補正を HW に任せる
constexpr DXGI_FORMAT kDepthFormat      = DXGI_FORMAT_D32_FLOAT;
constexpr UINT        kCBAlignment      = 256; // 定数バッファは 256 バイト境界

enum LightingMode : uint32_t
{
    ModeBlinnPhong = 0,
    ModePhong      = 1,
    ModeDiffuse    = 2,
    ModeSpecOnly   = 3,
};

enum ObjectFlags : uint32_t
{
    FlagNone    = 0,
    FlagChecker = 1,
    FlagUnlit   = 2,
};

// -----------------------------------------------------------------------------
// HLSL と一致させる定数バッファ構造体 (Common.hlsli 参照)
// -----------------------------------------------------------------------------
struct FrameConstants
{
    XMFLOAT4X4 viewProj;
    XMFLOAT3   cameraPos;
    float      shininessScale;
    XMFLOAT3   lightPos;
    uint32_t   mode;
    XMFLOAT3   lightColor;
    float      ambient;
};

struct ObjectConstants
{
    XMFLOAT4X4 world;
    XMFLOAT4X4 worldInvTranspose;
    XMFLOAT3   albedo;
    float      shininess;
    XMFLOAT3   specularColor;
    uint32_t   flags;
};

static_assert(sizeof(FrameConstants) <= kCBAlignment, "FrameConstants too large");
static_assert(sizeof(ObjectConstants) <= kCBAlignment, "ObjectConstants too large");

struct Vertex
{
    XMFLOAT3 position;
    XMFLOAT3 normal;
};

struct Mesh
{
    UINT indexCount = 0;
    UINT startIndex = 0;
    INT  baseVertex = 0;
};

struct RenderObject
{
    const Mesh* mesh = nullptr;
    XMFLOAT3    position{};
    float       scale = 1.0f;
    XMFLOAT3    albedo{};
    float       shininess = 32.0f;
    XMFLOAT3    specularColor{};
    uint32_t    flags = FlagNone;
};

// -----------------------------------------------------------------------------
// ユーティリティ
// -----------------------------------------------------------------------------
void ThrowIfFailed(HRESULT hr, const char* what)
{
    if (FAILED(hr))
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s failed (HRESULT = 0x%08X)", what, static_cast<unsigned>(hr));
        throw std::runtime_error(buf);
    }
}

constexpr UINT AlignUp(UINT value, UINT alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

D3D12_HEAP_PROPERTIES HeapProps(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type             = type;
    props.CreationNodeMask = 1;
    props.VisibleNodeMask  = 1;
    return props;
}

D3D12_RESOURCE_DESC BufferDesc(UINT64 size)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width            = size;
    desc.Height           = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels        = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter  = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return b;
}

// -----------------------------------------------------------------------------
// メッシュ生成
//   DirectX は左手座標系 + 時計回り (CW) が表面
// -----------------------------------------------------------------------------
void AppendSphere(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices, Mesh& mesh,
                  uint32_t rings, uint32_t segments)
{
    mesh.baseVertex = static_cast<INT>(vertices.size());
    mesh.startIndex = static_cast<UINT>(indices.size());

    for (uint32_t i = 0; i <= rings; ++i)
    {
        float theta = XM_PI * static_cast<float>(i) / rings; // 0 (北極) .. PI (南極)
        for (uint32_t j = 0; j <= segments; ++j)
        {
            float phi = XM_2PI * static_cast<float>(j) / segments;
            XMFLOAT3 n(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            vertices.push_back({n, n}); // 単位球なので位置 = 法線
        }
    }

    const uint32_t stride = segments + 1;
    for (uint32_t i = 0; i < rings; ++i)
    {
        for (uint32_t j = 0; j < segments; ++j)
        {
            uint32_t v0 = i * stride + j;
            uint32_t v1 = v0 + 1;
            uint32_t v2 = v0 + stride;
            uint32_t v3 = v2 + 1;
            indices.insert(indices.end(), {v0, v1, v2, v1, v3, v2});
        }
    }
    mesh.indexCount = static_cast<UINT>(indices.size()) - mesh.startIndex;
}

void AppendPlane(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices, Mesh& mesh, float halfSize)
{
    mesh.baseVertex = static_cast<INT>(vertices.size());
    mesh.startIndex = static_cast<UINT>(indices.size());

    const XMFLOAT3 up(0.0f, 1.0f, 0.0f);
    vertices.push_back({XMFLOAT3(-halfSize, 0.0f, -halfSize), up});
    vertices.push_back({XMFLOAT3(-halfSize, 0.0f,  halfSize), up});
    vertices.push_back({XMFLOAT3( halfSize, 0.0f,  halfSize), up});
    vertices.push_back({XMFLOAT3( halfSize, 0.0f, -halfSize), up});
    indices.insert(indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});

    mesh.indexCount = 6;
}

// -----------------------------------------------------------------------------
// アプリケーション本体
// -----------------------------------------------------------------------------
class App
{
public:
    explicit App(HWND hwnd, std::wstring capturePath)
        : m_hwnd(hwnd), m_capturePath(std::move(capturePath))
    {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        m_width  = std::max<UINT>(1, rc.right - rc.left);
        m_height = std::max<UINT>(1, rc.bottom - rc.top);

        InitDevice();
        InitSwapChain();
        InitPipeline();
        InitScene();

        QueryPerformanceFrequency(&m_qpcFreq);
        QueryPerformanceCounter(&m_qpcLast);
        UpdateTitle();
    }

    ~App()
    {
        if (m_device)
        {
            WaitForGpu();
        }
        if (m_fenceEvent)
        {
            CloseHandle(m_fenceEvent);
        }
    }

    App(const App&)            = delete;
    App& operator=(const App&) = delete;

    void Tick();
    void OnResize(UINT width, UINT height);
    void OnKeyDown(WPARAM key);
    void OnMouseDown(int x, int y) { m_dragging = true; m_lastMouse = {x, y}; SetCapture(m_hwnd); }
    void OnMouseUp() { m_dragging = false; ReleaseCapture(); }
    void OnMouseMove(int x, int y);
    void OnMouseWheel(int delta);

    bool CaptureFinished() const { return m_captureDone; }

private:
    void InitDevice();
    void InitSwapChain();
    void InitPipeline();
    void InitScene();
    void CreateSizeDependentResources();

    void Update(float dt);
    void Render();
    void WaitForGpu();
    void MoveToNextFrame();
    void UpdateTitle();
    void SaveCapture();

    // ウィンドウ
    HWND         m_hwnd = nullptr;
    UINT         m_width = 1;
    UINT         m_height = 1;
    bool         m_minimized = false;

    // D3D12 コアオブジェクト
    ComPtr<IDXGIFactory6>             m_factory;
    ComPtr<ID3D12Device>              m_device;
    ComPtr<ID3D12CommandQueue>        m_queue;
    ComPtr<IDXGISwapChain3>           m_swapChain;
    ComPtr<ID3D12DescriptorHeap>      m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap>      m_dsvHeap;
    UINT                              m_rtvDescSize = 0;
    std::array<ComPtr<ID3D12Resource>, kFrameCount>         m_backBuffers;
    ComPtr<ID3D12Resource>            m_depthBuffer;
    std::array<ComPtr<ID3D12CommandAllocator>, kFrameCount> m_allocators;
    ComPtr<ID3D12GraphicsCommandList> m_cmdList;

    // 同期
    ComPtr<ID3D12Fence>               m_fence;
    std::array<UINT64, kFrameCount>   m_fenceValues{};
    HANDLE                            m_fenceEvent = nullptr;
    UINT                              m_frameIndex = 0;

    // パイプライン
    ComPtr<ID3D12RootSignature>       m_rootSig;
    ComPtr<ID3D12PipelineState>       m_pso;

    // ジオメトリ
    ComPtr<ID3D12Resource>            m_vertexBuffer;
    ComPtr<ID3D12Resource>            m_indexBuffer;
    D3D12_VERTEX_BUFFER_VIEW          m_vbv{};
    D3D12_INDEX_BUFFER_VIEW           m_ibv{};
    Mesh                              m_sphere;
    Mesh                              m_plane;
    std::vector<RenderObject>         m_objects;
    size_t                            m_lightMarkerIndex = 0;

    // 定数バッファ (フレームごとに 1 本、永続マップ)
    std::array<ComPtr<ID3D12Resource>, kFrameCount> m_constantBuffers;
    std::array<uint8_t*, kFrameCount>               m_cbMapped{};

    // シーン状態
    LightingMode m_mode            = ModeBlinnPhong;
    float        m_shininessScale  = 1.0f;
    bool         m_animateLight    = true;
    float        m_lightAngle      = 0.6f;
    float        m_camYaw          = 0.0f;
    float        m_camPitch        = 0.38f;
    float        m_camDistance     = 9.0f;
    bool         m_dragging        = false;
    POINT        m_lastMouse{};
    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_qpcLast{};

    // スクリーンショット (--capture)
    std::wstring           m_capturePath;
    UINT                   m_frameCounter = 0;
    bool                   m_captureDone  = false;
    ComPtr<ID3D12Resource> m_readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_readbackFootprint{};
};

// -----------------------------------------------------------------------------
// 初期化
// -----------------------------------------------------------------------------
void App::InitDevice()
{
    UINT factoryFlags = 0;
#if defined(_DEBUG)
    // デバッグレイヤーを有効化 (Graphics Tools がインストールされている場合)
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    ThrowIfFailed(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

    // 高性能 GPU を優先してアダプターを選択
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;
         m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) !=
         DXGI_ERROR_NOT_FOUND;
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        {
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
        {
            break;
        }
    }

    // ハードウェアが使えなければ WARP (ソフトウェアラスタライザ) にフォールバック
    if (!m_device)
    {
        ComPtr<IDXGIAdapter> warp;
        ThrowIfFailed(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
        ThrowIfFailed(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)),
                      "D3D12CreateDevice (WARP)");
    }

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ThrowIfFailed(m_device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue");

    for (UINT i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])),
                      "CreateCommandAllocator");
    }
    ThrowIfFailed(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr,
                                              IID_PPV_ARGS(&m_cmdList)),
                  "CreateCommandList");
    ThrowIfFailed(m_cmdList->Close(), "CommandList::Close");

    ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent");
    }
}

void App::InitSwapChain()
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width            = m_width;
    desc.Height           = m_height;
    desc.Format           = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount      = kFrameCount;
    desc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain1> sc1;
    ThrowIfFailed(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &desc, nullptr, nullptr, &sc1),
                  "CreateSwapChainForHwnd");
    ThrowIfFailed(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
    ThrowIfFailed(sc1.As(&m_swapChain), "IDXGISwapChain3");
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    m_fenceValues.fill(1); // フェンスの初期値は 0 なので、最初の提出は 1 で通知する

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.NumDescriptors = kFrameCount;
    rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap (RTV)");
    m_rtvDescSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.NumDescriptors = 1;
    dsvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "CreateDescriptorHeap (DSV)");

    CreateSizeDependentResources();
}

void App::CreateSizeDependentResources()
{
    // バックバッファの RTV (sRGB ビューで作成し、書き込み時にガンマ補正させる)
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rtvViewDesc{};
    rtvViewDesc.Format        = kRtvFormat;
    rtvViewDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])), "GetBuffer");
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rtvViewDesc, rtv);
        rtv.ptr += m_rtvDescSize;
    }

    // 深度バッファ
    D3D12_RESOURCE_DESC depthDesc{};
    depthDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width            = m_width;
    depthDesc.Height           = m_height;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels        = 1;
    depthDesc.Format           = kDepthFormat;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clear{};
    clear.Format             = kDepthFormat;
    clear.DepthStencil.Depth = 1.0f;

    D3D12_HEAP_PROPERTIES defaultHeap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                                    D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                                    IID_PPV_ARGS(&m_depthBuffer)),
                  "CreateCommittedResource (Depth)");

    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format        = kDepthFormat;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsv, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
}

void App::InitPipeline()
{
    // ---- ルートシグネチャ: b0 = フレーム定数, b1 = オブジェクト定数 (どちらもルート CBV) ----
    D3D12_ROOT_PARAMETER params[2]{};
    for (UINT i = 0; i < 2; ++i)
    {
        params[i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[i].Descriptor.ShaderRegister = i;
        params[i].Descriptor.RegisterSpace  = 0;
        params[i].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    }

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = _countof(params);
    rsDesc.pParameters   = params;
    rsDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> sigBlob;
    ComPtr<ID3DBlob> errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
    if (FAILED(hr) && errBlob)
    {
        OutputDebugStringA(static_cast<const char*>(errBlob->GetBufferPointer()));
    }
    ThrowIfFailed(hr, "D3D12SerializeRootSignature");
    ThrowIfFailed(m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                                IID_PPV_ARGS(&m_rootSig)),
                  "CreateRootSignature");

    // ---- パイプラインステート ----
    D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_rootSig.Get();
    pso.VS             = {g_BlinnPhongVS, sizeof(g_BlinnPhongVS)};
    pso.PS             = {g_BlinnPhongPS, sizeof(g_BlinnPhongPS)};
    pso.InputLayout    = {inputLayout, _countof(inputLayout)};

    pso.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode              = D3D12_CULL_MODE_BACK;
    pso.RasterizerState.FrontCounterClockwise = FALSE;
    pso.RasterizerState.DepthBias             = D3D12_DEFAULT_DEPTH_BIAS;
    pso.RasterizerState.DepthBiasClamp        = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    pso.RasterizerState.SlopeScaledDepthBias  = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    pso.RasterizerState.DepthClipEnable       = TRUE;

    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    pso.DepthStencilState.DepthEnable    = TRUE;
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pso.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;

    pso.SampleMask            = UINT_MAX;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets      = 1;
    pso.RTVFormats[0]         = kRtvFormat;
    pso.DSVFormat             = kDepthFormat;
    pso.SampleDesc.Count      = 1;

    ThrowIfFailed(m_device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_pso)), "CreateGraphicsPipelineState");
}

void App::InitScene()
{
    // ---- ジオメトリ ----
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> indices;
    AppendSphere(vertices, indices, m_sphere, 48, 96);
    AppendPlane(vertices, indices, m_plane, 12.0f);

    // 簡略化のため、頂点 / インデックスバッファはアップロードヒープに直接置く
    // (本格的なアプリではデフォルトヒープへコピーするのが望ましい)
    auto createUploadBuffer = [&](const void* data, UINT64 size, ComPtr<ID3D12Resource>& out, const char* name) {
        D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
        D3D12_RESOURCE_DESC   desc = BufferDesc(size);
        ThrowIfFailed(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&out)),
                      name);
        void*       mapped = nullptr;
        D3D12_RANGE noRead{0, 0};
        ThrowIfFailed(out->Map(0, &noRead, &mapped), "Map");
        std::memcpy(mapped, data, static_cast<size_t>(size));
        out->Unmap(0, nullptr);
    };

    const UINT vbSize = static_cast<UINT>(vertices.size() * sizeof(Vertex));
    const UINT ibSize = static_cast<UINT>(indices.size() * sizeof(uint32_t));
    createUploadBuffer(vertices.data(), vbSize, m_vertexBuffer, "CreateCommittedResource (VB)");
    createUploadBuffer(indices.data(), ibSize, m_indexBuffer, "CreateCommittedResource (IB)");

    m_vbv.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
    m_vbv.SizeInBytes    = vbSize;
    m_vbv.StrideInBytes  = sizeof(Vertex);
    m_ibv.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
    m_ibv.SizeInBytes    = ibSize;
    m_ibv.Format         = DXGI_FORMAT_R32_UINT;

    // ---- シーン: 光沢度 (shininess) が左から右へ大きくなる 5 つの球 ----
    const float    shininess[] = {8.0f, 32.0f, 128.0f, 512.0f, 2048.0f};
    const XMFLOAT3 colors[]    = {
        {0.80f, 0.10f, 0.10f},
        {0.85f, 0.55f, 0.10f},
        {0.15f, 0.65f, 0.20f},
        {0.10f, 0.35f, 0.85f},
        {0.55f, 0.20f, 0.75f},
    };
    for (int i = 0; i < 5; ++i)
    {
        RenderObject obj;
        obj.mesh          = &m_sphere;
        obj.position      = XMFLOAT3(-4.0f + 2.0f * i, 0.8f, 0.0f);
        obj.scale         = 0.8f;
        obj.albedo        = colors[i];
        obj.shininess     = shininess[i];
        obj.specularColor = XMFLOAT3(1.0f, 1.0f, 1.0f);
        m_objects.push_back(obj);
    }

    // 床
    RenderObject floor;
    floor.mesh          = &m_plane;
    floor.albedo        = XMFLOAT3(0.55f, 0.55f, 0.58f);
    floor.shininess     = 64.0f;
    floor.specularColor = XMFLOAT3(0.35f, 0.35f, 0.35f);
    floor.flags         = FlagChecker;
    m_objects.push_back(floor);

    // 光源の位置を示す小さな球 (ライティングなし)
    RenderObject marker;
    marker.mesh   = &m_sphere;
    marker.scale  = 0.12f;
    marker.albedo = XMFLOAT3(1.0f, 0.95f, 0.8f);
    marker.flags  = FlagUnlit;
    m_lightMarkerIndex = m_objects.size();
    m_objects.push_back(marker);

    // ---- 定数バッファ (フレーム定数 1 個 + オブジェクト数) ----
    const UINT cbSize = kCBAlignment * static_cast<UINT>(1 + m_objects.size());
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
        D3D12_RESOURCE_DESC   desc = BufferDesc(cbSize);
        ThrowIfFailed(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&m_constantBuffers[i])),
                      "CreateCommittedResource (CB)");
        D3D12_RANGE noRead{0, 0};
        ThrowIfFailed(m_constantBuffers[i]->Map(0, &noRead, reinterpret_cast<void**>(&m_cbMapped[i])), "Map (CB)");
    }
}

// -----------------------------------------------------------------------------
// フレーム処理
// -----------------------------------------------------------------------------
void App::Tick()
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = static_cast<float>(now.QuadPart - m_qpcLast.QuadPart) / static_cast<float>(m_qpcFreq.QuadPart);
    m_qpcLast = now;
    dt        = std::min(dt, 0.1f);

    if (!m_capturePath.empty())
    {
        dt = 1.0f / 60.0f; // キャプチャ時は結果を安定させるため固定ステップ
    }

    if (m_minimized)
    {
        Sleep(16);
        return;
    }

    Update(dt);
    Render();
}

void App::Update(float dt)
{
    if (m_animateLight)
    {
        m_lightAngle += dt * 0.7f;
    }

    // 光源: シーンの上空を周回する点光源
    XMFLOAT3 lightPos(5.0f * std::cos(m_lightAngle), 4.0f, -3.0f + 3.5f * std::sin(m_lightAngle));
    m_objects[m_lightMarkerIndex].position = lightPos;

    // カメラ: 注視点の周りを周回
    const XMVECTOR target = XMVectorSet(0.0f, 0.6f, 0.0f, 1.0f);
    const XMVECTOR offset = XMVectorSet(m_camDistance * std::cos(m_camPitch) * std::sin(m_camYaw),
                                        m_camDistance * std::sin(m_camPitch),
                                        -m_camDistance * std::cos(m_camPitch) * std::cos(m_camYaw), 0.0f);
    const XMVECTOR eye    = XMVectorAdd(target, offset);
    const XMMATRIX view   = XMMatrixLookAtLH(eye, target, XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    const XMMATRIX proj   = XMMatrixPerspectiveFovLH(XMConvertToRadians(50.0f),
                                                     static_cast<float>(m_width) / m_height, 0.1f, 100.0f);

    // フレーム定数を書き込み (HLSL の列優先に合わせて転置)
    uint8_t*       cb = m_cbMapped[m_frameIndex];
    FrameConstants fc{};
    XMStoreFloat4x4(&fc.viewProj, XMMatrixTranspose(view * proj));
    XMStoreFloat3(&fc.cameraPos, eye);
    fc.shininessScale = m_shininessScale;
    fc.lightPos       = lightPos;
    fc.mode           = m_mode;
    fc.lightColor     = XMFLOAT3(1.0f, 1.0f, 1.0f);
    fc.ambient        = 0.06f;
    std::memcpy(cb, &fc, sizeof(fc));

    // オブジェクト定数
    for (size_t i = 0; i < m_objects.size(); ++i)
    {
        const RenderObject& obj = m_objects[i];
        XMMATRIX world = XMMatrixScaling(obj.scale, obj.scale, obj.scale) *
                         XMMatrixTranslation(obj.position.x, obj.position.y, obj.position.z);
        XMMATRIX invT  = XMMatrixTranspose(XMMatrixInverse(nullptr, world));

        ObjectConstants oc{};
        XMStoreFloat4x4(&oc.world, XMMatrixTranspose(world));
        XMStoreFloat4x4(&oc.worldInvTranspose, XMMatrixTranspose(invT));
        oc.albedo        = obj.albedo;
        oc.shininess     = obj.shininess;
        oc.specularColor = obj.specularColor;
        oc.flags         = obj.flags;
        std::memcpy(cb + kCBAlignment * (1 + i), &oc, sizeof(oc));
    }
}

void App::Render()
{
    ID3D12CommandAllocator* alloc = m_allocators[m_frameIndex].Get();
    ID3D12Resource*         back  = m_backBuffers[m_frameIndex].Get();

    ThrowIfFailed(alloc->Reset(), "CommandAllocator::Reset");
    ThrowIfFailed(m_cmdList->Reset(alloc, m_pso.Get()), "CommandList::Reset");

    auto toRT = Transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_cmdList->ResourceBarrier(1, &toRT);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(m_frameIndex) * m_rtvDescSize;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();

    const float clearColor[] = {0.02f, 0.025f, 0.04f, 1.0f};
    m_cmdList->ClearRenderTargetView(rtv, clearColor, 0, nullptr);
    m_cmdList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    m_cmdList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);

    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
    D3D12_RECT     sc{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    m_cmdList->RSSetViewports(1, &vp);
    m_cmdList->RSSetScissorRects(1, &sc);

    m_cmdList->SetGraphicsRootSignature(m_rootSig.Get());
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_cmdList->IASetVertexBuffers(0, 1, &m_vbv);
    m_cmdList->IASetIndexBuffer(&m_ibv);

    const D3D12_GPU_VIRTUAL_ADDRESS cbBase = m_constantBuffers[m_frameIndex]->GetGPUVirtualAddress();
    m_cmdList->SetGraphicsRootConstantBufferView(0, cbBase);
    for (size_t i = 0; i < m_objects.size(); ++i)
    {
        const Mesh& mesh = *m_objects[i].mesh;
        m_cmdList->SetGraphicsRootConstantBufferView(1, cbBase + kCBAlignment * (1 + i));
        m_cmdList->DrawIndexedInstanced(mesh.indexCount, 1, mesh.startIndex, mesh.baseVertex, 0);
    }

    // --capture 指定時: 規定フレームでバックバッファを読み戻し用バッファへコピー
    const bool captureThisFrame = !m_capturePath.empty() && !m_captureDone && m_frameCounter == 120;
    if (captureThisFrame)
    {
        D3D12_RESOURCE_DESC texDesc = back->GetDesc();
        UINT64              total   = 0;
        m_device->GetCopyableFootprints(&texDesc, 0, 1, 0, &m_readbackFootprint, nullptr, nullptr, &total);
        D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_READBACK);
        D3D12_RESOURCE_DESC   desc = BufferDesc(total);
        ThrowIfFailed(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        IID_PPV_ARGS(&m_readback)),
                      "CreateCommittedResource (Readback)");

        auto toCopy = Transition(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        m_cmdList->ResourceBarrier(1, &toCopy);

        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource       = m_readback.Get();
        dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = m_readbackFootprint;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource        = back;
        src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        m_cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

        auto toPresent = Transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        m_cmdList->ResourceBarrier(1, &toPresent);
    }
    else
    {
        auto toPresent = Transition(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        m_cmdList->ResourceBarrier(1, &toPresent);
    }

    ThrowIfFailed(m_cmdList->Close(), "CommandList::Close");
    ID3D12CommandList* lists[] = {m_cmdList.Get()};
    m_queue->ExecuteCommandLists(1, lists);

    ThrowIfFailed(m_swapChain->Present(1, 0), "Present");

    if (captureThisFrame)
    {
        WaitForGpu();
        SaveCapture();
        m_captureDone = true;
    }
    ++m_frameCounter;

    MoveToNextFrame();
}

void App::SaveCapture()
{
    const UINT w = m_readbackFootprint.Footprint.Width;
    const UINT h = m_readbackFootprint.Footprint.Height;
    const UINT rowPitch = m_readbackFootprint.Footprint.RowPitch;

    uint8_t*    src = nullptr;
    D3D12_RANGE readRange{0, static_cast<SIZE_T>(rowPitch) * h};
    ThrowIfFailed(m_readback->Map(0, &readRange, reinterpret_cast<void**>(&src)), "Map (Readback)");

    // 24bit BMP (下から上へ、BGR 順、行は 4 バイト境界)
    const UINT bmpRow = AlignUp(w * 3, 4);
    std::vector<uint8_t> pixels(static_cast<size_t>(bmpRow) * h);
    for (UINT y = 0; y < h; ++y)
    {
        const uint8_t* s = src + static_cast<size_t>(rowPitch) * y;
        uint8_t*       d = pixels.data() + static_cast<size_t>(bmpRow) * (h - 1 - y);
        for (UINT x = 0; x < w; ++x)
        {
            d[x * 3 + 0] = s[x * 4 + 2];
            d[x * 3 + 1] = s[x * 4 + 1];
            d[x * 3 + 2] = s[x * 4 + 0];
        }
    }
    D3D12_RANGE noWrite{0, 0};
    m_readback->Unmap(0, &noWrite);

    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    fh.bfType     = 0x4D42; // 'BM'
    fh.bfOffBits  = sizeof(fh) + sizeof(ih);
    fh.bfSize     = fh.bfOffBits + static_cast<DWORD>(pixels.size());
    ih.biSize     = sizeof(ih);
    ih.biWidth    = static_cast<LONG>(w);
    ih.biHeight   = static_cast<LONG>(h);
    ih.biPlanes   = 1;
    ih.biBitCount = 24;
    ih.biCompression = BI_RGB;
    ih.biSizeImage   = static_cast<DWORD>(pixels.size());

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, m_capturePath.c_str(), L"wb") == 0 && fp)
    {
        std::fwrite(&fh, sizeof(fh), 1, fp);
        std::fwrite(&ih, sizeof(ih), 1, fp);
        std::fwrite(pixels.data(), 1, pixels.size(), fp);
        std::fclose(fp);
    }
    m_readback.Reset();
}

// GPU の処理がすべて終わるまで待つ
//   m_fenceValues[i] は「フレーム i の次の提出に割り当てるフェンス値」を表す
void App::WaitForGpu()
{
    const UINT64 value = m_fenceValues[m_frameIndex];
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), value), "Signal");
    ThrowIfFailed(m_fence->SetEventOnCompletion(value, m_fenceEvent), "SetEventOnCompletion");
    WaitForSingleObject(m_fenceEvent, INFINITE);

    // すべてのフレームが空いたので、以降の提出には新しい値を使う
    for (auto& v : m_fenceValues)
    {
        v = value + 1;
    }
}

// 今フレームの完了をフェンスで通知し、次のバックバッファが GPU で使用中でなくなるまで待つ
void App::MoveToNextFrame()
{
    const UINT64 current = m_fenceValues[m_frameIndex];
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), current), "Signal");

    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
        // このバックバッファ (とコマンドアロケーター / 定数バッファ) を前回使った処理の完了を待つ
        ThrowIfFailed(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent),
                      "SetEventOnCompletion");
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
    m_fenceValues[m_frameIndex] = current + 1;
}

// -----------------------------------------------------------------------------
// 入力 / ウィンドウイベント
// -----------------------------------------------------------------------------
void App::OnResize(UINT width, UINT height)
{
    if (width == 0 || height == 0)
    {
        m_minimized = true;
        return;
    }
    m_minimized = false;
    if (width == m_width && height == m_height)
    {
        return;
    }

    WaitForGpu();
    for (auto& bb : m_backBuffers)
    {
        bb.Reset();
    }
    m_depthBuffer.Reset();

    m_width  = width;
    m_height = height;
    ThrowIfFailed(m_swapChain->ResizeBuffers(kFrameCount, m_width, m_height, kBackBufferFormat, 0), "ResizeBuffers");
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    CreateSizeDependentResources();
}

void App::OnKeyDown(WPARAM key)
{
    switch (key)
    {
    case '1': m_mode = ModeBlinnPhong; break;
    case '2': m_mode = ModePhong; break;
    case '3': m_mode = ModeDiffuse; break;
    case '4': m_mode = ModeSpecOnly; break;
    case VK_UP: m_shininessScale = std::min(m_shininessScale * 2.0f, 64.0f); break;
    case VK_DOWN: m_shininessScale = std::max(m_shininessScale * 0.5f, 1.0f / 64.0f); break;
    case 'R': m_shininessScale = 1.0f; break;
    case VK_SPACE: m_animateLight = !m_animateLight; break;
    case VK_LEFT: m_camYaw -= 0.1f; break;
    case VK_RIGHT: m_camYaw += 0.1f; break;
    case VK_ESCAPE: PostMessageW(m_hwnd, WM_CLOSE, 0, 0); break;
    default: return;
    }
    UpdateTitle();
}

void App::OnMouseMove(int x, int y)
{
    if (!m_dragging)
    {
        return;
    }
    m_camYaw   += (x - m_lastMouse.x) * 0.008f;
    m_camPitch += (y - m_lastMouse.y) * 0.008f;
    m_camPitch  = std::clamp(m_camPitch, 0.05f, 1.45f);
    m_lastMouse = {x, y};
}

void App::OnMouseWheel(int delta)
{
    m_camDistance = std::clamp(m_camDistance - delta / 120.0f * 0.6f, 3.0f, 30.0f);
}

void App::UpdateTitle()
{
    const wchar_t* modeName = L"";
    switch (m_mode)
    {
    case ModeBlinnPhong: modeName = L"Blinn-Phong"; break;
    case ModePhong: modeName = L"Phong"; break;
    case ModeDiffuse: modeName = L"Diffuse only"; break;
    case ModeSpecOnly: modeName = L"Specular only"; break;
    }
    wchar_t title[256];
    swprintf_s(title, L"DX12 Blinn-Phong  |  Mode: %s  |  Shininess x%.3g  |  Light: %s  "
                      L"[1-4: mode, Up/Down: shininess, Space: light, Drag/Wheel: camera]",
               modeName, m_shininessScale, m_animateLight ? L"moving" : L"paused");
    SetWindowTextW(m_hwnd, title);
}

// -----------------------------------------------------------------------------
// Win32
// -----------------------------------------------------------------------------
App* g_app = nullptr;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    try
    {
        switch (msg)
        {
        case WM_SIZE:
            if (g_app)
            {
                g_app->OnResize(LOWORD(lp), HIWORD(lp));
            }
            return 0;
        case WM_KEYDOWN:
            if (g_app)
            {
                g_app->OnKeyDown(wp);
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (g_app)
            {
                g_app->OnMouseDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            }
            return 0;
        case WM_LBUTTONUP:
            if (g_app)
            {
                g_app->OnMouseUp();
            }
            return 0;
        case WM_MOUSEMOVE:
            if (g_app)
            {
                g_app->OnMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            }
            return 0;
        case WM_MOUSEWHEEL:
            if (g_app)
            {
                g_app->OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
    }
    catch (const std::exception& e)
    {
        MessageBoxA(hwnd, e.what(), "Error", MB_OK | MB_ICONERROR);
        PostQuitMessage(1);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// コマンドライン: --capture <file.bmp> で 120 フレーム目を保存して終了
std::wstring ParseCapturePath()
{
    int     argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring path;
    for (int i = 1; argv && i + 1 < argc; ++i)
    {
        if (std::wstring(argv[i]) == L"--capture")
        {
            path = argv[i + 1];
        }
    }
    LocalFree(argv);
    return path;
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int nCmdShow)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon         = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"DX12BlinnPhongWindow";
    RegisterClassExW(&wc);

    RECT rc{0, 0, 1280, 720};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DX12 Blinn-Phong", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hInstance,
                                nullptr);
    if (!hwnd)
    {
        return 1;
    }

    int exitCode = 0;
    try
    {
        App app(hwnd, ParseCapturePath());
        g_app = &app;
        ShowWindow(hwnd, nCmdShow);

        MSG msg{};
        while (msg.message != WM_QUIT)
        {
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }
            app.Tick();
            if (app.CaptureFinished())
            {
                DestroyWindow(hwnd);
            }
        }
        exitCode = static_cast<int>(msg.wParam);
        g_app    = nullptr;
    }
    catch (const std::exception& e)
    {
        g_app = nullptr;
        MessageBoxA(hwnd, e.what(), "Error", MB_OK | MB_ICONERROR);
        exitCode = 1;
    }
    return exitCode;
}
