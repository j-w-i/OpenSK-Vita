/* Player skills, skill XP and character level (T-SKILLS). Pure game logic: no IO, no allocation, no per-frame work
 * (everything is driven by use events). The app (engine/app/app_skills.c) owns the one player instance, loads the
 * curves from records.osk ('AVIF' AVSK + GMSTs), routes the use events, the HUD notification, the save chunk and the
 * quest hooks (Papyrus / condition actor values) to it.
 *
 * Skyrim rules (UESP Skyrim:Leveling, Skyrim:Adept; values from Skyrim.esm via osk-records):
 *   start          every skill 15 + the race's RACE DATA skill boosts (Nord: One-Handed/Two-Handed/Block/Speech...);
 *                  character level 1, character XP 0.
 *   skill use      a use worth `base` XP gives base * use_mult + use_offset skill XP (AVSK use mult / offset).
 *   skill level    the next level needs improve_mult * level ^ fSkillUseCurve + improve_offset skill XP (level =
 *                  the current base level; surplus XP carries over). Skills stop at 100.
 *   character XP   a skill rising to level L gives L * fXPPerSkillRank character XP (1: not in Skyrim.esm); the next
 *                  character level needs fXPLevelUpBase + level * fXPLevelUpMult (75 + 25 L). The level itself waits for
 *                  the skills menu (osk_skills_level_up): 10 more of one attribute, one perk point; surplus carries over.
 *   training       IncrementSkill raises the base level by one (skill XP reset) and counts for character XP.
 *   scripts        SetActorValue sets the base (no character XP), Mod/Damage/RestoreActorValue change a modifier on
 *                  top of it; GetActorValue = base + modifier, GetBaseActorValue = base. */
#ifndef OSK_GAME_SKILLS_H
#define OSK_GAME_SKILLS_H

#include <osk/actor_values.h>
#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_SKILL_COUNT OSK_AV_SKILL_COUNT /* skill k = actor value OSK_AV_FIRST_SKILL + k */
#define OSK_SKILL_START 15.f
#define OSK_SKILL_MAX 100.f
#define OSK_SKILLS_TRAININGS 5u /* lessons a character level */
#define OSK_SKILLS_MAX_PERKS 256u /* fits all 251 vanilla Skyrim LE playable perks */

typedef struct OskSkillCurve {
    f32 use_mult, use_offset;         /* AVSK @0, @4 */
    f32 improve_mult, improve_offset; /* AVSK @8, @12 */
} OskSkillCurve;

typedef struct OskSkillGmst {
    f32 use_curve;     /* fSkillUseCurve 1.95 */
    f32 level_up_base; /* fXPLevelUpBase 75 */
    f32 level_up_mult; /* fXPLevelUpMult 25 */
    f32 xp_per_rank;   /* fXPPerSkillRank (absent from Skyrim.esm: engine default 1) */
} OskSkillGmst;

typedef struct OskSkillEvent {
    int skill;          /* 0..OSK_SKILL_COUNT-1 */
    u32 skill_level;    /* the new skill level */
    u32 char_level;     /* character level before this increase */
    f32 meter_start;    /* character level meter before / after (0..1); leveled: end = 1 */
    f32 meter_end;
    u8 leveled;         /* this increase filled the level meter */
    u8 trained;         /* IncrementSkill (training, books, scripts) rather than use */
    u8 pad[2];
} OskSkillEvent;
typedef void (*OskSkillEventFn)(void *user, const OskSkillEvent *e);

