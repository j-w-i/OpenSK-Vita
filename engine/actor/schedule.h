/* engine/actor/schedule: AI package selection, door routing and the low ("unloaded") schedule simulation used by
 * engine/actor. Pure functions over the OSKR tables of osk/packages.h ('PACK', 'ASCH', 'ADOR'); no allocation, no
 * engine dependencies, so it is unit-tested with synthetic tables (tests/actor_schedule_test.c). Owner: Agent F4.
 *
 * Model (v1):
 *  - An actor's current package = the first entry of its 'ASCH' list (priority order) whose schedule covers the game
 *    time and which is runnable: packages with conditions are skipped unless allowed (conditions are not evaluated
 *    yet; quest-stage ones are false at game start anyway), so the NPC falls through to its unconditional routine.
 *  - Schedule window: hour -1 = always; else [hour:minute, + duration) wrapping at 24 h; duration 0 = 1 hour.
 *    Day of week / month / date filters as stored in PSDT.
 *  - A location is (world, cell): exterior = (world, 0), interior = (0, cell).
 *  - Travel between locations goes through 'ADOR' door links one hop at a time (interior -> exterior -> interior).
 */
#ifndef OSK_ACTOR_SCHEDULE_H
#define OSK_ACTOR_SCHEDULE_H

#include <osk/packages.h>
#include <osk/cell_ext.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskSchedTables {
    const void *pack;   /* 'PACK' payload (required) */
    const void *asch;   /* 'ASCH' payload (required) */
    const void *ador;   /* 'ADOR' payload (may be NULL: no door routing, actors teleport between locations) */
    const u32 *doors;   /* osk_sched_doors_index() of it, NULL = every door is looked up anew for each way asked for */
} OskSchedTables;

typedef struct OskSchedLoc {
    u32 world;          /* exterior worldspace, 0 = interior */
    u32 cell;           /* interior CELL, 0 = exterior */
} OskSchedLoc;

/* Where each door of an 'ADOR' payload stands and where it leads (world or cell), two u32 per door, count = its header's: a way
 * is asked for each time somebody far off sets out or comes to a door, and was 3 ms on the Vita with a search for the other
 * side of every door there is. Returns the number of u32 (out NULL: only that). */
u32 osk_sched_doors_index(const void *ador, u32 *out);

static inline int osk_sched_loc_eq(OskSchedLoc a, OskSchedLoc b) { return a.world == b.world && a.cell == b.cell; }

enum {
    OSK_SCHED_ALLOW_CONDITIONAL = 1u << 0, /* packages with CTDA conditions may run (evaluated by the hooks' cond when set) */
    OSK_SCHED_TRAVEL_TIME = 1u << 1        /* osk_sched_sim_step: unloaded actors take walking time between packages */
};

/* Issue #10: runtime hooks (engine/quest evaluates conditions and resolves alias / procedure-tree destinations). All
 * optional; with no hooks the v1 behaviour above is unchanged (conditional / alias / location-less travel packages are
 * skipped). Process-wide (one schedule system). */
typedef struct OskSchedHooks {
    /* The package's CTDA conditions for this actor: 1 true, 0 false, -1 unknown (the package is skipped). */
    int (*cond)(void *user, u32 pack_form, u32 actor_ref);
    /* Where a package goes that the tables cannot say (OSK_PACKF_ALIAS locations, Travel / Patrol / Carry destinations
     * inside the procedure tree): 1 and the location + position, 0 unknown (the package is skipped). */
    int (*target)(void *user, u32 pack_form, u32 actor_ref, OskSchedLoc *loc, f32 pos[3]);
    /* Where a reference is by now, if that is not where the game's files have it (a person who went off, a marker a script
     * moved): 1 and the location + position; 0 it is where it was put. */
    int (*moved)(void *user, u32 ref, OskSchedLoc *loc, f32 pos[3]);
    /* 1 = a running quest has a package for this one: it goes before his own day, wherever the player is, so he does not
     * leave on his own. Asked only as he would leave. */
    int (*busy)(void *user, u32 ref);
    void *user;
} OskSchedHooks;
void osk_sched_set_hooks(const OskSchedHooks *h);  /* NULL clears */
const OskSchedHooks *osk_sched_hooks(void);       /* NULL when none */
/* Convenience: only the condition callback (keeps a registered target hook). NULL fn clears it. */
void osk_sched_set_cond_fn(int (*fn)(void *user, u32 pack_form, u32 actor_ref), void *user);

