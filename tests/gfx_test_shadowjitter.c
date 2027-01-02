/* Host test: the sun shadow's stability at Skyrim-sized coordinates (MQ101 cart ride, Helgen pine forest).
 *
 * 1. Receiver precision. A camera rides from (19000, -88000, 9800) to (24000, -80000, 11500), rocking and turning. Every
 *    frame the frame block (camera-relative view_proj, gfx_drawblock.h osk_viewproj_crw), the receivers' shadow rows
 *    (gfx_shadow_math.h, as gfx_shadow_fill_frame) and the per-draw clip rows of a land quadrant (W = identity,
 *    B = cell origin, the case that cancelled) and of a tree (rotated, scaled ref) are made as on the Vita; each vertex
 *    goes through the GPU's float maths (clip = block * q, shadow = M * clip) and its shadow-map texel is compared with
 *    the exact one (double) of the same world point in the same box. All three block builders are checked (NEON fast
 *    path, T-V3 v1, scalar reference). Before the fix the NEON paths moved land's shadow lookups by up to ~1 texel
 *    (~5 units) from frame to frame: the tree shadows "jittered back and forth".
 * 2. Spin stability. The map's lead (osk_shadow_lead, app.c shadow_view) while the camera is spun round 360 degrees on the
 *    moving cart: the background rebuilds it causes (gfx_shadow.c: SH_RECENTER = 300 units of swing) and the whole-map
 *    rebuilds (osk_shadow_cam_jumped). Before: one rebuild every ~36 degrees, back to back. Also: the lead is back to
 *    full length ahead of the camera once the spin ends, and the velocity lead is continuous in the speed.
 * 3. Sun steps. A day of the directional light (engine/env/env.c eval_bodies: (X, 20, 150), X from +200 to -200 over the
 *    sun's window and back over the night, SkyrimClimate 5:30..20:30) at timescale 20 and 60 fps, a static layer taking
 *    25 frames to draw (gfx_shadow.c): how far the shadow end of something 500 units tall moves on flat ground from one
 *    layer to the next. Before (a layer per 0.008 of sun) it moved up to ~2 texels at once every few seconds. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gfx/gfx_drawblock.h"
#include "gfx/gfx_shadow_math.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define RES 1024.0
#define RING 3.0

/* engine/game/camera.c osk_camera_build_view, float32 as there (depth_zero_to_one, Hor+ at 960x544) */
static void camera(f32 view[16], f32 proj[16], f32 vp[16], const f32 pos[3], f32 yaw, f32 pitch, f32 zfar) {
    const f32 cp = cosf(pitch), f[3] = {cosf(yaw) * cp, sinf(yaw) * cp, sinf(pitch)};
    f32 r[3] = {f[1], -f[0], 0.0f};
    const f32 rl = sqrtf(r[0] * r[0] + r[1] * r[1]);
    r[0] /= rl, r[1] /= rl;
    const f32 u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    const f32 v[16] = {r[0],  r[1],  r[2],  -(r[0] * pos[0] + r[1] * pos[1] + r[2] * pos[2]),
                       u[0],  u[1],  u[2],  -(u[0] * pos[0] + u[1] * pos[1] + u[2] * pos[2]),
                       -f[0], -f[1], -f[2], f[0] * pos[0] + f[1] * pos[1] + f[2] * pos[2],
                       0,     0,     0,     1};
    const f32 tan_y = tanf(75.0f * 3.14159265f / 180.0f * 0.5f) * 0.75f, tan_x = tan_y * (960.0f / 544.0f);
    const f32 n = 15.0f, a = zfar / (n - zfar), b = n * zfar / (n - zfar);
    const f32 p[16] = {1.0f / tan_x, 0, 0, 0, 0, 1.0f / tan_y, 0, 0, 0, 0, a, b, 0, 0, -1, 0};
    memcpy(view, v, sizeof v);
    memcpy(proj, p, sizeof p);
    for (int i = 0; i < 4; i++) /* gm_mat4_mul */
        for (int j = 0; j < 4; j++) {
            f32 s = 0.0f;
            for (int k = 0; k < 4; k++) s += p[i * 4 + k] * v[k * 4 + j];
            vp[i * 4 + j] = s;
        }
}

