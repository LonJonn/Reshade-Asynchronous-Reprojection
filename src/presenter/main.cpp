// FrameWarpPresenter: presents the game's latest frame at display rate, reprojected with NVIDIA
// Latewarp to the camera predicted from raw mouse input and the game's own camera history.
#include "presenter/loop_state.hpp"

namespace fw::presenter {

double g_qpc_to_seconds = 0;
std::int64_t g_qpc_frequency = 10000000;
char g_gpu_priority[32] = "normal";
double seconds(std::int64_t qpc) { return double(qpc) * g_qpc_to_seconds; }
double now_seconds() { return seconds(qpc_now()); }

// These process-lifetime objects are also used by background threads.
App& g_app = *new App;
BenchDoor g_bench;
std::atomic<bool> g_bench_input_owned{false};  // (TestBench: the test game's script drives the mouse - bench_input_thread)
SequenceRecorder& g_rec = *new SequenceRecorder;
FileWriter& g_files = *new FileWriter;
void wr(FILE* f, const char* format, ...) {
    if (!f) return;
    va_list args; va_start(args, format);
    g_files.vprintf(f, format, args);
    va_end(args);
}

// Detailed diagnostics (Settings::record_diagnostics, opt-in - 2026-11-10, user: a shipped build debugs nothing and writes no
// file unless the option is on; [FrameWarp] DiagnosticsOn=1 turns it on in the test games): presenter.log and every log line,
// and the work done only for them, only while on. The log is opened the first time they are switched on (the add-on hands the
// option over at launch, FW_DIAG, so a run started with it on logs from its first line); the previous run's logs moved aside then.
std::atomic<bool> g_diag{false};
bool diag() { return g_diag.load(std::memory_order_relaxed); }
void logf(const char* format, ...);
void set_diagnostics(bool on) {
    static bool opened = false;
    if (on && !opened) {
        opened = true;
        // Keep the previous run's logs: after a crash the user restarts the presenter, and that run is the one we need.
        std::error_code ec;
        std::filesystem::create_directories(g_app.data_dir / L"logs", ec);
        const auto previous = g_app.data_dir / L"logs" / L"previous";
        std::filesystem::remove_all(previous, ec);
        std::filesystem::create_directories(previous, ec);
        for (const auto& entry : std::filesystem::directory_iterator(g_app.data_dir / L"logs", ec))
            if (entry.is_regular_file(ec)) std::filesystem::rename(entry.path(), previous / entry.path().filename(), ec);
        g_app.log = _wfsopen((g_app.data_dir / L"logs" / L"presenter.log").c_str(), L"w", _SH_DENYNO);
        g_diag.store(true);
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        logf("FrameWarp presenter " FW_VERSION ", qpc frequency %lld", fq.QuadPart);
        if (g_app.data_dir != g_app.base_dir) logf("the FrameWarp folder is read-only: logs and calibration are kept in %ls", g_app.data_dir.c_str());
        return;
    }
    g_diag.store(on);
}

// Detailed CSV recordings (opt-in): opened the first time they are switched on, written only while on,
// closed at exit (the window thread writes mouse input too).
std::atomic<bool> g_recording{false};
FILE* rec(FILE* f) { return g_recording.load(std::memory_order_acquire) ? f : nullptr; }
void open_recordings() {
    static bool opened = false;
    if (!opened) {
        opened = true;
        auto open_csv = [](const wchar_t* name, const char* header) {
            FILE* f = _wfsopen((g_app.data_dir / L"logs" / name).c_str(), L"w", _SH_DENYNO);
            if (f) { std::setvbuf(f, nullptr, _IOFBF, 1 << 16); wr(f, "%s\n", header); }
            return f;
        };
        g_app.csv_events = open_csv(L"events.csv", "qpc,kind,tid,frame,extra");
        g_app.csv_mouse = open_csv(L"mouse.csv", "qpc,dx,dy,fed,source");  // (fed: always 0 since E020 - the retired legacy mouse input's rows were 1;
                                                                             // source: 0 background, 1 foreground, 2 test bench - E022, mouse_arbiter.hpp)
        g_app.csv_stick = open_csv(L"stick.csv", "qpc,x,y");
        g_app.csv_upscaler = open_csv(L"upscaler.csv",
            "qpc,ngx_feature,ngx_create_flags,ngx_render_w,ngx_render_h,ngx_out_w,ngx_out_h,ngx_subrect_w,ngx_subrect_h,ngx_depth_w,ngx_depth_h,ngx_depth_format,"
            "ngx_mv_w,ngx_mv_h,ngx_mv_format,ngx_mv_scale_x,ngx_mv_scale_y,ngx_jitter_x,ngx_jitter_y,"
            "fsr_create_flags,fsr_render_w,fsr_render_h,fsr_out_w,fsr_out_h,fsr_mv_scale_x,fsr_mv_scale_y,fsr_jitter_x,fsr_jitter_y,fsr_near,fsr_far,fsr_fov");
        g_app.csv_hooks = open_csv(L"hooks.csv",
            "qpc,sl_constants,sl_tags,sl_tags_for_frame,sl_markers,sl_evaluate,sl_new_frame_token,sl_set_feature_loaded,sl_allocate,sl_free,"
            "sl_get_feature_function,ngx_creates,ngx_dlss_creates,ngx_evaluates,ngx_dlss_evaluates,ngx_feature1,ngx_feature11,ngx_feature13,"
            "ngx_published,ngx_joined,fsr_creates,fsr_dispatches,fsr_published,generation_calls,presents,frames,frames_published,slots_dropped");
        g_app.csv_probe = open_csv(L"probe.csv",
            "row,cand,locked,area,same_min,same_max,world_min,world_max,ref_possible,ref,hud_tiles,covered,beyond,kept,repeated,fail,pick,qpc,usual,usual_now,tiles,cut,detect_telling");
        g_app.csv_motion = open_csv(L"motion.csv", "qpc,frame,samples,moving_fraction,agree_x,agree_y,render_w,render_h,camera_fit");
        g_app.csv_sources = open_csv(L"sources.csv",
            "frame,qpc_sim,qpc_constants,qpc_present,qpc_ingest,px,py,pz,fx,fy,fz,ux,uy,uz,rx,ry,rz,fov,aspect,reset,mouse_gate,has_depth,has_hudless,"
            "p00,p01,p02,p03,p10,p11,p12,p13,p20,p21,p22,p23,p30,p31,p32,p33,"
            "c00,c01,c02,c03,c10,c11,c12,c13,c20,c21,c22,c23,c30,c31,c32,c33,fed_x,fed_y,"
            "run_id,requested,active,reason,read_qpc,render_qpc,report_qpc,unread_x,unread_y,forecast_x,forecast_y,turn_yaw,turn_pitch,report_times,overscan_shown");
        {
            std::string header = "frame,mode,near_spots,measured,turn2,motion_dot_turn,w_turn2,w_motion_dot_turn,w_sum_x1000,share_sum_x250,"
                                 "motion_len_x10,turn_len_x10,info_sum,motion_over_2turn";
            for (int b = 12; b < 24; ++b) header += ",band_a" + std::to_string(b);
            for (int b = 12; b < 24; ++b) header += ",band_b" + std::to_string(b);
            g_app.csv_share = open_csv(L"share.csv", header.c_str());
        }
        g_app.csv_outputs = open_csv(L"outputs.csv",
            "qpc,source_frame,warped,yaw,pitch,horizon_ms,gpu_ms,mark,t_submit,t_gpu_start,t_gpu_end,last_present,present_count,present_refresh,"
            "sync_refresh,sync_qpc,stats_hr,t_wake,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,orbit_used,orbit_learned,orbit_consistent,orbit_side,orbit_lift,vm,fed_yaw,fed_pitch,pred_h,run_id,shown_frame,requested,active,reason,turn_yaw,turn_pitch,auto_mode,engine,overscan_on");
    }
    g_recording.store(true, std::memory_order_release);
}

void logf(const char* format, ...) {
    if (!g_diag.load(std::memory_order_relaxed) || !g_app.log) return;
    char line[1100];
    int n = std::snprintf(line, 32, "[%.3f] ", now_seconds());
    va_list args; va_start(args, format);
    const int m = std::vsnprintf(line + n, sizeof(line) - n - 1, format, args);
    va_end(args);
    if (m > 0) n += std::min(m, int(sizeof(line)) - n - 2);
    line[n++] = '\n';
    g_files.write(g_app.log, line, std::size_t(n));
}

// Detailed diagnostics: the add-on's call counters once a second (hooks.csv) - which calls stop when the frames
// stop; also while paused.
void record_hooks(const Shared& sh, double now) {
    static double last = 0;
    // (what the game hands its upscaler, also in presenter.log whenever it changes - recording or not)
    {
        const auto& n = sh.ngx;
        static char logged[320] = "";
        char line[320];
        if (n.dlss_feature) {
            static const std::pair<std::uint32_t, const char*> kMasks[] = {
                {kNgxMaskTransparency, "transparency"}, {kNgxMaskParticles, "particles"}, {kNgxMaskAnimatedTexture, "animated textures"},
                {kNgxMaskBiasCurrentColor, "bias current colour"}, {kNgxMaskTransparencyLayer, "transparency layer"},
                {kNgxMaskTransparencyOpacity, "transparency opacity"}, {kNgxMaskTransparencyMvecs, "transparency motion vectors"},
                {kNgxMaskDisocclusion, "disocclusion"}, {kNgxMaskResponsivity, "responsivity"}};
            char masks[160] = "";
            for (const auto& [bit, name] : kMasks)
                if (n.masks & bit) std::snprintf(masks + std::strlen(masks), sizeof(masks) - std::strlen(masks), "%s%s", masks[0] ? ", " : "", name);
            std::snprintf(line, sizeof(line), "DLSS inputs: feature %u, flags 0x%x, render %ux%u -> %ux%u, subrect %ux%u, depth %ux%u fmt %u, motion vectors %ux%u fmt %u, "
                          "scale %.6g x %.6g; optional masks: %s", n.dlss_feature, n.create_flags, n.render_w, n.render_h, n.out_w, n.out_h, n.subrect_w,
                          n.subrect_h, n.depth_w, n.depth_h, n.depth_format, n.mv_w, n.mv_h, n.mv_format, n.mv_scale[0], n.mv_scale[1],
                          masks[0] ? masks : "none");
            if (n.masks & kNgxMaskBiasCurrentColor)
                std::snprintf(line + std::strlen(line), sizeof(line) - std::strlen(line), " (bias mask %ux%u fmt %u)", n.bias_w, n.bias_h, n.bias_format);
            if (std::strcmp(line, logged) != 0) { logf("%s", line); std::snprintf(logged, sizeof(logged), "%s", line); }
        }
    }
    {
        const auto& f = sh.fsr;
        static char logged[200] = "";
        char line[200];
        if (f.upscale_dispatches) {
            std::snprintf(line, sizeof(line), "FSR inputs: render %ux%u -> %ux%u, flags 0x%x; reactive mask %s, transparency & composition mask %s", f.render_w,
                          f.render_h, f.out_w, f.out_h, f.create_flags, (f.masks & 1) ? "yes" : "none", (f.masks & 2) ? "yes" : "none");
            if (f.masks & 1) std::snprintf(line + std::strlen(line), sizeof(line) - std::strlen(line), " (reactive %ux%u)", f.reactive_w, f.reactive_h);
            if (f.masks & 2)
                std::snprintf(line + std::strlen(line), sizeof(line) - std::strlen(line), " (composition %ux%u)", f.composition_w, f.composition_h);
            if (std::strcmp(line, logged) != 0) { logf("%s", line); std::snprintf(logged, sizeof(logged), "%s", line); }
        }
    }
    {
        // The Streamline buffer types the game tags (sl_consts.h numbers; optional hints such as a reactive, transparency
        // or bias-current-colour mask show up as extra types), whenever the set, a size or a format changes.
        const auto& h = sh.hooks;
        static char logged[600] = "";
        char line[600] = "Streamline tags:";
        bool any = false;
        for (int t = 0; t < 64; ++t)
            if (h.tag_count[t]) {
                any = true;
                std::snprintf(line + std::strlen(line), sizeof(line) - std::strlen(line), " %d (%ux%u fmt %u)", t, h.tag_width[t], h.tag_height[t],
                              h.tag_format[t]);
            }
        if (any && std::strcmp(line, logged) != 0) { logf("%s", line); std::snprintf(logged, sizeof(logged), "%s", line); }
    }
    if (now - last < 1.0 || (!rec(g_app.csv_hooks) && !rec(g_app.csv_upscaler))) return;
    last = now;
    if (rec(g_app.csv_upscaler)) {
        const auto &n = sh.ngx; const auto &f = sh.fsr;
        wr(g_app.csv_upscaler, "%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.6g,%.6g,%.4f,%.4f,%u,%u,%u,%u,%u,%.6g,%.6g,%.4f,%.4f,%.6g,%.6g,%.6g\n",
           static_cast<long long>(qpc_now()), n.dlss_feature, n.create_flags, n.render_w, n.render_h, n.out_w, n.out_h, n.subrect_w, n.subrect_h,
           n.depth_w, n.depth_h, n.depth_format, n.mv_w, n.mv_h, n.mv_format, n.mv_scale[0], n.mv_scale[1], n.jitter[0], n.jitter[1],
           f.create_flags, f.render_w, f.render_h, f.out_w, f.out_h, f.mv_scale[0], f.mv_scale[1], f.jitter[0], f.jitter[1], f.near_plane, f.far_plane, f.fov);
    }
    if (!rec(g_app.csv_hooks)) return;
    const auto &h = sh.hooks; const auto &n = sh.ngx; const auto &f = sh.fsr;
    wr(g_app.csv_hooks, "%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%ld,%ld,%ld,%u,%u\n",
       static_cast<long long>(qpc_now()), h.constants_calls, h.tag_calls, h.tag_for_frame_calls, h.marker_calls, h.export_calls[3],
       h.export_calls[2], h.export_calls[5], h.export_calls[6], h.export_calls[7], h.export_calls[8], n.create_calls, n.dlss_creates,
       n.evaluate_calls, n.dlss_calls, n.feature_calls[1], n.feature_calls[11], n.feature_calls[13], n.frames_published, n.frames_joined,
       f.upscale_creates, f.upscale_dispatches, f.frames_published, static_cast<long>(sh.generation_calls), static_cast<long>(sh.presents_total),
       static_cast<long>(sh.frames_total), h.frames_published, h.slots_dropped);
}

// Detailed diagnostics switched on/off, and the game-side timeline dumped while they are on (also while
// FrameWarp steps aside for the game's frame generation).
void record_timeline(Shared& sh, const Settings& settings) {
    if ((settings.record_diagnostics != 0) != g_recording.load()) {
        if (settings.record_diagnostics) { set_diagnostics(true); open_recordings(); logf("detailed diagnostics: recording to the logs folder"); }
        else { g_recording = false; logf("detailed diagnostics: off"); set_diagnostics(false); }
    }
    if (rec(g_app.csv_events)) {
        const std::int64_t count = sh.timeline_count;
        if (count - g_app.events_read > kTimeline) g_app.events_read = count - kTimeline;
        for (; g_app.events_read < count; ++g_app.events_read) {
            const auto& e = sh.timeline[g_app.events_read % kTimeline];
            wr(g_app.csv_events, "%lld,%u,%u,%llu,%llu\n", e.qpc, e.kind, e.tid,
                         static_cast<unsigned long long>(e.frame), static_cast<unsigned long long>(e.extra));
        }
    }
}

void set_status(const char* format, ...) {
    if (!g_app.shared) return;
    va_list args; va_start(args, format);
    std::vsnprintf(g_app.shared->presenter.message, sizeof(g_app.shared->presenter.message), format, args);
    va_end(args);
}


// Feature test (development - Settings::dev_features_off, the panel's "Feature test", shown with ShowAllSettings=1): each
// category of work switched off over the settings by what it does in the picture, so that a game shows what each costs and
// what it gives. Each change first writes the GPU lines of the time before it (main loop, g_feature_flush), then the new state.
std::uint32_t g_features_off = 0;  // (the categories off as last applied)
std::uint32_t g_features_before = 0;
bool g_feature_flush = false;      // (a change: the GPU lines now, for the time before it)
std::string feature_names(std::uint32_t off) {
    static const std::pair<std::uint32_t, const char*> names[] = {
        {kDevCarried, "weapon/character carried"}, {kDevHud, "HUD kept still"}, {kDevLimits, "passes limited to where they matter"},
        {kDevProgressive, "progressive work (2026-11-20)"}};
    std::string out;
    for (const auto& [bit, name] : names)
        if (off & bit) { out += out.empty() ? "off: " : ", "; out += name; }
    return out.empty() ? "everything on, as shipped" : out;
}
constexpr std::uint32_t kTestedFeatures = kDevCarried | kDevHud | kDevLimits | kDevProgressive;
void apply_feature_test(Settings& s, Renderer& renderer) {
    // (development, FW_DEV_OFF=<DevFeature bits>: categories off from the start without the panel - the test game's batches)
    static const std::uint32_t env_off = [] {
        wchar_t b[32]{};
        const std::uint32_t v = GetEnvironmentVariableW(L"FW_DEV_OFF", b, 32) ? std::uint32_t(_wtoi(b)) : 0u;
        if (v) logf("Feature test from FW_DEV_OFF: categories %u off (development)", v);
        return v;
    }();
    s.dev_features_off |= env_off;
    const std::uint32_t off = s.dev_features_off & kTestedFeatures;
    if (off & kDevCarried) { s.keep_attached = 0; s.follow_share = 0; s.hold_characters = 0; s.hold_reticles = 0; }
    if (off & kDevHud) { s.no_warp_mask = 0; s.use_ui_tags = 0; s.game_hud_layers = 0; s.hud_learn = 0; }
    renderer.set_pass_limits(!(off & kDevLimits));
    renderer.set_hud_sparse(!(off & kDevProgressive));
    renderer.set_progressive_exact(!(off & kDevProgressive));
    if (off == g_features_off) return;
    const std::uint32_t now_off = off & ~g_features_off;
    if (now_off & kDevCarried) renderer.release_reticle_layers();  // (made again once they are used again)
    g_features_before = g_features_off;
    g_features_off = off;
    g_feature_flush = true;
}

CameraBasis to_basis(const Camera& c) {
    auto v = [](const float* f) { return Vec3{f[0], f[1], f[2]}; };
    return {v(c.pos), normalize(v(c.right)), normalize(v(c.up)), normalize(v(c.fwd))};
}

void load_profile() {
    std::ifstream in(g_app.profile_path);
    AxisParams p[2];
    int version = 0;
    if (in >> version && version >= 2 && version <= 4 &&
        in >> p[0].gain >> p[0].tau >> p[0].delay >> p[1].gain >> p[1].tau >> p[1].delay) {
        if (version >= 3 && !(in >> p[0].stick_gain >> p[0].stick_power >> p[1].stick_gain >> p[1].stick_power))
            p[0].stick_gain = p[1].stick_gain = 0, p[0].stick_power = p[1].stick_power = 1;
        // (the fit's quality: older profiles have none and count as unproven - any good fit replaces them)
        if (version >= 4 && !(in >> p[0].quality >> p[1].quality)) p[0].quality = p[1].quality = 0;
        p[0].fitted = p[1].fitted = true;
        g_app.model.seed(p[0], p[1]);
        logf("profile loaded: yaw gain %.4g tau %.0f ms, pitch gain %.4g tau %.0f ms", p[0].gain, p[0].tau * 1000, p[1].gain, p[1].tau * 1000);
    }
}
void save_profile() {
    const auto &x = g_app.model.params(0), &y = g_app.model.params(1);
    if (!x.fitted && !y.fitted) return;
    // (a model that explains the camera poorly is not saved: the last good one stays - see kMinFitQuality)
    if (x.quality < kMinFitQuality || y.quality < kMinFitQuality) return;
    std::ostringstream out;
    out << 4 << ' ' << x.gain << ' ' << x.tau << ' ' << x.delay << ' ' << y.gain << ' ' << y.tau << ' ' << y.delay << ' '
        << x.stick_gain << ' ' << x.stick_power << ' ' << y.stick_gain << ' ' << y.stick_power << ' ' << x.quality << ' ' << y.quality << '\n';
    g_files.replace(g_app.profile_path, out.str());  // (written by the file thread: see FileWriter)
}

// Sleeps until an absolute QPC time with a high-resolution waitable timer (+ short spin).
// One timer per thread: a timer shared between threads is re-armed by each caller, waking the others early or
// late (the render thread's refresh schedule must not depend on any other thread's waits). precise: the last
// 0.5 ms spun (the render thread's pacing); other threads just wait.
void sleep_until(std::int64_t target, bool precise) {
    static thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const std::int64_t spin = precise ? g_qpc_frequency / 2000 : 0;
    const std::int64_t now = qpc_now();
    if (target - now > spin && timer) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(double(target - now - spin) * 1e7 / double(g_qpc_frequency));
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
    }
    if (precise) while (qpc_now() < target) YieldProcessor();
}

