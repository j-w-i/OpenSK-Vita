/* engine/combat (Agent G1): actor values (health/magicka/stamina + regen), Skyrim melee damage maths, hit detection
 * primitives and a small combatant registry. Pure C11, no allocation, no dependency on actor/game/gfx, so engine/actor
 * (NPC combat AI) and engine/game (player) can both call it.
 *
 * Formulas (docs/combat/README.md has the derivations and sources). GMST values come from records.osk ('GMST' table)
 * through osk_combat_gmst_set(); the defaults below are the values found in Skyrim LE's Skyrim.esm (read 2026-12-08)
 * unless marked [ENGINE] (setting not stored in the esm: engine default from UESP) or [ASSUMED].
 *   weapon damage   = base * lerp(fDamagePCSkillMin, fDamagePCSkillMax, skill/100) * (1 + power * fPowerAttackDefaultBonus)
 *   armour          = min(fMaxArmorRating, AR * fArmorScalingFactor + pieces * fArmorBaseFactor * 100) %
 *   fall damage     = 0 if water submersion >= 0.7; else ((h - fJumpFallHeightMin * height_scale) * mult) ^ exp
 *                     (PC: min=600, mult=0.1, exp=1.45; NPC: min=450, mult=0.1, exp=1.65; Cushioned halves in Heavy Armor)
 *   regen           = base * Rate% * RateMult% per second (TESV.exe): HealRate / MagickaRate / StaminaRate from the race
 *                     (and abilities), the *RateMult AVs (100 + enchantments, potions, perks). While the actor IS in combat
 *                     (enemies engaged, not "hit lately") Health is multiplied by AV CombatHealthRegenMult (0 for NPCs,
 *                     0.7 for the player from PCHealRateCombat), Magicka by fCombatMagickaRegenRateMult (0.33), Stamina
 *                     by fCombatStaminaRegenRateMult (0.35). Essential / protected NPCs out of combat mend
 *                     fEssentialNonCombatHealRateBonus (5) more health a second.
 *                     Delays: a loss pauses fDamaged<AV>RegenDelay (0.5 s; Health only when CombatHealthRegenMult is 0);
 *                     an action whose stamina cost empties the bar waits overdraft / regen-per-second; sprinting it empty
 *                     waits fOutOfBreathStaminaRegenDelay (3 s); every delay is capped by f<AV>RegenDelayMax (5 s)
 *   sprint drain    = fSprintStaminaDrainMult * (fSprintStaminaWeightBase + fSprintStaminaWeightMult * equip weight) /s
 *   power attack    = fStaminaAttackWeaponBase + weight * fStaminaAttackWeaponMult stamina
 *   block           = skillFactor = fArmorRatingBase (1.0) + (fArmorRatingMax (2.5) - 1.0) * (skill / 100);
 *                     shield: fShieldBaseFactor (0.45) + fShieldScalingFactor (0.20) * (skillFactor + shieldBonus) * shieldBaseAR * 0.01;
 *                     weapon: fBlockWeaponBase (0.30) + fBlockWeaponScaling (0.20) * skillFactor * weaponBaseDmg * 0.01;
 *                     multiplied by Shield Wall perk, then * fBlockPowerAttackMult (0.66) on power hits BEFORE clamping to
 *                     fPlayerMaxResistance (85%).
 *                     Stamina: fStaminaBlockBase (0) + fStaminaBlockStaggerMult (5.0) * hitStagger +
 *                              fStaminaBlockDmgMult (0.25) * blockedDmg * blockFactor.
 */
