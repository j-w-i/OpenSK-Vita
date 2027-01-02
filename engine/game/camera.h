/* First/third person and free-fly cameras.
 * World: Z up. yaw 0 looks +Y, positive turns towards +X (Skyrim heading); pitch > 0 looks up.
 * Matrices are row-major acting on column vectors. View space is right-handed, looking down -Z.
 * Clip depth defaults to -w..w (GXM default viewport z = 0.5*ndc + 0.5); set depth_zero_to_one for 0..w.
 * Depth precision assumes a 24-bit or float depth buffer (z_near 15, z_far 131072). */
#ifndef OSK_GAME_CAMERA_H
#define OSK_GAME_CAMERA_H

#include "common/draw.h"
#include "game/player.h"

typedef enum OskCameraMode {
    OSK_CAMERA_FIRST = 0,
    OSK_CAMERA_THIRD,
    OSK_CAMERA_FREE
} OskCameraMode;

/* Camera shake: an offset of the drawn view alone. yaw / pitch / pos never move, so aim, heading, the cutscene and
 * ride cameras (which set the angles themselves) and saves are not touched by it. */
#define OSK_CAMERA_SHAKES 4
typedef struct OskCameraShake {
    struct { f32 strength, t, len; } s[OSK_CAMERA_SHAKES]; /* t: seconds left */
    f32 clock;             /* runs while something shakes */
    f32 pitch, yaw, roll;  /* this frame's offset, radians */
} OskCameraShake;

typedef struct OskCamera {
    const OskGameSettings *settings;
    OskCameraMode mode;
    f32 yaw, pitch;
    f32 roll;          /* head on its side: > 0 leans to the right */
    f32 pos[3];        /* result of the last update; the free camera's state */
    f32 zoom;          /* wanted third-person distance */
    f32 distance;      /* current third-person distance (pulled in by collision) */
    f32 smooth_z;      /* smoothed feet height */
    f32 smooth_at[3];  /* the feet then */
    u8 has_smooth;
    u8 depth_zero_to_one;
    u8 vanity_active;      /* 1 while idle vanity orbit camera is active */
    u8 vanity_saved_mode;  /* OskCameraMode saved before entering vanity orbit */
    f32 fov_mult;          /* FOV multiplier (0 => 1.0; e.g. Eagle Eye zoom 0.55) */
    f32 idle_t;            /* seconds elapsed without player input */
    f32 vanity_yaw;        /* orbit yaw offset (radians) while vanity_active != 0 */
    /* Close-proximity 3rd-person player actor fade (Skyrim fActorFadeOutLimit / fCameraCasterFadeSittingRadius) */
    f32 actor_fade;        /* 0..1 visibility (1.0 = opaque, 0.0 = hidden when pulled close to head) */
    u8 sitting;            /* 1 when player is sitting/mounted (uses 45 u fade radius instead of 30 u) */
    /* View button in third person: a tap changes to first person when let go, held with the right stick it zooms */
    u8 view_held;          /* 0 no, 1 armed (letting go changes the view), 2 used up (it already did something) */
    u8 combat;             /* set by the game: a weapon is out, so the view goes behind him and farther back */
    u8 cam_pad;
    f32 view_hold_t;       /* seconds held */
    f32 orbit;             /* turned round him with the view button held; his own direction stays, and the view goes back to it */
    f32 over[3];           /* right, forward, up of the third-person view now: goes from over the shoulder to the fighting place */
    u8 has_over;
    OskCameraShake shake;
    /* The first-person clips turn and move the head (Camera1st: a swing, a weapon being drawn): osk_camera_set_head */
    f32 head_look[3];      /* pitch, yaw, roll beside this camera's */
    f32 head_pos[3];       /* world units */
} OskCamera;

/* For this frame's view alone, never where he aims: rot = the camera bone's axes (3x3, row-major, columns right, forward, up;
 * NULL: level), off = how far it is from where it stands (right, forward, up). First person only. */
void osk_camera_set_head(OskCamera *c, const f32 rot[9], const f32 off[3]);
void osk_camera_init(OskCamera *c, const OskGameSettings *s, f32 yaw);
/* Right-stick look + zoom + view toggle. Call before osk_player_update and copy c->yaw into
 * player->view_yaw (not while in free mode). In third person the view button held with the right stick up / down moves
 * the camera nearer / farther, left / right round him; a tap goes back to first person. */
void osk_camera_look(OskCamera *c, const OskInput *input, f32 dt);
/* Advances idle timer and enters/exits Skyrim LE vanity orbit camera mode. */
void osk_camera_vanity_tick(OskCamera *c, const OskInput *input, f32 dt);
/* Cancel idle timer / vanity orbit (cutscenes, dialogue, race menu, free-cam overrides). */
void osk_camera_vanity_reset(OskCamera *c, int restore_mode);
/* Place the camera relative to the player. world may be NULL (no collision). */
void osk_camera_update(OskCamera *c, const OskPlayer *player, const OskCollisionWorld *w, f32 dt);
/* ... on horseback, in third person (INI fOverShoulderHorse...): `dist` behind `pivot`, `side` and `up` of it. */
void osk_camera_ride(OskCamera *c, const f32 pivot[3], f32 side, f32 up, f32 dist, const OskCollisionWorld *world, f32 dt);
/* Free-fly debug camera movement (mode == OSK_CAMERA_FREE). */
void osk_camera_free_move(OskCamera *c, const OskInput *input, f32 dt);

/* The view button is taken away while it may be down (controls locked by a script): letting go does nothing then. */
static inline void osk_camera_view_cancel(OskCamera *c) { c->view_held = c->view_held ? 2 : 0; }

/* Shakes the view: strength 0..1 (1 = about 1.3 degrees), fading out over `seconds`. Several at once do not add up: the
 * strongest at the moment is what shows. */
void osk_camera_shake_add(OskCamera *c, f32 strength, f32 seconds);
/* ... by something at `at`: full strength there, less with the distance from the camera, none from `radius` on. */
void osk_camera_shake_at(OskCamera *c, const f32 at[3], f32 radius, f32 strength, f32 seconds);
/* A blow against the player: damage as a fraction of full health. 0 for one too light to be felt, up to 0.8. */
f32 osk_camera_hit_strength(f32 damage_frac, int heavy, int stagger, int blocked);
/* Once a frame. extra (may be NULL): pitch, yaw, roll of a sway made elsewhere (concussion). dt 0 holds it still. */
void osk_camera_shake_update(OskCamera *c, f32 dt, const f32 extra[3]);
void osk_camera_shake_stop(OskCamera *c);

void osk_camera_basis(const OskCamera *c, f32 forward[3], f32 right[3], f32 up[3]);
/* Fills view, proj, view_proj, cam_pos, fov_y, z_near, z_far. Lighting/fog fields are untouched. */
void osk_camera_frame_view(const OskCamera *c, OskFrameView *view);
/* What the player is looking at, within activate_length of the eye. Returns 1 on hit. */
int osk_camera_activate_ray(const OskCamera *c, const OskPlayer *p, const OskCollisionWorld *w, OskRayHit *hit);

#endif
