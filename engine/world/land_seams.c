#include "world/land_seams.h"

#include <math.h>
#include <string.h>

#define N OSK_TERRAIN_QUAD_VERTS
#define LAYERS OSK_TERRAIN_QUAD_LAYERS
#define NONE 0xFFFFu

typedef struct Side {
    const OskTerrainQuad *q;
    u8 (*w)[4];        /* weights of layers 1..4; the base has what is left */
    u8 in[LAYERS];     /* per common texture: its layers in this quadrant (a bit each; the same one may be there twice) */
} Side;

static int side(Side *s, OskTerrainHeader *h, u32 q) {
    s->q = &h->quad[q];
    s->w = (u8(*)[4])((u8 *)h + s->q->weight_offset);
    return s->q->dropped_layers != 0;
}

/* The textures all n have. */
static u32 common(Side *s, u32 n) {
    u32 c = 0;
    for (u32 l = 0; l < (s[0].q->layer_count ? s[0].q->layer_count : 1u); l++) {
        const u64 key = s[0].q->layer_keys[l];
        u32 i = 0, had = 0;
        for (; i < n; i++) {
            u8 in = 0;
            for (u32 k = 0; k < (s[i].q->layer_count ? s[i].q->layer_count : 1u); k++) in |= (u8)((s[i].q->layer_keys[k] == key) << k);
            if (!in) break;
            s[i].in[c] = in;
        }
        for (u32 k = 0; k < l; k++) had |= s[0].q->layer_keys[k] == key;
        if (i == n && !had) c++;
    }
    return c;
}

static void shares(const Side *s, u32 v, f32 out[LAYERS]) {
    u8 w[4];
    memcpy(w, s->w[v], 4);
    out[0] = 1.f;
    for (u32 l = 1; l < LAYERS; l++) out[l] = l < s->q->layer_count ? w[l - 1] * (1.f / 255.f) : 0.f, out[0] -= out[l];
    if (out[0] < 0.f) out[0] = 0.f;
}

static void put(Side *s, u32 v, const f32 x[LAYERS]) {
    u8 w[4];
    int left = 255;
    f32 sum = 0.f;
    for (u32 l = 1; l < LAYERS; l++) sum += x[l] > 0.f ? x[l] : 0.f;
    const f32 by = sum > 1.f ? 255.f / sum : 255.f; /* more than a whole: less of each */
    for (u32 l = 1; l < LAYERS; l++) {
        int k = (int)(x[l] * by + 0.5f);
        k = k < 0 ? 0 : k > left ? left : k;
        w[l - 1] = (u8)k, left -= k;
    }
    memcpy(s->w[v], w, 4);
}

/* The mix t of the common textures as this side's layers. */
static void as_layers(const Side *s, u32 c, const f32 t[LAYERS], f32 x[LAYERS]) {
    for (u32 l = 0; l < LAYERS; l++) x[l] = 0.f;
    for (u32 k = 0; k < c; k++)
        for (u32 l = 0; l < LAYERS; l++)
            if (s->in[k] >> l & 1u) { x[l] = t[k]; break; }
}

/* One point, vertex v[i] of side i: the mean of all, of the common textures. What the others had of it goes to these as they
 * are there, and along the whole line (`usual`). fade[i]: the vertex behind it, which goes half the way (NONE: no). */
static void meet(Side *s, u32 n, u32 c, const u32 *v, const u32 *fade, const f32 usual[LAYERS]) {
    f32 had[4][LAYERS], x[LAYERS], t[LAYERS] = {0}, sum = 0.f, all = 0.f, most = 0.f;
    for (u32 i = 0; i < n; i++) {
        shares(&s[i], v[i], had[i]);
        for (u32 k = 0; k < c; k++)
            for (u32 l = 0; l < LAYERS; l++)
                if (s[i].in[k] >> l & 1u) t[k] += had[i][l] / (f32)n;
    }
    for (u32 k = 0; k < c; k++) sum += t[k], all += t[k] + 0.25f * usual[k];
    const f32 lack = sum < 1.f ? 1.f - sum : 0.f;
    for (u32 k = 0; k < c; k++) t[k] += all > 1e-3f ? lack * (t[k] + 0.25f * usual[k]) / all : lack / (f32)c;
    for (u32 i = 0; i < n; i++) {
        as_layers(&s[i], c, t, x);
        for (u32 l = 0; l < LAYERS; l++) most = fmaxf(most, fabsf(x[l] - had[i][l]));
    }
    /* The game paints some points with more than a whole, and takes the base away for it (1 - sum): alike only over one base. */
    const int over = sum > 1.f + 1.5f / 255.f;
    int one = 1;
    for (u32 i = 1; i < n; i++) one &= s[i].q->layer_keys[0] == s[0].q->layer_keys[0];
    if (most < 1.5f / 255.f && (!over || one)) return;
    /* Else less of each texture: stored one layer after the other until it is full, and each quadrant has an order of its own,
     * one mix would become two. */
    if (sum > 1.f) for (u32 k = 0; k < c; k++) t[k] /= sum;
    for (u32 i = 0; i < n; i++) {
        as_layers(&s[i], c, t, x);
        put(&s[i], v[i], x);
        if (!fade || fade[i] == NONE) continue;
        f32 in[LAYERS];
        shares(&s[i], fade[i], in);
        for (u32 l = 1; l < LAYERS; l++) in[l] += 0.5f * (x[l] - had[i][l]);
        put(&s[i], fade[i], in);
    }
}

