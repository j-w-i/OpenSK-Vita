/* Skyrim-like character controller, fixed 60 Hz substeps. Deterministic for a given build:
 * identical dt/input sequences produce bit-identical state. */
#ifndef OSK_GAME_PLAYER_H
#define OSK_GAME_PLAYER_H

#include "game/collision.h"
#include "game/game_input.h"
#include "game/settings.h"

#define OSK_PLAYER_STEP_HZ 60
#define OSK_PLAYER_STEP_DT (1.0f / OSK_PLAYER_STEP_HZ)
#define OSK_PLAYER_MAX_SUBSTEPS 8 /* longer frames slow the game down instead of spiralling */

typedef struct OskPlayer {
    const OskGameSettings *settings; /* owned by the app */
    f32 pos[3];       /* feet */
    f32 prev_pos[3];  /* previous substep, for render interpolation */
    f32 vel[3];
    f32 view_yaw;     /* heading that stick movement is relative to (set from the camera) */
    f32 heading;      /* body facing: radians, 0 = +Y, clockwise (Skyrim rz) */
    f32 height_scale; /* RACE height */
    f32 seat_eye[3];  /* the eyes from the feet (x right, y forward) while he sits; z 0: as he stands */
    f32 accumulator;
    f32 fall_peak_z;
    f32 last_fall_height; /* set on landing; fall damage input */
    u32 air_steps, stuck_steps;
    u32 pending_pressed;  /* button edges not yet consumed by a substep */
    u8 grounded, swimming, sneaking, sprinting;
    u8 jumped, landed;    /* events during the last osk_player_update */
    u8 wedged;            /* resting between steep faces; counts as grounded */
    u8 steep;             /* stands on a face too steep to walk up (grounded) */
    u8 steep_short;       /* ... and at rest: 1 = one so short that he could walk over it, 2 = not, 0 = not asked yet */
    /* Blocked-move cache: a ground move that made no progress (pushing into a prop) is not
     * recomputed while the position, move, capsule and collision world are unchanged. */
    u8 blk_valid, blk_age;
    u32 blk_rev;
    const OskCollisionWorld *blk_world;
    f32 blk_pos[3], blk_move[3], blk_out[3], blk_cap[2];
    /* T-QUEST6: Whirlwind Sprint: horizontal velocity forced for dash_t seconds (collision still slides / stops it) */
    f32 dash_v[2], dash_t;
    /* Issue #4: other characters' capsules (osk_player_set_blockers), valid for the next osk_player_update */
    const struct OskBlocker *blockers;
    u32 blocker_count;
    /* Extended Skyrim LE movement, swimming, survival & combat slowdown state (0 = safe defaults): */
    f32 climb_z, climb_t; /* out of the water over an edge: where his feet will stand, and the seconds he still has for it */
    f32 view_pitch;       /* radians (> 0 looks up; copied from camera for swimming/diving & 3D melee) */
    f32 water_depth;      /* water surface Z - feet Z (0 when dry) */
    f32 submersion;       /* water_depth / capsule height (0..1+; >= 0.7 negates fall damage) */
    f32 breath;           /* underwater breath remaining in seconds */
    f32 drown_damage;     /* drowning HP damage accumulated during the last osk_player_update */
    f32 move_mult;        /* actor value SpeedMult / 100 (0 => 1.0) */
    f32 equip_weight;     /* of all he wears and holds (0x476160), for movement slowdown: Conditioning and Unhindered take their armour off it */
    u8 overencumbered;    /* 1 = forced walk, no sprint, no fast travel */
    u8 dragging;          /* 1 = holds something heavy (a body): forced walk */
    u8 underwater;        /* 1 = eyes below water surface */
    u8 waterbreathing;    /* 1 = Argonian / Waterbreathing effect: no breath loss or drowning */
    u8 water_walk;        /* 1 = Waterwalking: the surface carries him */
    u8 blocking;          /* 1 = currently blocking */
    u8 attacking;         /* 1 = mid melee swing, 2 = a two-handed weapon's plain one */
    u8 driven;            /* the clip of a power attack carries him, not the stick ... */
    f32 drive[2];         /* ... to the right and forward, units a second */
    const OskMoveSpeeds *form; /* another body's speeds on land: [0] its own, [1] sprinting; NULL: his */
    u8 bow_drawn;         /* 1 = drawing/holding/loosing a bow */
    u8 perk_block_runner; /* Block Runner: OSK_MOVE_BLOCK_RUNNER */
    u8 perk_ranger;       /* Ranger: OSK_MOVE_BOW_RANGER */
    u8 holds;             /* OskMoveType of what is held ready: OSK_MOVE_1H, OSK_MOVE_MAGIC, else 0 */
    u8 perk_shield_charge;/* Shield Charge: allows sprinting while blocking with a shield */
    u8 lock_heading;      /* 1 = do not sync heading = view_yaw (e.g. vanity camera orbit) */
    u8 flung;             /* thrown (a shout, a giant's blow): keeps its way through the air until it is down; whoever throws it sets it */
    u8 falling;           /* 1 = off the ground without a jump and nothing within fUnsupportCastLength below */
    u8 free_look;         /* 1 = the view may swing round him while he stands (third person, weapon away): walking off turns him to it */
    u8 in_jump;           /* 1 while airborne from an explicit jump (not stepping off a ledge/steep slope) */
    /* Landing impact velocity and jump animation delay (additive; 0-init safe) */
    f32 last_land_vz;     /* vertical velocity (< 0) captured in set_grounded() before vel[2] is zeroed */
    f32 jump_cd;          /* fJumpAnimDelay countdown (seconds remaining while grounded before next jump) */
    /* Skyrim LE drowning (FUN_0059b080): once breath (OskGameSettings.breath_max, 20 s) runs out, fActorSwimBreathDamage
     * 0.08 x maximum health per second (TESV.exe 0x6c7d28). The app sets the player's maximum health here; 0 = unknown -> the flat
     * OskGameSettings.drown_dps fallback. */
    f32 health_max;
    /* Moving platforms (PAD07): what he stands on (owner of the collision instance, OSK_COL_OWNER_NONE on terrain or in
     * the air) and how far it moved since the last substep */
    u32 ground_owner;
    f32 ground_n[3];      /* the slope he stands on (grounded) */
    f32 sink, prev_sink;  /* how far below pos his feet are drawn: the round end of the capsule rests above a slope */
    f32 platform_delta[3];
    u8 weapon_drawn;      /* what he wears slows him more with a weapon in hand (osk_pcombat_sync_player) */
} OskPlayer;
OskMoveType osk_player_move_type(const OskPlayer *p); /* whose speeds he goes by now, the sprint aside */

