/* Quest runtime (engine/quest). Owner: Q1.
 *
 * Quest state (running / stage / stages done / objectives), aliases (filled on start from the converter's static
 * resolution), globals, a minimal per-reference state store (enable state, position overrides, death, locks,
 * activation blocking), actor values, factions, relationships and the Papyrus natives that read and write all of it.
 * Data comes from records.osk tables (osk/records_quest.h + records.h) used in place; scripts run on engine/script.
 *
 * Two layers:
 *   osk_quest_sys_*  : an instance over caller-provided tables and VM (host tests, tools, benches).
 *   osk_quest_init / osk_quest_update / osk_quest_hud_text / osk_quest_shutdown (quest_app.c): the app singleton.
 *     It mounts records.osk + scripts.osk from the data root, creates the VM and the system, and runs scripts
 *     each frame under a time budget.
 * Not thread safe: game thread only. */
#ifndef OSK_QUEST_H
#define OSK_QUEST_H

#include <osk/records.h>
#include <osk/records_dialogue.h>
#include <osk/records_quest.h>
#include <osk/types.h>
#include <osk/utf8.h>

#include "script/script_vm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskQuestSys OskQuestSys;

/* records.osk payloads (each the start of an OSKR table payload, used in place). Any may be NULL. */
typedef struct OskQuestTables {
    const void *qust, *glob, *refl, *lctn, *fdir, *npc, *fact, *strp;
    const void *btyp; /* the types of placed bases 'fdir' has not (optional) */
    const void *lvln; /* issue #22: levelled actor lists (records.osk 'LVLN', optional), see osk_q_actor_npc_part_as */
    const void *agro; /* how near one may come to whom (OskRecAggro, optional) */
    /* Q2 (osk/records_dialogue.h): conditions, quest condition blocks, dialogue, scenes, story manager */
    const void *cndp, *qcnd, *dial, *info, *scen, *smnd, *vtyp, *strd;
    const void *inso; /* how a line sounds, where it has an output model of its own (OskRecInfoSound; optional) */
    /* T-QUEST (quest_ai.osk, osk/records_ai.h): AI packages + condition pool, alias / scene / NPC package lists,
     * trigger volumes, teleport doors, AI refs. All optional: without them packages do not run (scene package
     * actions do not block, as before). */
    const void *pkai, *aicn, *qapk, *scap, *npkg, *trig, *door, *aref, *hrse, *qafc;
    const void *dnav, *rgnr, *rgnp; /* issue #21: regions round the teleport doors, for marker routes (optional) */
    const void *furn; /* T-QUEST8: furniture base forms (optional) */
    const void *actv; /* T-QUEST8: activatable base forms (OskRecActv; optional) */
    const void *ncut; /* boxes that cut people's ways while enabled, OskRecTrig (optional) */
    const void *trkw; /* activator base -> u32 keyword (ACTI KNAM): only who has it sets the volume off (optional) */
    const void *dest; /* T-QUEST8: base forms that break (OskRecDest; optional) */
    const void *smhr; /* T-QUEST8: QUST -> f32 hours until the story manager may start it again (optional) */
    const void *rakw; /* T-QUEST8: keywords of a race (OskRecList of keyword forms; optional) */
    const void *qafi; /* T-QUEST8: aliases whose fill goes into another alias too (OskRecList of id pairs; optional) */
    const void *aist; /* T-QUEST8: strings of the package conditions (optional) */
    const void *npec, *qaec; /* what a person / an alias does while in a fight (OskRecList of packages / of alias, package; optional) */
    const void *idlc; /* T-INTROVIS: IDLE -> clip key (optional) */
    /* T-QUEST3: form lists (records.osk 'FLST', optional: without it list tests fail and lists filter nothing) */
    const void *flst;
    /* T-QUEST6: keywords of MGEF / SPEL forms (OskQuestFormKw, built by quest_app.c from records.osk; optional) */
    const void *fkw;
    /* T-QUEST6: spell / shout -> conjured NPC_: u32 count, then sorted {form, npc} pairs (quest_app.c; optional) */
    const void *summ;
    /* T-QUEST8: effects of spells and shouts (OskQuestSpellFx, built by quest_app.c from records.osk; optional) */
    const void *sfx;
    /* T-QUEST7: exterior cell -> location for every world in full (records.osk 'XLOC', optional) */
    const void *xloc;
    /* T-QUEST7: activate parents: parent ref -> scripted refs activated with it (records.osk 'XAPR', optional) */
    const void *xapr;
    /* location ref types that only the reference names (records.osk 'XLRT', optional) */
    const void *xlrt;
    /* doors that swing (doors.osk, osk/records_door.h; optional): DOOR bases, and the placed ones that start open */
    const void *dran, *drop, *dxap;
    /* scene action extras: headtrack target, emotion, looping delays (records.osk 'SCAX', optional: without it scene
     * actors look by the app's heuristics) */
    const void *scax;
    /* issue #4: races (records.osk 'RACE', optional): the player's voice type is its race's VTCK for the player's sex
     * (rows of 168 B and more; older paks: the Player NPC_'s own voice) */
    const void *race;
    /* osk/records_subrec.h: bounds of base forms ('OBND'), fields of placed references ('RSUB': XAPD, Parent Activate
     * Only). Optional; quest_app.c keeps only the rows that matter. Without them things are aimed at by what is drawn. */
    const void *obnd, *rsub;
    /* 'FSUB' of INFO: TWAT, the topic said when the player walks away from this line (optional) */
    const void *fsub;
    /* 'FSUB' of ACTI, TACT and (records format 11) FURN: KWDA, their keywords (optional) */
    const void *fkwd;
    const void *actor_owner;  /* 'RSUB' of ACHR: XOWN, whose animal it is (optional) */
    const void *horse_marker; /* 'FSUB' of LCTN: NAM0, where the player's horse waits there (optional) */
    const void *clas; /* classes (records.osk 'CLAS', optional): stats by level, quest_level.c */
    const void *czon; /* cells' and worlds' encounter zones (records.osk 'CZON', format 18, optional) */
    const void *eczn; /* encounter zones ('ECZN', optional) */
    const void *alvl; /* encounter zones and level modifiers of placed actors (records.osk 'ALVL', format 9, optional) */
} OskQuestTables;

/* T-QUEST6: compact keyword index. Header, then `count` rows {form, first, n} sorted by form, then kw_count keywords. */
typedef struct OskQuestFormKw { u32 count, kw_count; } OskQuestFormKw;

/* T-QUEST8: compact spell index. Header, then `count` OskQuestSpellRow sorted by form (SPEL; a SHOU has its first word's
 * spell), then fx_count effects (MGEF forms), then ward_count MGEF forms (sorted) that are wards. */
typedef struct OskQuestSpellFx { u32 count, fx_count, ward_count, pad; } OskQuestSpellFx;
enum { OSK_QSPELL_HITS = 1 /* some effect sends hit events */, OSK_QSPELL_SHOUT = 2 };
typedef struct OskQuestSpellRow { u32 form; u16 first, n; u8 type, delivery, flags, pad; u32 projectile; /* of its first effect that has one */ } OskQuestSpellRow;

/* Presentation hooks (UI, audio, gfx). All optional; without them the natives are logged no-ops.
 * `form` = the Message/Sound/MusicType/ImageSpaceModifier/Weather form; `ref` = target reference. */
enum { OSK_QMENU_BARTER = 1, OSK_QMENU_TRAIN, OSK_QMENU_CARRY /* Actor.OpenInventory */ };
enum {
    OSK_QSHOW_TITLES = 1, /* Show / HideTitleSequenceMenu: value 1 / 0 */
    OSK_QSHOW_TITLE,      /* StartTitleSequence: name */
    OSK_QSHOW_CART,       /* SetHudCartMode: value */
    OSK_QSHOW_SIT_TURN,   /* SetSittingRotation: value, degrees */
    OSK_QSHOW_FP_GEOMETRY /* ShowFirstPersonGeometry: value 1 / 0 (the first-person arms) */
};
typedef struct OskQuestHooks {
    void (*message)(void *user, u32 form, const char *text, int kind); /* kind 0 notification, 1 help (form, no text), 2 box */
    void (*fade)(void *user, int fade_out, f32 wait, f32 seconds);
    void (*sound)(void *user, u32 sound_form, u32 ref);
    void (*music)(void *user, u32 music_form, int add);
    /* ImageSpaceModifier natives: op 1 Apply (value = strength), 2 Remove, 3 PopTo (form -> other at strength value),
     * 4 ApplyCrossFade, 5 RemoveCrossFade (value = seconds; RemoveCrossFade is global: form 0) */
    void (*imagespace)(void *user, int op, u32 imod_form, u32 other, f32 value);
#define OSK_QWEATHER_OVERRIDE 4 /* abOverride */
#define OSK_QWEATHER_FAST 8     /* abAccelerate */
    void (*weather)(void *user, u32 weather_form, int mode);     /* 1 force active, 2 set active (| OSK_QWEATHER_*), 0 release */
    void (*camera_shake)(void *user, f32 strength, f32 seconds);
    void (*visual)(void *user, u32 effect, u32 ref, f32 seconds); /* VisualEffect.Play on ref; seconds < 0 until stopped, 0 Stop */
    void (*player_moved)(void *user, const f32 pos[3], f32 rot_z, u32 world, u32 cell); /* MoveTo on the player */
    int (*marker_arrival)(void *user, u32 ref, f32 pos[3], f32 *rot_z, u32 *world); /* where a fast traveller to a map marker is put; 0 = it is none */
    void (*objective)(void *user, u32 quest, u32 objective, int state, const char *text); /* state: 1 shown 2 done 3 failed */
    void (*stage)(void *user, u32 quest, u32 stage);            /* after a stage is set (before its fragment runs) */
    /* Q2: a scene dialogue action wants `speaker` to say INFO `info` (topic `topic`). Returns the line duration in
     * seconds (voice clip length); <= 0 lets the scene use a text-length estimate. */
    f32 (*scene_line)(void *user, u32 speaker, u32 topic, u32 info);
    /* A scene dialogue action whose planned time is up still runs while its speaker is talking (Skyrim ends the action
     * when the voice file ends, not on a clock). Installed by osk_dialogue_init (osk_dialogue_speaking). */
    int (*line_busy)(void *user, u32 speaker);
    /* T-QUEST: Game.ShowRaceMenu. The game opens its character creation menu and calls osk_quest_race_menu_done()
     * when it closes; the quest system does not pause itself (the app stops calling osk_quest_update while the menu
     * is open, as Skyrim's menu mode does). Without the hook the menu counts as closed at once. */
    void (*race_menu)(void *user);
    /* T-QUEST: Disable/EnablePlayerControls, SetPlayerAIDriven, ForceFirst/ThirdPerson: the new control state
     * (osk_quest_player_controls). */
    void (*player_controls)(void *user, u32 disabled_mask, int ai_driven, int camera);
    /* T-QUEST: a Force Greet package reached the player: start a conversation with `actor` opening on `topic`
     * (DIAL, 0 = its greeting). Returns 1 if it started. Installed by osk_dialogue_init. */
    int (*force_greet)(void *user, u32 actor, u32 topic);
    /* T-QUEST8: a script taught the player a spell (Actor.AddSpell) or took it away: the game's spell list */
    void (*player_spell)(void *user, u32 spell, int add);
    int (*player_knows)(void *user, u32 spell); /* ... which also has what books, perks and the race taught */
    /* Message.Show: the game puts the message on screen; 1 = the player has to press a button, and the script waits for
     * osk_quest_message_done(stack, button). Without the hook the first button counts as pressed. */
    int (*message_show)(void *user, u32 form, const f32 *args, u32 nargs, u32 stack);
    void (*actor_menu)(void *user, int menu, u32 actor); /* OSK_QMENU_*: Actor.ShowBarterMenu, ... */
    void (*show)(void *user, int what, f32 value, const char *name); /* OSK_QSHOW_* */
    void (*map_marker)(void *user, u32 ref, int travel); /* ObjectReference.AddToMap: a place becomes known; travel 1: one can go there fast at once. EnableFastTravel: 2 off, 3 on */
    /* Message.ShowAsHelpMessage(event, duration, interval, max times): the help slot shows the message for `duration`
     * seconds, again every `interval` seconds up to `max_times` (0 = no limit) until the player does `event` ("Move",
     * "Look", ...). Message.ResetHelpMessage(event): max_times < 0, form 0. Without it: a kind-1 message. */
    void (*help)(void *user, u32 form, const char *event, f32 duration, f32 interval, int max_times);
    /* Sound.PlayAndWait: play `sound_form` at `ref` and return 1 when the game will call osk_quest_sound_done(stack)
     * once it has finished (0: the script goes on at once). */
    int (*sound_wait)(void *user, u32 sound_form, u32 ref, u32 stack);
    void *user;
} OskQuestHooks;

typedef struct OskQuestConfig {
    OskScriptVM *vm;
    const void *bindings;      /* scripts.osk bindings payload */
    OskQuestTables tables;
    OskQuestHooks hooks;
    void *mem;                 /* state block (see osk_quest_sys_mem_size) */
    size_t mem_size;
    u32 max_refs;              /* reference state slots (power of two), default 4096 */
    u32 max_values;            /* actor value / faction / relationship / misc key-value slots (power of two), default 8192 */
    u32 detail_radius;         /* Is3DLoaded: refs within this many cells of the player (same world) count as loaded */
    int assume_loaded;         /* 1: Is3DLoaded always true (replays without a world) */
    int instant_scenes;        /* 1: Scene.Start runs the scene's begin, phase and end fragments at once (no dialogue/AI yet) */
    f32 timescale;             /* game seconds per real second (20) */
    f32 start_game_days;       /* GetCurrentGameTime at start */
    /* Q2 */
    int cond_unknown_pass;     /* 1 (default): a condition with a function the evaluator does not know passes */
    f32 scene_phase_timeout;   /* seconds a scene phase waits for completion conditions (0 = forever); counted */
    u32 player_race;           /* GetPCIsRace (default NordRace 0x00013746) */
    int player_female;         /* GetPCIsSex */
    /* T-QSPIKE: story-manager quest starts fill their aliases in time slices: at most this many us of start work per
     * osk_quest_sys_update period (the event's own call included); the quest is running at once, OnInit and the
     * startup stage follow when its aliases are filled. 0 (default) = synchronous, as before. */
    u32 start_slice_us;
    /* 1: a quest starts even when a required (non-optional) alias stays empty (the behaviour before the parity fix;
     * MQ101 always starts). 0 (default): as in the game, the start fails. */
    int lenient_alias_fill;
} OskQuestConfig;

/* The keywords (KWDA) and spells (ALSP) quest aliases give to who fills them, for as long as he does. rows: records' QALX,
 * n times quest, alias, OSK_QALX_*, form; the other kinds are left out. Once, after osk_quest_sys_create. */
void osk_quest_alias_gifts(OskQuestSys *qs, const u32 *rows, u32 n);
void osk_quest_default_config(OskQuestConfig *cfg);
size_t osk_quest_sys_mem_size(const OskQuestConfig *cfg);
/* Binds the quest natives into cfg->vm (osk_script_bind_native) and installs form_is_a / attach_on_demand. Note:
 * the VM's config hooks must point at osk_quest_vm_form_is_a / osk_quest_vm_attach_on_demand with host_user = the
 * returned system (set them when creating the VM; see osk_quest_vm_hooks). */
OskQuestSys *osk_quest_sys_create(const OskQuestConfig *cfg);
void osk_quest_sys_destroy(OskQuestSys *qs);
/* Replace the presentation/notification hooks (UI, audio and tools install theirs after create). */
void osk_quest_sys_set_hooks(OskQuestSys *qs, const OskQuestHooks *hooks);
void osk_quest_set_talking(OskQuestSys *qs, u32 actor); /* who the player talks to, 0 = nobody */
void osk_quest_set_player_race(OskQuestSys *qs, u32 race, int female); /* GetPCIsRace / GetIsRace / GetRace / GetPCIsSex */
void osk_quest_message_done(OskQuestSys *qs, u32 stack, int button);
/* Sound.PlayAndWait finished: the waiting script goes on (returns true). */
void osk_quest_sound_done(OskQuestSys *qs, u32 stack);
void osk_quest_sys_get_hooks(const OskQuestSys *qs, OskQuestHooks *out);

/* VM hooks (pass in OskScriptConfig, host_user = system pointer, set after create via osk_quest_vm_bind_user). */
int osk_quest_vm_form_is_a(void *user, u32 form_id, u16 alias, u32 class_name_id);
int osk_quest_vm_attach_on_demand(void *user, OskScriptVM *vm, u32 form_id, u16 alias);
/* Because the VM is created before the system, the VM hooks get a pointer to this slot as host_user. */
typedef struct OskQuestVmUser { OskQuestSys *sys; } OskQuestVmUser;

/* Starts start-game-enabled quests that are not story-manager driven (no ENAM event); returns the number started.
 * new_game_quest (0 = none) is started too (MQ101 0x0003372B: the opening is not start-game enabled). */
u32 osk_quest_sys_start_game(OskQuestSys *qs, u32 new_game_quest);
/* World state from the game: player position (feet), current worldspace (0 in interiors), interior cell. */
void osk_quest_sys_set_player(OskQuestSys *qs, const f32 pos[3], u32 world, u32 interior_cell);
/* Runs scripts: VM clock += dt, budget in microseconds (0 = unlimited). Returns instructions executed. */
u64 osk_quest_sys_update(OskQuestSys *qs, f32 dt, u32 budget_us);
/* While a menu pauses the game (instead of, or as well as, osk_quest_sys_update with dt 0): the real clock advances by
 * real_dt so Utility.WaitMenuMode threads go on, Utility.IsInMenuMode is true until the next update with dt > 0, and
 * ready threads run (game time, Utility.Wait, packages and scenes stay paused). */
u64 osk_quest_sys_menu_update(OskQuestSys *qs, f32 real_dt, u32 budget_us);

/* ---- quest API (also what the natives call) ---- */
int osk_quest_start(OskQuestSys *qs, u32 quest);
int osk_quest_start_at(OskQuestSys *qs, u32 quest, u32 loc); /* ... as if the player had just come to that location (tests) */
void osk_quest_stop(OskQuestSys *qs, u32 quest);
int osk_quest_set_stage(OskQuestSys *qs, u32 quest, u32 stage); /* 1 if set */
int osk_quest_get_stage(const OskQuestSys *qs, u32 quest);
int osk_quest_stage_done(const OskQuestSys *qs, u32 quest, u32 stage);
int osk_quest_is_running(const OskQuestSys *qs, u32 quest);
int osk_quest_is_completed(const OskQuestSys *qs, u32 quest);
/* It still points the player somewhere: running, and neither completed nor failed. A completed quest often runs
 * on so its script can finish, and must not keep a marker or a HUD line for an objective nothing completed. */
int osk_quest_steers(const OskQuestSys *qs, u32 quest);
enum { OSK_QOBJ_DISPLAYED = 1, OSK_QOBJ_COMPLETED = 2, OSK_QOBJ_FAILED = 4 };
int osk_quest_objective_state(const OskQuestSys *qs, u32 quest, u32 objective); /* OSK_QOBJ_* bits, -1 unknown */
int osk_quest_ref_dead(const OskQuestSys *qs, u32 actor);
/* What scripts added to (> 0) or took from a container or actor whose contents the game does not keep itself. */
u32 osk_quest_held_items(const OskQuestSys *qs, u32 ref, u32 *items, s32 *counts, u32 cap);
int osk_quest_container_takes(const OskQuestSys *qs, u32 container, u32 base); /* the player's quest item belongs in there */
int osk_quest_is_quest_item(const OskQuestSys *qs, u32 ref); /* a running quest's "Quest Object" alias holds it */
u32 osk_quest_alias_ref(const OskQuestSys *qs, u32 quest, u32 alias_id);        /* filled form, 0 = empty */
/* The same in two steps, for a list of aliases looked through again and again: its place (0 = no such alias), and what is there. */
u32 osk_quest_alias_slot(const OskQuestSys *qs, u32 quest, u32 alias_id);
u32 osk_quest_alias_slot_ref(const OskQuestSys *qs, u32 slot);
void osk_quest_alias_force(OskQuestSys *qs, u32 quest, u32 alias_id, u32 form);
f32 osk_quest_global(const OskQuestSys *qs, u32 glob);
int osk_quest_global_named(const OskQuestSys *qs, const char *edid, u32 len, f32 *v); /* by its editor id, 0 = no such */
void osk_quest_set_global(OskQuestSys *qs, u32 glob, f32 v);
const char *osk_quest_name(const OskQuestSys *qs, u32 quest);   /* FULL or editor id, "" */
/* Text replacement for journal / objective / dialogue text: <Alias=X> (and <Alias.ShortName=X>...), <Global=X>,
 * <BribeCost>, <BaseName> (speaker: the actor talking, 0 = none). Unknown tags stay as written. */
