/* The eye adaptation's measurement (gfx/gfx_luma.h). */
#include "gfx/gfx_luma.h"
#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)

/* A grey grade: picture = k * scene + pivot part, as finish_grade's at contrast 1.2. */
static void grade(f32 g[3][4], f32 k) {
    memset(g, 0, 12 * sizeof(f32));
    for (int i = 0; i < 3; i++) g[i][i] = 1.2f * k, g[i][3] = -0.05f;
}

/* One frame: drawn with exposure k; measured two frames later. */
static f32 frame(OskLumaMeter *m, u32 f, f32 k, const f32 *scene, f32 black) {
    static f32 ks[4], bs[4];
    f32 g[3][4];
    const f32 none[4] = {0, 0, 0, 0};
    grade(g, k);
    osk_luma_note(m, f, (const f32(*)[4])g);
    osk_luma_cover(m, f, none, black);
    ks[f & 3u] = k, bs[f & 3u] = black;
    if (f >= 2 && osk_luma_phase(m, f - 2) >= 0) {
        const f32 shown = (1.2f * ks[(f - 2) & 3u] * scene[f - 2] - 0.05f) * (1.0f - bs[(f - 2) & 3u]);
        osk_luma_add(m, f - 2, shown);
    }
    return osk_luma_scene(m, NULL);
}

int main(void) {
    static f32 scene[400];
    /* a still scene under a moving exposure and a fade: one and the same luma throughout */
    OskLumaMeter m;
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 400; i++) scene[i] = 0.3f;
    CHECK(osk_luma_scene(&m, NULL) < 0);
    for (u32 f = 0; f < 200; f++) {
        const f32 L = frame(&m, f, 1.0f + 0.35f * sinf(0.2f * (f32)f), scene, f > 100 && f < 140 ? 0.02f * (f32)(f - 100) : 0.0f);
        if (f >= 2) CHECK(fabsf(L - 0.3f) < 1e-4f);
    }
    /* the light doubles from one frame to the next: it arrives over four frames, never past the new value, and stays */
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 400; i++) scene[i] = i < 50 ? 0.2f : 0.4f;
    f32 last = 0.2f, worst = 0;
    for (u32 f = 0; f < 100; f++) {
        const f32 L = frame(&m, f, f < 53 ? 1.0f : 1.3f, scene, 0);
        if (f < 2) continue;
        CHECK(L >= last - 1e-5f && L < 0.4001f);
        if (L - last > worst) worst = L - last;
        last = L;
        if (f > 56) CHECK(fabsf(L - 0.4f) < 1e-4f);
    }
    CHECK(worst < 0.0501f);
    /* the same picture is read once; an unknown one and one behind a fade never */
    CHECK(osk_luma_phase(&m, 97) == -1 && osk_luma_phase(&m, 98) >= 0 && osk_luma_phase(&m, 5) == -1);
    f32 g[3][4];
    const f32 none[4] = {0, 0, 0, 0};
    grade(g, 1);
    osk_luma_note(&m, 200, (const f32(*)[4])g);
    osk_luma_cover(&m, 200, none, 0.95f);
    CHECK(osk_luma_phase(&m, 200) == -1);
    /* the four quarters together: every point inside the picture, all different, spread evenly */
    static unsigned char hit[544][960];
    u32 left = 0, top = 0;
    for (u32 p = 0; p < OSK_LUMA_PHASES; p++)
        for (u32 j = 0; j < OSK_LUMA_GY; j++)
            for (u32 i = 0; i < OSK_LUMA_GX; i++) {
                u32 x, y;
                osk_luma_point(p, i, j, 960, 544, &x, &y);
                CHECK(x + OSK_LUMA_RUN <= 960 && y < 544);
                CHECK(!hit[y][x]);
                hit[y][x] = 1;
                left += x < 480, top += y < 272;
            }
    CHECK(left == 576 && top == 576);
    if (!fails) printf("luma: ok\n");
    return fails != 0;
}
