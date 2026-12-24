#include "addon/fp_probe.hpp"
#include "addon/diag.hpp"
#include "addon/fp_capture.hpp"
#include "addon/producer.hpp"
#include "addon/streamline_hooks.hpp"
#include <reshade.hpp>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fw::fp_probe {
namespace {
using namespace reshade::api;
using Microsoft::WRL::ComPtr;

constexpr std::uint64_t kBudget = 288ull << 20, kForFrameData = 48ull << 20;  // (kept back from the targets: depth, motion, picture, stencil)
constexpr std::size_t kMaxDraws = 16000, kMaxBuffers = 16000, kBufferBytes = 256;
constexpr int kTimeout = 240;  // presents

enum State : int { kIdle, kArmed, kFinish, kGpu, kWriting };
struct PipelineInfo {
    std::uint32_t vs = 0, ps = 0, ms = 0;
    depth_stencil_desc ds;
    bool blend = false;
    std::uint32_t write_mask = 0;
};
struct Bound {
    bool fresh = false;       // (its Reset seen: what is noted is all there is)
    bool pass = false;        // (a render pass open: nothing of ours goes in)
    std::uint64_t pipeline = 0, layout = 0, depth = 0, target0 = 0;
    bool stencil = false;
    std::uint32_t targets = 0, stencil_ref = 0;
    int query = -1;
    std::map<std::uint32_t, std::vector<std::uint32_t>> constants;
    std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> buffers;
    std::map<std::uint32_t, std::uint64_t> tables;
};
struct Target { int index = 0, of = 0, taken[2] = {}; };  // (taken: by frame number, `which`)
struct Depth { int taken[2] = {}; };

std::atomic<int> g_state{kIdle};
std::atomic<std::uint64_t> g_frame{0};
std::atomic<std::uint64_t> g_tagged{0};   // the number of the last frame whose depth reached the producer
std::atomic<bool> g_by_tags{false};       // ...by which this capture goes: no Streamline frames, or not the producer's numbers
std::atomic<bool> g_pressed{false};
bool g_on = false, g_key_down = false;
Producer* g_producer = nullptr;
std::mutex g_mutex;
std::unordered_map<std::uint64_t, PipelineInfo> g_pipelines;
std::unordered_map<std::uint64_t, std::string> g_layouts;
std::unordered_map<std::uint64_t, Bound> g_lists;
std::unordered_map<std::uint64_t, Target> g_targets;
std::unordered_map<std::uint64_t, Depth> g_depths;  // (the depth buffers of the frame's G-buffer passes: stencil copies taken)
std::unordered_map<std::uint64_t, bool> g_used_pipelines, g_used_layouts;
std::map<std::pair<std::uint64_t, std::uint64_t>, std::string> g_buffers;
std::string g_draws, g_camera;
std::size_t g_draw_count = 0;
std::uint32_t g_widest = 0;  // (targets bound at once with a depth buffer, the most since the press)
int g_argument_buffers = 0, g_presents = 0, g_after = 0, g_number = 0;
bool g_depth_tagged = false, g_picture = false;
FpCapture g_capture;
ComPtr<ID3D12Fence> g_fence;
std::thread g_writer;

bool armed() { return g_state.load(std::memory_order_relaxed) == kArmed; }
std::uint64_t current_frame() { return g_by_tags.load(std::memory_order_relaxed) ? g_tagged.load(std::memory_order_relaxed) : streamline_current_frame(); }
// The frame's number is known from the game's camera, which may come before its passes or after them (session 1 cannot tell): both the
// number itself and the one before are recorded, each copy and draw with the number then - the report finds which it is. 1 / 0; -1: neither.
int which() {
    const std::uint64_t f = current_frame(), wanted = g_frame.load(std::memory_order_relaxed);
    return !armed() ? -1 : f == wanted ? 1 : f + 1 == wanted ? 0 : -1;
}
bool now() { return which() >= 0; }
ID3D12GraphicsCommandList* native(command_list* c) { return reinterpret_cast<ID3D12GraphicsCommandList*>(c->get_native()); }
bool has_stencil(format f) { return f == format::r32_g8_typeless || f == format::d32_float_s8_uint || f == format::r24_g8_typeless || f == format::d24_unorm_s8_uint; }
std::uint32_t hash(const void* data) {
    const auto* s = static_cast<const shader_desc*>(data);
    if (!s || !s->code || !s->code_size) return 0;
    std::uint32_t h = 2166136261u;  // (as ui_probe's: the two files name a shader alike)
    for (std::size_t i = 0; i < s->code_size; ++i) h = (h ^ static_cast<const std::uint8_t*>(s->code)[i]) * 16777619u;
    return h ? h : 1;
}
std::string hex(const void* data, std::size_t bytes) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < bytes; ++i) { const auto b = static_cast<const std::uint8_t*>(data)[i]; s += d[b >> 4]; s += d[b & 15]; }
    return s;
}
template <typename... A> std::string text(const char* format, A... a) {
    char t[600];
    std::snprintf(t, sizeof(t), format, a...);
    return t;
}
using ull = unsigned long long;

