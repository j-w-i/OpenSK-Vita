/* The scene's light for the eye adaptation (engine/env/env.c), measured as Skyrim measures it: the mean luma of the whole picture before
 * its grade, every frame.
 *
 * Skyrim draws the lit scene into a float target and averages that; ours has 8 bits and takes the grade in each program. So each
 * opaque pixel also writes, in the picture's alpha, its light before the grade as a share of `range` (shaders/inc_common.cg OSK_LIGHT), and
 * when the picture is done a small pass (light_f.cg) sums it up: a pixel that is neither white nor black in any channel is turned
 * back through its grade, with the glass, smoke and clouds before it; of one cut at white or black the alpha tells the light. The
 * CPU reads 576 points of 64 pixels each, of the newest picture the GPU has finished.
 * (Before 1.3 a thousand pixels of the picture on the screen were read, six frames old: each frame's light came out up to a
 * fifth off, so the brightness trembled in every turn, and what was behind the white of a flash had to be guessed.)
 * No Vita code. Unit test: tests/gfx_test_luma.c. */
#ifndef OSK_GFX_LUMA_H
#define OSK_GFX_LUMA_H

#include <math.h>
#include <osk/types.h>

#define OSK_LIGHT_W 32u /* points of the small picture */
#define OSK_LIGHT_H 18u
#define OSK_LIGHT_POINTS (OSK_LIGHT_W * OSK_LIGHT_H)

/* What a picture was drawn with: out = gain * light + add (lumas), covered by the fades: picture = out * keep + veil. */
typedef struct OskLightNote { f32 range, gain, add, keep, veil; } OskLightNote;
/* (The settings' brightness comes after all that, gfx_gamma.h: light_f takes it out first, colour ^ (1 / gamma).) */

/* The most light the next picture's alpha holds: enough for what is lit by the sun where it is bright, fine steps where it is dark.
 * scene = the light measured last (< 0: none yet). */
static inline f32 osk_light_range(f32 scene) {
    const f32 r = 6.0f * scene;
    return scene < 0.0f || r > 4.0f ? 4.0f : r < 1.0f ? 1.0f : r;
}

/* grade: OskFrameView.grade (out = grade.xyz * c + grade.w). Its matrix is a saturation, a tint and a scale: luma(out) depends on luma(c) alone. */
static inline void osk_light_note(OskLightNote *n, const f32 grade[3][4], f32 range) {
    static const f32 w[3] = {0.2125f, 0.7154f, 0.0721f};
    n->gain = n->add = n->veil = 0.0f;
    for (int r = 0; r < 3; r++) {
        n->gain += w[r] * (grade[r][0] + grade[r][1] + grade[r][2]);
        n->add += w[r] * grade[r][3];
    }
    n->keep = 1.0f;
    n->range = range;
}
/* ... and then covered by the imagespace fade colour (rgba) and the black fade over it. */
static inline void osk_light_cover(OskLightNote *n, const f32 over[4], f32 black) {
    n->keep = (1.0f - over[3]) * (1.0f - black);
    n->veil = (0.2125f * over[0] + 0.7154f * over[1] + 0.0721f * over[2]) * over[3] * (1.0f - black);
}

/* For light_f: a pixel's light / range = its luma * k[0] + k[1]; k[2] = 0 where the fades hide too much of it (the alpha alone tells). */
static inline void osk_light_undo(const OskLightNote *n, f32 k[3]) {
    k[0] = k[1] = k[2] = 0.0f;
    if (n->keep < 0.5f || n->gain < 0.05f) return;
    k[0] = 1.0f / (n->keep * n->gain * n->range);
    k[1] = -(n->veil / n->keep + n->add) / (n->gain * n->range);
    k[2] = 1.0f;
}

/* For OSK_LIGHT: light / range = luma(y) * k[0] + k[1], where y = alpha * c + beta is the folded grade's (gfx_submit.c grade_fold). */
static inline void osk_light_fold(f32 alpha, const f32 beta[3], f32 range, f32 k[2]) {
    k[0] = 1.0f / (alpha * range);
    k[1] = -(0.2125f * beta[0] + 0.7154f * beta[1] + 0.0721f * beta[2]) * k[0];
}

/* The small picture as read (r = light / range, g = luma as shown): the scene's light; -1 = nothing in it at all (the emulator, which does
 * not show the CPU its pictures). */
static inline f32 osk_light_mean(const u32 *px, f32 range, f32 *shown) {
    u32 light = 0, luma = 0, any = 0;
    for (u32 i = 0; i < OSK_LIGHT_POINTS; i++) light += px[i] & 0xFFu, luma += (px[i] >> 8) & 0xFFu, any |= px[i];
    const f32 k = 1.0f / (255.0f * (f32)OSK_LIGHT_POINTS);
    if (shown) *shown = any ? (f32)luma * k : -1.0f;
    return any ? (f32)light * k * range : -1.0f;
}

#endif
