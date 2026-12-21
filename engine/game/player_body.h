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
    OSK_BODY_ACT_COUNT
} OskBodyAction;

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

typedef struct OskBodyFrame {
    f32 pos[3];              /* feet (render-interpolated) */
    f32 heading;             /* body facing, radians (0 = +Y, clockwise) */
    f32 speed;               /* horizontal ground speed, units/s */
    u8 grounded, jumped, sprinting, first_person;
    u8 weapon_drawn, hidden, sneaking, pad; /* sneaking: crouched (3rd-person sneak clips) */
    f32 eye[3];              /* camera eye (first person arms) */
    f32 yaw, pitch;          /* camera angles (first person arms) */
    u32 action;              /* OskBodyAction */
    f32 action_t;            /* seconds since the action started (3rd-person clip time) */
    f32 actor_fade_out;      /* additive: 0.0 = opaque (default), 1.0 = fully faded (1.0 - OskCamera.actor_fade) */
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
void osk_body_update(const OskBodyFrame *f, f32 dt);
/* The capsules of the player's body as last drawn, from outside (0 in first person). */
u32 osk_body_shadows(OskShadowCap *out, u32 max);
u32 osk_body_build_draws(const OskFrameView *view, OskDrawList *out);
const OskBodyStats *osk_body_stats(void);

/* I1: equipment visuals. 3rd person: skinned meshes (worn armour + body parts for uncovered slots + head), 1st
 * person: arms; weapon / shield static meshes (key 0 = none). Pieces already loaded are kept; others are released and
 * the new ones loaded synchronously (menus / load time). Missing meshes are skipped (logged). */
typedef struct OskBodyEquip {
    u64 meshes_3rd[16];
    u32 count_3rd;
    u64 meshes_1st[16];
    u32 count_1st;
    u64 weapon_key, shield_key;
    u32 weapon_anim;         /* WEAP animation type (0 = none) */
    u64 quiver_key, arrow_key; /* the arrows on the back, and the one on the string */
    u64 skeletons_3rd[3];    /* issue 4: skeleton .hkx path keys for the 3rd-person body, the first the clips can play on
                                wins (beast races: the tail bones); none / 0 = the clips' own human skeleton */
} OskBodyEquip;
void osk_body_set_equipment(const OskBodyEquip *e);
/* T-CHARGEN: `key` (a mesh registered with osk_res_mesh_from_memory, e.g. a morphed head) takes its skin palette and
 * bone binding from the pak mesh `src_key` it was built from. src_key 0 removes the alias. Up to 32 aliases. */
void osk_body_alias_mesh(u64 key, u64 src_key);
void osk_body_set_skin(const u8 rgba[4]); /* the colour of the player's skin (OskDrawItem.actor_tint) */
/* Set 3rd-person close-camera visibility (0.0 = hidden, 1.0 = opaque; default 1.0). */
void osk_body_set_actor_fade(f32 visibility);
/* The light of effect shaders on the player (third person; NULL = none) and how much of the body they ate (0 .. 255). */
void osk_body_set_film(const u8 rgb[3], u8 less);

/* Action timing (3rd-person clips; fallbacks when a clip is missing). duration 0 = no clip. */
f32 osk_body_action_duration(u32 action);
/* "HitFrame" event time of an attack clip (behaviour trigger), else 40% of its duration. */
f32 osk_body_action_hit_time(u32 action);
/* What the action's clip says happens between two times in it ("weaponSwing", "SoundPlay...."). */
u32 osk_body_action_events(u32 action, f32 t0, f32 t1, OskAnimEventFn fn, void *user);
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
    u8 dual;                   /* 1 = synchronized dual cast across both hands */
    u8 pad;
    f32 t;                     /* seconds in current state */
    f32 duration;              /* charge time (for CHARGING) or 0 */
} OskBodyMagicHand;

void osk_body_set_magic_hands(int left, int right);
void osk_body_set_magic_state(const OskBodyMagicHand hands[2]);
/* issue #4: the player's weapon struck flesh: its weapon-blood submeshes draw from now, fading (game/scabbard.h
 * osk_weapon_blood_alpha); a weapon change cleans it. */
void osk_body_weapon_blood(void);
/* World position of hand 0 = left (NPC L MagicNode [LMag] for spells, else SHIELD) / 1 = right (NPC R MagicNode [RMag]
 * for spells, else WEAPON) of the rig drawn last update. Returns 0 when unavailable. */
int osk_body_hand_pos(int hand, f32 out[3]);
/* Full 3x4 world transform of hand 0 / 1 (LMag/RMag for spells, else SHIELD/WEAPON). Returns 0 when unavailable. */
int osk_body_hand_xform(int hand, f32 out[12]);
/* osk-sim OSK_BODY_TRACE: a "bodytrace" log line a frame (magic clip, time, blend and magic nodes of each hand). */
void osk_body_trace(int on);

#ifdef __cplusplus
}
#endif

#endif
