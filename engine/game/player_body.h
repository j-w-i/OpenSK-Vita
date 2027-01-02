/* Player character body (Agent G1): third-person skinned character (Nord male in iron armour by default) and
 * first-person arms, animated from anims.osk / player_anims.osk, with the equipped weapon and shield drawn rigidly on
 * the WEAPON / SHIELD (or sheathed WeaponSword) bones.
 *
 * Data: skeletons + clips by Skyrim path (anims.osk: 3rd person; player_anims.osk: 1st-person set, built from
 * tools/oskc/lists/player_anims_1st.txt), skinned meshes from actors_npc.osk / player_skin.osk
 * (tools/oskc/lists/player_meshes.txt), weapon/shield static meshes from actors_static.osk. Everything is loaded
 * synchronously at init (load time); GPU meshes go through the residency manager. Missing pieces only disable that
 * piece (the module logs once and keeps running).
 *
 * Frame: osk_body_update(&frame, dt) after the player/camera update, osk_body_build_draws() after the world draws.
 * Animation: locomotion (idle / walk / run / sprint, phase-synchronised, blended by ground speed; sneak idle / walk / run
 * while crouched; jump / fall / land)
 * on the whole body, actions (attack, power attack, block, stagger, equip) on the upper body (bones under
 * "NPC Spine [Spn0]"), death on the whole body. Combat timing (osk_body_action_*) comes from the 3rd-person clips so
 * gameplay does not depend on the camera mode. */
#ifndef OSK_GAME_PLAYER_BODY_H
#define OSK_GAME_PLAYER_BODY_H

#include "anim/shadow_rig.h"
#include "common/draw.h"
#include "game/ragdoll.h"
#include "game/ride.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OskBodyAction {
    OSK_BODY_ACT_NONE = 0,
    OSK_BODY_ACT_ATTACK_R,   /* light attack, right swing */
    OSK_BODY_ACT_ATTACK_L,   /* light attack, left swing (alternates) */
    OSK_BODY_ACT_POWER,      /* standing power attack */
    OSK_BODY_ACT_BLOCK,      /* block idle (held) */
    OSK_BODY_ACT_BLOCK_HIT,  /* block impact */
    OSK_BODY_ACT_STAGGER,    /* hit reaction */
    OSK_BODY_ACT_EQUIP,      /* draw weapon */
    OSK_BODY_ACT_UNEQUIP,    /* sheathe */
    OSK_BODY_ACT_DEATH,      /* whole body, holds the last frame */
    OSK_BODY_ACT_BOW_DRAW,   /* the string is drawn */
    OSK_BODY_ACT_BOW_HOLD,   /* ... and held */
    OSK_BODY_ACT_BOW_LOOSE,  /* the arrow is let go */
    OSK_BODY_ACT_BASH_INTRO, /* the arm goes back (held) */
    OSK_BODY_ACT_BASH,       /* struck with the shield, the hilt or the bow */
    OSK_BODY_ACT_BASH_POWER,
    OSK_BODY_ACT_FALL,       /* knocked off his feet, whole body; lies until ... */
    OSK_BODY_ACT_GET_UP,
    OSK_BODY_ACT_RELOAD,     /* a crossbow is spanned anew */
    OSK_BODY_ACT_COUNT
} OskBodyAction;
#define osk_body_act_down(a) ((a) == OSK_BODY_ACT_FALL || (a) == OSK_BODY_ACT_GET_UP) /* he lies, or gets up */

/* What is fought with: each has its own clips (idle, walk, run, attacks, block, draw, put away). */
typedef enum OskBodyStance { OSK_STANCE_1H = 0, OSK_STANCE_FISTS, OSK_STANCE_GREATSWORD, OSK_STANCE_TWO_HANDED, OSK_STANCE_BOW, OSK_STANCE_COUNT } OskBodyStance;
static inline OskBodyStance osk_body_stance_of(u32 anim_type, int armed) { /* WEAP DNAM animation type */
    return !armed || !anim_type ? OSK_STANCE_FISTS : anim_type == 5 ? OSK_STANCE_GREATSWORD : anim_type == 6 ? OSK_STANCE_TWO_HANDED
           : anim_type == 7 || anim_type == 9 ? OSK_STANCE_BOW : OSK_STANCE_1H;
}