// Controller: the right stick of the first connected XInput pad, every 4 ms, into the camera model (the stick
// sets a turn rate, learned from the game's own camera as the mouse gain is - also while the option is off,
// so that switching it on applies at once). Its own thread: XInput calls can take a while.
void controller_thread() {
    int pad = -1;
    double next_scan = 0, last_x = 2, last_y = 2;
    while (g_app.running) {
        const double now = now_seconds();
        if (pad < 0 && now >= next_scan) {
            next_scan = now + 2.0;  // (looking for a pad on empty slots is slow: every 2 s)
            for (DWORD i = 0; i < XUSER_MAX_COUNT && pad < 0; ++i) {
                XINPUT_STATE state{};
                if (XInputGetState(i, &state) == ERROR_SUCCESS) pad = static_cast<int>(i);
            }
            if (pad >= 0) { logf("controller connected (XInput pad %d)", pad); g_app.controller = true; }
        }
        if (pad >= 0) {
            XINPUT_STATE state{};
            if (XInputGetState(static_cast<DWORD>(pad), &state) != ERROR_SUCCESS) {
                logf("controller disconnected");
                pad = -1; g_app.controller = false;
                g_app.model.stick.add(now, 0, 0);
            } else {
                // Radial dead zone (XInput's recommended size), rescaled so that deflection starts at 0 past it.
                double x = std::clamp(state.Gamepad.sThumbRX / 32767.0, -1.0, 1.0), y = std::clamp(state.Gamepad.sThumbRY / 32767.0, -1.0, 1.0);
                const double magnitude = std::hypot(x, y), dead = XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE / 32767.0;
                if (magnitude <= dead) x = y = 0;
                else { const double scale = std::min(1.0, (magnitude - dead) / (1.0 - dead)) / magnitude; x *= scale; y *= scale; }
                x = std::round(x * 1000.0) / 1000.0; y = std::round(y * 1000.0) / 1000.0;
                // (not while the ReShade menu is open: the game's camera does not move then)
                if (g_app.shared && g_app.shared->overlay_open) x = y = 0;
                g_app.model.stick.add(now, x, y);
                if ((x != last_x || y != last_y) && rec(g_app.csv_stick)) wr(g_app.csv_stick, "%lld,%.3f,%.3f\n", static_cast<long long>(qpc_now()), x, y);
                last_x = x; last_y = y;
            }
        }
        sleep_until(qpc_now() + g_qpc_frequency / 250, false);
    }
}

// GPU scheduler priority class for the whole process, from the UI (applied live).
std::uint32_t g_applied_priority = 0xFFFFFFFF;
void apply_gpu_priority(std::uint32_t setting) {
    if (setting == g_applied_priority) return;
    // (inside the game too, and the game's own work with it - the class is the process's: on its queue priority alone
    // the warp's presents missed their refresh, two refreshes apart half the time while turning - Cyberpunk 2077,
    // 2026-10-27: 60 pictures a second on screen of the 120 drawn)
    g_applied_priority = setting;
    using SetClassFn = LONG(APIENTRY*)(HANDLE, int);
    auto fn = reinterpret_cast<SetClassFn>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass"));
    const int wanted = setting == 1 ? 4 : setting == 2 ? 2 : 5;  // D3DKMT class: 2 normal, 4 high, 5 realtime
    const char* result = "unavailable";
    if (fn) {
        if (fn(GetCurrentProcess(), wanted) == 0) result = wanted == 5 ? "realtime" : wanted == 4 ? "high" : "normal";
        else if (fn(GetCurrentProcess(), 4) == 0) result = "high (fallback)";
        else result = "normal (refused)";
    }
    logf("GPU scheduling priority class: %s", result);
    std::snprintf(g_gpu_priority, sizeof(g_gpu_priority), "%s", result);
}

// Hardware-accelerated GPU scheduling actually active on this adapter (not just the setting, which only
// applies after a reboot): 2 on, 1 off, 0 unknown. Without it the realtime priority cannot preempt the
// game's GPU work well and output falls below the refresh rate.
std::uint32_t hardware_scheduling(const LUID& adapter) {
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    auto open = reinterpret_cast<PFND3DKMT_OPENADAPTERFROMLUID>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
    auto query = reinterpret_cast<PFND3DKMT_QUERYADAPTERINFO>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    auto close = reinterpret_cast<PFND3DKMT_CLOSEADAPTER>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    if (!open || !query || !close) return 0;
    D3DKMT_OPENADAPTERFROMLUID opened{};
    opened.AdapterLuid = adapter;
    if (open(&opened) != 0) return 0;
    D3DKMT_WDDM_2_7_CAPS caps{};
    D3DKMT_QUERYADAPTERINFO info{};
    info.hAdapter = opened.hAdapter;
    info.Type = KMTQAITYPE_WDDM_2_7_CAPS;
    info.pPrivateDriverData = &caps;
    info.PrivateDriverDataSize = sizeof(caps);
    const LONG result = query(&info);
    D3DKMT_CLOSEADAPTER closing{};
    closing.hAdapter = opened.hAdapter;
    close(&closing);
    if (result != 0) return 0;
    return caps.HwSchEnabled ? 2u : 1u;
}

void render_thread() {
    LoopState loop;
    loop.run();
}

    // A lost device: nothing on it ever completes. Checked every half second, stepped aside for Latewarp too (its evaluations are the
    // first to fail then).
void LoopState::exit_if_device_lost() {
    const HRESULT removed = renderer.device_removed_reason();
    if (removed == S_OK || device_loss_logged) return;
    logf("GPU DEVICE LOST: reason 0x%08lX - presenter exits; use 'Start presenter' in the ReShade panel",
         static_cast<unsigned long>(removed));
    device_loss_logged = true;
    set_status("The GPU device was lost (0x%08lX): the presenter ended, the game's own picture is shown", static_cast<unsigned long>(removed));
    // Nothing on a lost device ever completes: release the game's frames and leave without
    // touching the GPU again (device/NGX teardown can block on a lost device).
    for (const auto& entry : held) InterlockedCompareExchange(&sh.slots[entry.slot].state, kFree, kReading);
    sh.presenter.pid = 0;
    g_files.flush_now();
    ExitProcess(0);
}

