#pragma once
// E038: whether NVIDIA Latewarp, the only warp, can be used - and what is shown when it cannot: the presenter steps aside (its
// overlay hidden), so the game's own picture shows. Pure logic, no Direct3D (tests/presenter/latewarp_state_tests.cpp).
//   ready        the picture is warped.
//   unavailable  no DLL, the wrong one, or not supported by the GPU: aside until the presenter starts again.
//   failed       evaluations failed in a row: aside, tried again after 1, 2, 5, 10, then every 30 s (at once when the picture's size
//                changes or reprojection is turned off and on). While it is tried the overlay stays hidden until a warp succeeds.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace fw {

class LatewarpState {
public:
    enum State { kReady, kUnavailable, kFailed };
    enum Release { kKeep, kReleaseFeature, kShutdown };  // what to let go of once the GPU is idle
    static constexpr int kFailuresInARow = 3;
    static constexpr double kRetryAfter[] = {1.0, 2.0, 5.0, 10.0, 30.0};
    static constexpr double kSteady = 30.0;    // working this long: the next failure starts from the shortest wait again
    static constexpr double kNoteEvery = 10.0;  // a failure that passes by itself: logged this often at most

    State state() const { return state_; }
    bool ready() const { return state_ == kReady; }
    bool trying() const { return trying_; }
    // The overlay hidden and no frames taken in.
    bool aside() const { return state_ == kUnavailable || (state_ == kFailed && !trying_); }
    // (while it is tried: only a refresh that was warped)
    bool may_show(bool warped) const { return ready() || (trying_ && warped); }
    const std::string& reason() const { return reason_; }

    // For good. Safe while a command list that used Latewarp is still open: nothing is released here - see pending_release.
    // Returns the line to log ("" if it was unavailable already).
    std::string unavailable(std::string reason, bool loaded) {
        if (state_ == kUnavailable) return {};
        state_ = kUnavailable;
        trying_ = false;
        reason_ = std::move(reason);
        if (loaded) release_ = kShutdown;
        return "latewarp unavailable: " + reason_ + "; showing the game's own picture";
    }

    // An evaluation's result. Returns the line to log, "" for nearly every refresh: only a change of state, or a passing failure
    // now and then, is logged.
    std::string evaluated(bool ok, const std::string& status, double now) {
        if (state_ == kUnavailable) return {};
        if (ok) {
            failures_ = 0;
            if (state_ == kReady) return {};
            state_ = kReady;
            trying_ = false;
            working_since_ = now;
            const int n = std::exchange(tries_, 0);
            return "latewarp working again after " + std::to_string(n) + (n == 1 ? " try" : " tries");
        }
        reason_ = status;
        if (state_ == kReady && ++failures_ < kFailuresInARow) {
            if (now - noted_ < kNoteEvery) return {};
            noted_ = now;
            return "latewarp evaluation failed (" + status + "); this refresh shown without the warp";
        }
        if (state_ == kReady && now - working_since_ >= kSteady) step_ = 0;
        constexpr int last = int(sizeof(kRetryAfter) / sizeof(kRetryAfter[0])) - 1;
        const double wait = kRetryAfter[std::min(step_, last)];
        step_ = std::min(step_ + 1, last);
        state_ = kFailed;
        trying_ = false;
        failures_ = 0;
        retry_at_ = now + wait;
        release_ = kReleaseFeature;
        char next[48];
        std::snprintf(next, sizeof(next), ", next try in %.0f s", wait);
        return "latewarp evaluation failed (" + status + "); showing the game's own picture" + next;
    }

    // What to release now that no command list is open. Call released() once the GPU was idle and it is done; until then nothing is
    // tried again.
    Release pending_release() const { return release_; }
    void released() { release_ = kKeep; }

    // The picture's size changed, or reprojection was turned off and on: a failed Latewarp is tried at once.
    void retry_now(double now) { if (state_ == kFailed && !trying_) retry_at_ = std::min(retry_at_, now); }
    // True once per try, as it begins: frames are taken in again, the overlay still hidden.
    bool begin_try(double now) {
        if (state_ != kFailed || trying_ || release_ != kKeep || now < retry_at_) return false;
        trying_ = true;
        ++tries_;
        return true;
    }

    // The panel's text (PresenterStatus::message, 256 bytes): what is shown first, the reason last - it may be cut off.
    std::string panel_text(double now) const {
        if (state_ == kUnavailable) return "NVIDIA Latewarp is not available: the game's own picture is shown (" + reason_ + ")";
        if (state_ != kFailed) return {};
        const int s = trying_ ? 0 : std::max(0, int(std::ceil(retry_at_ - now)));
        return "NVIDIA Latewarp stopped working: the game's own picture is shown, " +
               (s > 0 ? "next try in " + std::to_string(s) + " s" : std::string("trying again")) + " (" + reason_ + ")";
    }

private:
    State state_ = kReady;
    Release release_ = kKeep;
    bool trying_ = false;
    int failures_ = 0, step_ = 0, tries_ = 0;
    double retry_at_ = 0, working_since_ = -1e9, noted_ = -1e9;
    std::string reason_;
};

}  // namespace fw
