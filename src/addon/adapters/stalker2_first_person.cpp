#include "addon/adapters/stalker2_first_person.hpp"
#include "addon/adapters/host_logic.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace fw::adapters {
namespace {
// WHAT MARKS THE HANDS AND THE WEAPON (E052, the six probe files of E048 session 2: rifle at the hip, aimed and in a fast turn, pistol, knife,
// empty hands). Bit 0x40 of the third target's alpha, where the base pass's targets become readable: on all 449,373 near pixels of the
// five with hands, and on none other of 7.4 million - a body on the ground two metres off among them. The camera, and the frame's number,
// come after the pass: one frame late. The same target is written again later, then with most of it gone: that copy (it goes to a compute
// pass) is what the first look at these files scored, and not what host.cpp takes.
constexpr std::uint8_t kGBufferTargets = 7;  // (the base pass binds 7 with the depth buffer, the decals before it 4 - E044 session 1, ui_probe_1)
constexpr PlaneSignal kSignal = {PlaneSignal::kTarget, 2, 3, kGBufferTargets, 1, 1, 0x40, 0x40};
constexpr float kArmsReach = 64.0f;          // (...of this one: as kReach below; the longest weapon measured ends at 26)
constexpr int kDoubt = 8, kGiveUp = 30;      // (against_: no longer covered by the marks; by depth for the rest of the run)
constexpr float kMarkedReach = 120.0f;       // (an exact mark: beyond this it is not (only) the hands. Centimetres)

// By depth. Six depth buffers of two captures (E044 session 1, a rifle at the hip and aimed, open scenes; centimetres, near plane 1):
// weapon and hands from 3.5 to 16 (hip) and 26 (aimed), the nearest scenery at 197 and 235.
constexpr int kNearest = 24;   // the weapon begins before this bin (16 cm: no scenery comes that near the camera, hands always do)
constexpr int kReach = 36;     // ...and never ends beyond this one (64 cm), whatever a turn shows: no longer weapon was measured
constexpr int kGap = 3;        // empty bins between it and the scenery, at least (1.41 times the distance)
constexpr int kCleanFrames = 4;  // measurements with a clear gap before it is used (again)
constexpr std::uint32_t kStray = 5000;  // (as plane_source.hpp kGapStray)

std::mutex g_mutex;
std::string g_setting;

float edge(int bin) { return std::exp2(static_cast<float>(bin) / 6.0f); }
bool number(const std::string& s, std::uint32_t& v) {
    char* end = nullptr;
    v = static_cast<std::uint32_t>(std::strtoul(s.c_str(), &end, 0));
    return !s.empty() && end && !*end && s[0] != '-';
}
}  // namespace

bool stalker2_exe(const GameInfo& game) { return exe_name(game.exe_path) == L"stalker2-win64-shipping.exe"; }

bool parse_plane_signal(const std::string& text, PlaneSignal& signal) {
    std::string part[5];
    int n = 0;
    for (const char c : text) {
        if (c != ':') { part[n] += c; continue; }
        if (++n > 4) return false;
    }
    PlaneSignal s;
    if (text == "depth") {
        s.source = PlaneSignal::kDepth;
        signal = s;
        return true;
    }
    if (part[0] == "stencil") s.source = PlaneSignal::kStencil;
    else if (part[0].size() == 9 && part[0].compare(0, 6, "target") == 0 && part[0][6] >= '0' && part[0][6] <= '7' && part[0][7] == '.') {
        const std::size_t channel = std::string("rgba").find(part[0][8]);
        if (channel == std::string::npos) return false;
        s.source = PlaneSignal::kTarget;
        s.target = static_cast<std::uint8_t>(part[0][6] - '0');
        s.channel = static_cast<std::uint8_t>(channel);
        s.min_targets = kGBufferTargets;
    } else return false;
    if (n < 2 || !number(part[1], s.mask) || !number(part[2], s.value) || !s.mask || (s.value & ~s.mask)) return false;
    if (n >= 3) {
        if (part[3] == "1" || part[3] == "+1") s.jitter_sign = 1;
        else if (part[3] == "-1") s.jitter_sign = -1;
        else if (part[3] != "0") return false;
    }
    if (n == 4) {
        if (s.source != PlaneSignal::kTarget || (part[4] != "0" && part[4] != "1")) return false;
        s.frames_late = part[4] == "1";
    }
    signal = s;
    return true;
}

void set_stalker2_signal(const std::string& text) {
    std::lock_guard lock(g_mutex);
    g_setting = text;
}

Stalker2FirstPerson::Stalker2FirstPerson(const PlaneSignal& s) : signal_(s) {
    signal_.near_distance = s.source == PlaneSignal::kDepth ? 0.0f : kMarkedReach;
    signal_.gap = 0;
    // (depth: where the edge lies in 15 frames of 5 captures against the frame's jitter - E048 session 2. And the margin: one rendered
    // pixel out DLSS still has a sixth of the weapon's colour in the picture)
    if (s.source == PlaneSignal::kDepth) signal_.jitter_sign = 1;
    signal_.margin = 1;
    if (s.depth_too) signal_.near_distance = kArmsReach;
}
Stalker2FirstPerson::Stalker2FirstPerson() : Stalker2FirstPerson([] {
    std::lock_guard lock(g_mutex);
    PlaneSignal s;
    if (parse_plane_signal(g_setting, s)) return s;
    s = kSignal;
    s.depth_too = true;
    return s;
}()) {}

