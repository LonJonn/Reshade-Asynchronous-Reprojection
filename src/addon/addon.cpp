// FrameWarp ReShade add-on: captures Streamline camera/depth/HUD-less/UI data and the backbuffer
// into shared slots, launches FrameWarpPresenter, and exposes settings/status in the ReShade overlay.
#define ImTextureID ImU64
#include <imgui.h>
#include "addon/game_cost.hpp"
#include <reshade.hpp>
#include "addon/camera_search.hpp"
#include "addon/producer.hpp"
#include "addon/fault_log.hpp"
#include "addon/game_probe.hpp"
#include "addon/streamline_hooks.hpp"
#include "addon/ngx_hooks.hpp"
#include "addon/ffx_hooks.hpp"
#include "addon/depth_choice.hpp"
#include "addon/ui_probe.hpp"
#include "addon/fp_probe.hpp"
#include "addon/adapters/stalker2_first_person.hpp"
#include "addon/mv_probe.hpp"
#include "addon/ui_layer.hpp"
#include "addon/shader_scan.hpp"
#include "addon/hud_learn.hpp"
#include "addon/reshade_feed.hpp"
#include "addon/output_effects.hpp"
#include "addon/frame_cap.hpp"
#include "addon/panel.hpp"
#include "addon/adapters/host.hpp"
#include "addon/viewmodel_cover.hpp"
#include "addon/input_feed.hpp"
#include "addon/direct_camera.hpp"
#include "shared/dev_keys.hpp"
#include "shared/game_input.hpp"
#include "shared/input_feed.hpp"
#include <d3d12.h>
#include <dxgi1_2.h>
#include <shlobj.h>
#include <exdisp.h>
#include <shldisp.h>
#include <servprov.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include "addon/diag.hpp"

using namespace reshade::api;

namespace {
std::unique_ptr<fw::Producer> g_producer;
// The producer outlives everything at exit: the hooks stay in the game's code, and the game's DLSS / FSR
// may still call them while it shuts down (FSR reconfigures its swapchain then) - writing into a producer
// already destroyed crashed the game on exit. (Destroyed first, this lets the producer go without deleting it;
// the process is ending anyway.)
struct KeepProducerAtExit { ~KeepProducerAtExit() { (void)g_producer.release(); } } g_keep_producer_at_exit;
HMODULE g_module = nullptr;
std::atomic<bool> g_presenter_launched{false};
HANDLE g_presenter_process = nullptr;
std::wstring g_presenter_path;

std::uint32_t to_dxgi_color_space(color_space cs) {
    switch (cs) {
        case color_space::scrgb: return 1;       // DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
        case color_space::hdr10_pq: return 12;   // DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        case color_space::hdr10_hlg: return 18;  // DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020
        default: return 0;                       // DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
    }
}

// The game's environment for the presenter without Steam's variables (Steam*, the Vulkan overlay layer's switch): the Steam
// overlay follows a game's child processes and, taking the presenter for the game, hooked its Present - and blocked there
// for good, AC6 twice on 2026-11-11 (see the presenter's give_up). Its log says whether the overlay is still in it.
std::vector<wchar_t> presenter_environment() {
    std::vector<wchar_t> out;
    wchar_t* const block = GetEnvironmentStringsW();
    if (!block) return out;
    for (const wchar_t* e = block; *e; e += wcslen(e) + 1) {
        if (_wcsnicmp(e, L"Steam", 5) == 0 || _wcsnicmp(e, L"ENABLE_VK_LAYER_VALVE", 21) == 0) continue;
        out.insert(out.end(), e, e + wcslen(e) + 1);
    }
    FreeEnvironmentStringsW(block);
    out.push_back(0);
    if (out.size() == 1) out.push_back(0);  // (an empty block: two zeros)
    return out;
}

// (the game runs elevated: a presenter Explorer starts - not elevated - could not open the game's shared memory or process)
bool game_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n) != 0;
    CloseHandle(token);
    return ok && e.TokenIsElevated;
}
// The presenter started by Explorer - the desktop's shell view, IShellDispatch2::ShellExecute - not by the game: no child of
// the game's, so the Steam overlay, which follows the game's child processes, is not injected into it. (Without Steam's
// variables it still was - AC6 2026-11-11 - and twice it blocked the presenter's Present for good: see the presenter's
// give_up.) Asked on a thread of its own and not waited for: a call into Explorer has no time limit, and a hung Explorer
// must not hold the game's present. The thread keeps the add-on loaded until it ends (FreeLibraryAndExitThread).
// g_explorer_state: 0 asked, 1 Explorer took it, 2 it did not.
std::atomic<int> g_explorer_state{0};
struct ExplorerLaunch { std::wstring path, args, dir; HMODULE module; };
DWORD WINAPI explorer_launch_thread(void* p) {
    std::unique_ptr<ExplorerLaunch> job(static_cast<ExplorerLaunch*>(p));
    bool done = false;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        {
            using Microsoft::WRL::ComPtr;
            ComPtr<IShellWindows> windows;
            ComPtr<IDispatch> desktop, background, application;
            ComPtr<IServiceProvider> provider;
            ComPtr<IShellBrowser> browser;
            ComPtr<IShellView> view;
            ComPtr<IShellFolderViewDual> folder_view;
            ComPtr<IShellDispatch2> shell;
            VARIANT location{}, empty{};
            location.vt = VT_I4; location.lVal = CSIDL_DESKTOP;
            long hwnd = 0;
            if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows))) &&
                windows->FindWindowSW(&location, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &desktop) == S_OK && desktop &&
                SUCCEEDED(desktop.As(&provider)) && SUCCEEDED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) &&
                SUCCEEDED(browser->QueryActiveShellView(&view)) && SUCCEEDED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&background))) &&
                SUCCEEDED(background.As(&folder_view)) && SUCCEEDED(folder_view->get_Application(&application)) && application &&
                SUCCEEDED(application.As(&shell))) {
                BSTR file = SysAllocString(job->path.c_str());
                VARIANT a{}, d{}, op{}, show{};
                a.vt = VT_BSTR; a.bstrVal = SysAllocString(job->args.c_str());
                d.vt = VT_BSTR; d.bstrVal = SysAllocString(job->dir.c_str());
                op.vt = VT_BSTR; op.bstrVal = SysAllocString(L"open");
                show.vt = VT_I4; show.lVal = SW_SHOWNOACTIVATE;  // (never the game's focus)
                done = SUCCEEDED(shell->ShellExecute(file, a, d, op, show));
                SysFreeString(file); VariantClear(&a); VariantClear(&d); VariantClear(&op);
            }
        }
        CoUninitialize();
    }
    g_explorer_state = done ? 1 : 2;
    const HMODULE module = job->module;
    job.reset();
    if (module) FreeLibraryAndExitThread(module, 0);
    return 0;
}
// (true: asked - see g_explorer_state for what came of it)
bool launch_through_explorer(const std::wstring& path, const std::wstring& args, const std::wstring& dir) {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&explorer_launch_thread), &module);
    auto* job = new ExplorerLaunch{path, args, dir, module};
    g_explorer_state = 0;
    const HANDLE thread = CreateThread(nullptr, 0, explorer_launch_thread, job, 0, nullptr);
    if (!thread) { delete job; if (module) FreeLibrary(module); return false; }
    CloseHandle(thread);
    return true;
}
// (started through Explorer, when: Explorer refused it, or not registered in the shared memory 10 s later - it is started
// the usual way instead)
std::uint64_t g_explorer_tick = 0;
bool g_explorer_failed = false;
void launch_presenter() {
    if (g_presenter_launched) {
        if (!g_explorer_tick) return;
        const bool refused = g_explorer_state == 2;
        if (!refused && GetTickCount64() - g_explorer_tick < 10000) return;
        g_explorer_tick = 0;
        g_explorer_failed = true;
        if (g_producer) g_producer->log_line(refused ? "FrameWarp: Explorer did not start the presenter - started by the game instead"
                                                     : "FrameWarp: the presenter started through Explorer did not come up - started by the game instead");
    }
    g_presenter_launched = true;
    // Next to the add-on first. Some games (e.g. RE9's launcher) copy the DLLs from the game folder into a
    // staging folder and load them from there without subfolders, so also look next to the game's exe.
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring exe_dir = exe;
    exe_dir = exe_dir.substr(0, exe_dir.find_last_of(L"\\/"));
    const std::wstring candidates[] = {g_presenter_path, exe_dir + L"\\FrameWarp\\FrameWarpPresenter.exe"};
    const std::wstring args = L" --pid " + std::to_wstring(GetCurrentProcessId());
    // (development, [FrameWarp] keys in ReShade.ini, for an A/B in a game - handed to the presenter in its environment; see
    // dev_keys.hpp, and the presenter's log lines for what each does)
    for (const fw::DevKey& key : fw::kDevKeys) {
        char value[8] = {};
        size_t size = sizeof(value);
        char c = 0;
        if (reshade::get_config_value(nullptr, "FrameWarp", key.ini, value, &size)) {
            c = fw::dev_key_value(key, value[0]);
        } else {
            // Preserve an existing single-digit process env var (e.g. FW_NVIDIA_HYBRID=1 set by a launcher)
            // when the corresponding [FrameWarp] INI key is absent; validated via dev_key_value (no arbitrary strings).
            wchar_t existing[4] = {};
            if (GetEnvironmentVariableW(key.wenv, existing, 4) == 1 && existing[0] < 128)
                c = fw::dev_key_value(key, static_cast<char>(existing[0]));
        }
        const wchar_t text[2] = {static_cast<wchar_t>(c), 0};
        SetEnvironmentVariableW(key.wenv, c ? text : nullptr);
    }
    // (detailed diagnostics on at launch: the presenter's log from its first line - see its set_diagnostics)
    SetEnvironmentVariableW(L"FW_DIAG", g_producer && g_producer->shared() && g_producer->shared()->settings.record_diagnostics ? L"1" : nullptr);
    // (the same switches on the command line for a presenter Explorer starts - its environment is Explorer's)
    std::wstring env_args;
    for (const fw::DevKey& key : fw::kDevKeys) {
        wchar_t v[2] = {};
        if (GetEnvironmentVariableW(key.wenv, v, 2) == 1) env_args += L" --env " + std::wstring(key.wenv) + L"=" + v;
    }
    if (g_producer && g_producer->shared() && g_producer->shared()->settings.record_diagnostics) env_args += L" --env FW_DIAG=1";
    {  // (development, FW_DEV_OFF=<bits>: the Feature test's categories off from the start - the presenter's apply_feature_test)
        wchar_t v[16] = {};
        const DWORD n = GetEnvironmentVariableW(L"FW_DEV_OFF", v, 16);
        if (n > 0 && n < 16) env_args += L" --env FW_DEV_OFF=" + std::wstring(v);
    }
    DWORD error = ERROR_FILE_NOT_FOUND;
    for (const auto& path : candidates) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        std::wstring cmd = L"\"" + path + L"\"" + args;
        const std::wstring dir = path.substr(0, path.find_last_of(L"\\/"));
        fw::output_effects::prepare(g_producer ? g_producer->shared() : nullptr, dir);  // (ReShade for the presenter's own picture)
        if (!g_explorer_failed && !game_elevated() && launch_through_explorer(path, args + env_args, dir)) {
            g_explorer_tick = GetTickCount64();
            return;
        }
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> env = presenter_environment();
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                           env.empty() ? nullptr : env.data(), dir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            g_presenter_process = pi.hProcess;
            return;
        }
        error = GetLastError();
    }
    char text[512];
    std::snprintf(text, sizeof(text), "Failed to start the presenter (Windows error %lu). Looked in: %ls ; %ls", error,
                  candidates[0].c_str(), candidates[1].c_str());
    g_producer->set_message(text);
}

