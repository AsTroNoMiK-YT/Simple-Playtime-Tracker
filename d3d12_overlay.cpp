#include "d3d12_overlay.hpp"
#include "hud_painter.hpp"
#include "playtime_state.hpp"
#include "third_party/minhook/include/MinHook.h"

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

IUnknown* CanonicalUnknown(IUnknown* obj) {
    if (!obj) return nullptr;
    IUnknown* unk = nullptr;
    if (SUCCEEDED(obj->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&unk))) && unk) {
        unk->Release();
        return unk;
    }
    return obj;
}

// Dynamic function pointers (avoid static import of d3d12.dll / dxgi.dll / d3dcompiler_47.dll)
using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

PFN_D3D12CreateDevice g_pfnD3D12CreateDevice = nullptr;
PFN_D3D12SerializeRootSignature g_pfnD3D12SerializeRootSignature = nullptr;
PFN_CreateDXGIFactory1 g_pfnCreateDXGIFactory1 = nullptr;
PFN_D3DCompile g_pfnD3DCompile = nullptr;

// Hooked target originals
using PFN_ExecuteCommandLists = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using PFN_ResizeBuffers1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);

PFN_ExecuteCommandLists g_origExecuteCommandLists = nullptr;
PFN_Present g_origPresent = nullptr;
PFN_Present1 g_origPresent1 = nullptr;
PFN_ResizeBuffers g_origResizeBuffers = nullptr;
PFN_ResizeBuffers1 g_origResizeBuffers1 = nullptr;

HANDLE g_stopEvent = nullptr;
HANDLE g_initThread = nullptr;
bool g_hooksInstalled = false;

// Queue tracking (captures DIRECT queues per canonical ID3D12Device IUnknown*)
struct DeviceQueueEntry {
    IUnknown* devUnk = nullptr;
    ID3D12CommandQueue* queue = nullptr;
};
SRWLOCK g_queueLock = SRWLOCK_INIT;
DeviceQueueEntry g_queues[8] = {};

void RecordDirectQueue(ID3D12CommandQueue* queue) {
    if (!queue) return;
    D3D12_COMMAND_QUEUE_DESC desc = queue->GetDesc();
    if (desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;

    ID3D12Device* dev = nullptr;
    if (FAILED(queue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || !dev) {
        return;
    }
    IUnknown* devUnk = CanonicalUnknown(dev);
    dev->Release();
    if (!devUnk) return;

    AcquireSRWLockExclusive(&g_queueLock);
    int emptySlot = -1;
    for (int i = 0; i < 8; ++i) {
        if (g_queues[i].devUnk == devUnk) {
            g_queues[i].queue = queue;
            ReleaseSRWLockExclusive(&g_queueLock);
            return;
        }
        if (emptySlot < 0 && g_queues[i].devUnk == nullptr) {
            emptySlot = i;
        }
    }
    int slot = (emptySlot >= 0) ? emptySlot : 0;
    g_queues[slot] = {devUnk, queue};
    ReleaseSRWLockExclusive(&g_queueLock);
}

ID3D12CommandQueue* LookupDirectQueue(IUnknown* devUnk) {
    if (!devUnk) return nullptr;
    ID3D12CommandQueue* found = nullptr;
    AcquireSRWLockShared(&g_queueLock);
    for (int i = 0; i < 8; ++i) {
        if (g_queues[i].devUnk == devUnk) {
            found = g_queues[i].queue;
            break;
        }
    }
    ReleaseSRWLockShared(&g_queueLock);
    return found;
}

// Overlay D3D12 rendering state (guarded by g_renderLock)
CRITICAL_SECTION g_renderLock;
bool g_renderLockInit = false;

constexpr UINT kMaxBackBuffers = 8;
constexpr UINT kUploadSlots = 2;

struct BackBufferFrame {
    ID3D12Resource* resource = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    ID3D12CommandAllocator* allocator = nullptr;
    UINT64 fenceValue = 0;
};

struct UploadSlot {
    ID3D12Resource* buffer = nullptr;
    UINT64 size = 0;
    UINT64 fenceValue = 0;
};

struct RetiredResource {
    ID3D12Resource* resource = nullptr;
    UINT64 fenceValue = 0;
};

struct OverlayRenderState {
    IDXGISwapChain* activeSwapChain = nullptr;
    ID3D12Device* device = nullptr;
    IUnknown* deviceUnk = nullptr;

    ID3D12DescriptorHeap* rtvHeap = nullptr;
    ID3D12DescriptorHeap* srvHeap = nullptr;
    UINT rtvIncrement = 0;

    ID3D12RootSignature* rootSig = nullptr;
    ID3D12PipelineState* pso = nullptr;
    DXGI_FORMAT psoFormat = DXGI_FORMAT_UNKNOWN;
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;

    ID3D12GraphicsCommandList* cmdList = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE fenceEvent = nullptr;
    UINT64 nextFenceValue = 1;

    BackBufferFrame frames[kMaxBackBuffers] = {};
    UINT bufferCount = 0;

    UploadSlot uploadSlots[kUploadSlots] = {};
    UINT currentUploadSlot = 0;

    ID3D12Resource* overlayTex = nullptr;
    UINT texW = 0;
    UINT texH = 0;
    bool texInCopyDest = false;
    bool texPendingUpload = false;
    std::vector<RetiredResource> retired;

    // UI state
    bool modeInitialized = false;
    OverlayMode mode = OverlayMode::Hidden;
    OverlayCorner corner = OverlayCorner::TopRight;
    bool cornerOverridden = false;
    bool prevToggleDown = false;
    bool prevCornerDown = false;

    bool toastStarted = false;
    bool toastDone = false;
    ULONGLONG toastStartTick = 0;

    HudVisualKind lastKind = HudVisualKind::None;
    uint64_t lastSecond = UINT64_MAX;
    uint32_t lastSwapHeight = 0;
    OverlayCorner lastCorner = OverlayCorner::TopRight;
    OverlayTheme lastTheme = OverlayTheme::Cyan;
    int lastOpacity = -1;
    int lastScale = -1;
    std::wstring lastToggleLbl;
    std::wstring lastCornerLbl;
    HudBitmap cachedBitmap;
};

OverlayRenderState g_rs;

const char* kOverlayHLSL = R"(
cbuffer OverlayCB : register(b0) {
    float4 rectNDC; // x0, y0, x1, y1
    float fade;
    float isHDR;
    float hdrScale;
    float pad;
};

Texture2D<float4> g_tex : register(t0);
SamplerState g_samp : register(s0);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    float2 uvs[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
        float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0)
    };
    float2 uv = uvs[id];
    float x = lerp(rectNDC.x, rectNDC.z, uv.x);
    float y = lerp(rectNDC.y, rectNDC.w, uv.y);

    VSOut o;
    o.pos = float4(x, y, 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOut input) : SV_TARGET {
    float4 c = g_tex.Sample(g_samp, input.uv);
    if (isHDR > 0.5 && c.a > 1e-5) {
        float3 straight = saturate(c.rgb / c.a);
        float3 lin = pow(straight, 2.2);
        c.rgb = lin * hdrScale * c.a;
    }
    return c * fade;
}
)";

