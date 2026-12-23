#pragma once
// Finding the engine in S.T.A.L.K.E.R. 2's exe, as pure functions over its loaded image (tests/stalker2_engine_tests.cpp runs them on a
// made-up image, and on the real exe when given its path).
//
// Unreal registers every class and property by name, and the exe keeps those tables:
// - a class: `lea rdx, L"<name>"; lea r8, <where its UClass pointer is kept>` at each place that may register it;
// - a property: a constant record {name, notify name, flags, kind, object flags, setter, getter, count, offset}, a bool's with a small
//   function `or byte [rcx+offset], mask` instead of the offset.
// So offsets are looked up by name, not written down here. Seven functions are told by their first bytes, each required exactly once; the
// function table is read from the constructor of UGSCLocalPlayer, and must hold the view's three in the slots expected. The other three
// are how a mesh's place reaches the renderer (stalker2_turn.hpp): their bytes hold the few offsets no property names, and each must
// refer to the next.
#include "addon/adapters/adapter.hpp"
#include "addon/adapters/host_logic.hpp"
#include "shared/protocol.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fw::adapters::stalker2 {

struct Image {
    const std::uint8_t* base = nullptr;  // as mapped
    std::uint64_t pointers = 0;          // the address the image's own pointers count from (== base in the game)
    std::uint32_t text = 0, text_size = 0, rdata = 0, rdata_size = 0;
};

// Offsets by name. A bool: its byte and mask.
struct Flag { std::uint32_t offset = 0; std::uint8_t mask = 0; };
struct Layout {
    std::uint32_t vtable = 0;  // UGSCLocalPlayer's (from the image's base)
    std::uint32_t calc_scene_view = 0, init_options = 0, projection_data = 0;  // functions
    std::uint32_t player_controller_class = 0, scene_class = 0, primitive_class = 0, skeletal_class = 0, input_settings_class = 0;  // UClass* kept there
    std::uint32_t control_rotation = 0, pawn = 0, camera_manager = 0, camera_cache = 0, root = 0;
    std::uint32_t view_target = 0;  // (its first member: the actor looked from)
    std::uint32_t render_updates = 0, send_transform = 0, scene_update = 0;  // functions: see kPatterns
    std::uint32_t attach_parent = 0, attach_children = 0, relative_location = 0, first_person_type = 0, first_person_fov = 0, first_person_scale = 0;
    Flag use_first_person, only_owner_see, mouse_smoothing;
};

constexpr std::uint32_t kUpdatesSendAt = 74, kSendSceneCallAt = 0x11d;  // (where the 1st refers to the 2nd, and that calls the 3rd)
constexpr int kSlotInitOptions = 0x2f0 / 8, kSlotCalcSceneView = 0x2f8 / 8, kSlotProjectionData = 0x378 / 8;
constexpr std::uint32_t kPlayerController = 0x30;                     // UPlayer::PlayerController (checked live by its class)
constexpr std::uint32_t kObjectClass = 0x10, kObjectName = 0x18, kSuper = 0x40, kDefaultObject = 0x110;  // (checked live)
constexpr std::uint32_t kCachePov = 0x10;                             // FCameraCacheEntry::POV (checked live by its rotation)
constexpr std::uint32_t kPovLocation = 0, kPovRotation = 0x18, kPovFov = 0x30;  // FMinimalViewInfo
// FSceneViewProjectionData, as GetProjectionData fills it: doubles, row vectors.
constexpr std::uint32_t kDataOrigin = 0, kDataRotation = 0x20, kDataProjection = 0xA0, kDataRect = 0x120, kDataSize = 0x158;

