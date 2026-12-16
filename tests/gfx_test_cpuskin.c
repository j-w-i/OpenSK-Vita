/* Host test: T-NEON ARM NEON CPU skinning + skinned-actor point-light sphere culling (engine/gfx/gfx_cpuskin.h).
 * Verifies:
 *   1. NEON path matches scalar reference across 1/2/3/4-bone weights, hair tinting, tangent on/off,
 *      degenerate normals, out-of-range bone indices, and odd vertex counts.
 *   2. CPU-skinned OSK_VF_STATIC_NM + dynamic out_pos_scale + uDraw[8] clip transform matches direct
 *      float32 GPU shader skinning math (inc_litnm_vert.cg), including large ±1200u giant/dragon coords.
 *   3. Conservative skinned-actor point-light sphere culling (osk_actor_pl_sphere_hit) across inside,
 *      outside, scaled, multi-light, and unknown-sphere cases.
 *   4. Prints HOST-only NEON vs scalar throughput (label: HOST). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gfx/gfx_cpuskin.h"
#include "gfx/gfx_drawblock.h"
#include "shaders/shader_abi.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static u32 s_rng = 0xC0FFEE11u;
static u32 rndu(void) { s_rng = s_rng * 1664525u + 1013904223u; return s_rng; }
static f32 rnd(void) { return (f32)(rndu() >> 8) / 16777216.0f; }
static f32 rnds(void) { return rnd() * 2.0f - 1.0f; }

static f32 dot3(const f32 *a, const f32 *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void norm3(f32 *v) { f32 l = sqrtf(dot3(v, v)); if (l > 0.0f) { v[0] /= l; v[1] /= l; v[2] /= l; } }
static void cross3(const f32 *a, const f32 *b, f32 *o) {
    o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
}
static void rnd_unit(f32 *v) { do { v[0] = rnds(); v[1] = rnds(); v[2] = rnds(); } while (dot3(v, v) < 0.05f); norm3(v); }

static void rnd_bone(f32 *m, f32 max_t) {
    f32 a[3], b[3], c[3];
    rnd_unit(a);
    rnd_unit(b);
    cross3(a, b, c); norm3(c);
    cross3(c, a, b);
    for (int r = 0; r < 3; r++) {
        m[r * 4 + 0] = a[r];
        m[r * 4 + 1] = b[r];
        m[r * 4 + 2] = c[r];
        m[r * 4 + 3] = rnds() * max_t;
    }
}

static void fill_verts(OskVertSkinned *v, u32 n, u32 nb, int include_edges) {
    for (u32 i = 0; i < n; i++) {
        v[i].pos[0] = (s16)(rnds() * 32000.0f);
        v[i].pos[1] = (s16)(rnds() * 32000.0f);
        v[i].pos[2] = (s16)(rnds() * 32000.0f);
        v[i].pos[3] = 0;
        f32 nr[3], tn[3];
        rnd_unit(nr);
        rnd_unit(tn);
        for (int c = 0; c < 3; c++) {
            v[i].nrm[c] = (s8)(nr[c] * 127.0f);
            v[i].tan[c] = (s8)(tn[c] * 127.0f);
        }
        v[i].nrm[3] = 0;
        v[i].tan[3] = (i & 1u) ? 127 : -127;
        v[i].uv[0] = (u16)(rndu() & 0xFFFFu);
        v[i].uv[1] = (u16)(rndu() & 0xFFFFu);
        v[i].col[0] = (u8)(rndu() & 0xFFu);
        v[i].col[1] = (u8)(rndu() & 0xFFu);
        v[i].col[2] = (u8)(rndu() & 0xFFu);
        v[i].col[3] = (u8)(rndu() & 0xFFu);

        for (int k = 0; k < 4; k++) v[i].bone_idx[k] = (u8)(rndu() % nb);

        u32 mode = i % 100u;
        if (include_edges && i < 8u) {
            if (i == 0) { /* 1-bone unit weight */
                v[i].bone_wt[0] = 255; v[i].bone_wt[1] = v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            } else if (i == 1) { /* 1-bone non-unit weight */
                v[i].bone_wt[0] = 200; v[i].bone_wt[1] = v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            } else if (i == 2) { /* 2-bone */
                v[i].bone_wt[0] = 155; v[i].bone_wt[1] = 100; v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            } else if (i == 3) { /* 3-bone */
                v[i].bone_wt[0] = 120; v[i].bone_wt[1] = 80; v[i].bone_wt[2] = 55; v[i].bone_wt[3] = 0;
            } else if (i == 4) { /* 4-bone */
                v[i].bone_wt[0] = 90; v[i].bone_wt[1] = 70; v[i].bone_wt[2] = 55; v[i].bone_wt[3] = 40;
            } else if (i == 5) { /* degenerate zero normal and tangent */
                v[i].nrm[0] = v[i].nrm[1] = v[i].nrm[2] = 0;
                v[i].tan[0] = v[i].tan[1] = v[i].tan[2] = 0;
                v[i].bone_wt[0] = 255; v[i].bone_wt[1] = v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            } else if (i == 6) { /* out-of-range bone indices (clamped safely to 0) */
                v[i].bone_idx[0] = 250; v[i].bone_idx[1] = 255;
                v[i].bone_wt[0] = 128; v[i].bone_wt[1] = 127; v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            } else { /* all-zero weights edge case */
                v[i].bone_wt[0] = v[i].bone_wt[1] = v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
            }
        } else if (mode < 73u) { /* actors_npc.osk distribution: 73% 1w, 18% 2w, 7% 3w, 2% 4w */
            v[i].bone_wt[0] = 255; v[i].bone_wt[1] = v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
        } else if (mode < 91u) {
            u8 w0 = (u8)(1 + (rndu() % 254u));
            v[i].bone_wt[0] = w0; v[i].bone_wt[1] = (u8)(255u - w0); v[i].bone_wt[2] = v[i].bone_wt[3] = 0;
        } else if (mode < 98u) {
            v[i].bone_wt[0] = 120; v[i].bone_wt[1] = 85; v[i].bone_wt[2] = 50; v[i].bone_wt[3] = 0;
        } else {
            v[i].bone_wt[0] = 100; v[i].bone_wt[1] = 75; v[i].bone_wt[2] = 50; v[i].bone_wt[3] = 30;
        }
    }
}

