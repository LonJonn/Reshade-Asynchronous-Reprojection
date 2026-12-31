#pragma once
#include "presenter/camera/pose.hpp"
#include "presenter/camera/shown_camera.hpp"
#include "presenter/camera/camera_update.hpp"
#include "presenter/camera/camera_estimator.hpp"
#include "presenter/detect/motion_search.hpp"
#include "presenter/pacing/frame_clock.hpp"
#include "presenter/input/mouse_clock.hpp"
#include "presenter/input/frame_times.hpp"
#include "presenter/input/mouse_lead.hpp"
#include "presenter/camera/camera_search.hpp"
#include "presenter/camera/direct_camera_gate.hpp"
#include "presenter/render/renderer.hpp"
#include "presenter/latewarp/latewarp_state.hpp"
#include "presenter/latewarp/nvidia_hybrid.hpp"
#include "presenter/latewarp/nvidia_presenter.hpp"
#include "presenter/render/output_effects.hpp"
#include "presenter/app/memory_guard.hpp"
#include "presenter/input/mouse_arbiter.hpp"
#include "shared/camera_check.hpp"
#include "shared/game_input.hpp"
#include "shared/input_feed.hpp"
#include "shared/test_bench.hpp"
#include <shellapi.h>
#include <compressapi.h>
#include <winternl.h>  // NTSTATUS for d3dkmthk.h
#include <d3dkmthk.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <Xinput.h>
#include <wrl/client.h>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <mutex>
#include <deque>
#include <cstring>
#include <share.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace fw::presenter {

extern std::int64_t g_qpc_frequency;
extern char g_gpu_priority[32];
double seconds(std::int64_t qpc);
double now_seconds();

struct App {
    DWORD pid = 0;
    std::atomic<bool> start_failed{false};
    HANDLE game_process = nullptr;
    HANDLE mapping = nullptr;
    Shared* shared = nullptr;
    HWND overlay = nullptr;
    HWND game = nullptr;
    std::atomic<bool> running{true};
    std::atomic<bool> visible{false};     // game window in front and reprojection enabled
    std::atomic<bool> has_frames{false};  // presenter has something valid to show
    std::atomic<bool> overlay_hid{false};  // the overlay was hidden: the picture it holds, and the frame it is of, are not to be shown again
    std::atomic<std::uint32_t> client_w{0}, client_h{0};
    // The refresh rate of the display the game is on, from its current mode (0: not known); read by the window
    // thread (see follow_game_window), used by the render thread's vblank clock.
    std::atomic<double> display_mode_hz{0.0};
    HMONITOR display_monitor = nullptr;
    double display_checked = 0;
    PoseModel model;
    std::filesystem::path base_dir, profile_path;
    int hands_bin = -1;           // (the hands' layer of depth, learned in this game: load_hands)
    bool hands_inverted = false;  // ...with the depth reversed
    std::filesystem::path data_dir;  // logs, calibration, captures: base_dir, or %LOCALAPPDATA%\LARR\<game folder> when that is read-only
    FILE* log = nullptr;
    // Analysis logs (all times are raw QPC ticks, same clock in both processes).
    FILE* csv_events = nullptr;   // game-side timeline
    FILE* csv_mouse = nullptr;    // raw input
    FILE* csv_stick = nullptr;    // controller right stick (on change)
    FILE* csv_hooks = nullptr;    // the add-on's call counters (Streamline, NGX, FSR, frame generation), cumulative, once a second
    FILE* csv_upscaler = nullptr; // what the game hands its upscaler (DLSS / FSR inputs: sizes, formats, motion vector scale, jitter), once a second
    std::atomic<bool> controller{false};  // an XInput controller is connected and read
    FILE* csv_motion = nullptr;   // per game frame: agreement of the motion vectors with depth + camera
    FILE* csv_sources = nullptr;  // ingested frames + camera
    FILE* csv_outputs = nullptr;  // presented frames + applied warp
    FILE* csv_probe = nullptr;    // per probed game frame: HUD learning's numbers (hud_learn_rules.hpp; replayed by hud_learn_tests)
    FILE* csv_watch = nullptr;    // per game image judged: what LARR's own picture had wrong (detect/picture_judge.hpp, E149)
    std::int64_t events_read = 0;
    bool mark_was_down = false, dump_was_down = false, record_was_down = false;
};
extern App& g_app;

void logf(const char* format, ...);