struct Pattern { const char* name; const char* bytes; };
constexpr Pattern kPatterns[] = {
    {"the constructor of UGSCLocalPlayer",
     "56 48 83 EC 20 48 89 CE E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 06 48 8D 05 ?? ?? ?? ?? 48 89 46 28 31 C0 48 89 86 D0 02 00 00 89 86 "
     "D8 02 00 00 0F 57 C0"},
    {"ULocalPlayer::CalcSceneView",
     "41 57 41 56 41 55 41 54 56 57 55 53 B8 78 16 00 00 E8 ?? ?? ?? ?? 48 29 C4 44 0F 29 8C 24 60 16 00 00 44 0F 29 84 24 50 16 00 00 0F 29 BC "
     "24 40 16 00 00 0F 29 B4 24 30 16 00 00 4C 89 4C 24 30 4C 89 44 24 28 49 89 D4 49 89 CE 4C 8B 84 24 E0 16 00 00 4C 8B 8C 24 E8 16 00 00"},
    {"ULocalPlayer::CalcSceneViewInitOptions",
     "41 57 41 56 41 54 56 57 55 53 48 83 EC 20 48 83 79 30 00 0F 84 ?? ?? ?? ?? 48 89 CF 66 0F 57 C0 66 0F 2E 81 90 00 00 00 0F 83 ?? ?? ?? ?? "
     "4C 89 C3 31 C0 4D 85 C0 0F 84 ?? ?? ?? ?? 66 0F 2E 87 98 00 00 00"},
    {"ULocalPlayer::GetProjectionData",
     "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC E8 0E 00 00 66 44 0F 29 BC 24 D0 0E 00 00 66 44 0F 29 B4 24 C0 0E 00 00 66 44 0F 29 AC 24 B0 "
     "0E 00 00 66 44 0F 29 A4 24 A0 0E 00 00 66 44 0F 29 9C 24 90 0E 00 00 66 44 0F 29 94 24 80 0E 00 00 66 44 0F 29 8C 24 70 0E 00 00 66 44 0F "
     "29 84 24 60 0E 00 00 66 0F 29 BC 24 50 0E 00 00 66 0F 29 B4 24 40 0E 00 00 44 89 4C 24 7C 4C 89 44 24 38 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 "
     "89 84 24 38 0E 00 00 48 85 D2 0F 84 ?? ?? ?? ?? 49 89 CC 48 83 79 30 00"},
    {"UActorComponent::DoDeferredRenderUpdates_Concurrent",
     "56 57 53 48 83 EC 60 48 89 CE 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 44 24 58 8A 81 90 00 00 00 A8 01 0F 84 ?? ?? ?? ?? 84 C0 0F 88 ?? ?? "
     "?? ?? 8A 86 91 00 00 00 A8 01 0F 84 ?? ?? ?? ?? 48 8B 0E 48 8B 81 68 03 00 00 48 8D 15 ?? ?? ?? ?? 48 39 D0"},
    {"UPrimitiveComponent::SendRenderTransform_Concurrent",
     "56 57 53 48 83 EC 60 48 89 CE 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 44 24 58 48 8B 01 48 8B 80 78 05 00 00 48 8D 0D ?? ?? ?? ?? 48 39 C8 "
     "0F 85 ?? ?? ?? ?? F6 86 91 01 00 00 20 0F 85 ?? ?? ?? ?? 48 8B 86 A0 00 00 00 48 85 C0 0F 84 ?? ?? ?? ?? 0F B6 80 3A 01 00 00 83 F8 01 "
     "0F 85 ?? ?? ?? ?? 80 BE 91 01 00 00 00 0F 88 ?? ?? ?? ?? 4C 8D 86 D0 01 00 00 48 8B 06 48 8D 7C 24 20 48 89 F1 48 89 FA FF 90 60 05 00 "
     "00 48 8B 47 30 48 89 86 28 01 00 00 0F 10 07 0F 10 4F 10 0F 10 57 20 0F 11 96 18 01 00 00 0F 11 8E 08 01 00 00 0F 11 86 F8 00 00 00 8A "
     "86 91 01 00 00 C0 E8 07 8A 8E 92 01 00 00 80 E1 FE 08 C1 88 8E 92 01 00 00"},
    {"FScene::UpdatePrimitiveTransform",
     "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 48 06 00 00 66 44 0F 29 BC 24 30 06 00 00 66 44 0F 29 B4 24 20 06 00 00 66 44 0F 29 AC 24 10 "
     "06 00 00 66 44 0F 29 A4 24 00 06 00 00 66 44 0F 29 9C 24 F0 05 00 00 66 44 0F 29 94 24 E0 05 00 00 66 44 0F 29 8C 24 D0 05 00 00 66 44 0F "
     "29 84 24 C0 05 00 00 66 0F 29 BC 24 B0 05 00 00 66 0F 29 B4 24 A0 05 00 00 49 89 D6 48 89 CB 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 84 24 98 "
     "05 00 00 48 83 BA F0 02 00 00 00"},
};
constexpr int kPatternCount = 7;

