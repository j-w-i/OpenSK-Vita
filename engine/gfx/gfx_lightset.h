/* T-LIGHTSETS: which point lights each draw uses, chosen at the DRAW instead of at the camera.
 *
 * The frame block holds 4 point lights. Filling them once per frame with the lights nearest the camera made lamps switch
 * on surfaces as the camera walked. Here the app gives up to OSK_VIEW_LIGHTS lights (OskFrameView.light_set) and every
 * draw takes the (at most K) lights that contribute most at its own bounding sphere. A still draw under still lights has
 * the same set from every camera position, so nothing can pop; what does change with time changes in small steps:
 *   - a contribution below `eps` (a few % of the scene's own light) is left out, and between eps and 2 eps it is scaled
 *     up from 0, so a light entering a moving draw's sphere, or fading at the range edge, has no step;
 *   - when more than K lights reach a draw: a still draw keeps the K best of the lights at full brightness, and one that
 *     fades in or out trades its slot with the light it displaces by crossfade; on a moving draw each kept light is
 *     scaled by its lead over the best dropped one, so two lights swap only when both are at 0;
 *   - the per-pixel cap (OskLightCap): the draws smallest on screen are lit per vertex instead of per pixel, at the
 *     fragment cost of an unlit draw; the two crossfade over a band of their size (osk_lset_mode).
 * A set is a 32-bit key: one byte per shader light slot, high nibble = light index, low nibble = weight 1..15 (0 = empty
 * slot). Draws with the same key share one copy of the frame block (gfx_submit.c lset_frame).
 *
 * Header-only, no allocation, no Vita code: gfx_submit.c (job workers, read-only) and osk-sim's mock submit use the same
 * decisions. Unit test: tests/gfx_test_lightset.c. */
#ifndef OSK_GFX_LIGHTSET_H
#define OSK_GFX_LIGHTSET_H

#include <math.h>
#include <string.h>
#include <osk/world.h>
#include "common/draw.h"
#include "gfx/gfx_cpuskin.h" /* osk_draw_world_sphere */
#include "gfx/gfx_lightbox.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#ifdef OSK_MANY_LIGHTS /* test build: 8 slots per draw, 5-bit light index + 3-bit weight */
#define OSK_LSET_SLOTS 8u
#define OSK_LSET_WSHIFT 3u
#define OSK_LSET_MAX 250u
#define OSK_LSET_HASH_BITS 10u
typedef u64 OskLsetKey;
#else
#define OSK_LSET_WSHIFT 4u
#define OSK_LSET_HASH_BITS 8u
typedef u32 OskLsetKey;
#define OSK_LSET_SLOTS 4u     /* shader_abi.h OSK_MAX_POINT_LIGHTS: every _pl2 / _pl4 program evaluates all 4 slots (pl2:
                               * slots 0-1 per pixel, 2-3 per vertex), so 4 lights cost the GPU the same as 1 */
#define OSK_LSET_MAX 120u     /* distinct sets a frame numbers (7 sort-key bits) */
#endif
#define OSK_LSET_WMAX ((1u << OSK_LSET_WSHIFT) - 1u) /* weight steps: 15 */
#define OSK_LSET_EPS_REL 0.05f /* smallest useful contribution, as a share of the scene's ambient + part of the sun */
#define OSK_LSET_EPS_MIN 0.004f /* ... and at least this (about 1/255) */

#if OSK_VIEW_LIGHTS != 16 && !defined(OSK_MANY_LIGHTS)
#error "gfx_lightset.h: the set key has 4-bit light indices"
#endif