void LoopState::run() {
    const std::uint32_t w = sh.backbuffer_width, h = sh.backbuffer_height;
    Renderer::set_shader_cache((g_app.data_dir / L"shadercache").wstring());
    if (!renderer.init(sh.adapter, g_app.overlay, w, h, static_cast<DXGI_FORMAT>(sh.backbuffer_format), sh.color_space, error)) {
        set_status("Renderer init failed: %s", error.c_str()); logf("renderer init failed: %s", error.c_str());
        g_app.start_failed = true;
        g_app.running = false; PostMessageW(g_app.overlay, WM_CLOSE, 0, 0); return;
    }
    logf("renderer ready %ux%u, queue priority %s; %s", w, h, renderer.queue_priority(), renderer.shader_report().c_str());
    // The game's ReShade effects on the picture (Settings::reshade_on_output, output_effects.hpp) - as the setting is at the start; not
    // inside the game (its own ReShade is there).
    fx_serial = sh.reshade_preset_serial;
    if (sh.settings.reshade_on_output) {
        if (fx.load(g_app.base_dir.wstring()) && renderer.set_output_effects(&fx)) {
            fx_state = 2;
            logf("ReShade effects on the picture: the game's ReShade started on the presenter's swap chain (drawn while the game has effects on)");
        } else {
            fx_state = 1;
            logf("ReShade effects on the picture: not available - %s", fx.note().c_str());
        }
        std::snprintf(sh.presenter.reshade_note, sizeof(sh.presenter.reshade_note), "%s", fx.note().c_str());
    }
    sh.presenter.reshade_state = fx_state;
    {
        const auto env_on = [](const wchar_t* name) { wchar_t v[4]{}; return GetEnvironmentVariableW(name, v, 4) && v[0] == L'1'; };
        {   // (on by default since 2026-11-29: UiTagHdr=0 lays an 8-bit UI layer on an HDR picture as stored, as before)
            wchar_t v[4]{};
            if (GetEnvironmentVariableW(L"FW_UI_TAG_HDR", v, 4) && v[0] == L'0') {
                renderer.set_ui_tag_hdr_skip(false);
                logf("an 8-bit UI layer from the game's tags on an HDR picture: laid as stored, as before (development: UiTagHdr=0)");
            }
        }
        if (env_on(L"FW_LAYER_MOTION")) { renderer.set_layer_check_motion(true); logf("the game's HUD layer checked by the scenery's motion where there is no upscaler output (development: LayerCheckMotion)"); }
        {   // (CameraScenery, on unless =0 - FW_CAMERA_SCENERY)
            wchar_t v[4]{};
            const bool off = GetEnvironmentVariableW(L"FW_CAMERA_SCENERY", v, 4) && v[0] == L'0';
            renderer.set_camera_scenery(!off);
            if (off) logf("with XPAR's own motion estimate, the scenery's motion not from the camera found (development: CameraScenery=0)");
        }
        if (env_on(L"FW_TESTBENCH")) { g_bench.on = true; logf("test bench on: every refresh handed to the XPAR test game's scorer (development: TestBench)"); }
    }
    vram.init(sh.adapter);
    vram.poll(now_seconds(), "start");
    memory_guard.log = logf;
    {   // (VramRetryOnToggle, on by default - dev/PLAN_vram_retry.md: reprojection off and on again retries at once; =0 off)
        wchar_t v[4]{};
        memory_guard.retry_on_toggle = !(GetEnvironmentVariableW(L"FW_VRAM_RETRY", v, 4) && v[0] == L'0');
        if (!memory_guard.retry_on_toggle) logf("video memory guard: reprojection off and on again does not retry - the guard's own timer only (development: VramRetryOnToggle=0)");
    }
    guard_was_enabled = sh.settings.enabled != 0;
    session.initialize(renderer);

    last_reset = sh.settings.reset_calibration;
    stat_start = last_profile_save = now_seconds();
    InterlockedExchange(&g_app.shared->direct.verdict, kDirectChecking);  // (a presenter starting again proves it again)
    // (on by default since 2.2: off only when CameraUse=0 passes "0")
    camera_use = [] { wchar_t v[4] = {}; return !(GetEnvironmentVariableW(L"FW_CAMERA_USE", v, 4) && v[0] == L'0'); }();
    camera_dump = GetEnvironmentVariableW(L"FW_CAMERA_DUMP", nullptr, 0) != 0;
    log_since = now_seconds();

    while (g_app.running) {
        // (the swapchain frees a buffer only after a present: after a refresh with nothing new to show, none
        // to wait for - without pacing, a short sleep instead)
        if (presented_last) {
            const double w0 = now_seconds();
            WaitForSingleObjectEx(renderer.waitable(), 100, FALSE);
            swap_wait_ms += (now_seconds() - w0) * 1000.0;
        }
        else if (!paced_last) sleep_until(qpc_now() + g_qpc_frequency / 1000);
        if (!g_app.running) break;
        Settings settings = sh.settings;
        // (the memory guard: what it let go of stays off - see MemoryGuard)
        // (reprojection turned back on while the guard holds something back: a retry - everything back, checked again at once;
        // MemoryGuard::retry - VramRetryOnToggle=0 turns it off)
        if (settings.enabled && !guard_was_enabled) session.latewarp_state.retry_now(now_seconds());
        if (settings.enabled && !guard_was_enabled && memory_guard.retry(now_seconds()))
            vram.poll(now_seconds(), "a retry");
        guard_was_enabled = settings.enabled != 0;
        vram.poll(now_seconds(), nullptr, memory_guard.level > 0 || memory_guard.retrying(now_seconds()));
        // (not inside the game: the budget there is the game's and XPAR's together, and the game's own streaming answers to
        // it - Cyberpunk 2077 at 4K, 2026-10-27: stepped aside at 98%, then the game alone used 7.1-7.5 GB of a 6.9 GB budget
        // and XPAR never came back; stepping aside only made room the game took. Pressure is still logged - see VramMonitor)
        const fw::GuardReading reading{vram.last_poll, vram.own_mb, vram.budget_mb, VramMonitor::who()};
        if (memory_guard.update(reading, now_seconds())) {
            if (memory_guard.level >= 1) renderer.release_reticle_layers();
        }
        if (memory_guard.level >= 1) settings.hold_reticles = 0;
        // (development, the panel's "Feature test" - Settings::dev_features_off: categories switched off over the settings, by
        // what they do in the picture; logged with the GPU time of the time before each change - see apply_feature_test)
        apply_feature_test(settings, renderer);
        {
            PredictFeed& fd = sh.feed;
            const double t = now_seconds();
            // (forecast only while the camera shown follows the mouse: the model's gate open, the camera following, a gain fitted)
            LONG reason = kFeedOn;
            if (!g_app.visible || !settings.enabled || settings.show_original || !g_app.has_frames || !source.has_depth) reason = kFeedNoPresenter;
            else if (!settings.use_mouse || !g_app.model.camera_follows_mouse() || !g_app.model.mouse_gate() ||
                     (g_app.model.gain(0) == 0.0 && g_app.model.gain(1) == 0.0)) reason = kFeedNotFollowing;
            fd.horizon_ms = float(feed_horizon.horizon() * 1000.0);
            InterlockedExchange(&fd.pitch_ok, std::fabs(g_app.model.source_pitch()) < kFeedPitchLimit ? 1 : 0);
            InterlockedExchange(&fd.reason, reason);
            InterlockedExchange(&fd.ok, reason == kFeedOn ? 1 : 0);
            InterlockedExchange64(&fd.published_qpc, qpc_now());
            if (settings.predict_camera == kCameraPredict) {
                if (reason != feed_reason_was) logf("predictive view input: %s", feed_status_text(reason));
                if (t - feed_logged >= 5.0) {
                    logf("predictive view input: horizon %.1f ms (auto; override %.1f), strength %.2f, speed from report times; %s",
                         feed_horizon.horizon() * 1000.0, double(settings.predict_horizon_ms), double(settings.predict_strength),
                         feed_status_text(reason));
                    if (shown_frame && source_update.requested == settings.predict_camera)
                        logf("camera update: frame %llu requested %s, active %s (%s)", static_cast<unsigned long long>(shown_frame),
                             camera_mode_name(source_update.requested), camera_mode_name(source_update.active), feed_reason_text(source_update.reason));
                    feed_logged = t;
                }
                feed_reason_was = reason;
            } else {
                feed_reason_was = -1;
            }
        }
        const bool memory_aside = memory_guard.aside();
        const bool latewarp_aside = service_latewarp();
        sh.presenter.memory_guard = memory_guard.status();
        apply_gpu_priority(settings.gpu_priority);
        // The game's frame generation is on: step aside, its own picture shows.
        auto generation_aside = [&]() { return frame_generation; };
        // DWM composes shortly after each vblank; a frame that is not finished by then waits a
        // whole refresh. Render `lead` ms before the next vblank so the GPU has room even when the
        // game delays our work.
        vblank.set_display_hz(g_app.display_mode_hz.load());
        vblank.update(renderer.present_stats());
        // DWM composes ~3 ms after each vblank and shows the result at the following vblank; with a
        // frame latency of 1 the swapchain only frees us at that display vblank, leaving ~2.5 ms. With a
        // lead we allow one queued frame and wake `lead` ms before each composition instead, one frame
        // per refresh (a new target is always a later vblank than the previous one).
        if (settings.present_lead_auto && vblank.valid()) {
            const double d = auto_lead.target_ms - auto_lead.lead_ms;
            auto_lead.lead_ms += std::clamp(d, -0.01, 0.03);  // per refresh: at most 1.2 ms/s down, 3.6 ms/s up
        }
        const double lead_ms = settings.present_lead_auto ? auto_lead.lead_ms : double(settings.present_lead_ms);
        const bool paced = lead_ms > 0 && vblank.valid();
        frame_tick = frame_vblank = 0;
        paced_last = paced;
        renderer.set_frame_latency(paced ? 2 : 1);
        if (paced) {
            const double f = double(g_qpc_frequency);
            const std::int64_t lead = static_cast<std::int64_t>(lead_ms * 1e-3 * f);
            const std::int64_t compose = static_cast<std::int64_t>(2.5e-3 * f);  // composition deadline after a vblank
            const std::int64_t now_q = qpc_now();
            // (Pacing to the screen's own refreshes, VRR or not: XPAR's window is always composed by Windows, so a VRR
            // screen runs at its maximum with it - a pace below that, Blur Busters' VRR rule, only repeated frames;
            // tried 2026-10-07, the TV stayed at 119 Hz with NVIDIA's windowed G-SYNC on, for the presenter as well.)
            std::int64_t v = vblank.next_after(now_q - compose + lead);  // first vblank whose deadline - lead is ahead
            if (last_target_vblank && v <= last_target_vblank + static_cast<std::int64_t>(vblank.period / 2))
                v = last_target_vblank + static_cast<std::int64_t>(vblank.period);
            last_target_vblank = v;
            // New game frames are taken in while waiting for the refresh, each as its own GPU submission, so
            // the refresh itself only warps (taking a frame in costs several ms of GPU at 4K). One that
            // arrives too close to the refresh waits until just after it.
            const std::int64_t tick = v + compose - lead;
            frame_tick = tick; frame_vblank = v;
            const std::int64_t budget = static_cast<std::int64_t>((intake_ms + 1.0) * 1e-3 * f);
            const bool can_take_in = g_app.visible && !generation_aside() && !latewarp_aside && renderer.session_open(sh.session) &&
                                     sh.backbuffer_width == renderer.width() && sh.backbuffer_height == renderer.height();
            for (;;) {
                const std::int64_t t = qpc_now();
                // A frame whose motion samples are on their way: finished as soon as the GPU has them, and
                // before the refresh at the latest.
                if (intake.slot >= 0) {
                    if (renderer.intake_completed(intake_fence) || t >= tick) {
                        const double w0 = now_seconds();
                        renderer.wait_for_intake(intake_fence);
                        const double w1 = now_seconds();
                        intake_wait_ms += (w1 - w0) * 1000.0;
                        renderer.begin_intake();
                        take_in_finish(settings);
                        renderer.submit_work(true);
                        const double sample_ms = intake_cpu_ms + (w1 - w0) * 1000.0 + (now_seconds() - w1) * 1000.0;
                        intake_ms = std::clamp(0.8 * intake_ms + 0.2 * std::max<double>(renderer.last_intake_gpu_ms(), sample_ms), 2.0, 12.0);
                        if (++intakes % 600 == 0) logf("game frames taken in between refreshes: %.1f ms each (smoothed)", intake_ms);
                        continue;
                    }
                    sleep_until(std::min(tick, t + static_cast<std::int64_t>(2.5e-4 * double(g_qpc_frequency))));
                    continue;
                }
                if (t >= tick) break;
                const int newest = can_take_in ? find_newest() : -1;
                if (newest >= 0 && sh.slots[newest].frame_id != waiting_frame) { waiting_frame = sh.slots[newest].frame_id; waiting_since = t; }
                // ...unless it has already waited a whole refresh (taking in would never fit otherwise).
                const bool overdue = newest >= 0 && t - waiting_since > static_cast<std::int64_t>(vblank.period);
                if (newest >= 0 && (t + budget < tick || overdue)) {
                    renderer.begin_intake();
                    const double t0 = now_seconds();
                    const bool taken = take_in_start(newest, settings);
                    if (taken && intake.sampled) {  // the rest once the samples are back (above)
                        renderer.submit_work();
                        intake_fence = renderer.intake_submitted();
                        intake_cpu_ms = (now_seconds() - t0) * 1000.0;
                        continue;
                    }
                    if (taken) take_in_finish(settings);
                    renderer.submit_work();
                    if (taken) {
                        intake_ms = std::clamp(0.8 * intake_ms + 0.2 * std::max<double>(renderer.last_intake_gpu_ms(), (now_seconds() - t0) * 1000.0), 2.0, 12.0);
                        if (++intakes % 600 == 0)
                            logf("game frames taken in between refreshes: %.1f ms each (smoothed)%s", intake_ms, overdue ? ", this one late" : "");
                    }
                    continue;
                }
                sleep_until(std::min(tick, t + static_cast<std::int64_t>(1e-3 * f)));  // look for new frames every ms
            }
        } else {
            last_target_vblank = 0;
        }
        wake_qpc = qpc_now();
        if (!renderer.session_open(sh.session)) {
            held.clear(); source = {}; source_frame = 0; intake.slot = -1;
            if (!renderer.open_session(sh.producer_pid, sh.session, error)) {
                set_status("Waiting for game: %s", error.c_str());
                Sleep(100); continue;
            }
            logf("session %llu opened", static_cast<unsigned long long>(sh.session));
        }
        if (sh.backbuffer_width != renderer.width() || sh.backbuffer_height != renderer.height()) {
            if (renderer.resize(sh.backbuffer_width, sh.backbuffer_height)) session.latewarp_state.retry_now(now_seconds());
        }
        // (HDR switched on or off in the game, or its colour space set after its swap chain was made)
        renderer.set_output(static_cast<DXGI_FORMAT>(sh.backbuffer_format), sh.color_space);
        {
            // The overlay window should cover exactly the game's frame; a mismatch (display scaling,
            // windowed modes) would crop or offset the picture, so it is logged when it changes.
            static std::uint32_t logged_w = 0, logged_h = 0;
            const std::uint32_t cw = g_app.client_w, ch = g_app.client_h;
            if (cw && ch && (cw != logged_w || ch != logged_h)) {
                logf("overlay window %ux%u, game frame %ux%u%s", cw, ch, sh.backbuffer_width, sh.backbuffer_height,
                     cw == sh.backbuffer_width && ch == sh.backbuffer_height ? "" : " (MISMATCH)");
                logged_w = cw; logged_h = ch;
            }
        }

        PoseSettings ps;
        ps.use_mouse = settings.use_mouse != 0;
        ps.use_stick = settings.use_controller != 0;
        ps.input_paced = settings.even_pacing != 0;  // (Even pacing: the stick's turn shown evenly - PoseModel::input_paced_theta)
        ps.async_fit = true;  // (the fit runs on its own thread: tens of ms with a controller)
        ps.rotation_extrapolation = settings.rotation_extrapolation;
        ps.movement_refreshes = settings.movement_frames >= fw::kMovementNoLimit ? -1 : int(settings.movement_frames);
        ps.prediction = settings.auto_prediction == 7 ? 0.0 : settings.prediction_ms / 1000.0;  // (7: none - see predict_camera_time)
        // Auto: half a game frame, or a quarter when the game sends no HUD layers - the HUD/weapon mask
        // misses some pixels (semi-transparent HUD), and a shorter warp moves them less. A whole game frame
        // when XPAR estimates the motion from the picture itself (no DLSS or FSR): its camera cannot be
        // carried ahead of the newest frame as well (RE2: raw mouse input, ~100 mouse events a second to go
        // by), and showing the moment between the last two frames instead held the view on the camera
        // (slow wander in a replay: 11 px with a quarter, 3 px with a whole frame).
        // (camera as of now, 5: starts from Auto's choice, see the prediction below)
        const std::uint32_t fraction = settings.auto_prediction == 3 || settings.auto_prediction == 5 || settings.auto_prediction == 6
                                           ? (source_motion_estimated ? 1u : game_has_hud_layers ? 2u : 4u)
                                                                     : settings.auto_prediction;
        ps.auto_fraction = (fraction == 1 || fraction == 2 || fraction == 4) ? 1.0 / fraction : 0.0;
        ps.orbit_distance = 0.0;
        ps.use_measured_orbit = measured_orbit();
        ps.max_horizon = settings.max_horizon_ms / 1000.0;
        ps.manual_gain = settings.manual_gain != 0;
        ps.manual_gain_x = settings.manual_gain_x; ps.manual_gain_y = settings.manual_gain_y;
        ps.manual_delay = settings.manual_delay_ms / 1000.0;
        g_app.model.configure(ps);
        {
            CURSORINFO cursor{sizeof(cursor)};
            const bool cursor_visible = GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING);
            // (TestBench, the test game's script driving the mouse: the cursor is the user's, working in another window - not a menu.
            // E030: a game adapter's fresh evidence that its engine holds the mouse - X-Ray shows a stray Windows cursor in play and
            // draws its menus' cursor itself - stands in for the cursor only, with the game in the foreground and the ReShade menu
            // closed; absent, stale or not claimed, the cursor decides - shared/game_input.hpp)
            static gameinput::Reader game_input;
            static int logged_basis = -1;
            static LONG logged_why = -1;
            static bool logged_open = false;
            static double logged_at = 0;
            const bool bench = g_bench_input_owned.load(std::memory_order_relaxed);
            const gameinput::Verdict gi = cursor_visible && !bench ? gameinput::verdict(game_input.get(g_app.pid), qpc_now(), g_qpc_frequency)
                                                                   : gameinput::Verdict{};
            const bool game_front = gi.captured && game_in_foreground();  // (asked only where it can decide)
            const bool overlay = sh.overlay_open != 0;
            const bool open = gameinput::mouse_gate_open(cursor_visible, bench, gi, game_front, overlay);
            g_app.model.set_mouse_gate(open);
            // (the log: every opening and closing at once, a change of what decided it at most once a second - held back, it is
            // logged later if it lasts)
            const int basis = gameinput::gate_basis(cursor_visible, bench, gi, game_front, overlay);
            const LONG why = basis == gameinput::kBasisCursorVisible ? (!gi.present ? -2 : !gi.fresh ? -3 : gi.captured ? -4 : gi.why) : -1;
            const double t_gate = now_seconds();
            if ((basis != logged_basis || why != logged_why) && (open != logged_open || logged_basis < 0 || t_gate - logged_at >= 1.0)) {
                if (basis != gameinput::kBasisCursorVisible)
                    logf("mouse gate: open (%s)", basis == gameinput::kBasisCursorHidden ? "Windows cursor hidden"
                                                  : basis == gameinput::kBasisBench ? "the test bench drives the mouse"
                                                  : "Windows cursor showing, ignored: the game's engine holds the mouse");
                else
                    logf("mouse gate: closed (Windows cursor showing; the game's engine is not shown to hold the mouse: %s)",
                         why == -2 ? "no evidence from the game's adapter" : why == -3 ? "its evidence is stale"
                         : why == -4 ? (overlay ? "the ReShade menu is open" : "the game is not the foreground window")
                         : gameinput::why_text(why));
                logged_basis = basis;
                logged_why = why;
                logged_open = open;
                logged_at = t_gate;
            }
        }
        if (settings.reset_calibration != last_reset) {
            last_reset = settings.reset_calibration;
            g_app.model.reset_fit();
            std::error_code ec; std::filesystem::remove(g_app.profile_path, ec);
            logf("calibration reset");
        }

        // Return slots whose conversion has finished on the GPU - not the one still being taken in: its second step
        // (take_in_finish) reads the slot's camera, matrices and times, and a slot given back can be rewritten by the
        // game before that (its first step done just after the refresh deadline, the second left for the next refresh).
        for (auto it = held.begin(); it != held.end();) {
            if (it->slot != intake.slot && renderer.intake_completed(it->release_value)) {
                InterlockedCompareExchange(&sh.slots[it->slot].state, kFree, kReading);
                it = held.erase(it);
            } else ++it;
        }

        // Frame generation (DLSS, FSR, XeSS - any kind): two or more images presented per rendered frame, or the
        // game calling its DLSS / FSR frame generation (where ReShade sees only the rendered frames' presents).
        // Without its images coming with the frames, the two cannot be combined (generated images would be
        // warped as if they were rendered ones): step aside and say so, and come back when it is turned off.
        if (qpc_now() - fg_window_start >= g_qpc_frequency / 2) {
            const LONG presents = sh.presents_total, frames = sh.frames_total, calls = sh.generation_calls;
            const LONG dp = presents - fg_presents, df = frames - fg_frames, dc = calls - fg_calls;
            const double window_s = double(qpc_now() - fg_window_start) / double(g_qpc_frequency);
            fg_presents = presents; fg_frames = frames; fg_calls = calls; fg_window_start = qpc_now();
            {
                const double per_frame = now_seconds() - fg_per_frame_t < 1.0 ? double(fg_per_frame) : 0.0;
                const double images = std::max(double(std::max<LONG>(dp - df, 0)), per_frame * double(std::max<LONG>(df, 0)));
                fg_gen_known = images > 0 && window_s > 0;
                fg_gen_per_s = fg_gen_known ? images / window_s : 0.0;
            }
            if (df >= 5) {  // the game is rendering (menus and loading screens present without it)
                const double ratio = double(dp) / double(df), called = double(dc) / double(df);
                if (ratio >= 1.6 || called >= 0.5) fg_votes = std::min(fg_votes + 1, 2);
                else if (ratio <= 1.25 && called < 0.1) fg_votes = std::max(fg_votes - 1, -2);
                if (!frame_generation && fg_votes >= 2) {
                    frame_generation = true;
                    logf("frame generation detected (%.1f presented images, %.1f frame generation calls per rendered frame)%s", ratio, called,
                         ": stepping aside until it is off");
                } else if (frame_generation && fg_votes <= -2) {
                    frame_generation = false;
                    logf("frame generation off");
                }
            }
        }
        const bool aside = generation_aside();
        // (no message while reprojection is off - the add-on takes frame generation's images only while it is
        // on - or for 2 s after it is turned back on, while they start coming again)
        if (settings.enabled && !was_enabled) enabled_since = now_seconds();
        was_enabled = settings.enabled != 0;
        const bool settling = !settings.enabled || now_seconds() - enabled_since < 2.0;
        sh.presenter.frame_generation = aside ? (settling ? 0u : 1u) : frame_generation ? 2u : 0u;
        // The game's ReShade effects on the picture (output_effects.hpp): drawn while the game has any on, its ReShade menu is closed (the
        // game draws them then) and this picture is the one on screen - the add-on switches the game's own off while they are drawn.
        if (fx_state >= 2) {
            fx.want(settings.reshade_on_output && sh.reshade_fx_active && !sh.overlay_open && g_app.visible && g_app.has_frames && !aside && !memory_aside && !latewarp_aside);
            if (sh.reshade_preset_serial != fx_serial) { fx_serial = sh.reshade_preset_serial; fx.reload_preset(); }
            sh.presenter.reshade_drawn_qpc = fx.drawn_qpc();
            sh.presenter.reshade_gpu_ms = fx.gpu_ms();
            sh.presenter.reshade_state = fx.drawing() ? 3u : 2u;
            if (fx.drawing() != fx_drawing) {
                fx_drawing = fx.drawing();
                logf(fx_drawing ? "ReShade effects on the picture: drawn" : "ReShade effects on the picture: not drawn (no effect on in the game, its menu open, or the picture not shown)");
            }
        }
        // (game not in front / disabled / frame generation / video memory short: don't compete with it for the GPU. No Latewarp:
        // nothing to show that the game does not)
        if (!g_app.visible || aside || memory_aside || latewarp_aside) {
            if (aside || memory_aside || latewarp_aside) g_app.has_frames = false;
            record_timeline(sh, settings);
            record_hooks(sh, now_seconds());
            // (while paused, what keeps it so - every 5 s)
            if (now_seconds() - last_pause_log > 5.0) {
                last_pause_log = now_seconds();
                const auto latest = static_cast<std::uint64_t>(sh.latest_ready_frame);
                int latest_generated = -1;
                for (const auto& m : sh.slots) if (m.frame_id == latest && m.state != kFree) latest_generated = 0;
                logf("paused: visible %d, stepped aside %d (video memory %d), reprojection %s, frame generation %d (last generated image %.1f s ago), newest frame %llu "
                     "with %d generated images, ReShade menu %s", int(g_app.visible), int(aside), int(memory_aside), settings.enabled ? "on" : "off", int(frame_generation),
                     now_seconds() - fg_per_frame_t, static_cast<unsigned long long>(latest), latest_generated, sh.overlay_open ? "open" : "closed");
            }
            source_frame = sh.latest_ready_frame;
            pacing_paused = true;
            as_is_frame = 0;  // (the window may have been hidden: drawn again when it comes back)
            presented_last = true;
            Sleep(10);
            continue;
        }
        if (pacing_paused) {
            // Back from a pause (alt-tab, hidden overlay): the frame statistics and our vblank schedule are
            // stale. Start over exactly like switching the present lead off and on again.
            pacing_paused = false;
            vblank = VblankClock{};
            vblank.set_display_hz(g_app.display_mode_hz.load());
            last_target_vblank = 0;
            renderer.set_frame_latency(1);
            logf("pacing re-synchronised after a pause");
        }

        // Without pacing, the frame is taken in right here, in the refresh (paced loops take frames in
        // between refreshes, above).
        auto* list = renderer.begin_frame();
        if (!paced) {
            const int newest = find_newest();
            if (newest >= 0) take_in(newest, settings);
        }

        const double now = now_seconds();
        Prediction applied{};
        WarpResult result;
        const auto& [warped, hybrid_decision, hybrid_vm_used] = result;
        // The viewmodel mask (Settings::viewmodel_mask - automatic since E020: the add-on sets it while the game adapter tells the
        // first-person draws): the first-person models by their exact outline, from the adapter's coverage and depth range
        // (Renderer::set_viewmodel) - Latewarp's NoWarpMask, with the game's HUD layers; for a frame without them, the warp as without
        // it. The panel's line: the last 10 s.
        renderer.set_viewmodel(settings.viewmodel_mask != 0);
        {
            static std::uint32_t vm_refreshes = 0, vm_with = 0, hybrid_vm_at = 0;
            static std::int64_t vm_window = 0;
            const bool wanted = settings.viewmodel_mask != 0;
            if (wanted && source.valid) {
                ++vm_refreshes;
                if (source.has_viewmodel) ++vm_with;
            }
            const char* note = !wanted ? ""
                : !source.has_viewmodel ? "no coverage from the game this frame (adapter off or still checking, no weapon out, a menu)"
                : "";
            const std::uint32_t state = !wanted ? 0u : note[0] ? 2u : 1u;
            if (state != sh.presenter.viewmodel_state) {
                if (state == 1) logf("viewmodel mask: in use (E033 NVIDIA hybrid NoWarpMask)");
                else if (state == 2) logf("viewmodel mask: available but not in use: %s", note);
                else logf("viewmodel mask: off (no game adapter tells the first-person draws)");
            }
            std::snprintf(sh.presenter.viewmodel_note, sizeof(sh.presenter.viewmodel_note), "%s", note);
            sh.presenter.viewmodel_state = state;
            const std::int64_t q = qpc_now();
            if (q - vm_window >= 10 * g_qpc_frequency) {
                const std::uint32_t warps = session.hybrid_vm_warps_total - hybrid_vm_at;
                if (wanted && vm_window) logf("viewmodel mask: last 10 s %u refreshes, %u with a coverage, %u warps drew with it", vm_refreshes, vm_with, warps);
                sh.presenter.viewmodel_refreshes = vm_refreshes;
                sh.presenter.viewmodel_warped = warps;
                vm_refreshes = vm_with = 0;
                hybrid_vm_at = session.hybrid_vm_warps_total;
                vm_window = q;
            }
        }
        if (source.valid && settings.enabled && !settings.show_original && !sh.overlay_open && source.has_depth) {
            // (paced: the camera as of the planned wake-up, a fixed time before the refresh it is meant for - not
            // the moment the loop got there, which varies by a fraction of a millisecond and would jitter the motion)
            const double t_camera = frame_tick && seconds(frame_tick) <= now ? seconds(frame_tick) : now;
            planned_camera_t = t_camera;
            if (settings.auto_prediction != 7) zero_offset_set = false;
            g_app.model.set_position_clock(t_camera);
            g_app.model.set_refresh_interval(vblank.period > 0 ? vblank.period / double(g_qpc_frequency) : 0.0);
            auto relative = [&](Prediction p) {
                return view_mode(source_update.active)
                    ? from_render(p, source_basis, g_app.model.world_up()) : p;
            };
            auto predict = [&](double t) { return relative(g_app.model.predict(t)); };
            Prediction p = predict(t_camera);
            // Camera as of now (Auto latency 5): Auto's camera moved forward to this moment, the mouse up to now
            // through the learned model - as far as the uncovered edge allows: no more of the screen than
            // edge_limit_pct of its width beyond what Auto's own camera uncovers (bisection on the time; the
            // edge grows with it during a turn).
            // The limit is Auto's own turn away from the game's frame right now, per axis (left/right, up/down): the
            // warp may not uncover more at either edge - nor warp the scenery behind a held weapon further - than
            // Auto does, plus the extra allowed. (Against Auto's largest turn of the last 100 ms, quick back-and-forth
            // kept the limit high: "now" stayed turned that far all the time, and the weapon showed artifacts.) The
            // time ahead follows the allowed one gradually (at most 0.6 ms back / 0.25 ms forward per refresh):
            // jumping to it every refresh made the camera tremble.
            if (settings.auto_prediction == 5) {
                const double ahead = std::max(0.0, g_app.model.latency() - g_app.model.effective_prediction());
                const double sx = std::fabs(source_camera.view_to_clip[0]), sy = std::fabs(source_camera.view_to_clip[5]);
                auto edge_x = [&](const Prediction& q) { return 0.5 * std::tan(std::min(std::fabs(q.yaw), 1.4)) * sx; };
                auto edge_y = [&](const Prediction& q) { return 0.5 * std::tan(std::min(std::fabs(q.pitch), 1.4)) * sy; };
                const double extra = std::max(0.0f, settings.edge_limit_pct) / 100.0;
                const double limit_x = edge_x(p) + extra, limit_y = edge_y(p) + extra;
                auto within = [&](const Prediction& q) { return edge_x(q) <= limit_x && edge_y(q) <= limit_y; };
                double allowed = ahead;
                if (!settings.edge_unlimited && !within(predict(t_camera + ahead))) {
                    double lo = 0, hi = ahead;
                    for (int it = 0; it < 7; ++it) {
                        const double mid = 0.5 * (lo + hi);
                        if (within(predict(t_camera + mid))) lo = mid; else hi = mid;
                    }
                    allowed = lo;
                }
                now_ahead = std::clamp(now_ahead + std::clamp(allowed - now_ahead, -0.6e-3, 0.25e-3), 0.0, ahead);
                if (now_ahead > 0) p = predict(t_camera + now_ahead);
            } else if (settings.auto_prediction == 6) {
                // Lowest latency without edge fill: the latest camera time whose view stays between the game's last two
                // frames' cameras (per axis) - everything the warp reveals then was rendered by one of them (the older
                // one through background memory). From now back to one game frame before the newest. The time follows
                // gradually: back faster (1.5 ms per refresh, a flick's edge), forward slowly (0.25 ms).
                const double ahead = std::max(0.0, g_app.model.latency() - g_app.model.effective_prediction());
                const double frame = g_app.model.frame_interval();
                double previous[2] = {0, 0};
                if (render_history.corrected || (shown_frame != source_frame && view_mode(source_update.active)))
                    render_history.delta(source_basis, g_app.model.world_up(), previous);
                else g_app.model.previous_source_delta(previous);
                constexpr double kTolerance = 1e-3;  // radians (~0.06 degrees)
                auto covered = [&](const Prediction& q) {
                    const double d[2] = {q.yaw, q.pitch};
                    for (int k = 0; k < 2; ++k)
                        if (d[k] < std::min(0.0, previous[k]) - kTolerance || d[k] > std::max(0.0, previous[k]) + kTolerance) return false;
                    return true;
                };
                // (predict(t) shows the camera as of t - ahead: the oldest allowed is one frame before the newest frame)
                const double oldest = std::min(0.0, g_app.model.source_time() - (frame > 0 ? frame : 0.0) + ahead - t_camera);
                double allowed = ahead;
                const Prediction furthest = predict(t_camera + ahead);
                // (forward only while the camera turns: standing still everything is covered, which says nothing - the time crept up to
                // all of `ahead` in about a second, 0.25 ms a refresh, and the next turn started a whole game frame further on, with
                // the room of none: a big smear across the screen every time, in every game, while a turn kept going never had it)
                const bool turning = std::fabs(previous[0]) > kTolerance || std::fabs(previous[1]) > kTolerance ||
                                     std::fabs(furthest.yaw) > kTolerance || std::fabs(furthest.pitch) > kTolerance;
                if (!covered(furthest)) {
                    double lo = oldest, hi = ahead;
                    for (int it = 0; it < 8; ++it) {
                        const double mid = 0.5 * (lo + hi);
                        if (covered(predict(t_camera + mid))) lo = mid; else hi = mid;
                    }
                    allowed = lo;
                }
                // (even pacing driving the turn - PoseModel::input_paced_theta: the allowed time steps back whenever a game frame
                // carrying less game time comes - EDF6's one-tick frames - and following it took back up to 1.5 ms of the turn in
                // a refresh: a dip of a fifth of its step, now and then (2026-11-19, seq_4). So the lowest allowed time of the last
                // second, followed at most 0.1 ms a refresh either way: the pace of the turn stays the stick's; now and then a
                // sliver of edge, a fraction of a tick, may want the edge fill)
                const bool paced = g_app.model.paced_last();
                paced_allowed.emplace_back(now, allowed);
                while (!paced_allowed.empty() && paced_allowed.front().first < now - 1.0) paced_allowed.pop_front();
                if (paced) {
                    double low = allowed;
                    for (const auto& a : paced_allowed) low = std::min(low, a.second);
                    now_ahead = std::clamp(now_ahead + std::clamp(low - now_ahead, -0.1e-3, 0.1e-3), oldest, ahead);
                } else
                    now_ahead = std::clamp(now_ahead + std::clamp(allowed - now_ahead, -1.5e-3, turning ? 0.25e-3 : 0.0), oldest, ahead);
                if (now_ahead != 0) p = predict(t_camera + now_ahead);
            } else if (settings.auto_prediction == 7) {
                // XPAR adds no latency: the turn shown as of the present less the game's own latency - the median the XPAR row
                // under the frame counter counts against (LatencyRows), which then reads 0. Not ahead of the game's latency (5,
                // camera as of now), not behind it (the fractions; 6 in turns), whatever the frame time does: in a turn the view
                // runs past the newest frame by its age (the edge fill covers what that uncovers), and past a late frame it runs on
                // instead of falling behind (up to max_horizon). Movement is not predicted (position_at: as in every mode).
                double wait = 0;
                if (!present_waits.empty()) {
                    std::vector<double> v(present_waits.begin(), present_waits.end());
                    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                    wait = v[v.size() / 2];
                }
                const double game_latency = g_app.model.latency_median() > 0 ? g_app.model.latency_median() : g_app.model.latency();
                const double target = wait - game_latency;  // (the camera's time against the planned wake-up)
                // (followed at most 0.1 ms a refresh: the median steps as frames come in - a jump would show as a hitch in a turn)
                if (!zero_offset_set) { zero_offset = target; zero_offset_set = true; }
                else zero_offset += std::clamp(target - zero_offset, -0.1e-3, 0.1e-3);
                p = relative(g_app.model.predict_camera_time(t_camera + zero_offset));
                now_ahead = zero_offset + g_app.model.latency();  // (the same time, as predict(t_camera + now_ahead) asks it)
            } else {
                now_ahead = 0;
            }
            g_app.model.set_display_ahead(now_ahead);
            {   // (the predicted camera's auto horizon: how far past its frame's input cutoff the camera shown is - median, ~2 s)
                const double cutoff = settings.manual_gain ? settings.manual_delay_ms / 1000.0 : g_app.model.params(0).delay;
                feed_horizon.add(p.horizon - cutoff);
            }
            if (g_app.model.paced_last()) ++log_paced;
            if (settings.invert_warp) p.camera = apply_rotation(source_basis, g_app.model.world_up(), -p.yaw, -p.pitch, source_basis.pos);
            applied = p;
            result = evaluate_latewarp(list, settings, p, now);
        }
        // Menus and loading screens often skip the game's usual frame (no DLSS call, no tags): when several
        // presents in a row bring no frame, step aside and let the game's own picture show.
        // (Latewarp tried again after it failed: not before it has warped)
        g_app.has_frames = source.valid && sh.presents_without_frame < 3 && session.latewarp_state.may_show(warped);
        // The same picture as the one presented last - this frame shown as it is again (the camera has not
        // moved, or nothing is warped), nothing drawn on it that changes: nothing to draw or present. With a still
        // camera the GPU does nothing at all between game frames.
        // (the frame counter - Settings::fps_counter: its numbers as of the last half second; a picture is presented when they
        // change, twice a second at most, even when nothing else has)
        renderer.set_fps_counter(settings.fps_counter, std::uint32_t(sh.presenter.source_fps + 0.5f), std::uint32_t(sh.presenter.output_fps + 0.5f),
                                 settings.fps_counter_scale);
        if (settings.fps_counter && settings.latency_counter) latency_rows.update(now_seconds());
        {
            // (FT: the game's frame time, from the same half-second figure as the GAME row - user 2026-11-18: the whole input to
            // screen latency shown before read as what XPAR adds)
            const float game_fps = sh.presenter.source_fps;
            renderer.set_latency_rows(settings.latency_counter != 0, game_fps >= 1.0f, game_fps >= 1.0f ? 1000.0f / game_fps : 0.0f,
                                      latency_rows.known, latency_rows.xpar);
            // ("WITH FG:" under GAME, only while the game's frame generation runs - detected, or its images coming with the
            // frames: the game's frames a second plus the images its frame generation makes - user 2026-11-18)
            const bool gen_on = frame_generation || now_seconds() - fg_per_frame_t < 1.0;
            renderer.set_generated_row(gen_on, gen_on && fg_gen_known, game_fps + float(fg_gen_per_s));
        }
        const bool as_is = !warped && !settings.overlay_debug && !settings.show_mask && g_app.has_frames && !g_rec.busy &&
                           !renderer.fps_counter_dirty();
        const bool same_picture = as_is && shown_frame && as_is_frame == shown_frame && as_is_w == renderer.width() && as_is_h == renderer.height();
        // (development, TestBench: this refresh's picture copied for the test game's scorer - BenchDoor)
        const int bench_slot = g_bench.on && !same_picture ? g_bench.arm(g_app.pid, renderer) : -1;
        const std::int64_t bench_call = qpc_now();
        if (same_picture) renderer.skip_frame();
        // (the recording's dot: red while it records, amber while it is written out - see the blit shader)
        else renderer.finish_frame(warped, (settings.overlay_debug ? (warped ? 1 : 2) : 0) | (g_rec.active ? 4 : g_rec.busy ? 8 : 0), paced_last);
        if (g_bench.on && g_bench.h) {
            bench::Refresh e{};
            e.fence_value = bench_slot >= 0 ? g_bench.value : 0;
            e.slot = bench_slot;
            e.flags = (warped ? bench::kWarped : 0u) | (same_picture ? bench::kRepeat : 0u) |
                      (!g_app.visible || !g_app.has_frames ? bench::kNotShown : 0u) | (source_camera.estimated ? bench::kEstimated : 0u) |
                      (!same_picture && bench_slot < 0 ? bench::kNoCopy : 0u);
            e.qpc_present_call = bench_call;
            e.qpc_target_vblank = frame_vblank;
            e.qpc_camera = planned_camera_t > 0 ? static_cast<std::int64_t>((planned_camera_t + now_ahead) * double(g_qpc_frequency)) : 0;
            e.source_frame = shown_frame;
            e.source_qpc_present = g_bench.frame_qpc(shown_frame);
            const bool aimed = warped;  // (the camera the warp drew for; as it is: the frame's own)
            const CameraBasis& target = aimed ? applied.camera : source_basis;
            auto put = [](float* d, const Vec3& v) { d[0] = float(v.x); d[1] = float(v.y); d[2] = float(v.z); };
            put(e.source_pos, source_basis.pos); put(e.source_right, source_basis.right); put(e.source_up, source_basis.up); put(e.source_fwd, source_basis.fwd);
            put(e.target_pos, target.pos); put(e.target_right, target.right); put(e.target_up, target.up); put(e.target_fwd, target.fwd);
            e.frame_interval = float(g_app.model.frame_interval());
            e.held_back = 0.0f;
            e.hud_source = sh.presenter.hud_source;
            e.source_qpc_model = static_cast<std::int64_t>(g_app.model.source_time() * double(g_qpc_frequency));
            e.model_latency_ms = float(g_app.model.latency() * 1000.0);
            e.display_ahead_ms = float(now_ahead * 1000.0);
            e.game_latency_ms = float((g_app.model.latency_median() > 0 ? g_app.model.latency_median() : g_app.model.latency()) * 1000.0);
            for (int k = 0; k < 2; ++k) {
                e.model_delay_ms[k] = float(g_app.model.params(k).delay * 1000.0);
                e.model_tau_ms[k] = float(g_app.model.params(k).tau * 1000.0);
            }
            e.auto_mode = std::uint32_t(settings.auto_prediction);
            const auto ps = renderer.present_stats();
            e.present_count = ps.last_present_count; e.present_refresh_count = ps.present_refresh; e.sync_refresh_count = ps.sync_refresh; e.sync_qpc = ps.sync_qpc;
            if (vblank.valid()) g_bench.h->refresh_hz_x1000 = std::uint32_t(double(g_qpc_frequency) / vblank.period * 1000.0);
            g_bench.h->hud_source = sh.presenter.hud_source;      // (the HUD cycle: where this refresh's HUD came from)
            sh.presenter.bench_relearn = g_bench.h->hud_relearn;  // (...and its asks to learn the HUD again)
            g_bench.publish(e);
        }
        presented_last = !same_picture;
        as_is_frame = as_is ? shown_frame : 0;
        as_is_w = renderer.width(); as_is_h = renderer.height();
        // Ctrl+Shift+M marks "it looks bad now" in the log. Both keys (this and Ctrl+Shift+D below) only with
        // "Record detailed diagnostics" ticked: pressed by accident, a capture freezes the game for a second.
        const bool keys_on = settings.record_diagnostics != 0;
        const bool mark_down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState('M') & 0x8000);
        const int mark = mark_down && !g_app.mark_was_down ? 1 : 0;
        g_app.mark_was_down = mark_down;
        if (mark) logf("MARK (user flagged a bad moment)");
        // Ctrl+Shift+D (development): saves the newest game frame, the warped output, the upscaler's output,
        // depth, motion vectors, the motion analysis and the masks (half-float RGBA, 8-byte header: width,
        // height) to captures\.
        const bool dump_down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState('D') & 0x8000);
        // The key keeps the current game frame's picture, depth and motion vectors on the GPU (quick), and the
        // next game frame's too; the capture itself is written on the one after, together with the two kept
        // ("prev2_", "prev_"): three consecutive game frames, and their cameras (_cameras.txt). (Reading
        // everything back and writing it stalls the presenter for about a second, so the frame after a capture
        // would be dozens of frames later.)
        auto dump_frame = [&]() {
            DumpFrame d;
            d.frame = shown_frame; d.cam = source_camera; d.s = source; d.mv_valid = mv_scale.valid;
            for (const auto& [f, t] : frame_times) if (f == shown_frame) d.time = t;
            for (int k = 0; k < 2; ++k) d.mv[k] = mv_scale.scale(k, k ? source.depth_rect.h : source.depth_rect.w);
            return d;
        };
        const bool dump_now = source.valid && intake.slot < 0;
        if (dump_down && !g_app.dump_was_down && !dump_stage) dump_requested = true;
        if (dump_requested && dump_now) {
            dump_requested = false;
            renderer.stash_source(1, source.has_hudless);
            dump_frames[0] = dump_frame();
            dump_stage = 1; dump_after = shown_frame;
        } else if (dump_stage == 1 && dump_now && shown_frame != dump_after) {
            renderer.stash_source(0, source.has_hudless);
            dump_frames[1] = dump_frame();
            dump_stage = 2; dump_after = shown_frame;
        } else if (dump_stage == 2 && dump_now && shown_frame != dump_after) {
            dump_stage = 0;
            dump_frames[2] = dump_frame();
            static int captures = -1;
            const auto dir = g_app.data_dir / L"captures";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (captures < 0) {  // (continue after the captures already there: a new session used to overwrite them)
                captures = 0;
                for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                    const std::wstring name = entry.path().filename().wstring();
                    if (name.rfind(L"capture_", 0) == 0) captures = std::max(captures, _wtoi(name.c_str() + 8));
                }
            }
            const int n = ++captures;
            for (const auto& [which, name] : {std::pair{0, L"frame"}, std::pair{1, L"output"}, std::pair{2, L"scene"}, std::pair{3, L"depth"},
                                              std::pair{4, L"motion"}, std::pair{5, L"object"}, std::pair{6, L"mask"}, std::pair{7, L"hudscore"},
                                              std::pair{8, L"world"}, std::pair{10, L"prev_frame"},
                                              std::pair{11, L"prev_depth"}, std::pair{12, L"prev_motion"}, std::pair{14, L"prev_hudless"},
                                              std::pair{15, L"prev2_frame"}, std::pair{16, L"prev2_hudless"}, std::pair{17, L"prev2_depth"},
                                              std::pair{18, L"prev2_motion"}, std::pair{19, L"hudless"},
                                              std::pair{26, L"ui"},
                                              std::pair{35, L"share"}}) {
                std::vector<std::uint16_t> px;
                std::uint32_t cw = 0, ch = 0;
                if (which == 2 && !source.has_scene) { logf("capture %d: no upscaler output this frame", n); continue; }
                if (which == 19 && !source.has_hudless) continue;
                if (which == 26 && !source.has_ui) continue;
                if (!renderer.read_back(which, px, cw, ch)) continue;
                const auto path = dir / (L"capture_" + std::to_wstring(n) + L"_" + name + L".f16");
                FILE* f = nullptr;
                if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
                    const std::uint32_t header[2] = {cw, ch};
                    std::fwrite(header, sizeof(header), 1, f);
                    std::fwrite(px.data(), 2, px.size(), f);
                    std::fclose(f);
                }
            }
            // Per frame (prev2, prev, current): the frame, its time, the rectangles of the picture and the depth, the
            // motion vector scale (to uv), depth_inverted, then the projection and the game's reprojection to the
            // previous frame (row vector: prev = clip * M).
            FILE* f = nullptr;
            if (_wfopen_s(&f, (dir / (L"capture_" + std::to_wstring(n) + L"_cameras.txt")).c_str(), L"w") == 0 && f) {
                static const char* const kNames[] = {"prev2", "prev", "current"};
                for (int i = 0; i < 3; ++i) {
                    const DumpFrame& d = dump_frames[i];
                    std::fprintf(f, "%s frame %llu time %.6f color_rect %u %u %u %u depth_rect %u %u %u %u mv_scale %.9g %.9g %d depth_inverted %u estimated %u hudless %d generated %d per_frame %d\n",
                                 kNames[i], static_cast<unsigned long long>(d.frame), d.time, d.s.color_rect.x, d.s.color_rect.y, d.s.color_rect.w,
                                 d.s.color_rect.h, d.s.depth_rect.x, d.s.depth_rect.y, d.s.depth_rect.w, d.s.depth_rect.h, d.mv[0], d.mv[1],
                                 int(d.mv_valid), d.cam.depth_inverted, d.cam.estimated, int(d.s.has_hudless), d.s.generated, d.s.per_frame);
                    std::fprintf(f, "%s view_to_clip", kNames[i]);
                    for (float v : d.cam.view_to_clip) std::fprintf(f, " %.9g", v);
                    std::fprintf(f, "\n%s clip_to_prev_clip", kNames[i]);
                    for (float v : d.cam.clip_to_prev_clip) std::fprintf(f, " %.9g", v);
                    std::fprintf(f, "\n");
                }
                std::fclose(f);
            }
            logf("capture %d saved: game frames %llu (prev2_), %llu (prev_), %llu", n, static_cast<unsigned long long>(dump_frames[0].frame),
                 static_cast<unsigned long long>(dump_frames[1].frame), static_cast<unsigned long long>(shown_frame));
            renderer.release_stash();  // (its copies of the earlier frames: written, not kept in video memory)
        }
        g_app.dump_was_down = dump_down;
        // Ctrl+Shift+F8 (development): starts / stops a sequence recording (see SequenceRecorder). (Not R: AMD's recording key; not P: RE2 pauses.)
        const bool record_down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(VK_F8) & 0x8000);
        if (record_down && !g_app.record_was_down) {
            if (!g_rec.busy) {
                wchar_t local[MAX_PATH] = {}, exe[MAX_PATH] = {};
                DWORD len = MAX_PATH;
                const std::wstring game = g_app.game_process && QueryFullProcessImageNameW(g_app.game_process, 0, exe, &len)
                                              ? std::filesystem::path(exe).stem().wstring() : g_app.base_dir.parent_path().filename().wstring();
                std::filesystem::path root = g_app.data_dir / L"recordings";
                if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) root = std::filesystem::path(local) / L"FrameWarp" / L"recordings" / game;
                char header[512];
                std::snprintf(header, sizeof(header),
                              "settings follow_share %d share_from_input %d keep_attached %d no_warp_mask %d game_hud_layers %d use_ui_tags %d "
                              "hold_reticles %d measured_orbit %d\n",
                              int(settings.follow_share), int(settings.share_from_input), int(settings.keep_attached), int(settings.no_warp_mask),
                              int(settings.game_hud_layers), int(settings.use_ui_tags), int(settings.hold_reticles), int(measured_orbit()));
                g_rec.start(renderer, root, header);
                logf("sequence recording started: %ls", g_rec.dir.c_str());
            } else if (g_rec.active) {
                g_rec.active = false;
                logf("sequence recording stopped (key): writing it out");
            }
        }
        g_app.record_was_down = record_down;
        if (g_rec.active && now_seconds() - g_rec.started > SequenceRecorder::kRecMaxSeconds) g_rec.active = false;
        if (rec(g_app.csv_outputs)) {
            const auto tm = renderer.last_timing();
            const auto pstats = renderer.present_stats();
            // (the displayed camera too: position and forward, in the game's world; and the orbit pivot - the distance the turn
            // is predicted around, the one measured, the one the recent turns agree on - see PoseModel::orbit)
            const auto& dc = applied.camera;
            // (vm: this refresh's warp drew with the viewmodel mask)
            const int vm = warped && hybrid_vm_used ? 1 : 0;
            const char* engine_label = presenter_engine_label(warped, hybrid_decision);
            wr(g_app.csv_outputs, "%lld,%llu,%d,%.6f,%.6f,%.4f,%.3f,%d,%lld,%lld,%lld,%u,%u,%u,%u,%lld,%ld,%lld,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,0,0,%.2f,%llu,%llu,%s,%s,%ld,%.8f,%.8f,%d,%s,%d\n",
                         qpc_now(), static_cast<unsigned long long>(source_frame), same_picture ? 2 : int(warped), applied.yaw, applied.pitch,
                         applied.horizon * 1000.0, renderer.last_gpu_ms(), mark, tm.submit, tm.gpu_start, tm.gpu_end, pstats.last_present_count,
                         pstats.present_count, pstats.present_refresh, pstats.sync_refresh, pstats.sync_qpc, static_cast<long>(pstats.hr), wake_qpc,
                         dc.pos.x, dc.pos.y, dc.pos.z, dc.fwd.x, dc.fwd.y, dc.fwd.z, g_app.model.orbit(), g_app.model.learned_orbit(),
                         g_app.model.consistent_orbit(), g_app.model.orbit_side(), g_app.model.orbit_lift(), vm,  // (fed_yaw, fed_pitch: 0 - retired)
                         double(sh.feed.horizon_ms),
                         static_cast<unsigned long long>(sh.session), static_cast<unsigned long long>(shown_frame),
                         camera_mode_name(source_update.requested), camera_mode_name(source_update.active), source_update.reason,
                         source_update.applied[0], source_update.applied[1], warped ? int(settings.auto_prediction) : -1,
                         engine_label, 0);  // (overscan_on: XPAR's own warp only - retired)
        }
        record_timeline(sh, settings);
        renderer.set_log_stamps(diag());  // (timestamps read back for the log alone: none without diagnostics)
        // (a refresh: a present, or with pacing a refresh that keeps the same picture - not the 1 ms polls of the
        // unpaced loop while nothing changes)
        if (!same_picture || paced_last) ++stat_frames;
        present_call_ms += renderer.last_present_call_ms();
        {
            const auto ps = renderer.present_stats();
            if (!same_picture && warped && ps.last_present_count) {
                const double camera_t = g_app.model.source_time() + applied.horizon;
                lat_behind.push_back((now - camera_t) * 1000.0);
                shown_presents[ps.last_present_count % 64] = {ps.last_present_count, now_seconds(), camera_t, false, frame_vblank};
                if (planned_camera_t > 0) {  // (Auto latency 7: from the planned wake-up to the present)
                    const double wait = now_seconds() - planned_camera_t;
                    if (wait >= 0 && wait < 0.05) present_waits.push_back(wait);
                    while (present_waits.size() > 120) present_waits.pop_front();
                }
                if (ps.hr == S_OK && ps.present_count && ps.last_present_count >= ps.present_count)
                    lat_queued.push_back(double(ps.last_present_count - ps.present_count));
            }
            if (!same_picture && frame_tick) { planned[planned_at] = {renderer.last_submit_qpc(), frame_tick}; planned_at = (planned_at + 1) % 16; }
            // GPU timing comes back a few frames later: matched with its frame's planned wake-up by submit time.
            const auto tm = renderer.last_timing();
            if (tm.valid && tm.submit != timing_seen) {
                timing_seen = tm.submit;
                for (const auto& pf : planned)
                    if (pf.submit == tm.submit && tm.gpu_end > pf.tick) {
                        auto_lead.ready.push_back(double(tm.gpu_end - pf.tick) * 1000.0 / double(g_qpc_frequency));
                        break;
                    }
            }
            // Presents replaced before they were shown (more presents than refreshes showing them between two
            // statistics): with the newest frame shown at each refresh, a frame that missed its refresh.
            if (ps.hr == S_OK && ps.present_count && ps.present_count != auto_lead.stat_count) {
                if (auto_lead.stat_count && ps.present_count > auto_lead.stat_count && ps.present_refresh > auto_lead.stat_refresh) {
                    const UINT presents = ps.present_count - auto_lead.stat_count, refreshes = ps.present_refresh - auto_lead.stat_refresh;
                    if (presents > refreshes && presents - refreshes < 8) auto_lead.late += static_cast<int>(presents - refreshes);
                }
                auto_lead.stat_count = ps.present_count; auto_lead.stat_refresh = ps.present_refresh;
            }
            if (ps.hr == S_OK && ps.sync_qpc && ps.present_count) {
                auto& e = shown_presents[ps.present_count % 64];
                if (e.count == ps.present_count && !e.done) {
                    e.done = true;
                    const double screen_t = seconds(ps.sync_qpc);
                    if (screen_t >= e.present_t && screen_t - e.present_t < 0.25) {
                        lat_display.push_back((screen_t - e.present_t) * 1000.0);
                        lat_age.push_back((screen_t - e.camera_t) * 1000.0);
                        if (settings.fps_counter && settings.latency_counter && g_app.model.latency_median() > 0)
                            latency_rows.add(now_seconds(), (e.present_t - e.camera_t - g_app.model.latency_median()) * 1000.0);
                    }
                    if (e.target && vblank.period > 0) {
                        const long long r = std::llround(double(ps.sync_qpc - e.target) / vblank.period);
                        if (r >= 0 && r < 8) {
                            ++auto_lead.refreshes[r]; ++auto_lead.matched;
                            // Late (a missed refresh): shown a refresh later than the present just before it.
                            if (auto_lead.prev_count + 1 == ps.present_count && r > auto_lead.prev_r) ++auto_lead.late;
                            auto_lead.prev_count = ps.present_count; auto_lead.prev_r = int(r);
                        }
                    }
                }
            }
            // Once a second of matched presents: the usual refresh count, and the lead from the warp's measured time.
            if (auto_lead.matched >= 120) {
                int mode = 0;
                for (int k = 1; k < 8; ++k) if (auto_lead.refreshes[k] > auto_lead.refreshes[mode]) mode = k;
                if (auto_lead.usual >= 0)
                    auto_lead.margin_ms = auto_lead.late ? std::min(auto_lead.margin_ms + (auto_lead.late > 2 ? 0.5 : 0.25), 4.0)
                                                         : std::max(auto_lead.margin_ms - 0.05, 0.5);
                // (the usual count only from a window that mostly agrees: one of mostly late frames would hide them)
                if (auto_lead.usual < 0 || auto_lead.refreshes[mode] * 10 >= auto_lead.matched * 9) auto_lead.usual = mode;
                if (auto_lead.ready.size() >= 60) {
                    auto& v = auto_lead.ready;
                    const std::size_t k = std::min(v.size() - 1, v.size() * 99 / 100);
                    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
                    auto_lead.target_ms = std::clamp(v[k] + auto_lead.margin_ms, 1.0, 8.0);
                    v.clear();
                }
                auto_lead.late_logged += auto_lead.late; auto_lead.matched_logged += auto_lead.matched;
                std::fill(std::begin(auto_lead.refreshes), std::end(auto_lead.refreshes), 0);
                auto_lead.matched = auto_lead.late = 0;
            }
        }
        log_present_call_max = std::max(log_present_call_max, double(renderer.last_present_call_ms()));

        {
            const auto notes = renderer.take_notes();
            for (const auto& note : notes) logf("%s", note.c_str());
            MotionFit fit;
            const bool have_fit = renderer.take_motion_fit(fit);
            if (have_fit && rec(g_app.csv_motion)) {
                // How well the game's motion vectors match the camera motion computed from depth (1: exactly, for
                // the static scene), with the locked scale; a frame whose depth does not belong to its picture
                // drops here. (Fits come back a few frames later, each with its own frame.)
                const std::uint64_t f = fit.frame;
                double agree[2] = {-1, -1};
                for (int k = 0; k < 2 && mv_scale.valid; ++k) {
                    const double sc = mv_scale.scale(k, k ? source.depth_rect.h : source.depth_rect.w);
                    if (fit.cc[k] > 0) agree[k] = 1.0 - (sc * sc * fit.gg[k] - 2 * sc * fit.gc[k] + fit.cc[k]) / fit.cc[k];
                }
                // camera_fit: how much of the camera's motion the motion vectors explain at their best scale
                // (needs no locked scale; -1: the camera stood still), see camera_check.hpp.
                double camera_fit = -1;
                if (!CameraCheck::quality(fit.gc, fit.gg, fit.cc, fit.samples, camera_fit)) camera_fit = -1;
                wr(g_app.csv_motion, "%lld,%llu,%.0f,%.4f,%.4f,%.4f,%u,%u,%.4f\n", qpc_now(), static_cast<unsigned long long>(f), fit.samples,
                             fit.samples > 0 ? fit.moving / fit.samples : 0.0, agree[0], agree[1], source.depth_rect.w, source.depth_rect.h,
                             camera_fit);
            }
            if (have_fit) learn_from_fit(fit);
            vram.poll(now, notes.empty() ? nullptr : "texture change");
            sh.presenter.vram_pressure = vram.pressure_until >= now ? 1u : 0u;
            sh.presenter.vram_adapter_mb = float(vram.total_mb); sh.presenter.vram_adapter_size_mb = float(vram.size_mb);
            sh.presenter.vram_own_mb = float(vram.own_mb); sh.presenter.vram_budget_mb = float(vram.budget_mb);
        }
        if (now - stat_start >= 0.5) {
            {  // (a wait for the GPU that ran out over a second: its command allocator replaced, not reset - see Renderer::reset_allocator)
                static std::uint64_t replaced_logged = 0;
                if (renderer.allocators_replaced() != replaced_logged) {
                    replaced_logged = renderer.allocators_replaced();
                    logf("GPU work still running after the wait for it ran out: command allocator replaced (%llu so far)", static_cast<unsigned long long>(replaced_logged));
                }
                static std::uint64_t unallocated_logged = 0;
                if (renderer.intakes_unallocated() != unallocated_logged) {
                    unallocated_logged = renderer.intakes_unallocated();
                    logf("game frame left out: a texture it needs could not be made - GPU memory full? (%llu so far)",
                         static_cast<unsigned long long>(unallocated_logged));
                }
                static unsigned peak_logged = 0;  // (the most descriptor copies one command list used: logged as it doubles)
                if (renderer.bank_peak() >= 1024 && renderer.bank_peak() >= 2 * peak_logged) {
                    peak_logged = renderer.bank_peak();
                    logf("descriptor tables: at most %u copies in one command list so far (a bank holds 16384)", peak_logged);
                }
                static std::uint64_t overflows_logged = 0;
                if (renderer.bank_overflows() != overflows_logged) {
                    overflows_logged = renderer.bank_overflows();
                    logf("descriptor tables: a command list used more than its bank holds (%llu so far, most %u)",
                         static_cast<unsigned long long>(overflows_logged), renderer.bank_peak());
                }
            }
            exit_if_device_lost();
            auto& st = sh.presenter;
            st.output_fps = float(stat_frames / (now - stat_start));
            st.source_fps = float(stat_sources / (now - stat_start));  // (over the window: one interval alone swings from 7 to 35 ms in Enshrouded)
            st.warp_gpu_ms = renderer.last_gpu_ms();
            st.source_age_ms = source.valid ? float((now - source_time) * 1000.0) : 0.0f;
            const auto &px = g_app.model.params(0), &py = g_app.model.params(1);
            st.gain_x = float(g_app.model.gain(0)); st.gain_y = float(g_app.model.gain(1));
            st.delay_ms = float(px.delay * 1000.0);
            st.tau_x_ms = float(std::max(0.0, px.tau) * 1000.0); st.tau_y_ms = float(std::max(0.0, py.tau) * 1000.0);  // (kNoSmoothing shown as 0)
            st.latency_ms = float(g_app.model.latency() * 1000.0);
            st.frame_interval_ms = float(g_app.model.frame_interval() * 1000.0);
            st.effective_prediction_ms = float(g_app.model.effective_prediction() * 1000.0);
            st.mv_scale_x = mv_scale.valid ? float(mv_scale.scale(0, source.depth_rect.w)) : 0.0f;
            st.mv_scale_y = mv_scale.valid ? float(mv_scale.scale(1, source.depth_rect.h)) : 0.0f;
            st.mv_fit_quality = float(mv_scale.quality);
            st.moving_fraction = float(mv_scale.moving_fraction);
            // What the presenter costs the GPU (shared with the game), every 10 s.
            // (the feature test changed: the lines now, for the time before the change - each block of lines one state alone)
            if (diag() && (now - last_usage_log >= 10.0 || g_feature_flush)) {
                const std::uint32_t features = g_feature_flush ? g_features_before : g_features_off;
                if (g_feature_flush)
                    logf("feature test: the lines below are the last %.1f s, with %s", last_usage_log > 0 ? now - last_usage_log : 0.0,
                         feature_names(features).c_str());
                const Renderer::GpuUsage u = renderer.take_gpu_usage();
                const double span = last_usage_log > 0 ? now - last_usage_log : 0.0;
                last_usage_log = now;
                // (the HUD/masks/motion part of it, pass by pass)
                const Renderer::PassTimes pt = renderer.take_pass_times();
                if (pt.frames) {
                    const double k = 1.0 / pt.frames;
                    logf("game frame GPU by pass (ms, %u frames): motion analysis %.2f, HUD %.2f, "
                         "character/weapon %.2f, mask %.2f", pt.frames, pt.ms[Renderer::kPassAnalyze] * k,
                         pt.ms[Renderer::kPassHud] * k, pt.ms[Renderer::kPassCharacter] * k,
                         pt.ms[Renderer::kPassMask] * k);
                }
                const auto subs = renderer.take_submissions();
                if (span > 0) logf("GPU submissions: %.1f/s on the refresh queue", subs / span);
                if (span > 0 && (u.intakes || u.warps)) {
                    const double n = std::max<double>(1, u.split);
                    logf("presenter GPU: %.0f%% of the time | game frames %.1f/s, %.2f ms each (reaching the game's textures %.2f, depth+motion %.2f, "
                         "colour copies %.2f, HUD/masks/motion %.2f) | refreshes %.1f/s drawn (%.2f ms each), %.1f/s with nothing new (not drawn)",
                         (u.intake_ms + u.warp_ms) / (span * 10.0), u.intakes / span, u.intakes ? u.intake_ms / u.intakes : 0.0,
                         u.access_ms / n, u.depth_ms / n, u.colour_ms / n, u.rest_ms / n, u.warps / span, u.warps ? u.warp_ms / u.warps : 0.0,
                         u.skipped / span);
                    if (features) logf("feature test: %s", feature_names(features).c_str());
                    // (what the presenter's video memory holds, once a minute)
                    static int memory_reports = 0;
                    if (memory_reports++ % 6 == 0) logf("presenter memory: %s", renderer.memory_report().c_str());
                    // (one line per candidate: the whole report is longer than a log line)
                    if (const std::string learn = renderer.hud_learn_report(); !learn.empty())
                        for (std::size_t at = 0; at < learn.size();) {
                            std::size_t end = learn.find(" | ", at);
                            if (end == std::string::npos) end = learn.size();
                            if (end > at) logf("HUD learning: %s%s", at ? "  " : "", learn.substr(at, end - at).c_str());
                            at = end + 3;
                        }
                }
                if (g_feature_flush) {
                    logf("feature test: from now %s", feature_names(g_features_off).c_str());
                    g_feature_flush = false;
                }
            }
            {
                LARGE_INTEGER qf; QueryPerformanceFrequency(&qf);
                st.display_hz = vblank.period > 0 ? float(double(qf.QuadPart) / vblank.period) : 0.0f;
            }
            st.fit_quality_x = float(px.quality); st.fit_quality_y = float(py.quality);
            {
                // (the camera model, when it changes notably: gain by a fifth, quality by 0.1)
                static double logged[4] = {0, 0, -1, -1};
                auto changed = [](double a, double b) { return (a == 0) != (b == 0) || (a != 0 && std::fabs(b / a - 1.0) > 0.2); };
                if (changed(logged[0], px.gain) || changed(logged[1], py.gain) || std::fabs(logged[2] - px.quality) > 0.1 ||
                    std::fabs(logged[3] - py.quality) > 0.1) {
                    // (smoothing "none": kNoSmoothing - the camera by the input alone; 0 ms: the previous turn carried on, the input on top)
                    auto smooth = [](double tau) { char b[24]; if (tau < 0) std::snprintf(b, sizeof(b), "none"); else std::snprintf(b, sizeof(b), "%.0f ms", tau * 1000.0); return std::string(b); };
                    logf("camera model: yaw gain %.4g (quality %.2f, smoothing %s, delay %.0f ms), pitch gain %.4g (quality %.2f, smoothing %s, delay %.0f ms)",
                         px.gain, px.quality, smooth(px.tau).c_str(), px.delay * 1000.0, py.gain, py.quality, smooth(py.tau).c_str(), py.delay * 1000.0);
                    logged[0] = px.gain; logged[1] = py.gain; logged[2] = px.quality; logged[3] = py.quality;
                }
            }
            st.controller = g_app.controller ? 1u : 0u;
            st.stick_gain_x = float(px.stick_gain); st.stick_gain_y = float(py.stick_gain);
            st.stick_power_x = float(px.stick_power); st.stick_power_y = float(py.stick_power);
            st.calibrated_x = px.fitted; st.calibrated_y = py.fitted;
            st.frames_presented += stat_frames; st.sources_consumed += stat_sources;
            st.heartbeat_qpc = qpc_now();
            if (!session.latewarp_state.ready()) {}  // (said at the top of the loop)
            else if (!source.valid) set_status("Waiting for frames (need Streamline tags + camera constants)");
            else if (!source.has_depth) set_status("No depth tag from the game: showing unwarped frames");
            else set_status("%s (%s) | queue %s, process %s | HUD split %s | mouse %s | %s",
                            warped ? "warping" : "passthrough",
                            hybrid_decision.active ? hybrid_decision.reason : "latewarp",
                            renderer.queue_priority(), g_gpu_priority,
                            (source.has_hudless && source.has_ui) ? "yes" : "no",
                            !g_app.model.mouse_gate() ? "cursor visible (ignored)" : g_app.model.camera_follows_mouse() ? "camera" : "camera not following (ignored)", session.latewarp.status().c_str());
            {
                // Held back from outside: under 80% of the refresh rate, and the presents themselves took more
                // than half of each output frame's time - for 3 s in a row (6 windows); cleared the same way.
                const double span_ms = (now - stat_start) * 1000.0;
                const bool capped = st.display_hz > 1.0f && stat_frames >= 2 && st.output_fps < 0.8f * st.display_hz &&
                                    present_call_ms > 0.5 * span_ms;
                capped_windows = capped ? std::min(capped_windows + 1, 12u) : (capped_windows > 6 ? 6u : capped_windows > 0 ? capped_windows - 1 : 0u);
                const std::uint32_t before = st.outside_cap_fps;
                st.outside_cap_fps = capped_windows >= 6 ? std::max(1u, std::uint32_t(st.output_fps + 0.5f)) : 0u;
                if (!before && st.outside_cap_fps)
                    logf("output held at %u fps from outside XPAR (the presents themselves are held: a frame rate cap of the graphics driver?)", st.outside_cap_fps);
                else if (before && !st.outside_cap_fps)
                    logf("output no longer held from outside XPAR");
                log_swap_wait_ms += swap_wait_ms; log_present_call_ms += present_call_ms; log_presents += stat_frames;
                swap_wait_ms = present_call_ms = 0;
                if (now - log_since >= 5.0) {
                    auto median = [](std::vector<double>& v) {
                        if (v.empty()) return 0.0;
                        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                        return v[v.size() / 2];
                    };
                    st.lat_behind_ms = float(median(lat_behind)); st.lat_display_ms = float(median(lat_display));
                    st.lat_age_ms = float(median(lat_age));
                    st.presents_queued = lat_queued.empty() ? 0.0f : float(median(lat_queued));
                    st.present_lead_ms = paced_last ? float(settings.present_lead_auto ? auto_lead.lead_ms : settings.present_lead_ms) : 0.0f;
                    if (!lat_behind.empty())
                        logf("latency: game %.1f ms (input to frame, p90) | displayed camera %.1f ms behind when rendered | present to screen %.1f ms "
                             "| camera age on screen %.1f ms (medians; %zu presents matched) | present lead %.2f ms (%s, margin %.2f) | "
                             "presents queued %.1f | late %d of %d (usual: shown %d refreshes after the target vblank)",
                             g_app.model.latency() * 1000.0, st.lat_behind_ms, st.lat_display_ms, st.lat_age_ms, lat_age.size(), st.present_lead_ms,
                             settings.present_lead_auto ? "automatic" : "manual", auto_lead.margin_ms, st.presents_queued, auto_lead.late_logged,
                             auto_lead.matched_logged, auto_lead.usual);
                    {
                        const auto& hk = sh.hooks;
                        if (sh.settings.frame_cap && hk.cap_reflex) logf("prevent GPU queueing: standing aside, the game's NVIDIA Reflex is on");
                        else if (sh.settings.frame_cap && hk.cap_gpu_bound)
                            logf("prevent GPU queueing: the GPU is the limit - one frame queued at most (unless QueueLimit=0) | game %.1f fps | GPU done %.1f ms after the game's present | queued %.0f%%",
                                 hk.cap_game_fps, hk.cap_present_to_done_ms, hk.cap_queued_pct);
                        else if (hk.cap_active)
                            logf("prevent GPU queueing: game held to %.1f fps (now %.1f fps) | GPU done %.1f ms after the game's present, %.1f ms after its frame start | held %.1f ms per frame | queued %.0f%%",
                                 hk.cap_fps, hk.cap_game_fps, hk.cap_present_to_done_ms, hk.cap_start_to_done_ms, hk.cap_wait_ms, hk.cap_queued_pct);
                    }
                    lat_behind.clear(); lat_display.clear(); lat_age.clear(); lat_queued.clear();
                    auto_lead.late_logged = auto_lead.matched_logged = 0;
                    const double span = now - log_since;
                    logf("refresh loop: %.1f presents/s | per present: Present call %.2f ms (max %.1f), swapchain wait %.2f ms | display %.1f Hz",
                         log_presents / span, log_presents ? log_present_call_ms / log_presents : 0.0, log_present_call_max,
                         log_presents ? log_swap_wait_ms / log_presents : 0.0, st.display_hz);
                    if (log_paced)
                        logf("even pacing: the stick's turn shown evenly on %.0f%% of presents", 100.0 * double(log_paced) / std::max(1.0, double(log_presents)));
                    log_paced = 0;
                    log_swap_wait_ms = log_present_call_ms = log_present_call_max = 0; log_presents = 0; log_since = now;
                }
            }
            record_hooks(sh, now);
            stat_frames = stat_sources = 0; stat_start = now;
            if (now - last_profile_save > 10.0) { save_profile(); last_profile_save = now; }
        }
    }
    renderer.wait_idle();
    // (a recording's collector reads the renderer: done with it before the renderer goes - the clip is still written out)
    g_rec.active = false;
    for (int i = 0; i < 2000 && g_rec.collecting; ++i) Sleep(1);
    for (const auto& entry : held) InterlockedCompareExchange(&sh.slots[entry.slot].state, kFree, kReading);
    save_profile();
    session.latewarp.shutdown();
}