int carried_reach(const PlaneMeasure& m) {
    const std::uint32_t stray = m.pixels / kStray;
    std::uint32_t pixels = 0, carried = 0;
    int last = -1;
    for (int i = 0; i < kReach; ++i) {
        const auto& b = m.bins[i];
        if (b.pixels <= stray) continue;
        if (b.world > b.carried || b.carried < b.pixels / 2) break;  // (the scenery begins, or the frame does not say)
        pixels += b.pixels;
        carried += b.carried;
        last = i;
    }
    return last >= 0 && pixels >= m.pixels / 400 && carried >= pixels / 2 ? std::min(last + 2, kReach) : 0;
}

DepthGap find_depth_gap(const PlaneMeasure& m, int reach) {
    DepthGap g;
    const std::uint32_t stray = m.pixels / kStray;
    if (!m.pixels) { g.why = "nothing measured"; return g; }
    std::uint32_t sum = 0;
    int first = 0;
    while (first < 48 && (sum += m.bins[first].pixels) <= stray) ++first;
    if (first >= kNearest) { g.why = "nothing as near as hands or a weapon"; return g; }
    // The widest empty stretch beginning within reach: the weapon's own parts can lie apart too, but less so. Not beyond the reach: a
    // post or a table near the player has its own gap behind it, and would be taken for the end of the weapon.
    int from = 0, to = 0;
    for (int e = first + 1; e <= reach; ++e) {
        std::uint32_t in = 0;
        int n = e;
        while (n < 48 && (in += m.bins[n].pixels) <= stray) ++n;
        if (n - e > to - from) { from = e; to = n; }
    }
    g.weapon_near = edge(first);
    if (to - from < kGap) { g.why = "no clear gap between the weapon and what is behind it"; return g; }
    g.weapon_far = edge(from);
    g.scenery = edge(to);
    // The mark ends a little into the gap (the weapon moves before the numbers are back), and the stretch that each frame must find empty
    // stops short of the scenery where there is room (walking up to it must not switch the mask off and on).
    const int limit = from + std::clamp((to - from) / 3, 1, 3), guard = std::min(limit + 2, to);
    std::uint32_t world = 0, left_out = 0;
    for (int i = 0; i < limit; ++i) { g.marked += m.bins[i].pixels; world += m.bins[i].world; }
    for (int i = limit; i < kReach; ++i) left_out += m.bins[i].carried;
    if (g.marked < m.pixels / 400) { g.why = "too few near pixels for a weapon"; return g; }
    if (g.marked > m.pixels / 10 * 6) { g.why = "the near pixels fill the picture"; return g; }
    if (world > g.marked / 10) { g.why = "some of the near pixels move as the scenery"; return g; }
    if (left_out > std::max(stray, g.marked / 20)) { g.why = "a part beyond the gap stands with the camera too"; return g; }
    g.limit = edge(limit);
    g.guard = edge(guard);
    return g;
}

// Only ever kConfirmed or kNotSeen: near scenery, a wall at arm's length or a blade of grass is the game being played, not this being
// wrong for good. Whatever it cannot vouch for has no mask; trust still needs its 30 turning frames.
Verdict Stalker2FirstPerson::by_depth(const PlaneMeasure& m) {
    if (const int r = carried_reach(m)) reach_ = std::max(r, kKnownReach);
    const DepthGap g = find_depth_gap(m, reach_);
    const bool clear = g.limit > 0;
    clean_ = clear ? std::min(clean_ + 1, kCleanFrames) : 0;
    shown_ = clean_ >= kCleanFrames;
    signal_.near_distance = shown_ ? g.limit : 0.0f;
    signal_.gap = shown_ ? g.guard : 0.0f;
    signal_.most = g.marked + g.marked / 3;  // (from frame to frame a weapon does not grow by a third - a wall suddenly there does)
    lo_ = 0;
    hi_ = 1;  // (plane_source.hpp gives the slice itself)
    std::uint32_t carried = 0, world = 0;
    for (int i = 0; i < 48 && edge(i) < g.limit; ++i) { carried += m.bins[i].carried; world += m.bins[i].world; }
    std::snprintf(note_, sizeof(note_), "by depth: weapon %.0f-%.0f cm, scenery from %.0f, marked to %.0f (%u px, %u carried, %u as the world)%s%s", g.weapon_near,
                  g.weapon_far, g.scenery, g.limit, g.marked, carried, world, clear ? "" : " - ", g.why);
    return clear && carried >= g.marked / 2 && world <= g.marked / 50 ? Verdict::kConfirmed : Verdict::kNotSeen;
}

