#pragma once
// The X-Ray view turn's arithmetic (xray_view.cpp), plain values so the tests can run it. X-Ray's Fmatrix: row vectors, a
// world point p in view space is p * view; full transform = view * projection. The view matrix's columns are the camera's
// right, up and forward, its last row -position in that basis. World up is +y.
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace fw::adapters::xray_view {

struct Matrix { float m[4][4]; };
struct Vec { double x, y, z; };

inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator*(Vec a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

inline Vec column(const Matrix& v, int c) { return {v.m[0][c], v.m[1][c], v.m[2][c]}; }
inline ViewAxes axes(const Matrix& m) {
    ViewAxes a{};
    for (int i = 0; i < 3; ++i) {
        a.right[i] = m.m[i][0]; a.up[i] = m.m[i][1]; a.fwd[i] = m.m[i][2];
    }
    return a;
}

inline bool valid_view(const Matrix& m) {
    for (const auto& row : m.m)
        for (float v : row) if (!std::isfinite(v)) return false;
    for (int i = 0; i < 3; ++i)
        for (int j = i; j < 3; ++j)
            if (std::fabs(dot(column(m, i), column(m, j)) - (i == j ? 1.0 : 0.0)) > 0.001) return false;
    return true;
}

inline Vec camera_position(const Matrix& v) {
    return (column(v, 0) * v.m[3][0] + column(v, 1) * v.m[3][1] + column(v, 2) * v.m[3][2]) * -1.0;
}

inline Matrix view_from(Vec right, Vec up, Vec forward, Vec position) {
    const Vec basis[3] = {right, up, forward};
    Matrix v{};
    for (int c = 0; c < 3; ++c) {
        v.m[0][c] = float(basis[c].x); v.m[1][c] = float(basis[c].y); v.m[2][c] = float(basis[c].z);
        v.m[3][c] = float(-dot(basis[c], position));
    }
    v.m[3][3] = 1.0f;
    return v;
}

// The camera turned where it stands: yaw about world up (positive: towards +x from +z), then pitch towards world up.
inline Matrix turned(const Matrix& v, double yaw, double pitch) {
    const Vec position = camera_position(v);
    const double cy = std::cos(yaw), sy = std::sin(yaw);
    Vec b[3];
    for (int c = 0; c < 3; ++c) {
        const Vec a = column(v, c);
        b[c] = {a.x * cy + a.z * sy, a.y, -a.x * sy + a.z * cy};
    }
    const Vec f = b[2];
    Vec n = Vec{0, 1, 0} + f * -f.y;  // (up, square to forward)
    const double length = std::sqrt(dot(n, n));
    if (pitch != 0.0 && length > 1e-4) {
        n = n * (1.0 / length);
        const Vec axis = cross(f, n);
        const double cp = std::cos(pitch), sp = std::sin(pitch);
        for (Vec& a : b) a = a * cp + cross(axis, a) * sp + axis * (dot(axis, a) * (1.0 - cp));
    }
    return view_from(b[0], b[1], b[2], position);
}

inline Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double s = 0;
            for (int k = 0; k < 4; ++k) s += double(a.m[i][k]) * b.m[k][j];
            r.m[i][j] = float(s);
        }
    return r;
}

inline bool inverse(const Matrix& in, Matrix& out) {
    double a[4][8] = {};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) a[i][j] = in.m[i][j];
        a[i][4 + i] = 1.0;
    }
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int i = c + 1; i < 4; ++i) if (std::fabs(a[i][c]) > std::fabs(a[pivot][c])) pivot = i;
        if (!std::isfinite(a[pivot][c]) || std::fabs(a[pivot][c]) < 1e-20) return false;
        for (int j = 0; j < 8; ++j) std::swap(a[c][j], a[pivot][j]);
        const double d = a[c][c];
        for (int j = 0; j < 8; ++j) a[c][j] /= d;
        for (int i = 0; i < 4; ++i) {
            if (i == c) continue;
            const double f = a[i][c];
            for (int j = 0; j < 8; ++j) a[i][j] -= f * a[c][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            out.m[i][j] = float(a[i][4 + j]);
            if (!std::isfinite(out.m[i][j])) return false;
        }
    return true;
}

// Element-wise, relative to the element's size (at least 1).
inline bool close(const Matrix& a, const Matrix& b, double tolerance) {
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            if (!(std::fabs(double(a.m[i][j]) - b.m[i][j]) <= tolerance * std::max(1.0, std::fabs(double(b.m[i][j]))))) return false;
    return true;
}

inline double yaw_of(Vec forward) { return std::atan2(forward.x, forward.z); }
inline double pitch_of(Vec forward) { return std::asin(std::clamp(forward.y, -1.0, 1.0)); }
inline double wrapped(double a) {
    constexpr double pi = 3.14159265358979;
    while (a > pi) a -= 2 * pi;
    while (a < -pi) a += 2 * pi;
    return a;
}

