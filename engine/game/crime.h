/* Crime, Hold Bounties, Witnesses, Guard Arrest, Yield, Jail & Pickpocketing (Skyrim LE).
 * Pure game logic: zero heap allocation, fixed-capacity state, OSKV save chunk 'CRIM'. */
#ifndef OSK_GAME_CRIME_H
#define OSK_GAME_CRIME_H

#include <stddef.h>

#include <osk/types.h>

#include "game/perk_engine.h"
#include "game/perks.h"
#include "game/skills.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- All 9 Skyrim Holds & Official Skyrim.esm Crime Faction FormIDs ---- */
typedef enum OskHold {
    OSK_HOLD_WHITERUN = 0,
    OSK_HOLD_FALKREATH = 1,
    OSK_HOLD_HAAFINGAR = 2,
    OSK_HOLD_EASTMARCH = 3,
    OSK_HOLD_RIFT = 4,
    OSK_HOLD_REACH = 5,
    OSK_HOLD_HJAALMARCH = 6,
    OSK_HOLD_PALE = 7,
    OSK_HOLD_WINTERHOLD = 8,
    OSK_HOLD_COUNT = 9
} OskHold;

#define OSK_CRIME_FACTION_WHITERUN   0x000267EAu
#define OSK_CRIME_FACTION_FALKREATH  0x00028170u
#define OSK_CRIME_FACTION_HAAFINGAR  0x00029DB0u
#define OSK_CRIME_FACTION_EASTMARCH  0x000267E3u
#define OSK_CRIME_FACTION_RIFT       0x0002816Bu
#define OSK_CRIME_FACTION_REACH      0x0002816Cu
#define OSK_CRIME_FACTION_HJAALMARCH 0x0002816Du
#define OSK_CRIME_FACTION_PALE       0x0002816Eu
#define OSK_CRIME_FACTION_WINTERHOLD 0x0002816Fu

/* ---- Pickpocket Perk FormIDs (Skyrim.esm) ---- */
#define OSK_PERK_LIGHT_FINGERS_1 0x000BE124u
#define OSK_PERK_LIGHT_FINGERS_2 0x00018E6Au
#define OSK_PERK_LIGHT_FINGERS_3 0x00018E6Bu
#define OSK_PERK_LIGHT_FINGERS_4 0x00018E6Cu
#define OSK_PERK_LIGHT_FINGERS_5 0x00018E6Du
#define OSK_PERK_NIGHT_THIEF     0x00058202u
#define OSK_PERK_CUTPURSE        0x00058204u
#define OSK_PERK_KEYMASTER       0x000D79A0u
#define OSK_PERK_MISDIRECTION    0x00058201u
#define OSK_PERK_PERFECT_TOUCH   0x00058205u
#define OSK_PERK_POISONED        0x00105F28u

/* ---- Crime Kinds & Skyrim LE Bounty Defaults ---- */
typedef enum OskCrimeKind {
    OSK_CRIME_THEFT = 0,              /* max(1, item_value / 2), non-violent */
    OSK_CRIME_PICKPOCKET = 1,         /* 25 gold, non-violent */
    OSK_CRIME_TRESPASS = 2,           /* 5 gold, non-violent */
    OSK_CRIME_ASSAULT = 3,            /* 40 gold, violent */
    OSK_CRIME_HORSE_THEFT = 4,        /* 100 gold, non-violent */
    OSK_CRIME_MURDER = 5,             /* 1000 gold, violent */
    OSK_CRIME_JAILBREAK = 6,          /* 100 gold, non-violent */
    OSK_CRIME_WEREWOLF_TRANSFORM = 7, /* 1000 gold, violent */
    OSK_CRIME_KIND_COUNT = 8
} OskCrimeKind;

#define OSK_BOUNTY_PICKPOCKET         25u
#define OSK_BOUNTY_TRESPASS           5u
#define OSK_BOUNTY_ASSAULT            40u
#define OSK_BOUNTY_HORSE_THEFT        100u
#define OSK_BOUNTY_MURDER             1000u
#define OSK_BOUNTY_JAILBREAK          100u
#define OSK_BOUNTY_WEREWOLF_TRANSFORM 1000u

