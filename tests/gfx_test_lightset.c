/* T-LIGHTSETS: per-draw point-light sets (gfx/gfx_lightset.h) and the boxes around a draw's triangles (gfx/gfx_lightbox.h). */
#include "gfx/gfx_lightset.h"
#include <stdio.h>

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)

static u32 g_rng = 12345;
static f32 rnd(f32 a, f32 b) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return a + (b - a) * (f32)(g_rng >> 8) / 16777216.0f;
}
static void light(OskFrameView *v, f32 x, f32 y, f32 r, f32 c, f32 fade) {
    v->light_set_age[v->light_set_count] = 1.0f;
    f32 *L = v->light_set[v->light_set_count++];
    L[0] = x; L[1] = y; L[2] = 0; L[3] = r;
    L[4] = L[5] = L[6] = c * (fade > 0.0f ? fade : 1.0f);
    L[7] = fade;
}
/* Light a draw gets from light l of the frame's set list (its weight, 0..15). */
static u32 weight(u32 key, u32 l) {
    for (; key; key >>= 8)
        if (((key >> 4) & 15u) == l) return key & 15u;
    return 0;
}
/* Total light the key gives at distance-free full contribution, for step checks. */
static f32 total(const OskLightSets *s, u32 key, const f32 c[3], f32 r) {
    f32 t = 0;
    for (; key; key >>= 8) {
        const u32 l = (key >> 4) & 15u;
        f32 dx = c[0] - s->x[l], dy = c[1] - s->y[l], dz = c[2] - s->z[l], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
        f32 a = d > 0 ? 1.0f - d * d * s->ir2[l] : 1.0f;
        if (a > 0) t += a * s->peak[l] * (f32)(key & 15u) / 15.0f;
    }
    return t;
}

