/* engine/actor: living NPCs (Agent F3; AI packages, schedules, locomotion, attachments: Agent F4). Spawns actors placed by ACHR records in the loaded exterior cells,
 * binds skeleton (anims.osk OSKS) + skinned meshes (actors*.osk, OSK_VF_SKINNED), animates idle/walk with
 * engine/anim, runs a minimal behaviour (idle, wander on collision ground, face the player) and emits skinned
 * OskDrawItems (.bones = per-submesh palette in frame memory).
 *
 * Data (see shared/include/osk/actors.h): records.osk tables 'ACHR', 'NPCA', 'ACTC'(world). Everything the
 * runtime needs to pick meshes is resolved offline into 'NPCA'.
 *
 * Frame usage (main thread):
 *     osk_actors_update(&view, player_feet, collision, dt);   // spawn/despawn, behaviour, animation (jobs)
 *     osk_actors_build_draws(&view, &draws);                  // append skinned draw items
 * Animation + palette work is split into jobs (core/jobs.h); with no job workers it runs inline.
 * Memory: fixed pool allocated at init (OSK_MEM_ACTORS); per-frame palettes/world matrices from the frame
 * allocator; no heap traffic in the frame loop.
 *
 * F4 additions:
 *  - AI packages ('PACK'/'ASCH'/'ADOR', osk/packages.h, logic in actor/schedule.h): every scheduled actor has a low
 *    simulation state (location + position by schedule) that survives unloading; the loaded pool (24, max 64) is
 *    unchanged. Loaded actors walk to their package location, and leave through door links (or vanish when out of
 *    view) when the package is in another cell; unloaded actors appear at their package location, never in view.
 *  - Location: follows engine/world (osk_world_mode / osk_world_current_form) every update; interiors spawn the cell's
 *    actors (ACTC world 0) plus scheduled actors whose package is there. osk_actors_set_location() overrides (tests).
 *  - Game time: OskFrameView.time_of_day (engine/env fills it) unless osk_actors_set_game_time() was called.
 *  - Locomotion: idle / walk / run blended by speed (root-motion speeds of the clips), turning in place with turn
 *    clips, creature sets (dog, deer/elk, horse, cow, goat, chicken, hare, mudcrab, troll, wolf, draugr).
 *  - Anim events (footsteps) of locomotion clips through osk_actors_set_event_callback().
 *  - Rigid attachments ('ATTA' weapons, NPCA shields): static meshes drawn with actor_world * model[bone]. */
#ifndef OSK_ACTOR_H
#define OSK_ACTOR_H

#include <osk/actors.h>

#include "anim/anim.h"
#include "anim/shadow_rig.h"
#include "common/draw.h"

