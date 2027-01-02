/* Which triangles of clothes and armour with an alpha test really touch a hole. On a body such a piece is drawn in two steps (its depth
 * with the holes, then its colour at that depth): every vertex twice, and the test makes the chip shade whatever it had put off for
 * those pixels. 1.7 ms of a 60th of a second for the three people in Helgen's cart, whose shirts have a torn hem. All the rest of
 * them is as solid as anything else and is drawn so, once. Pure logic. */
#ifndef OSK_GFX_CUTOUT_H
#define OSK_GFX_CUTOUT_H

#include <math.h>

#include <osk/types.h>

#define OSK_CUTOUT_NEAR 0.5f /* blocks around a triangle that count too: smoothing and the smaller levels mix the next texels in */

typedef struct OskCutout {
    const u8 *least; /* [y * w + x]: the lowest opacity in that block of 4 x 4 texels */
    u32 w, h;        /* in blocks, powers of two */
    u8 clamp_s, clamp_t;
} OskCutout;

/* The lowest opacity in a BC3 block (bc2: BC2), `v` its first 8 bytes. */
static inline u8 osk_cutout_block(u64 v, int bc2) {
    if (bc2) {
        u32 a = 15u;
        if (v != ~0ull)
            for (u32 k = 0; k < 64u; k += 4u)
                if ((v >> k & 15u) < a) a = (u32)(v >> k & 15u);
        return (u8)(a * 17u);
    }
    const u32 p = (u32)(v & 255u), q = (u32)(v >> 8 & 255u);
    if (p == q && !(v >> 16)) return (u8)p;
    u32 l[8] = {p, q}, least = 255u;
    for (u32 k = 1; k < 7u; k++) l[k + 1u] = p > q ? ((7u - k) * p + k * q + 3u) / 7u : k < 5u ? ((5u - k) * p + k * q + 2u) / 5u : k == 5u ? 0u : 255u;
    for (u32 k = 0; k < 16u; k++) {
        const u32 a = l[v >> (16u + 3u * k) & 7u];
        if (a < least) least = a;
    }
    return (u8)least;
}

static inline u32 osk_cutout_at(int i, u32 n, int clamp) { return clamp ? (u32)(i < 0 ? 0 : i >= (int)n ? (int)n - 1 : i) : (u32)i & (n - 1u); }

/* Can any pixel of the triangle with these texture coordinates fail "picture x vertex > ref" (ref and vertex, its lowest opacity: 0 to 255)? */
static inline int osk_cutout_touches(const OskCutout *c, const f32 uv[3][2], u32 vertex, f32 ref) {
    if ((f32)vertex <= ref) return 1;
    const f32 least = (ref + 1.0f) * 255.0f / (f32)vertex; /* (+ 1: the shader's rounding) */
    f32 p[3][2];
    for (int i = 0; i < 3; i++) p[i][0] = uv[i][0] * (f32)c->w, p[i][1] = uv[i][1] * (f32)c->h;
    const f32 y0 = fminf(p[0][1], fminf(p[1][1], p[2][1])) - OSK_CUTOUT_NEAR, y1 = fmaxf(p[0][1], fmaxf(p[1][1], p[2][1])) + OSK_CUTOUT_NEAR;
    const f32 x0 = fminf(p[0][0], fminf(p[1][0], p[2][0])), x1 = fmaxf(p[0][0], fmaxf(p[1][0], p[2][0]));
    if (!(x0 > -30000.0f && x1 < 30000.0f && y0 > -30000.0f && y1 < 30000.0f) || x1 - x0 > 2.0f * (f32)c->w || y1 - y0 > 2.0f * (f32)c->h) return 1;
    for (int r = (int)floorf(y0); r <= (int)floorf(y1); r++) {
        const f32 a = (f32)r - OSK_CUTOUT_NEAR, b = (f32)r + 1.0f + OSK_CUTOUT_NEAR; /* what of the triangle counts for this row */
        f32 l = 1e9f, h = -1e9f;
        for (int e = 0; e < 3; e++) {
            const f32 *u = p[e], *v = p[(e + 1) % 3];
            if (u[1] > v[1]) { const f32 *t = u; u = v, v = t; }
            if (v[1] < a || u[1] > b) continue;
            const f32 d = v[1] - u[1], k = d > 1e-6f ? (v[0] - u[0]) / d : 0.0f;
            const f32 xa = d > 1e-6f && a > u[1] ? u[0] + (a - u[1]) * k : u[0], xb = d > 1e-6f && b < v[1] ? u[0] + (b - u[1]) * k : v[0];
            l = fminf(l, fminf(xa, xb)), h = fmaxf(h, fmaxf(xa, xb));
        }
        if (l > h) continue;
        const u8 *row = c->least + osk_cutout_at(r, c->h, c->clamp_t) * c->w;
        for (int x = (int)floorf(l - OSK_CUTOUT_NEAR); x <= (int)floorf(h + OSK_CUTOUT_NEAR); x++)
            if ((f32)row[osk_cutout_at(x, c->w, c->clamp_s)] <= least) return 1;
    }
    return 0;
}

#endif