static void test_sets(void) {
    OskFrameView v;
    OskLightSets a, b;
    memset(&v, 0, sizeof v);
    CHECK(osk_lset_eps(&v) == OSK_LSET_EPS_MIN);
    v.ambient_color[0] = v.ambient_color[1] = v.ambient_color[2] = 0.4f;
    CHECK(fabsf(osk_lset_eps(&v) - 0.02f) < 1e-6f);

    /* the order the app lists the lights in (= its slots, the camera) does not matter */
    for (int i = 0; i < 16; i++) light(&v, rnd(-2000, 2000), rnd(-2000, 2000), rnd(200, 600), rnd(0.3f, 2.0f), 1.0f);
    osk_lset_begin(&a, &v, 4);
    OskFrameView w = v;
    for (int i = 0; i < 16; i++) memcpy(w.light_set[i], v.light_set[(i * 7 + 3) & 15], sizeof w.light_set[i]);
    w.cam_pos[0] = 1234;
    osk_lset_begin(&b, &w, 4);
    CHECK(a.n == 16 && b.n == 16);
    u32 many = 0;
    for (int i = 0; i < 4000; i++) {
        f32 c[3] = {rnd(-2500, 2500), rnd(-2500, 2500), rnd(-300, 300)}, r = rnd(1, 900);
        u32 k = osk_lset_pick(&a, c, r, 0, NULL);
        CHECK(k == osk_lset_pick(&b, c, r, 0, NULL));
        CHECK(osk_lset_count(k) <= 4);
        many += osk_lset_count(k) == 4;
        /* hits: the NEON test against the definition */
        u32 m = 0;
        for (u32 l = 0; l < a.n; l++) {
            f32 dx = c[0] - a.x[l], dy = c[1] - a.y[l], dz = c[2] - a.z[l], rr = r + a.r[l];
            if (dx * dx + dy * dy + dz * dz < rr * rr) m |= 1u << l;
        }
        CHECK(osk_lset_hits(&a, c, r) == m);
        /* every light with a visible contribution is there while there is room; none outside its sphere */
        u32 vis = 0;
        for (u32 l = 0; l < a.n; l++) {
            f32 dx = c[0] - a.x[l], dy = c[1] - a.y[l], dz = c[2] - a.z[l], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
            f32 x = d > 0 ? a.peak[l] * (1 - d * d * a.ir2[l]) : a.peak[l];
            vis += x > 2.1f * a.eps;
            if (x < 0.99f * a.eps) CHECK(weight(k, l) == 0);
        }
        if (vis <= 4)
            for (u32 l = 0; l < a.n; l++) {
                f32 dx = c[0] - a.x[l], dy = c[1] - a.y[l], dz = c[2] - a.z[l], d = sqrtf(dx * dx + dy * dy + dz * dz) - r;
                f32 x = d > 0 ? a.peak[l] * (1 - d * d * a.ir2[l]) : a.peak[l];
                u32 all = 0;
                for (u32 q = 0; q < a.n; q++) all += (m >> q) & 1u;
                if (all <= 4 && x > 2.1f * a.eps) CHECK(weight(k, l) == 15);
            }
        for (u32 q = k, last = 0; q; q >>= 8) { /* slots in canonical light order */
            u32 l = ((q >> 4) & 15u) + 1u;
            CHECK(l > last && (q & 15u));
            last = l;
        }
    }
    CHECK(many > 50);
    osk_lset_begin(&a, &v, 0);
    f32 c0[3] = {0, 0, 0};
    CHECK(osk_lset_pick(&a, c0, 5000, 0, NULL) == 0);

    /* a walking actor: no step larger than one weight step of a lamp, with 1..8 lamps in reach */
    for (int lights = 1; lights <= 8; lights++) {
        memset(&v, 0, sizeof v);
        for (int i = 0; i < lights; i++) light(&v, rnd(-400, 400), rnd(-400, 400), rnd(250, 600), rnd(0.5f, 1.0f), 1.0f);
        osk_lset_begin(&a, &v, 4);
        f32 last = 0, worst = 0, best = 0;
        for (int f = 0; f < 4000; f++) {
            f32 c[3] = {-1500.0f + 0.75f * (f32)f, 30.0f, 10.0f};
            f32 t = total(&a, osk_lset_pick(&a, c, 100, 1, NULL), c, 100);
            if (f && fabsf(t - last) > worst) worst = fabsf(t - last);
            if (t > best) best = t;
            last = t;
        }
        CHECK(best > 0.4f && worst < 0.16f); /* two lights may step by 1/15 in one frame */
    }

    /* a fifth light fades in over a draw that has four: the swap has no step, and the result is the best four */
    f32 last = -1, worst = 0;
    u32 k = 0;
    f32 o[3] = {0, 0, 0};
    for (int f = 0; f <= 60; f++) {
        memset(&v, 0, sizeof v);
        for (int i = 0; i < 4; i++) light(&v, 100.0f + 60.0f * (f32)i, 0, 500, 1.0f, 1.0f);
        if (f) light(&v, 50, 0, 500, 1.0f, f < 60 ? (f32)f / 60.0f : 1.0f);
        osk_lset_begin(&a, &v, 4);
        k = osk_lset_pick(&a, o, 10, 0, NULL);
        f32 t = total(&a, k, o, 10);
        if (last >= 0 && fabsf(t - last) > worst) worst = fabsf(t - last);
        last = t;
    }
    CHECK(worst < 0.12f && osk_lset_count(k) == 4);
    for (u32 q = k; q; q >>= 8) CHECK(a.x[(q >> 4) & 15u] < 250.0f && (q & 15u) == 15u);

    /* a magic light takes a slot even among many lamps, and comes in without a step */
    worst = 0; last = -1;
    for (int f = 0; f < 800; f++) {
        memset(&v, 0, sizeof v);
        for (int i = 0; i < 6; i++) light(&v, 100.0f + 40.0f * (f32)i, 0, 500, 1.0f, 1.0f);
        light(&v, -800.0f + (f32)f, 5, 400, 1.2f, -1.0f);
        osk_lset_begin(&a, &v, 4);
        k = osk_lset_pick(&a, o, 10, 0, NULL);
        f32 t = total(&a, k, o, 10);
        if (last >= 0 && fabsf(t - last) > worst) worst = fabsf(t - last);
        last = t;
    }
    CHECK(worst < 0.2f);
    int magic = 0;
    for (u32 q = k; q; q >>= 8) magic |= a.fade[(q >> 4) & 15u] < 0.0f;
    CHECK(magic);
}

