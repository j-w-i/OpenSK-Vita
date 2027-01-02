/* Standing Stones, Divine Shrines, Diseases, Vampirism, Lycanthropy & Sleep Bonuses (Skyrim LE).
 * Pure game logic: zero heap allocation, deterministic fixed-struct state, OSKV save chunk 'BLES'. */
#ifndef OSK_GAME_BLESSINGS_H
#define OSK_GAME_BLESSINGS_H

#include <stddef.h>
#include <osk/actor_values.h>
#include <osk/types.h>

#include "game/skills.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Standing Stones (all 13 Skyrim LE stones, official Skyrim.esm FormIDs) ---- */
typedef enum OskStandingStone {
    OSK_STONE_NONE = 0,
    OSK_STONE_WARRIOR = 1,
    OSK_STONE_MAGE = 2,
    OSK_STONE_THIEF = 3,
    OSK_STONE_LOVER = 4,
    OSK_STONE_APPRENTICE = 5,
    OSK_STONE_ATRONACH = 6,
    OSK_STONE_LADY = 7,
    OSK_STONE_LORD = 8,
    OSK_STONE_RITUAL = 9,
    OSK_STONE_SERPENT = 10,
    OSK_STONE_SHADOW = 11,
    OSK_STONE_STEED = 12,
    OSK_STONE_TOWER = 13,
    OSK_STONE_COUNT = 14
} OskStandingStone;

/* Skyrim.esm Standing Stone ability / perk / active power FormIDs (doomstone records, read from the master). */
#define OSK_STONE_AB_WARRIOR    0x000E5F4Cu
#define OSK_STONE_PK_WARRIOR    0x000E5F4Au
#define OSK_STONE_AB_MAGE       0x000E5F47u
#define OSK_STONE_PK_MAGE       0x000E5F49u
#define OSK_STONE_AB_THIEF      0x000E5F45u
#define OSK_STONE_PK_THIEF      0x000E5F46u
#define OSK_STONE_AB_LOVER      0x000E5F5Au
#define OSK_STONE_PK_LOVER      0x000E5F57u
#define OSK_STONE_AB_APPRENTICE 0x000E5F4Eu
#define OSK_STONE_AB_ATRONACH   0x000E5F51u
#define OSK_STONE_AB_LADY       0x000E5F54u
#define OSK_STONE_AB_LORD       0x000E5F58u
#define OSK_STONE_PW_RITUAL     0x000E7329u
#define OSK_STONE_PW_SERPENT    0x000E5F61u
#define OSK_STONE_PW_SHADOW     0x000E732Au
#define OSK_STONE_AB_STEED      0x000E5F5Eu
#define OSK_STONE_PW_TOWER      0x000E7328u

typedef struct OskStoneInfo {
    OskStandingStone id;
    const char *name;
    u32 ability_form; /* passive SPEL ability FormID (0 if power-only) */
    u32 perk_form;    /* passive PERK FormID (0 if none) */
    u32 power_form;   /* active once/day SPEL power FormID (0 if passive-only) */
} OskStoneInfo;

/* ---- 9 Divines Shrine Blessings (official Skyrim.esm SPEL FormIDs, 8 real-time hours) ---- */
typedef enum OskShrineDivine {
    OSK_SHRINE_NONE = 0,
    OSK_SHRINE_AKATOSH = 1,
    OSK_SHRINE_ARKAY = 2,
    OSK_SHRINE_DIBELLA = 3,
    OSK_SHRINE_JULIANOS = 4,
    OSK_SHRINE_KYNARETH = 5,
    OSK_SHRINE_MARA = 6,
    OSK_SHRINE_STENDARR = 7,
    OSK_SHRINE_TALOS = 8,
    OSK_SHRINE_ZENITHAR = 9,
    OSK_SHRINE_COUNT = 10
} OskShrineDivine;

#define OSK_SHRINE_SPEL_AKATOSH  0x000FB988u
#define OSK_SHRINE_SPEL_ARKAY    0x000FB994u
#define OSK_SHRINE_SPEL_DIBELLA  0x000FB995u
#define OSK_SHRINE_SPEL_JULIANOS 0x000FB996u
#define OSK_SHRINE_SPEL_KYNARETH 0x000FB997u
#define OSK_SHRINE_SPEL_MARA     0x000FB998u
#define OSK_SHRINE_SPEL_STENDARR 0x000FB999u
#define OSK_SHRINE_SPEL_TALOS    0x000FB99Au
#define OSK_SHRINE_SPEL_ZENITHAR 0x000FB99Bu