typedef struct OskPlayerSkills {
    f32 base[OSK_SKILL_COUNT];   /* base level (whole numbers unless a script set a fraction) */
    f32 mod[OSK_SKILL_COUNT];    /* script modifiers (Mod/Damage/RestoreActorValue) */
    f32 xp[OSK_SKILL_COUNT];     /* skill XP towards the next level */
    u8 boost[OSK_SKILL_COUNT];   /* race boosts included in base[] */
    u32 race;                    /* RACE form the boosts came from (0 = none) */
    u32 level;                   /* character level, >= 1 */
    f32 level_xp;                /* character XP towards the next level */
    OskSkillCurve curve[OSK_SKILL_COUNT];
    OskSkillGmst g;
    OskSkillEventFn on_event;    /* skill increases (HUD notification); optional */
    void *user;
    u32 perk_points;             /* not spent yet */
    u32 attribute_ups[3];        /* levels put into health, magicka, stamina */
    u32 trained;                 /* lessons paid for at this character level */
    u32 legendary[OSK_SKILL_COUNT]; /* times each skill was made Legendary at 100 */
    u32 perks[OSK_SKILLS_MAX_PERKS]; /* owned player PERK FormIDs (authoritative, mirrored with OskQuestSys) */
    u32 perk_count;
    u32 uses, skill_ups, level_ups; /* counters (logs, tests) */
    u32 rev;                     /* bumped on every change */
    /* Issue #9 (Part 3): Mod Skill Advance XP multipliers. The flags are rebuilt from BLES; xp_mult is in SKIL v4. */
    f32 xp_mult[OSK_SKILL_COUNT]; /* extra per-skill multiplier (<= 0 counts as 1.0) */
    u32 xp_stone_mask;            /* OSK_SKILL_STONE_* bitmask */
    u8 xp_rested;                 /* OSK_SKILL_RESTED_* */
    u8 xp_werewolf;               /* 1 = Lycanthropy (disables rested bonuses) */
    u8 xp_pad[2];
    u32 dragon_souls;             /* absorbed and not spent yet (SKIL v4) */
    f32 bless_mod[OSK_SKILL_COUNT]; /* transient skill bonuses from blessings/shrines (rebuilt from BLES; not saved in SKIL) */
    f32 fx_mod[OSK_SKILL_COUNT];    /* the same from worn enchantments, potions and abilities on the skill itself; not saved */
    const struct OskPerkOwner *perk_owner; /* osk_skills_set_perks; not saved */
    u8 using_skill;               /* 1 + the skill osk_skills_use is asking the perks about, else 0: the answer to condition
                                   * function 681 (EPModSkillUsage_IsAdvanceSkill), whose parameter is actor value 6 + skill */
} OskPlayerSkills;
/* The player's perk entries (NULL = none): "Modify Skill Use" on the XP of each use. While the owner has such an entry (the
 * stones and the rested perks are nothing else), it counts in place of osk_skills_set_xp_flags. */
void osk_skills_set_perks(OskPlayerSkills *s, const struct OskPerkOwner *o);

/* Skyrim.esm curves and GMSTs (the values osk-records reports for 'AVIF' / GMST; used without the table). */
void osk_skills_defaults(OskSkillCurve curve[OSK_SKILL_COUNT], OskSkillGmst *g);
/* Defaults, every skill at 15, level 1, no race. Keeps nothing. */
void osk_skills_init(OskPlayerSkills *s);
/* RACE DATA skill boosts (7 x (actor value, amount)) -> per-skill boosts. */
void osk_skills_race_boosts(const u8 race_skill_boosts[14], u8 out[OSK_SKILL_COUNT]);
/* New character: skills 15 + boost, no skill XP, modifiers cleared, level 1, character XP 0 (curves / GMSTs and the
 * event hook are kept). boost may be NULL (no race data). */
void osk_skills_new_character(OskPlayerSkills *s, u32 race, const u8 boost[OSK_SKILL_COUNT]);
/* Race change (race menu): base += new boost - old boost (progress kept, clamped 0..100). */
void osk_skills_set_race(OskPlayerSkills *s, u32 race, const u8 boost[OSK_SKILL_COUNT]);

/* improve_mult * level ^ curve + improve_offset (pure; level < 1 counts as 1). */
f32 osk_skill_xp_for_level(const OskSkillCurve *c, f32 level, f32 use_curve);
/* fXPLevelUpBase + level * fXPLevelUpMult (pure). */
f32 osk_skills_char_xp_for_level(const OskSkillGmst *g, u32 level);
f32 osk_skills_xp_needed(const OskPlayerSkills *s, int skill); /* at the current base level */
f32 osk_skills_level_xp_needed(const OskPlayerSkills *s);