static void test_keys(void) {
    CHECK(osk_lset_scale(0x3F2F1Fu, 1.0f) == 0x3F2F1Fu && osk_lset_scale(0x3F2F1Fu, 0.0f) == 0);
    CHECK(osk_lset_scale(0x3F211Fu, 0.4f) == 0x361Fu - 0x9u); /* 15 -> 6; weight 1 leaves its slot */
    OskLightSets s;
    memset(&s, 0, sizeof s);
    s.x[2] = 110; s.y[2] = 5; s.z[2] = 1; s.r[2] = 200; s.rgb[2][0] = 1.5f;
    f32 rows[8][4], cam[3] = {100, 0, 0};
    osk_lset_rows(&s, 0x25u, cam, rows);
    CHECK(rows[0][0] == 10 && rows[0][1] == 5 && rows[0][3] == 1.0f / 200 && fabsf(rows[1][0] - 0.5f) < 1e-6f);
    for (int i = 2; i < 8; i++) for (int j = 0; j < 4; j++) CHECK(rows[i][j] == 0);

    OskLightSetTable t;
    osk_lset_table_begin(&t);
    for (u32 i = 0; i < OSK_LSET_MAX; i++) CHECK(osk_lset_id(&t, 0x101F0Fu + (i << 20)) == i + 1u);
    for (u32 i = 0; i < OSK_LSET_MAX; i++) CHECK(osk_lset_id(&t, 0x101F0Fu + (i << 20)) == i + 1u);
    CHECK(osk_lset_id(&t, 0x77777777u) == 0);          /* full */
    osk_lset_table_begin(&t);
    u32 whole = osk_lset_id(&t, 0x1F0Fu);
    for (u32 i = 1; i < OSK_LSET_MAX; i++) osk_lset_id(&t, 0x100000u + (i << 24));
    CHECK(osk_lset_id(&t, 0x1705u) == whole);          /* full: its unfaded twin */
}

static void test_cap(void) {
    for (u32 b = 0; b < OSK_LCAP_BINS; b++) {
        CHECK(osk_lcap_bin(osk_lcap_edge(b)) == b && osk_lcap_bin(osk_lcap_edge(b + 1) * 0.9999f) == b);
    }
    CHECK(osk_lcap_edge(0) == 8.0f && osk_lcap_bin(0) == 0 && osk_lcap_bin(-1) == 0 && osk_lcap_bin(1e30f) == OSK_LCAP_BINS - 1u);
    CHECK(osk_lcap_level(0, 5) == 1.0f && osk_lcap_level(100, 99) < 0 && osk_lcap_level(100, 150) == 1.0f);
    OskLightCap c;
    memset(&c, 0, sizeof c);
    f32 prev = 0;
    u32 lit = 0;
    for (int f = 0; f < 600; f++) {
        osk_lcap_begin(&c);
        lit = 0;
        for (int i = 0; i < 200; i++) {
            f32 px = 10.0f + 4.0f * (f32)i;
            osk_lcap_add(&c, px);
            lit += osk_lcap_level(c.px, px) > 0;
        }
        osk_lcap_end(&c, 50);
        CHECK(c.px <= (prev > 8 ? prev : 8) * 1.031f);
        prev = c.px;
    }
    CHECK(c.lit == 200 && lit <= 50 && lit > 35);
    f32 hold = c.px;
    osk_lcap_end(&c, 50);
    CHECK(c.px == hold); /* steady: no hunting */
    for (int f = 0; f < 1000; f++) { prev = c.px; osk_lcap_end(&c, 0); CHECK(c.px == 0 || c.px >= prev * 0.989f); }
    CHECK(c.px == 0);
    CHECK(osk_lcap_max(0, 10, 48) == 0 && osk_lcap_max(64, 48, 48) == 64 && osk_lcap_max(64, 0, 48) == 256 &&
          osk_lcap_max(64, 24, 48) == 160);
}

static f32 tri_dist(const f32 p[3], const f32 a[3], const f32 b[3], const f32 c[3]) { /* dense sampling, >= the true one */
    f32 best = 1e30f;
    for (int i = 0; i <= 12; i++)
        for (int j = 0; j <= 12 - i; j++) {
            f32 u = (f32)i / 12, w = (f32)j / 12, d = 0;
            for (int k = 0; k < 3; k++) {
                f32 q = a[k] + (b[k] - a[k]) * u + (c[k] - a[k]) * w - p[k];
                d += q * q;
            }
            if (d < best) best = d;
        }
    return sqrtf(best);
}