bool presenter_running() {
    if (g_presenter_process && WaitForSingleObject(g_presenter_process, 0) == WAIT_TIMEOUT) return true;
    // Started some other way (e.g. by hand): adopt the presenter that registered in shared memory.
    const LONG pid = g_producer && g_producer->shared() ? g_producer->shared()->presenter.pid : 0;
    if (!pid) return false;
    if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid))) {
        if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
            if (g_presenter_process) CloseHandle(g_presenter_process);
            g_presenter_process = h;
            g_explorer_tick = 0;  // (came up - see launch_presenter)
            return true;
        }
        CloseHandle(h);
    }
    return false;
}

// More settings remembered per game (ReShade.ini, [FrameWarp]), as they are set in the panel: written when they
// change, read when the game starts, back to the defaults after an update (as the options above). Not
// remembered: Enable reprojection and the comparison/debug switches (Show original, Debug strip, Invert warp,
// Show the mask) - those never stick.
// keep: also kept over an update (how big the panel and the counter are drawn - a reader who needs them bigger needs them so
// after every update too; and the predictive view with its strength and horizon, chosen by the player for this game: E020 kept
// a saved CameraUpdate=2 on, where an update used to switch it off).
// Retired keys, ignored where an old ReShade.ini still has them (E020): PredictUseMargin, PredictReportTimes
// and ViewmodelMask (automatic where the game adapter supports it - Settings::viewmodel_mask); and what
// went with XPAR's own warp engine (E038): WarpEngine, ForwardSplatWarp, ObjectInterpolation, BackgroundMemory, MemoryResolution,
// EdgeFill, WholePixels, Overscan, StretchWidth, FillBehindHud, FloorRelease.
struct Persisted { const char* key; std::uint32_t fw::Settings::*u; float fw::Settings::*f; bool keep = false; };
constexpr Persisted kPersisted[] = {
    {"UseMouse", &fw::Settings::use_mouse, nullptr},
    {"RotationExtrapolation", nullptr, &fw::Settings::rotation_extrapolation},
    {"AutoLatency", &fw::Settings::auto_prediction, nullptr},
    {"LatencySmoothness", nullptr, &fw::Settings::prediction_ms},
    {"HoldReticles", &fw::Settings::hold_reticles, nullptr},
    {"GameHudLayers", &fw::Settings::game_hud_layers, nullptr},
    {"HudLearn", &fw::Settings::hud_learn, nullptr},
    {"FollowShare", &fw::Settings::follow_share, nullptr},
    {"ShareFromInput", &fw::Settings::share_from_input, nullptr},
    {"HoldWholeCharacter", &fw::Settings::hold_characters, nullptr},
    {"MaxExtrapolation", nullptr, &fw::Settings::max_horizon_ms},
    {"PresentLead", nullptr, &fw::Settings::present_lead_ms},
    {"PresentLeadAuto", &fw::Settings::present_lead_auto, nullptr},
    {"FrameCap", &fw::Settings::frame_cap, nullptr},
    {"FpsCounter", &fw::Settings::fps_counter, nullptr},
    {"FpsCounterScale", &fw::Settings::fps_counter_scale, nullptr, true},
    {"LatencyCounter", &fw::Settings::latency_counter, nullptr},
    {"UiScale", nullptr, &fw::Settings::ui_scale, true},
    {"ReShadeOnOutput", &fw::Settings::reshade_on_output, nullptr},
    {"EvenPacing", &fw::Settings::even_pacing, nullptr},
    {"EdgeLimit", nullptr, &fw::Settings::edge_limit_pct},
    {"EdgeUnlimited", &fw::Settings::edge_unlimited, nullptr},
    {"MovementFrames", &fw::Settings::movement_frames, nullptr},
    {"KeepHudStill", &fw::Settings::use_ui_tags, nullptr},
    {"KeepStillHud", &fw::Settings::no_warp_mask, nullptr},
    {"KeepStillCharacter", &fw::Settings::keep_attached, nullptr},
    {"ManualMouseGain", &fw::Settings::manual_gain, nullptr},
    {"ManualGainYaw", nullptr, &fw::Settings::manual_gain_x},
    {"ManualGainPitch", nullptr, &fw::Settings::manual_gain_y},
    {"ManualInputDelay", nullptr, &fw::Settings::manual_delay_ms},
    {"CameraUpdate", &fw::Settings::predict_camera, nullptr, true},  // (camera_selection: 2 Predictive view, anything else Off)
    {"PredictStrength", nullptr, &fw::Settings::predict_strength, true},
    {"PredictHorizon", nullptr, &fw::Settings::predict_horizon_ms, true},
    {"ExactFrameTime", &fw::Settings::exact_frame_time, nullptr, true},
    {"FillBehindWeapon", &fw::Settings::fill_behind, nullptr},
    {"HoldMenus", &fw::Settings::hold_menus, nullptr},
};
constexpr std::size_t kPersistedCount = sizeof(kPersisted) / sizeof(kPersisted[0]);
double g_persisted[kPersistedCount];  // the values as last written or read

double persisted_value(const fw::Settings& s, const Persisted& p) { return p.u ? double(s.*(p.u)) : double(s.*(p.f)); }
void write_persisted(const Persisted& p, double v) {
    char text[32];
    if (p.u) std::snprintf(text, sizeof(text), "%u", static_cast<unsigned>(v));
    else std::snprintf(text, sizeof(text), "%.9g", v);
    reshade::set_config_value(nullptr, "FrameWarp", p.key, static_cast<const char*>(text));
}
// The settings with keys of their own in ReShade.ini (read where the add-on starts, written by the panel), and their
// defaults. GameCameraCheck is no setting: what the presenter found out about the game's own camera.
struct Saved { const char* key; int default_value; };
constexpr Saved kSaved[] = {{"HudFromDlssOutput", 2}, {"HoldOrbitedCharacter", 1},
                            {"NearCameraRule", 1}, {"RecordDiagnostics", 0}, {"GameCameraCheck", 0},
                            {"GpuPriority", 0}, {"ForceBorderless", 0}, {"Controller", 1}};
