#pragma once
// When the game read the mouse for each of its images, and what a count turned then: told by an adapter, or learned from the camera (E071).
// The presenter's loop and the made-up games (tests/presenter/made_up_games.cpp) both go through this.
#include "presenter/camera/camera_update.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/input/mouse_clock.hpp"
#include "presenter/pacing/frame_clock.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fw {

class FrameTimes {
public:
    struct Image {
        std::uint64_t id = 0;
        double stamp = 0;          // s: the game's mark of its simulation's start (marked), or when the image came
        bool marked = false;
        CameraBasis basis{};       // as rendered
        bool cut = false;
        bool teaches = true;       // (an image that only an estimate explains teaches nothing, and forgets nothing)
        double fov = 0;            // vertical, radians; 0: not known
    };
    // What an adapter would tell (CameraUpdate::aim_qpc and the turn per count), learned. allowed: this image can be learned from at all.
    CameraUpdate learn(CameraUpdate update, const Image& i, bool allowed, const PoseModel& model, double ticks_per_s) {
        const bool had = learned_;
        learned_ = false;
        lend_[0] = lend_[1] = 0;
        if (last_ && i.marked != marked_) forget();  // (another line of stamps)
        if (allowed) {
            marked_ = i.marked;
            const Vec3 up = model.world_up();
            const CameraBasis game = game_basis(i.basis, update);
            const bool follows = last_ && i.id > last_ && i.id < last_ + 8 && !i.cut && i.teaches;
            if (last_) yaw_ += yaw_between(camera_.fwd, game.fwd, up);
            const int frames = last_ && i.id > last_ ? static_cast<int>(std::min<std::uint64_t>(i.id - last_, 9)) : 1;
            MouseClock::Told t = clock_.add(i.stamp, yaw_, elevation(game.fwd, up), follows && model.mouse_gate(), model.mouse, frames, i.fov);
            camera_ = game;
            last_ = i.id;
            if (t.read > 0) {
                learned_ = true;
                t.read = at_stamp(i.marked) ? i.stamp - 1e-6 : read_in_use(t.read, i.stamp);  // (the mark is the read: exact, where the learned one is within milliseconds)
                update.aim_qpc = static_cast<std::int64_t>(t.read * ticks_per_s);
                for (int k = 0; k < 2; ++k) {
                    update.turn_per_count[k] = static_cast<float>(t.gain[k]);
                    lend_[k] = static_cast<float>(t.lend[k]);
                }
                update.pending_pitch = static_cast<float>(t.pending_pitch);
                update = told(update);
            }
        } else if (last_) {
            forget();
        }
        if (had && !learned_) given_up_ = true;  // (from here exactly as without: take)
        return update;
    }
    // The image's time, by the read told or learned. `came`: its time by when it came. The model's past goes with it when the times are taken up or
    // given up, so that the camera shown does not jump: moved then says by how much (s, 0: not).
    double take(double came, const CameraUpdate& update, PoseModel& model, double ticks_per_s, double& moved) {
        double t = came;
        moved = 0;
        if (!given_up_) t = engine_.next(came, static_cast<double>(update.aim_qpc) / ticks_per_s, moved);
        else if (engine_.known()) { moved = -model.moved_back(); engine_.reset(); }
        given_up_ = false;
        if (moved != 0) model.move_times_back(moved);
        const double yaw = engine_.gain(0, update.turn_per_count[0], t);
        double pitch = engine_.gain(1, update.turn_per_count[1], t);
        if (learned_ && pitch == 0) pitch = pitch_until_learned(yaw, model.params(1).gain);
        model.set_exact_gain(yaw, pitch, update.turn_per_count[0] != 0 || update.turn_per_count[1] != 0);
        return t;
    }
    void forget() { clock_.reset(); last_ = 0; }
    bool learned() const { return learned_; }             // this image's times are learned, not told
    bool known() const { return engine_.known(); }        // the images are timed by the game's mouse read
    bool at_stamp(bool marked) const { return marked && clock_.at_stamp(); }  // (the game's mark is that read)
    double wait() const { return clock_.wait(); }
    const float* lend() const { return lend_; }           // radians a count turns by, to lend by (MouseClock::Told::lend; 0: not known now)

private:
    EngineClock engine_;
    MouseClock clock_;
    CameraBasis camera_{};
    std::uint64_t last_ = 0;
    double yaw_ = 0;         // (unwrapped)
    bool marked_ = false, learned_ = false, given_up_ = false;
    float lend_[2] = {};
};

}  // namespace fw
