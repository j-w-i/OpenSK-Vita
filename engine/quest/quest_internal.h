/* engine/quest internals shared by quest.c and quest_natives.c. */
#ifndef OSK_QUEST_INTERNAL_H
#define OSK_QUEST_INTERNAL_H

#include "quest/quest.h"

#include <osk/records.h>
#include <osk/records_ext.h>
#include <osk/records_quest.h>
#include <osk/records_ai.h>

#define OSK_PLAYER_REF 0x14u
#define OSK_PLAYER_BASE 0x7u /* NPC_ */
/* alias FNAM flags the shared header does not name (Creation Kit alias flags) */
#define OSK_QALIAS_F_RESERVES_RT 0x0001u       /* "Reserves Location/Reference" */
#define OSK_QALIAS_F_ALLOW_DEAD_RT 0x0010u
#define OSK_QALIAS_F_STORES_TEXT_RT 0x0100u
#define OSK_QALIAS_F_ALLOW_RESERVED_RT 0x0200u /* may take a reference another quest's alias reserved */
#define OSK_QALIAS_F_PROTECTED_RT 0x0400u      /* the actor is protected while in the alias */
#define OSK_DYN_REF_BASE 0xFF000000u
#define OSK_REFL_LOCKED_BIT 0x00004000u /* OskRecRefLoc.flags bit for ESM XLOC lock data (backward-compatible) */

enum { /* QState.flags */
    QS_RUNNING = 1, QS_COMPLETED = 2, QS_FAILED = 4, QS_ACTIVE = 8, QS_STARTED = 16, QS_TOUCHED = 32, QS_ATTACHED = 64,
    QS_STARTING = 128, /* T-QSPIKE: running, aliases still filling in a start job (no OnInit / startup stage yet) */
    QS_CLEARING = 256, /* T-QUEST8: stopped, alias fills cleared in a moment (osk_q_stop_clear): not when it runs again */
    QS_TOLD = 512      /* its start has been told in the HUD */
};

typedef struct QState {
    u16 flags;
    u8 start_aborted, pad;
    s32 stage;          /* current stage (last set), 0 initially */
} QState;

enum { /* RefState.flags */
    RS_DISABLED_SET = 1u << 0, RS_DISABLED = 1u << 1, RS_MOVED = 1u << 2, RS_BLOCK_ACT = 1u << 3,
    RS_LOCKED_SET = 1u << 4, RS_LOCKED = 1u << 5, RS_OPEN = 1u << 6, RS_DEAD = 1u << 7, RS_DELETED = 1u << 8,
    RS_DYNAMIC = 1u << 9, RS_RESTRAINED = 1u << 10, RS_GHOST = 1u << 11,
    RS_ALIVE_SET = 1u << 12 /* T-QUEST4: resurrected (overrides the ACHR "Starts Dead" flag) */,
    RS_OPEN_SET = 1u << 14 /* RS_OPEN says whether the door stands open (else as it was placed) */,
    RS_IGNORE_FRIEND = 1u << 15 /* Actor.IgnoreFriendlyHits */,
    RS_GHOST_SET = 1u << 13 /* T-QUEST8: a script decided RS_GHOST (overrides the base's "Is Ghost" flag) */,
    RS_LOCK_BROKEN = 1u << 16 /* its lock was forced (IsLockBroken) */,
    RS_LOADED = 1u << 17 /* its scripts were told that it loaded, and not yet that it is gone (unload_step) */,
    RS_UNLOADED = 1u << 18 /* they were told that it is gone, or began while it was away: they hear it when it loads */,
    RS_LOADED_SAVE = 1u << 19 /* RS_LOADED comes from the saved game: they hear it once more here */,
    RS_LOADED_OFF = 1u << 20 /* RS_LOADED, but it was disabled: OnLoad is still to come, when it is enabled */,
    RS_AI_OFF = 1u << 21 /* EnableAI(false): RS_RESTRAINED, and not a hair of it stirs */
};

#define OSK_Q_NEAR_USE 384
typedef struct QNearUse { /* something near the player that can be used or broken */
    u32 ref, base;
    f32 pos[3], rot[3], scale; /* scale: of one the tables do not hold */
    f32 sphere[4];             /* of what is drawn there ([3] 0 = not known) */
    u8 use, breaks;
    u8 gone;                   /* a script took it somewhere else */
} QNearUse;
#define OSK_Q_GREETERS 128 /* issue #10: non-alias force greet NPCs remembered (Skyrim has ~70) */
#define OSK_Q_SAID_MAX 64u
typedef struct RefState {
    u32 form;           /* 0 = free slot */
    u32 flags;
    u32 base;           /* dynamic refs (PlaceAtMe) */
    u32 world, cell;
    f32 pos[3];
    f32 rot[3];
    s32 lock_level;
} RefState;
/* A walk over all of them (4096 rows and more, a memory access each: 1 ms on the Vita): asks for the rows to come. */
#define REFS_AHEAD(qs, i) __builtin_prefetch((const char *)(qs)->refs + ((size_t)(i) + 10u) * sizeof(RefState))
/* flags, bits 24..30: the times (mod 128) a script put the ref somewhere (MoveTo, SetPosition) */
#define RS_PLACE_SHIFT 24
#define RS_PLACE(f) (((f) >> RS_PLACE_SHIFT) & 0x7Fu)
#define RS_PLACE_NEXT(f) (((f) & ~(0x7Fu << RS_PLACE_SHIFT)) | (((f) + (1u << RS_PLACE_SHIFT)) & (0x7Fu << RS_PLACE_SHIFT)))

/* Generic key-value slot (open addressing, key 0 = free). Kinds keep the namespaces apart. */
enum { KV_AV = 1, KV_FACTION, KV_REL, KV_REACTION, KV_LOCKW, KV_ITEM, KV_GLOBAL_EXTRA, KV_STAGE_EXTRA, KV_CLEARED,
       KV_SAID, KV_TALKED, KV_SCENE_DONE, KV_COMBAT /* actor -> combat target */,
       KV_INVFILT /* (script object form, osk_q_invfilt_key(its alias + 1, filter form)) = alias + 2 (quest_natives.c) */,
       KV_FLSTHAS /* T-QUEST3: (FLST, form) added by FormList.AddForm (1) or removed again (0) */,
       KV_FLSTIDX /* T-QUEST3: (FLST, 0) = number of added forms; (FLST, i + 1) = i-th added form */,
       KV_INCONT /* T-QUEST4: (object reference, 0) = the container holding it (0 = in the world / gone) */,
       KV_WORD /* T-QUEST5: (WOOP, 0) = OSK_QWORD_* bits (Game.TeachWord / UnlockWord) */,
       KV_SPELL /* T-QUEST5: (actor, SPEL / SHOU) = 1 added by AddSpell / AddShout, 0 removed again */,
       KV_EQUIP /* T-QUEST5: (actor, 0) = equipped shout (EquipShout, or the game's voice slot); T-QUEST8: (actor, item) = worn */,
       KV_BASEFLAG /* T-QUEST7: (NPC_, 0) = OSK_Q_BF_* bits set by ActorBase.SetEssential / SetProtected / SetInvulnerable */,
       KV_BLEED /* T-QUEST7: (actor, 0) = fx_clock second its bleedout ends (osk_quest_actor_bleedout) */,
       KV_TEAMMATE /* T-QUEST7: (actor, 0) = Actor.SetPlayerTeammate */,
       KV_SLEEP /* T-QUEST8: (i, 0) / (i, 1), i < OSK_Q_SLEEP_REG: script object registered for sleep (form / alias part) */,
       KV_SMSTART /* T-QUEST8: (QUST, 0) = game minute + 1 the story manager last started it (quests with hours until reset) */,
       KV_OWNER = KV_BASEFLAG /* (REFR or CELL, 0) = owner set by SetActorOwner / SetFactionOwner (never an NPC_: shares its kind) */,
       KV_PERK = KV_SMSTART + 1 /* T-QUEST8: (actor, PERK) = 1 added by Actor.AddPerk, 0 removed again */,
       KV_SPEECH /* T-QUEST8: (actor, 1) = 1 bribed | 2 intimidated (Actor.SetBribed / SetIntimidated) */,
       KV_AVBASE /* (actor, actor value name hash) = f32 base set by SetActorValue (KV_AV holds the current value) */,
       KV_INSTGLOB /* (quest, GLOB) = f32 value shown in its texts (Quest.UpdateCurrentInstanceGlobal) */,
       KV_ANIMVAR /* (ref, variable name hash) = value bits (SetAnimationVariableBool / Int / Float) */,
       KV_EQSPELL /* (actor, slot 0 left / 1 right / 2 voice) = spell equipped by Actor.EquipSpell */,
       KV_RACE /* (actor, 0) = race set by Actor.SetRace */,
       KV_GHOSTSET /* reserved */,
       KV_CRIMEFLAGS /* reserved */,
       KV_OUTFIT /* (actor, 0 default / 1 sleep) = outfit set by Actor.SetOutfit */,
       KV_XSTATE /* (ref, OSK_QX_*) = state the parity natives keep; ref 0: the game's */,
       KV_SHADER /* (ref, EFSH) = f32 fx_clock second it ends, < 0 until stopped (EffectShader.Play) */,
       KV_DEPANIM /* (ref, ref) = 1 (AddDependentAnimatedObjectReference) */,
       KV_INGR /* (INGR, 0) = bits of the effects the player knows (Ingredient.Learn*) */,
       KV_LVLADD /* (levelled list, 0) = entries added; (list, 1 + 3i .. 3 + 3i) = form, level, count (Leveled*.AddForm) */,
       KV_CRIME /* (faction, OSK_QC_*): expelled, infamy, stolen goods */,
       KV_COMMANDER /* (actor, 0) = whom it obeys: who conjured, raised or commands it (osk_quest_set_commander) */,
       KV_ZONELVL /* (ECZN, 0) = its level | the hour somebody there was last met << 8 (quest_level.c) */,
       KV_REFCOUNT /* (object reference, 0) = how many of its base it is, when more than one (250 gold) */,
       KV_BODYANIM /* (actor, osk_bodyfx_name) = f32 fx_clock second a script last sent its model this event (PlaySubGraphAnimation) */,
       KV_SHADERAT /* (ref, EFSH) = f32 fx_clock second it began: a loaded one goes on where it was */,
       KV_VISUAL /* (ref, RFCT) = f32 fx_clock second it ends, < 0 until stopped (VisualEffect.Play) */,
       KV_VISUALTO /* (ref, RFCT) = whom it is turned to */,
       KV_ABILITY /* (MGEF, n) = the actor an ability or disease keeps the effect's scripts n running on (osk_q_fx_object) */,
       KV_ASHES /* (pile, 0) = whom it is what is left of (Actor.AttachAshPile) */,
       KV_WASALIAS /* (quest, alias) = whom it held when the quest ended: its entries in the journal still name them */ };
