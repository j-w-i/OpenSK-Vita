/* Macro sun-visibility map (engine/world/world_sunmap.c): a teleport or a time-skip while the map is valid must run the
 * double-buffered rebuild 1 -> 2 -> 0 to completion and commit the new origin / sun, not restart stage 1 every frame. */
#include "world/world_sunmap.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Frames a rebuild needs: 1 (heights) + SIZE/8 (rows). */
#define REBUILD_FRAMES (1u + OSK_SUNMAP_SIZE / 8u)
/* Frames after which a drift of the sun or a moved map is done and blended in, whatever was in flight before. */
#define QUIET_FRAMES (3u * OSK_SUNMAP_SIZE + 80u)

static void norm(f32 v[3]) {
    const f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    v[0] /= l; v[1] /= l; v[2] /= l;
}

/* Runs frames until the view's origin matches (ox, oy) and the generation moved; returns frames used or 0. */
static u32 run_until(const f32 cam[3], const f32 sun[3], f32 ox, f32 oy, u32 max_frames, u32 *gen_out) {
    OskSunMapView v;
    osk_sunmap_get_view(&v);
    const u32 g0 = v.generation;
    for (u32 f = 1; f <= max_frames; f++) {
        osk_sunmap_update(cam, sun, 0);
        osk_sunmap_get_view(&v);
        if (v.origin_x == ox && v.origin_y == oy && v.generation != g0) {
            if (gen_out) *gen_out = v.generation;
            return f;
        }
    }
    return 0;
}

static void settle(const f32 cam[3], const f32 sun[3]) {
    for (u32 f = 0; f < QUIET_FRAMES; f++) osk_sunmap_update(cam, sun, 0);
}

static void teleport_completes(void) {
    osk_sunmap_init();
    f32 sun[3] = {0.3f, 0.2f, 0.8f};
    norm(sun);
    const f32 cam0[3] = {1000.0f, 1000.0f, 0.0f};
    settle(cam0, sun);

    /* Teleport 20 cells away: target origin = snapped camera - span/2. */
    const f32 cam1[3] = {82000.0f, -60000.0f, 0.0f};
    const f32 snap = OSK_SUNMAP_STEP * 8.0f;
    const f32 want_ox = floorf(cam1[0] / snap) * snap - OSK_SUNMAP_SPAN * 0.5f;
    const f32 want_oy = floorf(cam1[1] / snap) * snap - OSK_SUNMAP_SPAN * 0.5f;
    OskSunMapView before;
    osk_sunmap_get_view(&before);
    u32 gen = 0;
    const u32 frames = run_until(cam1, sun, want_ox, want_oy, 4u * REBUILD_FRAMES, &gen);
    CHECK(frames != 0);
    CHECK(frames <= REBUILD_FRAMES + 1u);
    CHECK(gen > before.generation);

    /* Once committed the map is idle: with an unchanged camera and sun nothing changes for a whole rebuild period. */
    OskSunMapView a, b;
    osk_sunmap_get_view(&a);
    for (u32 f = 0; f < 2u * REBUILD_FRAMES; f++) osk_sunmap_update(cam1, sun, 0);
    osk_sunmap_get_view(&b);
    CHECK(a.generation == b.generation);
    CHECK(b.origin_x == want_ox && b.origin_y == want_oy);
    osk_sunmap_shutdown();
}

static void sun_jump_completes(void) {
    osk_sunmap_init();
    f32 sun0[3] = {0.6f, 0.0f, 0.8f};
    norm(sun0);
    const f32 cam[3] = {5000.0f, 7000.0f, 0.0f};
    settle(cam, sun0);
    OskSunMapView v0;
    osk_sunmap_get_view(&v0);

    /* Time-skip: sun swings ~70 degrees. The rebuild must finish and then go quiet. */
    f32 sun1[3] = {-0.5f, 0.4f, 0.75f};
    norm(sun1);
    u32 quiet_from = 0, last_gen = v0.generation;
    for (u32 f = 1; f <= 4u * REBUILD_FRAMES; f++) {
        osk_sunmap_update(cam, sun1, 0);
        OskSunMapView v;
        osk_sunmap_get_view(&v);
        if (v.generation != last_gen) {
            last_gen = v.generation;
            quiet_from = 0;
        } else if (!quiet_from) {
            quiet_from = f;
        }
    }
    CHECK(last_gen > v0.generation);
    /* Stuck in the 1 -> 2 -> 1 loop the generation never moved (no commit) or never settled. */
    CHECK(quiet_from != 0 && quiet_from <= REBUILD_FRAMES + 2u);
    /* The committed sun is the new one: a sample right where the sun now shines must not need another sweep. */
    OskSunMapView a, b;
    osk_sunmap_get_view(&a);
    for (u32 f = 0; f < REBUILD_FRAMES; f++) osk_sunmap_update(cam, sun1, 0);
    osk_sunmap_get_view(&b);
    CHECK(a.generation == b.generation);
    osk_sunmap_shutdown();
}

