// asset/mesh_runs.h: cutting a mesh's index lists into runs changes nothing in the mesh, the boxes hold their triangles,
// and no triangle that touches the view is ever left out. Synthetic mesh, no game data.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

extern "C" {
#include "asset/mesh_runs.h"
}
#include "gfx/gfx_meshlod.h"

static int g_failures;
#define CHECK(c) \
    do { \
        if (!(c)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); g_failures++; } \
    } while (0)

static const u32 kGrid = 61; // vertices per side: 7,200 triangles
static std::mt19937 rng(7);

// Submesh 0: a bumpy sheet with two detail levels, the second being the first level's list again; 1: the same sheet blended;
// 2: too small for runs.
static std::vector<u8> make_mesh() {
    const u32 nv = kGrid * kGrid, nt = (kGrid - 1) * (kGrid - 1) * 2, stride = 20, small = 30;
    std::vector<u16> full, half;
    for (u32 y = 0; y + 1 < kGrid; y++)
        for (u32 x = 0; x + 1 < kGrid; x++) {
            const u16 a = (u16)(y * kGrid + x), b = (u16)(a + 1), c = (u16)(a + kGrid), d = (u16)(c + 1);
            for (u16 i : {a, b, c, b, d, c}) full.push_back(i);
            if (!((x + y) % 3)) for (u16 i : {a, d, c}) half.push_back(i);
        }
    CHECK(full.size() == nt * 3);
    OskMeshHeader h{};
    h.magic = OSK_MESH_MAGIC, h.version = OSK_MESH_VERSION, h.vertex_format = OSK_VF_STATIC, h.vertex_stride = (u16)stride;
    h.vertex_count = nv, h.submesh_count = 3, h.material_count = 2, h.flags = OSK_MESH_F_LODS;
    h.index_count = (u32)(full.size() * 2 + small * 3 + half.size());
    for (int a = 0; a < 3; a++) h.pos_scale[a] = a == 2 ? 0.002f : 0.05f, h.pos_bias[a] = a == 2 ? 40.f : -300.f;
    h.submesh_offset = sizeof h;
    h.material_offset = (h.submesh_offset + 3 * sizeof(OskSubmesh) + 7) & ~7u;
    h.vertex_offset = h.material_offset + 2 * sizeof(OskMaterial);
    h.index_offset = h.vertex_offset + nv * stride;
    h.reserved[0] = (h.index_offset + h.index_count * 2 + 15) & ~15u;
    const u32 lod_bytes = sizeof(OskMeshLodTable) + 6 * sizeof(OskMeshLodRange);
    std::vector<u8> m(h.reserved[0] + lod_bytes);
    std::memcpy(m.data(), &h, sizeof h);
    OskSubmesh sm[3]{};
    for (u32 i = 0; i < 3; i++) {
        sm[i].vertex_count = nv, sm[i].material = i == 1;
        sm[i].index_first = i * nt * 3, sm[i].index_count = i == 2 ? small * 3 : nt * 3;
    }
    std::memcpy(m.data() + h.submesh_offset, sm, sizeof sm);
    OskMaterial mt[2]{};
    mt[1].flags = OSK_MAT_ALPHA_BLEND;
    std::memcpy(m.data() + h.material_offset, mt, sizeof mt);
    for (u32 v = 0; v < nv; v++) {
        const s16 p[3] = {(s16)((int)(v % kGrid) * 400 - 12000), (s16)((int)(v / kGrid) * 400 - 12000), (s16)((int)(rng() % 60000) - 30000)};
        std::memcpy(m.data() + h.vertex_offset + v * stride, p, sizeof p);
    }
    u16 *ib = (u16 *)(m.data() + h.index_offset);
    std::copy(full.begin(), full.end(), ib);
    std::copy(full.begin(), full.end(), ib + nt * 3);
    std::copy(full.begin(), full.begin() + small * 3, ib + nt * 6);
    std::copy(half.begin(), half.end(), ib + nt * 6 + small * 3);
    OskMeshLodTable t{};
    t.magic = OSK_MESH_LOD_MAGIC, t.level_count = 2, t.submesh_count = 3, t.error[0] = 1.f, t.error[1] = 2.f;
    std::memcpy(m.data() + h.reserved[0], &t, sizeof t);
    OskMeshLodRange r[6]{};
    for (u32 l = 0; l < 2; l++) r[l * 3].index_first = nt * 6 + small * 3, r[l * 3].index_count = (u32)half.size();
    std::memcpy(m.data() + h.reserved[0] + sizeof t, r, sizeof r);
    return m;
}

