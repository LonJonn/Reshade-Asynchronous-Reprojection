#pragma once
#include "presenter/latewarp_session.hpp"
#include "presenter/play_judge.hpp"
#include "presenter/presenter_runtime.hpp"

namespace fw::presenter {

// Video memory, logged when it moves: the adapter's total dedicated usage (all processes, via the
// "GPU Adapter Memory" counters) and the presenter's own usage and budget.
struct VramMonitor {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    wchar_t luid_tag[64]{};
    double last_log = 0, logged_total = -1, last_poll = 0;
    // (the latest reading, every 2 s; pressure_until: the warning holds 10 s past the last tight reading)
    double total_mb = -1, size_mb = 0, own_mb = 0, budget_mb = 0, pressure_until = -1;
    void init(const LUID& luid) {
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
        DXGI_ADAPTER_DESC1 desc{};
        if (adapter && SUCCEEDED(adapter->GetDesc1(&desc))) size_mb = double(desc.DedicatedVideoMemory) / 1048576.0;
        std::swprintf(luid_tag, 64, L"luid_0x%08lX_0x%08lX", static_cast<unsigned long>(luid.HighPart), luid.LowPart);
        if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &counter) == ERROR_SUCCESS)
            PdhCollectQueryData(query);
        else counter = nullptr;
    }
    double adapter_total_mb() {
        if (!counter || PdhCollectQueryData(query) != ERROR_SUCCESS) return -1;
        DWORD size = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr);
        if (!size) return -1;
        std::vector<unsigned char> buffer(size);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS) return -1;
        double total = 0;
        for (DWORD i = 0; i < count; ++i)
            if (_wcsnicmp(items[i].szName, luid_tag, wcslen(luid_tag)) == 0) total += items[i].FmtValue.doubleValue;
        return total / (1024.0 * 1024.0);
    }
    // (inside the game the process's use and budget are the game's and XPAR's together - the right ones for the guard:
    // its steps free XPAR's part of them)
    static const char* who() { return "presenter"; }
    // (fast: every 0.25 s instead of 2 - while the memory guard has let something go, so it comes back as soon as there is room)
    void poll(double now, const char* reason = nullptr, bool fast = false) {
        if (!reason && now - last_poll < (fast ? 0.25 : 2.0)) return;
        last_poll = now;
        const double total = adapter_total_mb();
        DXGI_QUERY_VIDEO_MEMORY_INFO own{};
        if (adapter) adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &own);
        total_mb = total; own_mb = own.CurrentUsage / 1048576.0; budget_mb = own.Budget / 1048576.0;
        // Windows shrinks a process's budget when the GPU's memory runs out: less than a quarter of headroom
        // left means the game and XPAR together no longer fit (they start to stutter and drop frames). So does
        // the card itself being 95% full, whatever XPAR's own budget says (DOOM Eternal at 4K on an 8 GB card:
        // 7.7 of 8 GB in use, XPAR's budget briefly tight and then roomier again - the warning came and went
        // within 10 s while both kept stuttering, at 10 game fps).
        const bool own_tight = own.Budget && double(own.Budget) < double(own.CurrentUsage) * 1.25;
        const bool card_full = size_mb > 0 && total > 0 && total >= 0.95 * size_mb;
        if (own_tight || card_full) {
            if (pressure_until < now) logf("vram nearly full: %s %.0f MB of a %.0f MB budget, adapter %.0f of %.0f MB in use", who(), own_mb, budget_mb,
                                           total, size_mb);
            pressure_until = now + 30.0;
        }
        if (!reason && std::abs(total - logged_total) < 100 && now - last_log < 30.0) return;
        logf("vram%s%s: adapter %.0f MB used (all processes) | %s %.0f MB, budget %.0f MB", reason ? " at " : "", reason ? reason : "",
             total, who(), own.CurrentUsage / 1048576.0, own.Budget / 1048576.0);
        logged_total = total; last_log = now;
    }
};