// Defaults of one game. (fill_behind: made and measured for S.T.A.L.K.E.R. 2 - E049 -, anywhere else a choice in the panel)
void game_defaults(fw::Settings& s) {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    s.fill_behind = fw::adapters::stalker2_exe({exe}) ? 1u : 0u;
}
// At start: the remembered values (none yet, or after an update: the defaults are written instead).
void load_persisted(fw::Settings& s, bool reset) {
    for (std::size_t i = 0; i < kPersistedCount; ++i) {
        const Persisted& p = kPersisted[i];
        char text[32] = "";
        size_t size = sizeof(text);
        if ((!reset || p.keep) && reshade::get_config_value(nullptr, "FrameWarp", p.key, text, &size) && text[0]) {
            char* end = nullptr;
            const double v = std::strtod(text, &end);
            if (end != text && std::isfinite(v)) {
                if (p.u) s.*(p.u) = static_cast<std::uint32_t>(std::max(0.0, v));
                else s.*(p.f) = static_cast<float>(v);
                // (CameraUpdate from an older build: 1 Late view, 3 legacy mouse input or anything unknown is Off now, and written so)
                if (p.u == &fw::Settings::predict_camera) {
                    s.predict_camera = fw::camera_selection(v);
                    if (double(s.predict_camera) != v) write_persisted(p, persisted_value(s, p));
                }
            }
        } else if (reset) {
            write_persisted(p, persisted_value(s, p));
        }
        g_persisted[i] = persisted_value(s, p);
    }
}
// The panel's "Reset all settings": every setting, the remembered ones in ReShade.ini too (written on
// the next panel frame, as any change). Enable reprojection, the learned camera model and what was found out about
// the game stay.
void reset_all_settings(fw::Settings& s) {
    fw::Settings d;
    fw::default_settings(d);
    game_defaults(d);
    d.enabled = s.enabled;
    d.reset_calibration = s.reset_calibration;
    s = d;
    for (const auto& k : kSaved) {
        if (std::strcmp(k.key, "GameCameraCheck") == 0) continue;
        char value[8];
        std::snprintf(value, sizeof(value), "%d", k.default_value);
        reshade::set_config_value(nullptr, "FrameWarp", k.key, static_cast<const char*>(value));
    }
    fw::adapters::host::reset_switches();
    fw::diag_log(reshade::log::level::info, "XPAR: all settings reset to the defaults (panel)");
}
// Every panel frame: what changed since the last write is written.
void save_persisted(const fw::Settings& s) {
    for (std::size_t i = 0; i < kPersistedCount; ++i) {
        const double v = persisted_value(s, kPersisted[i]);
        if (v != g_persisted[i]) { write_persisted(kPersisted[i], v); g_persisted[i] = v; }
    }
}

// Games that only run in exclusive fullscreen (option, saved per game, read when the game sets up its picture):
// nothing can be shown over exclusive fullscreen, so the game's swap chain stays windowed - at the game's
// resolution its window covers the screen like a borderless one - and its requests to go fullscreen are refused.
//
// Some games check that they got exclusive fullscreen and rebuild their swap chain until they do (Metro Redux:
// every ~50 ms once it came back into focus). So the game is also told it is fullscreen: the swap chain's
// GetFullscreenState, GetDesc and GetFullscreenDesc answer "fullscreen" while the option is on. These are
// patched in the DXGI swap chain's function table (no ReShade event for them), shared by every swap chain of
// the process, and pass everything else through unchanged.
bool force_borderless() {
    int value = 0;
    reshade::get_config_value(nullptr, "FrameWarp", "ForceBorderless", value);
    return value != 0;
}

std::atomic<bool> g_report_fullscreen{false};  // a fullscreen request was refused: the game is told it got it
std::atomic<int> g_refusals{0};
using GetFullscreenStateFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL*, IDXGIOutput**);
using GetDescFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, DXGI_SWAP_CHAIN_DESC*);
using GetFullscreenDescFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, DXGI_SWAP_CHAIN_FULLSCREEN_DESC*);

// Patched function table slots and their originals, per table: a process can have swap chains of more than one
// implementation (a frame generation's own swap chain around the game's, Requiem), each with its own table - one
// "original" for all of them called the wrong implementation's function with the object (Requiem crashed as it set
// HDR10). Hooks look up the original of the table of the object they are called on. Entries are only added (a few),
// published by the count, read without a lock.
struct SlotPatch { void** table; int index; void* original; };
SlotPatch g_patches[64];
std::atomic<int> g_patch_count{0};
std::mutex g_patch_mutex;
void* original_of(void* object, int index) {
    void** const table = *reinterpret_cast<void***>(object);
    const int n = g_patch_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_patches[i].table == table && g_patches[i].index == index) return g_patches[i].original;
    return nullptr;
}

HRESULT STDMETHODCALLTYPE reported_fullscreen_state(IDXGISwapChain* sc, BOOL* fullscreen, IDXGIOutput** target) {
    const auto original = reinterpret_cast<GetFullscreenStateFn>(original_of(sc, 11));
    if (!original) return E_FAIL;
    const HRESULT hr = original(sc, fullscreen, target);
    if (SUCCEEDED(hr) && g_report_fullscreen) {
        if (fullscreen) *fullscreen = TRUE;
        if (target && !*target) sc->GetContainingOutput(target);
    }
    return hr;
}
HRESULT STDMETHODCALLTYPE reported_desc(IDXGISwapChain* sc, DXGI_SWAP_CHAIN_DESC* desc) {
    const auto original = reinterpret_cast<GetDescFn>(original_of(sc, 12));
    if (!original) return E_FAIL;
    const HRESULT hr = original(sc, desc);
    if (SUCCEEDED(hr) && desc && g_report_fullscreen) desc->Windowed = FALSE;
    return hr;
}
HRESULT STDMETHODCALLTYPE reported_fullscreen_desc(IDXGISwapChain1* sc, DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) {
    const auto original = reinterpret_cast<GetFullscreenDescFn>(original_of(sc, 19));
    if (!original) return E_FAIL;
    const HRESULT hr = original(sc, desc);
    if (SUCCEEDED(hr) && desc && g_report_fullscreen) desc->Windowed = FALSE;
    return hr;
}

template <typename Fn>
void patch_slot(void** table, int index, Fn hook) {
    std::lock_guard<std::mutex> lock(g_patch_mutex);
    if (table[index] == reinterpret_cast<void*>(hook)) return;
    const int n = g_patch_count.load();
    if (n >= 64) return;
    DWORD protect = 0;
    if (!VirtualProtect(&table[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &protect)) return;
    g_patches[n] = {table, index, table[index]};
    g_patch_count.store(n + 1, std::memory_order_release);  // (published before the hook can be reached)
    table[index] = reinterpret_cast<void*>(hook);
    VirtualProtect(&table[index], sizeof(void*), protect, &protect);
    FlushInstructionCache(GetCurrentProcess(), &table[index], sizeof(void*));
}

// Function table slots: IDXGISwapChain GetFullscreenState 11, GetDesc 12; IDXGISwapChain1 GetFullscreenDesc 19.
void report_fullscreen_for(swapchain* sc) {
    const auto api = sc->get_device()->get_api();
    if (!g_report_fullscreen || (api != device_api::d3d10 && api != device_api::d3d11 && api != device_api::d3d12)) return;
    auto* dxgi = reinterpret_cast<IDXGISwapChain*>(sc->get_native());
    if (!dxgi) return;
    void** table = *reinterpret_cast<void***>(dxgi);
    patch_slot(table, 11, &reported_fullscreen_state);
    patch_slot(table, 12, &reported_desc);
    IDXGISwapChain1* dxgi1 = nullptr;
    if (SUCCEEDED(dxgi->QueryInterface(IID_PPV_ARGS(&dxgi1))) && dxgi1) {
        patch_slot(*reinterpret_cast<void***>(dxgi1), 19, &reported_fullscreen_desc);
        dxgi1->Release();
    }
}

// The game's colour space (HDR): games set HDR10 or scRGB with SetColorSpace1 after creating their swap chain, and
// again when HDR is switched in their menus (Stalker 2: 12 after the swap chain, 0 / 12 from the menu), which
// init_swapchain does not see. DXGI keeps it where it can be read: its swap chains answer IDXGISwapChainTest, whose
// GetColorSpace1 returns it, and ReShade (like Special K) also stores it as private data on the swap chain each time
// the game sets it. Read at every present of the game's swap chain - no hook: patching SetColorSpace1 in the swap
// chain's function table looped with the Steam overlay's own hook of it until the stack ran out (Requiem, HDR).
MIDL_INTERFACE("8C803E30-9E41-4DDF-B206-46F28E90E405") IDXGISwapChainTest : IUnknown {
    virtual bool STDMETHODCALLTYPE HasProxyFrontBufferSurface() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetFrameStatisticsTest(void*) = 0;
    virtual void STDMETHODCALLTYPE EmulateXBOXBehavior(BOOL) = 0;
    virtual DXGI_COLOR_SPACE_TYPE STDMETHODCALLTYPE GetColorSpace1() = 0;
};
constexpr GUID kSwapChainColorSpaceData = {0x18b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5}};
bool read_color_space(swapchain* sc, std::uint32_t& color_space) {
    const auto api = sc->get_device()->get_api();
    if (api != device_api::d3d10 && api != device_api::d3d11 && api != device_api::d3d12) return false;
    auto* dxgi = reinterpret_cast<IDXGISwapChain*>(sc->get_native());
    if (!dxgi) return false;
    IDXGISwapChainTest* test = nullptr;
    if (SUCCEEDED(dxgi->QueryInterface(__uuidof(IDXGISwapChainTest), reinterpret_cast<void**>(&test))) && test) {
        color_space = static_cast<std::uint32_t>(test->GetColorSpace1());
        test->Release();
        return true;
    }
    DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    UINT size = sizeof(cs);
    if (FAILED(dxgi->GetPrivateData(kSwapChainColorSpaceData, &size, &cs)) || size != sizeof(cs)) return false;
    color_space = static_cast<std::uint32_t>(cs);
    return true;
}