/* One frame's lights in canonical order (independent of the camera, so a light keeps its shader slot). */
typedef struct OskLightSets {
    f32 x[OSK_VIEW_LIGHTS], y[OSK_VIEW_LIGHTS], z[OSK_VIEW_LIGHTS], r[OSK_VIEW_LIGHTS];
    f32 peak[OSK_VIEW_LIGHTS];   /* brightest colour channel */
    f32 ir2[OSK_VIEW_LIGHTS];    /* 1 / radius^2 */
    f32 rgb[OSK_VIEW_LIGHTS][3];
    f32 lo[3], hi[3];            /* box around all the light spheres */
    f32 fade[OSK_VIEW_LIGHTS];   /* 1 still and full, 0..1 fading (already in rgb), -1 moving (magic) */
    f32 age[OSK_VIEW_LIGHTS];    /* OskFrameView.light_set_age: 0..1 entering or leaving the view unseen (not in rgb) */
    f32 full[OSK_VIEW_LIGHTS];   /* peak without the fade */
    f32 cone[OSK_VIEW_LIGHTS];   /* draw.h point_lights */
    u32 n, k;                    /* lights, slots per draw (<= 4) */
    f32 eps;
    f32 px;                      /* this frame's OskLightCap threshold */
} OskLightSets;

/* The contribution a point light needs before anyone can see it: the scene's own light. Ambient counts whole (it is on
 * every surface), the sun a quarter (it misses the surfaces turned away from it). */
static inline f32 osk_lset_eps(const OskFrameView *v) {
    f32 s = 0.0f;
    for (int c = 0; c < 3; c++) {
        f32 a = v->env_valid ? v->ambient_matrix[c][3] : v->ambient_color[c];
        s += (a > 0.0f ? a : 0.0f) + 0.25f * v->sun_color[c];
    }
    s *= OSK_LSET_EPS_REL * (1.0f / 3.0f);
    return s > OSK_LSET_EPS_MIN ? s : OSK_LSET_EPS_MIN;
}

static inline int osk_lset_before(const f32 a[8], const f32 b[8]) { /* canonical light order */
    if (a[3] != b[3]) return a[3] > b[3];
    if (a[0] != b[0]) return a[0] < b[0];
    if (a[1] != b[1]) return a[1] < b[1];
    return a[2] < b[2];
}

/* Builds the frame's lights from view->light_set. k = light slots per draw (0 = none). */
static inline void osk_lset_begin(OskLightSets *s, const OskFrameView *v, u32 k) {
    memset(s, 0, sizeof *s);
    s->k = k < OSK_LSET_SLOTS ? k : OSK_LSET_SLOTS;
    s->eps = osk_lset_eps(v);
    if (!s->k) return;
    u8 ord[OSK_VIEW_LIGHTS];
    u32 n = 0;
    for (u32 l = 0; l < v->light_set_count && l < OSK_VIEW_LIGHTS; l++) {
        const f32 *L = v->light_set[l];
        f32 p = L[4] > L[5] ? L[4] : L[5];
        if (L[6] > p) p = L[6];
        if (!(p > s->eps) || !(L[3] > 1.0f)) continue; /* never above eps at any draw */
        u32 j = n++;
        for (; j > 0 && osk_lset_before(L, v->light_set[ord[j - 1]]); j--) ord[j] = ord[j - 1];
        ord[j] = (u8)l;
    }
    for (u32 i = 0; i < n; i++) {
        const f32 *L = v->light_set[ord[i]];
        s->x[i] = L[0]; s->y[i] = L[1]; s->z[i] = L[2]; s->r[i] = L[3];
        s->ir2[i] = 1.0f / (L[3] * L[3]);
        f32 p = L[4];
        for (int c = 0; c < 3; c++) {
            s->rgb[i][c] = L[4 + c];
            if (L[4 + c] > p) p = L[4 + c];
            f32 a = L[c] - L[3], b = L[c] + L[3];
            if (!i || a < s->lo[c]) s->lo[c] = a;
            if (!i || b > s->hi[c]) s->hi[c] = b;
        }
        s->peak[i] = p;
        s->fade[i] = L[7];
        s->age[i] = v->light_set_age[ord[i]] < 1.0f ? v->light_set_age[ord[i]] : 1.0f;
        s->cone[i] = L[8];
        s->full[i] = L[7] > 0.0f && L[7] < 1.0f ? p / L[7] : p;
    }
    for (u32 i = n; i < OSK_VIEW_LIGHTS; i++) s->r[i] = -1e18f; /* the 4-wide test never hits the unused lanes */
    s->n = n;
}