// Development (dev key TestBench=1 -> FW_TESTBENCH; src/shared/test_bench.hpp; the test game is not in this repository): every refresh handed to the LARR
// test game's scorer - the picture presented (a copy of the back buffer into a ring of shared textures, made in finish_frame) and
// what it was drawn from. Off: nothing of it runs.
struct BenchDoor {
    bool on = false;
    HANDLE mapping = nullptr;
    bench::Header* h = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> tex[bench::kSlots];
    HANDLE tex_handle[bench::kSlots]{};
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE fence_handle = nullptr;
    UINT64 value = 0;
    std::uint32_t w = 0, hgt = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12Device* device = nullptr;
    int next_slot = 0;
    std::int64_t written = 0;
    struct FrameQpc { std::uint64_t frame; std::int64_t qpc; };
    FrameQpc frames[64]{};
    int frame_pos = 0;

    void note_frame(std::uint64_t frame, std::int64_t qpc_present) {
        if (!on) return;
        frames[frame_pos] = {frame, qpc_present};
        frame_pos = (frame_pos + 1) % 64;
    }
    std::int64_t frame_qpc(std::uint64_t frame) const {
        for (const auto& f : frames) if (f.frame == frame && f.qpc) return f.qpc;
        return 0;
    }
    bool ensure(DWORD pid, Renderer& r) {
        if (!h) {
            const std::wstring name = L"Local\\LARR_Bench_" + std::to_wstring(pid);
            mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(bench::Header), name.c_str());
            if (!mapping) { on = false; return false; }
            h = static_cast<bench::Header*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(bench::Header)));
            if (!h) { on = false; return false; }
            std::memset(h, 0, sizeof(bench::Header));
            h->magic = bench::kMagic; h->version = bench::kVersion;
            logf("test bench: refreshes handed to the test game's scorer (%ls)", name.c_str());
        }
        if (!r.device() || !r.width() || !r.height()) return false;
        const DXGI_FORMAT f = r.swap_format();
        if (tex[0] && r.width() == w && r.height() == hgt && f == format && r.device() == device) return true;
        device = r.device(); w = r.width(); hgt = r.height(); format = f;
        for (int i = 0; i < bench::kSlots; ++i) {
            tex[i].Reset();
            if (tex_handle[i]) { CloseHandle(tex_handle[i]); tex_handle[i] = nullptr; }
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = hgt; d.DepthOrArraySize = 1; d.MipLevels = 1;
            d.Format = f; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;  // (or a Direct3D 11 game cannot open it)
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tex[i]))) ||
                FAILED(device->CreateSharedHandle(tex[i].Get(), nullptr, GENERIC_ALL,
                                                  (L"Local\\LARR_Bench_" + std::to_wstring(pid) + L"_tex" + std::to_wstring(i)).c_str(), &tex_handle[i]))) {
                logf("test bench: shared texture %d failed", i);
                tex[0].Reset();
                return false;
            }
        }
        if (!fence) {
            if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence))) ||
                FAILED(device->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, (L"Local\\LARR_Bench_" + std::to_wstring(pid) + L"_fence").c_str(), &fence_handle))) {
                logf("test bench: shared fence failed");
                tex[0].Reset();
                return false;
            }
        }
        for (auto& b : h->slot_busy) b = 0;
        h->width = w; h->height = hgt; h->format = std::uint32_t(f);
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&h->generation));
        logf("test bench: %ux%u, format %u", w, hgt, unsigned(f));
        return true;
    }
    // A free slot for this refresh's picture, the renderer's copy armed (-1: none free - the scorer is behind or not there).
    int arm(DWORD pid, Renderer& r) {
        if (!on || !ensure(pid, r)) return -1;
        for (int k = 0; k < bench::kSlots; ++k) {
            const int s = (next_slot + k) % bench::kSlots;
            if (h->slot_busy[s] == 0) {
                h->slot_busy[s] = 1;
                next_slot = (s + 1) % bench::kSlots;
                r.set_bench_copy(tex[s].Get(), fence.Get(), ++value);
                return s;
            }
        }
        return -1;
    }
    void publish(bench::Refresh e) {
        if (!on || !h) return;
        ++written;
        e.serial = std::uint64_t(written);
        h->ring[(written - 1) % bench::kRing] = e;
        MemoryBarrier();
        h->written = written;
    }
};
extern BenchDoor g_bench;
extern std::atomic<bool> g_bench_input_owned;
bool game_in_foreground();  // (the game's window is the foreground window - with the foreground mouse thread)