#ifndef OSK_COMBAT_H
#define OSK_COMBAT_H

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ game settings */
typedef struct OskCombatGmst {
    f32 damage_skill_min, damage_skill_max;   /* fDamagePCSkillMin [ENGINE 1.0], fDamagePCSkillMax 1.5 */
    f32 power_attack_bonus;                   /* fPowerAttackDefaultBonus 1 */
    f32 armor_scaling, armor_max, armor_base; /* fArmorScalingFactor 0.12, fMaxArmorRating 80, fArmorBaseFactor 0.03 */
    f32 fall_min, fall_mult, fall_exp;        /* fJumpFallHeightMin 600, Mult 0.1, Exponent 1.45 */
    f32 fall_min_npc, fall_mult_npc, fall_exp_npc; /* ...NPC 450, 0.1, 1.65 */
    f32 combat_regen_mult[3];                 /* Health uses AV CombatHealthRegenMult (0.7); Magicka 0.33, Stamina 0.35 */
    f32 damaged_regen_delay[3];               /* fDamagedHealthRegenDelay 0.5, Magicka 0.5, Stamina 0.5 */
    f32 stamina_regen_delay_max;              /* fStaminaRegenDelayMax [ENGINE 5] */
    f32 sprint_drain, sprint_weight_base, sprint_weight_mult; /* fSprintStaminaDrainMult 7, ...WeightBase 1, ...WeightMult 0.02 */
    f32 stamina_attack_base, stamina_attack_mult; /* fStaminaAttackWeaponBase 20, fStaminaAttackWeaponMult 1 */
    f32 block_max, block_weapon_base, block_weapon_scaling, block_weapon_mult; /* legacy fBlockMax 0.7; fBlockWeaponBase 0.3,
                                                fBlockWeaponScaling 0.2, legacy fBlockAmountWeaponMult 1 */
    f32 block_power_mult;                     /* fBlockPowerAttackMult 0.66 */
    f32 stamina_block_base, stamina_block_mult; /* fStaminaBlockBase 0, fStaminaBlockDmgMult 0.25 */
    f32 combat_distance;                      /* fCombatDistance 141 (melee reach = weapon reach * this) */
    u32 loaded;                               /* GMSTs applied from data */
    /* Skyrim LE verified block / resistance / stagger GMSTs */
    f32 armor_rating_base, armor_rating_max;  /* fArmorRatingBase 1.0, fArmorRatingMax 2.5 */
    f32 shield_base_factor, shield_scaling_factor; /* fShieldBaseFactor 0.45, fShieldScalingFactor 0.20 */
    f32 player_max_resistance;                /* fPlayerMaxResistance 85.0 (%) */
    f32 stamina_block_stagger_mult;           /* fStaminaBlockStaggerMult 5.0 */
    f32 dead_combat_health_regen;             /* unused Skyrim.esm fCombatHealthRegenRateMult sink */
    f32 power_attack_stamina_penalty;         /* fPowerAttackStaminaPenalty 2.0 (Skyrim.esm) */
    f32 bow_zoom_stamina_regen_delay;         /* fBowZoomStaminaRegenDelay 3.0 */
    f32 stamina_bash_base, stamina_power_bash_base; /* fStaminaBashBase 35, fStaminaPowerBashBase 55 (Skyrim.esm) */
    f32 shield_bash_min, shield_bash_max, shield_bash_pc_min, shield_bash_pc_max; /* fShieldBash[PC]Min / Max */
    f32 weapon_bash_min, weapon_bash_max, weapon_bash_pc_min, weapon_bash_pc_max; /* fWeaponBash[PC]Min / Max */
    f32 stagger_chance; /* iStaggerAttackChance 50 (%): a melee blow that gets through staggers this often */
    /* Difficulty, by OskDifficulty: damage the player takes / deals (Skyrim.esm; Legendary: Update.esm) */
    f32 diff_to_pc[6];                        /* fDiffMultHPToPC VE .5, E .75, N 1, H 1.5, VH 2, L 3 */
    f32 diff_by_pc[6];                        /* fDiffMultHPByPC VE 2, E 1.5, N 1, H .75, VH .5, L .25 */
    /* Stagger: exe defaults where Skyrim.esm has no record */
    f32 stagger_attack_base, stagger_attack_mult;       /* fStaggerAttackBase 0.5, fStaggerAttackMult 0.01 (x Block) */
    f32 stagger_shield, stagger_1h, stagger_2h;         /* fStaggerShieldMult 1, fStagger1WeapMult .2, 2WeapMult .5 */
    f32 stagger_recoiling, stagger_running, stagger_blocking; /* 1.5, 1.5, 0 */
    f32 stagger_min;                                    /* fStaggerMin 0 */
    f32 stagger_mass_base, stagger_mass_mult;           /* 0, 1 */
    f32 stagger_mass_offset_base, stagger_mass_offset_mult; /* 2.1, 0.15 */
    f32 stagger_player_mass;                            /* fStaggerPlayerMassMult 2.5 */
    f32 stagger_block_base, stagger_block_mult;         /* fStaggerBlockBase .001, fStaggerBlockMult .005 */
    f32 stagger_block_item_base, stagger_block_item_mult; /* fStaggerBlockAttackShieldBase .01, ...ShieldMult .001 */
    f32 stagger_ar_dagger, stagger_ar_1h, stagger_ar_2h, stagger_ar_bow; /* 5, 10, 15, 5 */
    f32 stagger_max_duration;                           /* fStaggerMaxDuration 3 s */
    f32 npc_skill_min, npc_skill_max;                   /* fDamageSkillMin 1, fDamageSkillMax 3: an NPC's weapon skill */
    f32 armor_pc_base, armor_pc_max;                    /* fArmorRatingPCBase 1, fArmorRatingPCMax 1.4: the player's armour skill */
    f32 regen_delay_max[3];                             /* fHealthRegenDelayMax 5, fMagickaRegenDelayMax 5; stamina: above */
    f32 essential_down_regen;                           /* fEssentialDownCombatHealthRegenMult 0.75 */
    f32 out_of_breath_delay;                            /* fOutOfBreathStaminaRegenDelay 3 (sprinted empty) */
    f32 essential_noncombat_heal;                       /* fEssentialNonCombatHealRateBonus 5 health/s */
} OskCombatGmst;

void osk_combat_gmst_defaults(OskCombatGmst *g);
/* Applies one float GMST by editor id (case-sensitive Skyrim name). Returns 1 if the name is used here. */
int osk_combat_gmst_set(OskCombatGmst *g, const char *name, f32 value);
/* Reads one back by editor id. Returns 1 if the name is used here. */
int osk_combat_gmst_get(const OskCombatGmst *g, const char *name, f32 *out);
/* Names of the GMSTs used (for loaders that look rows up by name hash). */
u32 osk_combat_gmst_count(void);
const char *osk_combat_gmst_name(u32 i);

/* ------------------------------------------------------------------ actor values */
enum { OSK_AV_HEALTH = 0, OSK_AV_MAGICKA = 1, OSK_AV_STAMINA = 2, OSK_AV_COUNT = 3 };

typedef struct OskActorValues {
    f32 cur[OSK_AV_COUNT];
    f32 base[OSK_AV_COUNT];
    f32 rate[OSK_AV_COUNT];   /* regen, percent of base per second (HealRate 0.7, MagickaRate 3, StaminaRate 5) */
    f32 delay[OSK_AV_COUNT];  /* seconds until regen resumes */
    f32 combat_health_regen_mult; /* AV CombatHealthRegenMult: 0 for an NPC (AV default), 0.7 for the player (PCHealRateCombat) */
    u8 combat_health_regen_set;   /* 1 when explicitly initialized (else the player's 0.7) */
    u8 essential_down;            /* in bleedout: mends in combat even when CombatHealthRegenMult is 0 */
    u8 in_combat;                 /* as of the last osk_av_regen (the stamina overdraft delay divides by the combat rate) */
    u8 essential;                 /* essential / protected NPC: fEssentialNonCombatHealRateBonus out of combat */
    f32 rate_mult_add[OSK_AV_COUNT]; /* HealRateMult / MagickaRateMult / StaminaRateMult above their 100 %: enchantments,
                                        potions, perks (0 = 100 %; -100 = no regen) */
} OskActorValues;

/* Defaults: rates 0.7/3/5 %/s (the human races' RACE DATA), RateMult 100 %, CombatHealthRegenMult 0 (an NPC's; the player
 * gets 0.7 from osk_pcombat_init / its PCHealRateCombat ability). */