/* gfx_shadow.c make_box: the light's basis, the centre on the texel grid, rows camera-relative world -> u, v, depth */
typedef struct Box { f32 tex[3][4]; f32 cam[3]; f32 radius; } Box;
static void make_box(Box *B, const f32 sun[3], const f32 want[3], const f32 cam[3], f32 rad) {
    double L[3] = {sun[0], sun[1], sun[2]}, ll = sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    for (int a = 0; a < 3; a++) L[a] /= ll;
    double R[3] = {-L[1], L[0], 0.0}, rl = sqrt(R[0] * R[0] + R[1] * R[1]);
    R[0] /= rl, R[1] /= rl;
    const double U[3] = {L[1] * R[2] - L[2] * R[1], L[2] * R[0] - L[0] * R[2], L[0] * R[1] - L[1] * R[0]};
    const double inner = RES - 2.0 * RING, texel = 2.0 * rad / inner;
    const double cx = floor((R[0] * want[0] + R[1] * want[1] + R[2] * want[2]) / texel + 0.5) * texel;
    const double cy = floor((U[0] * want[0] + U[1] * want[1] + U[2] * want[2]) / texel + 0.5) * texel;
    const double cz = floor((L[0] * want[0] + L[1] * want[1] + L[2] * want[2]) / 8.0 + 0.5) * 8.0;
    double c[3];
    for (int a = 0; a < 3; a++) c[a] = R[a] * cx + U[a] * cy + L[a] * cz - cam[a];
    const double ir = 1.0 / rad, iz = 1.0 / 3800.0, uv = 0.5 * inner / RES;
    for (int a = 0; a < 3; a++) {
        B->tex[0][a] = (f32)(uv * R[a] * ir);
        B->tex[1][a] = (f32)(-uv * U[a] * ir);
        B->tex[2][a] = (f32)(-L[a] * iz);
    }
    B->tex[0][3] = (f32)(0.5 - uv * (R[0] * c[0] + R[1] * c[1] + R[2] * c[2]) * ir);
    B->tex[1][3] = (f32)(0.5 + uv * (U[0] * c[0] + U[1] * c[1] + U[2] * c[2]) * ir);
    B->tex[2][3] = (f32)(((L[0] * c[0] + L[1] * c[1] + L[2] * c[2]) + 1800.0) * iz);
    memcpy(B->cam, cam, sizeof B->cam);
    B->radius = rad;
}

/* the exact (u, v) of world point p in box B, in texels */
static void exact_texel(const Box *B, const double p[3], double out[2]) {
    for (int r = 0; r < 2; r++) {
        double s = B->tex[r][3];
        for (int a = 0; a < 3; a++) s += (double)B->tex[r][a] * (p[a] - (double)B->cam[a]);
        out[r] = s * RES;
    }
}

/* the GPU: clip = block rows * (q, 1), shadow = M * clip, all in float */
static void gpu_texel(const f32 *blk, const f32 q[3], const f32 (*M)[4], f32 out[2]) {
    f32 cpos[4];
    for (int r = 0; r < 4; r++) cpos[r] = blk[r * 4] * q[0] + blk[r * 4 + 1] * q[1] + blk[r * 4 + 2] * q[2] + blk[r * 4 + 3];
    for (int r = 0; r < 2; r++)
        out[r] = (M[r][0] * cpos[0] + M[r][1] * cpos[1] + M[r][2] * cpos[2] + M[r][3] * cpos[3]) * (f32)RES;
}

typedef void (*Builder)(f32 *, u32, const OskDrawBlockFrame *, const f32 *, const f32 *, const f32 *);
static void b_fast(f32 *o, u32 n, const OskDrawBlockFrame *f, const f32 *W, const f32 *S, const f32 *B) { osk_drawblock_build(o, n, f, W, S, B); }
static void b_v1(f32 *o, u32 n, const OskDrawBlockFrame *f, const f32 *W, const f32 *S, const f32 *B) { osk_drawblock_build_v1(o, n, f, W, S, B); }
static void b_ref(f32 *o, u32 n, const OskDrawBlockFrame *f, const f32 *W, const f32 *S, const f32 *B) { osk_drawblock_build_ref(o, n, f, W, S, B); }