/* Bit l set: light l's sphere meets the draw's sphere (c, r). */
static inline u32 osk_lset_hits(const OskLightSets *s, const f32 c[3], f32 r) {
    if (!s->n) return 0;
    for (int a = 0; a < 3; a++)
        if (c[a] + r <= s->lo[a] || c[a] - r >= s->hi[a]) return 0;
    u32 m = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    /* sign bits of d^2 - (r + R)^2: no compare, so GCC's ARMv7 scalarised vcltq_f32 (core/neon_cmp.h) does not matter */
    const float32x4_t cx = vdupq_n_f32(c[0]), cy = vdupq_n_f32(c[1]), cz = vdupq_n_f32(c[2]), cr = vdupq_n_f32(r);
    static const u32 k_bit[4] = {1u, 2u, 4u, 8u};
    const uint32x4_t bit = vld1q_u32(k_bit), zero = vdupq_n_u32(0);
    uint32x4_t acc = zero;
    for (u32 i = 0; i < s->n; i += 4) {
        float32x4_t dx = vsubq_f32(cx, vld1q_f32(s->x + i)), dy = vsubq_f32(cy, vld1q_f32(s->y + i));
        float32x4_t dz = vsubq_f32(cz, vld1q_f32(s->z + i)), rr = vaddq_f32(cr, vld1q_f32(s->r + i));
        /* unused lanes have R = -1e18: rr < 0, squared it would hit, so keep only rr >= 0 */
        float32x4_t t = vmulq_f32(dx, dx);
        t = vmlaq_f32(t, dy, dy);
        t = vmlaq_f32(t, dz, dz);
        t = vmlsq_f32(t, rr, rr);
        uint32x4_t neg = vshrq_n_u32(vreinterpretq_u32_f32(t), 31), pos = vshrq_n_u32(vreinterpretq_u32_f32(rr), 31);
        neg = vmulq_u32(vbicq_u32(neg, pos), vshlq_u32(bit, vdupq_n_s32((int)i)));
        acc = vorrq_u32(acc, neg);
    }
    uint32x2_t h = vorr_u32(vget_low_u32(acc), vget_high_u32(acc));
    h = vorr_u32(h, vext_u32(h, h, 1));
    m = vget_lane_u32(h, 0);
#else
    for (u32 i = 0; i < s->n; i++) {
        f32 dx = c[0] - s->x[i], dy = c[1] - s->y[i], dz = c[2] - s->z[i], rr = r + s->r[i];
        if (dx * dx + dy * dy + dz * dz < rr * rr) m |= 1u << i;
    }
#endif
    return m;
}

static inline u32 osk_lset_count(OskLsetKey key) {
    u32 n = 0;
    for (; key; key >>= 8) n++;
    return n;
}

static inline int osk_lset_settled_(const OskLightSets *s, u32 i) { return s->fade[i] >= 1.0f && s->age[i] >= 1.0f; }

/* The set (key) of a draw with world bounding sphere (c, r); 0 = no point light reaches it. moving = its sphere changes
 * from frame to frame (actors). bx = the boxes around its triangles (a still draw; NULL = only the sphere is known). */