/* A use worth `base_xp` (Skyrim's per-action base: weapon damage, magicka cost, damage blocked...). Returns the skill
 * XP gained (0 at 100 or for a bad skill). Applies active Standing Stone / Rested / custom XP multipliers.
 * Fires on_event per increase. */
f32 osk_skills_use(OskPlayerSkills *s, int skill, f32 base_xp);

/* Issue #9 (Part 3): Standing Stone & Rested skill XP multipliers (Skyrim LE Mod Skill Advance). */
enum {
    OSK_SKILL_STONE_WARRIOR = 1u << 0, /* One-Handed, Two-Handed, Archery, Block, Smithing, Heavy Armor (+20%) */
    OSK_SKILL_STONE_THIEF   = 1u << 1, /* Light Armor, Pickpocket, Lockpicking, Sneak, Alchemy, Speech (+20%) */
    OSK_SKILL_STONE_MAGE    = 1u << 2, /* Alteration, Conjuration, Destruction, Illusion, Restoration, Enchanting (+20%) */
    OSK_SKILL_STONE_LOVER   = 1u << 3, /* All 18 skills (+15%), mutually exclusive with Rested bonuses */
};
enum {
    OSK_SKILL_RESTED_NONE = 0,
    OSK_SKILL_RESTED = 1,         /* +5% */
    OSK_SKILL_WELL_RESTED = 2,    /* +10% */
    OSK_SKILL_LOVERS_COMFORT = 3, /* +15% */
};
/* Standing Stone group bit for skill 0..17 (WARRIOR / THIEF / MAGE, or 0 if invalid). */
u32 osk_skills_stone_group(int skill);
/* Sets Standing Stone bitmask, Rested tier, and Werewolf flag used by osk_skills_use(). */
void osk_skills_set_xp_flags(OskPlayerSkills *s, u32 stone_mask, int rested_tier, int is_werewolf);
/* Sets an extra XP multiplier for one skill (0..17) or all skills (skill < 0). Values <= 0 or NaN reset to 1.0. */
void osk_skills_set_xp_mult(OskPlayerSkills *s, int skill, f32 mult);
/* Effective Mod Skill Advance XP multiplier for `skill` (combines stones, rested/werewolf rules, and extra xp_mult). */
f32 osk_skills_xp_mult(const OskPlayerSkills *s, int skill);
/* ---- T-QUEST6: skill-use actions. Each action names its skill and Skyrim's base XP rule; the use mult / offset of
 * the skill's AVSK (records) then apply as in osk_skills_use. Base values are the Skyrim.esm / Update.esm GMSTs (loaded from
 * records by the app; osk_skill_usage_defaults holds the same values for runs without the table). */