typedef struct OskBodyConfig {
    const char *data_root;   /* for mounting player_anims.osk / player_skin.osk / actors paks ("" = cwd) */
    const char *const *meshes_3rd; /* NULL-terminated skinned mesh paths (NULL = default Nord male, iron armour) */
    const char *const *meshes_1st; /* NULL = default (iron 1st-person cuirass + gauntlets) */
    const char *weapon_mesh; /* static NIF path (default meshes/weapons/iron/longsword.nif) */
    const char *shield_mesh; /* default meshes/armor/iron/shield.nif ("" = none) */
    int mount_paks;          /* 1 (default) */
} OskBodyConfig;

/* In the saddle (game/ride.h): the horse, where it is drawn, and its SaddleBone in its own space. */
typedef struct OskBodyRide {
    const OskRidePose *pose;
    f32 pos[3], heading;
    f32 saddle[12];
    int clip;   /* osk_body_clip: he sits in this one instead of a horse's (a dragon), 0 = none */
    u8 at_once; /* he is put there (a loaded game), he did not get on */
} OskBodyRide;

typedef struct OskBodyFrame {
    f32 pos[3];              /* feet (render-interpolated) */
    f32 heading;             /* body facing, radians (0 = +Y, clockwise) */
    f32 speed;               /* horizontal ground speed, units/s */
    u8 grounded, jumped, sprinting, first_person;
    u8 weapon_drawn, hidden, sneaking, swimming; /* sneaking: crouched (3rd-person sneak clips) */
    f32 eye[3];              /* camera eye (first person arms) */
    f32 yaw, pitch;          /* camera angles (first person arms) */
    u32 action;              /* OskBodyAction */
    f32 action_t;            /* seconds since the action started (3rd-person clip time) */
    u8 spanned;              /* a crossbow: a bolt lies in it */
    f32 move_dir;            /* the way it goes, from the way it faces: radians, clockwise */
    f32 actor_fade_out;      /* additive: 0.0 = opaque (default), 1.0 = fully faded (1.0 - OskCamera.actor_fade) */
    int clip;                /* osk_body_clip: the whole body plays this clip (he uses furniture), 0 = none */
    int clip1;               /* the same through his own eyes (a name with OSK_BODY_CLIP_1ST before it), at the same second; 0 = none */
    f32 clip_t, clip_w;      /* seconds into it, its share over standing and walking (0..1) */
    const struct OskBodyMix *mix; /* clips one over the other (he becomes a werewolf), NULL = none */
    const OskBodyRide *ride; /* he rides: NULL = on his feet */
    f32 scale;               /* how tall he is: his race's height (0 = 1) */
} OskBodyFrame;

typedef struct OskBodyStats {
    u32 ok3, ok1;            /* skeleton + idle loaded for 3rd / 1st person */
    u32 clips3, clips1;      /* clips loaded */
    u32 meshes, meshes_ready, meshes_failed;
    u32 draws, palette_bones;
    u32 update_us, build_us; /* last frame (HOST or target clock) */
} OskBodyStats;

void osk_body_default_config(OskBodyConfig *cfg);
OskResult osk_body_init(const OskBodyConfig *cfg);
void osk_body_shutdown(void);
/* How the first-person clips hold the head, for the view of the frame that is about to be drawn (osk_camera_set_head); the arms
 * of that frame are placed to it. 0: level, nothing plays. */
int osk_body_head(f32 rot[9], f32 off[3]);
void osk_body_update(const OskBodyFrame *f, f32 dt);
/* Clips of the whole third-person body that the game plays by name ("male/chair_frontexit", below
 * meshes/actors/character/animations). Read at once and kept (the last OSK_BODY_CLIPS asked for). 0 = not there. */