void WaitForFenceValue(UINT64 val) {
    if (!g_rs.fence || !g_rs.fenceEvent || val == 0) return;
    if (g_rs.fence->GetCompletedValue() < val) {
        g_rs.fence->SetEventOnCompletion(val, g_rs.fenceEvent);
        WaitForSingleObject(g_rs.fenceEvent, 5000);
    }
}

void WaitForGpu(ID3D12CommandQueue* queue) {
    if (!g_rs.fence || !g_rs.fenceEvent) return;
    if (queue) {
        UINT64 signalVal = g_rs.nextFenceValue++;
        if (SUCCEEDED(queue->Signal(g_rs.fence, signalVal))) {
            WaitForFenceValue(signalVal);
            return;
        }
    }
    if (g_rs.nextFenceValue > 1) {
        WaitForFenceValue(g_rs.nextFenceValue - 1);
    }
}

void ReclaimRetiredResources() {
    if (!g_rs.fence) return;
    UINT64 completed = g_rs.fence->GetCompletedValue();
    for (size_t i = 0; i < g_rs.retired.size();) {
        if (g_rs.retired[i].fenceValue <= completed) {
            SafeRelease(g_rs.retired[i].resource);
            g_rs.retired.erase(g_rs.retired.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

void ReleaseBackBuffers() {
    for (UINT i = 0; i < kMaxBackBuffers; ++i) {
        SafeRelease(g_rs.frames[i].resource);
    }
    g_rs.bufferCount = 0;
}

void TeardownDeviceResources(ID3D12CommandQueue* queue) {
    WaitForGpu(queue);

    ReleaseBackBuffers();
    for (UINT i = 0; i < kMaxBackBuffers; ++i) {
        SafeRelease(g_rs.frames[i].allocator);
        g_rs.frames[i].fenceValue = 0;
    }
    for (UINT i = 0; i < kUploadSlots; ++i) {
        SafeRelease(g_rs.uploadSlots[i].buffer);
        g_rs.uploadSlots[i].size = 0;
        g_rs.uploadSlots[i].fenceValue = 0;
    }
    for (auto& r : g_rs.retired) {
        SafeRelease(r.resource);
    }
    g_rs.retired.clear();

    SafeRelease(g_rs.overlayTex);
    g_rs.texW = 0;
    g_rs.texH = 0;
    g_rs.texInCopyDest = false;
    g_rs.texPendingUpload = false;

    SafeRelease(g_rs.cmdList);
    SafeRelease(g_rs.pso);
    g_rs.psoFormat = DXGI_FORMAT_UNKNOWN;
    SafeRelease(g_rs.rootSig);
    SafeRelease(g_rs.vsBlob);
    SafeRelease(g_rs.psBlob);
    SafeRelease(g_rs.rtvHeap);
    SafeRelease(g_rs.srvHeap);
    SafeRelease(g_rs.fence);
    if (g_rs.fenceEvent) {
        CloseHandle(g_rs.fenceEvent);
        g_rs.fenceEvent = nullptr;
    }
    SafeRelease(g_rs.device);
    g_rs.deviceUnk = nullptr;
    g_rs.activeSwapChain = nullptr;
    g_rs.nextFenceValue = 1;
    g_rs.lastKind = HudVisualKind::None;
}

bool EnsureShaders() {
    if (g_rs.vsBlob && g_rs.psBlob) return true;
    if (!g_pfnD3DCompile) return false;

    ID3DBlob* err = nullptr;
    if (!g_rs.vsBlob) {
        HRESULT hr = g_pfnD3DCompile(
            kOverlayHLSL, std::strlen(kOverlayHLSL), "PlaytimeOverlay",
            nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &g_rs.vsBlob, &err
        );
        SafeRelease(err);
        if (FAILED(hr)) return false;
    }
    if (!g_rs.psBlob) {
        HRESULT hr = g_pfnD3DCompile(
            kOverlayHLSL, std::strlen(kOverlayHLSL), "PlaytimeOverlay",
            nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &g_rs.psBlob, &err
        );
        SafeRelease(err);
        if (FAILED(hr)) return false;
    }
    return true;
}

bool EnsurePipeline(ID3D12Device* dev, DXGI_FORMAT format) {
    if (!EnsureShaders()) return false;

    if (!g_rs.rootSig) {
        if (!g_pfnD3D12SerializeRootSignature) return false;

        D3D12_DESCRIPTOR_RANGE srvRange = {};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;
        srvRange.RegisterSpace = 0;
        srvRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[2] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.RegisterSpace = 0;
        params[0].Constants.Num32BitValues = 8;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &srvRange;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = 1;
        rsDesc.pStaticSamplers = &sampler;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ID3DBlob* sigBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = g_pfnD3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        SafeRelease(errBlob);
        if (FAILED(hr) || !sigBlob) {
            SafeRelease(sigBlob);
            return false;
        }
        hr = dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&g_rs.rootSig));
        SafeRelease(sigBlob);
        if (FAILED(hr)) return false;
    }

    if (!g_rs.pso || g_rs.psoFormat != format) {
        SafeRelease(g_rs.pso);
        g_rs.psoFormat = DXGI_FORMAT_UNKNOWN;

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = g_rs.rootSig;
        psoDesc.VS = {g_rs.vsBlob->GetBufferPointer(), g_rs.vsBlob->GetBufferSize()};
        psoDesc.PS = {g_rs.psBlob->GetBufferPointer(), g_rs.psBlob->GetBufferSize()};

        D3D12_RENDER_TARGET_BLEND_DESC rtBlend = {};
        rtBlend.BlendEnable = TRUE;
        rtBlend.LogicOpEnable = FALSE;
        rtBlend.SrcBlend = D3D12_BLEND_ONE;
        rtBlend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
        rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
        rtBlend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rtBlend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        psoDesc.BlendState.AlphaToCoverageEnable = FALSE;
        psoDesc.BlendState.IndependentBlendEnable = FALSE;
        psoDesc.BlendState.RenderTarget[0] = rtBlend;
        psoDesc.SampleMask = UINT_MAX;

        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.DepthClipEnable = FALSE;

        psoDesc.DepthStencilState.DepthEnable = FALSE;
        psoDesc.DepthStencilState.StencilEnable = FALSE;

        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = format;
        psoDesc.SampleDesc.Count = 1;

        if (FAILED(dev->CreateGraphicsPipelineState(&psoDesc, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&g_rs.pso)))) {
            return false;
        }
        g_rs.psoFormat = format;
    }

    return true;
}

bool EnsureSwapChainResources(IDXGISwapChain* swapChain, ID3D12Device* dev, ID3D12CommandQueue* queue, DXGI_SWAP_CHAIN_DESC& desc) {
    IUnknown* devUnk = CanonicalUnknown(dev);
    if (g_rs.activeSwapChain != swapChain || g_rs.deviceUnk != devUnk) {
        TeardownDeviceResources(queue);
        g_rs.activeSwapChain = swapChain;
        g_rs.device = dev;
        g_rs.device->AddRef();
        g_rs.deviceUnk = devUnk;
    }

    if (!g_rs.fence) {
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&g_rs.fence)))) {
            return false;
        }
        g_rs.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_rs.nextFenceValue = 1;
    }

    if (!g_rs.rtvHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = kMaxBackBuffers;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_rs.rtvHeap)))) {
            return false;
        }
        g_rs.rtvIncrement = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    }

    if (!g_rs.srvHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 1;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&g_rs.srvHeap)))) {
            return false;
        }
    }

    UINT count = (std::min)(desc.BufferCount, kMaxBackBuffers);
    if (count == 0) return false;

    if (g_rs.bufferCount != count || g_rs.frames[0].resource == nullptr) {
        ReleaseBackBuffers();
        D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = g_rs.rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < count; ++i) {
            if (!g_rs.frames[i].allocator) {
                if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&g_rs.frames[i].allocator)))) {
                    ReleaseBackBuffers();
                    return false;
                }
            }
            if (FAILED(swapChain->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&g_rs.frames[i].resource)))) {
                ReleaseBackBuffers();
                return false;
            }
            g_rs.frames[i].rtv = rtvStart;
            g_rs.frames[i].rtv.ptr += static_cast<SIZE_T>(i) * g_rs.rtvIncrement;
            dev->CreateRenderTargetView(g_rs.frames[i].resource, nullptr, g_rs.frames[i].rtv);
        }
        g_rs.bufferCount = count;
    }

    if (!g_rs.cmdList) {
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_rs.frames[0].allocator, nullptr, __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&g_rs.cmdList)))) {
            return false;
        }
        g_rs.cmdList->Close();
    }

    return EnsurePipeline(dev, desc.BufferDesc.Format);
}