// Scale that maps the game's motion vectors to uv (per axis), measured against the camera-only motion of
// every pixel. Only frames that fit almost perfectly count (cuts, camera animations and large moving
// areas do not), and the scale locks once several agree. Motion vectors in render pixels (Unreal) are
// recognised and then follow the render resolution, so DLSS preset changes need no relearning.
struct MotionVectorScale {
    double quality = 0, moving_fraction = 0;
    bool valid = false, pixel_units = false;
    double locked[2] = {};     // uv per unit (generic) or +-1 per render pixel (pixel units)
    double candidate[2] = {};
    bool candidate_pixels = false;
    int agree = 0;
    // Returns true when the locked value changed.
    bool add(const MotionFit& f, double render_w, double render_h) {
        if (f.samples < 1000) return false;
        moving_fraction = f.moving / f.samples;
        if ((f.cc[0] + f.cc[1]) / f.samples < 1e-8) return false;  // camera nearly still: no information
        double scale[2], q = 1;
        for (int k = 0; k < 2; ++k) {
            if (f.gg[k] <= 0 || f.cc[k] <= 0) return false;
            scale[k] = f.gc[k] / f.gg[k];
            const double residual = scale[k] * scale[k] * f.gg[k] - 2 * scale[k] * f.gc[k] + f.cc[k];
            q = std::min(q, 1.0 - residual / f.cc[k]);
        }
        quality = q;
        if (q < 0.97) return false;
        const double px = scale[0] * render_w, py = scale[1] * render_h;
        const bool pixels = std::fabs(std::fabs(px) - 1) < 0.03 && std::fabs(std::fabs(py) - 1) < 0.03;
        double value[2] = {pixels ? (px > 0 ? 1.0 : -1.0) : scale[0], pixels ? (py > 0 ? 1.0 : -1.0) : scale[1]};
        // Other common conventions: motion vectors already in uv (scale 1, RE Engine) or in NDC (0.5).
        if (!pixels)
            for (const double unit : {1.0, 0.5})
                if (std::fabs(std::fabs(scale[0]) / unit - 1) < 0.05 && std::fabs(std::fabs(scale[1]) / unit - 1) < 0.05) {
                    value[0] = scale[0] > 0 ? unit : -unit;
                    value[1] = scale[1] > 0 ? unit : -unit;
                    break;
                }
        const bool same = candidate[0] != 0 && pixels == candidate_pixels &&
                          std::fabs(value[0] / candidate[0] - 1) < 0.05 && std::fabs(value[1] / candidate[1] - 1) < 0.05;
        agree = same ? agree + 1 : 1;
        if (!same) { candidate[0] = value[0]; candidate[1] = value[1]; candidate_pixels = pixels; }
        // Compared in uv units: the same scale can come out as "render pixels" in one window and as a
        // slightly different custom value in the next; only a real change (> 5%) relocks, or an exact
        // render-pixel match replacing a custom value.
        const double uv_new[2] = {pixels ? value[0] / render_w : value[0], pixels ? value[1] / render_h : value[1]};
        const double uv_old[2] = {pixel_units ? locked[0] / render_w : locked[0], pixel_units ? locked[1] / render_h : locked[1]};
        const bool differs = !valid || (pixels && !pixel_units) || std::fabs(uv_new[0] / uv_old[0] - 1) > 0.05 ||
                             std::fabs(uv_new[1] / uv_old[1] - 1) > 0.05;
        if (differs && agree >= (valid ? 10 : 3)) {
            locked[0] = candidate[0]; locked[1] = candidate[1]; pixel_units = candidate_pixels; valid = true;
            return true;
        }
        return false;
    }
    double scale(int axis, double render_size) const { return pixel_units ? locked[axis] / render_size : locked[axis]; }
};