#define OSK_BODY_CLIPS 56
#define OSK_BODY_MIX 12
typedef struct OskBodyMix { u32 n; struct { int clip; f32 t, w; } l[OSK_BODY_MIX]; } OskBodyMix; /* w: its share over all before it */
int osk_body_clip(const char *name);
#define OSK_BODY_CLIP_1ST "1st/" /* before a name: that of the first person's arms */
int osk_body_clip_ask(const char *name); /* the same without waiting: 0 while it is being read (one at a time), -1 there is none */
f32 osk_body_clip_duration(int clip);
/* How far the clip has carried the body `t` seconds in, from where it began (x right, y forward, z up; yaw about +Z). */
void osk_body_clip_root(int clip, f32 t, f32 dpos[3], f32 *yaw);
void osk_body_clip_place(int clip, f32 place[4]); /* of a clip for two: where it has him in the space they share (x y z, yaw) */
/* A bone in the clip at `t`, as the body's root sees it (3x4). 0: no such bone, or the clip leaves it alone. */
int osk_body_clip_bone(int clip, const char *bone, f32 t, f32 out[12]);
u32 osk_body_clip_events(int clip, f32 t0, f32 t1, OskAnimEventFn fn, void *user); /* t1 at the end: with those at the very end */
void osk_body_set_props(const void *aobj); /* the 'AOBJ' table: what is held while a clip plays */
/* The capsules of the player's body as last drawn, from outside (0 in first person). */
u32 osk_body_shadows(OskShadowCap *out, u32 max);
u32 osk_body_build_draws(const OskFrameView *view, OskDrawList *out);
const OskBodyStats *osk_body_stats(void);

/* I1: equipment visuals. 3rd person: skinned meshes (worn armour + body parts for uncovered slots + head), 1st
 * person: arms; weapon / shield static meshes (key 0 = none). Pieces already loaded are kept; others are released and
 * the new ones loaded synchronously (menus / load time). Missing meshes are skipped (logged). */
typedef struct OskBodyEquip {
    u64 meshes_3rd[24];
    u32 count_3rd;
    u64 meshes_1st[24];
    u32 count_1st;
    u64 weapon_key, shield_key;
    u64 torch_key;           /* in the left hand, drawn or not */
    u32 weapon_anim;         /* WEAP animation type (0 = none) */
    u64 offhand_key;         /* a weapon or staff in the left hand, and its animation type */
    u32 offhand_anim;
    u64 weapon_art, offhand_art; /* what their enchantment puts on them in the hand (a bound sword's blade) */
    u64 quiver_key, arrow_key; /* the arrows on the back, and the one on the string */
    u64 skeletons_3rd[3];    /* issue 4: skeleton .hkx path keys for the 3rd-person body, the first the clips can play on
                                wins (beast races: the tail bones); none / 0 = the clips' own human skeleton */
} OskBodyEquip;
void osk_body_set_equipment(const OskBodyEquip *e);
/* What the next OSK_BODY_ACT_EQUIP takes out: hands (bit 0 left, 1 right) = only what has changed in them, the hands being up
 * already; 0 = everything. bound: a spell conjures the weapon into the hand. Its times and clips go by that. */
void osk_body_set_swap(u32 hands, int bound);
/* How many arrows are left, the one on the string included: the quiver shows no more than that. */
void osk_body_set_arrows(u32 n);
/* The effect shaders the player wears this frame (common/draw.h OskMembrane): `kind` = OSK_LAYER_*. */
void osk_body_set_layers(int kind, const OskMembrane *const *look, u32 n);
/* T-CHARGEN: `key` (a mesh registered with osk_res_mesh_from_memory, e.g. a morphed head) takes its skin palette and
 * bone binding from the pak mesh `src_key` it was built from. src_key 0 removes the alias. Up to 64 aliases. */
