#pragma once
// The engine's view, and the places of things that hang on it, as plain values: turned, and seen from the camera.
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace fw::adapters::toolkit {

constexpr double kDegree = 3.14159265358979323846 / 180;
inline double wrapped_degrees(double a) { return a - 360 * std::floor((a + 180) / 360); }

// The view the engine made on its game thread, in the world's axes (x forward, y right, z up; centimetres).
struct EngineView {
    std::uint64_t seq = 0;  // 1, 2, ...; 0: none
    std::int64_t qpc = 0;
    double origin[3]{}, right[3]{}, up[3]{}, forward[3]{};
    double p00 = 0, p11 = 0;  // the projection's scale
};

template <class A, class B> double angle_between(const A* a, const B* b) {
    double c[3] = {a[1] * double(b[2]) - a[2] * double(b[1]), a[2] * double(b[0]) - a[0] * double(b[2]), a[0] * double(b[1]) - a[1] * double(b[0])};
    return std::atan2(std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), a[0] * double(b[0]) + a[1] * double(b[1]) + a[2] * double(b[2]));
}

// A component's place in the world (FTransform: a quaternion, a move, a scale, 32 bytes each), as the camera sees it.
struct Pose { double q[4], t[3], pad0, s[3], pad1; };
static_assert(sizeof(Pose) == 96);
inline bool plausible(const Pose& p) {
    const double n = p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3];
    if (!(std::fabs(n - 1) < 1e-4)) return false;
    for (int i = 0; i < 3; ++i) if (!(std::fabs(p.t[i]) < 1e8) || !(std::fabs(p.s[i]) > 1e-3 && std::fabs(p.s[i]) < 1e3)) return false;
    return true;
}
struct Seen { double at[3], x[3], z[3]; };  // position, and the component's x and z axes: right, up, forward of the camera
inline Seen seen_from(const EngineView& v, const Pose& p) {
    const double x = p.q[0], y = p.q[1], z = p.q[2], w = p.q[3];
    const double ax[3] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)};
    const double az[3] = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
    const double d[3] = {p.t[0] - v.origin[0], p.t[1] - v.origin[1], p.t[2] - v.origin[2]};
    Seen s{};
    const double* axes[3] = {v.right, v.up, v.forward};
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) { s.at[i] += d[k] * axes[i][k]; s.x[i] += ax[k] * axes[i][k]; s.z[i] += az[k] * axes[i][k]; }
    return s;
}

struct Rotation { double x = 0, y = 0, z = 0, w = 1; };
inline Rotation operator*(const Rotation& a, const Rotation& b) {  // (b first, then a)
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline void rotate(const Rotation& q, const double v[3], double out[3]) {
    const double t[3] = {2 * (q.y * v[2] - q.z * v[1]), 2 * (q.z * v[0] - q.x * v[2]), 2 * (q.x * v[1] - q.y * v[0])};
    const double r[3] = {v[0] + q.w * t[0] + q.y * t[2] - q.z * t[1], v[1] + q.w * t[1] + q.z * t[0] - q.x * t[2],
                         v[2] + q.w * t[2] + q.x * t[1] - q.y * t[0]};
    std::copy(r, r + 3, out);
}
// The turn that adds yaw and pitch (radians) to a view looking along `forward`, whatever its roll: pitch about the level axis to its
// right, then yaw about the world's up.
inline Rotation turn_of(const double forward[3], double yaw, double pitch) {
    const double level = std::hypot(forward[0], forward[1]);
    Rotation p;
    if (level > 1e-6) p = {forward[1] / level * std::sin(pitch / 2), -forward[0] / level * std::sin(pitch / 2), 0, std::cos(pitch / 2)};
    return Rotation{0, 0, std::sin(yaw / 2), std::cos(yaw / 2)} * p;
}
inline EngineView turned(const EngineView& v, const Rotation& by) {
    EngineView r = v;
    rotate(by, v.right, r.right);
    rotate(by, v.up, r.up);
    rotate(by, v.forward, r.forward);
    return r;
}
// A component's place turned with the view.
inline Pose turned(const Pose& p, const double origin[3], const Rotation& by) {
    Pose r = p;
    const double d[3] = {p.t[0] - origin[0], p.t[1] - origin[1], p.t[2] - origin[2]};
    rotate(by, d, r.t);
    for (int i = 0; i < 3; ++i) r.t[i] += origin[i];
    const Rotation q = by * Rotation{p.q[0], p.q[1], p.q[2], p.q[3]};
    const double n = 1 / std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    r.q[0] = q.x * n; r.q[1] = q.y * n; r.q[2] = q.z * n; r.q[3] = q.w * n;
    return r;
}
inline ViewAxes axes_of(const EngineView& v) {
    ViewAxes a{};
    for (int i = 0; i < 3; ++i) { a.right[i] = float(v.right[i]); a.up[i] = float(v.up[i]); a.fwd[i] = float(v.forward[i]); }
    return a;
}

}  // namespace fw::adapters::toolkit
