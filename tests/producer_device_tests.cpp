// The producer over what a game does to its devices and window: a device made anew, a resize after a menu with no
// frames, textures replaced while a frame recorded ahead still uses them. On this machine's GPU.
#include "addon/producer.hpp"
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <reshade.hpp>
#include <wrl/client.h>
#include <cstdio>
#include <memory>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace fw;
static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
using namespace reshade::api;

// ReShade's device, as far as the producer asks: the game's own and its GPU.
struct FakeDevice final : device {
    ID3D11Device* native = nullptr;
    LUID luid{};
    uint64_t get_native() const override { return reinterpret_cast<std::uint64_t>(native); }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    device_api get_api() const override { return device_api::d3d11; }
    bool check_capability(device_caps) const override { return false; }
    bool check_format_support(format, resource_usage) const override { return false; }
    bool create_sampler(const sampler_desc&, sampler*) override { return false; }
    void destroy_sampler(sampler) override {}
    bool create_resource(const resource_desc&, const subresource_data*, resource_usage, resource*, void**) override { return false; }
    void destroy_resource(resource) override {}
    resource_desc get_resource_desc(resource) const override { return {}; }
    bool create_resource_view(resource, resource_usage, const resource_view_desc&, resource_view*) override { return false; }
    void destroy_resource_view(resource_view) override {}
    resource get_resource_from_view(resource_view) const override { return {0}; }
    resource_view_desc get_resource_view_desc(resource_view) const override { return {}; }
    bool map_buffer_region(resource, uint64_t, uint64_t, map_access, void**) override { return false; }
    void unmap_buffer_region(resource) override {}
    bool map_texture_region(resource, uint32_t, const subresource_box*, map_access, subresource_data*) override { return false; }
    void unmap_texture_region(resource, uint32_t) override {}
    void update_buffer_region(const void*, resource, uint64_t, uint64_t) override {}
    void update_texture_region(const subresource_data&, resource, uint32_t, const subresource_box*) override {}
    bool create_pipeline(pipeline_layout, uint32_t, const pipeline_subobject*, pipeline*) override { return false; }
    void destroy_pipeline(pipeline) override {}
    bool create_pipeline_layout(uint32_t, const pipeline_layout_param*, pipeline_layout*) override { return false; }
    void destroy_pipeline_layout(pipeline_layout) override {}
    bool allocate_descriptor_tables(uint32_t, pipeline_layout, uint32_t, descriptor_table*) override { return false; }
    void free_descriptor_tables(uint32_t, const descriptor_table*) override {}
    void get_descriptor_heap_offset(descriptor_table, uint32_t, uint32_t, descriptor_heap* heap, uint32_t* offset) const override { if (heap) *heap = {0}; if (offset) *offset = 0; }
    void copy_descriptor_tables(uint32_t, const descriptor_table_copy*) override {}
    void update_descriptor_tables(uint32_t, const descriptor_table_update*) override {}
    bool create_query_heap(query_type, uint32_t, query_heap*) override { return false; }
    void destroy_query_heap(query_heap) override {}
    bool get_query_heap_results(query_heap, query_type, uint32_t, uint32_t, void*, uint32_t) override { return false; }
    void set_resource_name(resource, const char*) override {}
    void set_resource_view_name(resource_view, const char*) override {}
    bool create_fence(uint64_t, fence_flags, fence*, void**) override { return false; }
    void destroy_fence(fence) override {}
    uint64_t get_completed_fence_value(fence) const override { return 0; }
    bool wait(fence, uint64_t, uint64_t) override { return false; }
    bool signal(fence, uint64_t) override { return false; }
    bool get_property(device_properties p, void* data) const override {
        if (p != device_properties::adapter_luid) return false;
        *static_cast<LUID*>(data) = luid;
        return true;
    }
    uint64_t get_resource_view_gpu_address(resource_view) const override { return 0; }
    void get_acceleration_structure_size(acceleration_structure_type, acceleration_structure_build_flags, uint32_t, const acceleration_structure_build_input*, uint64_t*, uint64_t*, uint64_t*) const override {}
    bool get_pipeline_shader_group_handles(pipeline, uint32_t, uint32_t, void*) override { return false; }
};

Camera some_camera() {
    Camera c{};
    c.valid = 1;
    for (int i = 0; i < 4; ++i) c.view_to_clip[i * 5] = c.clip_to_view[i * 5] = c.clip_to_prev_clip[i * 5] = 1;
    c.right[0] = c.up[1] = c.fwd[2] = 1;
    c.near_plane = 0.1f; c.fov = 1.5f; c.aspect = 1;
    return c;
}