enum { OSK_QX_FLAGS = 0 /* OSK_QAS_* */, OSK_QX_SCALE, OSK_QX_LANDING, OSK_QX_EXPR /* 1 + mood | strength << 8 */, OSK_QX_EYES,
       OSK_QX_VOICE_RECOVERY /* f32 fx_clock second */, OSK_QX_DEATH_MINUTE /* game minute + 1 */, OSK_QX_FAVOR_POINTS,
       OSK_QX_CAUSE /* SetActorCause */, OSK_QX_SPEECH_DAY /* game day + 1 the bribe / threat was given */,
       OSK_QX_FLY_EX, OSK_QX_KEEP_OFFSET, OSK_QX_CRITICAL, OSK_QX_ALPHA /* f32 1 + Actor.SetAlpha, unset: opaque */,
       OSK_QX_LEVEL_MOD /* PlaceActorAtMe's level modifier + 1 */,
       OSK_QX_MET /* the level it was met at | the hour << 8 (quest_level.c) */,
       OSK_QX_RIDDEN /* a horse the player rode away on: once another is the player's it goes home */,
       OSK_QX_HUNG /* OskQuestThing.hung */,
       OSK_QX_ROUND /* the marker its Patrol goes to */, OSK_QX_ROUND_OF /* which Patrol that is (round_id) */,
       /* ref 0 */
       OSK_QX_LAST_HORSE = 64, OSK_QX_CHARGEN, OSK_QX_GAMEFLAGS /* OSK_QG_* */, OSK_QX_PERK_POINTS, OSK_QX_CAMERA_TARGET,
       OSK_QX_SEED /* this game's own: whom the levelled lists of people give in it (quest_level.c) */ };
enum { OSK_QG_GOD = 1u, OSK_QG_NO_FAST_TRAVEL = 2u, OSK_QG_BEAST = 4u, OSK_QG_NO_REPORT = 8u, OSK_QG_NO_LANDING = 32u };
enum { OSK_QC_EXPELLED = 0, OSK_QC_INFAMY, OSK_QC_INFAMY_VIOLENT, OSK_QC_STOLEN, OSK_QC_STOLEN_NOCRIME, OSK_QC_MURDER, OSK_QC_ATTACK,
       OSK_QC_PLAYER_ENEMY /* the game hour + 1 of SetPlayerEnemy(true) (faction 0: of the last one of all) */ };
#define OSK_Q_FIGHT_SENT 15u /* KV_COMBAT (actor, this) = 1: a script set it on the player (StartCombat), it did not come to it by itself */
#define osk_q_bribe_amount osk_quest_bribe_cost
s32 osk_q_actor_level(OskQuestSys *qs, u32 actor);
int osk_q_detects(const OskQuestSys *qs, u32 who, u32 whom);
int osk_q_has_perk(OskQuestSys *qs, u32 actor, u32 perk);
void osk_q_perks_changed(void);
void osk_q_perk_quests(OskQuestSys *qs, u32 perk);                      /* the stages a perk of the player's sets */
void osk_q_service(OskQuestSys *qs, int service, u32 actor, s32 amount); /* OskQuestCallbacks.service */
#define OSK_Q_SLEEP_REG 16
#define OSK_Q_STATS_MEMO 64
const OskQuestActorStats *osk_q_stats(OskQuestSys *qs, u32 actor); /* quest_level.c: of somebody not met yet, NULL = no record */
int osk_q_stats_av(const OskQuestActorStats *s, int av, f32 *out); /* 0 = not one of them */
s32 osk_q_encounter_level(OskQuestSys *qs, u32 actor, int met); /* for its levelled lists */
struct OskRecRace;
int osk_q_npc_stats(const OskQuestSys *qs, const struct OskRecNpc *n, const struct OskRecRace *race, s32 player_level, OskQuestActorStats *o);
#define OSK_Q_BF_SET 0x100u /* bit << 8: that flag was set by a script (else the NPC_ record's applies) */

/* Q2 scenes */
#define OSK_Q_MAX_SCENES 32
#define OSK_Q_SCENE_ACTIONS 320 /* MQ101 execution scene: 251 actions */
enum { SA_IDLE = 0, SA_RUNNING = 1, SA_DONE = 2, SA_LOOP_WAIT = 3 };
typedef struct SceneRun {
    u32 scene;              /* 0 = free */
    s32 phase;              /* current phase index */
    f32 settle;        /* a phase-end fragment is running: the next phase is looked at when it has had its say */
    u32 settle_stack;  /* that fragment's stack (0 = deferred / none): the wait ends when it does */
    f32 phase_time;
    u8 phase_started;
    u8 pad[1];
    u16 order;              /* which scene began after which (1 up): an actor two scenes want is the later one's. 0 = a save
                             * from before this was kept (these bytes were padding) */
    u8 act[OSK_Q_SCENE_ACTIONS];      /* SA_* per action (table order) */
    f32 act_left[OSK_Q_SCENE_ACTIONS];/* seconds left for a running dialogue/timer action */
    u32 act_info[OSK_Q_SCENE_ACTIONS];/* INFO being said (end fragment) */
} SceneRun;
/* T-QUEST: AI package runtime (quest_ai.c) */
#define OSK_Q_SLIDES 24
#define OSK_Q_STATS 160 /* as many as the game's table can hold (game/stats.c) */
#define OSK_Q_SAYS 8
#define OSK_Q_LOS 16
#define OSK_Q_AI_MAX 96
#define OSK_Q_AI_WP 8          /* T-QUEST2: waypoints kept per logical walker */
#define OSK_Q_TRIG_IN 128
#define OSK_Q_SUMMONS 8 /* T-QUEST6: living conjured actors (one per caster) */
#define OSK_Q_BREAK 128 /* T-QUEST8: damaged objects remembered, the veins mined out among them (the oldest one is forgotten) */
#define OSK_Q_XACT 256 /* T-QUEST7: pending activate-parent activations */
#define OSK_Q_FX_OVER 16
typedef struct OskQFxOver { OskScriptValue obj; u32 target, caster; } OskQFxOver;
#define OSK_Q_ABILITIES 160 /* effects of abilities whose scripts run at once (one or two on a creature, the player's) */
#define OSK_Q_FX_RECENT 32 /* T-QUEST6: recently applied magic effects (HasMagicEffect*) */
#define OSK_Q_FX_SECONDS 10.f /* [ASSUMED] how long an applied effect counts as active (durations are not tracked) */
#define OSK_Q_RIDERS 24        /* Actor.SetVehicle riders (MQ101: 10 in two carts) */
#define OSK_Q_TETHERS 8        /* ObjectReference.TetherToHorse carts */
#define OSK_Q_TRAIL 64         /* horse path points per tether, >= 16 units apart (T-QUEST2; T-INTROVIS 48 -> 64) */
#define OSK_Q_QNPK 1024        /* alias actors with own quest-dependent packages (vanilla: see the init log) */
#define OSK_Q_QAPK 6144        /* alias packages (QAPK) flattened with their alias slots (vanilla: 4125) */
#define OSK_Q_QGIFT 512        /* alias keywords and spells (QALX; vanilla and its three DLCs: 274) */
#define OSK_Q_QAFC 2048        /* alias factions (QAFC) indexed by faction (vanilla: 1215) */
#define OSK_Q_TRIG_GRID 9216   /* trigger volume grid entries (a volume is listed in every 4096-unit cell it overlaps; base game 6100, with the DLCs 7418) */
#define OSK_Q_ANIM_REGS 96
enum { AI_SRC_NONE = 0, AI_SRC_NPC = 1, AI_SRC_ALIAS = 2, AI_SRC_SCENE = 3 };
typedef struct AiActor {
    u32 ref;            /* 0 = free */
    u32 pkg;            /* running package (0 none) */
    u32 quest;          /* quest the package belongs to (alias / scene owner; package QNAM) */
    u32 scene;          /* scene action giving the package (src SCENE) */
    s16 scene_act;      /* action row index in the scene */
    u8 src, leaf;       /* AI_SRC_*, current leaf */
    u8 done, proc, moving, seen;  /* package complete; OSK_AIPROC_* of the leaf; moving logically; tracked this scan */
    u8 speed, kind, live, mounted; /* ...; mounted: this actor is the horse of a tracked rider */
    f32 t, eval_t;      /* time in the leaf, time until the next re-evaluation */
    u32 target;         /* target / furniture / patrol node ref */
    u32 node;           /* patrol: current node */
    u32 mark;           /* what the package's place is: he faces its way there when it says one */
    f32 goal[3];
    u32 goal_world, goal_cell;
    f32 radius;
    u32 done_pkg;       /* last completed package (kept done while it stays selected) */
    u32 mount;          /* horse ridden for a "Ride Horse if Possible?" package (moves with the rider) */
    u8 used, strikes, on_dragon, leg; /* leg: `walk` is only a place on a longer way */ /* on_dragon: `mount` is one, which leads him (Miraak in Apocrypha) */ /* used: furniture / idle marker: OnActivate already sent to the target; force greet: greeted; strikes: blows, shots of a UseWeapon */
    u32 topic;          /* force greet: DIAL to open with */
    u32 qapk_gen;       /* alias_gen the list below was built for (0 = never) */
    u16 qapk_n, qapk_idx[15]; /* qs->qapk entries whose alias this actor fills, ascending; n > 15 = scan them all */
    /* T-QUEST2: navmesh waypoints of a logical walk (OskQuestWorldFns.path) */
    f32 wp[OSK_Q_AI_WP][3];
    f32 wp_goal[3];     /* goal the waypoints lead to */
    u32 wp_space;       /* goal world | cell the waypoints were planned in */
    /* the game walks the loaded actor itself (OskQuestWorldFns.walker): its logical position is the actor's */
    f32 walk[3], walk_at[2], stall_t, place_t;
    u32 walk_world, walk_cell;
    f32 ghost_to[2];           /* where its package had it go when it got stuck */
    u8 walking, ghost, place;  /* walking: to `walk`; ghost: it got stuck, the logical walk goes on alone; place: RefState placement seen */
    u8 here, here_place;       /* here: the package is "where it is" (no location): a ride or a MoveTo takes that place along */
    u8 act, act_n;             /* OSK_QAI_ACT_*, how many */
    u32 act_form;              /* issue #4: the shout / spell of the last act (0 none) */
    u32 act_at;                /* issue #4: what that act was aimed at (a Shout package's ShoutTarget), 0 straight ahead */
    u32 perch;                 /* a dragon's perch in the package */
    u8 nwp, iwp, wp_none, flies; /* points, next point, 1 = no path for this goal (walk straight) */
    /* a dragon's flight: OSK_QAI_FLY_*, how long, from where, how fast; the perch it comes down on, sits on or leaves */
    f32 fly_t, fly_from[3], fly_v[3];
    u32 fly_perch;
    u32 fly_world;             /* on its way to another worldspace (fly_away_step): the one it still flies in; 0 none */
    f32 fly_to[3];             /* where it comes down on the ground (Actor.SetAllowFlying(false)) */
    f32 fly_way[3];            /* where its package had it fly before (fly_led) */
    u8 fly_led;
    f32 ground_t;              /* until its abilities are asked again whether it may fly (grounds: it may not) */
    u8 grounds;
    u8 fly, fly_stepped;       /* fly_stepped: fly_step moved it this update */
    u8 with;                   /* a Shout leaf + 1 it does while it flies the current one (Simultaneous); 0 none, or done */
    /* Swept trigger-volume tracking: last checked position and space so fast movement never tunnels thin triggers. */
    f32 trig_prev[3];
    u32 trig_prev_space;
    u8 trig_prev_valid, trig_prev_place;
} AiActor;
typedef struct AiTrigIn { u32 trig, ref; u16 tick, inside; } AiTrigIn; /* T-QUEST8: tick: checks since the last OnTrigger; inside: a script wants OnTrigger */
typedef struct AiTrigCell { u32 space; s16 gx, gy; u32 row; f32 x, y, r2; } AiTrigCell; /* sorted by (space, gx, gy); a circle around the volume */
#define OSK_Q_LOAD_MAX 1024 /* the civil war alone brings several hundred: with 512 its fort got no load events */
typedef struct AiLoad {  /* scripted alias: its ref's load state and (T-QUEST7) location */
    u32 quest, ref, loc;
    u16 alias;
    u8 loaded, seen, loc_known;
} AiLoad;
typedef struct AiAnimReg {
    OskScriptValue recv;    /* script object registered (quest / alias / ref) */
    u32 sender;             /* ref whose animation graph sends the event */
    u32 name;               /* VM name id of the event (lower case) */
    u32 str;                /* event name as registered (for the OnAnimationEvent argument), index in anim_names */
    f32 left;               /* > 0: delivery countdown armed */
    f32 age;
    u8 plays;               /* a thing that was told to play just before */
} AiAnimReg;

