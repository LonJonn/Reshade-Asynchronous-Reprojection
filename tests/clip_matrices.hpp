#pragma once
#include "presenter/pose.hpp"

// Clip transforms for synthetic camera fixtures.
namespace fw {
inline Mat4 mat_mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double v = 0;
            for (int k = 0; k < 4; ++k) v += double(a[i * 4 + k]) * double(b[k * 4 + j]);
            r[i * 4 + j] = static_cast<float>(v);
        }
    return r;
}
inline bool mat_inverse(const Mat4& m, Mat4& out) {
    double a[4][8];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j) a[i][j] = j < 4 ? double(m[i * 4 + j]) : (j - 4 == i ? 1.0 : 0.0);
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r) if (std::fabs(a[r][c]) > std::fabs(a[pivot][c])) pivot = r;
        if (std::fabs(a[pivot][c]) < 1e-12) return false;
        for (int j = 0; j < 8; ++j) std::swap(a[c][j], a[pivot][j]);
        const double d = a[c][c];
        for (int j = 0; j < 8; ++j) a[c][j] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != c) { const double f = a[r][c]; for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j]; }
    }
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<float>(a[i][j + 4]);
    return true;
}
// Displayed camera clip space -> rendered frame clip space for the camera's rotation only (translation
// removed): clip_t * P^-1 * V_t^-1 * V_s * P.
inline Mat4 clip_to_source_rotation(const Mat4& projection, const Mat4& view_target, const Mat4& view_source) {
    Mat4 inv_p{}, inv_vt{};
    Mat4 identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!mat_inverse(projection, inv_p) || !mat_inverse(view_target, inv_vt)) return identity;
    Mat4 rot = mat_mul(inv_vt, view_source);
    rot[12] = rot[13] = rot[14] = 0.0f; rot[3] = rot[7] = rot[11] = 0.0f; rot[15] = 1.0f;
    return mat_mul(mat_mul(inv_p, rot), projection);
}

// Rendered frame clip space (with depth) -> displayed camera clip space, rotation and movement:
// clip_s * P^-1 * V_s^-1 * V_t * P.
inline Mat4 clip_source_to_target(const Mat4& projection, const Mat4& view_source, const Mat4& view_target) {
    Mat4 inv_p{}, inv_vs{};
    Mat4 identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!mat_inverse(projection, inv_p) || !mat_inverse(view_source, inv_vs)) return identity;
    return mat_mul(mat_mul(mat_mul(inv_p, inv_vs), view_target), projection);
}
}  // namespace fw
