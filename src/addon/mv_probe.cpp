#include "addon/mv_probe.hpp"
#include "addon/event_list.hpp"
#include "addon/game_cost.hpp"
#include "addon/producer.hpp"
#include <reshade.hpp>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>
#include "addon/diag.hpp"

namespace fw::mv_probe {
namespace {
using namespace reshade::api;

bool g_search = false;
std::atomic<bool> g_paused{false};
// The motion search's candidates: id = position + 1 for as long as the game lives. A candidate is what a target is, not which object: its format, its size, and
// its place among the targets of that shape in the frame - `res` is whichever object that is now. RE Engine on Direct3D 12 makes its targets anew every
// few frames: by the object, Requiem's motion was found and lost 38 times in a session, and the ids ran past 2000.
struct Candidate { std::uint64_t res = 0; std::uint32_t w = 0, h = 0; int age = 0; std::uint32_t format = 0, nth = 0; };
// (age: motion_step calls since it was last seen. The game's lists and the present run on their own threads: a frame's write can land just after the call of its frame,
// two writes in one call's time and none in the next - each such frame taken for a menu, no motion: Enshrouded's turn went 3.7, 0, 3.9, 0, the camera shook wildly)
constexpr int kSeenWithin = 8;  // (a stopgap: calls)
// What was found in an earlier run ([FrameWarp] MotionTarget, format:width in % of the depth's): those are tried first, and judged as any other. A hint, so
// that the next start does not go through every target: a game changed by an update simply falls through to the search.
std::uint32_t g_saved_format = 0, g_saved_width = 0;
std::uint32_t g_saved_id = 0;  // (the candidate already written down)
std::mutex g_search_mutex;
std::vector<Candidate> g_candidates;
Producer* g_producer = nullptr;
std::atomic<std::uint32_t> g_wanted{0};  // (Direct3D 12: the candidate to copy when the game finishes writing it)
// (Direct3D 11: the wanted candidate drawn into since the last motion_step - a clear after that is the frame's end, its content this frame's - and whether
// this thread has it bound to draw into)
std::atomic<bool> g_wanted_drawn{false};
thread_local bool tl_wanted_bound = false;
std::vector<std::pair<std::uint64_t, std::uint32_t>> g_this_frame;  // (the targets seen since the last motion_step, and their candidates; 0: not one)
std::uint32_t g_depth_width = 0;  // (a change of it is a change of resolution: every target is another now)
std::size_t g_trying = 0;
int g_held = 0;
constexpr std::size_t kMaxCandidates = 64;
int g_unseen = 0;
constexpr int kUnseenFrames = 36000;  // (a stopgap: 10 minutes at 60 fps)
constexpr int kHeldFrames = 30;  // (each candidate's turn, in game frames: a new format costs a new texture, so not every frame)
constexpr int kHintFrames = 1800;  // (a stopgap: a minute or less, the found target needs 96 frames that move)
int g_hint_frames = 0;
int g_listed_frames = 0;
bool holds_motion(format f) {
    switch (f) {
        case format::r16g16b16a16_snorm: case format::r16g16b16a16_float: case format::r16g16b16a16_unorm: case format::r16g16b16a16_typeless:
        case format::r16g16_float: case format::r16g16_snorm: case format::r16g16_unorm: case format::r16g16_typeless:
        case format::r32g32_float: case format::r32g32_typeless: case format::r32g32b32a32_float: case format::r32g32b32a32_typeless:
        case format::r10g10b10a2_unorm: case format::r10g10b10a2_typeless: case format::r8g8_snorm: case format::r8g8_unorm: case format::r8g8_typeless:
            return true;
        default: return false;
    }
}
// The candidate this target is, this frame (0: none). Under g_search_mutex.
std::uint32_t note_target(device* dev, resource r) {
    for (const auto& seen : g_this_frame) if (seen.first == r.handle) return seen.second;
    const resource_desc d = dev->get_resource_desc(r);
    const std::uint32_t f = static_cast<std::uint32_t>(d.texture.format);
    std::uint32_t id = 0;
    if (d.type == resource_type::texture_2d && holds_motion(d.texture.format) && d.texture.samples == 1) {
        std::uint32_t nth = 0;
        for (const auto& seen : g_this_frame) {
            if (!seen.second) continue;
            const Candidate& c = g_candidates[seen.second - 1];
            nth += c.format == f && c.w == d.texture.width && c.h == d.texture.height ? 1 : 0;
        }
        for (std::size_t i = 0; i < g_candidates.size() && !id; ++i) {
            Candidate& c = g_candidates[i];
            if (c.format == f && c.w == d.texture.width && c.h == d.texture.height && c.nth == nth) { c.res = r.handle; c.age = 0; id = std::uint32_t(i) + 1; }
        }
        if (!id && g_candidates.size() < kMaxCandidates) {
            g_candidates.push_back({r.handle, d.texture.width, d.texture.height, 0, f, nth});
            id = std::uint32_t(g_candidates.size());
        }
    }
    g_this_frame.push_back({r.handle, id});
    return id;
}
void on_bind(command_list* cmd, uint32_t n, const resource_view* rtvs, resource_view) {
    bool wanted_bound = false;
    if (g_search && !g_paused.load(std::memory_order_relaxed) && cmd && rtvs) {
        device* dev = cmd->get_device();
        std::lock_guard<std::mutex> lock(g_search_mutex);
        for (uint32_t i = 0; i < n; ++i) {
            if (!rtvs[i].handle) continue;
            const resource r = dev->get_resource_from_view(rtvs[i]);
            if (!r.handle) continue;
            const std::uint32_t id = note_target(dev, r);
            wanted_bound = wanted_bound || (id && id == g_wanted.load(std::memory_order_relaxed));
        }
    }
    tl_wanted_bound = wanted_bound;
}
// Vulkan games are not searched: their motion comes from XPAR's own estimate. Found, a Vulkan game's own made it worse in both games seen (2026-11-04):
// Enshrouded's target held the frame before's motion or none on most frames, DOOM Eternal's is drawn only on what moves. Tried again 2026-11-06 with the
// right depth and camera: refused as late again.
// Direct3D 12: render targets and what compute shaders write alike show here - the game's own barrier from writing to reading says it is done with it
// this frame, and the state it is in. (Binds alone would miss compute, and at the frame's end the state is not known.)
void on_barrier(command_list* cmd, uint32_t n, const resource* resources, const resource_usage* before, const resource_usage* after) {
    if (!g_search || g_paused.load(std::memory_order_relaxed) || !cmd || !resources || !before || !after) return;
    device* dev = cmd->get_device();
    if (dev->get_api() != device_api::d3d12) return;
    constexpr auto kWriting = resource_usage::render_target | resource_usage::unordered_access;
    constexpr auto kReading = resource_usage::shader_resource_pixel | resource_usage::shader_resource_non_pixel;
    for (uint32_t i = 0; i < n; ++i) {
        if (!resources[i].handle || static_cast<uint32_t>(before[i] & kWriting) == 0 || static_cast<uint32_t>(after[i] & kWriting) != 0 ||
            after[i] == resource_usage::undefined || static_cast<uint32_t>(after[i] & kReading) == 0) continue;
        const resource r = resources[i];
        std::uint32_t id = 0;
        {
            std::lock_guard<std::mutex> lock(g_search_mutex);
            id = note_target(dev, r);
        }
        if (g_producer && id && id == g_wanted.load(std::memory_order_relaxed))
            g_producer->on_motion_written_d3d12(reinterpret_cast<ID3D12Resource*>(r.handle), static_cast<D3D12_RESOURCE_STATES>(after[i]),
                                                reinterpret_cast<ID3D12GraphicsCommandList*>(cmd->get_native()), id);
    }
}
// Direct3D 11: a game that clears its G-buffer at the end of the frame, before its present (EDF6), leaves nothing in it to copy at the present - the
// wanted candidate is taken at its clear instead, if it was drawn into this frame (a clear before the frame's draws holds the frame before's).
bool on_search_draw(command_list*, uint32_t, uint32_t, uint32_t, uint32_t) {
    if (tl_wanted_bound) g_wanted_drawn.store(true, std::memory_order_relaxed);
    return false;
}
bool on_search_draw_indexed(command_list*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
    if (tl_wanted_bound) g_wanted_drawn.store(true, std::memory_order_relaxed);
    return false;
}
bool on_search_clear(command_list* cmd, resource_view rtv, const float*, uint32_t, const rect*) {
    if (!g_search || !g_producer || !cmd || !rtv.handle || g_paused.load(std::memory_order_relaxed) || !g_wanted_drawn.load(std::memory_order_relaxed)) return false;
    device* dev = cmd->get_device();
    if (!dev || dev->get_api() != device_api::d3d11) return false;
    const resource r = dev->get_resource_from_view(rtv);
    const std::uint32_t wanted = g_wanted.load(std::memory_order_relaxed);
    if (!r.handle || !wanted) return false;
    {
        std::lock_guard<std::mutex> lock(g_search_mutex);
        if (std::none_of(g_this_frame.begin(), g_this_frame.end(), [&](const auto& seen) { return seen.first == r.handle && seen.second == wanted; })) return false;
    }
    // (once per drawing: a second clear of it finds it blank, and draws after the clear make the copy old - see MotionStep::drawn)
    g_wanted_drawn.store(false, std::memory_order_relaxed);
    g_producer->on_motion_cleared_d3d11(reinterpret_cast<ID3D11Resource*>(r.handle), reinterpret_cast<ID3D11DeviceContext*>(cmd->get_native()));
    return false;
}
// (the object gone: the candidate waits for the next one)
void on_destroy_resource(device*, resource r) {
    std::lock_guard<std::mutex> lock(g_search_mutex);
    for (Candidate& c : g_candidates) if (c.res == r.handle) c.res = 0;
    for (auto& seen : g_this_frame) if (seen.first == r.handle) seen.first = 0;
}
}  // namespace

MotionStep motion_step(bool found, std::uint32_t found_candidate, std::uint32_t min_width, const std::uint64_t* ruled_out) {
    MotionStep out;
    if (!g_search) return out;
    std::lock_guard<std::mutex> lock(g_search_mutex);
    g_paused = false;
    const bool resized = g_depth_width && g_depth_width != min_width;
    g_depth_width = min_width;
    if (found) {
        const bool known = found_candidate && found_candidate <= g_candidates.size();
        if (known && !resized && g_candidates[found_candidate - 1].age <= kSeenWithin && g_candidates[found_candidate - 1].res) {
            const Candidate& c = g_candidates[found_candidate - 1];
            out.motion = resource{c.res};
            out.id = found_candidate;
            g_unseen = 0;
            if (found_candidate != g_saved_id) {
                g_saved_id = found_candidate;
                g_saved_format = c.format;
                g_saved_width = min_width ? c.w * 100 / min_width : 0;
                char text[32];
                std::snprintf(text, sizeof(text), "%u:%u", g_saved_format, g_saved_width);
                reshade::set_config_value(nullptr, "FrameWarp", "MotionTarget", static_cast<const char*>(text));
            }
        }
        // (another resolution, or not drawn for a very long while - never for a menu or a pause, the game comes back to it)
        // (or its format drawn at another size: dynamic resolution, Enshrouded's motion from 1432x780 to 1920x1080 in a session)
        else {
            bool resized_target = false;
            if (known)
                for (const Candidate& c : g_candidates)
                    resized_target = resized_target || (c.format == g_candidates[found_candidate - 1].format && c.age <= kSeenWithin && c.w != g_candidates[found_candidate - 1].w);
            if (!known || resized || (resized_target && ++g_unseen > kSeenWithin * 8) || ++g_unseen > kUnseenFrames) { out.lost = true; g_unseen = 0; g_held = 0; g_hint_frames = 0; }
        }
    } else if (!g_candidates.empty()) {
        // (the next one this frame drew, of a size that can be motion - down to a quarter of the depth's width: with an upscaler the game renders a third of the picture, and motion comes at that size, XeSS Ultra Performance at 4K - not ruled out)
        const auto out_of_it = [&](std::size_t i) { return i + 1 < 256 && (ruled_out[(i + 1) / 64] >> ((i + 1) % 64) & 1) != 0; };
        if (++g_held > kHeldFrames || out_of_it(g_trying % g_candidates.size())) { g_held = 0; ++g_trying; }
        const auto saved = [&](const Candidate& c) { return g_saved_format && c.format == g_saved_format; };  // (not by its size: that changes with the render scale)
        // (first for a while, not for good: a saved format can be another target's in this session, and judging a target against the others needs the others tried)
        const bool hinted = g_saved_format && g_hint_frames < kHintFrames;
        g_hint_frames += hinted ? 1 : 0;
        for (int pass = hinted ? 0 : 1; pass < 2 && !out.probe.handle; ++pass)
            for (std::size_t k = 0; k < g_candidates.size(); ++k) {
                const std::size_t i = (g_trying + k) % g_candidates.size();
                const Candidate& c = g_candidates[i];
                if (c.res && c.age <= kSeenWithin && c.w * 4 >= min_width && !out_of_it(i) && (pass || saved(c))) { out.probe = resource{c.res}; out.candidate = out.id = std::uint32_t(i) + 1; g_trying = i; break; }
            }
    }
    if (!found && !g_candidates.empty() && ++g_listed_frames == 1800) {
        // (which candidate is which, for the presenter's "motion search:" lines)
        char item[96];
        std::string text = "XPAR: motion search candidates (id format WxH, frames since drawn):";
        for (std::size_t i = 0; i < g_candidates.size() && text.size() < 1800; ++i) {
            const Candidate& c = g_candidates[i];
            if (!c.res || c.age > kHeldFrames) continue;
            std::snprintf(item, sizeof(item), " %zu %u %ux%u %d;", i + 1, unsigned(c.format), c.w, c.h, int(c.age));
            text += item;
        }
        fw::diag_log(reshade::log::level::info, text.c_str());
        g_listed_frames = 0;
    }
    for (Candidate& c : g_candidates) ++c.age;
    g_this_frame.clear();
    out.drawn = g_wanted_drawn.exchange(false, std::memory_order_relaxed);
    g_wanted.store(out.id, std::memory_order_relaxed);
    return out;
}
void pause() {
    if (!g_search || g_paused.exchange(true)) return;
    std::lock_guard<std::mutex> lock(g_search_mutex);
    g_wanted.store(0, std::memory_order_relaxed);
    g_this_frame.clear();
    g_held = 0;
}
void set_producer(Producer* producer) { g_producer = producer; }
bool wants_copyable(format f, resource_usage usage) {
    return g_search && holds_motion(f) && (usage & (resource_usage::render_target | resource_usage::unordered_access)) != 0;
}

using Events = EventList<FW_ON(bind_render_targets_and_depth_stencil, kMotionProbeEvents, on_bind),
    FW_ON(destroy_resource, kResourceEvents, on_destroy_resource), FW_ON(barrier, kMotionProbeEvents, on_barrier),
    FW_ON(draw, kMotionProbeEvents, on_search_draw), FW_ON(draw_indexed, kMotionProbeEvents, on_search_draw_indexed),
    FW_ON(clear_render_target_view, kMotionProbeEvents, on_search_clear)>;
void init() {
    char value[8] = {};
    size_t size = sizeof(value);
    // (on by default since 2.2; MotionSearch=0 turns it off)
    g_search = !(reshade::get_config_value(nullptr, "FrameWarp", "MotionSearch", value, &size) && value[0] == '0');
    char target[32] = {};
    size = sizeof(target);
    if (g_search && reshade::get_config_value(nullptr, "FrameWarp", "MotionTarget", target, &size) && std::sscanf(target, "%u:%u", &g_saved_format, &g_saved_width) != 2)
        g_saved_format = g_saved_width = 0;
    if (!g_search) return;
    Events::add();
}
void shutdown() {
    if (!g_search) return;
    Events::remove();
}
}  // namespace fw::mv_probe
