#include "presenter/renderer.hpp"
#include "shared/camera_motion.hpp"
#include "presenter/shaders.hpp"
#include "presenter/output_effects.hpp"
#include "presenter/pose.hpp"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <d3dcompiler.h>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace fw {
std::atomic<std::int64_t> g_present_entered{0};  // (see renderer.hpp)
namespace {
// HUD learning: a point changing this share of the screen or more is no HUD (a stopgap: EDF6's HUD 9-17%, its menus 86%).
constexpr double kHudRepeatShareCpu = 0.85;  // (the HUD detection's frame guard - the shaders' kHudRepeatShare, see hud_update)

constexpr std::uint32_t kNoMotion = 0xFFFFu;  // (motion_channels_: no motion this frame)
// Descriptor layout in the shader-visible heap.
constexpr UINT kSrcSrv = 0;         // + slot * kTexCount + kind: shared textures
constexpr UINT kPrivMax = 80;      // private textures at most
constexpr UINT kPrivUav = 64;       // + private id (kSlots x kTexCount shared textures before it)
constexpr UINT kPrivSrv = kPrivUav + kPrivMax;  // + private id
// Compute pass tables (6 SRVs t0-t5, 2 UAVs u0-u1 each).
constexpr UINT kXSrvCount = 6;
constexpr UINT kX = kPrivSrv + kPrivMax;  // first table
constexpr UINT kXAnalyzeSrv = kX + 0, kXAnalyzeUav = kX + 6, kXReduceUav = kX + 8;
constexpr UINT kXKindUav = kX + 10, kXHudAfterSrv = kX + 12;
constexpr UINT kXRetCellsSrv = kX + 18, kXRetCellsUav = kX + 24, kXRetConnectUav = kX + 28, kXRetArgsUav = kX + 30;
constexpr UINT kXHudSrv = kX + 32, kXHudUav = kX + 38, kXMaskSrv = kX + 40, kXMaskUav = kX + 46, kXSampleSrv = kX + 48, kXSampleUav = kX + 54;
constexpr UINT kXTintSrv = kX + 56, kXTintUav = kX + 62, kXSceneSrv = kX + 64, kXSceneUav = kX + 70;
constexpr UINT kXHudlessSrv = kX + 72, kXHudlessUav = kX + 78;
constexpr UINT kXAttSrv = kX + 80, kXAttUav = kX + 86, kXWorldUav = kX + 88;
constexpr UINT kXRetEnclSrv = kXWorldUav + 2, kXRetEnclUav = kXRetEnclSrv + 6;
// Own motion estimation: one table of 6 SRVs + 2 UAVs per pass and direction (see estimate_motion).
constexpr UINT kXFlow = kXRetEnclUav + 2;
enum FlowTable : UINT { kFlowLuma, kFlowFeat, kFlowSearch, kFlowMedianAB, kFlowMedianBA, kFlowLkAB, kFlowLkBA, kFlowMotion, kFlowFillAB, kFlowFillBA, kFlowTables };
constexpr UINT kHudTileHalf = 81920;  // (the sparse HUD detection's tile marks, bytes a half - see cs_hud_count)
constexpr UINT kWSrvCount = 6, kWTableSize = kWSrvCount + 2;
// Combined HUD detection: the learned score kept alongside (cs_hud: u0 the score, u1 the counts) and its tiles (6 + 2).
constexpr UINT kXLearnedUav = kXFlow + kFlowTables * 8, kXTilesSrv = kXLearnedUav + 2, kXTilesUav = kXTilesSrv + 6;
// HUD learning (score_hud_probe): the probe into tiles, the sums cleared, the score (6 + 2 each).
constexpr UINT kXProbeTilesSrv = kXTilesUav + 2, kXProbeTilesUav = kXProbeTilesSrv + 6, kXProbeScoreSrv = kXProbeTilesUav + 2,
               kXProbeScoreUav = kXProbeScoreSrv + 6;
// The HUD layer's coverage where it can not be checked (cs_layer_check on the layer alone, see build_no_warp_mask; 6 + 2).
constexpr UINT kXCoverSrv = kXProbeScoreUav + 2, kXCoverUav = kXCoverSrv + 6;
// Sequence recording (record_frame): a table per slot in flight (6 + 2 each).
constexpr UINT kXRec = kXCoverUav + 2;
// The HUD layer from the HUD-less picture (cs_hudless_count, _ui, _keep at ingestion; 6 + 2 each).
constexpr UINT kXHudUiSrv = kXRec + Renderer::kRecSlots * 8, kXHudUiUav = kXHudUiSrv + 6, kXHudKeepSrv = kXHudUiUav + 2, kXHudKeepUav = kXHudKeepSrv + 6;
// The scenery under a colour HUD layer (cs_layer_unblend; 6 + 2).
constexpr UINT kXUnblendSrv = kXHudKeepUav + 2, kXUnblendUav = kXUnblendSrv + 6;
// The scenery's motion from the camera found (cs_camera_fill; 6 + 2).
constexpr UINT kXCamFillSrv = kXUnblendUav + 2, kXCamFillUav = kXCamFillSrv + 6;
// The camera check (cs_hud_apply: 6 + 2; cs_hud_gate: its args at u0, 2).
constexpr UINT kXHudApplySrv = kXCamFillUav + 2, kXHudApplyUav = kXHudApplySrv + 6, kXHudGateUav = kXHudApplyUav + 2;
// The viewmodel mask as the character source (cs_vm_character; 6 + 2).
constexpr UINT kXVmCharSrv = kXHudGateUav + 2, kXVmCharUav = kXVmCharSrv + 6;
constexpr UINT kW = kXVmCharUav + 2;
enum WTable : UINT {
                     kWStill, kWHoldInit, kWHoldAB, kWHoldBA, kWHoldFinal, kWHoldFill, kWHoldFillFinal, kWGrowInit, kWGrowAB, kWGrowBA,
                     kWGrowFinal, kWShareMeasure, kWShareH, kWShareV, kWShareBins, kWShareUp, kWAttHist,
                     kWTables };
constexpr UINT kWSrv(UINT table) { return kW + table * kWTableSize; }
constexpr UINT kWUav(UINT table) { return kW + table * kWTableSize + kWSrvCount; }
constexpr UINT kHeapSize = kW + kWTables * kWTableSize;
// (every descriptor is written into a heap the shaders do not see, and each dispatch binds its own copy of its table, made as it
// is recorded, in the bank of its command allocator: a warp still running on the GPU kept reading the table the next one rewrote,
// and swap_shown rewrote the per-texture ones - D3D12 wants a bound descriptor unchanged until the GPU is past it. A bank is used
// again once its allocator's frame is complete - see begin)
constexpr UINT kBanks = 3, kBankSize = 16384;
// Scene HUD fit buffer (see cs_scene_*): curve accumulators and curves, wash-out accumulators and
// values, 2 tile sets, HUD pixel count (same layout as the shader's constants).
constexpr UINT kSceneBins = 64, kSceneTile = 128, kSceneMaxTiles = 4096;
constexpr UINT kSceneHudCount = 3 * kSceneBins * 3 * 2 * 4 + 3 * kSceneBins * 3 * 4 + 2 * kSceneBins * 4 * 4 + 2 * kSceneBins * 2 * 4 +
                                2 * kSceneMaxTiles * 3 * 2 * 4;
constexpr UINT kSceneFitBytes = kSceneHudCount + 16;
constexpr UINT kSceneStamps = 19;  // before the first pass and after each of the 18

DXGI_FORMAT srv_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
        default: return f;
    }
}

DXGI_FORMAT swapchain_format(DXGI_FORMAT game) {
    switch (srv_format(game)) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
        default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

// Shader compilation at startup. Every shader of the presenter is compiled before the pipelines are made (precompile): in
// parallel, on half the CPU's threads at a low priority (the game keeps the rest), and kept on disk - one file per shader,
// <entry>.<target>.fwsc, holding a key and the compiled code. The key: the shader source, the entry point, the target and
// the compile flags - not the compiler or the build: the compiled code (DXBC) is the same on every machine, so the presenter
// carries its shaders built in (the FW_SHADERS resource, made by shader_bake when the presenter is built - see
// Renderer::bake_shaders) and a game's first start compiles nothing. A changed shader - a development build without the
// pack - is compiled again and its file rewritten. One after another, with no files, this took ~21 s at every start
// (90 shaders, each parsing the whole source); minutes with the CPU busy.
constexpr UINT kCompileFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
std::wstring g_shader_cache_dir;
bool g_no_pack = false;  // (bake_shaders: everything compiled, nothing taken from the pack)
std::mutex g_compiled_mutex;
std::map<std::pair<const char*, std::string>, ComPtr<ID3DBlob>> g_compiled;  // (source, entry: its target is the entry's own)

std::uint64_t fnv64(const void* data, std::size_t n, std::uint64_t h = 1469598103934665603ull) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
std::uint64_t compiler_identity() {
    return fnv64(&kCompileFlags, sizeof(kCompileFlags), fnv64("fwsc 2", 6));
}
// The shaders built into the presenter (FW_SHADERS, RCDATA): one after another, each a key (8 bytes), its size (4) and its
// code. Missing - the replay tools, the tests - nothing built in.
ComPtr<ID3DBlob> load_packed(std::uint64_t key) {
    static const auto pack = [] {
        std::pair<const unsigned char*, std::size_t> p{nullptr, 0};
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&compiler_identity), &self)) return p;
        if (HRSRC r = FindResourceW(self, L"FW_SHADERS", MAKEINTRESOURCEW(10)))  // (RT_RCDATA)
            if (HGLOBAL g = LoadResource(self, r)) p = {static_cast<const unsigned char*>(LockResource(g)), SizeofResource(self, r)};
        return p;
    }();
    for (std::size_t at = 0; pack.first && at + 12 <= pack.second;) {
        std::uint64_t k; std::uint32_t n;
        std::memcpy(&k, pack.first + at, 8); std::memcpy(&n, pack.first + at + 8, 4);
        if (at + 12 + n > pack.second) break;
        if (k == key) {
            ComPtr<ID3DBlob> code;
            if (SUCCEEDED(D3DCreateBlob(n, &code))) std::memcpy(code->GetBufferPointer(), pack.first + at + 12, n);
            return code;
        }
        at += 12 + n;
    }
    return nullptr;
}
std::wstring cache_file(const std::string& entry, const char* target) {
    return g_shader_cache_dir + L"\\" + std::wstring(entry.begin(), entry.end()) + L"." +
           std::wstring(target, target + std::strlen(target)) + L".fwsc";
}
constexpr std::uint32_t kCacheMagic = 0x43535746;  // 'FWSC'
ComPtr<ID3DBlob> load_cached(const std::string& entry, const char* target, std::uint64_t key) {
    if (g_shader_cache_dir.empty()) return nullptr;
    FILE* f = nullptr;
    if (_wfopen_s(&f, cache_file(entry, target).c_str(), L"rb") || !f) return nullptr;
    std::uint32_t magic = 0, size = 0;
    std::uint64_t stored = 0;
    ComPtr<ID3DBlob> code;
    if (std::fread(&magic, 4, 1, f) == 1 && std::fread(&stored, 8, 1, f) == 1 && std::fread(&size, 4, 1, f) == 1 &&
        magic == kCacheMagic && stored == key && size > 0 && size < (64u << 20) && SUCCEEDED(D3DCreateBlob(size, &code)) &&
        std::fread(code->GetBufferPointer(), 1, size, f) != size)
        code.Reset();
    if (magic != kCacheMagic || stored != key) code.Reset();
    std::fclose(f);
    return code;
}
void store_cached(const std::string& entry, const char* target, std::uint64_t key, ID3DBlob* code) {
    if (g_shader_cache_dir.empty() || !code) return;
    // (written beside it, then put in its place: a presenter that stops halfway leaves the old file or none, never half of one)
    const std::wstring file = cache_file(entry, target), temp = file + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, temp.c_str(), L"wb") || !f) return;
    const std::uint32_t size = static_cast<std::uint32_t>(code->GetBufferSize());
    const bool ok = std::fwrite(&kCacheMagic, 4, 1, f) == 1 && std::fwrite(&key, 8, 1, f) == 1 && std::fwrite(&size, 4, 1, f) == 1 &&
                    std::fwrite(code->GetBufferPointer(), 1, size, f) == size;
    std::fclose(f);
    if (!ok || !MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp.c_str());
}
// The compute shaders of a source: every [numthreads(...)] entry point in it.
std::vector<std::string> kernels_of(const char* source) {
    std::vector<std::string> out;
    const std::string s(source);
    for (std::size_t at = s.find("[numthreads("); at != std::string::npos; at = s.find("[numthreads(", at + 1)) {
        const std::size_t v = s.find("void ", at);
        if (v == std::string::npos) break;
        std::size_t e = v + 5;
        while (e < s.size() && (std::isalnum(static_cast<unsigned char>(s[e])) || s[e] == '_')) ++e;
        if (e > v + 5) out.push_back(s.substr(v + 5, e - v - 5));
    }
    return out;
}
struct ShaderJob { const char* source; std::string entry; const char* target; ComPtr<ID3DBlob> code; bool cached = false, packed = false; double seconds = 0; std::uint64_t key = 0; };
// Compiles (or loads) every job, in parallel; the results wait in g_compiled for compile(). Returns the log line.
std::string precompile(std::vector<ShaderJob>& jobs) {
    const auto start = std::chrono::steady_clock::now();
    if (!g_shader_cache_dir.empty()) CreateDirectoryW(g_shader_cache_dir.c_str(), nullptr);
    const std::uint64_t base = compiler_identity();
    std::map<const char*, std::uint64_t> source_keys;
    for (const auto& j : jobs)
        if (!source_keys.count(j.source)) source_keys[j.source] = fnv64(j.source, std::strlen(j.source), base);
    std::atomic<std::size_t> next{0};
    auto work = [&](bool helper) {
        if (helper) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        for (std::size_t i; (i = next.fetch_add(1)) < jobs.size();) {
            ShaderJob& j = jobs[i];
            std::uint64_t key = fnv64(j.entry.data(), j.entry.size(), source_keys[j.source]);
            key = fnv64(j.target, std::strlen(j.target), key);
            j.key = key;
            if (!g_no_pack && (j.code = load_packed(key))) { j.cached = j.packed = true; continue; }
            if ((j.code = load_cached(j.entry, j.target, key))) { j.cached = true; continue; }
            ComPtr<ID3DBlob> messages;
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = SUCCEEDED(D3DCompile(j.source, std::strlen(j.source), "framewarp.hlsl", nullptr, nullptr, j.entry.c_str(), j.target,
                                     kCompileFlags, 0, &j.code, &messages));
            j.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (ok)
                store_cached(j.entry, j.target, key, j.code.Get());
            else
                j.code.Reset();  // (compile() compiles it again for the error message)
        }
    };
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency() / 2);
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work, true);
    work(false);
    for (auto& t : pool) t.join();
    std::size_t packed = 0, cached = 0, compiled = 0;
    {
        std::lock_guard lock(g_compiled_mutex);
        for (auto& j : jobs) {
            if (!j.code) continue;
            ++(j.packed ? packed : j.cached ? cached : compiled);
            g_compiled[{j.source, j.entry}] = j.code;
        }
    }
    char text[192];
    std::snprintf(text, sizeof(text), "shaders: %zu built in, %zu from the cache, %zu compiled (%u threads) in %.1f s%s", packed, cached, compiled, threads,
                  std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
                  g_shader_cache_dir.empty() ? " - no cache folder" : "");
    // (the slowest compiles named - a start that waits minutes is one shader grown too big)
    std::vector<const ShaderJob*> slow;
    for (const auto& j : jobs) if (!j.cached && j.seconds > 0) slow.push_back(&j);
    std::sort(slow.begin(), slow.end(), [](const ShaderJob* a, const ShaderJob* b) { return a->seconds > b->seconds; });
    std::string out = text;
    for (std::size_t k = 0; k < std::min<std::size_t>(slow.size(), 4); ++k) {
        char one[96];
        std::snprintf(one, sizeof(one), "%s %s %.1f s", k ? "," : "; slowest:", slow[k]->entry.c_str(), slow[k]->seconds);
        out += one;
    }
    return out;
}

ComPtr<ID3DBlob> compile(const char* entry, const char* target, std::string& error, const char* source = kShaders) {
    {
        std::lock_guard lock(g_compiled_mutex);
        if (const auto it = g_compiled.find({source, entry}); it != g_compiled.end()) return it->second;
    }
    ComPtr<ID3DBlob> code, messages;
    if (FAILED(D3DCompile(source, std::strlen(source), "framewarp.hlsl", nullptr, nullptr, entry, target,
                          kCompileFlags, 0, &code, &messages))) {
        error = std::string("shader ") + entry + ": " + (messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?");
        return nullptr;
    }
    return code;
}

D3D12_RESOURCE_BARRIER transition_barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    return b;
}

// (development, FW_PROFILE: every dispatch's GPU time, by shader - a timestamp after each, the list waited for when it is
// submitted; printed at exit. Changes the timing - each list waits - for finding where the time goes, not for totals)
struct DispatchProfile {
    bool on = std::getenv("FW_PROFILE") != nullptr;
    static constexpr UINT kMax = 4096;
    ID3D12Device* device = nullptr;
    ComPtr<ID3D12QueryHeap> heap;
    ComPtr<ID3D12Resource> readback;
    ComPtr<ID3D12Fence> fence;
    std::uint64_t fence_value = 0;
    HANDLE event = nullptr;
    UINT n = 0;
    ID3D12PipelineState* psos[kMax] = {};
    std::vector<std::pair<ID3D12PipelineState*, std::string>> names;
    struct Acc { double ms = 0; std::uint64_t calls = 0; };
    std::vector<std::pair<std::string, Acc>> acc;
    bool ready(ID3D12Device* d) {
        if (!on || !d) return false;
        if (heap) return true;
        device = d;
        D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kMax + 1, 0};
        D3D12_HEAP_PROPERTIES rb{}; rb.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = (kMax + 1) * 8; bd.Height = 1;
        bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(d->CreateQueryHeap(&q, IID_PPV_ARGS(&heap))) ||
            FAILED(d->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))) ||
            FAILED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) { on = false; return false; }
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return true;
    }
    void name(ID3D12PipelineState* p, const char* entry) {
        if (on) names.emplace_back(p, entry);
        // (development, FW_SKIP="cs_a,cs_b": those shaders' dispatches left out - the picture goes wrong, the time they take
        // is what a bench without them saves)
        static const std::string skip = std::getenv("FW_SKIP") ? "," + std::string(std::getenv("FW_SKIP")) + "," : "";
        if (!skip.empty() && skip.find("," + std::string(entry) + ",") != std::string::npos) skipped.push_back(p);
    }
    std::vector<ID3D12PipelineState*> skipped;
    bool skips(ID3D12PipelineState* p) const { return !skipped.empty() && std::find(skipped.begin(), skipped.end(), p) != skipped.end(); }
    void before(ID3D12Device* d, ID3D12GraphicsCommandList* list) {
        if (!ready(d) || n) return;
        list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
    }
    void after(ID3D12GraphicsCommandList* list, ID3D12PipelineState* p) {
        if (!on || !heap || n >= kMax) return;
        psos[n++] = p;
        list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, n);
    }
    void resolve(ID3D12GraphicsCommandList* list) {
        if (on && heap && n) list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, n + 1, readback.Get(), 0);
    }
    void collect(ID3D12CommandQueue* q) {
        if (!on || !heap || !n) return;
        q->Signal(fence.Get(), ++fence_value);
        if (fence->GetCompletedValue() < fence_value) { fence->SetEventOnCompletion(fence_value, event); WaitForSingleObject(event, INFINITE); }
        UINT64 freq = 1;
        q->GetTimestampFrequency(&freq);
        std::uint64_t* t = nullptr;
        D3D12_RANGE r{0, SIZE_T(n + 1) * 8};
        if (SUCCEEDED(readback->Map(0, &r, reinterpret_cast<void**>(&t)))) {
            for (UINT k = 0; k < n; ++k) {
                if (t[k + 1] < t[k]) continue;
                std::string nm = "?";
                for (const auto& e : names) if (e.first == psos[k]) { nm = e.second; break; }
                auto it = std::find_if(acc.begin(), acc.end(), [&](const auto& a) { return a.first == nm; });
                if (it == acc.end()) { acc.emplace_back(nm, Acc{}); it = acc.end() - 1; }
                it->second.ms += double(t[k + 1] - t[k]) * 1000.0 / double(freq);
                ++it->second.calls;
            }
            D3D12_RANGE none{0, 0};
            readback->Unmap(0, &none);
        }
        n = 0;
    }
    ~DispatchProfile() {
        if (!on || acc.empty()) return;
        auto sorted = acc;
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
        double total = 0;
        for (const auto& a : sorted) total += a.second.ms;
        std::printf("dispatch profile (FW_PROFILE): %.1f ms in all\n", total);
        for (const auto& a : sorted)
            std::printf("  %-24s %9.2f ms %6.1f%% %8llu calls %8.4f ms each\n", a.first.c_str(), a.second.ms, 100.0 * a.second.ms / total,
                        (unsigned long long)a.second.calls, a.second.ms / double(a.second.calls));
        std::fflush(stdout);
    }
};
DispatchProfile g_profile;

}  // namespace

Renderer::~Renderer() {
    if (queue_ && fence_) wait_idle();
    if (fx_) fx_->detach();
    if (fence_event_) CloseHandle(fence_event_);
    if (waitable_) CloseHandle(waitable_);
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::cpu(UINT index) const {
    // (the staging heap - see table)
    auto h = staging_->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(index) * descriptor_size_; return h;
}
D3D12_GPU_DESCRIPTOR_HANDLE Renderer::table(UINT index, UINT count) {
    const UINT b = frame_index_ % kBanks;
    UINT& used = bank_used_[b];
    if (used + count > kBankSize) { used = 0; ++bank_overflows_; }
    const UINT at = b * kBankSize + used;
    used += count;
    bank_peak_ = std::max(bank_peak_, used);
    auto dst = heap_->GetCPUDescriptorHandleForHeapStart(); dst.ptr += SIZE_T(at) * descriptor_size_;
    device_->CopyDescriptorsSimple(count, dst, cpu(index), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return gpu(at);
}
D3D12_GPU_DESCRIPTOR_HANDLE Renderer::gpu(UINT index) const {
    auto h = heap_->GetGPUDescriptorHandleForHeapStart(); h.ptr += UINT64(index) * descriptor_size_; return h;
}

void Renderer::set_shader_cache(const std::wstring& dir) { g_shader_cache_dir = dir; }

// Every shader the presenter compiles at start.
std::vector<ShaderJob> shader_jobs() {
    std::vector<ShaderJob> jobs = {{kShaders, "cs_color", "cs_5_0"}, {kShaders, "cs_depth", "cs_5_0"}, {kShaders, "vs", "vs_5_0"},
                                   {kShaders, "ps", "ps_5_0"}};
    for (const auto& k : kernels_of(kShadersX)) jobs.push_back({kShadersX, k, "cs_5_0"});
    for (const auto& k : kernels_of(FillBehind::shaders())) jobs.push_back({FillBehind::shaders(), k, "cs_5_1"});
    for (const auto& k : kernels_of(GeneratedPicture::shaders())) jobs.push_back({GeneratedPicture::shaders(), k, "cs_5_1"});
    return jobs;
}
bool Renderer::bake_shaders(const std::wstring& file, std::string& report) {
    g_no_pack = true;
    std::vector<ShaderJob> jobs = shader_jobs();
    report = precompile(jobs);  // (with set_shader_cache: unchanged shaders from there - only the changed ones compiled)
    g_no_pack = false;
    FILE* f = nullptr;
    if (_wfopen_s(&f, file.c_str(), L"wb") || !f) return false;
    bool ok = true;
    for (const auto& j : jobs) {
        if (!j.code) { ok = false; continue; }
        const std::uint32_t n = static_cast<std::uint32_t>(j.code->GetBufferSize());
        ok = ok && std::fwrite(&j.key, 8, 1, f) == 1 && std::fwrite(&n, 4, 1, f) == 1 && std::fwrite(j.code->GetBufferPointer(), 1, n, f) == n;
    }
    std::fclose(f);
    return ok;
}

bool Renderer::init(const LUID& adapter_luid, HWND window, std::uint32_t width, std::uint32_t height, DXGI_FORMAT game_format,
                    std::uint32_t color_space, std::string& error) {
    // Development: FW_D3D_DEBUG=1 enables the D3D12 debug layer (errors printed by print_debug_messages).
    if (std::getenv("FW_D3D_DEBUG")) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    }
    const HRESULT factory_hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_));
    if (FAILED(factory_hr)) { error = "DXGI factory"; return false; }
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory_->EnumAdapterByLuid(adapter_luid, IID_PPV_ARGS(&adapter)))) { error = "game adapter not found"; return false; }
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device_)))) { error = "D3D12 device"; return false; }

    // Highest queue priority we are allowed: realtime needs SeIncreaseBasePriorityPrivilege (admin).
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME; priority_name_ = "realtime";
    if (FAILED(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_)))) {
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH; priority_name_ = "high";
        if (FAILED(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_)))) { error = "command queue"; return false; }
    }
    for (int i = 0; i < kRing; ++i) {
        const auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device_->CreateCommandAllocator(type, IID_PPV_ARGS(&allocators_[i])))) { error = "allocator"; return false; }
    }
    if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0].Get(), nullptr, IID_PPV_ARGS(&list_)))) { error = "command list"; return false; }
    list_->Close();
    if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) { error = "fence"; return false; }
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    static_assert(kSrcSrv + kSlots * kTexCount <= kPrivUav && kPrivUav + kPCount <= kPrivSrv && kPrivSrv + kPCount <= kX,
                  "descriptor ranges overlap");
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kBanks * kBankSize, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) { error = "descriptor heap"; return false; }
    D3D12_DESCRIPTOR_HEAP_DESC staging_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kHeapSize, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device_->CreateDescriptorHeap(&staging_desc, IID_PPV_ARGS(&staging_)))) { error = "descriptor staging heap"; return false; }
    D3D12_DESCRIPTOR_HEAP_DESC rd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device_->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&rtv_heap_)))) { error = "rtv heap"; return false; }
    descriptor_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    rtv_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    swap_format_ = swapchain_format(game_format);
    if (!create_pipelines(error)) return false;

    D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kRing, 0};
    device_->CreateQueryHeap(&qh, IID_PPV_ARGS(&timestamps_));
    D3D12_HEAP_PROPERTIES rb{}; rb.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 2 * kRing * 8; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_));
    queue_->GetTimestampFrequency(&timestamp_frequency_);
    queue_->GetClockCalibration(&calib_gpu_, &calib_cpu_);
    D3D12_QUERY_HEAP_DESC stq{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 3 * kRing, 0};
    device_->CreateQueryHeap(&stq, IID_PPV_ARGS(&stage_stamps_));
    D3D12_QUERY_HEAP_DESC ptq{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kPassStamps * kRing, 0};
    device_->CreateQueryHeap(&ptq, IID_PPV_ARGS(&pass_stamps_));
    {
        D3D12_RESOURCE_DESC pd = bd; pd.Width = kPassStamps * kRing * 8;
        device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &pd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pass_readback_));
    }
    bd.Width = 3 * kRing * 8;
    device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&stage_readback_));
    // GPU time of each scene-HUD pass (one set per frame in flight), for the log.
    D3D12_QUERY_HEAP_DESC sq{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kRing * kSceneStamps, 0};
    device_->CreateQueryHeap(&sq, IID_PPV_ARGS(&scene_stamps_));
    bd.Width = kRing * kSceneStamps * 8;
    device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&scene_stamps_readback_));

    // Composition swapchain: DWM composites it over the game without taking focus or input.
    width_ = width; height_ = height;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width; sd.Height = height; sd.Format = swap_format_; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE; sd.Scaling = DXGI_SCALING_STRETCH;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(factory_->CreateSwapChainForComposition(queue_.Get(), &sd, nullptr, &sc1)) || FAILED(sc1.As(&swapchain_))) {
        error = "composition swapchain"; return false;
    }
    swapchain_->SetMaximumFrameLatency(1);
    waitable_ = swapchain_->GetFrameLatencyWaitableObject();
    apply_color_space(color_space);
    if (FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&dcomp_))) ||
        FAILED(dcomp_->CreateTargetForHwnd(window, TRUE, &target_)) || FAILED(dcomp_->CreateVisual(&visual_)) ||
        FAILED(visual_->SetContent(swapchain_.Get())) || FAILED(target_->SetRoot(visual_.Get())) || FAILED(dcomp_->Commit())) {
        error = "DirectComposition setup"; return false;
    }
    create_swapchain_views();
    return true;
}