// The camera search on a thread of its own, one pair of frames at a time: they go together, so a frame it is busy for costs nothing but that frame.
struct CameraSearchWorker {
    std::atomic<bool> busy{false};
    std::vector<CameraSearch::Point> points;
    std::vector<MatrixCandidate> before2, before, now;
    double w = 1, h = 1;
    CameraSearch search;
    std::atomic<std::uint32_t> places[CameraSearch::kPlaces] = {};
    std::atomic<bool> turned{false}, ahead{false};
    std::atomic<int> held_state{0};
    std::atomic<bool> forget{false};  // (set on a change of source: what was learned is dropped before the next judgement)
    HANDLE wake = nullptr;
    void start() {
        busy.store(true, std::memory_order_release);
        if (!wake) {
            wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            std::thread([this] {
                for (;;) {
                    WaitForSingleObject(wake, INFINITE);
                    if (forget.exchange(false, std::memory_order_acq_rel)) search = CameraSearch{};
                    search.judge(before2, before, now, points, w, h);
                    const auto best = search.places();
                    turned.store(search.depth_turned(), std::memory_order_release);
                    ahead.store(search.ahead(), std::memory_order_release);
                    held_state.store(search.held_state(), std::memory_order_release);
                    for (std::size_t k = 0; k < CameraSearch::kPlaces; ++k) places[k].store(k < best.size() ? best[k] : 0, std::memory_order_release);
                    if (search.judged() % 300 == 0) {
                        const CameraSearch::Seen s = search.seen();
                        logf("camera search: %d pairs of frames judged, %zu places win%s; of the last %d: a frame's best value %.2f (median), %d reached %.2f; places in both frames %.0f, pairs tried %.0f (medians); this frame's values better than the frame before's by %+.2f (summed), wins this frame's %lld, the frame before's %lld",
                             search.judged(), best.size(), search.ahead() ? " (values a frame ahead)" : "", s.frames, s.top, s.winning, CameraSearch::kWin, s.paired, s.tried, search.lead(), search.wins(0), search.wins(1));
                    }
                    busy.store(false, std::memory_order_release);
                }
            }).detach();
        }
        SetEvent(wake);
    }
};

// Predicts vblanks from DXGI frame statistics of our own swapchain (the display it is shown on).
struct VblankClock {
    std::int64_t ref_qpc = 0;
    UINT ref_count = 0;
    double period = 0;  // QPC ticks per refresh
    // The display's refresh rate from its current mode (set_display_hz): the period is that, exactly, and our
    // presents only tell when the refreshes happen. (Measured from the presents alone, a first estimate taken
    // from stale statistics could lock the period to a wrong rate until the next pause.)
    double display_period = 0;
    void set_display_hz(double hz) {
        const double p = hz > 1.0 ? double(g_qpc_frequency) / hz : 0.0;
        if (p > 0 && (display_period <= 0 || std::fabs(p / display_period - 1.0) > 1e-4)) period = p;
        display_period = p;
    }
    void update(const Renderer::PresentStats& st) {
        if (st.hr != S_OK || !st.sync_qpc || !st.sync_refresh) return;
        if (display_period > 0) {
            period = display_period;
            ref_qpc = st.sync_qpc; ref_count = st.sync_refresh;  // (a real refresh time: the phase)
            return;
        }
        if (!ref_qpc || st.sync_refresh < ref_count) { ref_qpc = st.sync_qpc; ref_count = st.sync_refresh; return; }
        const UINT refreshes = st.sync_refresh - ref_count;
        if (refreshes >= 60) {  // measure over >= half a second, then move the reference forward
            const double p = double(st.sync_qpc - ref_qpc) / double(refreshes);
            // Stale statistics (e.g. while the window was hidden) can pair an old timestamp with a new
            // refresh count: ignore measurements that disagree with the estimate by more than 2%.
            if (p > 0 && p < 0.1 * g_qpc_frequency && (period <= 0 || std::fabs(p / period - 1.0) < 0.02))
                period = period > 0 ? period + (p - period) * 0.2 : p;
            ref_qpc = st.sync_qpc; ref_count = st.sync_refresh;
        } else if (period <= 0 && refreshes >= 2) {
            period = double(st.sync_qpc - ref_qpc) / double(refreshes);
        }
    }
    bool valid() const { return ref_qpc && period > 0; }
    std::int64_t next_after(std::int64_t t) const {
        const double k = std::ceil(double(t - ref_qpc) / period);
        return ref_qpc + static_cast<std::int64_t>(k * period);
    }
};