static void receiver_test(void) {
    static const Builder builders[3] = {b_fast, b_v1, b_ref};
    static const char *const names[3] = {"fast", "v1", "ref"};
    const f32 sun[3] = {-0.45f, 0.32f, 0.83f}, amb[12] = {0};
    const f32 radius = 2450.0f;
    /* land quadrant of cell (5, -21): model_bias = the quadrant's corner, pos_scale maps the int16 grid on 2048 units */
    const f32 qS[3] = {2048.0f / 32767.0f, 2048.0f / 32767.0f, 0.125f}, qB[3] = {20480.0f + 2048.0f, -86016.0f, 9200.0f};
    /* a pine: rotated, scaled 1.3, near the road */
    f32 tW[12];
    {
        const f32 c = cosf(0.7f) * 1.3f, s = sinf(0.7f) * 1.3f;
        const f32 W[12] = {c, -s, 0, 22931.0f, s, c, 0, -85123.0f, 0, 0, 1.3f, 10022.5f};
        memcpy(tW, W, sizeof W);
    }
    const f32 tS[3] = {0.031f, 0.031f, 0.044f}, tB[3] = {3.0f, -7.0f, 640.0f};
    f32 maxe[3][2] = {{0}}; /* [builder][land, tree] texels */
    Box box;
    int have_box = 0;
    f32 box_want[3] = {0};
    const int N = 900;
    for (int i = 0; i < N; i++) {
        const f32 t = (f32)i / (f32)(N - 1);
        /* cart ride + rocking; the camera swings left/right and spins round once in the middle */
        f32 cam[3] = {19000.0f + 5000.0f * t + 3.0f * sinf((f32)i * 0.31f), -88000.0f + 8000.0f * t + 2.0f * sinf((f32)i * 0.17f),
                      9800.0f + 1700.0f * t + 1.5f * sinf((f32)i * 0.43f)};
        f32 yaw = 1.0f + 0.6f * sinf((f32)i * 0.02f) + (i > 300 && i < 390 ? (f32)(i - 300) * 0.0698f : (i >= 390 ? 6.2832f : 0.0f));
        const f32 pitch = -0.12f + 0.05f * sinf((f32)i * 0.05f);
        f32 view[16], proj[16], vp[16];
        camera(view, proj, vp, cam, yaw, pitch, 262144.0f);
        const f32 want[3] = {cam[0] + cosf(yaw) * 490.0f, cam[1] + sinf(yaw) * 490.0f, cam[2]};
        const f32 dw[3] = {want[0] - box_want[0], want[1] - box_want[1], want[2] - box_want[2]};
        if (!have_box || dw[0] * dw[0] + dw[1] * dw[1] + dw[2] * dw[2] > 300.0f * 300.0f) {
            make_box(&box, sun, want, cam, radius);
            memcpy(box_want, want, sizeof box_want);
            have_box = 1;
        }
        f32 vpc[4][4];
        osk_viewproj_crw(vpc, view, proj, vp, cam);
        OskDrawBlockFrame F;
        osk_drawblock_frame(&F, (const f32(*)[4])vpc, sun, (const f32(*)[4])amb, cam);
        double inv[16];
        CHECK(osk_viewproj_inv_d((const f32(*)[4])vpc, inv));
        f32 M[3][4];
        osk_shadow_receiver_rows(M, inv, (const f32(*)[4])box.tex, box.cam, cam);
        /* the land vertex under the camera and a few around it; the tree's crown */
        for (int b = 0; b < 3; b++) {
            f32 blk[36];
            builders[b](blk, 9, &F, NULL, qS, qB);
            for (int k = 0; k < 9; k++) {
                const f32 wx = cam[0] - qB[0] + (f32)(k % 3 - 1) * 400.0f, wy = cam[1] - qB[1] + (f32)(k / 3 - 1) * 400.0f;
                f32 q[3] = {floorf(wx / qS[0]), floorf(wy / qS[1]), floorf((cam[2] - 140.0f - qB[2]) / qS[2])};
                for (int a = 0; a < 2; a++) q[a] = q[a] < -32767.0f ? -32767.0f : q[a] > 32767.0f ? 32767.0f : q[a];
                const double p[3] = {(double)qB[0] + (double)q[0] * qS[0], (double)qB[1] + (double)q[1] * qS[1],
                                     (double)qB[2] + (double)q[2] * qS[2]};
                double ex[2];
                f32 g[2];
                exact_texel(&box, p, ex);
                gpu_texel(blk, q, (const f32(*)[4])M, g);
                for (int r = 0; r < 2; r++) maxe[b][0] = fmaxf(maxe[b][0], (f32)fabs((double)g[r] - ex[r]));
            }
            builders[b](blk, 9, &F, tW, tS, tB);
            for (int k = 0; k < 6; k++) {
                const f32 q[3] = {(f32)(k * 3001 - 9000), (f32)(7000 - k * 2203), (f32)(k * 4000 + 2000)};
                double o[3], p[3];
                for (int a = 0; a < 3; a++) o[a] = (double)q[a] * tS[a] + tB[a];
                for (int a = 0; a < 3; a++) p[a] = tW[a * 4] * o[0] + tW[a * 4 + 1] * o[1] + tW[a * 4 + 2] * o[2] + tW[a * 4 + 3];
                double ex[2];
                f32 g[2];
                exact_texel(&box, p, ex);
                gpu_texel(blk, q, (const f32(*)[4])M, g);
                for (int r = 0; r < 2; r++) maxe[b][1] = fmaxf(maxe[b][1], (f32)fabs((double)g[r] - ex[r]));
            }
        }
    }
    for (int b = 0; b < 3; b++)
        printf("shadowjitter: %-4s builder: land quadrant %.4f texels, tree %.4f texels (max |GPU - exact|)\n", names[b],
               (double)maxe[b][0], (double)maxe[b][1]);
#ifdef OSK_DRAWBLOCK_NEON
    printf("shadowjitter: NEON paths compiled\n");
#else
    printf("shadowjitter: scalar build (no NEON): fast and v1 are the reference\n");
#endif
    /* 0.08 texel = 0.4 units at radius 2450, far under the blur (2.2 texels): the float maths of the GPU's own lookup (the
     * clip-based lookup's floor, the scalar reference has it too). The cancelling NEON form was 0.6 texels. */
    for (int b = 0; b < 3; b++) {
        CHECK(maxe[b][0] < 0.08f);
        CHECK(maxe[b][1] < 0.08f);
    }
}