#define OSK_SHRINE_DURATION_S    (8.0f * 3600.0f) /* 8 real hours = 28800 s */
#define OSK_RESTED_DURATION_H    8.0f             /* 8 in-game hours */
#define OSK_VAMP_INCUBATION_H    72.0f            /* 72 in-game hours Sanguinare -> Stage 1 */
#define OSK_VAMP_STAGE_STEP_H    24.0f            /* +1 stage per 24 unfed in-game hours (max 4) */
#define OSK_BEAST_FORM_BASE_S    150.0f           /* 2.5 real minutes base Werewolf Beast Form */
#define OSK_BEAST_FORM_FEED_S    30.0f            /* +30 s per corpse fed on */

typedef struct OskShrineInfo {
    OskShrineDivine id;
    const char *name;
    u32 spell_form;
} OskShrineInfo;

/* ---- Diseases (Skyrim.esm SPEL FormIDs; the trap variants 0x10A24A.. map to the same diseases) ---- */
typedef enum OskDisease {
    OSK_DISEASE_ROCKJOINT = 0,
    OSK_DISEASE_WITBANE = 1,
    OSK_DISEASE_ATAXIA = 2,
    OSK_DISEASE_BONE_BREAK_FEVER = 3,
    OSK_DISEASE_BRAIN_ROT = 4,
    OSK_DISEASE_RATTLES = 5,
    OSK_DISEASE_SANGUINARE_VAMPIRIS = 6,
    OSK_DISEASE_COUNT = 7
} OskDisease;

#define OSK_DISEASE_SPEL_ROCKJOINT          0x000B8782u
#define OSK_DISEASE_SPEL_WITBANE            0x000B8783u
#define OSK_DISEASE_SPEL_ATAXIA             0x000B877Cu
#define OSK_DISEASE_SPEL_BONE_BREAK_FEVER   0x000B877Eu
#define OSK_DISEASE_SPEL_BRAIN_ROT          0x000B877Fu
#define OSK_DISEASE_SPEL_RATTLES            0x000B8781u
#define OSK_DISEASE_SPEL_SANGUINARE         0x000B8780u

/* Official Skyrim.esm Vampire & Lycanthropy power FormIDs */
#define OSK_VAMP_POWER_SIGHT     0x000C4DE1u
#define OSK_VAMP_POWER_SERVANT_1 0x000ED0A4u
#define OSK_VAMP_POWER_SERVANT_2 0x000ED0A5u
#define OSK_VAMP_POWER_SERVANT_3 0x000ED0A6u
#define OSK_VAMP_POWER_SERVANT_4 0x000ED0A7u
#define OSK_VAMP_POWER_SEDUCTION 0x000C4DE2u
#define OSK_VAMP_POWER_EMBRACE   0x00088821u
#define OSK_VAMP_DRAIN_1         0x0008D5BFu /* Vampiric Drain, one spell a stage (..C2): 2 / 3 / 4 / 5 points a second */
#define OSK_VAMP_DRAIN_2         0x0008D5C0u
#define OSK_VAMP_DRAIN_3         0x0008D5C1u
#define OSK_VAMP_DRAIN_4         0x0008D5C2u
#define OSK_VAMP_AB_CHAMPION     0x000F5B54u /* Champion of the Night */
#define OSK_VAMP_AB_NIGHTSTALKER 0x0010F1E7u /* Nightstalker's Footsteps */
#define OSK_VAMP_AB_RESIST_DISEASE 0x000ED0A8u
#define OSK_VAMP_AB_RESIST_POISON  0x0010FB30u
#define OSK_LYCAN_POWER_BEAST    0x00092C48u
#define OSK_LYCAN_POWER_RING     0x000F8306u /* Ring of Hircine: Beast Form without the daily limit */
#define OSK_LYCAN_AB_WEREWOLF    0x000A1A3Eu
#define OSK_LYCAN_HOWL_TERROR    0x000CF790u /* SHOU records; their word spells follow */
#define OSK_LYCAN_HOWL_HUNT      0x000CE218u
#define OSK_LYCAN_HOWL_BROTHERHOOD 0x000CF79Bu
#define OSK_LYCAN_HOWL_TERROR_SPEL 0x000CF791u
#define OSK_LYCAN_HOWL_HUNT_SPEL   0x000CE217u
#define OSK_LYCAN_HOWL_BROTHERHOOD_SPEL 0x000CF79Du
#define OSK_LYCAN_PERK_FEED      0x0002BA1Du /* PlayerWerewolfFeed */
#define OSK_VAMP_PERK_FEED       0x000CF02Cu /* VampireFeed */
#define OSK_WEREWOLF_RACE        0x000CDD84u

typedef struct OskDiseaseInfo {
    OskDisease id;
    const char *name;
    u32 spell_form;
} OskDiseaseInfo;

