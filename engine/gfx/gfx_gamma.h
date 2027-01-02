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
/* For gamma_f: x ^ gamma = x + x (k[0] t + k[1] t^4), t = 1 - x, about: the least squares over 0..1. Off by 1 of 255 at most from 0.9 to 1.4,
 * by 3 at 0.8, and by 10 at the brightest, 0.6, in what is almost black. */
static inline void osk_gamma_k(f32 gamma, f32 k[4]) {
    f32 aa = 0.0f, ab = 0.0f, bb = 0.0f, ay = 0.0f, by = 0.0f;
    for (int i = 1; i < 64; i++) {
        const f32 x = (f32)i * (1.0f / 64.0f), t = 1.0f - x, a = x * t, b = a * t * t * t, y = powf(x, gamma) - x;
        aa += a * a, ab += a * b, bb += b * b, ay += a * y, by += b * y;
    }
    const f32 det = aa * bb - ab * ab;
    k[0] = (ay * bb - by * ab) / det, k[1] = (by * aa - ay * ab) / det, k[2] = 1.0f / 255.0f, k[3] = 0.0f;
}
static inline f32 osk_gamma_near(f32 x, const f32 k[4]) { const f32 t = 1.0f - x; return x + x * (k[0] * t + k[1] * t * t * t * t); } /* as gamma_f */

#endif