// The refresh rate of the display a window is on, as its current mode has it (exact: 119.88 Hz is 120000/1001),
// from the display configuration; the whole-hertz value of the display settings if that is not available.
double display_refresh_hz(HMONITOR monitor) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!monitor || !GetMonitorInfoW(monitor, &mi)) return 0;
    UINT32 path_count = 0, mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < path_count; ++i) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                source.header.size = sizeof(source);
                source.header.adapterId = paths[i].sourceInfo.adapterId;
                source.header.id = paths[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || wcscmp(source.viewGdiDeviceName, mi.szDevice) != 0) continue;
                const auto& r = paths[i].targetInfo.refreshRate;
                if (r.Numerator && r.Denominator) return double(r.Numerator) / double(r.Denominator);
            }
        }
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) return double(dm.dmDisplayFrequency);
    return 0;
}

void follow_game_window() {
    // The display's refresh rate: read again when the game is on another display, and every second (a mode change).
    {
        const HMONITOR monitor = MonitorFromWindow(g_app.game, MONITOR_DEFAULTTONEAREST);
        const double now = now_seconds();
        if (monitor != g_app.display_monitor || now - g_app.display_checked >= 1.0) {
            const double hz = display_refresh_hz(monitor);
            const double before = g_app.display_mode_hz.load();
            if (std::fabs(hz - before) > 1e-3) logf("display refresh rate: %.3f Hz (its current mode)%s", hz, hz > 0 ? "" : " - not known: measured from the presents");
            g_app.display_mode_hz = hz;
            g_app.display_monitor = monitor;
            g_app.display_checked = now;
        }
    }
    HWND game = g_app.game;
    const bool alive = IsWindow(game) != FALSE;
    RECT rc{};
    POINT origin{0, 0};
    bool show = alive && !IsIconic(game) && g_app.shared->settings.enabled && GetClientRect(game, &rc) && ClientToScreen(game, &origin);
    const HWND fg = GetForegroundWindow();
    // (TestBench - only the XPAR test game has it: shown with the game behind other windows too, from the start - a bench runs in
    // the background, and a game started by a background batch never gets the focus; click-through and never activated as always)
    show = show && (fg == game || fg == g_app.overlay || g_bench.on);
    g_app.visible = show;
    // Never cover the game until we actually have frames to show (avoids a black overlay).
    if (show && g_app.has_frames) {
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        SetWindowPos(g_app.overlay, HWND_TOPMOST, origin.x, origin.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_app.client_w = static_cast<std::uint32_t>(w); g_app.client_h = static_cast<std::uint32_t>(h);
    } else if (IsWindowVisible(g_app.overlay)) {
        ShowWindow(g_app.overlay, SW_HIDE);
    }
}

void take_mouse(std::int64_t q, long dx, long dy, int source);
std::mutex g_mouse_mutex;  // (the one writer of the pose's mouse and PredictFeed::raw: the arbiter's emit and the test bench, under it)
// (TestBench: the test game's scripted mouse moves, from the bench header - see shared/test_bench.hpp; not from Windows)
void bench_input_thread() {
    const std::wstring base = L"Local\\XPAR_Bench_" + std::to_wstring(g_app.pid);
    HANDLE signal = CreateEventW(nullptr, FALSE, FALSE, (base + L"_input").c_str());
    HANDLE map = nullptr;
    const bench::Header* h = nullptr;
    std::int64_t taken = 0;
    while (g_app.running) {
        if (signal) WaitForSingleObject(signal, 50); else Sleep(5);
        if (!h) {
            map = OpenFileMappingW(FILE_MAP_READ, FALSE, base.c_str());
            if (map) h = static_cast<const bench::Header*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(bench::Header)));
            if (!h) continue;
        }
        const bool owned = h->input_owner == 1;
        if (owned != g_bench_input_owned.load()) {
            g_bench_input_owned = owned;
            logf(owned ? "test bench: the test game's script drives the mouse (Windows' mouse not taken; shown while the game is behind other windows)"
                       : "test bench: the mouse from Windows again");
        }
        const std::int64_t n = h->mouse_written;
        if (n - taken > bench::kMouseRing) taken = n - bench::kMouseRing;
        for (; taken < n; ++taken) {
            const auto& e = h->mouse[taken % bench::kMouseRing];
            if (owned) { std::lock_guard lock(g_mouse_mutex); take_mouse(e.qpc, e.dx, e.dy, 2); }
        }
    }
    if (h) UnmapViewOfFile(h);
    if (map) CloseHandle(map);
    if (signal) CloseHandle(signal);
}

