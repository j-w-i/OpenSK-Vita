/* engine/magic (Agent M1): data-driven spells and shouts for the player. Pure C11 over engine/combat, no allocation,
 * no dependency on actor/gfx/audio: the app connects targets, world raycasts and sounds through OskMagicHooks, and
 * draws the visuals that engine/magic/magic_fx.h builds from this state.
 *
 * Model (docs/magic/README.md has sources and measurements):
 *  - OskMagicSpell / OskMagicShout are resolved from records.osk (SPEL, MGEF, PROJ, LIGH, SHOU, WOOP) by magic_data.c.
 *  - A spell sits in one hand (left or right; shouts in the voice slot). Holding the hand's button casts it:
 *      fire and forget: charge for SPIT charge time, release when charged -> cast (cost paid on release);
 *      concentration:   casts while held, cost drained per second, stops when magicka runs out.
 *  - Delivery: self (caster), aimed (by the MGEF's projectile: missile = travelling projectile, flame = short stream,
 *    beam = hitscan, cone = expanding wave), contact (treated as a short stream).
 *  - Effects (MGEF archetypes): value modifiers on health/magicka/stamina (detrimental = damage, reduced by the
 *    target's resistance; restore otherwise), dual value modifiers (second AV * weight), taper (lingering damage =
 *    magnitude * taper weight * (1 - t / taper duration) ^ taper curve a second: Skyrim's "burn"), Light (point light on the caster for the
 *    duration), Stagger (hit event with magnitude: they stagger where they stand). All 47 archetypes of TESV.exe's table are handled;
 *    those that change the world (disarm, lock, summon, forms, ...) reach the app as an OskMagicSpecialEvent.
 *  - Conditions: the MGEF / SPEL conditions Skyrim.esm uses on spell effects are compiled into a gate per effect
 *    (magic_data.c: perk, health below, chance, creature type, player, interior); an effect whose conditions are not in
 *    that table stays skipped.
 *  - Dual casting (checked in TESV.exe): cost * fMagicDualCastingCostMult; fMagicDualCastingEffectivenessBase multiplies
 *    the magnitude of effects flagged "power affects magnitude" and the duration of those flagged "power affects
 *    duration"; fMagicDualCastingTimeMult scales the charge time.
 *  - Cost: sum of the effects' costs (osk_magic_effect_cost), SPIT's only when set by hand (TESV.exe 0x406ef0), *
 *    (1 - (skill * fMagicCasterPCSkillCostBase) ^ fMagicPCSkillCostScale), GMSTs 0.0025 / 0.65 from Skyrim.esm.
 *  - Resistance: damage * (1 - min(resist, max)/100) * (1 - min(magic resist, max)/100), max = fPlayerMaxResistance
 *    [ENGINE 85, not in Skyrim.esm].
 *  - Shouts: voice slot, word level by hold time, SHOU recovery seconds per level as cooldown.
 * Budgets: fixed pools (OSK_MAGIC_MAX_*); one update is O(hands * targets + projectiles * targets + active effects). */
#ifndef OSK_MAGIC_H
#define OSK_MAGIC_H

#include "combat/combat.h"
#include <osk/records_ext.h>
#include <osk/records_magic.h>
#include <osk/utf8.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_MAGIC_MAX_EFFECTS 8    /* Skyrim.esm's largest spell has 8 */
#define OSK_MAGIC_MAX_ACTIVE 64
#define OSK_MAGIC_ACTOR_ACTIVE 16   /* per actor: past it the effect nearest its end makes room */
#define OSK_MAGIC_ACTIVE_BUCKETS 32 /* actor hash -> live effect count: queries on an actor without effects cost one read */
#define OSK_MAGIC_EFFECT_KW 4
#define OSK_MAGIC_MAX_HAZARDS 40
#define OSK_MAGIC_MAX_SHADERS 16
#define OSK_MAGIC_GUIDE_MAX 44      /* iMagicGuideWaypoints (Skyrim.esm) */
#define OSK_MAGIC_MAX_PROJ 16
#define OSK_MAGIC_MAX_TARGETS 64
#define OSK_MAGIC_WAVE_HITS 16
#define OSK_MAGIC_WAITS 24          /* powers used up, each with its own time (TESV.exe 0x6e9550, 0x6e9670) */

enum { OSK_MAGIC_HAND_LEFT = 0, OSK_MAGIC_HAND_RIGHT = 1, OSK_MAGIC_HANDS = 2 };
/* visual families (magic_fx palettes) */
enum { OSK_MAGIC_FX_NONE = 0, OSK_MAGIC_FX_FIRE, OSK_MAGIC_FX_FROST, OSK_MAGIC_FX_SHOCK, OSK_MAGIC_FX_HEAL,
       OSK_MAGIC_FX_LIGHT, OSK_MAGIC_FX_FORCE, OSK_MAGIC_FX_WARD, OSK_MAGIC_FX_ALTERATION, OSK_MAGIC_FX_CONJURE,
       OSK_MAGIC_FX_ILLUSION, OSK_MAGIC_FX_GENERIC, OSK_MAGIC_FX_COUNT };
/* resistances (Skyrim actor values 41 fire, 42 shock, 43 frost, 44 magic: the MGEF resist_av of the starter set) */
enum { OSK_MAGIC_RES_FIRE = 0, OSK_MAGIC_RES_SHOCK = 1, OSK_MAGIC_RES_FROST = 2, OSK_MAGIC_RES_MAGIC = 3,
       OSK_MAGIC_RES_POISON = 4, OSK_MAGIC_RES_DISEASE = 5, OSK_MAGIC_RES_COUNT = 6 };
#define OSK_AVI_HEALTH 24
#define OSK_AVI_MAGICKA 25
#define OSK_AVI_STAMINA 26
#define OSK_AVI_SPEED_MULT 30
#define OSK_AVI_RESIST_FIRE 41
#define OSK_AVI_RESIST_MAGIC 44
#define OSK_AVI_ALTERATION 18
#define OSK_AVI_RESTORATION 22

/* Archetypes of TESV.exe's table (0xe39400, 47 entries) that records_magic.h does not name. */
enum { OSK_MGEF_ARCH_DARKNESS = 13, OSK_MGEF_ARCH_NIGHT_EYE = 14, OSK_MGEF_ARCH_WEREWOLF_FEED = 26, OSK_MGEF_ARCH_WEREWOLF = 36,
       OSK_MGEF_ARCH_SPAWN_SCRIPTED_REF = 43, OSK_MGEF_ARCH_VAMPIRE_LORD = 46, OSK_MGEF_ARCH_COUNT = 47 };

