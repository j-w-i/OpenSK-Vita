/* engine/world/land_seams.c: where a texture was left out of a quadrant of land, its seams to the next ones show one mix. */
#include "world/land_seams.h"
#include "core_check.h"

#include <math.h>
#include <string.h>

#define N 17
typedef struct Cell {
    OskTerrainHeader h;
    u8 w[4][N * N][4];
} Cell;

static u32 thick = 64; /* how much of a layer at most, 0..255: from 65 on, points painted with more than a whole */
/* Each quadrant takes `layers` of `of` textures, smooth weights; with dropped = 1 as a converter that left one out says it. */
static void make(Cell *c, u32 layers, u32 of, u32 dropped) {
    memset(c, 0, sizeof *c);
    for (u32 q = 0; q < 4; q++) {
        OskTerrainQuad *t = &c->h.quad[q];
        t->weight_offset = (u32)((u8 *)c->w[q] - (u8 *)c);
        t->layer_count = (u8)layers, t->dropped_layers = (u8)dropped;
        for (u32 l = 0; l < layers; l++) {
            int again;
            do {
                t->layer_keys[l] = 100u + rnd_below(of);
                again = 0;
                for (u32 k = 0; k < l; k++) again |= t->layer_keys[k] == t->layer_keys[l];
            } while (again && of >= layers);
        }
        for (u32 v = 0; v < N * N; v++)
            for (u32 l = 0; l < 4; l++) c->w[q][v][l] = l + 1 < layers ? (u8)rnd_below(thick) : (u8)0;
    }
}

static f32 share(const Cell *c, u32 q, u32 v, u64 key) {
    const OskTerrainQuad *t = &c->h.quad[q];
    f32 s = 0.f, base = 1.f;
    for (u32 l = 1; l < t->layer_count; l++) base -= c->w[q][v][l - 1] / 255.f, s += t->layer_keys[l] == key ? c->w[q][v][l - 1] / 255.f : 0.f;
    return s + (t->layer_keys[0] == key ? base : 0.f);
}
/* How differently two quadrants paint one point: 0 alike .. 1 nothing in common. */
static f32 apart(const Cell *a, u32 qa, u32 va, const Cell *b, u32 qb, u32 vb) {
    f32 d = 0.f;
    for (u64 k = 100; k < 132; k++) d += fabsf(share(a, qa, va, k) - share(b, qb, vb, k));
    return d * 0.5f;
}
static int meets(const Cell *a, u32 qa, const Cell *b, u32 qb) { /* have they a texture in common? */
    for (u32 i = 0; i < a->h.quad[qa].layer_count; i++)
        for (u32 k = 0; k < b->h.quad[qb].layer_count; k++) if (a->h.quad[qa].layer_keys[i] == b->h.quad[qb].layer_keys[k]) return 1;
    return 0;
}
static f32 row_apart(const Cell *a, u32 qa, const Cell *b, u32 qb, int north) {
    f32 m = 0.f;
    for (u32 i = 1; i < N - 1; i++) m = fmaxf(m, north ? apart(a, qa, N * (N - 1) + i, b, qb, i) : apart(a, qa, i * N + N - 1, b, qb, i * N));
    return m;
}