void osk_av_init(OskActorValues *v, f32 health, f32 magicka, f32 stamina);
void osk_av_set_combat_health_regen(OskActorValues *v, f32 mult);
/* Health / magicka / stamina an actor gets back per second now (TESV.exe's regen rate, before delays). */
f32 osk_av_regen_per_sec(const OskActorValues *v, int av, int in_combat, const OskCombatGmst *g);
void osk_av_regen(OskActorValues *v, int in_combat, f32 dt, const OskCombatGmst *g);
/* Subtracts `amount` (clamped at 0) and starts the regen delay. Returns 1 when the value reached 0. */
int osk_av_damage(OskActorValues *v, int av, f32 amount, const OskCombatGmst *g);
/* An action's cost (attack, power attack, bash): as osk_av_damage, and when it empties the bar regen waits for the
 * overdraft to be paid back (overdraft / regen per second, at most f<AV>RegenDelayMax). */
int osk_av_spend(OskActorValues *v, int av, f32 amount, const OskCombatGmst *g);
/* Sprinting: as osk_av_damage, and running stamina out waits fOutOfBreathStaminaRegenDelay. */
int osk_av_drain_sprint(OskActorValues *v, f32 amount, const OskCombatGmst *g);
/* The regen delay a loss of `av` starts (fDamaged<AV>RegenDelay; Health only when CombatHealthRegenMult is 0), capped. */
f32 osk_av_damaged_delay(const OskActorValues *v, int av, const OskCombatGmst *g);
static inline f32 osk_av_fraction(const OskActorValues *v, int av) {
    return v->base[av] > 0.f ? v->cur[av] / v->base[av] : 0.f;
}

/* ------------------------------------------------------------------ formulas */
f32 osk_combat_weapon_damage(f32 base_damage, f32 skill, int power, const OskCombatGmst *g);
/* Unarmed damage: racial base + Fists of Steel (heavy gauntlet base AR) + Fortify Unarmed. Decoupled from 1H skill. */
f32 osk_combat_unarmed_damage(f32 race_unarmed_base, f32 heavy_gauntlet_base_ar, int fists_of_steel, f32 fortify_unarmed);
/* Default Skyrim LE racial unarmed base damage (Khajiit 22, Argonian 10, others 4). */
f32 osk_combat_race_unarmed_base(u32 race_form_id);
/* The same for anybody: an NPC's skill counts fDamageSkillMin..Max (1..3), the player's fDamagePCSkillMin..Max (1..1.5). */
f32 osk_combat_skill_factor(f32 skill, int npc, const OskCombatGmst *g);
/* What armour skill makes of a piece's rating: the player fArmorRatingPCBase..PCMax, others fArmorRatingBase..Max. */
f32 osk_combat_armor_skill_factor(f32 skill, int npc, const OskCombatGmst *g);
/* Fraction of damage removed by armour (0..fMaxArmorRating/100). */
f32 osk_combat_armor_reduction(f32 armor_rating, u32 pieces, const OskCombatGmst *g);
f32 osk_combat_fall_damage(f32 height, int npc, const OskCombatGmst *g);
/* Full Skyrim LE fall damage: deep water (>= 0.7 submersion) -> 0, height_scale scales min height, Cushioned halves. */
f32 osk_combat_fall_damage_ex(f32 height, int npc, f32 height_scale, f32 water_submersion, int cushioned_heavy_armor,
                              const OskCombatGmst *g);
f32 osk_combat_sprint_drain(f32 equip_weight, const OskCombatGmst *g);       /* stamina per second */
f32 osk_combat_power_attack_cost(f32 weapon_weight, const OskCombatGmst *g); /* stamina per power attack */
/* Full Skyrim LE power attack stamina cost: fPowerAttackStaminaPenalty * (base + weight * mult) * stance * attack_mult. */
f32 osk_combat_power_attack_cost_ex(f32 weapon_weight, f32 attack_stamina_mult, int stance_perk, const OskCombatGmst *g);
/* Backward-compatible block fraction (uses Iron Shield AR 20 / Iron Sword dmg 7 defaults). */
f32 osk_combat_block_fraction(f32 block_skill, int shield, int power_hit, const OskCombatGmst *g);
/* Exact Skyrim LE block formula:
 *   skillFactor = fArmorRatingBase + (fArmorRatingMax - fArmorRatingBase) * (block_skill * 0.01)
 *   Shield: fShieldBaseFactor + fShieldScalingFactor * (skillFactor + shield_bonus) * shield_base_ar * 0.01
 *   Weapon: fBlockWeaponBase + fBlockWeaponScaling * skillFactor * weapon_base_dmg * 0.01
 * Multiplies by shield_wall_mult, then * fBlockPowerAttackMult on power_hit BEFORE clamping to fPlayerMaxResistance (85%). */
f32 osk_combat_block_fraction_ex(f32 block_skill, int shield, f32 base_ar_or_dmg, f32 shield_bonus, f32 shield_wall_mult,
                                 int power_hit, const OskCombatGmst *g);
/* Bash damage before the attack data's multiplier (OSK_BASH_*) and perks: a share of what it is done with that grows with
 * the Block skill. item: the shield's armour rating, else the damage of the weapon in hand, <= 0 bare hands. */
#define OSK_BASH_DAMAGE 0.5f         /* RACE ATKD bashStart / bashPowerStart of every playable race: damage, stagger */
#define OSK_BASH_STAGGER 0.5f
#define OSK_POWER_BASH_DAMAGE 1.5f
#define OSK_POWER_BASH_STAGGER 1.5f
f32 osk_combat_bash_damage(int shield, f32 item, f32 block_skill, int npc, const OskCombatGmst *g);
f32 osk_combat_bash_cost(int power_bash);                          /* the Skyrim.esm defaults: 35 / 55 */
f32 osk_combat_bash_cost_ex(int power_bash, const OskCombatGmst *g); /* ... from the loaded GMSTs */

/* ------------------------------------------------------------------ difficulty */
typedef enum OskDifficulty {
    OSK_DIFF_NOVICE = 0, OSK_DIFF_APPRENTICE, OSK_DIFF_ADEPT, OSK_DIFF_EXPERT, OSK_DIFF_MASTER, OSK_DIFF_LEGENDARY, OSK_DIFF_COUNT
} OskDifficulty;
/* Health damage multiplier of a tier (out of range: the nearest one): to_player = what the player takes, else deals. */
f32 osk_combat_difficulty_mult(int tier, int to_player, const OskCombatGmst *g);
/* Sets osk_difficulty_dealt / osk_difficulty_taken. */
void osk_combat_set_difficulty(int tier, const OskCombatGmst *g);