// (a query opened for a draw ends before whatever the game records next)
void end_query(command_list* cmd, Bound& b) {
    if (b.query < 0) return;
    g_capture.query_end(native(cmd), b.query);
    b.query = -1;
}
Bound* bound(command_list* cmd) {  // (under the lock)
    if (!cmd) return nullptr;
    const auto it = g_lists.find(cmd->get_native());
    return it != g_lists.end() ? &it->second : nullptr;
}

void on_init_pipeline(device*, pipeline_layout, uint32_t n, const pipeline_subobject* o, pipeline p) {
    PipelineInfo i;
    bool graphics = false;
    for (uint32_t k = 0; k < n; ++k) {
        if (!o[k].data) continue;
        switch (o[k].type) {
            case pipeline_subobject_type::vertex_shader: i.vs = hash(o[k].data); graphics = true; break;
            case pipeline_subobject_type::mesh_shader: i.ms = hash(o[k].data); graphics = true; break;
            case pipeline_subobject_type::pixel_shader: i.ps = hash(o[k].data); graphics = true; break;
            case pipeline_subobject_type::depth_stencil_state: i.ds = *static_cast<const depth_stencil_desc*>(o[k].data); break;
            case pipeline_subobject_type::blend_state: {
                const auto& b = *static_cast<const blend_desc*>(o[k].data);
                i.blend = b.blend_enable[0];
                for (int t = 0; t < 8; ++t) i.write_mask |= std::uint32_t(b.render_target_write_mask[t] & 15) << (4 * t);
                break;
            }
            default: break;
        }
    }
    if (!graphics || !p.handle) return;
    std::lock_guard lock(g_mutex);
    g_pipelines[p.handle] = i;
}
void on_destroy_pipeline(device*, pipeline p) { std::lock_guard lock(g_mutex); g_pipelines.erase(p.handle); }
void on_init_layout(device*, uint32_t n, const pipeline_layout_param* params, pipeline_layout layout) {
    std::string s;
    for (uint32_t i = 0; i < n; ++i) {
        if (params[i].type == pipeline_layout_param_type::push_constants) s += text("c%u ", params[i].push_constants.count);
        else if (params[i].type == pipeline_layout_param_type::push_descriptors)
            s += text("d%u@%u ", static_cast<unsigned>(params[i].push_descriptors.type), params[i].push_descriptors.dx_register_index);
        else s += "t ";
    }
    std::lock_guard lock(g_mutex);
    g_layouts[layout.handle] = s;
}
void on_reset(command_list* cmd) {
    if (!armed() || !cmd) return;
    std::lock_guard lock(g_mutex);
    Bound& b = g_lists[cmd->get_native()];
    b = Bound{};
    b.fresh = true;
}
void on_bind_pipeline(command_list* cmd, pipeline_stage stages, pipeline p) {
    if (!armed() || (static_cast<uint32_t>(stages) & static_cast<uint32_t>(pipeline_stage::all_graphics)) == 0) return;
    std::lock_guard lock(g_mutex);
    if (Bound* b = bound(cmd)) b->pipeline = p.handle;
}
void on_bind_states(command_list* cmd, uint32_t n, const dynamic_state* states, const uint32_t* values) {
    if (!armed()) return;
    std::lock_guard lock(g_mutex);
    if (Bound* b = bound(cmd))
        for (uint32_t i = 0; i < n; ++i) if (states[i] == dynamic_state::front_stencil_reference_value) b->stencil_ref = values[i];
}
bool graphics(shader_stage s) { return (static_cast<uint32_t>(s) & static_cast<uint32_t>(shader_stage::all_graphics)) != 0; }
void use_layout(Bound& b, pipeline_layout l) {
    if (b.layout == l.handle) return;
    b.layout = l.handle;  // (another root signature: Direct3D 12 forgets every root argument)
    b.constants.clear(); b.buffers.clear(); b.tables.clear();
}
void on_push_constants(command_list* cmd, shader_stage s, pipeline_layout l, uint32_t param, uint32_t first, uint32_t count, const void* values) {
    if (!armed() || !graphics(s) || first + count > 64) return;
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b) return;
    use_layout(*b, l);
    auto& c = b->constants[param];
    if (c.size() < first + count) c.resize(first + count);
    std::memcpy(c.data() + first, values, count * 4);
}
void on_push_descriptors(command_list* cmd, shader_stage s, pipeline_layout l, uint32_t param, const descriptor_table_update& u) {
    if (!armed() || !graphics(s) || !u.descriptors || !u.count || u.type != descriptor_type::constant_buffer) return;
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b) return;
    use_layout(*b, l);
    const auto& r = *static_cast<const buffer_range*>(u.descriptors);
    b->buffers[param] = {r.buffer.handle, r.offset};
}
void on_bind_tables(command_list* cmd, shader_stage s, pipeline_layout l, uint32_t first, uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
    if (!armed() || !graphics(s)) return;
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b) return;
    use_layout(*b, l);  // (SetGraphicsRootSignature comes here with no table)
    for (uint32_t i = 0; i < count && tables; ++i) b->tables[first + i] = tables[i].handle;
}