void osk_quest_subst_text(const OskQuestSys *qs, u32 quest, u32 speaker, const char *in, char *out, u32 cap);
u32 osk_quest_note_quest(OskQuestSys *qs, u32 base, u32 ref); /* whose letter or note this is, for the names in it; 0 = nobody's */
const char *osk_quest_edid(const OskQuestSys *qs, u32 quest);
/* Journal: DNAM quest type (0 none, 1 main, 2 mages, 3 thieves, 4 dark brotherhood, 5 companions, 6 misc, 7 daedric,
 * 8 side, 9 civil war, 10/11 add-ons), the entry of the last stage reached (offset into 'STRL', 0 none), the player's
 * "active" mark (saved) and a text with its <Alias=...> filled in. */
u32 osk_quest_type(const OskQuestSys *qs, u32 quest);
u32 osk_quest_journal_entry(const OskQuestSys *qs, u32 quest);
int osk_quest_active(const OskQuestSys *qs, u32 quest);
void osk_quest_set_active(OskQuestSys *qs, u32 quest, int on);
void osk_quest_fill_text(const OskQuestSys *qs, u32 quest, const char *in, char *out, u32 cap);
/* Active objective text for the HUD (most recently displayed objective that is still open), with <Alias=X>
 * tokens substituted. Returns 0 when none. */
int osk_quest_active_objective(const OskQuestSys *qs, char *buf, u32 cap, u32 *quest_out);

/* ---- Q2: conditions (CTDA), story manager, scenes ---- */
/* What a perk entry point is worked out for: the EP* condition functions read it. Zeroes = nothing of the kind. */
typedef struct OskCondEntry {
    s32 skill;          /* EPModSkillUsage_IsAdvanceSkill: the actor value that is going up; -1 none */
    u32 skill_action;   /* EPModSkillUsage_IsAdvanceAction: the AVIF usage (0 swing / cast ..) */
    u32 skill_object;   /* EPModSkillUsage_AdvanceObjectHasKeyword: what was made, read, picked ... (its form) */
    u32 effect;         /* EPAlchemyEffectHasKeyword: the MGEF of the potion being mixed */
    u32 attack_type;    /* EPModSkillUsage / IsAttackType: the KYWD of the attack (RACE ATKD) */
    u8 poison, has_action; /* EPAlchemyGetMakingPoison; skill_action is set */
    u8 has_school, school; /* EPMagic_SpellHasSkill: the actor value of its school when no record tells (a potion of the player's own) */
} OskCondEntry;
typedef struct OskCondCtx {
    u32 quest;          /* owning quest (aliases, "use aliases" parameters) */
    u32 subject, target;/* refs (0x14 = player) */
    const struct OskStoryEvent *event; /* run on event data / GetEventData (may be NULL) */
    u32 dialogue_actor; /* IsInDialogueWithPlayer: the actor currently talking with the player */
    int strict;         /* 1: functions the evaluator does not know FAIL (dialogue selection); 0: cfg.cond_unknown_pass */
    u32 shout;          /* issue #4: GetEquippedShout of the subject while it shouts this (0: its equipped one) */
    const OskCondEntry *entry; /* a perk's entry point (NULL: the conditions are not a perk's) */
} OskCondCtx;
/* Evaluates a condition run with Skyrim semantics (OR binds to the next condition, groups AND-ed). Empty = true. */
int osk_quest_cond_eval(OskQuestSys *qs, OskRecCondRef ref, const OskCondCtx *ctx);
int osk_quest_cond_eval_list(OskQuestSys *qs, const OskRecCond *c, u32 n, const OskCondCtx *ctx);
/* One condition as the plugin has it (8 u32, records_ui.h), asked of the player; name: the script variable of GetVMQuestVariable. */
int osk_quest_cond_ctda(OskQuestSys *qs, const u32 c[8], const char *name);
const OskRecCond *osk_quest_cond_at(const OskQuestSys *qs, u32 index);
/* The player's current location (LCTN) from the world layer (GetInCurrentLoc on the player, CLOC events). */
void osk_quest_sys_set_player_location(OskQuestSys *qs, u32 location);
u32 osk_quest_player_location(const OskQuestSys *qs);
int osk_quest_location_in(const OskQuestSys *qs, u32 location, u32 of); /* 1 = the same or a part of it */
/* A location's display name (LCTN FULL), "" if it has none (wilderness / unnamed sub-locations). */
const char *osk_quest_location_name(const OskQuestSys *qs, u32 location);
/* The voice type (VTYP) of a reference's NPC_ base, following "use traits" templates. 0 = unknown. */
u32 osk_quest_voice_type(const OskQuestSys *qs, u32 ref);
/* Name of a reference's base (NPC_ FULL), "" if unknown. */
const char *osk_quest_ref_name(const OskQuestSys *qs, u32 ref);
/* What subtitles call it: the name a quest gives it, else the short name (NPC_ SHRT: "Ulfric"), else the name. */
const char *osk_quest_ref_short_name(const OskQuestSys *qs, u32 ref);
/* The name a running quest gives it (ALDN: "Halldir", "Jarl ...", the player's horse), "" = its own. Good until the 4th call after it. */
const char *osk_quest_display_name(const OskQuestSys *qs, u32 ref);

typedef struct OskStoryEvent {
    u32 type;           /* fourcc as in SMEN ENAM: 'SCPT' script, 'CLOC' change location, 'ADIA' actor dialogue, 'KILL' ... */
    u32 ref1, ref2;     /* R1, R2 */
    u32 loc1, loc2;     /* L1, L2 */
    u32 keyword;        /* K1 */
    s32 value1, value2; /* V1, V2 */
} OskStoryEvent;
/* Runs the story manager tree for an event: returns the number of quests started. With
 * OskQuestConfig.start_slice_us > 0 the started quests are running at return, but their alias fills, OnInit and
 * startup stage may complete in later osk_quest_sys_update calls (Skyrim starts story-manager quests asynchronously
 * too). Scripts that touch a starting quest (SetStage, Start, Stop, GetAlias) finish its start first. */
u32 osk_quest_story_event(OskQuestSys *qs, const OskStoryEvent *ev);
/* Convenience: the player entered `new_loc`: OnLocationChange on the player's (alias) scripts (T-QUEST2), then CLOC. */
/* The game cannot say yet at which location the player is (a cell that loads): OnUnload and OnCellDetach of what he left wait for it,
 * three seconds at most. Their scripts ask where he is. */
void osk_quest_player_place_known(OskQuestSys *qs, int known);
u32 osk_quest_player_changed_location(OskQuestSys *qs, u32 old_loc, u32 new_loc);
/* Further story manager events (SMEN types; the started quest also gets the matching OnStory* event after OnInit).
 * osk_quest_story_send: any type with its data (form = K1 / item / spell; loc1 0 = the player's location for events
 * that happen where the player is). Wrappers: 'LEVL' level up, 'CAST' cast magic, 'CRFT' craft item, 'ASSU' assault,
 * 'DEAD' a body found. Return the number of quests started. */
u32 osk_quest_story_send(OskQuestSys *qs, u32 type, u32 ref1, u32 ref2, u32 loc1, u32 loc2, u32 form, s32 v1, s32 v2);
u32 osk_quest_story_level_up(OskQuestSys *qs, s32 new_level);
u32 osk_quest_story_cast(OskQuestSys *qs, u32 caster, u32 target, u32 spell);
/* The bed or workbench the player uses and its base form: most are in none of the quests' tables, and the lessons ask what
 * kind of bench a thing was made at (HasKeyword). */
void osk_quest_ref_used(OskQuestSys *qs, u32 ref, u32 base);
int osk_quest_ref_destroyed(const OskQuestSys *qs, u32 ref); /* nothing to use any more (SetDestroyed: a trophy base with its trophy on it) */
u32 osk_quest_story_craft(OskQuestSys *qs, u32 bench, u32 item);
u32 osk_quest_story_assault(OskQuestSys *qs, u32 victim, u32 attacker, int crime);
u32 osk_quest_story_dead_body(OskQuestSys *qs, u32 finder, u32 body);
/* The rest of the events TESV.exe raises (BGSStoryManager, 0xff9180: type, members). One call where the thing happens;
 * no allocation; nothing happens when no quest listens. loc 0 = the player's location. crime: 0 none, 1 steal, 2 pickpocket,
 * 3 trespass, 4 assault, 5 murder, 6 escape, 7 werewolf (as in the crime types of the records). */
u32 osk_quest_story_jail(OskQuestSys *qs, u32 guard, u32 crime_faction, u32 loc, s32 crime_gold);          /* 'JAIL' */
u32 osk_quest_story_arrest(OskQuestSys *qs, u32 guard, u32 criminal, u32 loc, s32 crime);                  /* 'ARRT' */
u32 osk_quest_story_trespass(OskQuestSys *qs, u32 victim, u32 trespasser, u32 loc, s32 crime);             /* 'TRES' */
u32 osk_quest_story_pay_fine(OskQuestSys *qs, u32 criminal, u32 guard, u32 crime_faction, s32 crime_gold); /* 'PFIN' */
u32 osk_quest_story_crime_gold(OskQuestSys *qs, u32 victim, u32 criminal, u32 faction, s32 gold, s32 crime); /* 'ADCR' */
/* Crime gold as a whole: adds it to the player's bounty with the faction (Faction.GetCrimeGold), to the infamy, and raises
 * 'ADCR'. set: the bounty was paid, forgiven or served elsewhere (0 also settles murder / attack for GetPCFactionMurder..). */
u32 osk_quest_crime_gold(OskQuestSys *qs, u32 victim, u32 criminal, u32 faction, s32 gold, int violent, s32 crime);
void osk_quest_set_crime_gold(OskQuestSys *qs, u32 faction, int violent, s32 gold);
/* IsGuard / Actor.IsGuard: the actor is a member (rank >= 0) of the Guard Faction default object ('DOBJ' GFAC, vanilla
 * 0x86EEE) - the faction TESV.exe tests (Actor::IsGuard). Faction data only, never the name; 0 for 0 / no such actor. */
int osk_quest_is_guard(const OskQuestSys *qs, u32 actor_ref);
/* The crime faction `witness` tells of a crime against `victim`, whose own is `wronged` (0 = a crime against nobody in particular);
 * 0 = he says nothing. `ignore` = OSK_FACT_F_IGNORE_* of that kind of crime. */
u32 osk_quest_crime_told(OskQuestSys *qs, u32 witness, u32 victim, u32 wronged, u32 ignore);
u32 osk_quest_crime_faction(OskQuestSys *qs, u32 actor); /* Actor.GetCrimeFaction */
int osk_quest_owner_outlaw(const OskQuestSys *qs, u32 owner); /* the NPC_ something belongs to has no crime faction: taking it is no crime (TESV.exe 0x6cc0d0) */
/* Marks an actor as alarmed about `criminal` (GetAlarmed condition, used during guard arrest force-greet). */
void osk_quest_set_alarmed(OskQuestSys *qs, u32 actor, u32 criminal);
u32 osk_quest_story_bribe(OskQuestSys *qs, u32 actor, s32 gold);                                           /* 'BRIB' */
u32 osk_quest_story_intimidate(OskQuestSys *qs, u32 actor);                                                /* 'INTM' */
u32 osk_quest_story_flatter(OskQuestSys *qs, u32 actor);                                                   /* 'FLAT' */
u32 osk_quest_story_player_favor(OskQuestSys *qs, u32 actor);                                              /* 'PRFV' */
u32 osk_quest_story_voice_power(OskQuestSys *qs, u32 actor, u32 voice_power);                              /* 'NVPE' */
u32 osk_quest_story_escape_jail(OskQuestSys *qs, u32 loc, u32 crime_faction);                              /* 'ESJA' */
u32 osk_quest_story_served_time(OskQuestSys *qs, u32 loc, u32 crime_faction, s32 crime_gold, s32 days);    /* 'STIJ' */
u32 osk_quest_story_relationship(OskQuestSys *qs, u32 npc1, u32 npc2, s32 old_rank, s32 new_rank);         /* 'CHRR' */
u32 osk_quest_story_pick_lock(OskQuestSys *qs, u32 actor, u32 lock_ref);                                   /* 'LOCK' */
u32 osk_quest_story_activate_actor(OskQuestSys *qs, u32 loc, u32 actor);                                   /* 'AFAV' */
u32 osk_quest_story_dialogue(OskQuestSys *qs, u32 loc, u32 actor1, u32 actor2);                            /* 'ADIA' */
u32 osk_quest_story_hello(OskQuestSys *qs, u32 loc, u32 actor1, u32 actor2);                               /* 'AHEL' */
u32 osk_quest_story_quest_start(OskQuestSys *qs, u32 quest); /* 'QSTR': the module raises it itself when a quest has started */
u32 osk_quest_story_item_removed(OskQuestSys *qs, u32 owner, u32 item_ref, u32 loc, u32 item, s32 remove_type); /* 'REMP' */
u32 osk_quest_story_infection(OskQuestSys *qs, u32 from_actor, u32 disease);                               /* 'INFC' */
u32 osk_quest_story_cure(OskQuestSys *qs, u32 disease);                                                    /* 'CURE' */
u32 osk_quest_story_skill_up(OskQuestSys *qs, int skill_av);                                               /* 'SKIL' */
/* T-QUEST7: the LCTN of exterior cell (gx, gy) of `world` from records.osk 'XLOC' (every world in full, unlike the
 * world / soundscape paks which only cover the slice); 0 when the cell has no location or the table is absent.
 * Binary search, no allocation. */
u32 osk_quest_exterior_location(const OskQuestSys *qs, u32 world, s32 gx, s32 gy);
/* T-QUEST2: the player waits / sleeps `hours` of game time (Skyrim's Wait menu): the quest clock moves on, so game-time
 * timers (RegisterForSingleUpdateGameTime) fire at the next update. With a game-driven clock (sync_clock) the game
 * moves its own clock instead and this only returns the hours. */
f32 osk_quest_wait(OskQuestSys *qs, f32 hours);
/* T-QUEST8: the player sleeps: OnSleepStart / OnSleepStop of the scripts registered for sleep (Form.RegisterForSleep), and the
 * hours pass (osk_quest_wait; with an external clock the caller moves that clock). */
f32 osk_quest_sleep(OskQuestSys *qs, f32 hours);
void osk_quest_sleep_event(OskQuestSys *qs, int start, f32 a0, f32 a1);
/* Hours of game time until the earliest pending game-time script timer, < 0 = none. form != 0: only timers of that
 * object's scripts (a quest: its quest scripts and alias scripts). */
f32 osk_quest_next_game_timer_hours(const OskQuestSys *qs, u32 form);

/* Scenes (when instant_scenes == 0): sequential phases, dialogue/timer/package actions, phase and action fragments. */
int osk_quest_scene_start(OskQuestSys *qs, u32 scene);       /* waits for actors who are in another scene */
int osk_quest_scene_force_start(OskQuestSys *qs, u32 scene); /* ends the scenes its actors are in */
void osk_quest_scene_stop(OskQuestSys *qs, u32 scene);
int osk_quest_scene_playing(const OskQuestSys *qs, u32 scene);
u32 osk_quest_scene_of(const OskQuestSys *qs, u32 quest); /* a scene of this quest that plays now, 0 = none */
/* "Interruptible" scenes (FNAM 0x10) pause (1) / go on (0); they also pause by themselves while the player talks to one
 * of their actors. Returns 0 for scenes that are not playing or not interruptible. */
int osk_quest_scene_pause(OskQuestSys *qs, u32 scene, int paused);
int osk_quest_scene_paused(const OskQuestSys *qs, u32 scene);
/* Scene headtracking (SCAX): every actor of a running scene with an action active in the current phase that names a
 * headtrack target (HTID alias, or the player), then the scenes' other actors with target 0 (in a scene, no target).
 * Writes up to `cap` entries; face = 1 when the action also turns the actor's body to the target (Face Target). */
typedef struct OskSceneLook { u32 actor, target; u8 face, speaking, pad[2]; } OskSceneLook;
u32 osk_quest_scene_looks(const OskQuestSys *qs, OskSceneLook *out, u32 cap);
int osk_quest_scene_action_done(const OskQuestSys *qs, u32 scene, u32 action_index);
int osk_quest_actor_in_scene(const OskQuestSys *qs, u32 ref);
int osk_quest_scene_no_activation(const OskQuestSys *qs, u32 ref); /* its scene keeps the player's hands off it: no talk, no prompt */
/* Advances scenes by dt (called from osk_quest_sys_update). */
void osk_quest_scenes_update(OskQuestSys *qs, f32 dt);
/* Records that `actor` talked to the player (GetTalkedToPC) and the say-once state of `info`. */
void osk_quest_note_dialogue(OskQuestSys *qs, u32 actor, u32 info);
int osk_quest_info_said(const OskQuestSys *qs, u32 info);

/* Accessors for engine/dialogue (tables are owned by the system's creator). */
const OskQuestTables *osk_quest_tables(const OskQuestSys *qs);
OskScriptVM *osk_quest_vm(const OskQuestSys *qs);
const void *osk_quest_bindings(const OskQuestSys *qs);
const char *osk_quest_strp(const OskQuestSys *qs, u32 off);   /* 'STRP' */
const char *osk_quest_strd(const OskQuestSys *qs, u32 off);   /* 'STRD' */
u32 osk_quest_priority(const OskQuestSys *qs, u32 quest);

typedef struct OskQuestQ2Stats {
    u32 cond_evals, cond_unknown, cond_unknown_funcs_seen;
    u32 alias_cond_filled, alias_cond_failed, alias_event_filled;
    u32 story_events, story_quests_started;
    u32 scenes_started, scenes_finished, scene_lines, scene_phase_timeouts;
    u32 alias_fill_us_max;      /* longest single alias fill (all its slices) */
    /* T-QSPIKE time-sliced starts */
    u32 starts_deferred;        /* story-manager starts that did not finish in the event's own call */
    u32 start_updates_max;      /* most update periods one start took */
    u32 start_us_max;           /* longest total fill time of one start (all slices) */
    u32 start_run_us_max;       /* longest single run of the start queue (one slice) */
    u32 starts_failed;          /* starts undone: a required alias stayed empty */
} OskQuestQ2Stats;
void osk_quest_q2_stats(const OskQuestSys *qs, OskQuestQ2Stats *out);
/* 1: no work is cut off by the wall clock (load passes, package evaluations, barks, quest starts): the same inputs give
 * the same run on any machine under any load (replays, tests). Pair it with a large script budget and a fixed
 * OSK_SCRIPT_SEED. The app leaves it 0. */
void osk_quest_sys_set_repeatable(OskQuestSys *qs, int on);
int osk_quest_sys_repeatable(const OskQuestSys *qs);
/* T-QSPIKE: change OskQuestConfig.start_slice_us after create, from the next osk_quest_sys_update on (0 = synchronous;
 * finishes pending starts). */
void osk_quest_sys_set_start_slice(OskQuestSys *qs, u32 us);
/* Quests still starting (alias fills pending). */
u32 osk_quest_starts_pending(const OskQuestSys *qs);
/* Parts of the last osk_quest_sys_update in us: scenes, start queue, AI (packages, triggers, scans), script VM. */
void osk_quest_update_parts(const OskQuestSys *qs, u32 out[4]);

/* Reference state (shared with the world/game layer later). */
int osk_quest_ref_disabled(const OskQuestSys *qs, u32 ref);
int osk_quest_ref_disabled_or(const OskQuestSys *qs, u32 ref, int placed); /* placed: whether it was placed disabled, for those the records do not list */
/* The boxes within `reach` of `at` (indoors: all of the cell) that cut people's ways now: osk_nav_set_cuts. */
typedef struct OskQuestNavCut { u32 ref; f32 pos[3], half[3], axis[2]; } OskQuestNavCut; /* axis: where its own x points */
u32 osk_quest_nav_cuts(OskQuestSys *qs, u32 world, u32 cell, const f32 at[3], f32 reach, OskQuestNavCut *out, u32 max);
u32 osk_quest_ref_home_cell(OskQuestSys *qs, u32 ref); /* the CELL it was placed in (exteriors: with a world), 0 = not known */
/* T-QUEST6: lock state scripts gave a ref (ObjectReference.Lock / SetLockLevel): 1 locked, 0 unlocked, -1 never set
 * (the record's XLOC applies). level = GetLockLevel (0 when no script set one). */
