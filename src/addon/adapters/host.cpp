#include "addon/adapters/host.hpp"
#include "addon/frame_points.hpp"
#include "addon/game_cost.hpp"
#include "addon/adapters/plane_source.hpp"
#include "addon/adapters/stalker2.hpp"
#include "addon/adapters/stalker2_build.hpp"
#include "addon/adapters/unreal5_view.hpp"
#include "addon/adapters/xray.hpp"
#include "addon/adapters/xray_input.hpp"
#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "addon/adapters/xray_view.hpp"
#include "addon/input_feed.hpp"
#include "addon/direct_camera.hpp"
#include "addon/diag.hpp"
#include "addon/streamline_hooks.hpp"
#include "addon/viewmodel_cover.hpp"
#include "addon/viewmodel_cover12.hpp"
#include <reshade.hpp>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace fw::adapters::host {
namespace {

using namespace reshade::api;

// The adapters there are: all the core knows of any game.
AdapterDescriptor xray() {
    AdapterDescriptor d{"xray", "X-Ray (S.T.A.L.K.E.R. Anomaly)", xray_matches, xray_create};
    d.short_name = "Anomaly";
    d.install_input_feed = xray_input::install;
    d.install_view_turn = xray_view::install;
    d.remove_view_turn = xray_view::remove;
    d.install_foreground_mouse = xray_input::install_mouse;
    d.remove_foreground_mouse = mouse_observer::remove;
    d.install_direct_camera = xray_view::install_camera;
    return d;
}
AdapterDescriptor stalker2() {
    AdapterDescriptor d{"stalker2", "S.T.A.L.K.E.R. 2", stalker2_matches, stalker2_create};
    d.short_name = "S.T.A.L.K.E.R. 2";
    d.install_input_feed = unreal5_view::install_input_feed;
    d.install_view_turn = unreal5_view::install_view_turn;
    d.remove_view_turn = unreal5_view::remove_view_turn;
    d.install_foreground_mouse = mouse_observer::install;
    d.remove_foreground_mouse = mouse_observer::remove;
    d.start_probe = [] { unreal5_view::start(kStalker2Build); };
    d.stop_probe = unreal5_view::stop;
    d.set_first_person_signal = stalker2_set_signal;
    d.traits = kStalker2Traits;
    return d;
}
const std::vector<AdapterDescriptor>& table() {
    static const std::vector<AdapterDescriptor> adapters = {xray(), stalker2()};
    return adapters;
}
GameInfo this_game() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return GameInfo{exe};
}

