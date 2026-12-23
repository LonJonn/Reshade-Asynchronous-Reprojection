// The S.T.A.L.K.E.R. 2 adapter's live side: see stalker2_view.hpp.
#include "addon/adapters/stalker2_view.hpp"
#include "addon/adapters/rtti.hpp"
#include "addon/adapters/stalker2_engine.hpp"
#include "addon/adapters/xray_input_capture.hpp"
#include "addon/adapters/xray_mouse.hpp"
#include "addon/diag.hpp"
#include "addon/frame_points.hpp"
#include <reshade.hpp>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fw::adapters::stalker2_view {
namespace {
using namespace stalker2;

using CalcSceneViewFn = void* (*)(void* self, void* family, void* location, void* rotation, void* viewport, void* drawer, int stereo);
using ProjectionDataFn = bool (*)(const void* self, void* viewport, void* data, int stereo);

std::int64_t qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
double milliseconds(std::int64_t ticks) {
    static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); }();
    return double(ticks) * 1e3 / f;
}
void say(reshade::log::level level, const char* format, ...) {
    char text[900];
    const int n = std::snprintf(text, sizeof text, "FrameWarp: S.T.A.L.K.E.R. 2 probe - ");
    va_list args;
    va_start(args, format);
    std::vsnprintf(text + n, sizeof text - n, format, args);
    va_end(args);
    diag_log(level, text);
}

// What one image's view was, and what it came from. Plain: filled under a fault guard.
constexpr int kNodes = 128, kHands = 4;
struct Node { const std::uint8_t *object, *type, *parent; std::uint32_t name; std::uint8_t first_person; bool primitive, skeletal, owner_only; float distance; };
struct Hand { std::uint32_t name = 0; int first_person = -1; Seen seen{}; };
struct Row {
    EngineView view;
    int stereo = 0;
    bool controller = false, camera = false, mouse = false;
    double control[3]{}, pov_location[3]{}, pov_rotation[3]{};
    float fov = 0, first_person_fov = 0, first_person_scale = 0;
    int first_person_used = -1;
    std::int64_t dx = 0, dy = 0, mouse_qpc = 0;  // all counts the game has taken so far, and when it took the last
    Hand hands[kHands];
    int hand_count = 0, node_count = 0;
};

struct Totals {
    std::uint64_t views = 0, unreadable = 0, no_controller = 0, camera_off = 0, faults = 0, cost = 0, longest = 0, presents = 0;
    double worst_camera = 0;
    std::uint64_t behind[6]{};
    double wait_ms = 0;
    std::uint64_t waits = 0;
};

struct Probe {
    Layout layout;
    const std::uint8_t* base = nullptr;
    void** table = nullptr;
    CalcSceneViewFn calc = nullptr;
    ProjectionDataFn projection = nullptr;
    // (the game's thread only)
    std::uint64_t seq = 0;
    LONG64 mouse_read = 0;
    std::int64_t dx = 0, dy = 0, mouse_qpc = 0;
    std::uint32_t pose_offset = 0;
    DWORD view_thread = 0;
    Node nodes[kNodes];
    int node_count = 0;
    // (under the mutex)
    std::mutex mutex;
    ViewCheck check;
    Totals totals;
    std::string views, cameras;
    std::vector<Node> listed;  // the player's components, once a second
    std::int64_t listed_qpc = 0;
    Row last;
    bool listed_new = false;
    std::atomic<bool> stopping{false}, faulted{false};
};
std::atomic<Probe*> g_probe{nullptr};  // (never freed: a game thread may still be inside when it stops)
std::atomic<bool> g_started{false}, g_running{false}, g_stopping{false};
std::atomic<std::uint64_t> g_presents{0};
constexpr std::size_t kBuffer = 8u << 20;

// (a view being made on this thread: how deep, and what GetProjectionData gave inside)
thread_local int tl_inside = 0;
thread_local bool tl_have = false;
alignas(16) thread_local std::uint8_t tl_data[kDataSize];

template <class T> T at(const void* object, std::uint32_t offset) { return load<T>(static_cast<const std::uint8_t*>(object) + offset); }
using Object = const std::uint8_t*;

bool is_a(Object object, Object type) {
    if (!object || !type) return false;
    Object c = at<Object>(object, kObjectClass);
    for (int i = 0; c && i < 32; ++i, c = at<Object>(c, kSuper)) if (c == type) return true;
    return false;
}