/* T-QSPIKE: a condition alias search that can stop at a deadline and continue later (osk_q2_fill_alias_step) */
typedef struct QFillScan {
    const void *mine;   /* OskRecQuestAliasCond being filled (NULL = not started) */
    u8 active, actors_only, closest, write_cache;
    u32 reftype;        /* != 0: candidates are the refs of this location ref type (AND-level HasRefType == 1) */
    u32 cursor;         /* next index in the candidate list (actor rows or all REFL rows) */
    u32 found, key, cn;
    f32 best;
    u32 us;             /* time spent so far */
    f32 cd[32];         /* the 32 nearest matches, or 32 by chance (fill cache) */
    u32 cand[32];
} QFillScan;
/* T-QSPIKE: quest start in progress (story manager starts with OskQuestConfig.start_slice_us > 0) */
#define OSK_Q_START_JOBS 16
#define OSK_Q_STOP_CLEARS 32   /* T-QUEST8: stopped quests whose alias fills are still kept for their last fragments */
#define OSK_Q_OPEN_OBJ 256    /* running quests' open objectives (the journal, the HUD, the map) */
#define OSK_Q_START_WAITERS 8
/* A story event's walk through the story manager's tree (quest_story.c). It stops where a quest's start needs more frames
 * and goes on when that start is decided: a quest whose required alias stayed empty leaves the event to the next one, as
 * if every start had been decided at once. */
#define OSK_Q_SM_DEPTH 13
typedef struct SmWalk {
    OskStoryEvent ev;
    u32 seq;            /* of the event's first start job (QStartJob.seq; 0 = none yet) */
    s32 root;           /* event node being walked (row), the next one is looked for after it */
    s16 qnode;          /* quest node whose quests are tried (row, -1 = none) */
    u16 k, first;       /* its next quest (tried from `first` on) */
    u16 n_here;         /* quests it started for this event */
    u16 started;        /* quests the event started */
    u8 depth, fresh;    /* levels in lv; "do all before repeating": only quests that never ran */
    struct { s16 node, cur; u16 left; } lv[OSK_Q_SM_DEPTH]; /* branch, next child, children left */
} SmWalk;
/* What a start changed before its aliases were all there (start_abort puts it back) */
#define OSK_Q_UNDO_BITS 512
typedef struct QStartUndo {
    u8 restarted;                       /* the quest ran before: stages, objectives below */
    s32 stage;
    u8 stages[OSK_Q_UNDO_BITS / 8], objectives[128];
    u8 kept[OSK_Q_UNDO_BITS / 8];       /* aliases filled before the start (ForceRefTo on a stopped quest) */
    u8 disabled[OSK_Q_UNDO_BITS / 8];   /* aliases whose reference this start disabled ("Initially Disabled") */
    u8 was_set[OSK_Q_UNDO_BITS / 8];    /* ... and a script had enabled before */
} QStartUndo;
typedef struct QStartJob {
    s32 qi;
    u32 seq;            /* order of creation (SendStoryEventAndWait and Quest.Start wait for the job with their number) */
    u32 gen;            /* fill cache generation of this start */
    OskStoryEvent ev;   /* event that started the quest (fill-from-event aliases, event conditions) */
    u8 has_ev, pass;
    u16 alias;          /* next alias (fill_aliases order: pass, index) */
    u16 prev_flags;     /* QState.flags before the start (a start that fails puts them back) */
    u32 updates;        /* frames (job runs) it took */
    u32 us;             /* time spent filling */
    QFillScan scan;
    QStartUndo undo;
    u8 has_walk;        /* the story event that started it goes on when this start is decided */
    SmWalk walk;
} QStartJob;

/* Generic key-value slot: the full (kind, a, b) triple is the key (no packing, so kinds >= 16 and dynamic 0xFF...
 * forms never collide). kind 0 = free. KV_LEGACY slots come from version 1 quest saves, whose key was a packed u64
 * (a = its low half, b = its high half); osk_q_kv moves one into the new form the first time its key is looked up. */
#define KV_LEGACY 0xFFFFu
typedef struct KvSlot {
    u32 a, b;
    u16 kind;
    u16 pad;
    u32 val;
} KvSlot;
OSK_STATIC_ASSERT(sizeof(KvSlot) == 16, "KvSlot size");
/* the packed key version 1 saves used (kept only to find their slots) */
static inline u64 osk_q_kv_legacy_key(u32 kind, u32 a, u32 b) {
    u64 key = ((u64)kind << 60) ^ ((u64)a << 28) ^ (u64)b ^ ((u64)b << 32);
    return key ? key : 1;
}
/* Iteration helpers (both slot forms). 1 = slot s holds (kind, a, *b). */
static inline int osk_q_kv_slot_ab(const KvSlot *s, u32 kind, u32 a, u32 *b) {
    if (s->kind == kind && s->a == a) { *b = s->b; return 1; }
    if (s->kind != KV_LEGACY) return 0;
    u64 rest = ((u64)s->b << 32 | s->a) ^ ((u64)kind << 60) ^ ((u64)a << 28);
    if ((u32)(rest >> 32) != (u32)rest) return 0;
    *b = (u32)rest;
    return 1;
}
/* A slot's byte in kv_kind. Kinds beyond a byte share one with others: osk_q_kv_next stops at some slots too many, never too few. */
static inline u8 osk_q_kv_tag(u32 kind) { return (u8)(kind < 254u ? kind : kind == KV_LEGACY ? 255u : 254u); }
/* 1 = slot s holds (kind, *a, 0) */
static inline int osk_q_kv_slot_a0(const KvSlot *s, u32 kind, u32 *a) {
    if (s->kind == kind && !s->b) { *a = s->a; return 1; }
    if (s->kind != KV_LEGACY) return 0;
    u64 rest = ((u64)s->b << 32 | s->a) ^ ((u64)kind << 60);
    if ((rest & 0x0FFFFFFFu) || (rest >> 60)) return 0;
    *a = (u32)(rest >> 28);
    return 1;
}

/* What a thread of the script VM waits for (osk_script_call_latent kinds; they are in saves: append only) */
enum { OSK_QL_ANIM = 1 /* (ref, event name hash) */, OSK_QL_PATH /* (actor, target) */, OSK_QL_MESSAGE /* (MESG, 0) */, OSK_QL_GIFT /* (actor, 0) */, OSK_QL_SOUND /* (SNDR, ref) */ };
#define OSK_Q_PATHS 8
#define OSK_Q_COND_NATIVES 48
typedef struct OskQCondNative { OskQuestSys *qs; u32 row; } OskQCondNative;

/* What is going on with a reference at the moment: a blow, a bump, a fall, a door on its way. Not in saves: a game that is
 * loaded begins with nobody in the middle of any of it. One slot per (reference, kind); the one that ends first makes room. */
#define OSK_Q_LIVE 96
#define OSK_Q_LIVE_STAYS 1e9f   /* until something else is said of it */
enum { OSK_QLIVE_NONE = 0, OSK_QLIVE_DOOR /* v = 2 opening, 4 closing */, OSK_QLIVE_KNOCK /* v = OSK_QKNOCK_* */,
       OSK_QLIVE_BUMP /* a = who, b = 1 small, v = direction */, OSK_QLIVE_HIT /* a = aggressor, b = flags, src = weapon */,
       OSK_QLIVE_IDLE /* a = the last idle played */, OSK_QLIVE_ARRESTING /* a = whom */,
       OSK_QLIVE_TRESPASS /* a = cell */, OSK_QLIVE_MOTION /* b = OSK_QMOT_* */, OSK_QLIVE_VICTIM /* a = who did them wrong */, OSK_QLIVE_BODY /* a = killer; nobody has found it yet */,
       OSK_QLIVE_ALARMED /* a = the criminal they raise the alarm about */, OSK_QLIVE_WARNS /* a = the trespasser, v = level 0..2 */,
       OSK_QLIVE_FEEDS /* a = whom, b = 1 vampire, 2 cannibal */ };
typedef struct QLive { u32 ref, a, b, src; f32 v, until; u32 kind; } QLive;

