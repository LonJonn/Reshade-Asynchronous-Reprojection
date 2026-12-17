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

// At the image edge, tan(half FOV) = 1 / projection scale. The additional
// field of view can absorb this much uncertainty without forecasting it.
inline double beyond_margin(double forecast, double gain, double scale, double shown) {
    if (!(shown > 0 && shown < 1 && scale > 0 && std::fabs(gain) > 0)) return forecast;
    const double margin = std::atan(1.0 / scale) - std::atan(shown / scale);
    return std::copysign(std::max(0.0, std::fabs(forecast) - margin / std::fabs(gain)), forecast);
}

// One axis of the turn, counts. target and forecast come from view_target, so target - forecast is the measured part that passed
// its gates: zero on an axis it left out (pitch past its limit), whatever the unread counts. The forecast reported is the turn
// beyond that measured part after the margin, the cap and rounding - never the raw unread taken from a suppressed zero.
constexpr double kMaxTurn = 0.5;  // radians (a wild estimate is never turned further)
struct AxisTurn { double target; long counts; double angle; float forecast; };  // (target: after the margin, before cap and rounding)
inline AxisTurn axis_turn(double target, double forecast, double gain, double scale, double shown) {
    const double measured = target - forecast;
    target += beyond_margin(forecast, gain, scale, shown) - forecast;
    const double limit = std::floor(kMaxTurn / std::fabs(gain));
    const long counts = std::lround(std::clamp(target, -limit, limit));
    return {target, counts, counts * gain, float(counts - std::lround(std::clamp(measured, -limit, limit)))};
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
// taken at once (the sensitivity changes with the zoom).
// following(): the game is turning with the mouse - not an inventory's cursor or a cutscene: off after two moving frames in a
// row that did not turn as measured, on again at the first that does.
class Gain {
public:
    static constexpr int kKeep = 9, kNeed = 4;
    static constexpr long kCounts = 3;  // (fewer counts: too coarse to measure by)
    void add(long counts, double angle) {
        if (std::labs(counts) < kCounts) return;
        const bool moved = std::fabs(angle) > 1e-6;
        if (known()) {
            const double expected = gain() * counts;
            misses_ = moved && std::fabs(angle - expected) <= 0.5 * std::fabs(expected) ? 0 : misses_ + 1;
        }
        if (!moved) return;
        ratio_[next_++ % kKeep] = angle / counts;
        last_[0] = last_[1]; last_[1] = last_[2]; last_[2] = angle / counts;
        if (!known()) return;
        const double mean = (last_[0] + last_[1] + last_[2]) / 3.0;
        for (const double r : last_)
            if (std::fabs(r - mean) > 0.1 * std::fabs(mean)) return;
        if (std::fabs(mean - gain()) <= 0.2 * std::fabs(gain())) return;
        for (int i = 0; i < kNeed; ++i) ratio_[i] = mean;
        next_ = kNeed;
        misses_ = 0;
    }
    bool known() const { return next_ >= kNeed; }
    bool following() const { return known() && misses_ < 2; }
    double gain() const {
        if (!known()) return 0.0;
        double sorted[kKeep];
        const int n = next_ < kKeep ? next_ : kKeep;
        std::memcpy(sorted, ratio_, sizeof(double) * n);
        std::sort(sorted, sorted + n);
        return n % 2 ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]);
    }

private:
    double ratio_[kKeep] = {}, last_[3] = {};
    int next_ = 0, misses_ = 0;
};

}  // namespace fw::adapters::xray_view