void bind_targets(command_list* cmd, uint32_t n, const std::uint64_t* views, resource_view dsv, bool pass) {
    const bool this_frame = now();
    device* dev = cmd->get_device();
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b) return;
    if (!b->pass) end_query(cmd, *b);
    b->pass = pass;
    b->targets = n;
    b->depth = dsv.handle ? dev->get_resource_from_view(dsv).handle : 0;
    b->target0 = n && views[0] ? dev->get_resource_from_view(resource_view{views[0]}).handle : 0;
    b->stencil = b->depth && has_stencil(dev->get_resource_desc(resource{b->depth}).texture.format);
    if (!b->depth) return;
    g_widest = std::max(g_widest, n);
    // The G-buffer passes: five targets or more - or, in a game that binds fewer, as many as its widest pass since the press (a whole
    // frame goes by before the one recorded). Narrower ones are decals and lighting.
    if (!this_frame || !n || n < std::min(g_widest, 5u)) return;
    if (b->stencil) g_depths.try_emplace(b->depth);
    for (uint32_t i = 0; i < n; ++i) {
        if (!views[i]) continue;
        const std::uint64_t r = dev->get_resource_from_view(resource_view{views[i]}).handle;
        if (r) g_targets.try_emplace(r, Target{int(i), int(n), {}});
    }
}
void on_bind_targets(command_list* cmd, uint32_t n, const resource_view* rtvs, resource_view dsv) {
    if (!armed() || !cmd) return;
    std::uint64_t views[8] = {};
    for (uint32_t i = 0; i < n && i < 8; ++i) views[i] = rtvs[i].handle;
    bind_targets(cmd, std::min(n, 8u), views, dsv, false);
}
bool on_begin_pass(command_list* cmd, uint32_t n, const render_pass_render_target_desc* rts, const render_pass_depth_stencil_desc* ds, render_pass_flags) {
    if (!armed() || !cmd) return false;
    std::uint64_t views[8] = {};
    for (uint32_t i = 0; i < n && i < 8; ++i) views[i] = rts[i].view.handle;
    bind_targets(cmd, std::min(n, 8u), views, ds ? ds->view : resource_view{0}, true);
    return false;
}
bool on_end_pass(command_list* cmd) {
    if (!armed()) return false;
    std::lock_guard lock(g_mutex);
    if (Bound* b = bound(cmd)) b->pass = false;
    return false;
}