/* ---- Aggregated passive & active bonuses returned by osk_blessings_compute() ---- */
typedef struct OskBlessingBonuses {
    f32 health_bonus;
    f32 magicka_bonus;
    f32 stamina_bonus;
    f32 carry_weight_bonus;
    f32 armor_rating_bonus;

    f32 health_regen_pct;    /* additive percent modifier (e.g. +25, -100) */
    f32 magicka_regen_pct;
    f32 stamina_regen_pct;

    f32 magic_resist_pct;    /* e.g. Lord +25, Apprentice -100 */
    f32 fire_resist_pct;     /* Vampire weakness: -25..-100 */
    f32 frost_resist_pct;    /* Vampire resist: +25..+100 */
    f32 shock_resist_pct;
    f32 disease_resist_pct;  /* 100 for Vampire or Werewolf */
    f32 poison_resist_pct;   /* 100 for Vampire */
    f32 spell_absorb_pct;    /* Atronach +50 */

    f32 melee_damage_pct;    /* Rockjoint -25 */
    f32 block_pct;           /* Stendarr +10 */
    f32 restoration_mag_pct; /* Mara +10 */
    f32 illusion_mag_pct;    /* Vampire Champion of the Night +25 */
    f32 sneak_bonus_pct;     /* Vampire Nightstalker's Footsteps +25 */
    f32 barter_bonus_pct;    /* Zenithar +10 */
    f32 lockpick_penalty_pct;/* Ataxia +25 */
    f32 pickpocket_penalty_pct; /* Ataxia +25 */
    f32 shout_cooldown_mult; /* 1.0 normal, 0.80 with Talos */

    f32 skill_bonus[OSK_SKILL_COUNT]; /* flat skill buffs (e.g. Dibella +10 Speech) */

    u32 skill_stone_mask;    /* OSK_SKILL_STONE_* for OskPlayerSkills */
    u32 active_power_form;   /* primary Standing Stone active power FormID (0 if none) */
    u32 crown_power_form;    /* Aetherial Crown Standing Stone active power FormID (0 if none) */
    u32 vampire_servant_form;/* Vampire's Servant power for current stage (0 if mortal) */

    u8 rested_tier;          /* effective OSK_SKILL_RESTED_* after Lover Stone & Werewolf rules */
    u8 weightless_equipped_armor; /* 1 when Steed Stone is active */
    u8 sunlight_no_regen;    /* 1 when Vampire is in daylight outdoors */
    u8 vampire_hated;        /* 1 at Stage 4 Vampirism */
    u8 beast_form_active;    /* 1 while transformed into Werewolf */
    u8 vampire_lord_active;  /* 1 while in Vampire Lord form */
    u8 waterwalking;         /* Vampire Claws */
    u8 forced_unarmed;       /* weapons, armor, spells, shouts, menus and pick-ups are off (either form) */

    /* Vampire stage powers (0 = not granted at this stage) */
    u32 vampire_sight_form;     /* every stage */
    u32 vampire_seduction_form; /* stage 2+ */
    u32 vampire_embrace_form;   /* stage 4 (invisibility, 180 s) */
    u32 vampire_drain_form;     /* Vampiric Drain of the stage */
    f32 vampire_drain_dps;      /* 2 / 3 / 4 / 5 */

    /* Transformed melee (both forms): hand damage, multipliers and movement */
    f32 claw_damage;         /* damage of one claw hit before armor (0 = not transformed) */
    f32 claw_poison;         /* Poison Talons: poison damage over OSK_VL_TALONS_S */
    f32 melee_reach;
    f32 run_speed;           /* units a second, 0 = the player's own */
    f32 sprint_speed;
    f32 spell_cost_mult;     /* Unearthly Will 0.67 (Night Powers and Blood Magic), else 1 */
    u32 howl_form;           /* the totem's SHOU while in Beast Form */
    u32 attacked_on_sight;   /* stage 4 vampire, werewolf or Vampire Lord: OSK_HOSTILE_* */
} OskBlessingBonuses;

enum { OSK_HOSTILE_VAMPIRE = 1u, OSK_HOSTILE_WEREWOLF = 2u, OSK_HOSTILE_VAMPIRE_LORD = 4u };

