/* Player combat state (Agent G1): actor values + regen, sprint stamina drain, fall damage, weapon draw/sheathe,
 * light/power attacks (tap/hold), block, stagger, death. Pure game logic over engine/combat; hit detection against
 * actors is done by the caller during the swing window (osk_pcombat_swing_window) so this file has no actor/asset
 * dependency and is host-testable with synthetic input.
 *
 * Controls (OskGameSettings): btn_attack pressed = light attack at once (alternating right/left swings), held on for
 * power_hold_s = a power attack takes over from it (stamina cost per fStaminaAttackWeapon*); btn_block held = block (weapon
 * drawn; out of a swing as soon as that lets go);
 * btn_ready = draw / sheathe. Attacking with the weapon sheathed draws it first. */
#ifndef OSK_GAME_PLAYER_COMBAT_H
#define OSK_GAME_PLAYER_COMBAT_H

#include "game/bow_rig.h"
#include "combat/combat.h"
#include "game/perks.h"
#include "game/player.h"
#include "game/player_body.h"

/* Perks not in perks.h (Skyrim.esm) */
#define OSK_PERK_PARALYZING_STRIKE 0x0003AFA6u /* 1H, backwards (0x0003AF84 is Skullcrusher) */
#define OSK_PERK_WARMASTER         0x0003AFA7u /* 2H, backwards */
#define OSK_PERK_GREAT_CRIT_CHARGE 0x000CB407u /* 2H, sprinting */
#define OSK_PERK_HUNTERS_DISCIPLINE 0x00051B12u
#define OSK_AVOID_DEATH_HEAL 250.f /* SPEL 0x000A3F63 */
#define OSK_AVOID_DEATH_FRAC 0.10f

/* Crossbow: a bolt is nocked and the string held; attack fires at full power at once, then it is reloaded. */
typedef enum OskCrossbowState {
    OSK_XBOW_NONE = 0,   /* not in hand */
    OSK_XBOW_READY,      /* spanned: fires when attack is let go (held = aiming) */
    OSK_XBOW_AIMING,
    OSK_XBOW_FIRED,      /* empty, the shot still rings (released -> reload) */
    OSK_XBOW_RELOADING
} OskCrossbowState;
/* [DLC, UESP; Dawnguard.esm is not available to check] */
#define OSK_XBOW_ARMOR_PEN 0.50f    /* Dawnguard enhanced crossbows ignore half the armour */
#define OSK_XBOW_STAGGER_CHANCE 0.50f

/* Whose press an attack is (attack_held, attack_queued). */
enum { OSK_PRESS_RIGHT = 1, OSK_PRESS_LEFT = 2, OSK_PRESS_BOTH = 3, OSK_PRESS_POWER = 4 };