using Tri = std::array<u16, 3>;
static std::vector<Tri> tris_of(const std::vector<u8> &m, u32 first, u32 count) {
    const OskMeshHeader *h = (const OskMeshHeader *)m.data();
    std::vector<Tri> t(count / 3);
    std::memcpy(t.data(), m.data() + h->index_offset + first * 2, count * 2);
    return t;
}

static void perspective(f32 vp[16], const f32 cam[3], f32 yaw, f32 pitch) { // looks along +y at yaw 0; clip w = the distance ahead
    const f32 cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), k = 1.6f, asp = 1.76f;
    const f32 r[3] = {cy, -sy, 0}, f[3] = {sy * cp, cy * cp, sp}, u[3] = {-sy * sp, -cy * sp, cp};
    for (int i = 0; i < 3; i++) vp[i] = r[i] * k, vp[4 + i] = u[i] * k * asp, vp[8 + i] = f[i], vp[12 + i] = f[i];
    for (int a = 0; a < 4; a++) vp[a * 4 + 3] = -(vp[a * 4] * cam[0] + vp[a * 4 + 1] * cam[1] + vp[a * 4 + 2] * cam[2]);
}

int main() {
    const std::vector<u8> before = make_mesh();
    std::vector<u8> m = before;
    const OskMeshHeader *h = (const OskMeshHeader *)m.data();
    const OskSubmesh *sm = (const OskSubmesh *)(m.data() + h->submesh_offset);
    const OskMeshLodRange *lr = osk_meshlod_ranges(osk_meshlod_table(h, (u32)m.size()));
    OskMeshRuns *r = osk_mesh_runs_build(m.data(), (u32)m.size());
    CHECK(r != nullptr);
    if (!r) return 1;
    CHECK(r->levels == 3 && r->submeshes == 3);
    const u32 *first = osk_mesh_runs_first(r);
    const OskMeshRun *run = osk_mesh_runs_run(r);
    CHECK((const u8 *)(run + first[9]) == (const u8 *)r + r->bytes);
    CHECK(first[3] == first[2] + 1); // too small: one box
    CHECK(first[4] - first[3] == first[7] - first[6]);
    CHECK(!std::memcmp(run + first[3], run + first[6], (first[4] - first[3]) * sizeof *run)); // one list under two levels
    u32 skipped = 0, asked = 0;
    for (u32 k = 0; k < 9; k++) {
        const u32 s = k % 3, f = k < 3 ? sm[s].index_first : lr[k - 3].index_first, n = k < 3 ? sm[s].index_count : lr[k - 3].index_count;
        std::vector<Tri> a = tris_of(before, f, n), b = tris_of(m, f, n);
        CHECK(a == b);
        const u32 nr = first[k + 1] - first[k];
        if (!nr) continue;
        CHECK(nr == (s == 2 ? 1 : (n / 3 + OSK_RUN_TRIS - 1) / OSK_RUN_TRIS));
        const u8 *vb = m.data() + h->vertex_offset;
        for (int view = 0; view < 300; view++) {
            auto rnd = [](f32 lo, f32 hi) { return lo + (hi - lo) * (f32)(rng() % 10001) / 10000.f; };
            const f32 cam[3] = {90000.f + rnd(-700, 700), -120000.f + rnd(-700, 700), 5000.f + rnd(-50, 400)};
            const f32 c = std::cos(0.7f) * 1.3f, q = std::sin(0.7f) * 1.3f;
            const f32 world[12] = {c, -q, 0, 90000.f, q, c, 0, -120000.f, 0, 0, 1.3f, 5000.f};
            f32 vp[16];
            perspective(vp, cam, rnd(-3.2f, 3.2f), rnd(-0.6f, 0.4f));
            OskRunView v;
            OskRunSpan sp[16];
            OskRunView sides;
            osk_run_sides(&sides, vp);
            osk_run_view(&v, &sides, world, h->pos_scale, h->pos_bias);
            const u32 cap = view % 5 ? 16 : 2, ns = osk_mesh_runs_visible(&v, run + first[k], nr, n, sp, cap);
            CHECK(ns <= cap && !!ns == osk_mesh_runs_any(&v, run + first[k], nr));
            std::vector<u8> drawn(n / 3);
            for (u32 i = 0; i < ns; i++) {
                CHECK(sp[i].count && sp[i].first % 3 == 0 && sp[i].count % 3 == 0 && sp[i].first + sp[i].count <= n);
                CHECK(!i || sp[i].first > sp[i - 1].first + sp[i - 1].count);
                for (u32 t = sp[i].first / 3; t < (sp[i].first + sp[i].count) / 3; t++) drawn[t] = 1;
            }
            u32 lost = 0;
            for (u32 t = 0; t < n / 3; t++) {
                asked++, skipped += !drawn[t];
                if (drawn[t]) continue;
                u32 out = 31;
                for (u16 i : b[t]) {
                    s16 pq[3];
                    std::memcpy(pq, vb + i * (u32)h->vertex_stride, sizeof pq);
                    double p[3], w[3], cl[4];
                    for (int a2 = 0; a2 < 3; a2++) p[a2] = (double)pq[a2] * h->pos_scale[a2] + h->pos_bias[a2];
                    for (int a2 = 0; a2 < 3; a2++) w[a2] = world[a2 * 4] * p[0] + world[a2 * 4 + 1] * p[1] + world[a2 * 4 + 2] * p[2] + world[a2 * 4 + 3];
                    for (int a2 = 0; a2 < 4; a2++) cl[a2] = vp[a2 * 4] * w[0] + vp[a2 * 4 + 1] * w[1] + vp[a2 * 4 + 2] * w[2] + vp[a2 * 4 + 3];
                    out &= (cl[3] + cl[0] < 0) | (cl[3] - cl[0] < 0) << 1 | (cl[3] + cl[1] < 0) << 2 | (cl[3] - cl[1] < 0) << 3 | (cl[3] < 0) << 4;
                }
                lost += !out;
            }
            CHECK(!lost);
        }
    }
    CHECK(skipped > asked / 4); // it does leave things out
    { // a tree: its boxes leave room for the wind, also where a flat side has no scale and at the ends of the range
        std::vector<u8> t = before;
        OskMeshHeader *th = (OskMeshHeader *)t.data();
        ((OskMaterial *)(t.data() + th->material_offset))[0].flags = OSK_MAT_TREE_ANIM;
        th->pos_scale[1] = 0.f;
        OskMeshRuns *w = osk_mesh_runs_build(t.data(), (u32)t.size());
        CHECK(w && w->bytes == r->bytes);
        const OskMeshRun *a0 = run, *b0 = w ? osk_mesh_runs_run(w) : run;
        for (u32 i = first[0]; w && i < first[1]; i++)
            for (int a = 0; a < 3; a++) {
                const f32 g = a == 1 ? 1e9f : OSK_RUN_SWAY / h->pos_scale[a];
                CHECK(b0[i].lo[a] == -32768 || (f32)(a0[i].lo[a] - b0[i].lo[a]) >= g);
                CHECK(b0[i].hi[a] == 32767 || (f32)(b0[i].hi[a] - a0[i].hi[a]) >= g);
            }
        for (u32 i = first[1]; w && i < first[2]; i++) CHECK(!std::memcmp(&a0[i], &b0[i], sizeof a0[i])); // the other material: as it was
        std::free(w);
    }
    { // spans within a part of the list
        const OskRunSpan in[3] = {{0, 30}, {60, 30}, {120, 60}};
        OskRunSpan out[3];
        CHECK(osk_mesh_runs_part(in, 3, 0, 180, out) == 3 && out[2].first == 120 && out[2].count == 60);
        CHECK(osk_mesh_runs_part(in, 3, 30, 30, out) == 0);
        CHECK(osk_mesh_runs_part(in, 3, 15, 60, out) == 2 && !out[0].first && out[0].count == 15 && out[1].first == 45 && out[1].count == 15);
        CHECK(osk_mesh_runs_part(in, 3, 150, 90, out) == 1 && !out[0].first && out[0].count == 30);
    }
    { // a sphere: inside, beyond or neither, against points on it
        const f32 cam[3] = {0, 0, 0};
        f32 vp[16];
        perspective(vp, cam, 0.4f, 0.1f);
        OskRunView sides;
        osk_run_sides(&sides, vp);
        u32 seen[3] = {0, 0, 0};
        for (int i = 0; i < 4000; i++) {
            auto rnd = [](f32 lo, f32 hi) { return lo + (hi - lo) * (f32)(rng() % 10001) / 10000.f; };
            const f32 c[3] = {rnd(-2000, 2000), rnd(-2000, 2000), rnd(-2000, 2000)}, rad = rnd(1, i % 2 ? 600 : 90);
            const int in = osk_run_sphere(&sides, c, rad);
            seen[in + 1]++;
            for (int k = 0; k < 40; k++) {
                f32 d[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
                const f32 l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (l < 0.1f) continue;
                f32 cl[4];
                for (int a = 0; a < 4; a++)
                    cl[a] = vp[a * 4] * (c[0] + d[0] / l * rad) + vp[a * 4 + 1] * (c[1] + d[1] / l * rad) + vp[a * 4 + 2] * (c[2] + d[2] / l * rad) + vp[a * 4 + 3];
                const bool vis = std::fabs(cl[0]) <= cl[3] && std::fabs(cl[1]) <= cl[3];
                CHECK(!(in < 0 && vis) && !(in > 0 && std::fabs(cl[0]) > cl[3] + 0.5f) && !(in > 0 && std::fabs(cl[1]) > cl[3] + 0.5f));
            }
        }
        CHECK(seen[0] > 100 && seen[1] > 100 && seen[2] > 100);
    }
    { // a part of a sun map: whatever has a corner in it, or reaches across it, is there
        const f32 half = 500.f, lm[12] = {0.8f / half, 0.6f / half, 0, 0.1f, -0.36f / half, 0.48f / half, 0.8f / half, -0.05f, 0, 0, 0, 0};
        const u32 n = sm[0].index_count, nr = first[1] - first[0];
        const std::vector<Tri> b = tris_of(m, sm[0].index_first, n);
        const u8 *vb = m.data() + h->vertex_offset;
        u32 left_out = 0, lost = 0;
        for (int t = 0; t < 16; t++) {
            const f32 rect[4] = {(f32)(t % 4) * 0.5f - 1.f, (f32)(t % 4) * 0.5f - 0.5f, (f32)(t / 4) * 0.5f - 1.f, (f32)(t / 4) * 0.5f - 0.5f};
            OskRunView v;
            OskRunSpan sp[64];
            osk_run_view_rect(&v, lm, rect, half, h->pos_scale, h->pos_bias);
            const u32 ns = osk_mesh_runs_visible(&v, run + first[0], nr, n, sp, 64);
            std::vector<u8> drawn(n / 3);
            for (u32 i = 0; i < ns; i++)
                for (u32 k = sp[i].first / 3; k < (sp[i].first + sp[i].count) / 3; k++) drawn[k] = 1;
            for (u32 k = 0; k < n / 3; k++) {
                if (drawn[k]) continue;
                left_out++;
                f32 lo[2] = {9, 9}, hi[2] = {-9, -9};
                for (u16 i : b[k]) {
                    s16 q[3];
                    std::memcpy(q, vb + i * (u32)h->vertex_stride, sizeof q);
                    for (int r2 = 0; r2 < 2; r2++) {
                        f32 c = lm[r2 * 4 + 3];
                        for (int a2 = 0; a2 < 3; a2++) c += lm[r2 * 4 + a2] * (q[a2] * h->pos_scale[a2] + h->pos_bias[a2]);
                        lo[r2] = std::min(lo[r2], c), hi[r2] = std::max(hi[r2], c);
                    }
                }
                lost += hi[0] >= rect[0] && lo[0] <= rect[1] && hi[1] >= rect[2] && lo[1] <= rect[3];
            }
        }
        CHECK(!lost);
        CHECK(left_out > 16 * n / 3 / 3); // (its runs are strips of whole rows)
    }
    std::printf("mesh_runs_test: %.0f%% of the triangles left out, %d failures\n", 100. * skipped / asked, g_failures);
    std::vector<u8> bad = before; // an index outside its vertices: no runs
    ((u16 *)(bad.data() + h->index_offset))[5] = 0xFFFF;
    CHECK(!osk_mesh_runs_build(bad.data(), (u32)bad.size()));
    CHECK(!osk_mesh_runs_build(bad.data(), 64));
    std::free(r);
    return g_failures != 0;
}