// Radians of camera turn per mouse count, one axis, from what the game itself did: each frame's turn of its aim against the
// counts it read. The median of the last kKeep frames that moved; three in a row that agree with each other and not with it are
// taken at once (a sensitivity changed). X-Ray turns in proportion to the field of view: what is measured is the turn per count and radian of
// it, so a zoom, on its way too, is right at once (E097: 63.1 and 75 degrees, gains 0.841 of each other as they are).
// following(): the game is turning with the mouse - not an inventory's cursor or a cutscene: off after two moving frames in a
// row that did not turn as measured, on again at the first that does.
class Gain {
public:
    static constexpr int kKeep = 9, kNeed = 4;
    static constexpr long kCounts = 3;  // (fewer counts: too coarse to measure by)
    void zoom(double fov) { if (fov > 0.01 && fov < 3.0) fov_ = fov; }  // (radians, before the frame's add)
    void add(long counts, double angle) {
        if (std::labs(counts) < kCounts) return;
        angle /= fov_;
        const bool moved = std::fabs(angle) > 1e-6;
        if (known()) {
            const double expected = base() * counts;
            misses_ = moved && std::fabs(angle - expected) <= 0.5 * std::fabs(expected) ? 0 : misses_ + 1;
        }
        if (!moved) return;
        ratio_[next_++ % kKeep] = angle / counts;
        last_[0] = last_[1]; last_[1] = last_[2]; last_[2] = angle / counts;
        if (!known()) return;
        const double mean = (last_[0] + last_[1] + last_[2]) / 3.0;
        for (const double r : last_)
            if (std::fabs(r - mean) > 0.1 * std::fabs(mean)) return;
        if (std::fabs(mean - base()) <= 0.2 * std::fabs(base())) return;
        for (int i = 0; i < kNeed; ++i) ratio_[i] = mean;
        next_ = kNeed;
        misses_ = 0;
    }
    bool known() const { return next_ >= kNeed; }
    bool following() const { return known() && misses_ < 2; }
    float told() const { return following() ? float(gain()) : 0.0f; }  // CameraUpdate::turn_per_count (0: not known now)
    double gain() const { return base() * fov_; }

private:
    double base() const {
        if (!known()) return 0.0;
        double sorted[kKeep];
        const int n = next_ < kKeep ? next_ : kKeep;
        std::memcpy(sorted, ratio_, sizeof(double) * n);
        std::sort(sorted, sorted + n);
        return n % 2 ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]);
    }
    double fov_ = 1.0;
    double ratio_[kKeep] = {}, last_[3] = {};
    int next_ = 0, misses_ = 0;
};

// Whether the game has stopped turning with the mouse: a menu, an inventory, a cutscene (E107, Shared::game_play). X-Ray turns by the counts in
// the very frame that reads them, so three it did not turn by at all are enough - the presenter's own judge, for any game, waits for 40 counts
// and 0.15 s, and the picture went on turning behind the inventory until then. Over at the first turn, or once the camera has gone on for a while with the mouse at rest: walking on with
// the inventory open is no play, and a step alone ending it had the picture turn and stop 15 times within a second (E108).
// (7 recorded sessions, 130193 frames: 256 menus told, no frame in play looked at was taken for one)
class IgnoredMouse {
public:
    static constexpr long kIgnored = 3;
    static constexpr int kWalked = 12;  // frames
    static constexpr double kDrift = 5e-5;  // radians a frame: a cutscene's camera drifting; one count turns it by 1.7e-4 and more, scoped too
    // One frame: the counts read, how far the aim turned (radians) and the camera moved (metres), and where the aim's pitch is.
    bool add(long dx, long dy, double yaw, double pitch, double moved, double at_pitch) {
        // (vertical counts alone say nothing near straight up or down, where the game stops turning)
        const long counts = std::labs(dx) + (std::fabs(at_pitch) < 1.0 ? std::labs(dy) : 0);
        walked_ = moved > 0.003 && !counts ? walked_ + 1 : 0;
        if (std::fabs(yaw) > kDrift || std::fabs(pitch) > kDrift || walked_ >= kWalked) ignored_ = 0;
        else if (ignored_ < kIgnored) ignored_ += counts;
        return ignored_ >= kIgnored;
    }
    void reset() { ignored_ = 0; walked_ = 0; }

private:
    long ignored_ = 0;
    int walked_ = 0;
};

// Whether a frame no mouse was read for is one X-Ray warms a level up with, behind the loading screen (E113; dwPrecacheFrame): it looks along
// (sin, 0, cos), a turn of 6 degrees a frame. The presenter's own judge takes a camera that turns for play, and dragged the loading screen about.
inline bool loading_view(const Vec& forward) { return std::fabs(forward.y) < 1e-5; }

}  // namespace fw::adapters::xray_view