static void test_neon_vs_ref(void) {
    static const u32 counts[] = {0, 1, 2, 3, 4, 7, 15, 16, 63, 257};
    f32 bones[32 * 12];
    for (u32 b = 0; b < 32; b++) rnd_bone(&bones[b * 12], 80.0f);
    const f32 sc[3] = {0.004f, 0.005f, 0.006f}, bi[3] = {1.5f, -3.0f, 64.0f};
    const f32 hair_tints[3][3] = {{0.25f, 0.15f, 0.08f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};

    OskCpuSkinPalette pal;
    f32 out_sc[3];
    osk_cpuskin_prep_palette(&pal, bones, 32, sc, bi, out_sc);

    int max_p = 0, max_n = 0, max_t = 0;
    for (size_t ci = 0; ci < sizeof(counts) / sizeof(counts[0]); ci++) {
        u32 n = counts[ci];
        OskVertSkinned *src = (OskVertSkinned *)calloc(n ? n : 1, sizeof *src);
        OskVertStaticNm *dn = (OskVertStaticNm *)calloc(n ? n : 1, sizeof *dn);
        OskVertStaticNm *dr = (OskVertStaticNm *)calloc(n ? n : 1, sizeof *dr);
        fill_verts(src, n, 32, 1);

        for (int skin_tan = 0; skin_tan <= 1; skin_tan++) {
            for (int ht = -1; ht < 3; ht++) {
                const f32 *tint = ht < 0 ? NULL : hair_tints[ht];
                memset(dn, 0xA5, (n ? n : 1) * sizeof *dn);
                memset(dr, 0x5A, (n ? n : 1) * sizeof *dr);
                osk_cpuskin_submesh(src, dn, n, &pal, skin_tan, tint);
                osk_cpuskin_submesh_ref(src, dr, n, &pal, skin_tan, tint);
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
                { /* T-NEON2: the stall-free kernel is bit-identical to the v1 NEON kernel (and writes exactly n verts) */
                    OskVertStaticNm *d1 = (OskVertStaticNm *)malloc((n + 1) * sizeof *d1);
                    memset(d1, 0x3C, (n + 1) * sizeof *d1);
                    osk_cpuskin_submesh_v1(src, d1, n, &pal, skin_tan, tint);
                    CHECK(memcmp(d1, dn, n * sizeof *dn) == 0);
                    OskVertStaticNm *d2 = (OskVertStaticNm *)malloc((n + 1) * sizeof *d2);
                    memset(d2, 0x3C, (n + 1) * sizeof *d2);
                    osk_cpuskin_submesh(src, d2, n, &pal, skin_tan, tint);
                    const u8 *tail = (const u8 *)(d2 + n);
                    for (u32 b = 0; b < sizeof *d2; b++) CHECK(tail[b] == 0x3C); /* no write past vertex n-1 */
                    free(d1);
                    free(d2);
                }
#endif

                for (u32 i = 0; i < n; i++) {
                    for (int c = 0; c < 3; c++) {
                        int dp = abs((int)dn[i].pos[c] - (int)dr[i].pos[c]);
                        int dnr = abs((int)dn[i].nrm[c] - (int)dr[i].nrm[c]);
                        int dt = abs((int)dn[i].tan[c] - (int)dr[i].tan[c]);
                        if (dp > max_p) max_p = dp;
                        if (dnr > max_n) max_n = dnr;
                        if (dt > max_t) max_t = dt;
                    }
                    CHECK(dn[i].pos[3] == 0 && dr[i].pos[3] == 0);
                    CHECK(dn[i].nrm[3] == 0 && dr[i].nrm[3] == 0);
                    CHECK(dn[i].uv[0] == src[i].uv[0] && dn[i].uv[1] == src[i].uv[1]);
                    CHECK(memcmp(dn[i].col, dr[i].col, 4) == 0);
                    CHECK(dn[i].col[3] == src[i].col[3]);
                    if (skin_tan) CHECK(dn[i].tan[3] == src[i].tan[3]);
                    else CHECK(dn[i].tan[0] == 0 && dn[i].tan[1] == 0 && dn[i].tan[2] == 0 && dn[i].tan[3] == 0);
                }
            }
        }
        free(src);
        free(dn);
        free(dr);
    }
    CHECK(max_p <= 1);
    CHECK(max_n <= 1);
    CHECK(max_t <= 1);
    printf("HOST test_neon_vs_ref (%s): max_pos_diff=%d LSB, max_nrm_diff=%d LSB, max_tan_diff=%d LSB\n",
           osk_cpuskin_is_neon() ? "NEON" : "scalar", max_p, max_n, max_t);
}

static void test_ground_truth_and_giant_bounds(void) {
    /* Verify direct float32 shader math parity on both human-scale and ±1200u giant/dragon-scale meshes,
     * plus clip-space parity when composed with osk_drawblock_build(). */
    const f32 cases[2][7] = {
        /* human NPC: scale ~0.004, bias z=64, max bone translation 50 */
        {0.004f, 0.004f, 0.0045f, 0.0f, 0.0f, 64.0f, 50.0f},
        /* dragon/giant: coord range ~±1200u (would overflow fixed 1/64 s16 scale!) */
        {0.032f, 0.032f, 0.032f, 10.0f, -20.0f, 200.0f, 250.0f},
    };
    f32 max_pos_err = 0.0f, max_nrm_err = 0.0f, max_clip_err = 0.0f;

    /* Simple camera-relative VP matrix for clip-space parity check */
    f32 vpc[16] = {0.8f, 0.1f, -0.2f, 10.0f, -0.1f, 1.2f, 0.05f, -5.0f, 0.02f, -0.03f, 0.99f, 50.0f, 0.0f, 0.0f, 1.0f, 300.0f};
    f32 sun[3] = {0.57735f, 0.57735f, 0.57735f};
    f32 amb[12] = {0.1f, 0, 0, 0.2f, 0, 0.1f, 0, 0.2f, 0, 0, 0.1f, 0.2f};
    f32 cam[3] = {21500.0f, -45000.0f, 450.0f};
    OskDrawBlockFrame dbf;
    osk_drawblock_frame(&dbf, (const f32(*)[4])vpc, sun, (const f32(*)[4])amb, cam);
    f32 world[12];
    rnd_bone(world, 200.0f);
    world[3] += cam[0]; world[7] += cam[1]; world[11] += cam[2];

    for (int ci = 0; ci < 2; ci++) {
        const f32 sc[3] = {cases[ci][0], cases[ci][1], cases[ci][2]};
        const f32 bi[3] = {cases[ci][3], cases[ci][4], cases[ci][5]};
        const f32 max_t = cases[ci][6];

        f32 bones[16 * 12];
        for (u32 b = 0; b < 16; b++) rnd_bone(&bones[b * 12], max_t);

        OskVertSkinned src[256];
        OskVertStaticNm dst[256];
        fill_verts(src, 256, 16, 0);

        OskCpuSkinPalette pal;
        f32 out_sc[3];
        osk_cpuskin_prep_palette(&pal, bones, 16, sc, bi, out_sc);
        osk_cpuskin_submesh(src, dst, 256, &pal, 1, NULL);

        f32 blk[OSK_D_COUNT * 4];
        const f32 zero3[3] = {0, 0, 0};
        osk_drawblock_build(blk, OSK_D_COUNT, &dbf, world, out_sc, zero3);

        for (u32 i = 0; i < 256; i++) {
            /* Ensure zero s16 saturation on valid weights */
            for (int c = 0; c < 3; c++) CHECK(dst[i].pos[c] >= -32700 && dst[i].pos[c] <= 32700);

            /* Direct GPU inc_litnm_vert.cg float32 skinning */
            f32 ip[3] = {src[i].pos[0] * sc[0] + bi[0], src[i].pos[1] * sc[1] + bi[1], src[i].pos[2] * sc[2] + bi[2]};
            f32 inrm[3] = {src[i].nrm[0] / 127.0f, src[i].nrm[1] / 127.0f, src[i].nrm[2] / 127.0f};
            f32 r0[4] = {0}, r1[4] = {0}, r2[4] = {0};
            for (int k = 0; k < 4; k++) {
                f32 w = src[i].bone_wt[k] / 255.0f;
                const f32 *b = &bones[src[i].bone_idx[k] * 12];
                for (int c = 0; c < 4; c++) {
                    r0[c] += b[c] * w;
                    r1[c] += b[4 + c] * w;
                    r2[c] += b[8 + c] * w;
                }
            }
            f32 gp[3] = {r0[0] * ip[0] + r0[1] * ip[1] + r0[2] * ip[2] + r0[3],
                         r1[0] * ip[0] + r1[1] * ip[1] + r1[2] * ip[2] + r1[3],
                         r2[0] * ip[0] + r2[1] * ip[1] + r2[2] * ip[2] + r2[3]};
            f32 gn[3] = {r0[0] * inrm[0] + r0[1] * inrm[1] + r0[2] * inrm[2],
                         r1[0] * inrm[0] + r1[1] * inrm[1] + r1[2] * inrm[2],
                         r2[0] * inrm[0] + r2[1] * inrm[1] + r2[2] * inrm[2]};
            norm3(gn);

            f32 cp[3] = {dst[i].pos[0] * out_sc[0], dst[i].pos[1] * out_sc[1], dst[i].pos[2] * out_sc[2]};
            f32 cn[3] = {dst[i].nrm[0] / 127.0f, dst[i].nrm[1] / 127.0f, dst[i].nrm[2] / 127.0f};
            norm3(cn);

            for (int c = 0; c < 3; c++) {
                f32 pe = fabsf(cp[c] - gp[c]);
                f32 ne = fabsf(cn[c] - gn[c]);
                if (pe > max_pos_err) max_pos_err = pe;
                if (ne > max_nrm_err) max_nrm_err = ne;
            }

            /* Clip-space parity: GPU world->clip vs uDraw[0..3] * dst.pos */
            f32 wp[3] = {world[0] * gp[0] + world[1] * gp[1] + world[2] * gp[2] + (world[3] - cam[0]),
                         world[4] * gp[0] + world[5] * gp[1] + world[6] * gp[2] + (world[7] - cam[1]),
                         world[8] * gp[0] + world[9] * gp[1] + world[10] * gp[2] + (world[11] - cam[2])};
            for (int r = 0; r < 4; r++) {
                f32 gc = vpc[r * 4] * wp[0] + vpc[r * 4 + 1] * wp[1] + vpc[r * 4 + 2] * wp[2] + vpc[r * 4 + 3];
                f32 cc = blk[r * 4] * dst[i].pos[0] + blk[r * 4 + 1] * dst[i].pos[1] + blk[r * 4 + 2] * dst[i].pos[2] +
                         blk[r * 4 + 3];
                f32 ce = fabsf(cc - gc);
                if (ce > max_clip_err) max_clip_err = ce;
            }
        }
    }
    CHECK(max_pos_err < 0.08f);
    CHECK(max_nrm_err < 0.02f);
    CHECK(max_clip_err < 0.15f);
    printf("HOST test_ground_truth: max_pos_err=%.5f u, max_nrm_err=%.5f, max_clip_err=%.5f\n",
           (double)max_pos_err, (double)max_nrm_err, (double)max_clip_err);
}

static void test_actor_pl_cull(void) {
    const f32 npc_sphere[4] = {0.0f, 0.0f, 64.0f, 72.0f}; /* conservative R = 64 + 72 + 96 = 232 */
    const f32 bad_sphere[4] = {0.0f, 0.0f, 0.0f, -1.0f};
    const f32 lights[2][9] = {
        {1000.0f, 0.0f, 0.0f, 300.0f, 1.0f, 0.8f, 0.6f, 0.0f},
        {-2000.0f, 500.0f, 0.0f, 250.0f, 0.5f, 0.5f, 1.0f, 0.0f},
    };
    f32 W[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

    /* 0 lights -> never lit */
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W, lights, 0) == 0);
    /* unknown/negative sphere -> always lit (safe fallback) */
    CHECK(osk_actor_pl_sphere_hit(bad_sphere, W, lights, 2) == 1);
    CHECK(osk_actor_pl_sphere_hit(NULL, W, lights, 2) == 1);
    /* actor at origin: distance 1000 > 232 + 300 = 532 -> culled! */
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W, lights, 2) == 0);
    /* actor at x=469: distance 531 < 532 -> hit light 0! */
    W[3] = 469.0f;
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W, lights, 2) == 1);
    /* actor at x=467: distance 533 > 532 -> culled! */
    W[3] = 467.0f;
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W, lights, 2) == 0);
    /* scale actor 2x at x=400 (dist 600 < 464 + 300 = 764) -> hit! */
    f32 W2[12] = {2, 0, 0, 400.0f, 0, 2, 0, 0, 0, 0, 2, 0};
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W2, lights, 2) == 1);
    /* hits light 1 (misses light 0) */
    W[3] = -1800.0f; W[7] = 500.0f;
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, W, lights, 2) == 1);
    /* NULL world matrix (identity at origin): misses light at x=1000, hits light at x=400 */
    const f32 near_light[1][9] = {{400.0f, 0.0f, 0.0f, 200.0f, 1, 1, 1, 0}};
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, NULL, lights, 2) == 0);
    CHECK(osk_actor_pl_sphere_hit(npc_sphere, NULL, near_light, 1) == 1);
    printf("HOST test_actor_pl_cull: OK\n");
}

