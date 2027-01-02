/* The player as a werewolf: what the body does (a few clips with their times and shares) and the blows it strikes.
 *
 * After actors/werewolfbeast/behaviors/werewolfbehavior.hkx, the player's own input (IDLE records under WerewolfBeast*) and
 * the attack data of RACE WerewolfBeastRace (000CDD84). No engine state in here: app_beast.inc.h feeds it and acts on what it
 * reports, engine/actor/actor_beast.inc.h plays the pose. */
#ifndef OSK_GAME_BEAST_H
#define OSK_GAME_BEAST_H

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OskBeastClip {
#define OSK_BEAST_CLIP(id, file, len) OSK_BEAST_##id,
#include "game/beast_clips.inc.h"
#undef OSK_BEAST_CLIP
    OSK_BEAST_CLIPS
} OskBeastClip;
extern const char *const osk_beast_clip_name[OSK_BEAST_CLIPS]; /* below actors/werewolfbeast/animations, without .hkx */
extern const f32 osk_beast_clip_len[OSK_BEAST_CLIPS];          /* seconds */
#define OSK_BEAST_LATE OSK_BEAST_KILL_MAUL /* from this clip on they are only read when wanted (osk_actors_beast_want) */

typedef enum OskBeastKind { OSK_BEAST_WEREWOLF = 0, OSK_BEAST_VLORD /* game/vlord.h */ } OskBeastKind;

#define OSK_BEAST_LAYERS 16
typedef struct OskBeastLayer { u8 clip, upper; f32 t, w; } OskBeastLayer;
/* The shares of the layers with upper = 0 add up to 1. One with upper = 1 goes over them, from the spine up, with its share. */
typedef struct OskBeastPose { u32 n; OskBeastLayer l[OSK_BEAST_LAYERS]; } OskBeastPose;
#define OSK_BEAST_UPPER_BONE 19 /* from this bone of the skeleton on; bone 4 by half */
#define OSK_BEAST_WAIST_BONE 4

typedef enum OskBeastState {
    OSK_BEAST_ST_STAND = 0, OSK_BEAST_ST_TURN, OSK_BEAST_ST_MOVE, OSK_BEAST_ST_SPRINT, OSK_BEAST_ST_JUMP, OSK_BEAST_ST_FALL, OSK_BEAST_ST_LAND,
    OSK_BEAST_ST_SWIM, OSK_BEAST_ST_ATTACK, OSK_BEAST_ST_STAGGER, OSK_BEAST_ST_HOWL, OSK_BEAST_ST_FEED,
    OSK_BEAST_ST_PAIR /* a clip for two, with whoever dies of it (osk_beast_pairs) */
} OskBeastState;

/* What the player's hands ask for. */
typedef enum OskBeastWish {
    OSK_BEAST_W_NONE = 0, OSK_BEAST_W_LEFT, OSK_BEAST_W_RIGHT, OSK_BEAST_W_BOTH, OSK_BEAST_W_LEFT_POWER, OSK_BEAST_W_RIGHT_POWER
} OskBeastWish;

/* RACE ATKD / ATKE */
typedef enum OskBeastAttack {
    OSK_BEAST_ATK_NONE = 0, OSK_BEAST_ATK_LEFT, OSK_BEAST_ATK_RIGHT, OSK_BEAST_ATK_LEFT_POWER, OSK_BEAST_ATK_RIGHT_POWER,
    OSK_BEAST_ATK_LEFT_RUN_POWER, OSK_BEAST_ATK_RIGHT_RUN_POWER, OSK_BEAST_ATK_BACKHAND, OSK_BEAST_ATK_LEFT_SPRINT,
    OSK_BEAST_ATK_RIGHT_SPRINT, OSK_BEAST_ATK_DUAL_SPRINT, OSK_BEAST_ATTACKS
} OskBeastAttack;
typedef struct OskBeastBlow {
    const char *event;
    f32 damage;       /* times the claws' */
    f32 strike;       /* half the angle it reaches, degrees */
    f32 stagger;
    f32 stamina;      /* times a power attack's price; 0: it costs nothing */
    u32 spell;        /* what it does to whoever is struck */
    u32 type;         /* the keyword of its kind */
    u8 power, knocks; /* knocks: it throws people over */
} OskBeastBlow;
const OskBeastBlow *osk_beast_blow(u32 attack);

typedef struct OskBeastIn {
    f32 vel[2];       /* to the right and ahead, units/s */
    f32 vz;           /* up */
    f32 turn;         /* radians/s, clockwise */
    u8 grounded, jumped, swim, sprint;
    u8 ready;         /* the claws are out */
    u8 wish;          /* OskBeastWish, for as long as it is asked */
    u8 stagger;       /* this frame: 1 a little, 2 more */
    u8 howl, feed;    /* this frame */
} OskBeastIn;

typedef struct OskBeast {
    u8 state, clip, attack, stops, loops, excited, dir4;
    u8 heard_n;
    f32 t;                  /* seconds in the state's clip */
    f32 rate;
    f32 phase, speed, turn, vel[2];
    f32 fade, fade_s;       /* 0..1 from `from` to the state's own pose, in so many seconds */
    f32 cool;
    f32 until;              /* OSK_BEAST_ST_PAIR: when the clip lets go */
    u32 rnd;
    OskBeastPose from, pose; /* pose: what osk_beast_step made */
} OskBeast;

/* What the clips say as they play. */
typedef enum OskBeastEventKind { OSK_BEAST_EV_SOUND = 1, OSK_BEAST_EV_FOOT, OSK_BEAST_EV_SWING, OSK_BEAST_EV_HIT, OSK_BEAST_EV_BITE, OSK_BEAST_EV_HOWL } OskBeastEventKind;
typedef void (*OskBeastEventFn)(void *user, u32 kind, const char *name); /* name: the sound's, or the foot's */

/* MOVT WerewolfBeast_Default_MT, WerewolfBeast_Sprint_MT */
#define OSK_BEAST_WALK 70.f
#define OSK_BEAST_RUN 400.f
#define OSK_BEAST_SPRINT_V 530.97f
#define OSK_BEAST_HOWL_CAST_S 0.733f /* BeginCastVoice after HowlRelease */

void osk_beast_begin(OskBeast *b, u32 seed);
void osk_beast_step(OskBeast *b, const OskBeastIn *in, f32 dt, OskBeastEventFn fn, void *user);
/* It plays a clip for two from now on, for `until` seconds (either form). */
void osk_beast_pairs(OskBeast *b, u32 clip, f32 until);
int osk_beast_loops(u32 clip);
/* Stands where it is while it does this; *ahead: what the clip carries it by, units/s. */
int osk_beast_rooted(const OskBeast *b, f32 *ahead);
/* It could strike so now. */
int osk_beast_can(const OskBeast *b, u32 wish);
/* From the two attack buttons to what they ask for, as the armed hands do (player_combat.c): a press strikes, held on for
 * power_s it is a power attack besides, both at once the backhand. Call it every frame. */
#define OSK_BEAST_CHORD_S 0.05f       /* fDualCastChordTime: so long the first button waits for the other */
#define OSK_BEAST_POWER_AGAIN_S 2.f   /* fSubsequentPowerAttackDelay */
typedef struct OskBeastHands { f32 held, wait_t; u32 n; u8 down, wait, hold; } OskBeastHands; /* 1 left, 2 right, 3 both */
u32 osk_beast_hands(OskBeastHands *h, int left, int right, f32 power_s, f32 dt);

#ifdef __cplusplus
}
#endif
#endif