int osk_quest_in_faction(OskQuestSys *qs, u32 actor, u32 faction);
int osk_quest_ref_has_keyword(OskQuestSys *qs, u32 ref, u32 keyword); /* its own, its race's or its base's */
int osk_quest_ref_is_boss(OskQuestSys *qs, u32 ref); /* its location calls it the boss */
int osk_quest_is_person(OskQuestSys *qs, u32 actor); /* keyword ActorTypeNPC: no animal, no monster */
int osk_quest_ref_lock(const OskQuestSys *qs, u32 ref, s32 *level);
/* T-QUEST6: the player picked / unlocked the ref (IsLocked then reports it open). */
/* The owner a script gave a reference or cell (0 = nobody): 1 if one did. */
s32 osk_quest_item_count(OskQuestSys *qs, u32 who, u32 item); /* GetItemCount */
int osk_quest_owner(OskQuestSys *qs, u32 form, u32 *owner);
/* The load door at the other end of one (XTEL), 0 = none. One lock holds both: osk_quest_ref_lock / _set_locked /
 * _set_lock_broken take either side. osk_quest_ref_lock also keeps the opening hours of places with an owner (issue #13). */
void osk_quest_door_through(OskQuestSys *qs, u32 ref); /* the player sets out through a load door: its scripts' Activate for him does no more */
u32 osk_quest_door_partner(const OskQuestSys *qs, u32 ref);
/* Where one stands to use a load door: the spot its partner's travellers come out on (XTEL marker), on this side. */
int osk_quest_door_front(const OskQuestSys *qs, u32 ref, f32 out[3]);
/* Opening hours of a load door into a place with an owner and a lock: 1 shut now, 0 open now, -1 = it keeps none. */
int osk_quest_door_hours(OskQuestSys *qs, u32 ref);
/* The console and the game's own use of ObjectReference.Enable / Disable, SetLockLevel, SetScale and Actor.Resurrect */
/* The references a script disabled with a fade, still there for the moment (fFadeOutTime): fills out, returns how many. */
#define OSK_QUEST_FADING_MAX 16u
u32 osk_quest_refs_fading(const OskQuestSys *qs, u32 out[OSK_QUEST_FADING_MAX]);
void osk_quest_ref_set_disabled(OskQuestSys *qs, u32 ref, int disabled);
void osk_quest_ref_set_lock_level(OskQuestSys *qs, u32 ref, s32 level);
void osk_quest_ref_set_scale(OskQuestSys *qs, u32 ref, f32 scale);
int osk_quest_ref_resurrect(OskQuestSys *qs, u32 ref);
/* Places that are as new again, cleared dungeons (quest_reset.c). Hours after which the things of a cell come back (world 0
 * = an interior), and somebody who died; 0 = never. *zone: the cell's encounter zone. */
f32 osk_quest_cell_reset_hours(const OskQuestSys *qs, u32 cell, u32 world, s32 gx, s32 gy, u32 *zone);
f32 osk_quest_actor_respawn_hours(const OskQuestSys *qs, u32 ref);
void osk_quest_actor_respawned(OskQuestSys *qs, u32 ref); /* another one stands there */
void osk_quest_ref_relock(OskQuestSys *qs, u32 ref);
int osk_quest_ref_placed_again(OskQuestSys *qs, u32 ref); /* a thing that was taken; 0 = that one does not come back */
int osk_quest_ref_lock_moved(const OskQuestSys *qs, u32 ref); /* unlocked, locked or broken since it was placed */
void osk_quest_door_as_placed(OskQuestSys *qs, u32 ref);     /* open or closed again as it was placed */
int osk_quest_door_moved(const OskQuestSys *qs, u32 ref);
int osk_quest_ref_hears_reset(OskQuestSys *qs, u32 ref); /* a script of it that ran has an OnReset */
u32 osk_quest_people_reset(OskQuestSys *qs, u32 cell, u32 world, s32 gx, s32 gy, int say); /* the same for who is placed in a cell; say: tell them */
int osk_quest_location_cleared(const OskQuestSys *qs, u32 location, int ever); /* ever: it was once */
int osk_quest_location_clearable(const OskQuestSys *qs, u32 location);         /* the map says so when it is */
int osk_quest_location_shows_cleared(const OskQuestSys *qs, u32 loc); /* on the map: it can be, and was once */
/* A door that swings: 1 it stands open, 0 shut. The generation changes when a script or somebody moves one. */
int osk_quest_door_open(const OskQuestSys *qs, u32 ref);
void osk_quest_door_set_open(OskQuestSys *qs, u32 ref, int open);
/* Somebody uses the door: its scripts hear of it and it swings (unless one of them stops that). base: its DOOR. */
void osk_quest_door_use(OskQuestSys *qs, u32 ref, u32 base, u32 actor);
u32 osk_quest_door_gen(const OskQuestSys *qs);
void osk_quest_ref_set_locked(OskQuestSys *qs, u32 ref, int locked);
int osk_quest_ref_position(const OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell);
int osk_quest_ref_editor_place(const OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell); /* where it was put down, wherever it is by now; 0 unknown */

/* ---- Q3: world integration ---- */
/* Three-state enable state set by scripts (Enable/Disable, initially-disabled aliases), following enable parents:
 * OSK_QREF_DEFAULT = nothing set anywhere in the chain (the converter's initial state applies), ENABLED = scripts
 * enabled it (overrides an initially-disabled ref), DISABLED = scripts disabled (or deleted) it. */
enum { OSK_QREF_DEFAULT = -1, OSK_QREF_ENABLED = 0, OSK_QREF_DISABLED = 1 };
int osk_quest_ref_enable_state(const OskQuestSys *qs, u32 ref);
/* T-GLITCH2: as osk_quest_ref_enable_state, but a ref at the root of its chain (no enable parent) reports its own
 * initial state from REFL instead of DEFAULT. For XESP parents that are not in a loaded cell (Whiterun's Civil War
 * markers in cell 4,-2): DEFAULT only when the ref is not in REFL at all. */
int osk_quest_ref_resolved_state(const OskQuestSys *qs, u32 ref);
/* T-NEON2 (cpu_opt.txt / OSK_CPU_OPT): monotonic counter bumped on every script Enable/Disable/Delete or save load
 * (never 0 on a live system; 0 if qs == NULL). Used by world_enable.c to skip idle 30-frame rescans. */
u32 osk_quest_enable_gen(const OskQuestSys *qs);
/* The references switched or moved since that generation; a count above max = too many, or not known which. */
u32 osk_quest_enable_changes(const OskQuestSys *qs, u32 since, u32 *refs, u32 max);
/* 1 = a script had its own word about this reference (turned it on or off, deleted it, took it to another place). */
int osk_quest_ref_has_word(const OskQuestSys *qs, u32 ref);
/* The references scripts had such a word about since the last call; *any: too many to say, or a game was loaded. */
u32 osk_quest_refs_said(OskQuestSys *qs, const u32 **refs, int *any);
u32 osk_quest_alias_gen(const OskQuestSys *qs);
int osk_quest_in_running_alias(const OskQuestSys *qs, u32 ref);
int osk_quest_hears_hit_static(const OskQuestSys *qs, u32 ref, u32 base);
/* T-NEON2 (cpu_opt.txt / OSK_CPU_OPT): direct-mapped 256-entry REFL cache (default OFF = 8-entry memo). */
void osk_quest_set_refl_cache_opt(int on);
int osk_quest_refl_cache_opt(void);
void osk_quest_refl_cache_stats(const OskQuestSys *qs, u32 *hits, u32 *misses);
/* Position set by scripts (MoveTo / SetPosition / PlaceAtMe): 1 and the outputs when the ref was moved, else 0
 * (unlike osk_quest_ref_position, no fallback to the placement). rot = radians (Z = heading). */
int osk_quest_ref_moved(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u32 *world, u32 *cell);
/* Puts somebody somewhere for good, as MoveTo would (the player's horse after a fast travel). */
void osk_quest_put_ref(OskQuestSys *qs, u32 ref, const f32 pos[3], f32 heading, u32 world, u32 cell);
/* Counts (mod 256) the times a script put the ref somewhere (MoveTo / SetPosition): another number = put it there now. */
u32 osk_quest_ref_place_count(const OskQuestSys *qs, u32 ref);
/* Somebody a script or a package had put in a place has left it on his own day: his schedule says where he is again. */
void osk_quest_ref_went_on(OskQuestSys *qs, u32 ref);
int osk_quest_ref_glides(const OskQuestSys *qs, u32 ref); /* a script has it on its way (TranslateTo) */

/* Live world state the quest system asks the game for (all optional; set after create, kept across hook changes). */
typedef struct OskQuestWorldFns {
    /* Current position of a loaded reference (actors walk). Return 1 when known. world = exterior world (0 in
     * interiors), cell = interior cell (0 outside). */
    int (*ref_position)(void *user, u32 ref, f32 pos[3], u32 *world, u32 *cell);
    int (*thing_position)(void *user, u32 ref, f32 pos[3]); /* 1: a loose thing that was knocked about lies there now */
    /* the loaded exterior CELL of `world` at pos (0 = that cell is not loaded); GetParentCell outdoors */
    u32 (*exterior_cell)(void *user, u32 world, const f32 pos[3]);
    /* NPC_ whose traits (race, sex, voice type) the actor uses: levelled actors / LVLN traits templates resolved
     * (app: osk_actors_traits_npc). 0 = unknown -> REFL base + TPLT walk. */
    u32 (*actor_traits_npc)(void *user, u32 ref);
    void *user;
    /* T-QUEST2: navmesh path for a logical walker (a quest-AI actor the game does not report live): up to `max` points
     * from `from` towards `to` in one space (world, or interior cell with world 0); the last point of a complete path
     * is `to`. Returns the count, 0 = no path (walk straight). Asked again when the walker reaches the last point of a
     * partial path (count == max) or its goal moves. OSK_QUEST_PATH_LATER = that place is not loaded, ask again. Optional
     * (NULL: straight lines, as before). Appended after `user` so positional initialisers stay valid. */
#define OSK_QUEST_PATH_LATER 0xFFFFFFFFu
    u32 (*path)(void *user, u32 ref, const f32 from[3], const f32 to[3], u32 world, u32 cell, f32 (*pts)[3], u32 max);
    /* A place to stroll to: can one walk there from `from`? 0 = no (a wall, outside the house), else 1 with to[2] on the
     * floor, or 1 as it is where the game does not know (not loaded). */
    int (*stroll)(void *user, const f32 from[3], f32 to[3], u32 world, u32 cell);
    /* `ref`, who is about the place `about` and is at `pos` by what the quest knows, went there while the player was elsewhere: in straight
     * lines, through walls and floors. -1: the game does not know that place (any more), 0: not yet, 1: he can be there, 2: he cannot, `out`
     * is where he can. out NULL: only whether the place is known. there: 1 he counts as arrived,
     * 0 he is on his way to it, -1 as 0, and `out` is a place near `pos` he can go on from. Optional. */
    int (*settle)(void *user, u32 ref, const f32 about[3], f32 radius, int there, u32 world, u32 cell, const f32 pos[3], f32 *out);
    /* Is `at` on the storey of `of`, a place in interior `cell`? (What counts is the floor there, a marker may hang in the air.) -1: the game
     * does not know that place (now). Optional. */
    int (*storey)(void *user, const f32 at[3], const f32 of[3], u32 cell);
    /* The nth place beside `pos` where one more can stand, into `pos`; 0 = none known, -1 = it is still loading. */
    int (*beside)(void *user, f32 pos[3], u32 nth, u32 world, u32 cell);
    /* T-QUEST2: LCTN of the cell at a position (XLCN; 0 = wilderness / none). GetInCurrentLoc, GetCurrentLocation and
     * IsInLocation then follow an NPC that walked (live or logical) instead of its editor location. Optional (NULL:
     * editor locations for every NPC, as before). */
    u32 (*location)(void *user, const f32 pos[3], u32 world, u32 cell);
    /* T-INTROVIS: ground height under (x, y) near z_hint (terrain / static collision) for the wheels of a tethered cart.
     * Return 1 and set *z when known. Optional (NULL: the height of the path the horse walked; no roll). */
    int (*ground)(void *user, f32 x, f32 y, f32 z_hint, u32 world, u32 cell, f32 *z);
    /* T-CHARS3: Actor.SetLookAt / ClearLookAt / SetHeadTracking (head tracking). mode: 0 clear look-at, 1 look at
     * `target`, 2 head tracking off, 3 head tracking on. Optional (NULL: logged as presentation only). */
    void (*look_at)(void *user, u32 actor, u32 target, int mode);
    /* The game walks this quest-AI actor (loaded, on its feet): 1 and where it stands; 2: it is busy (talking, fighting)
     * and does not walk now. Its logical position then follows it. 0 (or NULL) = the quest moves it logically. */
    int (*walker)(void *user, u32 ref, f32 pos[3]);
    /* A condition about how things stand at the moment (OSK_CF_*: sneaking, weapon out, weather, ...): 1 and *v when the
     * game knows. Optional. */
    int (*condition)(void *user, u32 func, u32 ref, u32 p1, u32 p2, f32 *v);
    /* Line-of-sight check (Actor.HasLOS / RegisterForLOS): FOV cone + collision raycast. Return 1 if `from_ref`
     * clearly sees `to_ref`, 0 if occluded / out of FOV / out of range, -1 = fallback to quest distance estimate. */
    int (*has_los)(void *user, u32 from_ref, u32 to_ref);
    /* (appended, optional) load-order index of a plugin file ("Dawnguard.esm"), -1 = not loaded; NULL: the standard
     * order Skyrim, Update, Dawnguard, HearthFires, Dragonborn (Game.GetFormFromFile) */
    s32 (*plugin_index)(void *user, const char *file);
    /* (appended, optional) display name of any form (FULL; MESG text for alias display names ALDN), NULL = unknown */
    const char *(*form_name)(void *user, u32 form);
    /* (appended, optional) form of an editor id (<Global=Name> in quest and dialogue texts), 0 = unknown */
    u32 (*edid_form)(void *user, const char *edid);
    /* (appended, optional) ObjectReference.SetMotionType for non-cart Havok clutter/props */
    void (*set_motion_type)(void *user, u32 ref, s32 mode);
    /* (appended, optional) Sound.Play / Sound.StopInstance returning a real positive playback handle */
    s32 (*sound_play)(void *user, u32 sound_form, u32 ref);
    void (*sound_stop)(void *user, s32 instance);
    /* (appended, optional) ObjectReference.PushActorAway(akActorToPush, afKnockbackForce) */
    void (*push_actor_away)(void *user, u32 source_ref, u32 actor_ref, f32 force); /* off its feet; force 0: only staggers */
    /* What share of a blow gets through the armour somebody wears, 0..1 (a trap's: ProcessTrapHit). Optional. */
    f32 (*through_armor)(void *user, u32 actor_ref);
    int (*furniture_used)(void *user, u32 ref); /* 1 somebody is at it, 0 nobody, -1 it is not near enough to tell */
    /* (appended, optional) Actor.SetOutfit(akOutfit, abSleepOutfit) */
    void (*set_outfit)(void *user, u32 actor_ref, u32 outfit_form, int sleep_outfit);
    /* issue #22: the base form (NPC_ / LVLN) a placed actor has, for the many that are in no quest table. 0 = unknown.
     * Optional. */
    u32 (*actor_base)(void *user, u32 ref);
    /* No package of a quest runs this actor any more (its scene is over, its quest has ended), who is there now, maybe
     * halfway: 1 = its day takes over from that place, and the quest forgets the place. 0: it has no day, and stays.
     * Optional. */
    int (*let_go)(void *user, u32 ref, const f32 pos[3], u32 world, u32 cell);
    /* The text or the name of this thing (a base form) has names of a quest in it (<Alias=...>). Optional. */
    int (*names_aliases)(void *user, u32 base);
    /* Under pos: dry level ground, `room` units each way. 1: there, and pos[2] is on it. Optional (a dragon with a rider finds no
     * place to land but its marker). */
    int (*land_room)(void *user, f32 pos[3], f32 room, u32 world, u32 cell);
    /* Where somebody on his feet, who stands at `from`, gets nearest to `to`, which hangs in the air: 1 and to[] is there; 0 =
     * nowhere near it, -1 = the game does not know that place. Optional. */
    int (*under)(void *user, const f32 from[3], f32 to[3], u32 world, u32 cell);
} OskQuestWorldFns;
void osk_quest_sys_set_world_fns(OskQuestSys *qs, const OskQuestWorldFns *fns);

/* I1: real inventories behind AddItem / RemoveItem / GetItemCount (natives) and the GetItemCount / GetGold
 * conditions. count(): items of `item` held by `container`, -1 = not handled (the quest module's own per-ref counts
 * are used, as before). add(): count > 0 adds, < 0 removes; returns the amount changed, or -1 = not handled. The app
 * handles the player (0x14) through engine/inventory. */
typedef struct OskQuestItemFns {
    s32 (*count)(void *user, u32 container, u32 item);
    s32 (*add)(void *user, u32 container, u32 item, s32 count);
    void *user;
    /* T-INTROVIS (appended, optional): Actor.EquipItem / UnequipItem (on = 1 / 0; EquipItem first adds the item when it
     * is not carried) and ObjectReference.RemoveAllItems (transfer_to 0 = destroyed; quest items kept unless
     * remove_quest). Return 0 = not handled (an NPC: its look is the converter's resolved outfit). */
    int (*equip)(void *user, u32 actor, u32 item, int on);
    int (*remove_all)(void *user, u32 container, u32 transfer_to, int remove_quest);
    /* T-QUEST8 (appended, optional): `actor` wears / holds `item`: 1, 0; -1 = not handled (an NPC) */
    int (*equipped)(void *user, u32 actor, u32 item);
    /* Actor.GetEquippedItemType(hand 0 left / 1 right): the game's item type code (0 fists .. 12 crossbow); -1 = not
     * handled (an NPC: 0) */
    int (*equipped_type)(void *user, u32 actor, int hand);
    /* Actor.GetEquippedWeapon(left_hand 0 right / 1 left): equipped WEAP base form id, 0 if none / not handled */
    u32 (*equipped_weapon)(void *user, u32 actor, int left_hand);
    /* issue #29 (appended, optional): what the levelled list gives `count` times at the player's level, in form[] / n[].
     * Returns how many (0: nothing this time), -1 = not a levelled list */
    int (*roll)(void *user, u32 list, s32 count, u32 *form, s32 *n, u32 cap);
    /* (appended, optional) what a placed stand-in for a thing from a levelled list turned out to be, 0 = none, or not yet */
    u32 (*stands_for)(void *user, u32 ref);
} OskQuestItemFns;
void osk_quest_sys_set_item_fns(OskQuestSys *qs, const OskQuestItemFns *fns);
/* T-SKILLS: actor values the game owns (the player's skills and character level, engine/game/skills.h via the app).
 * av = actor value index (osk/actor_values.h; -1 = a name the table does not know). Return 1 when handled; 0 = the
 * quest module's own per-ref values (SetActorValue store) and NPC_ record defaults, as before.
 *   get():   Actor.GetActorValue / GetAV (base 0), GetBaseActorValue (base 1), and the GetActorValue (14) /
 *            GetBaseActorValue (277) conditions.
 *            Of Health, Magicka and Stamina base 1 is the maximum, and base 2 that without what is added to it.
 *   set():   op OSK_QAV_SET = SetActorValue (sets the base), OSK_QAV_MOD = ModActorValue / RestoreActorValue (+) /
 *            DamageActorValue (-, amount passed negative); OSK_QAV_MOD_MAX = ModActorValue / ForceActorValue on Health,
 *            Magicka and Stamina, whose maximum moves with the value (any other handler may treat it as OSK_QAV_MOD).
 *   skill(): Game.AdvanceSkill (op OSK_QAV_ADVANCE, amount = skill usage, scaled by the skill's use mult/offset) and
 *            Game.IncrementSkill / IncrementSkillBy (op OSK_QAV_INCREMENT, amount = levels). Player only.
 *   level(): the GetLevel condition / Actor.GetLevel for `actor`; -1 = not handled (NPC_ level, as before). */
