#pragma once
#include <algorithm>

namespace fw {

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