struct Game11 {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> chain;
    FakeDevice reshade;
    HWND window = nullptr;
    explicit Game11(UINT size) {
        EXPECT(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "a Direct3D 11 device");
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        device.As(&dxgi);
        dxgi->GetAdapter(&adapter);
        adapter->GetParent(IID_PPV_ARGS(&factory));
        DXGI_ADAPTER_DESC ad{};
        adapter->GetDesc(&ad);
        reshade.native = device.Get();
        reshade.luid = ad.AdapterLuid;
        window = CreateWindowExW(0, L"STATIC", L"FrameWarp test", WS_POPUP, 0, 0, int(size), int(size), nullptr, nullptr, nullptr, nullptr);
        DXGI_SWAP_CHAIN_DESC1 sc{};
        sc.Width = sc.Height = size; sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sc.SampleDesc.Count = 1;
        sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT; sc.BufferCount = 2; sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        EXPECT(SUCCEEDED(factory->CreateSwapChainForHwnd(device.Get(), window, &sc, nullptr, nullptr, &chain)), "a swap chain");
    }
    ~Game11() { chain.Reset(); DestroyWindow(window); }
    ComPtr<ID3D11Texture2D> back() { ComPtr<ID3D11Texture2D> b; chain->GetBuffer(0, IID_PPV_ARGS(&b)); return b; }
};

const SlotMeta* published(const Producer& p, std::uint64_t frame) {
    for (const auto& m : const_cast<Producer&>(p).shared()->slots) if (m.frame_id == frame && m.state == kReady) return &m;
    return nullptr;
}
bool frame11(Producer& p, Game11& g, std::uint64_t id) {
    p.on_constants(id, some_camera());
    const ComPtr<ID3D11Texture2D> back = g.back();
    p.finish_present_d3d11(g.context.Get(), p.begin_present_d3d11(back.Get(), g.context.Get()));
    g.context->Flush();
    return published(p, id) != nullptr;
}

// The presenter keeps an opened texture by its slot, kind and generation until the session changes: the same three must never name another.
void test_device_again() {
    Producer p;
    std::uint64_t session = 0;
    std::uint32_t last[kSlots]{};
    std::uint64_t id = 0;
    for (int round = 0; round < 3; ++round) {
        Game11 g(64u << round);
        EXPECT(p.attach_d3d11(&g.reshade), "attached (round %d): %s", round, p.shared()->hooks.message);
        const bool same_session = session == p.shared()->session;
        session = p.shared()->session;
        for (int i = 0; i < kSlots; ++i) {
            ++id;
            EXPECT(frame11(p, g, id), "round %d: frame %d published", round, i);
            const SlotMeta* m = published(p, id);
            if (!m) continue;
            const int slot = int(m - p.shared()->slots);
            const std::uint32_t gen = m->tex[kBackbuffer].generation;
            if (i == 0 || gen != last[slot]) EXPECT(!same_session || gen > last[slot], "round %d slot %d: a new texture under an old name (generation %u, before %u)", round, slot, gen, last[slot]);
            last[slot] = gen;
        }
        // (everything made on the game's device is let go of with it: a copy kept would be handed to the next device's context)
        for (int i = 0; i < 3; ++i) {
            const ComPtr<ID3D11Texture2D> back = g.back();
            p.on_hud_probe_d3d11(back.Get(), g.context.Get(), 7, true);
            p.on_hud_before_d3d11(back.Get(), 0, g.context.Get());
            p.on_hud_before_d3d11(back.Get(), 2, g.context.Get());
            EXPECT(frame11(p, g, ++id), "round %d: a frame with its HUD", round);
        }
        p.detach_d3d11();
        g.chain.Reset();
        g.context->ClearState();
        g.context->Flush();
        g.context.Reset();
        Sleep(50);
        g.device->AddRef();
        const ULONG left = g.device->Release();
        EXPECT(left == 1, "round %d: %lu references to the game's old device kept", round, left - 1);
    }
}