// (under g_mouse_mutex: from the arbiter - one source at a time, each movement once - or the test bench)
void take_mouse(std::int64_t q, long dx, long dy, int source) {
    // (not while the ReShade menu has the mouse: the game's camera does not move then)
    if (!g_app.shared || !g_app.shared->overlay_open) g_app.model.mouse.add(seconds(q), dx, dy);
    // (the predicted camera: every event for the add-on, which takes the speed from them at each of the game's reads - PredictFeed;
    // the entry first, then the count)
    if (g_app.shared) {
        PredictFeed& f = g_app.shared->feed;
        const LONG64 n = f.raw_count;
        f.raw[n % PredictFeed::kRing] = {q, std::int32_t(dx), std::int32_t(dy)};
        InterlockedExchange64(&f.raw_count, n + 1);
    }
    if (rec(g_app.csv_mouse)) wr(g_app.csv_mouse, "%lld,%ld,%ld,0,%d\n", q, dx, dy, source);
}

// E022: the raw mouse's two sources, one in use at a time (presenter/mouse_arbiter.hpp). The background one is this presenter's own
// registration (or its helper's, inside the game); the foreground one is the game's own WM_INPUT, observed by its adapter
// (shared/foreground_mouse.hpp) and read here on a thread of its own, woken at each report - not at the game's frames.
MouseArbiter g_arbiter{1};
void background_mouse(std::int64_t q, long dx, long dy) {
    if (g_bench_input_owned.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_mouse_mutex);
    g_arbiter.background(q, dx, dy);
}