static inline OskLsetKey osk_lset_pick(const OskLightSets *s, const f32 c[3], f32 r, int moving, const OskLightBoxDraw *bx) {
    u32 m = osk_lset_hits(s, c, r);
    if (!m) return 0;
    f32 w[OSK_VIEW_LIGHTS], rv[OSK_VIEW_LIGHTS]; /* contribution, rank value; best rank first */
    u8 l[OSK_VIEW_LIGHTS];
    u32 n = 0;
    while (m) {
        const u32 i = (u32)__builtin_ctz(m);
        m &= m - 1u;
        f32 dx = c[0] - s->x[i], dy = c[1] - s->y[i], dz = c[2] - s->z[i];
        const f32 dc = sqrtf(dx * dx + dy * dy + dz * dz);
        f32 d = dc - r; /* nearest point of the draw (the shader's 1 - d^2 / R^2) */
        const f32 d2 = bx ? osk_lbox_dist2(bx, s->x[i], s->y[i], s->z[i]) : d > 0.0f ? d * d : 0.0f;
        const f32 wi = s->peak[i] * (1.0f - d2 * s->ir2[i]);
        if (wi <= s->eps) continue;
        /* rank: distance to the centre, so the lamps in the middle of a large draw come first. A still draw ranks a
         * fading light at its full brightness (its fade crossfades the swap below). */
        d = dc / (r + s->r[i]);
        f32 v = (moving ? s->peak[i] * s->age[i] : s->full[i]) * (1.0f - d * d);
        if (!moving && s->fade[i] < 0.0f) v += 1e6f;
        u32 j = n++;
        for (; j > 0 && rv[j - 1] < v; j--) { rv[j] = rv[j - 1]; w[j] = w[j - 1]; l[j] = l[j - 1]; }
        rv[j] = v; w[j] = wi; l[j] = (u8)i;
    }
    const u32 k = s->k;
    u32 slot = 0, spare = k; /* spare: the next light the K limit drops */
    u8 by[OSK_VIEW_LIGHTS];  /* weight of each light in the set */
    u32 used = 0;
    for (u32 i = 0; i < n && slot < k; i++, slot++) {
        u32 pick = i;
        f32 a = 1.0f;
        if (n > k && moving) { /* lead over the best dropped light: the two swap at 0 */
            a = (rv[i] - rv[k]) / (0.25f * rv[i]);
        } else if (n > k && (s->fade[l[i]] < 1.0f || s->age[l[i]] < 1.0f)) {
            f32 f = s->fade[l[i]];
            if (f < 0.0f) { /* moving light: takes the slot as its contribution passes the light it displaces */
                while (spare < n && !osk_lset_settled_(s, l[spare])) spare++;
                f = spare < n ? w[i] / (w[spare] + w[i]) : 1.0f;
                f = f < 1.0f / 3.0f ? 0.0f : (f - 1.0f / 3.0f) * 3.0f;
            } else if (s->age[l[i]] < f) {
                f = s->age[l[i]]; /* came into or leaves the view: the slot changes hands over its ramp */
            }
            while (spare < n && !osk_lset_settled_(s, l[spare])) spare++;
            if (spare < n) { /* crossfade: the dropped light leaves in the first half, the entering one comes in the second */
                if (f < 0.5f) { pick = spare; a = 1.0f - 2.0f * f; }
                else a = 2.0f * f - 1.0f;
                spare++;
            }
        }
        const f32 e = (w[pick] - s->eps) / s->eps;
        if (e < a) a = e;
        if (!(a > 0.0f)) continue;
        by[l[pick]] = a >= 1.0f ? OSK_LSET_WMAX : (u8)(a * (f32)OSK_LSET_WMAX + 0.5f);
        used |= 1u << l[pick];
    }
    /* slots in canonical light order: the key does not depend on which light is momentarily strongest */
    OskLsetKey key = 0;
    u32 sh = 0;
    for (; used; used &= used - 1u) {
        const u32 i = (u32)__builtin_ctz(used);
        if (by[i]) { key |= (OskLsetKey)((i << OSK_LSET_WSHIFT) | by[i]) << sh; sh += 8; }
    }
    return key;
}

/* The same set at `level` (0..1) of its brightness; 0 = nothing left. */
static inline OskLsetKey osk_lset_scale(OskLsetKey key, f32 level) {
    if (level >= 1.0f) return key;
    if (!(level > 0.0f)) return 0;
    OskLsetKey out = 0;
    u32 sh = 0;
    for (; key; key >>= 8) {
        u32 q = (u32)((f32)(u32)(key & OSK_LSET_WMAX) * level + 0.5f);
        if (q) { out |= ((key & (255u - OSK_LSET_WMAX)) | q) << sh; sh += 8; }
    }
    return out;
}

/* The set's shader rows: out[slot * 2] = position relative to cam + 1 / radius, out[slot * 2 + 1] = colour (shader_abi.h
 * OSK_F_POINT_LIGHT); unused slots are zero. */