typedef struct OskPlayerCombat {
    OskActorValues av;
    OskDefense def;          /* worn armour + block state */
    OskHit weapon;           /* equipped weapon damage + skill */
    f32 weapon_weight, weapon_reach;  /* WEAP weight / reach (osk_pcombat_reach); bare hands: the race's reach, in units */
    f32 equip_weight;        /* total equipped weight (sprint drain) */
    f32 power_hold_s;        /* attack button hold time that triggers a power attack (fInitialPowerAttackDelay, 0.3 s) */
    u32 action;              /* OskBodyAction */
    f32 action_t;
    f32 action_len;          /* duration of the current action */
    f32 hit_t;               /* hit frame of the current attack */
    f32 next_t;              /* ... and from when on the next one may follow it */
    f32 heard_t[2];          /* ... and from when on a press for that one counts (weaponSwing); [1]: the other fist's (preHitFrame) */
    f32 speed_mult;          /* on top of the weapon's (Elemental Fury); 0 = 1 */
    u8 weapon_drawn, dead, swing_left;
    u8 attack_held;          /* whose button is held on, for the power attack: 1 right, 2 left, 3 both (OSK_PRESS_*) */
    u8 attack_queued /* the blow that follows: as attack_held, and OSK_PRESS_POWER: a power attack of both */, hit_resolved, in_combat;
    u8 ranged;               /* a bow is in hand */
    u8 two_handed;           /* a greatsword, battleaxe or warhammer is */
    u8 has_ammo;             /* ... and arrows for it */
    u8 let_go;               /* the attack button was let go while the string was drawn */
    u8 shot, no_ammo;        /* events, for the caller to take (and clear): an arrow is loosed; there is none to nock */
    f32 shot_power;          /* 0.35..1: how far the string was drawn */
    f32 speed;               /* of the weapon's attacks (1 = as the clips; 0 counts as 1) */
    f32 rate;                /* of the action under way: seconds of its clip a second */
    f32 hold_t;              /* ... and for how long */
    u32 power_n;             /* ... and how many power attacks that has asked for */
    u8 from_sprint;          /* the swing began out of a sprint */
    f32 combat_t;            /* seconds since the last combat event */
    f32 dead_t;
    f32 last_fall_damage;
    u8 immortal;            /* tgm, tim: nothing takes the last point of health */
    u8 spared;              /* in a finishing move: no blow reaches him */
    u32 hits_dealt, hits_taken, attacks;
    /* Extended Skyrim LE combat, archery, bash & death/reload state (0 = safe defaults): */
    f32 death_cam_s;         /* ragdoll / death camera duration before reload_requested (fPlayerDeathReloadTime 5 s, of the slowed time) */
    f32 zoom_amt;            /* 0..1: how much of OSK_BOW_ZOOM_FOV the zoom takes off the field of view */
    f32 time_scale;          /* 1.0 normal, 0.75 / 0.50 while Steady Hand slow-time is active */
    f32 eagle_stamina_dps;   /* stamina drain/s while holding Eagle Eye: osk_cperk_bow_zoom_drain (default 10) */
    u8 reload_requested;     /* 1 = death camera elapsed: the last save is loaded (osk_app_death_over) */
    u8 debug_auto_revive;    /* 0 = Skyrim LE death/reload; 1 = debug auto-revive after 6 s */
    u8 power_dir;            /* OskPowerAttackDir of current/last power attack */
    u8 bash_event;           /* event for caller (clear after handling): 1=bash, 2=power bash, 3=shield charge */
    u8 shield_charging;      /* 1 = sprinting while blocking with Shield Charge perk */
    u8 eagle_zoom;           /* 1 = Eagle Eye active */
    u8 zoom_spent;           /* it used up the stamina: not again before block is let go */
    u8 shot_power_shot;      /* 1 = arrow shot qualifies for Power Shot stagger */
    u8 shot_bullseye;        /* 1 = arrow shot qualifies for Bullseye paralyze check */
    u8 wearing_heavy_armor;  /* 1 = wearing Heavy Armor (for Cushioned fall perk) */
    /* Combat / Archery / Block perk hooks */
    u8 perk_eagle_eye;
    u8 perk_steady_hand;     /* 0, 1 (25% slow), 2 (50% slow) */
    u8 perk_quick_shot;      /* +30% bow draw speed */
    u8 perk_ranger;          /* full movement speed while drawing a bow */
    u8 perk_power_shot;      /* stagger on >= 50% draw arrows */
    u8 perk_bullseye;        /* 15% paralyze chance on arrows */
    u8 perk_power_bash;      /* hold attack while blocking for Power Bash */
    u8 perk_deadly_bash;     /* 5x shield bash damage */
    u8 perk_shield_charge;   /* sprint while blocking knocks down targets */
    u8 perk_cushioned;       /* halves fall damage when wearing Heavy Armor */
    u8 perk_power_stance;    /* Fighting Stance / Champion's Stance (-25% power attack stamina) */
    u8 perk_dual_flurry;     /* 0, 1 (+20% dual speed), 2 (+35% dual speed) */
    u8 perk_dual_savagery;   /* +50% dual power attack damage */
    u8 hostiles_engaged;     /* > 0 while hostile enemies remain engaged with the player */
    /* Dual-wielding state (es.offhand_weapon / es.dual_wield) */
    OskHit offhand_weapon;
    f32 offhand_weight, offhand_reach, offhand_speed;
    f32 offhand_hold_t;      /* since offhand_held went down */
    f32 power_stamina_mult;  /* per-attack stamina multiplier (0 => 1.0) */
    u8 dual_wield;           /* 1 = both right and left 1H weapons equipped */
    u8 offhand_swing;        /* 1 = active swing is from left hand (offhand_weapon) */
    u8 dual_power;           /* 1 = active power attack is a dual-wield power attack */
    u8 offhand_held;         /* with something in each hand: the press that waits for the other button (OSK_PRESS_*) */
    /* What the blow under way is */
    u8 fists;                /* nothing in either hand: the block button strikes with the left fist */
    u8 both;                 /* both weapons strike in the same moment (both buttons tapped) */
    s8 power_side;           /* of a power attack to the side: -1 left, 1 right */
    u8 daggers, thrust;      /* a dagger in each hand; the left weapon stabs (a sword or a dagger) */
    u8 perk_charge;          /* Critical Charge, Great Critical Charge: 1 = attacks out of a sprint with what the right hand has */
    u8 perk_charge_left;     /* ... with what the left hand has */
    u8 blow_n, blow_i, blow_paid; /* how many times it lands (a flurry: 3), which one is next, how many have cost their stamina */
    f32 blow_t[4];           /* when, seconds of the action */
    f32 blow_cost;           /* stamina of each */
    u8 swap;                 /* the hands (bit 0 left, 1 right) OSK_BODY_ACT_EQUIP fills anew while they are up, 0: it takes everything out */
    u8 driven;               /* the clip carries him ... */
    f32 drive[2];            /* ... to the right and forward, units a second */
    /* Crossbow (ranged + crossbow = 1). shot / shot_power / no_ammo are the same events as a bow's. */
    u8 crossbow;             /* the weapon in hand is a crossbow (WEAP animation type 12, or 9 in the engine's own count) */
    u8 xbow_state;           /* OskCrossbowState */
    u8 xbow_armor_pierce;    /* enhanced crossbow: bolts ignore 50% of armour */
    u8 xbow_manual_reload;   /* 1 = waits for the attack / ready button after a shot; 0 = reloads by itself */
    u8 shot_bolt;            /* the last shot was a bolt */
    u8 perk_avoid_death;
    u8 avoid_death_event;    /* Avoid Death fired (caller clears) */
    f32 xbow_t, reload_time; /* reload clock; seconds of a reload at weapon speed 1 (0 = OSK_XBOW_RELOAD_S) */
    f32 game_days;           /* GameDaysPassed, set by the app: Avoid Death works once a day */
    f32 avoid_death_next;    /* game day from which it works again */
    f32 left_speed_mult;     /* actor value LeftWeaponSpeedMult (0 = 1) */
    f32 bow_speed_bonus;     /* actor value BowSpeedBonus (0 = not given: by perk_steady_hand) */
    f32 bow_zoom;            /* osk_cperk_bow_zoom of the bow in hand (0 = Eagle Eye's 0.6) */
    f32 world_time;          /* the app's: how fast the clock runs that dt is of (0 = 1) */
    f32 bow_held_s;          /* how long the attack button has been held: what the shot's power goes by */
    u8 first_person;         /* the app's: whose release clip times the arrow */
    u8 shot_pending;         /* let go: the arrow leaves at the release clip's arrowRelease */
    u8 bash_pending;         /* bash_event to be, at the clip's HitFrame */
} OskPlayerCombat;