HostCore g_core;
std::mutex g_mutex;  // (events come from the game's threads; only ever taken when the game has an adapter)
std::atomic<std::uint64_t> g_immediate{0};  // Direct3D 11: the immediate context's command list (from the present)
bool g_registered = false;
bool g_draw_events = false;  // (needs_draw_events: the draw, bind, pipeline and resource events registered too)
HudSink g_hud_sink;  // (the producer's entry point for kCapHud - addon.cpp)
ViewmodelWanted g_vm_wanted;  // (kCapFirstPerson: reprojection on - automatic since E020 - and the producer's entry point - addon.cpp)
ViewmodelSink g_vm_sink;
FeedWanted g_feed_wanted;  // (kCapInputFeed: the panel's "Predictive view" - addon.cpp)
const char* g_view_error = nullptr;  // (why the view turn's hooks are not in, if they were tried)
bool g_feed_installed = false;  // (tried: the hook is installed once, the first time it is wanted)
bool g_fg_mouse_tried = false;  // (kCapForegroundMouse: started once given; removed when no longer given and at shutdown)
bool g_fg_mouse_running = false;
const char* g_fg_mouse_error = "not started";
bool g_direct_tried = false;  // (kCapDirectCamera: the engine's camera hooked once given - E030)
bool g_direct_running = false;
const char* g_direct_error = "not started";
Health::State g_logged_health = Health::kProbation;
int g_match = -1;  // (table(): the adapter made for this game, whatever the switches say)
// The state the events are told with (under g_mutex): the swap chain's back buffers, each blend state's kind and whether it
// writes colour, and per context the blend state and pixel shader bound.
std::unordered_set<std::uint64_t> g_back_buffers;
struct BlendInfo {
    Blend blend = Blend::kNone;
    bool writes_colour = true;
};
std::unordered_map<std::uint64_t, BlendInfo> g_blend_states;
// (E030) Per context, kept by the thread recording on it (a Direct3D 11 context is used by one thread at a time): the blend
// state's and pixel shader's handles as bound - the blend state looked up only at a draw passed on - and whether its draws
// can matter to the adapter now (GameAdapter::draws_matter, asked at its binds and viewports). Entries are made under g_mutex
// and never removed before shutdown: a node stays put, so each thread keeps a pointer to the last one it used.
struct ContextState {
    std::uint64_t blend_state = 0;
    std::uint64_t pixel_shader = 0;
    std::atomic<bool> matters{true};  // (true until the adapter says otherwise - and again after a reset)
};
std::unordered_map<std::uint64_t, ContextState> g_contexts;
std::atomic<std::uint32_t> g_contexts_gen{1};  // (bumped when g_contexts is cleared: every thread's pointer below dropped)
thread_local std::uint64_t tl_context = 0;
thread_local ContextState* tl_state = nullptr;
thread_local std::uint32_t tl_gen = 0;
// (E030 switches, [FrameWarp] in ReShade.ini, read at init: AdapterFastEvents=0 passes every draw on with every target's
// details, as before E030)
bool g_fast_events = true;
bool g_target_details = true;  // (the adapter's needs_target_details, or AdapterFastEvents=0 - set at init)
bool g_discovery_aside_on = true, g_learn_aside_on = true;  // (HudDiscoveryAside=0, HudLearnAside=0: see hud_aside)
// (E030 diagnostics, a frame: draws seen, passed on. Counted without a lock - lost counts between threads do not matter)
std::atomic<std::uint32_t> g_draws_seen{0}, g_draws_passed{0};
void bump(std::atomic<std::uint32_t>& n) { n.store(n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

ContextState& context_state(std::uint64_t native) {
    const std::uint32_t gen = g_contexts_gen.load(std::memory_order_relaxed);
    if (tl_state && tl_context == native && tl_gen == gen) return *tl_state;
    std::lock_guard lock(g_mutex);
    ContextState& c = g_contexts[native];
    tl_context = native;
    tl_state = &c;
    tl_gen = gen;
    return c;
}

std::string config(const std::string& key) {
    char value[64]{};
    size_t size = sizeof(value);
    if (!reshade::get_config_value(nullptr, "FrameWarp", key.c_str(), value, &size)) return {};
    return value;
}

// An adapter's code runs under a structured exception guard: a fault inside one lets that adapter go for the run, the
// game carries on (fault_log's handler still notes the first-chance fault). No C++ objects in here (C2712).
struct Call { const AdapterEvent* event; bool first_person; ContextState* context; };
void call_core(void* arg) {
    Call& c = *static_cast<Call*>(arg);
    g_core.on_event(*c.event);
    c.first_person = c.event->kind == EventKind::kDraw && g_core.first_person(*c.event);
    // (E030: whether the context's draws can matter now - asked where that can change)
    if (c.context && (c.event->kind == EventKind::kBindTargets || c.event->kind == EventKind::kViewport))
        c.context->matters.store(!g_fast_events || g_core.draws_matter(c.event->context), std::memory_order_relaxed);
}
bool guarded(void (*fn)(void*), void* arg) {
    __try {
        fn(arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (under g_mutex) The adapter's trust changed: said in the log once per change.
void log_health() {
    const Health::State now = g_core.health();
    if (now == g_logged_health) return;
    g_logged_health = now;
    const char* what = now == Health::kHealthy ? "confirmed by the game - in use"
                     : now == Health::kDetached ? "contradicted by the game - let go for this run"
                                                : "being checked again before use";
    char text[200];
    std::snprintf(text, sizeof(text), "FrameWarp: game adapter %s HUD %s", g_core.name() ? g_core.name() : "?", what);
    diag_log(now == Health::kDetached ? reshade::log::level::warning : reshade::log::level::info, text);
}

// Returns whether the event was one of the adapter's first-person draws (kCapFirstPerson given). Under the lock, before the
// adapter sees it: a draw's blend state looked up (context: its state), each target's back-buffer bit.
bool dispatch(AdapterEvent& event, ContextState* context = nullptr) {
    std::vector<HostCore::HudOut> hud;
    Call call{&event, false, context};
    {
        std::lock_guard lock(g_mutex);
        if (!g_core.active() || g_core.faulted()) return false;
        if (event.kind == EventKind::kDraw && context) {
            const auto it = g_blend_states.find(context->blend_state);
            const BlendInfo b = it != g_blend_states.end() ? it->second : BlendInfo{};
            event.blend = b.blend;
            event.writes_colour = b.writes_colour;
        } else if (event.kind == EventKind::kBindTargets) {
            for (std::uint32_t i = 0; i < event.target_count; ++i)
                event.targets[i].back_buffer = event.targets[i].resource && g_back_buffers.count(event.targets[i].resource) != 0;
            event.depth.back_buffer = event.depth.resource && g_back_buffers.count(event.depth.resource) != 0;
        }
        if (!guarded(&call_core, &call)) {
            g_core.detach();
            input_feed::set_allowed(false);
            input_feed::set_view_allowed(false);
            direct_camera::set_allowed(false);
            char text[160];
            std::snprintf(text, sizeof(text), "FrameWarp: the game adapter %s faulted - let go for this run, FrameWarp carries on without it",
                          g_core.name() ? g_core.name() : "?");
            diag_log(reshade::log::level::warning, text);
            g_logged_health = Health::kDetached;
        }
        if (event.kind == EventKind::kPresent) log_health();
        hud = g_core.take_outputs();
    }
    // (outside the lock: the producer takes its own)
    if (g_hud_sink)
        for (const auto& h : hud) g_hud_sink(h.picture, static_cast<std::uint32_t>(h.kind), h.context);
    return call.first_person;
}

// Direct3D 12: the adapter's first-person plane (plane_source.hpp; nullptr: it knows none). Its calls into the adapter under the lock and
// the fault guard - never held while anything is recorded: that comes back here as events.
std::unique_ptr<PlaneSource> g_plane;
PlaneSignal g_plane_signal;                    // (as given at init; kTarget: what on_plane_barrier waits for)
// (kTarget: the resources bound last in the signal's place. More than one: the engine's pool hands frames different ones, and the next
// frame's passes are recorded beside this one's)
constexpr unsigned kPlaneTargets = 4;
std::atomic<std::uint64_t> g_plane_targets[kPlaneTargets];
std::atomic<unsigned> g_plane_next{0};
bool plane_target(std::uint64_t r) {
    for (const auto& t : g_plane_targets) if (t.load(std::memory_order_relaxed) == r) return true;
    return false;
}
void note_plane_target(device* dev, resource_view view) {
    const std::uint64_t r = view.handle && dev->get_api() == device_api::d3d12 ? dev->get_resource_from_view(view).handle : 0;
    if (r && !plane_target(r)) g_plane_targets[g_plane_next.fetch_add(1, std::memory_order_relaxed) % kPlaneTargets].store(r, std::memory_order_relaxed);
}
// (all threads recording, so nothing but a look at the count for nearly every bind; no lock)
bool plane_bind(uint32_t count, resource_view dsv) { return dsv.handle && count >= g_plane_signal.min_targets && count > g_plane_signal.target; }
void on_plane_bind(command_list* cmd, uint32_t count, const resource_view* rtvs, resource_view dsv) {
    if (cmd && plane_bind(count, dsv)) note_plane_target(cmd->get_device(), rtvs[g_plane_signal.target]);
}
bool on_plane_pass(command_list* cmd, uint32_t count, const render_pass_render_target_desc* rts, const render_pass_depth_stencil_desc* ds, render_pass_flags) {
    if (cmd && ds && plane_bind(count, ds->view)) note_plane_target(cmd->get_device(), rts[g_plane_signal.target].view);
    return false;
}
bool run_locked(const std::function<void()>& call) {
    std::lock_guard lock(g_mutex);
    if (guarded([](void* f) { (*static_cast<const std::function<void()>*>(f))(); }, const_cast<std::function<void()>*>(&call))) return true;
    g_core.detach();
    g_logged_health = Health::kDetached;
    diag_log(reshade::log::level::warning, "FrameWarp: the game adapter faulted judging its first-person plane - let go for this run");
    return false;
}
// (kTarget only: registered with such a signal alone. The producer's own copies of a tag: not the game's)
void on_plane_barrier(command_list* cmd, uint32_t n, const resource* resources, const resource_usage* before, const resource_usage* after) {
    if (tl_tagging || !cmd || cmd->get_device()->get_api() != device_api::d3d12) return;
    for (uint32_t i = 0; i < n; ++i) {
        // (to be read next: the pass is done. One going on to be written by a compute pass is a later use of it - E052: most of it gone by then)
        if ((before[i] & resource_usage::render_target) == 0 || (after[i] & (resource_usage::render_target | resource_usage::unordered_access)) != 0 ||
            !resources[i].handle || !plane_target(resources[i].handle) || after[i] == resource_usage::undefined || (static_cast<uint32_t>(after[i]) & 0x80000000u)) continue;
        PlaneSignal s;
        if (g_plane && g_plane->signal(s))
            g_plane->written(streamline_current_frame() + s.frames_late, reinterpret_cast<ID3D12Resource*>(resources[i].handle), static_cast<D3D12_RESOURCE_STATES>(after[i]),
                             reinterpret_cast<ID3D12GraphicsCommandList*>(cmd->get_native()));
        return;
    }
}

AdapterEvent event_for(command_list* cmd, EventKind kind) {
    AdapterEvent e;
    e.kind = kind;
    e.context = cmd ? cmd->get_native() : 0;
    if (cmd && cmd->get_device()->get_api() == device_api::d3d11)
        e.deferred = g_immediate.load() != 0 && reinterpret_cast<std::uint64_t>(cmd) != g_immediate.load();
    e.streamline_frame = streamline_current_frame();
    return e;
}

// (the back-buffer bit is set in dispatch, under its lock; details: the size, format and samples too)
TargetInfo target_of(device* dev, resource_view view, bool details) {
    TargetInfo t;
    if (!view.handle) return t;
    const resource res = dev->get_resource_from_view(view);
    if (!res.handle) return t;
    t.resource = res.handle;
    if (!details) return t;
    const resource_desc desc = dev->get_resource_desc(res);
    t.width = desc.texture.width;
    t.height = desc.texture.height;
    t.format = static_cast<std::uint32_t>(desc.texture.format);
    t.samples = desc.texture.samples;
    return t;
}

void note_back_buffers(swapchain* chain) {
    if (!chain) return;
    std::lock_guard lock(g_mutex);
    g_back_buffers.clear();
    for (uint32_t i = 0; i < chain->get_back_buffer_count(); ++i) g_back_buffers.insert(chain->get_back_buffer(i).handle);
}

Blend blend_of(const blend_desc& b) {
    if (!b.blend_enable[0]) return Blend::kNone;
    const blend_factor s = b.source_color_blend_factor[0], d = b.dest_color_blend_factor[0];
    return (s == blend_factor::source_alpha || s == blend_factor::one) && d == blend_factor::one_minus_source_alpha ? Blend::kAlpha
                                                                                                                    : Blend::kOther;
}
void on_init_pipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline p) {
    if (!p.handle) return;
    for (uint32_t i = 0; i < count; ++i)
        if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].data) {
            const auto& b = *static_cast<const blend_desc*>(subobjects[i].data);
            std::lock_guard lock(g_mutex);
            g_blend_states[p.handle] = {blend_of(b), b.render_target_write_mask[0] != 0};
        }
}
void on_destroy_pipeline(device*, pipeline p) {
    std::lock_guard lock(g_mutex);
    g_blend_states.erase(p.handle);
}
void on_bind_pipeline(command_list* cmd, pipeline_stage stages, pipeline p) {
    if (!cmd) return;
    const auto has = [stages](pipeline_stage s) { return (static_cast<uint32_t>(stages) & static_cast<uint32_t>(s)) != 0; };
    const bool om = has(pipeline_stage::output_merger), ps = has(pipeline_stage::pixel_shader);
    if (!om && !ps) return;
    ContextState& c = context_state(cmd->get_native());  // (no lock: the handles only - looked up at a draw passed on)
    if (om) c.blend_state = p.handle;
    if (ps) c.pixel_shader = p.handle;
}

// Deferred contexts are passed on with e.deferred set: what they record reaches the GPU when the immediate context
// executes it, in an order the events do not show - each adapter decides whether that matters to what it looks for.
void on_bind_targets(command_list* cmd, uint32_t count, const resource_view* rtvs, resource_view dsv) {
    if (!cmd) return;
    AdapterEvent e = event_for(cmd, EventKind::kBindTargets);
    device* dev = cmd->get_device();
    // (E030: an adapter that reads only render target 0 and whether a depth buffer is bound - X-Ray - is spared the rest)
    const bool details = g_target_details;
    e.target_count = count < 8 ? count : 8;
    const uint32_t looked = details ? e.target_count : (e.target_count ? 1u : 0u);
    for (uint32_t i = 0; i < looked; ++i) e.targets[i] = target_of(dev, rtvs[i], details);
    e.depth = target_of(dev, dsv, details);
    dispatch(e, &context_state(e.context));
}
void on_viewports(command_list* cmd, uint32_t first, uint32_t count, const viewport* viewports) {
    if (first != 0 || count == 0 || !cmd) return;
    AdapterEvent e = event_for(cmd, EventKind::kViewport);
    e.min_depth = viewports[0].min_depth;
    e.max_depth = viewports[0].max_depth;
    dispatch(e, &context_state(e.context));
}
void draw_event(command_list* cmd, const viewmodel_cover::Draw& draw) {
    if (!cmd) return;
    ContextState& c = context_state(cmd->get_native());
    bump(g_draws_seen);
    // (E030: a draw on a context the adapter has no use for now - the 3D scene, shadows, post-processing - goes no further:
    // no lock, no event. GameAdapter::draws_matter, asked at the context's last bind or viewport)
    if (!c.matters.load(std::memory_order_relaxed)) return;
    bump(g_draws_passed);
    AdapterEvent e = event_for(cmd, EventKind::kDraw);
    e.vertices = draw.count;
    e.pixel_shader = c.pixel_shader;
    // (a first-person draw on the immediate context, the mask wanted: drawn again into the coverage first - on Direct3D 11 only,
    // the only context kind the replay knows; the replay takes only those at the back buffer's size)
    if (dispatch(e, &c) && !e.deferred && cmd->get_device()->get_api() == device_api::d3d11 && g_vm_wanted && g_vm_wanted()) {
        game_cost::Scope cost(game_cost::kWeaponReplay);  // (E028)
        viewmodel_cover::before_draw(e.context, draw);
    }
}
bool on_draw(command_list* cmd, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance) {
    draw_event(cmd, {false, vertices, instances, first_vertex, first_instance, 0});
    return false;  // (never skips the game's draw)
}
bool on_draw_indexed(command_list* cmd, uint32_t indices, uint32_t instances, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    draw_event(cmd, {true, indices, instances, first_index, first_instance, vertex_offset});
    return false;
}

// The viewmodel mask at the game's present (Direct3D 11): the frame's coverage finished and handed on with the adapter's depth
// range - or, not wanted, why not (the panel's status line).
void viewmodel_present(command_queue* queue, swapchain* chain) {
    if (!queue || queue->get_device()->get_api() != device_api::d3d11 || !chain) return;
    command_list* immediate = queue->get_immediate_command_list();
    if (!immediate) return;
    const resource_desc bb = queue->get_device()->get_resource_desc(chain->get_current_back_buffer());
    float lo = 0, hi = 0;
    const char* why_not = nullptr;
    {
        std::lock_guard lock(g_mutex);
        if (!g_vm_wanted || !g_vm_wanted()) why_not = "off";
        else if (!(g_core.offered() & kCapFirstPerson)) why_not = "the game adapter does not tell first-person draws";
        else if (!(g_core.enabled() & kCapFirstPerson)) why_not = "switched off ([FrameWarp] AdapterFirstPerson=0)";
        else if (g_core.first_health() == Health::kDetached) why_not = "first-person detection disabled for this run";
        else if (!g_core.first_person_depth(lo, hi)) why_not = "the game adapter is still being checked";
    }
    const std::uint64_t texture = viewmodel_cover::present(immediate->get_native(), bb.texture.width, bb.texture.height, why_not);
    if (texture && g_vm_sink) g_vm_sink(texture, immediate->get_native(), lo, hi);
    // (the log: when it starts or stops being handed over, and every 10 s while wanted - draws, size, GPU time)
    static bool was_in_use = false;
    static ULONGLONG logged_at = 0;
    const ULONGLONG now = GetTickCount64();
    const bool in_use = texture != 0;
    if (in_use != was_in_use || (why_not == nullptr && now - logged_at >= 10000)) {
        const viewmodel_cover::Stats st = viewmodel_cover::stats();
        char text[300];
        if (in_use)
            std::snprintf(text, sizeof(text), "FrameWarp: viewmodel mask - coverage handed over: %u draw(s) again at %ux%u, %ux samples, GPU %.3f ms (p95 %.3f)",
                          st.draws, st.width, st.height, st.samples, st.gpu_ms_med, st.gpu_ms_p95);
        else
            std::snprintf(text, sizeof(text), "FrameWarp: viewmodel mask - no coverage: %s (%u first-person draw(s) at another size)", st.reason, st.skipped);
        diag_log(reshade::log::level::info, text);
        was_in_use = in_use;
        logged_at = now;
    }
}
// Direct3D 12: the plane's state in the log, when the coverage starts or stops and every 10 s (the frames themselves go through g_plane).
void plane_present(command_queue* queue) {
    if (!g_plane || !queue || queue->get_device()->get_api() != device_api::d3d12) return;
    viewmodel_cover12::set_device(reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native()));
    std::uint64_t frequency = 0;
    reinterpret_cast<ID3D12CommandQueue*>(queue->get_native())->GetTimestampFrequency(&frequency);
    viewmodel_cover12::set_timestamp_frequency(frequency);
    static bool was_in_use = false;
    static ULONGLONG logged_at = 0;
    static std::uint32_t covered_before = 0;
    static int idle = 0;
    const viewmodel_cover12::Stats st = viewmodel_cover12::stats();
    idle = st.covered != covered_before ? 0 : idle + 1;
    covered_before = st.covered;
    const bool in_use = st.covered && idle < 8;
    const ULONGLONG now = GetTickCount64();
    if (in_use == was_in_use && now - logged_at < 10000) return;
    Health::State health;
    std::string note;
    {
        std::lock_guard lock(g_mutex);
        health = g_core.first_health();
        note = g_core.first_person_note();
    }
    char text[500];
    std::snprintf(text, sizeof(text), "FrameWarp: viewmodel mask (Direct3D 12) - %s; signal %s; planes taken %u at %ux%u, coverages %u at %ux%u; GPU copy %.3f, measure %.3f, cover %.3f ms%s%s%s%s",
                  in_use ? "coverage handed over" : "no coverage", health_name(health), st.taken, st.plane_w, st.plane_h, st.covered, st.width, st.height,
                  st.take_ms, st.measure_ms, st.cover_ms, *st.reason ? "; last: " : "", st.reason, note.empty() ? "" : "; ", note.c_str());
    diag_log(reshade::log::level::info, text);
    was_in_use = in_use;
    logged_at = now;
}
// (E030) Every 600 presents, with diagnostics: how many of the game's draws reached the adapter.
void draw_filter_present() {
    static std::uint32_t presents = 0;
    static std::uint64_t seen = 0, passed = 0;
    seen += g_draws_seen.exchange(0, std::memory_order_relaxed);
    passed += g_draws_passed.exchange(0, std::memory_order_relaxed);
    if (++presents < 600) return;
    char text[220];
    std::snprintf(text, sizeof(text), "FrameWarp: game adapter draws over %u presents: %.0f a frame, %.0f passed on to it (%s)", presents,
                  static_cast<double>(seen) / presents, static_cast<double>(passed) / presents,
                  g_fast_events ? "the rest on contexts it has no use for - AdapterFastEvents=0 passes every one" : "every one: AdapterFastEvents=0");
    diag_log(reshade::log::level::info, text);
    presents = 0;
    seen = passed = 0;
}

// The first explicit request installs the hooks. They verify the device
// and rendering layout separately every time the respective path is used.
void feed_present() {
    const char* (*install)() = nullptr;
    const char* (*install_view)() = nullptr;
    bool given = false, offered = false, view_given = false;
    {
        std::lock_guard lock(g_mutex);
        given = g_core.gives(kCapInputFeed);
        offered = given && g_core.descriptor() &&
                  g_core.descriptor()->install_input_feed;
        if (offered) install = g_core.descriptor()->install_input_feed;
        if (offered && (g_core.enabled() & kCapViewTurn)) install_view = g_core.descriptor()->install_view_turn;
        view_given = g_core.gives(kCapViewTurn);
    }
    input_feed::set_allowed(given);
    input_feed::set_view_allowed(view_given);
    if (g_feed_installed || !install || !g_feed_wanted || !g_feed_wanted()) return;
    g_feed_installed = true;
    const char* error = install();
    input_feed::set_install_error(error);
    char text[200];
    std::snprintf(text, sizeof(text), "FrameWarp: predictive view - the game's mouse reads %s%s", error ? "not observed: " : "observed",
                  error ? error : "");
    diag_log(error ? reshade::log::level::warning : reshade::log::level::info, text);
    if (error || !install_view) return;
    const char* view_error = install_view();
    g_view_error = view_error;
    std::snprintf(text, sizeof(text), "FrameWarp: view turn - the engine's camera %s%s", view_error ? "not hooked: " : "hooked",
                  view_error ? view_error : "");
    diag_log(view_error ? reshade::log::level::warning : reshade::log::level::info, text);
}

// kCapForegroundMouse: the observer runs while the capability is given (the presenter decides whether to use what it sees); given
// up - the adapter faulted, or switched off - it is removed. It does not depend on the predictive view: the pose uses it too.
void foreground_mouse_present() {
    const char* (*install)() = nullptr;
    void (*remove)() = nullptr;
    bool given = false;
    {
        std::lock_guard lock(g_mutex);
        given = g_core.gives(kCapForegroundMouse);
        if (const AdapterDescriptor* d = g_core.descriptor()) { install = d->install_foreground_mouse; remove = d->remove_foreground_mouse; }
    }
    if (given && !g_fg_mouse_tried && install) {
        g_fg_mouse_tried = true;
        g_fg_mouse_error = install();
        g_fg_mouse_running = g_fg_mouse_error == nullptr;
        char text[200];
        std::snprintf(text, sizeof(text), "FrameWarp: foreground mouse - the game's raw mouse input %s%s",
                      g_fg_mouse_error ? "not observed: " : "observed on its own thread (the presenter switches to it once proven)",
                      g_fg_mouse_error ? g_fg_mouse_error : "");
        diag_log(g_fg_mouse_error ? reshade::log::level::warning : reshade::log::level::info, text);
    } else if (!given && g_fg_mouse_running && remove) {
        remove();
        g_fg_mouse_running = false;
        g_fg_mouse_error = "given up with the game adapter";
        diag_log(reshade::log::level::info, "FrameWarp: foreground mouse - observer removed (the game adapter no longer gives it)");
    }
}

// kCapDirectCamera (E030): the engine's camera hooked once the capability is given, whatever the predictive view - each present tells the
// direct camera whether it may be sent (the capability still given). Given up (the adapter faulted, switched off), nothing is sent; the hooks
// stay (they pass the engine's own calls on, and the view turn may use them).
void direct_camera_present() {
    const char* (*install)() = nullptr;
    bool given = false;
    {
        std::lock_guard lock(g_mutex);
        given = g_core.gives(kCapDirectCamera);
        if (const AdapterDescriptor* d = g_core.descriptor()) install = d->install_direct_camera;
    }
    if (given && !g_direct_tried && install) {
        g_direct_tried = true;
        g_direct_error = install();
        g_direct_running = g_direct_error == nullptr;
        char text[200];
        std::snprintf(text, sizeof(text), "FrameWarp: direct camera - the engine's camera %s%s",
                      g_direct_error ? "not hooked: " : "hooked (sent with each frame once its layout is verified)", g_direct_error ? g_direct_error : "");
        diag_log(g_direct_error ? reshade::log::level::warning : reshade::log::level::info, text);
    }
    direct_camera::set_allowed(given && g_direct_running);
}

// (registered after the add-on's own present event, so it runs before the add-on's ReShade present: what the adapter
// says at a present reaches the producer before it hands that frame over - Producer::begin_present_d3d11)
void on_present(command_queue* queue, swapchain* chain, const rect*, const rect*, uint32_t, const rect*) {
    if (queue && queue->get_device()->get_api() == device_api::d3d11)
        g_immediate = reinterpret_cast<std::uint64_t>(queue->get_immediate_command_list());
    if (chain && chain->get_back_buffer_count()) {  // (looked at again only when the first back buffer is a new one)
        bool known;
        {
            std::lock_guard lock(g_mutex);
            known = g_back_buffers.count(chain->get_back_buffer(0).handle) != 0;
        }
        if (!known) note_back_buffers(chain);
    }
    AdapterEvent e;
    e.kind = EventKind::kPresent;
    e.streamline_frame = streamline_current_frame();
    dispatch(e);
    if (g_draw_events) draw_filter_present();
    {
        game_cost::Scope cost(game_cost::kWeaponPresent);  // (E028)
        viewmodel_present(queue, chain);
        plane_present(queue);
    }
    game_cost::Scope cost(game_cost::kCameraFeed);  // (E028)
    feed_present();
    direct_camera_present();
    foreground_mouse_present();
    frame_points::at(frame_points::kReShadePresent, static_cast<std::uint32_t>(e.streamline_frame));
}
void on_destroy_resource(device*, resource res) {
    {
        std::lock_guard lock(g_mutex);
        g_back_buffers.erase(res.handle);
    }
    AdapterEvent e;
    e.kind = EventKind::kDestroyResource;
    e.resource = res.handle;
    dispatch(e);
}
// A new swap chain or a resize (a resolution or upscaler change): what the adapter learned about the frame starts over.
void on_init_swapchain(swapchain* chain, bool) {
    note_back_buffers(chain);
    viewmodel_cover::reset();
    std::lock_guard lock(g_mutex);
    g_core.reset();
    // (what the adapter knew of each context is gone with it: every draw passed on again until the next bind or viewport)
    for (auto& [native, c] : g_contexts) c.matters.store(true, std::memory_order_relaxed);
}

class ReShadeRegistrar final : public Registrar {
public:
    void register_events() override {
        g_plane_signal = {};
        if (!g_core.first_person_plane(g_plane_signal)) g_plane_signal = {};
        g_draw_events = needs_draw_events(g_core.enabled(), g_plane_signal.source);
        if (g_draw_events) {
            reshade::register_event<reshade::addon_event::init_pipeline>(FW_TIMED(kResourceEvents, on_init_pipeline));
            reshade::register_event<reshade::addon_event::destroy_pipeline>(FW_TIMED(kResourceEvents, on_destroy_pipeline));
            reshade::register_event<reshade::addon_event::bind_pipeline>(FW_TIMED(kAdapterEvents, on_bind_pipeline));
            reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_bind_targets));
            reshade::register_event<reshade::addon_event::bind_viewports>(FW_TIMED(kAdapterEvents, on_viewports));
            reshade::register_event<reshade::addon_event::draw>(FW_TIMED(kAdapterEvents, on_draw));
            reshade::register_event<reshade::addon_event::draw_indexed>(FW_TIMED(kAdapterEvents, on_draw_indexed));
            reshade::register_event<reshade::addon_event::destroy_resource>(FW_TIMED(kResourceEvents, on_destroy_resource));
        }
        reshade::register_event<reshade::addon_event::present>(FW_TIMED(kPresentAdapter, on_present));
        reshade::register_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
        if (g_plane_signal.source == PlaneSignal::kTarget) {
            reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_plane_bind));
            reshade::register_event<reshade::addon_event::begin_render_pass>(FW_TIMED(kAdapterEvents, on_plane_pass));
            reshade::register_event<reshade::addon_event::barrier>(FW_TIMED(kAdapterEvents, on_plane_barrier));
        }
        g_registered = true;
    }
    void unregister_events() override {
        if (!g_registered) return;
        if (g_plane_signal.source == PlaneSignal::kTarget) {
            reshade::unregister_event<reshade::addon_event::barrier>(FW_TIMED(kAdapterEvents, on_plane_barrier));
            reshade::unregister_event<reshade::addon_event::begin_render_pass>(FW_TIMED(kAdapterEvents, on_plane_pass));
            reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_plane_bind));
        }
        reshade::unregister_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
        reshade::unregister_event<reshade::addon_event::present>(FW_TIMED(kPresentAdapter, on_present));
        if (g_draw_events) {
            reshade::unregister_event<reshade::addon_event::destroy_resource>(FW_TIMED(kResourceEvents, on_destroy_resource));
            reshade::unregister_event<reshade::addon_event::draw_indexed>(FW_TIMED(kAdapterEvents, on_draw_indexed));
            reshade::unregister_event<reshade::addon_event::draw>(FW_TIMED(kAdapterEvents, on_draw));
            reshade::unregister_event<reshade::addon_event::bind_viewports>(FW_TIMED(kAdapterEvents, on_viewports));
            reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_bind_targets));
            reshade::unregister_event<reshade::addon_event::bind_pipeline>(FW_TIMED(kAdapterEvents, on_bind_pipeline));
            reshade::unregister_event<reshade::addon_event::destroy_pipeline>(FW_TIMED(kResourceEvents, on_destroy_pipeline));
            reshade::unregister_event<reshade::addon_event::init_pipeline>(FW_TIMED(kResourceEvents, on_init_pipeline));
        }
        g_draw_events = false;
        g_registered = false;
    }
};
ReShadeRegistrar g_registrar;

}  // namespace