/* ------------------------------------------------------------------ stagger (magnitude: 0.25 small .. 1 large) */
/* A hit: weapon stagger (DNAM) x the attack's stagger multiplier over the target's mass, less what a heavy target shrugs
 * off. mass = actor value Mass (1 for people). bow_bonus = actor value BowStaggerBonus, for bows and crossbows only. */
f32 osk_combat_stagger(f32 weapon_stagger, f32 attack_stagger_mult, f32 target_mass, int target_is_player, f32 bow_bonus,
                       const OskCombatGmst *g);
/* A bash: (base + Block skill x mult) x what it is done with (1 shield, 2 two-handed or bow, else 0) over the mass. */
typedef struct OskBashStagger {
    f32 block_skill, attack_stagger_mult, target_mass;
    u8 item;             /* 0 one-handed or nothing, 1 shield, 2 two-handed weapon or bow */
    u8 recoiling, running, blocking; /* the target */
} OskBashStagger;
f32 osk_combat_bash_stagger(const OskBashStagger *b, const OskCombatGmst *g);
/* What is left of a stagger when it is blocked with an item of rating `item_ar`. Never below 0. */
f32 osk_combat_stagger_blocked(f32 magnitude, f32 block_skill, f32 item_ar, f32 target_mass, const OskCombatGmst *g);
/* The rating a weapon (WEAP animation type) blocks stagger with. */
f32 osk_combat_stagger_weapon_ar(u32 anim_type, const OskCombatGmst *g);
f32 osk_combat_stagger_duration(f32 seconds, const OskCombatGmst *g); /* at most fStaggerMaxDuration */

/* ------------------------------------------------------------------ actor values that change a blow */
/* LeftWeaponSpeedMult / WeaponSpeedMult: 0 (the default) and below leave the weapon's own speed. */
static inline f32 osk_combat_weapon_speed(f32 weapon_speed, f32 speed_mult_av) {
    return (weapon_speed > 0.f ? weapon_speed : 1.f) * (speed_mult_av > 0.f ? speed_mult_av : 1.f);
}
/* BowSpeedBonus: how fast the world runs while the bow is zoomed (Steady Hand lowers it); 0 = fDefaultBowSpeedBonus, 1. */
static inline f32 osk_combat_bow_zoom_time(f32 bow_speed_bonus_av) { return bow_speed_bonus_av > 0.f ? bow_speed_bonus_av : 1.f; }
/* ReflectDamage: the share (0..1) of a blow that goes back to the attacker. Nothing shot or cast is reflected. */
static inline f32 osk_combat_reflect_fraction(f32 reflect_damage_av, int ranged) {
    return ranged || !(reflect_damage_av > 0.f) ? 0.f : reflect_damage_av >= 100.f ? 1.f : reflect_damage_av * 0.01f;
}
/* DragonRend: 1 while the shout holds the dragon down (it must land and cannot take off). */
static inline int osk_combat_dragonrend_grounds(f32 dragonrend_av) { return dragonrend_av > 0.f; }

/* ------------------------------------------------------------------ per-piece armor scaling */
typedef struct OskArmorPiece {
    f32 base_ar;      /* ARMO base armor rating (+ tempering) */
    u8 is_heavy;      /* 1 = Heavy Armor, 0 = Light Armor */
    u8 is_shield;     /* 1 = Shield (adds AR, does not count toward 4-piece body armor set perks) */
    u8 is_gauntlet;   /* 1 = Hands slot (supplies base AR for Fists of Steel when heavy) */
    u8 set_tag;       /* non-zero armor material/set tag for Matching Set check */
} OskArmorPiece;

typedef struct OskArmorCalcIn {
    f32 heavy_skill, light_skill;
    f32 juggernaut_mult;  /* 1.0..2.0 (0 => 1.0) */
    f32 agile_def_mult;   /* 1.0..2.0 (0 => 1.0) */
    u8 well_fitted;       /* +25% heavy AR if 4+ heavy non-shield pieces */
    u8 custom_fit;        /* +25% light AR if 4+ light non-shield pieces */
    u8 match_heavy;       /* +25% heavy AR if 4+ heavy non-shield pieces share set_tag */
    u8 match_light;       /* +25% light AR if 4+ light non-shield pieces share set_tag */
    u8 tower_of_strength; /* 50% stagger resist if 4+ heavy pieces */
    u8 reflect_blows;     /* 10% melee damage reflect if 4+ heavy pieces */
    u8 deft_movement;     /* 10% melee dodge chance if 4+ light pieces */
    u8 npc;               /* the wearer is not the player */
    const OskCombatGmst *gmst; /* NULL: the defaults */
} OskArmorCalcIn;

typedef struct OskArmorCalcOut {
    f32 total_ar;
    u32 total_pieces;
    u32 heavy_pieces, light_pieces; /* non-shield pieces */
    f32 heavy_gauntlet_base_ar;     /* highest heavy gauntlet base AR for Fists of Steel */
    f32 stagger_resist;             /* Tower of Strength */
    f32 reflect_chance;             /* Reflect Blows */
    f32 dodge_chance;               /* Deft Movement */
    u8 full_heavy, full_light;
    u8 matching_heavy, matching_light;
} OskArmorCalcOut;

void osk_combat_calc_armor(const OskArmorPiece *pieces, u32 count, const OskArmorCalcIn *in, OskArmorCalcOut *out);

/* ------------------------------------------------------------------ hit resolution */
typedef enum OskHitKind {
    OSK_HIT_MELEE = 0,  /* physical melee (weapon or unarmed) */
    OSK_HIT_ARROW = 1,  /* arrow/bolt: weapons CANNOT block arrows; shields block (0 dmg with Deflect Arrows) */
    OSK_HIT_FIRE = 2,   /* fire elemental (e.g. dragon breath): Magic/Fire resist + Ward + Elemental Protection */
    OSK_HIT_FROST = 3,  /* frost elemental */
    OSK_HIT_SHOCK = 4,  /* shock elemental */
    OSK_HIT_MAGIC = 5,  /* raw magic damage: Magic resist + Ward */
    OSK_HIT_BASH = 6,   /* shield / weapon / bow bash */
} OskHitKind;