/* The camera-relative view_proj's z and w rows must agree about the camera: clip z = a * clip w' + b for the camera-relative
 * position, i.e. VP_crw[2][3] + a * VP_crw[3][3] = b (proj row 2 = (0, 0, a, b), row 3 = (0, 0, -1, 0)). The receivers'
 * shadow lookup divides any disagreement by z_near (b). Built the old way (view_proj[r][3] + view_proj[r] . cam in float)
 * the rows disagree by ~0.01 at Helgen, by a different amount every frame. */
static void viewproj_test(void) {
    const f32 far_pos[3] = {22000.0f, -85000.0f, 10000.0f};
    f32 maxd = 0.0f;
    for (int i = 0; i < 400; i++) {
        const f32 yaw = (f32)i * 0.0314f, pitch = -0.3f + (f32)i * 0.0015f;
        f32 v[16], p[16], vp[16], o[4][4];
        const f32 pos[3] = {far_pos[0] + (f32)i * 1.37f, far_pos[1] + (f32)i * 0.73f, far_pos[2] + (f32)i * 0.11f};
        camera(v, p, vp, pos, yaw, pitch, 131072.0f);
        osk_viewproj_crw(o, v, p, vp, pos);
        maxd = fmaxf(maxd, (f32)fabs((double)o[2][3] + (double)p[10] * (double)o[3][3] - (double)p[11]));
    }
    printf("shadowjitter: camera-relative view_proj, z/w rows' disagreement at Helgen: max %.2e (divided by z_near 15)\n",
           (double)maxd);
    CHECK(maxd < 1e-4f);
    /* a view_proj without its proj/view (filled by hand) still gives view_proj * translate(cam) */
    f32 v[16], p[16], vp[16], o[4][4];
    camera(v, p, vp, far_pos, 0.4f, 0.0f, 131072.0f);
    memset(p, 0, sizeof p);
    osk_viewproj_crw(o, v, p, vp, far_pos);
    f32 e = 0.0f;
    for (int r = 0; r < 4; r++) {
        const double t = (double)vp[r * 4 + 3] + (double)vp[r * 4] * far_pos[0] + (double)vp[r * 4 + 1] * far_pos[1] +
                         (double)vp[r * 4 + 2] * far_pos[2];
        e = fmaxf(e, (f32)fabs((double)o[r][3] - t));
        for (int c = 0; c < 3; c++) CHECK(o[r][c] == vp[r * 4 + c]);
    }
    CHECK(e < 1e-3f);
}