void walk(Probe& p, Object root, const EngineView& view) {
    const Layout& l = p.layout;
    const Object primitive = at<Object>(p.base, l.primitive_class), skeletal = at<Object>(p.base, l.skeletal_class);
    int waiting = 0;
    p.node_count = 0;
    auto add = [&](Object o, Object parent) {
        Node& n = p.nodes[p.node_count++];
        n = {o, at<Object>(o, kObjectClass), parent, at<std::uint32_t>(o, kObjectName), 0, is_a(o, primitive), is_a(o, skeletal), false, -1.0f};
        if (n.primitive) {
            n.first_person = at<std::uint8_t>(o, l.first_person_type);
            n.owner_only = (at<std::uint8_t>(o, l.only_owner_see.offset) & l.only_owner_see.mask) != 0;
        }
        if (p.pose_offset) {
            const Pose pose = at<Pose>(o, p.pose_offset);
            if (plausible(pose)) {
                const double d[3] = {pose.t[0] - view.origin[0], pose.t[1] - view.origin[1], pose.t[2] - view.origin[2]};
                n.distance = float(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            }
        }
    };
    add(root, nullptr);
    while (waiting < p.node_count) {
        const Object o = p.nodes[waiting++].object;
        const Object* children = at<const Object*>(o, l.attach_children);
        const int count = at<std::int32_t>(o, l.attach_children + 8);
        if (!children || count <= 0 || count > 256) continue;
        for (int i = 0; i < count && p.node_count < kNodes; ++i)
            if (children[i] && at<Object>(children[i], l.attach_parent) == o) add(children[i], o);
    }
}

struct Collect { Probe* p; const void* player; Row* row; };
void collect(void* arg) {
    auto& c = *static_cast<Collect*>(arg);
    Probe& p = *c.p;
    Row& r = *c.row;
    const Layout& l = p.layout;
    const Object controller = at<Object>(c.player, kPlayerController);
    if (!is_a(controller, at<Object>(p.base, l.player_controller_class))) return;
    r.controller = true;
    std::memcpy(r.control, controller + l.control_rotation, sizeof r.control);
    if (const Object manager = at<Object>(controller, l.camera_manager)) {
        const Object pov = manager + l.camera_cache + kCachePov;
        std::memcpy(r.pov_location, pov + kPovLocation, sizeof r.pov_location);
        std::memcpy(r.pov_rotation, pov + kPovRotation, sizeof r.pov_rotation);
        r.fov = at<float>(pov, kPovFov);
        r.first_person_fov = at<float>(pov, l.first_person_fov);
        r.first_person_scale = at<float>(pov, l.first_person_scale);
        r.first_person_used = (at<std::uint8_t>(pov, l.use_first_person.offset) & l.use_first_person.mask) != 0;
        r.camera = true;
    }
    const Object pawn = at<Object>(controller, l.pawn);
    const Object root = pawn ? at<Object>(pawn, l.root) : nullptr;
    if (!is_a(root, at<Object>(p.base, l.scene_class))) return;
    if (!p.pose_offset && !at<Object>(root, l.attach_parent)) p.pose_offset = find_pose_offset(root, 0x300, l.relative_location);
    walk(p, root, r.view);
    r.node_count = p.node_count;
    if (!p.pose_offset) return;
    // (the hands and the weapon: skeletal meshes within an arm's reach of the camera)
    for (int i = 0; i < p.node_count && r.hand_count < kHands; ++i) {
        const Node& n = p.nodes[i];
        if (!n.skeletal || n.distance < 0 || n.distance > 250) continue;
        r.hands[r.hand_count++] = {n.name, n.first_person, seen_from(r.view, at<Pose>(n.object, p.pose_offset))};
    }
}
// (no C++ objects in here: C2712)
bool guarded(void (*fn)(void*), void* arg) {
    __try {
        fn(arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void append(std::string& to, const char* format, ...) {
    char text[1600];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (n > 0 && to.size() + n < kBuffer) to.append(text, std::min<std::size_t>(n, sizeof text - 1));
}

void observe(Probe& p, const void* player, int stereo) {
    const std::int64_t begin = qpc();
    Row r;
    r.stereo = stereo;
    if (!read_view(tl_data, r.view)) {
        std::lock_guard lock(p.mutex);
        ++p.totals.unreadable;
        return;
    }
    const DWORD thread = GetCurrentThreadId();
    if (!p.view_thread) p.view_thread = thread;
    if (p.view_thread != thread) return;  // (all below is one thread's)
    r.view.seq = ++p.seq;
    r.view.qpc = begin;
    if (const fgmouse::Channel* ch = xray_mouse::channel()) {
        const LONG64 written = ch->written;
        LONG64 i = std::max(p.mouse_read, written - fgmouse::kRing + 64);
        for (; i < written; ++i) {
            const fgmouse::Event e = ch->events[i % fgmouse::kRing];
            p.dx += e.dx; p.dy += e.dy; p.mouse_qpc = e.qpc;
        }
        p.mouse_read = written;
        r.mouse = ch->state == fgmouse::kObserverWatching;
    }
    r.dx = p.dx; r.dy = p.dy; r.mouse_qpc = p.mouse_qpc;
    p.node_count = 0;
    Collect c{&p, player, &r};
    const bool fault = !guarded(&collect, &c);
    double off = 0;
    if (r.camera) {
        double forward[3];
        forward_of(r.pov_rotation, forward);
        off = angle_between(forward, r.view.forward);
    }
    std::lock_guard lock(p.mutex);
    Totals& t = p.totals;
    ++t.views;
    if (fault) { ++t.faults; p.faulted = true; return; }
    p.check.add(r.view);
    if (!r.controller) ++t.no_controller;
    if (r.camera) { t.worst_camera = std::max(t.worst_camera, off); if (off > 1e-4) ++t.camera_off; }
    if (milliseconds(begin - p.listed_qpc) > 1000) {
        p.listed.assign(p.nodes, p.nodes + r.node_count);
        p.listed_qpc = begin;
        p.listed_new = true;
    }
    p.last = r;
    const EngineView& v = r.view;
    append(p.views, "%llu,%lld,%d,%.9f,%.9f,%.9f,%.9f,%.9f,%.9f,%.3f,%.3f,%.3f,%.6f,%.6f,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%d,%d,%lld,%lld,%lld,%d",
           static_cast<unsigned long long>(v.seq), static_cast<long long>(v.qpc), r.stereo, v.forward[0], v.forward[1], v.forward[2], v.up[0], v.up[1], v.up[2],
           v.origin[0], v.origin[1], v.origin[2], v.p00, v.p11, r.controller, r.control[0], r.control[1], r.control[2], r.pov_rotation[0], r.pov_rotation[1],
           r.pov_rotation[2], r.pov_location[0], r.pov_location[1], r.pov_location[2], r.fov, r.first_person_fov, r.first_person_scale, r.first_person_used, r.mouse,
           static_cast<long long>(r.dx), static_cast<long long>(r.dy), static_cast<long long>(r.mouse_qpc), r.hand_count);
    for (const Hand& h : r.hands)
        append(p.views, ",%u,%d,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f", h.name, h.first_person, h.seen.at[0], h.seen.at[1], h.seen.at[2], h.seen.x[0],
               h.seen.x[1], h.seen.x[2], h.seen.z[0], h.seen.z[1], h.seen.z[2]);
    append(p.views, "\n");
    const auto took = static_cast<std::uint64_t>(qpc() - begin);
    t.cost += took;
    t.longest = std::max(t.longest, took);
}

bool hook_projection(const void* self, void* viewport, void* data, int stereo) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    const bool made = p->projection(self, viewport, data, stereo);
    if (tl_inside && made && data) {
        std::memcpy(tl_data, data, kDataSize);
        tl_have = true;
    }
    return made;
}
void* hook_calc(void* self, void* family, void* location, void* rotation, void* viewport, void* drawer, int stereo) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    if (!diag() || p->faulted.load(std::memory_order_relaxed) || p->stopping.load(std::memory_order_relaxed))
        return p->calc(self, family, location, rotation, viewport, drawer, stereo);
    ++tl_inside;
    tl_have = false;
    void* const view = p->calc(self, family, location, rotation, viewport, drawer, stereo);
    --tl_inside;
    if (view && tl_have) observe(*p, self, stereo);
    return view;
}

bool patch(void** entry, void* to) {
    DWORD protect = 0;
    if (!VirtualProtect(entry, sizeof(void*), PAGE_READWRITE, &protect)) return false;
    InterlockedExchangePointer(entry, to);
    VirtualProtect(entry, sizeof(void*), protect, &protect);
    return true;
}
// (only an entry still ours is put back: another tool may have hooked it since)
void unhook(Probe& p) {
    if (!p.table) return;
    if (p.table[kSlotCalcSceneView] == reinterpret_cast<void*>(&hook_calc)) patch(&p.table[kSlotCalcSceneView], reinterpret_cast<void*>(p.calc));
    if (p.table[kSlotProjectionData] == reinterpret_cast<void*>(&hook_projection)) patch(&p.table[kSlotProjectionData], reinterpret_cast<void*>(p.projection));
}

// Through the kernel, for the probe's own thread: an object gone is an error, never a fault.
template <class T> bool peek(const void* address, T& out) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, &out, sizeof out, &got) && got == sizeof out;
}