static u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

static void bench_host(void) {
    enum { NVERTS = 40000, ITERS = 20 };
    OskVertSkinned *src = (OskVertSkinned *)malloc(NVERTS * sizeof *src);
    OskVertStaticNm *dst = (OskVertStaticNm *)malloc(NVERTS * sizeof *dst);
    f32 bones[32 * 12];
    for (u32 b = 0; b < 32; b++) rnd_bone(&bones[b * 12], 60.0f);
    fill_verts(src, NVERTS, 32, 0);
    const f32 sc[3] = {0.004f, 0.004f, 0.004f}, bi[3] = {0, 0, 64.0f};
    OskCpuSkinPalette pal;
    f32 out_sc[3];
    osk_cpuskin_prep_palette(&pal, bones, 32, sc, bi, out_sc);

    for (int skin_tan = 1; skin_tan >= 0; skin_tan--) {
        /* Warm-up */
        osk_cpuskin_submesh(src, dst, NVERTS, &pal, skin_tan, NULL);
        osk_cpuskin_submesh_ref(src, dst, NVERTS, &pal, skin_tan, NULL);

        u64 t0 = now_ns();
        for (int it = 0; it < ITERS; it++) osk_cpuskin_submesh(src, dst, NVERTS, &pal, skin_tan, NULL);
        double us_neon = (double)(now_ns() - t0) / (1000.0 * ITERS);

        t0 = now_ns();
        for (int it = 0; it < ITERS; it++) osk_cpuskin_submesh_ref(src, dst, NVERTS, &pal, skin_tan, NULL);
        double us_ref = (double)(now_ns() - t0) / (1000.0 * ITERS);

        double us_v1 = 0.0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        t0 = now_ns();
        for (int it = 0; it < ITERS; it++) osk_cpuskin_submesh_v1(src, dst, NVERTS, &pal, skin_tan, NULL);
        us_v1 = (double)(now_ns() - t0) / (1000.0 * ITERS);
#endif
        printf("HOST bench (%u verts, 73/18/7/2%% 1/2/3/4-bone, tan=%d): %s %.1f us (%.2f Mv/s), NEON v1 %.1f us, scalar %.1f us (%.2f Mv/s), speedup %.2fx\n",
               (unsigned)NVERTS, skin_tan, osk_cpuskin_is_neon() ? "NEON" : "scalar",
               us_neon, (double)NVERTS / us_neon, us_v1, us_ref, (double)NVERTS / us_ref,
               us_neon > 0.0 ? us_ref / us_neon : 0.0);
    }
    free(src);
    free(dst);
}

int main(void) {
    test_neon_vs_ref();
    test_ground_truth_and_giant_bounds();
    test_actor_pl_cull();
    bench_host();
    if (fails) {
        printf("FAILED: %d checks\n", fails);
        return 1;
    }
    printf("PASS: test_gfx_cpuskin\n");
    return 0;
}