struct OskQuestSys {
    u8 hush; /* AddItem / RemoveItem / EquipItem with abSilent: the player is not told (osk_quest_hushed) */
    OskQuestConfig cfg;
    OskScriptVM *vm;
    const void *bind;
    OskQuestTables t;
    /* table views */
    u32 nquest;
    const u32 *qkeys;
    const OskRecQust *qrows;
    QState *qstate;          /* [nquest] */
    u8 *stage_done;          /* bit per absolute QUST stage-list entry */
    u8 *obj_state;           /* per absolute objective entry: OSK_QOBJ_* */
    u32 *alias_fill;         /* per absolute alias entry: filled form id */
    f32 *glob_val;           /* per GLOB row */
    RefState *refs;
    u32 ref_cap, ref_used, ref_kept /* used after the last osk_q_refs_reclaim */;
    u8 ref_full_told;
    u8 refs_own, kv_own; /* the table outgrew the state block and is on the heap (refs_make_room, kv_make_room) */
    KvSlot *kv;
    u8 *kv_kind;            /* [kv_cap] each slot's kind once more (osk_q_kv_tag), in the same block behind kv: osk_q_kv_next */
    u32 kv_cap, kv_used;
    u32 kv_legacy;          /* KV_LEGACY slots still in the table (version 1 save) */
    u32 next_dyn;
    u32 alias_gen;          /* bumped on every alias_fill change (AiActor qapk lists) */
    u32 fact_gen;           /* bumped when a script first has a say in who is in a faction (KV_FACTION) */
    u32 run_gen;            /* bumped on every QS_RUNNING state transition (s_run_alias cache) */
    u32 scene_gen;          /* bumped on every scene start/stop/phase/action state change (s_acting cache) */
    /* condition alias fill: candidates shared by the aliases of one quest start with identical conditions
     * (WIKill05: 20 aliases, one ref scan); valid while fill_gen is unchanged (quest_cond.c) */
    u32 fill_gen;
    int filling;            /* 1 + the quest whose aliases are being filled: what it reserves counts once it has started */
    int reserves;           /* what quests reserve is kept from others: from the first update on (as in the game, where the
                             * quests a new game begins with take what they name) */
    u32 fill_gen_next;      /* allocator for fill_gen values (a deferred start keeps its own across frames) */
    struct { u32 gen, key, n, full; u32 cand[32]; } fill_cache[4];
    u32 fill_cache_next;
    /* T-QSPIKE: time-sliced quest starts (quest.c) */
    QStartJob start_jobs[OSK_Q_START_JOBS]; /* the oldest first, but for those a script waits for (job_next) */
    u32 nstart_jobs, start_seq;
    u32 walk_seq;           /* a resumed story event starts quests: their jobs count as its first one's (waiters) */
    int repeatable;         /* osk_quest_sys_set_repeatable */
    u8 loading;             /* osk_quest_set_loading */
    s32 start_left_us;      /* start work left in this update period */
    u8 start_busy, pad_start[3];
    struct { u32 stack, seq, quest; u8 ok; } start_waiters[OSK_Q_START_WAITERS]; /* SendStoryEventAndWait / Quest.Start threads */
    u32 nstart_waiters;
    struct { u32 qi, stack; f32 left; } stop_clear[OSK_Q_STOP_CLEARS]; /* T-QUEST8; stack: its shut down stage's script, waited for */
    u32 nstop_clear;
    struct { u32 ref; f32 left; } fading[OSK_QUEST_FADING_MAX]; /* Disable(true): what fades out first, seconds to go */
    u32 nfading;
    struct { u32 speaker, info; f32 left; } says[OSK_Q_SAYS]; /* lines of Say that are being spoken */
    struct { u32 quest, stack; f32 left; } scene_stop[16]; /* T-QUEST8: "stop quest on end", after the end fragment */
    u32 nscene_stop;
    struct { u32 scene; f32 left; } scene_upset[4]; /* scenes that ended just now because one of their people died, fights or is talked to */
    u32 upd_us[4];          /* last osk_quest_sys_update: scenes, start queue, AI, script VM (us) */
    /* T-QSPIKE: alias fill speed-ups (quest_cond.c) */
    u32 *actor_rows;        /* REFL row indices of actors (ACHR), table order: actor-only fills scan these */
    u32 nactor_rows;
    struct { u32 cell, world, row; } *script_objs; /* non-actor REFL rows with a script binding, sorted by (cell, world, row) */
    u32 nscript_objs;
    u32 dead0_bits[256];    /* T-QUEST4: hash set of "starts dead" actors (REFL flag): most osk_q_ref_dead calls end here */
    u32 ndead0;
#define OSK_Q_REFL_MEMO 256u /* T-NEON2: 8 entries when cpu_opt OFF, 256 direct-mapped when ON */
    struct { u32 form; const OskRecRefLoc *row; } refl_memo[OSK_Q_REFL_MEMO]; /* osk_q_refl: immutable table cache */
    u32 refl_hits, refl_misses;
    u32 door_gen;           /* a door opened or shut */
    u32 said[OSK_Q_SAID_MAX], n_said; /* references a script turned, deleted or moved since osk_quest_refs_said (more than fit: any) */
    u32 enable_gen;         /* T-NEON2: bumped on every RS_DISABLED_SET/RS_DISABLED/RS_DELETED mutation or load */
    struct { u32 gen, ref; } enable_log[32]; /* which reference each of the last generations was about, 0 = not known */
    u32 lock_gen;           /* issue #21: bumped when a reference is locked or unlocked */
    u32 *lcrt;              /* HasRefType: (ref type, ref) pairs of every location, sorted (osk_q2_lcrt_build) */
    u32 nlcrt;
    u32 item_owner; /* osk_quest_item_owner, for the one item taken next */
    u32 story_luck[2]; /* the test player's: what a random node picks first when it may (0 = the dice as they fall) */
    s16 *sm_first, *sm_next; /* SMND row -> first child / next sibling row (-1 none), quest_story.c */
    u8 lcrt_built;
    u8 vt_memo_list;        /* GetIsVoiceType: last parameter was a FLST (unknown) */
    u32 vt_memo_form;
    u32 cond_ref, cond_pkg; /* whose package's conditions are asked now: its data, whether he runs it yet or not */
    /* world */
    f32 player_pos[3];
    u32 player_world, player_cell;
    double game_days;
    struct OskQStatsMemo { u32 actor; s32 player, day; int ok; OskQuestActorStats s; } stats_memo[OSK_Q_STATS_MEMO]; /* quest_level.c */
    struct OskQEntryMemo { u32 actor, base, entry; s32 player, day, level; } entry_memo[OSK_Q_STATS_MEMO];
    u8 people;              /* osk_quest_people_follow */
    struct { u32 ref, pkg; s32 day; } once[32]; /* packages done that are for once a day (PKDT 0x400) */
    u32 once_at;
    /* HUD: most recently displayed open objective */
    u32 hud_quest, hud_obj;
    /* journal_gen changes with any quest's running / completed / active flag or objective; `open` lists the running
     * quests' open objectives (displayed, not done), rebuilt by osk_q_open_objectives when the count moved on. */
    u32 journal_gen, open_gen;
    OskQuestNews news[OSK_QUEST_NEWS]; /* what the HUD has to tell */
    u32 nnews;
    u32 done_again[8], ndone_again; /* quests that were completed and begin anew, latest last (a job that comes again and again) */
    u32 nopen;
    struct { u16 qi, obj; } open[OSK_Q_OPEN_OBJ];
    OskQuestStats st;
    /* name ids */
    u32 n_oninit, n_ondeath, n_onactivate, n_ondying;
    u32 cls_actor, cls_objectreference, cls_quest, cls_referencealias, cls_locationalias, cls_alias;
    u32 logged_present;      /* bit per presentation native kind logged */
    /* Q2 */
    u32 ncond;
    const OskRecCond *conds;
    u32 player_location;
    u32 used_ref, used_base; /* osk_quest_ref_used */
    u32 rng;
    const OskStoryEvent *cur_event; /* while a story event starts quests (fill-from-event aliases, event conditions) */
    SceneRun scenes[OSK_Q_MAX_SCENES];
    OskQuestQ2Stats q2;
    u32 unknown_funcs[16];   /* first unknown condition functions seen (log once) */
    /* Q3 */
    OskQuestWorldFns wf;
    OskQuestItemFns itf;     /* I1: real inventories */
    OskQuestAvFns avf;       /* T-SKILLS: player skills / level */
    OskQuestCallbacks cb;    /* Skyrim parity callbacks */
    u8 save_request;         /* Game.RequestSave / RequestAutoSave not taken yet (osk_quest_take_save_request) */
    s32 clock_glob[6];       /* GLOB row of GameYear, GameMonth, GameDay, GameHour, GameDaysPassed, TimeScale (-1 none) */
    f32 clock_written[6];    /* values last written by osk_quest_sys_sync_clock */
    int clock_external;      /* sync_clock called: the game owns the clock */
    OskQuestQ3Stats q3;
    /* T-QUEST */
    AiActor ai[OSK_Q_AI_MAX];
    u32 ai_ref[OSK_Q_AI_MAX]; /* ai[].ref, close together: looked through many times a frame */
    u8 ai_hash[256];          /* O(1) open-address map ref -> ai[] slot + 1 (0 = empty) */
    f32 ai_scan_t;
    u32 ai_rr;               /* round-robin cursor for time slicing */
    /* T-QUEST6: effects applied in the last OSK_Q_FX_SECONDS (Actor.HasMagicEffect / HasMagicEffectWithKeyword) */
    struct { u32 target, mgef, caster; f32 until; u8 scripted; f32 duration, magnitude; } fx_recent[OSK_Q_FX_RECENT]; /* T-QUEST7: caster, scripted */
    struct { u32 mgef, actor; u16 n; } abil[OSK_Q_ABILITIES]; /* the KV_ABILITY entries, as ability_list found them */
    u32 nabil;
    u8 abil_known;           /* 0: look again (one came or went, a save was loaded) */
    u32 nfx_scripted;        /* T-QUEST7: fx_recent slots whose effect's ActiveMagicEffect scripts started */
    OskQFxOver fx_over[OSK_Q_FX_OVER]; /* the last that ended (their OnEffectFinish may still ask whom they were on) */
    u32 nfx_over;
    struct { u32 ref, base, parent; f32 left; } xact[OSK_Q_XACT]; /* T-QUEST7: activations on their way to children */
    u32 nxact;
    struct { u32 caster, ref; } summons[OSK_Q_SUMMONS]; /* T-QUEST6: conjured actors (osk_quest_actor_cast) */
    struct { u32 ref, form; } summon_by[OSK_Q_SUMMONS]; /* the spell or shout that did it (not saved) */
#define OSK_Q_LOOKS 16u
    u32 looks[OSK_Q_LOOKS], nlooks; /* who got or lost an ability by a script (osk_quest_looks_changed) */
    struct { u32 ref, base; } conjured[OSK_Q_SUMMONS]; /* those the game itself conjured, while they are there (osk_quest_conjured) */
    u32 summon_rr;
    struct { u32 ref; f32 hp; u8 stage, self; } breaks[OSK_Q_BREAK]; /* T-QUEST8: objects that break (DEST): row in the stage list */
    f32 hit_damage;          /* what the next hit on an object takes from it (osk_quest_hit_damage); 0 = nobody said */
    u32 break_rr, nbreak_self; /* nbreak_self: those damaging themselves */
    u32 fx_next;
    double fx_clock;
    AiTrigIn trig_in[OSK_Q_TRIG_IN];
    u32 trig_gone_rr;
    u32 ntrig_in;
    f32 player_trig_prev[3];
    u32 player_trig_space;
    u8 player_trig_valid;
    struct { u32 trig, quest, actor; s32 stage, prereq; f32 age; u8 was_disabled; } pending_trigs[24]; /* crossed before prereq or EnableNoWait */
    u32 npending_trigs;
    AiTrigCell trig_grid[OSK_Q_TRIG_GRID];
    u32 ntrig_grid;
    u32 save_plugins; /* the plugins (bit = load order) the loaded save has quests of; ~0: nothing to start (osk_quest_start_new_plugins) */
    struct { u32 faction, slot; u32 qi; } qafc[OSK_Q_QAFC]; /* QAFC by faction: alias slot (alias_fill index), quest */
    u32 nqafc;
    struct { u32 form, slot, qi, has; } qgift[OSK_Q_QGIFT]; /* what an alias gives whoever fills it: the keywords by form, then the spells (has: who has it) */
    u32 ngift_kw, ngifts, gift_gen;
    /* SetVehicle / TetherToHorse: offsets in the vehicle's frame at attach time (vehicle heading h0) */
    struct { u32 rider, vehicle; f32 off[3], h0, rh0; } riders[OSK_Q_RIDERS]; /* rh0: rider heading at attach (T-QUEST2) */
    u32 nriders;
    struct {
        u32 cart, horse;
        f32 heading;               /* drawn yaw of the cart (= rot[2]); riders turn with it */
        f32 horse_heading;         /* live travel heading of the tethered horse */
        f32 tow;                   /* T-INTROVIS: path distance horse -> front axle (cart origin), fixed at tether time */
        f32 last[3];               /* horse position at the previous update (teleport check) */
        f32 rear[3];               /* tractor-trailer trailing rear axle world position */
        f32 pos[3], rot[3];        /* smoothed cart origin + REFR rotation (pitch, roll, yaw) */
        f32 wheel_z[2];            /* last grounded front/rear axle Z (avoids path_z fallback on slopes) */
        f32 zv, rv[3];             /* spring velocities: height, rotation */
        u8 settled, row, frozen, horse_moving, parked_div; /* settled 0: snap springs; frozen: Motion_Keyframed/Fixed */
        f32 lie[3][2];             /* the ground under each row's left and right wheel, above the path's height there */
        f32 trail[OSK_Q_TRAIL][3]; /* the horse's walked path (ring, >= 16 units apart); both axles roll along it */
        u32 trail_n, trail_head;
    } tethers[OSK_Q_TETHERS];
    u32 ntethers;
    struct { u32 ref, idle; f32 started; } idle_play[OSK_Q_RIDERS]; /* T-INTROVIS: Actor.PlayIdle of riders (cart idles) */
    u32 nidle_play;
    struct { u32 ref; f32 t, pos[3], rot[3]; u8 at; } pose[4]; /* Helgen's block: who plays what there */
    u32 npose;
    u32 tied[16], ntied;   /* came off a prisoners' cart: their hands stay bound until the dragon; ~ref: a script bound them (OffsetBoundStandingStart) */
    u32 restrained[128], nrestrained; /* RS_RESTRAINED actors (SetRestrained / EnableAI(false)) */
    f32 player_vehicle_pos[3];
    u32 player_vehicle;
    u32 player_move_pending; /* updates left in which the game may still report the pre-MoveTo position */
    u8 fast_travelling;      /* inside Game.FastTravel: the player_moved hook it calls is a fast travel */     /* vehicle the player rides (0 none); the game places the player at player_vehicle_pos */
    struct { u32 slot, pkg, qi; } qapk[OSK_Q_QAPK]; /* QAPK flattened: alias slot, package, quest (table + list order) */
    u32 nqapk;
    /* alias slots whose actor (forced ref / unique actor) has packages of its own that depend on the quest (QNAM or a
     * condition naming it): tracked like alias package actors while the quest runs (dunDarklightQST's Illia escorts
     * the player with her own GetStage-conditioned packages and has no alias package) */
    struct { u32 slot; u16 qi, pad; } qnpk[OSK_Q_QNPK];
    u32 nqnpk;
    AiAnimReg anim[OSK_Q_ANIM_REGS];
    struct { f32 at; u32 ref; } played[16]; /* things told to play lately */
    u32 nplayed;
    AiLoad load[OSK_Q_LOAD_MAX];
    u32 nload;
    u8 load_backlog;        /* load transitions left over in this pass (rate limit): another pass follows */
    u8 load_active;         /* T-QSPIKE: a load pass is walking the quests (LOAD_PASS_FRAMES updates) */
    u32 load_qi, load_cur;  /* next quest row of the pass; next AiLoad entry (walk-order hint) */
    u8 place_unknown, unload_due; /* the player is in another place and the game cannot say yet which location it is: things that hear he has gone wait */
    f32 unknown_t;
    u32 cl_cell, cl_next;   /* T-QUEST2: cell-load pass: interior the player entered, next bindings form to look at */
    u32 un_next;            /* next ref state unload_step looks at */
    u32 load_late[64], nload_late; /* loaded from a save in the middle of a move: they hear it when that is over */
    f32 trap_t;                    /* how long the bars of Saarthal are up for nothing (trap_right_step) */
    f32 vision_t;                  /* how long Saarthal's vision should have begun (vision_right_step) */
    u32 cl_mnext;           /* T-QUEST8: ... then the next ref state (refs that were moved into the cell) */
    u8 cl_active, cx_active, cx_on, pad_cl[1];
    /* T-QUEST8: what the player can use around them (levers, altars, scripted furniture, talking activators): a list
     * built a slice of 'REFL' at a time when the space changes (near_step); osk_quest_use_target looks in it */
    QNearUse near_use[OSK_Q_NEAR_USE];
    u32 nnear, near_next, near_cell, near_world, near_alias_gen;
    f32 near_again;
    f32 near_at[2];
    /* issue #10: NPCs that are in no alias whose own (NPC_) package list has a force greet: placed actors found in
     * 'REFL' a slice at a time (fg_next; fg_built once walked), and the loaded ones the game reports (near_actors_fn) */
    u32 fg_refs[OSK_Q_GREETERS];
    u32 nfg, fg_next;
    u8 fg_built, pad_fg[3];
    u32 (*near_actors_fn)(void *user, OskQuestNearActor *out, u32 cap);
    void *near_actors_user;
    /* what the player rides (osk_quest_player_mounted, every frame), and what he asks of a dragon */
    struct { u32 ref, look; u8 flies, land, found; f32 at[3], t; } pmount; /* land: he wants down; found: at `at`; look: how many places were looked at */
    u32 dragon_ground[8]; /* fighting dragons the actor module has on the ground (landed / Dragonrend): GetFlyingState 0 */
    /* issue #9: activators of the loaded cells that are not in 'REFL' (non-persistent REFRs whose script is on the
     * base ACTI: standing stones, shrines), reported by the game (world_acti_fn) */
    u32 (*world_acti_fn)(void *user, u32 world, u32 cell, const f32 pos[3], f32 radius, OskQuestWorldActi *out, u32 cap);
    void *world_acti_user;
    u32 wacti_frame;
    /* T-QUEST4 experiment (OSK_EXT_CELL_PASS=1): exterior 5 x 5 grid window around the player, the previous one */
    s32 cx_gx, cx_gy, cx_ogx, cx_ogy;
    u32 cx_world, cx_oworld, cx_next;
    f32 trig_acc;           /* T-QSPIKE: trigger checks owed (slots; each slot every TRIG_PERIOD) */
    u32 trig_rr;            /* next trigger slot: 0 = player, 1 + i = ai[i] */
    u32 n_onload, n_onlocchange, n_oncellload, n_oncellattach, n_onunload, n_oncelldetach, n_onopen;
    u32 n_onsit, n_ongetup; /* T-QUEST8 */
    u8 sleep_stop; /* updates until OnSleepStop is sent (osk_quest_sleep) */
    u8 player_plays; /* osk_quest_player_plays */
    struct { u32 ref; f32 t; } door_way[4]; /* load doors the player is on his way through (osk_q_door_way) */
    u8 player_busy; /* osk_quest_player_busy */
    u32 player_seat; f32 player_seat_pos[3]; /* furniture the player uses, where they were then (T-QUEST8) */
    char anim_names[OSK_Q_ANIM_REGS][32];
    u32 player_controls;
    u32 player_foe;         /* osk_quest_player_fights */
    u8 player_ai_driven, race_menu_open, camera, game_fights; /* (osk_quest_game_fights) */
    u32 fights_real;         /* saved: 1 who has KV_COMBAT = the player noticed him or was sent by a script; 2 which of the two (osk_q_ai_after_load) */
    u32 n_onpackagestart, n_onpackageend, n_onpackagechange, n_ontriggerenter, n_ontriggerleave, n_ontrigger, n_onanimationevent;
    u32 n_oncombatstatechanged, n_onhit, n_ontraphit, n_ontraphitstart, n_ontraphitstop;
    OskQuestAiStats ai_st;
    /* quest_more.c */
    struct { u32 ref; f32 to[3], turn[3], speed; } slides[OSK_Q_SLIDES]; /* ObjectReference.TranslateTo */
    /* of the same slot: SplineTranslateTo's curve (bend 0 = straight), where it set out, how far along (0 .. 1), radians/s */
    struct { f32 from[3], dir[3], bend, t, turn_speed; u32 near_told; } slide_way[OSK_Q_SLIDES];
    struct { OskScriptValue self; u32 who, what; u8 once, sees, held; } los[OSK_Q_LOS]; /* RegisterForLOS */
    f32 los_t;
    s32 stat_was[OSK_Q_STATS]; /* the statistics as the last update saw them (RegisterForTrackedStatsEvent) */
    u8 stats_seen;
    QLive live[OSK_Q_LIVE];
    u32 nlive;              /* slots in use, at the front */
    f32 player_vel[3], player_was[3]; /* units/s over the last update; where they were then */
    u32 player_was_world, player_was_cell;
    u8 player_seen, player_new_space; /* player_was is set; the player came into another space with this update */
    f32 last_dt, body_t;    /* the last update's seconds; until the next look for bodies */
    /* Cached FLST form IDs actively registered via AddInventoryEventFilter (avoids O(all FLSTs) scan per item!). */
    u32 invfilt_flst[64];
    u32 invfilt_flst_n;
    u8 invfilt_flst_dirty, invfilt_flst_full;
    u8 sm_quest_start;      /* the story tree has an event node for quest starts ('QSTR') */
    f32 skipped_t; /* hours have just passed: who is on the way arrives (osk_quest_hour_passes) */
    u32 put_i;     /* the references still to be looked through this hour (put_step) */
    u32 put_hour;
    u8 turns_due;  /* ... and who has no AI slot is asked where it is now (turns_step) */
    u32 ai_arrived[OSK_Q_AI_MAX]; /* who of them has */
    struct { u32 ref; f32 t; } beside[8]; /* came with the player and waits for a place beside him (osk_q_ai_player_left) */
    u8 let_go_due; /* a save was just loaded: people it has halfway go on with their day */
    u8 sm_quest_busy;
    u32 dropped_ref[16], ndropped_ref; /* references the player dropped as plain piles (osk_quest_item_left) */
    u32 talking; /* who the player talks to */
    struct { u32 actor; s16 type, value; } emotion[8]; /* TRDT emotion of the lines being said (osk_quest_set_line_emotion) */
    struct { u32 stack, actor, target; f32 left; } paths[OSK_Q_PATHS]; /* Actor.PathToReference nobody walks: there after the time it takes */
    f32 anim_s; /* how long the game takes for what play_anim was just asked to play, 0 = it does not play it */
    OskScriptNativeFn play_anim; /* PlayAnimationAndWait without the wait (quest_ai.c: it swings the gate) */
    f32 shader_next;         /* seconds to the next look at timed effect shaders, < 0 = none */
    OskQCondNative cond_native[OSK_Q_COND_NATIVES]; /* natives that are a condition function (quest_more.c) */
    /* osk_quest_set_save_extra: another module's state (dialogue) inside the quest blob */
    u32 (*xsave)(void *user, void *out, u32 cap);
    void (*xload)(void *user, const void *data, u32 size);
    void *xsave_user;
};
enum { QCLK_YEAR = 0, QCLK_MONTH, QCLK_DAY, QCLK_HOUR, QCLK_DAYS_PASSED, QCLK_TIMESCALE };