bool EnsureOverlayTexture(ID3D12Device* dev, UINT w, UINT h, UINT64 retireFence) {
    if (g_rs.overlayTex && g_rs.texW == w && g_rs.texH == h) {
        return true;
    }

    if (g_rs.overlayTex) {
        g_rs.retired.push_back({g_rs.overlayTex, retireFence});
        g_rs.overlayTex = nullptr;
    }

    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC texDesc = {};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = w;
    texDesc.Height = h;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    if (FAILED(dev->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &texDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            __uuidof(ID3D12Resource), reinterpret_cast<void**>(&g_rs.overlayTex)))) {
        return false;
    }

    g_rs.texW = w;
    g_rs.texH = h;
    g_rs.texInCopyDest = true;

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(g_rs.overlayTex, &srvDesc, g_rs.srvHeap->GetCPUDescriptorHandleForHeapStart());

    return true;
}

bool EnsureUploadSlot(ID3D12Device* dev, UINT slotIdx, UINT64 requiredBytes) {
    UploadSlot& slot = g_rs.uploadSlots[slotIdx];
    WaitForFenceValue(slot.fenceValue);

    if (slot.buffer && slot.size >= requiredBytes) {
        return true;
    }
    SafeRelease(slot.buffer);
    slot.size = 0;

    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC bufDesc = {};
    bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufDesc.Width = requiredBytes;
    bufDesc.Height = 1;
    bufDesc.DepthOrArraySize = 1;
    bufDesc.MipLevels = 1;
    bufDesc.SampleDesc.Count = 1;
    bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(dev->CreateCommittedResource(
            &heapProps, D3D12_HEAP_FLAG_NONE, &bufDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            __uuidof(ID3D12Resource), reinterpret_cast<void**>(&slot.buffer)))) {
        return false;
    }
    slot.size = requiredBytes;
    return true;
}