static inline void osk_lset_rows(const OskLightSets *s, OskLsetKey key, const f32 cam[3], f32 out[2 * OSK_LSET_SLOTS][4]) {
    memset(out, 0, 2 * OSK_LSET_SLOTS * 4 * sizeof(f32));
    for (u32 i = 0; key; key >>= 8, i++) {
        const u32 l = (u32)(key & 255u) >> OSK_LSET_WSHIFT;
        const f32 w = (f32)(u32)(key & OSK_LSET_WMAX) * (1.0f / (f32)OSK_LSET_WMAX);
        out[i * 2][0] = s->x[l] - cam[0];
        out[i * 2][1] = s->y[l] - cam[1];
        out[i * 2][2] = s->z[l] - cam[2];
        out[i * 2][3] = 1.0f / s->r[l];
        for (int c = 0; c < 3; c++) out[i * 2 + 1][c] = s->rgb[l][c] * w;
        out[i * 2 + 1][3] = s->cone[l];
    }
}

/* ---- set numbers: 1..OSK_LSET_MAX per frame, in the order the draw list first uses them (game thread) ---- */
typedef struct OskLightSetTable {
    u32 n;
    OskLsetKey key[OSK_LSET_MAX + 1];
    u8 hash[1u << OSK_LSET_HASH_BITS];
} OskLightSetTable;

static inline void osk_lset_table_begin(OskLightSetTable *t) {
    t->n = 0;
    memset(t->hash, 0, sizeof t->hash);
}
static inline u32 osk_lset_lookup_(OskLightSetTable *t, OskLsetKey key) {
    const u64 k64 = key;
    u32 h = (((u32)k64 ^ (u32)(k64 >> 32) * 0x85EBCA6Bu) * 0x9E3779B1u) >> (32u - OSK_LSET_HASH_BITS);
    for (; t->hash[h]; h = (h + 1u) & ((1u << OSK_LSET_HASH_BITS) - 1u))
        if (t->key[t->hash[h]] == key) return t->hash[h];
    if (t->n >= OSK_LSET_MAX) return 0;
    t->hash[h] = (u8)++t->n;
    t->key[t->n] = key;
    return t->n;
}
/* The key's set number; 0 = the table is full (the draw keeps the frame block's own lights). */
static inline u32 osk_lset_id(OskLightSetTable *t, OskLsetKey key) {
    u32 id = osk_lset_lookup_(t, key);
    if (id) return id;
    if (sizeof key == 4 && key >> 16) { /* osk_lset_mode's crossfade (a light in slots n and n + 2): the light once, per pixel */
        const u32 a0 = key & 255u, a1 = (key >> 8) & 255u, b0 = (key >> 16) & 255u, b1 = (key >> 24) & 255u;
        if ((!a0 || !b0 || a0 >> 4 == b0 >> 4) && (!a1 || !b1 || a1 >> 4 == b1 >> 4)) key = (a0 ? a0 : b0) | (a1 ? a1 : b1) << 8;
    }
    OskLsetKey full = key; /* full: the set without its fades is more likely there already */
    for (u32 b = 0; b < 8 * sizeof key; b += 8)
        if ((key >> b) & 255u) full |= (OskLsetKey)OSK_LSET_WMAX << b;
    return osk_lset_lookup_(t, full);
}

/* ---- per-pixel point-lit draw cap ---------------------------------------------------------------------------------
 * A draw lit per pixel costs the GPU ~28 us more than unlit (T-GOVPL). The cap keeps the `max` draws with the largest lit
 * patch on screen (osk_lset_px) per pixel: below the threshold px a draw is lit per vertex, up to px * 1.5 the two
 * crossfade. Programs that light per vertex anyway (_pl4, terrain) are not counted. The threshold follows the size
 * histogram of the previous frames at a limited rate (the histogram does not depend on the threshold, so it cannot
 * oscillate). Bins: 8 per octave from 8 px to 2048 px. */