void init(HudSink hud_sink, ViewmodelWanted viewmodel_wanted, ViewmodelSink viewmodel_sink, FeedWanted feed_wanted) {
    const GameInfo game = this_game();
    std::lock_guard lock(g_mutex);
    g_hud_sink = std::move(hud_sink);
    g_vm_wanted = std::move(viewmodel_wanted);
    g_vm_sink = std::move(viewmodel_sink);
    g_feed_wanted = std::move(feed_wanted);
    g_logged_health = Health::kProbation;
    g_fast_events = config("AdapterFastEvents") != "0";
    g_discovery_aside_on = config("HudDiscoveryAside") != "0";
    g_learn_aside_on = config("HudLearnAside") != "0";
    g_match = select_adapter(table(), game, {});
    if (g_match >= 0 && table()[g_match].set_first_person_signal) table()[g_match].set_first_person_signal(config("AdapterFirstPersonSignal"));
    g_core.init(table(), game, config, g_registrar);
    g_target_details = !g_fast_events || g_core.needs_target_details();
    if (g_plane_signal.source != PlaneSignal::kNone) g_plane = std::make_unique<PlaneSource>(g_core, run_locked, g_vm_wanted);
    char text[200];
    if (g_core.active())
        std::snprintf(text, sizeof(text), "FrameWarp: game adapter %s (capabilities 0x%x, switched on 0x%x; draw events %s) - checking it before use",
                      g_core.name(), g_core.offered(), g_core.enabled(),
                      !g_draw_events ? "not needed" : g_fast_events ? "on, fast" : "on, every one (AdapterFastEvents=0)");
    else
        std::snprintf(text, sizeof(text), "FrameWarp: no game adapter for this game - nothing registered for one");
    diag_log(reshade::log::level::info, text);
    if (g_core.active() && g_core.descriptor() && g_core.descriptor()->start_probe) g_core.descriptor()->start_probe();
}

