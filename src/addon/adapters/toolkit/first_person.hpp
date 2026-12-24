#pragma once
// Judging a first-person mask on Direct3D 12 (kCapFirstPerson) from what the host measured of a frame (PlaneMeasure): the game's own mark on
// the hands and weapon, the gap in the frame's distances, or the mark with the gap to stand in. Plain values. The game's adapter says which
// mark (PlaneSignal) and hands its first_person_plane / _measured / _note / _depth calls, reset and capability on to this:
//
//   toolkit::FirstPersonPlane first_{the game's signal};
//   capabilities()                -> ... | first_.capability()
//   reset()                       -> first_.reset()
//   first_person_plane(s)         -> first_.plane(s)
//   first_person_measured(m)      -> first_.measured(m)
//   first_person_note()           -> first_.note()
//   first_person_depth(lo, hi)    -> first_.depth(lo, hi)
//
// By MARK: exact for each rendered pixel, whatever stands beside or behind them. With depth_too a frame without a copy goes by depth, and so
// does the rest of the run if the marks turn out not to be the hands.
//
// By DEPTH (E048): what lies nearer than an empty gap in the frame's distances. That is not exact: it knows distance, not what a thing is;
// near scenery it cannot tell from the weapon on a frame at rest; its edge is the rendered resolution's, without the antialiased pixels' true
// share. No clear gap: no mask that frame.
//
// UNITS: centimetres. Every reach here is one, and the measure's bins run from 1 to 256 of the camera's units: a game whose camera counts in
// metres has to have its distances measured in centimetres first. The reaches are S.T.A.L.K.E.R. 2's weapons and arms, the only game measured.
#include "addon/adapters/adapter.hpp"
#include <string>

namespace fw::adapters::toolkit {

// A signal as text ([FrameWarp] AdapterFirstPersonSignal): "depth", "stencil:<mask>:<value>[:<jitter sign>]" or "target<n>.<r|g|b|a>:<mask>:<value>[:<jitter sign>[:<frames late>]]"; numbers as
// C writes them. min_targets: how many targets the game's base pass binds at once. false: not such a text (signal is left alone).
bool parse_plane_signal(const std::string& text, PlaneSignal& signal, std::uint8_t min_targets);

// The gap between the weapon and the scenery in one frame's distances (PlaneMeasure::bins). limit 0: no mask, `why` says why.
struct DepthGap {
    float weapon_near = 0, weapon_far = 0, scenery = 0;  // centimetres (scenery 256: nothing nearer than that)
    float limit = 0, guard = 0;                          // marked: nearer than limit; empty in each frame: from there to guard
    std::uint32_t marked = 0;
    const char* why = "";
};
constexpr int kKnownReach = 29;  // (a bin of PlaneMeasure's: 28.5 cm. The captures' weapon ends at 16 and 26 cm)
DepthGap find_depth_gap(const PlaneMeasure& m, int reach = kKnownReach);
// A turning frame shows how far the weapon reaches: the bin after the last of the near ones standing with the camera. 0: it shows nothing.
int carried_reach(const PlaneMeasure& m);

class FirstPersonPlane {
public:
    explicit FirstPersonPlane(const PlaneSignal& s);
    std::uint32_t capability() const { return signal_.source != PlaneSignal::kNone ? kCapFirstPerson : 0u; }
    bool plane(PlaneSignal& s) const { s = signal_; return signal_.source != PlaneSignal::kNone; }
    Verdict measured(const PlaneMeasure& m);
    bool depth(float& lo, float& hi) const;  // false: no hands now, or not surely whole
    const char* note() const { return note_; }
    void reset();

private:
    Verdict by_depth(const PlaneMeasure& m);
    Verdict by_mark(const PlaneMeasure& m);
    Verdict by_mark_or_depth(const PlaneMeasure& m);
    PlaneSignal signal_;
    bool shown_ = false;
    int reach_ = kKnownReach;  // (kDepth: further only while a turn has shown it)
    int against_ = 0;  // (marks and depth: frames that spoke against the marks, less those that spoke for them)
    int clean_ = 0;  // (kDepth: measurements in a row with a clear gap)
    float lo_ = 0, hi_ = 0;
    char note_[260] = "";
};

}  // namespace fw::adapters::toolkit