// Sequence recording (development, Ctrl+Shift+F8 with "Record detailed diagnostics" ticked): every game frame the presenter
// takes in - its picture shrunk to about 1080 lines, depth, motion vectors, the HUD layer's coverage - and per frame the
// camera and what the presenter decided (frames.txt), for a replay tool outside this repository: the pipeline run over the whole clip as in
// the game, each frame's warp scored against the game's next real frame. The render thread only queues the GPU's copies
// (Renderer::record_frame); a collector thread at a low priority takes them into memory as they finish - nothing is
// written while the game runs the clip (compressing and writing alongside, at the presenter's high priority, took the
// game's CPU: Armored Core VI at 9 fps) - and once the clip ends, writes them out at the lowest priority, uncompressed
// (XPRESS saved 17%), to %LOCALAPPDATA%\LARR\recordings\<game exe>\seq_N. A clip ends when the key is pressed
// again, after kRecMaxSeconds, or when kRecMaxBytes are held (~27 MB a frame: ~4 s at 50 fps).
struct SequenceRecorder {
    static constexpr double kRecMaxSeconds = 10.0;
    static constexpr std::size_t kRecMaxBytes = std::size_t(6) << 30;
    std::atomic<bool> active{false};      // frames being recorded
    std::atomic<bool> collecting{false};  // the collector still takes frames from the renderer
    std::atomic<bool> busy{false};        // a clip being collected or written
    std::filesystem::path dir;
    double started = 0;
    std::atomic<std::uint64_t> dropped{0};
    std::mutex mu;
    std::map<std::uint64_t, std::string> lines;  // per game frame: its frames.txt line, until the frame comes back
    std::string header;

    void note(std::uint64_t frame, std::string line) {
        std::lock_guard<std::mutex> lock(mu);
        lines[frame] = std::move(line);
    }
    void start(Renderer& renderer, const std::filesystem::path& root, const std::string& settings_line) {
        std::error_code ec;
        std::filesystem::create_directories(root, ec);
        int n = 0;
        for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
            const std::wstring name = e.path().filename().wstring();
            if (name.rfind(L"seq_", 0) == 0) n = std::max(n, _wtoi(name.c_str() + 4));
        }
        dir = root / (L"seq_" + std::to_wstring(n + 1));
        header = settings_line;
        dropped = 0;
        {
            std::lock_guard<std::mutex> lock(mu);
            lines.clear();
        }
        started = now_seconds();
        busy = true; collecting = true; active = true;
        std::thread([this, &renderer]() { run(renderer); }).detach();
    }
    void run(Renderer& renderer) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        std::vector<std::pair<std::string, RecordedFrame>> clip;
        std::size_t bytes = 0;
        for (;;) {
            RecordedFrame f;
            if (renderer.take_recorded(f)) {
                std::string line;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    const auto it = lines.find(f.tag);
                    if (it != lines.end()) { line = std::move(it->second); lines.erase(lines.begin(), std::next(it)); }
                }
                if (line.empty()) continue;
                bytes += f.colour.size() + f.depth.size() + f.motion.size() + f.ui.size();
                clip.emplace_back(std::move(line), std::move(f));
                if (bytes > kRecMaxBytes) active = false;
                continue;
            }
            if (!active && !renderer.recording_in_flight()) break;
            Sleep(1);
        }
        collecting = false;
        const double secs = now_seconds() - started;
        // Written out once the clip is over, in Windows' background mode: the lowest CPU, disk and memory priority. (At the
        // lowest CPU priority alone the 6 GB going to the game's own SSD still took Armored Core VI from 30 to 16-18 fps for
        // ~15 s: its own reads waited, and the file cache filled with the clip pushed the game's data out.)
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        FILE* index = nullptr;
        if (_wfopen_s(&index, (dir / L"frames.txt").c_str(), L"w") == 0 && index) {
            std::fprintf(index, "%s", header.c_str());
            for (std::size_t i = 0; i < clip.size(); ++i) std::fprintf(index, "index %zu %s\n", i, clip[i].first.c_str());
            std::fclose(index);
        }
        std::uint64_t written = 0;
        for (std::size_t i = 0; i < clip.size(); ++i) {
            const RecordedFrame& f = clip[i].second;
            FILE* out = nullptr;
            if (_wfopen_s(&out, (dir / (L"frame_" + std::to_wstring(i) + L".bin")).c_str(), L"wb") == 0 && out) {
                // header: "FWRF", version 1, tag (2 words), cw, ch, dw, dh, then per block (colour, depth, motion, coverage) its
                // size twice (stored as it is), then the blocks
                const std::uint32_t head[8] = {0x46525746u, 1u, std::uint32_t(f.tag), std::uint32_t(f.tag >> 32), f.cw, f.ch, f.dw, f.dh};
                const std::vector<std::uint8_t>* blocks[4] = {&f.colour, &f.depth, &f.motion, &f.ui};
                std::uint64_t sizes[8];
                for (int k = 0; k < 4; ++k) sizes[k * 2] = sizes[k * 2 + 1] = blocks[k]->size();
                std::fwrite(head, sizeof(head), 1, out);
                std::fwrite(sizes, sizeof(sizes), 1, out);
                for (int k = 0; k < 4; ++k) if (!blocks[k]->empty()) std::fwrite(blocks[k]->data(), 1, blocks[k]->size(), out);
                std::fclose(out);
                written += sizeof(head) + sizeof(sizes) + sizes[0] + sizes[2] + sizes[4] + sizes[6];
            }
            clip[i].second = RecordedFrame{};  // (its memory back as soon as it is written)
        }
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        logf("sequence recording written: %zu frames over %.1f s (%llu not recorded: slots full - the clip has gaps there), %.2f GB in %.0f s: %ls",
             clip.size(), secs, static_cast<unsigned long long>(dropped.load()), double(written) / 1e9, now_seconds() - started - secs, dir.c_str());
        busy = false;
    }
};
extern SequenceRecorder& g_rec;

