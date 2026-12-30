// LARRPresenter: presents the game's latest frame at display rate, reprojected with NVIDIA
// Latewarp to the camera predicted from raw mouse input and the game's own camera history.
#include "presenter/app/loop_state.hpp"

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
// file unless the option is on; [LARR] DiagnosticsOn=1 turns it on in the test games): presenter.log and every log line,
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
        logf("LARR presenter " FW_VERSION ", qpc frequency %lld", fq.QuadPart);
        logf("fallbacks in play are said here as they begin and end (and the add-on's in ReShade.log): shared/dropout.hpp");
        if (g_app.data_dir != g_app.base_dir) logf("the LARR folder is read-only: logs and calibration are kept in %ls", g_app.data_dir.c_str());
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
        g_app.csv_mouse = open_csv(L"mouse.csv", "qpc,dx,dy,fed,source");  // (fed 1: what the game was lent or gave back at a read of its own - E140, its rows have source 3;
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
            "run_id,requested,active,reason,read_qpc,render_qpc,report_qpc,unread_x,unread_y,forecast_x,forecast_y,turn_yaw,turn_pitch,report_times,overscan_shown,aim_qpc,frame_time,told_yaw,told_pitch");
        g_app.csv_outputs = open_csv(L"outputs.csv",
            "qpc,source_frame,warped,yaw,pitch,horizon_ms,gpu_ms,mark,t_submit,t_gpu_start,t_gpu_end,last_present,present_count,present_refresh,"
            "sync_refresh,sync_qpc,stats_hr,t_wake,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,orbit_consistent,vm,fed_yaw,fed_pitch,pred_h,run_id,shown_frame,requested,active,reason,turn_yaw,turn_pitch,auto_mode,engine,overscan_on");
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
// LARR steps aside for the game's frame generation).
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
    const double back = g_app.model.moved_back();  // (saved, as they are loaded, against when the images come)
    out << 4 << ' ' << x.gain << ' ' << x.tau << ' ' << x.delay - back << ' ' << y.gain << ' ' << y.tau << ' ' << y.delay - back << ' '
        << x.stick_gain << ' ' << x.stick_power << ' ' << y.stick_gain << ' ' << y.stick_power << ' ' << x.quality << ' ' << y.quality << '\n';
    g_files.replace(g_app.profile_path, out.str());  // (written by the file thread: see FileWriter)
}

