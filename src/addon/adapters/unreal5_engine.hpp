#pragma once
// Unreal Engine 5 for an adapter: finding the engine in a game's exe, as pure functions over its loaded image, and reading its view and its
// components' places (tests/stalker2_engine_tests.cpp runs them on a made-up image, and on the real exe when given its path). The live side
// is unreal5_view.cpp. What differs between games and builds comes in a Description (S.T.A.L.K.E.R. 2's: stalker2_build.hpp).
//
// Unreal registers every class and property by name, and the exe keeps those tables:
// - a class: `lea rdx, L"<name>"; lea r8, <where its UClass pointer is kept>` at each place that may register it;
// - a property: a constant record {name, notify name, flags, kind, object flags, setter, getter, count, offset}, a bool's with a small
//   function `or byte [rcx+offset], mask` instead of the offset.
// So offsets are looked up by name, not written down. Seven functions are told by their first bytes, each required exactly once; the function
// table is read from the constructor of the game's ULocalPlayer class, and must hold the view's three in the slots expected. The other three
// are how a mesh's place reaches the renderer (unreal5_view.cpp): their bytes hold the few offsets no property names, and each must refer to
// the next.
//
// Unreal's axes: x forward, y right, z up, centimetres; yaw grows from x towards y, pitch from the horizon up.
#include "addon/adapters/toolkit/view.hpp"
#include "shared/protocol.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fw::adapters::unreal5 {
using namespace toolkit;

struct Image {
    const std::uint8_t* base = nullptr;  // as mapped
    std::uint64_t pointers = 0;          // the address the image's own pointers count from (== base in the game)
    std::uint32_t text = 0, text_size = 0, rdata = 0, rdata_size = 0;
};

// What an adapter says of its game, for one build of it. The rest of this file and unreal5_view.cpp holds for Unreal 5 as far as is known
// (checked live where it can be): written for 5.5.4, tried on no other version.
struct Pattern { const char* name; const char* bytes; };  // (name: for the log; bytes: hex, ?? any - the first four known)
enum Function { kConstructor, kCalcSceneView, kInitOptions, kProjectionData, kRenderUpdates, kSendTransform, kSceneUpdate, kPatternCount };
struct Description {
    const char* name;          // the game, for the log
    const char* probe_key;     // the probe's switch in [FrameWarp]
    const wchar_t* files;      // the probe's files begin with it
    const char* player_class;  // the game's ULocalPlayer class: its function table is the one hooked
    Pattern patterns[kPatternCount];  // each Function's first bytes, in that order; the first is player_class's constructor
    // Where those functions refer to: the constructor to the function table (the 4 bytes of its `lea`), the render updates to the sending, and
    // the sending's call of the scene.
    std::uint32_t table_at, updates_send_at, send_scene_call_at;
    int slot_init_options, slot_calc_scene_view, slot_projection_data;  // of that function table
    // What the last three functions' bytes hold (so a match is the check of these numbers):
    int slot_send_transform;         // the component's virtual SendRenderTransform_Concurrent
    std::uint32_t render_state;      // bit 0 registered, 1 the renderer has it, 7 the whole of it is to be made again
    std::uint32_t component_pose;    // ComponentToWorld (checked live: find_pose_offset)
    std::uint32_t bounds;            // written by the sending, from ComponentToWorld
    std::uint32_t bounds_once;       // bit 0: they were computed once and for all (written with them)
    std::uint32_t scene_proxy;       // the renderer's own half of the component
    // Which skeletal meshes turn with the view, by their distance from the camera (cm): the body only its owner sees, and what is held.
    float body_within, held_within;
};

// Offsets by name. A bool: its byte and mask.
struct Flag { std::uint32_t offset = 0; std::uint8_t mask = 0; };
struct Layout {
    std::uint32_t vtable = 0;  // player_class's (from the image's base)
    std::uint32_t calc_scene_view = 0, init_options = 0, projection_data = 0;  // functions
    std::uint32_t player_controller_class = 0, scene_class = 0, primitive_class = 0, skeletal_class = 0, input_settings_class = 0;  // UClass* kept there
    std::uint32_t control_rotation = 0, pawn = 0, camera_manager = 0, camera_cache = 0, root = 0;
    std::uint32_t view_target = 0;  // (its first member: the actor looked from)
    std::uint32_t render_updates = 0, send_transform = 0, scene_update = 0;  // functions: see Description
    std::uint32_t attach_parent = 0, attach_children = 0, relative_location = 0, first_person_type = 0, first_person_fov = 0, first_person_scale = 0;
    Flag use_first_person, only_owner_see, mouse_smoothing;
};