typedef enum OskPowerAttackDir {
    OSK_PATK_NONE = 0,
    OSK_PATK_STANDING = 1,
    OSK_PATK_FORWARD = 2,
    OSK_PATK_SIDEWAYS = 3,
    OSK_PATK_BACKWARD = 4,
    OSK_PATK_SPRINT = 5,
    OSK_PATK_DUAL = 6,   /* osk_pcombat_power_mode(): both weapons (its ATKD event carries the Standing keyword) */
} OskPowerAttackDir;

typedef struct OskHit {
    f32 weapon_damage;   /* WEAP DATA damage (unarmed: RACE unarmed damage + Fists of Steel + Fortify Unarmed) */
    f32 skill;           /* attacker weapon skill 0..100 */
    u8 power;            /* power attack */
    u8 npc_attacker;     /* not the player: the weapon skill counts as an NPC's does (osk_combat_skill_factor) */
    u8 pad[2];
    /* Extended Skyrim LE hit attributes (zero-initialized = standard melee hit): */
    u8 kind;             /* OskHitKind */
    u8 power_dir;        /* OskPowerAttackDir */
    u8 unarmed;          /* 1 = unarmed (does NOT scale with One-Handed skill) */
    u8 disarm;           /* 1 = Disarming Bash proc */
    f32 stagger;         /* how hard it staggers whom it reaches unblocked (osk_combat_stagger / _bash_stagger); 0 not */
    f32 crit_damage;     /* WEAP CRDT critical bonus damage */
    f32 crit_chance;     /* 0..1 critical chance (Bladesman / Deep Wounds / Critical Shot / Critical Charge) */
    f32 crit_mult;       /* critical damage multiplier (0 => 1.0) */
    f32 armor_pen;       /* 0..0.75 armor ignore fraction (Bone Breaker / Skullcrusher) */
    f32 bleed_dps;       /* bleed damage per second (Hack and Slash / Limbsplitter) */
    f32 rng_roll;        /* optional deterministic (0,1] roll; 0 uses internal PRNG */
    f32 power_mult;      /* power attack damage multiplier from the race's attack data (ATKD damage mult: 2.0, dual-wield
                            1.5); 0 = 1 + fPowerAttackDefaultBonus. Only used when `power` is set */
    f32 hitzone_mult;    /* BPTD damage multiplier of the body part that was struck (0 = 1.0: unknown) */
    u8 hitzone;          /* OskHitZone */
    u8 crit_on_death;    /* CRDT flag: the critical's spell only when the hit kills */
    u8 crit_exact;       /* crit_damage is the final bonus, also when it is 0 (osk_cperk_prepare_hit) */
    u8 pad_z;
    u32 crit_spell;      /* CRDT SPEL, cast on the target by a critical hit; 0 none */
} OskHit;

typedef struct OskDefense {
    f32 armor_rating;    /* sum of worn ARMO armour ratings (shield included) */
    u32 armor_pieces;    /* worn armour pieces (fArmorBaseFactor per piece) */
    f32 block_skill;
    u8 blocking, shield; /* blocking: facing the attacker with block held */
    u8 deflect_arrows;   /* Deflect Arrows perk: arrows hitting raised shield deal 0 damage */
    u8 elem_protection;  /* Elemental Protection perk: raised shield cuts Fire/Frost/Shock damage by 50% */
    /* Extended Skyrim LE defense parameters (zero-initialized = safe defaults): */
    f32 shield_base_ar;  /* equipped shield base AR (0 => 20.0 fallback when shield != 0) */
    f32 weapon_base_dmg; /* equipped blocking weapon base dmg (0 => 7.0 fallback when !shield) */
    f32 shield_bonus;    /* bonus factor added to skillFactor for shield blocking */
    f32 shield_wall_mult;/* Shield Wall perk multiplier (0 => 1.0; ranks 1..5 = 1.20..1.40) */
    f32 magic_resist;    /* 0..85 (%) */
    f32 fire_resist;     /* 0..85 (%) */
    f32 frost_resist;    /* 0..85 (%) */
    f32 shock_resist;    /* 0..85 (%) */
    f32 ward_power;      /* active ward strength absorbing elemental/magic damage */
    f32 stagger_resist;  /* 0..1 (Tower of Strength = 0.5) */
    f32 reflect_chance;  /* 0..1 (Reflect Blows = 0.1) */
    f32 dodge_chance;    /* 0..1 (Deft Movement = 0.1) */
    f32 reflect_damage;  /* actor value ReflectDamage, %: this much of the health a melee blow takes is returned */
    f32 health_mult;     /* the difficulty: what is left of the blow at the very end counts this much (0 => 1.0) */
    f32 stagger_ar;      /* what it blocks a stagger with (0 => the shield's rating / fStagger1WeapAR) */
    f32 mass;            /* actor value Mass (0 => 1.0) */
} OskDefense;

typedef struct OskHitResult {
    f32 raw;             /* weapon/hit damage before defence (includes crit bonus) */
    f32 damage;          /* health removed */
    f32 blocked;         /* damage stopped by block / ward / elemental protection */
    f32 stamina;         /* stamina spent blocking */
    u8 killed, stagger, block_hit, guard_break; /* guard_break: blocking emptied the stamina */
    u8 critical;         /* 1 = critical hit triggered */
    u8 reflected;        /* 1 = reflect_damage goes back: Reflect Blows (then damage is 0), actor value ReflectDamage */
    u8 dodged;           /* 1 = Deft Movement dodged hit */
    u8 disarmed;         /* 1 = Disarming Bash disarmed target */
    f32 stagger_mag;     /* stagger duration/magnitude in seconds */
    f32 reflect_damage;  /* damage reflected back to attacker */
    u32 crit_spell;      /* the caller casts this spell on the target; 0 none */
} OskHitResult;

/* Applies the hit to `target`: block, then armour (or elemental/magic resist + ward + Elemental Protection). */
extern f32 osk_difficulty_dealt, osk_difficulty_taken; /* the difficulty: health anybody but the player loses / the player loses */
OskHitResult osk_combat_resolve(const OskHit *hit, const OskDefense *def, OskActorValues *target, const OskCombatGmst *g);

/* ------------------------------------------------------------------ hit detection */
/* Vertical capsule: feet position, radius, height (>= 2 * radius). */
typedef struct OskCombatCapsule {
    f32 feet[3];
    f32 radius, height;
    u32 id;
} OskCombatCapsule;

