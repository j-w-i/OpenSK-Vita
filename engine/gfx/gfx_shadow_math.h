/* Sun shadow map maths shared by the Vita renderer (gfx_shadow.c, gfx_submit.c), the app (app.c shadow_view) and the host
 * test (tests/gfx_test_shadowjitter.c). Header-only and platform-independent.
 *
 * Receivers find their shadow-map texel from their clip position: M = box rows * inverse(camera-relative view_proj), so
 * (u, v, depth) = M * clip. That product is badly conditioned in the clip w: the receiver's homogeneous world w comes out
 * as (clip.z - a clip.w) / b with b ~ -z_near (15), so an absolute error e in clip.z or clip.w moves the shadow by
 * ~e / z_near of the camera's own (u, v) (~0.5): e = 0.01 is 0.3 texels of a 1024 map. The clip rows (gfx_drawblock.h)
 * therefore never add two terms of Skyrim's size (+-1e5) that cancel; the box and receiver rows are made in double.
 *
 * Placement (shadow_view): the map is laid a fifth of its radius ahead of the camera. That point swings with the view, and
 * every SH_RECENTER (gfx_shadow.c) of swing makes a new box: a camera spun round on the spot rebuilt the map every 36
 * degrees, back to back (static_begin + a raw and a lit pass of 16 tiles each, in the pine forest a stutter). While the view
 * turns fast the lead is held (direction frozen, shortened by less than SH_RECENTER), and it follows the view again once the
 * turning has stopped: one rebuild after the spin instead of ten during it. */
#ifndef OSK_GFX_SHADOW_MATH_H
#define OSK_GFX_SHADOW_MATH_H

#include <math.h>
#include <osk/types.h>

/* 4x4 double-precision Gauss-Jordan inversion (partial pivoting). Returns 1 on success. */
static inline int osk_invert4x4_d(const double M[16], double inv[16]) {
    double a[4][8];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            a[r][c] = M[r * 4 + c];
            a[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; col++) {
        int piv = col;
        double best = fabs(a[col][col]);
        for (int r = col + 1; r < 4; r++) {
            const double v = fabs(a[r][col]);
            if (v > best) best = v, piv = r;
        }
        if (best < 1e-18) return 0;
        if (piv != col)
            for (int c = 0; c < 8; c++) { const double t = a[col][c]; a[col][c] = a[piv][c]; a[piv][c] = t; }
        const double d = 1.0 / a[col][col];
        for (int c = 0; c < 8; c++) a[col][c] *= d;
        for (int r = 0; r < 4; r++) {
            if (r == col) continue;
            const double f = a[r][col];
            for (int c = 0; c < 8; c++) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) inv[r * 4 + c] = a[r][c + 4];
    return 1;
}

/* inverse(ViewProj_CRW) in double, from the frame block's 4 OSK_F_VIEWPROJ rows. */
static inline int osk_viewproj_inv_d(const f32 (*vp_crw)[4], double inv[16]) {
    double m[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) m[r * 4 + c] = (double)vp_crw[r][c];
    return osk_invert4x4_d(m, inv);
}

/* The receivers' rows (frame OSK_F_SHADOW_M): tex = the box's rows (world relative to the box's camera -> u, v, light
 * depth), moved to this frame's camera, the moments' 0.5 taken off the depth (shadow_f.cg), times inverse(ViewProj_CRW).
 * All in double; the result is rounded once. */
static inline void osk_shadow_receiver_rows(f32 (*out)[4], const double inv[16], const f32 (*tex)[4], const f32 box_cam[3],
                                            const f32 cam[3]) {
    const double dc[3] = {(double)cam[0] - (double)box_cam[0], (double)cam[1] - (double)box_cam[1],
                          (double)cam[2] - (double)box_cam[2]};
    double sh[3][4];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) sh[r][c] = (double)tex[r][c];
        sh[r][3] = (double)tex[r][3] + sh[r][0] * dc[0] + sh[r][1] * dc[1] + sh[r][2] * dc[2];
    }
    sh[2][3] -= 0.5;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++) s += sh[r][k] * inv[k * 4 + c];
            out[r][c] = (f32)s;
        }
}