/* Day of week 0 = Sundas .. 6 = Loredas. Month / date filters (PSDT) apply once osk_sched_set_date has been given the
 * calendar; duration 0 = open-ended (from the start hour to the end of the day). */
int osk_sched_window_active(const OskRecPackage *p, f32 hour, int day_of_week);
/* Today's calendar date for the PSDT filters: month 0 (Morning Star) .. 11, date 1..31; out of range = unknown. */
void osk_sched_set_date(int month, int date);

/* Index of the active entry in row->entries, or -1 (no runnable package: keep doing what you do). */
int osk_sched_pick(const OskSchedTables *t, const OskRecActorSched *row, f32 hour, int day_of_week, u32 allow);
/* The same for a known actor (conditions and alias / procedure destinations are asked about `actor_ref`). */
int osk_sched_pick_ref(const OskSchedTables *t, const OskRecActorSched *row, f32 hour, int day_of_week, u32 allow,
                       u32 actor_ref);
/* Where entry i sends `actor_ref`: the table location, or (location-less / alias entries) what the target hook says.
 * Returns 0 when the entry is a "stay where you are" activity with no destination. */
int osk_sched_entry_dest(const OskSchedTables *t, const OskRecActorSched *row, u32 i, u32 actor_ref, OskSchedLoc *loc,
                         f32 pos[3]);

const OskRecSchedEntry *osk_sched_entry(const OskSchedTables *t, const OskRecActorSched *row, u32 i);
const OskRecPackage *osk_sched_package(const OskSchedTables *t, u32 pack_form);
static inline OskSchedLoc osk_sched_entry_loc(const OskRecSchedEntry *e) {
    OskSchedLoc l = {e->world, e->world ? 0u : e->cell};
    return l;
}

/* One door hop from `from` (actor at pos) toward `to`. Prefers a door leading straight to `to` (nearest to pos); then
 * a door into a location from which `to` is reachable (multi-hop: exterior -> interior A -> interior B, up to 3 hops);
 * otherwise, from an interior, any door to an exterior. Fills the approach point in `from` (walk here), the exit
 * point/heading in `*next` (where the actor appears). Returns the door ref form id, 0 when there is no route. */
u32 osk_sched_route(const OskSchedTables *t, OskSchedLoc from, const f32 pos[3], OskSchedLoc to, f32 approach[3],
                    OskSchedLoc *next, f32 exit_pos[3], f32 *exit_heading);
/* The same, for someone who goes on to `to_pos` in `to` (NULL = not known): of several doors the one with the shortest way
 * there, stairs and what is left to walk behind it included; one that is locked or "minimal use" only when there is no other
 * nearby. */
u32 osk_sched_route_to(const OskSchedTables *t, OskSchedLoc from, const f32 pos[3], OskSchedLoc to, const f32 to_pos[3],
                       f32 approach[3], OskSchedLoc *next, f32 exit_pos[3], f32 *exit_heading);

/* Skyrim LE 4-tier Actor Process Levels (ProcessLists: High / MiddleHigh / MiddleLow / Low). */
typedef enum OskProcessLevel {
    OSK_PROC_LVL_HIGH        = 0, /* active loaded pool: full AI, physics, animation, combat */
    OSK_PROC_LVL_MIDDLE_HIGH = 1, /* adjacent/nearby cells (~1.5x spawn radius or same interior) */
    OSK_PROC_LVL_MIDDLE_LOW  = 2, /* same exterior worldspace within ~3 cells (16384 u) */
    OSK_PROC_LVL_LOW         = 3  /* distant off-cell / other interiors / other worldspaces */
} OskProcessLevel;