/* Spin on the moving cart: count the rebuilds gfx_shadow.c would start. */
static int spin_rebuilds(f32 radius, f32 deg_per_frame, int frames, int *sync, f32 *lead_after) {
    OskShadowLead L;
    memset(&L, 0, sizeof L);
    f32 box_want[3] = {0}, box_cam[3] = {0};
    int have = 0, rebuilds = 0, busy = 0;
    *sync = 0;
    const int settle = 60, total = settle + frames + 60;
    f32 off[2] = {0};
    for (int i = 0; i < total; i++) {
        const f32 cam[3] = {20000.0f + (f32)i * 1.2f, -86000.0f + (f32)i * 0.9f, 10000.0f + 1.0f * sinf((f32)i * 0.4f)};
        const f32 deg = i < settle ? 0.0f : i < settle + frames ? (f32)(i - settle) * deg_per_frame : (f32)frames * deg_per_frame;
        const f32 yaw = 0.5f + deg * 3.14159265f / 180.0f + 0.004f * sinf((f32)i * 0.5f); /* + the cart's rocking */
        osk_shadow_lead(&L, cosf(yaw), sinf(yaw), radius, 0, off);
        const f32 want[3] = {cam[0] + off[0], cam[1] + off[1], cam[2]};
        if (have && osk_shadow_cam_jumped(cam, box_cam, radius)) (*sync)++;
        if (busy) { busy--; continue; } /* a rebuild takes ~20 frames (16 raw tiles, 8 lit frames); none starts meanwhile */
        const f32 d[3] = {want[0] - box_want[0], want[1] - box_want[1], want[2] - box_want[2]};
        if (!have || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 300.0f * 300.0f) {
            if (have && i >= settle) rebuilds++;
            memcpy(box_want, want, sizeof box_want);
            memcpy(box_cam, cam, sizeof box_cam);
            have = 1;
            busy = 20;
        }
    }
    const f32 yaw = 0.5f + (f32)frames * deg_per_frame * 3.14159265f / 180.0f;
    /* the lead is back to full length, straight ahead */
    *lead_after = (off[0] * cosf(yaw) + off[1] * sinf(yaw)) / (radius * OSK_SHADOW_LEAD_FRAC);
    return rebuilds;
}