/* table helpers */
static inline const u32 *osk_q_list(const void *tab, OskRecList l, u32 w) { return osk_rec_list(tab, l, w); }
int osk_q_index(const OskQuestSys *qs, u32 quest);  /* row index or -1 */
/* An objective is displayed, completed or failed (one OSK_QOBJ_* bit; on = 2: even if it is displayed already, abForce), or
 * dormant again (on = 0), by the original's rules (defined in quest.c). */
void osk_q_quest_over(OskQuestSys *qs, u32 qi, int failed); /* completed or failed: flags and news */
const char *osk_q_objective_set(OskQuestSys *qs, u32 quest, u32 objective, u32 bit, int on);
const char *osk_q_str(const OskQuestSys *qs, u32 off);
RefState *osk_q_ref(OskQuestSys *qs, u32 form, int create);
int osk_q_ref_gone(const OskQuestSys *qs, u32 form);
u32 osk_q_refs_reclaim(OskQuestSys *qs); /* frees rows that say nothing; returns how many */
/* T-QUEST4: dead = killed / Kill() (RS_DEAD), or a placed body (ACHR "Starts Dead") not resurrected */
int osk_q_ref_dead(OskQuestSys *qs, u32 form);
int osk_q_is_child(OskQuestSys *qs, u32 ref);
int osk_q_kill_spares(OskQuestSys *qs, u32 a, u32 killer); /* Actor.Kill does not kill him: he goes down, if anything */
void osk_q_boss_state(OskQuestSys *qs, u32 ref); /* quest_reset.c: it died or got up: is its location cleared? */
void osk_q_location_set_cleared(OskQuestSys *qs, u32 loc, int on);
void osk_q_cell_crossed(OskQuestSys *qs, u32 ref, int was_loaded); /* quest_more.c: a script moved it; it may have left, or come into, the loaded cells */
const OskRecRefLoc *osk_q_refl(const OskQuestSys *qs, u32 form);
extern int g_osk_q_refl_cache_opt; /* T-NEON2: 0 = 8-entry memo (default), 1 = 256-entry direct-mapped cache */
static inline u32 osk_q_refl_slot(u32 form) {
    return g_osk_q_refl_cache_opt ? ((form * 2654435761u) >> 24) : ((form ^ (form >> 3) ^ (form >> 7)) & 7u);
}
/* T-QUEST6: keywords of a magic effect / spell from the OskQuestFormKw index. 1 = listed (out / n set). */
int osk_q_form_keywords_magic(const OskQuestSys *qs, u32 form, const u32 **out, u32 *n);
u32 osk_q_summon_npc(const OskQuestSys *qs, u32 form);
/* Seeds the osk_q_refl memo with a row the caller already has (alias fill scans). */
static inline void osk_q_refl_prime(OskQuestSys *qs, u32 form, const OskRecRefLoc *row) {
    u32 k = osk_q_refl_slot(form);
    qs->refl_memo[k].form = form;
    qs->refl_memo[k].row = row;
}
static inline void osk_q_bump_enable_ref(OskQuestSys *qs, u32 ref) { /* ref: the one that was switched or moved; 0 = many */
    qs->enable_gen++;
    if (!qs->enable_gen) qs->enable_gen = 1u;
    qs->enable_log[qs->enable_gen & 31u].gen = qs->enable_gen, qs->enable_log[qs->enable_gen & 31u].ref = ref;
}
static inline void osk_q_bump_enable_gen(OskQuestSys *qs) { osk_q_bump_enable_ref(qs, 0); }
/* ... and of a reference that the world may not have asked about so far (it is neither persistent nor has it an enable parent) */
static inline void osk_q_ref_said(OskQuestSys *qs, u32 ref) {
    if (qs->n_said < OSK_Q_SAID_MAX) qs->said[qs->n_said] = ref;
    if (qs->n_said <= OSK_Q_SAID_MAX) qs->n_said++;
    osk_q_bump_enable_ref(qs, ref);
}
static inline void osk_q_any_ref_said(OskQuestSys *qs) { /* a game was loaded */
    qs->n_said = OSK_Q_SAID_MAX + 1u;
    osk_q_bump_enable_gen(qs);
}
u32 osk_q_ref_base(const OskQuestSys *qs, u32 form);
u32 osk_q_unique_ref(const OskQuestSys *qs, u32 npc); /* placed reference of a unique actor base (LCTN LCUN/ACUN), 0 none */
int osk_q_ref_loc(const OskQuestSys *qs, u32 form, f32 pos[3], f32 rot[3], u32 *world, u32 *cell);
int osk_q_ref_loaded(const OskQuestSys *qs, u32 form);
int osk_q_ref_off(OskQuestSys *qs, u32 ref); /* a loaded one was disabled: OnUnload */
int osk_q_ref_load(OskQuestSys *qs, u32 ref); /* its scripts begin, or hear that it loaded, unless they have been told; 1: something was sent */
void osk_q_ref_told(OskQuestSys *qs, u32 ref, int loaded); /* its scripts have the load events (1) or those of its going (0) */
int osk_q_ref_has_3d(const OskQuestSys *qs, u32 form);
u32 *osk_q_kv(OskQuestSys *qs, u32 kind, u32 a, u32 b, int create);
void osk_q_scripts_anew(OskQuestSys *qs, u32 ref);
void osk_q_visual(OskQuestSys *qs, u32 rfct, u32 ref, u32 target, f32 seconds); /* VisualEffect.Play (< 0 until stopped), 0 Stop */
void osk_q_faction_set(OskQuestSys *qs, u32 actor, u32 faction, s32 rank); /* -1: out of it */
void osk_q_player_enemy(OskQuestSys *qs, u32 faction, int on);         /* Faction.SetPlayerEnemy */
int osk_q_is_player_enemy(OskQuestSys *qs, u32 faction);               /* ... and whether it still is */
void osk_q_ashes_gone(OskQuestSys *qs, u32 actor); /* he lives again */
void osk_q_kv_remove(OskQuestSys *qs, u32 kind, u32 a, u32 b); /* frees the slot (and a version 1 slot of the key) */
/* T-QUEST3 form lists ('FLST' table + FormList.AddForm): `form` (or a reference's base) is in `list`, nested lists
 * followed (4 levels). osk_q_flst_entries: the static entries (NULL when `list` is no FLST). */
