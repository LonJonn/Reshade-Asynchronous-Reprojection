#pragma once
// E064: whether the scenery behind the hands is remembered (fill_behind.hpp) - in any game, by what its frames bring, not by its name.
//
// It needs the hands' outline (an adapter's, which hands none over before its own proof, or the layer of depth they fill: then a camera LARR found
// will do too, and a HUD only found in the picture is filled behind as the hands are - see intake.cpp), the picture without the HUD, the HUD as a
// layer, depth, and the game's own camera: with an estimated one, scenery would be put where it was not. Everything must hold on
// kProve frames in a row before it starts. A frame without hands (none held, a menu) only pauses it: that says nothing against the rest.
// Anything else missing ends it, and it has to be proven again.
#include <algorithm>
#include <cstdint>

namespace fw {

class FillRule {
public:
    static constexpr int kProve = 30, kKeep = 120, kRest = 1200;  // (game frames)
    enum Why : std::uint32_t { kOn = 0, kOff, kNoOutline, kMemory, kGenerated, kNoDepth, kNoHudless, kNoLayer, kEstimated, kCameraUnproven, kNoHands, kProving, kFailed, kWhyCount };
    struct Frame {
        bool wanted = false;           // (not while the mask is shown)
        bool outline = false;          // the game's adapter offers the hands' outline
        bool memory_short = false;     // the memory guard has let go of something
        bool room = true;              // ...or its textures would not fit well within the budget (asked before it starts only)
        bool generated = false;        // the game's frame generation is on
        bool depth = false, hudless = false, layer = false;
        bool own_camera = false;       // the camera is the game's own, not an estimate
        bool camera_proven = false;    // ...and agrees with the motion of its pictures
        bool hands = false;            // this frame came with the outline
    };
    // One game frame: true - its scenery is to be filled.
    bool step(const Frame& f) {
        const Why no = !f.wanted ? kOff : !f.outline ? kNoOutline : f.memory_short || (!running_ && !f.room) ? kMemory : f.generated ? kGenerated
                     : !f.depth ? kNoDepth : !f.hudless ? kNoHudless : !f.layer ? kNoLayer : !f.own_camera ? kEstimated : !f.camera_proven ? kCameraUnproven : kOn;
        if (rest_ > 0) --rest_;
        idle_ = running_ && no == kOn ? 0 : std::min(idle_ + 1, kKeep);
        if (no == kOff || no == kMemory) idle_ = kKeep;
        if (no != kOn) { good_ = 0; running_ = false; why_ = no; return false; }
        if (rest_ > 0) { why_ = kFailed; return false; }
        if (!f.hands) { if (!running_) good_ = 0; why_ = kNoHands; return false; }
        if (!running_ && ++good_ < kProve) { why_ = kProving; return false; }
        running_ = true;
        idle_ = 0;
        why_ = kOn;
        return true;
    }
    void failed() { good_ = 0; running_ = false; why_ = kFailed; rest_ = kRest; }  // (the fill itself could not be done: tried again much later)
    // Whether its textures are to go: at once when switched off or for the memory, else after a while without it (not for one frame's gap).
    bool let_go() const { return idle_ >= kKeep; }
    Why why() const { return why_; }

    static const char* text(std::uint32_t why) {
        static const char* const kText[kWhyCount] = {
            "in use", "switched off", "the hands' outline is not known: it takes an adapter, or \"by the distance it is held at\" under Fix a problem", "too little video memory", "the game generates frames",
            "the game gives no depth", "the game's picture without its HUD is not known", "the HUD is not known as a layer",
            "the camera is estimated, not the game's own", "the game's camera has not been confirmed by its motion yet (turn for a few seconds)",
            "no hands or weapon on the screen", "checking", "it could not be drawn"};
        return why < kWhyCount ? kText[why] : "";
    }
    // Its textures' size (MB): the picture `w` x `h` at `bytes` a pixel, the HUD layer likewise, depth `dw` x `dh`.
    static double megabytes(std::uint32_t w, std::uint32_t h, std::uint32_t bytes, std::uint32_t layer_bytes, std::uint32_t dw, std::uint32_t dh) {
        // (1.25: the strips below the picture, FillBehind::kStrips of a quarter of it)
        return (double(w) * h * (4.0 * bytes + layer_bytes + 5.0 + 1.25 * (bytes + 1.0)) + double(dw) * dh * (8.0 + 1.25 * 4)) / 1048576.0;
    }

private:
    int good_ = 0, idle_ = kKeep, rest_ = 0;
    bool running_ = false;
    Why why_ = kOff;
};

}  // namespace fw