// A copy before the HUD, then a present with no frame (a menu, a loading screen): the back buffer must be let go of, or the game's own
// ResizeBuffers fails.
void test_resize_in_menu() {
    Producer p;
    Game11 g(64);
    EXPECT(p.attach_d3d11(&g.reshade), "attached");
    auto resizes = [&](const char* what, UINT size) {
        g.context->ClearState();
        g.context->Flush();
        const HRESULT hr = g.chain->ResizeBuffers(0, size, size, DXGI_FORMAT_UNKNOWN, 0);
        EXPECT(SUCCEEDED(hr), "%s: the game can resize (0x%08lX)", what, static_cast<unsigned long>(hr));
    };
    resizes("nothing taken", 80);
    EXPECT(frame11(p, g, 1), "a frame");
    resizes("after a frame", 96);
    for (const bool learned : {false, true}) {
        {
            const ComPtr<ID3D11Texture2D> back = g.back();
            if (learned) p.on_hud_probe_d3d11(back.Get(), g.context.Get(), 7, false);
            else p.on_hud_before_d3d11(back.Get(), 5, g.context.Get());
            EXPECT(p.begin_present_d3d11(back.Get(), g.context.Get()) == 0, "no frame to present");
        }
        resizes(learned ? "a learned point's copy, no frame" : "a copy before the HUD, no frame", learned ? 128 : 112);
    }
}

struct List12 {
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    explicit List12(ID3D12Device* d) {
        d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    }
    void submit(ID3D12CommandQueue* q) { list->Close(); ID3D12CommandList* l[] = {list.Get()}; q->ExecuteCommandLists(1, l); }
};
ComPtr<ID3D12Resource> texture12(ID3D12Device* d, UINT size, DXGI_FORMAT format) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = desc.Height = size; desc.DepthOrArraySize = desc.MipLevels = 1; desc.Format = format; desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> r;
    d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&r));
    return r;
}

// A game records frame 2 while frame 1 is not presented yet, and tags its motion at two sizes: the first copy's texture is replaced, but
// frame 2's list still writes it, and frame 1's fence says nothing about that list.
void test_recorded_ahead() {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    EXPECT(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "a Direct3D 12 device");
    const D3D12_COMMAND_QUEUE_DESC qd{};
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    UINT64 value = 0;
    auto wait = [&] { queue->Signal(fence.Get(), ++value); fence->SetEventOnCompletion(value, nullptr); };
    Producer p;
    EXPECT(p.attach(device.Get()), "attached");
    const auto back = texture12(device.Get(), 64, DXGI_FORMAT_R8G8B8A8_UNORM);
    const auto small_mv = texture12(device.Get(), 32, DXGI_FORMAT_R16G16_FLOAT), big_mv = texture12(device.Get(), 64, DXGI_FORMAT_R16G16_FLOAT);
    std::vector<std::unique_ptr<List12>> lists;
    auto list = [&] { lists.push_back(std::make_unique<List12>(device.Get())); return lists.back().get(); };
    auto tag = [&](std::uint64_t id, ID3D12Resource* mv, List12* l) { p.on_tag(id, kMotion, mv, D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, 0, 0, l->list.Get()); };

    List12* one = list();
    p.on_constants(1, some_camera());
    tag(1, small_mv.Get(), one);
    p.on_present_marker(1);
    const auto token = p.begin_present(back.Get(), one->list.Get());
    List12* two = list();
    p.on_constants(2, some_camera());
    tag(2, small_mv.Get(), two);
    int slot = -1;
    std::uint32_t gen = 0;
    for (int i = 0; i < kSlots; ++i) if (p.shared()->slots[i].frame_id == 2) { slot = i; gen = p.shared()->slots[i].tex[kMotion].generation; }
    EXPECT(slot >= 0 && gen, "frame 2 has a slot");
    tag(2, big_mv.Get(), two);
    auto alive = [&] {  // (its name lives as long as the producer keeps it)
        HANDLE h = nullptr;
        const bool ok = SUCCEEDED(device->OpenSharedHandleByName(object_name(GetCurrentProcessId(), p.shared()->session, L"tex", slot, kMotion, gen).c_str(), GENERIC_ALL, &h));
        if (h) CloseHandle(h);
        return ok;
    };
    one->submit(queue.Get());
    p.finish_present(queue.Get(), token);
    wait();
    tag(2, big_mv.Get(), two);  // (the producer looks for textures done with)
    EXPECT(alive(), "the replaced texture is kept while frame 2's list, not handed over yet, writes it");
    p.on_present_marker(2);
    auto next = p.begin_present(back.Get(), two->list.Get());
    two->submit(queue.Get());
    p.finish_present(queue.Get(), next);
    wait();
    for (std::uint64_t id = 3; id < 6; ++id) {
        List12* l = list();
        p.on_constants(id, some_camera());
        tag(id, big_mv.Get(), l);
        p.on_present_marker(id);
        next = p.begin_present(back.Get(), l->list.Get());
        l->submit(queue.Get());
        p.finish_present(queue.Get(), next);
        wait();
    }
    EXPECT(!alive(), "and let go of soon after");
    EXPECT(device->GetDeviceRemovedReason() == S_OK, "the device lives");
}