static void test_boxes(void) {
    static OskLightBoxScratch scratch;
    /* a 2000 x 2000 wall ring (4 thin walls): its sphere covers the yard, its boxes do not */
    static s16 vb[4 * 33 * 2][10];
    static u16 ib[4 * 32 * 6];
    const f32 scale[3] = {1.0f / 16, 1.0f / 16, 1.0f / 16}, bias[3] = {7, -3, 2};
    u32 nv = 0, ni = 0;
    for (int w = 0; w < 4; w++)
        for (int i = 0; i < 33; i++) {
            f32 t = -1000.0f + 62.5f * (f32)i;
            f32 x = w == 0 ? t : w == 1 ? t : w == 2 ? -1000.0f : 1000.0f, y = w == 0 ? -1000.0f : w == 1 ? 1000.0f : t;
            for (int h = 0; h < 2; h++) {
                vb[nv][0] = (s16)(x * 16); vb[nv][1] = (s16)(y * 16); vb[nv][2] = (s16)(h * 200 * 16);
                nv++;
            }
            if (i) {
                u16 q = (u16)(nv - 4);
                const u16 six[6] = {q, (u16)(q + 1), (u16)(q + 2), (u16)(q + 1), (u16)(q + 3), (u16)(q + 2)};
                memcpy(ib + ni, six, sizeof six);
                ni += 6;
            }
        }
    OskLightBoxes b;
    CHECK(osk_lbox_build(&b, vb, sizeof vb[0], nv, ib, ni, scale, &scratch));
    const f32 ca = cosf(0.7f), sa = sinf(0.7f), k = 1.5f;
    const f32 W[12] = {k * ca, -k * sa, 0, 5000, k * sa, k * ca, 0, -3000, 0, 0, k, 100};
    OskLightBoxDraw d = {&b, W, scale, bias};
    u32 tight = 0, n = 0;
    f32 worst = 0;
    for (int i = 0; i < 400; i++) {
        f32 L[3] = {rnd(-1800, 1800) + 5000, rnd(-1800, 1800) - 3000, rnd(0, 400)};
        f32 best = 1e30f;
        for (u32 t = 0; t < ni; t += 3) {
            f32 p[3][3];
            for (int q = 0; q < 3; q++) {
                f32 o[3];
                for (int j = 0; j < 3; j++) o[j] = vb[ib[t + q]][j] * scale[j] + bias[j];
                for (int j = 0; j < 3; j++) p[q][j] = W[j * 4] * o[0] + W[j * 4 + 1] * o[1] + W[j * 4 + 2] * o[2] + W[j * 4 + 3];
            }
            f32 dd = tri_dist(L, p[0], p[1], p[2]);
            if (dd < best) best = dd;
        }
        f32 db = sqrtf(osk_lbox_dist2(&d, L[0], L[1], L[2]));
        CHECK(db <= best + 0.5f);   /* never farther than the triangles: no light is missed */
        n++;
        worst = best - db > worst ? best - db : worst;
        tight += db > best - 60.0f;
    }
    CHECK(tight > n / 2 && worst < 400.0f); /* and close to them (the corners of the ring share a box) */
    d.W = NULL;
    f32 mid = osk_lbox_dist2(&d, 7, -3, 100); /* the middle of the yard, 1000 from every wall */
    CHECK(mid > 600.0f * 600.0f && mid < 1000.1f * 1000.1f);

    /* the pick uses them: a lamp in the middle of the yard lights nothing */
    OskFrameView v;
    OskLightSets s;
    memset(&v, 0, sizeof v);
    light(&v, 0, 0, 500, 1, 1);
    osk_lset_begin(&s, &v, 4);
    f32 c[3] = {0, 0, 0};
    CHECK(osk_lset_pick(&s, c, 1500, 0, NULL) == 0x0Fu && osk_lset_pick(&s, c, 1500, 0, &d) == 0);
    v.light_set[0][0] = 900;
    osk_lset_begin(&s, &v, 4);
    CHECK(osk_lset_pick(&s, c, 1500, 0, &d) == 0x0Fu);

    /* refused input, and a submesh with more triangles than build primitives */
    u16 bad[3] = {0, 1, 9999};
    CHECK(!osk_lbox_build(&b, vb, sizeof vb[0], nv, bad, 3, scale, &scratch));
    CHECK(!osk_lbox_build(&b, vb, sizeof vb[0], nv, ib, 0, scale, &scratch));
    static u16 big[3 * 20000];
    for (u32 i = 0; i < 3 * 20000; i++) big[i] = ib[i % ni];
    CHECK(osk_lbox_build(&b, vb, sizeof vb[0], nv, big, 3 * 20000, scale, &scratch));
    d.b = &b;
    CHECK(osk_lbox_dist2(&d, 1007, 0, 50) < 1.0f);

    /* cache */
    OskLightBoxCache cache;
    memset(&cache, 0, sizeof cache);
    CHECK(osk_lbox_begin(&cache, 1));
    CHECK(osk_lbox_find(&cache, 77, 2) == 0xFFFFu);
    CHECK(osk_lbox_request(&cache, 77, 2, vb, sizeof vb[0], nv, ib, ni, scale) && osk_lbox_request(&cache, 77, 2, vb, sizeof vb[0], nv, ib, ni, scale));
    CHECK(cache.nreq == 1);
    u32 e = osk_lbox_find(&cache, 77, 2);
    CHECK(e != 0xFFFFu && cache.e[e].state == OSK_LBOX_QUEUED);
    osk_lbox_run(&cache);
    CHECK(cache.e[e].state == OSK_LBOX_READY && cache.nreq == 0);
    for (u32 f = 2; f < 3000; f++) { /* many other submeshes: the one in use stays */
        osk_lbox_begin(&cache, f);
        cache.e[e].frame = f;
        osk_lbox_request(&cache, 1000 + f, 0, vb, sizeof vb[0], nv, ib, f & 1 ? 6 : 0, scale);
        CHECK(osk_lbox_find(&cache, 77, 2) == e);
        osk_lbox_run(&cache);
    }
    u32 last = osk_lbox_find(&cache, 1000 + 2999, 0);
    CHECK(last != 0xFFFFu && cache.e[last].state == OSK_LBOX_READY);
    free(cache.e);
    free(cache.t);
    cache.e = NULL, cache.t = NULL;
    osk_lbox_free(&cache); /* idempotent on an empty cache */
    CHECK(cache.e == NULL && cache.t == NULL);
}

