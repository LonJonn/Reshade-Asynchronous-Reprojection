#pragma once
#include <algorithm>
#include <array>
#include <cstddef>

namespace fw {

enum class FrameCapTrialEvent { None, Kept, StoodAside };

struct FrameCapWindow {
    bool capping = false;
    double now_s = 0.0;
    double frame_ms = 0.0;
    double start_to_done_ms = 0.0;
    double queued_share = 0.0;       // fraction of frame pairs where GPU done > next present
    double cap_wait_ms = 0.0;        // mean timer sleep wait per frame (ms), EXCLUDING QueueLimit fence wait
    double queue_held_share = 0.0;   // fraction of frames where QueueLimit waited on the previous frame's GPU fence
};

struct FrameCapDecision {
    FrameCapTrialEvent trial_event = FrameCapTrialEvent::None;
    double trial_capped_ms = 0.0;
    double trial_uncapped_ms = 0.0;
    double trial_next_wait_s = 0.0;
};

class FrameCapController {
public:
    static constexpr std::size_t kBounceWindow = 12;

    void reset() {
        interval_ = 0.0;
        aside_ = false;
        bound_windows_ = 0;
        free_windows_ = 0;
        uncapped_ms_ = 0.0;
        next_trial_s_ = 0.0;
        trial_wait_s_ = 20.0;
        trial_windows_ = 0;
        ceiling_interval_ = 0.0;
        ceiling_free_windows_ = 0;
        was_queued_ = false;
        bounce_history_.fill(0);
        bounce_pos_ = 0;
        bounce_count_ = 0;
    }

    void stand_aside(double now_s) {
        aside_ = true;
        bound_windows_ = 0;
        free_windows_ = 0;
        interval_ = 0.0;
        trial_windows_ = 0;
        ceiling_interval_ = 0.0;
        ceiling_free_windows_ = 0;
        was_queued_ = false;
        bounce_history_.fill(0);
        bounce_pos_ = 0;
        bounce_count_ = 0;
        next_trial_s_ = now_s + trial_wait_s_;
    }

