// The game's end, without the game (E050): S.T.A.L.K.E.R. 2 crashed on exit because the add-on, unloaded while the last Direct3D 12 device
// was being destroyed, made ReShade destroy it once more. A small Direct3D 12 app under a real ReShade and the real add-on: frames with
// depth, motion and a camera handed over as Streamline does, so that the hands mask is measured, then everything let go. Not a CTest.
// Put into a scratch folder: this program named Stalker2-Win64-Shipping.exe (the adapter goes by the name), its sl.interposer.dll, the
// game's dxgi.dll (ReShade with add-on support) and FrameWarp.addon64. Never into a game's folder.
//   [main|exit]   the device's last reference goes in main, or while the process exits (sl.interposer.dll's, as nvngx_dlss.dll's)
// Good: exit code 0 and no "fault" in FrameWarp\logs\crash.txt.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT W = 1280, H = 720;
struct Token { virtual operator std::uint32_t() const { return id; } std::uint32_t id = 0; };
// Streamline's structures, as streamline_hooks.cpp reads them (each begins with a 32-byte base)
struct SlBase { void* next = nullptr; std::uint64_t type[2] = {0x1111, 0x2222}; std::uint64_t version = 1; };
struct SlResource { SlBase base; std::uint8_t type = 0; std::uint8_t pad[7]{}; void* native = nullptr; void* rest[2]{}; std::uint32_t state = 0, width = 0, height = 0; std::uint32_t more[16]{}; };
struct SlTag { SlBase base; SlResource* resource = nullptr; std::uint32_t type = 0, lifecycle = 0; const std::uint32_t* extent = nullptr; };
static_assert(offsetof(SlResource, native) == 40 && offsetof(SlResource, state) == 64 && offsetof(SlResource, width) == 68 && sizeof(SlTag) == 56);
void put(std::uint8_t* raw, int at, float v) { std::memcpy(raw + at, &v, 4); }

int run(bool at_exit) {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwExit";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"FrameWarp exit harness", WS_POPUP, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return 2;
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; !device && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
        adapter.Reset();
    }
    if (!device) { std::printf("SKIP: no NVIDIA device\n"); return 2; }
    // (after the add-on, which ReShade loads with the device: modules go in the reverse order when the process exits)
    const HMODULE sl = LoadLibraryW(L"sl.interposer.dll");
    const auto constants = reinterpret_cast<int (*)(const void*, const void*, const void*)>(GetProcAddress(sl, "slSetConstants"));
    const auto tag = reinterpret_cast<int (*)(const void*, const void*, const void*, std::uint32_t, void*)>(GetProcAddress(sl, "slSetTagForFrame"));
    const auto keep = reinterpret_cast<int (*)(void*)>(GetProcAddress(sl, "slSetD3DDevice"));
    if (!constants || !tag || !keep || !GetModuleHandleW(L"FrameWarp.addon64")) { std::printf("SKIP: sl.interposer.dll, ReShade or the add-on is missing\n"); return 2; }
    if (at_exit) keep(device.Get());

    const D3D12_COMMAND_QUEUE_DESC qd{};
    ComPtr<ID3D12CommandQueue> queue;
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R10G10B10A2_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> chain;
    if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), window, &sd, nullptr, nullptr, &chain))) return 2;
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = W; td.Height = H; td.DepthOrArraySize = 1; td.MipLevels = 1; td.SampleDesc.Count = 1;
    ComPtr<ID3D12Resource> depth, motion;
    td.Format = DXGI_FORMAT_R32G8X24_TYPELESS; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth));
    td.Format = DXGI_FORMAT_R16G16_FLOAT; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&motion));
    if (!depth || !motion) return 2;
    ComPtr<ID3D12DescriptorHeap> dsvs, rtvs;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
    const auto dsv = dsvs->GetCPUDescriptorHandleForHeapStart(), rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
    D3D12_DEPTH_STENCIL_VIEW_DESC dv{}; dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(depth.Get(), &dv, dsv);
    device->CreateRenderTargetView(motion.Get(), nullptr, rtv);
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> list;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    list->Close();
    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    alignas(16) std::uint8_t c[32 + 424 + 64]{};  // sl::Constants
    std::uint8_t* raw = c + 32;
    put(raw, 0, 1); put(raw, 20, 1.78f); put(raw, 44, -1); put(raw, 56, 1);  // (projection: w = -z, depth = near / distance)
    for (int i = 0; i < 4; ++i) { put(raw, 64 + i * 20, 1); put(raw, 192 + i * 20, 1); }
    put(raw, 328, 1); put(raw, 332, 1); put(raw, 360, 1); put(raw, 368, 1); put(raw, 388, 1);
    put(raw, 392, 1); put(raw, 396, 100000); put(raw, 400, 1); put(raw, 404, 1.78f);
    raw[412] = 1; raw[413] = 1;
    Token token;
    const std::uint32_t viewport = 0;
    for (int f = 0; f < 90; ++f) {
        token.id = std::uint32_t(100 + f);
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0.01f, 0, 0, nullptr);
        const float none[4] = {};
        list->ClearRenderTargetView(rtv, none, 0, nullptr);
        SlResource res[2];
        res[0].native = depth.Get(); res[0].state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        res[1].native = motion.Get(); res[1].state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        SlTag tags[2];
        tags[0].resource = &res[0]; tags[0].type = 0;
        tags[1].resource = &res[1]; tags[1].type = 1;
        constants(c, &token, &viewport);
        tag(&token, &viewport, tags, 2, list.Get());
        list->Close();
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (FAILED(chain->Present(0, 0))) return 2;
        queue->Signal(fence.Get(), std::uint64_t(f) + 1);
        fence->SetEventOnCompletion(std::uint64_t(f) + 1, done);
        if (WaitForSingleObject(done, 5000) != WAIT_OBJECT_0) return 2;
        Sleep(8);
    }
    return 0;
}  // (everything let go here, the device last)
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const int result = run(argc > 1 && std::string(argv[1]) == "exit");
    std::printf("frames done (%d), leaving main\n", result);
    return result;
}