static void spin_test(void) {
    static const f32 radii[2] = {2450.0f, 4200.0f};
    static const f32 rates[3] = {3.0f, 6.0f, 12.0f}; /* degrees a frame: 180, 360, 720 degrees a second at 60 fps */
    static const f32 angles[2] = {180.0f, 360.0f};
    for (int r = 0; r < 2; r++)
        for (int k = 0; k < 3; k++)
            for (int g = 0; g < 2; g++) {
                int sync = 0;
                f32 lead = 0.0f;
                const int frames = (int)(angles[g] / rates[k] + 0.5f);
                const int n = spin_rebuilds(radii[r], rates[k], frames, &sync, &lead);
                printf("shadowjitter: spin %.0f deg at %.0f deg/frame, radius %.0f: %d background rebuild(s) (incl. after it), "
                       "%d whole-map, lead after %.2f\n", (double)angles[g], (double)rates[k], (double)radii[r], n, sync,
                       (double)lead);
                CHECK(n <= 2);       /* at most one as it starts and one after it: no churn during the spin */
                CHECK(sync == 0);    /* never a whole-map stall */
                CHECK(lead > 0.99f); /* full coverage ahead again once it has stopped */
            }
    /* slow turning (looking around) still follows the view as before: the lead points ahead */
    {
        OskShadowLead L;
        memset(&L, 0, sizeof L);
        f32 off[2];
        for (int i = 0; i < 200; i++) {
            const f32 yaw = (f32)i * 0.008f; /* 0.46 degrees a frame */
            osk_shadow_lead(&L, cosf(yaw), sinf(yaw), 2450.0f, 0, off);
            CHECK(fabsf(off[0] - cosf(yaw) * 490.0f) < 0.5f && fabsf(off[1] - sinf(yaw) * 490.0f) < 0.5f);
        }
    }
    /* a teleport is a whole-map rebuild */
    {
        const f32 a[3] = {20000.0f, -86000.0f, 10000.0f}, b[3] = {60000.0f, 10000.0f, 9000.0f};
        CHECK(osk_shadow_cam_jumped(b, a, 2450.0f));
        CHECK(!osk_shadow_cam_jumped(a, a, 2450.0f));
    }
    /* the velocity lead is continuous in the speed (the cart rocks around 1 unit a frame) */
    {
        f32 maxj = 0.0f;
        for (int i = 1; i < 4000; i++) {
            const f32 s0 = (f32)(i - 1) * 0.001f, s1 = (f32)i * 0.001f;
            maxj = fmaxf(maxj, fabsf(osk_shadow_lead_frames(s1, 2450.0f) * s1 - osk_shadow_lead_frames(s0, 2450.0f) * s0));
        }
        printf("shadowjitter: velocity lead, largest step per 0.001 u/frame of speed: %.3f units\n", (double)maxj);
        CHECK(maxj < 0.2f);
        CHECK(fabsf(osk_shadow_lead_frames(3.0f, 2450.0f) - 35.0f) < 1e-4f);
        CHECK(fabsf(osk_shadow_lead_frames(100.0f, 2450.0f) - 12.25f) < 1e-4f);
    }
}

static void sun_dir_at(f32 hour, f32 out[3]) { /* env.c eval_bodies light_dir */
    const f32 lr = 5.5f + 2.0f, ls = 20.5f - 2.0f, ld = ls - lr;
    const f32 lt = hour >= lr && hour < ls ? (hour - lr) / ld : 1.0f - (hour >= ls ? hour - ls : hour + 24.0f - ls) / (24.0f - ld);
    const f32 v[3] = {200.0f * (1.0f - 2.0f * lt), 20.0f, 150.0f};
    const f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int a = 0; a < 3; a++) out[a] = v[a] / l;
}

/* largest move of the shadow end of a 500 unit pole between two layers, in texels; *layers = how many were drawn */
static f32 sun_steps(f32 step, u32 *layers) {
    const f32 texel = 2.0f * 2450.0f / (f32)(RES - 2.0 * RING), h = 500.0f;
    f32 held[3], worst = 0.0f;
    sun_dir_at(0.0f, held);
    *layers = 0;
    for (u32 f = 25; f < 24u * 3600u * 60u / 20u; f += 25u) { /* one check per finished layer */
        f32 sun[3];
        sun_dir_at((f32)f * (20.0f / 3600.0f / 60.0f), sun);
        if (fabsf(sun[0] - held[0]) + fabsf(sun[1] - held[1]) + fabsf(sun[2] - held[2]) <= step) continue;
        const f32 dx = h * (sun[0] / sun[2] - held[0] / held[2]), dy = h * (sun[1] / sun[2] - held[1] / held[2]);
        worst = fmaxf(worst, sqrtf(dx * dx + dy * dy) / texel);
        memcpy(held, sun, sizeof held);
        ++*layers;
    }
    return worst;
}

static void sun_step_test(void) {
    u32 n_new, n_old;
    const f32 now = sun_steps(OSK_SHADOW_SUN_STEP, &n_new), old = sun_steps(0.008f, &n_old);
    printf("shadowjitter: sun steps over a day, shadow end of a 500 u pole: largest %.3f texel (%u layers), was %.2f texel "
           "(%u layers)\n", (double)now, n_new, (double)old, n_old);
    CHECK(now < 0.9f && now < 0.6f * old); /* half the old steps or better */
    CHECK(old > 1.0f); /* the model shows the old steps */
    f32 a[3], b[3];
    sun_dir_at(12.0f, a);
    memcpy(b, a, sizeof b);
    CHECK(!osk_shadow_sun_moved(a, b)); /* a still sun keeps the layer */
    sun_dir_at(12.0f + 5.0f * 20.0f / 3600.0f, b); /* five real seconds later */
    CHECK(osk_shadow_sun_moved(b, a));
}