typedef struct OskSkillUsage {
    f32 lockpick[5];      /* fSkillUsageLockPickVeryEasy / Easy / Average / Hard / VeryHard: 2 3 5 8 13 */
    f32 lockpick_broken;  /* fSkillUsageLockPickBroken 0.25 */
    f32 sneak_attack;     /* fSneakAttackSkillUsageMelee 30 */
    f32 sneak_attack_ranged; /* fSneakAttackSkillUsageRanged 2.5 */
    f32 sneak_per_second; /* fSkillUsageSneakPerSecond 0.625 */
    f32 tempering_mult;   /* fTemperingSkillUseMult 1 (Update.esm; Skyrim.esm 2) */
    f32 disenchant;       /* fDisenchantSkillUse 0.0025 */
    f32 recharge_mult;    /* fSkillUsageRechargeMult 0.0002 */
    f32 speech_mult;      /* GLOB SpeechSkillMult 75: a passed persuasion, threat or bribe */
} OskSkillUsage;
typedef enum OskSkillAction {
    OSK_SKA_ARCHERY_HIT = 0, /* Archery (Marksman): amount = damage dealt (as melee weapons) */
    OSK_SKA_SNEAK_ATTACK,    /* Sneak: an attack on a target that has not detected the player (amount unused) */
    OSK_SKA_SNEAK_UNSEEN,    /* Sneak: amount = seconds sneaking undetected near an observer */
    OSK_SKA_LOCK_PICKED,     /* Lockpicking: amount = lock level (Papyrus GetLockLevel: 1 / 25 / 50 / 75 / 100) */
    OSK_SKA_LOCKPICK_BROKEN, /* Lockpicking: a broken pick (amount unused) */
    OSK_SKA_SMITH_CREATE,    /* Smithing: amount = base XP the forge computes (no Skyrim.esm value: caller's rule) */
    OSK_SKA_SMITH_TEMPER,    /* Smithing: amount = value the improvement added (x fTemperingSkillUseMult) */
    OSK_SKA_ALCHEMY_CREATE,  /* Alchemy: amount = gold value of the potion / poison made */
    OSK_SKA_ENCHANT,         /* Enchanting: amount = base XP the enchanter computes (no Skyrim.esm value) */
    OSK_SKA_DISENCHANT,      /* Enchanting: amount = enchantment value (x fDisenchantSkillUse) */
    OSK_SKA_RECHARGE,        /* Enchanting: amount = charge restored (x fSkillUsageRechargeMult) */
    OSK_SKA_BARTER,          /* Speech: amount = gold of the transaction */
    OSK_SKA_SNEAK_ATTACK_RANGED, /* Sneak: ranged (bow/crossbow) sneak attack (fSneakAttackSkillUsageRanged = 2.5) */
    /* Speech checks that worked (FavorDialogueScript: AdvanceSkill("Speechcraft", SpeechSkillMult x the Speech skill));
     * amount = the player's Speech. The vanilla scripts advance the skill themselves: only for checks without one. */
    OSK_SKA_PERSUADE,
    OSK_SKA_INTIMIDATE,
    OSK_SKA_BRIBE,
    OSK_SKA_COUNT
} OskSkillAction;
void osk_skill_usage_defaults(OskSkillUsage *u);
/* Skill (0..17) and base XP of an action; returns the skill, -1 for a bad action. A lock level above 100 (key only)
 * is worth nothing. */
int osk_skill_action_base(const OskSkillUsage *u, OskSkillAction a, f32 amount, f32 *base_xp);
/* osk_skill_action_base + osk_skills_use. Returns the skill XP gained. */
f32 osk_skills_action(OskPlayerSkills *s, const OskSkillUsage *u, OskSkillAction a, f32 amount);

/* Speech checks by the game's settings (Skyrim.esm GMSTs). */
typedef struct OskSpeechGmst {
    f32 intimidate_conf[5];     /* fIntimidateConfidenceMultCowardly .. Foolhardy: 0 .5 1 1.5 100 */
    f32 intimidate_curve;       /* fIntimidateSpeechcraftCurve 1.5 */
    f32 bribe_scale;            /* fBribeScale 0.5 */
    f32 bribe_npc_level;        /* fBribeNPCLevelMult 0.1 */
    f32 bribe_speech;           /* fBribeSpeechcraftMult 0.1 */
    f32 bribe_curve;            /* fBribeCostCurve 1.4 */
    f32 bribe_morality;         /* fBribeMoralityMult 1 */
} OskSpeechGmst;
void osk_speech_defaults(OskSpeechGmst *g);
/* TESV.exe 0x6af180: player level x (1 + (speech - theirs) / 100) ^ 1.5 x perk_mult against their level x confidence
 * (0 cowardly .. 4 foolhardy). 1 = the actor gives in. */
int osk_speech_intimidate(const OskSpeechGmst *g, f32 pc_speech, u32 pc_level, f32 npc_speech, u32 npc_level, int confidence,
                          f32 perk_mult);
/* TESV.exe 0x6af030: 0.5 x (player level + 0.1 x theirs) x (1 + morality - 0.1 x (speech - theirs - 100)) ^ 1.4 gold
 * (morality 0 any crime .. 3 no crime), x perk_mult. */
s32 osk_speech_bribe_cost(const OskSpeechGmst *g, f32 pc_speech, u32 pc_level, f32 npc_speech, u32 npc_level, int morality,
                          f32 perk_mult);

/* Raw skill XP (already scaled; no use mult / offset). */
void osk_skills_add_xp(OskPlayerSkills *s, int skill, f32 xp);
/* Training: `levels` whole levels (each counts for character XP, skill XP reset). */
void osk_skills_increment(OskPlayerSkills *s, int skill, int levels);
/* SetActorValue: base = v (clamped 0..100), skill XP reset, no character XP. */
void osk_skills_set_base(OskPlayerSkills *s, int skill, f32 v);
/* Mod/Damage/RestoreActorValue: modifier += delta. */
void osk_skills_mod(OskPlayerSkills *s, int skill, f32 delta);

