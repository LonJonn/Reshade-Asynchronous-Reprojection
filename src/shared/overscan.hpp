#pragma once
// E137 (Settings::overscan_pct): the game draws a wider view than the screen shows and LARR shows the middle of it, so that a turn uncovers
// real scenery instead of a gap. m percent: m% of the SHOWN width beyond each side, the same share of the height. The game's own field of
// view has to be set wider by the player; LARR only enlarges.
//
// The warp and all fills work in the game's whole picture. The crop is the last thing before the HUD, which is laid on as the game laid it
// out, uncropped: so the HUD has to be known apart from the picture (a HUD-less picture and a HUD layer). Pure logic, no Direct3D
// (tests/presenter/overscan_tests.cpp).
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fw {

constexpr float kOverscanMost = 10.0f;
// How much the scenery is enlarged, and the field of view (degrees, either direction) the game needs for `degrees` to be left on the screen.
inline double overscan_zoom(double percent) { return 1.0 + 2.0 * std::clamp(std::isfinite(percent) ? percent : 0.0, 0.0, double(kOverscanMost)) / 100.0; }
inline double overscan_fov(double degrees, double percent) {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    return 2.0 * std::atan(std::tan(degrees * 0.5 * kRad) * overscan_zoom(percent)) / kRad;
}

// PresenterStatus::overscan_state: whether the crop is in use, else why not.
enum OverscanState : std::uint32_t { kOverscanOff, kOverscanOn, kOverscanLooking, kOverscanNoHud, kOverscanHudOption, kOverscanMenu, kOverscanEffects,
                                     kOverscanReprojectionOff, kOverscanGenerated, kOverscanNoWarp, kOverscanFailed, kOverscanScRgb };
inline const char* overscan_text(std::uint32_t state) {
    switch (state) {
        case kOverscanNoHud: return "LARR does not know this game's HUD apart from its picture, and the crop would cut the HUD off";
        case kOverscanHudOption: return "it needs \"Keep the HUD still\" (Picture)";
        case kOverscanMenu: return "a menu or a loading screen is shown whole";
        case kOverscanEffects: return "ReShade draws its effects over the game's HUD (always so while this menu is open)";
        case kOverscanReprojectionOff: return "reprojection is off (Overview)";
        case kOverscanGenerated: return "the game's frame generation is on";
        case kOverscanNoWarp: return "NVIDIA Latewarp is not available";
        case kOverscanScRgb: return "the game's picture is 16-bit HDR (scRGB), where bright scenery would show through the HUD";
        case kOverscanFailed: return "its shader could not be made";
        default: return "waiting for the game's pictures";
    }
}

// Decided once a game frame, and kept for every refresh of it: warped or not, the zoom is the same.
class OverscanRule {
public:
    enum View { kWhole,    // as the game drew it
                kSplit,    // the scenery cropped, the HUD laid on it uncropped
                kCropped };  // a frame in play without its HUD layer: the whole picture cropped, HUD and all, rather than a jump back and forth
    struct Frame {
        float percent = 0;
        bool layers = false;       // the HUD known apart from the picture
        bool use_layers = true;    // Settings::use_ui_tags
        bool in_play = true;       // (not: a menu, a loading screen, a cutscene)
        bool effects = false;      // ReShade's effects lie over the whole picture, HUD-less one excepted: the two cannot be told apart
        bool scrgb = false;        // a picture in scRGB: a white HUD over scenery brighter than it is not told from a see-through one
        bool ready = true;         // the pass could be made
        double time = 0;           // seconds
    };
    static constexpr int kFirst = 10, kMost = 640;  // frames in a row with the HUD apart before it begins; four times as many after each time it was let go
    static constexpr double kGrace = 0.5;           // seconds in play without

    View step(const Frame& f) {
        view_ = kWhole;
        if (!(f.percent > 0)) { *this = {}; return view_; }
        if (!f.ready) { on_ = false; state_ = kOverscanFailed; return view_; }
        if (f.scrgb) { on_ = false; known_ = 0; state_ = kOverscanScRgb; return view_; }
        if (!f.use_layers) { on_ = false; known_ = 0; state_ = kOverscanHudOption; return view_; }
        known_ = f.layers ? known_ + 1 : 0;
        if (f.layers) last_ = f.time;
        if (!on_ && known_ >= need_) on_ = true;
        if (!on_) { state_ = f.layers ? kOverscanLooking : kOverscanNoHud; return view_; }
        if (f.effects) { state_ = kOverscanEffects; return view_; }  // (not forgotten: back at once)
        if (f.layers) { state_ = kOverscanOn; return view_ = kSplit; }
        if (!f.in_play) { state_ = kOverscanMenu; last_ = f.time; return view_; }  // (nothing is known of what is a button: never cut)
        if (f.time - last_ <= kGrace) { state_ = kOverscanOn; return view_ = kCropped; }
        on_ = false;
        need_ = std::min(need_ * 4, kMost);
        state_ = kOverscanNoHud;
        return view_;
    }
    bool on() const { return on_; }        // (in use, if it may be paused for a menu)
    bool cropped() const { return view_ != kWhole; }
    View view() const { return view_; }
    OverscanState state() const { return state_; }

private:
    View view_ = kWhole;
    OverscanState state_ = kOverscanOff;
    bool on_ = false;
    int known_ = 0, need_ = kFirst;
    double last_ = -1e9;
};

}  // namespace fw