int osk_q_form_in_list(OskQuestSys *qs, u32 list, u32 form);
const u32 *osk_q_flst_entries(const OskQuestSys *qs, u32 list, u32 *count);
int osk_q_is_flst(const OskQuestSys *qs, u32 form);
u32 osk_q_flst_at(OskQuestSys *qs, u32 list, s32 idx); /* AddForm's forms too, 0 past the end */
s32 osk_q_list_count(OskQuestSys *qs, u32 who, u32 item); /* osk_q_item_count, of a form list all its items */
int osk_q_alias_faction(OskQuestSys *qs, u32 actor, u32 faction); /* QAFC (quest_ai.c) */
void osk_q_alias_joins(OskQuestSys *qs, u32 slot, u32 ref);
int osk_q_alias_keyword(const OskQuestSys *qs, u32 ref, u32 keyword);
void osk_q_alias_leaves_factions(OskQuestSys *qs, u32 ref);
void osk_q_set_vehicle(OskQuestSys *qs, u32 rider, u32 vehicle); /* Actor.SetVehicle (quest_ai.c), 0 = get off */
void osk_q_tether(OskQuestSys *qs, u32 cart, u32 horse);        /* ObjectReference.TetherToHorse */
void osk_q_untether_horse(OskQuestSys *qs, u32 horse);          /* remove tether when horse is disabled */
void osk_q_velocity(OskQuestSys *qs, u32 ref, f32 v[3]); /* quest_ai.c: how it moves now, units/s */
void osk_q_live_alarm(OskQuestSys *qs, u32 who, u32 criminal); /* they call for help (GetAlarmed) */
void osk_q_live_reported(OskQuestSys *qs, u32 victim, u32 trespasser);
void osk_q_ai_cond_state(const OskQuestSys *qs, u32 ref, int *moving, int *sitting, int *flying_state);
u32 osk_q_fdir(const OskQuestSys *qs, u32 form); /* table fourcc or 0 */
u32 osk_q_base_type(const OskQuestSys *qs, u32 base); /* record type or 0; doors, activators, furniture and plants too */
void osk_q_bind_natives(OskQuestSys *qs);
/* quest_cond.c: the value of condition function `func` (CTDA index) for `ref`, as a native sees it */
f32 osk_q_cond_value(OskQuestSys *qs, u32 func, u32 ref, u32 p1, u32 p2);
int osk_q_cond_known(u32 func); /* TESV.exe has that condition function */
u32 osk_q_x(const OskQuestSys *qs, u32 ref, u32 key);          /* KV_XSTATE value, 0 = none */
void osk_q_x_set(OskQuestSys *qs, u32 ref, u32 key, u32 val);  /* 0 removes it */
int osk_q_relation(const OskQuestSys *qs, u32 ref_a, u32 ref_b, u32 i, OskQuestRelation *out); /* by reference; b 0: the i-th */
int osk_q_worn_keyword(OskQuestSys *qs, u32 actor, u32 kw, int armor_only); /* worn items with the keyword: count */
int osk_q_item_has_keyword(const OskQuestSys *qs, u32 item, u32 kw);        /* WEAP / ARMO / ... rows: -1 unknown */
u32 osk_q_worn_item(OskQuestSys *qs, u32 actor, int left_hand, u32 type); /* quest_more.c: equipped WEAP / ARMO form */
s32 osk_q_equipped_type(OskQuestSys *qs, u32 actor, int hand);
s32 osk_q_faction_stat(const OskQuestSys *qs, u32 faction, u32 what); /* KV_CRIME */
int osk_q_item_row(const OskQuestSys *qs, u32 form, OskRecItem *out, u32 *fourcc); /* value, weight, keywords of any item */
int osk_q_speech_state(const OskQuestSys *qs, u32 actor, u32 bit); /* 1 bribed, 2 intimidated: for one day */
f32 osk_q_graph_variable(OskQuestSys *qs, u32 ref, const char *name, int kind); /* behaviour graph variable: 0 float, 1 int, 2 bool */
u32 osk_q_scripts_base(const OskQuestSys *qs, u32 ref);                    /* whose scripts run on it: its base's, or the template's */
void osk_q_actor_ability(OskQuestSys *qs, u32 actor, u32 spell, int on);   /* AddSpell / RemoveSpell of an ability or disease: its effects' scripts */
void osk_q_ability_start(OskQuestSys *qs, u32 actor, u32 mgef);              /* an effect it always has: its scripts, unless they run already */
int osk_q_same_side(OskQuestSys *qs, u32 a, u32 b);                        /* one fights for the other, or both for a third */
int osk_q_hostile_to(OskQuestSys *qs, u32 a, u32 b);                        /* Actor.IsHostileToActor */
int osk_q_effect_on(OskQuestSys *qs, u32 ref, u32 mgef, u32 keyword);       /* the game's active effects, else the module's log */
void osk_q_pose_stop(OskQuestSys *qs, u32 ref);                             /* quest_ai.c: what PlayIdle has him do is over */
f32 osk_q_heading(const OskQuestSys *qs, u32 a, u32 b);                     /* quest_cond.c: GetHeadingAngle, degrees */
int osk_q_los(OskQuestSys *qs, u32 from, u32 to);                           /* quest_cond.c: GetLineOfSight, Actor.HasLOS */
void osk_q_crime_note(OskQuestSys *qs, u32 faction, s32 gold, int violent, u32 what); /* infamy; what: OSK_QC_MURDER / ATTACK, 0 */
void osk_q_speech_set(OskQuestSys *qs, u32 actor, u32 bit, int on);          /* Actor.SetBribed (1) / SetIntimidated (2) */
u32 osk_q_furniture_of(OskQuestSys *qs, u32 ref);                           /* quest_cond.c: furniture the actor uses */
void osk_q_more_natives(OskQuestSys *qs);
void osk_q_slides_step(OskQuestSys *qs, f32 dt);
void osk_q_los_step(OskQuestSys *qs, f32 dt);
void osk_q_stats_step(OskQuestSys *qs);
void osk_q_av_mod(OskQuestSys *qs, u32 actor, int av, f32 by);
void osk_q_av_mod_max(OskQuestSys *qs, u32 actor, int av, f32 by); /* the maximum, and what is left of it with it */
u32 osk_q_scene_of(const OskQuestSys *qs, u32 ref); /* the scene it plays in */
int osk_q_say(OskQuestSys *qs, u32 speaker, u32 topic); /* 1: there was a line */
int osk_q_saying(const OskQuestSys *qs, u32 speaker);
int osk_q_ai_package_place(OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell);
void osk_q_ai_on_stage_set(OskQuestSys *qs, u32 quest);
void osk_q_ai_on_ref_enabled(OskQuestSys *qs, u32 ref);
u32 osk_q_ai_pkg_quest(const OskQuestSys *qs, u32 pkg);
u32 osk_q_place(OskQuestSys *qs, u32 base, u32 at_ref);
int osk_q_alias_filled_index(const OskQuestSys *qs, u32 quest, u32 alias_id, u32 *abs_index);
/* Q3 */
u32 osk_q_cell_reset(OskQuestSys *qs, u32 cell);     /* Cell.Reset: the dead of it that come back; how many */
void osk_q_actor_died(OskQuestSys *qs, u32 victim, u32 killer); /* dead flag, dead count, OnDeath to ref + aliases */
void osk_q_subst_aliases(const OskQuestSys *qs, u32 quest, const char *in, char *out, u32 cap);
void osk_q_open_objectives(OskQuestSys *qs);
const OskRecNpc *osk_q_traits_npc(const OskQuestSys *qs, u32 ref); /* NPC_ row giving race/sex/voice (world fns first) */
/* Q2 */
void osk_q2_init(OskQuestSys *qs);
void osk_q2_lcrt_build(OskQuestSys *qs);               /* HasRefType index; load time (also on first use) */
size_t osk_q_story_index_size(const OskQuestTables *t); /* bytes for osk_q_story_index */
void osk_q_story_index(OskQuestSys *qs, s16 *mem);     /* SMND first child / next sibling rows */
int osk_q_faction_rank(OskQuestSys *qs, u32 actor, u32 faction); /* -2 not a member */
/* T-QUEST5: the NPC_ that holds a template-controlled part of an actor base: follows TPLT while the ACBS template flag
 * is set (0x4 factions, 0x10 AI data, ...; NPC_ templates only, levelled lists end the walk). NULL = no NPC_ row. */
