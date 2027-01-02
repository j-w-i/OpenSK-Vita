/* The scene's light for the eye adaptation (gfx/gfx_luma.h): what a pixel writes as alpha, and what the small picture turns back from
 * its colour, are both its light before the grade. */
#include <stdio.h>
#include <string.h>

#include "gfx/gfx_gamma.h"
#include "gfx/gfx_luma.h"

static int s_bad;
#define CHECK(c) do { if (!(c)) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), s_bad++; } while (0)
static const f32 W[3] = {0.2125f, 0.7154f, 0.0721f};
static f32 luma(const f32 c[3]) { return W[0] * c[0] + W[1] * c[1] + W[2] * c[2]; }
static f32 clamp01(f32 x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }

/* saturation, tint, brightness, contrast about the pivot, exposure: as env.c builds it */
static void grade_of(f32 g[3][4], f32 k, f32 sat, const f32 tint[4], f32 bright, f32 contrast, f32 pivot) {
    const f32 a = k * sat * (1.0f - tint[3]) * bright * contrast;
    for (int r = 0; r < 3; r++) {
        const f32 u = k * bright * contrast * ((1.0f - sat) * (1.0f - tint[3]) + tint[r] * tint[3]);
        for (int c = 0; c < 3; c++) g[r][c] = u * W[c] + (r == c ? a : 0.0f);
        g[r][3] = pivot * (1.0f - contrast);
    }
}

/* light_f.cg, one pixel */
static f32 undone(const f32 px[3], f32 alpha, const f32 k[3]) {
    const f32 s = clamp01(luma(px) * k[0] + k[1]);
    f32 hi = px[0], lo = px[0];
    for (int i = 1; i < 3; i++) hi = px[i] > hi ? px[i] : hi, lo = px[i] < lo ? px[i] : lo;
    if (k[2] < 0.5f) return alpha;
    return hi > 0.985f ? (s > alpha ? s : alpha) : lo < 0.006f ? (s < alpha ? s : alpha) : s;
}