/* ---- Data-driven diseases: any SPEL of type disease ---- */
#define OSK_DISEASE_MAX_PAYLOAD 4u
#define OSK_DISEASE_MAX_ACTIVE 8u  /* besides the seven of Skyrim.esm */
#define OSK_DISEASE_MAX_DEFS 24u   /* registered by the app (mods, Dawnguard...) */
typedef struct OskDiseasePayload {
    s16 av;      /* actor value index */
    u16 pad;
    f32 delta;   /* signed: a detrimental effect is negative */
} OskDiseasePayload;
typedef struct OskDiseaseDef {
    u32 spell_form;
    f32 incubation_h;        /* > 0: turns into something after this many game hours */
    f32 duration_h;          /* > 0: wears off; 0 = until cured */
    u8 payload_count;
    u8 becomes_vampire;      /* the incubation ends in Stage 1 vampirism (Sanguinare Vampiris and its variants) */
    u8 pad[2];
    u32 becomes_form;        /* the incubation ends in this disease (0 = the disease just ends) */
    OskDiseasePayload payload[OSK_DISEASE_MAX_PAYLOAD];
    char name[32];
} OskDiseaseDef;
typedef struct OskDiseaseActive {
    u32 spell_form;
    f32 hours;
    f32 incubation_h, duration_h;
    u32 becomes_form;
    u8 payload_count, becomes_vampire, pad[2];
    OskDiseasePayload payload[OSK_DISEASE_MAX_PAYLOAD];
} OskDiseaseActive;

/* ---- Edges the app acts on (osk_blessings_take_events) ---- */
enum {
    OSK_BEV_DISEASE_GAINED = 1u << 0,
    OSK_BEV_DISEASE_CURED = 1u << 1,
    OSK_BEV_VAMPIRE_TURNED = 1u << 2,
    OSK_BEV_VAMPIRE_STAGE = 1u << 3,   /* the stage changed: sync powers and race look */
    OSK_BEV_VAMPIRE_CURED = 1u << 4,
    OSK_BEV_BEAST_START = 1u << 5,     /* unequip all, swap the body, forced third person, attacked on sight */
    OSK_BEV_BEAST_WARN = 1u << 6,      /* OSK_BEAST_FORM_WARN_S left */
    OSK_BEV_BEAST_END = 1u << 7,       /* put the body back; osk_blessings_revert_health */
    OSK_BEV_LORD_START = 1u << 8,
    OSK_BEV_LORD_END = 1u << 9,
    OSK_BEV_LORD_STANCE = 1u << 10,
    OSK_BEV_WOLF_PERK = 1u << 11,      /* a perk point was earned */
    OSK_BEV_LORD_PERK = 1u << 12,
};

/* ---- Beast form and Vampire Lord numbers ---- */
#define OSK_BEAST_FORM_WARN_S 15.0f        /* PlayerWerewolfChangeScript */
#define OSK_BEAST_REVERT_HEALTH 70.0f      /* at least this much health on turning back */
#define OSK_BEAST_FEED_HEALTH 50.0f        /* SPEL 0xEC357 */
#define OSK_BEAST_UNARMED 20.0f            /* WerewolfBeastRace unarmed damage / reach */
#define OSK_BEAST_REACH 150.0f
#define OSK_BEAST_RUN_SPEED 400.0f         /* MOVT WerewolfBeastDefault_MT (the player's is 370) */
#define OSK_BEAST_SPRINT_SPEED 531.0f      /* MOVT WerewolfBeastSprint_MT (the player's is 500) */
#define OSK_VAMP_FORM_BOUNTY 1000.0f       /* seen changing: iCrimeGoldWerewolf */
#define OSK_FORM_PERK_FIRST 5u             /* [DLC, UESP] feedings / kills for the first perk, two more for each next one */
#define OSK_FORM_PERK_STEP 2u
#define OSK_FORM_PERK_COUNT 11u
/* Vampire Lord [DLC, UESP: Dawnguard is not installed here] */
#define OSK_VL_REACH 150.0f
#define OSK_VL_TALONS_S 10.0f
#define OSK_VL_TALONS_DAMAGE 20.0f
#define OSK_VL_BATS_COST 25.0f
#define OSK_VL_BATS_S 2.0f

typedef enum OskHowl {
    OSK_HOWL_TERROR = 0,      /* Howl of Terror / Totem of Fear */
    OSK_HOWL_HUNT,            /* Totem of the Hunt */
    OSK_HOWL_BROTHERHOOD,     /* Totem of Brotherhood */
    OSK_HOWL_COUNT
} OskHowl;