/* A second teleport while a rebuild is in flight restarts it toward the new target and still completes. */
static void retarget_mid_rebuild(void) {
    osk_sunmap_init();
    f32 sun[3] = {0.3f, 0.2f, 0.8f};
    norm(sun);
    const f32 cam0[3] = {0.0f, 0.0f, 0.0f};
    settle(cam0, sun);
    const f32 cam1[3] = {100000.0f, 0.0f, 0.0f};
    for (u32 f = 0; f < 4u; f++) osk_sunmap_update(cam1, sun, 0);
    const f32 cam2[3] = {-100000.0f, 50000.0f, 0.0f};
    const f32 snap = OSK_SUNMAP_STEP * 8.0f;
    const f32 want_ox = floorf(cam2[0] / snap) * snap - OSK_SUNMAP_SPAN * 0.5f;
    const f32 want_oy = floorf(cam2[1] / snap) * snap - OSK_SUNMAP_SPAN * 0.5f;
    CHECK(run_until(cam2, sun, want_ox, want_oy, 4u * REBUILD_FRAMES, NULL) != 0);
    osk_sunmap_shutdown();
}

/* A sun that keeps drifting (the clock running) re-uploads the map only when a sweep changed texels: with no world
 * loaded the ground is flat and nothing shades, so a drifting sun must not bump the generation (it used to every frame
 * of every sweep, a 16 KB texture upload per frame), and at most once per sweep in any case. */
static void drift_publishes_once_per_sweep(void) {
    osk_sunmap_init();
    f32 sun[3] = {0.7f, 0.1f, 0.45f};
    norm(sun);
    const f32 cam[3] = {3000.0f, 2000.0f, 0.0f};
    settle(cam, sun);
    OskSunMapView v0, v;
    osk_sunmap_get_view(&v0);
    u32 last = v0.generation, bumps = 0;
    const u32 sweeps = 4u, frames = sweeps * OSK_SUNMAP_SIZE;
    for (u32 f = 0; f < frames; f++) {
        const f32 a = 0.0005f * (f32)(f + 1); /* ~0.03 deg a frame: drifts past 0.6 deg each sweep, never a 5 deg jump */
        f32 s[3] = {0.7f * cosf(a) - 0.1f * sinf(a), 0.7f * sinf(a) + 0.1f * cosf(a), 0.45f};
        norm(s);
        osk_sunmap_update(cam, s, 0);
        osk_sunmap_get_view(&v);
        if (v.generation != last) bumps++, last = v.generation;
    }
    CHECK(bumps == 0u);
    osk_sunmap_shutdown();
}

/* Hills: ridges along Y every 4096 units, 1500 high. */
static void hills(f32 ox, f32 oy, f32 step, u32 size, f32 *h_terr, f32 *h_canopy) {
    (void)oy;
    for (u32 y = 0; y < size; y++)
        for (u32 x = 0; x < size; x++) {
            const f32 wx = ox + ((f32)x + 0.5f) * step;
            h_terr[y * size + x] = h_canopy[y * size + x] = 750.0f + 750.0f * sinf(wx * (6.2831853f / 4096.0f));
        }
}

/* Largest change of any texel between two views, matching texels by world position (a recentre moves the origin). */
static u32 max_step(const u8 *prev, f32 pox, f32 poy, const OskSunMapView *v) {
    const int sx = (int)lrintf((v->origin_x - pox) / OSK_SUNMAP_STEP), sy = (int)lrintf((v->origin_y - poy) / OSK_SUNMAP_STEP);
    u32 mx = 0;
    for (int y = 0; y < (int)OSK_SUNMAP_SIZE; y++)
        for (int x = 0; x < (int)OSK_SUNMAP_SIZE; x++) {
            const int px = x + sx, py = y + sy;
            if (px < 0 || py < 0 || px >= (int)OSK_SUNMAP_SIZE || py >= (int)OSK_SUNMAP_SIZE) continue;
            const int d = (int)v->pixels[y * OSK_SUNMAP_SIZE + x] - (int)prev[py * OSK_SUNMAP_SIZE + px];
            const u32 a = (u32)(d < 0 ? -d : d);
            if (a > mx) mx = a;
        }
    return mx;
}