// A root constant buffer's first bytes, where the CPU can read them (an upload heap). The memory is the game's: guarded.
bool read_guarded(const void* from, void* to, std::size_t bytes) {
    __try { std::memcpy(to, from, bytes); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void note_buffer(std::uint64_t handle, std::uint64_t offset) {  // (under the lock)
    if (!handle || g_buffers.size() >= kMaxBuffers) return;
    const auto [it, fresh] = g_buffers.try_emplace({handle, offset});
    if (!fresh) return;
    auto* r = reinterpret_cast<ID3D12Resource*>(handle);
    D3D12_HEAP_PROPERTIES heap{};
    D3D12_HEAP_FLAGS flags;
    const auto d = r->GetDesc();
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || offset >= d.Width || FAILED(r->GetHeapProperties(&heap, &flags))) return;
    const bool readable = heap.Type == D3D12_HEAP_TYPE_UPLOAD || (heap.Type == D3D12_HEAP_TYPE_CUSTOM && heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    const D3D12_RANGE none{0, 0};
    void* mapped = nullptr;
    if (!readable || FAILED(r->Map(0, &none, &mapped))) return;
    std::uint8_t bytes[kBufferBytes];
    const std::size_t n = std::size_t(std::min<std::uint64_t>(kBufferBytes, d.Width - offset));
    if (read_guarded(static_cast<const std::uint8_t*>(mapped) + offset, bytes, n)) it->second = hex(bytes, n);
    r->Unmap(0, &none);
}
void note_draw(command_list* cmd, const char* kind, std::uint32_t vertices, std::uint32_t instances, std::uint64_t args, std::uint64_t args_offset, std::uint32_t count) {
    if (!armed() || !cmd) return;
    const bool this_frame = now();
    const std::uint64_t frame = current_frame();
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b) return;
    if (!b->pass) end_query(cmd, *b);
    if (!this_frame || !b->stencil || g_draw_count >= kMaxDraws) return;
    if (!b->pass) b->query = g_capture.query_begin(native(cmd));
    std::string s = text("%s{\"frame\":%llu,\"list\":\"%llx\",\"fresh\":%d,\"kind\":\"%s\",\"n\":%u,\"inst\":%u,\"args\":\"%llx\",\"args_at\":%llu,\"count\":%u,\"pso\":\"%llx\",\"ref\":%u,"
                         "\"sig\":\"%llx\",\"targets\":%u,\"t0\":\"%llx\",\"depth\":\"%llx\",\"query\":%d,\"constants\":{",
                         g_draw_count ? ",\n" : "", ull(frame), ull(cmd->get_native()), int(b->fresh), kind, vertices, instances, ull(args), ull(args_offset), count, ull(b->pipeline),
                         b->stencil_ref, ull(b->layout), b->targets, ull(b->target0), ull(b->depth), b->query);
    const char* comma = "";
    for (const auto& [param, values] : b->constants) {
        s += text("%s\"%u\":\"", comma, param) + hex(values.data(), values.size() * 4) + "\"";
        comma = ",";
    }
    s += "},\"buffers\":{";
    comma = "";
    for (const auto& [param, at] : b->buffers) {
        s += text("%s\"%u\":\"%llx+%llu\"", comma, param, ull(at.first), ull(at.second));
        comma = ",";
        note_buffer(at.first, at.second);
    }
    s += "},\"tables\":{";
    comma = "";
    for (const auto& [param, table] : b->tables) { s += text("%s\"%u\":\"%llx\"", comma, param, ull(table)); comma = ","; }
    g_draws += s + "}}";
    g_used_pipelines[b->pipeline] = g_used_layouts[b->layout] = true;
    ++g_draw_count;
}
bool on_draw(command_list* cmd, uint32_t v, uint32_t i, uint32_t, uint32_t) { note_draw(cmd, "draw", v, i, 0, 0, 1); return false; }
bool on_draw_indexed(command_list* cmd, uint32_t v, uint32_t i, uint32_t, int32_t, uint32_t) { note_draw(cmd, "indexed", v, i, 0, 0, 1); return false; }
bool on_mesh(command_list* cmd, uint32_t x, uint32_t y, uint32_t z) { note_draw(cmd, "mesh", x * y * z, 1, 0, 0, 1); return false; }
void on_other(command_list* cmd) {
    if (!armed() || !cmd) return;
    std::lock_guard lock(g_mutex);
    if (Bound* b = bound(cmd); b && !b->pass) end_query(cmd, *b);
}
bool on_dispatch(command_list* cmd, uint32_t, uint32_t, uint32_t) { on_other(cmd); return false; }
bool on_indirect(command_list* cmd, indirect_command type, resource args, uint64_t offset, uint32_t count, uint32_t) {
    if (type == indirect_command::dispatch || type == indirect_command::dispatch_rays) on_other(cmd);
    else note_draw(cmd, type == indirect_command::draw ? "indirect" : type == indirect_command::draw_indexed ? "indirect indexed" : type == indirect_command::dispatch_mesh ? "indirect mesh" : "indirect ?",
                   0, 0, args.handle, offset, count);
    return false;
}
void on_close(command_list* cmd) { on_other(cmd); }
void on_secondary(command_list* cmd, command_list*) { on_other(cmd); }

UINT stencil_plane(ID3D12Resource* r) { const auto d = r->GetDesc(); return UINT(d.MipLevels) * d.DepthOrArraySize; }

// (the event comes after the game's barrier: the resource is in `after`)
void on_barrier(command_list* cmd, uint32_t n, const resource* r, const resource_usage* before, const resource_usage* after) {
    if (!armed() || !cmd || tl_tagging) return;
    const int at = which();
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (b && !b->pass) end_query(cmd, *b);
    if (at < 0 || !b || b->pass) return;
    const std::uint64_t frame = g_frame - (1 - at);
    for (uint32_t i = 0; i < n; ++i) {
        const std::uint32_t from = static_cast<std::uint32_t>(before[i]), to = static_cast<std::uint32_t>(after[i]);
        if (!r[i].handle || !to || (to & 0x80000000u)) continue;
        auto* res = reinterpret_cast<ID3D12Resource*>(r[i].handle);
        const auto state = static_cast<D3D12_RESOURCE_STATES>(to);
        if (const auto t = g_targets.find(r[i].handle); t != g_targets.end()) {
            if ((from & 0x4) && !(to & 0x4) && t->second.taken[at] < 2 &&
                g_capture.texture(text("target %d of %d #%d", t->second.index, t->second.of, t->second.taken[at]), res, 0, state, native(cmd), frame, kForFrameData) >= 0)
                ++t->second.taken[at];
        } else if (const auto d = g_depths.find(r[i].handle); d != g_depths.end()) {
            // (ReShade does not say which plane a barrier is of: one resource twice in a call is plane by plane - left alone)
            const bool twice = std::count_if(r, r + n, [&](const resource& x) { return x.handle == r[i].handle; }) > 1;
            if ((from & 0x10) && !(to & 0x10) && !twice && d->second.taken[at] < 3)
                if (g_capture.texture(text("stencil barrier #%d", d->second.taken[at]), res, stencil_plane(res), state, native(cmd), frame) >= 0) ++d->second.taken[at];
        } else if ((to & 0x200) && g_argument_buffers < 12) {
            if (g_capture.bytes_of("arguments", res, 0, 256 << 10, state, native(cmd), frame) >= 0) ++g_argument_buffers;
        }
    }
}
// The game's own copy of the whole depth buffer: every plane of it is a copy source here, for certain.
bool on_copy(command_list* cmd, resource from, resource) {
    if (!armed() || !cmd || tl_tagging) return false;
    const int at = which();
    std::lock_guard lock(g_mutex);
    Bound* b = bound(cmd);
    if (!b || b->pass) return false;
    end_query(cmd, *b);
    if (const auto d = g_depths.find(from.handle); at >= 0 && d != g_depths.end() && d->second.taken[at] < 6) {
        auto* res = reinterpret_cast<ID3D12Resource*>(from.handle);
        if (g_capture.texture(text("stencil copy #%d", d->second.taken[at]), res, stencil_plane(res), D3D12_RESOURCE_STATE_COPY_SOURCE, native(cmd), g_frame - (1 - at)) >= 0) ++d->second.taken[at];
    }
    return false;
}
bool on_copy_region(command_list* cmd, resource, uint32_t, const subresource_box*, resource, uint32_t, const subresource_box*, filter_mode) {
    if (!tl_tagging) on_other(cmd);
    return false;
}

// What the game hands to its upscaler, and the finished picture (the producer's frames, exactly paired).
struct Tap final : FrameTap {
    void tagged(std::uint64_t frame, Tex kind, ID3D12Resource* source, D3D12_RESOURCE_STATES state, const TexInfo& a, ID3D12GraphicsCommandList* list) override {
        if (kind == kDepth) g_tagged = frame;
        if (!armed() || frame != g_frame || (kind == kDepth && g_depth_tagged)) return;
        const std::string area = text(" %u %u %u %u", a.ext_x, a.ext_y, a.ext_w, a.ext_h);
        if (kind == kMotion) { g_capture.texture("motion" + area, source, 0, state, list, frame); return; }
        const auto d = source->GetDesc();
        g_capture.texture("depth" + area, source, 0, state, list, frame);
        if (has_stencil(static_cast<format>(d.Format))) g_capture.texture("stencil tag", source, stencil_plane(source), state, list, frame);
        g_depth_tagged = true;
    }
    bool presenting(const Present& p, Cover&) override {
        if (!armed() || p.meta->frame_id != g_frame || g_picture) return false;
        const Camera& c = p.meta->camera;
        std::string s = text("\"camera\":{\"valid\":%u,\"estimated\":%u,\"inverted\":%u,\"jitter\":[%.9g,%.9g],\"mv_scale\":[%.9g,%.9g],\"projection\":[", c.valid, c.estimated,
                             c.depth_inverted, c.jitter[0], c.jitter[1], c.mvec_scale[0], c.mvec_scale[1]);
        for (int i = 0; i < 16; ++i) s += text(i ? ",%.9g" : "%.9g", c.view_to_clip[i]);
        s += "],\"clip_to_prev\":[";
        for (int i = 0; i < 16; ++i) s += text(i ? ",%.9g" : "%.9g", c.clip_to_prev_clip[i]);
        g_camera = s + "]}";
        if (p.backbuffer) g_capture.texture("picture", p.backbuffer, 0, D3D12_RESOURCE_STATE_COMMON, p.list, p.meta->frame_id);
        g_picture = true;
        return false;
    }
} g_tap;

std::wstring folder() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir = dir.substr(0, dir.find_last_of(L"\\/")) + L"\\FrameWarp\\captures";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}
void write_file() {
    std::string notes;
    {
        std::lock_guard lock(g_mutex);
        notes = text("\"frame\":%llu,\"complete\":%s,\"refused\":%u,\n", ull(g_frame.load()), g_depth_tagged && g_picture ? "true" : "false", g_capture.refused());
        if (!g_camera.empty()) notes += g_camera + ",\n";
        notes += "\"pipelines\":{";
        const char* comma = "";
        for (const auto& [p, used] : g_used_pipelines) {
            const auto it = g_pipelines.find(p);
            if (it == g_pipelines.end()) continue;
            const PipelineInfo& i = it->second;
            const auto& d = i.ds;
            notes += text("%s\"%llx\":{\"vs\":\"%08x\",\"ps\":\"%08x\",\"ms\":\"%08x\",\"depth\":%d,\"write\":%d,\"func\":%u,\"stencil\":%d,\"read_mask\":%u,\"write_mask\":%u,"
                          "\"sfunc\":%u,\"pass\":%u,\"fail\":%u,\"zfail\":%u,\"blend\":%d,\"colour\":\"%08x\"}",
                          comma, ull(p), i.vs, i.ps, i.ms, int(d.depth_enable), int(d.depth_write_mask), unsigned(d.depth_func), int(d.stencil_enable), unsigned(d.front_stencil_read_mask),
                          unsigned(d.front_stencil_write_mask), unsigned(d.front_stencil_func), unsigned(d.front_stencil_pass_op), unsigned(d.front_stencil_fail_op),
                          unsigned(d.front_stencil_depth_fail_op), int(i.blend), i.write_mask);
            comma = ",\n";
        }
        notes += "},\n\"signatures\":{";
        comma = "";
        for (const auto& [l, used] : g_used_layouts) { notes += text("%s\"%llx\":\"", comma, ull(l)) + g_layouts[l] + "\""; comma = ",\n"; }
        notes += "},\n\"buffers\":{";
        comma = "";
        for (const auto& [at, data] : g_buffers) { notes += text("%s\"%llx+%llu\":\"", comma, ull(at.first), ull(at.second)) + data + "\""; comma = ",\n"; }
        notes += "},\n\"draws\":[" + g_draws + "]";
    }
    const std::wstring dir = folder();
    std::wstring path;
    for (g_number = 1; g_number < 1000; ++g_number) {
        path = dir + L"\\fp_probe_" + std::to_wstring(g_number) + L".fwp";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    const bool ok = g_capture.write(path, notes);
    diag_log(ok ? reshade::log::level::info : reshade::log::level::error,
             text("FrameWarp: first-person probe %s: FrameWarp\\captures\\fp_probe_%d.fwp (frame %llu %s, %.0f MB, %zu draws, %u copies refused)", ok ? "written" : "NOT written",
                  g_number, ull(g_frame.load()), g_depth_tagged && g_picture ? "complete" : "INCOMPLETE - press again", double(g_capture.used()) / 1048576.0, g_draw_count,
                  g_capture.refused()).c_str());
    g_capture.release();
    g_state = kIdle;
}
}  // namespace