constexpr std::uint32_t kPlayerController = 0x30;                     // UPlayer::PlayerController (checked live by its class)
constexpr std::uint32_t kObjectClass = 0x10, kObjectName = 0x18, kSuper = 0x40, kDefaultObject = 0x110;  // (checked live)
constexpr std::uint32_t kBoundsSize = 0x38;                           // FBoxSphereBounds
constexpr std::uint32_t kCachePov = 0x10;                             // FCameraCacheEntry::POV (checked live by its rotation)
constexpr std::uint32_t kPovLocation = 0, kPovRotation = 0x18, kPovFov = 0x30;  // FMinimalViewInfo
// FSceneViewProjectionData, as GetProjectionData fills it: doubles, row vectors.
constexpr std::uint32_t kDataOrigin = 0, kDataRotation = 0x20, kDataProjection = 0xA0, kDataRect = 0x120, kDataSize = 0x158;

template <class T> T load(const std::uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

struct Bytes { std::vector<std::uint8_t> value, known; };
inline Bytes parse(const char* text) {
    Bytes b;
    for (const char* p = text; *p;) {
        if (*p == ' ') { ++p; continue; }
        const bool wild = *p == '?';
        auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; };
        b.value.push_back(wild ? 0 : static_cast<std::uint8_t>(digit(p[0]) * 16 + digit(p[1])));
        b.known.push_back(wild ? 0 : 1);
        p += 2;
    }
    return b;
}

namespace detail {

// Every place in .rdata where the text ends a string (the linker shares the tails of longer ones).
inline std::vector<std::uint32_t> strings(const Image& m, const void* text, std::size_t size) {
    std::vector<std::uint32_t> at;
    const std::uint8_t *p = m.base + m.rdata, *const end = p + m.rdata_size;
    const auto* t = static_cast<const std::uint8_t*>(text);
    while (p + size <= end && (p = static_cast<const std::uint8_t*>(std::memchr(p, t[0], static_cast<std::size_t>(end - p) - size + 1)))) {
        if (std::memcmp(p, t, size) == 0) at.push_back(static_cast<std::uint32_t>(p - m.base));
        ++p;
    }
    return at;
}

struct Record { std::uint32_t at = 0; std::uint8_t kind = 0; std::uint32_t offset = 0; Flag flag; };
constexpr std::uint8_t kBool = 0x0C, kEnum = 0x1E, kFloat = 0x0A, kStruct = 0x19, kObject = 0x52, kArray = 0x16;  // (the record's kinds used here)

struct Wanted {
    const char* name;
    std::uint8_t kind;
    int near_to;  // the entry of the same class that says which record of this name is meant; -1: the name must be the only one
};
enum Name { kControlRotation, kPawn, kAcknowledged, kManager, kCache, kRoot, kChildren, kParent, kRelative, kFpType, kFpFov, kFpScale, kUseFp, kOwnerSee,
            kSmoothing, kViewTarget, kNameCount };
constexpr Wanted kWanted[kNameCount] = {
    {"ControlRotation", kStruct, -1}, {"Pawn", kObject, kControlRotation}, {"AcknowledgedPawn", kObject, -1},
    {"PlayerCameraManager", kObject, kAcknowledged}, {"CameraCachePrivate", kStruct, -1}, {"RootComponent", kObject, -1},
    {"AttachChildren", kArray, -1}, {"AttachParent", kObject, kChildren}, {"RelativeLocation", kStruct, kChildren},
    {"FirstPersonPrimitiveType", kEnum, -1}, {"FirstPersonFOV", kFloat, -1}, {"FirstPersonScale", kFloat, kFpFov},
    {"bUseFirstPersonParameters", kBool, -1}, {"bOnlyOwnerSee", kBool, -1}, {"bEnableMouseSmoothing", kBool, -1}, {"ViewTarget", kStruct, kCache},
};
constexpr std::uint32_t kSameClass = 0x600;  // (records of one class lie together)

constexpr const wchar_t* kClasses[] = {L"PlayerController", L"SceneComponent", L"PrimitiveComponent", L"SkeletalMeshComponent", L"InputSettings"};
constexpr int kClassCount = 5;

}  // namespace detail