typedef enum OskWolfPerk {
    OSK_WP_BESTIAL_STRENGTH_1 = 0, OSK_WP_BESTIAL_STRENGTH_2, OSK_WP_BESTIAL_STRENGTH_3, OSK_WP_BESTIAL_STRENGTH_4,
    OSK_WP_ANIMAL_VIGOR, OSK_WP_GORGING, OSK_WP_SAVAGE_FEEDING, OSK_WP_TOTEM_ICE_BROTHERS, OSK_WP_TOTEM_MOON,
    OSK_WP_TOTEM_TERROR, OSK_WP_TOTEM_PREDATOR, OSK_WP_COUNT
} OskWolfPerk;
typedef enum OskLordPerk {
    OSK_LP_POWER_OF_THE_GRAVE = 0, OSK_LP_BLOOD_HEALING, OSK_LP_UNEARTHLY_WILL, OSK_LP_POISON_TALONS, OSK_LP_NIGHT_CLOAK,
    OSK_LP_DETECT_ALL, OSK_LP_MIST_FORM, OSK_LP_SUPERNATURAL_REFLEXES, OSK_LP_VAMPIRIC_GRIP, OSK_LP_SUMMON_GARGOYLE,
    OSK_LP_CORPSE_CURSE, OSK_LP_COUNT
} OskLordPerk;
typedef struct OskFormPerkInfo {
    const char *name;
    const char *desc;
    u32 local_form;   /* Dawnguard.esm local id (xx......) */
    u32 req_any;      /* bit mask: one of these first (0 = none) */
} OskFormPerkInfo;

typedef enum OskLordStance { OSK_VL_GROUND = 0, OSK_VL_HOVER = 1 } OskLordStance;
/* Blood Magic (left hand, hovering) and Night Powers (shout button, either stance) */
typedef enum OskLordPower {
    OSK_VLP_DRAIN_LIFE = 0,   /* right hand, always */
    OSK_VLP_RAISE_DEAD, OSK_VLP_VAMPIRIC_GRIP, OSK_VLP_SUMMON_GARGOYLE, OSK_VLP_CORPSE_CURSE, /* blood magic */
    OSK_VLP_BATS, OSK_VLP_MIST_FORM, OSK_VLP_SUPERNATURAL_REFLEXES, OSK_VLP_DETECT_ALL,       /* night powers */
    OSK_VLP_COUNT
} OskLordPower;
typedef struct OskLordPowerInfo {
    const char *name;
    u8 archetype;       /* the magic effect archetype that carries it out (engine/magic) */
    u8 night_power;     /* shout button: castable on the ground too */
    s8 perk;            /* OskLordPerk it needs, -1 none */
    u8 pad;
    f32 cost;           /* magicka; a second for Drain Life and the Grip */
    f32 magnitude;      /* level-scaled ones come from osk_blessings_lord_power */
    f32 duration;
} OskLordPowerInfo;
typedef struct OskLordTier { /* by level, "Vampire Claws" and the spells that follow it */
    f32 claws, health, magicka, stamina, armor;
    f32 raise_level, drain_per_s, drain_damage;
} OskLordTier;

/* ---- Persistent player blessing / affliction state (zero heap allocation) ---- */
typedef struct OskBlessings {
    u8 active_stone;              /* OskStandingStone (primary) */
    u8 crown_stone;               /* OskStandingStone stored in Aetherial Crown */
    u8 aetherial_crown_equipped;  /* 1 = crown_stone is active alongside active_stone */
    u8 active_shrine;             /* OskShrineDivine */
    f32 shrine_time_left_s;       /* real-time seconds remaining (max 28800) */
    f32 stone_k, crown_k, shrine_k; /* what the perks made of each as it was received (Fortify Restoration, #246); 0 = as the record says */

    u32 disease_mask;             /* bit (1u << OskDisease) for active diseases */
    f32 sanguinare_hours;         /* in-game hours elapsed with Sanguinare Vampiris (0..72) */

    u8 vampire_stage;             /* 0 = mortal, 1..4 = Vampire stage */
    u8 is_werewolf;               /* 1 = Beast Blood (Lycanthropy) */
    u8 beast_form_active;         /* 1 = currently in Werewolf Beast Form */
    u8 rested_tier;               /* OSK_SKILL_RESTED_* */
    f32 vampire_hours_unfed;      /* in-game hours since last feeding */
    f32 beast_form_time_left_s;   /* real-time seconds left in Beast Form */
    f32 rested_hours_left;        /* in-game hours remaining on sleep bonus (max 8) */

    u16 stones_discovered_mask;   /* bit (1u << stone) for stats tracking */
    u16 pad0;
    u32 vampire_feeds;
    u32 diseases_contracted;
    u32 beast_transformations;
    u32 rev;

    u32 events;                   /* OSK_BEV_* not taken yet */
    u32 custom_count;             /* diseases besides disease_mask */
    OskDiseaseActive custom[OSK_DISEASE_MAX_ACTIVE];
    f32 affliction_hours;         /* towards the next "Days as a Vampire / Werewolf" */
    u32 player_level;             /* claw, Vampire Lord and drain tiers (osk_blessings_set_player); 0 = 1 */
    u8 in_combat;                 /* stages and incubation wait for the fight to end */
    u8 dawnguard;                 /* 1 = Dawnguard rules: a stage 4 vampire is not attacked on sight */
    u8 hold_revert;               /* a killmove plays: the form ends after it */
    u8 beast_warned;
    u8 howl;                      /* OskHowl chosen at the totems */
    u8 is_vampire_lord;           /* Harkon's gift: may take the form */
    u8 lord_active, lord_stance;  /* OskLordStance */
    u8 lord_blood, lord_night;    /* OskLordPower in the left hand / on the shout button */
    u8 scripted;                  /* the game's scripts run vampirism: incubation, stages, powers (osk_blessings_vampire_follow) */
    u8 pad1;
    u16 wolf_perks, lord_perks;   /* owned, bit = OskWolfPerk / OskLordPerk */
    u16 wolf_points, lord_points; /* perk points not spent */
    u16 wolf_earned, lord_earned; /* points earned so far: the next one costs 5 + 2 each */
    u16 wolf_feed_xp, lord_feed_xp; /* feedings / kills towards the next point */
    u32 vampire_days, werewolf_days;
    u32 lord_transformations, lord_bites;
} OskBlessings;