void log_refusal() {
    // (once, then every 100th: a game asking again and again is worth seeing, not a log full of it)
    const int n = ++g_refusals;
    if (n == 1 || n % 100 == 0) {
        char text[160];
        std::snprintf(text, sizeof(text), "XPAR: exclusive fullscreen refused (%d so far): the game stays in a window and is told it is fullscreen", n);
        fw::diag_log(reshade::log::level::info, text);
    }
}
bool on_create_swapchain(reshade::api::device_api, reshade::api::swapchain_desc& desc, void*) {
    if (!desc.fullscreen_state || !force_borderless()) return false;
    desc.fullscreen_state = false;
    g_report_fullscreen = true;
    log_refusal();
    return true;
}
bool on_set_fullscreen_state(reshade::api::swapchain*, bool fullscreen, void*) {
    if (!fullscreen || !force_borderless()) return false;
    g_report_fullscreen = true;
    log_refusal();
    return true;
}

// This build of the add-on: the version and its own link time stamp (PE header) - the settings saved per game belong to
// it (on_init_swapchain), so does the saved HUD point (hud_learn::set_profile).
const char* addon_build() {
    static char build[48] = "";
    if (!build[0]) {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&load_persisted), &self);
        unsigned stamp = 0;
        if (self) {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(self);
            stamp = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(self) + dos->e_lfanew)->FileHeader.TimeDateStamp;
        }
        std::snprintf(build, sizeof(build), "%s+%08x", FW_VERSION, stamp);
    }
    return build;
}

// The swap chain the producer follows, and one made after it that takes over only once it presents. Helpers make
// swap chains of their own that never present - Epic Online Services' overlay a 2x2 one on a device of its own, right
// after EDF6's - and taking those at creation left the presenter on a 2x2 picture that never came (and the game's
// device let go of when the helper's went away). A swap chain the game replaces its own with presents at once.
std::atomic<swapchain*> g_attached_chain{nullptr};
std::atomic<swapchain*> g_waiting_chain{nullptr};
std::atomic<device*> g_attached_d3d11{nullptr};  // (the D3D11 device the producer opened its textures on)

void attach_swapchain(swapchain* sc) {
    device* dev = sc->get_device();
    if (!g_producer) return;
    if (dev->get_api() == device_api::d3d12) {
        if (!g_producer->attach(reinterpret_cast<ID3D12Device*>(dev->get_native()))) return;
    } else if (dev->get_api() == device_api::vulkan) {
        if (!g_producer->attach_vulkan(dev)) return;
    } else if (dev->get_api() == device_api::d3d11) {
        if (!g_producer->attach_d3d11(dev)) return;
        g_attached_d3d11 = dev;
    } else {
        return;
    }
    g_attached_chain = sc;
    if (g_waiting_chain == sc) g_waiting_chain = nullptr;
    const auto desc = dev->get_resource_desc(sc->get_current_back_buffer());
    g_producer->set_swapchain(static_cast<HWND>(sc->get_hwnd()), desc.texture.width, desc.texture.height,
                              static_cast<DXGI_FORMAT>(desc.texture.format), to_dxgi_color_space(sc->get_color_space()));
    fw::install_ngx_hooks(g_producer.get());
    if (dev->get_api() == device_api::d3d12) {  // (Streamline and FSR: D3D12 only for now)
        fw::install_streamline_hooks(g_producer.get());
        fw::install_ffx_hooks(g_producer.get());
    }
    if (dev->get_api() == device_api::d3d12 || dev->get_api() == device_api::d3d11 || dev->get_api() == device_api::vulkan)
        fw::install_reshade_feed(g_producer.get());
    // The settings remembered per game (ReShade.ini, [FrameWarp]). They belong to the build that saved them:
    // after an update - any new build, a test build of the same version too - they go back to the defaults,
    // so the improved defaults apply right after installing it. The build: the version and the add-on's own
    // link time stamp (PE header).
    const char* const build = addon_build();
    char saved_version[48] = "";
    size_t size = sizeof(saved_version);
    bool settings_reset = false;
    if (!reshade::get_config_value(nullptr, "FrameWarp", "SettingsVersion", saved_version, &size) ||
        std::strcmp(saved_version, build) != 0) {
        settings_reset = true;
        for (const auto& k : kSaved) {
            // (Record detailed diagnostics stays as it was: a test round with a new build is when it is wanted)
            if (std::strcmp(k.key, "RecordDiagnostics") == 0) continue;
            char value[8];
            std::snprintf(value, sizeof(value), "%d", k.default_value);
            reshade::set_config_value(nullptr, "FrameWarp", k.key, static_cast<const char*>(value));
        }
        reshade::set_config_value(nullptr, "FrameWarp", "SettingsVersion", static_cast<const char*>(build));
        if (saved_version[0]) {
            char text[160];
            std::snprintf(text, sizeof(text), "XPAR updated from %s to %s: settings reset to the defaults", saved_version, build);
            fw::diag_log(reshade::log::level::info, text);
        }
    }
    auto saved = [&](const char* key) {
        int value = 0;
        for (const auto& k : kSaved) if (std::strcmp(k.key, key) == 0) value = k.default_value;
        reshade::get_config_value(nullptr, "FrameWarp", key, value);
        return value;
    };
    if (auto* shared = g_producer->shared()) {
        const int from_scene = saved("HudFromDlssOutput");
        shared->settings.hud_from_scene = from_scene == 2 ? 2 : (from_scene != 0 ? 1 : 0);
        shared->settings.turn_rule = saved("HoldOrbitedCharacter") != 0;
        shared->settings.near_camera_rule = saved("NearCameraRule") != 0;
        // ([FrameWarp] DiagnosticsOn=1, development: detailed diagnostics on in every run - the test games; never in a shipped ini)
        char dev_diag[4] = {};
        size_t dev_diag_size = sizeof(dev_diag);
        const bool diag_forced = reshade::get_config_value(nullptr, "FrameWarp", "DiagnosticsOn", dev_diag, &dev_diag_size) && dev_diag[0] == '1';
        shared->settings.record_diagnostics = saved("RecordDiagnostics") != 0 || diag_forced;
        fw::g_diag = shared->settings.record_diagnostics != 0;  // (see diag.hpp)
        shared->settings.gpu_priority = static_cast<std::uint32_t>(std::clamp(saved("GpuPriority"), 0, 2));
        shared->settings.use_controller = saved("Controller") != 0;
        game_defaults(shared->settings);
        load_persisted(shared->settings, settings_reset);
        // What the presenter found out about the game's own camera in an earlier run (Shared::game_camera_check).
        InterlockedExchange(&shared->game_camera_check, std::clamp(saved("GameCameraCheck"), 0, 2));
    }
}

void on_init_swapchain(swapchain* sc, bool) {
    report_fullscreen_for(sc);
    swapchain* const attached = g_attached_chain;
    if (attached && attached != sc) {
        // (another swap chain is followed: this one takes over at its first present - see g_waiting_chain)
        g_waiting_chain = sc;
        const auto desc = sc->get_device()->get_resource_desc(sc->get_current_back_buffer());
        char text[128];
        std::snprintf(text, sizeof(text), "XPAR: another swap chain (%ux%u): followed once it presents", desc.texture.width, desc.texture.height);
        fw::diag_log(reshade::log::level::info, text);
        return;
    }
    attach_swapchain(sc);
}

void on_destroy_swapchain(swapchain* sc, bool resize) {
    if (resize) return;
    swapchain* expected = sc;
    g_attached_chain.compare_exchange_strong(expected, nullptr);
    expected = sc;
    g_waiting_chain.compare_exchange_strong(expected, nullptr);
}