/* Guard reaction thresholds (Skyrim LE) */
typedef enum OskGuardReaction {
    OSK_GUARD_IGNORE = 0, /* bounty == 0 */
    OSK_GUARD_WARN = 1,   /* small non-violent bounty (1..39): "Wait... I know you." */
    OSK_GUARD_ARREST = 2, /* bounty >= 40 or violent (< 1000): force-greet arrest dialog */
    OSK_GUARD_ATTACK = 3  /* bounty >= 1000, active murder, or resisted arrest: hostile on sight */
} OskGuardReaction;

typedef struct OskHoldCrime {
    u32 bounty;          /* total active bounty (non-violent + violent) */
    u32 violent_bounty;  /* violent portion of active bounty */
    u32 lifetime_bounty; /* cumulative bounty ever accrued in this Hold */
    u32 stolen_count;
    u32 murders;
    u32 assaults;
    u32 trespasses;
    u32 horse_thefts;
    u8 resisted_arrest;  /* 1 = player chose to resist arrest; guards attack until yield/jail/fine */
    u8 has_active_murder;/* 1 = active murder in current bounty (guards refuse yield) */
    u8 is_thane;         /* 1 = player is Thane of this Hold */
    u8 thane_used;       /* 1 = once-per-hold Thane immunity already spent */
} OskHoldCrime;

#define OSK_CRIME_MAX_INCIDENTS 32u
#define OSK_CRIME_MAX_WITNESSES 8u
#define OSK_CRIME_CHEST_CAP     48u
#define OSK_LOCKPICK_FORM_ID    0x0000000Au

/* Runtime GMST parameters (replaces hardcoded #defines; populated from records.osk GMSTs or Skyrim.esm defaults). */
typedef struct OskCrimeGmst {
    u32 gold_attack;          /* iCrimeGoldAttack (40) */
    u32 gold_escape;          /* iCrimeGoldEscape (100) */
    u32 gold_min_value;       /* iCrimeGoldMinValue (10) */
    u32 gold_murder;          /* iCrimeGoldMurder (1000) */
    u32 gold_pickpocket;      /* iCrimeGoldPickpocket (25) */
    u32 gold_steal_horse;     /* iCrimeGoldStealHorse (100) */
    u32 gold_trespass;        /* iCrimeGoldTrespass (5) */
    u32 gold_werewolf;        /* iCrimeGoldWerewolf (1000) */
    f32 gold_steal_mult;      /* fCrimeGoldSteal (0.5) */
    f32 skill_penalty_mult;   /* fCrimeGoldSkillPenaltyMult (0.1) */
    f32 bribe_base;           /* fBribeBase (10.0) */
    f32 bribe_mult;           /* fBribeMult (0.3) */
    f32 bribe_scale;          /* fBribeScale (0.5 Skyrim.esm) */
    f32 bribe_cost_curve;     /* fBribeCostCurve (1.4 Skyrim.esm) */
    f32 bribe_speech_mult;    /* fBribeSpeechcraftMult (0.1 Skyrim.esm) */
    f32 pickpocket_min_chance;/* fPickPocketMinChance (0.0 Skyrim.esm; TESV.exe alone has 5) */
    f32 pickpocket_max_chance;/* fPickPocketMaxChance (90.0) */
    /* the sum of TESV.exe 0x598db0 */
    f32 pick_actor_base, pick_actor_mult;   /* fPickPocketActorSkillBase (20) / Mult (1) */
    f32 pick_target_base, pick_target_mult; /* fPickPocketTargetSkillBase (20) / Mult (-0.25) */
    f32 pick_amount_base, pick_amount_mult; /* fPickPocketAmountBase (0) / Mult (-0.1), x gold value */
    f32 pick_weight_base, pick_weight_mult; /* fPickPocketWeightBase (0) / Mult (-4), x weight */
    f32 pick_detected;                      /* fPickPocketDetected (25), off when the target sees the thief */
    u32 loaded;
} OskCrimeGmst;

