/* gfx/gfx_cutout.h: a triangle counts as solid only when none of its pixels can fall into a hole. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx/gfx_cutout.h"

enum { W = 32, H = 16 }; /* blocks */
static u8 s_a[H * 4][W * 4], s_least[W * H];

static u8 decode(u64 v, u32 k) {
    const u32 p = v & 255u, q = v >> 8 & 255u, c = (u32)(v >> (16u + 3u * k)) & 7u;
    if (c < 2u) return (u8)(c ? q : p);
    if (p > q) return (u8)(((8u - c) * p + (c - 1u) * q + 3u) / 7u);
    return (u8)(c == 6u ? 0u : c == 7u ? 255u : ((6u - c) * p + (c - 1u) * q + 2u) / 5u);
}

int main(void) {
    srand(7);
    for (int i = 0; i < 20000; i++) {
        u64 v = 0;
        for (int b = 0; b < 8; b++) v |= (u64)(rand() & 255) << (8 * b);
        if (i % 5 == 0) v &= 0xFFFFu;                     /* one value */
        if (i % 7 == 0) v = (v & ~0xFFFFull) | 0xFFFFull; /* the usual solid one */
        u32 least = 255u;
        u32 k;
        for (k = 0; k < 16u; k++) least = decode(v, k) < least ? decode(v, k) : least;
        assert(osk_cutout_block(v, 0) == least);
        for (least = 255u, k = 0; k < 16u; k++) least = (v >> (4u * k) & 15u) * 17u < least ? (u32)(v >> (4u * k) & 15u) * 17u : least;
        assert(osk_cutout_block(v, 1) == least && osk_cutout_block(~0ull, 1) == 255u);
    }
    /* a picture with a ragged hem and a hole in the middle */
    memset(s_a, 255, sizeof s_a);
    for (int x = 0; x < W * 4; x++)
        for (int y = H * 4 - 3 - x * 7 % 5; y < H * 4; y++) s_a[y][x] = 0;
    for (int y = 20; y < 27; y++)
        for (int x = 50; x < 61; x++) s_a[y][x] = 40;
    memset(s_least, 255, sizeof s_least);
    for (int y = 0; y < H * 4; y++)
        for (int x = 0; x < W * 4; x++)
            if (s_a[y][x] < s_least[y / 4 * W + x / 4]) s_least[y / 4 * W + x / 4] = s_a[y][x];
    const OskCutout c = {s_least, W, H, 0, 0}, held = {s_least, W, H, 1, 1};
    u32 solid = 0, cut = 0;
    for (int i = 0; i < 20000; i++) {
        f32 uv[3][2];
        const f32 u = (f32)(rand() % 3000) / 1000.f - 1.f, v = (f32)(rand() % 3000) / 1000.f - 1.f;
        for (int k = 0; k < 3; k++) uv[k][0] = u + (f32)(rand() % 1000) / 6000.f, uv[k][1] = v + (f32)(rand() % 1000) / 4000.f;
        for (int clamp = 0; clamp < 2; clamp++) {
            if (osk_cutout_touches(clamp ? &held : &c, (const f32(*)[2])uv, 255u, 128.f)) { cut++; continue; }
            solid++;
            for (int n = 0; n < 200; n++) { /* no place on it shows one, nor the texel beside it */
                f32 a = (f32)(rand() % 1001) / 1000.f, b = (f32)(rand() % 1001) / 1000.f;
                if (a + b > 1.f) a = 1.f - a, b = 1.f - b;
                const int x = (int)floorf((uv[0][0] + a * (uv[1][0] - uv[0][0]) + b * (uv[2][0] - uv[0][0])) * (f32)W * 4.f) + rand() % 3 - 1;
                const int y = (int)floorf((uv[0][1] + a * (uv[1][1] - uv[0][1]) + b * (uv[2][1] - uv[0][1])) * (f32)H * 4.f) + rand() % 3 - 1;
                assert(s_a[osk_cutout_at(y, H * 4, clamp)][osk_cutout_at(x, W * 4, clamp)] > 128);
            }
        }
    }
    assert(solid > 8000 && cut > 4000); /* and most of what is solid is found to be */
    const f32 whole[3][2] = {{.1f, .1f}, {.2f, .1f}, {.1f, .2f}}, hem[3][2] = {{.1f, .9f}, {.2f, .9f}, {.1f, 1.f}}, bad[3][2] = {{NAN, 0.f}, {0.f, 0.f}, {1.f, 0.f}};
    assert(!osk_cutout_touches(&c, whole, 255u, 128.f) && osk_cutout_touches(&c, hem, 255u, 128.f) && osk_cutout_touches(&c, bad, 255u, 128.f));
    assert(osk_cutout_touches(&c, whole, 128u, 128.f)); /* the vertices' own opacity counts */
    printf("gfx_cutout ok: %u solid, %u with holes\n", solid, cut);
    return 0;
}