// Empty: found, and out is complete. Else what was not as expected (out is not to be used).
inline std::string find_engine(const Image& m, const Description& game, Layout& out) {
    using namespace detail;
    if (!m.base || m.text_size < 64 || m.rdata_size < 64) return "the exe's sections are not the ones known";
    out = {};
    const std::uint8_t *const text = m.base + m.text, *const text_end = text + m.text_size;
    auto in_text = [&](std::uint64_t rva) { return rva >= m.text && rva < m.text + m.text_size; };
    auto in_rdata = [&](std::uint64_t rva, std::uint32_t size) { return rva >= m.rdata && rva + size <= m.rdata + m.rdata_size; };

    // The names of the classes, and one pass over the code for them and the functions.
    std::vector<std::pair<std::uint32_t, int>> names;
    for (int c = 0; c < kClassCount; ++c)
        for (const auto at : strings(m, kClasses[c], (std::wcslen(kClasses[c]) + 1) * 2)) names.push_back({at, c});
    std::sort(names.begin(), names.end());
    Bytes bytes[kPatternCount];
    std::uint32_t head[kPatternCount];
    std::vector<std::uint32_t> found[kPatternCount];
    for (int i = 0; i < kPatternCount; ++i) {
        bytes[i] = parse(game.patterns[i].bytes);
        head[i] = load<std::uint32_t>(bytes[i].value.data());  // (all begin with four known bytes)
    }
    std::uint32_t globals[kClassCount] = {};
    for (const std::uint8_t* p = text; p + 256 < text_end; ++p) {
        const std::uint32_t v = load<std::uint32_t>(p);
        if ((v & 0xFFFFFF) == 0x158D48 && p[7] == 0x4C && p[8] == 0x8D && p[9] == 0x05) {  // lea rdx, [rip+..]; lea r8, [rip+..]
            const auto name = static_cast<std::uint32_t>(p - m.base + 7 + load<std::int32_t>(p + 3));
            const auto it = std::lower_bound(names.begin(), names.end(), std::pair<std::uint32_t, int>{name, 0});
            if (it != names.end() && it->first == name) {
                const auto global = static_cast<std::uint32_t>(p - m.base + 14 + load<std::int32_t>(p + 10));
                std::uint32_t& g = globals[it->second];
                if (!g) g = global;
                else if (g != global) g = ~0u;  // (two classes of one name)
            }
        }
        for (int i = 0; i < kPatternCount; ++i) {
            if (v != head[i]) continue;
            std::size_t k = 4;
            while (k < bytes[i].value.size() && (!bytes[i].known[k] || bytes[i].value[k] == p[k])) ++k;
            if (k == bytes[i].value.size()) found[i].push_back(static_cast<std::uint32_t>(p - m.base));
        }
    }
    for (int i = 0; i < kPatternCount; ++i)
        if (found[i].size() != 1) return std::string(game.patterns[i].name) + " was found " + std::to_string(found[i].size()) + " times";
    for (int c = 0; c < kClassCount; ++c)
        if (!globals[c] || globals[c] == ~0u) {
            std::string name;
            for (const wchar_t* w = kClasses[c]; *w; ++w) name += static_cast<char>(*w);
            return "the class " + name + (globals[c] ? " is registered in two places" : " is not registered by name");
        }
    out.player_controller_class = globals[0];
    out.scene_class = globals[1];
    out.primitive_class = globals[2];
    out.skeletal_class = globals[3];
    out.input_settings_class = globals[4];
    out.calc_scene_view = found[kCalcSceneView][0];
    out.init_options = found[kInitOptions][0];
    out.projection_data = found[kProjectionData][0];
    out.vtable = found[kConstructor][0] + game.table_at + 4 + static_cast<std::uint32_t>(load<std::int32_t>(m.base + found[kConstructor][0] + game.table_at));
    if (!in_rdata(out.vtable, (game.slot_projection_data + 1) * 8)) return std::string(game.player_class) + "'s function table is not where its constructor says";
    auto slot = [&](int i) { return load<std::uint64_t>(m.base + out.vtable + i * 8) - m.pointers; };
    if (slot(game.slot_init_options) != out.init_options || slot(game.slot_calc_scene_view) != out.calc_scene_view || slot(game.slot_projection_data) != out.projection_data)
        return std::string(game.player_class) + "'s function table does not hold the view functions in the slots known";
    out.render_updates = found[kRenderUpdates][0];
    out.send_transform = found[kSendTransform][0];
    out.scene_update = found[kSceneUpdate][0];
    auto refers = [&](std::uint32_t at) { return at + 4 + static_cast<std::uint32_t>(load<std::int32_t>(m.base + at)); };
    if (refers(out.render_updates + game.updates_send_at) != out.send_transform || m.base[out.send_transform + game.send_scene_call_at] != 0xE8 ||
        refers(out.send_transform + game.send_scene_call_at + 1) != out.scene_update)
        return "the functions that send a mesh's place to the renderer do not refer to each other as known";

    // The properties: the names' places, then one pass over the constants for records that point at them.
    std::vector<std::pair<std::uint64_t, int>> pointers;
    for (int n = 0; n < kNameCount; ++n)
        for (const auto at : strings(m, kWanted[n].name, std::strlen(kWanted[n].name) + 1)) pointers.push_back({m.pointers + at, n});
    std::sort(pointers.begin(), pointers.end());
    std::vector<Record> records[kNameCount];
    if (pointers.empty()) return "no property names";
    const std::uint64_t low = pointers.front().first, high = pointers.back().first;
    for (std::uint32_t at = (m.rdata + 7) & ~7u; at + 0x40 <= m.rdata + m.rdata_size; at += 8) {
        const std::uint64_t v = load<std::uint64_t>(m.base + at);
        if (v < low || v > high) continue;
        const auto it = std::lower_bound(pointers.begin(), pointers.end(), std::pair<std::uint64_t, int>{v, 0});
        if (it == pointers.end() || it->first != v) continue;
        const int n = it->second;
        Record r;
        r.at = at;
        r.kind = m.base[at + 0x18];
        if (r.kind != kWanted[n].kind || load<std::uint16_t>(m.base + at + 0x30) != 1) continue;
        if (r.kind == kBool) {
            const std::uint64_t set = load<std::uint64_t>(m.base + at + 0x38) - m.pointers;
            if (!in_text(set) || set + 8 > m.text + m.text_size) continue;
            const std::uint8_t* f = m.base + set;  // or byte [rcx+disp8 / disp32], mask; ret
            if (f[0] == 0x80 && f[1] == 0x49 && f[4] == 0xC3) r.flag = {f[2], f[3]};
            else if (f[0] == 0x80 && f[1] == 0x89 && f[7] == 0xC3) r.flag = {load<std::uint32_t>(f + 2), f[6]};
            else continue;
        } else {
            r.offset = load<std::uint16_t>(m.base + at + 0x32);
            if (!r.offset) continue;  // (a function's parameter, or an array's element)
        }
        records[n].push_back(r);
    }
    Record chosen[kNameCount];
    auto choose = [&](int n) -> bool {
        const int anchor = kWanted[n].near_to;
        const Record* best = nullptr;
        if (anchor < 0) best = records[n].size() == 1 ? &records[n][0] : nullptr;
        else {
            int near_ones = 0;
            for (const Record& r : records[n]) {
                const std::uint32_t apart = r.at > chosen[anchor].at ? r.at - chosen[anchor].at : chosen[anchor].at - r.at;
                if (apart <= kSameClass) { best = &r; ++near_ones; }
            }
            if (near_ones != 1) best = nullptr;
        }
        if (best) chosen[n] = *best;
        return best != nullptr;
    };
    for (const bool anchors : {true, false})
        for (int n = 0; n < kNameCount; ++n)
            if ((kWanted[n].near_to < 0) == anchors && !choose(n))
                return std::string("the property ") + kWanted[n].name + " is not told by name (" + std::to_string(records[n].size()) + " records)";
    out.control_rotation = chosen[kControlRotation].offset;
    out.pawn = chosen[kPawn].offset;
    out.camera_manager = chosen[kManager].offset;
    out.camera_cache = chosen[kCache].offset;
    out.root = chosen[kRoot].offset;
    out.attach_children = chosen[kChildren].offset;
    out.attach_parent = chosen[kParent].offset;
    out.relative_location = chosen[kRelative].offset;
    out.first_person_type = chosen[kFpType].offset;
    out.first_person_fov = chosen[kFpFov].offset;
    out.first_person_scale = chosen[kFpScale].offset;
    out.use_first_person = chosen[kUseFp].flag;
    out.only_owner_see = chosen[kOwnerSee].flag;
    out.view_target = chosen[kViewTarget].offset;
    out.mouse_smoothing = chosen[kSmoothing].flag;
    return {};
}

