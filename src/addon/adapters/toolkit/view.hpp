#pragma once
// The adapters' toolkit: what holds for any engine, as plain values so the tests can run it (tests/adapters/toolkit_tests.cpp). No engine's or
// game's names, offsets or hooks in here: an adapter reads its engine and hands the numbers over.
//
// This file: the engine's view, and the places of things that hang on it - turned, and seen from the camera.
//
// Conventions. A view is three unit axes in the world - right, up, forward - and where it stands, so it does not matter which hand the
// world's axes are of. Lengths are the engine's own units throughout (Unreal's centimetres, X-Ray's metres): only what says so assumes one.
// Angles are radians where not named degrees. A positive turn is yaw to the right and pitch up; which axis is the world's up is an argument
// (Up). Each up names its yaw: about z from x towards y (Unreal), about y from z towards x (X-Ray).
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace fw::adapters::toolkit {

constexpr double kDegree = 3.14159265358979323846 / 180;
inline double wrapped_degrees(double a) { return a - 360 * std::floor((a + 180) / 360); }

// The view the engine made on its game thread, in the world's axes and the engine's units.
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

// A model's place in the world: a quaternion, a move, a scale, 32 bytes each (as Unreal's FTransform, which is read straight into it).
struct Pose { double q[4], t[3], pad0, s[3], pad1; };
static_assert(sizeof(Pose) == 96);
inline bool plausible(const Pose& p) {
    const double n = p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3];
    if (!(std::fabs(n - 1) < 1e-4)) return false;
    for (int i = 0; i < 3; ++i) if (!(std::fabs(p.t[i]) < 1e8) || !(std::fabs(p.s[i]) > 1e-3 && std::fabs(p.s[i]) < 1e3)) return false;
    return true;
}
struct Seen { double at[3], x[3], z[3]; };  // position, and the model's x and z axes: right, up, forward of the camera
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
enum class Up { kY = 1, kZ = 2 };  // (the world's axis)
inline Rotation turn_of(const double forward[3], double yaw, double pitch, Up world_up) {
    const int up = int(world_up), a = (up + 1) % 3, b = (up + 2) % 3;  // (yaw goes from a towards b)
    const double level = std::hypot(forward[a], forward[b]);
    double p[3] = {}, y[3] = {}, w = 1;
    if (level > 1e-6) {
        p[a] = forward[b] / level * std::sin(pitch / 2);
        p[b] = -forward[a] / level * std::sin(pitch / 2);
        w = std::cos(pitch / 2);
    }
    y[up] = std::sin(yaw / 2);
    return Rotation{y[0], y[1], y[2], std::cos(yaw / 2)} * Rotation{p[0], p[1], p[2], w};
}
inline EngineView turned(const EngineView& v, const Rotation& by) {
    EngineView r = v;
    rotate(by, v.right, r.right);
    rotate(by, v.up, r.up);
    rotate(by, v.forward, r.forward);
    return r;
}
// A model's place turned with the view, about where the view stands.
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