/* Squared distance between segments p0-p1 and q0-q1; s/t = parameters of the closest points (may be NULL). */
f32 osk_combat_seg_seg_dist2(const f32 p0[3], const f32 p1[3], const f32 q0[3], const f32 q1[3], f32 *s, f32 *t);
/* Segment a-b with radius r vs capsule. Returns 1 on overlap. */
int osk_combat_seg_capsule(const f32 a[3], const f32 b[3], f32 r, const OskCombatCapsule *c);
/* Swept blade: hilt/tip at the previous and current pose, interpolated over `steps` (>= 1) sub-steps. hit[i] set to 1
 * for capsules touched (left untouched otherwise). Returns the number of newly hit capsules. */
u32 osk_combat_sweep_blade(const f32 hilt0[3], const f32 tip0[3], const f32 hilt1[3], const f32 tip1[3], f32 blade_radius,
                           const OskCombatCapsule *caps, u32 n, u32 steps, u8 *hit);
/* Swing arc: capsules whose axis comes within `reach` of `origin` (horizontal), inside +-half_angle of `heading`
 * (radians, 0 = +Y, clockwise like Skyrim rz) and overlapping origin z +- 96. Sets hit[i]; returns the count. */
u32 osk_combat_arc_hits(const f32 origin[3], f32 heading, f32 reach, f32 half_angle, const OskCombatCapsule *caps, u32 n,
                        u8 *hit);
/* 3D pitch-aware swing arc (1st-person / aimed melee): respects vertical aim `pitch` (radians, > 0 looks up) and
 * 3D distance to capsule axis. Sets hit[i]; returns the number of newly hit capsules. */
u32 osk_combat_arc_hits_3d(const f32 origin[3], f32 heading, f32 pitch, f32 reach, f32 yaw_half_angle,
                           f32 pitch_half_angle, const OskCombatCapsule *caps, u32 n, u8 *hit);
/* 1 when `target` is within +-half_angle of the direction `heading` seen from `from` (blocking needs to face the hit). */
int osk_combat_facing(const f32 from[3], f32 heading, const f32 target[3], f32 half_angle);

/* ------------------------------------------------------------------ combatant registry (NPCs, keyed by ref id) */
#define OSK_COMBATANTS_MAX 64

enum { OSK_CBT_F_HOSTILE = 1u << 0, OSK_CBT_F_DEAD = 1u << 1, OSK_CBT_F_IN_COMBAT = 1u << 2, OSK_CBT_F_ESSENTIAL = 1u << 3,
       OSK_CBT_F_PROTECTED = 1u << 4 /* protected (not essential): mends faster out of combat */ };

/* RACE / NPC_ ATKD: what an attack makes of the weapon's damage and stagger. */
enum { OSK_ATTACK_LIGHT = 0, OSK_ATTACK_POWER, OSK_ATTACK_BASH };
typedef struct OskAttackData { f32 damage, stagger; } OskAttackData;
/* One attack of the list (its event and flags) added to the mean of its kind, weighted by its chance. armed: with a weapon
 * in hand; fists have events of their own ("H2H"). Attacks from the saddle, at a sprint and with the left hand are left
 * out. w: the weights so far. */
void osk_combat_attack_add(OskAttackData out[3], f32 w[3], const char *event, u32 flags, f32 chance, f32 damage, f32 stagger, int armed);
void osk_combat_attack_end(OskAttackData out[3], const f32 w[3]); /* a kind it has none of: 1 / 0, power 1.5 / 0.5, bash 0.5 / 0.5 */
typedef struct OskCombatant {
    u32 ref_id;              /* 0 = free slot */
    u32 flags;               /* OSK_CBT_F_* */
    OskActorValues av;
    OskDefense def;
    OskHit attack;           /* this combatant's own attack (weapon damage, skill) */
    f32 reach;               /* melee reach in units */
    f32 stagger_t;           /* seconds of stagger lockout left */
    f32 last_hit_t;          /* seconds since last hit taken (combat timeout) */
    u32 hits_taken;
    u32 foe, watch;          /* someone else this one fights; a dragon overhead it has its weapon out for (refs, 0 none) */
    u8 ranged, sees, target, close; /* a bow; what it shoots at is in view; whom it goes for now: 0 nobody 1 the player 2 foe 3 watch;
                                * strikes instead of shooting (cb_near) */
    f32 hello_at, chat_at, shout_at; /* when it may next greet, chat or taunt, shout (the app's clock) */
    f32 fight_at;            /* when it last fought */
    u8 fought, regen_done;   /* regen_done: its abilities' regen AVs are in av (app) */
    u16 aggro;               /* how near the player may come before it attacks, units (0 = as far as it sees); saved as it is */
    u32 seen;                /* osk_combatants_update tick of the last osk_combatant_add / _touch (eviction order) */
    f32 bleed_dps;           /* active bleed damage/s (Hack and Slash / Limbsplitter) */
    f32 bleed_t;             /* seconds of bleed remaining */
    f32 paralyze_t;          /* seconds of paralysis remaining */
    u32 ammo;                /* what its bow or crossbow shoots (AMMO) */
    f32 other_damage, other_reach; /* without its weapon (the race's); with it while `close` */
    f32 lost_t, far_t;       /* how long it has not noticed the player it fights / been too far from (osk_combat_lost) */
    f32 last_seen[3];        /* where the player was when it last did */
    u8 spots, searches, pad_l[2]; /* it sees the player (looked up now and then); it is searching */
    OskAttackData atk[3];    /* OSK_ATTACK_*: what its race's attack data makes of its blows (damage 0 = not looked up) */
} OskCombatant;

static inline int osk_combatant_staggered(const OskCombatant *c) { return c && (c->stagger_t > 0.f || c->paralyze_t > 0.f); }
static inline int osk_combatant_paralyzed(const OskCombatant *c) { return c && c->paralyze_t > 0.f; }
/* Applies stagger duration from an OskHitResult onto combatant c (respects existing longer stagger). */
void osk_combatant_apply_hit_stagger(OskCombatant *c, const OskHitResult *r);
/* Applies/refreshes a bleed DoT on combatant c (Hack and Slash / Limbsplitter). */
void osk_combatant_apply_bleed(OskCombatant *c, f32 dps, f32 duration);