void shutdown() {
    std::lock_guard lock(g_mutex);
    if (g_core.descriptor() && g_core.descriptor()->stop_probe) g_core.descriptor()->stop_probe();
    if (g_core.descriptor() && g_core.descriptor()->remove_view_turn && (g_feed_installed || g_direct_running)) g_core.descriptor()->remove_view_turn();
    direct_camera::set_allowed(false);
    g_direct_running = g_direct_tried = false;
    g_direct_error = "not started";
    if (g_core.descriptor() && g_core.descriptor()->remove_foreground_mouse && g_fg_mouse_running) g_core.descriptor()->remove_foreground_mouse();
    g_fg_mouse_running = g_fg_mouse_tried = false;
    g_fg_mouse_error = "not started";
    input_feed::set_view_allowed(false);
    input_feed::end_view();
    input_feed::set_shared(nullptr);
    g_core.shutdown();
    g_plane.reset();  // (the producer's tap is taken back before - addon.cpp)
    for (auto& t : g_plane_targets) t = 0;
    g_hud_sink = nullptr;
    g_vm_wanted = nullptr;
    g_vm_sink = nullptr;
    g_feed_wanted = nullptr;
    input_feed::set_allowed(false);  // (the hook, if installed, stays: it passes the reads on unchanged)
    viewmodel_cover::reset();
    viewmodel_cover12::reset();
    g_back_buffers.clear();
    g_blend_states.clear();
    g_contexts.clear();
    g_contexts_gen.fetch_add(1);
}

