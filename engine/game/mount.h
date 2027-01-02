/* Horse Riding, Furniture Sitting & Object Grab/Carry / Telekinesis (Skyrim LE).
 * Pure game logic: zero heap allocation, deterministic fixed-struct state, Skyrim units (Z-up, heading 0 = +Y cw). */
#ifndef OSK_GAME_MOUNT_H
#define OSK_GAME_MOUNT_H

#include <stddef.h>

#include <osk/types.h>

#include "game/collision.h"
#include "game/player.h"
#include "game/ride.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. HORSE RIDING
 *    The horse is a body like the player's (OskPlayer: the same collision, steps, slopes, water and falls) with a horse's
 *    shape. It goes where it looks, and turns to where the stick points as the camera sees it: pulling back turns it round.
 *    Speeds and turning: Skyrim.esm MOVT Horse_Default, Horse_Sprint, Horse_Swim (none of them changed by the horse's race).
 * ============================================================================ */

#define OSK_HORSE_SPEED_WALK    125.11f
#define OSK_HORSE_SPEED_RUN     450.0f
#define OSK_HORSE_SPEED_SPRINT  600.0f
#define OSK_HORSE_SPEED_SWIM    210.0f
#define OSK_HORSE_TURN          2.356f  /* radians/s, whether it goes or stands (half of what its MOVT says: measured) */
#define OSK_HORSE_TURN_SLOW     1.571f  /* ... walking on the spot, at a sprint, swimming */
#define OSK_HORSE_JUMP_HEIGHT   76.0f   /* GMST fJumpHeightMin, as everybody's */
#define OSK_HORSE_MAX_SLOPE_DEG 47.0f   /* as on foot: one setting for every body (at 48 to 51 degrees the original's never gets up) */
#define OSK_HORSE_RADIUS        31.8f   /* the horse skeleton's BSBound (game/collision.h osk_body_shape) */
#define OSK_HORSE_HEIGHT        169.0f
#define OSK_HORSE_HALF_LEN      103.3f  /* from its middle to its nose, and to its tail */
#define OSK_HORSE_CHEST         70.0f
#define OSK_HORSE_SWIM_DEPTH    (0.7f * OSK_HORSE_HEIGHT) /* water over its feet, as everybody's share of the height */
#define OSK_HORSE_SADDLE_HEIGHT 130.4f
#define OSK_HORSE_STAMINA_MAX   106.0f  /* an ordinary horse of level 4, until osk_mount_set_horse says what this one has */
#define OSK_HORSE_CAMERA_ARC    1.5708f /* INI fHorseMaxAngleBeforeTurn: how far from behind it the camera can stay */

typedef enum OskHorseGait {
    OSK_HORSE_GAIT_IDLE = 0,
    OSK_HORSE_GAIT_WALK,
    OSK_HORSE_GAIT_TROT,
    OSK_HORSE_GAIT_GALLOP,
    OSK_HORSE_GAIT_SPRINT
} OskHorseGait;

typedef enum OskMountPhase {
    OSK_MOUNT_RIDES = 0, /* in the saddle */
    OSK_MOUNT_GETS_ON,   /* the clip of getting on: OSK_RIDE_MOUNT_S */
    OSK_MOUNT_GETS_OFF   /* ... off: OSK_RIDE_DISMOUNT_S, then on foot */
} OskMountPhase;

typedef struct OskMountInput {
    f32 right, forward;  /* the stick, -1..1 */
    f32 aim_yaw;         /* the camera's (radians, 0 = +Y clockwise) */
    u8 walk;             /* no faster than a walk (the walk switch, or carrying too much) */
    u8 sprint;           /* held */
    u8 jump;             /* pressed */
    const struct OskBlocker *blockers; /* those in its way (OskPlayer.blockers) */
    u32 blocker_count;
} OskMountInput;

/* What happened during the last osk_mount_update (OskMountState.events). */
#define OSK_MOUNT_EV_SEATED 1u  /* the clip of getting on is over */
#define OSK_MOUNT_EV_OFF    2u  /* ... of getting off: osk_mount_exit now */
#define OSK_MOUNT_EV_JUMP   4u  /* it leaves the ground */
#define OSK_MOUNT_EV_LAND   8u  /* it comes down, from `fell` units */
#define OSK_MOUNT_EV_REAR   16u

typedef struct OskMountState {
    u8 active;           /* 1 = on horse_ref, or getting on or off */
    u8 phase;            /* OskMountPhase */
    u8 grounded, swimming, sprinting;
    u8 gait;             /* OskHorseGait */
    u8 events;           /* OSK_MOUNT_EV_* */
    u8 tired;            /* it ran out of stamina: no sprint until the button is let go */
    u8 rearing;
    u8 stagger;          /* osk_mount_stagger, for the next update */

    u32 horse_ref;       /* the horse he is on, or was last */
    f32 pos[3];          /* its feet, as drawn */
    f32 vel[3];
    f32 heading;         /* radians, 0 = +Y clockwise */
    f32 turn;            /* radians/s */
    f32 speed;           /* what it wants to go at */
    f32 phase_t;         /* seconds in the phase */
    f32 gather_t;        /* before a jump: until it leaves the ground (0 = none) */
    f32 rear_t;
    f32 fell;

    f32 stamina, max_stamina, stamina_wait;
    f32 sprint_cost;     /* stamina a second */
    f32 scale;

    OskRideAnim anim;    /* what horse and rider do: anim.pose */
    OskPlayer body;
    OskGameSettings shape;

    u32 rev;
    u32 resume_ref;      /* a loaded save was made riding this horse: osk_mount_resume */
} OskMountState;

void osk_mount_init(OskMountState *m);
/* The world's own numbers (gravity, the stick, steps): before a horse is mounted, or after they change. */
void osk_mount_set_settings(OskMountState *m, const OskGameSettings *s);
/* In the saddle of `horse_ref`, which stands at `pos` / `heading`. Returns 1 on success. */
int osk_mount_enter(OskMountState *m, u32 horse_ref, const f32 pos[3], f32 heading);
/* What its records say, after osk_mount_enter: stamina, what a second of sprinting costs, its size. */
void osk_mount_set_horse(OskMountState *m, f32 max_stamina, f32 sprint_cost, f32 scale);
/* From the ground instead: after osk_mount_enter, the clip of getting on comes first. */
void osk_mount_climb(OskMountState *m);
/* Starts to get off. 0: not now (in the air, or getting on or off already). */
int osk_mount_alight(OskMountState *m);
/* On foot at once. Writes where he stands: at the horse's left, where the clip ends (osk_mount_side for one with walls). */
int osk_mount_exit(OskMountState *m, f32 out_dismount_pos[3]);
/* Where whoever gets off can stand: left of the horse, or right of it, behind, before it, or up in its place. */
void osk_mount_side(const OskMountState *m, const OskCollisionWorld *world, f32 radius, f32 height, f32 out[3]);
/* Fast travel in the saddle: horse and rider go to `pos`. He is on foot until the horse is there and osk_mount_resume puts
 * him up again. 0: he did not ride (and no earlier offer to resume holds any more). */
int osk_mount_carry(OskMountState *m, const f32 pos[3], f32 heading);
/* One frame. fn (may be NULL) hears the hooves. */
void osk_mount_update(OskMountState *m, const OskMountInput *in, f32 dt, const OskCollisionWorld *world, OskRideEventFn fn, void *user);
/* A blow staggers it: 1 back a little, 2 back a lot, 3 forward. */
void osk_mount_stagger(OskMountState *m, int kind);
/* Nobody casts in the saddle. */
static inline int osk_mount_can_cast_magic(const OskMountState *m) { return !m || !m->active; }
static inline int osk_mount_in_saddle(const OskMountState *m) { return m && m->active && m->phase == OSK_MOUNT_RIDES; }

/* Optional OSKV save chunk 'MNTS': the horse being ridden (which one is the player's own: the quest state has it) */
#define OSK_SAVE_CHUNK_MOUNT OSK_FOURCC('M', 'N', 'T', 'S')
#define OSK_MOUNT_SAVE_VERSION 2u
typedef struct OskMountSave {
    u32 version;
    u32 unused[5];
    /* v2 (a v1 chunk ends above) */
    u32 ridden_ref;                 /* 0 = on foot */
    f32 ridden_pos[3], ridden_heading;
    f32 stamina, max_stamina;
    u32 stamina_exhausted;
} OskMountSave;
#define OSK_MOUNT_SAVE_V1 ((u32)offsetof(OskMountSave, ridden_ref))
void osk_mount_save_fill(const OskMountState *m, OskMountSave *out);
int osk_mount_save_apply(OskMountState *m, const void *chunk, u32 size);
/* After osk_mount_save_apply: the horse the save was made on (0 = on foot). The player is on foot until the caller has
 * that horse in the world and calls osk_mount_resume: in the saddle again where it stood, with the stamina it had (0 and no
 * more offer when the player is not there any more). Getting on any horse, or a fast travel, ends the offer. A save made
 * before that still says the player rides. */
static inline u32 osk_mount_pending(const OskMountState *m) { return m && !m->active ? m->resume_ref : 0u; }
int osk_mount_resume(OskMountState *m, const f32 player_pos[3]);

/* ============================================================================
 * 2. FURNITURE SITTING (CHAIRS, BENCHES, THRONES, BEDS)
 * ============================================================================ */

typedef enum OskFurnKind {
    OSK_SIT_FURN_NONE = 0,
    OSK_SIT_FURN_CHAIR = 1,
    OSK_SIT_FURN_BENCH = 2,
    OSK_SIT_FURN_THRONE = 3,
    OSK_SIT_FURN_BED = 4
} OskFurnKind;

typedef struct OskSitState {
    u8 active;
    u8 kind;            /* OskFurnKind */
    u8 settled;         /* 1 = sit-down blend finished; move stick now exits */
    u8 has_entry_pos;
    u32 furn_ref;
    f32 seat_pos[3];    /* locked player feet/seat anchor */
    f32 entry_pos[3];   /* stand-up return position */
    f32 seat_yaw;       /* furniture facing yaw (radians, 0 = +Y cw) */
    f32 look_yaw_offset;/* free-look camera yaw relative to seat_yaw */
    f32 look_pitch;     /* free-look camera pitch (radians) */
    f32 enter_t;        /* elapsed blend time since sitting */
    u32 rev;
} OskSitState;

void osk_sit_init(OskSitState *s);
/* Enters furniture at `seat_pos` / `seat_yaw`. Locks player feet to `seat_pos` and unlocks free-look camera. */
int osk_sit_enter(OskSitState *s, u32 furn_ref, const f32 seat_pos[3], f32 seat_yaw, OskFurnKind kind);
/* Optional: record pre-sit standing position so exiting restores the exact spot the player stood at. */
void osk_sit_set_entry_pos(OskSitState *s, const f32 player_pos[3]);
/* Updates free-look camera and checks move/jump/cancel exit triggers. Writes locked feet pos (or stand pos on exit)
 * to `out_player_pos` (optional). Returns 1 while still seated, 0 if exited / inactive. */
int osk_sit_update(OskSitState *s, f32 look_dyaw, f32 look_dpitch, f32 move_mag, int jump_or_cancel, f32 dt,
                   f32 out_player_pos[3]);
/* Immediately exits furniture, writing standing feet position to `out_stand_pos` (optional). Returns 1 if was seated. */
int osk_sit_exit(OskSitState *s, f32 out_stand_pos[3]);
/* Returns world-space free-look camera yaw (seat_yaw + look_yaw_offset). */
static inline f32 osk_sit_camera_yaw(const OskSitState *s) { return s ? s->seat_yaw + s->look_yaw_offset : 0.f; }

/* ============================================================================
 * 3. HOLD-ACTIVATE OBJECT GRAB / CARRY & TELEKINESIS
 * ============================================================================ */

#define OSK_GRAB_HAND_HOLD_DIST       110.0f  /* ~1.57 m in front of player eyes */
#define OSK_GRAB_HAND_MAX_MASS        35.0f   /* kg; heavier clutter cannot be lifted by hand */
#define OSK_GRAB_HAND_BREAK_DIST      320.0f  /* auto-drop if pulled/stuck far from target */
#define OSK_GRAB_HAND_MAX_SPEED       750.0f
#define OSK_GRAB_TK_HOLD_DIST         220.0f  /* Telekinesis default hold distance */
#define OSK_GRAB_TK_MAX_MASS          150.0f
#define OSK_GRAB_TK_BREAK_DIST        1500.0f
#define OSK_GRAB_TK_MAX_SPEED         1800.0f
#define OSK_GRAB_TK_THROW_SPEED       1400.0f

typedef enum OskGrabMode {
    OSK_GRAB_MODE_NONE = 0,
    OSK_GRAB_MODE_HAND = 1,        /* Hold-Activate short-range carry */
    OSK_GRAB_MODE_TELEKINESIS = 2  /* Long-range Telekinesis spell */
} OskGrabMode;

typedef struct OskGrabState {
    u8 active;
    u8 mode;            /* OskGrabMode */
    u8 is_ragdoll;      /* 1 = dragging a ragdoll limb */
    s8 ragdoll_body_idx;/* dragged ragdoll body index (-1 if rigid body) */
    u32 ref_id;         /* grabbed world object RefID (or actor RefID for ragdoll) */
    f32 mass;
    f32 hold_dist;
    f32 break_dist;
    f32 max_speed;
    f32 spring_omega;   /* critically damped natural frequency (rad/s) */
    f32 obj_pos[3];
    f32 obj_vel[3];
    f32 obj_ang_vel[3]; /* off-center torque angular velocity (rad/s) */
    f32 grab_offset[3]; /* off-center grab lever arm from body COM */
    f32 target_pos[3];
    f32 last_fwd[3];
    u32 rev;
} OskGrabState;

void osk_grab_init(OskGrabState *g);
/* Hold-Activate short-range grab. Returns 1 on success, 0 if invalid or heavier than OSK_GRAB_HAND_MAX_MASS. */
int osk_grab_start(OskGrabState *g, u32 ref_id, const f32 pos[3], f32 mass);
/* Off-center grab at `grab_point` on a body whose center of mass is `body_com` (produces realistic swing torque!). */
int osk_grab_start_at(OskGrabState *g, u32 ref_id, const f32 body_com[3], const f32 grab_point[3], f32 mass);
/* Ragdoll-limb drag grab on actor `actor_ref`, ragdoll body `body_idx` at `limb_pos`. */
int osk_grab_start_ragdoll(OskGrabState *g, u32 actor_ref, int body_idx, const f32 limb_pos[3], f32 mass);
/* Long-range Telekinesis grab (`hold_dist <= 0` uses OSK_GRAB_TK_HOLD_DIST). Returns 1 on success. */
int osk_grab_start_telekinesis(OskGrabState *g, u32 ref_id, const f32 pos[3], f32 mass, f32 hold_dist);
/* Optional: sync current physics body position & velocity before calling osk_grab_update(). */
void osk_grab_sync_body(OskGrabState *g, const f32 pos[3], const f32 vel[3]);
/* Advances the critically-damped spring-damper carry controller by `dt` seconds.
 * Writes desired object velocity to `out_vel` (optional) and advances internal obj_pos/obj_vel.
 * Returns 1 while held, 0 if inactive or auto-released by exceeding break_dist. */
int osk_grab_update(OskGrabState *g, const f32 eye[3], const f32 fwd[3], f32 dt, f32 out_vel[3]);
/* Extended grab update that also outputs off-center torque angular velocity `out_ang_vel` (rad/s). */
int osk_grab_update_ex(OskGrabState *g, const f32 eye[3], const f32 fwd[3], f32 dt, f32 out_vel[3], f32 out_ang_vel[3]);
/* Releases the grabbed object. If `throw_speed > 0`, launches along the last look direction (`last_fwd`) at
 * `throw_speed` (Telekinesis throw); if `throw_speed <= 0`, drops gently with current damped velocity.
 * Writes release velocity to `out_vel` (optional). Returns released RefID (0 if nothing was held). */
u32 osk_grab_release(OskGrabState *g, f32 throw_speed, f32 out_vel[3]);

/* ============================================================================
 * 4. DRAGON RIDING (BEND WILL FLIGHT / ORBIT / TARGET / LAND / FAST-TRAVEL)
 *    Grounded in exe_defaults.json:
 *      fDragonLandingForPlayerSearchDist = 3000.0
 *      fDragonLandingForPlayerNavMeshSize = 250.0
 *      fFlyingMountLandingRequestTimer = 3.0
 * ============================================================================ */
#define OSK_DRIDE_LAND_SEARCH_DIST 3000.0f
#define OSK_DRIDE_LAND_NAVMESH_MIN 250.0f
#define OSK_DRIDE_LAND_REQ_TIMER   3.0f
#define OSK_DRIDE_ORBIT_RADIUS     1400.0f
#define OSK_DRIDE_ORBIT_ALT        900.0f

typedef enum OskDragonRidePhase {
    OSK_DRIDE_NONE = 0,
    OSK_DRIDE_MOUNTING = 1,
    OSK_DRIDE_TAKEOFF = 2,
    OSK_DRIDE_ORBIT = 3,
    OSK_DRIDE_ATTACK_TARGET = 4,
    OSK_DRIDE_LANDING = 5,
    OSK_DRIDE_FAST_TRAVEL = 6
} OskDragonRidePhase;

typedef struct OskDragonRideState {
    u8 active;
    u8 phase;            /* OskDragonRidePhase */
    u8 attack_ordered;
    u8 land_requested;
    u32 dragon_ref;
    u32 target_ref;
    f32 pos[3];
    f32 orbit_center[3];
    f32 target_pos[3];
    f32 land_pos[3];
    f32 heading;
    f32 orbit_angle;
    f32 phase_t;
    f32 land_req_timer;  /* counts down from fFlyingMountLandingRequestTimer (3.0 s) */
    u32 rev;
} OskDragonRideState;

void osk_dragon_ride_init(OskDragonRideState *d);
int osk_dragon_ride_mount(OskDragonRideState *d, u32 dragon_ref, const f32 pos[3], f32 heading);
void osk_dragon_ride_lock_target(OskDragonRideState *d, u32 target_ref, const f32 target_pos[3]);
int osk_dragon_ride_command_attack(OskDragonRideState *d);
/* Requests landing at `land_pos` with walkable navmesh area `nav_area` (requires nav_area >= 250 and dist <= 3000). */
int osk_dragon_ride_request_land(OskDragonRideState *d, const f32 land_pos[3], f32 nav_area);
int osk_dragon_ride_fast_travel(OskDragonRideState *d, const f32 dest_pos[3], f32 dest_heading);
void osk_dragon_ride_update(OskDragonRideState *d, f32 dt, f32 out_rider_pos[3]);
int osk_dragon_ride_dismount(OskDragonRideState *d, f32 out_pos[3]);

#ifdef __cplusplus
}
#endif

#endif
