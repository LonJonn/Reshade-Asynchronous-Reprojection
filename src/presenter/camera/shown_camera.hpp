#pragma once
// The camera a refresh shows, by the response chosen (auto_prediction). The presenter's loop and the made-up games (tests/presenter/made_up_games.cpp)
// both go through this, so what is tested is what runs.
#include "presenter/camera/balanced_time.hpp"
#include "presenter/camera/camera_update.hpp"
#include "presenter/camera/plain_camera.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/camera/self_check.hpp"
#include <algorithm>
#include <cstdint>

namespace fw {

class ShownCamera {
public:
    // A new image taken in: the camera and what was told of the one shown until now (`shown`: its number), and of this one. cut: nothing leads from one to the other.
    // came: when it did (s).
    void image(const CameraBasis& prior, const CameraUpdate& old, std::uint64_t shown, const CameraBasis& basis, const CameraUpdate& next, std::uint64_t frame, bool cut, double came) {
        plain_.image(frame, came, basis, cut);
        frame_ = frame;
        history_.advance(prior, old, shown, next, frame, cut);
        turned_.image(next);
    }
    // t: the refresh's camera time. basis, update: the newest image's. engine_times: the images are timed by the game's own mouse read.
    // The turn in what comes back is the one from that image to the camera shown.
    Prediction at(double t, int response, bool engine_times, PoseModel& model, const CameraBasis& basis, const CameraUpdate& update) {
        auto predict = [&](double at) {
            Prediction p = model.predict(at);
            return apart(update) ? from_render(p, basis, model.world_up()) : p;
        };
        Prediction p = predict(t);
        // Newest (5): the camera moved forward to this moment, the mouse up to now through the learned model, however much that uncovers.
        // The time ahead follows gradually (at most 0.6 ms back / 0.25 ms forward per refresh): jumping to it made the camera tremble.
        if (response == 5) {
            // (timed by the engine's mouse read, "now" is the newest movement there is, and Windows hands the mouse over some 8 ms at a time:
            // shown right up to it the turn goes in those steps, 0.38 degrees off the hand's a refresh. One report back it is even: 0.02 - E056)
            const double hold = engine_times ? std::min(model.mouse.usual_gap(), 0.01) : 0.0;
            const double ahead = std::max(0.0, model.latency() - model.effective_prediction() - hold);
            ahead_ = std::clamp(ahead_ + std::clamp(ahead - ahead_, -0.6e-3, 0.25e-3), 0.0, ahead);
            if (ahead_ > 0) p = predict(t + ahead_);
        } else if (steady(response, model)) {
            const double gap = engine_times ? model.mouse.usual_gap() : 0.0;  // (as in Newest)
            const double ahead = steady_ahead(model.latency(), model.effective_prediction(), gap);
            ahead_ += std::clamp(ahead - ahead_, -0.6e-3, 0.25e-3);
            if (ahead_ != 0) p = predict(t + ahead_);
        } else if (response == 6) {
            // (balanced_time.hpp: as new as it can be with nothing uncovered that the game has not drawn)
            BalancedTime::Frame f;
            f.now = t;
            f.source_time = model.source_time();
            f.interval = model.frame_interval();
            f.ahead = std::max(0.0, model.latency() - model.effective_prediction());
            f.missing = model.image_missing();
            f.turned = view_mode(update.active);
            // (a view turned ahead, now or before: between the cameras the images were rendered with; else between the model's own)
            const bool rendered = history_.corrected || f.turned;
            if (rendered) history_.delta(basis, model.world_up(), f.previous);
            else model.previous_source_delta(f.previous);
            balanced_.step(f, ahead_, [&](double at) { return rendered ? predict(at) : model.predict(at); }, [&] { return model.paced_last(); });
            if (ahead_ != 0) p = predict(t + ahead_);
        } else {
            ahead_ = 0;
        }
        model.set_display_ahead(ahead_);
        own_ = p;
        return checked(p, t, response, model, basis);
    }
    // Balanced where the images come turned ahead: a steady time behind the mouse (steady_ahead).
    bool steady(int response, const PoseModel& model) const { return response == 6 && turned_.on && !model.paced_last(); }
    bool images_turned() const { return turned_.on; }
    double ahead() const { return ahead_; }  // (s: from Auto's camera to the one shown)
    // LARR's watch over itself (self_check.hpp), and the camera it would show if that were nothing but right.
    SelfCheck& check() { return check_; }
    const SelfCheck& check() const { return check_; }
    const Prediction& own() const { return own_; }

private:
    Prediction checked(Prediction p, double t, int response, const PoseModel& model, const CameraBasis& basis) {
        if (!plain_.ready()) return p;
        const Prediction plain = plain_.at(t, model.world_up());
        const bool fallen = check_.refresh(t, frame_, response, p.camera, plain.camera, basis.pos);
        // (from one to the other over half a second: some 25 ms apart, in a turn that is a twentieth of its pace)
        const double dt = std::clamp(t - last_, 0.0, 0.05);
        last_ = t;
        share_ = std::clamp(share_ + (fallen ? dt : -dt) / 0.5, 0.0, 1.0);
        if (share_ <= 0) return p;
        p.camera = PlainCamera::between(p.camera, plain.camera, share_);
        p.yaw = yaw_between(basis.fwd, p.camera.fwd, model.world_up());
        p.pitch = elevation(p.camera.fwd, model.world_up()) - elevation(basis.fwd, model.world_up());
        p.horizon += (plain.horizon - p.horizon) * share_;
        return p;
    }
    RenderHistory history_;
    TurnedImages turned_;
    BalancedTime balanced_;
    PlainCamera plain_;
    SelfCheck check_;
    Prediction own_{};
    std::uint64_t frame_ = 0;
    double ahead_ = 0, share_ = 0, last_ = 0;  // (share_: of the plain camera in what is shown)
};

}  // namespace fw