/* Burst copy of the positions (4 KiB stages): many stages, odd strides, the buffer ends right after the last position
 * (a heap block of exactly that size: reading past it would trip ASan / valgrind). Same boxes as a per-vertex copy. */
static void test_lbox_stage(void) {
    static OskLightBoxScratch scratch;
    const f32 scale[3] = {1.0f, 1.0f, 1.0f};
    const u32 strides[3] = {20u, 6u, 4100u};
    for (u32 si = 0; si < 3; si++) {
        const u32 stride = strides[si], nv = si == 2 ? 9u : 3000u;
        const size_t bytes = (size_t)(nv - 1u) * stride + (stride < 8u ? stride : 8u);
        u8 *vb = (u8 *)malloc(bytes);
        u16 *ib = (u16 *)malloc(nv * 3u * sizeof(u16));
        s16 lo[3] = {32767, 32767, 32767}, hi[3] = {-32768, -32768, -32768};
        for (u32 v = 0; v < nv; v++) {
            s16 p[3] = {(s16)((v * 37u) % 2000u), (s16)((v * 91u) % 3000u - 1500), (s16)(v % 500u)};
            memcpy(vb + (size_t)v * stride, p, 6);
            for (int c = 0; c < 3; c++) {
                if (p[c] < lo[c]) lo[c] = p[c];
                if (p[c] > hi[c]) hi[c] = p[c];
            }
        }
        u32 ni = 0;
        for (u32 v = 0; v + 2 < nv; v++) ib[ni++] = (u16)v, ib[ni++] = (u16)(v + 1), ib[ni++] = (u16)(v + 2);
        OskLightBoxes b;
        CHECK(osk_lbox_build(&b, vb, stride, nv, ib, ni, scale, &scratch));
        s16 blo[3] = {32767, 32767, 32767}, bhi[3] = {-32768, -32768, -32768};
        for (u32 i = 0; i < OSK_LBOX_N; i++)
            for (int c = 0; c < 3; c++) {
                if (b.lo[c][i] < blo[c]) blo[c] = b.lo[c][i];
                if (b.hi[c][i] > bhi[c]) bhi[c] = b.hi[c][i];
            }
        for (int c = 0; c < 3; c++) CHECK(blo[c] == lo[c] && bhi[c] == hi[c]); /* every vertex read, from the right place */
        free(vb);
        free(ib);
    }
}

