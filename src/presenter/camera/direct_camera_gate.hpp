#pragma once
// E030, the presenter's side of the direct camera (shared/direct_camera.hpp): whether a frame is followed by the engine's own camera or goes
// the generic way (the camera search's pick, or the fit to the motion - main.cpp). A frame's block is checked as it is taken in (prepare:
// whole, every pose and projection of the expected shape, a previous frame to measure against, the depth convention and the picture's aspect
// the frame's own), then proven against the frame's measured motion the way the camera search judges a matrix (CameraSearch::predict, the
// same points and limit): it is used only on frames it agrees with until it has agreed on kProveFrames moving frames, from then on on every
// frame it holds for - its motion samples then read on one frame in kVerifyEvery only, to go on checking it. Disagreeing on kRejectDisagree
// of its last kWindow judged frames, it is rejected (the add-on runs the camera search again: Shared::direct.verdict) and checked again
// after kRetryFrames frames, or kRetryTrusted where it had long agreed (E118). A cut is followed as a reset once proven.
#include "presenter/camera/camera_search.hpp"
#include "shared/direct_camera.hpp"
#include <cmath>
#include <deque>
#include <vector>

namespace fw {

class DirectCameraGate {
public:
    static constexpr int kProveFrames = 10;
    static constexpr int kWindow = 30;
    static constexpr int kRejectDisagree = 8;
    static constexpr int kProvenDisagreeLimit = 2;  // (proving: no more than this many disagreements in the window)
    static constexpr int kRetryFrames = 600;
    static constexpr int kRetryTrusted = 120, kTrustedAgreed = 300;
    static constexpr int kVerifyEvery = 4;
    static constexpr std::size_t kMinPoints = 32;
    static constexpr double kAspectTolerance = 0.02;

    struct Frame {
        bool present = false;                       // a block came with the frame
        std::uint32_t reason = direct_camera::kUnavailable;  // kOk: followed by its motion; kCutFrame with cut: followed as a reset
        bool cut = false;
        direct_camera::Frame f{};
        direct_camera::Motion motion{};
    };
    enum Judged { kNotJudged, kAgrees, kDisagrees };

    // Taking a frame in: its block, checked (values: the slot's camera values; depth_inverted: the frame's own depth convention; w, h: its
    // depth's size).
    static Frame prepare(const MatrixCandidate* values, std::uint32_t count, bool depth_inverted, double w, double h) {
        Frame out;
        if (!direct_camera::leading(values, count)) return out;
        out.present = true;
        if (!direct_camera::decode(values, count, out.f)) { out.reason = direct_camera::kMalformed; return out; }
        out.reason = direct_camera::motion(out.f, out.motion);
        const bool cut = out.reason == direct_camera::kCutFrame;
        if (out.reason != direct_camera::kOk && !cut) return out;
        // (the camera's depth convention is the frame's - standard depth is not inverted - and so is its picture's aspect: sx / sy = h / w)
        const direct_camera::Projection& p = out.motion.now;
        if (p.standard == depth_inverted || !(w > 0 && h > 0) || !(std::fabs(p.sx * w / (p.sy * h) - 1.0) <= kAspectTolerance)) {
            out.reason = direct_camera::kMismatch;
            return out;
        }
        out.cut = cut;
        return out;
    }
    static bool followable(const Frame& f) { return f.present && (f.reason == direct_camera::kOk || f.cut); }

    // Whether the frame's motion samples are read (the GPU's work and a wait): always, unless the camera is proven and holds for this frame -
    // then on one frame in kVerifyEvery, to go on checking it.
    bool wants_samples(const Frame& f) {
        if (verdict_ != kDirectProven || !followable(f) || f.cut) return true;
        return ++unsampled_ % kVerifyEvery == 0;
    }