#ifdef __cplusplus
extern "C" {
#endif

struct OskCollisionWorld;

typedef struct OskActorConfig {
    const char *data_root;   /* directory with records.osk, anims.osk, actors.osk, actors_npc.osk ("" = cwd) */
    u32 world_form_id;       /* exterior worldspace (0x3C Tamriel) */
    u32 max_actors;          /* pool size (default 24, max 64) */
    f32 spawn_radius;        /* spawn when closer than this to the camera (default 6000) */
    f32 despawn_radius;      /* despawn beyond (default 7000) */
    f32 lod_dist[3];         /* animation update every 1/2/4 frames below these distances, else every 8 (1024/2048/4096) */
    f32 face_player_radius;  /* turn towards the player when closer (default 300) */
    f32 wander_radius;       /* max distance from the placement (default 384) */
    u32 jobs_per_update;     /* animation job batches (default 4; 0 = run on the calling thread) */
    int mount_paks;          /* 1 (default): mount records/anims/actors paks from data_root */
    u32 sim_per_frame;       /* low-simulation actors re-evaluated per update (default 24; all on a time jump) */
    f32 event_radius;        /* anim events (footsteps) are dispatched for actors closer than this (default 2048) */
    int start_day_of_week;   /* day of week of GameDaysPassed 0 (0 Sundas..6 Loredas; default 0, unverified) */
    int run_conditional_packages; /* -1 (default): packages with conditions run once a condition callback evaluates them
                                     (osk_actors_set_cond_fn), else they are skipped; 0: always skipped; 1: always run
                                     (evaluated when a callback is set, else unconditionally) */
    int eager_sets;          /* T-CHARS4: 1 = load every creature animation set at init (tests); 0 (default): on demand */
    int sched_travel_time;   /* issue #10: 1 (default): unloaded actors take walking time between package locations
                                (actor/schedule.h OSK_SCHED_TRAVEL_TIME); 0: they appear there at once (v1) */
} OskActorConfig;

/* Issue #10: AI package conditions and destinations from the quest system (app: engine/quest
 * osk_quest_package_conditions / osk_quest_package_target). cond: 1 true, 0 false, -1 unknown (skipped). target: where a
 * package whose location is a quest alias or lives in its procedure tree (Travel / Patrol / Carry) sends the actor:
 * 1 and world (exterior, cell 0) or cell (interior, world 0) + pos. Either may be NULL. Process-wide; may be called
 * before init. */
typedef int (*OskActorPackCondFn)(void *user, u32 pack_form, u32 actor_ref);
typedef int (*OskActorPackTargetFn)(void *user, u32 pack_form, u32 actor_ref, u32 *world, u32 *cell, f32 pos[3]);
void osk_actors_set_cond_fn(OskActorPackCondFn fn, void *user);
void osk_actors_set_pack_target_fn(OskActorPackTargetFn fn, void *user);
/* Where a reference is by now, when that is not where the game's files have it (osk_quest_ref_gone_to): 1 and the place. */
typedef int (*OskActorRefMovedFn)(void *user, u32 ref, u32 *world, u32 *cell, f32 pos[3]);
void osk_actors_set_ref_moved_fn(OskActorRefMovedFn fn, void *user);
/* 1 = a running quest has a package for him: his own day does not take him away from where he is, near or far. */
void osk_actors_set_busy_fn(int (*fn)(void *user, u32 ref), void *user);
/* What a package lets its people do about the place it has them in, OSK_AMAY_* (as OSK_QMAY_* of engine/quest). */
enum { OSK_AMAY_EAT = 1, OSK_AMAY_SLEEP = 2, OSK_AMAY_TALK = 4, OSK_AMAY_MARKERS = 8, OSK_AMAY_SIT = 16, OSK_AMAY_WANDER = 32, OSK_AMAY_SPECIAL = 64, OSK_AMAY_ALL = 127 };
typedef u32 (*OskActorPackMayFn)(void *user, u32 pack_form);
void osk_actors_set_pack_may_fn(OskActorPackMayFn fn, void *user);
/* The next marker of a patrol (osk_quest_package_round). */
typedef int (*OskActorRoundFn)(void *user, u32 pack_form, u32 actor_ref, u32 *node, u32 *world, u32 *cell, f32 pos[4], f32 *stay);
void osk_actors_set_round_fn(OskActorRoundFn fn, void *user);

/* T-ACTLOD: far actors (projected height under px) skip eye and translucent submeshes (eyes, lashes, blended hair
 * layers): HARDWARE m3_matrix3 actors cost 43 us per draw (3.4 ms for 79 draws at approach_peak). 0 = off. */
void osk_actors_set_detail_px(f32 px);

/* T-NEON2 (default OFF, actor_far_cull.txt / OSK_ACTOR_FAR_CULL): cull distant non-combat, non-dialogue, non-dragon
 * actors whose projected height is below px (with a smooth 1.0..1.25x shrink band above px). 0 = off. */
void osk_actors_set_far_cull_px(f32 px);
void osk_actors_set_spawn_radius(f32 units); /* OskActorConfig.spawn_radius from now on */

/* T-NEON2 (occ_neon): optional world-space AABB occlusion callback (returns 1 = hidden behind occluders). */
typedef int (*OskActorOccTestFn)(const f32 mn[3], const f32 mx[3]);
void osk_actors_set_occ_test(OskActorOccTestFn fn);

/* Interior room/portal visibility callback (returns 1 = visible, 0 = strictly in culled rooms). */
typedef int (*OskActorRoomTestFn)(const f32 pos[3], f32 radius);
void osk_actors_set_room_test(OskActorRoomTestFn fn);

typedef struct OskActorStats {
    u32 placements_world;    /* ACHR rows indexed for the world */
    u32 active;              /* spawned actors */
    u32 visible;
    u32 animated;            /* actors whose pose was evaluated this frame */
    u32 skipped_lod;         /* visible actors that reused last pose (distance rate) */
    u32 skipped_offscreen;
    u32 meshes_resident, meshes_pending;
    u32 meshes_failed;       /* missing or not skinned (shields/weapons are static NIFs: not drawn yet) */
    u32 draws;               /* skinned draw items emitted last build */
    u32 detail_skipped;      /* T-ACTLOD: eye / translucent sub-draws of far actors not emitted last build */
    u32 far_culled;          /* T-NEON2 (actor_far_cull): tiny distant actors culled last build */
    u32 occ_culled;          /* T-NEON2 (occ_neon): actors occluded behind walls/terrain last build */
    u32 palette_bones;       /* palette matrices written this frame */
    u32 skin_cache_used;
    u32 spawn_rejected_no_skeleton; /* placements whose skeleton has no OSKS/clips in anims.osk */
    u32 sched_actors;        /* actors with a schedule ('ASCH'), low simulation states */
    u32 sched_loaded;        /* of those, currently in the pool */
    u32 sched_transitions;   /* location changes (door hops / teleports) since init */
    u32 attachments;         /* rigid attachment draws last build */
    u32 events;              /* anim events dispatched last update */
    u32 location_world, location_cell; /* current location (world for exteriors, cell for interiors) */
    u32 sim_us;              /* low simulation time last update */
    u32 update_us;           /* osk_actors_update wall time (HOST or target) */
    u32 anim_us;             /* sum of job times (pose + matrices + palettes) */
    u32 anim_wall_us;        /* from their start to the end of the last */
    u32 limp;                /* bodies the physics moved this frame */
    f32 anim_ns_per_actor;   /* anim_us / animated, smoothed */
    u32 build_us;
    /* F5: navigation + furniture */
    u32 nav_requests, nav_paths, nav_failed; /* path tickets since init */
    u32 nav_us;              /* osk_nav_update (cell streaming + budgeted A*) last update */
    u32 path_following;      /* actors walking a navmesh path this update */
    u32 quest_directed;      /* T-QUEST: walks started by quest package directives (osk_actors_set_directive) */
    u32 snaps_hidden, snaps_visible; /* T-QUEST2: travel goals reached by teleport, unseen / while visible (no walk) */
    u32 furn_picks, furn_entered; /* furniture markers reserved / entered since init */
    u32 furn_in_use;         /* actors sitting / sleeping / working this update */
    /* A1 */
    u32 furn_clip_sets;      /* furniture uses (enter/loop/exit triples) currently loaded, both human sets */
    u32 furn_clip_bytes;     /* their clip memory */
    u32 mem_bytes;           /* everything tracked under OSK_MEM_ACTORS by this module now */
    u32 armor_map;           /* ARMA -> ARMO armour entries (osk_actors_armor) */
    u32 talking;             /* ref in dialogue (0 none) */
    /* ground contact audit (every 30 frames, standing actors with collision): feet vs the highest walkable surface
     * found by a down ray from 40 units above the feet (terrain + statics) */
    u32 ground_checked;
    u32 ground_sunk;         /* feet > 2 units below the surface */
    u32 ground_floating;     /* feet > 4 units above the surface (and < 40) */
    f32 ground_sunk_max, ground_float_max;
    /* T-CHARS3 */
    u32 sun_rays;            /* sun-visibility collision rays since init */
    u32 sun_shaded;          /* visible exterior actors drawn with less than full sun last build */
    u32 head_tracking;       /* actors whose head / neck turned towards a look-at target last update */
    u32 scene_looks;         /* of those, looking where their scene action says (SCEN headtrack target) */
    /* T-CHARS4: creature / beast animation sets (osk/anim_sets.h); creature sets load on demand */
    u32 sets_on_demand;      /* on-demand sets resident now */
    u32 sets_on_demand_kb;   /* their skeleton + clip memory */
    u32 set_loads, set_unloads; /* on-demand loads started / sets dropped since init */
    u32 dragon_breaths, dragon_landings; /* T-CHARS4 dragon fight events since init */
    u32 dragon_rends;        /* T-QUEST6: airborne dragons forced down by Dragonrend */
    u32 foot_ik;             /* FootIK: actors whose feet were planted this update (<= 6) */
    u32 blocks, casts, heals, retreats, killmoves; /* NPC combat AI decisions since init */
    u32 dragon_crashes, dragon_perches, dragon_wings, dragon_tails;
    u32 swimming;            /* actors that swim this update */
    u32 separated;           /* pairs of actors found in each other's space (and pushed apart) this update */
} OskActorStats;

void osk_actors_default_config(OskActorConfig *cfg);
/* Load-time: mounts paks (optional), reads the actor tables and the animation sets synchronously. Returns OSK_OK
 * even when data is missing (the module then stays empty and logs once). */
OskResult osk_actors_init(const OskActorConfig *cfg);
void osk_actors_shutdown(void);
/* view: this frame's camera (frustum + position). player: feet position (NULL = camera). col: may be NULL
 * (actors then keep their placement height and do not wander). */
/* Where everything solid is there for 3500 units about (NULL: not yet, statics stream in after the terrain; indoors the
 * whole place): people then stand on what is there and not on what the navmesh spans, and who is in the air falls. */
void osk_actors_set_solid(const f32 *about);
void osk_actors_update(const OskFrameView *view, const f32 player[3], const struct OskCollisionWorld *col, f32 dt);
/* Appends skinned draw items (pass/material from the residency manager). Returns items added. */
/* The capsules of the bodies in the sun the last build drew, the nearest dozen people's, for the shadows they throw
 * (none until osk_actors_set_shadows(1)). */
#define OSK_ACTOR_SHADOWS 96u
void osk_actors_set_shadows(int on);
const OskShadowCap *osk_actors_shadows(u32 *n);
u32 osk_actors_build_draws(const OskFrameView *view, OskDrawList *out);
/* Frustum-independent shadow casters for active nearby actors (even behind camera). */
void osk_actors_set_shadow_want(int want); /* 0 = skip offscreen shadow-only palettes on non-shadow frames (default 1) */
u32 osk_actors_build_shadow_casters(const OskFrameView *view, f32 radius, OskDrawList *out);
const OskActorStats *osk_actors_stats(void);
void osk_actors_gaits(u32 *walk, u32 *run); /* people on foot outside a fight: how many of them walk, and run */
/* T-CHARS3: per-actor sun visibility (collision rays towards the sun, exteriors; OskDrawItem.sun_shade). Default on;
 * 0 = every actor fully sunlit (the pre-T-CHARS3 look, A/B). */
void osk_actors_set_sun_probe(int on);
/* FootIK (default on): the 6 nearest visible standing humanoids within 700 units plant their feet on slopes and stairs
 * (two foot rays each, pelvis lowered to the lower foot, the other leg bent, feet pitched with the ground). */
void osk_actors_set_foot_ik(int on);
/* T-CHARS3 head tracking. A scene line started (dialogue drain): the speaker addresses the nearest actor / the player
 * (player may be NULL) and actors around look at it for `seconds`. Script overrides (Papyrus Actor.SetHeadTracking /
 * SetLookAt / ClearLookAt) are kept per ref, also for actors not loaded: target 0 clears, 0x14 = the player, pos = where
 * a non-actor target stands (NULL: actor targets only). */
void osk_actors_note_speech(u32 speaker, f32 seconds, const f32 player[3]);
void osk_actors_set_head_tracking(u32 ref, int on);
void osk_actors_set_look_at(u32 ref, u32 target, const f32 pos[3]);
/* Scene headtracking for this frame (replaces the last set): actor[i] looks at target[i] (OSK player ref 0x14 = the
 * player); face[i] turns an idle actor's body too. Scene targets win over the look heuristics, not over scripts. */
void osk_actors_set_scene_looks(const u32 *actor, const u32 *target, const u8 *face, u32 n);

/* Game clock for schedules (hours 0..24, GameDaysPassed). Once called, OskFrameView.time_of_day is ignored. */
u32 osk_actors_arriving(void); /* people still waiting for the clips of the seat they are to be found in, the dead nearby still being laid out */
void osk_actors_set_curtain(int down); /* a loading screen: nobody sees the frames, the dead are laid out as fast as it goes */
void osk_actors_set_game_time(f32 hour, u32 day);
/* Current player level for ALVL leveled-enemy scaling (default 1: uses converter pick). */
void osk_actors_set_player_level(u32 level);
/* Cumulative in-game hours elapsed (GameDaysPassed * 24 + GameHour) for cell/actor respawn timers.
 * Non-unique dead actors respawn after 240.0 game hours (iHoursToRespawnCell), or 720.0 hours for cleared cells. */
void osk_actors_set_game_hours(f32 hours);
void osk_actors_forget_dead(u32 ref); /* alive again (its cell was reset); an unseen body goes, it spawns anew */
/* Mark a dead ref as unique (never respawns) and/or belonging to a cleared cell (720 h respawn instead of 240 h). */
/* Whether `actor` is in `faction`: nobody lies down in a bed that is somebody else's. NULL: any bed will do. */
typedef int (*OskActorMemberFn)(void *user, u32 actor, u32 faction);
void osk_actors_set_member_fn(OskActorMemberFn fn, void *user);
/* Who has that rule: hours after which somebody dead comes back, counted from when he was last about, 0 = never; `alive`
 * hears of it when he does. (Without it: everybody but the persistent, after 240 hours.) */
typedef f32 (*OskActorRespawnFn)(void *user, u32 ref);
typedef void (*OskActorAliveFn)(void *user, u32 ref);
void osk_actors_set_respawn_fn(OskActorRespawnFn hours, OskActorAliveFn alive, void *user);
void osk_actors_set_dead_respawn_flags(u32 ref_id, int is_unique, int is_cleared);
/* Forces the current location (world != 0: exterior worldspace; else interior cell). Once called, engine/world is
 * no longer polled. Changing location despawns every loaded actor (their schedule state is kept). */
void osk_actors_set_location(u32 world_form_id, u32 interior_cell);

/* Anim events of loaded actors' clips (footsteps: "FootLeft", "FootRight"; "SoundPlay.<SNDR>", "weaponSwing"), and
 * "weaponDraw" / "weaponSheathe" as weapons come out and go back; main thread, during osk_actors_update. pos = actor feet. */
typedef void (*OskActorEventFn)(void *user, u32 ref_id, const char *event, const f32 pos[3]);
void osk_actors_set_event_callback(OskActorEventFn fn, void *user);

/* Debug / tests: actor i (0..max_actors-1) state. Returns 0 when the slot is free. model points at the actor's
 * model-space bone matrices (3x4, bone_count of its skeleton). */
typedef struct OskActorInfo {
    u32 ref_id, npc_id;
    f32 pos[3], heading, scale;
    u32 mode;                /* 0 idle, 1 walk, 2 face player, 3 travel, 4 turn in place */
    u32 bone_count, mesh_count, meshes_ready, meshes_failed;
    const f32 *model;
    u32 package;             /* active PACK form id (0 none) */
    f32 speed;               /* current ground speed, units/s */
    f32 walk_w, run_w, turn_w;
    u32 attach_count;
    u32 props;             /* AnimObjects in hand now (anim/anim_props.h), loaded */
    u32 furn_state;          /* F5: 0 none, 1 walking to, 2 aligning, 3 entering, 4 using, 5 leaving */
    u32 furn_kind;           /* OSK_FURN_* of the reserved furniture */
    u32 furn_ref;            /* its REFR form id */
    u32 path_points;         /* navmesh waypoints of the current move */
    u8 combat;               /* G1: 0 none, 1 stagger, 2 dead, 3 attacking, 4 chasing */
    u8 dead;                 /* G1: killed (death clip, stays on the ground) */
    u8 sun_hits;             /* T-CHARS3: blocked sun rays of the last probe (0..2) */
    u8 drawn;                /* in sight, near enough and not behind a wall: only such a one is posed every time */
    f32 sun_vis;             /* T-CHARS3: eased sun visibility 0..1 (1 = sunlit; interiors 1) */
    f32 look_yaw, look_pitch, look_w; /* T-CHARS3: current head-tracking angles (rad, body-relative) and weight */
    u32 look_target;         /* T-CHARS3: head-tracking target ref (0x14 = player, 0 = none / a point) */
    const char *skeleton;    /* T-CHARS4: animation set skeleton (.hkx path, osk/anim_sets.h) */
    u32 skin_unmapped;       /* T-CHARS4: mesh bones of its ready skins not found in the skeleton (bound to the root) */
    f32 hover;               /* T-CHARS4: height kept above the ground (floating / swimming creatures) */
    u32 dragon_state;        /* T-CHARS4: dragon fight state: 0 none (ground idle / quest flight), 1 patrol (circling its
                                spawn point), 2 takeoff, 3 circling the target, 4 hover breath, 5 approach, 6 landing,
                                7 ground fight, 8 ground breath, 9 bite, 10 falling (killed in the air), 11 dead,
                                12 soul absorbed, 13 wing buffet, 14 tail slap, 15 crash landing (skid),
                                16 flying to a perch, 17 on a perch (rooftop / word wall) */
    /* who sends it where, for the pace log (host/pace.c) */
    u32 directed;            /* OskActorDirective.kind, 0 = its schedule */
    f32 goal[3];             /* the directive's goal, or where its schedule's walk goes */
    f32 hands;               /* between its hands in the last pose (units; -1 no pose): bound ones stay together */
    u32 clip;                /* a scripted clip plays: low half of its path key */
    u32 tied;                /* its hands are to be bound */
    u32 ragdoll;             /* 0 none, else RAG_* */
    u32 talking;
} OskActorInfo;
int osk_actors_debug_info(u32 i, OskActorInfo *out);
/* How far the pose it has now is from the one its skeleton was built in (0: a T-pose; a clip gives 0.2 and more), -1: no pose. sum:
 * changes with the pose. For the side-by-side check (host/facts.h), not for the frame. */
f32 osk_actors_pose_distance(u32 i, u32 *sum);

/* Schedule state of a scheduled actor (loaded or not). Returns 0 when ref has no schedule. */
typedef struct OskActorSimInfo {
    u32 world, cell;         /* location (world != 0: exterior) */
    f32 pos[3];
    u32 package;             /* active PACK form id (0 none) */
    u32 proc;                /* OSK_PROC_* of that package */
    int loaded;              /* in the pool */
} OskActorSimInfo;
int osk_actors_sim_info(u32 ref_id, OskActorSimInfo *out);

/* H3: NPC_ whose traits (race, sex, voice type) actor `ref_id` uses (LVLN picks and traits templates resolved
 * offline, NPCA.traits_npc), loaded or not. 0 when the actor tables do not know the ref. */
u32 osk_actors_traits_npc(u32 ref_id);
/* The base form (NPC_ / LVLN) an actor was placed with, loaded or not; 0 = the actor tables do not know the ref. */
u32 osk_actors_base(u32 ref_id);
/* The resolved look of an NPC_ ('NPCA' row: templates through levelled lists, its name in 'ASTR'), NULL = none. */
const OskRecNpcLook *osk_actors_npc_look(u32 npc);
/* What one of that look carries: the NPC_ its inventory comes from (through levelled lists; 0 = paks from before
 * 'NPCA' had it) and the weapon it fights with ('ATTA' WEAP, 0 = none). */
void osk_actors_npc_carries(u32 npc, u32 *inventory, u32 *weapon, u32 *shield);

/* People from levelled lists: the game says who each one is (the converter drew one for all that share a base: 'NPCA'), as it
 * comes into sight. traits: whose body and head ('BODY' row); worn / held: mesh entries as in 'NPCA' / 'ATTA'. */
#define OSK_ACTOR_WORN 24
#define OSK_ACTOR_HELD 3
typedef struct OskActorPerson {
    u32 npc;                 /* whom it goes by (OskActorState.npc_id) */
    u32 traits, covered, worn_n, held_n;
    u32 worn[OSK_ACTOR_WORN][4], held[OSK_ACTOR_HELD][4];
    u8 gifts;                /* it goes, or went, with the player: what it was given it wears */
} OskActorPerson;
/* npc: ACHR.npc. Returns 0 for one who is always the same: as the converter has it. */
typedef int (*OskActorPersonFn)(void *user, u32 ref, u32 npc, OskActorPerson *out);
void osk_actors_set_person_fn(OskActorPersonFn fn, void *user);
/* The 'BODY' row of an NPC_: race, sex, weight, the skin whole, the head. NULL = none (a records pak from before it). */
const OskRecNpcLook *osk_actors_body(u32 traits_npc);
int osk_actors_have_bodies(void);
/* What a loaded actor holds (its own, else its NPC_'s 'ATTA'): n entries of 4 words; NULL = nothing. */
const u32 *osk_actors_held(u32 ref_id, u32 npc, u32 *n);
/* The same as osk_actors_npc_carries for a loaded one that the game dressed: 0 = it did not. */
int osk_actors_person(u32 ref_id, const OskActorPerson **out);

/* ---- Combat hooks (Agent G1). Combat maths and state live in engine/combat; these only drive the actor's body:
 * reaction clips (stagger, death, attack: per-skeleton clip table in actor.c), chasing a target and the attack hit
 * event. Killed actors are remembered (512 refs, saved) and respawn dead. */
enum { OSK_ACTOR_CMD_NONE = 0, OSK_ACTOR_CMD_STAGGER = 1, OSK_ACTOR_CMD_DIE = 2, OSK_ACTOR_CMD_ATTACK = 3 };
/* Plays a reaction on a loaded actor (DIE is also remembered for unloaded refs). NONE clears combat. Returns 1 if the
 * actor is loaded and alive. */
int osk_actors_command(u32 ref_id, u32 cmd);
/* Hostile behaviour: run towards target (feet position, refreshed every frame by the caller) and attack within reach.
 * target NULL or reach <= 0 stops it. */
void osk_actors_set_combat_target(u32 ref_id, const f32 target[3], f32 reach);
#define OSK_ACTOR_REACH_FAR 600.f /* no blade goes farther (a dragon's side is 380 from its middle): more is an archer's */
/* After the above: the weapon is out and the target is faced (arrows are shot at it), but walking somewhere comes first. */
void osk_actors_combat_soft(u32 ref_id);
void osk_actors_combat_use(u32 ref_id); /* it strikes at what it is given without a fight: a guard at the dummy */
/* After the above, for one that warns the target off instead of attacking: it stops, faces it with its weapon out and does nothing
 * more; now: it threatens this moment, with its kind's animation if there is one. */
void osk_actors_threatens(u32 ref_id, int now);
/* One that is conjured steps out of its portal: 1 it does (its kind's clip, or it has none), 0 not there yet: ask again. */
int osk_actors_arrives(u32 ref_id);
void osk_actors_leaves(u32 ref_id); /* a conjured one goes: whoever asks finds it dead, it stands until it is gone */
int osk_actors_has_bow(u32 ref_id);
/* What it has to fight with at hand: a blade or a bow; 0 nothing, its fists, a part of its body, or it is changing now. */
enum { OSK_ACTOR_ARM_BLADE = 1, OSK_ACTOR_ARM_BOW };
int osk_actors_arm(u32 ref_id);
/* It puts its weapon away and takes up another of its own with what goes with that (rows as OskActorPerson.held, which
 * osk_actors_held has from then on), or nothing (n 0: fists). 0 = not now, ask again; -1 = never: not with its animations. */
int osk_actors_rearm(u32 ref_id, const u32 (*held)[4], u32 n);
int osk_actors_rearming(u32 ref_id); /* it is still at that */
/* The forms of what it has in its hands and at its side this moment (OSK_ACTOR_HELD of them, 0 = none), which is behind what it
 * ought to have (osk_actors_held) from the time something is taken from it until it has changed. NULL: not loaded. */
const u32 *osk_actors_hangs(u32 ref_id);
/* Its target is near (on) or not any more: who has the thing it shoots with built in (a dwarven sphere) strikes instead, and
 * has no bow for osk_actors_has_bow meanwhile. Returns whether it strikes: never for someone with a bow in hand. */
int osk_actors_by_hand(u32 ref_id, int on);
void osk_actors_fists(u32 ref_id, int on); /* a brawl: it leaves its weapon alone and strikes with its fists */
/* What there is to hear of an actor: RACE, the WEAP it carries and whether that is in hand, shoes, how far off. */
typedef struct OskActorHeard {
    u32 race, weapon;
    f32 dist;
    u8 armed, shod, running;
    u8 ready;    /* it is out to fight: weapon in hand, or claws and teeth shown */
    u8 attacks, staggers, torch, pad;
} OskActorHeard;
int osk_actors_heard(u32 ref_id, OskActorHeard *out);
/* M1 magic: knockback slide of a loaded actor (alive or dead) on the ground: horizontal velocity (units/s) decaying
 * linearly to 0 over `time` s; stops at walls and ledges (> 60 units step). Returns 1 if the actor is loaded. */
int osk_actors_knockback(u32 ref_id, const f32 vel[2], f32 time);
/* A blow (an arrow, a blade): impulse J (kg * units/s) at the world point `at` (NULL: the chest). A ragdoll takes it at
 * once; a living actor keeps it a moment, for the ragdoll should the blow kill it. */
void osk_actors_blow(u32 ref_id, const f32 at[3], const f32 J[3]);
/* The player holds a dead body where `at` is and wants that point at `to` (game/pull.h); once a frame, `at` NULL after the first. It
 * goes limp again for it. to NULL: lets go. now (may be NULL): where the held point is. Returns the body's weight (kg), 0: cannot be held. */
f32 osk_actors_hold(u32 ref_id, const f32 at[3], const f32 to[3], f32 now[3]);
/* Something solid went (its sphere): the dead at rest within it with nothing under them any more fall. How many. */
u32 osk_actors_floor_gone(const f32 c[3], f32 radius);
u32 osk_actors_limp(u32 *refs, u32 cap); /* the dead that move now: they fall, or are held (not those a cell came in with) */
/* The push should that blow be its death: `dir` (unit) and the damage it did, by a missile or a blade (osk_death_speed). */
void osk_actors_blow_kills(u32 ref_id, const f32 dir[3], f32 damage, int ranged, f32 mass);
/* How fast a killing blow sends the whole body off (units/s), TESV.exe 0x0059A320 and 0x006E0E90: fDeathForceForceMin..Max
 * 4..12 over a damage of 1..40, a missile's fDeathForceRanged... 10..30 over 1..50, over fDeathForceMassBase 3 +
 * fDeathForceMassMult 0.15 * the actor value Mass; Havok's metres. */
f32 osk_death_speed(f32 damage, int ranged, f32 mass);
/* The ragdoll of a skeleton (its pak key); NULL: none. */
struct OskRagdollBody;
const struct OskRagdollBody *osk_actors_ragdoll_bodies(u64 skel_key, u32 *count);
/* Who killed a ref (quest kills that no blow came with: the blow comes from the killer's side). NULL: none. */
void osk_actors_set_killer_fn(u32 (*fn)(u32 victim));
/* T-QUEST6: Dragonrend hit a dragon: an airborne one lands where it is, and it stays on the ground for `seconds`
 * (no takeoff). Returns 0 when ref is not a loaded, living dragon. */
int osk_actors_dragon_rend(u32 ref_id, f32 seconds);
/* Actor.SetAllowFlying on a loaded dragon: allow 0 lands it and keeps it on the ground (no takeoff) until allowed again.
 * Returns 0 when ref is not a loaded dragon. */
int osk_actors_dragon_allow_flying(u32 ref_id, int allow);
/* Fired at an attack clip's hit time (45% of the clip), main thread, during osk_actors_update. */
typedef void (*OskActorAttackFn)(void *user, u32 ref_id);
void osk_actors_set_attack_callback(OskActorAttackFn fn, void *user);
/* Asked when somebody would strike: 1 a blow, 2 a power attack, 0 not now, -1 not from the way it faces (it turns). */
typedef struct OskCombatStyle OskCombatStyle;
typedef struct OskActorSwing {
    const OskCombatStyle *style;
    int staggered, blocking;    /* its target */
    f32 dist, reach, angle;     /* how far off that is, how far it strikes standing, degrees from its front (right is +) */
    u32 event;                  /* the answer: osk_attack_event_id of the attack, with what in hand (OSK_ATKH_*) */
    int held;
    f32 pace, side;             /* how fast (the weapon's speed); degrees off its front the attack is aimed at */
} OskActorSwing;
typedef int (*OskActorPickFn)(void *user, u32 ref_id, OskActorSwing *s);
void osk_actors_set_attack_pick(OskActorPickFn fn, void *user);
/* Whether its kind makes the attack `event`, and how far that carries it until the blow lands (0 while its clip is being read). */
int osk_actors_attack_clip(u32 ref_id, u32 event, int held, f32 *advance);
/* 1 while it strikes: the clip of its attack (NULL its set's plain one) and how far in. */
int osk_actors_attack_now(u32 ref_id, const char **clip, f32 *t);
/* Who hunts somebody has run up against the collision `owner`: 0 no door, 1 a door and it opens to them, 2 one shut to
 * everybody, 3 only to them (an animal), 4 something else that shuts a way (a barrier). */
typedef int (*OskActorDoorFn)(void *user, u32 ref_id, u32 owner);
void osk_actors_set_door_callback(OskActorDoorFn fn, void *user);
/* T-CHARS4 dragon fight events (OSK_ASET_DRAGON sets; see dragon_behave in actor.c). pos: BREATH_TICK = mouth (breath
 * origin), else the dragon's root; dir: BREATH / BREATH_TICK = flame direction (unit). Bites
 * use the attack callback. Main thread, during osk_actors_update. */
enum { OSK_DRAGON_EV_TAKEOFF = 1, OSK_DRAGON_EV_LAND = 2, OSK_DRAGON_EV_BREATH = 3, OSK_DRAGON_EV_BREATH_TICK = 4,
       OSK_DRAGON_EV_CRASH = 5,
       /* wing buffet (pos = the wing's sweep centre, dir = push direction), tail slap (pos = the tail, dir = push),
        * crash landing at ~45% health (CRASH_SKID every 0.1 s of the skid: pos = the furrow point, dir = travel);
        * PERCH: touches down on a rooftop / tower / word wall, in a fight or flown there by a quest */
       OSK_DRAGON_EV_WING = 7, OSK_DRAGON_EV_TAIL = 8, OSK_DRAGON_EV_CRASH_LAND = 9, OSK_DRAGON_EV_CRASH_SKID = 10,
       OSK_DRAGON_EV_PERCH = 11 };
typedef void (*OskActorDragonFn)(void *user, u32 ref_id, u32 event, const f32 pos[3], const f32 dir[3]);
void osk_actors_set_dragon_callback(OskActorDragonFn fn, void *user);
/* Where a fighting dragon must land (Actor.SetForcedLandingMarker): 1 and out = the spot, 0 = it picks one by its target. */
typedef int (*OskActorDragonLandFn)(void *user, u32 ref_id, f32 out[3]);
void osk_actors_set_dragon_landing_fn(OskActorDragonLandFn fn, void *user);
/* Forgets killed actors and clears combat state (debug / new game). */
void osk_actors_revive_all(void);
/* This one alone: it lives again, with its weapon back; gets_up: from where it lies, else it stands at once. 0: it was not dead. */
int osk_actors_revive(u32 ref_id, int gets_up);

/* ---- NPC combat AI: combat styles (CSTY), blocking, strafing / flanking, retreat, healing, spellcasting, searching.
 * Loaded actors only (call again after an actor spawns); combat maths stays in engine/combat: the actor decides and
 * reports what it does through the combat event callback, the app applies damage / healing / spell effects. */
struct OskCombatStyle {
    /* Existing core fields (keep first for binary/source compatibility): */
    f32 offensive, defensive; /* 0..1 (CSGD general offensive / defensive multipliers, normalised) */
    f32 block;               /* 0..1 chance to raise the guard against a blow it sees coming */
    f32 strafe;              /* 0..1 how much it circles the target between attacks (CSCR circle) */
    f32 flee_health;         /* health fraction under which it backs off (0 = never) */
    f32 magic;               /* 0..1 preference for spells over the weapon (CSGD magic) */
    f32 ranged;              /* 0..1 preference for keeping its distance (CSGD ranged) */
    u8 flank;                /* circles round to the target's side instead of straight at it */
    u8 heals;                /* drinks potions / casts healing spells when hurt */
    u8 allow_dual_wield;     /* CSMD allow dual-wielding power attacks */
    u8 confidence;           /* AI Data confidence 0=Cowardly 1=Cautious 2=Average 3=Brave 4=Foolhardy */
    /* Full Skyrim LE TESCombatStyle subrecords (CSGD / CSMD / CSCR / CSLR / CSFL): */
    f32 group_offensive;     /* CSGD group offensive mult */
    f32 melee_mult;          /* CSGD melee score mult */
    f32 ranged_mult;         /* CSGD ranged score mult */
    f32 shout_mult;          /* CSGD shout score mult */
    f32 unarmed_mult;        /* CSGD unarmed score mult */
    f32 staff_mult;          /* CSGD staff score mult */
    f32 avoid_threat_chance; /* CSGD chance to seek cover / dodge threats (0..1) */
    f32 attack_staggered_mult;       /* CSMD aggression multiplier when target is staggered */
    f32 power_attack_staggered_mult; /* CSMD power attack multiplier when target is staggered */
    f32 power_attack_blocking_mult;  /* CSMD power attack multiplier when target is blocking */
    f32 bash_mult;                   /* CSMD shield/weapon bash chance multiplier */
    f32 bash_recoiled_mult;          /* CSMD bash chance when target recoiled */
    f32 bash_attack_mult;            /* CSMD bash chance to interrupt target attack */
    f32 bash_power_attack_mult;      /* CSMD bash chance to interrupt target power attack */
    f32 special_attack_mult;         /* CSMD standing/forward power attack multiplier */
    f32 fallback_mult;               /* CSCR close-range fallback multiplier */
    f32 flank_distance;              /* CSCR flank distance (units) */
    f32 stalk_time;                  /* CSCR stalk time (seconds) */
    f32 long_range_strafe_mult;      /* CSLR long-range strafe multiplier */
    f32 flight_hover_chance;         /* CSFL dragon/flying hover chance */
    f32 flight_dive_bomb_chance;     /* CSFL dive bomb chance */
    f32 flight_ground_attack_chance; /* CSFL ground attack chance */
    f32 flight_perch_attack_chance;  /* CSFL perch attack chance */
    f32 flight_flying_attack_chance; /* CSFL flying attack chance */
    f32 magic_mult;          /* CSGD magic score mult, as it is (`magic` is its share against the blade's) */
};
void osk_actors_default_combat_style(OskCombatStyle *cs);
void osk_actors_set_combat_style(u32 ref_id, const OskCombatStyle *cs); /* NULL = default */
enum {
    OSK_ASPELL_ATTACK = 0,
    OSK_ASPELL_HEAL = 1,
    OSK_ASPELL_WARD = 2,
    OSK_ASPELL_CLOAK = 3,
    OSK_ASPELL_SUMMON = 4,
    OSK_ASPELL_REANIMATE = 5,
    OSK_ASPELL_BOUND_WEAPON = 6,
    OSK_ASPELL_INVISIBILITY = 7,
    OSK_ASPELL_LIGHT = 8,
    OSK_ASPELL_DISARM = 9,
    OSK_ASPELL_PARALYZE = 10,
    OSK_ASPELL_SCROLL = 11,  /* consumable scroll: 0 magicka cost, decrements charges */
    OSK_ASPELL_STAFF = 12,   /* enchanted staff: 0 magicka cost, decrements charges, weighted by staff_mult */
    OSK_ASPELL_ARMOR = 13,   /* Oakflesh and the like: cast when the target comes within fCombatMagicArmorDistanceMax */
    OSK_ASPELL_KINDS = 14
};
/* OskActorSpell.flags */
enum { OSK_ASPELL_F_CONC = 1,   /* concentration: held (Flames, Sparks, Healing, wards) */
       OSK_ASPELL_F_SELF = 2,   /* delivered on the caster (MRh_Self* clips) */
       OSK_ASPELL_F_LEFT = 4,   /* goes in the left hand (ETYP LeftHand, or the right one is busy) */
       OSK_ASPELL_F_WARD = 8,   /* a ward (MRh_WardCharge clips) */
       OSK_ASPELL_F_STAFF = 16 }; /* out of the staff in its hand (Stf* clips); OSK_ASPELL_STAFF is one that attacks */
typedef struct OskActorSpell {
    u32 form;                /* SPEL / SCRL / WEAP (staff) */
    f32 base_cost;           /* SPIT cost (magicka; 0 for scrolls/staves) */
    f32 range;               /* units it is cast from (attack spells), 0 = 2048 */
    u8 kind, skill;          /* OSK_ASPELL_*; the caster's skill in its school (0..100) */
    u16 charges;             /* remaining uses for SCROLL / STAFF (0 = unlimited for normal spells) */
    f32 charge;              /* appended: SPIT charge time (s) of a fire-and-forget spell */
    f32 score;               /* of an attack spell or a staff, against a blade's (osk_combat_stands_off) */
    u8 flags, pad[3];        /* OSK_ASPELL_F_* */
} OskActorSpell;
#define OSK_ACTOR_SPELLS 12
void osk_actors_set_combat_spells(u32 ref_id, const OskActorSpell *spells, u32 n); /* up to OSK_ACTOR_SPELLS */
/* Magicka an NPC pays for a spell of base_cost at `skill` (0..100): base_cost * fMagicCasterSkillCostMult 0.5 *
 * (1 - (skill * fMagicCasterSkillCostBase 0.005) ^ fMagicSkillCostScale 0.5) (Skyrim.esm), as engine/magic's
 * osk_magic_npc_skill_cost. */
f32 osk_actors_npc_spell_cost(f32 base_cost, f32 skill);
/* What the combat module knows: health (fraction of max), magicka now and its max, healing potions carried. The caller
 * feeds them every frame (the combat module regenerates magicka; casts are paid by engine/magic). */
void osk_actors_set_combat_vitals(u32 ref_id, f32 health_frac, f32 magicka, f32 magicka_max, u32 potions);
/* An NPC's spell in hand (combat AI). The spell leaves at the cast clip's SpellFire event: then the combat event callback
 * gets OSK_ACTOR_CEV_CAST / HEAL / STAFF (form, at the target); a concentration spell or a ward then runs (phase
 * OSK_ACAST_HOLD) for `left` seconds or until osk_actors_cast_stop. */
enum { OSK_ACAST_NONE = 0, OSK_ACAST_CHARGE, OSK_ACAST_HOLD, OSK_ACAST_RELEASE };
typedef struct OskActorCast {
    u32 form;
    u8 phase, hand, kind, flags; /* OSK_ACAST_*; 0 left 1 right; OSK_ASPELL_*; OSK_ASPELL_F_* */
    f32 left;                /* HOLD: seconds still to cast */
} OskActorCast;
int osk_actors_casting(u32 ref_id, OskActorCast *out);
/* The spell being cast cannot go on (out of magicka, the ward broke): the hand drops. */
void osk_actors_cast_stop(u32 ref_id);
/* A spell is on its way to the actor, or the one it fights casts at it: a ward goes up (fCombatMagicWard*). */
void osk_actors_set_magic_threat(u32 ref_id, int threat);
/* What of its own magic is up on it now (bit OSK_ASPELL_*: CLOAK, ARMOR, SUMMON / REANIMATE): not cast again meanwhile. */
void osk_actors_set_magic_active(u32 ref_id, u32 kinds);
/* World position of an actor's magic node (hand: 0 left, 1 right; "NPC L/R MagicNode", else the hand), from its last
 * pose. Returns 0 when it is not loaded or has no pose yet. */
int osk_actors_hand_pos(u32 ref_id, int hand, f32 out[3]);
int osk_actors_hand_xform(u32 ref_id, int hand, f32 out[12]); /* the node itself (3x4, row-major) */
/* A spellcaster's stand-off: within `far` of its target (the far edge of its spell's optimal range) it stops closing in
 * and casts from there; nearer than `near` (the near edge) it walks away again until it is out there or cannot go on,
 * and fights from where it is then. 0: none (it closes to its reach). */
void osk_actors_set_combat_keep(u32 ref_id, f32 near, f32 far);
/* Somebody in a fight runs from its target instead of going for it (as long as this is set); cornered, it fights. */
void osk_actors_set_combat_flee(u32 ref_id, int on);
/* How fast it goes against its own usual (actor value SpeedMult / 100: 0.5 while frost slows it); 0 = 1. */
void osk_actors_set_speed_mult(u32 ref_id, f32 k);
/* What somebody in a fight sees of whom it fights (its attacks, guard and bashes go by it), set while the fight lasts. */
typedef struct OskActorFoe {
    u8 staggered, blocking;  /* it staggers; its guard is up */
    u8 swings;               /* 1 a blow is on its way, 2 a power attack */
    u8 melee;                /* it strikes, with something in its hand or without (no bow, staff or spell) */
    u8 faces;                /* it is turned to who fights it, 2 straight at it (fCombatFallbackMaxAngle) */
    u8 in_water;
    u8 others;               /* the player: how many fight him */
    u8 held;                 /* what who fights it has in hand himself (OSK_ATKH_*) */
    f32 reach, radius;       /* of its blows, of its body */
} OskActorFoe;
void osk_actors_set_foe(u32 ref_id, const OskActorFoe *f);
void osk_actors_as_foe(u32 ref_id, OskActorFoe *out); /* fills in what shows of `ref_id` itself */
void osk_actors_guard_hit(u32 ref_id); /* a blow has landed on its guard */
/* Disarms an NPC: drops weapon at `dropped_pos` (within 2048 u NPC tries to pick it up; else switches to `backup_weapon` or fists). */
void osk_actors_disarm(u32 ref_id, const f32 dropped_pos[3], u32 dropped_weapon, u32 backup_weapon);
/* The weapon it holds, and where its mesh is (3x4 world); 0 = none, or none that can fall (a part of its body). */
u32 osk_actors_weapon_in_hand(u32 ref_id, f32 m[12]);
/* Every frame its weapon lies on the ground: it is not drawn on its body; alive, it goes for it. Returns 1 when that disarms it now (it was
 * read again meanwhile). */
int osk_actors_weapon_lies(u32 ref_id, const f32 pos[3]);
/* A torch in the left hand of people where it is dark. Asked every OSK_TORCH_EVERY seconds (fTorchEvaluationTimer) for those
 * with that hand free: returns the LIGH it lights now, 0 = none, and its mesh. */
#define OSK_TORCH_EVERY 5.f
typedef u32 (*OskActorTorchFn)(u32 ref_id, u32 base, const f32 pos[3], u64 *mesh);
/* The skin look (asset/resource.h osk_res_mesh_acquire_as) of a race's men or women: scales, fur, sores. 0 = the meshes' own. */
int osk_actors_race_skin(u32 race, OskRecRaceSkin *out); /* its 'ASKN' row; 0 = none, or a records pak from before it */
typedef u32 (*OskActorSkinFn)(void *user, u32 race, int female);
void osk_actors_set_skin_fn(OskActorSkinFn fn, void *user);
void osk_actors_set_torch_fn(OskActorTorchFn fn);
/* The burning ones, up to cap: whose, which LIGH, and the torch mesh's placement (3x4). */
typedef struct OskActorTorch { u32 ref_id, form; f32 m[12]; } OskActorTorch;
u32 osk_actors_torches(OskActorTorch *out, u32 cap);
enum {
    OSK_TACTIC_NONE = 0, OSK_TACTIC_CLOSE, OSK_TACTIC_STRAFE, OSK_TACTIC_FLANK, OSK_TACTIC_RETREAT, OSK_TACTIC_CAST,
    OSK_TACTIC_BLOCK, OSK_TACTIC_SEARCH, OSK_TACTIC_HEAL, OSK_TACTIC_KILLMOVE,
    OSK_TACTIC_BASH, OSK_TACTIC_POWER_ATTACK, OSK_TACTIC_DISARM_PICKUP, OSK_TACTIC_YIELD,
    OSK_TACTIC_COVER, OSK_TACTIC_EXIT_WATER
};
typedef struct OskActorCombatInfo {
    u8 combat_state;         /* Actor.GetCombatState: 0 not in combat, 1 in combat, 2 searching */
    u8 tactic;               /* OSK_TACTIC_* */
    u8 blocking, potions;
    f32 health, magicka, magicka_max;
    u8 disarmed, torch, yielding;
    u8 guard_hit;            /* a blow has just landed on its guard */
} OskActorCombatInfo;
int osk_actors_combat_info(u32 ref_id, OskActorCombatInfo *out);
int osk_actors_is_blocking(u32 ref_id);
/* Search / alert (combat state 2): lost the target, goes to where it was last seen and looks around for `seconds`.
 * last_seen NULL or seconds <= 0 ends it. */
void osk_actors_set_search(u32 ref_id, const f32 last_seen[3], f32 seconds);
enum {
    OSK_ACTOR_CEV_BLOCK = 1, OSK_ACTOR_CEV_BLOCK_END, OSK_ACTOR_CEV_CAST, OSK_ACTOR_CEV_HEAL, OSK_ACTOR_CEV_RETREAT,
    OSK_ACTOR_CEV_SEARCH, OSK_ACTOR_CEV_SEARCH_END, OSK_ACTOR_CEV_WING, OSK_ACTOR_CEV_TAIL,
    OSK_ACTOR_CEV_BASH, OSK_ACTOR_CEV_POWER_ATTACK, OSK_ACTOR_CEV_PICKUP_WEAPON, OSK_ACTOR_CEV_SWITCH_WEAPON,
    OSK_ACTOR_CEV_YIELD,
    OSK_ACTOR_CEV_SCROLL, OSK_ACTOR_CEV_STAFF,
    OSK_ACTOR_CEV_WEAPON_FALLS /* it dies with the weapon in its hand */
};
/* form: CAST / HEAL / SCROLL / STAFF the form; POWER_ATTACK: 0 standing / 1 forward. */
typedef void (*OskActorCombatEvFn)(void *user, u32 ref_id, u32 ev, u32 form, const f32 pos[3]);
void osk_actors_set_combat_event_callback(OskActorCombatEvFn fn, void *user);

/* Pure Skyrim LE combat decision evaluator (used by runtime combat AI & unit tests without requiring pak data). */
typedef struct OskCombatEvalIn {
    OskCombatStyle style;
    const OskActorSpell *spells;
    u32 spell_count;
    f32 health_frac;
    f32 magicka;
    f32 distance;
    f32 melee_reach;
    u8 has_melee;
    u8 has_shield;
    u8 disarmed;
    u8 has_dropped_weapon;
    f32 dropped_weapon_dist;
    u32 backup_weapon;
    u8 target_staggered;
    u8 target_blocking;
    u8 in_water;
    u8 target_in_water;
    u8 is_dark;
    u8 has_torch;
    u8 has_summon;
    u8 has_cloak;
    u8 has_corpse_near;
    u8 is_invisible;
    u8 potions;
    u8 has_armor;            /* appended: an armor spell (Oakflesh) is up on it */
} OskCombatEvalIn;
typedef struct OskCombatEvalOut {
    u8 tactic;          /* OSK_TACTIC_* */
    u8 equip_torch;     /* 1 = should equip torch */
    u8 use_fists;       /* 1 = disarmed fallback to fists */
    u32 selected_form;  /* chosen spell / scroll / staff / backup weapon FormID */
    u8 selected_kind;   /* OSK_ASPELL_* when tactic == OSK_TACTIC_CAST/HEAL */
} OskCombatEvalOut;
void osk_actors_eval_combat_decision(const OskCombatEvalIn *in, OskCombatEvalOut *out);

/* ---- Finishing moves: two play one clip together. The app runs it: it asks for the clip, has the one who dies play his half
 * (OskActorDirective.pair: nothing else moves him, no package and no fight, until a directive with `pair` and kind 0) and kills
 * him at its moment. */
/* Could he be in one now: 0 no (dead, thrown down, swimming, seated, riding, in one), 1 yes, 2 he is down, bleeding out. */
int osk_actors_can_pair_led(u32 ref);
int osk_actors_can_pair(u32 ref_id);
/* A clip of his own skeleton, by its pak key: 1 it is there, 0 it is being read, -1 there is none for him. place (may be NULL):
 * where a clip for two has him, seen by the one who strikes: x right, y ahead, z up, yaw about +Z. */
int osk_actors_clip_ready(u32 ref_id, u64 key, f32 place[4]);
/* What happens in it from t0 to t1. Returns its length, 0 while it is not there. */
f32 osk_actors_clip_events(u32 ref_id, u64 key, f32 t0, f32 t1, OskAnimEventFn fn, void *user);
void osk_actors_clip_forget(u64 key); /* not wanted any more: its memory is given back once nobody plays it */
int osk_actors_in_killmove(u32 ref_id);

/* ---- Companions / followers (CurrentFollowerFaction, teammate). FOLLOW: keeps near the player (walks / runs to catch
 * up), WAIT: stays where it is now, DISMISS: back to its own schedule. A quest package directive on the actor wins
 * while it is set. Up to 8 followers. */
enum { OSK_FOLLOW_CMD_FOLLOW = 1, OSK_FOLLOW_CMD_WAIT = 2, OSK_FOLLOW_CMD_DISMISS = 3 };
int osk_actors_follower_cmd(u32 ref_id, u32 cmd); /* 0: table full / unknown command */
/* Protected teammate: never killed by osk_actors_command DIE from the player's side (the app checks this before it
 * kills); also reported by osk_actors_follower_state. */
void osk_actors_follower_set_protected(u32 ref_id, int on);
int osk_actors_is_protected(u32 ref_id);
/* 0 not a follower, else OSK_FOLLOW_CMD_FOLLOW / _WAIT */
int osk_actors_follower_state(u32 ref_id);
u32 osk_actors_followers(u32 *refs, u32 cap);
/* The player went through a load door to (world, cell) at pos facing heading: following followers come along (placed
 * behind the player; scheduled ones leave their schedule while they follow). Returns how many. */
u32 osk_actors_followers_teleport(const f32 pos[3], f32 heading, u32 world, u32 cell);

/* ---- Follower Favor Mode (SetDoingFavor), Auto-Equip Scoring, Carry Weight, Marriage & Companion Slots ---- */
typedef enum OskFavorCommand {
    OSK_FAVOR_NONE = 0,
    OSK_FAVOR_WAIT = 1,
    OSK_FAVOR_FOLLOW = 2,
    OSK_FAVOR_PICKUP_ITEM = 3,
    OSK_FAVOR_UNLOCK = 4,
    OSK_FAVOR_USE_FURNITURE = 5,
    OSK_FAVOR_ATTACK = 6
} OskFavorCommand;

typedef struct OskFavorState {
    u8 doing_favor;      /* SetDoingFavor active */
    u8 command;          /* OskFavorCommand */
    u8 completed;        /* 1 = last order completed */
    u8 pad;
    u32 target_ref;
    f32 target_pos[3];
} OskFavorState;

int osk_actors_follower_set_doing_favor(u32 ref_id, int on);
int osk_actors_follower_is_doing_favor(u32 ref_id);
int osk_actors_follower_order(u32 ref_id, OskFavorCommand cmd, u32 target_ref, const f32 target_pos[3]);
int osk_actors_follower_favor_state(u32 ref_id, OskFavorState *out);

enum { OSK_FITEM_WEAPON = 0, OSK_FITEM_ARMOR = 1, OSK_FITEM_SHIELD = 2, OSK_FITEM_BOW = 3, OSK_FITEM_MISC = 4 };
#define OSK_FOLLOWER_ARMOR_SLOTS 6u /* 0 head, 1 body, 2 hands, 3 feet, 4 shield, 5 ring/amulet */
#define OSK_FOLLOWER_DEFAULT_CARRY 300.0f
typedef struct OskFollowerItem {
    u32 form_id;
    u8 kind;     /* OSK_FITEM_* */
    u8 slot;     /* 0..5 for armor/shield */
    u8 pad[2];
    f32 rating;  /* weapon damage or armor rating */
    f32 weight;
    u32 value;
} OskFollowerItem;

/* Gives an item to a follower: checks carry weight, updates weight, auto-equips stronger weapons/armor/shields.
 * Returns 1 if accepted, 0 if overweight or not a follower. */
int osk_actors_follower_give_item(u32 ref_id, const OskFollowerItem *item);
int osk_actors_follower_remove_item(u32 ref_id, f32 weight, u32 form_id);
void osk_actors_follower_set_carry_max(u32 ref_id, f32 max_weight);
f32 osk_actors_follower_carry_weight(u32 ref_id, f32 *out_max);
u32 osk_actors_follower_equipped_weapon(u32 ref_id);
u32 osk_actors_follower_equipped_armor(u32 ref_id, u32 slot);

/* Marriage / Spouse daily store income (Skyrim LE: 100 gold per elapsed game day). */
#define OSK_MARRIAGE_DAILY_GOLD 100u
void osk_actors_marriage_set_spouse(u32 spouse_ref, f32 current_game_day);
u32 osk_actors_marriage_spouse(void);
u32 osk_actors_marriage_accrued_gold(f32 current_game_day);
u32 osk_actors_marriage_collect_gold(f32 current_game_day);

/* Dedicated companion slots (Follower, Animal Companion, Housecarl, Steward, Spouse). */
typedef enum OskCompanionSlot {
    OSK_COMP_FOLLOWER = 0,
    OSK_COMP_ANIMAL = 1,
    OSK_COMP_HOUSECARL = 2,
    OSK_COMP_STEWARD = 3,
    OSK_COMP_SPOUSE = 4,
    OSK_COMP_SLOT_COUNT = 5
} OskCompanionSlot;
void osk_actors_companion_set_slot(OskCompanionSlot slot, u32 ref_id);
u32 osk_actors_companion_get_slot(OskCompanionSlot slot);

/* ---- 4-Tier Process Level Queries ---- */
/* Returns OskProcessLevel (0 High, 1 MiddleHigh, 2 MiddleLow, 3 Low) for `ref_id`. */
int osk_actors_process_level(u32 ref_id);
void osk_actors_process_level_counts(u32 counts[4]);

/* ---- hkb Behavior Graph Variables & WaitForAnimationEvent Dispatch ---- */
void osk_actors_set_anim_var_bool(u32 ref_id, const char *name, int val);
int osk_actors_get_anim_var_bool(u32 ref_id, const char *name);
void osk_actors_set_anim_var_int(u32 ref_id, const char *name, s32 val);
s32 osk_actors_get_anim_var_int(u32 ref_id, const char *name);
void osk_actors_set_anim_var_float(u32 ref_id, const char *name, f32 val);
f32 osk_actors_get_anim_var_float(u32 ref_id, const char *name);

typedef void (*OskActorBehaviorEvFn)(void *user, u32 ref_id, const char *event_name);
u32 osk_actors_register_anim_event_wait(u32 ref_id, const char *event_name, OskActorBehaviorEvFn fn, void *user);
void osk_actors_unregister_anim_event_wait(u32 handle);
void osk_actors_dispatch_anim_event(u32 ref_id, const char *event_name);

/* ---- 16-Phoneme Viseme + TRDT Emotion/Mood + Procedural Eye-Blink + Speech Head-Gesture Driver ---- */
typedef enum OskFacialEmotion {
    OSK_EMO_NEUTRAL = 0,
    OSK_EMO_ANGER = 1,
    OSK_EMO_DISGUST = 2,
    OSK_EMO_FEAR = 3,
    OSK_EMO_SAD = 4,
    OSK_EMO_HAPPY = 5,
    OSK_EMO_SURPRISE = 6,
    OSK_EMO_PENSIVE = 7
} OskFacialEmotion;

typedef struct OskFacialPose {
    f32 viseme[16];          /* 16 smoothed phoneme weights (Aah..W) */
    f32 jaw_open;            /* 0..1 */
    f32 lip_round;           /* 0..1 (Oh / OohQ / W) */
    f32 lip_wide;            /* 0..1 (Eee / Eh / I) */
    u8 emotion;              /* OskFacialEmotion (TRDT) */
    u8 pad[3];
    f32 emotion_strength;    /* 0..1 */
    f32 brow_raise;          /* 0..1 */
    f32 brow_furrow;         /* 0..1 */
    f32 smile;               /* 0..1 */
    f32 frown;               /* 0..1 */
    f32 blink;               /* 0..1 procedural eye closure */
    f32 head_nod;            /* rad: speech head-gesture pitch accent */
    f32 head_tilt;           /* rad: speech head-gesture roll accent */
} OskFacialPose;

void osk_actors_set_emotion(u32 ref_id, OskFacialEmotion emo, f32 strength, f32 duration);
int osk_actors_get_facial_pose(u32 ref_id, OskFacialPose *out);
/* Standalone facial step helper (zero cost for non-talking/distant actors; also used by tests). */
void osk_actors_facial_step(OskFacialPose *pose, const f32 *target_visemes, u32 n_visemes,
                            OskFacialEmotion emo, f32 emo_strength, f32 *blink_timer, f32 *gesture_phase,
                            int dead_or_asleep, f32 dt);

/* ---- Lightweight HandIK & Spine+Neck+Head+Eye LookIK ---- */
void osk_actors_set_hand_ik(u32 ref_id, int hand, const f32 world_target[3], f32 weight); /* hand: 0 left, 1 right; weight <= 0 clears */
typedef struct OskLookIkPose {
    f32 spine_yaw, spine_pitch;
    f32 neck_yaw, neck_pitch;
    f32 head_yaw, head_pitch;
    f32 eye_yaw, eye_pitch;
    f32 weight;
} OskLookIkPose;
int osk_actors_get_look_ik(u32 ref_id, OskLookIkPose *out);

/* ---- Powered Ragdoll Hooks (bEnableHavokHit flinch + living knockdown & hkbGetUpModifier recovery) ---- */
int osk_actors_hit_flinch(u32 ref_id, const f32 impulse[3], f32 duration);
int osk_actors_knockdown(u32 ref_id, const f32 impulse[3], f32 getup_delay);
/* Thrown off its feet, away from a point (TESV.exe 0x723fe0, 0x5887d0: PushActorAway, explosions): each part of the body flies straight
 * away from it at `force` Havok metres a second more. 0: it cannot fall. */
int osk_actors_throw(u32 ref_id, const f32 from[3], f32 force);
/* Limp on the ground for this long from now (again while it lies: until then), then up as after a knockdown. seconds 0: over. 0: it
 * cannot fall (dragons, riders, no ragdoll). */
int osk_actors_paralyze(u32 ref_id, f32 seconds);
int osk_actors_is_getting_up(u32 ref_id);

/* ---- Dragon perches: rooftops and word walls a fighting dragon may land on (registered by the app from the loaded
 * cells; kind = OskActorDirective.perch: 1 tower / roof top, 3 rock / wall, 4 word wall). Cleared at a location
 * change. Returns 0 when the table (16) is full. */
int osk_actors_dragon_add_perch(const f32 pos[3], f32 heading, u8 kind);
void osk_actors_dragon_clear_perches(void);

/* ---- Lip sync from .lip phoneme tracks: weights of the 16 phonemes (Aah BigAah BMP ChJSh DST Eee Eh FV I K N Oh OohQ R
 * Th W) now; the jaw opens with their openness (wins over the voice-level jaw of osk_actors_set_speech for ~0.2 s). */
#define OSK_LIP_PHONEMES 16
void osk_actors_set_lip_weights(u32 ref_id, const f32 *weights, u32 n);

/* ---- Quest reference state (Agent Q3; app wires engine/quest, actor does not depend on it) ----
 * enable: -1 default (ACHR initially-disabled flag applies), 0 enabled by a script, 1 disabled by a script.
 * moved: a script moved the actor (MoveTo/SetPosition): pos/heading in world (exterior, cell 0) or interior cell.
 * Spawning skips disabled actors, spawns script-enabled initially-disabled placements, places moved actors at the
 * quest position; loaded actors are re-checked every 15 updates (disabled -> despawn, moved -> teleport, moved to
 * another location -> despawn). Actors moved INTO the current location from another one spawn when the app lists them
 * (osk_actors_set_visitors). Not covered yet: scheduled actors that start disabled (no low-simulation state). */
typedef struct OskActorRefState {
    s8 enable;
    u8 moved;
    u8 place;   /* counts the script placements (MoveTo): another number = put it at pos now */
    u8 glides;  /* a script has it on its way through the air (TranslateTo): pos every frame, and no ground under it */
    u8 held;    /* a script switched its AI off */
    f32 pos[3], heading;
    u32 world, cell;
} OskActorRefState;
typedef void (*OskActorRefStateFn)(void *user, u32 ref_id, OskActorRefState *out);
void osk_actors_set_ref_state_fn(OskActorRefStateFn fn, void *user);
/* Somebody the ref state had moved has gone on with his own day and left that place: it does not hold him any more. */
void osk_actors_set_went_on_fn(void (*fn)(void *user, u32 ref), void *user);
/* 1 = a quest has something for this one to do here: his daily schedule does not take him elsewhere meanwhile. Asked only as
 * he would leave. */
/* What an AMMO looks like on an archer's back and on the string (mesh keys, 0 none). Set before the first actor is there. */
typedef void (*OskActorArrowsFn)(u32 ammo, u64 *quiver, u64 *arrow);
void osk_actors_set_arrows_fn(OskActorArrowsFn fn);
void osk_actors_set_held_fn(int (*fn)(void *user, u32 ref), void *user);
/* Who the game already counts among the dead (placed bodies, killed long ago): they lie where they are. */
void osk_actors_set_dead_fn(int (*fn)(u32 ref_id));

/* ---- A1 (T-A1 actors): queries, dialogue presence, persistence, armour. All main thread. ---- */

/* Furniture places (a chair's, a bench's three): nobody uses it (who only walks to it does not count); the player takes one
 * (ref 0: gives it up); who is at it is to get up. */
int osk_actors_furn_free(u32 ref, u32 marker);
void osk_actors_furn_vacate(u32 ref);
/* Idle markers for animals: where they sleep, graze or squat. The app knows the placed things: it gives those of
 * osk_actors_beast_spot() within `radius` that are there now. NULL: animals idle where they stand. */
typedef struct OskActorSpot { u32 ref, base; f32 pos[3], heading; } OskActorSpot;
typedef u32 (*OskActorSpotsFn)(const f32 around[3], f32 radius, OskActorSpot *out, u32 cap);
void osk_actors_set_spots_fn(OskActorSpotsFn fn);
int osk_actors_beast_spot(u32 base);
/* Tests: the person takes this piece of furniture (0 = the nearest person to it who has none). 2 = has it, 1 = on the way, 0 = cannot. */
int osk_actors_test_furniture(u32 actor, u32 ref, const struct OskCollisionWorld *col, char *what, u32 cap);
int osk_actors_furn_take(u32 ref, u32 marker);
const void *osk_actors_anim_props(void); /* the 'AOBJ' table (anim/anim_props.h), NULL: none */
/* Picking: the nearest loaded actor whose body capsule (from its animated bones; feet .. top, radius from the widest
 * bone, refreshed when the pose is evaluated) the ray origin + t*dir (dir need not be normalised) hits for
 * 0 < t <= range. OSK_ACTOR_PICK_CONE also accepts actors within +-25 degrees (horizontal) of dir, ranked by distance
 * (talk prompt: forgiving aim). Who lies on the ground, dead or knocked down, is met where the limbs are. Dead actors are skipped unless OSK_ACTOR_PICK_DEAD. Returns the ref (0 = none). */
enum { OSK_ACTOR_PICK_CONE = 1u << 0, OSK_ACTOR_PICK_DEAD = 1u << 1 };
typedef struct OskActorPick {
    u32 ref_id, npc_id;
    f32 dist;                /* along the ray (cone matches: horizontal distance) */
    f32 bare;                /* somebody who lies: to the limbs themselves (dist: to a little more), -1 = past them */
    f32 pos[3];              /* feet */
    f32 heading;
} OskActorPick;
u32 osk_actors_pick(const f32 origin[3], const f32 dir[3], f32 range, u32 flags, OskActorPick *out);

/* State of one actor by ref. Loaded actors: live values. Unloaded scheduled actors: their low-simulation position
 * (loaded = 0). Returns 0 when the ref is neither loaded nor scheduled. */
typedef struct OskActorState {
    u32 ref_id, npc_id;
    f32 pos[3];              /* feet */
    f32 heading;             /* radians, 0 = +Y, clockwise (Skyrim rz) */
    f32 scale;
    f32 cap_radius, cap_height; /* body capsule (loaded actors with a pose, else 0) */
    f32 front;               /* how far it reaches out as blows count it, from edge to edge (actor_front.inc.h); 0 not known */
    u32 world, cell;         /* location (world != 0: exterior) */
    u8 loaded, dead, combat, talking; /* combat: see OskActorInfo.combat */
    u8 dragon;               /* T-CHARS4: 0 not a dragon, else its fight state (OskActorInfo.dragon_state; 255 = none yet) */
    u8 flies;                /* a dragon in the air, in a fight or on its rounds */
    u8 visible;              /* drawn last frame */
    u8 rests;                /* 1 in a seat, 2 in a bed (3, 4: on the way out of it) */
    u8 at_furniture;         /* on its way to a piece of furniture, or using it */
    u8 moving;
    u8 sneaking;             /* goes crouched (OskActorDirective.sneaks, or its schedule package's) */
    u8 swimming;
    u8 kneels;               /* beaten to its knees (bleeding out), or getting up from there */
    u8 body_class;           /* OskBodyClass (game/collision.h) */
    /* the room its body takes, scaled (game/collision.h OskBody): half-width, half the length of its back along the
     * heading (0: people), height. cap_radius of a creature is the round average of these. Loaded actors only. */
    f32 body_radius, body_half_len, body_height;
    f32 body_scale;          /* ... and `body_solid` (OskBodyShape.solid): what people run into where that is no simple shape */
    u8 body_solid;
} OskActorState;
int osk_actors_get(u32 ref_id, OskActorState *out);
/* A quest has let go of it at that place: 1 = its schedule has something for it to do and takes it from there. */
int osk_actors_let_go(u32 ref_id, const f32 pos[3], u32 world, u32 cell);
/* Fast path for callers that only care about currently loaded (spawned) actors: skips scheduled/sim/dead lookups when not loaded. */
int osk_actors_get_loaded(u32 ref_id, OskActorState *out);
/* Every loaded actor (pool order), up to cap. Returns the count. Capsules as in osk_actors_pick (0 before the first
 * pose). Combat target gathering uses this instead of walking osk_actors_debug_info slots. */
u32 osk_actors_list(OskActorState *out, u32 cap);
/* The parts of the dead falling limp (ragdolls), as balls about each body's centre: what they knock (loose things). */
typedef struct OskActorRagBall { f32 c[3], r, v[3]; } OskActorRagBall;
u32 osk_actors_ragdoll_balls(OskActorRagBall *out, u32 cap);
/* See-through actors (Actor.SetAlpha, ghosts, conjured creatures): kept per ref, loaded or not.
 * set_alpha: how solid the body is, 0 gone .. 1 opaque, reached over fade_s seconds (0 = at once).
 * set_presence: it fades into / out of the world altogether, what it wears and all (1 = there). osk_actors_opacity: how much
 * of it is drawn now; film: of the effect shaders (EFSH) it wears. osk_actors_clear_looks: everybody opaque again (another game). */
void osk_actors_set_alpha(u32 ref_id, f32 alpha, f32 fade_s);
void osk_actors_set_presence(u32 ref_id, f32 to, f32 fade_s);
f32 osk_actors_opacity(u32 ref_id, f32 *film);
void osk_actors_clear_looks(void);
/* What scripts have put on a creature and made its model do (a dead dragon's skeleton under the skin, the skin that goes): asked
 * for as it comes into sight and after osk_actors_body_changed. Of what people were given only what goes over the rest is shown,
 * in places nothing else has (Ulfric's gag, an amulet); their clothes stay the ones they came in. */
#define OSK_ACTOR_PIECES 4
#define OSK_ACTOR_EVENTS 24
typedef struct OskActorBody {
    u32 piece[OSK_ACTOR_PIECES][4], pieces; /* as OskActorPerson.worn */
    u32 female;                             /* asked with: whose cut the pieces are to have */
    u32 covered;                            /* the slots they take: what the creature itself has there is not drawn */
    u32 events;                             /* oldest first */
    struct { u32 name; f32 age; } event[OSK_ACTOR_EVENTS]; /* osk_bodyfx_name, seconds ago */
} OskActorBody;
/* out == NULL: the dead body is gone and another takes its place, whole. */
typedef void (*OskActorBodyFn)(void *user, u32 ref, u32 race, OskActorBody *out);
void osk_actors_set_body_fn(OskActorBodyFn fn, void *user);
void osk_actors_body_changed(u32 ref_id);
/* Something it wore or held was taken from it: he is asked about again (OskActorPersonFn) and is dressed anew where he stands or lies. */
void osk_actors_redress(u32 ref_id);
int osk_actors_dressed(u32 ref); /* it was, and is not as its look has it */
/* A script gave him another race: he is asked about again (OskActorPersonFn) and stands there in that body as soon as its clips are
 * read. 1 = he is loaded. */
int osk_actors_new_body(u32 ref_id);
/* The effect shaders somebody wears (common/draw.h OskMembrane): asked as he is drawn, for each kind of thing (OSK_LAYER_*).
 * feet, height: of the body. NULL = nobody wears any. */
typedef u32 (*OskActorLayersFn)(u32 ref_id, int kind, f32 feet, f32 height, const OskMembrane **out, u32 cap);
void osk_actors_set_layers(OskActorLayersFn fn);
/* Where a particle of its effect shader is born, and which way it leaves (fx/body_emit.h). 0 = it is not here. */
int osk_actors_emit_point(u32 ref_id, u32 *rng, f32 pos[3], f32 out[3]);
/* Where a bone (osk_anim_name_hash; 0 the whole body) of somebody who is here is and how it is turned (3x4). 0 = not here, or it has none. */
int osk_actors_node_xform(u32 ref_id, u32 node, f32 out[12]);
/* The head and shoulders of somebody who is here, as he holds them now: balls {x, y, z, radius} along the ragdoll's capsules. How many. */
u32 osk_actors_shoulders(u32 ref_id, f32 (*out)[4], u32 cap);
/* What flies through `at` along dir (unit length) goes into its body: `at` becomes the place on its skin; returns the limb's bone (its name's
 * hash), 0 = nothing is known of its limbs. */
u32 osk_actors_limb_at(u32 ref_id, f32 at[3], const f32 dir[3]);
/* Convenience: feet position (+ heading, may be NULL) of a loaded or scheduled actor. Returns 0 if unknown. */
int osk_actors_position(u32 ref_id, f32 pos[3], f32 *heading);
/* Where a loaded actor's head is (its mouth, for a voice): on a cart that is its seat, not the cart's origin. */
int osk_actors_head(u32 ref_id, f32 pos[3]);
/* 1 when the ref was killed (osk_actors_command DIE), loaded or not. */
int osk_actors_is_dead(u32 ref_id);
/* The dead that scripts had made (ids FFxxxxxx) and that lie within range of pos, as far as it is remembered who is dead and where. */
u32 osk_actors_dead_made(const f32 pos[3], f32 range, u32 *out, u32 cap);

/* Dialogue presence: actor `ref_id` stops its package (walk, wander, schedule re-picks) and turns its body (standing)
 * and head (always; seated actors only turn the head) towards `listener` (feet position, refreshed by the caller every
 * frame). One conversation at a time: a new ref ends the previous one. ref 0 / listener NULL ends it; the actor then
 * resumes its package (travel re-planned, schedule re-checked at once). */
void osk_actors_set_talking(u32 ref_id, const f32 listener[3]);
/* Issue 4 lip sync: once per frame, the actors saying a line now and their voices' levels (osk_audio_voice_level,
 * 0..1). Each one's jaw (the jaw bones of its FaceGen head, osk-skin --lip, osk/skin.h) opens with its level, smoothed over
 * ~30 ms up / ~80 ms down; the others close. Heads converted without --lip are unchanged. */
void osk_actors_set_speech(const u32 *refs, const f32 *levels, u32 n, f32 dt);
u32 osk_actors_talking(void); /* ref currently talking, 0 none */
/* T-QUEST: quest AI package directives (engine/quest osk_quest_ai_directive) for loaded actors. While a directive is
 * set the actor's own schedule is suspended: it walks to `goal` (navmesh path, package speed 0 walk 1 jog 2 run 3 fast
 * walk) and stays within `radius`; a moving goal (follow / escort the player) is re-planned every 128 units. kind 0 or
 * d == NULL clears it (the schedule is re-picked at once). Unknown / unloaded refs are ignored. */
enum { OSK_ACTOR_REST_SLEEP = 1, OSK_ACTOR_REST_SIT, OSK_ACTOR_REST_EAT };
typedef struct OskActorDirective {
    u8 tied;    /* hands bound */
    u8 frozen;  /* kind 1: not a hair of him stirs */
    u8 drawn; /* weapon in hand */
    u8 unarmed; /* no weapon or shield shown */
    u8 sneaks;  /* kind 1: goes crouched, at the sneak clips' pace, while nothing makes him fight */
    u8 pair;                /* a finishing move has him (osk_actors_can_pair) */
    f32 ease;               /* kind 2: so many seconds to step into the clip's place, 0 = 0.6 */
    u8 loop;                /* kind 2 with `once`: the clip goes round all the same */
    u8 afoot;               /* kind 2 with a clip, no vehicle: he steps into its place (Helgen's wounded, Hadvar's list) and throws a shadow */
    f32 t;                  /* kind 2 with `once`: how far the clip is */
    u8 kind, speed, once, still; /* still (kind 1): he stands where he arrives, no wandering about; once (kind 2): the idle clip plays one time and its last pose stays, a killed actor's too;
                             * kind: 0 none, 1 go to / stay at goal, 2 ride (T-QUEST2): placed at goal facing
                             * `heading` every frame, idle pose, no walking / ground snap (vehicle seat),
                             * 3 tethered cart horse: pinned to exact logical XY + heading with ground-snapped Z,
                             * walk/trot blended from displacement, anchor/anchor_rot = cart world transform for harness,
                             * 4 the horse under the player: at goal / heading as they are, playing `ride`; still: off the ground, or swimming,
                             * 5 the werewolf the player is: the same, playing `beast` */
    f32 goal[3];            /* current location (exterior world or interior cell the actors run in) */
    f32 radius;
    f32 heading;            /* kind 2; kind 1 with `faces`: which way he turns once there */
    u8 faces, exact;        /* exact: all the way to the goal, not somewhere round it */
    u8 leg;                 /* kind 1: the goal is only a place on a longer way (osk_nav_ticket_leg) */
    u32 seat;               /* kind 1: the chair or bed the package names; once there he uses that one (0: none of his own) */
    u8 may;                 /* kind 1, about a place: OSK_AMAY_* (0: nothing said) */
    u8 rests;               /* kind 1, no `seat`: the package has him sleep, sit or eat (OSK_ACTOR_REST_*) in whatever bed or seat is free */
    /* T-INTROVIS, kind 2: an idle clip authored relative to the vehicle (cart idles: the root is the cart's origin, the
     * clip puts the body on its bench). While the clip is loaded the actor stands at `anchor` turned by `anchor_rot`
     * (the vehicle's REFR rotation, osk_refr_rot3: heading rot[2], plus the cart's pitch / roll, which the whole body
     * then takes) and plays it looped instead of the standing idle; `goal` stays its logical seat. 0 = none. */
    u64 idle_clip, idle_next; /* idle_next: what follows it */
    u8 beheaded;
    f32 anchor[3], anchor_rot[3];
    /* kind 1, a dragon: 1 it perches on a tower's top, 2 at the hole in its side, 3 on a wall / rock, 4 on a word wall, 5 stands on the ground: at `anchor` facing `heading`. act: what it
     * does each time act_n changes (1 shouts, 2 bites); act_fire: the shout breathes fire (issue #4: the tower's Storm
     * Call and Unrelenting Force are roars, not flame) */
    u8 perch, act, act_n, act_fire;
    u8 fly; /* a dragon in the air: 1 flies, 2 comes down on the perch, 3 sits on it, 4 leaves it, for fly_t seconds */
    f32 fly_t;
    u8 stays_down; /* a dragon on the ground does not take off while this runs */
    u8 fights; /* issue #18: with someone to fight it leaves this flight and fights; 0: it flies on as it is told */
    u8 act_aim; /* issue #4: the shout is aimed at `act_at` (its package's ShoutTarget); 0 = straight ahead */
    f32 act_at[3];
    const struct OskRidePose *ride; /* kind 4 (game/ride.h); copied */
    const struct OskBeastPose *beast; /* kind 5 (game/beast.h); copied */
} OskActorDirective;
/* Actor `ref` is the player's own body as a werewolf or vampire lord (0: nobody is any more, its clips go): posed by directive kind 5, and not
 * among those osk_actors_list and osk_actors_pick find. */
void osk_actors_beast(u32 ref);
/* Reads its skeleton and clips; call it until it returns 1: every clip there is is there. */
int osk_actors_beast_load(u32 kind); /* OskBeastKind */
int osk_actors_beast_want(u32 clip); /* one from OSK_BEAST_LATE / OSK_VLORD_LATE on, as long as the form lasts: 1 there, 0 being read, -1 none */
/* Somebody is about to get on horse `ref`: reads the clips it needs, 1 once they are there. */
int osk_actors_ride_load(u32 ref);
/* Its saddle as drawn this frame: a 3x4 matrix in the horse's own space (x right, y ahead, z up, from where it stands and the way
 * it faces). 0: it has no pose, or no saddle. */
int osk_actors_saddle(u32 ref, f32 out[12]);
/* T-INTROVIS: model-space position (x right, y forward, z up; unscaled) of `bone` ("NPC Head [Head]") at t = 0 of an
 * idle clip on the human (male) skeleton, for placing the first-person camera of the player riding the cart. Loads the
 * clip on first use: returns 0 until it is available. */
int osk_actors_idle_bone(u64 clip_key, const char *bone, f32 out[3]);
/* The same at `t` (held at the end), with the bone's axes (rows x y z, the position in column 3) and the clip's length. */
int osk_actors_idle_bone_at(u64 clip_key, const char *bone, f32 t, f32 out[12], f32 *length);
int osk_actors_cart_exit(u64 clip_key); /* a clip that gets off a cart */
/* One whose way off a cart was playing: puts it where that ended and says where (0: no such clip played). For the quest,
 * which would have it stand where its seat was (osk_quest_rider_down). */
int osk_actors_cart_down(u32 ref, f32 pos[3], f32 *heading);
void osk_actors_set_directive(u32 ref_id, const OskActorDirective *d);
/* Issue #4: `ref` is in bleedout (on) or recovers (off). It goes down with its skeleton's bleedout clips (Skyrim's:
 * humans blend into bleedout_idle and get up with bleedout_transout; draugr bleedout_enter / _idle / _exit), stays
 * down without moving or fighting, and gets up once turned off. The clips are read on first use and dropped at a
 * location change. A loaded actor only (call again after it spawns). */
void osk_actors_set_bleedout(u32 ref_id, int on);
/* issue #4: weapon blood. The actor's weapon struck flesh: its attachments' weapon-blood submeshes (osk/mesh.h
 * OSK_SUBMESH_WEAPON_BLOOD) draw from now, fading as game/scabbard.h osk_weapon_blood_alpha says. Loaded actors only. */
void osk_actors_weapon_blood(u32 ref_id);
/* The same for the nearest living loaded actor with an attachment within `radius` of `pos`, not `except` (a beheading:
 * the one who swung). Returns its ref, 0 = none. */
u32 osk_actors_weapon_blood_near(const f32 pos[3], f32 radius, u32 except);
/* T-QUEST: refs a quest moved into the current location from another one (the ref state reports them moved here):
 * spawn candidates like the location's own placements. The list is copied (max 64); replace it whenever it changes. */
/* An actor a script made (PlaceActorAtMe; form ids FFxxxxxx) of this NPC_: it can be a visitor now. */
void osk_actors_add_dynamic(u32 ref, u32 base);
void osk_actors_dynamic_own(u32 ref, u32 npc); /* the NPC_ it is, when `base` only lent it the look */
/* None is known any more (a game is loaded or begun: the same ids go to other people). */
void osk_actors_forget_dynamic(void);
void osk_actors_set_visitors(const u32 *refs, u32 n);

/* Worn armour of an NPC from its resolved outfit (NPCA mesh list ARMA -> ARMO through the ARMO table's addon lists,
 * base records preferred over enchanted templates). rating = sum of ARMO armour ratings, pieces = items with a
 * rating > 0, shield = that of the shield among them (its outfit's: not one it has from its inventory, ATTA). The outfit's
 * shield is left out, as it is not worn, with a two-handed weapon or a bow. Any may be NULL. Returns 1 when the actor tables know the ref (rating may be 0: clothes). Works loaded or not. */
int osk_actors_armor(u32 ref_id, f32 *rating, u32 *pieces, f32 *shield);
/* The same with what the wearer's skill makes of light and heavy pieces (osk_combat_armor_skill_factor) in the rating;
 * *shield stays the shield's own rating. 2: what it wears cannot be told apart (pieces that share an ARMA): ask for the pieces. */
int osk_actors_armor_skilled(u32 ref_id, f32 light_mult, f32 heavy_mult, f32 *rating, u32 *pieces, f32 *shield);
/* The placed reference's own scale (XSCL; 1 when it has none or is not known): its blows count this much. */
f32 osk_actors_ref_scale(u32 ref_id);

/* Persistence (save chunk OSK_SAVE_CHUNK_ACTORS 'ACTR', docs/save/SAVE_FORMAT.md): killed refs, positions of moved
 * unscheduled actors (loaded + the 64 remembered after despawn), where dead scheduled actors lie. Schedules, packages
 * and furniture are not saved: the low simulation re-places every scheduled actor for the loaded clock and furniture
 * reservations start empty. osk_actors_save returns the bytes written (0 when cap is too small; worst case
 * osk_actors_save_bound()). osk_actors_load despawns every loaded actor and applies the blob (OSK_ERR_FORMAT when it is
 * malformed: then nothing is changed). Works before init / without data (dead refs only). */
u32 osk_actors_save_bound(void);
u32 osk_actors_save(void *buf, u32 cap);
OskResult osk_actors_load(const void *data, u32 size);

#ifdef __cplusplus
}
#endif

#endif
