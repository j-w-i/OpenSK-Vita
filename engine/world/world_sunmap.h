/* Dynamic Skyrim-style Macro Sun-Visibility Map (replaces offline precomputed sunverts.osk).
 *
 * Maintains a camera-centered 128x128 heightfield + building-canopy horizon-march visibility texture
 * covering 8x8 exterior cells (32,768 x 32,768 units = ~468m x 468m) snapped to coarse world texels.
 * Responds dynamically to terrain hills/mountains/valleys, buildings/walls, sun direction, and time of day
 * at <0.1 ms/frame CPU cost (amortized across rows).
 */
#ifndef OSK_WORLD_SUNMAP_H
#define OSK_WORLD_SUNMAP_H

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_SUNMAP_SIZE 128u
#define OSK_SUNMAP_STEP 256.0f
#define OSK_SUNMAP_SPAN ((f32)OSK_SUNMAP_SIZE * OSK_SUNMAP_STEP) /* 32768 units = 8x8 cells */

typedef struct OskSunMapView {
    const u8 *pixels;   /* OSK_SUNMAP_SIZE x OSK_SUNMAP_SIZE U8_R sun visibility (0=shade, 255=sun) */
    u32 width;
    u32 height;
    f32 origin_x;       /* world X of texel (0,0) */
    f32 origin_y;       /* world Y of texel (0,0) */
    f32 world_span;     /* world width/height covered */
    f32 strength;       /* 0 indoors/night, 0..1 outdoors daytime */
    u32 generation;     /* increments whenever pixels change */
} OskSunMapView;

/* Optional fine terrain height query (e.g. osk_collision_terrain_height). Returns 1 if valid. */
typedef int (*OskSunMapHeightFn)(void *user, f32 wx, f32 wy, f32 *out_z);

void osk_sunmap_init(void);
void osk_sunmap_shutdown(void);
void osk_sunmap_reset(void);
void osk_sunmap_set_height_fn(OskSunMapHeightFn fn, void *user);

/* Mark heightfield/building canopy dirty (call when exterior cells load/unload). */
void osk_sunmap_mark_dirty(void);

/* Update the dynamic sun-visibility map for this frame's camera and sun direction.
 * Amortizes raymarching across rows (16 rows/frame; full refresh on recenter or big sun jump). */
void osk_sunmap_update(const f32 cam_pos[3], const f32 sun_dir[3], int interior);

/* Retrieve current texture view for GPU upload / binding. */
void osk_sunmap_get_view(OskSunMapView *out);

/* Fast CPU bilinear sample at world (wx, wy). Returns 0..1 (1 = full sun). */
f32 osk_sunmap_sample(f32 wx, f32 wy);

/* Internal hooks called by engine/world/world.c to feed coarse terrain + building canopy heights. */
void w_sunmap_fill_heights(f32 origin_x, f32 origin_y, f32 step, u32 size, f32 *h_terr, f32 *h_canopy);

/* Tests: fill the heightfield with this instead of the loaded world (NULL = the world). */
typedef void (*OskSunMapFillFn)(f32 origin_x, f32 origin_y, f32 step, u32 size, f32 *h_terr, f32 *h_canopy);
void osk_sunmap_set_fill_override(OskSunMapFillFn fn);

#ifdef __cplusplus
}
#endif

#endif