void press() { g_pressed = true; }

void on_present(command_queue* queue, bool keys_on) {
    if (!queue || queue->get_device()->get_api() != device_api::d3d12) return;
    const bool down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState('D') & 0x8000);
    const bool pressed = (down && !g_key_down) || g_pressed.exchange(false);
    g_key_down = down;
    if (!g_on) return;
    const int state = g_state.load();
    auto* q = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    if (state == kIdle && pressed) {
        if (g_writer.joinable()) g_writer.join();
        std::lock_guard lock(g_mutex);
        g_lists.clear(); g_targets.clear(); g_depths.clear(); g_used_pipelines.clear(); g_used_layouts.clear(); g_buffers.clear();
        g_draws.clear(); g_camera.clear();
        g_draw_count = 0;
        g_argument_buffers = g_presents = g_after = 0;
        g_widest = 0;
        g_depth_tagged = g_picture = false;
        ComPtr<ID3D12Device> device;
        // (a game without Streamline, or whose Streamline frames bring no camera: the producer numbers the frames as the upscaler runs)
        const std::uint64_t given = streamline_current_frame(), tagged = g_tagged.load();
        g_by_tags = !given || (tagged && (tagged > given + 8 || tagged + 8 < given));
        const std::uint64_t frame = current_frame();
        if (!frame || FAILED(q->GetDevice(IID_PPV_ARGS(&device))) || !g_capture.begin(device.Get(), kBudget)) {
            diag_log(reshade::log::level::warning, frame ? "FrameWarp: first-person probe - no memory for it" : "FrameWarp: first-person probe - no frame's depth has reached FrameWarp yet (it comes with DLSS or FSR)");
            return;
        }
        g_frame = frame + 3;  // (every list of that frame begins after this present: its bound state is known from its Reset on)
        g_state = kArmed;
    } else if (state == kArmed) {
        const bool done = g_depth_tagged && g_picture;
        // (three presents more: what the frame's lists still wait for is handed over by then)
        if ((done && ++g_after > 3) || ++g_presents > kTimeout) g_state = kFinish;
    } else if (state == kFinish) {
        // (one present after the last recording: a handler that had just seen kArmed is out)
        command_list* list = queue->get_immediate_command_list();
        ComPtr<ID3D12Device> device;
        if (!list || FAILED(q->GetDevice(IID_PPV_ARGS(&device))) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(g_fence.ReleaseAndGetAddressOf())))) return;
        g_capture.resolve_queries(native(list));
        queue->flush_immediate_command_list();
        q->Signal(g_fence.Get(), 1);
        g_state = kGpu;
    } else if (state == kGpu && g_fence->GetCompletedValue() >= 1) {
        g_state = kWriting;
        g_writer = std::thread(write_file);
    }
}