void HandleHotkeysAndToast(const PlaytimeConfig& cfg, HudVisualKind& outKind, float& outFade, bool& outForceRedraw) {
    if (!g_rs.modeInitialized) {
        g_rs.modeInitialized = true;
        g_rs.mode = cfg.startMode;
        g_rs.corner = cfg.corner;
    }

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    const bool focused = (fgPid == GetCurrentProcessId());

    bool toggleDown = focused && ((GetAsyncKeyState(static_cast<int>(cfg.toggleVk)) & 0x8000) != 0);
    bool cornerDown = focused && ((GetAsyncKeyState(static_cast<int>(cfg.cornerVk)) & 0x8000) != 0);

    if (toggleDown && !g_rs.prevToggleDown) {
        g_rs.toastDone = true;
        if (g_rs.mode == OverlayMode::Hidden) {
            g_rs.mode = OverlayMode::Dashboard;
        } else if (g_rs.mode == OverlayMode::Dashboard) {
            g_rs.mode = OverlayMode::Compact;
        } else {
            g_rs.mode = OverlayMode::Hidden;
        }
        outForceRedraw = true;
    }
    g_rs.prevToggleDown = toggleDown;

    if (cornerDown && !g_rs.prevCornerDown) {
        g_rs.cornerOverridden = true;
        int c = (static_cast<int>(g_rs.corner) + 1) % 4;
        g_rs.corner = static_cast<OverlayCorner>(c);
        outForceRedraw = true;
    }
    g_rs.prevCornerDown = cornerDown;

    if (!g_rs.cornerOverridden) {
        if (g_rs.corner != cfg.corner) {
            g_rs.corner = cfg.corner;
            outForceRedraw = true;
        }
    }

    if (g_rs.mode == OverlayMode::Dashboard) {
        outKind = HudVisualKind::Dashboard;
        outFade = 1.0f;
        return;
    }
    if (g_rs.mode == OverlayMode::Compact) {
        outKind = HudVisualKind::Compact;
        outFade = 1.0f;
        return;
    }

    // Hidden mode: check startup toast
    if (cfg.startupToast && !g_rs.toastDone) {
        ULONGLONG now = GetTickCount64();
        if (!g_rs.toastStarted) {
            g_rs.toastStarted = true;
            g_rs.toastStartTick = now;
        }
        ULONGLONG elapsed = now - g_rs.toastStartTick;
        constexpr ULONGLONG kToastDurationMs = 4500;
        if (elapsed < kToastDurationMs) {
            outKind = HudVisualKind::Toast;
            if (elapsed < 300) {
                outFade = static_cast<float>(elapsed) / 300.0f;
            } else if (elapsed > 3800) {
                outFade = static_cast<float>(kToastDurationMs - elapsed) / 700.0f;
            } else {
                outFade = 1.0f;
            }
            outFade = std::clamp(outFade, 0.0f, 1.0f);
            return;
        }
        g_rs.toastDone = true;
    }

    outKind = HudVisualKind::None;
    outFade = 0.0f;
}

