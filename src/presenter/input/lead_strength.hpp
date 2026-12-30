#pragma once
// E140: how far ahead the mouse lead goes, learned from the player's own hand (shared/mouse_lead.hpp, Channel::learned_ms). Every forecast can be
// held against what the hand then did, for any distance and whether anything was lent or not. Two things are weighed, both squared:
//   what the picture is still short of the camera shown (falls the further it goes ahead, up to as far as that camera runs ahead), and
//   how far the aim was off the hand (grows with it: a hand that stops and turns back often makes it grow faster).
// The least of the sum is the strength. kAimWeight: an aim off by a degree counts as a picture short by three. With both alike, replayed play in
// Anomaly came to 20 ms, which its player tried and left again for 13.
#include "shared/mouse_lead.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fw {

class LeadStrength {
public:
    static constexpr int kSteps = 12;
    static constexpr float kStep[kSteps] = {2, 5, 8, 10, 13, 16, 20, 24, 28, 33, 38, mouselead::kMostAheadLimit};  // ms
    static constexpr double kAimWeight = 9;
    static constexpr int kEnough = 500;       // looks at a turning hand before it says anything (4 s of turning)
    static constexpr double kMemory = 7500;   // ...and how many it goes by: a minute of turning

    // Every refresh. usable: the camera follows the mouse now, nobody holds a button. per: radians a count (0: not known).
    void add(const PredictFeed& f, const Settings& settings, std::int64_t now, std::int64_t freq, const float per[2], bool usable) {
        const float need = std::min(f.ahead_ms, kEngineAheadMs);
        if (!usable || freq <= 0 || !(need > 1) || per[0] == 0) { looks_ = 0; return; }
        // (another latency mode: another answer, learned anew from the one in use)
        if (!(std::fabs(need - need_) < 5)) { need_ = need; n_ = 0; for (double& c : cost_) c = 0; }
        need_ += (need - need_) * 0.002f;
        while (looks_ && now - look_[0].at >= std::int64_t((std::max(look_[0].need, kStep[kSteps - 1]) / 1000 + kLate) * double(freq))) {
            judge(f, look_[0], freq, per);
            std::copy(look_ + 1, look_ + looks_, look_);
            --looks_;
        }
        if (looks_ == kLooks || (looks_ && now - look_[looks_ - 1].at < std::int64_t(kEvery * double(freq)))) return;
        Look& l = look_[looks_++];
        l.at = now; l.need = need;
        Settings mine = settings;
        mine.predict_camera = kCameraPredict;
        mine.predict_strength = 1;
        const double unread[2] = {0, 0};
        for (int k = 0; k < kSteps; ++k) {
            LONG why = 0;
            mine.predict_horizon_ms = std::min(kStep[k], need);
            if (!view_target(f, mine, false, true, now, now, freq, unread, l.lent[k], why, nullptr, true) || why != kFeedOn) { --looks_; return; }
        }
    }
    float ms() const { return ms_; }             // (0: not known yet)
    bool sure() const { return n_ >= kEnough; }  // (from this session's play, not only remembered)
    void recall(float ms) { if (ms >= kStep[0] && ms <= kStep[kSteps - 1]) ms_ = ms; }

private:
    static constexpr double kEvery = 0.008, kLate = 0.012, kTurning = 3.14159265358979 / 180, kGap = 0.0085;  // (kLate: the reports of a moment have come by then)
    static constexpr int kLooks = 16;
    struct Look { std::int64_t at; float need; double lent[kSteps][2]; };

    // The hand's movement from l.at to each step and to l.need. A report's counts are spread over the time since the one before: Windows hands
    // them on 8 ms together, and what the hand did in between is not nothing and then all of it.
    void judge(const PredictFeed& f, const Look& l, std::int64_t freq, const float per[2]) {
        double moved[kSteps + 1][2] = {};
        const LONG64 n = f.raw_count, lowest = std::max<LONG64>(1, n - PredictFeed::kRing + 1);
        const double tick = 1.0 / double(freq);
        for (LONG64 i = n - 1; i >= lowest; --i) {
            const MouseEvent& e = f.raw[i % PredictFeed::kRing];
            const double to = double(e.qpc - l.at) * tick;
            if (to <= 0) break;
            const double gap = std::clamp(double(e.qpc - f.raw[(i - 1) % PredictFeed::kRing].qpc) * tick, 1e-6, kGap), from = to - gap;
            for (int k = 0; k <= kSteps; ++k) {
                const double until = (k < kSteps ? std::min(kStep[k], l.need) : l.need) / 1000.0;
                const double share = std::max(0.0, std::min(to, until) - std::max(from, 0.0)) / gap;
                moved[k][0] += share * e.dx; moved[k][1] += share * e.dy;
            }
        }
        const double p[2] = {per[0], per[1] != 0 ? per[1] : per[0]};
        const auto angle2 = [&](double x, double y) { return x * x * p[0] * p[0] + y * y * p[1] * p[1]; };
        if (angle2(moved[kSteps][0], moved[kSteps][1]) < kTurning * kTurning && angle2(l.lent[kSteps - 1][0], l.lent[kSteps - 1][1]) < kTurning * kTurning) return;
        const double keep = n_ < kMemory ? 1 : 1 - 1 / kMemory;
        n_ = n_ * keep + 1;
        for (int k = 0; k < kSteps; ++k)
            cost_[k] = cost_[k] * keep + angle2(l.lent[k][0] - moved[kSteps][0], l.lent[k][1] - moved[kSteps][1]) +
                       kAimWeight * angle2(l.lent[k][0] - moved[k][0], l.lent[k][1] - moved[k][1]);
        if (n_ < kEnough) return;
        // (gently: the strength in use is felt)
        const float want = best();
        if (!(ms_ > 0)) ms_ = mouselead::kMostAheadMs;
        ms_ += std::clamp(want - ms_, -0.02f, 0.02f);
    }
    // The least, between the steps by the parabola through it and its neighbours.
    float best() const {
        int b = 0;
        for (int k = 1; k < kSteps && kStep[k - 1] < need_; ++k) if (cost_[k] < cost_[b]) b = k;
        if (b == 0 || b == kSteps - 1 || kStep[b] >= need_) return std::min(kStep[b], need_);
        const double x0 = kStep[b - 1], x1 = kStep[b], x2 = kStep[b + 1], y0 = cost_[b - 1], y1 = cost_[b], y2 = cost_[b + 1];
        const double u = (x1 - x0) * (y1 - y2), v = (x1 - x2) * (y1 - y0);
        const double x = std::fabs(u - v) > 1e-300 ? x1 - 0.5 * ((x1 - x0) * u - (x1 - x2) * v) / (u - v) : x1;
        return std::min(float(std::clamp(x, x0, x2)), need_);
    }

    Look look_[kLooks];
    int looks_ = 0;
    double cost_[kSteps] = {}, n_ = 0;
    float need_ = 0, ms_ = 0;
};

}  // namespace fw