// The panel starts as a tab in ReShade's bar, next to Home. ReShade opens an add-on's panel as a loose window and
// writes where the windows are only when one of its own settings changes or the game takes its device down in an
// orderly way - Dark Souls Remastered never does, so a panel docked by hand was loose again on every launch. So
// before ReShade reads its window layout: the panel's saved entry gets Home's dock node, unless it has one of its
// own; where the user pulled the panel out of the bar ([FrameWarp] PanelDocked=0, see draw_overlay) it loses it.
// The layout is the list ReShade keeps under [OVERLAY] Window: "[Window][name]" followed by that window's lines.
void dock_panel_by_default() {
    char choice[8] = "";
    size_t choice_size = sizeof(choice);
    const bool loose = reshade::get_config_value(nullptr, "FrameWarp", "PanelDocked", choice, &choice_size) && choice[0] == '0';
    std::vector<std::string> lines;
    size_t size = 0;
    if (reshade::get_config_value(nullptr, "OVERLAY", "Window", nullptr, &size) && size > 1) {
        std::string raw(size, '\0');
        size_t got = size;
        reshade::get_config_value(nullptr, "OVERLAY", "Window", raw.data(), &got);
        for (size_t at = 0; at < got;) {
            const size_t end = std::min(raw.find('\0', at), got);
            lines.emplace_back(raw, at, end - at);
            at = end + 1;
        }
    }
    const auto save = [&lines] {
        std::string raw;
        for (const std::string& line : lines) raw.append(line).push_back('\0');
        reshade::set_config_value(nullptr, "OVERLAY", "Window", raw.data(), raw.size());
    };
    if (loose) {
        // Pulled out of the bar: the saved entry may still say docked (written here, or by ReShade before the
        // panel was pulled out and never since) - without its dock node the panel comes up as a loose window.
        bool in_panel = false, changed = false;
        for (size_t i = 0; i < lines.size();) {
            if (!lines[i].empty() && lines[i][0] == '[') in_panel = lines[i] == "[Window][XPAR]";
            if (in_panel && lines[i].rfind("DockId=", 0) == 0) {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
            } else {
                ++i;
            }
        }
        if (changed) save();
        return;
    }
    // (no layout saved yet: ReShade's first node, the one it docks its own tabs into, is 1)
    std::string dock = lines.empty() ? "DockId=0x00000001" : "";
    size_t panel_end = 0;  // one past the panel's last line; 0: no entry
    bool in_home = false, in_panel = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (!line.empty() && line[0] == '[') {
            in_home = line == "[Window][###home]";
            in_panel = line == "[Window][XPAR]";
        } else if (line.rfind("DockId=", 0) == 0) {
            if (in_panel) return;  // docked where the user put it
            if (in_home) dock = line.substr(0, line.find(','));  // (without Home's place in the tab order)
        }
        if (in_panel) panel_end = i + 1;
    }
    if (dock.empty()) return;  // Home itself is a loose window: no bar to go into
    if (panel_end) {
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(panel_end), dock);
    } else {
        lines.insert(lines.end(), {"[Window][XPAR]", "Collapsed=0", dock});
    }
    save();
}

// The ReShade menu takes the mouse and is drawn on the final frame only (not in a game's HUD layers): while
// it is open the presenter shows the game's frame as it is and ignores the mouse.
bool on_open_overlay(effect_runtime*, bool open, reshade::api::input_source) {
    if (g_producer && g_producer->shared()) InterlockedExchange(&g_producer->shared()->overlay_open, open ? 1 : 0);
    return false;  // never block the menu
}

// Vulkan games: what the add-on copies must allow copies (transfer source). Games rarely give that to depth
// buffers and motion vectors, which they only sample; add it where DLSS takes its inputs from.
bool on_create_resource(device* dev, resource_desc& desc, subresource_data*, resource_usage) {
    if (dev->get_api() != device_api::vulkan || desc.type != resource_type::texture_2d || desc.texture.samples != 1) return false;
    if ((desc.usage & resource_usage::copy_source) != 0) return false;
    const bool depth = (desc.usage & resource_usage::depth_stencil) != 0;
    const bool two_channel = desc.texture.format == format::r16g16_float || desc.texture.format == format::r32g32_float;
    const bool storage = (desc.usage & resource_usage::unordered_access) != 0;  // upscaler outputs
    if (!depth && !two_channel && !storage && !fw::mv_probe::wants_copyable(desc.texture.format, desc.usage)) return false;
    desc.usage |= resource_usage::copy_source;
    return true;
}

// Vulkan: the frame copied at reshade_present, signalled at finish_present (see present_vulkan).
struct PendingVk { command_queue* queue = nullptr; std::uint64_t token = 0; };
PendingVk g_pending_vk;
bool g_finish_present_seen = false;

// S.T.A.L.K.E.R. 2 (E050), black at launch: right after its first frames the game makes a device on every adapter and lets it go again,
// while its own is compiling shaders. With a graphics card listed twice (a virtual display's driver does that) destroying the one on the
// second entry breaks the driver's shader cache for the game's device: a fault in D3DSCache.dll or D3D12Core.dll on a driver thread, or a
// hang. It does so without ReShade and the add-on too (tests/device_churn_harness.cpp). So a device made beside the game's is kept: one
// reference each, never given back. Direct3D has one device per adapter, so the game gets the same one the next time: one per adapter.
// [FrameWarp] KeepExtraDevices=0: off.
bool g_keep_extra_devices = false;
std::mutex g_devices_mutex;
int g_d3d12_devices = 0;
std::vector<LUID> g_kept_devices;
void on_init_device(device* dev) {
    if (dev->get_api() != device_api::d3d12) return;
    std::lock_guard lock(g_devices_mutex);
    if (++g_d3d12_devices < 2 || !g_keep_extra_devices) return;  // (alone: the game's own, or one of its checks before that)
    std::uint32_t vendor = 0;
    if (!dev->get_property(device_properties::vendor_id, &vendor) || vendor == 0x1414) return;  // (Microsoft's software one: harmless)
    auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
    const LUID id = native->GetAdapterLuid();
    for (const LUID& k : g_kept_devices) if (k.LowPart == id.LowPart && k.HighPart == id.HighPart) return;
    native->AddRef();
    g_kept_devices.push_back(id);
    char text[160];
    std::snprintf(text, sizeof(text), "FrameWarp: a second Direct3D 12 device (adapter %08lx) is kept: destroying it while shaders compile can hang the game", id.LowPart);
    fw::diag_log(reshade::log::level::info, text);
}

// Vulkan: the images imported into the game's device go before the device does.
void on_destroy_device(device* dev) {
    if (dev->get_api() == device_api::d3d12) {
        std::lock_guard lock(g_devices_mutex);
        --g_d3d12_devices;
    }
    if (g_producer && dev->get_api() == device_api::vulkan) {
        g_pending_vk = {};
        g_producer->detach_vulkan();
    }
    // (only the device the producer opened its textures on: a helper's device going away leaves the game's alone)
    device* expected = dev;
    if (g_producer && dev->get_api() == device_api::d3d11 && g_attached_d3d11.compare_exchange_strong(expected, nullptr)) g_producer->detach_d3d11();
}

// Vulkan games: the copy goes into the ReShade queue's immediate command buffer, which ReShade submits
// right before the present, waiting for the game's rendering (the present's wait semaphores). Flushing
// it here instead would submit the copy (and ReShade's own drawing) without that wait: the copy could
// read a backbuffer still being rendered (torn frames). So the timeline signal that tells the presenter
// the frame is complete follows in finish_present, after ReShade's submission. (Until finish_present is
// seen, e.g. an older ReShade without it, the copy is flushed here as before.)

void present_vulkan(effect_runtime* runtime, command_queue* queue) {
    fw::install_ngx_hooks(g_producer.get());
    const resource bb = runtime->get_current_back_buffer();
    const auto desc = queue->get_device()->get_resource_desc(bb);
    command_list* cl = queue->get_immediate_command_list();
    const auto token = g_producer->begin_present_vk(bb.handle, static_cast<DXGI_FORMAT>(desc.texture.format), desc.texture.width,
                                                    desc.texture.height, reinterpret_cast<void*>(cl->get_native()));
    if (g_finish_present_seen) {
        // (a present that failed has no finish_present: its copy was submitted with it all the same)
        if (g_pending_vk.token) g_producer->finish_present_vk(g_pending_vk.queue, g_pending_vk.token);
        g_pending_vk = {queue, token};
    } else {
        queue->flush_immediate_command_list();
        g_producer->finish_present_vk(queue, token);
    }
    if (token && g_producer->shared()->settings.enabled && !presenter_running()) launch_presenter();
}