void osk_pcombat_init(OskPlayerCombat *pc);
/* Exact Skyrim LE bow draw power curve:
 *   t = draw_time - 0.8; if t <= 0 => 0.35; else maxSpan = (1.6667 - 0.8) / bow_speed;
 *   return t >= maxSpan ? 1.0 : 0.35 + 0.65 * (t / maxSpan). */
f32 osk_pcombat_bow_power(f32 draw_time, f32 bow_speed);
/* Builds an OskHit for a bash / power bash (caller clears pc->bash_event after resolving). */
OskHit osk_pcombat_make_bash_hit(const OskPlayerCombat *pc, int power_bash, const OskCombatGmst *g); /* g NULL: the defaults */
/* What the field of view (radians) is to be multiplied by for the zoom: the clip Bow_Zoom takes up to 50 degrees off it
 * through the bone "Camera Control". */
#define OSK_BOW_ZOOM_FOV (50.f * 3.14159265f / 180.f)
f32 osk_pcombat_zoom_fov(const OskPlayerCombat *pc, f32 fov);
/* Synchronizes combat movement flags (blocking, attacking, bow_drawn, perks) onto OskPlayer. */
void osk_pcombat_sync_player(const OskPlayerCombat *pc, OskPlayer *player);
/* Masks inputs the player controller must not see (sprint at 0 stamina, everything while dead/staggered). */
void osk_pcombat_filter_input(const OskPlayerCombat *pc, const OskGameSettings *s, OskInput *in);
/* After osk_player_update: actions, stamina, regen, fall damage. */
void osk_pcombat_update(OskPlayerCombat *pc, const OskInput *in, const OskGameSettings *s, const OskPlayer *player, f32 dt,
                        const OskCombatGmst *g);
/* Something else has come into his hands (bit 0 left, 1 right) while they are up: he takes it out as he would from his belt,
 * the other hand as it was. bound: conjured into it. 0: he cannot now, it is simply there. */