/* A line of two quadrants: from vertex a0 and b0 on, `step` apart, without its ends (or with one: what lies there is met by
 * another). `back`: from it into a (-back) and into b (+back). */
static void line(OskTerrainHeader *ha, u32 qa, OskTerrainHeader *hb, u32 qb, u32 a0, u32 b0, u32 step, u32 back) {
    Side s[2];
    if (!(side(&s[0], ha, qa) | side(&s[1], hb, qb))) return;
    const u32 c = common(s, 2);
    if (!c) return;
    f32 usual[LAYERS] = {0};
    for (u32 i = 0; i < N; i++)
        for (u32 j = 0; j < 2; j++) {
            f32 x[LAYERS];
            shares(&s[j], (j ? b0 : a0) + i * step, x);
            for (u32 k = 0; k < c; k++)
                for (u32 l = 0; l < LAYERS; l++)
                    if (s[j].in[k] >> l & 1u) usual[k] += x[l] * (0.5f / N);
        }
    for (u32 i = 1; i + 1 < N; i++) {
        const u32 v[2] = {a0 + i * step, b0 + i * step}, fade[2] = {v[0] - back, v[1] + back};
        meet(s, 2, c, v, fade, usual);
    }
}

static void point(OskTerrainHeader *const *h, const u32 *q, const u32 *v, u32 n) {
    Side s[4];
    int any = 0;
    const f32 usual[LAYERS] = {0};
    for (u32 i = 0; i < n; i++) any |= side(&s[i], h[i], q[i]);
    const u32 c = any ? common(s, n) : 0;
    if (c) meet(s, n, c, v, NULL, usual);
}

enum { SW = 0, SE = N - 1, NW = N * (N - 1), NE = N * N - 1 }; /* a quadrant's corners */

void osk_land_seams_inside(OskTerrainHeader *h) {
    line(h, 0, h, 1, SE, SW, N, 1);
    line(h, 2, h, 3, SE, SW, N, 1);
    line(h, 0, h, 2, NW, SW, 1, N);
    line(h, 1, h, 3, NW, SW, 1, N);
    OskTerrainHeader *const c[4] = {h, h, h, h};
    const u32 q[4] = {0, 1, 2, 3}, v[4] = {NE, NW, SE, SW};
    point(c, q, v, 4);
    point(c, (const u32[2]){0, 1}, (const u32[2]){SE, SW}, 2); /* the lines' outer ends, until the next cell is there */
    point(c, (const u32[2]){2, 3}, (const u32[2]){NE, NW}, 2);
    point(c, (const u32[2]){0, 2}, (const u32[2]){NW, SW}, 2);
    point(c, (const u32[2]){1, 3}, (const u32[2]){NE, SE}, 2);
}

void osk_land_seams_between(OskTerrainHeader *a, OskTerrainHeader *b, int north) {
    OskTerrainHeader *const c[4] = {a, a, b, b};
    if (north) {
        line(a, 2, b, 0, NW, SW, 1, N);
        line(a, 3, b, 1, NW, SW, 1, N);
        point(c, (const u32[4]){2, 3, 0, 1}, (const u32[4]){NE, NW, SE, SW}, 4);
    } else {
        line(a, 1, b, 0, SE, SW, N, 1);
        line(a, 3, b, 2, SE, SW, N, 1);
        point(c, (const u32[4]){1, 3, 0, 2}, (const u32[4]){NE, SE, NW, SW}, 4);
    }
}

void osk_land_seams_corner(OskTerrainHeader *const c[4]) {
    static const u32 kq[4] = {3, 2, 1, 0}, kv[4] = {NE, NW, SE, SW};
    OskTerrainHeader *h[4];
    u32 q[4], v[4], n = 0;
    for (u32 i = 0; i < 4; i++)
        if (c[i]) h[n] = c[i], q[n] = kq[i], v[n++] = kv[i];
    if (n > 1) point(h, q, v, n);
}