int main(void) {
    static const f32 none[4], fog[4] = {0.3f, 0.35f, 0.4f, 0.25f};
    static const f32 cols[][3] = {{0.2f, 0.3f, 0.25f}, {0.02f, 0.02f, 0.03f}, {0.9f, 0.8f, 0.6f}, {2.4f, 2.5f, 2.7f}, {0.0f, 0.0f, 0.0f}, {0.6f, 0.1f, 0.01f}};
    static const f32 tints[2][4] = {{1.0f, 0.9f, 0.7f, 0.1f}, {0.5f, 0.6f, 1.0f, 0.3f}};
    for (int t = 0; t < 2; t++)
        for (int e = 0; e < 3; e++) /* the eye at rest, in a flash, in the dark after one */
            for (int o = 0; o < 2; o++) {
                f32 g[3][4], k[3], fold[2], beta[3], V[3], alpha = 0.0f, wb = 0.0f, wV = 0.0f;
                grade_of(g, e == 0 ? 1.0f : e == 1 ? 6.0f : 0.2f, 0.8f, tints[t], 1.1f, 1.6f, 0.3f);
                OskLightNote n;
                osk_light_note(&n, (const f32(*)[4])g, 4.0f);
                osk_light_cover(&n, o ? fog : none, o ? 0.1f : 0.0f);
                osk_light_undo(&n, k);
                /* the fold, as gfx_submit.c grade_fold: y = alpha c + beta, out = y + V luma(y) */
                alpha = g[0][0] - g[1][0] * 0.0f;
                f32 u[3];
                for (int r = 0; r < 3; r++) u[r] = g[r][(r + 1) % 3] / W[(r + 1) % 3];
                alpha = g[0][0] - u[0] * W[0];
                for (int r = 0; r < 3; r++) V[r] = u[r] / alpha, wb += W[r] * g[r][3], wV += W[r] * V[r];
                for (int r = 0; r < 3; r++) beta[r] = g[r][3] - V[r] * wb / (1.0f + wV);
                osk_light_fold(alpha, beta, n.range, fold);
                for (u32 c = 0; c < sizeof cols / sizeof *cols; c++) {
                    f32 y[3], px[3];
                    for (int r = 0; r < 3; r++) y[r] = alpha * cols[c][r] + beta[r];
                    const f32 a = clamp01(luma(y) * fold[0] + fold[1]);
                    for (int r = 0; r < 3; r++)
                        px[r] = clamp01(y[r] + V[r] * luma(y)) * n.keep + (o ? fog[r] * fog[3] * 0.9f : 0.0f);
                    if (o) { /* under a fade a cut pixel does not show as white: only what is not cut can be told */
                        f32 hi = 0.0f, lo = 1.0f;
                        for (int r = 0; r < 3; r++) hi = fmaxf(hi, y[r] + V[r] * luma(y)), lo = fminf(lo, y[r] + V[r] * luma(y));
                        if (hi > 1.0f || lo < 0.0f) continue;
                    }
                    CHECK(fabsf(a * n.range - luma(cols[c])) < 2e-3f);
                    const f32 got = undone(px, a, k) * n.range;
                    if (fabsf(got - luma(cols[c])) > 4e-3f + 0.01f * luma(cols[c])) printf("tint %d eye %d fade %d colour %u: %f for %f\n", t, e, o, c, (double)got, (double)luma(cols[c])), s_bad++;
                }
            }
    { /* behind a full fade the alpha alone tells */
        f32 g[3][4], k[3];
        grade_of(g, 1.0f, 1.0f, none, 1.0f, 1.0f, 0.0f);
        OskLightNote n;
        osk_light_note(&n, (const f32(*)[4])g, 1.0f);
        osk_light_cover(&n, none, 1.0f);
        osk_light_undo(&n, k);
        CHECK(k[2] == 0.0f && undone(none, 0.4f, k) == 0.4f);
    }
    CHECK(osk_light_range(-1.0f) == 4.0f && osk_light_range(0.05f) == 1.0f && osk_light_range(0.4f) > 2.3f && osk_light_range(2.0f) == 4.0f);
    { /* the small picture */
        u32 px[OSK_LIGHT_POINTS];
        f32 shown;
        for (u32 i = 0; i < OSK_LIGHT_POINTS; i++) px[i] = 0xFFFF0000u | (i & 1u ? 0x3380u : 0x3300u);
        CHECK(fabsf(osk_light_mean(px, 4.0f, &shown) - 4.0f * 64.0f / 255.0f) < 1e-4f && fabsf(shown - 0.2f) < 1e-4f);
        memset(px, 0, sizeof px);
        CHECK(osk_light_mean(px, 4.0f, &shown) < 0.0f && shown < 0.0f);
    }
    for (int step = 0; step <= 8; step++) { /* the settings' brightness: the original's gamma ramp, by way of gamma_f.cg's curve */
        const f32 g = 1.4f + (f32)step / 8.0f * (0.6f - 1.4f);
        f32 k[4], last = -1.0f, near_last = -1.0f;
        osk_gamma_k(g, k);
        CHECK(osk_gamma_on(g) == (step != 4)); /* in the middle nothing is drawn for it */
        for (int i = 0; i < 256; i++) {
            const f32 ramp = roundf(65535.0f * powf((f32)i / 255.0f, g)) / 257.0f, x = (f32)i / 255.0f;
            const f32 shader = osk_gamma_near(x, k) * 255.0f, y = osk_gamma(x, g);
            CHECK(fabsf(y * 255.0f - ramp) < 0.02f && y >= last);
            CHECK(fabsf(shader - ramp) < (g < 0.65f ? 11.0f : g < 0.75f ? 6.0f : g < 0.85f ? 3.0f : 1.0f) && shader > near_last); /* never darker for a lighter colour */
            near_last = shader;
            CHECK(fabsf(osk_gamma(y, 1.0f / g) - x) < 1e-3f); /* taken out again: the eye's measure, the picture behind a menu */
            last = y;
        }
    }
    for (int step = 0; step < 4; step++) { /* the picture behind a menu: taken out by the same curve the other way, then put over it again */
        const f32 g = 0.6f + (f32)step * 0.1f;
        f32 k[4], back[4];
        osk_gamma_k(g, k), osk_gamma_k(1.0f / g, back);
        for (int i = 0; i < 256; i++) {
            const f32 x = (f32)i / 255.0f, shown = osk_gamma_near(x, k);
            CHECK(fabsf(osk_gamma_near(osk_gamma_near(shown, back), k) - shown) * 255.0f < 12.0f);
        }
    }
    printf("%s\n", s_bad ? "FAILED" : "ok");
    return s_bad != 0;
}