int osk_pcombat_swap(OskPlayerCombat *pc, u32 hands, int bound);
int osk_pcombat_in_hand(const OskPlayerCombat *pc); /* the right hand has what it holds (weaponDraw to weaponSheathe) */
int osk_pcombat_put_away(OskPlayerCombat *pc); /* called each frame: 1 = his hands are empty, 0 = he is still at it */
/* The player dies: health 0, the death camera starts; reload_requested follows after death_cam_s. The one way in:
 * osk_pcombat_update calls it as soon as health is gone, whatever took it. */
void osk_pcombat_kill(OskPlayerCombat *pc);
/* Alive again and at rest (a loaded save, a new game): nothing of the last fight or death is left. Health 0 -> full. */
void osk_pcombat_revive(OskPlayerCombat *pc);
/* 1 while the current attack's hit window is open ([hit_t - 0.1, hit_t + 0.12] of the clip). power is set for power attacks. */
int osk_pcombat_swing_window(const OskPlayerCombat *pc, int *power);
/* Marks the swing as resolved (one hit test outcome per swing; hits on several targets are allowed in the same frame). */
void osk_pcombat_swing_done(OskPlayerCombat *pc, u32 targets_hit);
/* Incoming hit from an attacker standing at `from`. Blocks when blocking and facing it (+-60 degrees). */
OskHitResult osk_pcombat_take_hit(OskPlayerCombat *pc, const OskHit *hit, const f32 from[3], const OskPlayer *player,
                                  const OskCombatGmst *g);
/* The same with the perk entries of both (`blow`, NULL: as above): what they make of it depends on whether it is blocked. */
struct OskBlow;
void osk_pcombat_stagger(OskPlayerCombat *pc); /* without a blow */
/* Thrown to the ground (off a horse that dies): the fall's clip from `from_t`, `lies` seconds on the ground, and up again. */
void osk_pcombat_knock_down(OskPlayerCombat *pc, f32 from_t, f32 lies);
OskHitResult osk_pcombat_take_blow(OskPlayerCombat *pc, const OskHit *hit, const struct OskBlow *blow, const f32 from[3],
                                   const OskPlayer *player, const OskCombatGmst *g);
/* What the current / last power attack is: OSK_PATK_DUAL when both weapons strike, else pc->power_dir. */
OskPowerAttackDir osk_pcombat_power_mode(const OskPlayerCombat *pc);

/* Attack data of the playable races (RACE ATKD, Skyrim.esm): damage and stamina multipliers by power attack mode. */
f32 osk_pcombat_power_damage_mult(OskPowerAttackDir mode);  /* 2.0; dual 1.5 */
f32 osk_pcombat_power_stamina_mult(OskPowerAttackDir mode); /* 1.0; dual 0.5 */

/* Crossbow: fraction of the reload done (1 = ready). */
f32 osk_pcombat_reload_progress(const OskPlayerCombat *pc);
/* Bolt hit: armour piercing and the stagger roll of a crossbow (roll in (0,1]). */
void osk_pcombat_bolt_hit(const OskPlayerCombat *pc, f32 roll, OskHit *h);
/* Avoid Death: below 10% health and alive, once a day: +250. take_hit does it; call it after other damage. 1 = saved. */
int osk_pcombat_avoid_death(OskPlayerCombat *pc);

/* Melee reach in units: a weapon's times fCombatDistance; bare hands' (the race's, 96) are units already, as an NPC's fists.
 * Taken for a weapon's they reached 13500 units: a blow that missed struck whoever stood that way, across a whole town. */
static inline f32 osk_pcombat_reach(const OskPlayerCombat *pc, const OskCombatGmst *g) {
    if (pc->weapon_reach > 4.f) return pc->weapon_reach;
    return (pc->weapon_reach > 0.f ? pc->weapon_reach : 1.f) * g->combat_distance;
}

/* Drawing a bow: the whole way in fBowDrawTime, at the weapon's speed; not let go before fArrowBowMinTime, and no
 * weaker than fArrowMinPower. (The game's own settings.) The moments of the clips: bow_rig.h. */
#define OSK_BOW_MIN_S 0.8f
#define OSK_BOW_MIN_POWER 0.35f
static inline int osk_pcombat_drawing(const OskPlayerCombat *pc) {
    return pc->action == OSK_BODY_ACT_BOW_DRAW || pc->action == OSK_BODY_ACT_BOW_HOLD;
}

#endif