void osk_body_alias_mesh(u64 key, u64 src_key);
void osk_body_set_skin(const u8 rgba[4]); /* the colour of the player's skin (OskDrawItem.actor_tint) */
/* Set 3rd-person close-camera visibility (0.0 = hidden, 1.0 = opaque; default 1.0). */
void osk_body_set_actor_fade(f32 visibility);
OskGpuMesh osk_body_mesh(const char *path); /* a skinned thing he has on in third person, by its model (its material's clock); 0 = no */
void osk_body_set_unseen(int on); /* invisible: neither drawn nor shadowed */

/* In the saddle the actions' clips and their times are others (from the moment `on` is told, before the action starts); left: a blow
 * goes to the horse's left. */
void osk_body_set_riding(int on, int left);
int osk_body_ride_load(int armed); /* reads the next of the rider's clips; 1 once they are all there */

/* Action timing (3rd-person clips; fallbacks when a clip is missing). duration 0 = no clip. */
f32 osk_body_action_duration(u32 action);
/* What kind of blow OSK_BODY_ACT_ATTACK_R / _L / _POWER is from now on: which clip it plays (set before the blow begins). */
typedef struct OskBodyBlow {
    u8 power;    /* OskPowerAttackDir, but which weapon strikes is below: 0 none, 1 on the spot, 2 forward, 3 sideways, 4 back, 5 out of a sprint */
    s8 side;     /* sideways: -1 left, 1 right */
    u8 left;     /* the left hand's */
    u8 both;     /* both hands' at once */
    u8 daggers;  /* a dagger in each */
    u8 thrust;   /* the left hand has a sword or a dagger: on the spot it stabs */
    u8 sneaking, sprint;
    u8 casting;               /* the left hand is casting as it begins (osk_body_set_blow fills it in) */
} OskBodyBlow;
void osk_body_set_blow(const OskBodyBlow *b);
/* When the blows of the action land (HitFrame), up to `max` of them; how far its clip carries the body from t0 to t1 (right, forward). */
u32 osk_body_action_hits(u32 action, f32 *t, u32 max);
/* From when on in a swing a press for the next one is taken: t[0] weaponSwing, t[1] preHitFrame (the other fist's). */
void osk_body_action_heard(u32 action, f32 t[2]);
int osk_body_action_move(u32 action, f32 t0, f32 t1, f32 out[2]);
/* "HitFrame" event time of an attack clip (behaviour trigger), else 40% of its duration; of taking out and putting away: when
 * the hand has the weapon, or has it no more; of BASH_INTRO: from when it may strike. */
f32 osk_body_action_hit_time(u32 action);
/* From when on the next attack may follow this one: its clip's "AttackWinStart", else where the attack is over. */
f32 osk_body_action_next_time(u32 action);
/* What the action's clip says happens between two times in it ("weaponSwing", "SoundPlay...."). */
u32 osk_body_action_events(u32 action, f32 t0, f32 t1, OskAnimEventFn fn, void *user);
/* The sound the strokes made in the last osk_body_update (a SNDR's name), NULL none. */
const char *osk_body_swim_sound(void);
/* World-space blade (hilt, tip) of the drawn weapon in the last 3rd-person pose (computed even in first person).
 * Returns 0 when unavailable. */
int osk_body_blade(f32 hilt[3], f32 tip[3]);
/* M1 magic: a hand holding a spell hides the drawn weapon (right) / the shield (left) and drives per-hand magic poses. */
typedef enum OskBodyMagicState {
    OSK_BODY_MAG_NONE = 0,     /* no spell equipped in this hand */
    OSK_BODY_MAG_IDLE,         /* spell equipped and readied (open-palm idle) */
    OSK_BODY_MAG_CHARGING,     /* fire-and-forget charging */
    OSK_BODY_MAG_READY,        /* fire-and-forget charged and held ready */
    OSK_BODY_MAG_CASTING,      /* concentration casting (Flames / Healing / Ward) */
    OSK_BODY_MAG_RELEASE,      /* release recoil / follow-through */
} OskBodyMagicState;