bool game_in_foreground() {
    DWORD pid = 0;
    const HWND w = GetForegroundWindow();
    return w && GetWindowThreadProcessId(w, &pid) && pid == g_app.pid;
}

void foreground_mouse_thread() {
    using namespace fgmouse;
    HANDLE map = nullptr, signal = nullptr;
    Channel* c = nullptr;
    LONG64 read = 0;
    ULONGLONG open_at = 0, published_at = 0, logged_at = 0;
    LONG logged_source = -1, logged_fallback = -1;
    std::int64_t logged_recoveries = 0, logged_demotions = 0;
    static Event batch[kRing];
    auto close_channel = [&]() {
        if (c) { c->reader_alive = 0; UnmapViewOfFile(c); }
        if (map) CloseHandle(map);
        if (signal) CloseHandle(signal);
        c = nullptr; map = signal = nullptr;
    };
    while (g_app.running) {
        if (!c && GetTickCount64() >= open_at) {  // (the adapter starts its observer at a present: looked for until it is there)
            open_at = GetTickCount64() + 500;
            map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, fgmouse::map_name(g_app.pid).c_str());
            c = map ? static_cast<Channel*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel))) : nullptr;
            signal = c ? OpenEventW(SYNCHRONIZE, FALSE, fgmouse::signal_name(g_app.pid).c_str()) : nullptr;
            if (c && signal && c->magic == fgmouse::kMagic && c->version == fgmouse::kVersion) {
                read = InterlockedCompareExchange64(&c->written, 0, 0);  // (what came before is not this presenter's)
                c->reader_alive = 1;
                logf("foreground mouse: the game's observer found (%s) - the background source until the foreground one is proven",
                     observer_state_text(c->state));
            } else {
                close_channel();
            }
        }
        // (the reports since the last pass, copied out, then checked against being overwritten meanwhile)
        bool overflowed = false;
        LONG64 n = 0;
        if (c) {
            const LONG64 written = InterlockedCompareExchange64(&c->written, 0, 0);
            if (written - read > kRing) { overflowed = true; read = written; }
            n = written - read;
            for (LONG64 i = 0; i < n; ++i) batch[i] = c->events[(read + i) % kRing];
            if (InterlockedCompareExchange64(&c->written, 0, 0) - read > kRing) { overflowed = true; n = 0; }
            read = written;
        }
        const std::int64_t now = qpc_now();
        const bool bench = g_bench_input_owned.load(std::memory_order_relaxed);
        Fallback why = kFallbackNone;
        if (!c) why = kFallbackNoChannel;
        else if (bench) why = kFallbackBench;
        else if (c->state != kObserverWatching || now - c->heartbeat_qpc > g_qpc_frequency) why = kFallbackObserver;
        else if (!game_in_foreground()) why = kFallbackNotForeground;
        MouseArbiter::Stats st;
        MouseArbiter::Switch sw;
        MouseArbiter::Recovery rc;
        LONG source, fallback;
        double fg_med, bg_med, fg_wait, fg_delivery, bg_wait;
        {
            std::lock_guard lock(g_mouse_mutex);
            g_arbiter.set_foreground(now, why == kFallbackNone, why, c ? c->epoch : 0);
            if (overflowed && !bench) g_arbiter.overflow(now);
            if (!bench)
                for (LONG64 i = 0; i < n; ++i) g_arbiter.foreground(now, batch[i].qpc, batch[i].dx, batch[i].dy);
            g_arbiter.tick(now);  // (after this pass's reports: a recovery only for what they did not match)
            st = g_arbiter.stats();
            sw = g_arbiter.last_switch();
            rc = g_arbiter.last_recovery();
            source = g_arbiter.active();
            fallback = g_arbiter.fallback(now);
            fg_med = g_arbiter.fg_median(); bg_med = g_arbiter.bg_median();
            fg_wait = g_arbiter.fg_wait(); fg_delivery = g_arbiter.fg_delivery(); bg_wait = g_arbiter.bg_wait();
        }
        const auto ms_between = [](std::int64_t a, std::int64_t b) { return double(b - a) * 1000.0 / double(g_qpc_frequency); };
        const ULONGLONG tick = GetTickCount64();
        if (c && (tick - published_at >= 100 || source != c->active_source)) {  // (the add-on's panel)
            published_at = tick;
            c->active_source = source;
            c->fallback = fallback;
            c->fg_rate_hz = fg_med > 0 ? float(1.0 / fg_med) : 0.0f;
            c->bg_rate_hz = bg_med > 0 ? float(1.0 / bg_med) : 0.0f;
            c->fg_wait_ms = float((source == kSourceForeground ? fg_delivery : fg_wait) * 1000.0);  // (what the decision uses now)
            c->bg_wait_ms = float(bg_wait * 1000.0);
            c->fg_taken = st.taken[kSourceForeground];
            c->bg_taken = st.taken[kSourceBackground];
            c->switches = st.switches;
            c->forced_switches = st.forced;
            c->suppressed_counts = st.suppressed;
            c->caught_up_counts = st.caught_up;
            c->discarded_counts = st.discarded;
            for (int i = 0; i < kFallbackCount; ++i) c->faults[i] = st.faults[i];
            c->reader_qpc = now;
            c->reader_alive = 1;
        }
        // (the log, for live verification: every recovery (E023: a short silence, no fault) and every change of source with its
        // reason; a change of reason at most once a second)
        if (st.recoveries != logged_recoveries) {
            logf("foreground mouse: recovered %+ld,%+ld counts the observer had not matched - background report %.1f ms after the last "
                 "foreground report, passed on %.1f ms after it arrived; recoveries %lld (%lld counts), later reported by the "
                 "foreground %lld, never %lld, late background absorbed %lld",
                 rc.dx, rc.dy, rc.fg_last ? ms_between(rc.fg_last, rc.bg_qpc) : -1.0, ms_between(rc.bg_qpc, rc.at), st.recoveries,
                 st.recovered, st.matched, st.unmatched, st.late_absorbed);
            logged_recoveries = st.recoveries;
        }
        if (st.slow_demotions != logged_demotions) {
            logf("foreground mouse: delivery judged slow for %.1f s of movement (wait %.2f ms, background %.2f ms) - the background "
                 "source from the next rest, until the foreground is proven again", MouseArbiter::kSlowSustain, fg_delivery * 1000.0,
                 bg_wait * 1000.0);
            logged_demotions = st.slow_demotions;
        }
        if (source != logged_source || (fallback != logged_fallback && tick - logged_at >= 1000)) {
            char change[160] = "";
            if (source != logged_source && logged_source >= 0)
                std::snprintf(change, sizeof change, " (switched %s%s%s)", sw.forced ? "mid-movement" : "at a rest",
                              sw.why != kFallbackNone ? ": " : "", sw.why != kFallbackNone ? fallback_text(sw.why) : "");
            logf("foreground mouse: %s source in use%s%s%s - foreground %.0f Hz (wait %.2f ms, delivery %.2f ms%s), background %.0f Hz "
                 "(wait %.2f ms); switches %lld (forced %lld), counts held back %lld, caught up %lld, dropped %lld, stale %lld; "
                 "recoveries %lld (%lld counts, later reported %lld, never %lld), late background absorbed %lld, slow demotions %lld",
                 source == kSourceForeground ? "foreground" : "background", change, fallback != kFallbackNone ? " - foreground: " : "",
                 fallback != kFallbackNone ? fallback_text(fallback) : "", fg_med > 0 ? 1.0 / fg_med : 0.0, fg_wait * 1000.0,
                 fg_delivery * 1000.0, g_arbiter.fg_proven() ? ", proven" : "", bg_med > 0 ? 1.0 / bg_med : 0.0, bg_wait * 1000.0,
                 st.switches, st.forced, st.suppressed, st.caught_up, st.discarded, static_cast<long long>(g_arbiter.stale()),
                 st.recoveries, st.recovered, st.matched, st.unmatched, st.late_absorbed, st.slow_demotions);
            logged_source = source;
            logged_fallback = fallback;
            logged_at = tick;
        }
        if (c && signal) {
            InterlockedExchange(&c->reader_waiting, 1);
            if (InterlockedCompareExchange64(&c->written, 0, 0) == read) WaitForSingleObject(signal, 10);  // (10 ms: rests and focus)
        } else {
            Sleep(10);
        }
    }
    close_channel();
}

