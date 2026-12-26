#pragma once
// E030, the game's side of the direct camera (shared/direct_camera.hpp). Generic: an engine hook (adapters/xray/xray_view.cpp for X-Ray) captures
// the engine's camera where each frame's rendering starts (begin) and says where it ends (end); the present that falls between them sends
// that capture with the frame it presents, in front of the camera search's values (take - reshade_feed.cpp, at the two places the search's
// values are taken). Pairing is by count, never by guess: one capture per engine frame, one present per capture, the present inside the
// engine's frame - a present with no new frame, outside one, or after frames that were never presented sends no camera. Once the presenter
// has proven the camera (Shared::direct.verdict), the camera search is paused for the next frame while the camera keeps holding; the frame
// it does not hold for goes the generic way and the search runs again from the next.
#include "shared/direct_camera.hpp"
#include <cstdint>
#include <string>

namespace fw::direct_camera {

// What an engine hook captured where a frame's rendering starts.
struct Capture {
    std::uint32_t reason = kUnavailable;  // kOk: the rest holds
    M4 view{}, projection{}, game_view{};  // the rendered view (after the view turn), the projection, the game's own view
    float pos[3]{};                       // the engine's camera position
    bool turned = false;                  // view != game_view: the predictive view turned the rendered camera
    bool cut = false;                     // the engine's camera jumped since its last frame
};

// The pairing and the decision, plain values (tests/pipeline/direct_camera_tests.cpp).
class Source {
public:
    static constexpr int kSteadyBeforePause = 3;  // (frames in a row sent with a previous frame before the search is paused)
    struct Take {
        std::uint32_t count = 0;        // entries written (0 or kEntries)
        std::uint32_t reason = kUnavailable;
        bool pause_search = false;      // the camera search may sit out the next frame
    };

    void begin(const Capture& c) {
        ++seq_;
        Frame f;
        f.seq = seq_;
        if (c.reason == kOk) {
            f.view = c.view; f.projection = c.projection; f.game_view = c.game_view;
            for (int i = 0; i < 3; ++i) f.pos[i] = c.pos[i];
            f.flags = (c.turned ? kTurned : 0u) | (c.cut ? kCut : 0u);
            if (last_valid_ && last_.seq + 1 == seq_ && !c.cut) {
                f.prev_seq = last_.seq;
                f.prev_view = last_.view; f.prev_projection = last_.projection;
                for (int i = 0; i < 3; ++i) f.prev_pos[i] = last_.pos[i];
                f.flags |= kHasPrevious;
            }
            ++captured_;
        }
        reason_ = c.reason;
        last_ = f;
        last_valid_ = c.reason == kOk;
        in_frame_ = true;
    }
    void end() { in_frame_ = false; }

    // At a present. allowed: the adapter gives the capability and nothing switched it off; verdict: the presenter's (DirectVerdict);
    // searched: the camera search ran through the frame being presented (its values are sent after the block).
    Take take(MatrixCandidate* out, std::uint32_t capacity, bool allowed, long verdict, bool searched) {
        Take t;
        if (!allowed) t.reason = kOff;
        else if (!seq_) t.reason = kUnavailable;
        else if (seq_ == taken_) t.reason = kDuplicate;
        else if (!in_frame_) t.reason = kOutsideFrame;
        else if (taken_ && seq_ != taken_ + 1) t.reason = kUnpresented;
        else if (reason_ != kOk) t.reason = reason_;
        else if (!out || capacity < kEntries) t.reason = kUnavailable;
        else t.reason = kOk;
        if (seq_) taken_ = seq_;
        if (t.reason != kOk) {
            steady_ = 0;
            ++fallback_;
            ++by_reason_[t.reason < kReasonCount ? t.reason : kMalformed];
            return t;
        }
        Frame f = last_;
        steady_ = (f.flags & kHasPrevious) && !(f.flags & kCut) ? steady_ + 1 : 0;
        if (!searched) { f.flags |= kSearchSkipped; ++skipped_; }
        encode(f, out);
        t.count = kEntries;
        t.pause_search = verdict == kDirectProven && steady_ >= kSteadyBeforePause;
        ++sent_;
        return t;
    }

    std::uint64_t captured() const { return captured_; }
    std::uint64_t sent() const { return sent_; }
    std::uint64_t skipped() const { return skipped_; }
    std::uint64_t fallback() const { return fallback_; }
    std::uint64_t by_reason(std::uint32_t r) const { return r < kReasonCount ? by_reason_[r] : 0; }
    std::uint64_t seq() const { return seq_; }

private:
    std::uint64_t seq_ = 0, taken_ = 0;
    Frame last_{};
    bool last_valid_ = false, in_frame_ = false;
    std::uint32_t reason_ = kUnavailable;
    int steady_ = 0;
    std::uint64_t captured_ = 0, sent_ = 0, skipped_ = 0, fallback_ = 0, by_reason_[kReasonCount]{};
};

// The add-on's one Source (direct_camera.cpp), under a lock: the engine's render thread and the present.
void set_allowed(bool allowed);  // (the adapters' host, each present: the capability given and the hooks in)
void begin(const Capture& c);    // (the engine hook, where a frame's rendering starts - after the view turn)
void end();                      // (...and after it ended: the engine's present is inside)
// The present's camera values: the direct block (when there is one) in front of the camera search's (taken here unless the search sat
// the frame out - searched false). Counts and the verdict go through shared (may be null: no presenter). Remembers whether the search may
// sit out the next frame (search_paused).
std::uint32_t take(MatrixCandidate* out, std::uint32_t capacity, Shared* shared, bool searched,
                   std::uint32_t (*search_take)(MatrixCandidate* out, std::uint32_t capacity, void* ctx), void* ctx);
bool search_paused();          // (the last take decided the search sits out the next frame)
// Whether the frames are followed by the engine's own camera (the status line).
inline bool in_use(const Shared& s) { return s.direct.verdict == kDirectProven && s.direct.addon_reason == static_cast<LONG>(kOk); }
std::string status();          // (the panel: what the direct camera is doing, or why not)

}  // namespace fw::direct_camera
