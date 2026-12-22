// asset/skin_view.h: a piece of a body is called outside only when every one of its skinned vertices is beyond the same side of
// the view, also when vertices are moved a little afterwards. Synthetic figure, no game data.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

extern "C" {
#include "asset/skin_view.h"
}

static int g_failures;
#define CHECK(c) \
    do { \
        if (!(c)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); g_failures++; } \
    } while (0)

static std::mt19937 rng(5);
static f32 rnd(f32 lo, f32 hi) { return lo + (hi - lo) * (f32)(rng() % 10001) / 10000.f; }

static void turn(f32 m[12], f32 yaw, f32 pitch, f32 s, f32 x, f32 y, f32 z) {
    const f32 cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const f32 r[12] = {cy * s, -sy * cp * s, sy * sp * s, x, sy * s, cy * cp * s, -cy * sp * s, y, 0, sp * s, cp * s, z};
    std::memcpy(m, r, sizeof r);
}

int main() {
    const u32 kBones = 6, kPer = 40, nv = kBones * kPer;
    std::vector<u8> m(sizeof(OskMeshHeader) + 2 * sizeof(OskSubmesh) + nv * 32);
    OskMeshHeader *h = (OskMeshHeader *)m.data();
    h->magic = OSK_MESH_MAGIC, h->version = OSK_MESH_VERSION, h->vertex_format = OSK_VF_SKINNED, h->vertex_stride = 32;
    h->vertex_count = nv, h->submesh_count = 2;
    for (int a = 0; a < 3; a++) h->pos_scale[a] = 0.01f, h->pos_bias[a] = 5.f;
    h->submesh_offset = sizeof *h, h->vertex_offset = h->submesh_offset + 2 * sizeof(OskSubmesh);
    OskSubmesh *sm = (OskSubmesh *)(m.data() + h->submesh_offset);
    sm[0].vertex_count = nv / 2, sm[1].vertex_first = nv / 2, sm[1].vertex_count = nv / 2;
    for (u32 v = 0; v < nv; v++) { // a column of limbs, each vertex held by its bone and a neighbour
        u8 *q = m.data() + h->vertex_offset + v * 32;
        const u32 b = v / kPer % (kBones / 2);
        const s16 p[3] = {(s16)rnd(-1500, 1500), (s16)rnd(-1500, 1500), (s16)((f32)b * 3000 + rnd(0, 3000))};
        std::memcpy(q, p, sizeof p);
        const u8 w = (u8)rnd(0, 255);
        q[24] = (u8)(b * 2 + 1), q[25] = (u8)((b + 1) % (kBones / 2) * 2 + 1), q[28] = (u8)(255 - w), q[29] = w; // odd bones only
        q[26] = 200; // no weight: must not count
    }
    OskSkinView *s = osk_skin_view_build(m.data(), (u32)m.size());
    CHECK(s && s->submeshes == 2);
    if (!s) return 1;
    u32 outside = 0, all_out = 0, wrong = 0;
    for (int i = 0; i < 20000; i++) {
        f32 world[12], bones[kBones][12], vp[16] = {0};
        turn(world, rnd(-3, 3), 0, rnd(0.8f, 1.2f), rnd(-600, 600), rnd(-600, 600), rnd(-200, 200));
        for (auto &b : bones) turn(b, rnd(-1, 1), rnd(-1, 1), 1.f, rnd(-20, 20), rnd(-20, 20), rnd(-20, 20));
        const f32 yaw = rnd(-3.2f, 3.2f), k = 1.5f; // clip x = across, y = up, w = ahead
        vp[0] = k * std::cos(yaw), vp[1] = -k * std::sin(yaw), vp[6] = k * 1.7f, vp[12] = std::sin(yaw), vp[13] = std::cos(yaw);
        vp[7] = rnd(-60, 60);
        OskRunView sides;
        osk_run_sides(&sides, vp);
        const u32 sub = (u32)i & 1u;
        const int said = osk_skin_view_outside(s, sub, &sides, world, bones[0]);
        u32 beyond = 15;
        for (u32 v = sm[sub].vertex_first; v < sm[sub].vertex_first + sm[sub].vertex_count; v++) {
            const u8 *q = m.data() + h->vertex_offset + v * 32;
            s16 sp[3];
            std::memcpy(sp, q, sizeof sp);
            f32 p[3], o[3] = {0, 0, 0}, w[3];
            for (int a = 0; a < 3; a++) p[a] = sp[a] * h->pos_scale[a] + h->pos_bias[a] + rnd(-4, 4); // moved a little
            for (int c = 0; c < 2; c++) {
                const f32 *b = bones[q[24 + c]];
                for (int a = 0; a < 3; a++) o[a] += q[28 + c] / 255.f * (b[a * 4] * p[0] + b[a * 4 + 1] * p[1] + b[a * 4 + 2] * p[2] + b[a * 4 + 3]);
            }
            for (int a = 0; a < 3; a++) w[a] = world[a * 4] * o[0] + world[a * 4 + 1] * o[1] + world[a * 4 + 2] * o[2] + world[a * 4 + 3];
            f32 cl[4];
            for (int a = 0; a < 4; a++) cl[a] = vp[a * 4] * w[0] + vp[a * 4 + 1] * w[1] + vp[a * 4 + 2] * w[2] + vp[a * 4 + 3];
            beyond &= (u32)(cl[3] + cl[0] < 0) | (u32)(cl[3] - cl[0] < 0) << 1 | (u32)(cl[3] + cl[1] < 0) << 2 | (u32)(cl[3] - cl[1] < 0) << 3;
        }
        outside += said != 0, all_out += beyond != 0, wrong += said && !beyond;
    }
    CHECK(!wrong && outside > all_out * 3 / 4);
    CHECK(!osk_skin_view_outside(s, 2, nullptr, nullptr, nullptr) && !osk_skin_view_outside(s, 0, nullptr, nullptr, nullptr));
    std::printf("skin_view_test: outside %u of %u pieces that are, %u wrongly, %d failures\n", outside, all_out, wrong, g_failures);
    std::free(s);
    h->vertex_format = OSK_VF_STATIC;
    CHECK(!osk_skin_view_build(m.data(), (u32)m.size()) && !osk_skin_view_build(m.data(), 40));
    return g_failures != 0;
}