/* Off-cell simulated activity state tracked across MiddleHigh / MiddleLow / Low tiers. */
typedef enum OskSimActivity {
    OSK_SIM_ACT_NONE    = 0,
    OSK_SIM_ACT_TRAVEL  = 1,
    OSK_SIM_ACT_EAT     = 2,
    OSK_SIM_ACT_SLEEP   = 3,
    OSK_SIM_ACT_WORK    = 4,
    OSK_SIM_ACT_SANDBOX = 5,
    OSK_SIM_ACT_WANDER  = 6,
    OSK_SIM_ACT_GUARD   = 7,
    OSK_SIM_ACT_WAIT    = 8
} OskSimActivity;

/* Low simulation state of a scheduled actor while it is not in the loaded pool. */
typedef struct OskSimActor {
    u32 ref;            /* ACHR form id */
    const OskRecActorSched *row;
    OskSchedLoc loc;
    f32 pos[3];
    f32 heading;
    s16 entry;          /* active entry index, -1 none */
    u8 slot;            /* pool slot + 1 while loaded (the loaded actor owns pos/loc), 0 = low */
    u8 flags;           /* OSK_SIM_F_* */
    /* OSK_SCHED_TRAVEL_TIME (issue #10): walking between packages while unloaded instead of appearing at once */
    f32 last_hour;      /* game hour of the last step (< 0: none yet: the first step places at once) */
    f32 travel_left;    /* game hours still on the road (0 = not travelling) */
    f32 travel_len;     /* game hours of the whole trip */
    f32 from[3];        /* where the stretch he is on begins: the trip, or the door he came out of */
    f32 leg[3];         /* ... and ends: the next door, or where he is going */
    f32 gone;           /* units of it behind him (< 0: still in the door) */
    OskSchedLoc to_loc; /* where it ends */
    f32 to_pos[3];
    /* 4-tier process level, cross-cell road hops, activity transitions, and respawn timer */
    u8 process_level;   /* OskProcessLevel */
    u8 activity;        /* OskSimActivity */
    u16 road_hop;       /* cross-cell road / door hop index progressed during travel */
    u8 stood_place;     /* OSK_SIM_F_STOOD */
    f32 activity_hours; /* cumulative game hours spent in current activity */
    f32 respawn_hours;  /* > 0: dead off-cell actor counting down to respawn (240h / 720h cleared) */
} OskSimActor;

enum { OSK_SIM_F_DEFERRED = 1u << 0,    /* arrival was hidden-arrival deferred (destination visible) */
       OSK_SIM_F_TRAVEL = 1u << 1,      /* on the road (OSK_SCHED_TRAVEL_TIME) */
       OSK_SIM_F_DEAD = 1u << 2,        /* actor is dead and tracking respawn_hours off-cell */
       OSK_SIM_F_QMOVED = 1u << 3,      /* left where a quest had moved it (MoveTo): back home once the quest undoes that */
       OSK_SIM_F_DOOR = 1u << 5,        /* came through a door on this trip, and is not there yet: whoever follows finds him on the way (#263) */
       OSK_SIM_F_STOOD = 1u << 4 };     /* pos is where it stood in the loaded save: it counts for more than where the quest
                                         * had moved it before that (stood_place: that placement) */

/* Amortized 4-tier off-cell process scheduler state (ticks a tiny fixed slice every ~15 frames or on game-minute
 * changes; strictly < 10 us host / ~0.00 ms Vita). */
typedef struct OskSchedBatchState {
    u32 frame;
    s32 last_minute;    /* game minute (0..1439) of last tick, -1 = uninitialized */
    f32 last_hour;      /* last game hour processed */
    f32 last_game_hours;/* cumulative game hours for respawn countdowns */
    u32 cursor_mh;      /* round-robin cursor for MiddleHigh */
    u32 cursor_ml;      /* round-robin cursor for MiddleLow */
    u32 cursor_low;     /* round-robin cursor for Low */
    u32 tier_counts[4]; /* snapshot counts per OskProcessLevel */
    u32 scan_left;      /* of the round begun every 15 frames: whom it still looks at, */
    u32 left[3];        /* how many MiddleHigh / MiddleLow / Low it still steps, one a frame, */
    f32 round_hours;    /* and the game hours since the round before */
} OskSchedBatchState;