enum { OSK_QAV_SET = 0, OSK_QAV_MOD = 1, OSK_QAV_ADVANCE = 2, OSK_QAV_INCREMENT = 3, OSK_QAV_MOD_MAX = 4 };
typedef struct OskQuestAvFns {
    int (*get)(void *user, u32 actor, int av, int base, f32 *out);
    int (*set)(void *user, u32 actor, int av, int op, f32 amount);
    int (*skill)(void *user, int av, int op, f32 amount);
    s32 (*level)(void *user, u32 actor);
    void *user;
    /* what the game itself adds to a value get() does not hold: what is worn, drunk and suffered, and with `base` only what
     * one always has beyond osk_quest_av_born. What scripts set and change counts besides. */
    f32 (*extra)(void *user, u32 actor, int av, int base);
} OskQuestAvFns;
f32 osk_quest_av_born(int av);
void osk_quest_sys_set_av_fns(OskQuestSys *qs, const OskQuestAvFns *fns);
/* T-SKILLS: an actor value as scripts and conditions see it (hooks first, then the module's store and the record
 * defaults: NPC_ health/magicka/stamina + 50, AI data, DNAM skill values). Returns 0 for an index the module cannot
 * name or the hook / store do not know (the caller treats it as unknown). */
int osk_quest_actor_value(OskQuestSys *qs, u32 actor, int av, int base, f32 *out);
void osk_quest_actor_value_set(OskQuestSys *qs, u32 actor, const char *name, int op, f32 amount); /* OSK_QAV_SET, _MOD: as SetActorValue, ModActorValue */
/* What scripts did to an actor's Health, Magicka or Stamina while the game had no live numbers for it: *base is written
 * when a script set the maximum, *damage is what is missing from it (0 = nothing). The damage is handed over once. */
void osk_quest_actor_value_take(OskQuestSys *qs, u32 actor, int av, f32 *base, f32 *damage);

/* ---- Skyrim parity callbacks (natives and conditions whose subject the game layer owns) ----
 * Every pointer is optional: without one the native keeps the state scripts gave it (saved with the quest state) and
 * answers with the value TESV.exe uses when nothing has happened (kCondDefault in quest_cond.c). Set after create and
 * kept until replaced; NULL clears all of them.
 *
 * Live state that has a Skyrim condition function (IsRunning 287, IsSwimming 185, GetLightLevel 711, IsBlocking 569,
 * GetAttackState 574, ...) is asked through OskQuestWorldFns.condition with that CTDA index, for conditions AND for the
 * matching Papyrus natives, so one switch in the game serves both. */

/* What a script asks the game to do (OskQuestCallbacks.action). ref: the subject (0 for global natives); a, b: forms or
 * integers; f: floats; s: a string. Return 1 when the game did it (natives that return a Bool return this). */
enum {
    OSK_QDO_NONE = 0,
    /* actors */
    OSK_QDO_DRAW_WEAPON, OSK_QDO_SHEATHE_WEAPON, OSK_QDO_DISMOUNT, OSK_QDO_START_SNEAKING,
    OSK_QDO_UNEQUIP_ALL, OSK_QDO_UNEQUIP_SLOT /* a = biped slot bit index (30..61) */,
    OSK_QDO_UNEQUIP_SHOUT /* a = SHOU */, OSK_QDO_EQUIP_SPELL /* a = SPEL, b = hand 0 left 1 right 2 voice */,
    OSK_QDO_UNEQUIP_SPELL, OSK_QDO_PLAY_IDLE_TARGET /* a = IDLE, b = target */,
    OSK_QDO_KEEP_OFFSET /* a = actor, f = offset xyz, angle xyz, catch-up radius, follow radius */, OSK_QDO_CLEAR_OFFSET,
    OSK_QDO_FORCE_MOVE /* a = OSK_QMOVE_*, f = values + ramp seconds */, OSK_QDO_CLEAR_FORCED_MOVE,
    OSK_QDO_EXPRESSION /* a = mood 0..16, b = strength 0..100; a = -1 clears */, OSK_QDO_EYE_TEXTURE /* a = TXST */,
    OSK_QDO_LANDING_MARKER /* a = ref, 0 clears */, OSK_QDO_ALLOW_FLYING /* a = allow, b = allow crash | search << 1 */,
    OSK_QDO_DONT_MOVE /* a = on */, OSK_QDO_UNCONSCIOUS /* a = on */, OSK_QDO_ALERT /* a = on */,
    OSK_QDO_VAMPIRE_FEED /* a = victim */, OSK_QDO_CANNIBAL /* a = victim */, OSK_QDO_TRAP_SOUL /* a = victim */,
    OSK_QDO_GIFT_MENU /* a = filter FLST, b = giving | stolen << 1 | points << 2; f[0] holds the bits of
        * the u32 stack id: 1 = shown, then osk_quest_gift_menu_done(qs, stack, points) */,
    OSK_QDO_COMBAT_SPELL /* a = SPEL, b = target */, OSK_QDO_CLEAR_ARROWS, OSK_QDO_ALPHA /* f = alpha, a = fade */,
    OSK_QDO_ASH_PILE /* a = base */, OSK_QDO_CRITICAL_STAGE /* a */, OSK_QDO_VOICE_RECOVERY /* f[0] seconds */,
    OSK_QDO_DISPEL_SPELL /* a = SPEL */, OSK_QDO_DISPEL_ALL, OSK_QDO_SUBGRAPH_VARIABLE /* s, f[0] */,
    OSK_QDO_SUBGRAPH_ANIM /* s */, OSK_QDO_ARREST /* a = 1 arrested, 0 cleared */, OSK_QDO_PLAYER_CONTROLS /* a = on */,
    OSK_QDO_SET_RACE /* a = RACE */, OSK_QDO_STOP_COMBAT,
    /* crime */
    OSK_QDO_TRESPASS_ALARM /* a = criminal */, OSK_QDO_ASSAULT_ALARM, OSK_QDO_STEAL_ALARM /* a = thief */,
    OSK_QDO_UNLOCK_OWNED_DOORS,
    /* references */
    OSK_QDO_SCALE /* f[0] */, OSK_QDO_HAVOK_IMPULSE /* f = x, y, z, magnitude */, OSK_QDO_KNOCK_AREA /* f = magnitude, radius */,
    OSK_QDO_DETECTION /* a = actor, b = sound level */, OSK_QDO_ACTOR_CAUSE /* a = actor */,
    OSK_QDO_IMPACT /* a = IPDS, s = node, f = pick direction xyz, length, b = apply node rotation | local << 1 */,
    OSK_QDO_TERRAIN_EFFECT /* s = "model\nattach bone" */, OSK_QDO_RUMBLE /* f = power, seconds, falloff radius */,
    OSK_QDO_SYNCED_ANIM /* s = "event\nother event", a = other ref */, OSK_QDO_RAGDOLL /* a = 1 add to world, 0 remove */,
    OSK_QDO_MOVE_TO_NODE /* a = target, s = node */, OSK_QDO_DROPPED /* a = item: ref is made of one the player has, which he has no more */, OSK_QDO_INTERACTION_LOCATION /* a = target */,
    OSK_QDO_INTERRUPT_CAST, OSK_QDO_FAST_TRAVEL_ENABLE /* a = on */, OSK_QDO_DESTROYED /* a = on */,
    OSK_QDO_DEPENDENT_ANIM /* a = ref, b = add */, OSK_QDO_SHADER /* a = EFSH, b = play, f[0] = seconds (< 0 until stopped) */,
    OSK_QDO_SHADER_PARTICLES /* a = SPGD, b = apply, f = transition */,
    /* magic, weapons */
    OSK_QDO_FIRE_WEAPON /* ref = source, a = WEAP, b = AMMO */, OSK_QDO_REMOTE_CAST /* ref = source, a = SPEL, b = target, f[0] = blame actor form (u32 bits) */,
    OSK_QDO_PRELOAD_SPELL /* a, b = load */, OSK_QDO_LEARN_EFFECT /* a = INGR, b = effect index */,
    /* cells, sky, sound */
    OSK_QDO_FOG /* ref = CELL, f = near, far, power or colours / 255, a = OSK_QFOG_* */, OSK_QDO_CELL_RESET /* ref = CELL */,
    OSK_QDO_SOUND_VOLUME /* a = instance, f[0] */, OSK_QDO_SOUND_CATEGORY /* ref = SNCT, a = OSK_QSND_*, f[0] */,
    /* game */
    OSK_QDO_PERK_POINTS /* a = count */, OSK_QDO_CLEAR_PRISON, OSK_QDO_CLEAR_TEMP_EFFECTS, OSK_QDO_SERVE_TIME,
    OSK_QDO_WEREWOLF, OSK_QDO_BEAST_FORM /* a = on */, OSK_QDO_SCREEN_BLOOD /* a = strength */,
    OSK_QDO_BINK /* s, a = interruptible | mute audio << 1 | mute music << 2 | letterbox << 3 */, OSK_QDO_MAIN_MENU, OSK_QDO_QUIT,
    OSK_QDO_CAMERA_TARGET /* a = actor */, OSK_QDO_LAST_HORSE /* a = horse */, OSK_QDO_LIMITED_RACE_MENU,
    OSK_QDO_SUN_GAZE /* a = IMAD */, OSK_QDO_HAVOK_JOINT /* ref, a = other, s = "node\nother node", f = xyz, xyz, b = add */,
    OSK_QDO_ACHIEVEMENT /* a: the trophy's number, 1.. (Game.AddAchievement) */, OSK_QDO_CHARGEN_PRECACHE /* a = load */, OSK_QDO_IN_CHARGEN /* a = no save | no wait << 1 | show message << 2 */,
    OSK_QDO_FLYING_MOUNT_LANDING /* a = on */, OSK_QDO_REPORT_CRIME /* a = on */, OSK_QDO_REQUEST_MODEL /* s */,
    /* Debug */
    OSK_QDO_GOD_MODE /* a = on */, OSK_QDO_TOGGLE_AI, OSK_QDO_TOGGLE_COLLISIONS, OSK_QDO_TOGGLE_MENUS, OSK_QDO_FOOT_IK /* a */,
    OSK_QDO_CENTER_ON_CELL /* s, a = wait */, OSK_QDO_SCREENSHOT /* s */,
    OSK_QDO_INI /* s = name, a = OSK_QINI_*, f[0] or b = value */,
    /* A prop (not an actor) plays an animation of its own. The answer is how long it takes in MILLISECONDS, 0 = the game
     * does not play it. When it is over: osk_quest_prop_anim_end; each text key on the way: osk_quest_anim_event. */
    OSK_QDO_ANIM /* s = animation, f[0] = seconds it is known to take, 0 = not known */,
    OSK_QDO_ANIM_WAIT /* the same for PlayAnimationAndWait, s = "animation\nevent"; no animation = what plays already */,
    /* TranslateTo / SplineTranslateTo[RefNode]: a = 1 sets out (f = x, y, z, turn x, y, z in radians, units/s, radians/s or 0 =
     * along with the way, bend or 0 = straight), 0 stopped, 2 there. The quest state moves the reference (osk_quest_ref_position) and
     * sends OnTranslation*: the game only draws it, and collides. */
    OSK_QDO_TRANSLATE,
    OSK_QDO_BODY /* what scripts put on it or made its model do has changed (osk_quest_script_worn, osk_quest_body_events) */,
    OSK_QDO_RESPAWN /* ref: its cell was reset, it is alive and at its place again, with its things */,
    OSK_QDO_BREAKS /* ref breaks, a = its base, b = the first of its destruction stages it passes | the one it is at now << 8 */,
    OSK_QDO_OPENS /* an activator with the clips "Open" and "Close" is used or told to: a = 1 open, 0 shut. 1 = it goes */,
    OSK_QDO_COUNT
};
enum { OSK_QMOVE_DIRECTION = 0, OSK_QMOVE_SPEED, OSK_QMOVE_ROTATION_SPEED, OSK_QMOVE_TARGET_ANGLE, OSK_QMOVE_TARGET_DIRECTION, OSK_QMOVE_TARGET_SPEED };
enum { OSK_QFOG_PLANES = 0, OSK_QFOG_POWER, OSK_QFOG_COLOR };
enum { OSK_QSND_PAUSE = 0, OSK_QSND_UNPAUSE, OSK_QSND_MUTE, OSK_QSND_UNMUTE, OSK_QSND_VOLUME, OSK_QSND_FREQUENCY };
enum { OSK_QINI_FLOAT = 0, OSK_QINI_BOOL, OSK_QINI_INT, OSK_QINI_STRING /* s = "name\nvalue" */ };
/* Live state with no condition function of its own (OskQuestCallbacks.query): 1 and *v when the game knows. */
enum {
    OSK_QASK_NONE = 0,
    OSK_QASK_HAS_NODE /* s */, OSK_QASK_MASS, OSK_QASK_CROSSHAIR_REF /* *v = form bits */, OSK_QASK_GRABBED_REF /* form bits */,
    OSK_QASK_SUN_X, OSK_QASK_SUN_Y, OSK_QASK_SUN_Z, OSK_QASK_SUN_GAZING, OSK_QASK_IN_KILL_MOVE,
    OSK_QASK_WEATHER /* form bits */, OSK_QASK_WEATHER_OUT /* form bits */, OSK_QASK_WEATHER_TRANSITION, OSK_QASK_SKY_MODE,
    OSK_QASK_KEY /* form bits of the lock's key */, OSK_QASK_ITEM_HEALTH, OSK_QASK_CAN_FAST_TRAVEL,
    OSK_QASK_REAL_HOURS, OSK_QASK_ENCOUNTER_LEVEL /* a = difficulty 0..4 */,
    OSK_QASK_WORN_IN_SLOT /* a = biped slot 30..61: form bits */, OSK_QASK_SHIELD /* form bits */,
    OSK_QASK_FURNITURE /* form bits of the furniture the actor uses */, OSK_QASK_MARKER_IN_USE /* a = marker, b = ignore reserved */,
    OSK_QASK_FRAME_RATE /* a = 0 average, 1 min, 2 max */,
    OSK_QASK_GRAPH_VARIABLE /* s, a = 0 float, 1 int, 2 bool: one the scripts did not set */,
    OSK_QASK_GIFT_FILTER /* ref = NPC_: form bits of its FLST (GNAM) */, OSK_QASK_CRIME_GROUP /* ref = FACT, a = FACT in its crime group */,
    OSK_QASK_KNOCK_STATE /* OSK_QKNOCK_* of an actor */,
    OSK_QASK_FIRST_PERSON /* 1 = the camera is the player's eyes */,
    OSK_QASK_PROP_LAST /* 1 = a prop in the last its model does (a claw door that goes down): nobody uses it any more */,
    OSK_QASK_FRIEND_HITS /* the player's blows a friend of his has let go lately */,
    OSK_QASK_HAND_SPELL /* the player's spell or power, a = 0 left, 1 right, 2 voice: form bits */,
    OSK_QASK_WARMTH /* what an actor wears and holds keeps it warm */, OSK_QASK_OVERENCUMBERED
};
/* RELA record between two actor bases. rank: -4 archnemesis .. 4 lover. assoc: ASTP form; parent: `a` is the association's
 * parent side (ASTP "parent" title); family: ASTP "family association" flag. */
typedef struct OskQuestRelation { s32 rank; u32 assoc; u8 parent, family, pad[2]; } OskQuestRelation;

typedef struct OskQuestCallbacks {
    void *user;
    int (*action)(void *user, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s);
    int (*query)(void *user, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v);
    /* Actor.HasMagicEffect[WithKeyword] and their conditions: is `mgef` (or any effect with `keyword`) on `ref` now?
     * 1, 0, -1 = not known (the module's log of applied effects answers). */
    int (*active_effect)(void *user, u32 ref, u32 mgef, u32 keyword);
    s32 (*weather_class)(void *user, u32 weather);       /* 0 pleasant, 1 cloudy, 2 rainy, 3 snow, -1 none */
    u32 (*find_weather)(void *user, s32 classification); /* Weather.FindWeather: WTHR, 0 none */
    /* GetEquippedItemType: 0 fists .. 12 crossbow; hand 0 left, 1 right, 2 voice, 3 instant; -1 = not known */
    s32 (*equipped_type)(void *user, u32 actor, int hand);
    /* Actor.PathToReference: start walking; call osk_quest_path_done(qs, stack, arrived) when it ends. 1 = started */
    int (*path_to)(void *user, u32 actor, u32 target, f32 walk_run, u32 stack);
    int (*save_request)(void *user, int autosave);       /* 1 = taken; else osk_quest_take_save_request reports it */
    /* ObjectReference.Activate(actor, abDefaultProcessingOnly = true) on `ref`: what the game does with it unscripted,
     * past its BlockActivation (DefaultNoFollowDoorScript lets the player through a door it keeps followers out of). */
    void (*default_activate)(void *user, u32 ref, u32 actor);
    void (*player_idle)(void *user, u32 idle); /* Actor.PlayIdle on the player */
    /* RELA between two NPC_ bases (b 0: the i-th relationship of a; returns 0 past the end). */
    int (*relationship)(void *user, u32 npc_a, u32 npc_b, u32 i, OskQuestRelation *out);
    /* Perk entry point `entry` of `actor` (PERK entry ids: 43 player intimidation, 46 bribe amount, ...) applied to value. */
    f32 (*perk_entry)(void *user, u32 actor, int entry, u32 target, f32 value);
    /* Speechcraft and services with somebody, as they happen (a script's line fragment does them): OSK_QSVC_*. */
    void (*service)(void *user, int service, u32 actor, s32 amount);
    /* Game settings: 1 and *f (floats) / *i (ints, bools) / *s (strings) when the setting exists. */
    int (*game_setting)(void *user, const char *name, f32 *f, s32 *i, const char **s);
    /* A row of a records.osk table / a list of it (osk/records.h). quest_app.c installs both. */
    int (*form_row)(void *user, u32 fourcc, u32 form, void *row, u32 cap);
    u32 (*form_list)(void *user, u32 fourcc, OskRecList l, u32 width, u32 *out, u32 cap);
} OskQuestCallbacks;
/* NULL clears them. form_row / form_list / game_setting left NULL keep the ones installed before (quest_app.c). */
void osk_quest_sys_set_callbacks(OskQuestSys *qs, const OskQuestCallbacks *cb);
void osk_quest_sys_get_callbacks(const OskQuestSys *qs, OskQuestCallbacks *out);
/* Completions of latent natives the callbacks started. */
void osk_quest_path_done(OskQuestSys *qs, u32 stack, int arrived);      /* Actor.PathToReference */
void osk_quest_gift_menu_done(OskQuestSys *qs, u32 stack, s32 points);  /* Actor.ShowGiftMenu: favour points given */

/* State scripts set that the game reads (all saved with the quest state). */
enum { /* osk_quest_actor_state bits */
    OSK_QAS_NO_FLY = 1u << 0, OSK_QAS_DESTROYED = 1u << 1, OSK_QAS_ALERT = 1u << 2, OSK_QAS_DONT_MOVE = 1u << 3,
    OSK_QAS_UNCONSCIOUS = 1u << 4, OSK_QAS_DOING_FAVOR = 1u << 5, OSK_QAS_NO_FAVOR = 1u << 6, OSK_QAS_NO_BLEEDOUT_RECOVERY = 1u << 7,
    OSK_QAS_ARRESTED = 1u << 8, OSK_QAS_DEFERRED_KILL = 1u << 9, OSK_QAS_ATTACK_ON_SIGHT = 1u << 10, OSK_QAS_NOT_ON_STEALTH_METER = 1u << 11,
    OSK_QAS_PC_DIALOGUE_OFF = 1u << 12, OSK_QAS_PC_DIALOGUE_ON = 1u << 13, OSK_QAS_BLEEDOUT_DIALOGUE = 1u << 14, OSK_QAS_RESISTING_ARREST = 1u << 15,
    OSK_QAS_NO_FAST_TRAVEL = 1u << 16, OSK_QAS_ASH_PILE = 1u << 17, OSK_QAS_DEFERRED_DEAD = 1u << 18, OSK_QAS_EATEN = 1u << 19,
    OSK_QAS_NO_PLAYER_CONTROLS = 1u << 20, OSK_QAS_SNEAK = 1u << 21, OSK_QAS_WEAPON_DRAWN = 1u << 22, OSK_QAS_WEAPON_SHEATHED = 1u << 23,
    OSK_QAS_FIGHT_STOPPED = 1u << 24, /* StopCombat, StopCombatAlarm: until its next fight */
    OSK_QAS_RAISED = 1u << 25,        /* a spell has it up again: it dies when that is over */
    OSK_QAS_THRALL = 1u << 26,        /* ... which it never is */
    OSK_QAS_GROUNDS = 1u << 27        /* it has had an ability that keeps it from flying (actor value 153), as long as its conditions hold */
};
u32 osk_quest_actor_state(const OskQuestSys *qs, u32 ref);
void osk_quest_set_actor_state(OskQuestSys *qs, u32 ref, u32 bits, int on);
f32 osk_quest_ref_scale(const OskQuestSys *qs, u32 ref);                /* SetScale, else the placement's */
int osk_quest_expression(const OskQuestSys *qs, u32 actor, s32 *mood, s32 *strength); /* SetExpressionOverride: 1 = set */
u32 osk_quest_landing_marker(const OskQuestSys *qs, u32 actor);         /* SetForcedLandingMarker */
f32 osk_quest_actor_alpha(const OskQuestSys *qs, u32 ref);              /* Actor.SetAlpha, 1 = opaque */
/* An actor came into being in the game (its NPC_: `npc`): starts the scripts of its abilities and its race's (a ghost's look, a
 * draugr's eyes, a storm atronach's cloud, a wispmother's shades) and returns the EFSH it wears for good, 0 none. Once per actor,
 * and again when it was gone. */