/* A fight with someone who got away. notices: the player is seen or heard this frame. Returns what it does now. */
enum { OSK_LOST_FIGHTS = 0, OSK_LOST_SEARCHES, OSK_LOST_GIVES_UP };
#define OSK_LOST_AFTER_S 10.f   /* fCombatDetectionLostTimeLimit: it knows where the player is this long */
#define OSK_LOST_SEARCH_S 30.f  /* fCombatDetectionLostRemoveTime: and searches this long */
#define OSK_LOST_FAR 4096.f     /* fCombatDetectionLostRemoveDistance: farther than that ... */
#define OSK_LOST_FAR_S 60.f     /* ... for fCombatDetectionLostRemoveDistanceTime it gives up as well */
int osk_combat_lost(OskCombatant *c, int notices, f32 dist, const f32 player[3], f32 dt);

void osk_combatants_reset(void);
OskCombatant *osk_combatant_get(u32 ref_id);             /* NULL when not registered */
OskCombatant *osk_combatant_add(u32 ref_id);             /* existing or new (evicts the one not seen for longest, non-hostile first) */
void osk_combatant_touch(OskCombatant *c);               /* still around this tick: not a candidate for eviction */
/* Advances regen / timers of every combatant. */
void osk_combatants_update(f32 dt, const OskCombatGmst *g);
u32 osk_combatants_count(void);
OskCombatant *osk_combatant_at(u32 i);                   /* i < OSK_COMBATANTS_MAX, NULL when free */

/* ------------------------------------------------------------------ body part hit zones (BPTD) */
/* BPTD BPND part types (Skyrim.esm). Every base-game body part has damage multiplier 1.0, so nothing changes until a
 * mod (or a caller) sets another one. */
typedef enum OskHitZone {
    OSK_ZONE_NONE = 0,   /* not known */
    OSK_ZONE_TORSO,
    OSK_ZONE_HEAD,
    OSK_ZONE_EYE,
    OSK_ZONE_LIMB,       /* below the hips (a capsule cannot tell an arm from the chest) */
    OSK_ZONE_COUNT
} OskHitZone;
typedef struct OskBodyPartData {
    u32 form;                       /* BPTD form, 0 = the default body */
    f32 damage_mult[OSK_ZONE_COUNT]; /* BPND damage mult per zone */
    f32 head_frac, hip_frac;        /* capsule height fractions: above = head, below = legs */
} OskBodyPartData;
void osk_combat_bptd_default(OskBodyPartData *b);
/* Zone of a world point on a capsule (arrow impact, blade contact). */
OskHitZone osk_combat_hitzone_at(const OskBodyPartData *b, const OskCombatCapsule *c, const f32 point[3]);
/* Stores the zone and its multiplier in the hit (b NULL = default body). */
void osk_combat_apply_hitzone(OskHit *h, const OskBodyPartData *b, OskHitZone zone);

/* 1 when the blow would kill: resolves it on copies, leaving `target` and the PRNG as they were, so that the real
 * osk_combat_resolve() right after it gives the same result. */
int osk_combat_would_kill(const OskHit *hit, const OskDefense *def, const OskActorValues *target, const OskCombatGmst *g,
                          OskHitResult *out);

/* ------------------------------------------------------------------ brawls (DGIntimidateQuest) */
#define OSK_BRAWL_YIELD_FRAC 0.10f  /* the loser goes down at this fraction of health instead of dying */
#define OSK_BRAWL_LEAVE_DIST 4096.f /* walking away this far ends it (the quest ends on a location change) */
typedef enum OskBrawlState {
    OSK_BRAWL_NONE = 0,
    OSK_BRAWL_ACTIVE,
    OSK_BRAWL_WON,       /* quest stage 15: the opponent yields */
    OSK_BRAWL_LOST,      /* stage 180: the player went down */
    OSK_BRAWL_FORFEIT,   /* stage 150: weapon, projectile, spell or shout: assault is reported, the fight is real now */
    OSK_BRAWL_ABORTED    /* stage 200: someone else joined in, or the player left */
} OskBrawlState;
/* What a blow in the brawl was made with. */
enum { OSK_BRAWL_HIT_FISTS = 0, OSK_BRAWL_HIT_WEAPON, OSK_BRAWL_HIT_PROJECTILE, OSK_BRAWL_HIT_SPELL, OSK_BRAWL_HIT_SHOUT };
typedef struct OskBrawl {
    u32 opponent;        /* ref of the opponent */
    u8 state;            /* OskBrawlState */
    u8 by_player;        /* FORFEIT: 1 = the player broke the rules (assault), 0 = the opponent did */
    u8 pad[2];
    f32 t;               /* seconds since it began */
} OskBrawl;
static inline int osk_combat_brawl_active(const OskBrawl *b) { return b && b->state == OSK_BRAWL_ACTIVE; }
/* 1 when `ref` is the opponent of a brawl that is on: no crime, no death (check before reporting assault / murder). */
static inline int osk_combat_brawl_with(const OskBrawl *b, u32 ref) { return osk_combat_brawl_active(b) && b->opponent == ref; }
int osk_combat_brawl_start(OskBrawl *b, u32 opponent_ref); /* 0 when one is already on */
/* A blow (or spell) has been resolved: attacker / victim refs (0x14 or 0 = the player), how it was made, the victim's
 * values after it. Health never falls below the yield level while the brawl is on; r->killed is cleared. Returns the new state. */
OskBrawlState osk_combat_brawl_check(OskBrawl *b, u32 attacker, u32 victim, int how, OskActorValues *victim_av, OskHitResult *r);
/* Once a frame while active: dist = between the two. */
OskBrawlState osk_combat_brawl_update(OskBrawl *b, f32 dt, f32 dist);
typedef struct OskBrawlResult {
    u8 state;            /* how it ended */
    u8 player_won;       /* "Brawls Won" +1 */
    u8 report_assault;   /* the player forfeited: assault bounty + real hostility */
    u8 opponent_hostile; /* the opponent goes on fighting for real */
} OskBrawlResult;
/* Ends the brawl, whatever its state (an active one is ABORTED), restores both to at least the yield health. */
OskBrawlResult osk_combat_brawl_end(OskBrawl *b, OskActorValues *player, OskActorValues *opponent);

