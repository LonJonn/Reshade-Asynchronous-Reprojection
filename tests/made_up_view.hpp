#pragma once
// A made-up engine view for the adapters' tests: looking at yaw, pitch and roll (degrees), z up, yaw from x towards y.
#include "addon/adapters/toolkit/view.hpp"

namespace made_up {
using namespace fw;
using namespace fw::adapters::toolkit;

inline bool near_to(double a, double b, double by = 1e-9) { return std::fabs(a - b) <= by; }

inline EngineView looking(double yaw, double pitch, double roll = 0) {
    EngineView v;
    const auto ahead = [](double p, double y, double out[3]) {
        p *= kDegree; y *= kDegree;
        out[0] = std::cos(p) * std::cos(y); out[1] = std::cos(p) * std::sin(y); out[2] = std::sin(p);
    };
    double up[3], right[3];
    ahead(pitch, yaw, v.forward); ahead(pitch + 90, yaw, up); ahead(0, yaw + 90, right);
    const double c = std::cos(roll * kDegree), n = std::sin(roll * kDegree);
    for (int i = 0; i < 3; ++i) { v.right[i] = right[i] * c - up[i] * n; v.up[i] = up[i] * c + right[i] * n; }
    v.p00 = 1; v.p11 = 1.4;
    return v;
}
inline Camera camera_of(const EngineView& v) {
    Camera c{};
    for (int i = 0; i < 3; ++i) { c.fwd[i] = float(v.forward[i]); c.up[i] = float(v.up[i]); c.right[i] = float(v.right[i]); }
    return c;
}
inline double apart(const EngineView& a, const EngineView& b) { return std::max(angle_between(a.forward, b.forward), angle_between(a.up, b.up)); }

}  // namespace made_up
using namespace made_up;