u32 osk_quest_actor_visual_abilities(OskQuestSys *qs, u32 ref, u32 npc);
void osk_quest_actor_gone(OskQuestSys *qs, u32 ref);                    /* it is out of the loaded world: those scripts end */
void osk_quest_actor_here(OskQuestSys *qs, u32 ref);                    /* he is loaded: his scripts begin and get OnLoad, once until he is gone */
u32 osk_quest_looks_changed(OskQuestSys *qs);                           /* the next one whom a script gave or took an ability, 0 none */
u32 osk_quest_added_spells(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap); /* what AddSpell gave him */
/* Effect shaders scripts have on `ref` (EffectShader.Play): EFSH forms; left[] = seconds left, < 0 until stopped. */
u32 osk_quest_effect_shaders(const OskQuestSys *qs, u32 ref, u32 *efsh, f32 *left, u32 cap);
u32 osk_quest_shaders(const OskQuestSys *qs, u32 *ref, u32 *efsh, f32 *ago, u32 cap); /* everybody's, and since when; the whole store is looked through */
/* The visual effects scripts have on anybody (VisualEffect.Play): whom each is turned to (0 nobody), seconds left (< 0 until stopped). */
u32 osk_quest_visuals(const OskQuestSys *qs, u32 *ref, u32 *rfct, u32 *target, f32 *left, u32 cap);
/* What scripts did to somebody's model (the PlaySubGraphAnimation events it knows), oldest first, and put on him (EquipItem). */
u32 osk_quest_body_events(const OskQuestSys *qs, u32 ref, u32 *name, f32 *ago, u32 cap);
void osk_quest_body_whole(OskQuestSys *qs, u32 ref); /* it came back to life: none of that any more */
u32 osk_quest_script_worn(const OskQuestSys *qs, u32 ref, u32 *item, u32 cap);
u32 osk_quest_script_off(const OskQuestSys *qs, u32 ref, u32 *item, u32 cap); /* what they took off somebody (UnequipItem) */
u32 osk_quest_dependent_refs(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap); /* AddDependentAnimatedObjectReference */
/* Pending Game.RequestSave (1) / RequestAutoSave (2): returned once, 0 none. */
int osk_quest_take_save_request(OskQuestSys *qs);
/* The level a placement's levelled list is rolled for: its zone's (kept until it resets), else the player's, by its modifier. */
u32 osk_quest_encounter_level(OskQuestSys *qs, u32 ref);
/* Leveled*.AddForm: the i-th entry scripts added to a levelled list; returns how many there are. */
u32 osk_quest_leveled_added(const OskQuestSys *qs, u32 list, u32 i, u32 *form, s32 *level, s32 *count);
u32 osk_quest_ingredient_known(const OskQuestSys *qs, u32 ingr); /* Ingredient.Learn*: bit i = effect i */
/* What the player rides, told every frame (0: nothing). flies: a dragon, whose packages go on leading it. */
/* The player looks at a loading screen: nobody a package sends gets any farther meanwhile. */
void osk_quest_set_loading(OskQuestSys *qs, int on);
void osk_quest_player_mounted(OskQuestSys *qs, u32 mount, int flies);
/* The rider wants the dragon to land (on), or no longer. 0: not here (Game.SetAllowFlyingMountLandingRequests, the places the game
 * keeps dragons off the ground). It looks for level ground; once it stands there GetFlyingState is 0. */
int osk_quest_mount_land(OskQuestSys *qs, int on);
int osk_quest_flying_state(const OskQuestSys *qs, u32 ref); /* GetFlyingState: 0 on the ground .. 5 perched */
int osk_quest_mount_landing(const OskQuestSys *qs); /* 0 no, 1 it looks for a place, 2 it comes down */
int osk_quest_dragon_mount(OskQuestSys *qs, u32 ref); /* 1: a dragon that lets itself be ridden (its keyword) and stands on the ground */
int osk_quest_can_fly_here(const OskQuestSys *qs, u32 world);
void osk_quest_set_last_horse(OskQuestSys *qs, u32 horse);       /* the player mounted it: his own or nobody's (0: none) */
u32 osk_quest_last_horse(const OskQuestSys *qs);
/* Puts the reference down there, as MoveTo would. */
void osk_quest_ref_hang(OskQuestSys *qs, u32 ref, u32 on);      /* it hangs on this one (MoveToNode) ... */
u32 osk_quest_ref_hung(const OskQuestSys *qs, u32 ref);         /* ... 0 = on nothing */
void osk_quest_ref_put(OskQuestSys *qs, u32 ref, const f32 pos[3], const f32 rot[3], u32 world, u32 cell); /* ... turned as `rot` says */
void osk_quest_ref_place(OskQuestSys *qs, u32 ref, const f32 pos[3], f32 heading, u32 world, u32 cell);
/* To the horse marker of that location (LCTN NAM0). 0: it has none. */
int osk_quest_to_horse_marker(OskQuestSys *qs, u32 horse, u32 location);
/* The player got on this horse. Those that are left and are not the last horse any more (stolen, or another one bought): they go
 * back to where they were placed (PlayerHorseReturnToStable, the default sandbox at the editor's location). horse_goes_home puts
 * it there, out of sight only: 0 = its place is within `near` of the player. */
void osk_quest_horse_ridden(OskQuestSys *qs, u32 horse);
u32 osk_quest_horses_astray(const OskQuestSys *qs, u32 *out, u32 cap);
int osk_quest_horse_goes_home(OskQuestSys *qs, u32 horse, const f32 player[3], u32 world, f32 near);
void osk_quest_add_stolen_value(OskQuestSys *qs, u32 faction, s32 value, int crime); /* GetStolenItemValue*: stolen from its members */
/* ---- live state: what only the game sees, for the condition functions and natives that ask for it (quest_live.c).
 * Nothing of it is saved. Without these calls the conditions answer from what the quest module itself knows. */
enum { OSK_QDOOR_NONE = 0, OSK_QDOOR_OPEN, OSK_QDOOR_OPENING, OSK_QDOOR_CLOSED, OSK_QDOOR_CLOSING }; /* GetOpenState */
int osk_quest_door_state(const OskQuestSys *qs, u32 ref);        /* on its way for as long as its DRAN row says */
void osk_quest_ref_set_lock_broken(OskQuestSys *qs, u32 ref);    /* the lock was forced: IsLockBroken until it is locked again */
enum { OSK_QKNOCK_NORMAL = 0, OSK_QKNOCK_EXPLODE, OSK_QKNOCK_EXPLODE_LEAD_IN, OSK_QKNOCK_OUT, OSK_QKNOCK_OUT_LEAD_IN, OSK_QKNOCK_QUEUED,
       OSK_QKNOCK_GET_UP, OSK_QKNOCK_DOWN, OSK_QKNOCK_WAIT }; /* GetKnockStateEnum */
void osk_quest_actor_knocked(OskQuestSys *qs, u32 actor, int state, f32 seconds); /* seconds <= 0: not known; then it gets up */
/* Somebody walked into `actor`: a small bump, or a large one (at a run). direction: degrees from the way it faces. */
void osk_quest_actor_bumped(OskQuestSys *qs, u32 actor, u32 by, int small, f32 direction);
void osk_quest_actor_bump_noted(OskQuestSys *qs, u32 actor, u32 by); /* a small one, unless osk_quest_actor_bumped just told */
enum { OSK_QMOT_ATTACK = 1, OSK_QMOT_POWER_ATTACK = 2, OSK_QMOT_STAGGERED = 4, OSK_QMOT_RECOILING = 8, OSK_QMOT_CASTING = 16, OSK_QMOT_DUAL_CASTING = 32 };
void osk_quest_actor_motion(OskQuestSys *qs, u32 actor, u32 motion); /* OSK_QMOT_* bits, whenever they change */

/* `warner` tells `who` to leave the place they broke into: GetTrespassWarningLevel of the warner is 0 with the first
 * warning, 1 with the second, 2 with the last one (which osk_quest_story_trespass and Actor.SendTrespassAlarm are too). */
void osk_quest_trespass_warned(OskQuestSys *qs, u32 warner, u32 who);
int osk_quest_trespass_level(OskQuestSys *qs, u32 warner); /* -1 = warns nobody */

int osk_quest_in_chargen(const OskQuestSys *qs, int *no_save, int *no_wait, int *show_message); /* Game.SetInChargen */

/* TRDT emotion of the line an actor says now: 0 neutral, 1 anger, 2 disgust, 3 fear, 4 sad, 5 happy, 6 surprise, 7 puzzled;
 * value 0..100. The dialogue module (engine/dialogue) sets it; type -1 = not talking. GetDialogueEmotion[Value]. */
void osk_quest_set_line_emotion(OskQuestSys *qs, u32 actor, int type, int value);
int osk_quest_line_emotion(const OskQuestSys *qs, u32 actor, int *type, int *value); /* 1 = the actor talks */

/* ---- speechcraft (TESV.exe 0x6af030 / 0x6af180 / 0x6af2f0) ---- */
enum { OSK_QSPEECH_NONE = 0, OSK_QSPEECH_PERSUADE, OSK_QSPEECH_INTIMIDATE, OSK_QSPEECH_BRIBE, OSK_QSPEECH_BRAWL };
s32 osk_quest_bribe_cost(const OskQuestSys *qs, u32 actor);  /* <BribeCost>, Actor.GetBribeAmount */
int osk_quest_bribe_succeeds(const OskQuestSys *qs, u32 actor);      /* GetBribeSuccess: the player can pay */
int osk_quest_intimidate_succeeds(OskQuestSys *qs, u32 actor);       /* GetIntimidateSuccess, WillIntimidateSucceed */
/* Skill the persuasion lines ask for: level 0 very easy .. 4 very hard (globals SpeechVeryEasy .. SpeechVeryHard). */
f32 osk_quest_persuade_skill(const OskQuestSys *qs, int level);
enum { /* OskQuestCallbacks.service (the gift, barter and training menus themselves: OSK_QDO_GIFT_MENU, hooks.actor_menu) */
    OSK_QSVC_NONE = 0,
    OSK_QSVC_PERSUADED,     /* the player talked somebody round (amount: 0) */
    OSK_QSVC_INTIMIDATED, OSK_QSVC_BRIBED /* amount: gold asked */,
    OSK_QSVC_GIFT,          /* ShowGiftMenu: amount 1 the player gives, 0 takes */
    OSK_QSVC_FAVOR,         /* a follower's command mode: amount 1 begins, 0 is over */
    OSK_QSVC_INVEST,        /* Investor: amount: gold put into the shop (InvestAmount, 500) */
    OSK_QSVC_MASTER_TRADER, /* the perk was taken: amount: gold every merchant has more (the chests' leveled gold has it) */
    OSK_QSVC_BRAWL          /* a fist fight is agreed on: amount: the rival's friend (reference), 0 none */,
    OSK_QSVC_WORD_TAUGHT    /* Game.TeachWord: actor: the word of power (WOOP) */
};
f32 osk_quest_game_setting_f(const OskQuestSys *qs, const char *name, f32 def);

/* I1: the player picked up / took `item` x count (story manager 'AIPL' event: R1 owner, R2 original container
 * (0 = picked up from the world), L1 player location, K1 slot = the item form, V1 acquire type (Skyrim: 1 steal, 2 buy, 3 pickpocket,
 * 4 pick up, 5 container, 6 dead body), V2 count). Returns the quests started. */
void osk_quest_item_owner(OskQuestSys *qs, u32 owner); /* whose the next item taken is (R1): a person's reference, or a unique one's base */
u32 osk_quest_item_acquired(OskQuestSys *qs, u32 item, s32 count, u32 owner, u32 container, s32 acquire_type);
/* T-QUEST2: the player took `count` of `base` -- the world reference `ref` (0 = from a container) or out of `container`
 * (0 = picked up). Does not touch inventories (the caller moved the item). Sends OnContainerChanged(player, container)
 * to the reference's scripts and the alias scripts holding it (the reference then counts as disabled: it left the
 * world), OnItemRemoved(base, count, ref, player) to the container's scripts, OnItemAdded(base, count, ref, container)
 * to the player's alias scripts that registered an inventory event filter (AddInventoryEventFilter; FormList filters
 * are not resolved at runtime: any filter receives), then the story manager 'AIPL' event (osk_quest_item_acquired).
 * Returns the quests the AIPL event started. */
u32 osk_quest_item_taken(OskQuestSys *qs, u32 ref, u32 base, s32 count, u32 container, s32 acquire_type);
/* `count` of `item` (a form, or a thing lying in the world) goes from `from` (0: nobody) into `to`'s bag, with the events of it (to 0: it is gone). */
void osk_quest_item_moves(OskQuestSys *qs, u32 item, s32 count, u32 from, u32 to);
/* A follower waits where he stands, or comes along again (the WaitingForPlayer value his packages ask for). */
void osk_quest_actor_waits(OskQuestSys *qs, u32 actor, int on);
/* T-QUEST8: the player puts `count` of `base` into `container` (a chest, or an actor: planted in a pocket, handed over).
 * Moves the item (inventories and the quest reference of it the player carries) and sends the events of the move. */
void osk_quest_item_given(OskQuestSys *qs, u32 base, s32 count, u32 container);
/* ... and only the events, when the container screen has moved the item already (Viola's ring put into her cupboard). */
void osk_quest_item_stored(OskQuestSys *qs, u32 base, s32 count, u32 container);

/* An actor died in the world (combat): marks it dead (GetDead / IsDead), counts it for GetDeadCount, sends OnDeath
 * (akKiller) to its scripts and to the alias scripts holding it, then the story manager 'KILL' event (R1 victim,
 * R2 killer, L1 the victim's location (player location fallback)). Returns the quests the event started; a victim
 * that is already dead does nothing. While a script holds the death back (Actor.StartDeferredKill) the victim does not
 * die: this returns 0, osk_quest_ref_dead stays 0 and osk_quest_actor_state has OSK_QAS_DEFERRED_DEAD; the game keeps it
 * alive too (at no health) until osk_quest_ref_dead says so, at EndDeferredKill. */
u32 osk_quest_actor_killed(OskQuestSys *qs, u32 victim, u32 killer);
/* who killed a ref lately (the last 16 kills with a killer); 0 if not known */
u32 osk_quest_ref_killer(u32 victim);

/* The player gave away or sold `count` of `base` (the menu has moved it already), or dropped it (container 0):
 * OnContainerChanged, OnItemRemoved, OnItemAdded, and for a drop the 'REMP' story event (its kind 4, as WIRemoveItem01
 * asks for). The reference a dropped item was is found again when osk_quest_item_taken picks it up. */
void osk_quest_item_left(OskQuestSys *qs, u32 base, s32 count, u32 container);
u32 osk_quest_item_dropped_ref(const OskQuestSys *qs, u32 base); /* that reference while it lies there; 0 = a plain item */
/* Does `container` hold a quest object of a running quest (an alias with the Quest Object flag) whose base is `base`? Such
 * an item can't be dropped, stored, sold or given away. */
int osk_quest_item_is_quest_object(OskQuestSys *qs, u32 container, u32 base);

/* Game clock <-> GameHour / GameDay / GameMonth / GameYear / GameDaysPassed globals and GetCurrentGameTime.
 * *game_days = days passed (day + hour / 24, the env clock). If scripts wrote GameHour or GameDaysPassed since the
 * last call, *game_days receives the time they asked for and 1 is returned (the caller moves its clock); otherwise
 * the globals are set from *game_days (calendar advanced from the GLOB record values with Skyrim's month lengths)
 * and 0 is returned. Once called, osk_quest_sys_update no longer advances game time itself. */
int osk_quest_sys_sync_clock(OskQuestSys *qs, double *game_days);
double osk_quest_game_days(const OskQuestSys *qs);

/* Objectives with alias names substituted (<Alias=X> -> the filled NPC's / location's name, else the alias name). */
int osk_quest_objective_text(const OskQuestSys *qs, u32 quest, u32 objective, char *buf, u32 cap);
/* The same as the journal and the messages show it: "OR " before one that will do in place of the one before it. */
int osk_quest_objective_line(const OskQuestSys *qs, u32 quest, u32 objective, char *buf, u32 cap);
/* Quest marker targets. pos/world/cell = where the marker points: the live actor position (world fns), the moved or
 * placed position, or, when the target is not where the player can walk to without one, the first door of the way there
 * (approx = 1, `door`; quest_route.c). No doors lead there: the world location marker of its location (approx = 1).
 * in_player_space = 1 when pos is in the player's current world (exterior) or cell. */
#define OSK_QUEST_WAY 4
typedef struct OskQuestTarget {
    u32 quest, objective;
    u32 alias_ref;      /* filled alias (ref or location) */
    f32 pos[3];
    u32 world, cell;
    u8 approx, in_player_space, active; /* active: the HUD objective's quest */
    u8 nway;
    u32 door;           /* T-QUEST2: the target is in another space and pos is this door on the way (0 = none) */
    u32 container;      /* T-QUEST4: the target item is in this container (a chest, a body): pos is the container's */
    /* the way's last places out in the worlds, in order: doors to go through, then the target itself if it is outside
     * (door = 0). The world map marks the last one that is on it. */
    struct { u32 world, door; f32 pos[3]; } way[OSK_QUEST_WAY];
} OskQuestTarget;
/* Targets of one objective (target conditions from QCND evaluated; unfilled / disabled / dead aliases skipped). */
u32 osk_quest_objective_targets(OskQuestSys *qs, u32 quest, u32 objective, OskQuestTarget *out, u32 cap);
/* ... those too whose conditions hide them now (the simulated player: Skyrim leaves the Dragonstone unmarked inside
 * Bleak Falls Barrow, for the player to find). */
u32 osk_quest_objective_targets_hidden(OskQuestSys *qs, u32 quest, u32 objective, OskQuestTarget *out, u32 cap);
/* Targets of every displayed, open objective of running quests; the HUD objective's quest first. */
u32 osk_quest_active_targets(OskQuestSys *qs, OskQuestTarget *out, u32 cap);
/* targets (with the way there, as an objective's) for the quest's reference aliases WANT accepts (NULL: all) */
u32 osk_quest_alias_targets(OskQuestSys *qs, u32 quest, int (*want)(void *user, u32 ref), void *user, OskQuestTarget *out, u32 cap);
/* The way to any reference as a quest marker would show it (its container, the next door): the test player's. 0: nowhere, or the player has it. */
int osk_quest_ref_target(OskQuestSys *qs, u32 ref, OskQuestTarget *out);
u32 osk_quest_ref_container(OskQuestSys *qs, u32 ref); /* the container, person or player (0x14) it is in; 0: it lies in the world */

typedef struct OskQuestQ3Stats {
    u32 kills, kill_events, kill_quests_started;
    u32 loc_changes, loc_quests_started;
    u32 clock_syncs, clock_script_writes;
    u32 loads, vm_resets;
    u32 items_taken; /* T-QUEST2: osk_quest_item_taken calls */
} OskQuestQ3Stats;
void osk_quest_q3_stats(const OskQuestSys *qs, OskQuestQ3Stats *out);

