#include "addon/diagnostics/constants_probe.hpp"
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <cstdio>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace fw::constants_probe {
namespace {
using Microsoft::WRL::ComPtr;
constexpr std::uint32_t kMagic = 0x31504346;  // "FCP1"
constexpr UINT kMostBytes = 65536;

struct Copy { UINT slot, first, count, bytes; ComPtr<ID3D11Buffer> data; };
struct Record {
    std::uint32_t frame, order, vertices, pixel_shader, width, height, targets;
    float near_depth, far_depth;
    std::uint64_t vertex_shader;
    std::vector<Copy> copies;
};
std::mutex g_mutex;
std::vector<Record> g_records;
std::vector<std::pair<std::uint32_t, Camera>> g_cameras;
std::map<std::tuple<bool, bool, std::uint64_t>, int> g_kinds;
std::uint32_t g_frame = 0, g_order = 0;
int g_in_frame = 0;

void clear() { g_records.clear(); g_cameras.clear(); g_kinds.clear(); g_frame = g_order = 0; g_in_frame = 0; }

template <class T> void put(std::vector<std::uint8_t>& out, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}
bool write(ID3D11DeviceContext* ctx, const std::wstring& folder, std::string& said) {
    std::vector<std::uint8_t> out;
    put(out, kMagic);
    put(out, std::uint32_t(g_cameras.size()));
    for (const auto& [frame, c] : g_cameras) { put(out, frame); put(out, c); }
    put(out, std::uint32_t(g_records.size()));
    for (const Record& r : g_records) {
        for (const std::uint32_t v : {r.frame, r.order, r.vertices, r.pixel_shader, r.width, r.height, r.targets}) put(out, v);
        put(out, r.near_depth); put(out, r.far_depth); put(out, r.vertex_shader);
        put(out, std::uint32_t(r.copies.size()));
        for (const Copy& c : r.copies) {
            D3D11_MAPPED_SUBRESOURCE m{};
            const bool ok = SUCCEEDED(ctx->Map(c.data.Get(), 0, D3D11_MAP_READ, 0, &m));
            for (const std::uint32_t v : {c.slot, c.first, c.count, ok ? c.bytes : 0u}) put(out, v);
            if (!ok) continue;
            const auto* p = static_cast<const std::uint8_t*>(m.pData);
            out.insert(out.end(), p, p + c.bytes);
            ctx->Unmap(c.data.Get(), 0);
        }
    }
    CreateDirectoryW(folder.c_str(), nullptr);
    std::wstring path;
    int n = 1;
    for (; n < 1000; ++n) {
        path = folder + L"\\constants_" + std::to_wstring(n) + L".bin";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    FILE* f = nullptr;
    if (n < 1000) _wfopen_s(&f, path.c_str(), L"wb");
    const bool ok = f && fwrite(out.data(), 1, out.size(), f) == out.size();
    if (f) fclose(f);
    said = std::string("FrameWarp: constants probe ") + (ok ? "written" : "NOT written") + ": constants_" + std::to_string(n) + ".bin (" +
           std::to_string(g_records.size()) + " draws, " + std::to_string(g_cameras.size()) + " cameras)";
    return ok;
}
}  // namespace

void press() {
    std::lock_guard lock(g_mutex);
    if (g_recording.load(std::memory_order_relaxed)) return;
    clear();
    g_camera.store(nullptr, std::memory_order_relaxed);
    g_recording.store(true, std::memory_order_release);
}

void draw(std::uint64_t context, std::uint32_t vertices) {
    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(context);
    if (!ctx || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    std::lock_guard lock(g_mutex);
    if (!g_recording.load(std::memory_order_relaxed)) return;
    const std::uint32_t order = g_order++;
    if (g_in_frame >= kMostDraws) return;
    UINT n = 1;
    D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&n, vp);
    if (!n || vp[0].MaxDepth <= 0) return;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ctx->VSGetShader(&vs, nullptr, nullptr);
    ctx->PSGetShader(&ps, nullptr, nullptr);
    if (!vs) return;
    const bool first_person = vp[0].MaxDepth < 0.5f;
    const std::uint64_t shader = reinterpret_cast<std::uint64_t>(vs.Get());
    if (g_kinds[{first_person, ps != nullptr, shader}]++ >= kEach) return;
    // (room kept for the hands, whichever comes first)
    if (!first_person && g_in_frame >= kMostDraws / 2) return;
    ComPtr<ID3D11RenderTargetView> rtv[8];
    ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(8, rtv[0].GetAddressOf(), &dsv);
    if (!dsv) return;
    Record r{g_frame, order, vertices, ps ? 1u : 0u, UINT(vp[0].Width), UINT(vp[0].Height), 0, vp[0].MinDepth, vp[0].MaxDepth, shader, {}};
    for (const auto& t : rtv) r.targets += t ? 1 : 0;
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);
    ComPtr<ID3D11DeviceContext1> ctx1;
    ctx->QueryInterface(IID_PPV_ARGS(&ctx1));
    constexpr UINT kSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    ID3D11Buffer* bound[kSlots]{};
    UINT first[kSlots]{}, count[kSlots]{};
    if (ctx1) ctx1->VSGetConstantBuffers1(0, kSlots, bound, first, count);
    else ctx->VSGetConstantBuffers(0, kSlots, bound);
    for (UINT i = 0; i < kSlots; ++i) {
        if (!bound[i]) continue;
        D3D11_BUFFER_DESC d{};
        bound[i]->GetDesc(&d);
        if (d.ByteWidth <= kMostBytes) {
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.StructureByteStride = 0;
            Copy c{i, first[i], count[i], d.ByteWidth, nullptr};
            if (SUCCEEDED(device->CreateBuffer(&d, nullptr, &c.data))) {
                ctx->CopyResource(c.data.Get(), bound[i]);
                r.copies.push_back(std::move(c));
            }
        }
        bound[i]->Release();
    }
    g_records.push_back(std::move(r));
    ++g_in_frame;
}

bool on_present(std::uint64_t context, const std::wstring& folder, std::string& said) {
    if (!g_recording.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mutex);
    if (const Camera* c = g_camera.exchange(nullptr, std::memory_order_acquire)) g_cameras.push_back({g_frame, *c});
    g_kinds.clear();
    g_order = 0;
    g_in_frame = 0;
    if (++g_frame < kFrames) return false;
    g_recording.store(false, std::memory_order_relaxed);
    write(reinterpret_cast<ID3D11DeviceContext*>(context), folder, said);
    clear();
    return true;
}
}  // namespace fw::constants_probe