#define OSK_SWIM_BREATH_BASE 20.0f  /* seconds of breath when the settings have none */

/* Issue #4: a character the player cannot walk through (an NPC's controller capsule: vertical, feet at pos). The
 * player's moves stop at it and slide round it; one that walks into the player pushes him aside, through the same
 * collision slide as any move, so never into a wall. */
typedef struct OskBlocker {
    f32 pos[3];
    f32 radius, height;
} OskBlocker;
/* The array is read during the following osk_player_update calls; n = 0 (or b = NULL) clears it. */
void osk_player_set_blockers(OskPlayer *p, const OskBlocker *b, u32 n);

void osk_player_init(OskPlayer *p, const OskGameSettings *s, const f32 pos[3], f32 heading);
/* Teleport (cell change, door): clears velocity and interpolation. */
void osk_player_place(OskPlayer *p, const f32 pos[3], f32 heading);
/* Caught between things: no step in any direction gets him anywhere (walk_cos = cosine of the steepest walkable slope). And out of
 * there: to the nearest spot he fits in, up to 72 units off, `toward` first (radians). 1 = he stands there. */
int osk_player_caught(const OskPlayer *p, const OskCollisionWorld *w, f32 walk_cos);
int osk_player_held(const OskPlayer *p, const OskCollisionWorld *w, f32 away);
/* Is there a way out of here? He is run eight ways and leapt eight, each for a second and a half, a few steps a call (on the Vita all of it
 * takes two seconds). 1 = one of them took him `far` from where he started, 0 = none did, -1 = not known yet. Start with it all zero. */
typedef struct OskWayOut { OskPlayer from, q; int way, step; } OskWayOut;
int osk_player_way_out(OskWayOut *o, const OskPlayer *p, const OskCollisionWorld *w, int steps, f32 far);
int osk_player_free(OskPlayer *p, const OskCollisionWorld *w, f32 toward, f32 walk_cos);
/* Advance by frame time dt. input may be NULL (no input). */
void osk_player_update(OskPlayer *p, const OskInput *input, f32 dt, const OskCollisionWorld *w);
/* What he stands on (ground_owner) moved by `delta` since the last call: an elevator, a bridge, a drawbridge. For one that
 * turns, the way of the point under his feet. Move its collision first, then call this, then osk_player_update: he goes
 * along through the world's collision before his own steps, without falling, landing or lagging behind what is drawn.
 * Nothing in the air, in water or while jumping. */
void osk_player_apply_platform_delta(OskPlayer *p, const f32 delta[3]);
/* Interpolated feet position for rendering. */
void osk_player_render_pos(const OskPlayer *p, f32 out[3]);
/* T-QUEST6: dash along `heading` (radians, 0 = +Y) at `speed` units/s for `seconds` (Whirlwind Sprint). */
void osk_player_dash(OskPlayer *p, f32 heading, f32 speed, f32 seconds);
void osk_player_set_height_scale(OskPlayer *p, f32 scale);
static inline int osk_player_can_fast_travel(const OskPlayer *p) { return p && !p->overencumbered; }
static inline int osk_player_can_combat(const OskPlayer *p) { return p && !p->swimming; }
f32 osk_player_eye_height(const OskPlayer *p);
OskCapsule osk_player_capsule(const OskPlayer *p);

#endif