/* Metadata lookup helpers */
const OskStoneInfo *osk_blessings_stone_info(OskStandingStone stone);
OskStandingStone osk_blessings_stone_from_form(u32 form_id);
const OskShrineInfo *osk_blessings_shrine_info(OskShrineDivine shrine);
OskShrineDivine osk_blessings_shrine_from_form(u32 form_id);
const OskDiseaseInfo *osk_blessings_disease_info(OskDisease disease);
/* The built-in disease of a SPEL (attack spells of the races and the trap variants included); OSK_DISEASE_COUNT none. */
OskDisease osk_blessings_disease_from_form(u32 spell_form);
/* Chance that one blow (RACE attack spell) with it passes it on: its MGEF's GetRandomPercent, before disease resistance. */
f32 osk_blessings_disease_chance(OskDisease d);
/* 1 when the state here already carries the SPEL's effects (stones, shrines, diseases, vampire and werewolf abilities):
 * the generic ability path must not add them a second time. */
int osk_blessings_owns_spell(u32 spell_form);

/* Lifecycle */
void osk_blessings_init(OskBlessings *b);

/* Standing Stones: returns 1 if newly discovered stone (first time), 0 if already discovered or invalid. */
int osk_blessings_activate_stone(OskBlessings *b, OskStandingStone stone);
/* Equips or unequips the Aetherial Crown (enabling/disabling crown_stone). */
void osk_blessings_set_aetherial_crown(OskBlessings *b, int equipped);
int osk_blessings_has_stone(const OskBlessings *b, OskStandingStone stone);

/* Shrines: cures all active diseases, replaces previous shrine blessing, sets 8 real-hour timer.
 * Returns number of diseases cured. */
int osk_blessings_activate_shrine(OskBlessings *b, OskShrineDivine shrine);

/* Diseases: respects disease_resist_pct and Vampire/Werewolf 100% immunity.
 * roll_01 is a uniform sample in [0, 1) (pass 0.0f to contract unless 100% immune). Returns 1 if contracted. */
int osk_blessings_contract_disease(OskBlessings *b, OskDisease disease, f32 disease_resist_pct, f32 roll_01);
int osk_blessings_has_disease(const OskBlessings *b, OskDisease disease);
/* Cures all active diseases (including incubating Sanguinare Vampiris, NOT full vampirism). Returns count cured. */
int osk_blessings_cure_diseases(OskBlessings *b);

/* ---- any other disease SPEL. A definition comes from the app, from osk_blessings_disease_load (records.osk) or is
 * built by hand; contracting copies it, so a save does not depend on what is registered. The seven built-in forms
 * go to the functions above. */
int osk_blessings_disease_register(const OskDiseaseDef *d);   /* 1 = stored or replaced, 0 = invalid / full */
const OskDiseaseDef *osk_blessings_disease_def(u32 spell_form);
void osk_blessings_disease_clear_defs(void);
/* Fills a definition from the records 'SPEL' / 'MGEF' tables (value modifier effects; opens tables: not per frame).
 * 0 = no such disease. */