// Every present ReShade sees (frame generation diagnostics: which swapchains get which images).
// (the producer's own copy of a tag, recorded on the game's list: ReShade's name for that list, see tl_tag_list)
void on_tag_barrier(command_list* cmd, uint32_t, const resource*, const resource_usage*, const resource_usage*) {
    if (fw::tl_tagging && cmd) fw::tl_tag_list = cmd->get_native();
}
bool on_tag_copy_region(command_list* cmd, resource, uint32_t, const subresource_box*, resource, uint32_t, const subresource_box*, filter_mode) {
    if (fw::tl_tagging && cmd) fw::tl_tag_list = cmd->get_native();
    return false;
}
bool on_tag_copy(command_list* cmd, resource, resource) {
    if (fw::tl_tagging && cmd) fw::tl_tag_list = cmd->get_native();
    return false;
}
void on_execute_command_list(command_queue*, command_list* cmd) {
    if (g_producer && cmd) g_producer->on_execute(cmd->get_native());
}
void on_present(command_queue* queue, swapchain* chain, const rect*, const rect*, uint32_t, const rect*) {
    // (a swap chain made after the followed one presents: it is the game's now - see g_waiting_chain)
    if (chain && chain == g_waiting_chain.load()) {
        fw::diag_log(reshade::log::level::info, "XPAR: the newer swap chain presents: followed from now on");
        attach_swapchain(chain);
    }
    // (the game's colour space, see read_color_space: the presenter's output follows it)
    if (g_producer && g_producer->shared() && chain &&
        reinterpret_cast<std::uint64_t>(chain->get_hwnd()) == g_producer->shared()->game_hwnd) {
        fw::game_cost::mark_present();  // (E028, FW_GAME_COST only: the game's frames and Present's wall time)
        // (diagnostics: the draws of one game frame, on Ctrl+Shift+D - see ui_probe.hpp)
        command_list* immediate = queue && queue->get_device()->get_api() == device_api::d3d11 ? queue->get_immediate_command_list() : nullptr;
        {
            fw::game_cost::Scope cost(fw::game_cost::kDiagProbePresent);
            fw::ui_probe::on_present(chain, g_producer->shared()->settings.record_diagnostics != 0, immediate ? immediate->get_native() : 0);
            fw::fp_probe::on_present(queue, g_producer->shared()->settings.record_diagnostics != 0);
        }
        fw::input_feed::set_shared(g_producer->shared());  // (the predicted camera - input_feed.hpp)
        // (the exact weapon/hands outline: automatic, wherever the game adapter can tell the first-person draws - E020)
        g_producer->shared()->settings.viewmodel_mask = fw::adapters::host::viewmodel_available() ? 1u : 0u;
        fw::g_diag = g_producer->shared()->settings.record_diagnostics != 0;  // (the add-on's log lines - see diag.hpp)
        {  // (E028: the HUD's work at the present)
        fw::game_cost::Scope hud_cost(fw::game_cost::kHudPresent);
        // (E030: what a trusted game adapter's HUD makes redundant - adapters/host.hpp hud_aside)
        const auto aside = fw::adapters::host::hud_aside();
        fw::ui_layer::on_present(chain, aside.discovery);
        {
            const auto& sh = *g_producer->shared();
            // (paused too while the ReShade menu is open: it is drawn on the picture the comparison reads, and taken for HUD - EDF6's saved
            // point dropped when the menu was opened and closed while turning)
            {   // (Relearn: also what was found of how the game draws its HUD - hud_learn drops its point itself)
                static std::uint32_t relearn_seen = 0;
                const std::uint32_t relearn = sh.settings.hud_relearn + sh.presenter.bench_relearn;
                if (relearn != relearn_seen) {
                    relearn_seen = relearn;
                    fw::ui_layer::forget();
                    g_producer->forget_hud();
                    fw::diag_log(reshade::log::level::info, "XPAR: Relearn - how the game draws its HUD forgotten, found again as on a fresh start");
                }
            }
            // (and while a trusted game adapter gives the HUD that is used - the HUD layers on: nothing learned would be)
            fw::hud_learn::on_present(chain, fw::hud_learn_on(sh.settings), g_producer->game_gives_hud() || sh.overlay_open != 0 ||
                                          (aside.learning && fw::hud_layers_on(sh.settings)),
                                      sh.presenter.hud_learn_pick,
                                      sh.presenter.hud_learn_fail, sh.settings.hud_relearn + sh.presenter.bench_relearn,
                                      sh.presents_without_frame < 3);  // (3: as the presenter's "has frames")
        }
        }
        const auto learn = fw::hud_learn::status();
        g_producer->shared()->hooks.learn_candidates = learn.candidates;
        g_producer->shared()->hooks.learn_active = learn.active;
        g_producer->shared()->hooks.learn_locked = learn.locked;
        std::uint32_t cs = 0;
        if (read_color_space(chain, cs) && g_producer->shared()->color_space != cs) {
            g_producer->shared()->color_space = cs;
            char text[96];
            std::snprintf(text, sizeof(text), "XPAR: the game's colour space is now %u", cs);
            fw::diag_log(reshade::log::level::info, text);
        }
    }
    if (g_producer && g_producer->ready() && chain)
        fw::push_event(g_producer->shared(), fw::kEvSwapPresent, reinterpret_cast<std::uintptr_t>(chain), chain->get_current_back_buffer_index());
}

// (a frame ReShade presented with its effects - set by on_reshade_present, taken by the frame cap in on_finish_present: Metro 2033
// Redux presents 121-130 times a second on its own window against 47-50 frames, the rest presents that show nothing new to
// ReShade; the cap took them all for frames)
std::atomic<bool> g_frame_presented{false};

void on_finish_present(command_queue* queue, swapchain* chain) {
    const bool game_chain = chain && (!g_producer || !g_producer->shared() || !g_producer->shared()->game_hwnd ||
                                      reinterpret_cast<std::uint64_t>(chain->get_hwnd()) == g_producer->shared()->game_hwnd);
    if (game_chain) fw::game_cost::mark_finish_present();  // (E028, FW_GAME_COST only)
    if (game_chain) {
        fw::game_cost::Scope cost(fw::game_cost::kPacingCeiling);
        fw::present_ceiling(chain->get_hwnd());
    }
    // (the cap too only on the game's own window: Metro 2033 Redux presents another swap chain through the same device, 121-130
    // presents a second against its 47-50 frames - the cap took them all for frames, and its one frame queued for half a frame)
    const bool frame_presented = g_frame_presented.exchange(false, std::memory_order_acq_rel);
    if (queue && game_chain && frame_presented && g_producer && g_producer->shared()) {
        auto* sh = g_producer->shared();
        fw::game_cost::Scope cost(fw::game_cost::kPacingCap);
        fw::frame_cap_after_present(queue, sh->settings.frame_cap != 0 && sh->settings.enabled != 0);
        const fw::FrameCapStatus cap = fw::frame_cap_status();
        sh->hooks.cap_active = cap.active; sh->hooks.cap_reflex = cap.reflex; sh->hooks.cap_gpu_bound = cap.gpu_bound;
        sh->hooks.cap_fps = cap.cap_fps; sh->hooks.cap_game_fps = cap.game_fps;
        sh->hooks.cap_present_to_done_ms = cap.present_to_done_ms; sh->hooks.cap_start_to_done_ms = cap.start_to_done_ms;
        sh->hooks.cap_wait_ms = cap.wait_ms; sh->hooks.cap_queued_pct = cap.queued_pct;
    }
    if (!queue || queue->get_device()->get_api() != device_api::vulkan) return;
    g_finish_present_seen = true;
    const PendingVk pending = g_pending_vk;
    g_pending_vk = {};
    // Signalled on the queue the copy was submitted to (ReShade's), after that submission.
    if (g_producer && pending.token) g_producer->finish_present_vk(pending.queue, pending.token);
}

// reshade_present runs after ReShade has drawn its effects and menu, so the captured frame (which
// the presenter shows on top of the game) still contains the ReShade UI.
void on_reshade_present(effect_runtime* runtime) {
    g_frame_presented.store(true, std::memory_order_release);
    command_queue* queue = runtime->get_command_queue();
    if (!g_producer || !g_producer->ready() || !queue) return;
    // (the game's ReShade effects on the presenter's picture: its preset handed over, its own effects off while the presenter draws them)
    {
        fw::game_cost::Scope cost(fw::game_cost::kOutputEffects);
        fw::output_effects::after_present(runtime, g_producer->shared(), presenter_running());
    }
    if (queue->get_device()->get_api() == device_api::vulkan) {
        if (!g_producer->shared()->game_vulkan) InterlockedExchange(&g_producer->shared()->game_vulkan, 1);
        if (g_producer->vulkan()) present_vulkan(runtime, queue);
        return;
    }
    if (queue->get_device()->get_api() == device_api::d3d11) {
        // The immediate context: the copy, then the fence signal after it (the presenter waits for that).
        if (!g_producer->d3d11()) return;
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
        std::uint64_t token = 0;
        {
            fw::game_cost::Scope cost(fw::game_cost::kIntakePresent);
            token = g_producer->begin_present_d3d11(reinterpret_cast<ID3D11Resource*>(runtime->get_current_back_buffer().handle), context);
        }
        {
            fw::game_cost::Scope cost(fw::game_cost::kIntakeSignal);
            g_producer->finish_present_d3d11(context, token);
        }
        fw::game_cost::Scope cost(fw::game_cost::kPresenterCheck);
        if (token && g_producer->shared()->settings.enabled && !presenter_running()) launch_presenter();
        return;
    }
    if (queue->get_device()->get_api() != device_api::d3d12) return;
    fw::push_event(g_producer->shared(), fw::kEvImage, reinterpret_cast<std::uintptr_t>(runtime), runtime->get_current_back_buffer().handle);
    fw::install_streamline_hooks(g_producer.get());  // no-op once everything is hooked
    fw::install_ngx_hooks(g_producer.get());
    fw::install_ffx_hooks(g_producer.get());
    static unsigned probe_counter = 0;
    if ((probe_counter++ % 120) == 0) fw::probe_streamline_features();
    // The presenter's verdict on the game's own camera is remembered per game (until the next update).
    static LONG remembered_check = -1;
    const LONG check = g_producer->shared()->game_camera_check;
    if (remembered_check >= 0 && check != remembered_check) {
        const char value[2] = {static_cast<char>('0' + std::clamp<LONG>(check, 0, 2)), 0};
        reshade::set_config_value(nullptr, "FrameWarp", "GameCameraCheck", static_cast<const char*>(value));
    }
    remembered_check = check;
    auto* bb = reinterpret_cast<ID3D12Resource*>(runtime->get_current_back_buffer().handle);
    command_list* cl = queue->get_immediate_command_list();
    const auto token = g_producer->begin_present(bb, reinterpret_cast<ID3D12GraphicsCommandList*>(cl->get_native()));
    queue->flush_immediate_command_list();
    g_producer->finish_present(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), token);
    if (token && g_producer->shared()->settings.enabled && !presenter_running()) launch_presenter();
}