// The engine's names: blocks of {2-byte header, text}, the first of which starts with "None" and "ByteProperty". Its table is found in the
// exe's data by that.
class Names {
public:
    bool find(HMODULE exe) {
        const rtti::Range data = rtti::section(exe, ".data");
        if (!data.begin) return false;
        std::vector<std::uint8_t> page(1u << 20);
        for (const std::uint8_t* from = data.begin; from < data.end; from += page.size() - 16) {
            SIZE_T got = 0;
            const std::size_t want = std::min<std::size_t>(page.size(), data.end - from);
            if (!ReadProcessMemory(GetCurrentProcess(), from, page.data(), want, &got)) continue;
            // (a lock, the newest block's number, the bytes used in it, the blocks)
            for (std::size_t i = (8 - reinterpret_cast<std::uintptr_t>(from) % 8) % 8; i + 16 <= got; i += 8) {
                const auto block = load<std::uint32_t>(&page[i]), used = load<std::uint32_t>(&page[i + 4]);
                const auto first = load<std::uint64_t>(&page[i + 8]);
                if (!block || block >= 8192 || !used || used > 0x20000 || first < 0x10000 || first >> 47) continue;
                char text[20];
                if (!peek(reinterpret_cast<const void*>(first), text)) continue;
                if (load<std::uint16_t>(reinterpret_cast<std::uint8_t*>(text)) >> 6 == 4 && !std::memcmp(text + 2, "None", 4) && !std::memcmp(text + 8, "ByteProperty", 12)) {
                    blocks_ = from + i + 8;
                    return true;
                }
            }
        }
        return false;
    }
    std::string text(std::uint32_t id) const {
        const std::uint8_t* block = nullptr;
        char raw[2 + 80]{};
        if (!blocks_ || !peek(blocks_ + (id >> 16) * 8, block) || !block) return "#" + std::to_string(id);
        SIZE_T got = 0;
        ReadProcessMemory(GetCurrentProcess(), block + (id & 0xFFFF) * 2, raw, sizeof raw, &got);
        const auto header = load<std::uint16_t>(reinterpret_cast<std::uint8_t*>(raw));
        if (got < 3 || header & 1) return "#" + std::to_string(id);
        return std::string(raw + 2, std::min<std::size_t>(header >> 6, 80));
    }
    std::string of(const void* object) const {
        std::uint32_t id = 0;
        return object && peek(static_cast<const std::uint8_t*>(object) + kObjectName, id) ? text(id) : "?";
    }
    explicit operator bool() const { return blocks_ != nullptr; }

private:
    const std::uint8_t* blocks_ = nullptr;
};

