/* The scene's brightness for the eye adaptation (engine/env/env.c), read from the finished pictures on the CPU.
 *
 * Skyrim averages the lit scene before its grade, every frame. Here only the graded picture is in memory, a frame or two old,
 * so each picture is turned back with the grade it was DRAWN with: turning it back with the newest grade made the eye's own
 * change look like a change of the scene (HARDWARE, 13d7176d: the measured light of one and the same picture fell from 386 to
 * 306 of 1000 while the exposure rose), and holding one measurement for four frames moved the exposure in jerks.
 * A quarter of the points is read each frame, at other places than the three frames before; the mean of the last four quarters
 * is the measurement. A still view measures the same luma every time.
 * Header-only, no Vita code. Unit test: tests/gfx_test_luma.c. */
#ifndef OSK_GFX_LUMA_H
#define OSK_GFX_LUMA_H

#include <string.h>
#include <osk/types.h>

#define OSK_LUMA_GX 32u /* points of one quarter; each is the mean of OSK_LUMA_RUN neighbouring pixels */
#define OSK_LUMA_GY 9u
#define OSK_LUMA_RUN 4u
#define OSK_LUMA_PHASES 4u
#define OSK_LUMA_RING 8u

typedef struct OskLumaMeter {
    struct { u32 frame; f32 gain, add, keep, veil; u8 set; } g[OSK_LUMA_RING]; /* what each frame was drawn with */
    f32 scene[OSK_LUMA_PHASES], shown[OSK_LUMA_PHASES];
    u32 n, frame; /* quarters read so far, the picture the last one came from */
} OskLumaMeter;

/* Frame `frame` is drawn with this grade (OskFrameView.grade: out = grade.xyz * c + grade.w). The first view of a frame counts. */
static inline void osk_luma_note(OskLumaMeter *m, u32 frame, const f32 grade[3][4]) {
    static const f32 w[3] = {0.2125f, 0.7154f, 0.0721f};
    const u32 i = frame % OSK_LUMA_RING;
    if (m->g[i].set && m->g[i].frame == frame) return;
    f32 gain = 0.0f, add = 0.0f;
    for (int r = 0; r < 3; r++) {
        gain += w[r] * (grade[r][0] + grade[r][1] + grade[r][2]);
        add += w[r] * grade[r][3];
    }
    m->g[i].frame = frame;
    m->g[i].gain = gain;
    m->g[i].add = add;
    m->g[i].keep = 1.0f;
    m->g[i].veil = 0.0f;
    m->g[i].set = 1;
}
/* ... and then covered by the imagespace fade colour (rgba) and the black fade over it: picture = out * keep + veil. */
static inline void osk_luma_cover(OskLumaMeter *m, u32 frame, const f32 over[4], f32 black) {
    const u32 i = frame % OSK_LUMA_RING;
    if (!m->g[i].set || m->g[i].frame != frame) return;
    m->g[i].keep = (1.0f - over[3]) * (1.0f - black);
    m->g[i].veil = (0.2125f * over[0] + 0.7154f * over[1] + 0.0721f * over[2]) * over[3] * (1.0f - black);
}

/* First pixel of point (i, j) of a quarter in a w x h picture. */
static inline void osk_luma_point(u32 phase, u32 i, u32 j, u32 w, u32 h, u32 *x, u32 *y) {
    *x = ((8u * i + ((phase * 5u + j * 3u) & 7u)) * w + w / 2u) / (8u * OSK_LUMA_GX);
    *y = ((2u * (OSK_LUMA_PHASES * j + phase) + 1u) * h) / (2u * OSK_LUMA_PHASES * OSK_LUMA_GY);
    if (*x + OSK_LUMA_RUN > w) *x = w - OSK_LUMA_RUN;
}

/* Quarter to read from picture `frame`; -1 = this picture was read already, or nobody knows how it was drawn. */
static inline int osk_luma_phase(const OskLumaMeter *m, u32 frame) {
    const u32 i = frame % OSK_LUMA_RING;
    if ((m->n && m->frame == frame) || !m->g[i].set || m->g[i].frame != frame) return -1;
    if (m->g[i].keep < 0.1f || m->g[i].gain < 0.05f) return -1; /* hidden behind a fade */
    return (int)(m->n % OSK_LUMA_PHASES);
}

/* The mean luma (0..1) of that quarter as shown. */
static inline void osk_luma_add(OskLumaMeter *m, u32 frame, f32 shown) {
    const u32 i = frame % OSK_LUMA_RING, p = m->n % OSK_LUMA_PHASES;
    m->shown[p] = shown;
    m->scene[p] = ((shown - m->g[i].veil) / m->g[i].keep - m->g[i].add) / m->g[i].gain;
    if (m->scene[p] < 0.0f) m->scene[p] = 0.0f;
    m->frame = frame;
    m->n++;
}

/* The scene's mean luminance before the grade (-1 = none measured yet); *shown = the pictures' own. */
static inline f32 osk_luma_scene(const OskLumaMeter *m, f32 *shown) {
    const u32 n = m->n < OSK_LUMA_PHASES ? m->n : OSK_LUMA_PHASES;
    f32 s = 0.0f, o = 0.0f;
    for (u32 i = 0; i < n; i++) s += m->scene[i], o += m->shown[i];
    if (shown) *shown = n ? o / (f32)n : -1.0f;
    return n ? s / (f32)n : -1.0f;
}

#endif