/* ------------------------------------------------------------------ killmoves */
typedef enum OskKillKind {
    OSK_KILL_MELEE_1H = 0, OSK_KILL_MELEE_2H, OSK_KILL_MELEE_DUAL, OSK_KILL_UNARMED, OSK_KILL_BEAST, OSK_KILL_RANGED, OSK_KILL_MAGIC
} OskKillKind;
/* GLOBs of Skyrim.esm (there is no fKillMoveRandom GMST): KillMove 1, KillMoveRandom 50, DecapitationChance 40,
 * 1stPKillCam 0. The killmove idles need the target within 35 degrees of the attacker's facing. */
typedef struct OskKillmoveCfg {
    f32 random_pct;      /* KillMoveRandom 50 (0x0005159D) */
    f32 decap_pct;       /* DecapitationChance 40 (0x00000ECA) */
    f32 facing_deg;      /* 35 */
    f32 melee_range;     /* units between the two */
    f32 ranged_min_dist; /* 768 (RangedKill paths) */
    f32 health_frac;     /* 0 = only a blow that kills; > 0 = also one that leaves less than this fraction */
    u8 enabled;          /* KillMove 1 (0x00100F19) */
    u8 melee, ranged, magic; /* kinds with a kill cam */
} OskKillmoveCfg;
void osk_combat_killmove_defaults(OskKillmoveCfg *c);
/* By GLOB / GMST name (KillMove, KillMoveRandom, DecapitationChance, fKillMoveRandom for mods). 1 when used. */
int osk_combat_killmove_set(OskKillmoveCfg *c, const char *name, f32 value);

typedef struct OskKillmoveIn {
    u8 kind;             /* OskKillKind */
    u8 lethal;           /* osk_combat_would_kill() */
    u8 other_hostiles;   /* enemies still fighting besides the target: > 0 = not the last one */
    u8 essential, ghost, no_decap; /* target: essential / protected, IsGhost, ActorTypeNoDecapitate keyword (KYWD) */
    u8 decap_perk;       /* Savage Strike (1H) / Devastating Blow (2H) */
    u8 bladed;           /* sword, axe, greatsword, battleaxe */
    u8 target_busy;      /* already in a killmove, bleeding out, mounted, swimming, ragdolling */
    u8 pad[3];
    f32 attacker[3], heading, target[3];
    f32 health_after_frac; /* of the target, when not lethal */
    f32 roll_play, roll_decap; /* (0,1] for tests; 0 = internal PRNG */
} OskKillmoveIn;
typedef enum OskKillmoveWhy {
    OSK_KM_PLAY = 0, OSK_KM_OFF, OSK_KM_NOT_LETHAL, OSK_KM_NOT_LAST, OSK_KM_TARGET, OSK_KM_POSITION, OSK_KM_CHANCE
} OskKillmoveWhy;
typedef struct OskKillmoveOut {
    u8 play, decapitate, why, path; /* why: OskKillmoveWhy; path: OskCamPathId */
} OskKillmoveOut;
/* Evaluates one blow. Cheap: called only for blows of the player that would kill. */
int osk_combat_killmove_eval(const OskKillmoveCfg *c, const OskKillmoveIn *in, OskKillmoveOut *out);

/* ------------------------------------------------------------------ kill camera (CAMS shots in a CPTH path) */
enum { OSK_CAM_ACT_SHOOT = 0, OSK_CAM_ACT_FLY, OSK_CAM_ACT_HIT, OSK_CAM_ACT_ZOOM };
enum { OSK_CAM_AT_ATTACKER = 0, OSK_CAM_AT_PROJECTILE, OSK_CAM_AT_TARGET, OSK_CAM_AT_LEAD };
typedef struct OskCamShot {
    u8 action, location, target, flags; /* CAMS DATA @0 @4 @8 @12 */
    f32 player_time, target_time, global_time; /* time multipliers, DATA @16 @20 @24 */
    f32 max_s, min_s;                   /* DATA @28 @32, real seconds */
    f32 between;                        /* target percent between actors, DATA @36 */
    f32 offset[3];                      /* camera place: right, back (away from the target), up of the located actor,
                                           in units [ASSUMED: the shots' camera NIFs are not converted] */
} OskCamShot;
typedef struct OskCamPath { const OskCamShot *shots; u32 count; } OskCamPath;
typedef enum OskCamPathId {
    OSK_CAMPATH_NONE = 0, OSK_CAMPATH_MELEE_FRONT, OSK_CAMPATH_MELEE_LEFT, OSK_CAMPATH_MELEE_RIGHT, OSK_CAMPATH_RANGED,
    OSK_CAMPATH_MAGIC, OSK_CAMPATH_PLAYER_DEATH, OSK_CAMPATH_COUNT
} OskCamPathId;
const OskCamPath *osk_combat_cam_path(OskCamPathId id); /* the Skyrim.esm shots (KillCam_*, RangedKill*, PlayerDeathDefault*) */

#define OSK_KILLMOVE_MAX_S 10.f /* fKillMoveMaxDuration */
typedef struct OskKillcam {
    u8 active, hit, done, path_id;
    u32 shot;
    const OskCamPath *path;
    f32 shot_t, total_t;
    f32 eye[3], look[3];            /* smoothed camera */
    f32 global_time, player_time, target_time; /* multipliers for this frame (1 when inactive) */
    u32 target_ref;
} OskKillcam;
typedef struct OskKillcamIn {
    f32 dt;                         /* real seconds (not slowed) */
    f32 attacker[3], target[3], projectile[3]; /* chest positions */
    u8 hit;                         /* the blow / arrow has landed */
    u8 finished;                    /* the killmove animation is over */
    u8 projectile_valid, pad;
} OskKillcamIn;
static inline int osk_killcam_active(const OskKillcam *k) { return k->active; } /* the only cost without a kill cam */
void osk_killcam_start(OskKillcam *k, const OskCamPath *path, u32 target_ref, const f32 eye[3], const f32 look[3]);
/* 1 while the camera is the kill cam's (eye / look / time multipliers are valid). */
int osk_killcam_update(OskKillcam *k, const OskKillcamIn *in);
void osk_killcam_stop(OskKillcam *k);

#ifdef __cplusplus
}
#endif

#endif