int osk_blessings_disease_load(u32 spell_form, OskDiseaseDef *out);
int osk_blessings_contract(OskBlessings *b, const OskDiseaseDef *d, f32 disease_resist_pct, f32 roll_01);
/* Built-in, registered or loaded from the records. */
int osk_blessings_contract_form(OskBlessings *b, u32 spell_form, f32 disease_resist_pct, f32 roll_01);
int osk_blessings_has_disease_form(const OskBlessings *b, u32 spell_form);
int osk_blessings_cure_disease_form(OskBlessings *b, u32 spell_form);
/* Active diseases in order: built-in ones, then the others. 0 past the end. */
u32 osk_blessings_disease_count(const OskBlessings *b);
int osk_blessings_disease_at(const OskBlessings *b, u32 i, u32 *spell_form, f32 *hours);
/* Sum of the active diseases on any actor value (those without a field in OskBlessingBonuses). */
f32 osk_blessings_disease_av(const OskBlessings *b, int av);

/* Edges since the last call (OSK_BEV_*), cleared. */
u32 osk_blessings_take_events(OskBlessings *b);
/* Once a frame or on change: in_combat delays stages and incubation, level picks the tiers, hold_revert keeps a
 * running out form until a killmove has ended. */
void osk_blessings_set_player(OskBlessings *b, u32 level, int in_combat, int hold_revert);
void osk_blessings_set_dawnguard(OskBlessings *b, int on);

/* Vampirism. Who can be fed on: people (ActorTypeNPC, no undead) asleep, or seduced and unaware. */
/* With the scripts loaded the player's vampirism is theirs (VampireDiseaseEffectScript, PlayerVampireQuestScript); here only what
 * stage they have it at is kept: 0 a mortal, 1..4. */
void osk_blessings_vampire_follow(OskBlessings *b, u32 stage);
void osk_blessings_set_scripted(OskBlessings *b, int on);
int osk_blessings_lose_disease(OskBlessings *b, OskDisease disease); /* one of them, cured by itself; 1 = he had it */
int osk_blessings_vampire_can_feed(const OskBlessings *b, int is_person, int sleeping, int seduced, int in_combat);
int osk_blessings_vampire_infect(OskBlessings *b, u32 stage); /* straight into a stage (scripts, Harkon) */
int osk_blessings_vampire_feed(OskBlessings *b);   /* resets Stage 2..4 back to Stage 1; returns 1 if vampire */
int osk_blessings_cure_vampirism(OskBlessings *b); /* returns 1 if cured */

/* Lycanthropy & Beast Form */
void osk_blessings_set_werewolf(OskBlessings *b, int enabled);
int osk_blessings_beast_form_start(OskBlessings *b); /* starts 150s Beast Form if werewolf; returns 1 on success */
int osk_blessings_beast_form_feed(OskBlessings *b);  /* extends Beast Form by +30s; returns 1 if active */
void osk_blessings_beast_form_end(OskBlessings *b);
/* Every meal counted here so far (games of 1.5.1 and before: the script that counts them never heard of one), and forgets them. */
u32 osk_blessings_old_meals(OskBlessings *b);
/* A body eaten in Beast Form: people always, other creatures with Savage Feeding (half the time); undead, machines and
 * spirits never. Adds time, healing (50, Gorging 100; out, may be NULL) and one feeding towards the next perk. */
int osk_blessings_beast_feed_corpse(OskBlessings *b, int is_person, int is_edible_creature, f32 *heal);
/* PlayerWerewolfChangeScript claw bonus for a level (0 .. 60), on top of OSK_BEAST_UNARMED. */
f32 osk_blessings_beast_claw_bonus(u32 level);
int osk_blessings_set_howl(OskBlessings *b, OskHowl howl);   /* at a Totem of Hircine */
typedef struct OskHowlInfo {
    const char *name;
    u32 shout_form, spell_form;
    f32 max_level;       /* fear: targets up to this level */
    f32 radius_ft;       /* area in feet */
    f32 duration;
    u8 fear, detect, shows_state; /* Totem of the Predator shows who is hunting the player */
    u8 summons;          /* 0 wolves, 1 ice wolves, 2 werewolves (with count > 0) */
    u32 summon_count;
} OskHowlInfo;
void osk_blessings_howl(const OskBlessings *b, OskHowlInfo *out);

/* Vampire Lord */
void osk_blessings_set_vampire_lord(OskBlessings *b, int enabled);
int osk_blessings_lord_start(OskBlessings *b);
void osk_blessings_lord_end(OskBlessings *b);
int osk_blessings_lord_toggle_stance(OskBlessings *b);       /* sneak button; returns the new stance, -1 not in form */
const OskLordTier *osk_blessings_lord_tier(u32 level);
const OskLordPowerInfo *osk_blessings_lord_power_info(OskLordPower p);
/* The power as this player casts it (perk, stance, level scaling, Unearthly Will). 1 = may be cast now. */
int osk_blessings_lord_power(const OskBlessings *b, OskLordPower p, OskLordPowerInfo *out);
int osk_blessings_lord_select(OskBlessings *b, OskLordPower p); /* to the left hand / shout button; 1 = done */
/* A kill with the drain or a power bite (counts_xp: not for spirits, skeletons, machines, summons and small animals).
 * Returns 1 when all health comes back (Blood Healing after biting a person). */