/* FACT CRVA subrecord + physical jail/chest metadata per Hold (vanilla 9-hold defaults built in; overridable from ESM). */
typedef struct OskCrimeFactCrva {
    u32 faction_form;
    u8 arrest;                /* CRVA @0: guards arrest player */
    u8 attack_on_sight;       /* CRVA @1: guards attack on sight */
    u8 cell_lock_level;       /* 0 Novice, 1 Apprentice, 2 Adept, 3 Expert, 4 Master */
    u8 has_secret_escape;     /* 1 = secret escape grate / loose wall / sewer exit exists */
    u16 murder;               /* CRVA @2 */
    u16 assault;              /* CRVA @4 */
    u16 trespass;             /* CRVA @6 */
    u16 pickpocket;           /* CRVA @8 */
    u16 escape;               /* CRVA @14 */
    u16 werewolf;             /* CRVA @16 */
    f32 steal_mult;           /* CRVA @12 */
    u32 jail_cell_form;       /* Hold jail interior CELL FormID */
    f32 jail_pos[3];          /* Jail cell spawn point */
    u32 jail_door_ref;        /* Lockpickable jail cell door RefID */
    u32 escape_door_ref;      /* Secret escape route door/activator RefID (0 if none) */
    u32 evidence_chest_ref;   /* Physical Hold Evidence Chest RefID (stolen items) */
    u32 belongings_chest_ref; /* Physical Prisoner's Belongings Chest RefID (legitimate gear) */
} OskCrimeFactCrva;

typedef enum OskJailPhase {
    OSK_JAIL_NONE = 0,
    OSK_JAIL_IN_CELL = 1,
    OSK_JAIL_ESCAPED = 2,
    OSK_JAIL_SERVED = 3
} OskJailPhase;

typedef struct OskConfiscatedItem {
    u32 form_id;
    u32 count;
    u32 value;
    u8 stolen;
    u8 pad[3];
} OskConfiscatedItem;

typedef struct OskJailInfo {
    OskHold hold;
    OskJailPhase phase;
    u32 jail_cell_form;
    f32 jail_pos[3];
    u32 jail_door_ref;
    u32 escape_door_ref;
    u32 evidence_chest_ref;
    u32 belongings_chest_ref;
    u8 cell_lock_level;
    u8 has_secret_escape;
    u8 pad[2];
    u32 evidence_moved;
    u32 belongings_moved;
} OskJailInfo;

typedef struct OskCrimeIncident {
    u8 active;
    u8 hold;
    u8 kind;
    u8 witness_count;
    u32 bounty_added;
    u32 violent_added;
    u32 witnesses[OSK_CRIME_MAX_WITNESSES];
} OskCrimeIncident;

typedef struct OskCrimeSys {
    OskHoldCrime holds[OSK_HOLD_COUNT];
    OskCrimeIncident incidents[OSK_CRIME_MAX_INCIDENTS];
    u32 times_jailed;
    u32 days_jailed;
    u32 fines_paid;
    u32 largest_bounty;
    char last_message[96]; /* e.g. "Last witness killed. 1000 bounty removed from Whiterun." */
    u32 rev;
    /* GMSTs, FACT CRVA hold overrides, Thieves Guild status, Playable Jail & physical Evidence/Belongings chests */
    OskCrimeGmst gmst;
    OskCrimeFactCrva crva[OSK_HOLD_COUNT];
    u8 jail_phase;         /* OskJailPhase */
    u8 jail_hold;          /* OskHold currently jailed in */
    u8 tg_member;          /* 1 = Thieves Guild member */
    u8 tg_guildmaster;     /* 1 = Thieves Guildmaster (extra guard bribe discount) */
    u32 tg_influence_mask; /* bitmask (1u << hold) of holds with restored Thieves Guild influence */
    u32 jail_escapes;
    OskConfiscatedItem evidence_chest[OSK_HOLD_COUNT][OSK_CRIME_CHEST_CAP];
    u32 evidence_count[OSK_HOLD_COUNT];
    OskConfiscatedItem belongings_chest[OSK_HOLD_COUNT][OSK_CRIME_CHEST_CAP];
    u32 belongings_count[OSK_HOLD_COUNT];
    u8 jail_resume; /* 1 = a loaded save was made in jail_hold's cell: osk_crime_jail_resume */
} OskCrimeSys;

/* ---- Hold metadata helpers ---- */
const char *osk_crime_hold_name(OskHold hold);
u32 osk_crime_hold_faction(OskHold hold);
/* Maps a Skyrim.esm Crime Faction FormID to OskHold (0..8), or -1 if unknown. */
int osk_crime_hold_from_faction(u32 faction_form);
/* Default Skyrim LE bounty for `kind` (for OSK_CRIME_THEFT, uses max(1, item_value / 2)). */
u32 osk_crime_default_bounty(OskCrimeKind kind, u32 item_value);
int osk_crime_kind_is_violent(OskCrimeKind kind);