void on_point(frame_points::Point point, std::uint32_t frame, const Camera* camera);

std::wstring logs_directory() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&on_point), &self);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(self, path, MAX_PATH);
    const std::wstring dir = path;
    return dir.substr(0, dir.find_last_of(L"\\/")) + L"\\FrameWarp\\logs\\";
}

const char* hook(Probe& p, std::string& why) {
    const HMODULE exe = GetModuleHandleW(nullptr);
    const rtti::Range text = rtti::section(exe, ".text"), rdata = rtti::section(exe, ".rdata");
    const auto base = reinterpret_cast<const std::uint8_t*>(exe);
    if (!text.begin || !rdata.begin) return "the exe's sections are not the ones known";
    const Image image{base, reinterpret_cast<std::uint64_t>(base), static_cast<std::uint32_t>(text.begin - base), static_cast<std::uint32_t>(text.end - text.begin),
                      static_cast<std::uint32_t>(rdata.begin - base), static_cast<std::uint32_t>(rdata.end - rdata.begin)};
    why = find_engine(image, p.layout);
    if (!why.empty()) return why.c_str();
    p.base = base;
    // (the class table is as assumed: a skeletal mesh component is a primitive component is a scene component)
    Object skeletal = nullptr, primitive = nullptr, scene = nullptr, up = nullptr;
    if (!peek(base + p.layout.skeletal_class, skeletal) || !peek(base + p.layout.primitive_class, primitive) || !peek(base + p.layout.scene_class, scene) ||
        !skeletal || !primitive || !scene || !peek(primitive + kSuper, up) || up != scene)
        return "the engine's classes are not laid out as known";
    int steps = 0;
    for (up = skeletal; up && up != primitive && steps < 16; ++steps) if (!peek(Object(up) + kSuper, up)) up = nullptr;
    if (up != primitive) return "the engine's classes are not laid out as known";
    p.table = reinterpret_cast<void**>(const_cast<std::uint8_t*>(base + p.layout.vtable));
    p.calc = reinterpret_cast<CalcSceneViewFn>(p.table[kSlotCalcSceneView]);
    p.projection = reinterpret_cast<ProjectionDataFn>(p.table[kSlotProjectionData]);
    g_probe.store(&p, std::memory_order_release);  // (before the first call can come through)
    if (!patch(&p.table[kSlotProjectionData], reinterpret_cast<void*>(&hook_projection)) || !patch(&p.table[kSlotCalcSceneView], reinterpret_cast<void*>(&hook_calc))) {
        unhook(p);
        return "the engine's function table could not be written";
    }
    return nullptr;
}