/* A low sun over hills: a drift sweep and a recentre change shadows, and the shown map must glide to the new one (no
 * texel moving more than ~1/40 of the range a frame), reaching it exactly and then going quiet. A teleport snaps. */
static void shadows_glide(void) {
    static u8 prev[OSK_SUNMAP_SIZE * OSK_SUNMAP_SIZE];
    osk_sunmap_set_fill_override(hills);
    osk_sunmap_init();
    f32 sun[3] = {0.97f, 0.0f, 0.24f};
    norm(sun);
    f32 cam[3] = {1000.0f, 1000.0f, 0.0f};
    settle(cam, sun);
    OskSunMapView v;
    osk_sunmap_get_view(&v);
    u32 shaded = 0;
    for (u32 i = 0; i < OSK_SUNMAP_SIZE * OSK_SUNMAP_SIZE; i++) shaded += v.pixels[i] < 128;
    CHECK(shaded > 1000u); /* the hills do shade */

    u32 worst = 0, changes = 0;
    f32 a = 0.0f;
    for (u32 f = 0; f < 1200u; f++) {
        memcpy(prev, v.pixels, sizeof prev);
        const f32 pox = v.origin_x, poy = v.origin_y;
        const u32 g = v.generation;
        a += 0.0004f; /* sun climbs ~0.02 deg a frame: a sweep as soon as the last is done */
        f32 s[3] = {0.97f * cosf(a), 0.0f, 0.24f + 0.97f * sinf(a)};
        norm(s);
        cam[0] += (f >= 600u && f < 640u) ? 150.0f : 0.0f; /* 6000 units: a recentre */
        osk_sunmap_update(cam, s, 0);
        osk_sunmap_get_view(&v);
        if (v.generation == g) continue;
        changes++;
        const u32 m = max_step(prev, pox, poy, &v);
        if (m > worst) worst = m;
    }
    CHECK(changes > 40u);
    CHECK(worst <= 255u / 40u + 2u);
    if (worst > 255u / 40u + 2u) fprintf(stderr, "  worst per-frame texel step %u\n", worst);

    /* Held still, the blend ends on the map itself and the generation stops. */
    f32 s[3] = {0.97f * cosf(a), 0.0f, 0.24f + 0.97f * sinf(a)};
    norm(s);
    settle(cam, s);
    OskSunMapView q0, q1;
    osk_sunmap_get_view(&q0);
    for (u32 f = 0; f < REBUILD_FRAMES; f++) osk_sunmap_update(cam, s, 0);
    osk_sunmap_get_view(&q1);
    CHECK(q0.generation == q1.generation);

    /* A teleport snaps: the map that comes up is the finished one (no glide from another place's shadows). */
    const f32 far[3] = {200000.0f, 1000.0f, 0.0f};
    u32 gens = 0, last = q1.generation;
    for (u32 f = 0; f < 4u * REBUILD_FRAMES; f++) {
        osk_sunmap_update(far, s, 0);
        osk_sunmap_get_view(&v);
        if (v.generation != last) gens++, last = v.generation;
    }
    CHECK(gens <= 2u);
    osk_sunmap_shutdown();
    osk_sunmap_set_fill_override(NULL);
}

/* The sun's drift is marched a little in each frame. All of it in 16 frames was 2.3 ms more in each of them on the Vita, every 17
 * seconds: the long frames of the cart ride. */
static void drift_is_spread(void) {
    osk_sunmap_set_fill_override(hills);
    osk_sunmap_init();
    f32 sun[3] = {0.97f, 0.0f, 0.24f};
    norm(sun);
    const f32 cam[3] = {1000.0f, 1000.0f, 0.0f};
    settle(cam, sun);
    OskSunMapView v;
    osk_sunmap_get_view(&v);
    const u32 g = v.generation;
    f32 s[3] = {0.96f, 0.0f, 0.26f}; /* one degree higher */
    norm(s);
    u32 f = 0;
    while (v.generation == g && f < 1000u) osk_sunmap_update(cam, s, 0), osk_sunmap_get_view(&v), f++;
    CHECK(f >= 100u && f <= 200u);
    osk_sunmap_shutdown();
    osk_sunmap_set_fill_override(NULL);
}

int main(void) {
    drift_is_spread();
    shadows_glide();
    teleport_completes();
    sun_jump_completes();
    retarget_mid_rebuild();
    drift_publishes_once_per_sweep();
    if (fails) {
        fprintf(stderr, "%d failure(s)\n", fails);
        return 1;
    }
    printf("world_sunmap ok\n");
    return 0;
}