#define OSK_TPL_TRAITS 0x1u
#define OSK_TPL_BASE_DATA 0x80u
#define OSK_TPL_FACTIONS 0x4u
#define OSK_TPL_SPELL_LIST 0x8u
#define OSK_TPL_STATS 0x2u
#define OSK_TPL_INVENTORY 0x100u
#define OSK_PLAYER_FACTION 0x00000DB1u /* Skyrim.esm PlayerFaction */
#define OSK_TPL_AI_DATA 0x10u
#define OSK_Q_AV_WARD 63 /* actor value WardPower */
int osk_q_is_equipped(OskQuestSys *qs, u32 actor, u32 item); /* T-QUEST8: worn item / voice slot */
u32 osk_q_magic_form_type(const OskQuestSys *qs, u32 form); /* SPEL / SHOU / MGEF from the spell index, 0 unknown */
int osk_q_stopping(const OskQuestSys *qs, int qi); /* it stopped and its shut down stage's script still runs: it cannot start yet */
u32 osk_q_form_type(const OskQuestSys *qs, u32 form); /* record type of any form (REFR / ACHR for references), 0 unknown */
u32 osk_q_spell_flags(const OskQuestSys *qs, u32 spell); /* OSK_QSPELL_* (0: not in the spell index) */
void osk_q_script_cast(OskQuestSys *qs, u32 src, u32 spell, u32 target, u32 who); /* Spell.Cast, RemoteCast: who = to blame, 0 the source */
const OskQuestSpellRow *osk_q_spell_row(OskQuestSys *qs, u32 spell);
void osk_q_spell_lands(OskQuestSys *qs, u32 caster, u32 spell, u32 target); /* T-QUEST8: its effects and hit, for scripts */
f32 osk_q_av_get(OskQuestSys *qs, u32 actor, int av); /* actor value (game hook, script override, record default) */
const struct OskRecNpc *osk_q_npc_part(const OskQuestSys *qs, u32 base, u32 tpl_flag);
/* The same for a reference, and the only right way to ask about an actor. Its own placed record comes first; where that takes
 * the part from a levelled list (most bandits, soldiers, Falmer...: LvlBanditMissile -> LCharBanditMissile), what the game
 * picked has it: `npc` (what it looks like, 0 = not known), its traits NPC_ (world fns), else an entry of the list. NULL =
 * nothing known. (Alduin at Helgen looks like AlduinBase, which is aggressive; his own record is not, and he leaves the
 * player alone until a script sets him on.) */
const struct OskRecNpc *osk_q_actor_npc_part_as(const OskQuestSys *qs, u32 actor, u32 npc, u32 tpl_flag);
const struct OskRecNpc *osk_q_actor_npc_part(const OskQuestSys *qs, u32 actor, u32 tpl_flag);
u32 osk_q_leveled_base(OskQuestSys *qs, u32 ref); /* what Actor.GetLeveledActorBase gives */
u32 osk_q_entry(const OskQuestSys *qs, u32 actor, u32 base); /* the levelled list's entry it is, 0 = its base takes from none */
u32 osk_q_npc_part_form(const OskQuestSys *qs, u32 base, u32 tpl_flag); /* the same, as a form id (base if none) */
#define OSK_TPL_SCRIPT 0x200u
/* Fills a condition / find-matching / from-event alias; returns the form or 0. */
u32 osk_q2_fill_alias(OskQuestSys *qs, int qi, const OskRecQuestAlias *a);
/* Same, resumable: returns 1 with *out set when done, 0 when deadline (osk_time_us, 0 = none) passed first; call again
 * with the same scan state to continue. At least one candidate is checked per call. */
/* a number from 0 up to 1 */
static inline f32 osk_q_rand01(OskQuestSys *qs) {
    qs->rng = qs->rng * 1664525u + 1013904223u;
    return (f32)(qs->rng >> 8) / 16777216.f;
}
int osk_q2_fill_alias_step(OskQuestSys *qs, int qi, const OskRecQuestAlias *a, QFillScan *sc, u64 deadline, u32 *out);
/* An alias of a running quest that reserves its form holds it (never so for the player): others look elsewhere. */
int osk_q_reserved(const OskQuestSys *qs, u32 form);
/* May `form` fill the alias: reserved, dead or disabled ones only where the alias allows them */
int osk_q2_alias_free(OskQuestSys *qs, const OskRecQuestAlias *a, u32 form, int state);
int osk_q2_alias_fits(OskQuestSys *qs, int qi, const OskRecQuestAlias *a, u32 form);
/* T-QSPIKE quest start jobs (quest.c) */
void osk_q_cells_inside(const OskQuestSys *qs);
u32 osk_q_kv_next(const OskQuestSys *qs, u32 i, u32 kind);
int osk_q_start_deferred(OskQuestSys *qs, u32 quest, const OskStoryEvent *ev); /* 0 no, 1 runs, 2 its aliases are still being filled */
void osk_q_start_walk(OskQuestSys *qs, u32 quest, SmWalk *w); /* the walk goes on (osk_q_story_resume) when that start is decided */
void osk_q_story_resume(OskQuestSys *qs, SmWalk *w, u32 quest, int started);
u32 osk_q_reftype_count(OskQuestSys *qs, u32 loc, u32 ref_type, int dead); /* T-QUEST8: alive / dead actors of a location ref type */
int osk_q_race_has_keyword(const OskQuestSys *qs, u32 race, u32 kw);
u32 osk_q_race_of(OskQuestSys *qs, u32 ref); /* of an actor, as scripts changed it (Actor.SetRace) */
int osk_q_form_has_keyword(OskQuestSys *qs, u32 form, u32 kw); /* any form: own, base, race keywords */
int osk_q_npc_has_keyword(const OskQuestSys *qs, const OskRecNpc *n, u32 kw); /* the NPC's own keywords and its race's */
int osk_q_quest_ran(const OskQuestSys *qs, u32 quest); /* T-QUEST3: started at least once (QS_STARTED) */
void osk_q_start_jobs_run(OskQuestSys *qs);            /* runs queued starts until start_left_us is used up */
void osk_q_start_complete(OskQuestSys *qs, int qi);    /* finishes a STARTING quest now (scripts touched it) */
void osk_q_start_complete_all(OskQuestSys *qs);
int osk_q_start_wait_ex(OskQuestSys *qs, u32 stack, int initial_ok); /* SendStoryEventAndWait: 1 = registered (latent) */
int osk_q_start_script(OskQuestSys *qs, u32 quest, u32 stack); /* Quest.Start(): 0/1 done, -1 latent */
/* Opening hours of a door from outside into a place with an owner and a lock: 1 locked now, 0 open, -1 = no such door */
int osk_q_door_hours(OskQuestSys *qs, u32 ref);
f32 osk_q_prop_anim(OskQuestSys *qs, u32 ref, const char *anim, const char *event); /* OSK_QDO_ANIM(_WAIT): seconds */
/* quest_route.c: t->pos/world/cell = the target's place; leaves there what the player's marker points at (and door, approx,
 * way). 0 = the target is in another space and no doors lead there (nothing but way is written). */