// The game's colour space on our swap chain (HDR10 PQ, scRGB, sRGB), if the swap chain takes it - noted for the log
// either way: a refused HDR colour space shows the game's HDR pixels as SDR (grey, washed out).
void Renderer::apply_color_space(std::uint32_t color_space) {
    UINT support = 0;
    const auto cs = static_cast<DXGI_COLOR_SPACE_TYPE>(color_space);
    const bool can = SUCCEEDED(swapchain_->CheckColorSpaceSupport(cs, &support)) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
    const bool set = can && SUCCEEDED(swapchain_->SetColorSpace1(cs));
    color_space_ = color_space;
    char note[200];
    std::snprintf(note, sizeof(note), "output: format %u, colour space %u (%s) - %s", unsigned(swap_format_), unsigned(color_space),
                  color_space == 12 ? "HDR10 PQ" : color_space == 1 ? "scRGB" : color_space == 0 ? "sRGB" : "other",
                  set ? "set on the swap chain" : can ? "SetColorSpace1 FAILED" : "NOT SUPPORTED by the swap chain (shown as sRGB)");
    notes_.push_back(note);
}

// The game changed its picture format or colour space (HDR switched on or off, often after the swap chain was set
// up): the swap chain's buffers, the final pass and the colour space follow.
bool Renderer::set_output(DXGI_FORMAT game_format, std::uint32_t color_space) {
    const DXGI_FORMAT format = swapchain_format(game_format);
    if (format == swap_format_ && color_space == color_space_) return true;
    wait_idle();
    // (ReShade's effect runtime holds the back buffers and knows the colour space: made again after - see set_output_effects)
    const bool fx_attached = fx_ && fx_->attached();
    if (fx_attached) fx_->detach();
    struct Reattach {
        Renderer* r; bool on;
        ~Reattach() { if (on) r->fx_->attach(r->device_.Get(), r->queue_.Get(), r->swapchain_.Get(), r->color_space_); }
    } reattach{this, fx_attached};
    if (format != swap_format_) {
        if (FAILED(swapchain_->ResizeBuffers(3, width_, height_, format, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))) {
            notes_.push_back("output: could not switch the swap chain to format " + std::to_string(unsigned(format)));
            return false;
        }
        swap_format_ = format;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC gd{};
        gd.pRootSignature = root_.Get();
        gd.VS = {blit_vs_->GetBufferPointer(), blit_vs_->GetBufferSize()};
        gd.PS = {blit_ps_->GetBufferPointer(), blit_ps_->GetBufferSize()};
        gd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        gd.SampleMask = UINT_MAX;
        gd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; gd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        gd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        gd.NumRenderTargets = 1; gd.RTVFormats[0] = swap_format_;
        gd.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> blit;
        if (SUCCEEDED(device_->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&blit)))) blit_ = blit;
        create_swapchain_views();
    }
    apply_color_space(color_space);
    return true;
}

void Renderer::create_swapchain_views() {
    for (UINT i = 0; i < 3; ++i) {
        ComPtr<ID3D12Resource> buffer;
        swapchain_->GetBuffer(i, IID_PPV_ARGS(&buffer));
        auto h = rtv_heap_->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(i) * rtv_size_;
        device_->CreateRenderTargetView(buffer.Get(), nullptr, h);
    }
}

bool Renderer::resize(std::uint32_t width, std::uint32_t height) {
    if (width == width_ && height == height_) return true;
    wait_idle();
    const bool fx_attached = fx_ && fx_->attached();
    if (fx_attached) fx_->detach();  // (it holds the back buffers: made again at the new size)
    const bool resized = SUCCEEDED(swapchain_->ResizeBuffers(3, width, height, swap_format_, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT));
    if (resized) { width_ = width; height_ = height; create_swapchain_views(); }
    if (fx_attached) fx_->attach(device_.Get(), queue_.Get(), swapchain_.Get(), color_space_);
    return resized;
}

bool Renderer::set_output_effects(OutputEffects* fx) {
    if (fx_ == fx) return !fx || fx->attached();
    if (fx_) { wait_idle(); fx_->detach(); }
    fx_ = fx;
    return !fx_ || fx_->attach(device_.Get(), queue_.Get(), swapchain_.Get(), color_space_);
}

bool Renderer::create_pipelines(std::string& error) {
    D3D12_DESCRIPTOR_RANGE srv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE uav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 6};  // (the fifth and sixth: the frame counter's - kShaders, extra and extra2)
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &srv};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable = {1, &uav};
    D3D12_ROOT_SIGNATURE_DESC rs{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
        FAILED(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) {
        error = "root signature"; return false;
    }
    {
        // (every shader at once - see precompile; then each pipeline takes its own)
        std::vector<ShaderJob> jobs = shader_jobs();
        shader_report_ = precompile(jobs);
    }
    auto color = compile("cs_color", "cs_5_0", error), depth = compile("cs_depth", "cs_5_0", error);
    auto vs = compile("vs", "vs_5_0", error), ps = compile("ps", "ps_5_0", error);
    if (!color || !depth || !vs || !ps) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = root_.Get();
    cd.CS = {color->GetBufferPointer(), color->GetBufferSize()};
    if (FAILED(device_->CreateComputePipelineState(&cd, IID_PPV_ARGS(&cs_color_)))) { error = "cs_color pso"; return false; }
    cd.CS = {depth->GetBufferPointer(), depth->GetBufferSize()};
    if (FAILED(device_->CreateComputePipelineState(&cd, IID_PPV_ARGS(&cs_depth_)))) { error = "cs_depth pso"; return false; }
    g_profile.name(cs_color_.Get(), "cs_color"); g_profile.name(cs_depth_.Get(), "cs_depth");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gd{};
    gd.pRootSignature = root_.Get();
    gd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    gd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    gd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    gd.SampleMask = UINT_MAX;
    gd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; gd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    gd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    gd.NumRenderTargets = 1; gd.RTVFormats[0] = swap_format_;
    gd.SampleDesc.Count = 1;
    if (FAILED(device_->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&blit_)))) { error = "blit pso"; return false; }
    blit_vs_ = vs; blit_ps_ = ps;

    // Extrapolation passes: 32 constants, 4 SRVs, 2 UAVs.
    D3D12_DESCRIPTOR_RANGE xsrv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kXSrvCount, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE xuav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER xp[3]{};
    xp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; xp[0].Constants = {0, 0, 32};
    xp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; xp[1].DescriptorTable = {1, &xsrv};
    xp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; xp[2].DescriptorTable = {1, &xuav};
    D3D12_STATIC_SAMPLER_DESC linear{};
    linear.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear.MaxLOD = D3D12_FLOAT32_MAX;
    linear.ShaderRegister = 0;
    linear.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC xrs{3, xp, 1, &linear, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    blob.Reset(); err.Reset();
    if (FAILED(D3D12SerializeRootSignature(&xrs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
        FAILED(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_x_)))) {
        error = "extrapolation root signature"; return false;
    }
    struct { const char* entry; ComPtr<ID3D12PipelineState>* pso; } xs[] = {
        {"cs_analyze", &cs_analyze_}, {"cs_reduce", &cs_reduce_},
        {"cs_hud", &cs_hud_}, {"cs_mask", &cs_mask_}, {"cs_clear_score", &cs_clear_score_}, {"cs_hudless_clear", &cs_hudless_clear_}, {"cs_hudless_trust", &cs_hudless_trust_}, {"cs_hudless_count", &cs_hudless_count_},
        {"cs_hudless_score", &cs_hudless_score_}, {"cs_layer_hud", &cs_layer_hud_}, {"cs_layer_check_clear", &cs_layer_check_clear_}, {"cs_layer_check", &cs_layer_check_}, {"cs_layer_keep", &cs_layer_keep_},
        {"cs_hud_count", &cs_hud_count_}, {"cs_clear_counts", &cs_clear_counts_}, {"cs_hud_apply", &cs_hud_apply_}, {"cs_hud_gate", &cs_hud_gate_}, {"cs_sample", &cs_sample_}, {"cs_camera_fill", &cs_camera_fill_}, {"cs_tint", &cs_tint_}, {"cs_rec_down", &cs_rec_down_}, {"cs_hud_tiles", &cs_hud_tiles_}, {"cs_hud_spread", &cs_hud_spread_},
        {"cs_scene_clear", &cs_scene_clear_}, {"cs_scene_accum", &cs_scene_accum_}, {"cs_scene_finish", &cs_scene_finish_},
        {"cs_scene_tiles", &cs_scene_tiles_}, {"cs_scene_hud", &cs_scene_hud_}, {"cs_scene_grey", &cs_scene_grey_},
        {"cs_scene_grey_finish", &cs_scene_grey_finish_}, {"cs_scene_wash", &cs_scene_wash_}, {"cs_scene_wash_finish", &cs_scene_wash_finish_},
        {"cs_attached", &cs_attached_}, {"cs_probe_tiles", &cs_probe_tiles_}, {"cs_probe_clear", &cs_probe_clear_}, {"cs_probe_score", &cs_probe_score_}, {"cs_vm_character", &cs_vm_character_}, {"cs_hudless_ui", &cs_hudless_ui_}, {"cs_hudless_keep", &cs_hudless_keep_}, {"cs_layer_unblend", &cs_layer_unblend_}, {"cs_layer_seam_clear", &cs_layer_seam_clear_},
        {"cs_flow_luma", &cs_flow_luma_}, {"cs_flow_feat", &cs_flow_feat_}, {"cs_flow_search", &cs_flow_search_}, {"cs_flow_search_par", &cs_flow_search_par_},{"cs_flow_lk", &cs_flow_lk_},
        {"cs_flow_median", &cs_flow_median_}, {"cs_flow_motion", &cs_flow_motion_}, {"cs_flow_fill", &cs_flow_fill_},
        {"cs_ret_cells", &cs_ret_cells_}, {"cs_ret_cells_flat", &cs_ret_cells_flat_}, {"cs_ret_enclose", &cs_ret_enclose_},
        {"cs_ret_args", &cs_ret_args_}, {"cs_ret_connect", &cs_ret_connect_}};
    for (auto& x : xs) {
        auto code = compile(x.entry, "cs_5_0", error, kShadersX);
        if (!code) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC xd{};
        xd.pRootSignature = root_x_.Get();
        xd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        if (FAILED(device_->CreateComputePipelineState(&xd, IID_PPV_ARGS(x.pso->ReleaseAndGetAddressOf())))) { error = std::string(x.entry) + " pso"; return false; }
        g_profile.name(x.pso->Get(), x.entry);
    }
    // The XPAR warp and the moving objects: the same 32 constants (b0), 20 more (b1), 14 SRVs, 2 UAVs.
    D3D12_DESCRIPTOR_RANGE wsrv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kWSrvCount, 0, 0, 0};
    D3D12_ROOT_PARAMETER wp[4]{};
    wp[0] = xp[0];
    wp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; wp[1].Constants = {1, 0, kWConstants};
    wp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; wp[2].DescriptorTable = {1, &wsrv};
    wp[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; wp[3].DescriptorTable = {1, &xuav};
    D3D12_ROOT_SIGNATURE_DESC wrs{4, wp, 1, &linear, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    blob.Reset(); err.Reset();
    if (FAILED(D3D12SerializeRootSignature(&wrs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
        FAILED(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_w_)))) {
        error = "warp root signature"; return false;
    }
    struct { const char* entry; ComPtr<ID3D12PipelineState>* pso; } ws[] = {
        {"cs_obj_join_init", &cs_obj_join_init_}, {"cs_obj_join", &cs_obj_join_}, {"cs_obj_join_final", &cs_obj_join_final_}, {"cs_still", &cs_still_}, {"cs_hold_fill", &cs_hold_fill_}, {"cs_grow_init", &cs_grow_init_}, {"cs_grow_clear", &cs_grow_clear_}, {"cs_grow", &cs_grow_}, {"cs_grow_final", &cs_grow_final_}, {"cs_share_measure", &cs_share_measure_}, {"cs_share_blur", &cs_share_blur_}, {"cs_share_bins", &cs_share_bins_}, {"cs_share_final", &cs_share_final_}, {"cs_share_up", &cs_share_up_}, {"cs_att_hist", &cs_att_hist_},
    };
    for (auto& x : ws) {
        auto code = compile(x.entry, "cs_5_0", error, kShadersX);
        if (!code) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC xd{};
        xd.pRootSignature = root_w_.Get();
        xd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        if (FAILED(device_->CreateComputePipelineState(&xd, IID_PPV_ARGS(x.pso->ReleaseAndGetAddressOf())))) { error = std::string(x.entry) + " pso"; return false; }
        g_profile.name(x.pso->Get(), x.entry);
    }
    D3D12_HEAP_PROPERTIES def{}; def.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 2 * 16; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&sums_)))) {
        error = "motion fit buffer"; return false;
    }
    bd.Width = 16 + 3 * kHudTileHalf;  // (the counts, the sparse detection's tile marks and levels - see cs_hud_count)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&hud_counts_)))) {
        error = "HUD counter buffer"; return false;
    }
    bd.Width = 16;  // the held area's size (cs_grow_init)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&grow_counts_)))) {
        error = "held area buffer"; return false;
    }
    bd.Width = 32;  // the blend space's seam sums, the layer's colour against the frame (cs_layer_unblend)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&seam_counts_)))) {
        error = "HUD layer seam buffer"; return false;
    }
    bd.Width = 48;  // the HUD layer from the HUD-less picture: what differs, what the game marks, its proof kept (cs_hudless_trust)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&marking_counts_)))) {
        error = "HUD marking buffer"; return false;
    }
    bd.Width = 16;  // the HUD layer's check (cs_layer_check)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&layer_counts_)))) {
        error = "HUD layer check buffer"; return false;
    }
    bd.Width = 16;  // sight reticles: the window cells counted (cs_ret_enclose)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ret_buf_)))) {
        error = "sight window count buffer"; return false;
    }
    bd.Width = 300 * 4;  // the follow share's depth bands (cs_share_bins), and its diagnostics
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&share_bins_)))) {
        error = "follow share bands buffer"; return false;
    }
    bd.Width = 32;  // the sight windows' count, to be read back (cs_ret_args)
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ret_args_)))) {
        error = "sight window count copy"; return false;
    }
    if (!dispatch_sig_) {
        D3D12_INDIRECT_ARGUMENT_DESC arg{}; arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC sd{}; sd.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS); sd.NumArgumentDescs = 1; sd.pArgumentDescs = &arg;
        if (FAILED(device_->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(&dispatch_sig_)))) { error = "dispatch signature"; return false; }
    }
    bd.Width = kSceneFitBytes;
    if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&scene_fit_)))) {
        error = "scene HUD buffer"; return false;
    }
    D3D12_HEAP_PROPERTIES rbh{}; rbh.Type = D3D12_HEAP_TYPE_READBACK;
    bd.Width = kRing * 2 * 16; bd.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&fit_readback_)))) {
        error = "motion fit readback"; return false;
    }
    bd.Width = kRing * 4;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&grow_readback_)))) {
        error = "held area readback"; return false;
    }
    bd.Width = kRing * 64;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&probe_readback_)))) {
        error = "HUD learning readback"; return false;
    }
    {
        D3D12_RESOURCE_DESC pb = bd;
        pb.Width = 64; pb.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &pb, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&probe_sums_)))) {
            error = "HUD learning buffer"; return false;
        }
    }
    bd.Width = kRing * 16;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&layer_readback_)))) {
        error = "HUD layer check readback"; return false;
    }
    bd.Width = kRing * 32;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&seam_readback_)))) {
        error = "HUD layer seam readback"; return false;
    }
    bd.Width = kRing * 16;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&marking_readback_)))) {
        error = "HUD marking readback"; return false;
    }
    bd.Width = kRing * 16;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&hud_readback_)))) {
        error = "HUD counter readback"; return false;
    }
    bd.Width = kRing * 32;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&ret_args_readback_)))) {
        error = "sight window count readback"; return false;
    }
    bd.Width = kRing * kShareDiagBytes;
    if (FAILED(device_->CreateCommittedResource(&rbh, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&share_readback_)))) {
        error = "follow share diagnostics readback"; return false;
    }
    return true;
}

void Renderer::set_x_srv(UINT index, PrivateId id) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1;
    const auto& p = private_[id];
    d.Format = p.texture ? p.format : DXGI_FORMAT_R8G8B8A8_UNORM;
    // (the UI layer kept as its coverage, one channel: read as (0, 0, 0, a), as a UI layer)
    if (id == kPUi && p.format == DXGI_FORMAT_R8_UNORM)
        d.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
    device_->CreateShaderResourceView(p.texture.Get(), &d, cpu(index));
}

void Renderer::set_x_uav(UINT index, PrivateId id) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    const auto& p = private_[id];
    d.Format = p.texture ? p.format : DXGI_FORMAT_R8G8B8A8_UNORM;
    device_->CreateUnorderedAccessView(p.texture.Get(), nullptr, &d, cpu(index));
}

void Renderer::w_dispatch(ID3D12PipelineState* pso, const void* constants, const float w[kWConstants], UINT table, UINT groups_x, UINT groups_y) {
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    list_->SetComputeRootSignature(root_w_.Get());
    list_->SetPipelineState(pso);
    list_->SetComputeRoot32BitConstants(0, 32, constants, 0);
    list_->SetComputeRoot32BitConstants(1, kWConstants, w, 0);
    list_->SetComputeRootDescriptorTable(2, this->table(kWSrv(table), kWSrvCount));
    list_->SetComputeRootDescriptorTable(3, this->table(kWUav(table), 2));
    if (g_profile.skips(pso)) return;  // (development, FW_SKIP)
    g_profile.before(device_.Get(), list_.Get());
    list_->Dispatch(groups_x, groups_y, 1);
    g_profile.after(list_.Get(), pso);
}

// The camera check's gate (cs_hud_gate): two dispatches' args.
bool Renderer::ensure_hud_gate() {
    if (hud_gate_args_ && dispatch_sig_) return true;
    D3D12_HEAP_PROPERTIES def{}; def.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 24; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (!hud_gate_args_ && FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                                  IID_PPV_ARGS(&hud_gate_args_)))) return false;
    if (!dispatch_sig_) {
        D3D12_INDIRECT_ARGUMENT_DESC arg{}; arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC sd{}; sd.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS); sd.NumArgumentDescs = 1; sd.pArgumentDescs = &arg;
        if (FAILED(device_->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(&dispatch_sig_)))) return false;
    }
    return true;
}

void Renderer::x_dispatch(ID3D12PipelineState* pso, const void* constants, UINT srv_table, UINT uav_table, UINT groups_x, UINT groups_y,
                          ID3D12Resource* args, UINT64 args_offset) {
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    list_->SetComputeRootSignature(root_x_.Get());
    list_->SetPipelineState(pso);
    // (flags, the last constant, bit 32768: the game's picture is linear scRGB - see seen() in the shaders)
    std::uint32_t c[32];
    std::memcpy(c, constants, sizeof(c));
    if (color_space_ == 1) c[31] |= 32768u;
    list_->SetComputeRoot32BitConstants(0, 32, c, 0);
    list_->SetComputeRootDescriptorTable(1, table(srv_table, kXSrvCount));
    list_->SetComputeRootDescriptorTable(2, table(uav_table, 2));
    g_profile.before(device_.Get(), list_.Get());
    if (args) list_->ExecuteIndirect(dispatch_sig_.Get(), 1, args, args_offset, nullptr, 0);
    else list_->Dispatch(groups_x, groups_y, 1);
    g_profile.after(list_.Get(), pso);
}

// Root constants of the compute passes (the renderer's header names the type).
struct XConstants {
    float clip_to_prev[16];
    std::uint32_t rect[4], grid[2], mv_size[2], out_size[2];
    float mv_scale[2], alpha, threshold;
    std::uint32_t groups_x, flags;
};
static_assert(sizeof(XConstants) == 32 * 4, "root constants");