/* The sun has moved enough since the newest static layer to draw another (gfx_shadow.c). Skyrim (TESV.exe defaults
 * fSunUpdateThreshold 0.5, fSunShadowUpdateTime 1.0) holds the shadow direction until the sun has moved 0.5 degrees, then
 * glides it to the new one over 1 s, drawing its map every frame. The static layer here takes 17..25 frames to draw, so a
 * glide would still be 2 or 3 visible steps; instead the next layer starts as soon as the last is done, with the sun of
 * that moment, and the steps stay far below a texel (tests/gfx_test_shadowjitter.c sun_step_test). The old step (0.008)
 * moved shadow ends up to ~1.6 texels at once every ~5.5 s. Also what a camera-only rebuild compares: under a still sun the
 * light's basis and texel grid stay bit for bit. 0.004: half the old step (<= 0.82 texel). 0.0002 (0.06 texel) redraws the
 * map without pause while he stands with the clock running, and on the Vita that dropped every ~19th frame in Whiterun's
 * market (87 frames over 25 ms in 30 s against 43 here and 34 at 0.008): the 60 fps comes first. */
#define OSK_SHADOW_SUN_STEP 0.004f
static inline int osk_shadow_sun_moved(const f32 sun[3], const f32 held[3]) {
    return fabsf(sun[0] - held[0]) + fabsf(sun[1] - held[1]) + fabsf(sun[2] - held[2]) > OSK_SHADOW_SUN_STEP;
}

/* A load, a fast travel, a teleport: the camera itself has left the box's neighbourhood (0.4 radius^2, as before), so the
 * whole map is made at once. The swing of the lead (view turned round, speed changes) never counts: the background rebuild
 * follows it without a stall. */
static inline int osk_shadow_cam_jumped(const f32 cam[3], const f32 box_cam[3], f32 radius) {
    const f32 dx = cam[0] - box_cam[0], dy = cam[1] - box_cam[1], dz = cam[2] - box_cam[2];
    return dx * dx + dy * dy + dz * dz > radius * radius * 0.4f;
}

/* A new map takes `steps` more frames of its own, and the movers' passes (three frames each, every `gap` frames) go in
 * between. 1 = at this speed (units a frame) the camera, `from` units away from where the new map was begun, would be too far
 * before it is done (osk_shadow_cam_jumped: all of it in one frame, 30 ms of GPU time): the map goes first. */
static inline int osk_shadow_hurry(f32 from, f32 speed, u32 steps, u32 gap, f32 radius) {
    const f32 frames = (f32)steps * (gap > 3u ? (f32)gap / (f32)(gap - 3u) : 4.0f);
    return from + speed * frames > 0.5f * radius; /* cam_jumped at 0.63 */
}

/* Frames of velocity the map's centre leads the camera by: about the frames a map takes to make, never more than half the
 * radius of travel. Ramps in between 0.5 and 1.5 units a frame (it used to switch on at 1: a cart rocking at about that
 * speed moved the centre 35 units back and forth). */
static inline f32 osk_shadow_lead_frames(f32 speed, f32 radius) {
    if (!(speed > 0.5f)) return 0.0f;
    const f32 ramp = speed >= 1.5f ? 1.0f : speed - 0.5f;
    return ramp * fminf(35.0f, radius * 0.5f / speed);
}

#define OSK_SHADOW_LEAD_FRAC   0.20f  /* the lead ahead of the camera, of the radius */
#define OSK_SHADOW_SPIN_ON     0.028f /* radians of yaw a frame (1.6 degrees) that count as spinning ... */
#define OSK_SHADOW_SPIN_OFF    0.012f /* ... until the turning has dropped below this (0.7 degrees) */
#define OSK_SHADOW_SPIN_DECAY  0.90f  /* the turn rate's peak decays by this a frame (a spin ends ~13 frames after it stops) */
#define OSK_SHADOW_SPIN_SLACK  240.0f /* the held lead is this much shorter at most: < SH_RECENTER (300, gfx_shadow.c) */

typedef struct OskShadowLead {
    f32 dir[2];   /* last frame's view direction (unit, horizontal) */
    f32 off[2];   /* last frame's lead */
    f32 hold[2];  /* the lead held while spinning */
    f32 spin;     /* peak turn rate, radians a frame */
    int spinning, init;
} OskShadowLead;

/* The lead of the map's centre ahead of the camera (x, y) for the horizontal view direction (fx, fy) (any length; ~0 = looking
 * straight up or down: no lead) and the map's radius. cut = the camera jumped: start over. */
