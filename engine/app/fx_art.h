/* The game's own effect models where gameplay puts them (issue #4): a spell in the hand, its projectile, the stream of a
 * dragon's breath, an impact, an explosion. One instance is the model's particle systems (fx/particles.h
 * osk_particles_fx_*, from particles.osk) and its mesh parts (glow cones, cores, from magicfx.osk), drawn with the model's
 * material animation on the instance's own clock (osk_gfx_mesh_anim_time; per mesh, so two instances of one model share
 * the later one's time).
 *
 * Material time: an instance that lasts until stopped can hold its animation at `hold` seconds while it lives and play on
 * from `release` once stopped (the dragon breath cone: in over 1 s, held, faded out from 2 s); hold 0 plays the animation
 * on its age. A stopped instance's mesh stays `linger` seconds; its particles fly out on their own.
 *
 * What a spell holds in the hand is a model with states (osk/castart.h, app/cast_art.h): idle, charging, ready, cast...
 * osk_art_start_cast and, each frame, osk_art_cast. */
#ifndef OSK_APP_FX_ART_H
#define OSK_APP_FX_ART_H

#include "common/draw.h"
#include <osk/types.h>

typedef u32 OskArtId; /* 0 = none */

typedef struct OskArtTime {
    f32 hold, release, linger; /* see above; all 0: plain age, the mesh gone when stopped */
    f32 loop_start;            /* > 0 and < hold: loop [loop_start, hold) seamlessly while alive instead of freezing at hold */
} OskArtTime;

/* Evaluates the material animation clock for an instance with `time`, current `age`, and `stopped` (< 0 while alive). */
f32 osk_art_eval_time(const OskArtTime *time, f32 age, f32 stopped);

/* 1 when the model has something to draw (particles or a mounted mesh). */
int osk_art_has(u64 model);
/* world: 3x4 row-major (the model's local frame). life > 0: stops by itself after `life` s. 0 when it has nothing to
 * draw or no room. */
OskArtId osk_art_start(u64 model, const f32 world[12], f32 life, const OskArtTime *time);
void osk_art_move(OskArtId id, const f32 world[12]);
void osk_art_stop(OskArtId id);
/* An explosion's model goes off, at c, with the force of its record: what is loose in it flies (Fire Storm's flames, clods).
 * It lives 3 s or as long as it plays (TESV.exe 0x7910d0). */
OskArtId osk_art_burst(u64 model, const f32 world[12], const f32 c[3], f32 force);
/* The model is in that sequence of it (low word of osk_path_key) from its first second on; without it, on its own clock. */
void osk_art_sequence(OskArtId id, u32 name);
/* The casting art of a hand; copy: 0 the player's left hand, 1 the right one, 2 anybody else's (osk/castart.h). 0 when the
 * model has no states (converted before effects v8): osk_art_start, then. */
OskArtId osk_art_start_cast(u64 model, const f32 world[12], u32 copy);
/* What its caster does with it this frame (OSK_CAST_DO_*, app/cast_art.h); fired: a charged spell has just left. */
void osk_art_cast(OskArtId id, u32 what, int fired);
/* Reads the table of those models from the mounted paks (none: all have osk_art_start's way). */
void osk_art_cast_init(void);
void osk_art_cast_shutdown(void);
/* What models call out as they play (OskCastEvent): a sound by name, or an image space modifier (form). own: it is in the player's hands. */
typedef void (*OskArtEventFn)(const char *name, u32 form, const f32 at[3], int own);
void osk_art_on_event(OskArtEventFn fn);
/* Seconds until the model calls out `name` in the sequence it starts with; < 0: it does not. */
f32 osk_art_event_time(u64 model, const char *name);
f32 osk_art_length(u64 model); /* seconds of the one sequence it has; 0: not known */
int osk_art_alive(OskArtId id); /* until it stopped (its particles and mesh may still show) */
/* Once a frame (paused: not called) */
void osk_art_frame(f32 dt);
enum { OSK_ART_F_BILLBOARD_ONLY = 0x1 }; /* skip non-billboard submeshes (e.g. WardShieldHand01 while idle) */
void osk_art_set_flags(OskArtId id, u8 flags);
void osk_art_scale(f32 m[12], f32 s); /* uniformly scales the 3x3 basis of m, keeping translation */
/* The live meshes into the frame's draws (billboards turned to view when non-NULL) */
void osk_art_draw(const OskFrameView *view, OskDrawList *out);
/* After osk_art_draw, for a mesh of somebody else's (a placed thing's light): its material's clock in this frame. */
void osk_art_clock(OskGpuMesh mesh, f32 seconds);
/* The clock (and clip, 0 = none) this frame gave the mesh's materials, for the pictures on the host: 0 = the world's. */
int osk_art_clock_of(OskGpuMesh mesh, f32 *seconds, u32 *state);
/* A 3x4 frame at p whose local axis `col` (1 = Y, 2 = Z) is a (unit). */
void osk_art_frame_at(f32 m[12], const f32 p[3], const f32 a[3], int col);

#endif