// An exact mark (as E044 wrote it for another game).
Verdict Stalker2FirstPerson::by_mark(const PlaneMeasure& m) {
    shown_ = false;
    std::snprintf(note_, sizeof(note_), "marked %u px, %u near; turning: %u carried, %u as the world; near and not marked, carried %u", m.marked, m.marked_near,
                  m.marked_carried, m.marked_world, m.rest_carried);
    // Nothing marked: a menu, empty hands out of view. Marked beyond an arm's reach as well: not (only) the hands. Neither is held against
    // the signal, and neither is confirmed or shown.
    if (m.marked < m.pixels / 2000 || m.marked > m.pixels / 10 * 7) return Verdict::kNotSeen;
    // Moving as the scenery while the camera turns: the marks are not the camera's own models.
    const bool tested = m.marked_tested >= 500 && m.marked_tested >= m.marked / 4;
    if (tested && m.marked_world > m.marked_tested / 2) return Verdict::kContradicted;
    if (m.marked_near < m.marked - m.marked / 50) return Verdict::kNotSeen;
    // Something near stands with the camera and is not marked: a part of the hands or the weapon is missing, and would be dragged.
    if (m.rest_carried > m.marked / 20) return Verdict::kContradicted;
    if (!(m.depth_min > 0) || !(m.depth_max >= m.depth_min)) return Verdict::kNotSeen;
    shown_ = true;
    // (a few frames old when used: a tenth more either way)
    lo_ = m.depth_min * 0.9f;
    hi_ = std::min(1.0f, m.depth_max * 1.1f);
    // Only a frame that could have shown it wrong counts for it: the camera moving, the marks standing with it.
    return tested && m.marked_carried >= m.marked_tested / 10 * 9 ? Verdict::kConfirmed : Verdict::kNotSeen;
}

// The game's mark, with depth to stand in for a frame without a copy. Nothing here is ever held against the whole: marks that do not
// stand with the camera, or leave out more near things that do than they mark (a copy of the wrong moment), are given up for depth.
// One such frame is nothing: a weapon lags behind as a slow turn begins, and then moves as the scenery for a frame or two.
Verdict Stalker2FirstPerson::by_mark_or_depth(const PlaneMeasure& m) {
    const PlaneSignal marks = signal_;
    const Verdict depth = by_depth(m);  // (kept up to date by every frame's distances)
    const PlaneSignal d = signal_;
    signal_ = marks;
    signal_.else_near = d.near_distance; signal_.else_gap = d.gap; signal_.else_most = d.most;
    signal_.most = m.pixels / 10 * 7;
    shown_ = true;  // (each frame's own numbers decide what of it is covered; none marked: nothing)
    if (m.by_depth) return depth;
    const bool some = m.marked >= m.pixels / 2000, tested = m.marked_tested >= 500 && m.marked_tested >= m.marked / 4;
    const bool as_world = some && tested && m.marked_world > m.marked_tested / 2;
    const bool left_out = m.rest_carried > m.marked && m.rest_carried > m.pixels / 400;
    const bool confirmed = some && tested && m.marked_near >= m.marked - m.marked / 50 && m.marked_carried >= m.marked_tested / 10 * 9 && m.rest_carried <= m.marked / 20;
    // (marks further off too: the game marks something else as well, and the cover pass leaves such a frame empty - depth does better)
    const bool far_too = some && m.marked_near < m.marked - m.marked / 50;
    if (as_world || left_out || far_too) ++against_;
    else if (confirmed) against_ = std::max(0, against_ - 1);
    signal_.use_marks = against_ < kDoubt;
    std::snprintf(note_, sizeof(note_), "by the game's mark: %u px, %u near; turning: %u carried, %u as the world; near and not marked, carried %u%s", m.marked, m.marked_near,
                  m.marked_carried, m.marked_world, m.rest_carried, as_world ? " - the marks move as the scenery" : left_out ? " - most of the hands not marked" : far_too ? " - marks further off than hands" : "");
    if (against_ >= kGiveUp) {
        signal_ = d;
        signal_.source = PlaneSignal::kDepth;
        signal_.depth_too = false;
        shown_ = clean_ >= kCleanFrames;
    }
    return confirmed ? Verdict::kConfirmed : Verdict::kNotSeen;
}

Verdict Stalker2FirstPerson::measured(const PlaneMeasure& m) {
    if (signal_.depth_too) return by_mark_or_depth(m);
    return signal_.source == PlaneSignal::kDepth ? by_depth(m) : by_mark(m);
}

bool Stalker2FirstPerson::depth(float& lo, float& hi) const {
    if (!shown_) return false;
    lo = lo_;
    hi = hi_;
    return hi > lo;
}

void Stalker2FirstPerson::reset() {
    shown_ = false;
    clean_ = 0;
    reach_ = kKnownReach;
    if (signal_.source == PlaneSignal::kDepth) signal_.near_distance = signal_.gap = 0;
    signal_.else_near = signal_.else_gap = 0;
    signal_.use_marks = true;
    against_ = 0;
}

}  // namespace fw::adapters
