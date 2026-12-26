#pragma once
// Whether the player is in play, from the aim and the mouse, as plain values. The adapter tells the aim's yaw and the counts the game took;
// whether the player has a body only if it knows.
#include "addon/adapters/toolkit/view.hpp"
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace fw::adapters::toolkit {

// Whether the player is in play (E062, Shared::game_play). The main menu and the first loading screen lie over a hidden world whose camera
// follows the mouse, with a player that has no body; the next loading screen, the menus in play and cutscenes have one, and an aim that
// stays where it is while the mouse moves. A controller's stick turns the aim without counts: in play once it has done so for a while. (9 recorded sessions: every menu told, no view that was turned taken for one)
class PlayCheck {
public:
    // Without knowing of a body (kUnknown) it goes by the aim alone: a menu over a hidden world whose camera follows the mouse is then taken
    // for play. Every other menu is told as with one.
    // (how many counts the aim must ignore, and for how long: fewer where the engine tells both exactly and the aim answers within two views.
    // In Fallout 4 the quicker one was wrong 51 times over 19 sessions, for a moment each, the slower 2)
    explicit PlayCheck(long counts = 40, double seconds = 0.15) : need_(counts), wait_(seconds) {}
    enum class Body { kUnknown, kNone, kThere };
    // One view: the player's body near the camera, its aim's yaw (degrees), the sideways counts the game took since the view before.
    bool add(Body body, double yaw, long counts, std::int64_t now, std::int64_t freq) {
        const bool turned = seen_ && std::fabs(wrapped_degrees(yaw - yaw_)) > 1e-4;
        yaw_ = yaw;
        seen_ = true;
        if (body == Body::kNone) { play_ = false; ignored_ = 0; alone_ = 0; return play_; }
        const long moved = std::labs(counts), lately = moved + before_[0] + before_[1];  // (the aim may follow a view or two later)
        before_[1] = before_[0];
        before_[0] = moved;
        if (!ignored_) since_ = now;
        ignored_ += moved;
        if (turned) {
            alone_ = lately ? 0 : alone_ + 1;
            if (lately >= 3 || alone_ >= 12) play_ = true;
            ignored_ = 0;
            still_ = 0;
        } else if (++still_ > 3) alone_ = 0;
        if (!turned && ignored_ > need_ && double(now - since_) > wait_ * double(freq)) play_ = false;
        return play_;
    }
    void reset() { *this = PlayCheck(need_, wait_); }

private:
    long need_;
    double wait_;
    bool play_ = false, seen_ = false;
    double yaw_ = 0;
    long ignored_ = 0, before_[2]{};  // counts the aim has not followed; those of the two views before
    int alone_ = 0, still_ = 0;  // views it turned in without any; and stood still in
    std::int64_t since_ = 0;
};

}  // namespace fw::adapters::toolkit
