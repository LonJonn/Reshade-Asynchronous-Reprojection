#pragma once
// What a game's motion vectors are measured in: learned from how well they match the camera's own motion.
#include "shared/camera_check.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fw {

// Least-squares sums relating the game's motion vectors g to the camera-only motion c (uv per frame,
// towards the previous frame) over one game frame; the scale that maps g to uv is sum(g*c) / sum(g*g).
struct MotionFit {
    double gc[2] = {}, gg[2] = {}, cc[2] = {};
    double samples = 0, moving = 0;  // pixels used / pixels flagged as moving objects
    std::uint64_t frame = 0;         // the game frame the sums are from
};

// Scale that maps the game's motion vectors to uv (per axis), measured against the camera-only motion of
// every pixel. Only frames that fit almost perfectly count (cuts, camera animations and large moving
// areas do not), and the scale locks once several agree. Motion vectors in render pixels (Unreal) are
// recognised and then follow the render resolution, so DLSS preset changes need no relearning.
// A known scale gives way only in play and to a camera that really moves: behind a menu it can drift by under a pixel a frame
// beside motion vectors that do not belong to it, and ten such frames agree with each other on a wrong scale (E154).
struct MotionVectorScale {
    double quality = 0, moving_fraction = 0;
    bool valid = false, pixel_units = false;
    double locked[2] = {};     // uv per unit (generic) or +-1 per render pixel (pixel units)
    double candidate[2] = {};
    bool candidate_pixels = false;
    int agree = 0;
    // Returns true when the locked value changed.
    bool add(const MotionFit& f, double render_w, double render_h, bool in_play) {
        if (f.samples < 1000) return false;
        moving_fraction = f.moving / f.samples;
        const double motion = (f.cc[0] + f.cc[1]) / f.samples;
        if (motion < 1e-8) return false;  // camera nearly still: no information
        if (valid && (!in_play || motion < CameraCheck::kMinMotion)) return false;
        double scale[2], q = 1;
        for (int k = 0; k < 2; ++k) {
            if (f.gg[k] <= 0 || f.cc[k] <= 0) return false;
            scale[k] = f.gc[k] / f.gg[k];
            const double residual = scale[k] * scale[k] * f.gg[k] - 2 * scale[k] * f.gc[k] + f.cc[k];
            q = std::min(q, 1.0 - residual / f.cc[k]);
        }
        quality = q;
        if (q < 0.97) return false;
        const double px = scale[0] * render_w, py = scale[1] * render_h;
        const bool pixels = std::fabs(std::fabs(px) - 1) < 0.03 && std::fabs(std::fabs(py) - 1) < 0.03;
        double value[2] = {pixels ? (px > 0 ? 1.0 : -1.0) : scale[0], pixels ? (py > 0 ? 1.0 : -1.0) : scale[1]};
        // Other common conventions: motion vectors already in uv (scale 1, RE Engine) or in NDC (0.5).
        if (!pixels)
            for (const double unit : {1.0, 0.5})
                if (std::fabs(std::fabs(scale[0]) / unit - 1) < 0.05 && std::fabs(std::fabs(scale[1]) / unit - 1) < 0.05) {
                    value[0] = scale[0] > 0 ? unit : -unit;
                    value[1] = scale[1] > 0 ? unit : -unit;
                    break;
                }
        const bool same = candidate[0] != 0 && pixels == candidate_pixels &&
                          std::fabs(value[0] / candidate[0] - 1) < 0.05 && std::fabs(value[1] / candidate[1] - 1) < 0.05;
        agree = same ? agree + 1 : 1;
        if (!same) { candidate[0] = value[0]; candidate[1] = value[1]; candidate_pixels = pixels; }
        // Compared in uv units: the same scale can come out as "render pixels" in one window and as a
        // slightly different custom value in the next; only a real change (> 5%) relocks, or an exact
        // render-pixel match replacing a custom value.
        const double uv_new[2] = {pixels ? value[0] / render_w : value[0], pixels ? value[1] / render_h : value[1]};
        const double uv_old[2] = {pixel_units ? locked[0] / render_w : locked[0], pixel_units ? locked[1] / render_h : locked[1]};
        const bool differs = !valid || (pixels && !pixel_units) || std::fabs(uv_new[0] / uv_old[0] - 1) > 0.05 ||
                             std::fabs(uv_new[1] / uv_old[1] - 1) > 0.05;
        if (differs && agree >= (valid ? 10 : 3)) {
            locked[0] = candidate[0]; locked[1] = candidate[1]; pixel_units = candidate_pixels; valid = true;
            return true;
        }
        return false;
    }
    double scale(int axis, double render_size) const { return pixel_units ? locked[axis] / render_size : locked[axis]; }
};

}  // namespace fw
