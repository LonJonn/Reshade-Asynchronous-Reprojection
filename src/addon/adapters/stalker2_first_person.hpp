#pragma once
// S.T.A.L.K.E.R. 2's first-person hands and weapon (kCapFirstPerson, Direct3D 12). Plain values; the game's GameAdapter hands its
// first_person_plane / _measured / _note / _depth calls, reset and capability on to this:
//
//   Stalker2FirstPerson first_;
//   capabilities()                -> ... | first_.capability()
//   reset()                       -> first_.reset()
//   first_person_plane(s)         -> first_.plane(s)
//   first_person_measured(m)      -> first_.measured(m)
//   first_person_note()           -> first_.note()
//   first_person_depth(lo, hi)    -> first_.depth(lo, hi)
//
// E048: which of the game's own data marks them is not known yet. Until it is, they are told by DEPTH: what lies nearer than an empty gap
// in the frame's distances. That is not exact: it knows distance, not what a thing is; near scenery it cannot tell from the weapon on a
// frame at rest; its edge is the rendered resolution's, without the antialiased pixels' true share. No clear gap: no mask that frame.
// The exact signal, once the probe's captures name it (tools/fp_probe_report.py), goes into kSignal in the .cpp - or, to try it without
// a build, into [FrameWarp] AdapterFirstPersonSignal - and replaces all of that.
#include "addon/adapters/adapter.hpp"
#include <string>

namespace fw::adapters {

bool stalker2_exe(const GameInfo& game);

// "depth", "stencil:<mask>:<value>[:<jitter sign>]" or "target<n>.<r|g|b|a>:<mask>:<value>[:<jitter sign>[:<frames late>]]"; numbers as
// C writes them. false: not such a text (signal is left alone).
bool parse_plane_signal(const std::string& text, PlaneSignal& signal);
// The setting, read by the host before the adapter is made (empty: the built-in one).
void set_stalker2_signal(const std::string& text);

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

class Stalker2FirstPerson {
public:
    Stalker2FirstPerson();  // the signal set, else the built-in one
    explicit Stalker2FirstPerson(const PlaneSignal& s);
    std::uint32_t capability() const { return signal_.source != PlaneSignal::kNone ? kCapFirstPerson : 0u; }
    bool plane(PlaneSignal& s) const { s = signal_; return signal_.source != PlaneSignal::kNone; }
    Verdict measured(const PlaneMeasure& m);
    bool depth(float& lo, float& hi) const;  // false: no hands now, or not surely whole
    const char* note() const { return note_; }
    void reset();

private:
    Verdict by_depth(const PlaneMeasure& m);
    Verdict by_mark(const PlaneMeasure& m);
    PlaneSignal signal_;
    bool shown_ = false;
    int reach_ = kKnownReach;  // (kDepth: further only while a turn has shown it)
    int clean_ = 0;  // (kDepth: measurements in a row with a clear gap)
    float lo_ = 0, hi_ = 0;
    char note_[160] = "";
};

}  // namespace fw::adapters