FrameTap* viewmodel_tap() { return g_plane.get(); }

bool gives(Capability cap) {
    std::lock_guard lock(g_mutex);
    return g_core.gives(cap);
}

bool viewmodel_available() {
    if (!g_registered) return false;  // (no adapter: no lock taken)
    std::lock_guard lock(g_mutex);
    return g_core.active() && !g_core.faulted() && (g_core.offered() & g_core.enabled() & kCapFirstPerson) &&
           g_core.first_health() != Health::kDetached;
}

bool claims_back_buffer_hud(std::uint64_t resource) {
    if (!g_registered) return false;  // (no adapter: no lock taken)
    std::lock_guard lock(g_mutex);
    return g_core.gives(kCapHud) && g_back_buffers.count(resource) != 0;
}

HudAside hud_aside() {
    if (!g_registered) return {};  // (no adapter: no lock taken)
    bool gives_hud;
    {
        std::lock_guard lock(g_mutex);
        gives_hud = g_core.gives(kCapHud);
    }
    const HudAside now{gives_hud && g_discovery_aside_on, gives_hud && g_learn_aside_on};
    static HudAside said{};
    static int changes = 0;
    if ((now.discovery != said.discovery || now.learning != said.learning) && ++changes <= 40) {
        char text[240];
        std::snprintf(text, sizeof(text), "FrameWarp: game adapter %s the HUD - generic HUD discovery %s, HUD learning %s", gives_hud ? "gives" : "no longer gives",
                      now.discovery ? "stands aside" : g_discovery_aside_on ? "runs" : "runs (HudDiscoveryAside=0)",
                      now.learning ? "paused" : g_learn_aside_on ? "as set" : "as set (HudLearnAside=0)");
        diag_log(reshade::log::level::info, text);
    }
    said = now;
    return now;
}

GameTraits game_traits() { return adapters::game_traits(table(), this_game()); }

Status status() {
    std::lock_guard lock(g_mutex);
    Status s;
    s.name = g_core.name();
    const AdapterDescriptor* const d = g_core.descriptor() ? g_core.descriptor() : g_match >= 0 ? &table()[g_match] : nullptr;
    if (d) { s.match = d->name; s.short_name = d->short_name; }
    s.health = g_core.health();
    s.first_health = g_core.first_health();
    s.offered = g_core.offered();
    s.enabled = g_core.enabled();
    s.view_error = g_view_error;
    s.fg_mouse_error = g_fg_mouse_error;
    s.fg_mouse = g_fg_mouse_running ? mouse_observer::channel() : nullptr;
    s.direct_error = g_direct_error;
    return s;
}

void reset_switches() {
    auto reset = [](const std::string& key, const char* value) {
        if (!config(key).empty()) reshade::set_config_value(nullptr, "FrameWarp", key.c_str(), value);
    };
    reset("Adapter", "auto");
    for (int bit = 0; bit < kCapabilityCount; ++bit) reset(std::string("Adapter") + capability_name(bit), "1");
}

}  // namespace fw::adapters::host