void draw_overlay(effect_runtime*) {
    if (!g_producer || !g_producer->shared()) { ImGui::TextUnformatted("Shared memory unavailable."); return; }
    fw::draw_panel({g_producer.get(), presenter_running, [] { g_presenter_launched = false; launch_presenter(); }, reset_all_settings, force_borderless});
    save_persisted(g_producer->shared()->settings);  // (what was changed in it is remembered)
}

void register_callbacks() {
    reshade::register_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
    reshade::register_event<reshade::addon_event::destroy_swapchain>(FW_TIMED(kOther, on_destroy_swapchain));
    reshade::register_event<reshade::addon_event::reshade_present>(FW_TIMED(kReshadePresent, on_reshade_present));
    reshade::register_event<reshade::addon_event::reshade_finish_effects>(FW_TIMED(kFeedEffects, fw::on_reshade_finish_effects));
    reshade::register_event<reshade::addon_event::reshade_reloaded_effects>(FW_TIMED(kOther, fw::on_reshade_reloaded_effects));
    fw::output_effects::register_events();
    fw::register_depth_choice_events();
    fw::ui_probe::init();
    {   // (the first-person probe: S.T.A.L.K.E.R. 2 only - E048 - and only with [FrameWarp] HandsMarkProbe=1 - nothing is
        // registered otherwise: it listens to every draw and writes 220 MB a capture)
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (fw::adapters::stalker2_exe({exe})) {
            int probe = 0;
            reshade::get_config_value(nullptr, "FrameWarp", "HandsMarkProbe", probe);
            fw::fp_probe::init(probe != 0, g_producer.get());
            int keep = 1;
            reshade::get_config_value(nullptr, "FrameWarp", "KeepExtraDevices", keep);
            g_keep_extra_devices = keep != 0;
        }
    }
    fw::mv_probe::init();
    fw::camera_search::init();
    fw::shader_scan::init();
    fw::hud_learn::init(
        [](std::uint64_t picture, bool d3d11, std::uint32_t state, std::uint64_t list, std::uint32_t candidate, bool end, bool use) {
            if (!g_producer || !g_producer->shared() || !fw::hud_learn_on(g_producer->shared()->settings)) return;
            if (d3d11) g_producer->on_hud_probe_d3d11(reinterpret_cast<ID3D11Resource*>(picture), reinterpret_cast<ID3D11DeviceContext*>(list), candidate, use);
            else g_producer->on_hud_probe(reinterpret_cast<ID3D12Resource*>(picture), static_cast<D3D12_RESOURCE_STATES>(state),
                                          reinterpret_cast<ID3D12GraphicsCommandList*>(list), candidate, end, use);
        },
        [] { if (g_producer && g_producer->shared() && fw::hud_learn_on(g_producer->shared()->settings)) g_producer->on_hud_none(); });
    fw::ui_layer::init(
        [](std::uint64_t layer, std::uint32_t state, std::uint64_t list, bool inverted) {
            if (g_producer && g_producer->shared() && fw::hud_layers_on(g_producer->shared()->settings))
                g_producer->on_ui_layer(reinterpret_cast<ID3D12Resource*>(layer), static_cast<D3D12_RESOURCE_STATES>(state),
                                        reinterpret_cast<ID3D12GraphicsCommandList*>(list), inverted);
        },
        [](std::uint64_t picture, std::uint32_t state, std::uint64_t list) {
            if (g_producer && g_producer->shared() && fw::hud_layers_on(g_producer->shared()->settings))
                g_producer->on_hudless_copy(reinterpret_cast<ID3D12Resource*>(picture), static_cast<D3D12_RESOURCE_STATES>(state),
                                            reinterpret_cast<ID3D12GraphicsCommandList*>(list));
        },
        [](std::uint64_t image, std::uint32_t format, std::uint32_t width, std::uint32_t height, std::uint32_t state, std::uint64_t cb) {
            if (!g_producer || !g_producer->shared() || !fw::hud_layers_on(g_producer->shared()->settings)) return;
            // (the layer's state as the D3D12 one it maps to - back to the Vulkan layout it is in: VkImageLayout values)
            std::uint32_t layout = 1;  // GENERAL
            if (state & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) layout = 1;
            else if (state & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
                layout = 5;  // SHADER_READ_ONLY_OPTIMAL
            else if (state & D3D12_RESOURCE_STATE_RENDER_TARGET) layout = 2;  // COLOR_ATTACHMENT_OPTIMAL
            else if (state & D3D12_RESOURCE_STATE_COPY_SOURCE) layout = 6;  // TRANSFER_SRC_OPTIMAL
            else if (state & D3D12_RESOURCE_STATE_COPY_DEST) layout = 7;  // TRANSFER_DST_OPTIMAL
            g_producer->on_ui_layer_vk(image, static_cast<DXGI_FORMAT>(format), width, height, layout,
                                       reinterpret_cast<void*>(cb));
        },
        [](std::uint64_t picture, std::uint32_t kind, std::uint64_t context) {
            // (a back buffer whose HUD a trusted game adapter gives: its word there, not the fourth pattern's - see below)
            if (fw::adapters::host::claims_back_buffer_hud(picture)) return;
            if (g_producer && g_producer->shared() && fw::hud_layers_on(g_producer->shared()->settings))
                g_producer->on_hud_before_d3d11(reinterpret_cast<ID3D11Resource*>(picture), kind, reinterpret_cast<ID3D11DeviceContext*>(context));
        },
        [](std::uint64_t image, std::uint32_t format, std::uint32_t width, std::uint32_t height, std::uint32_t layout, std::uint64_t cb) {
            if (g_producer && g_producer->shared() && fw::hud_layers_on(g_producer->shared()->settings))
                g_producer->on_hudless_vk(image, static_cast<DXGI_FORMAT>(format), width, height, layout, reinterpret_cast<void*>(cb));
        });
    reshade::register_event<reshade::addon_event::finish_present>(FW_TIMED(kFinishPresent, on_finish_present));
    reshade::register_event<reshade::addon_event::present>(FW_TIMED(kPresentAddon, on_present));
    reshade::register_event<reshade::addon_event::execute_command_list>(FW_TIMED(kTagEvents, on_execute_command_list));
    reshade::register_event<reshade::addon_event::barrier>(FW_TIMED(kTagEvents, on_tag_barrier));
    reshade::register_event<reshade::addon_event::copy_texture_region>(FW_TIMED(kTagEvents, on_tag_copy_region));
    reshade::register_event<reshade::addon_event::copy_resource>(FW_TIMED(kTagEvents, on_tag_copy));
    reshade::register_event<reshade::addon_event::create_resource>(FW_TIMED(kResourceEvents, on_create_resource));
    g_d3d12_devices = 0;  // (ReShade loads the add-on with the first device, before its init event)
    reshade::register_event<reshade::addon_event::init_device>(FW_TIMED(kOther, on_init_device));
    reshade::register_event<reshade::addon_event::destroy_device>(FW_TIMED(kOther, on_destroy_device));
    reshade::register_event<reshade::addon_event::reshade_open_overlay>(FW_TIMED(kOther, on_open_overlay));
    reshade::register_event<reshade::addon_event::create_swapchain>(FW_TIMED(kOther, on_create_swapchain));
    reshade::register_event<reshade::addon_event::set_fullscreen_state>(FW_TIMED(kOther, on_set_fullscreen_state));
    reshade::register_overlay("XPAR", FW_TIMED(kOverlay, draw_overlay));
    // (last: registers nothing unless the game has an adapter - adapters/host.cpp; its present event then runs after the
    // add-on's own. What it says about the HUD goes where ui_layer's Direct3D 11 copies go, under the same setting)
    fw::adapters::host::init(
        [](std::uint64_t picture, std::uint32_t kind, std::uint64_t context) {
            if (g_producer && g_producer->shared() && fw::hud_layers_on(g_producer->shared()->settings))
                g_producer->on_hud_before_d3d11(reinterpret_cast<ID3D11Resource*>(picture), kind, reinterpret_cast<ID3D11DeviceContext*>(context));
        },
        // (the viewmodel mask: built in - wanted while reprojection is on, and its coverage with the frame. Not while NVIDIA's warp
        // is unavailable (status 1): the game is shown unwarped then and nothing reads it. Read at each draw: back with the status)
        []() {
            const fw::Shared* sh = g_producer ? g_producer->shared() : nullptr;
            return sh && sh->settings.enabled && sh->presenter.latewarp != 1;
        },
        [](std::uint64_t texture, std::uint64_t, float lo, float hi) {
            if (g_producer) g_producer->on_viewmodel_d3d11(reinterpret_cast<ID3D11Texture2D*>(texture), lo, hi);
        },
        // (the predictive view: the box - the adapter's hooks, observing the game's mouse and turning the rendered camera, are installed
        // the first time it is on; never while it stays off)
        []() { return g_producer && g_producer->shared() && g_producer->shared()->settings.enabled && g_producer->shared()->settings.predict_camera == fw::kCameraPredict; });
    if (g_producer) g_producer->set_frame_tap(0, fw::adapters::host::viewmodel_tap());
}
void unregister_callbacks() {
    if (g_producer) g_producer->set_frame_tap(0, nullptr);
    fw::adapters::host::shutdown();
    reshade::unregister_overlay("XPAR", FW_TIMED(kOverlay, draw_overlay));
    reshade::unregister_event<reshade::addon_event::set_fullscreen_state>(FW_TIMED(kOther, on_set_fullscreen_state));
    reshade::unregister_event<reshade::addon_event::create_swapchain>(FW_TIMED(kOther, on_create_swapchain));
    reshade::unregister_event<reshade::addon_event::reshade_open_overlay>(FW_TIMED(kOther, on_open_overlay));
    reshade::unregister_event<reshade::addon_event::destroy_device>(FW_TIMED(kOther, on_destroy_device));
    reshade::unregister_event<reshade::addon_event::init_device>(FW_TIMED(kOther, on_init_device));
    reshade::unregister_event<reshade::addon_event::create_resource>(FW_TIMED(kResourceEvents, on_create_resource));
    reshade::unregister_event<reshade::addon_event::present>(FW_TIMED(kPresentAddon, on_present));
    reshade::unregister_event<reshade::addon_event::execute_command_list>(FW_TIMED(kTagEvents, on_execute_command_list));
    reshade::unregister_event<reshade::addon_event::barrier>(FW_TIMED(kTagEvents, on_tag_barrier));
    reshade::unregister_event<reshade::addon_event::copy_texture_region>(FW_TIMED(kTagEvents, on_tag_copy_region));
    reshade::unregister_event<reshade::addon_event::copy_resource>(FW_TIMED(kTagEvents, on_tag_copy));
    reshade::unregister_event<reshade::addon_event::finish_present>(FW_TIMED(kFinishPresent, on_finish_present));
    fw::frame_cap_shutdown();
    fw::unregister_depth_choice_events();
    fw::camera_search::shutdown();
    fw::mv_probe::shutdown();
    fw::ui_probe::shutdown();
    fw::fp_probe::shutdown();
    fw::ui_layer::shutdown();
    fw::shader_scan::shutdown();
    fw::hud_learn::shutdown();
    fw::output_effects::unregister_events();
    reshade::unregister_event<reshade::addon_event::reshade_reloaded_effects>(FW_TIMED(kOther, fw::on_reshade_reloaded_effects));
    reshade::unregister_event<reshade::addon_event::reshade_finish_effects>(FW_TIMED(kFeedEffects, fw::on_reshade_finish_effects));
    reshade::unregister_event<reshade::addon_event::reshade_present>(FW_TIMED(kReshadePresent, on_reshade_present));
    reshade::unregister_event<reshade::addon_event::destroy_swapchain>(FW_TIMED(kOther, on_destroy_swapchain));
    reshade::unregister_event<reshade::addon_event::init_swapchain>(FW_TIMED(kOther, on_init_swapchain));
}
}  // namespace