typedef struct OskQuestStats {
    u32 quests, quests_running, quests_started, stages_set, fragments_started, objectives_shown, objectives_done;
    u32 aliases_filled, refs_used, values_used, presentation_calls, scenes_instant;
} OskQuestStats;
void osk_quest_sys_stats(const OskQuestSys *qs, OskQuestStats *out);
/* Iterate quests that ran: returns form ids of quests with state (running or stages set), up to cap. */
u32 osk_quest_list_touched(const OskQuestSys *qs, u32 *forms, u32 cap);
/* What the HUD tells about quests, in order (TESV.exe 0x5521f0, 0x56eef0, 0x56bc90). The oldest one is taken; 0 = nothing new. */
enum { OSK_QNEWS_STARTED = 1, OSK_QNEWS_COMPLETED, OSK_QNEWS_FAILED, OSK_QNEWS_OBJECTIVE, OSK_QNEWS_OBJECTIVE_DONE, OSK_QNEWS_OBJECTIVE_FAILED };
#define OSK_QUEST_NEWS 32
typedef struct OskQuestNews { u32 quest, kind; char text[224]; } OskQuestNews; /* text: the quest's name or the objective's, as it was then */
int osk_quest_news(OskQuestSys *qs, OskQuestNews *out);
/* Changes whenever the journal could (a quest starts, stops, completes, an objective changes, a save loads). */
u32 osk_quest_journal_gen(const OskQuestSys *qs);

/* A running scene of `quest` (0 = any) whose current phase waits on GetStageDone(q, s) / GetStage(q) >= s: 1 + q, s. */
int osk_quest_scene_waiting_stage(OskQuestSys *qs, u32 quest, u32 *wait_quest, u32 *wait_stage);
/* The pending set-stage trigger for exactly (quest, stage) nearest `pos` in that space (0 none). */
u32 osk_quest_stage_trigger(OskQuestSys *qs, u32 quest, u32 stage, u32 world, u32 cell, const f32 pos[3], f32 max_dist,
                            f32 out_pos[3]);

/* ---- T-QUEST: AI packages (engine/quest/quest_ai.c), trigger volumes, animation events, player control ----
 * Actors that fill aliases with packages (QAPK), actors of running scene package actions (SCAP) and the player while
 * AI-driven get a package stack: scene action package > alias packages (highest quest priority first, list order) >
 * the NPC's own packages (NPKG). Conditions (AICN pool) and schedules are evaluated; the package runs its procedure
 * tree (sequence: leaves in order, conditions per leaf). Procedures move the actor towards a goal: logically when the
 * game does not report a live position for it (world fns ref_position), else the game walks it from the directive
 * (osk_quest_ai_directives). Travel / patrol / escort / follow-to / sit / sleep / use idle marker / activate / acquire
 * complete; hold / wait / guard / sandbox / wander / follow do not. A completed package sends OnPackageEnd, runs its
 * PF fragment (OnEnd), and completes the scene package action that runs it. What a UseWeapon or UseMagic does
 * to its target is up to the game (osk_quest_ai_struck: one more blow). Re-evaluated every 0.5 s (EvaluatePackage: at once), time-sliced:
 * at most 16 actors per update. */
enum {
    OSK_QAI_DIR_NONE = 0,   /* no quest package (the game's own schedule runs) */
    OSK_QAI_DIR_GOTO = 1,   /* walk / run to goal (arrival radius) */
    OSK_QAI_DIR_HOLD = 2,   /* stay around goal (radius), no wandering beyond it */
    OSK_QAI_DIR_FOLLOW = 3, /* keep near `target` (goal = its position) */
    OSK_QAI_DIR_USE = 4     /* at goal: use furniture / idle marker `target` */
};
enum { OSK_QAI_FLY_NONE = 0, OSK_QAI_FLY_FREE, OSK_QAI_FLY_LANDS, OSK_QAI_FLY_SITS, OSK_QAI_FLY_LEAVES };
enum { OSK_QAI_PERCH_NONE = 0, OSK_QAI_PERCH_TOP, OSK_QAI_PERCH_HOLE, OSK_QAI_PERCH_ROCK, OSK_QAI_PERCH_WORDWALL,
       OSK_QAI_PERCH_GROUND };
/* a tower's top; the hole in its side; a wall or rock (DragonPerchRockL02); a word wall (DragonPerchWordwall); issue #18:
 * a marker on the ground where it comes down to shout (the rubble at Helgen) */
enum { OSK_QAI_ACT_NONE = 0, OSK_QAI_ACT_SHOUT, OSK_QAI_ACT_BITE };
/* A UseWeapon package's switches: "Always Hit?", "Do No Damage?", "Allow Combat Start on hit?", "Aim Only, Don't Fire?" */
enum { OSK_QAI_FIRE_ALWAYS_HITS = 1, OSK_QAI_FIRE_NO_DAMAGE = 2, OSK_QAI_FIRE_FIGHT = 4, OSK_QAI_FIRE_AIM = 8 };
typedef struct OskQuestAiDirective {
    u32 ref, package, target;
    u8 kind, proc, speed, done;   /* proc: OSK_AIPROC_*; speed: PKDT 0 walk 1 jog 2 run 3 fast walk; done: package complete */
    f32 goal[3];
    u32 world, cell;              /* goal space (exterior world / interior cell) */
    f32 radius;
    u32 may;                      /* what he may do about the place (OSK_QMAY_*; osk_quest_package_may) */
    u32 unarmed, drawn;           /* the package keeps his weapons off / in hand */
    u32 ignores;                  /* the package has him take no notice of fights */
    u32 fights;                   /* issue #18: a dragon in the air that leaves its flight to fight (dragon_behave) */
    u32 sneaks;                   /* he goes crouched: the package says so ("Always Sneak"), or a script (Actor.StartSneaking) */
    u32 fires_at;                 /* whom or what a weapon is used on (0 nobody) */
    u32 fires_how;                /* OSK_QAI_FIRE_* */
    u32 fires_n[2];               /* ... how many blows or shots at a time (least, most; 0 0: no pause), */
    f32 fires_rest[2];            /* and how long between those, s */
    u32 stays_down;               /* a dragon told to attack from where it stands: it does not take off */
    u32 tied;                     /* a prisoner: hands bound */
    u32 faces;                    /* there, he faces `heading` (a heading marker, an idle marker) */
    f32 heading;
    u32 exact, rides;             /* exact: the place itself, not round it; rides: on a horse, or is the horse */
    u32 leg;                      /* `goal` is only a place on a longer way: he keeps to the road there */
    u32 dragon;                   /* he sits on this dragon */
    u32 perch;                    /* a dragon's perch: OSK_QAI_PERCH_*, at `perch_pos` facing `heading` */
    f32 perch_pos[3];
    u32 fly;                      /* a dragon in the air: OSK_QAI_FLY_*, for `fly_t` seconds */
    f32 fly_t;
    u32 act, act_n;               /* OSK_QAI_ACT_* a script or a package made it do, and how many there were */
    u32 act_form;                 /* issue #4: the shout / spell of that act (a Shout package's), 0 none */
    u32 act_at;                   /* issue #4: the ref it was aimed at (a Shout package's ShoutTarget), at `act_pos`; 0 none */
    f32 act_pos[3];
    u32 frozen;                   /* its AI is off (Actor.EnableAI): mannequins, those a spell has stopped in time */
    u32 walking;                  /* the game walks it: to `goal` (a door on the way when the place is elsewhere) */
} OskQuestAiDirective;
/* Directives of every tracked actor (the player included when AI-driven), up to cap. */
u32 osk_quest_ai_directives(const OskQuestSys *qs, OskQuestAiDirective *out, u32 cap);
/* Directives filtered to a single space (world/cell), always including OSK_PLAYER_REF: skips fill_dir for actors elsewhere. */
u32 osk_quest_ai_directives_space(const OskQuestSys *qs, u32 world, u32 cell, OskQuestAiDirective *out, u32 cap);
int osk_quest_ai_directive(const OskQuestSys *qs, u32 ref, OskQuestAiDirective *out); /* 0 = not tracked */
void osk_quest_ai_struck(OskQuestSys *qs, u32 ref); /* a blow or a shot of its UseWeapon package */
int osk_quest_package_quiet(const OskQuestSys *qs, u32 pkg, u32 bit); /* who does that keeps from it: bit 0 hello to the player, 7 idle chatter */
u32 osk_quest_ai_current_package(const OskQuestSys *qs, u32 ref);                       /* 0 = none */
int osk_quest_ai_about(const OskQuestSys *qs, u32 ref); /* 1 = about a place by itself (a sandbox), not on a way of the package's */
void osk_quest_ai_evaluate(OskQuestSys *qs, u32 ref);                                  /* EvaluatePackage */
/* Advances packages, trigger volumes and emulated animation events by dt (called by osk_quest_sys_update). */
void osk_quest_ai_update(OskQuestSys *qs, f32 dt);
/* Player control state set by scripts: OSK_QCTL_* bits of disabled controls. */
enum { OSK_QCTL_MOVEMENT = 1, OSK_QCTL_FIGHTING = 2, OSK_QCTL_CAMSWITCH = 4, OSK_QCTL_LOOKING = 8, OSK_QCTL_SNEAKING = 16,
       OSK_QCTL_MENU = 32, OSK_QCTL_ACTIVATE = 64, OSK_QCTL_JOURNAL = 128 };
u32 osk_quest_player_controls(const OskQuestSys *qs);
int osk_quest_player_ai_driven(const OskQuestSys *qs);
/* 1 while Game.FastTravel moves the player (inside the player_moved hook): the hours pass and it autosaves */
int osk_quest_fast_travelling(const OskQuestSys *qs);
void osk_quest_fast_travelled(OskQuestSys *qs, f32 hours); /* the player has: OnPlayerFastTravelEnd (the Special Edition's) */
/* T-QUEST: Actor.SetVehicle on the player (MQ101 prisoner cart): 1 + where the player sits now (the cart follows its
 * horse, ObjectReference.TetherToHorse); the game places the player there each frame. 0 = not riding. */
int osk_quest_player_vehicle(const OskQuestSys *qs, f32 pos[3]);
/* T-QUEST2: `ref` rides a vehicle (Actor.SetVehicle, MQ101 cart riders): its seat position and heading this update
 * (they follow the vehicle). 0 = not riding. The game places the actor there instead of walking it. */
int osk_quest_rider_seat(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading);
/* T-GLITCH3: every NPC riding a vehicle (Actor.SetVehicle), whether or not a package directs it (MQ101 Lokir has none:
 * he was never spawned, so the cart showed three prisoners). Returns the count written to `refs`. */
u32 osk_quest_riders(const OskQuestSys *qs, u32 *refs, u32 cap);
/* The game had it get off (its clip has ended there): the quest's place for it is that one, no longer its seat. */
void osk_quest_rider_down(OskQuestSys *qs, u32 ref, const f32 pos[3], f32 heading, u32 world, u32 cell);
/* Tethered cart horse: exact logical position + heading, plus cart world origin + REFR rotation (for harness bones)
 * and whether the horse is currently pulling (0 when parked or cart is frozen). Returns 1 if tethered, 0 otherwise. */
int osk_quest_tethered_horse(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading,
                             f32 cart_pos[3], f32 cart_rot[3], int *moving);
u32 osk_quest_tethered_horses(const OskQuestSys *qs, u32 *refs, u32 cap);
/* T-INTROVIS: the vehicle `ref` (or the player, 0x14) rides: its form, logical position and rotation (REFR convention,
 * osk_refr_rot3: rot[2] = heading, 0 = +Y, clockwise; a tethered cart also pitches and rolls with the road) this update. Cart idles (IdleCartPrisonerAIdle ...) are authored with the root at the cart's origin, so
 * this is where a rider playing one is placed. 0 = not riding. */
int osk_quest_rider_vehicle(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u32 *vehicle);
/* T-INTROVIS: clip key (anims pak) of the idle a script last played on `ref` with Actor.PlayIdle (quest_ai.osk IDLC:
 * clip derived from the idle's animation event). 0 = none or unknown. Cleared when the actor leaves its vehicle. */
u64 osk_quest_actor_idle_clip(const OskQuestSys *qs, u32 ref);
/* Issue #4: the package of `ref` uses floor furniture (a wounded / kneeling / lying marker): where its marker is (REFR
 * convention: rot[2] = heading) and the loop clip (anims pak key) Skyrim plays there. 0 = not that kind of furniture. */
int osk_quest_actor_furniture_idle(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u64 *clip);
u64 osk_quest_furniture_floor_clip(const OskQuestSys *qs, u32 furn_ref); /* 0 = none */
/* Real seconds since the current Actor.PlayIdle clip on `ref` began (keeps cart-exit clips synchronised across all
 * riders and the player even while a clip streams from disk). Returns -1 if `ref` has no active cart idle. */
f32 osk_quest_actor_idle_elapsed(const OskQuestSys *qs, u32 ref);
/* T-INTROVIS: non-actor references a script moved (tethered carts, MoveTo props): up to `max` form ids; the caller
 * reads their transform with osk_quest_ref_moved. Walks the reference table (~4096 slots): call it every few frames. */
u32 osk_quest_moved_props(const OskQuestSys *qs, u32 *forms, u32 max); /* (in this space, and placed in a cell that is loaded) */
int osk_quest_ref_elsewhere(const OskQuestSys *qs, u32 ref); /* a script moved the thing out of the interior / worldspace it was placed in */
/* Actors a script moved that now stand in this space (world, or interior cell): the cell shows them. Walks the table. */
u32 osk_quest_moved_actors_in(const OskQuestSys *qs, u32 world, u32 cell, const f32 at[3], f32 range, u32 *forms, u32 max);
int osk_quest_race_menu_open(const OskQuestSys *qs);
void osk_quest_race_menu_done(OskQuestSys *qs);
/* The player (or `actor`) activated `target` (door, lever, furniture, NPC): OnActivate on the target's scripts and
 * the alias scripts holding it; blocked activation is reported (returns 0). */
int osk_quest_activate(OskQuestSys *qs, u32 target, u32 actor);
/* T-QUEST8: what the player would use: the activator, talking activator or scripted furniture within `reach` of `eye`
 * that `fwd` points at (about 35 degrees; nearer ones win). 0 = nothing. `prompt` (may be NULL) gets "Pull Chain". A
 * talking activator takes osk_dialogue_begin, everything else osk_quest_activate. */
/* T-QUEST8: the player's weapon swings through the air at `pos` along `dir`: the breakable object in front takes a hit
 * (OnHit, its destruction stages). Returns it, 0 = none. */
u32 osk_quest_swing_object(OskQuestSys *qs, const f32 pos[3], const f32 dir[2], f32 reach);
u32 osk_quest_swing_pick(OskQuestSys *qs, const f32 pos[3], const f32 dir[2], f32 reach); /* only which one */
u32 osk_quest_use_target(OskQuestSys *qs, const f32 eye[3], const f32 fwd[3], f32 reach, char *prompt, u32 cap);
/* The same with what the view ray hit: the reference it ran into (0: none, terrain) and how far off (<= 0: nothing), so
 * that a pillar is used wherever it is looked at and nothing is used through a wall. A thing is hit by its bounds (OBND
 * at its place, turn and scale; a primitive by its box), a little round them, else by the sphere of its mesh. References
 * that are "Parent Activate Only" (XAPD) are never offered. Returns out->ref, 0 = nothing. */
typedef struct OskQuestUseRay { f32 eye[3], fwd[3], reach; u32 hit_ref; f32 hit_dist; } OskQuestUseRay;
typedef struct OskQuestUse { u32 ref, base; f32 dist; char prompt[OSK_PROMPT_LEN]; } OskQuestUse;
u32 osk_quest_use_pick(OskQuestSys *qs, const OskQuestUseRay *ray, OskQuestUse *out);
/* 0: from one place of a space to the other nobody can walk, only round by doors (the regions of 'RGNP' / 'RGNR'). */
int osk_quest_walk_leads(const OskQuestSys *qs, u32 world, u32 cell, const f32 from[3], const f32 to[3]);
/* A puzzle among the usable things within `range` of `pos` (Skuldafn's pillars before its portcullis, a claw door's rings):
 * the nearest part not set to its answer yet (its own script's pillarSolved / ringSolved, a two-answer pillar's localState
 * against solveState1/2), else the lever or keyhole that counts them (numPillarsSolved / numRingsSolved) while its door
 * is not open. Each activation turns a part once. out_pos: where it is. 0 = none. Knows no dungeon by name. */
u32 osk_quest_puzzle_next(OskQuestSys *qs, const f32 pos[3], f32 range, f32 out_pos[3]);
/* 1 when pressing REF would undo a puzzle part already done (the Tower of Mzark's loaded lexicon stand, a pillar at its answer) */
int osk_quest_puzzle_hold(OskQuestSys *qs, u32 ref);
int osk_quest_puzzle_control(const OskQuestSys *qs, u32 ref); /* the lever of a pillar puzzle */
/* the Tower of Mzark's astrolabe parts' states, for a log line (empty when it is not loaded) */
void osk_quest_puzzle_why(OskQuestSys *qs, char *buf, u32 n);
/* The nearest usable thing within `range` of `pos` that works REF as its activate parent (the pull chain of a portcullis);
 * out_pos: where it is. 0 = none. Not `skip`. */
u32 osk_quest_opener_of(OskQuestSys *qs, u32 ref, u32 skip, const f32 pos[3], f32 range, f32 out_pos[3]);
u32 osk_quest_opener_by_script(OskQuestSys *qs, u32 ref, u32 skip, const f32 pos[3], f32 range, f32 out_pos[3]); /* (its script names it) */
int osk_quest_activates(const OskQuestSys *qs, u32 parent, u32 child); /* using PARENT uses CHILD too (REFR.XAPR) */
/* 1 = REF is among the things in reach of the player's use now (osk_quest_use_pick could offer it). */
int osk_quest_usable(const OskQuestSys *qs, u32 ref);
/* 1 = the player cannot use it, only its activate parent can (doors and containers too). */
int osk_quest_parent_only(const OskQuestSys *qs, u32 ref);
/* A weapon, an arrow or a spell struck a reference that is not an actor: OnHit on its scripts and aliases, its
 * destruction stages. `base` is needed for one the tables do not hold. flags: OSK_QHIT_*. 0 = it hears nothing. */
int osk_quest_object_hit(OskQuestSys *qs, u32 ref, u32 base, u32 aggressor, u32 source, u32 projectile, u32 flags);
int osk_quest_hears_hit(const OskQuestSys *qs, u32 ref, u32 base);
/* A trap's moving part (a blade, a swinging log, a falling gate) touches somebody: OnTrapHitStart and OnTrapHit (START, STAY)
 * or OnTrapHitStop on the trap's scripts; they deal the damage (ObjectReference.ProcessTrapHit). vel, pos: of the part where
 * it touches, may be NULL. Returns 1 when the trap has scripts at all. */
enum { OSK_QTRAP_START = 0, OSK_QTRAP_STAY, OSK_QTRAP_STOP };
int osk_quest_trap_hit(OskQuestSys *qs, u32 trap, u32 trap_base, u32 victim, int phase, const f32 vel[3], const f32 pos[3], s32 material);
int osk_quest_spell_object(OskQuestSys *qs, u32 caster, u32 spell, u32 ref, u32 base); /* the same of an aimed spell, with its effects */
/* Issue #9: activators of the loaded cells that 'REFL' does not hold (non-persistent REFRs whose VMAD script sits on
 * the base ACTI: the 13 standing stones, the shrines of the Divines), so current paks need no new records.osk. The game
 * reports the activator references (OSK_REFF_ACTIVATOR) of its loaded cells near pos: up to cap of (ref, base ACTI,
 * position). They are offered by osk_quest_use_target (prompt from the base's ACTV name / verb) and activated through
 * osk_quest_activate (the base's script runs: OnActivate). Asked a few times a second. NULL clears. */
typedef struct OskQuestWorldActi {
    u32 ref, base;
    f32 pos[3];
    f32 rot[3], scale, sphere[4]; /* how it stands and the world sphere of its mesh (zeroed before the call: not known) */
} OskQuestWorldActi;
typedef u32 (*OskQuestWorldActiFn)(void *user, u32 world, u32 cell, const f32 pos[3], f32 radius, OskQuestWorldActi *out,
                                   u32 cap);
