#pragma once
// E119: a part of the warp that is asked for in play and is not there, said in the log each time: when, which, why and for how long. Nothing
// falls back in silence, and Research/automation/readiness.py lists every one (GAMMA's see-through inventory and its
// camera gone for 9 s were all in frames nothing had said a word about).
//
// One Dropout per part, stepped once a game frame. A lack shorter than kSaid is not worth a line. A part that has not worked yet is given
// kStart of play first: it is being proven. Out of play, or with nothing to ask of it (no weapon out), it is not a lack.
#include "shared/protocol.hpp"
#include <algorithm>
#include <cstdio>
#include <string>

namespace fw {

class Dropout {
public:
    static constexpr double kSaid = 0.5, kStart = 15.0, kGap = 1.0;  // (s; kGap: no frame for so long - a loading screen, not play)
    enum State { kNotAsked, kThere, kMissing };
    explicit Dropout(const char* part) : part_(part) {}

    // One game frame at t (s). Returns the line for the log, empty for none.
    std::string step(double t, State state, const char* why) {
        std::string line;
        if (state == kMissing && t - last_ > kGap && missing_ >= 0) line = over(last_, "no frames came");
        if (state == kMissing) {
            if (missing_ < 0) missing_ = t;
            else unproven_ += worked_ ? 0 : std::min(t - last_, kGap);
            if (!said_ && (worked_ ? t - missing_ >= kSaid : unproven_ >= kStart)) {
                said_ = true;
                why_ = why;
                line += (line.empty() ? "" : "; ") + std::string("fallback: ") + part_ + " - " + (worked_ ? "" : "not once so far: ") + why;
            }
        } else {
            if (missing_ >= 0) line = over(t, state == kThere ? "back" : "not asked for any more");
            worked_ |= state == kThere;
        }
        last_ = t;
        return line;
    }

private:
    std::string over(double t, const char* how) {
        char text[64];
        std::snprintf(text, sizeof text, ", lasted %.1f s, %s", t - missing_, how);
        const std::string line = said_ ? "fallback over: " + std::string(part_) + " - " + why_ + text : "";
        said_ = false;
        missing_ = -1;
        return line;
    }
    const char* part_;
    std::string why_;
    double last_ = 0, missing_ = -1, unproven_ = 0;
    bool said_ = false, worked_ = false;
};

// The view turned ahead, of one frame in play: there however it was turned (the adapter's or the mouse lead, E140). Not turned because nothing
// turns, or nobody plays, is no lack.
inline Dropout::State view_dropout(const CameraUpdate& u) {
    if (u.requested != kCameraPredict) return Dropout::kNotAsked;
    switch (u.reason) {
        case kFeedNoPresenter: case kFeedMenu: case kFeedNothing: case kViewStationary: case kViewInvalid: return Dropout::kNotAsked;
        default: return view_mode(u.active) ? Dropout::kThere : Dropout::kMissing;
    }
}

}  // namespace fw