int osk_q_route(const OskQuestSys *qs, int ignore_locks, OskQuestTarget *t);
void osk_q_route_budget(u32 renewals); /* ways looked for again, until set anew, only because someone walked on (~0: all) */
void osk_q_route_reset(void);
u32 osk_q_route_doors(const OskQuestSys *qs, const OskQuestTarget *to, u32 *door, u32 cap);
int osk_q_route_avoid(u32 door); /* the test player: another way round, if there is one */
int osk_q_ref_is_locked(const OskQuestSys *qs, u32 ref); /* runtime RS_LOCKED override, else ESM DOOR/REFL lock data */
void osk_q2_quest_started(OskQuestSys *qs, u32 quest);
const OskRecQcnd *osk_q2_qcnd(const OskQuestSys *qs, u32 quest);
int osk_q2_event_fits(OskQuestSys *qs, int qi, const OskStoryEvent *ev);
void osk_q_story_script_event(OskQuestSys *qs, u32 quest, const OskStoryEvent *ev); /* OnStory* to the started quest */

/* T-QUEST */
s32 osk_q_bounty(OskQuestSys *qs, u32 faction, int violent);
u32 osk_q_crime_faction(OskQuestSys *qs, u32 actor);
int osk_q_faction_reaction(OskQuestSys *qs, u32 a, u32 b); /* 0 neutral 1 enemy 2 ally 3 friend */
int osk_q_actor_relation(OskQuestSys *qs, u32 a, u32 b); /* GetFactionRelation between two actors */
QNearUse *osk_q_near_slot(OskQuestSys *qs, u32 ref, const f32 pos[3]); /* its entry, a new one, or NULL: full of nearer ones */
int osk_q_near_judge(OskQuestSys *qs, u32 ref, u32 base, QNearUse *n);  /* fills base, use, breaks */
int osk_q_use_does(const OskQuestSys *qs, u32 ref, u32 base);           /* using it does something */
int osk_q_in_running_alias(const OskQuestSys *qs, u32 ref);
int osk_q_spell_aimed(const OskQuestSys *qs, u32 spell);
void osk_q_anim_waiters(OskQuestSys *qs, u32 sender, const char *name); /* WaitForAnimationEvent: the event came */
void osk_q_tracked_register(OskQuestSys *qs, OskScriptValue self, int on); /* RegisterForTrackedStatsEvent */
void osk_q_more_step(OskQuestSys *qs, f32 dt); /* quest_more.c timers (WaitForAnimationEvent give-up) */
void osk_q_weather_note(OskQuestSys *qs, OskScriptCall *c, int mode); /* Weather.*Active: GetCurrentWeather */
int osk_quest_cond_eval_list(OskQuestSys *qs, const OskRecCond *c, u32 n, const OskCondCtx *ctx);
void osk_q_ai_bind_natives(OskQuestSys *qs);
/* An event to `ref`'s own scripts and to the alias scripts of every running quest holding it (quest_ai.c). */
void osk_q_thing_taken(OskQuestSys *qs, u32 ref);
void osk_q_ref_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc);
OskScriptValue osk_q_fx_object(const OskQuestSys *qs, u32 slot);            /* the script object of the effect in fx_recent[slot] */
void osk_q_effect_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc); /* the scripts of the effects on `ref` */
static inline u32 osk_q_invfilt_key(u32 alias, u32 filter) { return filter ^ alias * 0x9E3779B1u; }
void osk_q_alias_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc); /* alias scripts only */
int osk_q_ref_is_quest_item(const OskQuestSys *qs, u32 ref); /* held by a running quest's "Quest Object" alias */
/* T-QUEST2: `loc` is `anc` or one of its descendants (LCTN parent chain) */
int osk_q_door_swing(OskQuestSys *qs, u32 ref);
int osk_q_opens(OskQuestSys *qs, u32 ref, int open);
int osk_q_door_way(OskQuestSys *qs, u32 ref, int begin); /* the player on his way through a load door */
void osk_q_activate_children(OskQuestSys *qs, u32 parent); /* T-QUEST7: activate parents (XAPR) */
void osk_q_activate_children_step(OskQuestSys *qs, f32 dt);
u32 osk_q_loc_up_kw(const OskQuestSys *qs, u32 loc, u32 kw); /* loc or its nearest parent with the keyword; 0 = none */
u32 osk_q_editor_location(const OskQuestSys *qs, u32 ref); /* where it was placed: its XLCN, else its cell's LCTN */
u32 osk_q_ref_location(const OskQuestSys *qs, u32 ref); /* current LCTN (player: CLOC; NPC: wf.location of where it is) */
int osk_q_loc_within(const OskQuestSys *qs, u32 loc, u32 anc);
void osk_q_ai_init(OskQuestSys *qs);
void osk_q_ai_reset(OskQuestSys *qs);
void osk_q_ai_after_load(OskQuestSys *qs);
int osk_q_scene_moves_player(const OskQuestSys *qs);
/* Scene package action i of run r: 1 = complete, 0 = still running, -1 = no AI (old non-blocking behaviour). */
int osk_q_ai_greeting(OskQuestSys *qs, u32 ref);
int osk_q_ai_walking_offscreen(OskQuestSys *qs, u32 ref); /* its logical position walks (unloaded, moving) */
int osk_q_ai_sneaks(const OskQuestSys *qs, u32 ref); /* its package or a script has it sneak */
int osk_q_ai_scene_action(OskQuestSys *qs, u32 scene, u32 action_row, const OskRecSceneAction *a, int *blocking);
void osk_q_ai_scene_action_end(OskQuestSys *qs, u32 scene, u32 action_row);
void osk_q_ai_scene_end(OskQuestSys *qs, u32 scene);
/* 1 while a tracked actor of `quest` is moving with an unfinished package (scene phase timeouts wait for it). */
int osk_q_ai_quest_travelling(const OskQuestSys *qs, u32 quest);
#define OSK_Q_SCENE_TRAVEL_CAP 15.f
#define OSK_Q_SCENE_WALK_CAP 90.f /* x the timeout: an actor a phase waits on still walking there off-screen */
u32 osk_q_hand_spell(OskQuestSys *qs, u32 actor, u32 source); /* what it has ready: 0 left, 1 right, 2 voice */
void osk_q_ai_anim_sent(OskQuestSys *qs, u32 sender); /* PlayIdle / PlayAnimation / SendAnimationEvent on sender */
void osk_q_stop_combat_alarm(OskQuestSys *qs, u32 actor);
void osk_q_combat_over(OskQuestSys *qs, u32 actor);
u32 osk_q_fights(OskQuestSys *qs, u32 ref); /* whom, 0 nobody (nor when either is dead) */
void osk_q_ai_player_left(OskQuestSys *qs, u32 world, u32 cell); /* the player has gone from there: those who go with him as well */
void osk_q_fading_step(OskQuestSys *qs, f32 dt); /* dt < 0: all of it is over at once (a save) */
void osk_q_set_disabled(OskQuestSys *qs, u32 ref, int dis); /* ObjectReference.Disable / Enable */
void osk_q_set_restrained(OskQuestSys *qs, u32 ref, int on); /* Actor.SetRestrained / EnableAI(false) */
void osk_q_set_motion_type(OskQuestSys *qs, u32 ref, s32 mode); /* ObjectReference.SetMotionType (Keyframed/Fixed freezes cart) */
int osk_q_destruction_stage(const OskQuestSys *qs, u32 ref);
int osk_q_destroyed(const OskQuestSys *qs, u32 ref);
void osk_q_clear_destruction(OskQuestSys *qs, u32 ref);
const OskRecActv *osk_q_actv(const OskQuestSys *qs, u32 ref); /* T-QUEST8: its base's 'ACTV' row */
const char *osk_q_aist(const OskQuestSys *qs, u32 off);
int osk_q_trig_row(const OskQuestSys *qs, u32 form);   /* TRIG row index or -1 */
void osk_q_ai_debug(OskQuestSys *qs, u32 ref, char *buf, u32 cap); /* one line: package, leaf, goal, distance */

/* I1: inventory hooks (quest_world.c): app inventory first, KV_ITEM fallback */
s32 osk_q_item_count(OskQuestSys *qs, u32 container, u32 item);
/* T-SKILLS: actor value default from an NPC_ row (n may be NULL): Health / Magicka / Stamina = DNAM + 50, AI data,
 * skills = DNAM skill values. Returns 0 when the value has no record default (0 then). */
void osk_q_av_of_record(OskQuestSys *qs, u32 actor, int av, f32 *out); /* what it starts with */
int osk_q_av_record_default(const OskRecNpc *n, int av, f32 *out);
void osk_q_item_move(OskQuestSys *qs, u32 item, s32 count, u32 from, u32 to); /* T-QUEST8: with the events of the move */
void osk_q_item_add(OskQuestSys *qs, u32 container, u32 item, s32 count);
u32 osk_q_item_base(OskQuestSys *qs, u32 ref, s32 *count); /* what the reference is and how many; a levelled list is rolled now */
/* T-QUEST4: object references in containers (quest items: created "In" an alias, taken by the player, AddItem /
 * RemoveItem of a reference). GetInContainer and GetItemCount of a reference read this. */
int osk_q_is_objref(OskQuestSys *qs, u32 form);
u32 osk_q_carried_ref(const OskQuestSys *qs, u32 container, u32 base); /* a reference of `base` in there (a quest item), 0 none */
u32 osk_q_own_ref(OskQuestSys *qs, u32 actor, u32 base); /* the same; one of the player's whose base has scripts gets a reference if it has none */
u32 osk_q_ref_container(OskQuestSys *qs, u32 ref);
void osk_q_ref_set_container(OskQuestSys *qs, u32 ref, u32 container);

/* quest_live.c */
QLive *osk_q_live(OskQuestSys *qs, u32 ref, int kind);                  /* NULL: not so now */
QLive *osk_q_live_set(OskQuestSys *qs, u32 ref, int kind, f32 seconds); /* its slot; what it held is kept */
void osk_q_live_clear(OskQuestSys *qs, u32 ref, int kind);
void osk_q_live_step(OskQuestSys *qs, f32 dt);
void osk_q_live_hit(OskQuestSys *qs, u32 victim, u32 aggressor, u32 source, u32 flags);
void osk_q_live_door(OskQuestSys *qs, u32 ref, int open);                /* it sets off now */
void osk_q_live_combat_over(OskQuestSys *qs, u32 actor);
void osk_q_live_arrest_over(OskQuestSys *qs, u32 who);
u32 osk_q_magic_list(OskQuestSys *qs, u32 form, u32 e[4 * 16]); /* its effects as the record has them: MGEF, magnitude (f32), area, seconds */
u32 osk_q_magic_effects(OskQuestSys *qs, u32 form, u32 *out, u32 cap); /* MGEF of a spell, enchantment, potion ... (quest_more.c) */
u32 osk_q_magic_school(OskQuestSys *qs, u32 form);
int osk_q_knock_state(OskQuestSys *qs, u32 actor);
u32 osk_q_kill_source(u32 victim);                                      /* what the killer had in hand (osk_quest_ref_killer) */
void osk_q_kills_forget(void);
void osk_q_live_knock_area(OskQuestSys *qs, u32 from, f32 radius);
void osk_q_story_quest_started(OskQuestSys *qs, u32 quest);             /* 'QSTR', when the story tree listens for it */

#endif