// Owned by the render thread. One instance spans the presenter session.
struct LoopState {
    void run();
    void exit_if_device_lost();
    void learn_from_fit(const MotionFit& fit);
    bool take_in(int newest, const Settings& settings);
    bool take_in_finish(const Settings& settings);
    void take_engine_time(const CameraUpdate& update, const Settings& settings);
    bool take_in_start(int newest, const Settings& settings);
    int find_newest();
    bool wait_for_refresh(const Settings& settings, bool generation_aside, bool latewarp_aside);
    void resync_pacing();
    void update_latency_and_lead(const Settings& settings, bool same_picture, bool warped, const Prediction& applied, double now);
    void configure_pose(const Settings& settings);
    void judge_play(const CameraBasis& aim, bool cut, std::uint32_t epoch, bool estimated, bool trusted, const Settings& settings);
    // The player is not in play - an adapter's word, else the presenter's own judgement: the frame is shown as the game made it.
    bool not_in_play() const { return sh.game_play == kPlayNot || (sh.game_play == kPlayUnknown && play_judge.held()); }
    Prediction predict_target_camera(const Settings& settings, double now);
    void update_viewmodel_status(const Settings& settings);
    void write_output_csv(const Settings& settings, bool same_picture, bool warped, const Prediction& applied,
                          const HybridDecision& hybrid_decision, bool hybrid_vm_used, int mark);
    void poll_renderer_notes_and_fit(double now);
    void publish_periodic_status(const Settings& settings, bool warped, const HybridDecision& hybrid_decision, double now);
    int handle_capture_keys(const Settings& settings);
    bool service_latewarp();
    WarpResult evaluate_latewarp(ID3D12GraphicsCommandList* list, const Settings& settings, const Prediction& p, double now);

    Shared& sh = *g_app.shared;
    OutputEffects fx;  // (before the renderer: it outlives it - see Renderer::set_output_effects)
    Renderer renderer;
    std::string error;
    std::uint32_t fx_state = 0;
    LONG fx_serial = 0;
    bool fx_drawing = false;
    VramMonitor vram;
    fw::MemoryGuard memory_guard;
    bool guard_was_enabled = false;
    LatewarpSession session;