typedef struct OskMagicGmst {
    f32 skill_cost_base;     /* fMagicCasterPCSkillCostBase 0.0025 */
    f32 skill_cost_scale;    /* fMagicPCSkillCostScale 0.65 */
    f32 max_resist;          /* fPlayerMaxResistance [ENGINE 85] */
    f32 light_forward, light_side, light_height; /* fMagicLightForwardOffset 13, SideOffset -28, HeightOffset -60 */
    f32 magicka_regen_delay; /* fDamagedMagickaRegenDelay 0.5 (regen pause while casting) */
    f32 dual_cost_mult;      /* fMagicDualCastingCostMult 2.8 */
    f32 dual_effect_mult;    /* fMagicDualCastingEffectivenessBase 2.2 */
    f32 dual_time_mult;      /* fMagicDualCastingTimeMult 1.0: charge time of a dual cast */
    f32 ward_angle;          /* fWardAngleForExplosions 90 deg (45 deg half-angle; TESV.exe) */
    f32 npc_cost_mult;       /* fMagicCasterSkillCostMult 0.5 */
    f32 npc_cost_base;       /* fMagicCasterSkillCostBase 0.005 */
    f32 npc_cost_scale;      /* fMagicSkillCostScale 0.5 */
    u32 loaded;
    /* appended: Telekinesis, Clairvoyance, barriers, Grab Actor (exe defaults where Skyrim.esm has no record) */
    f32 tk_distance;         /* fMagicTelekinesisBaseDistance 2100 */
    f32 tk_distance_min;     /* fMagicTelekinesisDistanceMin 64 */
    f32 tk_throw;            /* fMagicTelekinesisThrow 1000 */
    f32 tk_damage_base;      /* fMagicTelekinesisDamageBase 5 */
    f32 tk_damage_mult;      /* fMagicTelekinesisDamageMult 1 */
    f32 tk_dual_damage;      /* fMagicTelekinesisDualCastDamageMult 2 */
    f32 tk_dual_throw;       /* fMagicTelekinesisDualCastThrowMult 2 */
    f32 guide_spacing;       /* fMagicGuideSpacing 46 */
    f32 barrier_spacing;     /* fMagicBarrierSpacing 25 */
    f32 hazard_spacing;      /* fHazardSpacingMult 0.8 */
    f32 hazard_interval;     /* fHazardMinimumSpawnInterval 0.1 */
    f32 barrier_height;      /* fMagicBarrierHeight 500 */
    f32 grab_range;          /* fMagicGrabActorRange 750 */
    f32 grab_draw_speed;     /* fMagicGrabActorDrawSpeed 100 */
    f32 grab_min_distance;   /* fMagicGrabActorMinDistance 90 */
    f32 grab_throw;          /* fMagicGrabActorThrowForce 25 */
    /* appended: the other half of the dual casting and cost formulas, dispelling, summons, the player's share of Slow Time */
    f32 pc_cost_mult;        /* fMagicCasterPCSkillCostMult 1 */
    f32 dual_cost_base;      /* fMagicDualCastingCostBase 0 */
    f32 dual_time_base;      /* fMagicDualCastingTimeBase 0 */
    f32 dispel_mult;         /* fMagicDispelMagnitudeMult 5 */
    f32 max_summons;         /* iMaxSummonedCreatures 1 */
    f32 player_slow_mult;    /* fVATSPlayerMagicTimeSlowdownMult 0.6 */
    f32 tk_distance_mult;    /* fMagicTelekinesiDistanceMult (sic) 1 */
    /* appended: the pause a spell's damage starts (TESV.exe: Health's only for who has no CombatHealthRegenMult) */
    f32 health_regen_delay;  /* fDamagedHealthRegenDelay 0.5 */
    f32 stamina_regen_delay; /* fDamagedStaminaRegenDelay 0.5 */
    /* TESV.exe FUN_006eb6c0: a shout let go before time 1 is its first word; held on, "Fus..." is said and it is two words at
     * least, let go before time 2; held until then it goes off by itself with every word that is known. */
    f32 shout_time1, shout_time2; /* fShoutTime1 0.2, fShoutTime2 0.9 */
    f32 regen_delay_max;     /* fHealthRegenDelayMax / fMagickaRegenDelayMax / fStaminaRegenDelayMax 5 */
} OskMagicGmst;
void osk_magic_gmst_defaults(OskMagicGmst *g);
int osk_magic_gmst_set(OskMagicGmst *g, const char *name, f32 value); /* 1 if used */
u32 osk_magic_gmst_count(void);
const char *osk_magic_gmst_name(u32 i);

typedef struct OskMagicLightDef {
    u32 form;
    f32 radius;
    f32 rgb[3];              /* linear 0..1 * fade */
} OskMagicLightDef;

typedef struct OskMagicProjDef {
    u32 form;
    u16 flags, type;         /* OSK_PROJ_* */
    f32 speed, range, gravity, radius, cone_spread, impact_force;
    u32 sound;               /* in-flight SNDR */
    OskMagicLightDef light;
    /* appended: one that lies where it lands until something comes this near (a rune), and the explosion it ends in */
    f32 proximity, blast;
    u32 pad_blast;
    f32 fade;                /* seconds what stays of it takes to go */
} OskMagicProjDef;

/* What an impact leaves on what is hit (IPDS -> IPCT -> TXST): a picture, its least and greatest width and height. */
typedef struct OskMagicMark {
    u64 texture;             /* osk_path_key, 0 none */
    f32 w[2];                /* its size, both ways: least, greatest */
    f32 apart;               /* not where another is this near (OskCsndImpact.mark_near); 0 anywhere */
    f32 pad;
    u8 color[3], flags;      /* flags: 8 the whole texture, else one of its four pictures */
    u32 look;                /* OskCsndImpact.look, 0: goes by the texture */
} OskMagicMark;

/* Condition gate of an effect (compiled from its CTDAs). need / not: OSK_MTGT_* creature type bits of the target. */
enum { OSK_MGATE_WITHOUT_PERK = 0x1, /* the perk must be absent (the plain variant of an upgraded effect) */
       OSK_MGATE_NOT_PLAYER = 0x2, OSK_MGATE_INTERIOR = 0x4, OSK_MGATE_EXTERIOR = 0x8, OSK_MGATE_PERSON = 0x10,
       OSK_MGATE_NOT_PERSON = 0x20,
       OSK_MGATE_ENEMY = 0x40 }; /* Detect Life / Dead: the effect that shows enemies only */
typedef struct OskMagicGate {
    u32 perk;                /* PERK of the caster, 0 none */
    u8 health_below;         /* percent of the target's health, 0 none */
    u8 chance;               /* percent, 0 = always */
    u8 need, deny;           /* any of need / none of deny */
    u8 flags;                /* OSK_MGATE_* */
    u8 on;                   /* 1 = evaluate */
    u8 pad[2];
} OskMagicGate;

typedef struct OskMagicEffect {
    u32 mgef, flags;         /* OSK_MGEF_F_* */
    u8 archetype, cast_type, delivery, skipped; /* skipped: conditioned (perk-gated) */
    s16 av, second_av, resist_av, skill;
    f32 magnitude, duration;
    u32 area;
    f32 base_cost, second_av_weight, taper_weight, taper_curve, taper_duration;
    u32 assoc, projectile, casting_light;
    u32 sounds[OSK_MGEF_SND_COUNT];
    /* appended */
    u32 keywords[OSK_MAGIC_EFFECT_KW];
    u32 hit_shader, enchant_shader; /* EFSH */
    u32 dual_cast;           /* DUAL */
    OskMagicGate gate;
    u8 keyword_n, from_record; /* from_record: the POWER_* flags are known, so a dual cast follows them exactly */
    u8 asks, index;          /* 1 its MGEF, 2 its place in the spell has conditions in 'EFCD': hooks.holds; its number there */
    f32 xp;                  /* skill experience of one use (concentration: per second), TESV.exe 0x4098a0: the effect's own
                              * cost (not above a cost set by hand) x MGEF skill usage multiplier */
    u32 item;                /* the spell, enchantment, potion it is an effect of */
} OskMagicEffect;

struct OskMagicHazardDef;

typedef struct OskMagicSpell {
    u32 form_id;
    char name[OSK_NAME_LEN];
    u8 type, cast_type, delivery, fx;
    u32 equip;               /* ETYP form (OSK_EQUP_*) */
    u32 flags;
    f32 charge_time;
    f32 range;               /* SPIT, feet: how far away a rune or a summon goes (0: 5000 units) */
    f32 base_cost;           /* cost (concentration: per second): the sum of the effects' costs, or SPIT's when it is set by hand */
    s16 skill;               /* skill actor value of its costliest effect (-1 none) */
    u16 effect_count;
    u32 min_skill;           /* MGEF minimum skill tier (0 Novice, 25 Apprentice, 50 Adept, 75 Expert, 100 Master) */
    OskMagicEffect effects[OSK_MAGIC_MAX_EFFECTS];
    OskMagicProjDef proj;    /* first applied effect's projectile (form 0: none) */
    OskMagicLightDef hand_light;   /* casting light of the first applied effect */
    OskMagicLightDef effect_light; /* Light archetype: the LIGH placed on the caster */
    u32 sounds[OSK_MGEF_SND_COUNT];
    /* issue #4: the game's own art for the first applied effect, osk_path_key of the models (0 none): casting art in the
     * hand, hit art (self/ward/aura), the projectile's model, the impact set's model, the explosion's model. `art` (set
     * by the app when it can draw them) turns magic_fx's stand-in glow off for this spell. */
    u64 art_hand, art_hit, art_proj, art_impact, art_expl;
    u64 art_body;            /* hit art of the equip ability: about the caster while it is cast */
    f32 dual_scale;          /* MGEF dual_cast_scale (default 1.0) */
    u8 art;                  /* OSK_MAGIC_ART_* */
    u8 is_ward;              /* 1 = Accumulate Magnitude ward spell */
    /* appended */
    u8 has_dual;             /* proj_dual is valid (the MGEF's DUAL data replaces the projectile) */
    u8 staff;                /* OSK_MAGIC_BY_*: what the hand holds, not magicka, pays for it, and it teaches nothing */
    u8 pad_s[4];
    OskMagicProjDef proj_dual;
    u64 art_proj_dual;
    const struct OskMagicHazardDef *hazard; /* ground hazard the spell leaves (walls, Blizzard), NULL none */
    OskMagicMark mark;       /* appended */
    u32 expl;                /* appended: the EXPL it ends in, 0 none */
    u8 expl_own;             /* it is the effect's, not the projectile's: a spell on oneself ends in one too */
    u32 impact_set;          /* appended: IPDS, what it does to what it strikes (osk/combatsnd.h), 0 none */
} OskMagicSpell;
enum { OSK_MAGIC_BY_STAFF = 1, OSK_MAGIC_BY_SCROLL = 2 }; /* a staff's enchantment (its charge), a scroll (used up) */
enum { OSK_MAGIC_ART_ON = 0x1, OSK_MAGIC_ART_CHECKED = 0x80 };