#define FW_FP_EVENTS(X) \
    X(init_pipeline, kResourceEvents, on_init_pipeline) X(destroy_pipeline, kResourceEvents, on_destroy_pipeline) X(init_pipeline_layout, kResourceEvents, on_init_layout) \
    X(reset_command_list, kDiagProbeEvents, on_reset) X(close_command_list, kDiagProbeEvents, on_close) X(execute_secondary_command_list, kDiagProbeEvents, on_secondary) \
    X(bind_pipeline, kDiagProbeEvents, on_bind_pipeline) X(bind_pipeline_states, kDiagProbeEvents, on_bind_states) X(push_constants, kDiagProbeEvents, on_push_constants) \
    X(push_descriptors, kDiagProbeEvents, on_push_descriptors) X(bind_descriptor_tables, kDiagProbeEvents, on_bind_tables) \
    X(bind_render_targets_and_depth_stencil, kDiagProbeEvents, on_bind_targets) X(begin_render_pass, kDiagProbeEvents, on_begin_pass) X(end_render_pass, kDiagProbeEvents, on_end_pass) \
    X(draw, kDiagProbeEvents, on_draw) X(draw_indexed, kDiagProbeEvents, on_draw_indexed) X(dispatch_mesh, kDiagProbeEvents, on_mesh) X(dispatch, kDiagProbeEvents, on_dispatch) \
    X(draw_or_dispatch_indirect, kDiagProbeEvents, on_indirect) X(barrier, kDiagProbeEvents, on_barrier) X(copy_resource, kDiagProbeEvents, on_copy) \
    X(copy_texture_region, kDiagProbeEvents, on_copy_region)

void init(bool on, Producer* producer) {
    g_on = on && producer;
    if (!g_on) return;
    g_producer = producer;
#define X(event, cost, fn) reshade::register_event<reshade::addon_event::event>(FW_TIMED(cost, fn));
    FW_FP_EVENTS(X)
#undef X
    producer->set_frame_tap(1, &g_tap);
}
void shutdown() {
    if (!g_on) return;
    g_on = false;
    if (g_producer) g_producer->set_frame_tap(1, nullptr);
#define X(event, cost, fn) reshade::unregister_event<reshade::addon_event::event>(FW_TIMED(cost, fn));
    FW_FP_EVENTS(X)
#undef X
    if (g_writer.joinable()) g_writer.join();
    g_state = kIdle;
}
}  // namespace fw::fp_probe