static inline void osk_shadow_lead(OskShadowLead *s, f32 fx, f32 fy, f32 radius, int cut, f32 out[2]) {
    const f32 l = sqrtf(fx * fx + fy * fy), full = radius * OSK_SHADOW_LEAD_FRAC;
    if (!(l > 1e-4f)) {
        out[0] = out[1] = 0.0f;
        s->off[0] = s->off[1] = 0.0f;
        return;
    }
    const f32 ux = fx / l, uy = fy / l;
    if (!s->init || cut) {
        s->init = 1;
        s->spinning = 0;
        s->spin = 0.0f;
        s->dir[0] = ux, s->dir[1] = uy;
        s->off[0] = ux * full, s->off[1] = uy * full;
    }
    const f32 turn = fabsf(atan2f(s->dir[0] * uy - s->dir[1] * ux, s->dir[0] * ux + s->dir[1] * uy));
    s->dir[0] = ux, s->dir[1] = uy;
    s->spin = fmaxf(turn, s->spin * OSK_SHADOW_SPIN_DECAY);
    if (!s->spinning && s->spin > OSK_SHADOW_SPIN_ON) {
        /* hold where the lead was, shortened by less than a recentre: the box it was made for stays */
        const f32 ol = sqrtf(s->off[0] * s->off[0] + s->off[1] * s->off[1]);
        const f32 k = ol > OSK_SHADOW_SPIN_SLACK ? 1.0f - OSK_SHADOW_SPIN_SLACK / ol : 0.0f;
        s->hold[0] = s->off[0] * k, s->hold[1] = s->off[1] * k;
        s->spinning = 1;
    } else if (s->spinning && s->spin < OSK_SHADOW_SPIN_OFF) {
        s->spinning = 0;
    }
    if (s->spinning) {
        /* the held lead keeps its length within the current radius' full lead (the radius may change mid-spin) */
        const f32 hl = sqrtf(s->hold[0] * s->hold[0] + s->hold[1] * s->hold[1]), k = hl > full ? full / hl : 1.0f;
        out[0] = s->hold[0] * k, out[1] = s->hold[1] * k;
    } else {
        out[0] = ux * full, out[1] = uy * full;
    }
    s->off[0] = out[0], s->off[1] = out[1];
}

/* The level of detail somebody's clothes and limbs cast with (osk/actorlod.h: err[] of its `levels` levels, in units): the
 * coarsest within 1.3 units where the map has one texel for 4.6, and from OSK_SHADOW_SKIN_NEAR on within `far_err`. A mesh may have a single reduced level: "the one before the coarsest" drew those in full, the bound hands
 * of the prisoners on the cart with 5,528 triangles each, in every tile they reach. */
#define OSK_SHADOW_SKIN_NEAR 640.0f
static inline u32 osk_shadow_skin_lod(const f32 *err, u32 levels, f32 scale, f32 dist, f32 far_err) {
    const f32 most = dist >= OSK_SHADOW_SKIN_NEAR ? far_err : 1.3f;
    u32 lv = levels ? 1u : 0u;
    while (lv && lv < levels && err[lv] * scale <= most) lv++;
    return lv;
}

/* Whether the shadows of what moves are drawn in every frame (1) or in every second one (2) where the mode wants them live.
 * They step back only when the frames are about to miss their place on the screen, several times in a row: late_us is how long
 * after the last picture the next one was ready (OskGfxExtraStats.flip_late_us, < 0 = nothing new), interval_us the time a
 * picture stays. What the governor leaves out says nothing about it: in the 30 fps mode it is at its limit on the whole ride
 * to Helgen and every frame is in time. After OSK_SHADOW_LIVE_HOLD frames in time they are drawn in every frame again. */
#define OSK_SHADOW_LIVE_HOLD 600u
typedef struct OskShadowLive { u32 live, late, good; } OskShadowLive;
static inline u32 osk_shadow_live(OskShadowLive *l, s32 late_us, s32 interval_us) {
    if (!l->live) l->live = 1u, l->late = l->good = 0u;
    if (late_us < 0) return l->live;
    if (late_us > interval_us * 3 / 4) {
        l->good = 0u;
        if (l->late < 12u) l->late += 3u;
        if (l->late >= 9u) l->live = 2u;
    } else {
        if (l->late) l->late--;
        if (l->live == 2u && ++l->good >= OSK_SHADOW_LIVE_HOLD) l->live = 1u, l->late = l->good = 0u;
    }
    return l->live;
}

#endif