/* HAZD: a spell applied to whoever stands in the radius, every `interval` seconds. */
#ifndef OSK_HAZD_FLAGS_DEFINED
#define OSK_HAZD_FLAGS_DEFINED
enum { OSK_HAZD_F_PLAYER_ONLY = 0x1, OSK_HAZD_F_INHERIT_DURATION = 0x2, OSK_HAZD_F_ALIGN_TO_NORMAL = 0x4,
       OSK_HAZD_F_ALIGN_NORMAL = 0x4,
       OSK_HAZD_F_INHERIT_RADIUS = 0x8, OSK_HAZD_F_DROP_TO_GROUND = 0x10 };
#endif
typedef struct OskMagicHazardDef {
    u32 form, flags;
    u32 limit;               /* how many of it the player may have at once, 0 any number */
    f32 radius;              /* units (HAZD feet * 21.333) */
    f32 lifetime, interval;  /* seconds; lifetime 0 = the effect's duration */
    u32 sound;               /* SNDR while it lasts */
    u64 model;               /* osk_path_key, 0 none */
    OskMagicLightDef light;
    OskMagicSpell payload;
} OskMagicHazardDef;

#define OSK_MAGIC_FOOT 22.f /* fMagicUnitsPerFoot: an effect's area is in feet */
typedef struct OskMagicShout {
    u32 form_id;
    char name[OSK_NAME_LEN];
    char words[3][16];
    f32 recovery[3];
    OskMagicSpell spells[3];
    u32 word_count;          /* levels with a spell */
    u32 power;               /* a power in the voice slot: it recovers by itself, the voice does not wait for it nor it for the voice */
} OskMagicShout;

/* ---- formulas ---- */
/* MGEF base cost * max(mag,1)^1.1 * max(dur/10,1)^1.1 (concentration: per second, duration ignored) */
f32 osk_magic_effect_cost(f32 base_cost, f32 magnitude, f32 duration, int concentration);
/* Effective PC cost at a skill level (0..100): base * (1 - (skill * cost_base) ^ cost_scale), never negative. */
f32 osk_magic_skill_cost(f32 base_cost, f32 skill, const OskMagicGmst *g);
/* Effective NPC cost at a skill level: base * 0.5 * (1 - pow(skill * 0.005, 0.5)), never negative. */
f32 osk_magic_npc_skill_cost(f32 base_cost, f32 skill, const OskMagicGmst *g);
f32 osk_magic_resist_mult(const f32 resist[OSK_MAGIC_RES_COUNT], int poison, s32 resist_av, int player, const OskMagicGmst *g);
int osk_magic_resist_index(s32 actor_value); /* AV 40..45 -> OSK_MAGIC_RES_*, else -1 */

/* ---- hooks ---- */
enum {
    OSK_MTGT_UNDEAD = 1u << 0,
    OSK_MTGT_SUMMONED = 1u << 1,
    OSK_MTGT_UNARMORED = 1u << 2, /* 0 worn armor pieces -> Mage Armor perk applies */
    OSK_MTGT_TYPED = 1u << 3,     /* caller populated UNDEAD/SUMMONED bits accurately */
    OSK_MTGT_DAEDRA = 1u << 4,
    OSK_MTGT_DRAGON = 1u << 5,
    OSK_MTGT_DWARVEN = 1u << 6,
    OSK_MTGT_ANIMAL = 1u << 7     /* a person (ActorTypeNPC) is TYPED with none of undead / daedra / dragon / dwarven / animal */
};
#define OSK_MTGT_CREATURE_MASK (OSK_MTGT_UNDEAD | OSK_MTGT_DAEDRA | OSK_MTGT_DRAGON | OSK_MTGT_DWARVEN | OSK_MTGT_ANIMAL)

typedef struct OskMagicTargetInfo {
    OskActorValues *av;      /* live values (modified in place) */
    f32 resist[OSK_MAGIC_RES_COUNT]; /* percent */
    u8 dead, essential /* 2: protected, dies by the player's hand only */, type_flags, pad_t;
    f32 absorb_chance;       /* Spell Absorption % (0..100; AV AbsorbChance) */
    f32 level;               /* actor level for Illusion/Turn Undead/Banish caps (0 = level 1) */
    /* appended: the target's own perk entries ("Mod Incoming Spell Magnitude" / "Duration"), NULL = none. The player's are the
     * ones of osk_magic_set_perks. */
    const struct OskPerkOwner *perks;
} OskMagicTargetInfo;

typedef struct OskMagicHitEvent {
    u32 spell, mgef;
    u8 archetype, killed, hostile, first; /* first: first contact of this cast / projectile with the target */
    u8 absorbed, resisted, ward_broke, pad_h;
    f32 damage;              /* health removed this event (after resistance) */
    f32 restored;            /* health/magicka/stamina added (restore/absorb effects) */
    f32 magnitude;           /* stagger: MGEF magnitude */
    f32 pos[3];              /* impact point */
    u32 caster;              /* appended: 0 player */
    u32 hit_shader;          /* appended: EFSH the target shows (0 none) */
} OskMagicHitEvent;

typedef enum OskMagicSpecialKind {
    OSK_MSPEC_NONE = 0,
    OSK_MSPEC_SUMMON,
    OSK_MSPEC_REANIMATE,
    OSK_MSPEC_BOUND_WEAPON,
    OSK_MSPEC_PARALYZE,
    OSK_MSPEC_INVISIBILITY,
    OSK_MSPEC_ETHEREALIZE,
    OSK_MSPEC_SOUL_TRAP,
    OSK_MSPEC_ILLUSION,      /* archetype = CALM / DEMORALIZE / FRENZY / RALLY */
    OSK_MSPEC_TURN_UNDEAD,
    OSK_MSPEC_BANISH,
    OSK_MSPEC_DETECT_LIFE,
    OSK_MSPEC_SLOW_TIME,
    OSK_MSPEC_DISPEL,
    OSK_MSPEC_CURE,          /* archetype = CURE_DISEASE / CURE_POISON / CURE_PARALYSIS */
    OSK_MSPEC_HAZARD,        /* TargetLocation / Rune / SpawnHazard */
    OSK_MSPEC_CLOAK_TICK,    /* a cloak reaches the event's actor: cast `assoc` on it from `caster`, `magnitude` seconds of it */
    OSK_MSPEC_SCRIPT,
    /* appended */
    OSK_MSPEC_DISARM,        /* the target drops its weapon (its level is within the magnitude) */
    OSK_MSPEC_COMMAND,       /* a summoned actor now obeys `caster`; active 0 = control ended */
    OSK_MSPEC_DARKNESS,      /* magnitude = light level taken away in % */
    OSK_MSPEC_NIGHT_EYE,
    OSK_MSPEC_LOCK,          /* id = the door / container, magnitude = the lock level it gets */
    OSK_MSPEC_OPEN,          /* id = the door / container to unlock */
    OSK_MSPEC_TELEKINESIS,   /* active 1: id grabbed, pos = its position, area = hold distance, damage = throw damage, so
                              * osk_grab_start_telekinesis(g, id, pos, mass, area); 0: let go, throw along dir at speed */
    OSK_MSPEC_GUIDE,         /* Clairvoyance started / ended (osk_magic_guide) */
    OSK_MSPEC_WEREWOLF_FEED, /* id = the corpse */
    OSK_MSPEC_CONCUSSION,
    OSK_MSPEC_WEREWOLF,      /* active 1 = change, 0 = revert; assoc = RACE */
    OSK_MSPEC_ENHANCE_WEAPON,/* magnitude = weapon speed multiplier */
    OSK_MSPEC_SPAWN_REF,     /* assoc = the base object to place at pos */
    OSK_MSPEC_DISGUISE,      /* assoc = the faction shown */
    OSK_MSPEC_GRAB_ACTOR,    /* active 1 = held (osk_magic_grip); 0 = thrown along dir at speed */
    OSK_MSPEC_VAMPIRE_LORD,  /* as WEREWOLF */
    OSK_MSPEC_DISINTEGRATE   /* the hit killed and turns the body to ash */
} OskMagicSpecialKind;