    FrameCapDecision update(const FrameCapWindow& w) {
        FrameCapDecision out{};
        if (!w.capping) {
            interval_ = 0.0;
            aside_ = false;
            bound_windows_ = 0;
            free_windows_ = 0;
            ceiling_interval_ = 0.0;
            ceiling_free_windows_ = 0;
            was_queued_ = false;
            bounce_history_.fill(0);
            bounce_pos_ = 0;
            bounce_count_ = 0;
            return out;
        }

        const double eff_queued = std::max(w.queued_share, w.queue_held_share);

        if (aside_) {
            uncapped_ms_ = w.frame_ms;
            free_windows_ = eff_queued < 0.05 ? free_windows_ + 1 : 0;
            if (free_windows_ >= 3) {
                aside_ = false;
                free_windows_ = bound_windows_ = 0;
                interval_ = w.frame_ms * 1.05e-3;
                trial_wait_s_ = 20.0;
            } else if (w.now_s >= next_trial_s_) {
                aside_ = false;
                free_windows_ = bound_windows_ = 0;
                interval_ = w.frame_ms * 1.05e-3;
                trial_windows_ = 1;
            }
        } else {
            const bool now_queued = eff_queued > 0.25;
            const int bounced = (!was_queued_ && now_queued) ? 1 : 0;
            was_queued_ = now_queued;
            bounce_history_[bounce_pos_] = bounced;
            bounce_pos_ = (bounce_pos_ + 1) % kBounceWindow;
            if (bounce_count_ < kBounceWindow) ++bounce_count_;
            int bounces = 0;
            for (std::size_t i = 0; i < bounce_count_; ++i) bounces += bounce_history_[i];

            const bool cap_holding = interval_ > 0.0 && w.cap_wait_ms >= 0.1 * interval_ * 1e3;
            const bool queue_limit_bound = w.queue_held_share > 0.25;
            if ((w.queued_share > 0.25 && cap_holding) || queue_limit_bound) ++bound_windows_;
            else if (eff_queued < 0.05) bound_windows_ = 0;

            const bool limit_cycling = bounces >= 3;
            if (trial_windows_ > 0) {
                if (bound_windows_ >= 3 || limit_cycling || trial_windows_ >= 4) {
                    if (bound_windows_ < 3 && !limit_cycling && w.frame_ms <= 1.08 * uncapped_ms_) {
                        trial_windows_ = 0;
                        trial_wait_s_ = 20.0;
                        out.trial_event = FrameCapTrialEvent::Kept;
                        out.trial_capped_ms = w.frame_ms;
                        out.trial_uncapped_ms = uncapped_ms_;
                    } else {
                        trial_wait_s_ = std::min(trial_wait_s_ * 2.0, 300.0);
                        out.trial_event = FrameCapTrialEvent::StoodAside;
                        out.trial_capped_ms = w.frame_ms;
                        out.trial_uncapped_ms = uncapped_ms_;
                        out.trial_next_wait_s = trial_wait_s_;
                        stand_aside(w.now_s);
                        return out;
                    }
                } else {
                    ++trial_windows_;
                }
            } else if (bound_windows_ >= 3 || limit_cycling) {
                stand_aside(w.now_s);
                return out;
            }
        }

        if (!aside_) {
            if (interval_ <= 0.0) {
                interval_ = w.frame_ms * 1.05e-3;
            } else if (eff_queued >= 0.05 && interval_ * 1.2 < w.frame_ms * 1e-3) {
                interval_ = w.frame_ms * 1.05e-3;
                ceiling_interval_ = w.frame_ms * 1e-3;
                ceiling_free_windows_ = 0;
            } else if (eff_queued > 0.25) {
                interval_ *= 1.03;
                const double f_s = w.frame_ms * 1e-3;
                ceiling_interval_ = ceiling_interval_ > 0.0 ? std::max(ceiling_interval_ * 0.5 + f_s * 0.5, f_s) : f_s;
                ceiling_free_windows_ = 0;
            } else if (eff_queued < 0.05) {
                // Forget a stale ceiling when GPU work drops clearly below it (e.g. post-loading or much lighter scene).
                const bool lighter_scene = ceiling_interval_ > 0.0 && w.start_to_done_ms > 0.0 &&
                                           w.start_to_done_ms < 0.60 * (ceiling_interval_ * 1e3);
                if (lighter_scene) {
                    ceiling_interval_ = 0.0;
                    ceiling_free_windows_ = 0;
                } else if (ceiling_interval_ > 0.0) {
                    if (++ceiling_free_windows_ >= 10) {
                        ceiling_interval_ = 0.0;
                        ceiling_free_windows_ = 0;
                    }
                }
                const bool near_ceiling = ceiling_interval_ > 0.0 && interval_ <= ceiling_interval_ * 1.15;
                if (!near_ceiling && w.start_to_done_ms > 0.0 && w.start_to_done_ms < 0.75 * w.frame_ms) {
                    interval_ = std::max(interval_ * 0.85, w.start_to_done_ms * 1.1e-3);
                } else if (!near_ceiling && w.cap_wait_ms >= 0.1 * interval_ * 1e3) {
                    interval_ *= 0.97;
                } else {
                    interval_ *= 0.995;
                }
            }
            interval_ = std::clamp(interval_, 1.0 / 500.0, 0.05);
        }
        return out;
    }

    double interval() const { return interval_; }
    bool aside() const { return aside_; }
    int bound_windows() const { return bound_windows_; }
    double ceiling_interval() const { return ceiling_interval_; }
    double trial_wait_s() const { return trial_wait_s_; }

private:
    double interval_ = 0.0;
    bool aside_ = false;
    int bound_windows_ = 0;
    int free_windows_ = 0;
    double uncapped_ms_ = 0.0;
    double next_trial_s_ = 0.0;
    double trial_wait_s_ = 20.0;
    int trial_windows_ = 0;
    double ceiling_interval_ = 0.0;
    int ceiling_free_windows_ = 0;
    bool was_queued_ = false;
    std::array<int, kBounceWindow> bounce_history_{};
    std::size_t bounce_pos_ = 0;
    std::size_t bounce_count_ = 0;
};

// How much longer the game waits once the frame before has left the GPU (E087). With one frame queued at most, a GPU-bound game with
// little CPU work still has its next frame ready almost a whole GPU frame early, and its input is that much older. A frame ready
// kMargin before the GPU gets to it costs no frame rate; this finds the wait that leaves it no more than that.
class QueueTrim {
public:
    static constexpr double kMargin = 2.0;  // ms
    // After each present: how long the GPU still works on the frame before (ms; below 0: it has been without work for that long).
    double update(double ahead_ms) {
        const double over = ahead_ms - kMargin;
        wait_ = std::clamp(wait_ + over * (over < 0.0 ? 0.5 : 0.05), 0.0, 50.0);  // (back at once: a GPU without work costs frame rate)
        return wait_;
    }
    double wait() const { return wait_; }
    void reset() { wait_ = 0.0; }

private:
    double wait_ = 0.0;
};

}  // namespace fw