int osk_blessings_lord_kill(OskBlessings *b, int bite, int is_person, int counts_xp);

/* Perk trees of both forms (11 perks each; points earned by feeding). */
const OskFormPerkInfo *osk_blessings_wolf_perk_info(OskWolfPerk p);
const OskFormPerkInfo *osk_blessings_lord_perk_info(OskLordPerk p);
u32 osk_blessings_form_perk_cost(u32 earned);                /* 5, 7, 9 ... 25; 0 when all are earned */
int osk_blessings_wolf_perk_take(OskBlessings *b, OskWolfPerk p);
int osk_blessings_lord_perk_take(OskBlessings *b, OskLordPerk p);
int osk_blessings_has_wolf_perk(const OskBlessings *b, OskWolfPerk p);
int osk_blessings_has_lord_perk(const OskBlessings *b, OskLordPerk p);
/* Health to leave the player with on OSK_BEV_BEAST_END. */
f32 osk_blessings_revert_health(f32 health, f32 max_health);

/* Sleep bonuses: Rested (+5%), Well Rested (+10%), Lover's Comfort (+15%) for 8 in-game hours.
 * Blocked for Werewolves and while the Lover Stone is active. Returns the granted OSK_SKILL_RESTED_* tier. */
int osk_blessings_on_sleep(OskBlessings *b, int owned_bed, int spouse_present);

/* Time advancement:
 *   update_real_time: shrine timer (8 real hours) & Beast Form timer (150s + feeds).
 *   advance_game_hours: sleep rested timer (8h), Sanguinare Vampiris 72h progression -> Vampirism Stage 1,
 *                       and Vampire stage progression (+1 stage / 24h unfed, max Stage 4). */
void osk_blessings_update_real_time(OskBlessings *b, f32 dt_s);
void osk_blessings_advance_game_hours(OskBlessings *b, f32 game_hours);

/* Computes all active passive & active modifiers. Pass in_sunlight = 1 during outdoor daylight (5:00..19:00). */
void osk_blessings_compute(const OskBlessings *b, int in_sunlight, OskBlessingBonuses *out);
/* Synchronizes Standing Stone, Rested, and Werewolf XP flags directly into OskPlayerSkills. */
void osk_blessings_sync_skills(const OskBlessings *b, OskPlayerSkills *skills);

/* ---- OSKV Save Chunk 'BLES' ---- */
#define OSK_SAVE_CHUNK_BLESS OSK_FOURCC('B', 'L', 'E', 'S')
#define OSK_BLESSINGS_SAVE_VERSION 3u
#define OSK_BLESSINGS_SAVE_V1 52u /* bytes; a version 1 chunk is this prefix */
#define OSK_BLESSINGS_SAVE_V2 ((u32)offsetof(OskBlessingsSave, stone_k))

typedef struct OskBlessingsSave {
    u32 version;
    u8 active_stone;
    u8 crown_stone;
    u8 aetherial_crown_equipped;
    u8 active_shrine;
    f32 shrine_time_left_s;
    u32 disease_mask;
    f32 sanguinare_hours;
    u8 vampire_stage;
    u8 is_werewolf;
    u8 beast_form_active;
    u8 rested_tier;
    f32 vampire_hours_unfed;
    f32 beast_form_time_left_s;
    f32 rested_hours_left;
    u16 stones_discovered_mask;
    u16 pad0;
    u32 vampire_feeds;
    u32 diseases_contracted;
    u32 beast_transformations;
    /* v2 */
    u32 custom_count;
    OskDiseaseActive custom[OSK_DISEASE_MAX_ACTIVE];
    f32 affliction_hours;
    u8 dawnguard, howl, is_vampire_lord, lord_active, lord_stance, lord_blood, lord_night, pad1;
    u16 wolf_perks, lord_perks, wolf_points, lord_points, wolf_earned, lord_earned, wolf_feed_xp, lord_feed_xp;
    u32 vampire_days, werewolf_days, lord_transformations, lord_bites;
    f32 stone_k, crown_k, shrine_k; /* v3 */
} OskBlessingsSave;

void osk_blessings_save_fill(const OskBlessings *b, OskBlessingsSave *out);
/* Validates and applies save chunk. Returns 1 on success, 0 if invalid (state unchanged). */
int osk_blessings_save_apply(OskBlessings *b, const void *chunk, u32 size);

#ifdef __cplusplus
}
#endif

#endif