typedef struct OskMagicSpecialEvent {
    OskMagicSpecialKind kind;
    u32 spell, mgef, assoc;  /* assoc: NPC_ (summon), WEAP (bound), HAZD/SPEL (hazard/cloak) */
    u8 archetype, active, dual, pad; /* active: 1 = effect started, 0 = effect ended */
    f32 magnitude, duration, area;
    f32 pos[3];
    /* appended */
    u32 caster;              /* 0 player */
    f32 dir[3], speed, damage;
    u32 also_cast;           /* REANIMATE: SPEL the master's perks cast on the body as it rises (Dark Souls), 0 none */
} OskMagicSpecialEvent;

/* What a spell can aim at besides actors (aim_ref hook). */
enum { OSK_MREF_DOOR = 0x1, OSK_MREF_CONTAINER = 0x2, OSK_MREF_ITEM = 0x4, OSK_MREF_CORPSE = 0x8 };
typedef struct OskMagicRefInfo {
    u32 ref, kind;           /* OSK_MREF_* */
    s32 lock_level;          /* door / container: 0 unlocked, 1..100, 255 needs a key */
    f32 pos[3], dist, mass;
} OskMagicRefInfo;

typedef struct OskMagicHooks {
    void *user;
    /* id 0 = the caster (player), else an actor ref. Returns 0 when the target is unknown. */
    int (*target)(void *user, u32 id, OskMagicTargetInfo *out);
    /* after effects were applied to `id` (hostility, stagger, death, log are the app's job) */
    void (*hit)(void *user, u32 id, const OskMagicHitEvent *e);
    /* static world: 1 when the segment from + dir * [0, len] hits; *t = distance */
    int (*raycast)(void *user, const f32 from[3], const f32 dir[3], f32 len, f32 *t);
    /* SNDR playback. loop 0: heard once, whatever its record says, returns nothing to keep; 1: as its record says, and the
     * handle belongs to whoever asked, who stops it; 2: as 1, but one that ends by itself is left to do so and returns nothing. */
    u32 (*sound)(void *user, u32 sndr, const f32 pos[3], int loop);
    void (*sound_stop)(void *user, u32 voice);
    /* T-SKILLS (optional, appended): the player used a spell of skill `skill_av` (actor value 18..22) worth `base_xp`. */
    void (*skill_use)(void *user, s16 skill_av, f32 base_xp);
    /* T-QUEST5 (optional, appended): Papyrus OnSpellCast */
    void (*cast)(void *user, u32 spell);
    /* T-QUEST5 (optional, appended): Papyrus OnMagicEffectApply */
    void (*effect)(void *user, u32 id, u32 spell, u32 mgef);
    /* Optional perk predicate (Skyrim PERK FormID -> 1 if caster owns it). */
    int (*has_perk)(void *user, u32 perk);
    /* Optional non-vital / Recover AV modifier callback: +delta on apply, -delta on expiry/dispel. */
    void (*av_mod)(void *user, u32 id, s32 skyrim_av, f32 delta);
    /* Optional world/actor side-effect callback (Summon, Reanimate, Bound, Illusion, Paralyze, Invis, Hazard, etc.). */
    void (*special)(void *user, u32 id, const OskMagicSpecialEvent *e);
    /* Optional, appended: nearest reference of `kinds` (OSK_MREF_*) along the aim. 1 when found. */
    int (*aim_ref)(void *user, u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out);
    /* Optional, appended: Clairvoyance: the navmesh path from `from` to the tracked quest target (corner points, at most
     * cap). Returns the count, 0 = no target. Called at most twice a second while the spell is held. */
    u32 (*guide_path)(void *user, const f32 from[3], f32 (*out)[3], u32 cap);
    /* Optional, appended: 1 when `id` is a foe of `caster` (0 = the player for both): whom its rune waits for. NULL: anybody */
    int (*foe)(void *user, u32 caster, u32 id);
    /* Optional, appended: do the conditions of an effect with `asks` hold, cast by `caster` on `id`? NULL: OskMagicGate stands in */
    int (*holds)(void *user, const struct OskMagicEffect *e, u32 caster, u32 id);
    /* Optional: an effect that lasted has left `id`, its time up or not; no other of the same kind is on them. */
    void (*over)(void *user, u32 id, u32 mgef);
    /* Optional: a spell on oneself with an explosion (expl_own) goes off, `feet` the caster's. */
    void (*burst)(void *user, const struct OskMagicSpell *s, u32 caster, const f32 feet[3]);
    /* Optional: where a sound that goes on is now. */
    void (*sound_move)(void *user, u32 voice, const f32 pos[3]);
} OskMagicHooks;

/* ---- runtime state ---- */
enum { OSK_MAGIC_ST_IDLE = 0, OSK_MAGIC_ST_CHARGING, OSK_MAGIC_ST_READY, OSK_MAGIC_ST_CASTING, OSK_MAGIC_ST_RELEASE };

typedef struct OskMagicCaster {
    const OskMagicSpell *spell;
    u8 state, held, fizzled, want_cast; /* want_cast: latched press while hands raise or recover */
    u8 dual, beam_flash_dual, pad_c[2]; /* dual: hand is part of an active synchronized dual cast */
    f32 t;                   /* time in state */
    f32 cast_t;              /* concentration: seconds cast this hold */
    u32 loop_voice, loop_sndr; /* what is heard of a spell that is held ready or streams (voices_frame), and of which record */
    u32 last_target;         /* stream/beam: target of the previous frame (first-contact detection) */
    f32 stream_len;          /* stream/beam visible length this frame */
    f32 origin[3], dir[3];   /* this frame's cast origin / aim */
    f32 beam_flash_t;        /* FF beam (Lightning Bolt) post-release visual bolt timer */
    f32 beam_flash_s;        /* and how long it had */
    f32 beam_flash_len;
    f32 beam_flash_origin[3], beam_flash_dir[3];
    u32 casts;
    /* appended: a released fire-and-forget spell leaves at its release clip's SpellFire_Event (osk_magic_spellfire_delay
     * after the release), not at the button's release: RELEASE holds it until then. fired counts the moments it left. */
    u8 fire_pending, pad_f[3];
    f32 fire_at;
    u32 fired;
    /* appended: a staff in this hand (spell->staff) is paid from its charge: what it has and what a cast (a second, held)
     * takes, both the app's to set; staff_spent adds up what casting took, for the app to take off the staff. */
    f32 staff_charge, staff_cost, staff_spent;
    const struct OskMagicSpell *bolt; /* appended: a bolt let go since the app looked last (it takes it away): what it struck, 0 nothing, */
    u8 bolt_struck, pad_b[3];         /* 1 somebody, 3 the world; beam_flash_*: where */
    u32 bolt_who;                     /* 1: the capsule's id */
} OskMagicCaster;

enum {
    OSK_MAGIC_ACT_VALUE = 0,
    OSK_MAGIC_ACT_TAPER = 1,
    OSK_MAGIC_ACT_LIGHT = 2,
    OSK_MAGIC_ACT_RECOVER = 3, /* temporary AV modifier (Flesh, Fortify, Drain, Weakness) undone on expiry */
    OSK_MAGIC_ACT_STATUS = 4,  /* Paralyze, Invisibility, Etherealize, SoulTrap, Illusion, DetectLife, SlowTime, Summon */
    OSK_MAGIC_ACT_CLOAK = 5    /* Cloak aura ticking nearby targets */
};

