// A compute shader of the add-on's own on the game's Direct3D 12 list: up to two textures read, one written, all of them its own copies,
// left in the common state. Its descriptors come from a ring, so that the frames still on the GPU keep theirs.
// A new device: pass = {} (nothing in it outlives the device it was made on).
#pragma once
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <initializer_list>
#include <string_view>
#include <utility>

namespace fw {

// The plain format of a typeless one: a shader reads only a typed one, and a swapchain made format-mutable is reported typeless.
inline DXGI_FORMAT typed_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return f;
    }
}

class ComputePass {
public:
    // Made at the first call, tried once. `inputs`: textures read (t0..; the one written is u0). `variant`: a macro its second form is
    // compiled with. False: it cannot run - `failed_at` says where it went wrong, at the call that tried.
    bool ready(ID3D12Device* device, std::string_view shader, const char* name, UINT inputs, const char* variant = nullptr, const char** failed_at = nullptr) {
        if (pso_[0]) return true;
        if (tried_ || !device) return false;
        tried_ = true;
        inputs_ = inputs;
        const char* wrong = make(device, shader, name, variant);
        if (wrong) pso_[0].Reset();
        if (failed_at) *failed_at = wrong;
        return !wrong;
    }
    // The views, the states and the pass set on the list; then dispatch (apart, so that it can be timed on its own).
    void begin(ID3D12Device* device, ID3D12GraphicsCommandList* list, std::initializer_list<ID3D12Resource*> read, ID3D12Resource* written, bool variant = false) {
        const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const UINT base = (next_++ % kRing) * (inputs_ + 1);
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += SIZE_T(base) * step;
        barriers_ = 0;
        auto use = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES state) {
            auto& b = barrier_[barriers_++];
            b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, state};
        };
        for (ID3D12Resource* r : read) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = typed_format(r->GetDesc().Format);
            sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(r, &sv, cpu);
            cpu.ptr += step;
            use(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        size_ = written->GetDesc();
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
        uv.Format = size_.Format;
        uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(written, nullptr, &uv, cpu);
        use(written, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(barriers_, barrier_);
        ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(root_.Get());
        list->SetPipelineState(pso_[variant].Get());
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += UINT64(base) * step;
        list->SetComputeRootDescriptorTable(0, gpu);
    }
    void dispatch(ID3D12GraphicsCommandList* list) {
        list->Dispatch(UINT((size_.Width + 7) / 8), (size_.Height + 7) / 8, 1);
        for (UINT i = 0; i < barriers_; ++i) std::swap(barrier_[i].Transition.StateBefore, barrier_[i].Transition.StateAfter);
        list->ResourceBarrier(barriers_, barrier_);
    }

private:
    static constexpr UINT kRing = 8;
    const char* make(ID3D12Device* device, std::string_view shader, const char* name, const char* variant) {
        Microsoft::WRL::ComPtr<ID3DBlob> code[2], errors, blob;
        const D3D_SHADER_MACRO macros[] = {{variant, "1"}, {nullptr, nullptr}};
        for (int i = 0; i < (variant ? 2 : 1); ++i)
            if (FAILED(D3DCompile(shader.data(), shader.size(), name, i ? macros : nullptr, nullptr, "main", "cs_5_0", 0, 0, &code[i], &errors))) return "shader";
        const D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, inputs_, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, inputs_}};
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.DescriptorTable = {2, ranges};
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        const D3D12_ROOT_SIGNATURE_DESC rd{1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) return "root signature";
        const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, (inputs_ + 1) * kRing, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return "pipeline";
        for (int i = 0; i < (variant ? 2 : 1); ++i) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = root_.Get();
            pd.CS = {code[i]->GetBufferPointer(), code[i]->GetBufferSize()};
            if (FAILED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso_[i])))) return "pipeline";
        }
        return nullptr;
    }
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[2];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    UINT inputs_ = 0, next_ = 0, barriers_ = 0;
    bool tried_ = false;
    D3D12_RESOURCE_BARRIER barrier_[3]{};
    D3D12_RESOURCE_DESC size_{};
};

}  // namespace fw