// The presenter's own process blocked for good (not inside the game - there the game's process would go with it): logged,
// and the process ends, so its window no longer covers the game with a frozen picture. The add-on starts the presenter once a
// game session (g_presenter_launched): the game runs on as it is. Seen twice in AC6, 2026-11-11: the Steam overlay, injected
// into the presenter, waited inside its hook on the presenter's Present forever - the refresh stopped a few seconds in, and
// after the game closed the presenter waited for its render thread for ever too.
[[noreturn]] void give_up(const char* why) {
    logf("the presenter gave up: %s (the Steam overlay %s in this process) - it ends here; the game shows as it is", why,
         GetModuleHandleW(L"gameoverlayrenderer64.dll") ? "is" : "is not");
    if (g_app.shared) g_app.shared->presenter.pid = 0;
    g_files.stop();
    if (g_app.log) std::fflush(g_app.log);
    TerminateProcess(GetCurrentProcess(), 3);
    for (;;) Sleep(INFINITE);
}
bool present_hung() {
    const std::int64_t since = g_present_entered.load(std::memory_order_relaxed);
    if (!since) return false;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    return now.QuadPart - since > 2 * f.QuadPart;  // (2 s: a Present at 120 Hz takes under 10 ms; a mode change well under that)
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INPUT: {
            RAWINPUT raw{};
            UINT size = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != UINT(-1) &&
                raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
                (raw.data.mouse.lLastX || raw.data.mouse.lLastY))
                background_mouse(qpc_now(), raw.data.mouse.lLastX, raw.data.mouse.lLastY);
            break;  // DefWindowProc must still run for WM_INPUT cleanup
        }
        case WM_TIMER:
            if (present_hung()) give_up("a refresh has been inside the swap chain's Present for over 2 s");
            if (!g_app.running || (g_app.game_process && WaitForSingleObject(g_app.game_process, 0) == WAIT_OBJECT_0) ||
                g_app.shared->magic != kMagic) {
                g_app.running = false;
                DestroyWindow(hwnd);
                return 0;
            }
            follow_game_window();
            return 0;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool open_shared(DWORD pid) {
    for (int attempt = 0; attempt < 300; ++attempt) {
        g_app.mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, map_name(pid).c_str());
        if (g_app.mapping) break;
        Sleep(100);
    }
    if (!g_app.mapping) return false;
    g_app.shared = static_cast<Shared*>(MapViewOfFile(g_app.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!g_app.shared || g_app.shared->magic != kMagic || g_app.shared->version != kVersion) return false;
    for (int attempt = 0; attempt < 600 && (!g_app.shared->game_hwnd || !g_app.shared->backbuffer_width); ++attempt) Sleep(100);
    return g_app.shared->game_hwnd && g_app.shared->backbuffer_width;
}

}  // namespace fw::presenter