typedef struct OskMagicActive {
    u32 target;              /* 0 = player */
    u32 spell, mgef, assoc;
    u8 kind, av, second_av, hostile; /* av: OSK_AV_* index (255 none) */
    u8 archetype, peak, enemies, outlives; /* outlives: goes on when its target has died; enemies: Detect Life / Dead shows only those (it has another for the rest); peak: only the strongest of its keyword and actor value counts; its delta is second_w */
    s16 skyrim_av, resist_av; /* full Skyrim AV index for RECOVER / CLOAK */
    f32 rate;                /* VALUE: per second (signed); TAPER: amount left (second_w its curve); RECOVER: applied delta; STATUS: mag/range */
    f32 second_w;
    f32 remaining;           /* seconds */
    f32 area;                /* CLOAK radius */
    OskMagicLightDef light;  /* LIGHT */
    /* appended */
    u32 keywords[OSK_MAGIC_EFFECT_KW];
    u32 caster, shader;      /* 0 player; EFSH */
    f32 magnitude;           /* the effect's magnitude as applied (dual casting, perks, resistance) */
    u8 keyword_n, spell_type; /* OSK_SPEL_* */
    u8 need, deny;           /* Detect Life / Dead: creature types it shows (OSK_MTGT_*) */
    f32 cost;                /* magicka cost of the spell: what Dispel compares */
} OskMagicActive;

typedef struct OskMagicProjectile {
    const OskMagicSpell *spell;
    u8 live, kind, fx, struck; /* kind: 0 missile, 1 cone wave; struck: ended on an actor (1) or the world (2) (pos = there) */
    u8 dual, pad_p[3];       /* dual: fired from a synchronized dual cast (2.2x effect, scaled art) */
    f32 pos[3], vel[3], dir[3], origin[3];
    f32 travelled, range, age;
    u32 hit_ids[OSK_MAGIC_WAVE_HITS];
    u32 hit_n;
    const OskMagicProjDef *def; /* appended: spell->proj, or proj_dual for a dual cast */
    u32 caster;              /* appended: 0 the player, else the ref of the NPC that cast it (never hits its caster) */
    u32 serial;              /* appended: another one in this slot (it can come and strike within one frame) */
    u32 struck_who;          /* appended: struck 1: the capsule's id */
    f32 below_t;             /* appended: a cone wave: seconds since it last looked for the ground below it */
    u32 voice;               /* appended: its flight, while it goes on */
} OskMagicProjectile;

/* What a cone wave does as it goes: it strikes somebody, or the ground below it. The app shows them and empties the list. */
#define OSK_MAGIC_MAX_CONTACTS 16
typedef struct OskMagicContact {
    const OskMagicSpell *spell;
    f32 at[3], dir[3];       /* dir: which way the wave goes */
    u32 who;                 /* the capsule's id; world: nobody */
    u32 caster;              /* whose wave it is */
    u8 world, pad_c[3];
} OskMagicContact;

typedef struct OskMagicHazard {
    const OskMagicHazardDef *def;
    u32 caster, spell;       /* SPEL that left it */
    f32 pos[3], normal[3], radius;
    f32 remaining, tick;
    u32 voice;               /* its sound */
    u8 live, dual, fx, art;  /* art: the app draws the game's model (no stand-in particles) */
} OskMagicHazard;

/* A rune: a lobbed projectile that lies in wait where it landed and goes off when a foe of its caster comes near. */
#define OSK_MAGIC_MAX_RUNES 8
typedef struct OskMagicRune {
    const OskMagicSpell *spell;
    const OskMagicProjDef *def;
    u32 caster, serial;      /* serial: another one (0: none was here yet) */
    f32 pos[3], dir[3];      /* dir: which way it flew */
    f32 age;
    u8 live, blown, dual, pad;
} OskMagicRune;

typedef struct OskMagicShader { /* an EFSH playing on an actor */
    u32 target, efsh;
    f32 remaining, age;
} OskMagicShader;

typedef struct OskMagicBeam { /* a beam to draw this frame (osk_magic_beam) */
    f32 origin[3], dir[3], len;
    f32 fade;                /* 1 while held; a released bolt fades to 0 */
    f32 age;                 /* seconds since it left (held: since the last frame it was not) */
    u64 art;                 /* model key of the beam projectile, 0 none */
    u8 fx, dual, held, pad;
} OskMagicBeam;

typedef struct OskMagicStats {
    u32 casts, fizzles, projectiles_fired, projectile_hits, wave_hits, effects_applied, effects_skipped;
    u32 unsupported;         /* effects of an archetype this runtime does not implement */
    u32 active, live_projectiles;
    u32 absorbed, ward_blocks, ward_breaks;
    f32 damage_dealt, healed;
    u32 update_us;
} OskMagicStats;

typedef struct OskMagicFrameIn {
    f32 dt;                  /* the player's clock: his casting, his shouts and what works on him */
    f32 world;               /* how fast the world runs beside it, in Slow Time (0 = 1): what flies, what works on the others */
    u8 held[OSK_MAGIC_HANDS]; /* cast buttons held */
    u8 shout_held;           /* shout input held (level grows with hold time) */
    u8 ready;                /* hands raised (weapon / magic drawn); casting while not ready only charges */
    f32 hand[OSK_MAGIC_HANDS][3]; /* cast origins (world) */
    f32 aim_origin[3], aim_dir[3]; /* camera aim (dir normalised) */
    f32 caster_pos[3];       /* feet */
    f32 caster_heading;      /* radians, 0 = +Y, clockwise */
    f32 caster_height;       /* eye height above the feet (Candlelight orb placement) */
    f32 skill[5];            /* alteration, conjuration, destruction, illusion, restoration (AV 18..22) */
    OskActorValues *caster_av;
    f32 shout_cooldown_mult; /* <= 0 counts as 1.0 (e.g. 0.80 with Blessing of Talos) */
    f32 restoration_mag_pct; /* additive % magnitude for Restoration (e.g. +10 Blessing of Mara) */
    f32 illusion_mag_pct;    /* additive % magnitude for Illusion (e.g. +25 Vampire Champion of the Night) */
    u8 in_combat;            /* 1 = player is in combat (armour spells, wards and summons teach only then) */
    u8 interior;             /* the player is in an interior cell (Detect Life ranges, storm shouts) */
    u8 free;                 /* spells cost nothing (console: tgm) */
    u8 underwater;           /* Waterbreathing teaches only then */
    u32 detected;            /* actors the player's Detect Life / Dead shows now: each teaches */
} OskMagicFrameIn;

/* When a released fire-and-forget spell leaves the hand: the release clip's SpellFire_Event (magicbehavior.hkx, 1st and 3rd
 * person alike): MRh/MLh_Release and DualMagic_AimRelease 0.167 s, MRh/MLh_SelfRelease and DualMagic_SelfRelease 0.367 s;
 * the staff's StfMagicRight_Release 0.341 s (StfMagic_Release 0.334 s). The next cast is taken from then on (MRh_WinStart). */
#define OSK_MAGIC_SPELLFIRE_AIMED 0.167f
#define OSK_MAGIC_SPELLFIRE_SELF 0.367f
#define OSK_MAGIC_SPELLFIRE_STAFF 0.341f
#define OSK_MAGIC_SPELLFIRE_BOTH 0.567f /* RitualSpell_Release: a spell for both hands */
f32 osk_magic_spellfire_delay(const OskMagicSpell *s);


/* A spell an NPC is casting over time (osk_magic_npc_cast): a concentration stream, a ward, a held self spell. */
#define OSK_MAGIC_MAX_NPC 16 /* (a trapped hallway has eight flames of its own) */
#define OSK_MAGIC_NPC_FLASH 6
#define OSK_MAGIC_FLASH_S 0.5f /* a lightning bolt stays in sight this long and pales, where its projectile says nothing (PROJ fade duration) */
typedef struct OskMagicNpcCast {
    const OskMagicSpell *spell;
    u32 caster;              /* its ref */
    u32 by;                  /* whose doing it is: the caster's own, or whom a script blames for a thing's (osk_magic_thing_blame) */
    u8 live, ward, hand;     /* hand: OSK_MAGIC_HAND_* it comes from */
    u8 thing;                /* cast by a thing (osk_magic_thing_cast): it has no magicka to run out of */
    f32 skill;               /* the caster's skill in the spell's school (cost) */
    f32 t, left;             /* seconds cast, seconds still to cast */
    f32 origin[3], dir[3];   /* this frame's hand and aim (osk_magic_npc_aim) */
    f32 stream_len;          /* how far the stream reached this frame */
    u32 last_target, loop_voice;
    f32 ward_power, ward_max; /* a ward's pool, as the player's (Accumulate Magnitude) */
} OskMagicNpcCast;