// FSceneViewProjectionData as filled: false when it is not a perspective view.
inline bool read_view(const std::uint8_t* data, EngineView& v) {
    double r[4][4], p[4][4];
    std::memcpy(v.origin, data + kDataOrigin, sizeof v.origin);
    std::memcpy(r, data + kDataRotation, sizeof r);
    std::memcpy(p, data + kDataProjection, sizeof p);
    for (int i = 0; i < 3; ++i) { v.right[i] = r[i][0]; v.up[i] = r[i][1]; v.forward[i] = r[i][2]; }
    v.p00 = p[0][0];
    v.p11 = p[1][1];
    auto dot = [](const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    for (const double* a : {v.right, v.up, v.forward}) if (!(std::fabs(dot(a, a) - 1) < 1e-6)) return false;
    return std::fabs(dot(v.right, v.up)) < 1e-6 && std::fabs(dot(v.right, v.forward)) < 1e-6 && std::fabs(dot(v.up, v.forward)) < 1e-6 &&
           v.p00 > 0.1 && v.p00 < 100 && v.p11 > 0.1 && v.p11 < 100 && p[2][3] == 1.0 && p[3][3] == 0.0 && std::isfinite(dot(v.origin, v.origin));
}

// The forward axis of an engine rotation (pitch, yaw, roll in degrees).
inline void forward_of(const double rotation[3], double out[3]) {
    constexpr double k = 3.14159265358979323846 / 180;
    const double p = rotation[0] * k, y = rotation[1] * k;
    out[0] = std::cos(p) * std::cos(y);
    out[1] = std::cos(p) * std::sin(y);
    out[2] = std::sin(p);
}

// Where the root component keeps its place: it hangs on nothing, so its move there is its relative location, exactly.
// component: `size` readable bytes. 0: not found, or not only once.
inline std::uint32_t find_pose_offset(const std::uint8_t* component, std::uint32_t size, std::uint32_t relative_location) {
    double at[3];
    std::memcpy(at, component + relative_location, sizeof at);
    if (at[0] == 0 && at[1] == 0 && at[2] == 0) return 0;
    std::uint32_t found = 0;
    for (std::uint32_t o = (relative_location + 0x48 + 15) & ~15u; o + sizeof(Pose) <= size; o += 16) {
        const Pose p = load<Pose>(component + o);
        if (!plausible(p) || std::memcmp(p.t, at, sizeof at) != 0) continue;
        if (found) return 0;
        found = o;
    }
    return found;
}

// A view into FSceneViewProjectionData's rotation (its columns are the view's axes; nothing else of it changes).
inline void write_view(std::uint8_t* data, const EngineView& v) {
    double r[4][4];
    std::memcpy(r, data + kDataRotation, sizeof r);
    for (int i = 0; i < 3; ++i) { r[i][0] = v.right[i]; r[i][1] = v.up[i]; r[i][2] = v.forward[i]; }
    std::memcpy(data + kDataRotation, r, sizeof r);
}
// Whether a matrix (row vectors, doubles: a scene proxy's local to world) is a component's place. Centimetres.
inline bool holds_place(const double m[4][4], const Pose& p) {
    const Rotation q{p.q[0], p.q[1], p.q[2], p.q[3]};
    for (int i = 0; i < 3; ++i) {
        if (!(std::fabs(m[3][i] - p.t[i]) <= 1e-4)) return false;
        double axis[3] = {};
        axis[i] = p.s[i];
        rotate(q, axis, axis);
        for (int k = 0; k < 3; ++k) if (!(std::fabs(m[i][k] - axis[k]) <= 1e-6 * std::max(1.0, std::fabs(p.s[i])))) return false;
    }
    return std::fabs(m[3][3] - 1) < 1e-9;
}
// Where a scene proxy keeps it (0: not in there now).
inline std::uint32_t find_scene_matrix(const std::uint8_t* proxy, std::uint32_t from, std::uint32_t size, const Pose& p) {
    for (std::uint32_t o = from; o + 128 <= size; o += 8) {
        double m[4][4];
        std::memcpy(m, proxy + o, sizeof m);
        if (holds_place(m, p)) return o;
    }
    return 0;
}

}  // namespace fw::adapters::unreal5