/* Classifies an actor into High / MiddleHigh / MiddleLow / Low based on loaded slot and distance to player. */
OskProcessLevel osk_sched_classify_process_level(const OskSimActor *s, OskSchedLoc current, const f32 player_pos[3],
                                                 f32 high_radius);
/* Maps OSK_PROC_* to OskSimActivity (EAT / SLEEP / WORK / SANDBOX / WANDER / GUARD / WAIT / TRAVEL). */
OskSimActivity osk_sched_activity_for_proc(u8 proc);
/* Arms an off-cell respawn timer (Skyrim LE: 240 h normal, 720 h cleared cell). */
void osk_sched_sim_set_respawn(OskSimActor *s, f32 hours_to_respawn);
/* Advances an off-cell dead actor's respawn timer by elapsed_hours; returns 1 and clears OSK_SIM_F_DEAD when ready. */
int osk_sched_sim_step_respawn(OskSimActor *s, f32 elapsed_hours);

/* Visibility probe for "teleport when out of view": returns 1 when `pos` in the player's current location would be
 * visible (the sim then does not make an actor pop in there). NULL = never visible. */
typedef int (*OskSchedVisibleFn)(void *user, const f32 pos[3]);

/* Optional callback fired when a dead off-cell actor's respawn timer finishes during batch ticking. */
typedef void (*OskSchedRespawnFn)(void *user, u32 ref);
/* Optional predicate returning 1 if actor `ref` should be skipped by off-cell simulation (e.g. active follower). */
typedef int (*OskSchedSkipFn)(void *user, u32 ref);

/* Amortized 4-tier off-cell scheduler: on normal frames between 15-frame cadences and same game-minute, returns 0
 * immediately (~10 ns). On cadence / minute change, updates a bounded fixed slice (max_slice, default 8) prioritizing
 * MiddleHigh > MiddleLow > Low. On first call or clock jump (> 0.25 h), evaluates all actors at once.
 * Returns number of location transitions performed. */
u32 osk_sched_sim_tick_batch(const OskSchedTables *t, OskSimActor *sims, u32 count, OskSchedBatchState *batch,
                             f32 hour, int day_of_week, f32 game_hours, u32 allow, OskSchedLoc current,
                             const f32 player_pos[3], f32 high_radius, u32 max_slice, OskSchedVisibleFn visible,
                             OskSchedSkipFn skip_fn, OskSchedRespawnFn respawn_fn, void *user);

/* Off-screen walking: 1 game hour = 3 real minutes (timescale 20), NPC walk ~ 90 units/s, each door ~ 6 s. */
#define OSK_SCHED_WALK_SPEED 90.f
#define OSK_SCHED_TIMESCALE 20.f
#define OSK_SCHED_DOOR_SECONDS 6.f
/* Game hours an unloaded actor takes for `dist` units and `doors` door hops. */
f32 osk_sched_travel_hours(f32 dist, u32 doors);

/* Low step for one unloaded actor: picks the package for the time and, if its location differs from where the actor
 * is, moves the actor there at once (with OSK_SCHED_TRAVEL_TIME in `allow`: it sets off, walks from door to door
 * and through them, and it arrives after osk_sched_travel_hours; a jump of the clock over 2 hours arrives at once). Arriving inside `current` (the player's location) from elsewhere at a visible
 * point: the actor appears at the exit of the door leading into `current` instead (it then walks over once loaded);
 * with no door route the move is deferred until the point is out of view. Location-less packages are runnable only
 * for "here" activities (sandbox, wander, wait, eat, sit, sleep, idle marker). Returns 1 when the actor moved. */
int osk_sched_sim_step(const OskSchedTables *t, OskSimActor *s, f32 hour, int day_of_week, u32 allow, OskSchedLoc current,
                       OskSchedVisibleFn visible, void *user);

#ifdef __cplusplus
}
#endif

#endif