/* ---- GMST & FACT CRVA Configuration ---- */
void osk_crime_gmst_defaults(OskCrimeGmst *g);
/* Applies one float/int GMST by Skyrim editor ID (case-sensitive). Returns 1 if recognized. */
int osk_crime_gmst_set(OskCrimeSys *c, const char *name, f32 value);
/* Registers/overrides a Hold's FACT CRVA data & jail/chest FormIDs (vanilla 9-hold defaults are loaded by osk_crime_init). */
int osk_crime_register_faction_crva(OskCrimeSys *c, OskHold hold, const OskCrimeFactCrva *crva);
const OskCrimeFactCrva *osk_crime_hold_crva(const OskCrimeSys *c, OskHold hold);
/* Hold-aware bounty lookup using FACT CRVA when present, falling back to loaded GMSTs. */
u32 osk_crime_bounty_for_hold(const OskCrimeSys *c, OskHold hold, OskCrimeKind kind, u32 item_value);

/* ---- Playable Jail State Machine & Physical Evidence / Belongings Chests ---- */
/* Arrests the player into the Hold's physical jail cell: moves stolen items to the Hold Evidence Chest and legitimate
 * gear (keeping 1 lockpick!) to the Prisoner's Belongings Chest instead of deleting them. */
int osk_crime_enter_jail(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *player_items, u32 item_count,
                         OskJailInfo *out_info);
/* Player sleeps in the jail bed to serve their sentence: clears bounty, applies days served, returns legitimate gear
 * from Prisoner's Belongings Chest (stolen items remain in the Evidence Chest). What does not fit in out_returned stays
 * there for osk_crime_loot_chest. NULL: the caller has them already, the chest is emptied. */
int osk_crime_sleep_in_jail_bed(OskCrimeSys *c, u32 *out_days_served, f32 *out_skill_xp_lost,
                                OskConfiscatedItem *out_returned, u32 max_items, u32 *out_returned_count);
/* Player breaks out of jail (picking cell door lock or using secret escape route): adds escape bounty (CRVA/GMST
 * iCrimeGoldEscape), leaves confiscated gear in the physical chests so player can steal it back. */
int osk_crime_escape_jail(OskCrimeSys *c, int used_secret_route, u32 witness_ref);
/* Loots items from a Hold's Evidence Chest (is_evidence_chest != 0) or Prisoner's Belongings Chest (0). Returns how many rows went
 * into out_items; what does not fit stays in the chest for the next call. NULL empties the chest. */
u32 osk_crime_loot_chest(OskCrimeSys *c, OskHold hold, int is_evidence_chest,
                         OskConfiscatedItem *out_items, u32 max_items);
u32 osk_crime_chest_count(const OskCrimeSys *c, OskHold hold, int is_evidence_chest);
/* Confiscates stolen items from an inventory slice into the Hold's Evidence Chest (e.g. when paying a fine). */
/* One stack into the module's own lists, for data without real chests (the app puts the things into those). 0 = no room. */
int osk_crime_confiscate(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *it);
u32 osk_crime_confiscate_stolen_to_evidence(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *items, u32 count);
OskJailPhase osk_crime_jail_phase(const OskCrimeSys *c, OskHold *out_hold);
/* After osk_crime_save_apply: 1 = the save was made in a jail cell (its hold in `out_hold`). The phase stays NONE until the
 * caller has found the cell again and calls osk_crime_jail_resume, which puts the player back in it (1, or 0 when there
 * is nothing to resume). A save made before that still says the player is in jail. */
int osk_crime_jail_pending(const OskCrimeSys *c, OskHold *out_hold);
int osk_crime_jail_resume(OskCrimeSys *c);

/* ---- Thane Immunity (once per hold) & Thieves Guild Guard Bribe / Guildmaster Discount ---- */
void osk_crime_set_thane(OskCrimeSys *c, OskHold hold, int is_thane);
int osk_crime_can_use_thane(const OskCrimeSys *c, OskHold hold);
int osk_crime_use_thane_immunity(OskCrimeSys *c, OskHold hold);
void osk_crime_set_thieves_guild(OskCrimeSys *c, int is_member, int is_guildmaster, u32 influence_hold_mask);
/* Thieves Guild: half the bounty, a quarter for the guildmaster or where the guild has its influence back (both: nothing up
 * to 100 gold). Anyone else: (fBribeBase + bounty x (1 + fBribeMult)) x fBribeScale x a speech term (fBribeSpeechcraftMult,
 * fBribeCostCurve) that falls from 1 at skill 0. Dialogue bribes are osk_speech_bribe_cost's. */