// How far the hands reach in this game (NearLayer::worth; -1: not known, or proved wrong), kept beside the camera's profile and not part of it:
// it holds for a game's depth, not for a mouse, so the calibration's reset leaves it.
static std::filesystem::path hands_path() { auto p = g_app.profile_path; return p.replace_extension(L".hands.txt"); }
void load_hands() {
    std::ifstream in(hands_path());
    int version = 0, bin = -1, inverted = 0;
    if (!(in >> version >> bin >> inverted) || version != 1 || bin < 0 || bin >= NearLayer::kBins - NearLayer::kGap) return;
    g_app.hands_bin = bin; g_app.hands_inverted = inverted != 0;
    logf("hands by their layer: %.2f near planes remembered from an earlier start", std::exp2((bin + 1) / 8.0));
}
// How far ahead the mouse lead goes for this player (LeadStrength), kept the same way.
static std::filesystem::path lead_path() { auto p = g_app.profile_path; return p.replace_extension(L".lead.txt"); }
float load_lead() {
    std::ifstream in(lead_path());
    int version = 0; float ms = 0;
    return in >> version >> ms && version == 1 && ms > 0 && ms <= mouselead::kMostAheadLimit ? ms : 0.0f;
}
void save_lead(float ms) { g_files.replace(lead_path(), "1 " + std::to_string(ms) + "\n"); }
void save_hands(int bin, bool inverted) {
    g_app.hands_bin = bin; g_app.hands_inverted = inverted;
    g_files.replace(hands_path(), "1 " + std::to_string(bin) + (inverted ? " 1\n" : " 0\n"));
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

void LoopState::start_effects() {
    fx_serial = sh.reshade_preset_serial;
    if (fx.load(g_app.base_dir.wstring()) && renderer.set_output_effects(&fx)) {
        fx_state = 2;
        logf("ReShade effects on the picture: the game's ReShade started on the presenter's swap chain (drawn while the game has effects on)");
    } else {
        fx_state = 1;
        logf("ReShade effects on the picture: not available - %s", fx.note().c_str());
    }
    std::snprintf(sh.presenter.reshade_note, sizeof(sh.presenter.reshade_note), "%s", fx.note().c_str());
    sh.presenter.reshade_state = fx_state;
}

// E120, E126: the Direct3D 12 pipelines of the optional passes that are switched on, made before the first warp while the overlay is still
// hidden: made at first use they hold up refreshes on screen. No textures. One that fails stays off, without stopping the others. A pass
// switched on later, or whose first-person outline comes later, still makes its own at first use.
void LoopState::prepare_optional_pipelines() {
    if (!session.latewarp_state.ready()) return;
    const Settings startup = sh.settings;
    if (!startup.enabled || !startup.use_ui_tags) return;
    const auto prepare = [this](const char* what, bool (Renderer::*make)(), const std::string& (Renderer::*note)() const) {
        const double t0 = now_seconds();
        const bool ok = (renderer.*make)();
        const double ms = (now_seconds() - t0) * 1000.0;
        if (ok) logf("optional pipelines prepared: %s (%.2f ms)", what, ms);
        else logf("optional pipelines prepare failed: %s - %s (%.2f ms)", what, (renderer.*note)().c_str(), ms);
    };
    if (startup.overscan_pct > 0) prepare("overscan", &Renderer::prepare_overscan, &Renderer::overscan_note);
    if (startup.show_mask) return;
    const bool outline = startup.viewmodel_mask != 0;  // (what two of them cannot do without)
    if (startup.carry_marks) prepare("marks on things in the world", &Renderer::prepare_marks, &Renderer::marks_note);
    if (startup.fill_behind && (outline || hands_by_layer(startup))) {
        prepare("scenery behind the weapon", &Renderer::prepare_filled, &Renderer::fill_note);
        if (startup.edge_memory) prepare("scenery at screen edges", &Renderer::prepare_edges, &Renderer::fill_note);
    }
    if (startup.carry_objects && outline) prepare("people and vehicles moved between frames", &Renderer::prepare_objects, &Renderer::objects_note);
}

void LoopState::run() {
    const std::uint32_t w = sh.backbuffer_width, h = sh.backbuffer_height;
    Renderer::set_shader_cache((g_app.data_dir / L"shadercache").wstring());
    if (!renderer.init(sh.adapter, g_app.overlay, w, h, static_cast<DXGI_FORMAT>(sh.backbuffer_format), sh.color_space, error)) {
        set_status("Renderer init failed: %s", error.c_str()); logf("renderer init failed: %s", error.c_str());
        g_app.start_failed = true;
        g_app.running = false; PostMessageW(g_app.overlay, WM_CLOSE, 0, 0); return;
    }
    renderer.set_near_memory(g_app.hands_bin, g_app.hands_inverted);
    logf("renderer ready %ux%u, queue priority %s; %s", w, h, renderer.queue_priority(), renderer.shader_report().c_str());
    // The game's ReShade effects on the picture (Settings::reshade_on_output, output_effects.hpp) - as the setting is at the start, and
    // started once the game has an effect on (start_effects): it held up the refreshes for 85-99 ms, for nothing in a game without any, E111.
    fx_allowed = sh.settings.reshade_on_output != 0;
    sh.presenter.reshade_state = fx_state;
    {
        const auto env_on = [](const wchar_t* name) { wchar_t v[4]{}; return GetEnvironmentVariableW(name, v, 4) && v[0] == L'1'; };
        if (env_on(L"FW_TESTBENCH")) { g_bench.on = true; logf("test bench on: every refresh handed to the LARR test game's scorer (development: TestBench)"); }
    }
    vram.init(sh.adapter);
    vram.poll(now_seconds(), "start");
    memory_guard.log = logf;
    guard_was_enabled = sh.settings.enabled != 0;
    session.initialize(renderer);
    prepare_optional_pipelines();

    last_reset = sh.settings.reset_calibration;
    last_hands_relearn = sh.settings.hands_relearn;
    stat_start = last_profile_save = now_seconds();
    InterlockedExchange(&g_app.shared->direct.verdict, kDirectChecking);  // (a presenter starting again proves it again)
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
        // (reprojection turned back on while the guard holds something back: a retry - everything back, checked again at once:
        // MemoryGuard::retry)
        if (settings.enabled && !guard_was_enabled) session.latewarp_state.retry_now(now_seconds());
        if (settings.enabled && !guard_was_enabled && memory_guard.retry(now_seconds()))
            vram.poll(now_seconds(), "a retry");
        guard_was_enabled = settings.enabled != 0;
        vram.poll(now_seconds(), nullptr, memory_guard.level > 0 || memory_guard.retrying(now_seconds()));
        // (not inside the game: the budget there is the game's and LARR's together, and the game's own streaming answers to
        // it - Cyberpunk 2077 at 4K, 2026-10-27: stepped aside at 98%, then the game alone used 7.1-7.5 GB of a 6.9 GB budget
        // and LARR never came back; stepping aside only made room the game took. Pressure is still logged - see VramMonitor)
        const fw::GuardReading reading{vram.last_poll, vram.own_mb, vram.budget_mb, VramMonitor::who()};
        if (memory_guard.update(reading, now_seconds())) {
            if (memory_guard.level >= 1) renderer.release_reticle_layers();
        }
        if (memory_guard.level >= 1) settings.hold_reticles = 0;
        {
            PredictFeed& fd = sh.feed;
            const double t = now_seconds();
            // (forecast only while the camera shown follows the mouse: the model's gate open, the camera following, a gain fitted)
            LONG reason = kFeedOn;
            if (!g_app.visible || !settings.enabled || settings.show_original || !g_app.has_frames || !source.has_depth) reason = kFeedNoPresenter;
            else if (not_in_play() || !settings.use_mouse || !g_app.model.camera_follows_mouse() || !g_app.model.mouse_gate() ||
                     (g_app.model.gain(0) == 0.0 && g_app.model.gain(1) == 0.0)) reason = kFeedNotFollowing;
            fd.horizon_ms = float(feed_horizon.horizon() * 1000.0);
            // (Balanced shows no camera ahead of the rendered ones, so what it shows says 0 and the view was never turned: a fixed one there,
            // which moves the rendered cameras, and with them what it may show - E053: 69 to 62 ms behind the hand in simulation)
            fd.ahead_ms = steady_balanced(settings) ? float(feed_ahead.horizon() * 1000.0) + kSteadyLeadMs
                        : settings.auto_prediction == 6 ? kBalancedAheadMs : float(feed_ahead.horizon() * 1000.0);
            InterlockedExchange(&fd.pitch_ok, std::fabs(g_app.model.source_pitch()) < kFeedPitchLimit ? 1 : 0);
            InterlockedExchange(&fd.reason, reason);
            InterlockedExchange(&fd.ok, reason == kFeedOn ? 1 : 0);
            InterlockedExchange64(&fd.published_qpc, qpc_now());
            if (settings.predict_camera == kCameraPredict) {
                if (reason != feed_reason_was) logf("predictive view input: %s", feed_status_text(reason));
                if (t - feed_logged >= 5.0) {
                    logf("predictive view input: horizon %.1f ms (auto; from an engine view %.1f; override %.1f), strength %.2f, speed from report times; %s",
                         feed_horizon.horizon() * 1000.0, double(fd.ahead_ms), double(settings.predict_horizon_ms), double(settings.predict_strength),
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
            publish_lead();
        }
        // E137: with overscan in use the picture stays up through a failing warp and short video memory - cropped, unwarped: the zoom must not jump.
        const bool zoom_held = overscan.on() && settings.overscan_pct > 0 && settings.enabled && !frame_generation;
        const bool memory_aside = memory_guard.aside() && !zoom_held;
        const bool latewarp_aside = service_latewarp(zoom_held);
        renderer.set_overscan_percent(settings.overscan_pct);
        sh.presenter.overscan_state = !(settings.overscan_pct > 0) ? kOverscanOff : !settings.enabled ? kOverscanReprojectionOff : frame_generation ? kOverscanGenerated
                                    : latewarp_aside ? kOverscanNoWarp : overscan.state() == kOverscanOff ? kOverscanLooking : overscan.state();
        if (sh.presenter.overscan_state != overscan_said) {
            overscan_said = sh.presenter.overscan_state;
            logf("overscan: %s", overscan_said == kOverscanOff ? "off" : overscan_said == kOverscanOn ? "in use, the picture is cropped after the warp" : (std::string("not in use now - ") + overscan_text(overscan_said)).c_str());
        }
        sh.presenter.memory_guard = memory_guard.status();
        apply_gpu_priority(settings.gpu_priority);
        // The game's frame generation is on: step aside, its own picture shows.
        const bool paced = wait_for_refresh(settings, frame_generation, latewarp_aside);
        if (!renderer.session_open(sh.session)) {
            held.clear(); source = {}; source_frame = paused_through = 0; intake.slot = -1;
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

        configure_pose(settings);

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
            fg_presents = presents; fg_frames = frames; fg_calls = calls; fg_window_start = qpc_now();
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
        const bool aside = frame_generation;
        // (E089: the overlay comes back with the first new frame, not with the picture from before the menu, loading screen or other window)
        if (g_app.overlay_hid.exchange(false)) source.valid = false;
        // (no message while reprojection is off - the add-on takes frame generation's images only while it is
        // on - or for 2 s after it is turned back on, while they start coming again)
        if (settings.enabled && !was_enabled) enabled_since = now_seconds();
        was_enabled = settings.enabled != 0;
        const bool settling = !settings.enabled || now_seconds() - enabled_since < 2.0;
        sh.presenter.frame_generation = aside && !settling ? 1u : 0u;
        // The game's ReShade effects on the picture (output_effects.hpp): drawn while the game has any on, its ReShade menu is closed (the
        // game draws them then) and this picture is the one on screen - the add-on switches the game's own off while they are drawn.
        if (fx_allowed && !fx_state && settings.reshade_on_output && sh.reshade_fx_active) start_effects();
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
                logf("paused: visible %d, stepped aside %d (video memory %d), reprojection %s, frame generation %d, newest frame %llu, ReShade menu %s", int(g_app.visible), int(aside), int(memory_aside), settings.enabled ? "on" : "off", int(frame_generation),
                     static_cast<unsigned long long>(sh.latest_ready_frame), sh.overlay_open ? "open" : "closed");
            }
            frame_slots().pass_over(sh.latest_ready_frame, now_seconds(), source_frame, source_presented);
            pacing_paused = true;
            as_is_frame = 0;  // (the window may have been hidden: drawn again when it comes back)
            presented_last = true;
            Sleep(10);
            continue;
        }
        resync_pacing();

        // Without pacing, the frame is taken in right here, in the refresh (paced loops take frames in
        // between refreshes, above).
        auto* list = renderer.begin_frame();
        bool recorded = false;  // (anything on this refresh's list yet)
        if (!paced) {
            const int newest = find_newest();
            if (newest >= 0) { take_in(newest, settings); recorded = true; }
        }

        const double now = now_seconds();
        Prediction applied{};
        WarpResult result;
        const auto& [warped, hybrid_decision, hybrid_vm_used] = result;
        update_viewmodel_status(settings);
        const bool not_in_play_now = not_in_play();  // (E062, E065)
        if (static bool said = false; said != not_in_play_now) {
            said = not_in_play_now;
            logf("the game: %s (%s)", said ? "not in play - a menu, a loading screen, a cutscene: its picture shown as it is" : "in play",
                 sh.game_play == kPlayUnknown ? "judged by the camera and the mouse" : "told by its adapter");
        }
        if (source.valid && settings.enabled && !settings.show_original && !sh.overlay_open && !not_in_play_now && source.has_depth &&
            !memory_guard.aside() && !session.latewarp_state.aside()) {
            applied = predict_target_camera(settings, now);
            result = evaluate_latewarp(list, settings, applied, now);
            recorded = true;
        }
        // Menus and loading screens often skip the game's usual frame (no DLSS call, no tags): when several
        // presents in a row bring no frame, step aside and let the game's own picture show.
        // (Latewarp tried again after it failed: not before it has warped)
        const bool has_frames = source.valid && sh.presents_without_frame < 3 && (zoom_held || session.latewarp_state.may_show(warped));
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
            // screen latency shown before read as what LARR adds)
            const float game_fps = sh.presenter.source_fps;
            renderer.set_latency_rows(settings.latency_counter != 0, game_fps >= 1.0f, game_fps >= 1.0f ? 1000.0f / game_fps : 0.0f,
                                      latency_rows.known, latency_rows.larr);
        }
        const bool as_is = !warped && !settings.overlay_debug && !settings.show_mask && has_frames && !g_rec.busy &&
                           !renderer.fps_counter_dirty();
        const bool same_picture = as_is && shown_frame && as_is_frame == shown_frame && as_is_w == renderer.width() && as_is_h == renderer.height() && as_is_overscan == settings.overscan_pct;
        // (development, TestBench: this refresh's picture copied for the test game's scorer - BenchDoor)
        const int bench_slot = g_bench.on && !same_picture ? g_bench.arm(g_app.pid, renderer) : -1;
        const std::int64_t bench_call = qpc_now();
        if (same_picture) renderer.skip_frame(recorded);
        // (the recording's dot: red while it records, amber while it is written out - see the blit shader)
        else renderer.finish_frame(warped, (settings.overlay_debug ? (warped ? 1 : 2) : 0) | (g_rec.active ? 4 : g_rec.busy ? 8 : 0), paced_last);
        // (once it is presented, and then at once: the timer alone is up to 100 ms late)
        const bool show = has_frames && !g_app.overlay_hid;
        if (!g_app.has_frames.exchange(show) && show) PostMessageW(g_app.overlay, WM_TIMER, 1, 0);
        if (g_bench.on && g_bench.h) {
            bench::Refresh e{};
            e.fence_value = bench_slot >= 0 ? g_bench.value : 0;
            e.slot = bench_slot;
            e.flags = (warped ? bench::kWarped : 0u) | (same_picture ? bench::kRepeat : 0u) |
                      (!g_app.visible || !has_frames ? bench::kNotShown : 0u) | (source_camera.estimated ? bench::kEstimated : 0u) |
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
        as_is_w = renderer.width(); as_is_h = renderer.height(); as_is_overscan = settings.overscan_pct;
        const int mark = handle_capture_keys(settings);
        write_output_csv(settings, same_picture, warped, applied, hybrid_decision, hybrid_vm_used, mark);
        record_timeline(sh, settings);
        renderer.set_log_stamps(diag());  // (timestamps read back for the log alone: none without diagnostics)
        // (a refresh: a present, or with pacing a refresh that keeps the same picture - not the 1 ms polls of the
        // unpaced loop while nothing changes)
        if (!same_picture || paced_last) ++stat_frames;
        present_call_ms += renderer.last_present_call_ms();
        update_latency_and_lead(settings, same_picture, warped, applied, now);
        log_present_call_max = std::max(log_present_call_max, double(renderer.last_present_call_ms()));

        poll_renderer_notes_and_fit(now);
        publish_periodic_status(settings, warped, hybrid_decision, now);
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
    // (TestBench - only the LARR test game has it: shown with the game behind other windows too, from the start - a bench runs in
    // the background, and a game started by a background batch never gets the focus; click-through and never activated as always)
    show = show && (fg == game || fg == g_app.overlay || g_bench.on);
    g_app.visible = show;
    // Never cover the game until we actually have frames to show (avoids a black overlay).
    if (show && g_app.has_frames) {
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        SetWindowPos(g_app.overlay, HWND_TOPMOST, origin.x, origin.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_app.client_w = static_cast<std::uint32_t>(w); g_app.client_h = static_cast<std::uint32_t>(h);
    } else if (IsWindowVisible(g_app.overlay) || g_app.has_frames) {  // (or about to be shown)
        ShowWindow(g_app.overlay, SW_HIDE);
        g_app.overlay_hid = true;  // (first: the render thread may be about to say it has frames, or wait 100 ms for the swap chain)
        g_app.has_frames = false;
    }
}

void take_mouse(std::int64_t q, long dx, long dy, int source);
std::mutex g_mouse_mutex;  // (the one writer of the pose's mouse and PredictFeed::raw: the arbiter's emit and the test bench, under it)
// (TestBench: the test game's scripted mouse moves, from the bench header - see shared/test_bench.hpp; not from Windows)
void bench_input_thread() {
    const std::wstring base = L"Local\\LARR_Bench_" + std::to_wstring(g_app.pid);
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

// E022: the raw mouse's two sources, one in use at a time (presenter/input/mouse_arbiter.hpp). The background one is this presenter's own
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
                g_app.data_dir = std::filesystem::path(local) / L"LARR" / g_app.base_dir.parent_path().filename();
            std::filesystem::create_directories(g_app.data_dir, ec);
        }
    }
    g_files.start();
    { wchar_t v[4]{}; if (GetEnvironmentVariableW(L"FW_DIAG", v, 4) && v[0] == L'1') set_diagnostics(true); }  // (see set_diagnostics)
    if (!g_app.pid) { logf("usage: LARRPresenter --pid <game pid>"); return 1; }

    // One presenter per game.
    const std::wstring mutex_name = L"Local\\LARRPresenter_" + std::to_wstring(g_app.pid);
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
    load_hands();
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
    wc.lpfnWndProc = window_proc; wc.hInstance = instance; wc.lpszClassName = L"LARROverlay";
    wc.hCursor = nullptr;
    RegisterClassW(&wc);
    // Click-through, never activated, no redirection surface (content comes from DirectComposition).
    g_app.overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
                                        WS_EX_NOREDIRECTIONBITMAP,
                                    wc.lpszClassName, L"LARR", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, instance, nullptr);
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
    for (FILE* csv : {g_app.csv_events, g_app.csv_mouse, g_app.csv_sources, g_app.csv_outputs, g_app.csv_motion, g_app.csv_stick, g_app.csv_hooks, g_app.csv_upscaler, g_app.csv_probe}) if (csv) std::fclose(csv);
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