void RenderOverlayOnPresent(IDXGISwapChain* swapChain) {
    if (!swapChain || !g_renderLockInit) return;

    PlaytimeCheckConfigReload();
    PlaytimeConfig cfg = PlaytimeGetConfig();

    EnterCriticalSection(&g_renderLock);

    HudVisualKind kind = HudVisualKind::None;
    float fade = 1.0f;
    bool forceRedraw = false;
    HandleHotkeysAndToast(cfg, kind, fade, forceRedraw);

    if (kind == HudVisualKind::None || fade <= 0.005f) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    ID3D12Device* dev = nullptr;
    if (FAILED(swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || !dev) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    IUnknown* devUnk = CanonicalUnknown(dev);
    ID3D12CommandQueue* queue = LookupDirectQueue(devUnk);
    if (!queue) {
        dev->Release();
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    DXGI_SWAP_CHAIN_DESC scDesc = {};
    if (FAILED(swapChain->GetDesc(&scDesc))) {
        dev->Release();
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    const UINT swapW = scDesc.BufferDesc.Width;
    const UINT swapH = scDesc.BufferDesc.Height;
    if (swapW == 0 || swapH == 0) {
        dev->Release();
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    if (!EnsureSwapChainResources(swapChain, dev, queue, scDesc)) {
        dev->Release();
        LeaveCriticalSection(&g_renderLock);
        return;
    }
    dev->Release();

    ReclaimRetiredResources();

    // Get current backbuffer index
    UINT bbIdx = 0;
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&sc3))) && sc3) {
        bbIdx = sc3->GetCurrentBackBufferIndex();
        sc3->Release();
    }
    if (bbIdx >= g_rs.bufferCount) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    PlaytimeSnapshot snap = PlaytimeGetSnapshot();
    const bool configVisualChanged =
        (g_rs.lastCorner != g_rs.corner) ||
        (g_rs.lastTheme != cfg.theme) ||
        (g_rs.lastOpacity != cfg.opacity) ||
        (g_rs.lastScale != cfg.scale) ||
        (g_rs.lastToggleLbl != cfg.toggleKeyLabel) ||
        (g_rs.lastCornerLbl != cfg.cornerKeyLabel);

    const bool needRepaint =
        forceRedraw ||
        configVisualChanged ||
        (g_rs.lastKind != kind) ||
        (g_rs.lastSwapHeight != swapH) ||
        (kind != HudVisualKind::Toast && g_rs.lastSecond != snap.sessionSeconds) ||
        g_rs.cachedBitmap.bgra.empty();

    if (needRepaint) {
        PlaytimeConfig paintCfg = cfg;
        paintCfg.corner = g_rs.corner;
        g_rs.cachedBitmap = HudPainterRender(kind, snap, paintCfg, swapH);
        g_rs.lastKind = kind;
        g_rs.lastSecond = snap.sessionSeconds;
        g_rs.lastSwapHeight = swapH;
        g_rs.lastCorner = g_rs.corner;
        g_rs.lastTheme = cfg.theme;
        g_rs.lastOpacity = cfg.opacity;
        g_rs.lastScale = cfg.scale;
        g_rs.lastToggleLbl = cfg.toggleKeyLabel;
        g_rs.lastCornerLbl = cfg.cornerKeyLabel;
        g_rs.texPendingUpload = !g_rs.cachedBitmap.bgra.empty();
    }

    if (g_rs.cachedBitmap.bgra.empty() || g_rs.cachedBitmap.width == 0 || g_rs.cachedBitmap.height == 0) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    BackBufferFrame& frame = g_rs.frames[bbIdx];
    WaitForFenceValue(frame.fenceValue);

    const UINT64 retireFence = (g_rs.nextFenceValue > 1) ? (g_rs.nextFenceValue - 1) : 0;
    if (!EnsureOverlayTexture(g_rs.device, g_rs.cachedBitmap.width, g_rs.cachedBitmap.height, retireFence)) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    UINT uploadSlotIdx = 0;
    UINT64 alignedPitch = (static_cast<UINT64>(g_rs.texW) * 4ULL + 255ULL) & ~255ULL;
    UINT64 uploadBytes = alignedPitch * static_cast<UINT64>(g_rs.texH);
    bool doUpload = g_rs.texPendingUpload;

    if (doUpload) {
        uploadSlotIdx = g_rs.currentUploadSlot;
        g_rs.currentUploadSlot = (g_rs.currentUploadSlot + 1) % kUploadSlots;
        if (!EnsureUploadSlot(g_rs.device, uploadSlotIdx, uploadBytes)) {
            LeaveCriticalSection(&g_renderLock);
            return;
        }

        void* mapped = nullptr;
        D3D12_RANGE readRange = {0, 0};
        if (SUCCEEDED(g_rs.uploadSlots[uploadSlotIdx].buffer->Map(0, &readRange, &mapped)) && mapped) {
            uint8_t* dst = static_cast<uint8_t*>(mapped);
            const uint8_t* src = g_rs.cachedBitmap.bgra.data();
            const size_t rowBytes = static_cast<size_t>(g_rs.texW) * 4ULL;
            for (UINT r = 0; r < g_rs.texH; ++r) {
                std::memcpy(dst + static_cast<size_t>(r) * alignedPitch, src + static_cast<size_t>(r) * rowBytes, rowBytes);
            }
            g_rs.uploadSlots[uploadSlotIdx].buffer->Unmap(0, nullptr);
        } else {
            doUpload = false;
        }
    }

    if (FAILED(frame.allocator->Reset()) || FAILED(g_rs.cmdList->Reset(frame.allocator, g_rs.pso))) {
        LeaveCriticalSection(&g_renderLock);
        return;
    }

    if (doUpload) {
        if (!g_rs.texInCopyDest) {
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = g_rs.overlayTex;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            g_rs.cmdList->ResourceBarrier(1, &b);
            g_rs.texInCopyDest = true;
        }

        D3D12_TEXTURE_COPY_LOCATION dstLoc = {};
        dstLoc.pResource = g_rs.overlayTex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc = {};
        srcLoc.pResource = g_rs.uploadSlots[uploadSlotIdx].buffer;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint.Offset = 0;
        srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        srcLoc.PlacedFootprint.Footprint.Width = g_rs.texW;
        srcLoc.PlacedFootprint.Footprint.Height = g_rs.texH;
        srcLoc.PlacedFootprint.Footprint.Depth = 1;
        srcLoc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(alignedPitch);

        g_rs.cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        g_rs.texPendingUpload = false;
    }

    if (g_rs.texInCopyDest) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = g_rs.overlayTex;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        g_rs.cmdList->ResourceBarrier(1, &b);
        g_rs.texInCopyDest = false;
    }

    // Transition backbuffer PRESENT -> RENDER_TARGET
    D3D12_RESOURCE_BARRIER bbToRT = {};
    bbToRT.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bbToRT.Transition.pResource = frame.resource;
    bbToRT.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bbToRT.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    bbToRT.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_rs.cmdList->ResourceBarrier(1, &bbToRT);

    g_rs.cmdList->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);

    D3D12_VIEWPORT vp = {0.0f, 0.0f, static_cast<float>(swapW), static_cast<float>(swapH), 0.0f, 1.0f};
    D3D12_RECT scissor = {0, 0, static_cast<LONG>(swapW), static_cast<LONG>(swapH)};
    g_rs.cmdList->RSSetViewports(1, &vp);
    g_rs.cmdList->RSSetScissorRects(1, &scissor);

    g_rs.cmdList->SetGraphicsRootSignature(g_rs.rootSig);
    ID3D12DescriptorHeap* heaps[] = {g_rs.srvHeap};
    g_rs.cmdList->SetDescriptorHeaps(1, heaps);
    g_rs.cmdList->SetGraphicsRootDescriptorTable(1, g_rs.srvHeap->GetGPUDescriptorHandleForHeapStart());

    // Position in pixels based on corner
    float margin = 16.0f * (std::clamp)(static_cast<float>(swapH) / 1080.0f, 0.7f, 2.25f);
    float px = 0.0f;
    float py = 0.0f;
    float w = static_cast<float>(g_rs.texW);
    float h = static_cast<float>(g_rs.texH);

    switch (g_rs.corner) {
        case OverlayCorner::TopRight:
            px = static_cast<float>(swapW) - w - margin;
            py = margin;
            break;
        case OverlayCorner::BottomRight:
            px = static_cast<float>(swapW) - w - margin;
            py = static_cast<float>(swapH) - h - margin;
            break;
        case OverlayCorner::BottomLeft:
            px = margin;
            py = static_cast<float>(swapH) - h - margin;
            break;
        case OverlayCorner::TopLeft:
        default:
            px = margin;
            py = margin;
            break;
    }
    px = (std::max)(0.0f, px);
    py = (std::max)(0.0f, py);

    float ndcX0 = (px / static_cast<float>(swapW)) * 2.0f - 1.0f;
    float ndcX1 = ((px + w) / static_cast<float>(swapW)) * 2.0f - 1.0f;
    float ndcY0 = 1.0f - (py / static_cast<float>(swapH)) * 2.0f;
    float ndcY1 = 1.0f - ((py + h) / static_cast<float>(swapH)) * 2.0f;

    const bool isHDR = (scDesc.BufferDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
    float rootConsts[8] = {
        ndcX0, ndcY0, ndcX1, ndcY1,
        fade,
        isHDR ? 1.0f : 0.0f,
        2.5f,
        0.0f
    };
    g_rs.cmdList->SetGraphicsRoot32BitConstants(0, 8, rootConsts, 0);

    g_rs.cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_rs.cmdList->DrawInstanced(6, 1, 0, 0);

    // Transition backbuffer RENDER_TARGET -> PRESENT
    D3D12_RESOURCE_BARRIER bbToPresent = {};
    bbToPresent.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bbToPresent.Transition.pResource = frame.resource;
    bbToPresent.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bbToPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    bbToPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_rs.cmdList->ResourceBarrier(1, &bbToPresent);

    if (SUCCEEDED(g_rs.cmdList->Close())) {
        ID3D12CommandList* lists[] = {g_rs.cmdList};
        if (g_origExecuteCommandLists) {
            g_origExecuteCommandLists(queue, 1, lists);
        } else {
            queue->ExecuteCommandLists(1, lists);
        }

        UINT64 signalVal = g_rs.nextFenceValue++;
        if (SUCCEEDED(queue->Signal(g_rs.fence, signalVal))) {
            frame.fenceValue = signalVal;
            if (doUpload) {
                g_rs.uploadSlots[uploadSlotIdx].fenceValue = signalVal;
            }
        }
    }

    LeaveCriticalSection(&g_renderLock);
}

