#pragma once
// Shared D3D12 scaffolding for FrameWarp GPU tests (adapter lookup, command queue/fence/upload/readback, RAII window, fp16).
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace fw_test {

using Microsoft::WRL::ComPtr;

inline void require_ok(bool ok, const char* file, int line, const char* expr) {
    if (!ok) {
        std::printf("FAILED %s:%d %s\n", file, line, expr);
        std::exit(1);
    }
}
#define FW_TEST_NEED(x) ::fw_test::require_ok(static_cast<bool>(x), __FILE__, __LINE__, #x)

inline float half_to_float(std::uint16_t h) {
    const std::uint32_t s = (h >> 15) & 1u, e = (h >> 10) & 31u, m = h & 1023u;
    if (e == 0) return m == 0 ? (s ? -0.0f : 0.0f) : std::ldexp(float(m), -24) * (s ? -1.0f : 1.0f);
    if (e == 31) return m ? 0.0f : (s ? -1e30f : 1e30f);
    return std::ldexp(float(1024 + m), int(e) - 25) * (s ? -1.0f : 1.0f);
}

inline ComPtr<IDXGIAdapter1> find_nvidia_adapter() {
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        if (d.VendorId == 0x10DE && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return a;
        a.Reset();
    }
    return nullptr;
}

inline D3D12_RESOURCE_BARRIER transition_barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}

struct TestWindow {
    HWND hwnd = nullptr;
    explicit TestWindow(const wchar_t* cls = L"FWTestWindow", int w = 640, int h = 360) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = cls;
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(0, cls, L"", WS_POPUP, 0, 0, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    }
    ~TestWindow() { if (hwnd) DestroyWindow(hwnd); }
    TestWindow(const TestWindow&) = delete;
    TestWindow& operator=(const TestWindow&) = delete;
    operator HWND() const { return hwnd; }
};

struct GpuContext {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtvs;
    UINT64 value = 0;
    UINT rtv_next = 0;

    void init(ID3D12Device* existing = nullptr, bool prefer_nvidia = true, bool start_open = true, bool with_rtv = false) {
        if (existing) {
            device = existing;
        } else {
            ComPtr<IDXGIAdapter1> a = prefer_nvidia ? find_nvidia_adapter() : nullptr;
            FW_TEST_NEED(SUCCEEDED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))));
        }
        const D3D12_COMMAND_QUEUE_DESC q{};
        FW_TEST_NEED(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
        FW_TEST_NEED(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
        FW_TEST_NEED(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
        if (!start_open) FW_TEST_NEED(SUCCEEDED(list->Close()));
        FW_TEST_NEED(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
        if (with_rtv) {
            D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            FW_TEST_NEED(SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs))));
        }
    }

    void open() {
        FW_TEST_NEED(SUCCEEDED(alloc->Reset()));
        FW_TEST_NEED(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
        rtv_next = 0;
    }

    void submit() {
        FW_TEST_NEED(SUCCEEDED(list->Close()));
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
    }

    void wait() {
        FW_TEST_NEED(SUCCEEDED(queue->Signal(fence.Get(), ++value)));
        FW_TEST_NEED(SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)));
    }

    void go() {
        submit();
        wait();
        open();
    }

    ComPtr<ID3D12Resource> make(D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES s) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = type;
        ComPtr<ID3D12Resource> r;
        FW_TEST_NEED(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, s, nullptr, IID_PPV_ARGS(&r))));
        return r;
    }

    static D3D12_RESOURCE_DESC buffer_desc(UINT64 n) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = n;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return d;
    }

    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        const auto x = transition_barrier(r, a, b);
        list->ResourceBarrier(1, &x);
    }

    // Assumes command list is open and leaves it open after waiting for GPU completion.
    template <class T, class F>
    ComPtr<ID3D12Resource> upload_texture(DXGI_FORMAT format, UINT w, UINT h, F value_at,
                                          D3D12_RESOURCE_STATES final_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w;
        d.Height = h;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = format;
        d.SampleDesc.Count = 1;
        auto t = make(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 n = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &n);
        auto up = make(D3D12_HEAP_TYPE_UPLOAD, buffer_desc(n), D3D12_RESOURCE_STATE_GENERIC_READ);
        char* p = nullptr;
        FW_TEST_NEED(SUCCEEDED(up->Map(0, nullptr, reinterpret_cast<void**>(&p))));
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x)
                reinterpret_cast<T*>(p + y * fp.Footprint.RowPitch)[x] = value_at(x, y);
        up->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION to{t.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION from{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        from.PlacedFootprint = fp;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barrier(t.Get(), D3D12_RESOURCE_STATE_COPY_DEST, final_state);
        go();
        return t;
    }

    // Assumes command list is open and leaves it open after waiting for GPU completion.
    template <class T>
    std::vector<T> read_texture(ID3D12Resource* t,
                                D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        const auto d = t->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 n = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &n);
        auto back = make(D3D12_HEAP_TYPE_READBACK, buffer_desc(n), D3D12_RESOURCE_STATE_COPY_DEST);
        if (state != D3D12_RESOURCE_STATE_COPY_SOURCE) barrier(t, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from{t, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION to{back.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        to.PlacedFootprint = fp;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        if (state != D3D12_RESOURCE_STATE_COPY_SOURCE) barrier(t, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
        go();
        const UINT w = UINT(d.Width), h = d.Height;
        std::vector<T> out(std::size_t(w) * h);
        char* p = nullptr;
        FW_TEST_NEED(SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(&p))));
        for (UINT y = 0; y < h; ++y) std::memcpy(&out[std::size_t(y) * w], p + y * fp.Footprint.RowPitch, w * sizeof(T));
        back->Unmap(0, nullptr);
        return out;
    }
};

}  // namespace fw_test