f32 osk_skills_value(const OskPlayerSkills *s, int skill); /* base + modifier, >= 0 */
f32 osk_skills_base(const OskPlayerSkills *s, int skill);
f32 osk_skills_progress(const OskPlayerSkills *s, int skill); /* skill XP / needed, 0..1 (0 at 100) */
f32 osk_skills_level_progress(const OskPlayerSkills *s);      /* character XP / needed, 0..1 */
int osk_skills_level_waiting(const OskPlayerSkills *s);       /* enough XP for the next level */
/* Takes the waiting level: attribute 0 health, 1 magicka, 2 stamina. Returns 0 when none waits. */
int osk_skills_level_up(OskPlayerSkills *s, int attribute);

/* A paid lesson. Returns 0 at 100 or after the character level's fifth. */
int osk_skills_train(OskPlayerSkills *s, int skill);

/* Authoritative player perk storage (independent of OskQuestSys KV capacity; mirrored into OskQuestSys by app.c). */
int osk_skills_has_perk(const OskPlayerSkills *s, u32 perk);
int osk_skills_add_perk(OskPlayerSkills *s, u32 perk);    /* 1 if added, 0 if invalid/duplicate/full */
int osk_skills_remove_perk(OskPlayerSkills *s, u32 perk); /* 1 if removed, 0 if not owned */
/* Legendary skill reset at 100: resets skill to 15, clears skill XP, refunds perk points for owned perks in
 * `tree_perks`, and increments legendary[skill]. Returns 1 on success, 0 if skill < 100. */
int osk_skills_make_legendary(OskPlayerSkills *s, int skill, const u32 *tree_perks, u32 tree_perk_count);

/* ---- save chunk 'SKIL' (OSKV container, engine/save). Absent (saves before T-SKILLS) = new character values for the
 * current race. Fields are appended in later versions; readers take the v1 prefix of a newer chunk. */
#define OSK_SKILLS_SAVE_CHUNK OSK_FOURCC('S', 'K', 'I', 'L')
#define OSK_SKILLS_SAVE_VERSION 4u
#define OSK_SKILLS_SAVE_V1 264u
typedef struct OskSkillsSave {
    u32 version;                 /* OSK_SKILLS_SAVE_VERSION */
    u32 race;
    u32 level;
    f32 level_xp;
    f32 base[OSK_SKILL_COUNT];
    f32 mod[OSK_SKILL_COUNT];
    f32 xp[OSK_SKILL_COUNT];
    u8 boost[OSK_SKILL_COUNT];
    u16 pad;
    u32 uses, skill_ups, level_ups;
    u32 perk_points, attribute_ups[3]; /* v2 */
    u32 trained;                       /* v3 */
    u32 dragon_souls;                  /* v4 */
    f32 xp_mult[OSK_SKILL_COUNT];      /* v4 */
} OskSkillsSave;                 /* 360 B */
void osk_skills_save_fill(const OskPlayerSkills *s, OskSkillsSave *out);
/* Validates (version >= 1, size >= v1, finite values, level >= 1) and applies. Returns 1, 0 = rejected (unchanged). */
int osk_skills_save_apply(OskPlayerSkills *s, const void *chunk, u32 size);

/* Optional companion save chunk 'PERK' (version 1: u32 perk_count, u32 perks[perk_count], u32 legendary[18]).
 * Absent on older saves -> perks stay synced from QUST KV_PERK. */
#define OSK_SKILLS_PERK_CHUNK OSK_FOURCC('P', 'E', 'R', 'K')
#define OSK_SKILLS_PERK_VERSION 1u
u32 osk_skills_perks_save_fill(const OskPlayerSkills *s, u32 *out, u32 cap_u32);
int osk_skills_perks_save_apply(OskPlayerSkills *s, const void *chunk, u32 size);

#ifdef __cplusplus
}
#endif

#endif