void STDMETHODCALLTYPE HookExecuteCommandLists(
    ID3D12CommandQueue* pQueue,
    UINT NumCommandLists,
    ID3D12CommandList* const* ppCommandLists
) {
    RecordDirectQueue(pQueue);
    g_origExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
}

HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    if ((Flags & DXGI_PRESENT_TEST) == 0) {
        RenderOverlayOnPresent(pSwapChain);
    }
    return g_origPresent(pSwapChain, SyncInterval, Flags);
}

HRESULT STDMETHODCALLTYPE HookPresent1(
    IDXGISwapChain1* pSwapChain,
    UINT SyncInterval,
    UINT PresentFlags,
    const DXGI_PRESENT_PARAMETERS* pPresentParameters
) {
    if ((PresentFlags & DXGI_PRESENT_TEST) == 0) {
        RenderOverlayOnPresent(pSwapChain);
    }
    return g_origPresent1(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags
) {
    if (g_renderLockInit) {
        EnterCriticalSection(&g_renderLock);
        if (g_rs.activeSwapChain == pSwapChain) {
            ID3D12CommandQueue* q = LookupDirectQueue(g_rs.deviceUnk);
            WaitForGpu(q);
            ReleaseBackBuffers();
        }
        LeaveCriticalSection(&g_renderLock);
    }
    return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

HRESULT STDMETHODCALLTYPE HookResizeBuffers1(
    IDXGISwapChain3* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT Format,
    UINT SwapChainFlags,
    const UINT* pCreationNodeMask,
    IUnknown* const* ppPresentQueue
) {
    if (g_renderLockInit) {
        EnterCriticalSection(&g_renderLock);
        if (g_rs.activeSwapChain == pSwapChain) {
            ID3D12CommandQueue* q = LookupDirectQueue(g_rs.deviceUnk);
            WaitForGpu(q);
            ReleaseBackBuffers();
        }
        LeaveCriticalSection(&g_renderLock);
    }
    return g_origResizeBuffers1(pSwapChain, BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
}

bool InstallHooksFromDummyObjects() {
    HMODULE hD3D12 = GetModuleHandleW(L"d3d12.dll");
    HMODULE hDXGI = GetModuleHandleW(L"dxgi.dll");
    if (!hD3D12 || !hDXGI) return false;

    HMODULE hCompiler = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!hCompiler) return false;

    g_pfnD3D12CreateDevice = reinterpret_cast<PFN_D3D12CreateDevice>(GetProcAddress(hD3D12, "D3D12CreateDevice"));
    g_pfnD3D12SerializeRootSignature = reinterpret_cast<PFN_D3D12SerializeRootSignature>(GetProcAddress(hD3D12, "D3D12SerializeRootSignature"));
    g_pfnCreateDXGIFactory1 = reinterpret_cast<PFN_CreateDXGIFactory1>(GetProcAddress(hDXGI, "CreateDXGIFactory1"));
    g_pfnD3DCompile = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(hCompiler, "D3DCompile"));

    if (!g_pfnD3D12CreateDevice || !g_pfnD3D12SerializeRootSignature || !g_pfnCreateDXGIFactory1 || !g_pfnD3DCompile) {
        return false;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PlaytimeDummyD3D12Class";
    RegisterClassExW(&wc);

    HWND dummyHwnd = CreateWindowExW(
        0, wc.lpszClassName, L"PlaytimeDummy",
        WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
        nullptr, nullptr, wc.hInstance, nullptr
    );
    if (!dummyHwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    IDXGIFactory2* factory = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain1* swap1 = nullptr;
    IDXGISwapChain3* swap3 = nullptr;

    bool ok = false;
    if (SUCCEEDED(g_pfnCreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory))) && factory) {
        HRESULT hrDev = g_pfnD3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&dev));
        if (FAILED(hrDev) || !dev) {
            IDXGIAdapter1* adapter = nullptr;
            for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
                hrDev = g_pfnD3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&dev));
                adapter->Release();
                if (SUCCEEDED(hrDev) && dev) break;
            }
        }

        if (dev) {
            D3D12_COMMAND_QUEUE_DESC qd = {};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            if (SUCCEEDED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&queue))) && queue) {
                DXGI_SWAP_CHAIN_DESC1 sd = {};
                sd.Width = 64;
                sd.Height = 64;
                sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                sd.SampleDesc.Count = 1;
                sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                sd.BufferCount = 2;
                sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

                if (SUCCEEDED(factory->CreateSwapChainForHwnd(queue, dummyHwnd, &sd, nullptr, nullptr, &swap1)) && swap1) {
                    void** qVtbl = *reinterpret_cast<void***>(queue);
                    void** sVtbl = *reinterpret_cast<void***>(swap1);

                    void* targetExec = qVtbl[10];
                    void* targetPresent = sVtbl[8];
                    void* targetResize = sVtbl[13];
                    void* targetPresent1 = sVtbl[22];
                    void* targetResize1 = nullptr;

                    if (SUCCEEDED(swap1->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swap3))) && swap3) {
                        void** s3Vtbl = *reinterpret_cast<void***>(swap3);
                        targetResize1 = s3Vtbl[39];
                    }

                    if (MH_Initialize() == MH_OK) {
                        bool created = true;
                        created &= (MH_CreateHook(targetExec, reinterpret_cast<void*>(HookExecuteCommandLists), reinterpret_cast<void**>(&g_origExecuteCommandLists)) == MH_OK);
                        created &= (MH_CreateHook(targetPresent, reinterpret_cast<void*>(HookPresent), reinterpret_cast<void**>(&g_origPresent)) == MH_OK);
                        created &= (MH_CreateHook(targetResize, reinterpret_cast<void*>(HookResizeBuffers), reinterpret_cast<void**>(&g_origResizeBuffers)) == MH_OK);
                        if (targetPresent1 && targetPresent1 != targetPresent) {
                            MH_CreateHook(targetPresent1, reinterpret_cast<void*>(HookPresent1), reinterpret_cast<void**>(&g_origPresent1));
                        }
                        if (targetResize1 && targetResize1 != targetResize) {
                            MH_CreateHook(targetResize1, reinterpret_cast<void*>(HookResizeBuffers1), reinterpret_cast<void**>(&g_origResizeBuffers1));
                        }
                        if (created && MH_EnableHook(MH_ALL_HOOKS) == MH_OK) {
                            g_hooksInstalled = true;
                            ok = true;
                        }
                    }
                }
            }
        }
    }

    SafeRelease(swap3);
    SafeRelease(swap1);
    SafeRelease(queue);
    SafeRelease(dev);
    SafeRelease(factory);
    DestroyWindow(dummyHwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

DWORD WINAPI HookInitWorker(LPVOID) {
    // Wait until the host process (Larp) loads both d3d12.dll and dxgi.dll itself,
    // so Agility SDK selection and any proxies initialize before we touch D3D12.
    while (true) {
        if (g_stopEvent && WaitForSingleObject(g_stopEvent, 100) != WAIT_TIMEOUT) {
            return 0;
        }
        if (GetModuleHandleW(L"d3d12.dll") && GetModuleHandleW(L"dxgi.dll")) {
            break;
        }
    }

    if (g_stopEvent && WaitForSingleObject(g_stopEvent, 150) != WAIT_TIMEOUT) {
        return 0;
    }

    if (!g_renderLockInit) {
        InitializeCriticalSection(&g_renderLock);
        g_renderLockInit = true;
    }

    HudPainterInit();
    InstallHooksFromDummyObjects();
    return 0;
}

} // namespace

void OverlayStart(HANDLE stopEvent) {
    g_stopEvent = stopEvent;
    g_initThread = CreateThread(nullptr, 0, HookInitWorker, nullptr, 0, nullptr);
}

void OverlayStop(bool graceful) {
    // Under Windows Loader Lock in DllMain(DLL_PROCESS_DETACH), never wait on threads,
    // call GdiplusShutdown, or Release() COM/D3D12 interfaces; simply unhook on explicit FreeLibrary.
    if (!graceful) {
        return;
    }
    if (g_hooksInstalled) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_hooksInstalled = false;
    }
}