#define OSK_LCAP_BINS 64u
#define OSK_LCAP_MIN_PX 8.0f
#define OSK_LCAP_BAND 0.5f
#define OSK_LCAP_RISE 1.03f /* per frame */
#define OSK_LCAP_FALL 0.99f
typedef struct OskLightCap {
    f32 px;
    u32 lit; /* draws that could be lit per pixel this frame, before the cap */
    u32 h[OSK_LCAP_BINS];
} OskLightCap;

/* Size on screen (px, radius) of the part of a draw its set lights: the draw's world sphere (c, r) or the light's, the
 * smaller one, at the distance to the sphere's surface. */
static inline f32 osk_lset_px(const OskLightSets *s, OskLsetKey key, const f32 c[3], f32 r, const f32 cam[3], f32 proj_scale) {
    f32 reach = 0.0f;
    for (; key; key >>= 8) {
        const f32 q = s->r[(u32)(key & 255u) >> OSK_LSET_WSHIFT] * (f32)(u32)(key & OSK_LSET_WMAX) * (1.0f / (f32)OSK_LSET_WMAX);
        if (q > reach) reach = q;
    }
    f32 dx = c[0] - cam[0], dy = c[1] - cam[1], dz = c[2] - cam[2];
    f32 d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
    if (d < 1.0f) d = 1.0f;
    return (r < reach ? r : reach) * proj_scale / d;
}

/* The sphere for osk_lset_px: the mesh's, so all its submeshes fade together; an actor's is its root with a fixed radius,
 * so its body, head and clothes do too. */
#define OSK_LSET_ACTOR_R 128.0f
static inline f32 osk_lset_px_sphere(const f32 *W, const f32 sphere[4], int actor, f32 c[3]) {
    static const f32 k_actor[4] = {0.0f, 0.0f, 0.0f, OSK_LSET_ACTOR_R};
    return osk_draw_world_sphere(W, actor ? k_actor : sphere, c);
}

/* The threshold a frame uses (OskLightSets.px): 0 = every draw may be per pixel, a huge one = none, < 0 = every draw
 * even below OSK_LSET_PIXEL_PX. */
static inline f32 osk_lcap_px(const OskLightCap *c, u32 cap) { return cap == OSK_LSET_CAP_VERTEX ? 1e9f : cap == OSK_LSET_CAP_PIXEL ? -1.0f : c->px; }
static inline void osk_lcap_begin(OskLightCap *c) {
    c->lit = 0;
    memset(c->h, 0, sizeof c->h);
}
/* Bin of a size: the float's exponent and top 3 mantissa bits; osk_lcap_edge is a bin's lower edge. */
#define OSK_LCAP_BASE (0x41000000u >> 20) /* 8.0f */
static inline u32 osk_lcap_bin(f32 r_px) {
    u32 i;
    if (!(r_px >= OSK_LCAP_MIN_PX)) return 0;
    memcpy(&i, &r_px, 4);
    i = (i >> 20) - OSK_LCAP_BASE;
    return i < OSK_LCAP_BINS ? i : OSK_LCAP_BINS - 1u;
}
static inline f32 osk_lcap_edge(u32 b) {
    u32 i = (b + OSK_LCAP_BASE) << 20;
    f32 f;
    memcpy(&f, &i, 4);
    return f;
}
static inline void osk_lcap_add(OskLightCap *c, f32 r_px) {
    c->lit++;
    c->h[osk_lcap_bin(r_px)]++;
}
static inline f32 osk_lcap_level(f32 px, f32 r_px) {
    return px > 0.0f ? (r_px - px) / (px * OSK_LCAP_BAND) : 1.0f;
}

/* How a lit draw of lit patch size r_px is drawn: returns its key, *vertex = 1 = with the per-vertex (_plv) program.
 * per_pixel = its program lights slots 0-1 per pixel and slots 2-3 per vertex (_pl2) and has a _plv twin. Draws too small
 * to see the difference fade out altogether. */