void Renderer::fill_from_camera(const float clip_to_prev_clip[16], float scale_x, float scale_y) {
    const bool own = camera_scenery_ && own_motion_ && !partial_motion_;  // (development: see set_camera_scenery)
    if ((!partial_motion_ && !own) || (!own && !private_[kPMotionGame].texture) || !private_[kPMotion].texture || !private_[kPDepth].texture || scale_x == 0 || scale_y == 0) return;
    const UINT w = private_[kPMotion].width, h = private_[kPMotion].height;
    XConstants c{};
    c.flags = own ? 1u : 0u;
    if (own) c.threshold = camera_scenery_gate_ * camera_scenery_gate_;  // (the gate - see cs_camera_fill flag 1)
    if (own && camera_scenery_conf_ && private_[kPFlowB].texture) { c.flags |= 2u; c.out_size[0] = std::max(1u, w / 2); c.out_size[1] = std::max(1u, h / 2); }
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const Rect2 r = last_depth_rect_.w ? last_depth_rect_ : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.mv_size[0] = w; c.mv_size[1] = h;
    c.mv_scale[0] = scale_x; c.mv_scale[1] = scale_y;
    if (!own) { c.alpha = partial_clear_[0]; c.threshold = partial_clear_[1]; }
    for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXCamFillSrv + i, kPDepth);
    if (!own) set_x_srv(kXCamFillSrv + 1, kPMotionGame);
    if (own && camera_scenery_conf_ && private_[kPFlowB].texture) set_x_srv(kXCamFillSrv + 2, kPFlowB);
    set_x_uav(kXCamFillUav + 0, kPMotion);
    set_x_uav(kXCamFillUav + 1, kPMotion);
    transition(private_[kPMotion], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    x_dispatch(cs_camera_fill_.Get(), &c, kXCamFillSrv, kXCamFillUav, (w + 7) / 8, (h + 7) / 8);
    transition(private_[kPMotion], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void Renderer::analyze_motion(const IngestedSource& src, const float clip_to_prev_clip[16], float scale_x, float scale_y, bool scale_valid,
                              bool depth_inverted, bool near_rule, bool turn_rule, std::uint64_t frame, float floor_pivot_depth,
                              bool fit_only) {
    game_vectors_ = src.has_motion && !src.motion_estimated && scale_valid;  // (the game's own motion vectors this frame)
    object_valid_ = false;
    vm_character_ = false;
    if (!src.has_depth || !src.has_motion) return;
    // E036B: fit-only mode skips kPObject allocation and RGBA16F writes only in single-queue non-motion-reference frames.
    const bool skip_object = fit_only;
    const auto& depth = private_[kPDepth];
    const UINT w = depth.width, h = depth.height, gx = (w + 7) / 8, gy = (h + 7) / 8;
    if (!skip_object && !ensure_private(kPObject, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT)) return;
    if (partial_groups_ < gx * gy) {
        wait_idle();
        partials_.Reset();
        D3D12_HEAP_PROPERTIES def{}; def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = UINT64(gx) * gy * 2 * 16; bd.Height = 1;
        bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&partials_)))) return;
        partial_groups_ = gx * gy;
    }
    // Descriptors are rewritten each time; the resources behind them only change after wait_idle.
    set_x_srv(kXAnalyzeSrv + 0, kPDepth);
    set_x_srv(kXAnalyzeSrv + 1, kPMotion);
    set_x_srv(kXAnalyzeSrv + 2, own_motion_ ? kPFlowB : kPDepth);  // (XPAR's own motion: which of it is trusted)
    for (UINT i = 3; i < kXSrvCount; ++i) set_x_srv(kXAnalyzeSrv + i, kPDepth);
    if (skip_object) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav{};
        null_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        null_uav.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        device_->CreateUnorderedAccessView(nullptr, nullptr, &null_uav, cpu(kXAnalyzeUav + 0));
    } else {
        set_x_uav(kXAnalyzeUav + 0, kPObject);
    }
    auto buffer_uav = [&](UINT index, ID3D12Resource* r, UINT elements) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; d.Format = DXGI_FORMAT_UNKNOWN;
        d.Buffer.NumElements = elements; d.Buffer.StructureByteStride = 16;
        device_->CreateUnorderedAccessView(r, nullptr, &d, cpu(index));
    };
    buffer_uav(kXAnalyzeUav + 1, partials_.Get(), partial_groups_ * 2);
    buffer_uav(kXReduceUav + 0, partials_.Get(), partial_groups_ * 2);
    buffer_uav(kXReduceUav + 1, sums_.Get(), 2);

    XConstants c{};
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.mv_size[0] = private_[kPMotion].width; c.mv_size[1] = private_[kPMotion].height;
    c.mv_scale[0] = scale_x; c.mv_scale[1] = scale_y;
    analyzed_mv_scale_[0] = scale_x; analyzed_mv_scale_[1] = scale_y;
    c.threshold = 1.0f;
    c.groups_x = gx;
    c.flags = (scale_valid ? 1u : 0u) | (depth_inverted ? 16u : 0u) | (near_rule ? 0u : 64u) | (turn_rule ? 128u : 0u) |
              (floor_pivot_depth > 0 ? 512u : 0u) | (rig_check_ ? 2048u : 0u) |
              (skip_object ? 16384u : 0u);
    c.alpha = floor_pivot_depth;  // (the floor release's pivot depth; alpha is unused by this pass otherwise)
    if (own_motion_) { c.flags |= 2u; c.out_size[0] = std::max(1u, w / 2); c.out_size[1] = std::max(1u, h / 2); }  // (level 0 of the displacements)
    if (!skip_object) transition(private_[kPObject], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    x_dispatch(cs_analyze_.Get(), &c, kXAnalyzeSrv, kXAnalyzeUav, gx, gy);
    D3D12_RESOURCE_BARRIER uav{}; uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uav.UAV.pResource = partials_.Get();
    list_->ResourceBarrier(1, &uav);
    c.groups_x = gx * gy;
    x_dispatch(cs_reduce_.Get(), &c, kXAnalyzeSrv, kXReduceUav, 1, 1);
    auto to_copy = transition_barrier(sums_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list_->ResourceBarrier(1, &to_copy);
    list_->CopyBufferRegion(fit_readback_.Get(), UINT64(frame_index_) * 32, sums_.Get(), 0, 32);
    std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
    list_->ResourceBarrier(1, &to_copy);
    if (!skip_object) {
        object_valid_ = true;
        // (the viewmodel mask as the character source - before anything reads the analysis: see viewmodel_character)
        if (viewmodel_ && src.has_viewmodel) viewmodel_character(c);
        transition(private_[kPObject], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    fit_pending_[frame_index_] = true;
    fit_frame_[frame_index_] = frame;
}

// The projection's depth terms (row vectors: clip z = vz a + b, clip w = vz c + e) for view_w in the shaders.
static void projection_terms(const float view_to_clip[16], float out[4]) {
    out[0] = view_to_clip[10]; out[1] = view_to_clip[14]; out[2] = view_to_clip[11]; out[3] = view_to_clip[15];
}

void Renderer::release_reticle_layers() {
    ret_window_seen_ = false;
    ret_seen_bits_ = 0;
}

void Renderer::hold_characters(const IngestedSource& src, const float clip_to_prev_clip[16], const float view_to_clip[16], bool scale_valid,
                                bool depth_inverted) {
    const auto& depth = private_[kPDepth];
    if (!src.has_depth || !src.has_motion || !object_valid_ || !private_[kPObject].texture || !depth.texture) return;
    const UINT w = depth.width, h = depth.height;
    if (private_[kPObject].width != w || private_[kPObject].height != h) return;
    const bool fresh = !private_[kPStill].texture || private_[kPStill].width != w || private_[kPStill].height != h;
    if (!ensure_private(kPStill, w, h, DXGI_FORMAT_R16_FLOAT) || !ensure_private(kPObjKindA, w, h, DXGI_FORMAT_R16_FLOAT) ||
        !ensure_private(kPObjKindB, w, h, DXGI_FORMAT_R16_FLOAT))
        return;
    float wc[kWConstants] = {};
    projection_terms(view_to_clip, wc + 16);
    // How much each spot has stayed in place lately (cs_still).
    XConstants c{};
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.flags = (scale_valid ? 1u : 0u) | (depth_inverted ? 16u : 0u) | (fresh || still_reset_ ? 8u : 0u);
    if (own_motion_ && private_[kPFlowB].texture) { c.flags |= 2u; c.out_size[0] = std::max(1u, w / 2); c.out_size[1] = std::max(1u, h / 2); }
    still_reset_ = false;
    for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(kWStill) + i, kPDepth);
    set_x_srv(kWSrv(kWStill) + 0, kPObject);
    set_x_srv(kWSrv(kWStill) + 1, kPDepth);
    if (c.flags & 2u) set_x_srv(kWSrv(kWStill) + 2, kPFlowB);
    set_x_uav(kWUav(kWStill) + 0, kPStill); set_x_uav(kWUav(kWStill) + 1, kPStill);
    transition(private_[kPStill], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_still_.Get(), &c, wc, kWStill, (c.rect[2] + 7) / 8, (c.rect[3] + 7) / 8);
    transition(private_[kPStill], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // One character, held whole (cs_obj_join with the score): written back into the analysis before the mask is built.
    XConstants j{};
    j.grid[0] = w; j.grid[1] = h;
    j.rect[1] = 1;
    auto table = [&](UINT t, PrivateId kind_in, PrivateId out) {
        for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(t) + i, kPDepth);
        set_x_srv(kWSrv(t) + 0, kPObject);
        set_x_srv(kWSrv(t) + 1, kind_in);
        set_x_srv(kWSrv(t) + 2, kPDepth);
        set_x_srv(kWSrv(t) + 3, kPStill);
        set_x_uav(kWUav(t) + 0, out); set_x_uav(kWUav(t) + 1, out);
    };
    auto barrier = [&](PrivateId id) {
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = private_[id].texture.Get();
        list_->ResourceBarrier(1, &b);
    };
    table(kWHoldInit, kPObjKindB, kPObjKindA);
    table(kWHoldAB, kPObjKindA, kPObjKindB);
    table(kWHoldBA, kPObjKindB, kPObjKindA);
    transition(private_[kPObjKindA], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_obj_join_init_.Get(), &j, wc, kWHoldInit, (w + 7) / 8, (h + 7) / 8);
    bool in_a = true;
    for (const UINT step : {64u, 32u, 16u, 8u, 4u, 2u, 1u}) {
        const PrivateId from = in_a ? kPObjKindA : kPObjKindB, to = in_a ? kPObjKindB : kPObjKindA;
        transition(private_[from], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(private_[to], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        barrier(to);
        j.rect[0] = step;
        w_dispatch(cs_obj_join_.Get(), &j, wc, in_a ? kWHoldAB : kWHoldBA, (w + 7) / 8, (h + 7) / 8);
        in_a = !in_a;
    }
    const PrivateId result = in_a ? kPObjKindA : kPObjKindB;
    transition(private_[result], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    table(kWHoldFinal, result, kPObject);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_obj_join_final_.Get(), &j, wc, kWHoldFinal, (w + 7) / 8, (h + 7) / 8);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // Holes in what is held (cs_hold_fill): 3% of the render height, in 12 steps.
    const UINT reach = std::max(4u, static_cast<UINT>(std::lround(0.03 * double(c.rect[3]))));
    XConstants f = j;
    f.rect[0] = std::max(1u, (reach + 11) / 12); f.rect[1] = std::min(12u, reach);
    const PrivateId scratch = in_a ? kPObjKindB : kPObjKindA;  // (the one the join did not end in)
    table(kWHoldFill, kPDepth, scratch);
    transition(private_[scratch], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_hold_fill_.Get(), &f, wc, kWHoldFill, (w / 2 + 8) / 8, (h / 2 + 8) / 8);
    transition(private_[scratch], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    table(kWHoldFillFinal, scratch, kPObject);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_obj_join_final_.Get(), &j, wc, kWHoldFillFinal, (w + 7) / 8, (h + 7) / 8);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // Growing along depth where the motion is unknown (cs_grow_*): only with XPAR's own motion estimate, on the half grid
    // (its size); as many passes as a tenth of the held area's size (its cell count, read back a few frames ago).
    const UINT hw = std::max(1u, w / 2), hh = std::max(1u, h / 2);
    // (the estimate's texture holds its level 0 - half the render grid - at its origin, the coarser levels beside and below)
    if (!(c.flags & 2u) || private_[kPFlowB].width < hw || private_[kPFlowB].height < hh ||
        !ensure_private(kPGrowA, hw, hh, DXGI_FORMAT_R16G16_FLOAT) || !ensure_private(kPGrowB, hw, hh, DXGI_FORMAT_R16G16_FLOAT))
        return;
    const UINT passes = std::min(24u, static_cast<UINT>(std::lround(0.1 * std::sqrt(double(grow_cells_)))));
    XConstants g{};
    g.grid[0] = w; g.grid[1] = h;
    g.out_size[0] = hw; g.out_size[1] = hh;
    g.flags = c.flags & 16u;
    g.groups_x = 1;
    auto gtable = [&](UINT t, PrivateId half_in, PrivateId out) {
        for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(t) + i, kPDepth);
        set_x_srv(kWSrv(t) + 0, kPObject);
        set_x_srv(kWSrv(t) + 2, kPDepth);
        set_x_srv(kWSrv(t) + 4, kPFlowB);
        set_x_srv(kWSrv(t) + 5, half_in);
        set_x_uav(kWUav(t) + 0, out);
    };
    D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
    raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
    raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    gtable(kWGrowInit, kPGrowB, kPGrowA);
    XConstants gi = g;
    if (private_[kPMask].texture) { set_x_srv(kWSrv(kWGrowInit) + 1, kPMask); gi.flags |= 32u; }  // (not from the HUD)
    device_->CreateUnorderedAccessView(grow_counts_.Get(), nullptr, &raw, cpu(kWUav(kWGrowInit) + 1));
    D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = grow_counts_.Get();
    transition(private_[kPGrowA], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_grow_clear_.Get(), &g, wc, kWGrowInit, 1, 1);
    list_->ResourceBarrier(1, &counts);
    w_dispatch(cs_grow_init_.Get(), &gi, wc, kWGrowInit, (hw + 7) / 8, (hh + 7) / 8);
    auto to_copy = transition_barrier(grow_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list_->ResourceBarrier(1, &to_copy);
    list_->CopyBufferRegion(grow_readback_.Get(), UINT64(frame_index_) * 4, grow_counts_.Get(), 0, 4);
    std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
    list_->ResourceBarrier(1, &to_copy);
    grow_pending_[frame_index_] = true;
    gtable(kWGrowAB, kPGrowA, kPGrowB);
    gtable(kWGrowBA, kPGrowB, kPGrowA);
    for (UINT kWG : {kWGrowAB, kWGrowBA}) set_x_uav(kWUav(kWG) + 1, kWG == kWGrowAB ? kPGrowB : kPGrowA);
    set_x_uav(kWUav(kWGrowInit) + 0, kPGrowA);
    bool grow_a = true;  // (the result is in A)
    for (UINT n = 0; n < passes; ++n) {
        const PrivateId from = grow_a ? kPGrowA : kPGrowB, to = grow_a ? kPGrowB : kPGrowA;
        transition(private_[from], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(private_[to], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        w_dispatch(cs_grow_.Get(), &g, wc, grow_a ? kWGrowAB : kWGrowBA, (hw + 7) / 8, (hh + 7) / 8);
        grow_a = !grow_a;
    }
    const PrivateId grown = grow_a ? kPGrowA : kPGrowB;
    transition(private_[grown], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gtable(kWGrowFinal, grown, kPObject);
    set_x_uav(kWUav(kWGrowFinal) + 1, kPObject);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_grow_final_.Get(), &g, wc, kWGrowFinal, (w + 7) / 8, (h + 7) / 8);
    transition(private_[kPObject], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void Renderer::follow_share(const IngestedSource& src, const float clip_to_prev_clip[16], bool scale_valid, bool depth_inverted,
                            bool whole_motion, int share_mode) {
    share_built_ = false;
    const auto& depth = private_[kPDepth];
    if (!src.has_depth || !src.has_motion || !object_valid_ || !private_[kPObject].texture || !depth.texture) return;
    const UINT w = depth.width, h = depth.height;
    if (private_[kPObject].width != w || private_[kPObject].height != h) return;
    float wc[kWConstants] = {};
    XConstants c{};
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    // (the cells: one per 2x2 block of the rect's render pixels - see share_cells)
    const UINT cw = (c.rect[2] + 1) / 2, ch = (c.rect[3] + 1) / 2;
    const bool fresh = !private_[kPShareA].texture || private_[kPShareA].width != cw || private_[kPShareA].height != ch;
    if (!ensure_private(kPShareA, cw, ch, DXGI_FORMAT_R32G32B32A32_UINT) || !ensure_private(kPShareB, cw, ch, DXGI_FORMAT_R32G32B32A32_UINT) ||
        !ensure_private(kPShareT, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT) || !ensure_private(kPShareT2, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
        !ensure_private(kPShareHalf, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT) || !ensure_private(kPShare, w, h, DXGI_FORMAT_R16G16B16A16_UNORM))
        return;
    c.grid[0] = w; c.grid[1] = h;
    // (the game's vectors, for what moves on its own - game_px)
    c.mv_size[0] = private_[kPMotion].width; c.mv_size[1] = private_[kPMotion].height;
    c.mv_scale[0] = analyzed_mv_scale_[0]; c.mv_scale[1] = analyzed_mv_scale_[1];
    // (the game's own camera - set_share_whole: measured against its whole motion, see share_measure_at's flag 256)
    const bool auto_whole = share_whole_ && !whole_motion;
    c.flags = (scale_valid ? 1u : 0u) | (whole_motion ? 4u : 0u) | (depth_inverted ? 16u : 0u) | (fresh || share_reset_ ? 8u : 0u) |
              (auto_whole ? 256u : 0u) | (projection_changed_ ? 1024u : 0u);
    if (own_motion_ && private_[kPFlowB].texture) { c.flags |= 2u; c.out_size[0] = std::max(1u, w / 2); c.out_size[1] = std::max(1u, h / 2); }
    if (share_mode) c.flags |= 32u | (share_mode == 1 ? 64u : 0u);
    if (share_diag_ && share_readback_) c.flags |= 128u;
    share_reset_ = false;
    // (the sums ping-pong between A and B: last frame's read, this frame's written)
    const PrivateId from = share_flip_ ? kPShareB : kPShareA, to = share_flip_ ? kPShareA : kPShareB;
    share_flip_ = !share_flip_;
    for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(kWShareMeasure) + i, kPDepth);
    set_x_srv(kWSrv(kWShareMeasure) + 0, kPObject);
    if (c.flags & 2u) set_x_srv(kWSrv(kWShareMeasure) + 2, kPFlowB);
    set_x_srv(kWSrv(kWShareMeasure) + 3, from);
    D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
    raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
    raw.Buffer.NumElements = 300; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    set_x_uav(kWUav(kWShareMeasure) + 0, to);
    device_->CreateUnorderedAccessView(share_bins_.Get(), nullptr, &raw, cpu(kWUav(kWShareMeasure) + 1));
    transition(private_[from], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(private_[to], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_share_measure_.Get(), &c, wc, kWShareMeasure, (cw + 7) / 8, (ch + 7) / 8);
    transition(private_[to], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    share_measured_ = true;  // (this frame's nearness per cell is in `to`: analyze_motion's check of the next frame's gun vectors)
    // The bands (cs_share_bins).
    D3D12_RESOURCE_BARRIER bins{}; bins.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; bins.UAV.pResource = share_bins_.Get();
    list_->ResourceBarrier(1, &bins);
    // (diagnostics: the bands' shares so far and this frame's near-camera sums, read back a few frames later - share.csv)
    if (c.flags & 128u) {
        auto to_copy = transition_barrier(share_bins_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list_->ResourceBarrier(1, &to_copy);
        list_->CopyBufferRegion(share_readback_.Get(), UINT64(frame_index_) * kShareDiagBytes, share_bins_.Get(), 240 * 4, kShareDiagBytes);
        std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
        list_->ResourceBarrier(1, &to_copy);
        share_diag_pending_[frame_index_] = true;
        share_diag_meta_[frame_index_].frame = share_diag_frame_;
        share_diag_meta_[frame_index_].mode = share_mode;
    }
    for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(kWShareBins) + i, kPDepth);
    device_->CreateUnorderedAccessView(share_bins_.Get(), nullptr, &raw, cpu(kWUav(kWShareBins) + 0));
    device_->CreateUnorderedAccessView(share_bins_.Get(), nullptr, &raw, cpu(kWUav(kWShareBins) + 1));
    w_dispatch(cs_share_bins_.Get(), &c, wc, kWShareBins, 1, 1);
    list_->ResourceBarrier(1, &bins);
    // Spread over the cells: across into T, then down into the cells' verdicts (taps 1/270 of the render height apart: +-3%
    // of it); then back to render resolution (cs_share_up).
    XConstants b = c;
    b.groups_x = std::max(1u, static_cast<UINT>(std::lround(double(c.rect[3]) / (share_spread_ >= 3 ? 135.0 : 270.0))));
    const UINT spread_flags = (share_spread_ >= 1 ? 2048u : 0u) | (share_spread_ >= 2 ? 4096u : 0u);
    b.flags = spread_flags;
    for (UINT i = 0; i < kWSrvCount; ++i) {
        set_x_srv(kWSrv(kWShareH) + i, kPDepth); set_x_srv(kWSrv(kWShareV) + i, kPDepth); set_x_srv(kWSrv(kWShareUp) + i, kPDepth);
    }
    set_x_srv(kWSrv(kWShareH) + 0, to);
    set_x_uav(kWUav(kWShareH) + 0, kPShareT); set_x_uav(kWUav(kWShareH) + 1, kPShareT2);
    set_x_srv(kWSrv(kWShareV) + 0, kPShareT);
    set_x_srv(kWSrv(kWShareV) + 2, kPShareT2);
    device_->CreateUnorderedAccessView(share_bins_.Get(), nullptr, &raw, cpu(kWUav(kWShareV) + 0));
    set_x_uav(kWUav(kWShareV) + 1, kPShareHalf);
    set_x_srv(kWSrv(kWShareUp) + 0, kPShareHalf);
    device_->CreateUnorderedAccessView(share_bins_.Get(), nullptr, &raw, cpu(kWUav(kWShareUp) + 0));
    set_x_uav(kWUav(kWShareUp) + 1, kPShare);
    set_x_srv(kWSrv(kWShareUp) + 3, kPObject);  // (the pixels' kind, see cs_share_up)
    // (the attached rule averaged over frames - see cs_att_hist)
    const bool att_hist = attached_carried_ && game_vectors_ && ensure_private(kPAttHist, w, h, DXGI_FORMAT_R32_FLOAT);
    if (att_hist) {
        for (UINT i = 0; i < kWSrvCount; ++i) set_x_srv(kWSrv(kWAttHist) + i, kPDepth);
        set_x_srv(kWSrv(kWAttHist) + 3, kPObject);
        set_x_uav(kWUav(kWAttHist) + 0, kPAttHist); set_x_uav(kWUav(kWAttHist) + 1, kPAttHist);
        set_x_srv(kWSrv(kWShareUp) + 4, kPAttHist);
    }
    transition(private_[kPShareT], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(private_[kPShareT2], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_share_blur_.Get(), &b, wc, kWShareH, (cw + 7) / 8, (ch + 7) / 8);
    transition(private_[kPShareT], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(private_[kPShareT2], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(private_[kPShareHalf], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    b.flags = (whole_motion || auto_whole ? 4u : 0u) | (depth_inverted ? 16u : 0u) | (share_mode ? 32u : 0u) |
              (attached_carried_ && game_vectors_ ? 1024u : 0u) | spread_flags;
    w_dispatch(cs_share_final_.Get(), &b, wc, kWShareV, (cw + 7) / 8, (ch + 7) / 8);
    transition(private_[kPShareHalf], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (att_hist) {
        XConstants ah = c;
        // (not while the projection changes - see share_measure_at's flag 1024: the attached history stays as it was)
        ah.flags = att_hist_valid_ ? 0u : 1u;
        if (!(projection_changed_ && att_hist_valid_)) {
            transition(private_[kPAttHist], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            w_dispatch(cs_att_hist_.Get(), &ah, wc, kWAttHist, (c.rect[2] + 7) / 8, (c.rect[3] + 7) / 8);
            transition(private_[kPAttHist], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        b.flags |= 8192u;
    }
    if (share_scenery_ && game_vectors_) b.flags |= 262144u;  // (not on XPAR's own estimate: it does not find the gun, synthetic attached +57-89%)
    share_orbit_ = whole_motion && attached_carried_ && game_vectors_;  // (the warp's claims too - see ow_beside_carried)
    if (share_orbit_) b.flags |= 64u;  // (see cs_share_up)
    att_hist_valid_ = att_hist;
    transition(private_[kPShare], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    w_dispatch(cs_share_up_.Get(), &b, wc, kWShareUp, (c.rect[2] + 7) / 8, (c.rect[3] + 7) / 8);
    transition(private_[kPShare], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    share_built_ = true;
    if (share_stamps_) pass_stamp(kPassShareOnly);

}

// (development, FW_HUD_EDGES_FIRST: hud_classify with both edges read before anything is decided, as before 2026-11-11)
static bool hud_edges_first() { static const bool on = std::getenv("FW_HUD_EDGES_FIRST") != nullptr; return on; }
ID3D12Resource* Renderer::build_no_warp_mask(const IngestedSource& src, const float clip_to_prev_clip[16], bool hud, bool attached,
                                             bool keep_attached, bool depth_inverted, bool combined, bool reticles,
                                             bool share) {
    if (!src.has_depth || !object_valid_ || !private_[kPObject].texture) return nullptr;
    const UINT ow = private_[kPBackbuffer].width, oh = private_[kPBackbuffer].height;
    const bool new_score = !private_[kPHudScore].texture || private_[kPHudScore].width != ow || private_[kPHudScore].height != oh;
    if (!ensure_private(kPHudScore, ow, oh, DXGI_FORMAT_R32_FLOAT) || !ensure_private(kPMask, ow, oh, DXGI_FORMAT_R8_UNORM)) return nullptr;
    XConstants c{};
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const UINT w = private_[kPObject].width, h = private_[kPObject].height;
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.out_size[0] = ow; c.out_size[1] = oh;
    const bool previous = previous_valid_ && !previous_from_hudless_ && private_[kPPrevious].texture &&
                          private_[kPPrevious].width == ow && private_[kPPrevious].height == oh;
    const bool reset = new_score || reset_hud_;
    if (reset) {
        // New or resized score: start from "not HUD".
        reset_hud_ = false;
        hud_rules_.reference_reset();  // (HUD learning's reference starts over with it)
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_x_uav(kXHudUav + 0, kPHudScore); set_x_uav(kXHudUav + 1, kPHudScore);
        XConstants z = c; z.flags = 0;
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudSrv + i, kPBackbuffer);
        x_dispatch(cs_clear_score_.Get(), &z, kXHudSrv, kXHudUav, (ow + 7) / 8, (oh + 7) / 8);
    }
    hud_ref_ = 0;  // (set below by the path that learns: see score_hud_probe)
    // A HUD-less picture without a UI layer: the HUD is where the frame differs from it (see cs_hudless_*).
    const bool from_hudless = hud && src.has_hudless && !src.has_ui && private_[kPHudless].texture && private_[kPHudless].width == ow &&
                              private_[kPHudless].height == oh;
    // A HUD layer without a HUD-less picture (taken by the add-on, see cs_layer_hud): the HUD exactly, nothing to detect -
    // unless the check found it is no HUD (layer_trust_ 2).
    const bool layer_here = hud && !from_hudless && src.has_ui && !src.has_hudless && private_[kPUi].texture && private_[kPUi].width == ow &&
                            private_[kPUi].height == oh && layer_trust_ != 2;
    const bool scene_here = src.has_scene && private_[kPScene].texture && private_[kPScene].width == ow && private_[kPScene].height == oh;
    // ...where it can not be checked (no upscaler output: RE4's FSR 2), its coverage counted instead, every frame; a frame
    // after ones where it covered 90% of the screen or more does not take it (the learned detection instead). RE4: the layer
    // the add-on found is opaque over the whole picture - all of it held as HUD, the scenery at the game's frame rate. Not
    // for good (a game's full-screen menu is a real HUD layer: Requiem's pause menu), and not where it is checked.
    const bool cover_only = layer_here && layer_trust_ == 0 && !scene_here;
    const bool from_layer = layer_here && !(cover_only && layer_full_);
    // A frame without it once it has been checked (layer_trust_ 1): the game hides its HUD (Requiem, when not needed) -
    // no HUD, nothing to detect (detecting brought back lights taken for HUD, and its cost). The same where it can not be
    // checked but has been taken as the HUD (layer_taken_: a frame of it measured, covering under 90%): taken as the HUD
    // when it is there, its absence is no HUD too. Detecting instead took for HUD what stays put on the screen while the
    // camera turns - the scenery's edge right beside a third-person character, edges along the turn (Requiem without an
    // upscaler's output: lines of held pixels along Leon's shoulder and on walls). A layer always over the whole screen
    // (RE4's) is never taken: detected, as before.
    // Not where the last layer was the add-on's learned HUD point (hud_learned): that one says a hidden HUD itself, with an
    // empty layer; none at all is no word on the HUD. Returnal: checked on the learned point's layer, then with frame
    // generation on (the point gives nothing there) every frame was taken for a hidden HUD - nothing held, the HUD warped.
    if (src.has_ui) layer_learned_ = src.hud_learned != 0;
    const bool hidden = hud && !from_hudless && !from_layer && !src.has_hudless && !layer_learned_ &&
                        (layer_trust_ == 1 || (layer_trust_ == 0 && layer_taken_ && !scene_here));
    // Checking the layer (see cs_layer_check): with the upscaler's output, not on a frame that starts the score over.
    const bool check = from_layer && layer_trust_ == 0 && !reset && scene_here;
    if (!cover_only) layer_prev_ok_ = false;  // (development, set_layer_check_motion: the frame before's layer only from the frame before)
    if (cover_only && !layer_pending_[frame_index_]) {
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXCoverSrv + i, kPUi);
        const bool motion = layer_check_motion_ && layer_trust_ == 0 && !reset &&
                            ensure_private(kPLayerPrev, std::max(1u, ow / 2), std::max(1u, oh / 2), DXGI_FORMAT_R8_UNORM);
        const bool compare = motion && layer_prev_ok_;
        if (compare) {
            transition(private_[kPLayerPrev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_x_srv(kXCoverSrv + 1, kPLayerPrev); set_x_srv(kXCoverSrv + 2, kPDepth);
        }
        XConstants k = c; k.flags = compare ? 1u : 0u;
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device_->CreateUnorderedAccessView(layer_counts_.Get(), nullptr, &raw, cpu(kXCoverUav + 0));
        device_->CreateUnorderedAccessView(layer_counts_.Get(), nullptr, &raw, cpu(kXCoverUav + 1));
        D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = layer_counts_.Get();
        x_dispatch(cs_layer_check_clear_.Get(), &k, kXCoverSrv, kXCoverUav, 1, 1);
        list_->ResourceBarrier(1, &counts);
        x_dispatch(cs_layer_check_.Get(), &k, kXCoverSrv, kXCoverUav, (ow / 2 + 7) / 8, (oh / 2 + 7) / 8);
        if (motion) {  // (this frame's layer for the next one's check)
            transition(private_[kPLayerPrev], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_x_uav(kXCoverUav + 1, kPLayerPrev);
            x_dispatch(cs_layer_keep_.Get(), &k, kXCoverSrv, kXCoverUav, (std::max(1u, ow / 2) + 7) / 8, (std::max(1u, oh / 2) + 7) / 8);
            transition(private_[kPLayerPrev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            layer_prev_ok_ = true;
        } else layer_prev_ok_ = false;
        layer_motion_[frame_index_] = compare;
        auto to_copy = transition_barrier(layer_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list_->ResourceBarrier(1, &to_copy);
        list_->CopyBufferRegion(layer_readback_.Get(), UINT64(frame_index_) * 16, layer_counts_.Get(), 0, 16);
        std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
        list_->ResourceBarrier(1, &to_copy);
        layer_pending_[frame_index_] = true;
        layer_cover_only_[frame_index_] = true;
        layer_frame_samples_ = double(ow / 2) * double(oh / 2);
    }
    if (!layer_here) layer_full_ = false;
    const bool from_scene = hud && !from_hudless && !from_layer && !hidden && src.has_scene && private_[kPScene].texture &&
                            private_[kPScene].width == ow && private_[kPScene].height == oh;
    // The detections' own textures: only while the HUD is detected. Where the game hands its HUD over (its HUD-less
    // picture, its HUD layer) they are released after 300 game frames without (not at once: a game that alternates
    // would have them made again and again, each time waiting for the GPU).
    // (the camera check's maps at half the size - see the combined detection below; FW_HUD_CHECK_FULL=1: full size, as before 2026-11-07)
    static const bool check_full = GetEnvironmentVariableW(L"FW_HUD_CHECK_FULL", nullptr, 0) != 0;
    const UINT check_step = from_scene && combined && previous && !check_full ? 2u : 1u;
    const UINT cw = (ow + check_step - 1) / check_step, ch = (oh + check_step - 1) / check_step;
    if (hud && !from_hudless && !from_layer && !hidden) {
        detection_idle_ = 0;
        if (!ensure_private(kPHudKind, cw, ch, DXGI_FORMAT_R32_UINT)) return nullptr;
    } else if (check) {
        detection_idle_ = 0;
    } else if (++detection_idle_ == 300) {
        // (released once the GPU is past them - no waiting here: no hitch)
        for (const PrivateId id : {kPHudKind, kPWorld, kPHudLearned, kPHudTiles}) retire(id);
    }
    if (from_hudless) {
        hud_from_scene_ = true;  // (the learned map starts over when this stops)
        XConstants h = c;
        h.threshold = 3.0f / 255.0f;
        set_x_srv(kXHudlessSrv + 0, kPBackbuffer);
        set_x_srv(kXHudlessSrv + 1, kPHudless);
        for (UINT i = 2; i < kXSrvCount; ++i) set_x_srv(kXHudlessSrv + i, kPHudless);
        set_x_uav(kXHudlessUav + 0, kPHudScore);
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &raw, cpu(kXHudlessUav + 1));
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = hud_counts_.Get();
        x_dispatch(cs_hudless_clear_.Get(), &h, kXHudlessSrv, kXHudlessUav, 1, 1);
        list_->ResourceBarrier(1, &counts);
        x_dispatch(cs_hudless_count_.Get(), &h, kXHudlessSrv, kXHudlessUav, (ow + 7) / 8, (oh + 7) / 8);
        list_->ResourceBarrier(1, &counts);
        x_dispatch(cs_hudless_score_.Get(), &h, kXHudlessSrv, kXHudlessUav, (ow + 7) / 8, (oh + 7) / 8);
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else if (from_layer) {
        hud_from_scene_ = true;  // (the learned map starts over when this stops)
        // (the check first: the upscaler-output detection into a texture of its own - kPWorld, unused without detection)
        const bool checking = check && ensure_private(kPWorld, ow, oh, DXGI_FORMAT_R32_FLOAT) && detect_hud_from_scene(c, kPWorld);
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudlessSrv + i, kPUi);
        set_x_uav(kXHudlessUav + 0, kPHudScore); set_x_uav(kXHudlessUav + 1, kPHudScore);
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        {
            XConstants k = c;
            k.flags = game_vectors_ || flow_ui_masked_ ? 1u : 0u;
            if (src.scene_derived) k.flags |= 2u;  // (the scenery taken out of the frame: held only where too little shows through)
            x_dispatch(cs_layer_hud_.Get(), &k, kXHudlessSrv, kXHudlessUav, (ow + 7) / 8, (oh + 7) / 8);
        }
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (checking) {
            // (its own tables: the learned detection's, which never runs on a frame with the layer)
            transition(private_[kPWorld], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudSrv + i, i == 0 ? kPUi : kPWorld);
            D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
            raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
            raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            device_->CreateUnorderedAccessView(layer_counts_.Get(), nullptr, &raw, cpu(kXHudUav + 0));
            device_->CreateUnorderedAccessView(layer_counts_.Get(), nullptr, &raw, cpu(kXHudUav + 1));
            D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = layer_counts_.Get();
            x_dispatch(cs_layer_check_clear_.Get(), &c, kXHudSrv, kXHudUav, 1, 1);
            list_->ResourceBarrier(1, &counts);
            x_dispatch(cs_layer_check_.Get(), &c, kXHudSrv, kXHudUav, (ow / 2 + 7) / 8, (oh / 2 + 7) / 8);
            auto to_copy = transition_barrier(layer_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list_->ResourceBarrier(1, &to_copy);
            list_->CopyBufferRegion(layer_readback_.Get(), UINT64(frame_index_) * 16, layer_counts_.Get(), 0, 16);
            std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
            list_->ResourceBarrier(1, &to_copy);
            layer_pending_[frame_index_] = true;
            layer_cover_only_[frame_index_] = false;
            layer_frame_samples_ = double(ow / 2) * double(oh / 2);
        }
    } else if (hidden) {
        // (the checked layer is not there: the game shows no HUD now)
        hud_from_scene_ = true;
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_x_uav(kXHudUav + 0, kPHudScore); set_x_uav(kXHudUav + 1, kPHudScore);
        XConstants z = c; z.flags = 0;
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudSrv + i, kPBackbuffer);
        x_dispatch(cs_clear_score_.Get(), &z, kXHudSrv, kXHudUav, (ow + 7) / 8, (oh + 7) / 8);
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else if (from_scene) {
        hud_from_scene_ = true;
        detect_hud_from_scene(c);
    } else if (hud_from_scene_) {
        // The upscaler's output stopped coming: the learned map starts over.
        hud_from_scene_ = false;
        reset_hud_ = true;
    }
    // Combined detection: where the pixels follow the world (world evidence, cs_hud_world), from the
    // previous colour. Its own UAV table: the score's may already be in use for this frame's clear.
    bool world = false, world_half = false, confirmed_tiles = false;
    if (from_scene && combined && previous) {
        // The camera check (2026-11-07): one pixel of each 2x2 classified into maps at half the size (flags 256) - its answer is
        // used per 8-px tile (cs_hud_tiles) and the world evidence per pixel only to drop found HUD (cs_mask); the world evidence
        // and the learned score in one pass (cs_hud_apply); and neither on a frame the camera moved less than 3 px (cs_hud_gate:
        // nothing to learn there). Metro 2033 Redux at 4K: ~4.4 ms of the presenter's GPU per game frame at full size on every
        // frame - the game 56 fps with the check, 70 without.
        const bool new_world = !private_[kPWorld].texture || private_[kPWorld].width != cw || private_[kPWorld].height != ch;
        const bool new_learned = !private_[kPHudLearned].texture || private_[kPHudLearned].width != cw || private_[kPHudLearned].height != ch;
        const UINT tw = (ow + 7) / 8, th = (oh + 7) / 8;
        if (ensure_private(kPWorld, cw, ch, DXGI_FORMAT_R32_FLOAT) && ensure_private(kPHudLearned, cw, ch, DXGI_FORMAT_R32_FLOAT) &&
            ensure_private(kPHudTiles, tw, th, DXGI_FORMAT_R8_UNORM) && ensure_hud_gate()) {
            world = true;
            hud_ref_ = 1;
            world_half = check_step == 2;
            set_x_srv(kXHudSrv + 0, kPBackbuffer);
            set_x_srv(kXHudSrv + 1, kPPrevious);
            set_x_srv(kXHudSrv + 2, kPDepth);
            set_x_srv(kXHudSrv + 3, kPObject);
            set_x_srv(kXHudSrv + 4, kPHudScore);
            for (UINT i = 5; i < kXSrvCount; ++i) set_x_srv(kXHudSrv + i, kPDepth);
            // (cs_hud_apply: t3 the frame's counts, t4 what the upscaler's output found, t5 each pixel's classification)
            for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudApplySrv + i, i == 0 ? kPBackbuffer : i == 1 ? kPPrevious : i == 2 ? kPDepth :
                                                                                 i == 4 ? kPHudScore : kPHudKind);
            {
                D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
                sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; sd.Format = DXGI_FORMAT_R32_TYPELESS;
                sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                sd.Buffer.NumElements = 4; sd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                device_->CreateShaderResourceView(hud_counts_.Get(), &sd, cpu(kXHudApplySrv + 3));
            }
            set_x_uav(kXHudApplyUav + 0, kPWorld); set_x_uav(kXHudApplyUav + 1, kPHudLearned);
            transition(private_[kPHudScore], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_x_uav(kXWorldUav + 0, kPWorld);
            D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
            raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
            raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &raw, cpu(kXWorldUav + 1));
            D3D12_UNORDERED_ACCESS_VIEW_DESC args_view = raw; args_view.Buffer.NumElements = 6;
            device_->CreateUnorderedAccessView(hud_gate_args_.Get(), nullptr, &args_view, cpu(kXHudGateUav + 0));
            device_->CreateUnorderedAccessView(hud_gate_args_.Get(), nullptr, &args_view, cpu(kXHudGateUav + 1));
            transition(private_[kPWorld], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition(private_[kPHudLearned], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            XConstants z = c; z.flags = 0; z.out_size[0] = cw; z.out_size[1] = ch;
            if (new_world || reset) {
                x_dispatch(cs_clear_score_.Get(), &z, kXHudSrv, kXWorldUav, (cw + 7) / 8, (ch + 7) / 8);
                D3D12_RESOURCE_BARRIER uav{}; uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uav.UAV.pResource = private_[kPWorld].texture.Get();
                list_->ResourceBarrier(1, &uav);
            }
            if (new_learned || reset) {
                hud_rules_.reference_reset();
                set_x_uav(kXLearnedUav + 0, kPHudLearned);
                device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &raw, cpu(kXLearnedUav + 1));
                x_dispatch(cs_clear_score_.Get(), &z, kXHudSrv, kXLearnedUav, (cw + 7) / 8, (ch + 7) / 8);
                D3D12_RESOURCE_BARRIER lu{}; lu.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; lu.UAV.pResource = private_[kPHudLearned].texture.Get();
                list_->ResourceBarrier(1, &lu);
            }
            c.flags = 2u | (depth_inverted ? 16u : 0u) | (attached ? 32u : 0u) | (check_step == 2 ? 256u : 0u) | (hud_edges_first() ? 4194304u : 0u);
            // The gate: the two dispatches below with their groups, or none.
            static const bool no_gate = GetEnvironmentVariableW(L"FW_HUD_CHECK_EVERY", nullptr, 0) != 0;  // (every frame, as before)
            XConstants g = c; g.mv_size[0] = (cw + 7) / 8; g.mv_size[1] = (ch + 7) / 8;
            if (!no_gate) {
                x_dispatch(cs_hud_gate_.Get(), &g, kXHudSrv, kXHudGateUav, 1, 1);
                auto to_args = transition_barrier(hud_gate_args_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                list_->ResourceBarrier(1, &to_args);
            }
            ID3D12Resource* const gated = no_gate ? nullptr : hud_gate_args_.Get();
            D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = hud_counts_.Get();
            x_dispatch(cs_clear_counts_.Get(), &c, kXHudSrv, kXWorldUav, 1, 1);
            list_->ResourceBarrier(1, &counts);
            set_x_uav(kXKindUav + 0, kPHudKind);
            device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &raw, cpu(kXKindUav + 1));
            transition(private_[kPHudKind], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            x_dispatch(cs_hud_count_.Get(), &c, kXHudSrv, kXKindUav, g.mv_size[0], g.mv_size[1], gated, 0);
            transition(private_[kPHudKind], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            // (the counts to the log, and to cs_hud_apply)
            {
                auto to_copy = transition_barrier(hud_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list_->ResourceBarrier(1, &to_copy);
                list_->CopyBufferRegion(hud_readback_.Get(), UINT64(frame_index_) * 16, hud_counts_.Get(), 0, 8);
                auto to_read = transition_barrier(hud_counts_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                list_->ResourceBarrier(1, &to_read);
                hud_pending_[frame_index_] = true;
                hud_pending_seq_[frame_index_] = intake_seq_;
                hud_count_scale_[frame_index_] = check_step * check_step;
            }
            x_dispatch(cs_hud_apply_.Get(), &c, kXHudApplySrv, kXHudApplyUav, g.mv_size[0], g.mv_size[1], gated, 12);
            {
                auto back = transition_barrier(hud_counts_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                list_->ResourceBarrier(1, &back);
            }
            if (!no_gate) {
                auto to_uav = transition_barrier(hud_gate_args_.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                list_->ResourceBarrier(1, &to_uav);
            }
            transition(private_[kPWorld], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition(private_[kPHudLearned], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            // The tiles: what the upscaler-output detector finds is HUD only where it joins HUD it confirms (see cs_hud_tiles,
            // cs_hud_spread, cs_mask).
            for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXTilesSrv + i, i == 1 ? kPHudScore : i == 2 ? kPWorld : kPHudLearned);
            set_x_uav(kXTilesUav + 0, kPHudTiles); set_x_uav(kXTilesUav + 1, kPHudTiles);
            transition(private_[kPHudTiles], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            x_dispatch(cs_hud_tiles_.Get(), &c, kXTilesSrv, kXTilesUav, (tw + 7) / 8, (th + 7) / 8);
            // (six passes, blocks shifted by half a block every other one: a panel up to ~5 blocks of 128 px across)
            D3D12_RESOURCE_BARRIER tu{}; tu.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; tu.UAV.pResource = private_[kPHudTiles].texture.Get();
            for (int pass = 0; pass < 6; ++pass) {
                list_->ResourceBarrier(1, &tu);
                XConstants sp = c;
                const UINT off = (pass & 1) ? 8u : 0u;
                sp.rect[0] = sp.rect[1] = off;
                x_dispatch(cs_hud_spread_.Get(), &sp, kXTilesSrv, kXTilesUav, (tw + off + 15) / 16, (th + off + 15) / 16);
            }
            transition(private_[kPHudTiles], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            // (the confirmation only while the learned detection is learning here: in a game where it barely does - dark
            // scenes held back by its guard, DOOM Eternal: 0-49 of 300 frames - it confirmed almost nothing, and almost
            // all of the HUD found was dropped and warped. Then what the upscaler's output finds is taken as it is,
            // with the camera-motion check alone, as before the confirmation; see learning_stalled_)
            confirmed_tiles = !learning_stalled_;
        }
    }
    // (the learned detection: not over a HUD the game hands over - it cost ~2.4 ms per game frame at 4K for nothing, and
    // could add to the layer's exact HUD what it learned)
    // (the progressive detection's tile marks hold only while this path runs frame after frame on the same score map)
    if (!(hud && previous && !from_scene && !from_hudless && !from_layer && !hidden) || reset) hud_marks_valid_ = false;
    if (hud && previous && !from_scene && !from_hudless && !from_layer && !hidden) {
        hud_ref_ = reset_hud_ ? 0 : 2;  // (not on the frame the upscaler output or a layer stopped: the map still holds what they gave, cleared next frame)
        set_x_srv(kXHudSrv + 0, kPBackbuffer);
        set_x_srv(kXHudSrv + 1, kPPrevious);
        set_x_srv(kXHudSrv + 2, kPDepth);
        set_x_srv(kXHudSrv + 3, kPObject);
        for (UINT i = 4; i < kXSrvCount; ++i) set_x_srv(kXHudSrv + i, kPDepth);
        // (the pass after the count reads each pixel's classification at t5)
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXHudAfterSrv + i, i == 0 ? kPBackbuffer : i == 1 ? kPPrevious : i == 2 ? kPDepth :
                                                                            i == 3 ? kPObject : i == 4 ? kPDepth : kPHudKind);
        set_x_uav(kXHudUav + 0, kPHudScore);
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &raw, cpu(kXHudUav + 1));
        c.flags = 2u | (depth_inverted ? 16u : 0u) | (attached ? 32u : 0u) | (hud_edges_first() ? 4194304u : 0u);
        // (set_hud_sparse: where nothing is learned yet, one pixel of each 2x2 a frame, turning - see cs_hud_count; the score read
        // at t4 as the frame before left it. The counts come out as estimates of the whole frame's: the log's scale stays 1)
        const float alpha_before = c.alpha;
        // (every pixel for the first 16 frames of a detection - a fresh one, or after reset_hud_detection: sparse from the start, a
        // HUD element was found only once a sample had landed on it and its tile filled in - a crosshair over a near wall not
        // found in 7 frames, pipeline test I. Then sparse, its marks built afresh from the score - flag 4096)
        const bool hud_sparse = hud_sparse_ && hud_full_left_ <= 0;
        if (hud_full_left_ > 0) { --hud_full_left_; hud_marks_valid_ = false; }
        if (hud_sparse) {
            static const bool all_sparse = std::getenv("FW_HUD_SPARSE_ALL") != nullptr;
            c.flags |= 1024u | (all_sparse ? 2048u : 0u) | (hud_marks_valid_ ? 0u : 4096u);
            hud_marks_valid_ = true;
            c.alpha = float(hud_sparse_turn_++ & 15u);
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC marks = raw;  // (the counts and the tiles' marks and levels after them)
        marks.Buffer.NumElements = (16 + 3 * kHudTileHalf) / 4;
        if (hud_sparse) device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, &marks, cpu(kXHudUav + 1));  // (cs_hud too)
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = hud_counts_.Get();
        x_dispatch(cs_clear_counts_.Get(), &c, kXHudSrv, kXHudUav, 1, 1);
        list_->ResourceBarrier(1, &counts);
        set_x_uav(kXKindUav + 0, kPHudKind);
        device_->CreateUnorderedAccessView(hud_counts_.Get(), nullptr, hud_sparse ? &marks : &raw, cpu(kXKindUav + 1));
        transition(private_[kPHudKind], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const UINT hgx = hud_sparse ? (ow + 31) / 32 : (ow + 7) / 8, hgy = hud_sparse ? (oh + 31) / 32 : (oh + 7) / 8;  // (see cs_hud_count)
        x_dispatch(cs_hud_count_.Get(), &c, kXHudSrv, kXKindUav, hgx, hgy);
        hud_count_scale_[frame_index_] = 1;
        list_->ResourceBarrier(1, &counts);
        transition(private_[kPHudKind], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(private_[kPHudScore], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(cs_hud_.Get(), &c, kXHudAfterSrv, kXHudUav, hgx, hgy);
        c.alpha = alpha_before;
        // The counters go to the log (how often the whole-frame guard holds learning back).
        auto to_copy = transition_barrier(hud_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list_->ResourceBarrier(1, &to_copy);
        list_->CopyBufferRegion(hud_readback_.Get(), UINT64(frame_index_) * 16, hud_counts_.Get(), 0, 8);
        std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
        list_->ResourceBarrier(1, &to_copy);
        hud_pending_[frame_index_] = true;
        hud_pending_seq_[frame_index_] = intake_seq_;
    }
    transition(private_[kPHudScore], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    pass_stamp(kPassHud);
    // The share of the turn followed (follow_share, this frame's), in place of the attached pixels and the stretch.
    const bool shared = share && attached && keep_attached && share_built_ && private_[kPShare].width == w && private_[kPShare].height == h;
    // Camera-attached pixels, widened once at render resolution (the mask reads one value per pixel; with the share only
    // for the sight reticles).
    const bool keep_att = attached && keep_attached && (!shared || reticles) && ensure_private(kPAttached, w, h, DXGI_FORMAT_R8_UNORM);
    if (keep_att) {
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXAttSrv + i, kPObject);
        set_x_uav(kXAttUav + 0, kPAttached); set_x_uav(kXAttUav + 1, kPAttached);
        transition(private_[kPAttached], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        XConstants ac = c;
        ac.flags = progressive_exact_ ? 1u : 0u;  // (the neighbours from the group's memory - see cs_attached; it reads no other flag)
        x_dispatch(cs_attached_.Get(), &ac, kXAttSrv, kXAttUav, (c.rect[2] + 7) / 8, (c.rect[3] + 7) / 8);
        transition(private_[kPAttached], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    // Sight reticles drawn without depth (option): where a sight's window is, for the mask to hold the reticle in it (cs_mask).
    // With the character/weapon held and a previous game frame's picture (the HUD-less one when the previous one is HUD-less).
    UINT sight_cell = 0;  // (the sight windows found this frame: their cells' size - 0, none looked for)
    // (a window in the last 8 game frames - cs_ret_args' count, read back every frame)
    const bool window_lately = (ret_seen_bits_ & 0xFFull) != 0;
    if (reticles && keep_att && previous_valid_ && private_[kPPrevious].texture && private_[kPPrevious].width == ow &&
        private_[kPPrevious].height == oh) {
        const PrivateId current = previous_from_hudless_ ? kPHudless : kPBackbuffer;
        // cells of 0.55% of the render height (4 px at 720p)
        const UINT cell = std::max(1u, static_cast<UINT>(std::lround(0.0055 * double(c.rect[3]))));
        const UINT cw = (c.rect[2] + cell - 1) / cell, ch = (c.rect[3] + cell - 1) / cell;
        if (private_[current].texture && private_[current].width == ow && private_[current].height == oh &&
            ensure_private(kPRetCells, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
            ensure_private(kPRetEncl, cw, ch, DXGI_FORMAT_R16G16B16A16_FLOAT)) {
            sight_cell = cell;
            XConstants k = c;
            k.mv_size[0] = cw; k.mv_size[1] = ch;
            k.groups_x = cell;
            // reach: 25% of the screen height, in cells (sight windows of any size; the gun is needed in all 8 directions)
            k.threshold = std::ceil(0.25f * float(c.rect[3]) / float(cell));
            k.flags = (depth_inverted ? 16u : 0u) | (progressive_exact_ ? 1048576u : 0u);  // (16: cs_ret_cells' nearness; 1048576: see ret_out_of_reach)
            for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXRetCellsSrv + i, i == 1 ? kPDepth : kPObject);
            set_x_uav(kXRetCellsUav + 0, kPRetCells); set_x_uav(kXRetCellsUav + 1, kPRetCells);
            transition(private_[kPRetCells], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            // (cells of up to 8 px without the loop - see cs_ret_cells_flat; FW_RET_CELLS_OLD / set_ret_cells_old, development: the loop)
            static const bool cells_old_env = std::getenv("FW_RET_CELLS_OLD") != nullptr;
            x_dispatch((cell <= 8 && !cells_old_env && !ret_cells_old_ ? cs_ret_cells_flat_ : cs_ret_cells_).Get(), &k, kXRetCellsSrv, kXRetCellsUav, (cw + 7) / 8, (ch + 7) / 8);
            transition(private_[kPRetCells], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
            raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
            raw.Buffer.NumElements = 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            D3D12_RESOURCE_BARRIER buf{}; buf.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; buf.UAV.pResource = ret_buf_.Get();
            for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXRetEnclSrv + i, kPRetCells);
            set_x_uav(kXRetEnclUav + 0, kPRetEncl);
            device_->CreateUnorderedAccessView(ret_buf_.Get(), nullptr, &raw, cpu(kXRetEnclUav + 1));
            transition(private_[kPRetEncl], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            x_dispatch(cs_ret_enclose_.Get(), &k, kXRetEnclSrv, kXRetEnclUav, (cw + 7) / 8, (ch + 7) / 8);
            list_->ResourceBarrier(1, &buf);
            raw.Buffer.NumElements = 8;
            device_->CreateUnorderedAccessView(ret_args_.Get(), nullptr, &raw, cpu(kXRetArgsUav + 0));
            raw.Buffer.NumElements = 4;
            device_->CreateUnorderedAccessView(ret_buf_.Get(), nullptr, &raw, cpu(kXRetArgsUav + 1));
            x_dispatch(cs_ret_args_.Get(), &k, kXRetEnclSrv, kXRetArgsUav, 1, 1);
            list_->ResourceBarrier(1, &buf);
            // (whether a sight's window shows, read back - see ret_seen_bits_)
            {
                auto to_copy = transition_barrier(ret_args_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list_->ResourceBarrier(1, &to_copy);
                list_->CopyBufferRegion(ret_args_readback_.Get(), UINT64(frame_index_) * 32, ret_args_.Get(), 0, 32);
                std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
                list_->ResourceBarrier(1, &to_copy);
                ret_args_pending_[frame_index_] = true;
            }
            // Once windows were seen steadily, and while one still is: only the cells joined to the screen's centre (cs_ret_connect).
            if (ret_window_seen_ && window_lately) {
                D3D12_RESOURCE_BARRIER encl{}; encl.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; encl.UAV.pResource = private_[kPRetEncl].texture.Get();
                list_->ResourceBarrier(1, &encl);  // (the enclosure written above, read and rewritten here)
                set_x_uav(kXRetConnectUav + 0, kPRetEncl); set_x_uav(kXRetConnectUav + 1, kPRetEncl);
                x_dispatch(cs_ret_connect_.Get(), &k, kXRetEnclSrv, kXRetConnectUav, (cw + 7) / 8, (ch + 7) / 8);
            }
            transition(private_[kPRetEncl], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    }
    pass_stamp(kPassCharacter);
    set_x_srv(kXMaskSrv + 0, kPHudScore);
    set_x_srv(kXMaskSrv + 1, keep_att ? kPAttached : kPHudScore);
    set_x_srv(kXMaskSrv + 2, world ? kPWorld : kPHudScore);
    set_x_srv(kXMaskSrv + 3, shared && sight_cell ? kPRetEncl : kPHudScore);
    for (UINT i = 4; i < kXSrvCount; ++i) set_x_srv(kXMaskSrv + i, kPHudScore);
    if (confirmed_tiles) set_x_srv(kXMaskSrv + 4, kPHudTiles);
    if (shared) set_x_srv(kXMaskSrv + 5, kPShare);  // (t5: the two shares, see cs_mask)
    set_x_uav(kXMaskUav + 0, kPMask); set_x_uav(kXMaskUav + 1, kPMask);
    c.flags = (hud ? 4u : 0u) | (keep_att ? 8u : 0u) | (world ? 64u : 0u) | (world && world_half ? 65536u : 0u) | (confirmed_tiles ? 256u : 0u) |
              (shared ? 512u : 0u) | (shared && sight_cell ? 2048u : 0u) | 8192u | (outline_wide_ ? 16384u : 0u);
    c.groups_x = sight_cell;
    if (pass_limits_) c.flags |= 268435456u;  // (groups with nothing carried around them: the HUD alone - see cs_mask)
    if (progressive_exact_) c.flags |= 536870912u;  // (each test's reads only where the one before passed - see cs_mask)
    if (shared && sight_cell) transition(private_[kPRetEncl], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(private_[kPMask], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    x_dispatch(cs_mask_.Get(), &c, kXMaskSrv, kXMaskUav, (ow + 7) / 8, (oh + 7) / 8);
    transition(private_[kPMask], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mask_ready_ = true;
    pass_stamp(kPassMask);
    return private_[kPMask].texture.Get();
}

bool Renderer::detect_hud_from_scene(const XConstants& base, PrivateId out) {
    const UINT ow = private_[kPBackbuffer].width, oh = private_[kPBackbuffer].height;
    XConstants c = base;
    c.grid[0] = (ow + kSceneTile - 1) / kSceneTile; c.grid[1] = (oh + kSceneTile - 1) / kSceneTile;
    if (c.grid[0] * c.grid[1] > kSceneMaxTiles) return false;
    set_x_srv(kXSceneSrv + 0, kPBackbuffer);
    set_x_srv(kXSceneSrv + 1, kPScene);
    for (UINT i = 2; i < kXSrvCount; ++i) set_x_srv(kXSceneSrv + i, kPScene);
    set_x_uav(kXSceneUav + 0, out);
    D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
    raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
    raw.Buffer.NumElements = kSceneFitBytes / 4; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device_->CreateUnorderedAccessView(scene_fit_.Get(), nullptr, &raw, cpu(kXSceneUav + 1));
    transition(private_[out], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_RESOURCE_BARRIER fit{}; fit.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; fit.UAV.pResource = scene_fit_.Get();
    auto run_pass = [&](ID3D12PipelineState* pso, UINT read, UINT write, UINT rule, UINT gx, UINT gy) {
        c.rect[0] = read; c.rect[1] = write; c.rect[2] = rule; c.rect[3] = 0;
        x_dispatch(pso, &c, kXSceneSrv, kXSceneUav, gx, gy);
        list_->ResourceBarrier(1, &fit);
    };
    UINT stamp = 0;
    auto mark = [&]() { if (scene_stamps_ && log_stamps_) list_->EndQuery(scene_stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * kSceneStamps + stamp++); };
    auto run = [&](ID3D12PipelineState* pso, UINT read, UINT write, UINT rule, UINT gx, UINT gy) {
        run_pass(pso, read, write, rule, gx, gy);
        mark();
    };
    const UINT hx = (ow / 4 + 7) / 8, hy = (oh / 4 + 7) / 8;  // (a sample every 4th pixel - see kStride)
    mark();
    run(cs_scene_clear_.Get(), 0, 0, 0, 1, 1);
    run(cs_scene_accum_.Get(), 0, 0, 0, hx, hy);   // curve 0 from every pixel
    run(cs_scene_finish_.Get(), 0, 0, 0, 1, 1);
    run(cs_scene_accum_.Get(), 0, 1, 1, hx, hy);   // curve 1 without what curve 0 misses
    run(cs_scene_finish_.Get(), 0, 1, 0, 1, 1);
    run(cs_scene_grey_.Get(), 0, 0, 0, hx, hy);    // wash-out 0 over curve 1, from every pixel (what the
    run(cs_scene_grey_finish_.Get(), 0, 0, 0, 1, 1);  // curve misses systematically is what it must learn)
    run(cs_scene_wash_.Get(), 1, 0, 0, hx, hy);
    run(cs_scene_wash_finish_.Get(), 0, 0, 0, 1, 1);
    run(cs_scene_tiles_.Get(), 1, 0, 0, c.grid[0], c.grid[1]);  // tile set 0 over predictor 1, every pixel
    run(cs_scene_accum_.Get(), 0, 2, 2, hx, hy);   // then all again without what that still misses:
    run(cs_scene_finish_.Get(), 0, 2, 0, 1, 1);    // curve 2,
    run(cs_scene_grey_.Get(), 0, 1, 2, hx, hy);    // wash-out 1 over curve 2,
    run(cs_scene_grey_finish_.Get(), 0, 1, 0, 1, 1);
    run(cs_scene_wash_.Get(), 2, 1, 2, hx, hy);
    run(cs_scene_wash_finish_.Get(), 0, 1, 0, 1, 1);
    run(cs_scene_tiles_.Get(), 2, 1, 2, c.grid[0], c.grid[1]);  // tile set 1 over predictor 2
    run(cs_scene_hud_.Get(), 2, 1, 0, (ow + 15) / 16, (oh + 15) / 16);  // (2x2 pixels a thread - see cs_scene_hud)
    // The HUD pixel count and the passes' times go to the log - only while it is written (set_log_stamps).
    if (log_stamps_) {
        auto to_copy = transition_barrier(scene_fit_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list_->ResourceBarrier(1, &to_copy);
        list_->CopyBufferRegion(hud_readback_.Get(), UINT64(frame_index_) * 16 + 8, scene_fit_.Get(), kSceneHudCount, 4);
        std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
        list_->ResourceBarrier(1, &to_copy);
        if (scene_stamps_)
            list_->ResolveQueryData(scene_stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * kSceneStamps, kSceneStamps,
                                    scene_stamps_readback_.Get(), UINT64(frame_index_) * kSceneStamps * 8);
        hud_scene_pending_[frame_index_] = true;
    }
    hud_scene_pixels_ = double(ow) * double(oh);
    return true;
}

void Renderer::tint_mask() {
    if (!mask_ready_ || !private_[kPOutput].texture || !private_[kPHudScore].texture) return;
    const UINT ow = private_[kPOutput].width, oh = private_[kPOutput].height;
    if (private_[kPMask].width != ow || private_[kPMask].height != oh) return;
    XConstants c{};
    c.out_size[0] = ow; c.out_size[1] = oh;
    c.flags = (hud_from_scene_ ? 0u : 1u) | 2u;
    set_x_srv(kXTintSrv + 0, kPMask);
    set_x_srv(kXTintSrv + 1, kPHudScore);
    for (UINT i = 2; i < kXSrvCount; ++i) set_x_srv(kXTintSrv + i, kPMask);
    set_x_uav(kXTintUav + 0, kPOutput); set_x_uav(kXTintUav + 1, kPOutput);
    transition(private_[kPOutput], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_RESOURCE_BARRIER written{}; written.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; written.UAV.pResource = private_[kPOutput].texture.Get();
    list_->ResourceBarrier(1, &written);  // after Latewarp's writes
    x_dispatch(cs_tint_.Get(), &c, kXTintSrv, kXTintUav, (ow + 7) / 8, (oh + 7) / 8);
}

void Renderer::pass_stamp(IntakePass pass) {
    int& n = pass_count_[frame_index_];
    if (!log_stamps_ || !pass_stamps_ || !pass_readback_ || n >= kPassStamps) return;
    list_->EndQuery(pass_stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * kPassStamps + n);
    pass_ids_[frame_index_][n++] = static_cast<std::uint8_t>(pass);
}

void Renderer::execute() {
    if (const int n = pass_count_[frame_index_]; n > 0 && pass_stamps_)
        list_->ResolveQueryData(pass_stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * kPassStamps, n, pass_readback_.Get(),
                                UINT64(frame_index_) * kPassStamps * 8);
    g_profile.resolve(list_.Get());
    list_->Close();
    ID3D12CommandQueue* q = queue_.Get();
    std::uint64_t& game_wait = pending_game_wait_;
    if (game_wait && fence_game_) { q->Wait(fence_game_.Get(), game_wait); game_wait = 0; }
    ID3D12CommandList* lists[] = {list_.Get()};
    q->ExecuteCommandLists(1, lists);
    g_profile.collect(q);
    ++submissions_;
}

void Renderer::signal() {
    queue_.Get()->Signal(fence_.Get(), ++fence_value_);
    frame_values_[frame_index_] = fence_value_;
    for (auto& r : rec_)
        if (r.state.load(std::memory_order_acquire) == 1) {
            r.fence = fence_value_;
            r.state.store(2, std::memory_order_release);
        }
}

void Renderer::flush_and_wait() {
    execute();
    signal();
    wait_idle();
    reset_allocator(fence_value_);
    list_->Reset(allocators_[frame_index_].Get(), nullptr);
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
}

bool Renderer::record_motion_samples(const IngestedSource& src, std::uint32_t grid_w, std::uint32_t grid_h) {
    if (!src.has_depth || !src.has_motion) return false;
    const UINT count = grid_w * grid_h * 2, bytes = count * 16;  // (the second half: the motion search's candidate)
    if (!samples_ || samples_count_ < count) {
        wait_idle();
        samples_.Reset(); samples_readback_.Reset();
        D3D12_HEAP_PROPERTIES def{}; def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = bytes; bd.Height = 1;
        bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&samples_))))
            return false;
        D3D12_HEAP_PROPERTIES rb{}; rb.Type = D3D12_HEAP_TYPE_READBACK;
        bd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(&samples_readback_)))) return false;
        samples_count_ = count;
    }
    set_x_srv(kXSampleSrv + 0, kPDepth);
    set_x_srv(kXSampleSrv + 1, kPMotion);
    set_x_srv(kXSampleSrv + 2, own_motion_ ? kPFlowB : kPDepth);  // (the displacements found, with their confidence)
    const bool probe = src.motion_candidate && private_[kPMotionProbe].texture;
    for (UINT i = 3; i < kXSrvCount; ++i) set_x_srv(kXSampleSrv + i, i == 3 && probe ? kPMotionProbe : kPDepth);
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; d.Format = DXGI_FORMAT_UNKNOWN;
    d.Buffer.NumElements = count; d.Buffer.StructureByteStride = 16;
    device_->CreateUnorderedAccessView(samples_.Get(), nullptr, &d, cpu(kXSampleUav + 0));
    device_->CreateUnorderedAccessView(samples_.Get(), nullptr, &d, cpu(kXSampleUav + 1));
    XConstants c{};
    const UINT w = private_[kPDepth].width, h = private_[kPDepth].height;
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.mv_size[0] = grid_w; c.mv_size[1] = grid_h;
    if (own_motion_) { c.flags = 2; c.out_size[0] = std::max(1u, w / 2); c.out_size[1] = std::max(1u, h / 2); }  // (level 0 of the displacements)
    if (probe) c.flags |= 4;
    x_dispatch(cs_sample_.Get(), &c, kXSampleSrv, kXSampleUav, (grid_w + 7) / 8, (grid_h + 7) / 8);
    auto to_copy = transition_barrier(samples_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list_->ResourceBarrier(1, &to_copy);
    const UINT read = probe ? bytes : bytes / 2;
    list_->CopyBufferRegion(samples_readback_.Get(), 0, samples_.Get(), 0, read);
    samples_pending_bytes_ = read;
    last_flush_ms_ = 0;
    return true;
}

bool Renderer::read_motion_samples(std::vector<float>& out) {
    if (!samples_readback_ || !samples_pending_bytes_) return false;
    const UINT bytes = samples_pending_bytes_;
    samples_pending_bytes_ = 0;
    float* mapped = nullptr;
    D3D12_RANGE range{0, bytes};
    if (FAILED(samples_readback_->Map(0, &range, reinterpret_cast<void**>(&mapped)))) return false;
    out.assign(mapped, mapped + bytes / 4);
    D3D12_RANGE none{0, 0};
    samples_readback_->Unmap(0, &none);
    return true;
}

bool Renderer::sample_motion(const IngestedSource& src, std::uint32_t grid_w, std::uint32_t grid_h, std::vector<float>& out) {
    if (!record_motion_samples(src, grid_w, grid_h)) return false;
    LARGE_INTEGER a, b, f; QueryPerformanceCounter(&a);
    flush_and_wait();
    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
    last_flush_ms_ = float(double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart));
    return read_motion_samples(out);
}

void Renderer::wait_for(std::uint64_t value) {
    if (completed(value)) return;
    fence_->SetEventOnCompletion(value, fence_event_);
    WaitForSingleObject(fence_event_, 1000);
}

int Renderer::print_debug_messages() {
    ComPtr<ID3D12InfoQueue> info;
    if (!device_ || FAILED(device_.As(&info))) { std::printf("D3D12 debug layer: not available\n"); return 0; }
    int errors = 0;
    const UINT64 n = info->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T size = 0;
        info->GetMessage(i, nullptr, &size);
        std::vector<char> buffer(size);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        if (FAILED(info->GetMessage(i, m, &size))) continue;
        if (m->Severity > D3D12_MESSAGE_SEVERITY_ERROR) continue;
        ++errors;
        if (errors <= 20) std::printf("D3D12 %s: %s\n", m->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ? "CORRUPTION" : "ERROR", m->pDescription);
    }
    std::printf("D3D12 debug layer: %llu messages, %d errors\n", static_cast<unsigned long long>(n), errors);
    info->ClearStoredMessages();
    return errors;
}

void Renderer::wait_for_intake(std::uint64_t value) {
    ID3D12Fence* f = fence_.Get();
    if (f->GetCompletedValue() >= value) return;
    f->SetEventOnCompletion(value, fence_event_);
    WaitForSingleObject(fence_event_, 1000);
}

bool Renderer::take_motion_fit(MotionFit& fit) {
    if (!fit_ready_) return false;
    fit = fit_latest_;
    fit_ready_ = false;
    return true;
}


DXGI_FORMAT Renderer::colour_format(DXGI_FORMAT source) {
    DXGI_FORMAT compact = DXGI_FORMAT_UNKNOWN;
    switch (srv_format(source)) {
        case DXGI_FORMAT_R10G10B10A2_UNORM: compact = DXGI_FORMAT_R10G10B10A2_UNORM; break;
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: compact = DXGI_FORMAT_R8G8B8A8_UNORM; break;
        case DXGI_FORMAT_R11G11B10_FLOAT: compact = DXGI_FORMAT_R11G11B10_FLOAT; break;
        default: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{compact};
    constexpr auto kNeed2 = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
    if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs))) ||
        !(fs.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) || (fs.Support2 & kNeed2) != kNeed2)
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    return compact;
}

bool Renderer::ensure_private(PrivateId id, std::uint32_t w, std::uint32_t h, DXGI_FORMAT format) {
    auto& p = private_[id];
    if (p.texture && p.width == w && p.height == h && p.format == format) return true;
    // (the old one kept until the GPU is past the next submission - see retire: what is being recorded may still use it.
    // Freed at once, a copy recorded before it in the same list read freed memory and the GPU hung - device removed -
    // when a texture changed format: the HUD-less picture's, a game's HUD-less frames and colour HUD layer in turn)
    if (p.texture) { wait_idle(); retire(id); }
    p = Private{};
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                nullptr, IID_PPV_ARGS(&p.texture)))) return false;
    p.width = w; p.height = h; p.format = format; p.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    bind_private_descriptors(id);
    return true;
}

void Renderer::bind_private_descriptors(PrivateId id) {
    if (!private_[id].texture) return;
    device_->CreateUnorderedAccessView(private_[id].texture.Get(), nullptr, nullptr, cpu(kPrivUav + id));
    device_->CreateShaderResourceView(private_[id].texture.Get(), nullptr, cpu(kPrivSrv + id));
}

bool Renderer::rotate_previous_colour(PrivateId from) {
    auto& src = private_[from];
    auto& prev = private_[kPPrevious];
    if (!src.texture || !prev.texture || src.texture.Get() == prev.texture.Get()) return false;
    if (src.width != prev.width || src.height != prev.height || src.format != prev.format) return false;
    std::swap(src, prev);
    bind_private_descriptors(from);
    bind_private_descriptors(kPPrevious);
    transition(prev, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ++previous_colour_rotations_;
    return true;
}

static const char* const kPrivNames[] = {"Backbuffer", "Hudless", "Ui", "Depth", "Motion", "ZeroUi", "Output", "Object", "ObjKindA", "ObjKindB", "Previous", "HudScore", "Mask", "Scene", "Attached", "World", "HudKind", "StashColor", "StashDepth", "StashMotion", "StashHudless", "Stash2Color", "Stash2Hudless", "Stash2Depth", "Stash2Motion", "LumaA", "LumaB", "Feat", "FlowA", "FlowB", "RetCells", "RetEncl", "HudLearned", "HudTiles", "Still", "GrowA", "GrowB", "Probe", "ProbeTilesA", "ProbeTilesB", "ShareA", "ShareB", "ShareT", "Share", "ShareT2", "ShareHalf", "RecColour", "RecUi", "AttHist", "MotionProbe", "MotionGame", "ProbeFoot", "LayerPrev", "VmCover", "Gen0", "Gen1", "Gen2"};

void Renderer::transition(Private& p, D3D12_RESOURCE_STATES to) {
    if (p.state == to) return;
    const auto b = transition_barrier(p.texture.Get(), p.state, to);
    list_->ResourceBarrier(1, &b);
    p.state = to;
}

bool Renderer::open_session(DWORD pid, std::uint64_t session, std::string& error) {
    wait_idle();
    fence_game_.Reset();
    for (auto& slot : shared_) for (auto& t : slot) t = SharedTex{};
    std::fill(std::begin(srv_resource_), std::end(srv_resource_), nullptr);
    pid_ = pid; session_ = session;
    HANDLE handle = nullptr;
    if (FAILED(device_->OpenSharedHandleByName(object_name(pid, session, L"fence").c_str(), GENERIC_ALL, &handle))) {
        error = "game fence not available yet"; return false;
    }
    const HRESULT hr = device_->OpenSharedHandle(handle, IID_PPV_ARGS(&fence_game_));
    CloseHandle(handle);
    if (FAILED(hr)) { error = "open game fence"; return false; }
    return true;
}

ID3D12Resource* Renderer::shared_texture(int slot, int kind, std::uint32_t generation) {
    auto& t = shared_[slot][kind];
    if (t.resource && t.generation == generation) return t.resource.Get();
    if (t.resource) {
        // The game resized this texture (e.g. DLSS preset change). Frames in flight may still read the old
        // one, and the replacement can be allocated at the same address, so a pointer-keyed descriptor
        // cache would keep describing freed memory (GPU page fault -> DEVICE_HUNG). Drain, then forget it.
        wait_idle();
        srv_resource_[kSrcSrv + slot * kTexCount + kind] = nullptr;
    }
    t = SharedTex{};
    HANDLE handle = nullptr;
    const HRESULT named = device_->OpenSharedHandleByName(object_name(pid_, session_, L"tex", slot, kind, generation).c_str(), GENERIC_ALL, &handle);
    if (FAILED(named)) {
        char note[160];
        std::snprintf(note, sizeof(note), "could not open shared %s slot %d gen %u by name: 0x%08lX", tex_name(kind), slot, generation, static_cast<unsigned long>(named));
        notes_.push_back(note);
        return nullptr;
    }
    const HRESULT hr = device_->OpenSharedHandle(handle, IID_PPV_ARGS(&t.resource));
    CloseHandle(handle);
    if (FAILED(hr)) {
        char note[160];
        std::snprintf(note, sizeof(note), "could not open shared %s slot %d gen %u: 0x%08lX", tex_name(kind), slot, generation, static_cast<unsigned long>(hr));
        notes_.push_back(note);
        return nullptr;
    }
    t.generation = generation;
    {
        const auto d = t.resource->GetDesc();
        char note[160];
        std::snprintf(note, sizeof(note), "opened shared %s slot %d gen %u: %llux%u fmt %d", tex_name(kind), slot, generation,
                      static_cast<unsigned long long>(d.Width), d.Height, int(d.Format));
        notes_.push_back(note);
    }
    return t.resource.Get();
}

void Renderer::retire_texture(ComPtr<ID3D12Resource>& r) {
    if (r) retired_.push_back({std::move(r), fence_value_ + 1});
    r.Reset();
}
void Renderer::retire(PrivateId id) {
    retire_texture(private_[id].texture);
    private_[id] = Private{};
}
void Renderer::reset_allocator(std::uint64_t needed) {
    auto& a = allocators_[frame_index_];
    // (a wait for the GPU that ran out - begin's 1 s, wait_idle's 2 s - and the work recorded with this allocator may still run:
    // resetting it then is undefined. A new allocator instead, the old one kept until its queue is past that work - see collect_retired)
    if (fence_ && fence_->GetCompletedValue() < needed) {
        ComPtr<ID3D12CommandAllocator> fresh;
        if (SUCCEEDED(device_->CreateCommandAllocator(list_->GetType(), IID_PPV_ARGS(&fresh)))) {
            retired_allocators_.push_back({std::move(a), needed});
            a = std::move(fresh);
            ++allocators_replaced_;
            return;  // (new: nothing to reset)
        }
    }
    a->Reset();
}

void Renderer::collect_retired() {
    if (!retired_allocators_.empty())
        retired_allocators_.erase(std::remove_if(retired_allocators_.begin(), retired_allocators_.end(), [&](const RetiredAllocator& r) {
                                      return !fence_ || fence_->GetCompletedValue() >= r.after;
                                  }), retired_allocators_.end());
    if (retired_.empty() || !fence_) return;
    const std::uint64_t done = fence_->GetCompletedValue();
    retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [&](const Retired& r) {
                       return done >= r.after;
                   }), retired_.end());
}

ID3D12GraphicsCommandList* Renderer::begin_frame() {
    collect_retired();
    frame_index_ = (frame_index_ + 1) % kRing;
    if (fence_->GetCompletedValue() < frame_values_[frame_index_]) {
        fence_->SetEventOnCompletion(frame_values_[frame_index_], fence_event_);
        WaitForSingleObject(fence_event_, 1000);
    }
    // (this allocator's table copies free again once its frame is complete; still running - a wait that ran out - they stay, the
    // next copies after them)
    if (fence_->GetCompletedValue() >= frame_values_[frame_index_]) bank_used_[frame_index_] = 0;
    // GPU time of the frame that last used this allocator (a skipped refresh has none).
    const bool skipped = skipped_slot_[frame_index_];
    skipped_slot_[frame_index_] = false;
    if (skipped) ++usage_.skipped;
    if (readback_ && frame_values_[frame_index_] && !skipped) {
        std::uint64_t* ts = nullptr;
        D3D12_RANGE range{frame_index_ * 16, frame_index_ * 16 + 16};
        if (SUCCEEDED(readback_->Map(0, &range, reinterpret_cast<void**>(&ts)))) {
            auto a = ts[frame_index_ * 2], b = ts[frame_index_ * 2 + 1];
            const float ms = b > a ? static_cast<float>(double(b - a) * 1000.0 / double(timestamp_frequency_)) : 0.0f;
            if (intake_slot_[frame_index_]) {  // a new game frame taken in between refreshes
                if (b > a && continuation_slot_[frame_index_]) {
                    intake_gpu_ms_ += ms;  // same frame, second submission
                    usage_.intake_ms += ms; usage_.rest_ms += ms;
                } else if (b > a) {
                    intake_gpu_ms_ = ms;
                    ++usage_.intakes; usage_.intake_ms += ms;
                    std::uint64_t* st = nullptr;
                    D3D12_RANGE sr{frame_index_ * 24, frame_index_ * 24 + 24};
                    if (stage_valid_[frame_index_] && stage_readback_ && SUCCEEDED(stage_readback_->Map(0, &sr, reinterpret_cast<void**>(&st)))) {
                        const std::uint64_t sa = st[frame_index_ * 3], s0 = st[frame_index_ * 3 + 1], s1 = st[frame_index_ * 3 + 2];
                        if (a <= sa && sa <= s0 && s0 <= s1 && s1 <= b) {
                            const double k = 1000.0 / double(timestamp_frequency_);
                            ++usage_.split;
                            usage_.access_ms += double(sa - a) * k;
                            usage_.depth_ms += double(s0 - sa) * k; usage_.colour_ms += double(s1 - s0) * k; usage_.rest_ms += double(b - s1) * k;
                        }
                        D3D12_RANGE none0{0, 0};
                        stage_readback_->Unmap(0, &none0);
                    }
                }
                b = a;  // not a presented frame: no present timing from it
            } else if (b > a) { gpu_ms_ = ms; ++usage_.warps; usage_.warp_ms += ms; }
            // Convert GPU timestamps to CPU QPC with the calibration pair.
            LARGE_INTEGER qf; QueryPerformanceFrequency(&qf);
            auto to_qpc = [&](std::uint64_t gpu) {
                const double seconds = (double(gpu) - double(calib_gpu_)) / double(timestamp_frequency_);
                return static_cast<std::int64_t>(double(calib_cpu_) + seconds * double(qf.QuadPart));
            };
            if (b > a && a > 0) { timing_ = {submit_qpc_[frame_index_], to_qpc(a), to_qpc(b), true}; }
            D3D12_RANGE none{0, 0};
            readback_->Unmap(0, &none);
        }
    }
    // (this frame held back by the HUD detection's guard / learned from by it - see the probe scores below)
    bool repeated_picture = false, detection_learned = false, detection_telling = false;
    // Motion-vector fit sums recorded by analyze_motion in that frame.
    if (fit_pending_[frame_index_] && fit_readback_) {
        fit_pending_[frame_index_] = false;
        float* f = nullptr;
        D3D12_RANGE range{frame_index_ * 32, frame_index_ * 32 + 32};
        if (SUCCEEDED(fit_readback_->Map(0, &range, reinterpret_cast<void**>(&f)))) {
            const float* v = f + frame_index_ * 8;
            fit_latest_.gc[0] = v[0]; fit_latest_.gg[0] = v[1]; fit_latest_.cc[0] = v[2]; fit_latest_.samples = v[3];
            fit_latest_.gc[1] = v[4]; fit_latest_.gg[1] = v[5]; fit_latest_.cc[1] = v[6]; fit_latest_.moving = v[7];
            fit_latest_.frame = fit_frame_[frame_index_];
            fit_ready_ = true;
            D3D12_RANGE none{0, 0};
            fit_readback_->Unmap(0, &none);
        }
    }
    if (hud_scene_pending_[frame_index_] && hud_readback_) {
        hud_scene_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 16 + 8, frame_index_ * 16 + 12};
        if (SUCCEEDED(hud_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            ++hud_stats_.scene_frames;
            hud_stats_.scene_share_sum += double(v[frame_index_ * 4 + 2]) / std::max(1.0, hud_scene_pixels_);
            D3D12_RANGE none{0, 0};
            hud_readback_->Unmap(0, &none);
        }
        std::uint64_t* ts = nullptr;
        D3D12_RANGE tr{frame_index_ * kSceneStamps * 8, (frame_index_ + 1) * kSceneStamps * 8};
        if (scene_stamps_readback_ && SUCCEEDED(scene_stamps_readback_->Map(0, &tr, reinterpret_cast<void**>(&ts)))) {
            const std::uint64_t* t = ts + frame_index_ * kSceneStamps;
            for (UINT i = 0; i + 1 < kSceneStamps; ++i)
                if (t[i + 1] >= t[i]) hud_stats_.scene_pass_ms[i] += double(t[i + 1] - t[i]) * 1000.0 / double(timestamp_frequency_);
            D3D12_RANGE none{0, 0};
            scene_stamps_readback_->Unmap(0, &none);
        }
    }
    if (grow_pending_[frame_index_] && grow_readback_) {
        grow_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 4, frame_index_ * 4 + 4};
        if (SUCCEEDED(grow_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            grow_cells_ = v[frame_index_];
            D3D12_RANGE none{0, 0};
            grow_readback_->Unmap(0, &none);
        }
    }
    // (the blend space: each way's misfit along the layer's faint edges, summed over the frames with a decay - see
    // cs_layer_unblend; the better fit taken, nothing to tune)
    if (seam_pending_[frame_index_] && seam_readback_) {
        seam_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 32, frame_index_ * 32 + 32};
        if (SUCCEEDED(seam_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            const std::uint32_t* s = v + frame_index_ * 8;
            if (s[2]) {
                seam_stored_ = seam_stored_ * 0.98 + double(s[0]) / 1024.0;
                seam_linear_ = seam_linear_ * 0.98 + double(s[1]) / 1024.0;
                blend_linear_ = seam_linear_ < seam_stored_;
            }
            if (s[5]) {
                layer_raw_ = layer_raw_ * 0.98 + double(s[3]) / 1024.0;
                layer_enc_ = layer_enc_ * 0.98 + double(s[4]) / 1024.0;
                layer_opaque_ = layer_opaque_ * 0.98 + double(s[5]);
                layer_linear_ = layer_enc_ < layer_raw_;
                // (the colour path only where the layer's colour is what the game lays: where opaque, the frame within an
                // 8-bit step a channel of the layer, one way or the other - see layer_fits_. Each frame votes and most frames
                // decide, counted over the session: from the faded misfit, a few frames that did not fit - a menu, a
                // screen effect - turned Armored Core VI's colour path off for seconds at a time, its crosshair sliding
                // and snapping back until it came on again)
                const bool frame_fits = std::min(double(s[3]), double(s[4])) / 1024.0 <= double(s[5]) * 3.0 / 255.0;
                (frame_fits ? layer_fit_frames_ : layer_misfit_frames_) += 1;
                layer_fits_ = layer_fit_frames_ > layer_misfit_frames_;
            }
            D3D12_RANGE none{0, 0};
            seam_readback_->Unmap(0, &none);
        }
    }
    if (marking_pending_[frame_index_] && marking_readback_) {
        marking_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 16, frame_index_ * 16 + 16};
        if (SUCCEEDED(marking_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            hud_marking_ = v[frame_index_ * 4] >= 30;  // ([28] and [36])
            menu_held_ = v[frame_index_ * 4 + 2] != 0;
            D3D12_RANGE none{0, 0};
            marking_readback_->Unmap(0, &none);
        }
    }
    if (layer_pending_[frame_index_] && layer_readback_) {
        layer_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 16, frame_index_ * 16 + 16};
        if (SUCCEEDED(layer_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            const double frame = std::max(1.0, layer_frame_samples_);
            const UINT q = frame_index_ * 4;  // ([0] covered, [1] drawn over / stays, [2] decided by the motion - see cs_layer_check)
            // Trusted: at least 30 frames with some of it, as much of it seen as a tenth of a frame, and most of it drawn
            // over the picture. Not a HUD: 60 frames, a quarter of a frame's worth seen, little of it drawn over (a
            // texture of the 3D picture). In between: more frames.
            auto judge = [&](std::uint32_t seen, std::uint32_t over) {
                layer_covered_ += seen; layer_drawn_over_ += over;
                ++layer_frames_;
                if (layer_frames_ >= 30 && double(layer_covered_) >= 0.1 * frame && layer_drawn_over_ >= 0.6 * double(layer_covered_))
                    layer_trust_ = 1;
                else if (layer_frames_ >= 60 && double(layer_covered_) >= 0.25 * frame && layer_drawn_over_ < 0.25 * double(layer_covered_))
                    layer_trust_ = 2;
            };
            // (a frame where the layer covers most of the screen - a menu, a full-screen overlay - leaves no 3D picture to
            // compare it with: it counts neither way. Requiem's pause menu: a darkened copy of the scene, which the
            // upscaler-output model predicts - taken for "not drawn over", the layer was rejected from menu frames alone)
            if (layer_cover_only_[frame_index_]) {
                // (coverage alone - a layer that can not be checked: see build_no_warp_mask)
                layer_full_ = double(v[q]) >= 0.9 * frame;
                if (v[q] && !layer_full_) layer_taken_ = true;
                // (development, set_layer_check_motion: checked by the scenery's motion instead - what it decided, stays counted as
                // drawn over: the same rule)
                if (layer_motion_[frame_index_] && layer_trust_ == 0 && v[q + 2] && double(v[q]) < 0.5 * frame) judge(v[q + 2], v[q + 1]);
                layer_cover_only_[frame_index_] = false;
                layer_motion_[frame_index_] = false;
            } else if (layer_trust_ == 0 && v[q] && double(v[q]) < 0.5 * frame) {
                judge(v[q], v[q + 1]);
            }
            D3D12_RANGE none{0, 0};
            layer_readback_->Unmap(0, &none);
        }
    }
    if (hud_pending_[frame_index_] && hud_readback_) {
        hud_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 16, frame_index_ * 16 + 8};
        if (SUCCEEDED(hud_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            // (the camera check at half the size counts a quarter of the pixels: scaled, as cs_hud_apply does)
            const std::uint32_t scale = std::max<std::uint32_t>(1, hud_count_scale_[frame_index_]);
            const std::uint32_t evidence = v[frame_index_ * 4] * scale, changed = v[frame_index_ * 4 + 1] * scale;
            ++hud_stats_.frames;
            hud_stats_.evidence_sum += evidence; hud_stats_.changed_sum += changed;
            // Same rule as cs_hud.
            detection_telling = evidence + changed >= 256;
            if (evidence + changed < 256) ++hud_stats_.too_little;
            else if (evidence > kHudRepeatShareCpu * (evidence + changed)) { ++hud_stats_.guarded; repeated_picture = true; }
            else { ++hud_stats_.learned; hud_stats_.share_sum += double(evidence) / double(evidence + changed); detection_learned = true; }
            // (is it learning here: at least a tenth of every 300 frames learned from)
            ++learn_frames_;
            if (evidence + changed >= 256 && evidence <= kHudRepeatShareCpu * (evidence + changed)) ++learn_learned_;
            if (learn_frames_ >= 300) {
                learning_stalled_ = learn_learned_ < 30;
                learn_frames_ = learn_learned_ = 0;
            }
            // (kept by its game frame, for that frame's probe - see drain_probes)
            const std::uint64_t seq = hud_pending_seq_[frame_index_];
            probe_pairing_.verdict(seq, detection_learned, detection_telling, repeated_picture);
            D3D12_RANGE none{0, 0};
            hud_readback_->Unmap(0, &none);
        }
    }
    // (probed frames wait for the HUD detection's verdict on the same game frame - see drain_probes)
    if (probe_pending_[frame_index_] && probe_readback_) {
        probe_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{frame_index_ * 64, frame_index_ * 64 + 64};
        if (SUCCEEDED(probe_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            const std::uint32_t* u = v + frame_index_ * 16;
            fw::hudlearn::Pairing::Wait w;
            w.seq = probe_pending_seq_[frame_index_];
            fw::hudlearn::ProbeFrame& f = w.f;
            f.cand = probe_pending_cand_[frame_index_];
            f.locked = probe_pending_locked_[frame_index_];
            f.area = double(u[0]) / 256.0 / std::max(1u, probe_pending_tiles_[frame_index_]);
            f.same_min = u[1] / 256.0; f.same_max = u[2] / 256.0; f.world_min = u[3] / 256.0; f.world_max = u[4] / 256.0;
            f.ref_possible = probe_pending_ref_[frame_index_];
            f.hud_tiles = u[5]; f.covered = u[6]; f.beyond = u[7];
            if (f.locked && u[8] > 0) f.kept = double(u[9]) / double(u[8]);
            f.cut = probe_pending_cut_[frame_index_];
            f.tiles = double(std::max(1u, probe_pending_tiles_[frame_index_]));
            for (int k = 0; k < 10; ++k) w.raw[k] = u[k];
            LARGE_INTEGER now{}; QueryPerformanceCounter(&now);
            w.qpc = now.QuadPart;
            probe_pairing_.probe(w);
            D3D12_RANGE none{0, 0};
            probe_readback_->Unmap(0, &none);
        }
    }
    drain_probes();
    if (ret_args_pending_[frame_index_] && ret_args_readback_) {
        ret_args_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{SIZE_T(frame_index_) * 32, SIZE_T(frame_index_ + 1) * 32};
        if (SUCCEEDED(ret_args_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            const std::uint32_t* a = v + frame_index_ * 8;
            // (a sight's window this frame - 4 cells or more, nothing smaller than a speck left out: see ret_seen_bits_)
            ret_seen_bits_ = (ret_seen_bits_ << 1) | (a[7] >= 4 ? 1u : 0u);
            int steady = 0;
            for (std::uint64_t b = ret_seen_bits_ & 0xFFFFull; b; b &= b - 1) ++steady;
            if (steady >= 12) ret_window_seen_ = true;
            D3D12_RANGE none{0, 0};
            ret_args_readback_->Unmap(0, &none);
        }
    }
    if (share_diag_pending_[frame_index_] && share_readback_) {
        share_diag_pending_[frame_index_] = false;
        std::uint32_t* v = nullptr;
        D3D12_RANGE range{SIZE_T(frame_index_) * kShareDiagBytes, SIZE_T(frame_index_ + 1) * kShareDiagBytes};
        if (SUCCEEDED(share_readback_->Map(0, &range, reinterpret_cast<void**>(&v)))) {
            const std::uint32_t* p = v + frame_index_ * (kShareDiagBytes / 4);
            ShareDiag d = share_diag_meta_[frame_index_];
            for (int b = 0; b < 12; ++b) { std::memcpy(&d.band_a[b], &p[12 + b], 4); std::memcpy(&d.band_b[b], &p[36 + b], 4); }
            for (int k = 0; k < 12; ++k) d.v[k] = static_cast<std::int32_t>(p[48 + k]);
            if (share_diags_.size() < 600) share_diags_.push_back(d);
            D3D12_RANGE none{0, 0};
            share_readback_->Unmap(0, &none);
        }
    }
    // The game frame's passes recorded in this slot last time (see pass_stamp).
    if (pass_count_[frame_index_] > 1 && pass_readback_ && frame_values_[frame_index_]) {
        std::uint64_t* t = nullptr;
        D3D12_RANGE pr{SIZE_T(frame_index_) * kPassStamps * 8, SIZE_T(frame_index_ + 1) * kPassStamps * 8};
        if (SUCCEEDED(pass_readback_->Map(0, &pr, reinterpret_cast<void**>(&t)))) {
            const std::uint64_t* s = t + frame_index_ * kPassStamps;
            bool ordered = true;
            for (int k = 1; k < pass_count_[frame_index_]; ++k) ordered = ordered && s[k] >= s[k - 1];
            if (ordered) {
                for (int k = 1; k < pass_count_[frame_index_]; ++k)
                    pass_times_.ms[pass_ids_[frame_index_][k]] += double(s[k] - s[k - 1]) * 1000.0 / double(timestamp_frequency_);
                for (int k = 0; k < pass_count_[frame_index_]; ++k) {
                    pass_times_.frames += pass_ids_[frame_index_][k] == kPassStart;
                }
            }
            D3D12_RANGE none{0, 0};
            pass_readback_->Unmap(0, &none);
        }
    }
    pass_count_[frame_index_] = 0;
    reset_allocator(frame_values_[frame_index_]);
    list_->Reset(allocators_[frame_index_].Get(), nullptr);
    if (timestamps_) list_->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 2);
    stages_marked_ = 0;
    stage_valid_[frame_index_] = false;
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    reading_.clear();
    return list_.Get();
}

// The viewmodel mask (set_viewmodel): the add-on's coverage of the first-person models (kViewmodel, R8 at the picture's size) and the
// frame's first-person depth range (SlotMeta::fp_depth) into kPViewmodel - r the coverage, g the first-person side - for the warp
// (ow_vm). Only while asked for, with both, at the picture's size; false otherwise: the frame warps as without it.
bool Renderer::take_viewmodel(const SlotMeta& m, ID3D12Resource* source, int slot, const Rect2& depth_rect, std::uint32_t w, std::uint32_t h) {
    const auto& t = m.tex[kViewmodel];
    // (the depth range from shared memory: a real one within [0, 1] - else, with the whole picture on their side, nothing would warp)
    if (!viewmodel_ || !source || t.width != w || t.height != h || !(m.fp_depth[1] > m.fp_depth[0]) || !(m.fp_depth[0] >= 0.0f) ||
        !(m.fp_depth[1] <= 1.0f) || !depth_rect.w || !depth_rect.h) return false;
    if (!ensure_private(kPVmCover, w, h, DXGI_FORMAT_R8_UNORM)) return false;
    convert(source, static_cast<DXGI_FORMAT>(t.format), slot, kViewmodel, kPVmCover, w, h);
    vm_range_[0] = m.fp_depth[0]; vm_range_[1] = m.fp_depth[1];  // (for this frame's analysis - viewmodel_character)
    return true;
}

// The viewmodel mask as the character source (cs_vm_character): the motion analysis' first-person weapon and hands replaced by the
// frame's first-person depth slice (take_viewmodel's range), in kPObject, in place - with the analysis' own constants (its rect, its
// camera, its flags), right after cs_analyze, kPObject still writable. character_source() then says 2 (the panel says it).
void Renderer::viewmodel_character(const XConstants& analysis) {
    if (!(vm_range_[1] > vm_range_[0])) return;
    XConstants c = analysis;
    c.alpha = vm_range_[0];
    c.threshold = vm_range_[1];
    for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXVmCharSrv + i, kPDepth);
    set_x_uav(kXVmCharUav + 0, kPObject); set_x_uav(kXVmCharUav + 1, kPObject);
    D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = private_[kPObject].texture.Get();
    list_->ResourceBarrier(1, &b);  // (cs_analyze's writes done)
    x_dispatch(cs_vm_character_.Get(), &c, kXVmCharSrv, kXVmCharUav, (c.rect[2] + 7) / 8, (c.rect[3] + 7) / 8);
    vm_character_ = true;
}

void Renderer::convert(ID3D12Resource* source, DXGI_FORMAT source_format, int slot, int kind, PrivateId target,
                       std::uint32_t w, std::uint32_t h, std::uint32_t source_w, std::uint32_t source_h) {
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = srv_format(source_format);
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    // (a one-channel UI layer is the coverage of the game's HUD layer, as the add-on hands it over: read as (0, 0, 0, a) -
    // unless it is kept one-channel, see set_x_srv)
    if (kind == kUi && source_format == DXGI_FORMAT_R8_UNORM && private_[target].format != DXGI_FORMAT_R8_UNORM)
        sv.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
    // (kNoMotion: the motion search's target not drawn this frame - a menu: any picture, read as none)
    if (kind == kMotion && motion_channels_ == kNoMotion)
        sv.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0);
    // (motion the search found in other channels than the first two - RE2's G-buffer target, its second and third: read as an ordinary pair)
    else if (kind == kMotion && motion_channels_)
        sv.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            (motion_channels_ & 255) - 1, ((motion_channels_ >> 8) & 255) - 1,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0);
    sv.Texture2D.MipLevels = 1;
    const UINT index = kSrcSrv + slot * kTexCount + kind;
    if (srv_resource_[index] != source || (kind == kMotion && motion_channels_ != srv_motion_channels_)) {
        // A frame still in flight may read this descriptor: only rewrite it once the GPU is idle.
        if (srv_resource_[index]) wait_idle();
        device_->CreateShaderResourceView(source, &sv, cpu(index));
        srv_resource_[index] = source;
        if (kind == kMotion) srv_motion_channels_ = motion_channels_;
    }
    auto& p = private_[target];
    transition(p, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list_->SetPipelineState(target == kPDepth ? cs_depth_.Get() : cs_color_.Get());
    list_->SetComputeRootSignature(root_.Get());
    const bool resample = target != kPDepth && source_w && source_h && (source_w != w || source_h != h);
    const std::uint32_t constants[4] = {w, h, resample ? source_w : 0u, resample ? source_h : 0u};
    list_->SetComputeRoot32BitConstants(0, 4, constants, 0);
    list_->SetComputeRootDescriptorTable(1, table(index, 1));
    list_->SetComputeRootDescriptorTable(2, table(kPrivUav + target, 1));
    g_profile.before(device_.Get(), list_.Get());
    list_->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    g_profile.after(list_.Get(), target == kPDepth ? cs_depth_.Get() : cs_color_.Get());
    transition(p, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

int Renderer::estimate_motion(DXGI_FORMAT colour, bool write_motion, const PartialMotion* game, PrivateId from) {
    const UINT W = private_[kPDepth].width, H = private_[kPDepth].height;
    const UINT w0 = std::max(1u, W / 2), h0 = std::max(1u, H / 2);  // level 0: half the render grid
    constexpr UINT kLevels = 5;
    auto level_w = [&](UINT k) { return std::max(1u, w0 >> k); };
    auto level_h = [&](UINT k) { return std::max(1u, h0 >> k); };
    const UINT aw = w0 + level_w(1), ah = h0;  // the pyramid in one texture (see cs_flow_luma)
    const bool same = private_[kPLumaA].texture && private_[kPLumaA].width == aw && private_[kPLumaA].height == ah;
    if (!ensure_private(kPLumaA, aw, ah, DXGI_FORMAT_R16_FLOAT) || !ensure_private(kPLumaB, aw, ah, DXGI_FORMAT_R16_FLOAT) ||
        !ensure_private(kPFeat, aw, ah, DXGI_FORMAT_R16G16B16A16_FLOAT) || !ensure_private(kPFlowA, aw, ah + 8, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
        !ensure_private(kPFlowB, aw, ah + 8, DXGI_FORMAT_R16G16B16A16_FLOAT)) return -1;  // (+8: room for the fill's smallest levels)
    if (!same) flow_previous_ = false;
    // (the picture read changed - the HUD-less one came or went: the frame before in the other is no previous picture, a grade or
    // post-processing step between the two would read as motion)
    if (from != flow_from_) { flow_previous_ = false; flow_from_ = from; }
    const bool had_previous = flow_previous_;
    const PrivateId now = flow_luma_ ? kPLumaA : kPLumaB, before = flow_luma_ ? kPLumaB : kPLumaA;  // (flow_luma_: which one holds the previous frame)
    XConstants c{};
    c.grid[0] = w0; c.grid[1] = h0;
    c.out_size[0] = private_[kPBackbuffer].width; c.out_size[1] = private_[kPBackbuffer].height;
    c.mv_size[0] = W; c.mv_size[1] = H;
    c.threshold = 1.5f;
    const std::uint32_t tone = colour == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1u : 0u;
    auto table = [&](FlowTable t, PrivateId s0, PrivateId s1, PrivateId s2, PrivateId out) {
        const UINT base = kXFlow + t * 8;
        set_x_srv(base + 0, s0); set_x_srv(base + 1, s1); set_x_srv(base + 2, s2);
        for (UINT i = 3; i < kXSrvCount; ++i) set_x_srv(base + i, s0);
        set_x_uav(base + 6, out); set_x_uav(base + 7, out);
        return base;
    };
    auto run = [&](ID3D12PipelineState* pso, UINT base, PrivateId out, UINT w, UINT h) {
        transition(private_[out], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(pso, &c, base, base + 6, (w + 7) / 8, (h + 7) / 8);
        transition(private_[out], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    };
    // This frame's brightness pyramid and gradients.
    c.flags = tone;
    if (flow_stamps_) pass_stamp(kPassFlowStart);
    {  // (one 16x16 group per pixel of level 4, see cs_flow_luma)
        const UINT base = table(kFlowLuma, from, from, from, now);
        transition(private_[now], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(cs_flow_luma_.Get(), &c, base, base + 6, (w0 + 15) / 16, (h0 + 15) / 16);
        transition(private_[now], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    c.flags = 0;
    run(cs_flow_feat_.Get(), table(kFlowFeat, now, now, now, kPFeat), kPFeat, aw, ah);
    if (flow_stamps_) pass_stamp(kPassFlowPyramid);
    const UINT motion = table(kFlowMotion, kPFeat, before, kPFlowA, kPMotion);  // (the filled displacements end in A)
    if (flow_previous_) {
        const UINT lk_ab = table(kFlowLkAB, kPFeat, before, kPFlowA, kPFlowB), lk_ba = table(kFlowLkBA, kPFeat, before, kPFlowB, kPFlowA);
        const UINT med_ab = table(kFlowMedianAB, kPFeat, before, kPFlowA, kPFlowB), med_ba = table(kFlowMedianBA, kPFeat, before, kPFlowB, kPFlowA);
        bool in_a = true;  // which texture holds the displacements so far
        auto step = [&](ID3D12PipelineState* pso, UINT k) {
            run(pso, pso == cs_flow_median_.Get() ? (in_a ? med_ab : med_ba) : (in_a ? lk_ab : lk_ba), in_a ? kPFlowB : kPFlowA, level_w(k), level_h(k));
            in_a = !in_a;
        };
        // Coarsest level: whole-pixel search, then the refinements; every level ends with a median.
        c.rect[0] = kLevels - 1; c.rect[1] = 0; c.rect[2] = 12;
        {  // (a group per pixel - see cs_flow_search_par)
            const UINT base = table(kFlowSearch, kPFeat, before, kPFeat, kPFlowA);
            transition(private_[kPFlowA], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            x_dispatch(cs_flow_search_par_.Get(), &c, base, base + 6, level_w(kLevels - 1), level_h(kLevels - 1));
            transition(private_[kPFlowA], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        step(cs_flow_median_.Get(), kLevels - 1);
        static constexpr int kRefinements[kLevels] = {1, 2, 3, 3, 4};
        // (development: FW_FLOW_REFINE=a,b,c,d,e - the refinements per level, finest first)
        static const std::array<int, kLevels> refine = [] {
            std::array<int, kLevels> r{};
            for (UINT i = 0; i < kLevels; ++i) r[i] = kRefinements[i];
            if (const char* e = std::getenv("FW_FLOW_REFINE")) {
                UINT i = 0;
                for (const char* q = e; *q && i < kLevels; ++i) { r[i] = std::atoi(q); while (*q && *q != ',') ++q; if (*q) ++q; }
            }
            return r;
        }();
        for (int k = kLevels - 1; k >= 0; --k) {
            c.rect[0] = static_cast<std::uint32_t>(k);
            if (k < flow_stop_) {  // (development, set_flow_stop: taken up from the coarser level, not refined)
                c.rect[1] = 1u; c.flags = 32u;
                step(cs_flow_lk_.Get(), static_cast<UINT>(k));
                c.rect[1] = 0; c.flags = 0;
                continue;
            }
            const int count = refine[k];
            for (int i = 0; i < count; ++i) {
                c.rect[1] = (i == 0 && k != int(kLevels) - 1) ? 1u : 0u;  // from the coarser level
                step(cs_flow_lk_.Get(), static_cast<UINT>(k));
            }
            c.rect[1] = 0;
            step(cs_flow_median_.Get(), static_cast<UINT>(k));
        }
        // Which displacements are known (always ends in A: 1 + 13 refinements + 5 medians + this = 20 passes) - not under the
        // game's HUD layer when it gives one this frame (flag 4, see fl_under_hud).
        c.rect[0] = 0; c.rect[1] = 0; c.flags = 2;
        flow_ui_masked_ = flow_ui_ && private_[kPUi].texture && private_[kPUi].width == private_[kPBackbuffer].width &&
                          private_[kPUi].height == private_[kPBackbuffer].height;
        if (flow_ui_masked_) {
            c.flags |= 4u | (private_[kPUi].format == DXGI_FORMAT_R8_UNORM ? 8u : 0u);
            set_x_srv(lk_ab + 3, kPUi); set_x_srv(lk_ba + 3, kPUi);
        }
        // (other refinement counts - FW_FLOW_REFINE: an even number of them leaves the displacements in A; this step and the
        // fills after it expect them in B - copied over. The default's 13 never needs it)
        if (in_a) {
            transition(private_[kPFlowA], D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(private_[kPFlowB], D3D12_RESOURCE_STATE_COPY_DEST);
            list_->CopyResource(private_[kPFlowB].texture.Get(), private_[kPFlowA].texture.Get());
            transition(private_[kPFlowA], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition(private_[kPFlowB], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            in_a = false;
        }
        step(cs_flow_lk_.Get(), 0);
        c.flags = 0;
        if (flow_stamps_) pass_stamp(kPassFlowSolve);
        // Filling in what is not known (see cs_flow_fill). A level's own displacements are in one texture
        // for even levels and in the other for odd ones; the filled level j is written into the texture
        // level j is not in, where the filled level j + 1 it needs also went. So every pass reads one
        // texture and writes the other, and level 0 ends own and confident in B, for the camera estimate,
        // and filled in A, for the motion texture.
        const UINT fill_ab = table(kFlowFillAB, kPFeat, before, kPFlowA, kPFlowB), fill_ba = table(kFlowFillBA, kPFeat, before, kPFlowB, kPFlowA);
        auto fill = [&](UINT level, UINT mode, bool from_a) {
            c.rect[0] = level; c.rect[1] = mode;
            run(cs_flow_fill_.Get(), from_a ? fill_ab : fill_ba, from_a ? kPFlowB : kPFlowA, level_w(level), level_h(level));
        };
        constexpr UINT kTop = 8;  // (an even level, a few pixels large: it ends in the texture level 0 is in)
        for (UINT j = 1; j <= kTop; ++j) fill(j, 0, (j - 1) % 2 == 0);
        // Level 0 again, in B, without what would have come from outside the previous picture; from here on
        // B holds the even levels and the confident displacements the camera is estimated from.
        c.rect[2] = kTop;
        fill(0, 3, true);
        for (UINT j = 1; j <= kTop; ++j) fill(j, 0, (j - 1) % 2 == 1);
        fill(kTop, 1, false);
        for (int j = int(kTop) - 1; j >= 0; --j) fill(static_cast<UINT>(j), 2, j % 2 == 1);
        if (flow_stamps_) pass_stamp(kPassFlowFill);
        c.rect[0] = 0; c.rect[1] = 0;
    } else {
        // No previous frame: no motion, nothing known (a search that reaches nowhere writes zeros).
        c.rect[0] = 0; c.rect[1] = 0; c.rect[2] = 0;
        run(cs_flow_search_.Get(), table(kFlowSearch, kPFeat, before, kPFeat, kPFlowA), kPFlowA, w0, h0);
        run(cs_flow_search_.Get(), table(kFlowFillAB, kPFeat, before, kPFeat, kPFlowB), kPFlowB, w0, h0);
        c.flags = 4;
    }
    if (write_motion && game) {
        // (the game's vectors where it drew them, this where it did not - see cs_flow_motion's flag 16)
        c.flags |= 16;
        c.clip_to_prev[0] = game->clear[0]; c.clip_to_prev[1] = game->clear[1];
        c.mv_scale[0] = game->scale[0]; c.mv_scale[1] = game->scale[1];
        set_x_srv(motion + 3, kPMotionGame);
        set_x_uav(motion + 7, kPFlowB);
        transition(private_[kPFlowB], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        run(cs_flow_motion_.Get(), motion, kPMotion, W, H);
        transition(private_[kPFlowB], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else if (write_motion) run(cs_flow_motion_.Get(), motion, kPMotion, W, H);
    if (flow_stamps_) pass_stamp(kPassFlowOut);
    flow_luma_ ^= 1;
    flow_previous_ = true;
    return had_previous ? 1 : 0;
}

void Renderer::score_hud_probe(const IngestedSource& src, const float clip_to_prev_clip[16], bool camera_cut) {
    const std::uint32_t cand = src.has_probe ? src.hud_candidate : 0;
    const auto& depth = private_[kPDepth];
    if (!cand || !private_[kPProbe].texture || !depth.texture || !probe_sums_) { probe_prev_ = 0; return; }
    const UINT ow = private_[kPProbe].width, oh = private_[kPProbe].height, tw = (ow + 15) / 16, th = (oh + 15) / 16;
    if (!ensure_private(kPProbeTilesA, tw, th, DXGI_FORMAT_R16_FLOAT) || !ensure_private(kPProbeTilesB, tw, th, DXGI_FORMAT_R16_FLOAT)) {
        probe_prev_ = 0;
        return;
    }
    const PrivateId now = probe_flip_ ? kPProbeTilesA : kPProbeTilesB, prev = probe_flip_ ? kPProbeTilesB : kPProbeTilesA;
    XConstants c{};
    std::memcpy(c.clip_to_prev, clip_to_prev_clip, sizeof(c.clip_to_prev));
    const UINT w = depth.width, h = depth.height;
    const Rect2 r = src.depth_rect.w ? src.depth_rect : Rect2{0, 0, w, h};
    c.rect[0] = r.x; c.rect[1] = r.y; c.rect[2] = std::min(r.w, w - r.x); c.rect[3] = std::min(r.h, h - r.y);
    c.grid[0] = w; c.grid[1] = h;
    c.mv_size[0] = tw; c.mv_size[1] = th;
    c.out_size[0] = ow; c.out_size[1] = oh;
    for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXProbeTilesSrv + i, kPProbe);
    set_x_uav(kXProbeTilesUav + 0, now); set_x_uav(kXProbeTilesUav + 1, now);
    transition(private_[now], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    x_dispatch(cs_probe_tiles_.Get(), &c, kXProbeTilesSrv, kXProbeTilesUav, (tw + 7) / 8, (th + 7) / 8);
    transition(private_[now], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (probe_prev_ == cand && private_[prev].texture) {
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXProbeScoreSrv + i, kPDepth);
        set_x_srv(kXProbeScoreSrv + 0, now);
        set_x_srv(kXProbeScoreSrv + 1, prev);
        set_x_srv(kXProbeScoreSrv + 2, kPDepth);
        // (the HUD the detection has confirmed - the map it learned itself, the combined detection's or, in a game without the
        // upscaler's output, the plain detection's (EDF6); never a HUD map taken from elsewhere - to see how much of it the
        // candidate holds; see cs_probe_score and hud_ref_)
        const PrivateId ref_map = hud_ref_ == 1 ? kPHudLearned : kPHudScore;
        const bool ref = hud_ref_ != 0 && private_[ref_map].texture != nullptr;
        if (ref && hud_ref_ != probe_ref_kind_) {  // (the other detection's map now: its size measured afresh)
            if (probe_ref_kind_) hud_rules_.reference_reset();
            probe_ref_kind_ = hud_ref_;
        }
        if (ref) {
            transition(private_[ref_map], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_x_srv(kXProbeScoreSrv + 3, ref_map);
            c.flags |= 1u;
        }
        // (the point in use: its usual tiles - started over for a new point)
        const bool locked = src.hud_learned == 1;
        const bool foot_new = !private_[kPProbeFoot].texture || private_[kPProbeFoot].width != tw || private_[kPProbeFoot].height != th;
        const bool foot = locked && ensure_private(kPProbeFoot, tw, th, DXGI_FORMAT_R32_FLOAT);
        if (foot) {
            c.flags |= 2u;
            if (probe_foot_cand_ != cand || foot_new) { c.flags |= 4u; probe_foot_cand_ = cand; }
            set_x_uav(kXProbeScoreUav + 0, kPProbeFoot);
            transition(private_[kPProbeFoot], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 16; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        if (!foot) {  // (u0 is a texture in the shader: a null one when no point is in use)
            D3D12_UNORDERED_ACCESS_VIEW_DESC none{};
            none.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; none.Format = DXGI_FORMAT_R32_FLOAT;
            device_->CreateUnorderedAccessView(nullptr, nullptr, &none, cpu(kXProbeScoreUav + 0));
        }
        device_->CreateUnorderedAccessView(probe_sums_.Get(), nullptr, &raw, cpu(kXProbeScoreUav + 1));
        D3D12_RESOURCE_BARRIER sums{}; sums.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; sums.UAV.pResource = probe_sums_.Get();
        x_dispatch(cs_probe_clear_.Get(), &c, kXProbeScoreSrv, kXProbeScoreUav, 1, 1);
        list_->ResourceBarrier(1, &sums);
        x_dispatch(cs_probe_score_.Get(), &c, kXProbeScoreSrv, kXProbeScoreUav, (tw + 7) / 8, (th + 7) / 8);
        auto to_copy = transition_barrier(probe_sums_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list_->ResourceBarrier(1, &to_copy);
        list_->CopyBufferRegion(probe_readback_.Get(), UINT64(frame_index_) * 64, probe_sums_.Get(), 0, 64);
        if (foot) transition(private_[kPProbeFoot], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
        list_->ResourceBarrier(1, &to_copy);
        probe_pending_[frame_index_] = true;
        probe_pending_cand_[frame_index_] = cand;
        probe_pending_locked_[frame_index_] = locked;
        probe_pending_ref_[frame_index_] = ref;
        probe_pending_cut_[frame_index_] = camera_cut;
        probe_pending_tiles_[frame_index_] = tw * th;
        probe_pending_seq_[frame_index_] = intake_seq_;
    }
    probe_prev_ = cand;
    probe_flip_ = !probe_flip_;
}

// The pick, the checks of the point in use and the points set aside: hud_learn_rules.hpp.
// HUD learning: each probed frame goes to the rules (hud_learn_rules.hpp) with the HUD detection's verdict on the same
// game frame - whether it learned from it (then its map is the reference), had enough telling pixels, or held it back as a
// repeated picture. The verdict is read back from its own slot, possibly later than the probe: the probe waits for it, and
// goes without one (nothing learned, nothing repeated) once a later frame's verdict is in or 8 game frames have passed (the
// detection did not run on it).
void Renderer::drain_probes() {
    probe_pairing_.drain(intake_seq_, [&](const fw::hudlearn::Pairing::Wait& w) {
        const fw::hudlearn::ProbeFrame& f = w.f;
        hud_rules_.add(f);
        if (probe_csv_)
            std::fprintf(probe_csv_, "%llu,%08x,%d,%.5f,%.2f,%.2f,%.2f,%.2f,%d,%d,%u,%u,%u,%.3f,%d,%08x,%08x,%lld,%u,%u,%.0f,%d,%d\n",
                         static_cast<unsigned long long>(probe_csv_row_), f.cand, f.locked ? 1 : 0, f.area, f.same_min, f.same_max,
                         f.world_min, f.world_max, f.ref_possible ? 1 : 0, f.ref ? 1 : 0, w.raw[5], w.raw[6], w.raw[7], f.kept,
                         f.repeated ? 1 : 0, hud_rules_.fail(), hud_rules_.pick(), static_cast<long long>(w.qpc), w.raw[8], w.raw[9], f.tiles,
                         f.cut ? 1 : 0, f.detect_telling ? 1 : 0);
        ++probe_csv_row_;
    });
}

void Renderer::hud_learn_forget() {
    hud_rules_ = fw::hudlearn::Rules{};
    probe_pairing_.clear();
    probe_foot_cand_ = 0;
    probe_prev_ = 0;
    // (the game's HUD layer: its check and trust, what was measured of its colour and blend space - readbacks still on their way
    // ignored, they hold frames from before)
    reset_layer_trust();
    for (int i = 0; i < kRing; ++i) layer_pending_[i] = seam_pending_[i] = false;
    seam_stored_ = seam_linear_ = 0; layer_raw_ = layer_enc_ = 0; layer_opaque_ = 0;
    layer_fit_frames_ = layer_misfit_frames_ = 0; layer_fits_ = false; blend_linear_ = layer_linear_ = false;
    layer_full_ = false; layer_learned_ = false;
    // (the detected HUD: score and learned map cleared at the next frame)
    reset_hud_detection();
}

std::uint32_t Renderer::hud_learn_pick() const { return hud_rules_.pick(); }

std::string Renderer::hud_learn_report() const {
    std::string out;
    char item[256];
    if (const std::uint32_t pick = hud_rules_.pick()) { std::snprintf(item, sizeof(item), "pick %08x | ", pick); out += item; }
    else out += "no pick yet | ";
    if (!hud_rules_.unstable().empty()) {
        out += "set aside (their HUD changes from frame to frame):";
        for (const std::uint32_t id : hud_rules_.unstable()) { std::snprintf(item, sizeof(item), " %08x", id); out += item; }
        out += " | ";
    }
    if (const std::uint32_t locked = hud_rules_.locked()) {
        const auto& in = hud_rules_.in_use();
        std::snprintf(item, sizeof(item), "in use %08x: stays on the screen %.2f, moves with the scenery %.2f (%u) | ", locked, in.same, in.world, in.n);
        out += item;
    }
    for (const auto& [cand, sc] : hud_rules_.scores()) {
        bool by_ref = false;
        const bool holds = hud_rules_.holds_hud(sc, by_ref);
        std::snprintf(item, sizeof(item), "%s%08x: %u frames, differs on %.1f%%, stays on the screen %.2f, moves with the scenery %.2f (%u scored), "
                      "holds %.0f%% of the confirmed HUD (%.0f%% of it beyond, %u frames compared)%s",
                      out.empty() ? "" : " | ", cand, sc.frames, sc.frames ? 100.0 * sc.area / sc.frames : 0.0,
                      sc.same_max > 0 ? sc.same_min / sc.same_max : 0.0, sc.world_max > 0 ? sc.world_min / sc.world_max : 0.0, sc.scored,
                      sc.hud_tiles > 0 ? 100.0 * sc.covered / sc.hud_tiles : 0.0, 100.0 * fw::hudlearn::Rules::tightness(sc), sc.ref_frames,
                      holds ? "" : by_ref ? " - holds too little of it" : " - waiting for the detection");
        out += item;
    }
    return out;
}

bool Renderer::picture_motion() {
    if (!private_[kPDepth].texture || !private_[kPBackbuffer].texture) return false;
    return estimate_motion(private_[kPBackbuffer].format, false) > 0;
}

IngestedSource Renderer::ingest(const Shared& shared, int slot, const std::function<void(const IngestedSource&)>& after_depth) {
    ++intake_seq_;  // (a game frame: its probe and its HUD detection paired by this - see drain_probes)
    IngestedSource out;
    const auto& m = shared.slots[slot];
    const auto& bb = m.tex[kBackbuffer];
    if (!bb.valid || !fence_game_) return out;
    ID3D12Resource* sources[kTexCount]{};
    for (int k : {kBackbuffer, kHudless, kUi, kDepth, kMotion, kScene, kHudProbe, kMotionProbe, kViewmodel})
        if (m.tex[k].valid) sources[k] = shared_texture(slot, k, m.tex[k].generation);
    const int made = std::min<int>(int(m.generated), kMaxGenerated);
    for (int i = 0; take_generated_ && i < made; ++i)
        if (m.tex[kGen0 + i].valid) sources[kGen0 + i] = shared_texture(slot, kGen0 + i, m.tex[kGen0 + i].generation);
    if (!sources[kBackbuffer]) return out;
    {  // (the textures every frame is written into made first: one that could not be - the GPU's memory full - leaves this frame out,
       // the last one stays shown. Found missing halfway, its barriers and passes went to a texture that was not there)
        const DXGI_FORMAT c0 = colour_format(static_cast<DXGI_FORMAT>(bb.format));
        const auto& d0 = m.tex[kDepth];
        if (!ensure_private(kPBackbuffer, bb.width, bb.height, c0) || !ensure_private(kPOutput, bb.width, bb.height, c0) ||
            (sources[kDepth] && (!ensure_private(kPDepth, d0.width, d0.height, DXGI_FORMAT_R32_FLOAT) ||
                                 !ensure_private(kPMotion, d0.width, d0.height, DXGI_FORMAT_R16G16_FLOAT)))) {
            ++intakes_unallocated_;
            return out;
        }
    }
    pending_game_wait_ = std::max(pending_game_wait_, m.fence_value);

    // Shared textures live in COMMON between the two devices' queues.
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    for (auto* r : sources)
        if (r) { barriers.push_back(transition_barrier(r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)); reading_.push_back(r); }
    list_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    mark_stage();  // shared textures made readable

    const DXGI_FORMAT colour = colour_format(static_cast<DXGI_FORMAT>(bb.format));
    // The game's picture (and the copy of the previous one the HUD detection compares it with).
    // The HUD-less picture, once a frame: taken before the motion estimate where there is one, which then reads it - with no HUD in it
    // a still subtitle or crosshair does not vote for no motion over the scenery moving behind it
    bool hudless_taken = false, hudless_tried = false;
    auto take_hudless = [&]() {
        if (hudless_tried) return hudless_taken;
        hudless_tried = true;
        const auto& h = m.tex[kHudless];
        if (sources[kHudless] && h.width == bb.width && h.height == bb.height &&
            ensure_private(kPHudless, bb.width, bb.height, colour_format(static_cast<DXGI_FORMAT>(h.format)))) {
            convert(sources[kHudless], static_cast<DXGI_FORMAT>(h.format), slot, kHudless, kPHudless, bb.width, bb.height);
            hudless_taken = true;
        }
        return hudless_taken;
    };
    bool colour_taken = false;  // (once: the estimate takes it first, and may then fail - see estimate_motion's -1)
    auto take_colour = [&]() {
    if (colour_taken) return;
    colour_taken = true;
    ensure_private(kPBackbuffer, bb.width, bb.height, colour);
    ensure_private(kPOutput, bb.width, bb.height, colour);  // the warped frame: the same values as the game's
    if (keep_previous_ && ingested_) {
        const PrivateId from = last_had_hudless_ ? kPHudless : kPBackbuffer;
        if (private_[from].texture && ensure_private(kPPrevious, private_[from].width, private_[from].height, private_[from].format)) {
            bool can_rotate = false;
            if (from == kPBackbuffer) {
                // convert() unconditionally overwrites every pixel of kPBackbuffer immediately below.
                can_rotate = private_[kPBackbuffer].width == bb.width && private_[kPBackbuffer].height == bb.height &&
                             private_[kPBackbuffer].format == colour;
            } else if (from == kPHudless) {
                // Rotate kPHudless only when take_hudless() is guaranteed to overwrite every pixel of kPHudless
                // with matching dimensions and format before any consumer reads it.
                const auto& h = m.tex[kHudless];
                can_rotate = sources[kHudless] != nullptr && h.width == bb.width && h.height == bb.height &&
                             private_[kPHudless].width == bb.width && private_[kPHudless].height == bb.height &&
                             private_[kPHudless].format == colour_format(static_cast<DXGI_FORMAT>(h.format));
            }
            if (!can_rotate || !rotate_previous_colour(from)) {
                transition(private_[from], D3D12_RESOURCE_STATE_COPY_SOURCE);
                transition(private_[kPPrevious], D3D12_RESOURCE_STATE_COPY_DEST);
                list_->CopyResource(private_[kPPrevious].texture.Get(), private_[from].texture.Get());
                transition(private_[from], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                transition(private_[kPPrevious], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                ++previous_colour_copies_;
            }
            previous_valid_ = true;
            previous_from_hudless_ = last_had_hudless_;
        }
    }
    convert(sources[kBackbuffer], static_cast<DXGI_FORMAT>(bb.format), slot, kBackbuffer, kPBackbuffer, bb.width, bb.height);
    };

    const auto& dp = m.tex[kDepth];
    // Depth without motion vectors, and no camera from the game (ReShade's depth, no DLSS or FSR): the
    // motion is estimated from the picture, which is then taken first.
    const bool estimate = sources[kDepth] && !sources[kMotion] && m.camera.estimated != 0;
    own_motion_ = false;
    partial_motion_ = false;
    // (the coverage of the game's HUD layer, as the add-on hands it over, stays one channel: 8 MB at 4K instead of 64. Before
    // the motion estimate, which leaves out what it covers - see fl_under_hud)
    const auto& ui = m.tex[kUi];
    // (a coverage alone kept one channel, a colour layer in 8 bits as it comes - the add-on's - else half floats)
    const DXGI_FORMAT ui_source = static_cast<DXGI_FORMAT>(ui.format);
    const DXGI_FORMAT ui_format = ui_source == DXGI_FORMAT_R8_UNORM ? DXGI_FORMAT_R8_UNORM
                                  : ui_source == DXGI_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
    // (set_ui_tag_hdr_skip, on by default since 2026-11-29: an 8-bit UI layer on an HDR picture - RE Requiem with DLSS frame generation in HDR tags
    // its UI in SDR values (white 0.72 stored) while it lays it at 0.54 in PQ: laid as stored, the menu came out far too bright,
    // capture 5. With a HUD-less picture beside it the layer is taken from that one and the frame instead - cs_hudless_ui,
    // exact in the frame's own encoding)
    const DXGI_FORMAT bb_srv = srv_format(static_cast<DXGI_FORMAT>(bb.format)), ui_srv = srv_format(ui_source);
    const bool hdr_picture = bb_srv == DXGI_FORMAT_R10G10B10A2_UNORM || bb_srv == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool ui_8bit = ui_srv == DXGI_FORMAT_R8G8B8A8_UNORM || ui_srv == DXGI_FORMAT_B8G8R8A8_UNORM;
    const bool hudless_beside = sources[kHudless] && m.tex[kHudless].width == bb.width && m.tex[kHudless].height == bb.height;
    const bool ui_skipped = ui_tag_hdr_skip_ && hdr_picture && ui_8bit && hudless_beside;
    if (sources[kUi] && !ui_skipped && ui.width == bb.width && ui.height == bb.height && ensure_private(kPUi, bb.width, bb.height, ui_format)) {
        convert(sources[kUi], static_cast<DXGI_FORMAT>(ui.format), slot, kUi, kPUi, bb.width, bb.height);
        out.has_ui = true;
    }
    flow_ui_ = out.has_ui && !(sources[kHudless] && m.tex[kHudless].width == bb.width && m.tex[kHudless].height == bb.height);  // (with a HUD-less picture the estimate reads that one: no HUD in it - see take_hudless)
    flow_ui_masked_ = false;
    if (sources[kDepth]) {
        ensure_private(kPDepth, dp.width, dp.height, DXGI_FORMAT_R32_FLOAT);
        ensure_private(kPMotion, dp.width, dp.height, DXGI_FORMAT_R16G16_FLOAT);
        convert(sources[kDepth], static_cast<DXGI_FORMAT>(dp.format), slot, kDepth, kPDepth, dp.width, dp.height);
        const auto& mv = m.tex[kMotion];
        motion_channels_ = m.motion_channels;
        if (sources[kMotion] && shared.motion_partial && ensure_private(kPMotionGame, dp.width, dp.height, DXGI_FORMAT_R16G16_FLOAT)) {
            // The game's vectors only on what moves on its own (motion_search.hpp): the rest, the scenery, from the picture - XPAR's own estimate, as
            // for a game without any. (Its TAA takes the scenery's motion from depth and its camera)
            convert(sources[kMotion], static_cast<DXGI_FORMAT>(mv.format), slot, kMotion, kPMotionGame, dp.width, dp.height, mv.width, mv.height);
            take_colour();
            const PartialMotion game{{shared.motion_clear_x, shared.motion_clear_y}, {shared.motion_scale_x, shared.motion_scale_y}};
            const bool clean = take_hudless();
            if (estimate_motion(clean ? private_[kPHudless].format : colour, true, &game, clean ? kPHudless : kPBackbuffer) >= 0) {
                out.has_motion = true;
                own_motion_ = true;  // (its confidence: what XPAR's own is trusted on, and what the game drew)
                partial_motion_ = true;
                partial_clear_[0] = shared.motion_clear_x; partial_clear_[1] = shared.motion_clear_y;
                last_depth_rect_ = {dp.ext_x, dp.ext_y, dp.ext_w, dp.ext_h};
            }
        } else if (sources[kMotion]) {
            // (motion vectors at another resolution than the depth - output resolution: sampled at the matching
            // positions over the depth's grid, not cropped to its corner)
            if (mv.width != dp.width || mv.height != dp.height)
                convert(sources[kMotion], static_cast<DXGI_FORMAT>(mv.format), slot, kMotion, kPMotion, dp.width, dp.height, mv.width, mv.height);
            else
                convert(sources[kMotion], static_cast<DXGI_FORMAT>(mv.format), slot, kMotion, kPMotion,
                        std::min(mv.width, dp.width), std::min(mv.height, dp.height));
            out.has_motion = true;
        } else if (shared.motion_found) {
            // (found, and not drawn this frame - a menu, a pause: no motion, as the game's own would say, not back to the estimate and everything
            // learned for it: each pause switched the source there and back)
            motion_channels_ = kNoMotion;
            convert(sources[kBackbuffer], static_cast<DXGI_FORMAT>(bb.format), slot, kMotion, kPMotion, dp.width, dp.height);
            out.has_motion = true;
        } else if (estimate) {
            take_colour();
            // (-1: its textures could not be made, nothing written - the frame without motion, not with what was there before)
            const bool clean = take_hudless();
            if (estimate_motion(clean ? private_[kPHudless].format : colour, true, nullptr, clean ? kPHudless : kPBackbuffer) >= 0) {
                out.has_motion = true;
                out.motion_estimated = true;
                own_motion_ = true;
                last_depth_rect_ = {dp.ext_x, dp.ext_y, dp.ext_w, dp.ext_h};
            }
        }
        out.depth_rect = {dp.ext_x, dp.ext_y, dp.ext_w, dp.ext_h};
        out.has_depth = true;
        out.has_viewmodel = take_viewmodel(m, sources[kViewmodel], slot, out.depth_rect, bb.width, bb.height);
        // (the motion search's candidate, over the depth's grid as the motion: every channel kept - see cs_sample)
        const auto& mp = m.tex[kMotionProbe];
        if (sources[kMotionProbe] && m.motion_candidate && ensure_private(kPMotionProbe, dp.width, dp.height, DXGI_FORMAT_R16G16B16A16_FLOAT)) {
            convert(sources[kMotionProbe], static_cast<DXGI_FORMAT>(mp.format), slot, kMotionProbe, kPMotionProbe, dp.width, dp.height, mp.width, mp.height);
            out.motion_candidate = m.motion_candidate;
        }
    }
    // Depth and motion vectors are recorded first: a caller that needs them on the CPU (camera
    // estimation) can flush here and wait for this small amount of work, before the 4K colour work.
    if (after_depth) after_depth(out);
    mark_stage();

    out.color_w = bb.width; out.color_h = bb.height;
    out.color_rect = {0, 0, bb.width, bb.height};
    take_colour();

    // The HUD-less picture in its own format where that holds its values exactly (colour_format: 8-bit, 10-bit HDR10, R11G11B10
    // as they are; half-float - scRGB - as it is): only its colour is read (cs_hudless_*, the warp, cs_gen_unui, the
    // history). Half-float for every game before 2026-10-20: 64 MB at 4K for an 8-bit picture.
    if (take_hudless()) out.has_hudless = true;
    // A HUD-less picture without a UI layer: the layer taken from the two (see cs_hudless_ui) - split as a game that sends both
    // A UI layer with its colour and no HUD-less picture: the scenery under it taken out of the frame (cs_layer_unblend), into
    // the HUD-less picture's texture - not reported as one (the HUD stays the layer's, held where it lets too little through)
    // (in the picture's own format where that is 8 or 10 bits: the scenery comes out within range there - cs_layer_unblend's
    // saturate - and in the picture's encoding, so it loses only its rounding, laid back under the layer within a step of
    // the half-float result; half the memory at 4K, 32 MB for the set and as much for the shown one. Half floats for scRGB
    // and the rest)
    const DXGI_FORMAT bf = private_[kPBackbuffer].format;
    const DXGI_FORMAT scene_format = bf == DXGI_FORMAT_R8G8B8A8_UNORM || bf == DXGI_FORMAT_R10G10B10A2_UNORM ? bf : DXGI_FORMAT_R16G16B16A16_FLOAT;  // (colour_format's)
    if (out.has_ui && !out.has_hudless && private_[kPUi].format != DXGI_FORMAT_R8_UNORM && private_[kPBackbuffer].texture &&
        ensure_private(kPHudless, bb.width, bb.height, scene_format)) {
        XConstants u{};
        u.out_size[0] = bb.width; u.out_size[1] = bb.height;
        u.flags = (blend_linear_ ? 1u : 0u) | (layer_linear_ ? 2u : 0u) | (unblend_exact_ ? 4u : 0u);
        for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(kXUnblendSrv + i, kPUi);
        set_x_srv(kXUnblendSrv + 0, kPBackbuffer);
        set_x_uav(kXUnblendUav + 0, kPHudless);
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 8; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device_->CreateUnorderedAccessView(seam_counts_.Get(), nullptr, &raw, cpu(kXUnblendUav + 1));
        D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = seam_counts_.Get();
        const bool sum = !seam_pending_[frame_index_];
        if (sum) {
            x_dispatch(cs_layer_seam_clear_.Get(), &u, kXUnblendSrv, kXUnblendUav, 1, 1);
            list_->ResourceBarrier(1, &counts);
        }
        transition(private_[kPHudless], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(cs_layer_unblend_.Get(), &u, kXUnblendSrv, kXUnblendUav, (bb.width + 7) / 8, (bb.height + 7) / 8);
        transition(private_[kPHudless], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (sum) {
            auto to_copy = transition_barrier(seam_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list_->ResourceBarrier(1, &to_copy);
            list_->CopyBufferRegion(seam_readback_.Get(), UINT64(frame_index_) * 32, seam_counts_.Get(), 0, 32);
            std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
            list_->ResourceBarrier(1, &to_copy);
            seam_pending_[frame_index_] = true;
        }
        out.scene_derived = layer_fits_;  // (measured above in any case - see layer_fits_)
    }
    // (its coverage kept from the frame before - cs_hudless_ui's flag 1 - only when that one made it, at this size)
    // (in 8 bits when the picture is kept in 8 bits - SDR: its colour, premultiplied, is at most the frame's own value, and
    // laid back over the HUD-less picture it is the frame again within a step of it - half the memory and the warp's reads.
    // HDR - 10-bit PQ, scRGB - in half floats)
    const DXGI_FORMAT synth_format = private_[kPBackbuffer].format == DXGI_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM
                                                                                                             : DXGI_FORMAT_R16G16B16A16_FLOAT;
    const Private& ui_prev = private_[kPUi];
    const bool ui_before = ui_synth_last_ && ui_prev.texture && ui_prev.width == bb.width && ui_prev.height == bb.height &&
                           ui_prev.format == synth_format;
    ui_synth_last_ = false;
    if (out.has_hudless && !out.has_ui && ui_from_hudless_ && private_[kPBackbuffer].texture &&
        ensure_private(kPUi, bb.width, bb.height, synth_format)) {
        XConstants h{};
        h.out_size[0] = bb.width; h.out_size[1] = bb.height;
        // (flag 8: the HUD-less picture in R11G11B10_FLOAT - Cyberpunk in HDR, dev/PLAN_hdr_hudless.md: differences within its
        // rounding are none - see cs_hudless_ui)
        const bool hudless_float = static_cast<DXGI_FORMAT>(m.tex[kHudless].format) == DXGI_FORMAT_R11G11B10_FLOAT;
        h.flags = (ui_before ? 1u : 0u) | (hud_keep_check_ ? 2u : 0u) | (hudless_float ? 8u : 0u);
        D3D12_UNORDERED_ACCESS_VIEW_DESC raw{};
        raw.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; raw.Format = DXGI_FORMAT_R32_TYPELESS;
        raw.Buffer.NumElements = 12; raw.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        for (UINT i = 0; i < kXSrvCount; ++i) { set_x_srv(kXHudUiSrv + i, kPHudless); set_x_srv(kXHudKeepSrv + i, kPHudless); }
        set_x_srv(kXHudUiSrv + 0, kPBackbuffer); set_x_srv(kXHudKeepSrv + 0, kPBackbuffer);
        set_x_srv(kXHudKeepSrv + 2, kPUi);
        set_x_uav(kXHudUiUav + 0, kPUi); set_x_uav(kXHudKeepUav + 0, kPHudless);
        device_->CreateUnorderedAccessView(marking_counts_.Get(), nullptr, &raw, cpu(kXHudUiUav + 1));
        device_->CreateUnorderedAccessView(marking_counts_.Get(), nullptr, &raw, cpu(kXHudKeepUav + 1));
        D3D12_RESOURCE_BARRIER counts{}; counts.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; counts.UAV.pResource = marking_counts_.Get();
        h.threshold = 3.0f / 255.0f;  // (the count: as cs_hudless_score's)
        x_dispatch(cs_hudless_clear_.Get(), &h, kXHudUiSrv, kXHudUiUav, 1, 1);
        list_->ResourceBarrier(1, &counts);
        x_dispatch(cs_hudless_count_.Get(), &h, kXHudUiSrv, kXHudUiUav, (bb.width + 7) / 8, (bb.height + 7) / 8);
        list_->ResourceBarrier(1, &counts);
        x_dispatch(cs_hudless_trust_.Get(), &h, kXHudUiSrv, kXHudUiUav, 1, 1);
        list_->ResourceBarrier(1, &counts);
        h.threshold = 1.5f / 255.0f;
        transition(private_[kPUi], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(cs_hudless_ui_.Get(), &h, kXHudUiSrv, kXHudUiUav, (bb.width + 7) / 8, (bb.height + 7) / 8);
        transition(private_[kPUi], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition(private_[kPHudless], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        x_dispatch(cs_hudless_keep_.Get(), &h, kXHudKeepSrv, kXHudKeepUav, (bb.width + 7) / 8, (bb.height + 7) / 8);
        transition(private_[kPHudless], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        out.has_ui = true;
        out.ui_from_hudless = true;
        if (!marking_pending_[frame_index_]) {  // (only to tell: the log)
            auto to_copy = transition_barrier(marking_counts_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list_->ResourceBarrier(1, &to_copy);
            list_->CopyBufferRegion(marking_readback_.Get(), UINT64(frame_index_) * 16, marking_counts_.Get(), 28, 16);
            std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
            list_->ResourceBarrier(1, &to_copy);
            marking_pending_[frame_index_] = true;
        }
        ui_synth_last_ = true;
    }
    const auto& pb = m.tex[kHudProbe];
    if (sources[kHudProbe] && m.hud_candidate && pb.width == bb.width && pb.height == bb.height &&
        ensure_private(kPProbe, bb.width, bb.height, DXGI_FORMAT_R8_UNORM)) {
        convert(sources[kHudProbe], static_cast<DXGI_FORMAT>(pb.format), slot, kHudProbe, kPProbe, bb.width, bb.height);
        out.has_probe = true;
        out.hud_candidate = m.hud_candidate;
    }
    out.hud_learned = out.has_ui ? m.hud_learned : 0;
    const auto& sc = m.tex[kScene];
    if (sources[kScene] && sc.width == bb.width && sc.height == bb.height &&
        ensure_private(kPScene, bb.width, bb.height, colour_format(static_cast<DXGI_FORMAT>(sc.format)))) {
        convert(sources[kScene], static_cast<DXGI_FORMAT>(sc.format), slot, kScene, kPScene, bb.width, bb.height);
        out.has_scene = true;
        scene_idle_ = 0;
    } else if (++scene_idle_ == 300) {
        // (the upscaler's output no longer comes - the add-on leaves it out while the game hands its HUD over: released
        // once the GPU is past it, no waiting)
        retire(kPScene);
        for (int s = 0; s < kSlots; ++s) {  // (and the add-on's slot textures it had open: theirs are released too)
            retire_texture(shared_[s][kScene].resource);
            shared_[s][kScene] = SharedTex{};
            srv_resource_[kSrcSrv + s * kTexCount + kScene] = nullptr;
        }
    }
    // The pictures the game's frame generation made before this frame, in order.
    out.per_frame = int(m.per_frame);
    generated_ready_ = generated_filled_ = false;
    for (int k = std::max<int>(int(m.per_frame), 1); m.per_frame && k < kMaxGenerated; ++k) retire(static_cast<PrivateId>(kPGen0 + k));  // (4x before, 2x now)
    for (int k = 0; k < made; ++k) {
        const int i = k;
        if (!sources[kGen0 + i]) break;
        const auto& g = m.tex[kGen0 + i];
        const auto id = static_cast<PrivateId>(kPGen0 + k);
        if (g.width != bb.width || g.height != bb.height || !ensure_private(id, bb.width, bb.height, colour_format(static_cast<DXGI_FORMAT>(g.format)))) break;
        convert(sources[kGen0 + i], static_cast<DXGI_FORMAT>(g.format), slot, kGen0 + i, id, bb.width, bb.height);
        out.gen_index[k] = int(m.gen_index[i]);
        out.generated = k + 1;
    }
    ingested_ = true;
    last_had_hudless_ = out.has_hudless;
    mark_stage();
    barriers.clear();
    for (auto* r : reading_) barriers.push_back(transition_barrier(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON));
    list_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    reading_.clear();
    out.valid = true;
    return out;
}

LatewarpInputs Renderer::latewarp_inputs(const IngestedSource& src, bool use_ui_tags, bool for_latewarp) {
    LatewarpInputs in;
    const bool split = use_ui_tags && src.has_hudless && src.has_ui;
    in.backbuffer = private_[kPBackbuffer].texture.Get();
    in.hudless = split ? private_[kPHudless].texture.Get() : in.backbuffer;
    // Latewarp always takes a UI layer: an empty one (zero-initialised, 8-bit, screen size) for games without - only
    // while Latewarp is the engine (32 MB at 4K).
    if (for_latewarp && !split && private_[kPBackbuffer].texture)
        ensure_private(kPZeroUi, private_[kPBackbuffer].width, private_[kPBackbuffer].height, DXGI_FORMAT_R8G8B8A8_UNORM);
    else if (!for_latewarp && private_[kPZeroUi].texture) {
        retire(kPZeroUi);
    }
    in.ui = split ? private_[kPUi].texture.Get() : private_[kPZeroUi].texture.Get();
    in.depth = private_[kPDepth].texture.Get();
    in.motion = private_[kPMotion].texture.Get();
    in.output = private_[kPOutput].texture.Get();
    in.color_rect = src.color_rect;
    in.depth_rect = src.depth_rect;
    if (for_latewarp) {
        if (in.backbuffer) transition(private_[kPBackbuffer], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (split && private_[kPHudless].texture) transition(private_[kPHudless], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (split && private_[kPUi].texture) transition(private_[kPUi], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        else if (!split && private_[kPZeroUi].texture) transition(private_[kPZeroUi], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (in.depth) transition(private_[kPDepth], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (in.motion) transition(private_[kPMotion], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (src.has_viewmodel && private_[kPVmCover].texture) transition(private_[kPVmCover], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    if (in.output) transition(private_[kPOutput], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return in;
}

double Renderer::fill_megabytes(const IngestedSource& src) const {
    const Private &p = private_[kPHudless], &z = private_[kPDepth];
    if (!src.valid || !src.has_hudless || !src.has_depth || !p.texture || !z.texture) return 0;
    return FillRule::megabytes(p.width, p.height, p.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4, p.format == DXGI_FORMAT_R8G8B8A8_UNORM ? 4 : 8, z.width, z.height);
}
bool Renderer::fill_behind_hands(const IngestedSource& src, const float clip_to_prev_clip[16], bool depth_inverted, bool cut, bool tight) {
    filled_ = false;
    // (a frame without the exact mask shows the hands in the picture themselves: nothing of it may be remembered as scenery)
    if (!src.valid || !src.has_viewmodel || !src.has_hudless || !src.has_ui || !src.has_depth || !viewmodel_cover_mask(src)) {
        fill_.forget();
        return false;
    }
    for (const PrivateId id : {kPHudless, kPBackbuffer, kPUi, kPDepth, kPVmCover}) transition(private_[id], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    FillBehind::Frame f;
    f.hudless = private_[kPHudless].texture.Get(); f.frame = private_[kPBackbuffer].texture.Get(); f.ui = private_[kPUi].texture.Get();
    f.own_layer = !src.ui_from_hudless;
    f.tight = tight;
    f.depth = private_[kPDepth].texture.Get(); f.cover = private_[kPVmCover].texture.Get();
    const Rect2& r = src.depth_rect;
    const std::uint32_t rect[4] = {r.x, r.y, r.w, r.h};
    std::memcpy(f.depth_rect, rect, sizeof(rect));
    std::memcpy(f.clip_to_prev, clip_to_prev_clip, sizeof(f.clip_to_prev));
    f.depth_inverted = depth_inverted;
    f.cut = cut;
    filled_ = fill_.run(device_.Get(), list_.Get(), f, [](const char* entry, std::string& error) { return compile(entry, "cs_5_1", error, FillBehind::shaders()); },
                        [this](ComPtr<ID3D12Resource>& t) { retire_texture(t); });
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);  // (it has its own)
    return filled_;
}
bool Renderer::use_filled(const IngestedSource& src, LatewarpInputs& in) const {
    if (!filled_ || !src.has_viewmodel || !in.no_warp_mask || in.no_warp_mask != private_[kPVmCover].texture.Get() || in.ui != private_[kPUi].texture.Get()) return false;
    in.hudless = fill_.hudless(); in.ui = fill_.ui(); in.depth = fill_.depth();
    in.no_warp_mask = fill_.unseen();
    in.ui_premultiplied = true;
    return true;
}
bool Renderer::prepare_generated(const IngestedSource& src, const float clip_to_prev_clip[16], float scale_x, float scale_y, bool depth_inverted, bool fill, bool tight, int k, bool after) {
    generated_ready_ = generated_filled_ = false;
    generated_k_ = k;
    const auto picture = static_cast<PrivateId>(kPGen0 + k);
    if (!src.valid || k < 0 || k >= src.generated || src.per_frame < 1 || !src.has_hudless || !src.has_ui || !src.has_depth || !src.has_motion || !private_[picture].texture) return false;
    for (const PrivateId id : {picture, kPHudless, kPUi, kPDepth, kPMotion}) transition(private_[id], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (viewmodel_cover_mask(src)) transition(private_[kPVmCover], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    GeneratedPicture::Frame f;
    f.picture = private_[picture].texture.Get(); f.hudless = private_[kPHudless].texture.Get(); f.ui = private_[kPUi].texture.Get();
    f.depth = private_[kPDepth].texture.Get(); f.motion = private_[kPMotion].texture.Get(); f.cover = viewmodel_cover_mask(src);
    const Rect2& r = src.depth_rect;
    const std::uint32_t rect[4] = {r.x, r.y, r.w, r.h};
    std::memcpy(f.depth_rect, rect, sizeof(rect));
    f.motion_scale[0] = scale_x; f.motion_scale[1] = scale_y;
    f.back = src.generated_back(k);
    f.depth_inverted = depth_inverted;
    const auto go = [this](ComPtr<ID3D12Resource>& t) { retire_texture(t); };
    generated_ready_ = generated_.run(device_.Get(), list_.Get(), f, [](const char* entry, std::string& error) { return compile(entry, "cs_5_1", error, GeneratedPicture::shaders()); }, go);
    // (its step to the frame before: the frame's own less the part back to it - the blend is the camera in between, see units.py in E070's run)
    const M4 step = m4_from(clip_to_prev_clip);
    M4 to_made{}, from_made{};
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) to_made[i][j] = (i == j ? 1.0 - f.back : 0.0) + f.back * step[i][j];
    if (generated_ready_ && fill && generated_.cover() && invert(to_made, from_made)) {
        float back[16];
        for (int i = 0; i < 4; ++i) {
            const auto row = mul(from_made[i], step);
            for (int j = 0; j < 4; ++j) back[i * 4 + j] = float(after ? from_made[i][j] : row[j]);  // (what is remembered: the frame before - or this one already)
        }
        FillBehind::Frame b;
        b.hudless = generated_.hudless(); b.frame = f.picture; b.ui = f.ui;
        b.own_layer = !src.ui_from_hudless;
        b.tight = tight;
        b.depth = generated_.depth(); b.cover = generated_.cover();
        std::memcpy(b.depth_rect, rect, sizeof(rect));
        std::memcpy(b.clip_to_prev, back, sizeof(b.clip_to_prev));
        b.depth_inverted = depth_inverted;
        generated_filled_ = fill_.run(device_.Get(), list_.Get(), b, [](const char* entry, std::string& error) { return compile(entry, "cs_5_1", error, FillBehind::shaders()); }, go, true);
    }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);  // (they have their own)
    return generated_ready_;
}
void Renderer::use_generated(LatewarpInputs& in) const {
    in.backbuffer = private_[kPGen0 + generated_k_].texture.Get();
    in.hudless = generated_.hudless();
    in.depth = generated_.depth();
}
bool Renderer::use_generated_filled(LatewarpInputs& in) const {
    if (!generated_filled_ || !in.no_warp_mask || in.no_warp_mask != generated_.cover() || in.ui != private_[kPUi].texture.Get()) return false;
    in.hudless = fill_.hudless(true); in.ui = fill_.ui(true); in.depth = fill_.depth(true);
    in.no_warp_mask = fill_.unseen(true);
    in.ui_premultiplied = true;
    return true;
}
void Renderer::release_filled() {
    filled_ = generated_filled_ = false;
    if (fill_.allocated()) fill_.release([this](ComPtr<ID3D12Resource>& t) { retire_texture(t); });
}

void Renderer::submit_work(bool continuation) {
    if (timestamps_) {
        list_->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 2 + 1);
        list_->ResolveQueryData(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 2, 2, readback_.Get(), frame_index_ * 16);
    }
    if (stages_marked_ == 3) {
        list_->ResolveQueryData(stage_stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 3, 3, stage_readback_.Get(), frame_index_ * 24);
        stage_valid_[frame_index_] = true;
    }
    execute();
    signal();
    intake_slot_[frame_index_] = true;
    continuation_slot_[frame_index_] = continuation;
}

void Renderer::skip_frame() {
    intake_slot_[frame_index_] = false;
    skipped_slot_[frame_index_] = true;
    execute();
    signal();
}

void Renderer::finish_frame(bool warped, int marker, bool newest) {
    intake_slot_[frame_index_] = false;
    ComPtr<ID3D12Resource> back;
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    swapchain_->GetBuffer(index, IID_PPV_ARGS(&back));
    const auto to_rt = transition_barrier(back.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list_->ResourceBarrier(1, &to_rt);
    auto rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart(); rtv.ptr += SIZE_T(index) * rtv_size_;
    const PrivateId source = warped ? kPOutput : kPBackbuffer;
    if (private_[source].texture) {
        transition(private_[source], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
        list_->SetDescriptorHeaps(1, heaps);  // NGX may have bound its own heap
        list_->SetPipelineState(blit_.Get());
        list_->SetGraphicsRootSignature(root_.Get());
        std::uint32_t constants[4] = {width_, height_, static_cast<std::uint32_t>(marker), static_cast<std::uint32_t>(present_counter_++)};
        list_->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
        list_->SetGraphicsRootDescriptorTable(1, table(kPrivSrv + source, 1));
        const D3D12_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
        const D3D12_RECT sr{0, 0, LONG(width_), LONG(height_)};
        list_->RSSetViewports(1, &vp);
        list_->RSSetScissorRects(1, &sr);
        list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list_->DrawInstanced(3, 1, 0, 0);
        // The frame counter (see set_fps_counter): the same pass again, its counter bits on, only over the counter's own
        // rectangle (the scissor) - the full-screen draw above never draws it (its bits off: one bit test a pixel), the
        // counter's pixels are drawn twice. Its place as the shader works it out (fps_counter): 48 (72 with the frame
        // generation row) x (9 rows - 1) units of height / 2160 px times its size, 6 units from the corner. Bits 7-8 how
        // bright its text is: 1 HDR10 PQ, 2 scRGB, 0 SDR.
        fps_word_drawn_ = fps_word_;
        fps_extra_drawn_ = fps_extra_;
        fps_extra2_drawn_ = fps_extra2_;
        if (fps_word_) {
            const LONG rows = 2 + LONG(fps_extra2_ & 1u) + ((fps_extra_ & 4u) ? 2 : 0);
            const LONG unit = LONG(std::max(1u, height_ / 2160u) * ((fps_extra_ & 3u) + 1u)), bw = ((fps_extra2_ & 1u) ? 72 : 48) * unit,
                       bh = (rows * 9 - 1) * unit, m = 6 * unit;
            const std::uint32_t corner = (fps_word_ >> 4) & 7u;
            const LONG x = (corner == 2 || corner == 4) ? LONG(width_) - m - bw : m, y = corner >= 3 ? LONG(height_) - m - bh : m;
            const D3D12_RECT box{std::max(0L, x), std::max(0L, y), std::min(LONG(width_), x + bw), std::min(LONG(height_), y + bh)};
            if (box.right > box.left && box.bottom > box.top) {
                constants[2] |= fps_word_ | ((color_space_ == 12 ? 1u : color_space_ == 1 ? 2u : 0u) << 7);
                const std::uint32_t extra[2] = {fps_extra_, fps_extra2_};
                list_->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
                list_->SetGraphicsRoot32BitConstants(0, 2, extra, 4);
                list_->RSSetScissorRects(1, &box);
                list_->DrawInstanced(3, 1, 0, 0);
            }
        }
        transition(private_[source], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else {
        const float black[4] = {0, 0, 0, 1};
        list_->ClearRenderTargetView(rtv, black, 0, nullptr);
    }
    // (development, TestBench: the picture as presented copied for the test game's scorer - set_bench_copy)
    ID3D12Fence* const bench_fence = bench_dest_ ? bench_fence_ : nullptr;
    const UINT64 bench_value = bench_value_;
    if (bench_dest_) {
        const D3D12_RESOURCE_BARRIER to_copy[2] = {transition_barrier(back.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
                                                   transition_barrier(bench_dest_, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
        list_->ResourceBarrier(2, to_copy);
        list_->CopyResource(bench_dest_, back.Get());
        const D3D12_RESOURCE_BARRIER back_again[2] = {transition_barrier(back.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT),
                                                      transition_barrier(bench_dest_, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON)};
        list_->ResourceBarrier(2, back_again);
        bench_dest_ = nullptr;
    } else {
        const auto to_present = transition_barrier(back.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        list_->ResourceBarrier(1, &to_present);
    }
    if (timestamps_) {
        list_->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 2 + 1);
        list_->ResolveQueryData(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame_index_ * 2, 2, readback_.Get(), frame_index_ * 16);
    }
    // The game's ReShade effects (output_effects.hpp): its own work for the picture first - on the queue before this list, so what it
    // draws on the back buffer (its splash) is covered by the final pass - then the effects on the finished picture.
    if (fx_) fx_->before_final_pass();
    execute();
    if (bench_fence) queue_->Signal(bench_fence, bench_value);
    if (fx_) fx_->after_final_pass(back.Get(), index, swap_format_);
    {
        LARGE_INTEGER q; QueryPerformanceCounter(&q);
        submit_qpc_[frame_index_] = q.QuadPart;
        last_submit_qpc_ = q.QuadPart;
    }
    {
        LARGE_INTEGER a, b, f;
        QueryPerformanceCounter(&a);
        g_present_entered.store(a.QuadPart ? a.QuadPart : 1, std::memory_order_relaxed);
        swapchain_->Present(newest ? 0 : 1, 0);
        g_present_entered.store(0, std::memory_order_relaxed);
        QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
        last_present_call_ms_ = float(double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart));
    }
    {
        DXGI_FRAME_STATISTICS st{};
        present_stats_.hr = swapchain_->GetFrameStatistics(&st);
        swapchain_->GetLastPresentCount(&present_stats_.last_present_count);
        present_stats_.present_count = st.PresentCount; present_stats_.present_refresh = st.PresentRefreshCount;
        present_stats_.sync_refresh = st.SyncRefreshCount; present_stats_.sync_qpc = st.SyncQPCTime.QuadPart;
        static int recalibrate = 0;
        if (++recalibrate % 240 == 0) queue_->GetClockCalibration(&calib_gpu_, &calib_cpu_);
    }
    signal();
}

void Renderer::stash_source(int set, bool hudless) {
    static const PrivateId kFrom[] = {kPBackbuffer, kPDepth, kPMotion, kPHudless};
    static const PrivateId kTo[2][4] = {{kPStashColor, kPStashDepth, kPStashMotion, kPStashHudless},
                                        {kPStash2Color, kPStash2Depth, kPStash2Motion, kPStash2Hudless}};
    const PrivateId* to_set = kTo[set ? 1 : 0];
    wait_idle();
    for (int i = 0; i < 4; ++i) {
        const auto& from = private_[kFrom[i]];
        if (from.texture && (i < 3 || hudless)) ensure_private(to_set[i], from.width, from.height, from.format);
        else private_[to_set[i]] = Private{};
    }
    reset_allocator(fence_value_);
    list_->Reset(allocators_[frame_index_].Get(), nullptr);
    for (int i = 0; i < 4; ++i) {
        auto& from = private_[kFrom[i]];
        auto& to = private_[to_set[i]];
        if (!from.texture || !to.texture) continue;
        const auto before = from.state;
        transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(to, D3D12_RESOURCE_STATE_COPY_DEST);
        list_->CopyResource(to.texture.Get(), from.texture.Get());
        transition(from, before);
        transition(to, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    list_->Close();
    ID3D12CommandList* lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    wait_idle();
}

void Renderer::take_generated(TakeGenerated what) {
    if (take_generated_ == what) return;
    take_generated_ = what;
    if (what == kTakeAll) return;
    retire(kPGen0); retire(kPGen1); retire(kPGen2);
    generated_ready_ = generated_filled_ = false;
    const auto go = [this](ComPtr<ID3D12Resource>& t) { retire_texture(t); };
    generated_.release(go);
    fill_.release_aside(go);
}

void Renderer::release_stash() {
    wait_idle();
    for (const PrivateId id : {kPStashColor, kPStashDepth, kPStashMotion, kPStashHudless, kPStash2Color, kPStash2Hudless, kPStash2Depth, kPStash2Motion})
        private_[id] = Private{};
}

std::string Renderer::memory_report() {
    const char* const* kNames = kPrivNames;
    struct Item { std::string name; double mb; };
    std::vector<Item> items;
    double total = 0;
    std::vector<ID3D12Resource*> counted;
    auto add = [&](const std::string& name, ID3D12Resource* r) {
        if (!r || std::find(counted.begin(), counted.end(), r) != counted.end()) return;
        counted.push_back(r);
        const auto desc = r->GetDesc();
        const double mb = double(device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes) / 1048576.0;
        char text[96];
        std::snprintf(text, sizeof(text), "%s %llux%u f%d", name.c_str(), static_cast<unsigned long long>(desc.Width), desc.Height, int(desc.Format));
        items.push_back({text, mb});
        total += mb;
    };
    for (int i = 0; i < kPCount; ++i) {
        add(kNames[i], private_[i].texture.Get());
    }
    double shared = 0;
    for (int s = 0; s < kSlots; ++s)
        for (int t = 0; t < kTexCount; ++t)
            if (ID3D12Resource* r = shared_[s][t].resource.Get()) {
                const auto desc = r->GetDesc();
                shared += double(device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes) / 1048576.0;
            }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.mb > b.mb; });
    std::string out;
    char text[160];
    std::snprintf(text, sizeof(text), "own textures %.0f MB (%zu), game frame slots %.0f MB; each (format, MB):", total, items.size(), shared);
    out = text;
    for (std::size_t i = 0; i < items.size(); ++i) {
        std::snprintf(text, sizeof(text), " %s %.0f,", items[i].name.c_str(), items[i].mb);
        out += text;
    }
    if (!out.empty() && out.back() == ',') out.pop_back();
    return out;
}

const Renderer::PrivateId Renderer::kCapture[] = {kPBackbuffer, kPOutput, kPScene, kPDepth, kPMotion, kPObject, kPMask, kPHudScore, kPWorld, kPCount,
                                       kPStashColor, kPStashDepth, kPStashMotion, kPFlowB, kPStashHudless, kPStash2Color, kPStash2Hudless,
                                       kPStash2Depth, kPStash2Motion, kPHudless, kPGen0, kPGen1, kPGen2, kPVmCover, kPCount, kPCount, kPUi, kPCount, kPCount, kPCount, kPCount, kPCount, kPHudLearned, kPHudTiles, kPHudKind, kPShare, kPRetEncl, kPAttached, kPCount, kPCount, kPCount, kPCount, kPCount, kPCount, kPCount, kPCount, kPCount, kPRetCells, kPCount, kPCount, kPCount, kPCount, kPPrevious};

bool Renderer::read_back(int which, std::vector<std::uint16_t>& pixels, std::uint32_t& w, std::uint32_t& h) {
    // (kPCount: a number no longer in use - the others keep theirs)
    // (60-67: what was made of the generated picture - its cover, HUD-less picture and depth, with the scenery filled in: mask, picture, UI layer;
    // the hands' motion a tile at a time, as measured and spread)
    Private made;
    if (which >= 60 && which <= 67 && generated_ready_ && (which < 63 || which > 65 || generated_filled_)) {
        ID3D12Resource* const all[] = {generated_.cover(), generated_.hudless(), generated_.depth(), fill_.unseen(true), fill_.hudless(true), fill_.ui(true), generated_.tiles(), generated_.spread()};
        made.texture = all[which - 60];
        made.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    } else if (which < 0 || which >= int(std::size(kCapture)) || kCapture[which] == kPCount) return false;
    auto& p = made.texture ? made : private_[kCapture[which]];
    if (!made.texture && kCapture[which] == kPObject && !object_valid_) return false;
    if (!p.texture) return false;
    wait_idle();
    const auto desc = p.texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 total = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer)))) return false;
    reset_allocator(fence_value_);
    list_->Reset(allocators_[frame_index_].Get(), nullptr);
    const auto before = p.state;
    transition(p, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src{p.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    transition(p, before);
    list_->Close();
    ID3D12CommandList* lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    wait_idle();
    w = static_cast<std::uint32_t>(desc.Width); h = desc.Height;
    pixels.resize(std::size_t(w) * h * 4);
    std::uint8_t* mapped = nullptr;
    if (FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    // Always handed out as half-float RGBA, whatever the private format.
    auto to_half = [](float v) -> std::uint16_t {
        std::uint32_t x; std::memcpy(&x, &v, 4);
        const std::uint32_t sign = (x >> 16) & 0x8000u;
        const int e = int((x >> 23) & 0xFF) - 127 + 15;
        const std::uint32_t mant = x & 0x7FFFFFu;
        // (small values - distant reversed depth - as subnormal halves instead of zero)
        if (e <= 0) return e < -10 ? std::uint16_t(sign) : std::uint16_t(sign | (((mant | 0x800000u) >> (1 - e)) + 0x1000u) >> 13);
        if (e >= 31) return std::uint16_t(sign | 0x7C00u);
        return std::uint16_t(sign | (std::uint32_t(e) << 10) | ((mant + 0x1000u) >> 13));
    };
    auto small_float = [](std::uint32_t bits, int mant_bits) {  // R11G11B10: 5-bit exponent, no sign
        const std::uint32_t e = bits >> mant_bits, m = bits & ((1u << mant_bits) - 1);
        if (e == 0) return std::ldexp(float(m), -14 - mant_bits);
        return std::ldexp(1.0f + float(m) / float(1u << mant_bits), int(e) - 15);
    };
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* row = mapped + fp.Offset + std::size_t(y) * fp.Footprint.RowPitch;
        std::uint16_t* out = &pixels[std::size_t(y) * w * 4];
        if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) { std::memcpy(out, row, std::size_t(w) * 8); continue; }
        if (desc.Format == DXGI_FORMAT_R16G16B16A16_UNORM) {
            for (std::uint32_t x = 0; x < w * 4; ++x) {
                std::uint16_t v16; std::memcpy(&v16, row + std::size_t(x) * 2, 2);
                out[x] = to_half(float(v16) / 65535.0f);
            }
            continue;
        }
        if (desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
            for (std::uint32_t x = 0; x < w * 4; ++x) {
                float v32; std::memcpy(&v32, row + std::size_t(x) * 4, 4);
                out[x] = to_half(v32);
            }
            continue;
        }
        if (desc.Format == DXGI_FORMAT_R32G32_FLOAT) {
            for (std::uint32_t x = 0; x < w; ++x) {
                float v2[2]; std::memcpy(v2, row + std::size_t(x) * 8, 8);
                out[std::size_t(x) * 4] = to_half(v2[0]); out[std::size_t(x) * 4 + 1] = to_half(v2[1]);
                out[std::size_t(x) * 4 + 2] = 0; out[std::size_t(x) * 4 + 3] = 0x3C00;
            }
            continue;
        }
        if (desc.Format == DXGI_FORMAT_R16G16_FLOAT) {
            for (std::uint32_t x = 0; x < w; ++x) {
                std::memcpy(out + std::size_t(x) * 4, row + std::size_t(x) * 4, 4);
                out[std::size_t(x) * 4 + 2] = 0; out[std::size_t(x) * 4 + 3] = 0x3C00;
            }
            continue;
        }
        for (std::uint32_t x = 0; x < w; ++x) {
            std::uint32_t v = 0;
            if (desc.Format == DXGI_FORMAT_R8_UNORM) v = row[x];
            else if (desc.Format == DXGI_FORMAT_R16_UNORM || desc.Format == DXGI_FORMAT_R16_FLOAT) { std::uint16_t h16; std::memcpy(&h16, row + std::size_t(x) * 2, 2); v = h16; }
            else if (desc.Format == DXGI_FORMAT_R16G16_UNORM) std::memcpy(&v, row + std::size_t(x) * 4, 4);
            else std::memcpy(&v, row + std::size_t(x) * 4, 4);
            float c[4] = {0, 0, 0, 1};
            if (desc.Format == DXGI_FORMAT_R32_FLOAT) std::memcpy(&c[0], &v, 4);
            else if (desc.Format == DXGI_FORMAT_R16_FLOAT) { out[std::size_t(x) * 4] = std::uint16_t(v); out[std::size_t(x) * 4 + 1] = 0; out[std::size_t(x) * 4 + 2] = 0; out[std::size_t(x) * 4 + 3] = 0x3C00; continue; }
            // (R32_UINT - the HUD detection's kinds: the raw value, low half then high half, in the first two)
            else if (desc.Format == DXGI_FORMAT_R32_UINT) { out[std::size_t(x) * 4] = std::uint16_t(v); out[std::size_t(x) * 4 + 1] = std::uint16_t(v >> 16); out[std::size_t(x) * 4 + 2] = 0; out[std::size_t(x) * 4 + 3] = 0; continue; }
            else if (desc.Format == DXGI_FORMAT_R8_UNORM) c[0] = float(v) / 255.0f;
            else if (desc.Format == DXGI_FORMAT_R16_UNORM) c[0] = float(v) / 65535.0f;
            else if (desc.Format == DXGI_FORMAT_R16G16_UNORM) { c[0] = float(v & 0xFFFFu) / 65535.0f; c[1] = float(v >> 16) / 65535.0f; }
            else if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                for (int k = 0; k < 4; ++k) c[k] = float((v >> (8 * k)) & 0xFF) / 255.0f;
                if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) std::swap(c[0], c[2]);
            } else if (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                for (int k = 0; k < 3; ++k) c[k] = float((v >> (10 * k)) & 0x3FF) / 1023.0f;
                c[3] = float(v >> 30) / 3.0f;
            } else if (desc.Format == DXGI_FORMAT_R11G11B10_FLOAT) {
                c[0] = small_float(v & 0x7FF, 6); c[1] = small_float((v >> 11) & 0x7FF, 6); c[2] = small_float(v >> 22, 5);
            }
            for (int k = 0; k < 4; ++k) out[std::size_t(x) * 4 + k] = to_half(c[k]);
        }
    }
    buffer->Unmap(0, nullptr);
    return true;
}

bool Renderer::read_back_previous(std::vector<std::uint16_t>& pixels, std::uint32_t& w, std::uint32_t& h) {
    return read_back(52, pixels, w, h);
}

bool Renderer::write_back(int which, const std::vector<std::uint16_t>& pixels, std::uint32_t w, std::uint32_t h) {
    if (which < 0 || which >= int(std::size(kCapture)) || kCapture[which] == kPCount || pixels.size() < std::size_t(w) * h * 4) return false;
    auto& p = private_[kCapture[which]];
    if (!p.texture) return false;
    const auto desc = p.texture->GetDesc();
    if (desc.Width != w || desc.Height != h) return false;
    auto from_half = [](std::uint16_t v) {
        const std::uint32_t sign = (v & 0x8000u) << 16, e = (v >> 10) & 0x1F, m = v & 0x3FF;
        float f;
        if (e == 0) f = std::ldexp(float(m), -24);
        else if (e == 31) f = 65504.0f;
        else f = std::ldexp(1.0f + float(m) / 1024.0f, int(e) - 15);
        return sign ? -f : f;
    };
    auto unorm = [](float f, float scale) { return std::uint32_t(std::clamp(f, 0.0f, 1.0f) * scale + 0.5f); };
    UINT bpp = 0;
    switch (desc.Format) {
        case DXGI_FORMAT_R8_UNORM: bpp = 1; break;
        case DXGI_FORMAT_R16_UNORM: bpp = 2; break;
        case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: bpp = 8; break;
        default: return false;
    }
    // (recorded on the frame's list, between begin_frame and finish_frame - the upload buffer kept to the end, development only)
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 total = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer)))) return false;
    std::uint8_t* mapped = nullptr;
    if (FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    for (std::uint32_t y = 0; y < h; ++y) {
        std::uint8_t* row = mapped + fp.Offset + std::size_t(y) * fp.Footprint.RowPitch;
        const std::uint16_t* in = &pixels[std::size_t(y) * w * 4];
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint16_t* px = in + std::size_t(x) * 4;
            if (desc.Format == DXGI_FORMAT_R8_UNORM) row[x] = std::uint8_t(unorm(from_half(px[0]), 255.0f));
            else if (desc.Format == DXGI_FORMAT_R16_UNORM) { const std::uint16_t v = std::uint16_t(unorm(from_half(px[0]), 65535.0f)); std::memcpy(row + std::size_t(x) * 2, &v, 2); }
            else if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) std::memcpy(row + std::size_t(x) * 8, px, 8);
            else for (int k = 0; k < 4; ++k) { const std::uint16_t v = std::uint16_t(unorm(from_half(px[k]), 65535.0f)); std::memcpy(row + std::size_t(x) * 8 + k * 2, &v, 2); }
        }
    }
    buffer->Unmap(0, nullptr);
    const auto before = p.state;
    transition(p, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION src{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION dst{p.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    transition(p, before);
    if (kCapture[which] == kPObject) object_valid_ = true;
    static std::vector<ComPtr<ID3D12Resource>> kept;
    kept.push_back(buffer);
    return true;
}

// Sequence recording (development): the frame just taken in - its picture shrunk to about 1080 lines (R11G11B10), its depth
// and motion vectors as they are, the HUD layer's coverage if asked - copied into read-back buffers on the list being
// built (after the intake's own work), never waited for: take_recorded hands them over once the GPU is done. False: all
// slots still in flight (the frame is not recorded).
bool Renderer::record_frame(std::uint64_t tag, bool ui) {
    const auto& c0 = private_[kPBackbuffer];
    if (!c0.texture || !private_[kPDepth].texture || !private_[kPMotion].texture || !cs_rec_down_) return false;
    int idx = -1;
    for (int k = 0; k < kRecSlots && idx < 0; ++k) {
        const int i = (rec_next_ + k) % kRecSlots;
        if (rec_[i].state.load(std::memory_order_acquire) == 0) idx = i;
    }
    if (idx < 0) return false;
    rec_next_ = (idx + 1) % kRecSlots;
    RecSlot& r = rec_[idx];
    const UINT f = std::max(1u, static_cast<UINT>(std::lround(double(c0.height) / 1080.0)));
    const UINT cw = (c0.width + f - 1) / f, ch = (c0.height + f - 1) / f;
    ui = ui && private_[kPUi].texture && private_[kPUi].width == c0.width && private_[kPUi].height == c0.height;
    // (the layer with its colour when it has one - RGBA 8 bits, as the add-on hands it over: see cs_layer_unblend)
    const bool ui_colour = ui && private_[kPUi].format != DXGI_FORMAT_R8_UNORM;
    if (!ensure_private(kPRecColour, cw, ch, DXGI_FORMAT_R11G11B10_FLOAT) ||
        !ensure_private(kPRecUi, cw, ch, ui_colour ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8_UNORM)) return false;
    const PrivateId ids[] = {kPRecColour, kPDepth, kPMotion, kPRecUi};
    constexpr int planes = int(std::size(ids));
    for (int k = 0; k < planes; ++k) {
        const auto desc = private_[ids[k]].texture->GetDesc();
        UINT64 total = 0;
        device_->GetCopyableFootprints(&desc, 0, 1, 0, &r.foot[k], nullptr, nullptr, &total);
        if (!r.buffer[k] || r.buffer[k]->GetDesc().Width < total) {
            r.buffer[k].Reset();
            D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1;
            bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r.buffer[k]))))
                return false;
        }
        r.width[k] = static_cast<std::uint32_t>(desc.Width); r.height[k] = desc.Height;
    }
    const UINT t = kXRec + UINT(idx) * 8;
    for (UINT i = 0; i < kXSrvCount; ++i) set_x_srv(t + i, kPBackbuffer);
    if (ui) set_x_srv(t + 1, kPUi);
    set_x_uav(t + kXSrvCount, kPRecColour);
    set_x_uav(t + kXSrvCount + 1, kPRecUi);
    transition(private_[kPRecColour], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(private_[kPRecUi], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    XConstants c{};
    c.grid[0] = cw; c.grid[1] = ch; c.out_size[0] = c0.width; c.out_size[1] = c0.height; c.groups_x = f; c.flags = (ui ? 1u : 0u) | (ui_colour ? 2u : 0u);
    x_dispatch(cs_rec_down_.Get(), &c, t, t + kXSrvCount, (cw + 7) / 8, (ch + 7) / 8);
    for (int k = 0; k < planes; ++k) {
        auto& src = private_[ids[k]];
        const auto before = src.state;
        transition(src, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dst{r.buffer[k].Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint = r.foot[k];
        D3D12_TEXTURE_COPY_LOCATION from{src.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list_->CopyTextureRegion(&dst, 0, 0, 0, &from, nullptr);
        transition(src, k == 0 || k == 3 ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : before);
    }
    r.tag = tag; r.has_ui = ui; r.fence = 0;
    r.state.store(1, std::memory_order_release);
    return true;
}

// The oldest recorded frame the GPU has finished, in tight rows (colour R11G11B10, depth R32F, motion R16G16F, the layer's
// coverage R8 - or with its colour, RGBA8).
// (one other thread may call it - the presenter's collector - while the render thread records: the slots' states are
// atomic, 0 free, 1 queued, 2 submitted)
bool Renderer::take_recorded(RecordedFrame& out) {
    int idx = -1;
    for (int i = 0; i < kRecSlots; ++i)
        if (rec_[i].state.load(std::memory_order_acquire) == 2 && (idx < 0 || rec_[i].tag < rec_[idx].tag)) idx = i;
    if (idx < 0) return false;
    RecSlot& r = rec_[idx];
    if (fence_->GetCompletedValue() < r.fence) return false;
    static const std::uint32_t kBytes[] = {4, 4, 4, 1};
    std::vector<std::uint8_t>* dst[] = {&out.colour, &out.depth, &out.motion, &out.ui};
    for (int k = 0; k < int(std::size(dst)); ++k) {
        dst[k]->clear();
        if (k == 3 && !r.has_ui) continue;
        std::uint8_t* mapped = nullptr;
        if (FAILED(r.buffer[k]->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) { r.state.store(0, std::memory_order_release); return false; }
        const std::uint32_t bytes = k == 3 && r.foot[k].Footprint.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? 4u : kBytes[k];
        const std::size_t row = std::size_t(r.width[k]) * bytes;
        dst[k]->resize(row * r.height[k]);
        for (std::uint32_t y = 0; y < r.height[k]; ++y)
            std::memcpy(dst[k]->data() + y * row, mapped + r.foot[k].Offset + std::size_t(y) * r.foot[k].Footprint.RowPitch, row);
        const D3D12_RANGE none{0, 0};
        r.buffer[k]->Unmap(0, &none);
    }
    out.tag = r.tag;
    out.cw = r.width[0]; out.ch = r.height[0]; out.dw = r.width[1]; out.dh = r.height[1];
    r.state.store(0, std::memory_order_release);
    return true;
}

bool Renderer::wait_idle() {
    if (!queue_ || !fence_) return true;
    queue_->Signal(fence_.Get(), ++fence_value_);
    if (fence_->GetCompletedValue() < fence_value_) {
        fence_->SetEventOnCompletion(fence_value_, fence_event_);
        WaitForSingleObject(fence_event_, 2000);
    }
    return fence_->GetCompletedValue() >= fence_value_;
}

}  // namespace fw