// What those last three patterns hold (so a match is the check of these numbers):
constexpr int kSlotSendTransform = 0x368 / 8;   // the component's virtual SendRenderTransform_Concurrent
constexpr std::uint32_t kRenderState = 0x90;    // bit 0 registered, 1 the renderer has it, 7 the whole of it is to be made again
constexpr std::uint32_t kRenderDirty = 0x91;    // bit 0 its place is to be sent (cleared by sending it)
constexpr std::uint32_t kComponentPose = 0x1d0; // ComponentToWorld (checked live: find_pose_offset)
constexpr std::uint32_t kBounds = 0xf8, kBoundsSize = 0x38;  // written by the sending, from ComponentToWorld
constexpr std::uint32_t kBoundsOnce = 0x192;    // bit 0: they were computed once and for all (written with them)
constexpr std::uint32_t kSceneProxy = 0x2f0;    // the renderer's own half of the component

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
inline std::string find_engine(const Image& m, Layout& out) {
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
        bytes[i] = parse(kPatterns[i].bytes);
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
        if (found[i].size() != 1) return std::string(kPatterns[i].name) + " was found " + std::to_string(found[i].size()) + " times";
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
    out.calc_scene_view = found[1][0];
    out.init_options = found[2][0];
    out.projection_data = found[3][0];
    // (the constructor's first `lea rax, <function table>`, 13 bytes in)
    out.vtable = found[0][0] + 20 + static_cast<std::uint32_t>(load<std::int32_t>(m.base + found[0][0] + 16));
    if (!in_rdata(out.vtable, (kSlotProjectionData + 1) * 8)) return "UGSCLocalPlayer's function table is not where its constructor says";
    auto slot = [&](int i) { return load<std::uint64_t>(m.base + out.vtable + i * 8) - m.pointers; };
    if (slot(kSlotInitOptions) != out.init_options || slot(kSlotCalcSceneView) != out.calc_scene_view || slot(kSlotProjectionData) != out.projection_data)
        return "UGSCLocalPlayer's function table does not hold the view functions in the slots known";
    out.render_updates = found[4][0];
    out.send_transform = found[5][0];
    out.scene_update = found[6][0];
    auto refers = [&](std::uint32_t at) { return at + 4 + static_cast<std::uint32_t>(load<std::int32_t>(m.base + at)); };
    if (refers(out.render_updates + kUpdatesSendAt) != out.send_transform || m.base[out.send_transform + kSendSceneCallAt] != 0xE8 ||
        refers(out.send_transform + kSendSceneCallAt + 1) != out.scene_update)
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

// The view the engine made on its game thread, in the world's axes (x forward, y right, z up; centimetres).
struct EngineView {
    std::uint64_t seq = 0;  // 1, 2, ...; 0: none
    std::int64_t qpc = 0;
    double origin[3]{}, right[3]{}, up[3]{}, forward[3]{};
    double p00 = 0, p11 = 0;  // the projection's scale
};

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

template <class A, class B> double angle_between(const A* a, const B* b) {
    double c[3] = {a[1] * double(b[2]) - a[2] * double(b[1]), a[2] * double(b[0]) - a[0] * double(b[2]), a[0] * double(b[1]) - a[1] * double(b[0])};
    return std::atan2(std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), a[0] * double(b[0]) + a[1] * double(b[1]) + a[2] * double(b[2]));
}