const char* smoothing_text(const Probe& p) {
    Object type = nullptr, defaults = nullptr, of = nullptr;
    std::uint8_t byte = 0;
    if (!peek(p.base + p.layout.input_settings_class, type) || !type || !peek(type + kDefaultObject, defaults) || !defaults ||
        !peek(defaults + kObjectClass, of) || of != type || !peek(defaults + p.layout.mouse_smoothing.offset, byte))
        return "unknown";
    return byte & p.layout.mouse_smoothing.mask ? "ON" : "off";
}

void run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const std::int64_t began = qpc();
    auto* probe = new Probe;
    Probe& p = *probe;
    std::string why;
    if (const char* error = hook(p, why)) {
        say(reshade::log::level::warning, "not used, nothing hooked: %s", error);
        return;
    }
    const Layout& l = p.layout;
    say(reshade::log::level::info, "engine found by name in %.0f ms, the view functions observed (table exe+0x%x, CalcSceneView +0x%x, GetProjectionData +0x%x; aim +0x%x, "
        "pawn +0x%x, camera manager +0x%x, cache +0x%x, first-person type +0x%x). Unreal's own mouse smoothing setting: %s", milliseconds(qpc() - began), l.vtable,
        l.calc_scene_view, l.projection_data, l.control_rotation, l.pawn, l.camera_manager, l.camera_cache, l.first_person_type, smoothing_text(p));
    const std::wstring dir = logs_directory();
    CreateDirectoryW(dir.c_str(), nullptr);
    FILE *views = nullptr, *cameras = nullptr, *components = nullptr;
    for (const wchar_t* name : {L"stalker2_view.csv", L"stalker2_cameras.csv", L"stalker2_components.txt"}) {
        CreateDirectoryW((dir + L"previous").c_str(), nullptr);
        MoveFileExW((dir + name).c_str(), (dir + L"previous\\" + name).c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    _wfopen_s(&views, (dir + L"stalker2_view.csv").c_str(), L"wb");
    _wfopen_s(&cameras, (dir + L"stalker2_cameras.csv").c_str(), L"wb");
    _wfopen_s(&components, (dir + L"stalker2_components.txt").c_str(), L"wb");
    if (views) {
        std::fprintf(views, "seq,qpc,stereo,fx,fy,fz,ux,uy,uz,x,y,z,p00,p11,controller,aim_pitch,aim_yaw,aim_roll,cam_pitch,cam_yaw,cam_roll,cam_x,cam_y,cam_z,fov,fp_fov,"
                            "fp_scale,fp_used,mouse,dx,dy,mouse_qpc,hands");
        for (int i = 0; i < kHands; ++i) std::fprintf(views, ",h%d_name,h%d_fp,h%d_right,h%d_up,h%d_fwd,h%d_xr,h%d_xu,h%d_xf,h%d_zr,h%d_zu,h%d_zf", i, i, i, i, i, i, i, i, i, i, i);
        std::fprintf(views, "\n");
    }
    if (cameras) std::fprintf(cameras, "frame,qpc,seq,behind,off_rad,made_qpc,verdict,fx,fy,fz,ux,uy,uz\n");
    Names names;
    const bool named = names.find(GetModuleHandleW(nullptr));
    if (!named) say(reshade::log::level::warning, "the engine's name table was not found: components are listed by number");

    std::string said_list, buffer;
    std::vector<Node> listed;
    Health::State said = Health::kProbation;
    std::int64_t said_at = qpc();
    std::uint64_t said_presents = g_presents.load();
    bool said_fault = false;
    while (!g_stopping.load()) {
        Sleep(200);
        bool fresh = false;
        Row last;
        Totals t;
        Health::State state;
        std::uint64_t agreed, disagreed;
        auto write = [&](std::string& from, FILE* to) {
            { std::lock_guard lock(p.mutex); buffer.clear(); buffer.swap(from); }
            if (to && !buffer.empty()) std::fwrite(buffer.data(), 1, buffer.size(), to);
        };
        write(p.views, views);
        write(p.cameras, cameras);
        {
            std::lock_guard lock(p.mutex);
            t = p.totals;
            state = p.check.state();
            agreed = p.check.agreed();
            disagreed = p.check.disagreed();
            last = p.last;
            if (p.listed_new) { listed = p.listed; p.listed_new = false; fresh = true; }
        }
        if (p.faulted && !said_fault) {
            said_fault = true;
            say(reshade::log::level::warning, "a read of the engine faulted: observing ended for this run, the game carries on untouched");
        }
        if (state != said) {
            said = state;
            say(state == Health::kHealthy ? reshade::log::level::info : reshade::log::level::warning, "the engine's view %s Streamline's camera (%llu turning frames agreed, %llu did not)",
                state == Health::kHealthy ? "is confirmed by" : "is NOT", static_cast<unsigned long long>(agreed), static_cast<unsigned long long>(disagreed));
        }
        if (fresh && !listed.empty()) {
            std::string list, brief;
            for (const Node& n : listed) {
                int depth = 0;
                for (const std::uint8_t* up = n.parent; up && depth < 16; ++depth) {
                    const auto it = std::find_if(listed.begin(), listed.end(), [&](const Node& o) { return o.object == up; });
                    up = it != listed.end() ? it->parent : nullptr;
                }
                const std::string name = names.text(n.name), type = names.of(n.type);
                char line[256];
                std::snprintf(line, sizeof line, "%*s%s (%s) #%u%s%s\n", depth * 2, "", name.c_str(), type.c_str(), n.name,
                              n.primitive ? n.first_person == 0 ? "" : n.first_person == 1 ? " FIRST-PERSON" : " first-person type 2+" : "", n.owner_only ? " only-owner-sees" : "");
                list += line;
                if (n.skeletal && n.distance >= 0 && n.distance < 250) {
                    std::snprintf(line, sizeof line, "%s%s%s %.0f cm", brief.empty() ? "" : ", ", name.c_str(), n.first_person == 1 ? " [first-person]" : "", n.distance);
                    brief += line;
                }
            }
            if (list != said_list) {
                said_list = list;
                if (components) { std::fprintf(components, "== view %llu, qpc %lld\n%s", static_cast<unsigned long long>(last.view.seq), static_cast<long long>(last.view.qpc), list.c_str()); std::fflush(components); }
                say(reshade::log::level::info, "%zu components on the player; meshes near the camera: %.500s", listed.size(), brief.empty() ? "none" : brief.c_str());
            }
        }
        const std::int64_t now = qpc();
        if (milliseconds(now - said_at) < 10000 || !diag()) continue;
        const std::uint64_t presents = g_presents.load();
        const fgmouse::Channel* ch = xray_mouse::channel();
        const double n = std::max<double>(1, double(t.views));
        say(reshade::log::level::info, "%llu views for %llu presents in %.0f s; view %s; Streamline agreed %llu, not %llu; it comes %.1f ms later (views behind 0-5+: %llu %llu %llu "
            "%llu %llu %llu); no controller %llu, unreadable %llu; the engine's camera cache off on %llu (worst %.5f rad); first-person fov %.1f scale %.2f used %d; mouse %s "
            "the view's thread; pose +0x%x; %.1f us each, longest %.0f", static_cast<unsigned long long>(t.views), static_cast<unsigned long long>(presents - said_presents),
            milliseconds(now - said_at) / 1000, health_name(state), static_cast<unsigned long long>(agreed), static_cast<unsigned long long>(disagreed),
            t.waits ? t.wait_ms / double(t.waits) : 0.0, static_cast<unsigned long long>(t.behind[0]), static_cast<unsigned long long>(t.behind[1]),
            static_cast<unsigned long long>(t.behind[2]), static_cast<unsigned long long>(t.behind[3]), static_cast<unsigned long long>(t.behind[4]),
            static_cast<unsigned long long>(t.behind[5]), static_cast<unsigned long long>(t.no_controller), static_cast<unsigned long long>(t.unreadable),
            static_cast<unsigned long long>(t.camera_off), t.worst_camera, last.first_person_fov, last.first_person_scale, last.first_person_used,
            !ch || !ch->thread_id ? "not observed on" : static_cast<DWORD>(ch->thread_id) == p.view_thread ? "taken on" : "taken off", p.pose_offset,
            milliseconds(static_cast<std::int64_t>(t.cost)) * 1000 / n, milliseconds(static_cast<std::int64_t>(t.longest)) * 1000);
        {
            // (each line's own ten seconds; the trust's counts are the run's)
            std::lock_guard lock(p.mutex);
            p.totals = {};
        }
        said_at = now;
        said_presents = presents;
        for (FILE* f : {views, cameras}) if (f) std::fflush(f);
    }
    p.stopping = true;
    unhook(p);
    for (FILE* f : {views, cameras, components}) if (f) std::fclose(f);
}

void on_point(frame_points::Point point, std::uint32_t frame, const Camera* camera) {
    if (point == frame_points::kReShadePresent) {
        // (not before the game shows frames: its classes are registered by then)
        if (g_presents.fetch_add(1, std::memory_order_relaxed) < 300 || !diag() || g_started.exchange(true)) return;
        g_running = true;
        std::thread([] { run(); g_running = false; }).detach();
        return;
    }
    if (point != frame_points::kConstants || !camera || !diag()) return;
    Probe* p = g_probe.load(std::memory_order_acquire);
    if (!p || p->stopping || p->faulted) return;
    const std::int64_t now = qpc();
    std::lock_guard lock(p->mutex);
    const ViewCheck::Match m = p->check.camera(*camera);
    if (m.seq && m.verdict == Verdict::kConfirmed) {
        ++p->totals.behind[std::min(m.behind, 5)];
        p->totals.wait_ms += milliseconds(now - m.made);
        ++p->totals.waits;
    }
    append(p->cameras, "%u,%lld,%llu,%d,%.7f,%lld,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f\n", frame, static_cast<long long>(now), static_cast<unsigned long long>(m.seq), m.behind,
           m.off, static_cast<long long>(m.made), static_cast<int>(m.verdict), camera->fwd[0], camera->fwd[1], camera->fwd[2], camera->up[0], camera->up[1], camera->up[2]);
}

}  // namespace

const char* install_mouse() {
    xray_capture::g_binding.store(nullptr, std::memory_order_release);  // (before the observer starts: DirectInput stays unhooked)
    return xray_mouse::install();
}

const char* install_input_feed() { return "not built for S.T.A.L.K.E.R. 2 yet: the hands and weapon would not turn with the view"; }

void start() {
    char value[8]{};
    size_t size = sizeof value;
    if (reshade::get_config_value(nullptr, "FrameWarp", "Stalker2Probe", value, &size) && value[0] == '0') return;
    g_stopping = false;
    frame_points::g_observer.store(&on_point);
}

void stop() {
    frame_points::g_observer.store(nullptr);
    g_stopping = true;
    if (Probe* p = g_probe.load()) { p->stopping = true; unhook(*p); }
    // (never joined: this can run while the process ends, when the thread cannot)
    for (int i = 0; i < 50 && g_running; ++i) Sleep(10);
}

}  // namespace fw::adapters::stalker2_view
