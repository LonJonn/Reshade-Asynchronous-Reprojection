#include "addon/adapters/host.hpp"
#include "addon/game_cost.hpp"
#include "addon/adapters/xray.hpp"
#include "addon/adapters/xray_input.hpp"
#include "addon/adapters/xray_mouse.hpp"
#include "addon/adapters/xray_view.hpp"
#include "addon/input_feed.hpp"
#include "addon/direct_camera.hpp"
#include "addon/diag.hpp"
#include "addon/streamline_hooks.hpp"
#include "addon/viewmodel_cover.hpp"
#include <reshade.hpp>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace fw::adapters::host {
namespace {

using namespace reshade::api;

// The adapters there are. An entry: {id, name, matches, create}.
const std::vector<AdapterDescriptor>& table() {
    static const std::vector<AdapterDescriptor> adapters = {
        {"xray", "X-Ray (S.T.A.L.K.E.R. Anomaly)", xray_matches, xray_create, xray_input::install, xray_view::install, xray_view::remove,
         xray_mouse::install, xray_mouse::remove, xray_view::install_camera},
    };
    return adapters;
}

HostCore g_core;
std::mutex g_mutex;  // (events come from the game's threads; only ever taken when the game has an adapter)
std::atomic<std::uint64_t> g_immediate{0};  // Direct3D 11: the immediate context's command list (from the present)
bool g_registered = false;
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
// The state the events are told with (under g_mutex): the swap chain's back buffers, each blend state's kind and whether it
// writes colour, and per context the blend state and pixel shader bound.
std::unordered_set<std::uint64_t> g_back_buffers;
struct BlendInfo {
    Blend blend = Blend::kNone;
    bool writes_colour = true;
};
std::unordered_map<std::uint64_t, BlendInfo> g_blend_states;
struct ContextState {
    BlendInfo blend;
    std::uint64_t pixel_shader = 0;
};
std::unordered_map<std::uint64_t, ContextState> g_contexts;

std::string config(const std::string& key) {
    char value[64]{};
    size_t size = sizeof(value);
    if (!reshade::get_config_value(nullptr, "FrameWarp", key.c_str(), value, &size)) return {};
    return value;
}

// An adapter's code runs under a structured exception guard: a fault inside one lets that adapter go for the run, the
// game carries on (fault_log's handler still notes the first-chance fault). No C++ objects in here (C2712).
struct Call { const AdapterEvent* event; bool first_person; };
void call_core(void* arg) {
    Call& c = *static_cast<Call*>(arg);
    g_core.on_event(*c.event);
    c.first_person = c.event->kind == EventKind::kDraw && g_core.first_person(*c.event);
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

// Returns whether the event was one of the adapter's first-person draws (kCapFirstPerson given).
bool dispatch(const AdapterEvent& event) {
    std::vector<HostCore::HudOut> hud;
    Call call{&event, false};
    {
        std::lock_guard lock(g_mutex);
        if (!g_core.active() || g_core.faulted()) return false;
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

AdapterEvent event_for(command_list* cmd, EventKind kind) {
    AdapterEvent e;
    e.kind = kind;
    e.context = cmd ? cmd->get_native() : 0;
    if (cmd && cmd->get_device()->get_api() == device_api::d3d11)
        e.deferred = g_immediate.load() != 0 && reinterpret_cast<std::uint64_t>(cmd) != g_immediate.load();
    e.streamline_frame = streamline_current_frame();
    return e;
}

TargetInfo target_of(device* dev, resource_view view) {
    TargetInfo t;
    if (!view.handle) return t;
    const resource res = dev->get_resource_from_view(view);
    if (!res.handle) return t;
    const resource_desc desc = dev->get_resource_desc(res);
    t.resource = res.handle;
    t.width = desc.texture.width;
    t.height = desc.texture.height;
    t.format = static_cast<std::uint32_t>(desc.texture.format);
    t.samples = desc.texture.samples;
    std::lock_guard lock(g_mutex);
    t.back_buffer = g_back_buffers.count(res.handle) != 0;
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
    std::lock_guard lock(g_mutex);
    ContextState& c = g_contexts[cmd->get_native()];
    if (om) {
        const auto it = g_blend_states.find(p.handle);
        c.blend = it != g_blend_states.end() ? it->second : BlendInfo{};
    }
    if (ps) c.pixel_shader = p.handle;
}

// Deferred contexts are passed on with e.deferred set: what they record reaches the GPU when the immediate context
// executes it, in an order the events do not show - each adapter decides whether that matters to what it looks for.
void on_bind_targets(command_list* cmd, uint32_t count, const resource_view* rtvs, resource_view dsv) {
    AdapterEvent e = event_for(cmd, EventKind::kBindTargets);
    device* dev = cmd->get_device();
    e.target_count = count < 8 ? count : 8;
    for (uint32_t i = 0; i < e.target_count; ++i) e.targets[i] = target_of(dev, rtvs[i]);
    e.depth = target_of(dev, dsv);
    dispatch(e);
}
void on_viewports(command_list* cmd, uint32_t first, uint32_t count, const viewport* viewports) {
    if (first != 0 || count == 0) return;
    AdapterEvent e = event_for(cmd, EventKind::kViewport);
    e.min_depth = viewports[0].min_depth;
    e.max_depth = viewports[0].max_depth;
    dispatch(e);
}
void draw_event(command_list* cmd, const viewmodel_cover::Draw& draw) {
    AdapterEvent e = event_for(cmd, EventKind::kDraw);
    e.vertices = draw.count;
    {
        std::lock_guard lock(g_mutex);
        const auto c = g_contexts.find(e.context);
        if (c != g_contexts.end()) {
            e.blend = c->second.blend.blend;
            e.writes_colour = c->second.blend.writes_colour;
            e.pixel_shader = c->second.pixel_shader;
        }
    }
    // (a first-person draw on the immediate context, the mask wanted: drawn again into the coverage first - on Direct3D 11 only,
    // the only context kind the replay knows; the replay takes only those at the back buffer's size)
    if (dispatch(e) && !e.deferred && cmd->get_device()->get_api() == device_api::d3d11 && g_vm_wanted && g_vm_wanted()) {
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
    {
        game_cost::Scope cost(game_cost::kWeaponPresent);  // (E028)
        viewmodel_present(queue, chain);
    }
    game_cost::Scope cost(game_cost::kCameraFeed);  // (E028)
    feed_present();
    direct_camera_present();
    foreground_mouse_present();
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
}

class ReShadeRegistrar final : public Registrar {
public:
    void register_events() override {
        reshade::register_event<reshade::addon_event::init_pipeline>(FW_TIMED(kResourceEvents, on_init_pipeline));
        reshade::register_event<reshade::addon_event::destroy_pipeline>(FW_TIMED(kResourceEvents, on_destroy_pipeline));
        reshade::register_event<reshade::addon_event::bind_pipeline>(FW_TIMED(kAdapterEvents, on_bind_pipeline));
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_bind_targets));
        reshade::register_event<reshade::addon_event::bind_viewports>(FW_TIMED(kAdapterEvents, on_viewports));
        reshade::register_event<reshade::addon_event::draw>(FW_TIMED(kAdapterEvents, on_draw));
        reshade::register_event<reshade::addon_event::draw_indexed>(FW_TIMED(kAdapterEvents, on_draw_indexed));
        reshade::register_event<reshade::addon_event::present>(FW_TIMED(kPresentAdapter, on_present));
        reshade::register_event<reshade::addon_event::destroy_resource>(FW_TIMED(kResourceEvents, on_destroy_resource));
        reshade::register_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
        g_registered = true;
    }
    void unregister_events() override {
        if (!g_registered) return;
        reshade::unregister_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
        reshade::unregister_event<reshade::addon_event::destroy_resource>(FW_TIMED(kResourceEvents, on_destroy_resource));
        reshade::unregister_event<reshade::addon_event::present>(FW_TIMED(kPresentAdapter, on_present));
        reshade::unregister_event<reshade::addon_event::draw_indexed>(FW_TIMED(kAdapterEvents, on_draw_indexed));
        reshade::unregister_event<reshade::addon_event::draw>(FW_TIMED(kAdapterEvents, on_draw));
        reshade::unregister_event<reshade::addon_event::bind_viewports>(FW_TIMED(kAdapterEvents, on_viewports));
        reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(FW_TIMED(kAdapterEvents, on_bind_targets));
        reshade::unregister_event<reshade::addon_event::bind_pipeline>(FW_TIMED(kAdapterEvents, on_bind_pipeline));
        reshade::unregister_event<reshade::addon_event::destroy_pipeline>(FW_TIMED(kResourceEvents, on_destroy_pipeline));
        reshade::unregister_event<reshade::addon_event::init_pipeline>(FW_TIMED(kResourceEvents, on_init_pipeline));
        g_registered = false;
    }
};
ReShadeRegistrar g_registrar;

}  // namespace

void init(HudSink hud_sink, ViewmodelWanted viewmodel_wanted, ViewmodelSink viewmodel_sink, FeedWanted feed_wanted) {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::lock_guard lock(g_mutex);
    g_hud_sink = std::move(hud_sink);
    g_vm_wanted = std::move(viewmodel_wanted);
    g_vm_sink = std::move(viewmodel_sink);
    g_feed_wanted = std::move(feed_wanted);
    g_logged_health = Health::kProbation;
    g_core.init(table(), GameInfo{exe}, config, g_registrar);
    char text[200];
    if (g_core.active())
        std::snprintf(text, sizeof(text), "FrameWarp: game adapter %s (capabilities 0x%x, switched on 0x%x) - checking it before use",
                      g_core.name(), g_core.offered(), g_core.enabled());
    else
        std::snprintf(text, sizeof(text), "FrameWarp: no game adapter for this game - nothing registered for one");
    diag_log(reshade::log::level::info, text);
}

void shutdown() {
    std::lock_guard lock(g_mutex);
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
    g_hud_sink = nullptr;
    g_vm_wanted = nullptr;
    g_vm_sink = nullptr;
    g_feed_wanted = nullptr;
    input_feed::set_allowed(false);  // (the hook, if installed, stays: it passes the reads on unchanged)
    viewmodel_cover::reset();
    g_back_buffers.clear();
    g_blend_states.clear();
    g_contexts.clear();
}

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

Status status() {
    std::lock_guard lock(g_mutex);
    Status s;
    s.name = g_core.name();
    s.health = g_core.health();
    s.first_health = g_core.first_health();
    s.offered = g_core.offered();
    s.enabled = g_core.enabled();
    s.view_error = g_view_error;
    s.fg_mouse_error = g_fg_mouse_error;
    s.fg_mouse = g_fg_mouse_running ? xray_mouse::channel() : nullptr;
    s.direct_error = g_direct_error;
    return s;
}

}  // namespace fw::adapters::host