typedef struct OskMagic {
    OskMagicGmst gmst;
    OskMagicHooks hooks;
    OskMagicCaster hand[OSK_MAGIC_HANDS];
    const OskMagicShout *shout;
    u32 words_known;         /* 0..3 (T-QUEST5: 0 = no word unlocked yet) */
    f32 shout_cooldown;      /* seconds left, of what is in the voice slot (wait_of) */
    u32 wait_of;             /* 0 the voice (all shouts share it), else the power's form */
    struct { u32 of; f32 left; } waits[OSK_MAGIC_WAITS]; /* the others that are not ready yet */
    f32 shout_hold;          /* seconds the shout input has been held */
    u8 shout_level_last, ready, dual_cast, both_hands; /* both_hands: that cast is of a spell for both hands (master spells) */
    f32 dual_origin[3], dual_dir[3]; /* converged palm midpoint & aim while dual_cast is active */
    f32 dual_sync_t;                 /* elapsed since one hand started casting same-spell (0.25 s sync window) */
    s8 dual_sync_hand;               /* -1 none, 0 left, 1 right */
    u32 shouts;
    OskMagicActive active[OSK_MAGIC_MAX_ACTIVE];
    OskMagicProjectile proj[OSK_MAGIC_MAX_PROJ];
    OskMagicContact contact[OSK_MAGIC_MAX_CONTACTS];
    u32 contact_n;
    /* targets for this frame (actor capsules) */
    OskCombatCapsule caps[OSK_MAGIC_MAX_TARGETS];
    u32 cap_ids[OSK_MAGIC_MAX_TARGETS], cap_n;
    f32 light_pos[3];        /* Candlelight orb position (valid while a LIGHT effect is active on the player) */
    /* Functional Ward state (Accumulate Magnitude) */
    u32 voice_poor;          /* 1 = the lesser power in the voice slot was asked for without the magicka it costs (whoever tells of it clears it) */
    f32 ward_power;          /* current accumulated ward pool (absorbs incoming spell dmg + grants ward armor) */
    f32 ward_max;            /* max pool of active ward */
    u8 ward_active, ward_broken, in_combat, underwater;
    f32 ward_wait;           /* seconds a struck ward waits before it fills again */
    u32 detected;
    struct { u32 mgef; s16 skill; u8 need, pad; f32 xp, left; } xp_wait[8]; /* experience of a running effect that has not been earned yet */
    f32 caster_heading;      /* last frame's player heading (radians) for ward facing cone */
    f32 caster_pos[3];       /* last frame's player feet position */
    f32 school_cost_pct[5];  /* Fortify <School> enchantment cost reduction % (Alteration..Restoration) */
    f32 restoration_mag_pct; /* Blessing of Mara etc. */
    f32 illusion_mag_pct;    /* Vampire Champion of the Night etc. */
    u32 rng;                 /* deterministic PRNG for Spell Absorption rolls */
    OskMagicStats st;
    u8 flash[OSK_MAGIC_FX_COUNT]; /* impacts this frame per fx family (magic_fx bursts) */
    f32 flash_pos[OSK_MAGIC_FX_COUNT][3];
    /* appended */
    u8 bucket[OSK_MAGIC_ACTIVE_BUCKETS]; /* live effects per actor hash; never less than the truth, exact after an update */
    u32 active_n;            /* upper bound of live effects: 0 skips every active-effect loop */
    OskMagicHazard hazard[OSK_MAGIC_MAX_HAZARDS];
    OskMagicRune rune[OSK_MAGIC_MAX_RUNES];
    u32 rune_serial;
    u32 hazard_n;
    f32 hazard_wait;         /* seconds until one may be left again */
    OskMagicShader shader[OSK_MAGIC_MAX_SHADERS];
    u32 shader_n;
    u32 event_caster;        /* caster of the spell being applied */
    u8 interior, form_beast, form_lord, links; /* links: telekinesis / grip / guide / concussion / night eye need an update */
    f32 aim_origin[3], aim_dir[3], dt; /* this frame's camera aim (Telekinesis, Vampiric Grip, unlock spells) */
    f32 aim_past;            /* how far along it the player himself stands (the camera is behind him) */
    f32 night_eye;           /* 0..1, faded over OSK_MAGIC_NIGHT_EYE_FADE_S */
    struct { u32 ref, spell, mgef; f32 dist, damage, speed, pos[3], dir[3]; u8 held, fresh, dual, pad; } tk;
    struct { u32 target, spell, mgef; f32 dist, pos[3], dir[3]; u8 held, fresh, pad[2]; } grip;
    struct { f32 path[OSK_MAGIC_GUIDE_MAX][3]; u32 n, spell; f32 remaining, query_t; } guide;
    struct { f32 t, duration, magnitude; } concussion;
    const struct OskPerkOwner *perks; /* osk_magic_set_perks */
    const struct OskPerkOwner *(*people_perks)(u32 ref); /* osk_magic_set_people_perks */
    u32 also_cast;           /* of the special event being sent */
    /* appended: NPC casters. Their spells reach the player through player_cap (id 0) and the other NPCs, never the caster. */
    OskMagicNpcCast npc[OSK_MAGIC_MAX_NPC];
    OskCombatCapsule player_cap;
    u8 player_cap_ok, pad_npc[3];
    u32 npc_casts;           /* fire-and-forget spells NPCs released */
    u32 npc_hits_player;     /* spells of others (NPCs, traps) that reached the player: first contact of each */
    struct {
        f32 t, s, len, origin[3], dir[3]; /* t of its s seconds left */
        u64 art;                   /* its model */
        const OskMagicSpell *spell; /* until the app has shown where it struck, then NULL */
        u8 struck;                  /* 0 = nothing within its range, 1 = the player, 2 = somebody else, 3 = the world */
        u32 who;                    /* 2: the capsule's id */
    } npc_flash[OSK_MAGIC_NPC_FLASH]; /* bolts NPCs let go: t = seconds still seen */
} OskMagic;
/* The player's fire-and-forget spell landing on `id` now would take the last of its health (what burns on is not counted). */
int osk_magic_would_kill(OskMagic *m, const OskMagicSpell *s, int dual, u32 id);
#define OSK_MAGIC_NIGHT_EYE_FADE_S 0.5f

void osk_magic_init(OskMagic *m, const OskMagicHooks *hooks, const OskMagicGmst *g);
/* Effective spell cost including skill reduction AND matching Novice..Master cost-halving perk (0.5x). */
f32 osk_magic_spell_cost(const OskMagic *m, const OskMagicSpell *s, f32 skill);
/* 1 when both hands hold the same dual-castable spell AND the caster owns that school's Dual Casting perk. */
int osk_magic_can_dual_cast(const OskMagic *m);
/* 1 when what the hands hold is one spell or scroll for both (ETYP BothHands). Either button alone charges it, letting go of
 * all casts it once it is ready; it costs and does what the spell says, no dual casting. */
int osk_magic_two_handed(const OskMagic *m);
/* 1 while the hands cast out of one point between them: a dual cast, or a stream out of both (Lightning Storm). */
int osk_magic_converged(const OskMagic *m);
/* hand: OSK_MAGIC_HAND_*; spell NULL unequips. Returns 0 when the spell cannot go in that hand (ETYP). */
int osk_magic_equip(OskMagic *m, int hand, const OskMagicSpell *spell);
void osk_magic_set_shout(OskMagic *m, const OskMagicShout *shout, u32 words_known);
void osk_magic_set_targets(OskMagic *m, const OskCombatCapsule *caps, const u32 *ids, u32 n);
void osk_magic_update(OskMagic *m, const OskMagicFrameIn *in);
/* Seconds that go by without being played (waiting, sleeping, a journey): what recovers has recovered, what lasts is over. */
void osk_magic_time_passes(OskMagic *m, f32 seconds);
/* Seconds until a power (or with 0 the voice) is ready again, and setting them. */
f32 osk_magic_wait_left(const OskMagic *m, u32 of);
void osk_magic_wait_set(OskMagic *m, u32 of, f32 seconds);
/* The player's capsule this frame, so that what NPCs cast can strike the player (id 0). NULL: none. */
void osk_magic_set_player_capsule(OskMagic *m, const OskCombatCapsule *c);
/* What a spell costs an NPC of `skill` in its school (osk_magic_npc_skill_cost; Skyrim's caster cost, not the player's). */
f32 osk_magic_npc_cost(const OskMagic *m, const OskMagicSpell *s, f32 skill);
/* NPC `caster` (a ref the target hook knows) casts `s` from its hand at `origin` along `dir`. Fire and forget: pays the
 * cost from the caster's magicka and releases now (projectile, stream hit, self or a place); the caller times this to the
 * cast clip's SpellFire event. Concentration (streams, wards, held self spells): starts a slot that casts for `hold`
 * seconds, draining magicka per second, until osk_magic_npc_stop or the magicka runs out. Returns 0 when it cannot
 * (not enough magicka, no slot). */