/* The new map's 32 frames of its own between the movers' passes (gfx_shadow.c), as the camera flies on: how far it is from
 * where the map was begun when it is done, and how often the map went first. */
static float outrun(float speed, unsigned gap, int with_hurry, int *hurried) {
    float from = 0.0f;
    unsigned step = 0, last = 0, pass = 0;
    *hurried = 0;
    for (unsigned f = 1; step < 38u && f < 1000u; f++) {
        from += speed;
        if (pass) { pass--; continue; } /* the movers' two blurs */
        const int h = with_hurry && osk_shadow_hurry(from, speed, 38u - step, gap, 2350.0f) && f - last < 24u;
        *hurried += h;
        if (!h && f - last >= gap) { last = f, pass = 2u; continue; }
        step++;
    }
    return from;
}
static void test_hurry(void) {
    int h;
    for (unsigned gap = 4; gap <= 6; gap += 2) {
        outrun(3.0f, gap, 1, &h); /* on foot, 180 units a second */
        CHECK(h == 0);
        CHECK(outrun(3.0f, gap, 1, &h) == outrun(3.0f, gap, 0, &h));
        for (float v = 1.0f; v <= 30.0f; v += 0.5f) CHECK(outrun(v, gap, 1, &h) * outrun(v, gap, 1, &h) <= 0.4f * 2350.0f * 2350.0f);
    }
    CHECK(outrun(16.0f, 4u, 0, &h) > 0.633f * 2350.0f); /* and without it, it does get away */
}

/* Nobody casts in full detail who has a reduced level, and no level is off by a texel (4.6 units). */
static void skin_lod_test(void) {
    const f32 body[2] = {0.8f, 2.5f}, head[2] = {1.2f, 3.7f}, hands[2] = {0.8f, 0.0f}, fine[2] = {0.2f, 0.8f};
    CHECK(osk_shadow_skin_lod(body, 0, 1.0f, 100.0f, 2.8f) == 0);
    CHECK(osk_shadow_skin_lod(hands, 1, 1.0f, 100.0f, 2.8f) == 1); /* the bound hands on the cart: 0 before */
    CHECK(osk_shadow_skin_lod(hands, 1, 1.0f, 2000.0f, 2.8f) == 1);
    CHECK(osk_shadow_skin_lod(fine, 2, 1.0f, 100.0f, 2.8f) == 2);
    CHECK(osk_shadow_skin_lod(body, 2, 1.0f, 100.0f, 2.8f) == 1);
    CHECK(osk_shadow_skin_lod(body, 2, 1.0f, 1000.0f, 2.8f) == 2);
    CHECK(osk_shadow_skin_lod(body, 2, 1.3f, 1000.0f, 2.8f) == 1);
    CHECK(osk_shadow_skin_lod(head, 2, 1.0f, 1000.0f, 2.8f) == 1);
}

/* Live shadows (30 fps, a picture stays 33.4 ms): in every frame as long as the frames are in time, however close. */
static void live_test(void) {
    OskShadowLive l = {0};
    const s32 iv = 33366;
    for (int i = 0; i < 1000; i++) CHECK(osk_shadow_live(&l, i % 20 ? 12000 : 30000, iv) == 1); /* one alone is no reason */
    u32 v = 1, n = 0;
    while (v == 1 && n < 100) v = osk_shadow_live(&l, n++ % 2 ? 30000 : 34000, iv);
    CHECK(v == 2 && n <= 4);
    for (u32 i = 0; i + 1 < OSK_SHADOW_LIVE_HOLD; i++) CHECK(osk_shadow_live(&l, i % 3 ? 9000 : -1, iv) == 2);
    for (u32 i = 0; i < OSK_SHADOW_LIVE_HOLD; i++) v = osk_shadow_live(&l, 9000, iv);
    CHECK(v == 1);
}

int main(void) {
    test_hurry();
    skin_lod_test();
    live_test();
    sun_step_test();
    receiver_test();
    viewproj_test();
    spin_test();
    if (fails) printf("%d failure(s)\n", fails);
    else printf("shadowjitter: all checks passed\n");
    return fails ? 1 : 0;
}