// Files (the log and the recordings) are written by a background thread. A disk write can take several
// ms (a slow or busy drive, antivirus), and the refresh loop must never wait for one: written in place, a
// full 64 KB recording buffer went to disk on the refresh thread about once a second and cost a refresh
// each time. Text is handed over here and written out a few times a second.
class FileWriter {
public:
    void write(FILE* f, const char* text, std::size_t n) {
        if (!f || !n) return;
        std::lock_guard lock(mutex_);
        for (auto& p : pending_) if (p.first == f) { p.second.append(text, n); return; }
        pending_.emplace_back(f, std::string(text, n));
    }
    void vprintf(FILE* f, const char* format, va_list args) {
        char buffer[1024];
        const int n = std::vsnprintf(buffer, sizeof(buffer), format, args);
        if (n > 0) write(f, buffer, std::min<std::size_t>(std::size_t(n), sizeof(buffer) - 1));
    }
    // A whole small file to (re)write (the camera profile); the newest text for a path wins.
    void replace(const std::filesystem::path& path, std::string text) {
        std::lock_guard lock(mutex_);
        for (auto& r : replace_) if (r.first == path) { r.second = std::move(text); return; }
        replace_.emplace_back(path, std::move(text));
    }
    // Writes everything handed over so far, on the calling thread (exit, device loss).
    void flush_now() {
        std::lock_guard io(io_mutex_);
        std::vector<std::pair<FILE*, std::string>> batch;
        std::vector<std::pair<std::filesystem::path, std::string>> files;
        { std::lock_guard lock(mutex_); batch.swap(pending_); files.swap(replace_); }
        for (auto& [f, text] : batch) { std::fwrite(text.data(), 1, text.size(), f); std::fflush(f); }
        for (auto& [path, text] : files) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::binary);
            out << text;
        }
    }
    void start() {
        if (thread_.joinable()) return;
        thread_ = std::thread([this] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (;;) {
                {
                    std::unique_lock lock(stop_mutex_);
                    if (wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stop_; })) return;
                }
                flush_now();
            }
        });
    }
    void stop() {
        if (!thread_.joinable()) return;
        { std::lock_guard lock(stop_mutex_); stop_ = true; }
        wake_.notify_one();
        thread_.join();
        flush_now();
    }
private:
    std::mutex mutex_, io_mutex_, stop_mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::vector<std::pair<FILE*, std::string>> pending_;
    std::vector<std::pair<std::filesystem::path, std::string>> replace_;
    std::thread thread_;
};
extern FileWriter& g_files;

void wr(FILE* f, const char* format, ...);
bool diag();
FILE* rec(FILE* f);
void record_hooks(const Shared& sh, double now);
void record_timeline(Shared& sh, const Settings& settings);
void set_status(const char* format, ...);
void save_profile();
void save_hands(int bin, bool inverted);
float load_lead();
void save_lead(float ms);
CameraBasis to_basis(const Camera& c);
void sleep_until(std::int64_t target, bool precise = true);

}  // namespace fw::presenter