extern "C" {
__declspec(dllexport) const char* NAME = "XPAR";
__declspec(dllexport) const char* DESCRIPTION = "xPoiler's Asynchronous Reprojection: camera reprojection at the display's refresh rate, fed by DLSS or FSR data.";

__declspec(dllexport) bool AddonInit(HMODULE addon_module, HMODULE reshade_module) noexcept {
    if (!reshade::register_addon(addon_module, reshade_module)) {
        // ReShade does not always log why it refused: note what we can see in
        // %LOCALAPPDATA%\FrameWarp\addon-init.log so a failure to load can be diagnosed.
        wchar_t local[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) {
            const std::wstring dir = std::wstring(local) + L"\\FrameWarp";
            CreateDirectoryW(dir.c_str(), nullptr);
            FILE* f = nullptr;
            if (_wfopen_s(&f, (dir + L"\\addon-init.log").c_str(), L"a") == 0 && f) {
                wchar_t exe[MAX_PATH]{}, rs[MAX_PATH]{};
                GetModuleFileNameW(nullptr, exe, MAX_PATH);
                if (reshade_module) GetModuleFileNameW(reshade_module, rs, MAX_PATH);
                const auto reg = reshade_module ? GetProcAddress(reshade_module, "ReShadeRegisterAddon") : nullptr;
                using ImGuiTableFn = const void* (*)(std::uint32_t);
                const auto imgui = reshade_module ? reinterpret_cast<ImGuiTableFn>(GetProcAddress(reshade_module, "ReShadeGetImGuiFunctionTable")) : nullptr;
                std::fprintf(f, "FrameWarp " FW_VERSION " could not register with ReShade in %ls\n", exe);
                std::fprintf(f, "  ReShade module %p (%ls): ReShadeRegisterAddon %p, ImGui table for version %d: %p\n",
                             static_cast<void*>(reshade_module), rs, reinterpret_cast<void*>(reg), IMGUI_VERSION_NUM,
                             imgui ? imgui(IMGUI_VERSION_NUM) : nullptr);
                std::fclose(f);
            }
        }
        return false;
    }
    g_module = addon_module;
    // Inline hooks jump into this module; keep it loaded for the life of the process even when
    // ReShade unloads add-ons between device recreations.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&AddonInit), &pinned);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(addon_module, path, MAX_PATH);
    std::wstring dir = path;
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    g_presenter_path = dir + L"\\FrameWarp\\FrameWarpPresenter.exe";
    fw::install_fault_log(dir + L"\\FrameWarp\\logs");  // (faults recorded - see fault_log.cpp)
    // (E028, development: FW_GAME_COST=1 or ab in the game's environment - the add-on's cost on the game's threads, by category,
    // in FrameWarp\\logs\\game_cost*.csv; nothing changes without it - see game_cost.hpp)
    fw::game_cost::start(dir + L"\\FrameWarp\\logs", [](fw::game_cost::SettingsView& v) {
        const fw::Shared* sh = g_producer ? g_producer->shared() : nullptr;
        if (!sh) return;
        const fw::Settings& s = sh->settings;
        v = {1, s.enabled, s.show_original, s.dev_features_off, s.frame_cap, s.predict_camera, s.game_hud_layers, s.hud_learn,
             s.record_diagnostics, static_cast<std::uint32_t>(sh->overlay_open)};
    });
    CreateDirectoryW((dir + L"\\FrameWarp\\profiles").c_str(), nullptr);
    fw::hud_learn::set_profile(dir + L"\\FrameWarp\\profiles\\hud_point.txt", addon_build());
    if (!g_producer) {
        g_producer = std::make_unique<fw::Producer>();
        g_producer->log_line = [](const char* text) { fw::diag_log(reshade::log::level::info, text); };
    }
    fw::install_streamline_hooks(g_producer.get());
    fw::install_ngx_hooks(g_producer.get());
    fw::install_ffx_hooks(g_producer.get());
    fw::install_game_probes(g_producer->shared() ? &g_producer->shared()->hooks : nullptr);
    dock_panel_by_default();
    register_callbacks();
    return true;
}

__declspec(dllexport) void AddonUninit(HMODULE addon_module, HMODULE reshade_module) noexcept {
    unregister_callbacks();
    fw::game_cost::stop();
    // The producer (and hooks) stay alive: the module is pinned and hooks may still fire.
    reshade::unregister_addon(addon_module, reshade_module);
}
}