int main(void) {
    static Cell a, b, c, d, was;
    for (u32 round = 0; round < 200; round++) {
        thick = round % 3u ? 64 : 200;
        make(&a, 5, 8, 1), make(&b, 5, 8, round & 1u);
        was = a;
        osk_land_seams_inside(&a.h);
        if (meets(&a, 0, &a, 1)) CHECK(row_apart(&a, 0, &a, 1, 0) < 0.02f);
        if (meets(&a, 2, &a, 3)) CHECK(row_apart(&a, 2, &a, 3, 0) < 0.02f);
        if (meets(&a, 0, &a, 2)) CHECK(row_apart(&a, 0, &a, 2, 1) < 0.02f);
        if (meets(&a, 1, &a, 3)) CHECK(row_apart(&a, 1, &a, 3, 1) < 0.02f);
        for (u32 q = 0; q < 4; q++) /* only its edge and the row behind that */
            for (u32 v = 0; v < N * N; v++) {
                const u32 x = v % N, y = v / N;
                int sum = 0;
                for (u32 l = 0; l < 4; l++) sum += a.w[q][v][l];
                CHECK(sum <= 255 || !memcmp(a.w[q][v], was.w[q][v], 4));
                if ((q & 1u ? x > 1 : x < N - 2) && (q >> 1 ? y > 1 : y < N - 2)) CHECK(!memcmp(a.w[q][v], was.w[q][v], 4));
            }
        osk_land_seams_inside(&b.h);
        osk_land_seams_between(&a.h, &b.h, 0);
        CHECK(!meets(&a, 1, &b, 0) || row_apart(&a, 1, &b, 0, 0) < 0.02f);
        CHECK(!meets(&a, 3, &b, 2) || row_apart(&a, 3, &b, 2, 0) < 0.02f);
        was = a;
        osk_land_seams_between(&a.h, &b.h, 0); /* once more: as it is */
        for (u32 i = 0; i < sizeof a.w; i++) CHECK(abs(((u8 *)a.w)[i] - ((u8 *)was.w)[i]) <= 2);
        osk_land_seams_between(&a.h, &b.h, 1); /* (b north of it) */
        CHECK(!meets(&a, 2, &b, 0) || row_apart(&a, 2, &b, 0, 1) < 0.02f);
        /* where four meet, and one that is not there */
        make(&a, 5, 6, 1), make(&b, 5, 6, 0), make(&c, 5, 6, 0), make(&d, 5, 6, 0); /* (five of six: four have two in common at least) */
        osk_land_seams_corner((OskTerrainHeader *const[4]){&a.h, &b.h, &c.h, NULL});
        CHECK(apart(&a, 3, N * N - 1, &b, 2, N * (N - 1)) < 0.02f && apart(&a, 3, N * N - 1, &c, 1, N - 1) < 0.02f);
        osk_land_seams_corner((OskTerrainHeader *const[4]){&a.h, &b.h, &c.h, &d.h});
        CHECK(apart(&a, 3, N * N - 1, &d, 0, 0) < 0.02f && apart(&b, 2, N * (N - 1), &c, 1, N - 1) < 0.02f);
        /* nothing was left out: the land stays as it was painted */
        make(&a, 5, 8, 0), make(&b, 5, 8, 0);
        was = a, c = b;
        osk_land_seams_inside(&a.h), osk_land_seams_inside(&b.h), osk_land_seams_between(&a.h, &b.h, 1);
        CHECK(!memcmp(&a, &was, sizeof a) && !memcmp(&b, &c, sizeof b));
        /* the same on both sides, with more than a whole, over two bases: what is taken from the base shows one from the other */
        make(&a, 3, 3, 1);
        for (u32 q = 0; q < 2; q++) {
            a.h.quad[q].layer_keys[0] = 120 + q, a.h.quad[q].layer_keys[1] = 110 + q, a.h.quad[q].layer_keys[2] = 111 - q;
            for (u32 v = 0; v < N * N; v++) a.w[q][v][0] = a.w[q][v][1] = 200;
        }
        osk_land_seams_inside(&a.h);
        CHECK(row_apart(&a, 0, &a, 1, 0) < 0.02f);
        CHECK(a.w[0][8 * N + N - 1][0] > 120 && a.w[0][8 * N + N - 1][0] < 135); /* half of each */
        /* one texture twice in a quadrant, and quadrants that have nothing in common */
        make(&a, 5, 3, 1);
        osk_land_seams_inside(&a.h);
        CHECK(!meets(&a, 0, &a, 1) || row_apart(&a, 0, &a, 1, 0) < 0.02f);
        make(&a, 2, 2, 1);
        a.h.quad[1].layer_keys[0] = 120, a.h.quad[1].layer_keys[1] = 121;
        was = a;
        osk_land_seams_inside(&a.h);
        CHECK(!memcmp(a.w[1], was.w[1], sizeof a.w[1]));
    }
    return 0;
}
