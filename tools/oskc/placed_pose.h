// How a body that lies about was left (ACHR / REFR XRGD): a row for each of its nodes with a rigid body, in the tree's order.
#pragma once
#include <osk/types.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

constexpr size_t kPoseRow = 28; // u8 body part, 3 bytes of anything, f32 position[3], f32 turn[3]
struct PlacedPose { std::vector<u8> parts; std::vector<f32> at, turn; }; // in their parents
// The rows of an XRGD: false when it is none, or its root is further than `far` from where the reference is (somebody thrown about).
inline bool pose_rows(const u8 *p, size_t n, PlacedPose &o, f32 far = 8.f) {
    if (!n || n % kPoseRow) return false;
    for (size_t i = 0; i < n; i += kPoseRow) {
        f32 v[6];
        std::memcpy(v, p + i + 4, sizeof v);
        for (f32 f : v) if (!std::isfinite(f) || std::fabs(f) > 1e4f) return false;
        if (!i && std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) > far) return false;
        o.parts.push_back(p[i]);
        o.at.insert(o.at.end(), v, v + 3);
        o.turn.insert(o.turn.end(), v + 3, v + 6);
    }
    return true;
}
inline void quat_mul(const f32 p[4], const f32 c[4], f32 o[4]) {
    o[0] = p[3] * c[0] + p[0] * c[3] + p[1] * c[2] - p[2] * c[1];
    o[1] = p[3] * c[1] - p[0] * c[2] + p[1] * c[3] + p[2] * c[0];
    o[2] = p[3] * c[2] + p[0] * c[1] - p[1] * c[0] + p[2] * c[3];
    o[3] = p[3] * c[3] - p[0] * c[0] - p[1] * c[1] - p[2] * c[2];
}
// Rx(-x) Ry(-y) Rz(-z) on column vectors (TESV.exe 0xaab810) as a quaternion
inline void turn_quat(const f32 a[3], f32 q[4]) {
    const f32 x[4] = {-std::sin(a[0] * .5f), 0, 0, std::cos(a[0] * .5f)}, y[4] = {0, -std::sin(a[1] * .5f), 0, std::cos(a[1] * .5f)},
              z[4] = {0, 0, -std::sin(a[2] * .5f), std::cos(a[2] * .5f)};
    f32 t[4];
    quat_mul(x, y, t), quat_mul(t, z, q);
}
// Row i as the node's place in its parent (3x4, row-major)
inline void pose_local(const PlacedPose &o, size_t i, f32 m[12]) {
    f32 q[4];
    turn_quat(&o.turn[i * 3], q);
    const f32 x = q[0], y = q[1], z = q[2], w = q[3];
    const f32 r[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), o.at[i * 3], 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), o.at[i * 3 + 1],
                       2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), o.at[i * 3 + 2]};
    std::memcpy(m, r, sizeof r);
}