static int presenter_main(HINSTANCE instance, DWORD pid, const std::filesystem::path& base_dir) {
    using namespace fw;
    using namespace fw::presenter;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpc_to_seconds = 1.0 / double(f.QuadPart); g_qpc_frequency = f.QuadPart;
    g_app.pid = pid;
    g_app.base_dir = base_dir;
    // Logs, calibration and captures go next to the presenter; some game folders only let administrators
    // write (the game then runs as the user), so fall back to the user's local app data.
    g_app.data_dir = g_app.base_dir;
    {
        // (the folder itself tested - the shader cache and the camera profiles need it; the logs folder is made only with
        // detailed diagnostics on, see set_diagnostics)
        std::error_code ec;
        const auto probe = g_app.base_dir / L".write-test";
        FILE* written = _wfsopen(probe.c_str(), L"w", _SH_DENYNO);
        if (written) { std::fclose(written); std::filesystem::remove(probe, ec); }
        else {
            wchar_t local[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
                g_app.data_dir = std::filesystem::path(local) / L"FrameWarp" / g_app.base_dir.parent_path().filename();
            std::filesystem::create_directories(g_app.data_dir, ec);
        }
    }
    g_files.start();
    { wchar_t v[4]{}; if (GetEnvironmentVariableW(L"FW_DIAG", v, 4) && v[0] == L'1') set_diagnostics(true); }  // (see set_diagnostics)
    if (!g_app.pid) { logf("usage: FrameWarpPresenter --pid <game pid>"); return 1; }

    // One presenter per game.
    const std::wstring mutex_name = L"Local\\FrameWarpPresenter_" + std::to_wstring(g_app.pid);
    HANDLE single = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) { logf("presenter already running"); g_files.stop(); return 0; }

    g_app.game_process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g_app.pid);
    wchar_t game_exe[MAX_PATH]{}; DWORD len = MAX_PATH;
    if (g_app.game_process && QueryFullProcessImageNameW(g_app.game_process, 0, game_exe, &len))
        g_app.profile_path = g_app.data_dir / L"profiles" / (std::filesystem::path(game_exe).stem().wstring() + L".txt");
    else
        g_app.profile_path = g_app.data_dir / L"profiles" / L"default.txt";
    if (!open_shared(g_app.pid)) {
        logf("shared memory from the game add-on not found");
        if (single) CloseHandle(single);  // (inside the game: the presenter the add-on falls back to must not find it taken)
        g_files.stop();
        return 1;
    }
    g_app.shared->presenter.pid = static_cast<LONG>(GetCurrentProcessId());
    g_app.game = reinterpret_cast<HWND>(g_app.shared->game_hwnd);
    load_profile();
    logf("attached to pid %lu, backbuffer %ux%u fmt %u cs %u", g_app.pid, g_app.shared->backbuffer_width,
         g_app.shared->backbuffer_height, g_app.shared->backbuffer_format, g_app.shared->color_space);
    // (the add-on starts the presenter without Steam's variables, so the overlay should not take it for the game - see give_up)
    logf("Steam overlay in the presenter's process: %s", GetModuleHandleW(L"gameoverlayrenderer64.dll") ? "YES (injected - see give_up)" : "no");

    // Render thread priority matters as much as GPU priority for hitting every vblank.
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    apply_gpu_priority(g_app.shared->settings.gpu_priority);
    {
        const std::uint32_t hags = hardware_scheduling(g_app.shared->adapter);
        g_app.shared->presenter.hardware_scheduling = hags;
        logf("hardware-accelerated GPU scheduling: %s", hags == 2 ? "on" : hags == 1 ? "OFF (output may not reach the refresh rate)" : "unknown");
    }

    // Real pixels everywhere. Without this, on a display with Windows scaling (laptops: 125-150%) the game
    // window's size reads scaled (2560x1440 for a 4K panel at 150%) and the overlay showed only the
    // top-left part of the frame, enlarged.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc; wc.hInstance = instance; wc.lpszClassName = L"FrameWarpOverlay";
    wc.hCursor = nullptr;
    RegisterClassW(&wc);
    // Click-through, never activated, no redirection surface (content comes from DirectComposition).
    g_app.overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
                                        WS_EX_NOREDIRECTIONBITMAP,
                                    wc.lpszClassName, L"FrameWarp", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, instance, nullptr);
    SetLayeredWindowAttributes(g_app.overlay, 0, 255, LWA_ALPHA);
    // (not inside the game: raw input is one registration per process and usage - ours would take the game's mouse; there
    // a helper process reads it - see MouseRing)
    // (E022: every raw mouse report passes the arbiter - set before any source can deliver one)
    g_arbiter = MouseArbiter(g_qpc_frequency, [](const MouseArbiter::Out& o) { take_mouse(o.qpc, o.dx, o.dy, int(o.source)); });
    RAWINPUTDEVICE rid{0x01, 0x02, RIDEV_INPUTSINK, g_app.overlay};  // generic desktop / mouse
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) logf("raw input registration failed");
    // (E022: the game's own raw mouse, where its adapter observes it - only where this presenter takes the mouse at all)
    std::thread fg_mouse(foreground_mouse_thread);
    SetTimer(g_app.overlay, 1, 100, nullptr);
    follow_game_window();
    std::thread bench_input;
    {   // (TestBench - as render_thread reads it; g_bench.on is set there, not started yet)
        wchar_t v[4]{};
        if (GetEnvironmentVariableW(L"FW_TESTBENCH", v, 4) && v[0] == L'1') bench_input = std::thread(bench_input_thread);
    }

    std::thread renderer(render_thread);
    SetThreadPriority(renderer.native_handle(), THREAD_PRIORITY_TIME_CRITICAL);
    std::thread controller(controller_thread);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    g_app.running = false;
    // (a render thread blocked for good - see give_up - would keep the process alive after the game has gone)
    if (WaitForSingleObject(renderer.native_handle(), 5000) == WAIT_TIMEOUT)
        give_up("the render thread did not end within 5 s of the presenter stopping");
    renderer.join();
    controller.join();
    if (fg_mouse.joinable()) fg_mouse.join();
    if (bench_input.joinable()) bench_input.join();
    if (g_app.shared) g_app.shared->presenter.pid = 0;
    logf("exit");
    g_files.stop();
    for (FILE* csv : {g_app.csv_events, g_app.csv_mouse, g_app.csv_sources, g_app.csv_outputs, g_app.csv_motion, g_app.csv_stick, g_app.csv_hooks, g_app.csv_upscaler, g_app.csv_share, g_app.csv_probe}) if (csv) std::fclose(csv);
    if (g_app.log) std::fclose(g_app.log);
    if (single) CloseHandle(single);
    return g_app.start_failed ? 2 : 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    DWORD pid = 0;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::wstring(argv[i]) == L"--pid") pid = static_cast<DWORD>(std::wcstoul(argv[i + 1], nullptr, 10));
        // (--env NAME=VALUE: the add-on's switches - development keys, FW_DIAG - when it starts the presenter through Explorer,
        // whose environment is not the game's: see the add-on's launch_presenter)
        if (std::wstring(argv[i]) == L"--env") {
            const std::wstring kv = argv[i + 1];
            const auto eq = kv.find(L'=');
            if (eq != std::wstring::npos && eq > 0) SetEnvironmentVariableW(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str());
        }
    }
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return presenter_main(instance, pid, std::filesystem::path(exe).parent_path());
}