    struct Held { int slot; std::uint64_t release_value; };
    std::vector<Held> held;
    IngestedSource source{};
    Camera source_camera{};
    CameraBasis source_basis{};
    CameraUpdate source_update{};
    RenderHistory render_history;
    double source_time = 0;
    double source_presented = 0;  // (when it came, whatever its time - EngineClock moves that)
    FrameClock frame_clock;
    EngineClock engine_clock;
    PlayJudge play_judge;
    std::uint64_t source_frame = 0;
    std::uint64_t fill_frame = 0;  // (the last frame renderer.fill_behind_hands took)
    FillRule fill_rule;            // whether it is asked to at all
    std::uint32_t fill_said = FillRule::kProving, fill_same = 0;  // (the log: what it said last, and for how many frames it has been otherwise)
    bool first_eval = false;
    std::uint32_t last_reset = 0;
    double stat_start = 0, last_profile_save = 0;
    std::uint32_t stat_frames = 0, stat_sources = 0;
    VblankClock vblank;
    std::int64_t wake_qpc = 0;
    std::int64_t last_target_vblank = 0;
    bool pacing_paused = false;
    bool device_loss_logged = false;
    MotionVectorScale mv_scale;
    bool dump_requested = false;
    // E070: Ctrl+Shift+D while stepped aside for the game's frame generation: until then the frames are taken in as if not, the window
    // staying hidden, and the capture starts at fg_capture_from (the frames before it are from before the pause).
    double fg_capture_from = 0, fg_capture_until = 0;
    int fg_series_left = 0;  // (one press asks for several, see poll_generation_capture)
    double fg_series_next = 0;
    void poll_generation_capture(const Settings& settings);
    int dump_stage = 0;              // Ctrl+Shift+D: 1, 2 = frames kept so far; written on the game frame after dump_after
    std::uint64_t dump_after = 0;
    struct DumpFrame { std::uint64_t frame = 0; double time = 0; Camera cam{}; IngestedSource s; double mv[2] = {}; bool mv_valid = false; };
    DumpFrame dump_frames[3];        // (oldest first)
    std::deque<std::pair<std::uint64_t, double>> frame_times;  // game frame -> its time (source_time), recent ones
    std::uint64_t shown_frame = 0;
    bool source_has_sim = false;     // (the frame says when it was simulated, not only when it was presented)
    bool was_enabled = false;        // ("Enable reprojection", for the frame generation message)
    double last_pause_log = 0;
    // The picture presented last, when it was a frame shown as it is (0: anything else): the same again is
    // not drawn (see skip_frame).
    std::uint64_t as_is_frame = 0;
    std::uint32_t as_is_w = 0, as_is_h = 0;
    bool presented_last = true, paced_last = false;
    double enabled_since = 0;
    CameraCheck camera_check;        // the game's own camera against its motion vectors
    int poor_estimate_windows = 0;   // ...and, once it was found unusable, whether the estimate does any better
    bool have_source_kind = false, source_was_estimated = false, source_motion_estimated = false;
    // Turns predicted around the measured orbit pivot (PoseModel::orbit), automatically, while the camera is the game's own - handed over, or
    // found in its buffers by the camera search and agreeing within the last half second (a stopgap span; flipping per frame would switch the
    // pivot on and off) - and, within PoseModel, only while the turns agree on one pivot. Estimated cameras: never - the pivot wandered.
    // Never on Vulkan games (the user, 2026-11-06): Enshrouded's character juddered in turns with the pivot on whatever was tried that day -
    // its camera exact, a gate on the pivot's miss against the cost of holding the character (the pivot 0.01% off and it still juddered) -
    // as it had before orbit went off by default on 2026-10-22.
    // OFF in every game since 2.2 (the user, 2026-11-06, after all seven games): Dark Souls looked pristine without it - with it the
    // camera's distance changes and the character judders when the pivot is wrong. kMeasuredOrbit = true restores the rule above.
    static constexpr bool kMeasuredOrbit = false;
    double game_camera_t = -1.0;
    bool measured_orbit() const { return kMeasuredOrbit && !sh.game_vulkan && have_source_kind && game_camera_t >= 0.0 && now_seconds() - game_camera_t < 0.5; }
    double last_usage_log = 0;
    bool game_has_hud_layers = false, mask_logged = false, source_masked = false, hudless_hud_logged = false, reticles_logged = false;
    bool layer_hud_logged = false;
    std::uint32_t hud_source_counts[8] = {}, hud_source_frames = 0, hud_with_ui = 0, hud_with_hudless = 0;
    CameraEstimator estimator;
    MotionSearch motion_search;      // the game's own motion vectors among its render targets
    std::vector<MotionSearch::Sample> search_samples;
    LONG motion_restarts_seen = 0;
    int search_frames = 0;           // (game frames of the motion search without a find)
    int overlay_settle = 0;          // (game frames after the ReShade menu closed that are not learned from yet - see take_in_finish)
    bool scale_from_search = false;  // (the motion scale is the search's)
    // Whether the estimated camera can be learned from: the frame itself was explained, and so were most of the last 60.
    std::deque<bool> estimate_rejects;
    bool estimate_trusted = true, estimate_was_trusted = true;
    bool estimator_logged = false, fov_logged = false;
    bool fsr_logged = false;
    int logged_fov_mode = 0;
    double estimator_ms_sum = 0, flush_ms_sum = 0;
    int estimator_runs = 0, mask_builds = 0;
    std::vector<float> raw_samples;
    double intake_wait_ms = 0;  // how long the refresh loop had to wait for motion samples (camera estimation)
    double intake_cpu_ms = 0;   // CPU time of the first step of the frame being taken in
    // A game frame taken in over two steps (see take_in_start / take_in_finish below).
    struct Intake { int slot = -1; IngestedSource s; bool sampled = false; DirectCameraGate::Frame direct; };
    Intake intake;
    // E030: the engine's own camera handed with the frame (direct_camera_gate.hpp) - proven, followed without the camera search or the fit
    DirectCameraGate direct_gate;
    std::uint64_t direct_logged_frames = 0;
    std::uint64_t intake_fence = 0;  // submission carrying the motion samples of the frame in `intake`
    std::vector<MotionSample> motion_samples;
    CameraSearchWorker camera_worker;
    bool camera_use = true, camera_dump = false;
    bool camera_dumped = false;
    std::vector<std::uint8_t> camera_bytes;
    std::vector<MatrixCandidate> camera_previous;  // (last frame's)
    std::vector<MatrixCandidate> camera_previous2;  // (the frame's before that, when the frames follow: for values a frame ahead - CameraSearch::judge)
    std::vector<MatrixCandidate> camera_cur;  // (the values that came with this frame)
    std::uint64_t camera_last_frame = 0, camera_used = 0, camera_used_before = 0, camera_moving = 0, camera_none = 0, camera_capped = 0, camera_used_ahead = 0;
    std::map<std::uint32_t, int> camera_from;  // (the places the used frames came from, for the log)
    bool camera_found = false, camera_have_last = false;
    bool camera_followed_now = false;  // (this frame's camera is the game's own, found: the scenery's motion can come from it - Renderer::fill_from_camera)
    // (this frame's held camera agrees with the motion - also on a frame that does not move, where it is not followed: what keeps
    // measured_orbit on. By camera_followed_now alone it went off after half a second without turning, and each turn then began
    // without the pivot and took it up a frame or two in: Enshrouded on the ReShade feed, the orbit 0 <-> ~300 every few seconds)
    bool camera_agrees_now = false;
    MatrixCandidate camera_last{};  // (the value the camera was found in last frame)
    std::vector<float> camera_errors_now;
    CameraSearch::Motion camera_motion{};
    double camera_ms_sum = 0;
    std::uint64_t camera_followed = 0;
    // (CameraUse=1: whether the camera in use agreed with the last frame that moved - 1 yes, 2 no, 0 not known. What tells the add-on to search whole frames: the search's own
    // score of the place held fell under kWin on 100-210 frames of 300 in Enshrouded, against motion estimated from the pictures, while the camera used agreed on 282 of 300 -
    // a whole frame searched each time at 4-6.5 ms in the hooks, for nothing)
    LONG camera_use_state = 0;
    std::vector<CameraSearch::Point> camera_points, camera_some;
    std::vector<float> camera_errors;
    double intake_ms = 4.0;  // how long taking in a new game frame takes (GPU span, smoothed)
    // Frame generation detection: presented images vs rendered frames per half-second window.
    bool frame_generation = false;
    // E070: the pictures it makes come with the frames (Settings::show_generated): shown too, warped like the frames. Each new frame's own
    // is shown first - it lies between the last frame and this one - and the frame itself from when it would have come, as a share of
    // the time between frames; a frame without one, or that does not follow the last one shown, is shown at once.
    bool fg_live = false;
    double fg_made_seen = -1e9;       // (when a frame last came with one)
    std::uint64_t fg_made_frame = 0;
    bool made_shown = false;
    int made_index = 0;               // (3x, 4x: which of them, each prepared as its turn comes)
    double made_since = 0, made_interval = 0;
    bool made_fill = false;
    CameraBasis made_before{};        // (the camera of the frame before)
    CameraBasis made_basis{};         // (its camera: that share of the way between the two)
    std::uint32_t made_used = 0, made_left = 0;
    const char* made_why = "";
    double made_told = 0;
    bool stepped_aside() const { return frame_generation && !fg_live; }
    void poll_generated(const Settings& settings);
    bool may_show_generated(const IngestedSource& s, const Camera& cam, std::uint64_t frame, bool generic_mask, const Settings& settings);
    void show_generated_first(const CameraBasis& before, bool fill);
    void step_generated(double now, const Settings& settings);  // (on the refresh's list: the next one, or the frame itself, when it is time)
    int fg_votes = 0;
    LONG fg_presents = 0, fg_frames = 0, fg_calls = 0;
    std::int64_t fg_window_start = 0;
    // The frame counter's "WITH FG:" row (the game's frames a second plus these): the images the game's frame generation
    // makes a second, per window - the larger of
    // the presents beyond the rendered frames and the frames times the images the game makes for each (per_frame of a frame
    // taken in, kept 1 s; where ReShade sees only the rendered frames' presents). Not known (blank): neither gives any.
    std::uint32_t fg_per_frame = 0;
    double fg_per_frame_t = -1e9, fg_gen_per_s = 0;
    bool fg_gen_known = false;
    std::uint64_t waiting_frame = 0;  // newest game frame seen while waiting for a refresh, and since when
    std::int64_t waiting_since = 0;
    std::uint64_t intakes = 0;
    // Where the refresh loop is held (per status window, and per 5 s for the log): the swapchain wait (the GPU
    // still busy with earlier refreshes) and the Present call (a frame rate cap of the graphics driver holds
    // the presents there). Output well below the refresh rate with the presents held: a cap from outside.
    double swap_wait_ms = 0, present_call_ms = 0, log_swap_wait_ms = 0, log_present_call_ms = 0, log_present_call_max = 0;
    // Latency breakdown: per present, the displayed camera's time and the present's time (by present count), matched
    // with the swapchain's statistics (the refresh that showed it); medians over 5 s.
    struct ShownPresent { UINT count = 0; double present_t = 0, camera_t = 0; bool done = true; std::int64_t target = 0; };
    ShownPresent shown_presents[64];
    std::vector<double> lat_behind, lat_display, lat_age, lat_queued;
    // The XPAR row under the frame counter (Settings::latency_counter; the FT row above it is the game's frame time), per
    // picture shown that was warped and whose time on screen the swap chain's statistics give: the shown camera's age on
    // screen minus what the game's frame alone would take - the game's input to finished frame (PoseModel::latency_median)
    // and the present to the screen (taken the same as XPAR's). That is present_t - camera_t - game latency: the wait before
    // XPAR presents, less how far ahead of the game's frame the camera is shown. Median of the last second, every half
    // second (a picture is presented for the counter when it changes); blank with none.
    struct LatencyRows {
        std::deque<std::array<double, 2>> samples;  // (time, XPAR in ms)
        double next = 0;
        bool known = false;
        float xpar = 0;
        void add(double t, double xpar_ms) {
            samples.push_back({t, xpar_ms});
            while (samples.size() > 2048) samples.pop_front();
        }
        void update(double now) {
            if (now < next) return;
            next = now + 0.5;
            while (!samples.empty() && samples.front()[0] < now - 1.0) samples.pop_front();
            known = !samples.empty();
            if (!known) return;
            std::vector<double> v;
            v.reserve(samples.size());
            for (const auto& e : samples) v.push_back(e[1]);
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            xpar = float(v[v.size() / 2]);
        }
    } latency_rows;
    // Automatic present lead: as late as the warp still makes its refresh. Per warped frame, the time from the
    // planned wake-up to its GPU work finished (ready, a window of them), and the refreshes from its target vblank
    // to the screen: the usual count (the most common of a window) or more (late: missed its refresh).
    // target = p99 of ready + margin; the margin grows with late frames and shrinks slowly while there are none.
    // The lead in use glides towards the target a little each refresh (a jump would move the camera's time by
    // as much in one refresh: a visible hitch).
    struct AutoLead {
        double lead_ms = 3.0, target_ms = 3.0, margin_ms = 0.75;
        std::vector<double> ready;
        int refreshes[8] = {}, matched = 0, late = 0, usual = -1;
        int late_logged = 0, matched_logged = 0, prev_r = -1;
        UINT prev_count = 0, stat_count = 0, stat_refresh = 0;
    } auto_lead;
    struct PlannedFrame { std::int64_t submit = 0, tick = 0; };
    PlannedFrame planned[16];
    int planned_at = 0;
    std::int64_t frame_tick = 0, frame_vblank = 0, timing_seen = 0;
    std::deque<std::pair<double, double>> paced_allowed;  // (Auto latency 6 with even pacing: the allowed times of the last second)
    std::uint64_t log_paced = 0;  // (presents whose turn even pacing made, since the last log line)
    // Auto latency "camera as of now": the time ahead of Auto's camera in use (s).
    double now_ahead = 0;
    // The predictive view (input_feed.hpp): the forecast's horizon, how far past its frame's input cutoff each refresh's camera is
    // (the auto horizon); the log every 5 s.
    FeedHorizon feed_horizon;
    FeedHorizon feed_ahead;  // (the same without the learned delay: PredictFeed::ahead_ms)
    double feed_logged = 0;
    LONG feed_reason_was = -1;
    // Auto latency 7 (XPAR adds no latency): the shown camera's time against the planned wake-up (s, followed gently), and the
    // wait from the planned wake-up to the present - the XPAR row counts from the present (the last 120 warped presents).
    double zero_offset = 0;
    bool zero_offset_set = false;
    double planned_camera_t = 0;
    std::deque<double> present_waits;
    std::uint32_t log_presents = 0, capped_windows = 0;
    double log_since = 0;
};

}  // namespace fw::presenter
