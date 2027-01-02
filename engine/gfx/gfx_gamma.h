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
/* For gamma_f: 0..255 in and out = exp2(log2(c) * k[0] + k[1]) */
static inline void osk_gamma_k(f32 gamma, f32 k[4]) { k[0] = gamma, k[1] = (1.0f - gamma) * 7.99435344f, k[2] = k[3] = 0.0f; }

#endif