// The engine's views against Streamline's cameras, which come later, on another thread, in the same order: the host's own trust
// (Health). A frame says something only while the camera turns - a still one would agree with any view.
class ViewCheck {
public:
    static constexpr int kKept = 16;
    static constexpr double kAgree = 2e-4;  // rad: Streamline's axes are floats
    static constexpr double kTurning = 1e-3;
    struct Match { std::uint64_t seq = 0; int behind = 0; double off = 0; std::int64_t made = 0; Verdict verdict = Verdict::kNotSeen; };

    void add(const EngineView& v) { views_[v.seq % kKept] = v; newest_ = v.seq; }
    // The view the camera shows: the oldest, not older than the last one matched, that agrees; else seq 0 and the nearest one's angle.
    Match camera(const Camera& c) {
        Match m;
        if (!newest_) return m;
        double nearest = 10;
        const std::uint64_t oldest = newest_ >= kKept ? newest_ - kKept + 1 : 1;
        for (std::uint64_t s = std::max(oldest, last_); s <= newest_; ++s) {
            const EngineView& v = views_[s % kKept];
            const double off = std::max(angle_between(v.forward, c.fwd), angle_between(v.up, c.up));
            nearest = std::min(nearest, off);
            if (off > kAgree) continue;
            m.seq = s; m.behind = static_cast<int>(newest_ - s); m.off = off; m.made = v.qpc;
            break;
        }
        bool turning = false;
        if (have_camera_) turning = angle_between(last_forward_, c.fwd) > kTurning;
        std::copy(c.fwd, c.fwd + 3, last_forward_);
        have_camera_ = true;
        if (m.seq) last_ = m.seq;
        else { m.off = nearest; last_ = 0; }
        m.verdict = !turning ? Verdict::kNotSeen : m.seq ? Verdict::kConfirmed : Verdict::kContradicted;
        if (turning) (m.seq ? agreed_ : disagreed_)++;
        health_.add(m.verdict);
        return m;
    }
    Health::State state() const { return health_.state(); }
    std::uint64_t agreed() const { return agreed_; }
    std::uint64_t disagreed() const { return disagreed_; }

private:
    std::array<EngineView, kKept> views_{};
    std::uint64_t newest_ = 0, last_ = 0, agreed_ = 0, disagreed_ = 0;
    float last_forward_[3]{};
    bool have_camera_ = false;
    Health health_;
};

// A component's place in the world (FTransform: a quaternion, a move, a scale, 32 bytes each), as the camera sees it.
struct Pose { double q[4], t[3], pad0, s[3], pad1; };
static_assert(sizeof(Pose) == 96);
inline bool plausible(const Pose& p) {
    const double n = p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3];
    if (!(std::fabs(n - 1) < 1e-4)) return false;
    for (int i = 0; i < 3; ++i) if (!(std::fabs(p.t[i]) < 1e8) || !(std::fabs(p.s[i]) > 1e-3 && std::fabs(p.s[i]) < 1e3)) return false;
    return true;
}
struct Seen { double at[3], x[3], z[3]; };  // position, and the component's x and z axes: right, up, forward of the camera
inline Seen seen_from(const EngineView& v, const Pose& p) {
    const double x = p.q[0], y = p.q[1], z = p.q[2], w = p.q[3];
    const double ax[3] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)};
    const double az[3] = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
    const double d[3] = {p.t[0] - v.origin[0], p.t[1] - v.origin[1], p.t[2] - v.origin[2]};
    Seen s{};
    const double* axes[3] = {v.right, v.up, v.forward};
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) { s.at[i] += d[k] * axes[i][k]; s.x[i] += ax[k] * axes[i][k]; s.z[i] += az[k] * axes[i][k]; }
    return s;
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

}  // namespace fw::adapters::stalker2