int osk_magic_npc_cast(OskMagic *m, const OskMagicSpell *s, u32 caster, int hand, f32 skill, const f32 origin[3],
                       const f32 dir[3], f32 hold);
/* The same from a thing: a trap, or a point a script casts from (Spell.Cast, RemoteCast). It costs nothing; `caster` is who
 * is held to have cast it (0 the player, who is then not struck), and whom osk_magic_npc_stop ends it for. */
int osk_magic_thing_cast(OskMagic *m, const OskMagicSpell *s, u32 caster, const f32 origin[3], const f32 dir[3], f32 hold);
/* What `caster` holds now is `by`'s doing (0 the player): whom it strikes takes it from him, only he himself from the thing. */
void osk_magic_thing_blame(OskMagic *m, u32 caster, u32 by);
/* Moves an NPC's held cast (hand < 0: all its hands) with its hand and aim; left >= 0: casts that much longer. */
void osk_magic_npc_aim(OskMagic *m, u32 caster, int hand, const f32 origin[3], const f32 dir[3], f32 left);
/* Ends the caster's held casts (all its hands: hand < 0; every NPC's: caster 0). */
void osk_magic_npc_stop(OskMagic *m, u32 caster, int hand);
/* The caster's held cast in `hand` (< 0 any), NULL none. */
const OskMagicNpcCast *osk_magic_npc_get(const OskMagic *m, u32 caster, int hand);
/* The place is left: what flew or lay about in it is gone, and what was heard of it. */
void osk_magic_place_left(OskMagic *m);
/* Stops loops and casting (menus, death, unequip). */
void osk_magic_cancel(OskMagic *m);
/* Applies a spell to target `id` directly (tests, scripts): scale = 1 for fire and forget, dt for a concentration
 * frame. Returns the number of effects applied. */
u32 osk_magic_apply_spell(OskMagic *m, const OskMagicSpell *s, u32 id, f32 scale, const f32 pos[3], const f32 dir[3],
                          int first);
/* Point lights from magic (Candlelight, projectiles, hands while casting), most important first: x y z radius r g b 0.
 * Returns the count (<= cap). */
u32 osk_magic_lights(const OskMagic *m, f32 (*out)[8], u32 cap);
/* Seconds of a Light effect left on the player (0 none). */
f32 osk_magic_light_remaining(const OskMagic *m, u32 *spell);
/* Restores a Light effect (save/load). */
void osk_magic_restore_light(OskMagic *m, const OskMagicSpell *s, f32 remaining);
/* Ward absorption: absorbs incoming hostile spell damage into active ward pool. Returns residual damage (>0 if ward
 * broke or inactive), sets *ward_broke if ward shattered, and *magicka_restored if Ward Absorb perk triggered. */
f32 osk_magic_ward_absorb(OskMagic *m, f32 incoming_damage, int *ward_broke, f32 *magicka_restored);
/* Same as osk_magic_ward_absorb, enforcing fWardAngleForExplosions facing cone against travel_dir (NULL skips angle test). */
f32 osk_magic_ward_absorb_dir(OskMagic *m, f32 incoming_damage, const f32 travel_dir[3], int *ward_broke, f32 *magicka_restored);
/* Sets Fortify <School> enchantment cost reduction percentages (Alteration..Restoration) without mutating spell base_cost. */
void osk_magic_set_school_cost(OskMagic *m, const f32 pct[5]);
/* The player's perk entries (NULL = none). With them the entry points of the original take the place of the perks the has_perk
 * hook is asked about for the same values: cost, magnitude and duration (Novice Destruction, Augmented Flames, Stability, Mage
 * Armor, Regeneration, Necromage, Atromancy), which spells can be dual cast, what a ward gives back, the reach of runes and
 * summons, Telekinesis, how slow the player is in Slow Time, whether a beast can shout. `o` stays the caller's; osk_magic_init forgets it. */
void osk_magic_set_perks(OskMagic *m, const struct OskPerkOwner *o);
/* The perk entries of anybody else who casts (Augmented Flames, crDestruction...); a target brings its own (OskMagicTargetInfo).
 * NULL, or NULL from it = none. */
void osk_magic_set_people_perks(OskMagic *m, const struct OskPerkOwner *(*fn)(u32 ref));
/* How loud a cast is to those who listen: `loudness` through "Mod Spell Casting Sound Event" (Quiet Casting: 0). */
f32 osk_magic_cast_loudness(const OskMagic *m, const OskMagicSpell *s, f32 loudness);
/* Applies a spell's effects with explicit caster_id (0 = player, non-zero = NPC/enemy so player perks do not leak). */
u32 osk_magic_apply_spell_from(OskMagic *m, const OskMagicSpell *s, u32 caster_id, u32 target_id, f32 scale,
                               const f32 pos[3], const f32 dir[3], int first);
/* Sum of active OSK_MAGIC_ACT_RECOVER modifiers for `target` and `skyrim_av` (e.g., DamageResist from Oakflesh). */
f32 osk_magic_av_bonus(const OskMagic *m, u32 target, s32 skyrim_av);
/* A maximum fell by `rest` less than it should have, because it stops at 1: the drains still running give back that much less. */
void osk_magic_spare_drains(OskMagic *m, u32 target, s32 skyrim_av, f32 rest);
/* 1 when `target` has an active status effect of `archetype` (Paralyze, Invisibility, Etherealize, SoulTrap, etc.). */
int osk_magic_has_status(const OskMagic *m, u32 target, u8 archetype);
/* Active Slow Time scale (1.0 normally, < 1.0 while Slow Time is active). */
f32 osk_magic_time_scale(const OskMagic *m);
/* Breaks active Invisibility on `target` (attack / activate / cast). */
void osk_magic_break_invisibility(OskMagic *m, u32 target);
/* Dispels active magic effects on `target` (reversing RECOVER AV mods and emitting end events). Returns count dispelled. */
u32 osk_magic_dispel(OskMagic *m, u32 target, f32 max_mag);
/* `target` is dead: at the next update its effects end, but for those that outlast a death. */
void osk_magic_died(OskMagic *m, u32 target);
/* A Dispel effect of this magnitude: ends the spells and scrolls on `target` that cost at most magnitude x
 * fMagicDispelMagnitudeMult; powers, abilities, potions and diseases stay. */
u32 osk_magic_dispel_effect(OskMagic *m, u32 target, f32 magnitude);
/* How many summoned or raised actors the player can command with `spell` ("Modify Commanded Actor Limit", Twin Souls: 2);
 * above it the oldest goes. */
u32 osk_magic_summon_limit(const OskMagic *m, u32 spell);
/* How fast the player itself moves while its own Slow Time runs (osk_magic_time_scale is the world's), 1 otherwise: both
 * count from real time. "Modify Player Magic Slowdown" (Quick Reflexes: 1). */
f32 osk_magic_player_time_scale(const OskMagic *m);
/* Damage the thing thrown with Telekinesis does to `target_ref` ("Modify Telekinesis Damage"); `damage` from the event. */
f32 osk_magic_telekinesis_damage(const OskMagic *m, u32 target_ref, f32 damage);
/* May the player shout now? In beast or lord form "Mod Shout OK" decides when the owner has such an entry (the transformation
 * quests of the original give one; howls come through the same shout slot here, so nobody who lacks it is silenced). */
int osk_magic_shout_ok(const OskMagic *m);