typedef enum OskBodyMagicKind {
    OSK_BODY_MAG_AIMED_FF = 0, /* Firebolt, Ice Spike, Fury, Conjure Familiar, Contact FF */
    OSK_BODY_MAG_SELF_FF,      /* Fast Healing, Oakflesh, Candlelight */
    OSK_BODY_MAG_AIMED_CONC,   /* Flames, Sparks, Frostbite */
    OSK_BODY_MAG_SELF_CONC,    /* Healing */
    OSK_BODY_MAG_WARD,         /* Lesser / Steadfast / Greater Ward */
} OskBodyMagicKind;

typedef struct OskBodyMagicHand {
    u8 state;                  /* OskBodyMagicState */
    u8 kind;                   /* OskBodyMagicKind */
    u8 dual;                   /* 1 = synchronized dual cast across both hands, 2 = a spell for both hands (RitualSpell_*) */
    u8 pad;
    f32 t;                     /* seconds in current state */
    f32 duration;              /* charge time (for CHARGING) or 0 */
} OskBodyMagicHand;

void osk_body_set_magic_hands(int left, int right);
void osk_body_set_magic_state(const OskBodyMagicHand hands[2]);
void osk_body_magic_state(OskBodyMagicHand out[2]); /* what was set last; no spell there: state OSK_BODY_MAG_NONE */
/* Another body stands in for his (a beast form): fn says where its bones are, by name (hand -1) or as the hand spells leave from
 * (0 left, 1 right); returns 0 while that body is not to be seen, then his own answers as ever. */
void osk_body_stand_in(int (*fn)(u32 node, int hand, f32 out[12]));
/* issue #4: the player's weapon struck flesh: its weapon-blood submeshes draw from now, fading (game/scabbard.h
 * osk_weapon_blood_alpha); a weapon change cleans it. */
void osk_body_weapon_blood(void);
/* World position of hand 0 = left (NPC L MagicNode [LMag] for spells, else SHIELD) / 1 = right (NPC R MagicNode [RMag]
 * for spells, else WEAPON) of the rig drawn last update. Returns 0 when unavailable. */
int osk_body_hand_pos(int hand, f32 out[3]);
/* Where the nocked arrow is held (WEAPON bone of the rig drawn last update): it flies from there. 0 when unavailable. */
int osk_body_arrow_pos(f32 out[3]);
/* Full 3x4 world transform of hand 0 / 1 (LMag/RMag for spells, else SHIELD/WEAPON). Returns 0 when unavailable. */
int osk_body_hand_xform(int hand, f32 out[12]);
/* "MagicEffectsNode" of the rig drawn last update: where effects on the whole body are. Returns 0 when unavailable. */
int osk_body_effects_xform(f32 out[12]);
int osk_body_emit_point(u32 *rng, f32 pos[3], f32 out[3]); /* somewhere on it, and which way is out of it: 0 = it cannot be seen */
int osk_body_node_xform(u32 node, f32 out[12]); /* any bone (osk_anim_name_hash) of the body that was drawn last; 0 = none, or not there */
/* Where a bone of the third-person body is in the world (tests). 0 when it is not drawn. */
int osk_body_bone_pos(const char *bone, f32 out[3]);
/* The dead player's body goes limp (game/ragdoll.h) from the pose it is drawn in next; def NULL: it is moved by its clips again. */
u64 osk_body_skeleton(void); /* its pak key, 0: no body */
int osk_body_limp(const OskRagdollBody *def, u32 count, const OskRagdollMotion *mo);
void osk_body_limp_step(const OskCollisionWorld *col, f32 dt);
/* osk-sim OSK_BODY_TRACE: a "bodytrace" log line a frame (magic clip, time, blend and magic nodes of each hand). */
void osk_body_trace(int on);

#ifdef __cplusplus
}
#endif

#endif