void osk_quest_set_world_acti_fn(OskQuestSys *qs, OskQuestWorldActiFn fn, void *user);
/* Issue #10: the loaded actors near the player (ref, base NPC_ or LVLN-resolved traits NPC_, position): non-persistent
 * NPCs the quest tables do not place, so the AI scan can enroll the ones whose own packages hold a force greet. NULL
 * clears. */
typedef struct OskQuestNearActor { u32 ref, base; f32 pos[3]; } OskQuestNearActor;
typedef u32 (*OskQuestNearActorsFn)(void *user, OskQuestNearActor *out, u32 cap);
void osk_quest_set_near_actors_fn(OskQuestSys *qs, OskQuestNearActorsFn fn, void *user);
/* Issue #10: NPCs in no alias whose current NPC_ package is a force greet (Whiterun's gate guard and ~70 more) are
 * tracked by the quest AI like alias actors (OSK_Q_AI_MAX slots): how many of them are tracked now / known. */
u32 osk_quest_ai_greeters(const OskQuestSys *qs, u32 *known);
/* Issue #10: an AI package's CTDA conditions for `actor` (the schedule packages of engine/actor): 1 true, 0 false,
 * -1 unknown (no 'PKAI' row). Signature fits osk_actors_set_cond_fn with user = the OskQuestSys. */
int osk_quest_package_conditions(void *qs, u32 pack, u32 actor);
/* Issue #10: where a package sends `actor` when the schedule tables cannot say (an alias location, the destination of a
 * Travel / Patrol / Escort / Carry procedure in its tree): 1 and world (exterior; cell 0) or cell (interior; world 0) +
 * pos. Signature fits osk_actors_set_pack_target_fn with user = the OskQuestSys. */
int osk_quest_package_uses(OskQuestSys *qs, u32 pack, u32 actor, OskQuestAiDirective *out); /* what it has him use his weapon on where he is (fires_*); 0 nothing */
int osk_quest_actor_has_task(void *qs, u32 ref); /* a running quest (an alias he fills, a scene) has a package for him now: that goes before his own day */
int osk_quest_ref_gone_to(void *qs, u32 ref, u32 *world, u32 *cell, f32 pos[3]); /* where it is, if that is not where it was put down */
int osk_quest_package_target(void *qs, u32 pack, u32 actor, u32 *world, u32 *cell, f32 pos[3]);
u32 osk_quest_package_seat(OskQuestSys *qs, u32 pack, u32 actor); /* the very seat, bed or marker it names, 0 = none */
/* What a package that has its people about a place lets them do there: OSK_QMAY_* (OSK_QMAY_ALL when it says nothing of it). */
enum { OSK_QMAY_EAT = 1, OSK_QMAY_SLEEP = 2, OSK_QMAY_TALK = 4, OSK_QMAY_MARKERS = 8, OSK_QMAY_SIT = 16, OSK_QMAY_WANDER = 32, OSK_QMAY_SPECIAL = 64, OSK_QMAY_ALL = 127 };
u32 osk_quest_package_may(void *qs, u32 pack_form);
/* The round of a package that patrols: the marker after *node (0: where it begins, at the nearest if it says so), where it is and faces,
 * how long he stands there. 0: no patrol; 1: go on to it; 2: there is only this one, his post. After the last comes the first. */
int osk_quest_package_round(void *qs, u32 pack, u32 actor, u32 *node, u32 *world, u32 *cell, f32 pos[4], f32 *stay);
int osk_quest_is_talking_activator(const OskQuestSys *qs, u32 ref); /* T-QUEST8: a TACT reference (a shrine that speaks) */
int osk_quest_is_furniture(const OskQuestSys *qs, u32 ref); /* T-QUEST8: a FURN reference (quest_ai.osk 'FURN') */
void osk_quest_aimed_at(OskQuestSys *qs, u32 ref); /* what the prompt names: its scripts are ready when he uses it */
/* osk_quest_activate by the player without the sitting down: the app shows that (osk_quest_player_sits). */
int osk_quest_activate_unseated(OskQuestSys *qs, u32 target);
/* The app shows the player at furniture: he sits in it now (OnSit), 0: he got up (OnGetUp). */
void osk_quest_player_sits(OskQuestSys *qs, u32 ref);
/* He is on his way to furniture, in it, or getting up: what scripts registered for on him comes from the clips
 * (osk_quest_anim_event), nothing is made up. */
void osk_quest_player_plays(OskQuestSys *qs, int on);
/* The app decides who fights the player: by who sees or hears them. Without it (tests, the replay) whoever is hostile and near does. */
void osk_quest_game_fights(OskQuestSys *qs, int on);
/* The werewolf (quest_beast.c). The player's race as Actor.SetRace left it: 000CDD84 while the player is one. */
u32 osk_quest_player_race(OskQuestSys *qs);
u32 osk_quest_ref_race_set(OskQuestSys *qs, u32 ref); /* the race a script gave `ref` (Actor.SetRace), 0: its own */
int osk_quest_beast_form(const OskQuestSys *qs); /* Game.SetBeastForm: from the start of the change until it is all over */
int osk_quest_werewolf_feeds(OskQuestSys *qs, u32 body);
void osk_quest_hour_passes(OskQuestSys *qs, f32 seconds); /* the player waits, sleeps or travels: people on their way arrive */
void osk_quest_player_busy(OskQuestSys *qs, int on);         /* the game goes on behind a menu he is in: who wants to speak with him waits */
u32 osk_quest_player_seat(const OskQuestSys *qs);            /* the furniture the player uses now (0 none) */
/* Teleport door route (quest_ai.osk 'DOOR'): a door in space (world, cell) nearest to pos that leads to
 * (to_world, to_cell), or, from an interior, to any exterior. Returns the door ref (0 = none), where to stand to use it
 * and where it leads. */
u32 osk_quest_door_route(const OskQuestSys *qs, u32 world, u32 cell, const f32 pos[3], u32 to_world, u32 to_cell,
                         f32 door_pos[3], f32 dest_pos[3], u32 *dest_world, u32 *dest_cell);
/* Simulated player (HOST replay bot): an enabled set-stage trigger volume in space (world, cell) within max_dist of
 * pos whose script (myQuest / stage / prereqStageOPT properties, no TriggerActor other than the player) would set a
 * not-yet-done stage of one of `quests` now; the lowest such stage, then the nearest. Returns the trigger ref
 * (0 = none) and its centre. */
u32 osk_quest_pending_stage_trigger(OskQuestSys *qs, const u32 *quests, u32 nquests, u32 world, u32 cell,
                                    const f32 pos[3], f32 max_dist, f32 out_pos[3]);
/* The place in trigger volume `trig` nearest `from` that `ok` accepts (it may move p, which must stay in the volume): 1 and
 * out, 0 = none of a grid over the volume. */
int osk_quest_trigger_spot(const OskQuestSys *qs, u32 trig, const f32 from[3], int (*ok)(void *user, f32 p[3]), void *user, f32 out[3]);
/* A teleport door ('DOOR' row) and where it leads; 0 when `door` is not one or is locked (XLOC / Lock()). */
int osk_quest_door_dest(OskQuestSys *qs, u32 door, f32 dest_pos[3], u32 *dest_world, u32 *dest_cell);
/* A running scene of `quest` (0 = any) waiting for the player to come within *within of an actor (GetDistance done
 * condition): that actor, 0 = none. */
u32 osk_quest_scene_player_goal(OskQuestSys *qs, u32 quest, f32 *within);
/* A force greeter of one of `quests` (all when nquests is 0) waiting for the player to come within `within` of a trigger
 * location (MQ304: Tsun on the whalebone bridge): returns the greeter, and the place in pos / world / cell. */
u32 osk_quest_greet_player_goal(OskQuestSys *qs, const u32 *quests, u32 nquests, f32 pos[3], u32 *world, u32 *cell, f32 *within);
/* The nearest teleport door in space (world, cell) within max_dist of pos (0 = none) and its position. */
u32 osk_quest_door_near(const OskQuestSys *qs, u32 world, u32 cell, const f32 pos[3], f32 max_dist, f32 door_pos[3]);
/* Trigger volumes containing `ref` (player included), up to cap. */
u32 osk_quest_triggers_at(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap);
void osk_quest_body_moves(OskQuestSys *qs, u32 ref); /* a dead body falls or is dragged: the volumes it comes into and leaves (their OnTriggerEnter, OnTriggerLeave) */
/* Combat events from the game (or the replay's abstract fights): OnHit on the victim, OnCombatStateChanged
 * (0 not in combat, 1 in combat, 2 searching) on the actor; both reach its alias scripts too. */
void osk_quest_actor_hit(OskQuestSys *qs, u32 victim, u32 aggressor, u32 weapon);
/* The same with all of OnHit's arguments: the projectile (PROJ, 0 none) and flags OSK_QHIT_* */
#define OSK_QHIT_POWER 1u
#define OSK_QHIT_SNEAK 2u
#define OSK_QHIT_BASH 4u
#define OSK_QHIT_BLOCKED 8u
#define OSK_QHIT_CRITICAL 16u /* not an argument of OnHit: GetLastHitCritical */
void osk_quest_actor_hit_ex(OskQuestSys *qs, u32 victim, u32 aggressor, u32 source, u32 projectile, u32 flags);
void osk_quest_actor_combat_state(OskQuestSys *qs, u32 actor, u32 target, int state);
/* Papyrus' StartCombat / StopCombat: every target it is given stays its enemy, up to four besides the one it fights. */
void osk_quest_start_combat(OskQuestSys *qs, u32 actor, u32 target);
void osk_quest_stop_combat(OskQuestSys *qs, u32 actor);
/* T-QUEST7: a shout (spell `spell`) blown from `pos` along `dir` (NULL: all around): OnHit with the spell as the source
 * on every enabled scripted object (not actors: the magic module hits those) within `range` in the player's space, about
 * 60 degrees either side. The wind barriers of MQ204 and Sovngarde's fog (MQ305) open on it. Returns how many were hit. */
u32 osk_quest_shout_objects(OskQuestSys *qs, u32 shouter, u32 spell, const f32 pos[3], const f32 *dir, f32 range);
/* The nearest shout trigger of the player's space within `range` (an object with an MQShoutTrigger script: the fog of
 * MQ204 / Sovngarde, what to shout Clear Skies at); 0 = none. */
u32 osk_quest_shout_object_near(OskQuestSys *qs, const f32 pos[3], f32 range, f32 out_pos[3]);
/* T-QUEST8: an aimed spell `spell` cast from `pos` along `dir`: OnHit with the spell as the source and OnMagicEffectApply on the nearest
 * scripted object (or object whose quest alias has a script) about the aim (12 degrees). Nothing for shouts, wards and
 * spells on the caster. Returns the object hit, 0 none. */
u32 osk_quest_spell_objects(OskQuestSys *qs, u32 caster, u32 spell, const f32 pos[3], const f32 dir[2], f32 range);
/* T-QUEST8: an object that breaks takes damage (its destruction stages: OnDestructionStageChanged). Returns 1 when it has
 * destruction stages. A hit (osk_quest_actor_hit) on an object already does what osk_quest_hit_damage said just before it:
 * a blow its whole damage (TESV.exe 0x6e6440), an arrow or a spell its own (0x7a3adb); a hit nobody gave a number for
 * OSK_QUEST_OBJECT_HIT_DAMAGE. */
#define OSK_QUEST_OBJECT_HIT_DAMAGE 20.f /* [ASSUMED] a hit without a number of its own */
void osk_quest_hit_damage(OskQuestSys *qs, f32 damage);
int osk_quest_damage_object(OskQuestSys *qs, u32 ref, f32 damage, int external); /* external: a blow, not a script or a fire of its own */
/* T-QUEST8: `actor` holds a ward up (a ward effect was applied to it in the last OSK_Q_FX_SECONDS). */
int osk_quest_ward_up(const OskQuestSys *qs, u32 actor);
/* T-QUEST7: OSK_QACT_* of an actor: its base record's flags, what scripts changed on the base (ActorBase.SetEssential,
 * SetProtected, SetInvulnerable), and an Essential alias of a running quest that holds it. */
#define OSK_QACT_ESSENTIAL 1u
#define OSK_QACT_PROTECTED 2u
#define OSK_QACT_INVULNERABLE 4u
#define OSK_QACT_GHOST 8u /* T-QUEST8: "Is Ghost" (record, Actor.SetGhost): hits do nothing while it lasts */
u32 osk_quest_actor_protection(const OskQuestSys *qs, u32 actor);
/* T-QUEST7: an essential (or protected) actor beaten to 0 health goes down instead of dying: OnEnterBleedout on it and
 * its aliases, Actor.IsBleedingOut for OSK_Q_BLEED_SECONDS. Repeated calls while it is down do nothing. */
#define OSK_Q_BLEED_SECONDS 10u
void osk_quest_actor_bleedout(OskQuestSys *qs, u32 actor);
/* A fighting dragon landed (grounded 1) or took off (0): its combat flight is the actor module's, and Actor.GetFlyingState
 * must say 0 while it is down (MQ301Script.OnUpdate waits for Odahviing on the ground before it sets DragonAttackStage 4). */
void osk_quest_dragon_grounded(OskQuestSys *qs, u32 actor, int grounded);
int osk_quest_actor_bleeding(const OskQuestSys *qs, u32 actor); /* (without end while SetNoBleedoutRecovery is on) */
u32 osk_quest_bleeding_list(const OskQuestSys *qs, u32 *out, u32 cap); /* who is down, for a game just loaded; returns how many */
/* An actor hostile to the player: StartCombat(player), or aggression (AI data template) >= 1 with an enemy faction
 * reaction (own / template / alias factions, script SetEnemy) or >= 2 when not friendly (T-QUEST5). */
int osk_quest_actor_hostile(OskQuestSys *qs, u32 actor);
/* What `actor` makes of a blow from the player: 0 an attack, 1 a friend's slip (forgiven iFriendHitCombatAllowed times
 * during a fight), 2 never minded (Actor.IgnoreFriendlyHits; what the player commands), 3 an ally's slip (faction
 * reaction Ally or relationship rank Ally+: forgiven iAllyHitNonCombatAllowed times outside a fight,
 * iAllyHitCombatAllowed in one). */
int osk_quest_actor_friend(OskQuestSys *qs, u32 actor);
/* T-QUEST5: magic events from the game (or the replay bot), each to the ref's own scripts and its alias scripts:
 * OnMagicEffectApply(akCaster, akEffect) on the target of each applied effect, OnSpellCast(akSpell) on the caster
 * (shouts: the SPEL of the shouted level), OnObjectEquipped(akBaseObject, akReference) on the actor that equipped a
 * shout, spell or item. Equipping a shout also records it as the actor's voice slot (GetEquippedShout). */
void osk_quest_magic_effect_applied(OskQuestSys *qs, u32 target, u32 caster, u32 mgef);
/* With the effect's real duration (seconds, 0 = OSK_Q_FX_SECONDS) and magnitude: HasMagicEffect lasts as long as the
 * effect, ActiveMagicEffect.GetDuration / GetTimeElapsed / GetMagnitude answer from them. */
void osk_quest_magic_effect_anew(OskQuestSys *qs, u32 target, u32 mgef); /* before that, unless the spell is held: it begins again */
void osk_quest_magic_effect_applied_ex(OskQuestSys *qs, u32 target, u32 caster, u32 mgef, f32 duration, f32 magnitude);
/* More object events from the game (each to the ref's scripts and its alias scripts): an item taken off (OnObjectUnequipped
 * on the actor, OnUnequipped on the item ref), a container / door closed (OnClose), a lock changed (OnLockStateChanged),
 * a reset (OnReset), picked up / let go with the grab key (OnGrab / OnRelease), sold by the player (OnSell on the item),
 * a game loaded (OnPlayerLoadGame on the player: call after osk_quest_load), a tracked stat changed (OnTrackedStatsEvent
 * to the forms that called RegisterForTrackedStatsEvent). */
void osk_quest_object_unequipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref);
void osk_quest_ref_closed(OskQuestSys *qs, u32 ref, u32 actor);
void osk_quest_ref_lock_changed(OskQuestSys *qs, u32 ref);
void osk_quest_ref_reset(OskQuestSys *qs, u32 ref);
void osk_quest_ref_grabbed(OskQuestSys *qs, u32 ref, int grabbed);
void osk_quest_item_sold(OskQuestSys *qs, u32 item_ref, u32 seller);
/* The player let an arrow or bolt go (OnPlayerBowShot): power 0 .. 1, sun_gazing 1 while they look into the sun. */
void osk_quest_player_bow_shot(OskQuestSys *qs, u32 weapon, u32 ammo, f32 power, int sun_gazing);
/* An arrow, bolt or spell (its form, 0 an arrow) flew from p0 to p1 in the player's space: the trigger volume it set off (0 none). */
u32 osk_quest_shot_passes(OskQuestSys *qs, const f32 p0[3], const f32 p1[3], u32 spell);
void osk_quest_player_load_game(OskQuestSys *qs);
void osk_quest_tracked_stat(OskQuestSys *qs, const char *stat, s32 value);
/* The trophies (OSK_QDO_ACHIEVEMENT) a loaded game shows to be earned already: one from before there were any. `level`: the
 * character's, `skill`: the highest skill. What is earned from now on the game's own scripts say (quest_trophies.c). */
void osk_quest_trophies_earned(OskQuestSys *qs, s32 level, s32 skill);
/* T-QUEST6: `target` had `mgef` (or, mgef 0, an effect with `keyword`) applied in the last 10 s (durations are not
 * tracked). Backs Actor.HasMagicEffect / HasMagicEffectWithKeyword and the matching condition functions. */
int osk_quest_has_magic_effect(const OskQuestSys *qs, u32 target, u32 mgef, u32 keyword);
void osk_quest_magic_effect_over(OskQuestSys *qs, u32 target, u32 mgef);  /* this one has left them */
void osk_quest_abilities_died(OskQuestSys *qs, u32 ref, int (*outlasts)(u32 mgef)); /* and those of its abilities, once it has heard of its death */
void osk_quest_magic_effects_died(OskQuestSys *qs, u32 target, int (*outlasts)(u32 mgef)); /* they are dead: all but those that outlast a death have */
int osk_quest_ability_effect(OskQuestSys *qs, u32 mgef, int on); /* an effect with conditions of an ability the player has: they hold, or no longer */
int osk_quest_magic_effects_over(OskQuestSys *qs, u32 target, u32 spell); /* the app ended them before their time (0: every spell's): OnEffectFinish */
/* T-QUEST6: `caster` uses spell / shout `form` at `target` (0 = itself): a Summon Creature effect conjures its NPC_ as
 * a dynamic actor at the target (one living summon per caster). Returns the new actor, 0 when nothing was conjured.
 * T-QUEST8: the spell's effects reach the target (the caster when its delivery is Self): OnMagicEffectApply, and OnHit
 * unless its effects have the No Hit Event flag (OnWardHit instead when the target has a ward up).
 * The quest AI calls it for Shout / UseMagic package procedures (MQ105's phantoms). */
u32 osk_quest_actor_cast(OskQuestSys *qs, u32 caster, u32 form, u32 target);
/* Those such casts conjured: the i-th of up to 8 (0: nobody, *form: by which spell or shout, 0 after a load); it leaves the world. */
u32 osk_quest_summoned(const OskQuestSys *qs, u32 i, u32 *form);
void osk_quest_summon_over(OskQuestSys *qs, u32 ref);
/* T-QUEST6: dynamic (PlaceAtMe / conjured) actors that are alive and enabled, in the given space within `range` of
 * pos (the app's shouts reach these quest-only actors, which have no actor-pool body). Returns the count written. */
/* Where `ref` (the player too) plays a clip a script started on it (Helgen's execution): place, REFR rotation, the clip's
 * anims key, how far it is (t, may be NULL) and whether it goes round (loop, may be NULL). 0 = nothing; 2 = it plays where he
 * stands, pos and rot are not known. */