u32 osk_crime_bribe_cost(const OskCrimeSys *c, OskHold hold, f32 speech_skill, int use_thieves_guild);
/* Pays a guard bribe (Thieves Guild or Speechcraft Bribery): clears bounty & hostility WITHOUT confiscating stolen items. */
int osk_crime_pay_bribe(OskCrimeSys *c, OskHold hold, u32 player_gold, f32 speech_skill, int use_thieves_guild,
                        u32 *out_gold_paid);

/* ---- Lifecycle & Reporting ---- */
void osk_crime_init(OskCrimeSys *c);
/* A new or loaded game: nobody has done anything yet; the settings and the holds' laws read from the data stay. */
void osk_crime_reset(OskCrimeSys *c);

/* Reports a crime in `hold`:
 *   - For OSK_CRIME_THEFT: `amount` is the stolen item's gold value -> bounty = max(1, amount / 2).
 *   - For all other kinds: `amount == 0` uses the Skyrim LE default (25/5/40/100/1000), or `amount > 0` overrides it.
 *   - If `witness_ref == 0`: crime is unwitnessed (updates local stats like stolen_count, adds NO bounty, returns -1).
 *   - If `witness_ref != 0`: adds bounty and records a witness incident, returning incident index [0..31] (or -1 if invalid). */
int osk_crime_report(OskCrimeSys *c, OskHold hold, OskCrimeKind kind, u32 amount, u32 witness_ref);
/* Attaches an additional witness RefID to an existing incident returned by osk_crime_report(). Returns 1 if added. */
int osk_crime_add_witness(OskCrimeSys *c, int incident_id, u32 witness_ref);
/* Marks `witness_ref` as killed. Any active incident whose last witness dies has its bounty removed and formats
 * "Last witness killed. <N> bounty removed from <Hold>." into `out_msg` (optional) and `c->last_message`.
 * Returns total bounty gold removed. */
u32 osk_crime_witness_killed(OskCrimeSys *c, u32 witness_ref, char *out_msg, size_t out_msg_cap);

/* ---- Guard Arrest, Yield, Fine & Jail ---- */
OskGuardReaction osk_crime_guard_check(const OskCrimeSys *c, OskHold hold);
void osk_crime_resist_arrest(OskCrimeSys *c, OskHold hold);
/* Player sheathes weapon while guards attack: accepted (returns 1, offers arrest dialog) when bounty > 0 and no
 * active murder bounty; refused (returns 0, guards fight to the death) on active murder bounty or 0 bounty. */
int osk_crime_yield(OskCrimeSys *c, OskHold hold);
/* Pays active Hold bounty if `player_gold >= bounty`. Clears Hold bounty, sets *out_gold_paid and
 * *out_confiscate_stolen = 1 (Skyrim LE confiscates stolen items to Evidence Chest). Returns 1 on success. */
int osk_crime_pay_fine(OskCrimeSys *c, OskHold hold, u32 player_gold, u32 *out_gold_paid, int *out_confiscate_stolen);
/* Serves jail time in `hold`. Clears bounty, outputs days served (1..7, 1 day per 100 gold) and skill XP loss
 * fraction (0..1 of current level progress). Returns 1 if jailed, 0 if bounty == 0. */
int osk_crime_go_to_jail(OskCrimeSys *c, OskHold hold, u32 *out_days_served, f32 *out_skill_xp_lost);
/* What jail does to skills (TESV.exe 0x75fef0): floor(crime gold x fCrimeGoldSkillPenaltyMult) skills lose their whole
 * progress to the next level, the least progress first; levels stay. Returns how many lost it. */
u32 osk_crime_jail_skill_penalty(OskPlayerSkills *skills, u32 crime_gold, f32 penalty_mult);
/* The same for the sentence osk_crime_go_to_jail / osk_crime_sleep_in_jail_bed ended last (100 gold a day when there
 * was none), with the loaded setting. */
void osk_crime_apply_jail_xp_loss(OskPlayerSkills *skills, u32 days_served);