/* pixel / vertex crossfade of osk_lset_mode */
static void test_mode(void) {
    OskLightSets s;
    memset(&s, 0, sizeof s);
    s.px = 100.0f;
    u8 vx;
    const u32 k2 = 0x1Fu | 0x3Fu << 8, k3 = 0x05u | 0x2Fu << 8 | 0x4Fu << 16;
    CHECK(osk_lset_mode(&s, k2, 200, 1, &vx) == k2 && !vx);
    CHECK(osk_lset_mode(&s, k2, 90, 1, &vx) == k2 && vx == 1);
    CHECK(osk_lset_mode(&s, k2, 90, 0, &vx) == k2 && !vx);
    CHECK(osk_lset_mode(&s, k3, 125, 1, &vx) == k3 && !vx);
    CHECK(osk_lset_mode(&s, k2, 5, 1, &vx) == 0);
    for (f32 p = 100.5f; p < 150; p += 0.5f) {
        for (int one = 0; one < 2; one++) {
            const u32 src = one ? 0x0Bu : k2, k = osk_lset_mode(&s, src, p, 1, &vx);
            CHECK(!vx && k);
            for (u32 n = 0; n < 2; n++) { /* every light keeps its weight, split over slots n and n + 2 */
                const u32 want = (src >> (8 * n)) & 255u, a = (k >> (8 * n)) & 255u, b = (k >> (8 * n + 16)) & 255u;
                CHECK((a & 15u) + (b & 15u) == (want & 15u));
                CHECK(!(a & 15u) || (a >> 4) == (want >> 4));
                CHECK(!(b & 15u) || (b >> 4) == (want >> 4));
            }
            /* a full table falls back to the light once, never twice */
            OskLightSetTable t;
            osk_lset_table_begin(&t);
            const u32 full = one ? 0x0Fu : k2, id0 = osk_lset_id(&t, full);
            for (u32 i = 1; i < OSK_LSET_MAX; i++) osk_lset_id(&t, 0x10000000u + i);
            CHECK(osk_lset_id(&t, k) == id0);
        }
    }
    OskTerrainHeader h;
    memset(&h, 0, sizeof h);
    h.grid_x = -1; h.grid_y = 2; h.z_min = -100; h.z_max = 300;
    f32 sp[4];
    osk_lset_terrain_sphere(&h, 3, sp); /* NE quadrant */
    CHECK(sp[0] == -1024.0f && sp[1] == 2 * 4096 + 3072.0f && sp[2] == 100.0f && sp[3] > 1448.0f && sp[3] < 1470.0f);
}

/* C2: a draw more than 4 lights reach. A fifth light comes into the view (age ramps 0 -> 1, colour full at once): the
 * light it displaces from the draw's 4 hands its slot over by crossfade, never at once; the same on the way out. */
static void test_age(void) {
    OskFrameView v;
    OskLightSets s;
    memset(&v, 0, sizeof v);
    for (int i = 0; i < 4; i++) light(&v, -300.0f + 200.0f * (f32)i, 0, 500, 1.0f, 1.0f);
    light(&v, 0, 50, 300, 6.0f, 1.0f); /* the bright hearth */
    const f32 c[3] = {0, 0, 0};
    const u32 hearth = 4; /* canonical order: radius first, so the 300 one is last */
    u32 prev_total = 0, steps = 0;
    int first = 1;
    for (int f = 0; f <= 40; f++) { /* entering: age 0 .. 1 */
        v.light_set_age[4] = (f32)f / 40.0f;
        osk_lset_begin(&s, &v, 4);
        const u32 k = osk_lset_pick(&s, c, 400, 0, NULL);
        CHECK(osk_lset_count(k) <= 4);
        u32 total = 0, hw = weight(k, hearth);
        for (u32 l = 0; l < 4; l++) total += weight(k, l);
        if (f == 0) CHECK(hw == 0 && total == 4u * 15u); /* not yet: the four keep the draw */
        if (f == 40) CHECK(hw == 15);                     /* settled: the brightest four */
        if (!first) {
            const u32 d = total > prev_total ? total - prev_total : prev_total - total;
            CHECK(d <= 8u); /* the displaced light goes out over the ramp, not at once */
            steps += d;
        }
        prev_total = total;
        first = 0;
    }
    CHECK(steps >= 15u);
}

int main(void) {
    test_sets();
    test_mode();
    test_keys();
    test_cap();
    test_boxes();
    test_lbox_stage();
    test_age();
    if (!fails) printf("lightset: ok\n");
    return fails != 0;
}