#define OSK_LSET_OUT_PX 6.0f
#define OSK_LSET_PIXEL_PX 48.0f /* smaller lit patches are per vertex even under the cap */
static inline OskLsetKey osk_lset_mode(const OskLightSets *s, OskLsetKey key, f32 r_px, int per_pixel, u8 *vertex) {
    *vertex = 0;
    if (r_px < 2.0f * OSK_LSET_OUT_PX) key = osk_lset_scale(key, (r_px - OSK_LSET_OUT_PX) * (1.0f / OSK_LSET_OUT_PX));
    if (!key || !per_pixel || s->px < 0.0f) return key;
    const f32 a = osk_lcap_level(s->px > OSK_LSET_PIXEL_PX ? s->px : OSK_LSET_PIXEL_PX, r_px);
    if (a >= 1.0f) return key;
    if (!(a > 0.0f)) {
        *vertex = 1;
        return key;
    }
    if (key >> 16) return key; /* 3 or 4 lights: no spare slots to crossfade with */
    const u32 q4 = (u32)(a * 4.0f + 0.5f); /* quarter steps: few distinct sets */
    OskLsetKey out = 0;
    for (u32 sh = 0; sh < 16u && (key >> sh); sh += 8) { /* the light in slot n per pixel and in slot n + 2 per vertex */
        const u32 w = (u32)(key >> sh) & OSK_LSET_WMAX, l = (u32)(key >> sh) & (255u - OSK_LSET_WMAX), v = (w * q4 + 2u) / 4u;
        if (v) out |= (OskLsetKey)(l | v) << sh;
        if (w > v) out |= (OskLsetKey)(l | (w - v)) << (sh + 16u);
    }
    return out;
}
/* Next frame's threshold for at most `max` lit draws (0 = no cap). */
static inline void osk_lcap_end(OskLightCap *c, u32 max) {
    f32 want = 0.0f;
    u32 sum = 0;
    for (u32 b = OSK_LCAP_BINS; max && b-- > 0;) {
        sum += c->h[b];
        if (sum > max) { want = osk_lcap_edge(b + 1u < OSK_LCAP_BINS ? b + 1u : b); break; }
    }
    if (want > c->px) {
        f32 up = (c->px > OSK_LCAP_MIN_PX ? c->px : OSK_LCAP_MIN_PX) * OSK_LCAP_RISE;
        c->px = want < up ? want : up;
    } else {
        f32 down = c->px * OSK_LCAP_FALL;
        c->px = want > down ? want : down > OSK_LCAP_MIN_PX ? down : 0.0f;
    }
}

/* Object-space sphere of a LAND quadrant (its xy extent, the cell's z range): GfxSubDraw.sphere of terrain. */
static inline void osk_lset_terrain_sphere(const OskTerrainHeader *h, u32 q, f32 out[4]) {
    const f32 hz = 0.5f * (h->z_max - h->z_min);
    out[0] = ((f32)h->grid_x + 0.25f + 0.5f * (f32)(q & 1u)) * (f32)OSK_CELL_SIZE;
    out[1] = ((f32)h->grid_y + 0.25f + 0.5f * (f32)(q >> 1)) * (f32)OSK_CELL_SIZE;
    out[2] = 0.5f * (h->z_max + h->z_min);
    out[3] = sqrtf(2.0f * 1024.0f * 1024.0f + hz * hz);
}

/* The cap under the governor's pressure (gfx_governor.h: its point-light lever, 0 = off .. pl_max_px): `over` draws when
 * the governor has nothing left to shed, OSK_LCAP_OPEN x that while the frame fits its budget (a lit room has ~200-320
 * draws). over = 0: no cap. */
#define OSK_LCAP_OPEN 4u
static inline u32 osk_lcap_max(u32 over, f32 pl_px, f32 pl_max_px) {
    if (over == OSK_LSET_CAP_VERTEX || over == OSK_LSET_CAP_PIXEL) return 0;
    f32 p = pl_px > 0.0f && pl_max_px > 0.0f ? pl_px / pl_max_px : 0.0f;
    if (p > 1.0f) p = 1.0f;
    return over + (u32)((1.0f - p) * (f32)((OSK_LCAP_OPEN - 1u) * over) + 0.5f);
}

#endif