/* ---- Pickpocketing (exact Skyrim LE mechanics) ---- */
typedef struct OskPickpocketParams {
    f32 player_skill;        /* effective Pickpocket skill (0..100+) */
    f32 target_skill;        /* target's Pickpocket skill (default ~15) */
    f32 item_value;          /* gold value of item (or stack) */
    f32 item_weight;         /* weight of item (or stack) */
    f32 disease_penalty_pct; /* e.g. 25.0 when afflicted by Ataxia */
    u8 target_detected;      /* 1 = target has detected the player */
    u8 target_sleeping;      /* 1 = target is asleep (Night Thief +25) */
    u8 is_gold;              /* 1 = stealing gold (Cutpurse +50) */
    u8 is_key;               /* 1 = stealing a key (Keymaster: the maximum) */
    u8 is_equipped_weapon;   /* 1 = equipped weapon (requires Misdirection) */
    u8 is_equipped_armor;    /* 1 = equipped armor/clothing (requires Perfect Touch) */
    u8 is_poison_plant;      /* 1 = reverse-pickpocketing a poison (requires Poisoned) */
    u8 light_fingers_rank;   /* 0..5 (+20 each) */
    u8 perk_night_thief;     /* 1 = Night Thief (+25 on sleeping target) */
    u8 perk_cutpurse;        /* 1 = Cutpurse (+50 on gold) */
    u8 perk_keymaster;       /* 1 = Keymaster (keys: 100 before the maximum) */
    u8 perk_misdirection;    /* 1 = can steal equipped weapons */
    u8 perk_perfect_touch;   /* 1 = can steal equipped armor */
    u8 perk_poisoned;        /* 1 = can reverse-pickpocket poisons */
    u8 pad[2];
} OskPickpocketParams;

/* Populates perk fields in `p` from a perk predicate (e.g. osk_skills_has_perk). */
void osk_crime_pickpocket_fill_perks(OskPickpocketParams *p, OskPerkHasFn has_perk, void *user);
/* Success chance in [fPickPocketMinChance, fPickPocketMaxChance] of the loaded settings (0 and 90 without records), 0 when
 * a perk is missing. TESV.exe 0x598db0: a sum of skills, value and weight, then the perks, then the limits (so a key with
 * Keymaster has the maximum, not 100). */
f32 osk_crime_pickpocket_chance(const OskPickpocketParams *p);
/* With these settings (NULL: the loaded ones). `thief` (may be NULL): the entries of "Modify Pickpocket Chance" (conditions on the target and the
 * item) take the place of the Light Fingers, Night Thief, Cutpurse and Keymaster fields, "Can Pickpocket Equipped Item" of
 * Misdirection and Perfect Touch, "Should Apply Placed Item" of Poisoned. */
f32 osk_crime_pickpocket_chance_ex(const OskPickpocketParams *p, const OskCrimeGmst *g, const OskPerkOwner *thief,
                                   u32 target_ref, u32 item_form);

/* ---- OSKV Save Chunk 'CRIM' ---- */
#define OSK_SAVE_CHUNK_CRIME OSK_FOURCC('C', 'R', 'I', 'M')
#define OSK_CRIME_SAVE_VERSION 2u

typedef struct OskCrimeSave {
    u32 version;
    OskHoldCrime holds[OSK_HOLD_COUNT];
    OskCrimeIncident incidents[OSK_CRIME_MAX_INCIDENTS];
    u32 times_jailed;
    u32 days_jailed;
    u32 fines_paid;
    u32 largest_bounty;
    /* v2 (a v1 chunk ends above) */
    u8 jail_phase, jail_hold, tg_member, tg_guildmaster;
    u32 tg_influence_mask;
    u32 jail_escapes;
    u32 evidence_count[OSK_HOLD_COUNT], belongings_count[OSK_HOLD_COUNT];
    OskConfiscatedItem evidence_chest[OSK_HOLD_COUNT][OSK_CRIME_CHEST_CAP];
    OskConfiscatedItem belongings_chest[OSK_HOLD_COUNT][OSK_CRIME_CHEST_CAP];
} OskCrimeSave;
#define OSK_CRIME_SAVE_V1 ((u32)offsetof(OskCrimeSave, jail_phase))

void osk_crime_save_fill(const OskCrimeSys *c, OskCrimeSave *out);
int osk_crime_save_apply(OskCrimeSys *c, const void *chunk, u32 size);

#ifdef __cplusplus
}
#endif

#endif