int osk_quest_ref_pose(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u64 *clip, f32 *t, int *loop);
/* The axe has come down on this one. */
u64 osk_quest_ref_pose_next(const OskQuestSys *qs, u32 ref); /* the clip that follows it, 0 none */
int osk_quest_ref_beheaded(const OskQuestSys *qs, u32 ref);
/* issue #4: the actor's NPC_ record lists that spell / ability (SPLO), e.g. AbDragonFrost 0xF77F9 for a frost dragon. */
int osk_quest_npc_has_spell(OskQuestSys *qs, u32 ref, u32 spell);
/* Makes a `base` at pos (PlaceAtMe from the game), an actor of which obeys `commander` (0 nobody). Returns the new ref. */
u32 osk_quest_spawn(OskQuestSys *qs, u32 base, const f32 pos[3], f32 heading, u32 commander);
u32 osk_quest_dynamic_base(const OskQuestSys *qs, u32 ref); /* what it was made of */
u32 osk_quest_ref_base(const OskQuestSys *qs, u32 ref);     /* base form of a placed or made reference, 0 unknown */
/* A book lying in the player's space (not in a container) that fills an alias of a running quest with a script on that
 * alias (DA04RuminationsScript: OnRead on Urag's counter, which MQ205 waits on), within `range` of `pos`, not in
 * `skip[nskip]`: its ref, and where it is. 0 = none. */
int osk_quest_scene_walker_coming(const OskQuestSys *qs, const u32 *quests, u32 n); /* a scene of theirs waits on an off-screen walker */
u32 osk_quest_alias_book_near(OskQuestSys *qs, const f32 pos[3], f32 range, const u32 *skip, u32 nskip, f32 out_pos[3]);
u32 osk_quest_ref_kind(const OskQuestSys *qs, u32 ref);     /* record type of its base (OSK_FOURCC('A','C','T','I'), ...), 0 unknown */
u32 osk_quest_dynamic_actors_near(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell, f32 range, u32 *out, u32 cap);
/* What else scripts and quests have put into the world: made there (PlaceAtMe, aliases that create their thing) or moved there
 * from a cell that is not loaded now. In this space, near, not disabled, deleted or in somebody's bag. */
typedef struct OskQuestThing { u32 ref, base; f32 pos[3], rot[3], scale; u32 hung; } OskQuestThing; /* hung: what it hangs on (osk_quest_ref_hung), there it stays */
u32 osk_quest_dynamic_things(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell, f32 range, u32 *at, OskQuestThing *out, u32 cap); /* at: a sixteenth of the table a call, from there on (NULL: all of it) */
int osk_quest_dynamic_thing(const OskQuestSys *qs, u32 ref, u32 world, u32 cell, OskQuestThing *out); /* one of them now, 0 = no longer */
void osk_quest_spell_cast(OskQuestSys *qs, u32 caster, u32 spell);
void osk_quest_magic_script_cast(OskQuestSys *qs, u32 ref, u32 spell); /* tests: as Spell.Cast(ref) */
void osk_quest_object_equipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref, int is_shout);
/* T-QUEST6: `actor` equips / reads an item it carries (a book from the inventory, the Elder Scroll at the Time-Wound):
 * OnObjectEquipped on the actor, OnEquipped(actor) + OnRead on the item's reference (found by base when ref = 0).
 * Returns that reference, 0 when only the actor heard it. */
u32 osk_quest_item_equipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref);
/* Words of power (Game.TeachWord / Game.UnlockWord): OSK_QWORD_* bits of WOOP `word`. Saved with the quest state. */
enum { OSK_QWORD_LEARNED = 1u, OSK_QWORD_UNLOCKED = 2u };
u32 osk_quest_word_state(OskQuestSys *qs, u32 word);
void osk_quest_set_word_state(OskQuestSys *qs, u32 word, u32 bits);
/* AddSpell / AddShout state of `actor` (1 known). */
int osk_quest_has_spell(OskQuestSys *qs, u32 actor, u32 spell_or_shout);
/* 1 = the player has it. give: they have it now, and the quest stages it sets (PRKE quest entries: Investor's shops,
 * Persuasion's easier lines, Master Trader's gold, Golden Touch, Treasure Hunter) are set unless they are done. */
int osk_quest_player_perk(OskQuestSys *qs, u32 perk, int give);
/* The player picked an activate choice a perk offers on `target` ("Harvest Blood"): its script fragment runs. 0 = it has none. */
u32 osk_quest_perk_choice(OskQuestSys *qs, u32 perk, u32 fragment, u32 target);
/* The perks an actor has: PRKR of its NPC_ (of whoever a levelled list drew) and what scripts gave or took. Returns how many.
 * The revision changes when anybody gained or lost one. perk_gone: the player's skill was made legendary. set_perk: anybody's. */
u32 osk_quest_actor_perks(OskQuestSys *qs, u32 actor, u32 *out, u32 cap);
u32 osk_quest_perk_revision(void);
void osk_quest_player_perk_gone(OskQuestSys *qs, u32 perk);
int osk_quest_set_perk(OskQuestSys *qs, u32 actor, u32 perk, int on);
void osk_quest_add_spell(OskQuestSys *qs, u32 actor, u32 spell_or_shout, int add);
/* ... the app gave the player an ability or took it (a cure, the race, a perk): the scripts of its effects start or end. */
void osk_quest_player_ability_changed(OskQuestSys *qs, u32 spell, int added);
void osk_quest_equip(OskQuestSys *qs, u32 actor, u32 item, int on); /* Actor.EquipItem, UnequipItem */
u32 osk_quest_equipped_shout(OskQuestSys *qs, u32 actor);
/* T-CHARS4: same with the NPC_ the actor actually is (a levelled creature's pick; 0 = the ref's base). */
int osk_quest_actor_hostile_as(OskQuestSys *qs, u32 actor, u32 npc);
/* From how far off it attacks the player: `sight` where it attacks whom it sees, less for one that only minds who comes
 * near (its aggro radius; `sight` too with a records.osk older than format 7), 0 = it does not. */
f32 osk_quest_actor_aggro_range(OskQuestSys *qs, u32 actor, u32 npc, f32 sight);
/* 1: it only minds who comes near, and `rings` is how near (osk/records.h OskRecAggro; the last two its one radius with older
 * records); 0: it attacks on sight, or not at all. */
/* How near the player may come before it runs from him: deer, hares, foxes ... (an aggro radius, but no courage). 0 = it does not. */
f32 osk_quest_actor_shies(OskQuestSys *qs, u32 actor, u32 npc);
struct OskRecAggro;
int osk_quest_actor_rings(OskQuestSys *qs, u32 actor, u32 npc, struct OskRecAggro *rings);
/* All three at once: its range, *rings (all 0 = none), *shies. */
f32 osk_quest_actor_aggro(OskQuestSys *qs, u32 actor, u32 npc, f32 sight, struct OskRecAggro *rings, f32 *shies);
int osk_quest_ref_is_actor(const OskQuestSys *qs, u32 ref); /* an NPC (placed or made at run time), or the player */
int osk_quest_actor_hostile_by_nature(OskQuestSys *qs, u32 actor, u32 npc); /* factions, aggression: not the fight it is in */
/* `a` attacks `b` on sight: a script's StartCombat, or the aggression rule on the factions of the two (npc_a: as above). */
/* It (the player too) is in a fist fight: an alias of a running quest has it in a faction of "special combat"
 * (DGIntimidateFaction). Fists only, and nobody else's business: neither friends nor followers join in. */
int osk_quest_brawls(OskQuestSys *qs, u32 actor);
int osk_quest_actors_hostile(OskQuestSys *qs, u32 a, u32 npc_a, u32 b, u32 npc_b);
/* From how near `a`, one with an aggro radius, attacks `b`, whatever its aggression: anyone who is no friend of its own (a wolf a
 * horse, a deer, somebody on the road; a deer, a hare: it runs from him, osk_quest_confidence). 0 = it does not. */
f32 osk_quest_actors_near(OskQuestSys *qs, u32 a, u32 npc_a, u32 b, u32 npc_b);
int osk_quest_confidence(OskQuestSys *qs, u32 actor, u32 npc); /* 0 cowardly .. 4 foolhardy */
/* `actor` obeys `commander` (0x14 = the player; 0 = nobody any more): conjured, raised or commanded. It is never hostile
 * to the one it obeys or to anybody on that side, and fights and is fought as that one is: every hostility question above
 * answers so (SetPlayerTeammate followers count to the player's side too, until a script sets them on the player). Saved
 * with the quests. osk_quest_release_commanded: everybody `commander` commands goes free; returns how many. */
void osk_quest_set_commander(OskQuestSys *qs, u32 actor, u32 commander);
/* Somebody's spell conjured `ref`, a `base` (0: it is gone). Its place comes from the game (hooks.actor_pos); trigger volumes
 * see it come and go like anyone (Faralda's test, MG01 21: an atronach before the gate). */
void osk_quest_conjured(OskQuestSys *qs, u32 ref, u32 base);
u32 osk_quest_commander(const OskQuestSys *qs, u32 actor);
int osk_quest_is_teammate(const OskQuestSys *qs, u32 actor); /* SetPlayerTeammate */
void osk_quest_set_teammate(OskQuestSys *qs, u32 actor, int on, int favors);
void osk_quest_set_faction_rank(OskQuestSys *qs, u32 actor, u32 faction, s32 rank); /* AddToFaction, SetFactionRank; -1: out of it */
int osk_quest_takes_orders(const OskQuestSys *qs, u32 actor); /* ... of one who does favours (its second argument) */
int osk_quest_player_rank(OskQuestSys *qs, u32 actor);        /* relationship rank with the player, -4 archnemesis .. 4 lover */
int osk_quest_reaction(OskQuestSys *qs, u32 a, u32 b);        /* of their factions: 0 neutral 1 enemy 2 ally 3 friend */
u32 osk_quest_release_commanded(OskQuestSys *qs, u32 commander); /* (but for the raised dead) */
/* What is left of `actor`, a pile of `base` where it lies (one, however often it is asked for). It goes when he lives again. */
u32 osk_quest_make_ashes(OskQuestSys *qs, u32 actor, u32 base, const f32 pos[3], f32 heading);
u32 osk_quest_ashes_of(const OskQuestSys *qs, u32 actor); /* the pile (its base is an ACTI), 0: none */
const char *osk_quest_use_verb(const OskQuestSys *qs, u32 ref); /* an activator's own word for using it ("Search"), or "" */
u32 osk_quest_raised(const OskQuestSys *qs, u32 *ref, u32 cap); /* the dead that a spell of the player's has up again (OSK_QAS_RAISED) */
/* What somebody who fights `target` is told to do meanwhile (combat override packages): NULL fight as ever. Asked every frame of the
 * fight; it is looked at anew four times a second. */
enum { OSK_QFO_NONE, OSK_QFO_HOLDS /* fights, but only within `radius` of `pos` */, OSK_QFO_INSTEAD /* does its package and does not fight */ };
typedef struct OskQuestFightOrder { u8 kind, back /* the game's: on its way back there */, pad[2]; u32 package; f32 pos[3], radius; } OskQuestFightOrder;
OskQuestFightOrder *osk_quest_fight_order(OskQuestSys *qs, u32 ref, u32 target);
/* Whom a script (or a fight) has `actor` in combat with, 0 nobody. */
u32 osk_quest_combat_target(OskQuestSys *qs, u32 actor);
/* ... the player, and it was a script that set it on them (StartCombat): such a fight does not end by itself. */
int osk_quest_combat_sent(OskQuestSys *qs, u32 actor);
/* Those who fight the player but were not sent, do not go for them by nature and are in no brawl, also who is far off and has no
 * body in the game: up to `cap` of them into `out`. Their fights are the caller's to end (osk_quest_actor_combat_state). */
u32 osk_quest_combat_provoked(OskQuestSys *qs, u32 *out, u32 cap);
/* One of those who fight the player just now, 0 nobody: he is in combat as long as anybody is with him (every frame). */
void osk_quest_player_fights(OskQuestSys *qs, u32 whom);
/* What it is doing has the Ignore Combat flag: it fights nobody meanwhile (Alduin on his rounds over Helgen's keep). */
int osk_quest_ignores_combat(OskQuestSys *qs, u32 actor);
/* 1 when Actor.SetRestrained(true) or Actor.EnableAI(false) holds the actor still. */
int osk_quest_actor_restrained(const OskQuestSys *qs, u32 actor);
/* Actor.SetOutfit override (sleep_outfit = 0 default / 1 sleep); 0 = none / record default. */
u32 osk_quest_actor_outfit(const OskQuestSys *qs, u32 actor, int sleep_outfit);
/* A script stopped its fight (a fight that ended by itself does not count), and it has begun no other since. */
int osk_quest_combat_stopped(OskQuestSys *qs, u32 actor);
/* What `actor` has at the player's level, and in its encounter zone (quest_level.c): the levelled list's entry for it, with
 * its health, magicka, stamina and skills. npc: what it looks like, as above. Ask when it is met: from then on its zone keeps
 * the level. 0 = no record. */
typedef struct OskQuestActorStats {
    u32 npc;                        /* the NPC_ they come from */
    s32 level;
    f32 health, magicka, stamina;
    u8 skill[18];                   /* OSK_AV_FIRST_SKILL + i */
    u8 pad[2];
} OskQuestActorStats;
int osk_quest_actor_stats(OskQuestSys *qs, u32 actor, u32 npc, OskQuestActorStats *out);
/* Who it is at that level: the entry of its levelled list, and the NPC_ each part of it comes from (its own record's, where
 * that does not take the part from the list). met = it is there now: it stays that one, and its zone keeps the level, until
 * its cell resets; a dead body for good. 0 = not known.
 * osk_quest_people_follow(1): the game shows them so (a records pak with 'BODY'). Scripts, conditions, factions and stats
 * then ask that entry too; without it, the one the converter drew once. */
typedef struct OskQuestPerson {
    u32 base, entry;                /* entry 0: nobody chose */
    u32 traits, stats, ai, inventory, named, spells;
    s32 level;                      /* for its levelled items */
} OskQuestPerson;
int osk_quest_person(OskQuestSys *qs, u32 actor, u32 npc, int met, OskQuestPerson *out);
void osk_quest_people_follow(OskQuestSys *qs, int on);
/* Whom the levelled lists give differs from game to game: drawn at a new game (osk_quest_sys_start_game), kept in its saves. */
void osk_quest_people_seed(OskQuestSys *qs);
/* T-CHARS4: an animation event the engine raised on `sender` (dragon "DragonLandEffect", "DragonTakeoffEffect"...):
 * OnAnimationEvent to every script that registered for it (RegisterForAnimationEvent). Returns receivers reached. */
/* An animation the game played on a prop (OSK_QDO_ANIM / _ANIM_WAIT) is over: sends `event` (may be NULL), what the caller
 * of PlayAnimationAndWait waits for, and what scripts listen for on it as real OnAnimationEvents. Returns the receivers. */
u32 osk_quest_prop_anim_end(OskQuestSys *qs, u32 ref, const char *event);
u32 osk_quest_anim_event(OskQuestSys *qs, u32 sender, const char *name);
/* What a script set a variable of its behaviour graph to (SetAnimationVariableFloat), 0 = nothing yet. */
f32 osk_quest_graph_variable(OskQuestSys *qs, u32 ref, const char *name);
/* An event that comes of fighting: it is sent as the animation gets there (osk_quest_anim_event), and never made up. */
int osk_quest_anim_of_fight(const char *name);
int osk_quest_hushed(const OskQuestSys *qs); /* a script gives or takes something right now, and does it silently (abSilent) */
typedef struct OskQuestAiStats {
    u32 tracked, tracked_peak, packages_started, packages_completed, package_changes, fragments_run;
    u32 evals, cond_evals, moves_logical, moves_live, door_hops;
    u32 trig_enter, trig_leave, trig_checks;
    u32 force_greets, hits;
    u32 anim_regs, anim_events_emulated, anim_evicted;
    u32 activations, mounts;
    u32 update_us_max, update_us_last;
    u32 scene_pkg_blocking, scene_pkg_done;
    u32 load_events, unload_events;   /* OnLoad/OnCellLoad/OnCellAttach (and Unload/Detach) sent to scripted aliases */
    u32 cell_load_refs;               /* T-QUEST2: scripted refs of an entered interior sent OnCellLoad / OnLoad */
    u32 path_queries;                 /* T-QUEST2: OskQuestWorldFns.path calls for logical walks */
    /* T-QSPIKE: periodic passes (HOST/Vita wall time per call) */
    u32 trig_runs, trig_us_max;       /* trigger volume pass */
    u64 trig_us_sum;
    u32 scan_runs, scan_us_max;       /* alias/actor scan + alias load scan */
    u64 scan_us_sum;
    u32 engages;
    u32 magic_events; /* T-QUEST5: OnMagicEffectApply / OnSpellCast / OnObjectEquipped sent */
    u32 summons;      /* T-QUEST6: actors conjured by package casts (osk_quest_actor_cast) */                      /* T-QUEST5: logical hostile actors that entered combat with the player */
} OskQuestAiStats;
void osk_quest_ai_stats(const OskQuestSys *qs, OskQuestAiStats *out);

/* ---- persistence: quest state + globals + ref/value stores + the VM blob (osk_script_save) ---- */
u32 osk_quest_save(OskQuestSys *qs, void *out, u32 cap);         /* bytes written, 0 if too small */
OskResult osk_quest_load(OskQuestSys *qs, const void *data, u32 size);
/* After osk_quest_load, once everything else of the save is back: the quests of DLCs the save was made without. */
u32 osk_quest_start_new_plugins(OskQuestSys *qs);
/* Would osk_quest_load take it? Reads all of it and changes nothing (UNSUPPORTED: a newer build's). */
OskResult osk_quest_save_check(const void *data, u32 size);
/* Another module's state saved inside the quest blob (version 2+): `save` writes at most cap bytes and returns the
 * count; `load` gets them back (it is not called for older saves: reset that state before osk_quest_load).
 * The dialogue system uses it for its heard / said-lately memory (osk_dialogue_save / osk_dialogue_load). */
void osk_quest_set_save_extra(OskQuestSys *qs, u32 (*save)(void *user, void *out, u32 cap),
                              void (*load)(void *user, const void *data, u32 size), void *user);

/* ---- app singleton (quest_app.c) ---- */
typedef struct OskQuestAppConfig {
    const char *data_root;     /* directory with records.osk + scripts.osk */
    u32 world_form_id;
    u32 detail_radius;
    u32 vm_mem_kb;             /* default 4096 */
    u32 new_game_quest;        /* 0 = none */
    int start_game_quests;     /* 1: start start-game-enabled quests at init */
    int assume_loaded;         /* replays without a world: Is3DLoaded always true */
    int instant_scenes;        /* default 0 since Q2 (timed scenes); 1 = Q1 instant scenes */
    f32 scene_phase_timeout;   /* default 20 s (see OskQuestConfig) */
    f32 timescale;
    u32 start_slice_us;        /* T-QSPIKE: OskQuestConfig.start_slice_us (default 400; 0 = synchronous starts) */
    u32 class_budget_kb;       /* script class payloads kept in RAM before unused ones are released (default 2048; 0 = all) */
} OskQuestAppConfig;
void osk_quest_app_default_config(OskQuestAppConfig *cfg);
OskResult osk_quest_init(const OskQuestAppConfig *cfg);
struct OskPakAhead;
u32 osk_quest_app_ahead(struct OskPakAhead *out, u32 cap); /* what osk_quest_init will read, for osk_pak_ahead_start (asset/pak.h); returns the count */
/* Per frame: player position + world, scripts run for at most budget_us (app: 1500). Uses the world/cell given to
 * osk_quest_set_player_space (default: cfg.world_form_id, exterior). */
void osk_quest_update(f32 dt, const f32 player_pos[3], u32 budget_us);
/* Q3: the player's worldspace (0 in interiors) and interior cell (0 outside) for the following updates. */
void osk_quest_set_player_space(u32 world, u32 interior_cell);
const char *osk_quest_hud_text(void); /* one line ("" when nothing to show) */
OskQuestSys *osk_quest_app_sys(void);
/* The charge an enchanted weapon or staff holds when full (WEAP EAMT, read once with the init): 0 it has none (bound weapons), ~0 unknown. */
u32 osk_quest_app_enchant_amount(u32 form);
/* A records.osk table payload by fourcc (NULL when absent or the quest system is off). */
const void *osk_quest_app_table(u32 fourcc);
OskScriptVM *osk_quest_app_vm(void);
/* T-P4: Papyrus class loads: streamed requests, synchronous reads (init / save flush / load), synchronous reads after
 * init (0 in play: route + host test counter). */
void osk_quest_class_load_stats(u32 *requests, u32 *sync_loads, u32 *sync_after_init);
void osk_quest_shutdown(void);
void osk_quest_app_forget(void); /* after it, before the paks are unmounted: frees the tables and classes kept over a New Game */

#ifdef __cplusplus
}
#endif

#endif