// The game makes its Direct3D 12 device anew (here on another GPU and back: one GPU has one device a process): a new session, and
// everything of the producer's own - its passes, their heaps, the copies taken - made again on the new one, the old let go of.
void test_device_again12() {
    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    Producer p;
    std::uint64_t id = 0, session = 0;
    ComPtr<ID3D12Device> old;
    for (int round = 0; round < 3; ++round) {
        ComPtr<IDXGIAdapter1> warp;
        if (round == 1) factory->EnumWarpAdapter(IID_PPV_ARGS(&warp));
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Fence> fence;
        EXPECT(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "round %d: a Direct3D 12 device", round);
        if (!device) return;
        const D3D12_COMMAND_QUEUE_DESC qd{};
        device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        EXPECT(p.attach(device.Get()), "round %d: attached", round);
        EXPECT(p.shared()->session != session, "round %d: a new session", round);
        session = p.shared()->session;
        if (old) {
            old->AddRef();
            const ULONG left = old->Release();
            EXPECT(left == 1, "round %d: %lu references to the game's old device kept", round, left - 1);
        }
        {
            const auto back = texture12(device.Get(), 64, DXGI_FORMAT_R8G8B8A8_UNORM), layer = texture12(device.Get(), 64, DXGI_FORMAT_B8G8R8A8_UNORM);
            const auto mv = texture12(device.Get(), 64, DXGI_FORMAT_R16G16_FLOAT);
            const auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET;
            enum { kLayer, kInverted, kNone, kLearned, kCopy, kSteps };  // (the HUD-less copy last: it is handed over at the next present too, unless a layer comes)
            for (int step = 0; step < 2 * kSteps; ++step) {
                const int what = step % kSteps;
                List12 l(device.Get());
                p.on_constants(++id, some_camera());
                p.on_tag(id, kDepth, mv.Get(), rt, 0, 0, 0, 0, l.list.Get());
                p.on_motion_written_d3d12(mv.Get(), rt, l.list.Get(), 9);
                p.want_motion_d3d12(kMotion, 9, 32, 32, 0, 2);
                if (what == kLayer || what == kInverted) p.on_ui_layer(layer.Get(), rt, l.list.Get(), what == kInverted);
                if (what == kCopy) p.on_hudless_copy(back.Get(), rt, l.list.Get());
                if (what == kNone) p.on_hud_none();
                if (what == kLearned) p.on_hud_probe(back.Get(), rt, l.list.Get(), 7, false, true);
                p.on_present_marker(id);
                const auto token = p.begin_present(back.Get(), l.list.Get(), rt);
                l.submit(queue.Get());
                p.finish_present(queue.Get(), token);
                queue->Signal(fence.Get(), id);
                fence->SetEventOnCompletion(id, nullptr);
                const SlotMeta* m = published(p, id);
                EXPECT(m, "round %d step %d: published", round, step);
                if (!m) continue;
                EXPECT(m->tex[kBackbuffer].valid && m->tex[kDepth].valid && m->tex[kMotion].valid && m->tex[kMotion].width == 32, "round %d step %d: picture, depth and motion", round, step);
                EXPECT(m->tex[kUi].valid == (what != kCopy) && m->tex[kHudless].valid == (what == kCopy) && m->tex[kHudProbe].valid == (what == kLearned),
                       "round %d step %d: its HUD (layer %u, HUD-less %u, compared %u)", round, step, m->tex[kUi].valid, m->tex[kHudless].valid, m->tex[kHudProbe].valid);
                EXPECT(m->hud_learned == (what == kLearned ? 1u : what == kNone ? 2u : 0u), "round %d step %d: learned %u", round, step, m->hud_learned);
                EXPECT(device->GetDeviceRemovedReason() == S_OK, "round %d step %d: the device lives", round, step);
            }
        }
        old = device;
    }
}
}  // namespace

int main() {
    test_device_again();
    test_resize_in_menu();
    test_recorded_ahead();
    test_device_again12();
    if (!failures) std::printf("producer_device_tests: all passed\n");
    return failures ? 1 : 0;
}