    // The frame's camera against its measured motion (points: as the camera search's - pixels, the motion to the last frame, the depth as
    // near / distance; w, h: the depth's size). Not judged: no motion to judge by, or nothing to judge.
    Judged judge(const Frame& f, const std::vector<CameraSearch::Point>& points, double w, double h) {
        last_error_ = last_size_ = 0;
        if (!f.present || f.reason != direct_camera::kOk || points.size() < kMinPoints) return kNotJudged;
        std::vector<float> sizes;
        sizes.reserve(points.size());
        for (const auto& p : points) sizes.push_back(std::hypot(p.mx, p.my));
        const float size = CameraSearch::median(sizes);
        if (!(size >= CameraSearch::kMovingPx)) return kNotJudged;
        const int form = 1 | (f.motion.now.standard ? 2 : 0);  // (stored as the engine stores it: in columns to the search; standard depth "turned")
        const direct_camera::M4 now = direct_camera::full(f.f.view, f.f.projection), before = direct_camera::full(f.f.prev_view, f.f.prev_projection);
        CameraSearch::Matrix a, b;
        std::copy(now.m, now.m + 16, a.begin());
        std::copy(before.m, before.m + 16, b.begin());
        scratch_ = points;
        if (!CameraSearch::predict(form, a, b, scratch_, w, h)) return add(kDisagrees);
        errors_.clear();
        for (std::size_t i = 0; i < points.size(); ++i) errors_.push_back(float(std::hypot(scratch_[i].mx - points[i].mx, scratch_[i].my - points[i].my)));
        last_error_ = CameraSearch::median(errors_);
        last_size_ = size;
        const float limit = std::max(2.0f, 0.25f * size);  // (the camera search's pick's - main.cpp)
        return add(last_error_ <= limit ? kAgrees : kDisagrees);
    }

    // The decision for the frame: true - follow it (motion, or a reset when cut); false - the generic way, and why.
    bool use(const Frame& f, Judged judged, std::uint32_t& reason) {
        if (verdict_ == kDirectRejected && f.present && ++rejected_frames_ >= (trusted_ ? kRetryTrusted : kRetryFrames)) {
            verdict_ = kDirectChecking;
            window_.clear();
            agreed_ = 0;
            rejected_frames_ = 0;
        }
        reason = direct_camera::kOk;
        if (!f.present) reason = direct_camera::kUnavailable;
        else if (!followable(f)) reason = f.reason;
        else if (verdict_ == kDirectRejected) reason = direct_camera::kRejected;
        else if (judged == kDisagrees) reason = direct_camera::kDisagrees;
        else if (verdict_ != kDirectProven && judged != kAgrees) reason = direct_camera::kUnproven;
        if (reason != direct_camera::kOk) {
            ++fallback_;
            ++by_reason_[reason < direct_camera::kReasonCount ? reason : direct_camera::kMalformed];
            return false;
        }
        ++used_;
        if (f.cut) ++cuts_;
        return true;
    }

    long verdict() const { return verdict_; }
    std::uint64_t used() const { return used_; }
    std::uint64_t verified() const { return verified_; }
    std::uint64_t disagreed() const { return disagreed_; }
    std::uint64_t fallback() const { return fallback_; }
    std::uint64_t cuts() const { return cuts_; }
    std::uint64_t by_reason(std::uint32_t r) const { return r < direct_camera::kReasonCount ? by_reason_[r] : 0; }
    float last_error() const { return last_error_; }
    float last_size() const { return last_size_; }

private:
    Judged add(Judged j) {
        (j == kAgrees ? verified_ : disagreed_) += 1;
        window_.push_back(j == kDisagrees);
        if (window_.size() > std::size_t(kWindow)) window_.pop_front();
        int against = 0;
        for (const bool d : window_) against += d ? 1 : 0;
        if (j == kAgrees) ++agreed_;
        if (verdict_ != kDirectRejected && against >= kRejectDisagree) {
            verdict_ = kDirectRejected;
            rejected_frames_ = 0;
            // (long right, then wrong: something else moved the picture - unless it has gone wrong again before agreeing as long)
            trusted_ = agreed_ >= kTrustedAgreed;
        } else if (verdict_ == kDirectChecking && agreed_ >= kProveFrames && against <= kProvenDisagreeLimit) {
            verdict_ = kDirectProven;
        }
        return j;
    }

    long verdict_ = kDirectChecking;
    std::deque<bool> window_;  // (judged frames, newest last: true disagreed)
    int agreed_ = 0, rejected_frames_ = 0;
    bool trusted_ = false;
    unsigned unsampled_ = 0;
    std::uint64_t used_ = 0, verified_ = 0, disagreed_ = 0, fallback_ = 0, cuts_ = 0, by_reason_[direct_camera::kReasonCount]{};
    float last_error_ = 0, last_size_ = 0;
    std::vector<CameraSearch::Point> scratch_;
    std::vector<float> errors_;
};

}  // namespace fw
