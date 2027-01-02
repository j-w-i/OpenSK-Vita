/* The settings' brightness on the picture: the original hands the graphics card a gamma ramp, out = in ^ gamma for each channel of all that
 * is shown, menus too; 1 = as it is, less is brighter (ui.h osk_ui_gamma: its slider goes from 1.4 to 0.6). The Vita's screen has no
 * ramp that a game may set, so the frame's last triangle does it (shaders/gamma_f.cg), and there is none while gamma is 1.
 * No Vita code. Unit test: tests/gfx_test_luma.c. */
#ifndef OSK_GFX_GAMMA_H
#define OSK_GFX_GAMMA_H

#include <math.h>
#include <osk/types.h>

static inline int osk_gamma_on(f32 gamma) { return gamma > 0.05f && fabsf(gamma - 1.0f) > 0.002f; }
static inline f32 osk_gamma(f32 x, f32 gamma) { return x <= 0.0f ? 0.0f : x >= 1.0f ? 1.0f : osk_gamma_on(gamma) ? powf(x, gamma) : x; }
/* For gamma_f: x ^ gamma = x + x (1 - x) (a + b x), about: the least squares over 0..1, black and white as they are. k: of c = 255 x, in
 * c (k[0] + c (k[1] + c k[2])). Off by 1 to 2 of 255 at most from 0.9 to 1.67, and on the bright side by 4 at 0.8 and 15 at 0.6 in what is
 * almost black, on average by 1 and 5. */
static inline f32 osk_gamma_near(f32 c, const f32 k[4]) { return c * (k[0] + c * (k[1] + c * k[2])); } /* as gamma_f: 0..255 */
static inline void osk_gamma_fit(const f32 from[64], const f32 to[64], f32 k[4]) {
    f32 aa = 0.0f, ab = 0.0f, bb = 0.0f, ay = 0.0f, by = 0.0f;
    for (int i = 1; i < 64; i++) {
        const f32 x = from[i], a = x * (1.0f - x), b = a * x, y = to[i] - x;
        aa += a * a, ab += a * b, bb += b * b, ay += a * y, by += b * y;
    }
    const f32 det = aa * bb - ab * ab, a = (ay * bb - by * ab) / det, b = (by * aa - ay * ab) / det;
    k[0] = 1.0f + a, k[1] = (b - a) / 255.0f, k[2] = -b / (255.0f * 255.0f), k[3] = 0.0f;
}
static inline void osk_gamma_k(f32 gamma, f32 k[4]) {
    f32 x[64], y[64];
    for (int i = 0; i < 64; i++) x[i] = (f32)i * (1.0f / 64.0f), y[i] = powf(x[i], gamma);
    osk_gamma_fit(x, y, k);
}
/* The way back from what osk_gamma_k's curve made of it (the picture behind a menu, which gets the curve again with the menu). */
static inline void osk_gamma_back_k(f32 gamma, f32 k[4]) {
    f32 x[64], y[64], there[4];
    osk_gamma_k(gamma, there);
    for (int i = 0; i < 64; i++) x[i] = (f32)i * (1.0f / 64.0f), y[i] = osk_gamma_near(x[i] * 255.0f, there) / 255.0f;
    osk_gamma_fit(y, x, k);
}

#endif