/* ---- live active effects of any actor (0 = player). No allocation; one byte read for an actor without effects. ---- */
int osk_magic_actor_has_effect(const OskMagic *m, u32 target, u32 mgef);
int osk_magic_actor_has_spell(const OskMagic *m, u32 target, u32 spell);
/* Keyword of an active effect (MagicArmorSpell, MagicDamageFire, ...): the HasMagicEffectKeyword condition. */
int osk_magic_actor_has_keyword(const OskMagic *m, u32 target, u32 kywd);
/* Strongest active magnitude of `mgef` on the actor (0 none). */
f32 osk_magic_actor_active_magnitude(const OskMagic *m, u32 target, u32 mgef);
/* Fills up to cap pointers to the actor's live effects. Returns the count. */
u32 osk_magic_actor_effects(const OskMagic *m, u32 target, const OskMagicActive **out, u32 cap);
/* EFSH the actor shows now (newest), 0 none; *age = seconds since it started. */
u32 osk_magic_actor_shader(const OskMagic *m, u32 target, f32 *age);

/* ---- archetype state for the app ---- */
static inline f32 osk_magic_night_eye(const OskMagic *m) { return m ? m->night_eye : 0.f; } /* grade weight 0..1 */
/* Light level multiplier on an actor (Darkness archetype), 1 = unchanged: stealth and ambient. */
f32 osk_magic_light_mult(const OskMagic *m, u32 target);
/* Elemental Fury: attack speed multiplier of the actor's weapon. Only melee weapons without an enchantment. */
f32 osk_magic_weapon_speed_mult(const OskMagic *m, u32 target, int ranged, int enchanted);
/* Detect Life / Dead: the EFSH an active effect shows an actor of these type flags in at `dist` units (enemies in their own), 0 = none. */
u32 osk_magic_detects(const OskMagic *m, u8 type_flags, int hostile, f32 dist);
/* Disguise: 1 while the actor passes for a member of *faction. Broken by an attack or a seen crime. */
int osk_magic_disguise(const OskMagic *m, u32 target, u32 *faction);
void osk_magic_break_disguise(OskMagic *m, u32 target);
/* Concussion: camera shake offsets in radians (pitch, yaw, roll), zeros when calm. Returns the strength 0..1. */
f32 osk_magic_camera_shake(const OskMagic *m, f32 out[3]);
/* Clairvoyance trail: points osk guide spacing apart. Returns the count (0 = nothing to draw). */
static inline u32 osk_magic_guide(const OskMagic *m, const f32 (**path)[3]) {
    if (path) *path = (const f32 (*)[3])m->guide.path;
    return m->guide.remaining > 0.f ? m->guide.n : 0u;
}
/* Telekinesis: the ref in the air, where it should hover (pos) and how far from the eye. 0 none. */
static inline u32 osk_magic_telekinesis(const OskMagic *m, f32 pos[3]) {
    if (!m->tk.held) return 0u;
    if (pos) for (int k = 0; k < 3; k++) pos[k] = m->tk.pos[k];
    return m->tk.ref;
}
/* Vampiric Grip: the actor held and the feet position it is drawn to this frame. 0 none. */
static inline u32 osk_magic_grip(const OskMagic *m, f32 pos[3]) {
    if (!m->grip.held) return 0u;
    if (pos) for (int k = 0; k < 3; k++) pos[k] = m->grip.pos[k];
    return m->grip.target;
}
/* The app's transformation state: the Werewolf / Vampire Lord effects start the form or revert it. */
static inline void osk_magic_set_forms(OskMagic *m, int beast, int lord) { m->form_beast = beast != 0, m->form_lord = lord != 0; }
/* Beam of a hand (a held concentration beam, or a released bolt while it fades). 1 = draw it. */
int osk_magic_beam(const OskMagic *m, int hand, OskMagicBeam *out);
static inline f32 osk_magic_flash_s(const OskMagicSpell *s) { return s->proj.fade > 0.05f ? s->proj.fade : OSK_MAGIC_FLASH_S; }
/* Applies a spell to a door, container, loose item or corpse. Returns the number of effects applied. */
u32 osk_magic_apply_to_ref(OskMagic *m, const OskMagicSpell *s, u32 caster_id, const OskMagicRefInfo *ri, int dual, const f32 dir[3]);
/* How a hazard comes to lie somewhere: a spell or a script puts it there, or what struck the world leaves it (only every
 * fHazardMinimumSpawnInterval, and not within fHazardSpacingMult of the radius of another one of its kind and caster), or it
 * stands in the world and is told so again and again. */
enum { OSK_HAZARD_PUT = 0, OSK_HAZARD_LEFT, OSK_HAZARD_STANDS };
#define OSK_MAGIC_NOBODY 1u /* the caster of what stands in the world */
/* Leaves a hazard on a surface with that normal (NULL: the ground). Returns 1 when placed. */
int osk_magic_place_hazard(OskMagic *m, const OskMagicHazardDef *def, u32 caster_id, u32 spell, u8 fx, const f32 pos[3], const f32 normal[3], int how,
                           f32 duration, int dual);
/* 1 when an effect's gate lets it act on this target now (rolls its chance). Exposed for abilities and tests. */
int osk_magic_gate_open(OskMagic *m, const OskMagicGate *g, u32 caster_id, u32 id, const OskMagicTargetInfo *ti);

static inline int osk_magic_hand_busy(const OskMagic *m, int hand) {
    return m->hand[hand].state != OSK_MAGIC_ST_IDLE;
}
static inline f32 osk_magic_shout_progress(const OskMagic *m) {
    const f32 all = m->shout && m->shout_cooldown > 0.f && m->shout_level_last ? m->shout->recovery[m->shout_level_last - 1] : 0.f;
    return !(all > 0.f) ? 0.f : m->shout_cooldown < all ? m->shout_cooldown / all : 1.f;
}

/* ---- save blob (chunk 'MAGC', docs/save/SAVE_FORMAT.md) ---- */
#define OSK_MAGIC_SAVE_KNOWN_V1 16
#define OSK_MAGIC_SAVE_KNOWN 128
#define OSK_MAGIC_SAVE_ACTIVE 24
#define OSK_MAGIC_SAVE_VERSION_V1 1
#define OSK_MAGIC_SAVE_VERSION 2

typedef struct OskMagicSavedEffect {
    u32 target, spell, mgef, assoc;
    u8 kind, av, second_av, hostile;
    u8 archetype, pad[3];
    s16 skyrim_av, resist_av;
    f32 rate, second_w, remaining, area;
} OskMagicSavedEffect; /* 44 B */

/* Where a saved effect came from: what Dispel, keyword conditions and Detect Life ask of it. */
typedef struct OskMagicSavedSource {
    u32 caster;
    f32 cost, magnitude;
    u32 keywords[OSK_MAGIC_EFFECT_KW];
    u8 keyword_n, need, deny, known; /* known: 0 in saves written before this was */
} OskMagicSavedSource;

typedef struct OskMagicSave {
    u32 version;             /* OSK_MAGIC_SAVE_VERSION (v1 loaded compatibly) */
    u32 equipped[OSK_MAGIC_HANDS]; /* SPEL forms (0 empty) */
    u32 shout;               /* SHOU form */
    u32 words_known;
    f32 shout_cooldown;
    u32 shout_level_last;
    u32 light_spell;         /* SPEL of an active Light effect on the player */
    f32 light_remaining;
    u32 known_count;
    u32 known[OSK_MAGIC_SAVE_KNOWN]; /* SPEL forms known */
    u32 active_count;
    OskMagicSavedEffect active[OSK_MAGIC_SAVE_ACTIVE]; /* active timed effects (non-Light) */
    OskMagicSavedSource source[OSK_MAGIC_SAVE_ACTIVE]; /* appended: of active[i]; shorter v2 payloads load without it */
} OskMagicSave;
/* Snapshot of the runtime part (hands, shout, cooldown, Light, active effects) + the caller's known-spell list. */
void osk_magic_save_fill(const OskMagic *m, const u32 *known, u32 known_n, OskMagicSave *out);
/* Validates a chunk payload (accepts both v1 16-known saves and v2 128-known + active effects). Returns 1 and fills `out`. */
int osk_magic_save_parse(const void *data, u32 size, OskMagicSave *out);
/* Restores cooldown / last level (clamped to the shout's recovery), active effects, and the Light effect. */
void osk_magic_save_apply(OskMagic *m, const OskMagicSave *s, const OskMagicSpell *light_spell);

#ifdef __cplusplus
}
#endif

#endif
