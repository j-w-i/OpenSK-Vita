/* Skyrim's loose clutter as rigid bodies (engine/game/physics.c with physics.osk): what the player or an NPC walks
 * into, a shout, a blast or a blow sends flying, falls, rolls and comes to rest where it lands, and is drawn, picked up
 * and remembered there. Game thread.
 *
 * Cost: bodies exist only for what was disturbed (at most OSK_PHYS_SLOTS, OSK_PHYS_AWAKE of them simulated); with all
 * of them at rest a frame costs a scan of the candidates near the characters. */
#ifndef OSK_APP_PHYSICS_H
#define OSK_APP_PHYSICS_H

#include <osk/types.h>
#include "game/collision.h"

struct OskWorldCell;
struct OskSaveWriter;
struct OskSaveImage;

void app_phys_init(void);   /* after the paks are mounted: loads physics.osk (absent: everything stays put) */
/* 1 when there are loose things about the player (else the characters need not be fed to it) */
/* A shot's flight this frame (an arrow): the first loose thing it goes through is knocked along it (havok: the arrow's
 * momentum, about 0.1 kg at its speed, into the thing's mass). */
void app_phys_through(const f32 from[3], const f32 to[3], const f32 vel[3]);
/* Refs a script moves this frame (MoveTo, the intro's cart props): they follow the script, not physics (their bodies go,
 * and none is made while they are listed). Replaces the list (max 16); call every frame. */
void app_phys_scripted(const u32 *ref_forms, u32 n);
int app_phys_near(void);
void app_phys_shutdown(void);
void app_phys_reset(void);  /* new game / load: every moved ref back to its placement */
/* 'PHYS' chunk: what no longer lies where it was placed, and the motion types scripts have set (docs/save/SAVE_FORMAT.md).
 * Load after app_phys_reset; what was falling when the save was made falls on once the player is near it. */
void app_phys_save(struct OskSaveWriter *w);
void app_phys_load(const struct OskSaveImage *img);
void app_phys_cell_event(int event, const struct OskWorldCell *c);

/* A character for this frame: feet, capsule, velocity (units/s). Up to 16; cleared by app_phys_frame. */
void app_phys_char(const f32 feet[3], f32 radius, f32 height, const f32 vel[3]);
void app_phys_frame(const OskCollisionWorld *col, f32 dt, const f32 player_pos[3]);

/* Everything loose within `radius` of `c` is thrown: along `dir` (unit; NULL = away from c) at up to `speed` units/s,
 * falling off to half at the edge, plus `lift` upwards. Returns how many things moved. */
u32 app_phys_blast(const f32 c[3], f32 radius, const f32 dir[3], f32 speed, f32 lift);
/* A cone wave (Unrelenting Force) whose front went from `from_d` to `to_d` along unit `dir` from `origin` this frame:
 * whatever it passed inside the half angle `half` (radians) is thrown along it at `speed`, plus `lift`. */
u32 app_phys_wave(const f32 origin[3], const f32 dir[3], f32 from_d, f32 to_d, f32 half, f32 speed, f32 lift);
/* A blow (arrow, weapon, spell bolt) at `at` with velocity `vel` (the striking thing's): the nearest loose thing within
 * `reach` of it takes it, off-centre. Returns 1 when something was struck. */
int app_phys_hit(const f32 at[3], const f32 vel[3], f32 reach);

/* Sets river/water current velocity (units/s) for submerged clutter bodies (0 cost when dry). */
void app_phys_set_water_flow(const f32 flow_vel[3]);
/* Drives a grabbed world object ref with desired linear velocity and off-center angular torque (from osk_grab_update_ex).
 * Returns 1 if the clutter ref has/created an active rigid body. */
int app_phys_grab_apply(u32 ref_form, const f32 vel[3], const f32 ang_vel[3]);

typedef struct AppPhysStats {
    u32 candidates, near, moved, bodies, awake;
    f32 us, step_us;
} AppPhysStats;
void app_phys_stats(AppPhysStats *out);

#endif
