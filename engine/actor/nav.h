/* engine/actor/nav: navmesh pathfinding + furniture marker queries over navmesh.osk (osk/navmesh.h). Owner: Agent F5.
 *
 * Residency: the current location's cell payloads are kept in a small slot table. Interiors stream their one payload
 * from osk_nav_set_location (T-P4: no synchronous read on the game thread; ready a few frames later, queries before
 * that find no path, as with exterior cells still loading); exteriors stream the cells
 * within `ext_radius` grid cells of the focus point asynchronously (asset/stream), at most a few per update.
 *
 * Paths: A* over triangles (node = triangle entered through an edge midpoint, cost = segment length x flag factor:
 * preferred 0.8, water 3), crossing cells through the payloads' external edge links. Results are string-pulled with
 * the funnel algorithm over the corridor's portals (shrunk by the agent radius). Requests are tickets processed by
 * osk_nav_update under a per-frame expansion budget (one incremental search at a time, resumable across frames);
 * corridors are cached by (start triangle, goal triangle). osk_nav_find_path is the synchronous form (tests, bench).
 * Main thread only. */
#ifndef OSK_ACTOR_NAV_H
#define OSK_ACTOR_NAV_H

#include <osk/navmesh.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_NAV_MAX_PATH 32      /* points per path result */

typedef struct OskNavConfig {
    u32 max_cells;               /* payload slots (default 32, max 64) */
    s32 ext_radius;              /* exterior: load cells within this many grid cells of the focus (default 2 -> 5x5) */
    u32 expansions_per_frame;    /* A* node expansions per osk_nav_update (default 1024) */
    u32 us_per_frame;            /* and at most about so long (0: no limit but that number; default 1200 on the Vita, 0 on the host) */
    u32 max_expansions;          /* per query before giving up (default 4000, max 4096 = node pool) */
    f32 agent_radius;            /* portal shrink (default 24) */
    u32 loads_per_update;        /* exterior cell stream requests issued per update (default 2) */
} OskNavConfig;

typedef struct OskNavStats {
    u32 cells_loaded, cells_pending, tris_loaded;
    u32 queries, queries_failed, cache_hits;
    u32 expansions_last;         /* node expansions in the last update */
    u32 queue;                   /* tickets waiting or running */
    u32 update_us;               /* last osk_nav_update wall time (HOST or target) */
    u32 max_query_us;            /* worst single synchronous query since init */
    u64 bytes;                   /* payload bytes resident */
} OskNavStats;

typedef struct OskNavFurnView {  /* one furniture reference of a loaded cell */
    const OskNavFurn *furn;
    const OskNavMarker *markers; /* furn->marker_count entries */
    u32 cell_slot;
} OskNavFurnView;

void osk_nav_default_config(OskNavConfig *cfg);
OskResult osk_nav_init(const OskNavConfig *cfg);
void osk_nav_shutdown(void);

/* world != 0: exterior worldspace; else interior cell. Drops every resident payload of the old location. */
void osk_nav_set_location(u32 world, u32 cell);
/* Streams exterior cells around focus (NULL = keep), runs queued path searches within the budget. */
void osk_nav_update(const f32 focus[3]);
/* Has a navmesh triangle under/near p (within 128 u horizontally, 160 u vertically). out_z: navmesh height there. */
int osk_nav_locate(const f32 p[3], f32 *out_z);
/* ... p itself over the mesh, not beside it (a spot 100 u off it is behind the wall the mesh ends at). */
int osk_nav_over(const f32 p[3], f32 *out_z);
/* ... p over the mesh or a hand beside it, and about as high as it: where somebody can stand who walks. */
int osk_nav_stands(const f32 p[3]);
/* Is the navmesh the one of this place (world, or interior cell)? It may still be on its way. */
int osk_nav_is_at(u32 world, u32 cell);

/* The nearest place of the mesh to p, within radius, that bears somebody: solid(user, c) says so of a triangle's middle, asked
 * of the 24 nearest. 1 = found. */
int osk_nav_footing(const f32 p[3], f32 radius, int (*solid)(void *user, const f32 c[3]), void *user, f32 out[3]);

/* Path tickets. request returns 0 when there is no navmesh at either end (caller falls back to a straight walk). */
u32 osk_nav_request(const f32 from[3], const f32 to[3]);
/* The same for who is sent to a marker, which may hang well above its floor (up to 512; Dragonsreach's upper hall, 176):
 * without a path he went straight at it and up and down along the first wall. His way is the original's: straight there if one can
 * walk so, else by the roads (the other requests only lean towards them). _leg: `to` is only a place on a longer way, never straight. */
u32 osk_nav_request_marker(const f32 from[3], const f32 to[3]);
void osk_nav_ticket_leg(u32 ticket);
/* The same for who hunts somebody: not through the shut doors found by osk_nav_shut_door. opens: it can open those that
 * are only closed. */
u32 osk_nav_request_hunt(const f32 from[3], const f32 to[3], int opens);
/* Locked doors, each a line across it: a way for `who` leads through those only that passes(user, who, door) lets him through
 * (the original's PathingLockData: his own, his faction's, or he has the key). firm: when there is no other way there is none
 * (osk_nav_poll: -2); else he gets the way through them. */
typedef struct OskNavBar { f32 a[2], b[2], z; u32 door; } OskNavBar;
typedef int (*OskNavPassFn)(void *user, u32 who, u32 door);
#define OSK_NAV_MAX_BARS 64
void osk_nav_set_bars(const OskNavBar *b, u32 n, OskNavPassFn passes, void *user);
void osk_nav_ticket_who(u32 ticket, u32 who, int firm);
/* A door found shut at p, its face looking along n: hunts look for another way for the next half minute. locked: all of
 * them, else those who cannot open doors. */
void osk_nav_shut_door(const f32 p[3], const f32 n[2], int locked);
/* 0 pending, 1 done (pts/n filled; pts[0] = first waypoint after `from`, last = `to` projected), -1 failed/unknown. */
int osk_nav_poll(u32 ticket, f32 pts[][3], u32 max, u32 *n);
void osk_nav_cancel(u32 ticket);
/* Synchronous query (bypasses the budget). Returns the number of points (0 = no path). */
u32 osk_nav_find_path(const f32 from[3], const f32 to[3], f32 pts[][3], u32 max);
/* The test player's gates that are shut now, each a line across it: osk_nav_find_path goes round them, and through them only
 * where there is no way round. osk_nav_gated: the last way it gave goes through one. n 0: none (the game itself sets none). */
typedef struct OskNavGate { f32 a[2], b[2], z; } OskNavGate;
void osk_nav_set_gates(const OskNavGate *g, u32 n);
int osk_nav_gated(void);

/* Upright boxes no way leads through (the original's CollisionMarkers on L_NAVCUT: rubble that lies in a street once a
 * script has put it there). What of an edge lies beside a box stays open. When there is no way but through them, the way
 * is the one it would be without: better to walk up to the rubble than to stand still. */
#define OSK_NAV_MAX_CUTS 32
typedef struct OskNavCut { f32 c[3], half[3], axis[2]; } OskNavCut;
void osk_nav_set_cuts(const OskNavCut *cuts, u32 n);
u32 osk_nav_cut_count(void);

/* The way to somewhere far off in the exterior world the player is or was last in, over its whole navmesh (navroute.osk): up to `max` places
 * to walk to one after another, the last of them `to` when all fit. 0 = none known. */
u32 osk_nav_route(const f32 from[3], const f32 to[3], f32 pts[][3], u32 max);
/* Whether that one is known for `world`: indoors the last exterior's is. */
int osk_nav_route_held(u32 world);

/* Furniture of the resident cells within radius of p (kind_mask: bit per OSK_FURN_*; 0 = all but idle markers). Returns count. */
u32 osk_nav_furniture(const f32 p[3], f32 radius, u32 kind_mask, OskNavFurnView *out, u32 max);
const OskNavFurn *osk_nav_furniture_ref(u32 ref); /* the one placed as `ref`, in a cell that is here; NULL: none */
/* Live enable state of a furniture REFR for osk_nav_furniture: 1 disabled, 0 enabled, -1 unknown (the converter's
 * OSK_FURNF_DISABLED flag then decides). E.g. osk_world_ref_form_state. NULL (default) = flag only. */
typedef int (*OskNavRefStateFn)(void *user, u32 ref_form_id);
void osk_nav_set_ref_state_fn(OskNavRefStateFn fn, void *user);

const OskNavStats *osk_nav_stats(void);

/* Dynamic obstacles (closed / locked doors, barricades): A* does not cross a navmesh edge whose midpoint lies within
 * `radius` (horizontal) and `half_height` (vertical, <= 0: 128) of pos. Path cache entries are dropped on every change.
 * Returns a handle (0 = table full). Obstacles belong to the location: osk_nav_set_location clears them, so the app
 * registers a location's closed doors after entering it. */
#define OSK_NAV_MAX_OBSTACLES 32
u32 osk_nav_add_obstacle(const f32 pos[3], f32 radius, f32 half_height);
void osk_nav_remove_obstacle(u32 handle);
void osk_nav_clear_obstacles(void);
u32 osk_nav_obstacle_count(void);
int osk_nav_blocked(const f32 p[3]); /* p inside an obstacle */
/* Swimming: p (within 64 u horizontally, 512 u vertically) is over a water navmesh triangle (water navmesh lies on the
 * surface): 1 and the surface height. */
int osk_nav_water(const f32 p[3], f32 *surface_z);
/* Walkable (non-water) navmesh triangle area within `radius` horizontally (+-160 u vertically) of `p`.
 * Used by dragon landing search (fDragonLandingForPlayerNavMeshSize = 250.0). */
f32 osk_nav_area_near(const f32 p[3], f32 radius);
/* Dynamic Havok-body obstacle navcut hooks (tied to a physics body handle; only invalidates path cache when moved > 8 u). */
u32 osk_nav_add_body_obstacle(u32 body_handle, const f32 pos[3], f32 radius, f32 half_height);
void osk_nav_update_body_obstacle(u32 body_handle, const f32 pos[3], f32 radius, f32 half_height);
void osk_nav_remove_body_obstacle(u32 body_handle);

/* Multi-cell door-link / teleport graph stitching API (fixed-capacity, zero allocation). */
#define OSK_NAV_MAX_DOOR_EDGES 128
typedef struct OskNavDoorEdge {
    u32 door_ref;
    u32 from_world, from_cell;
    f32 from_pos[3];
    u32 to_world, to_cell;
    f32 to_pos[3];
    f32 cost;      /* extra traversal cost in world units (0 => default 256 u) */
    u8 locked;     /* 1 = locked door (skipped unless allow_locked != 0) */
    u8 pad[3];
} OskNavDoorEdge;

int osk_nav_register_door_link(const OskNavDoorEdge *edge);
void osk_nav_clear_door_links(void);
u32 osk_nav_door_link_count(void);
/* Finds shortest multi-cell door hop sequence from (from_world, from_cell, from_pos) to (to_world, to_cell, to_pos).
 * Returns number of hops written to out_hops (0 if same space or no route). */
u32 osk_nav_find_door_route(u32 from_world, u32 from_cell, const f32 from_pos[3],
                            u32 to_world, u32 to_cell, const f32 to_pos[3],
                            int allow_locked, OskNavDoorEdge *out_hops, u32 max_hops);

/* Optional LOS occlusion predicate for tactical cover: returns 1 if line of sight from `from` to `to` is CLEAR,
 * 0 if occluded (good cover!). NULL uses geometric boundary-edge normal facing away from threat. */
typedef int (*OskNavCoverLosFn)(void *user, const f32 from[3], const f32 to[3]);
/* Finds a tactical cover point on resident navmesh within `search_radius` of `actor_pos`, preferring boundary/cover
 * edges that face away from or break LOS to `threat_pos`. Bounded scan (zero perf regression). Returns 1 if found. */
int osk_nav_find_cover(const f32 actor_pos[3], const f32 threat_pos[3], f32 search_radius,
                       OskNavCoverLosFn los_fn, void *los_user, f32 out_cover_pos[3]);

#ifndef OSK_VITA
/* The test player's: no way from `from` to `to`, but the mesh he is on ends a step (a -> b) from one that leads there.
 * Over a brink too when `drop` > 0, down by that much at most (Frostflow's Falmer hall). clear(user, a, b): nothing stands
 * between the two. */
int osk_nav_gap(const f32 from[3], const f32 to[3], f32 drop, int (*clear)(void *user, const f32 a[3], const f32 b[3]), void *user,
                f32 a[3], f32 b[3]);
#endif

/* Tests: load a payload from memory as the only resident cell (copied). */
OskResult osk_nav_load_memory(const void *payload, u32 size);

#ifdef __cplusplus
}
#endif

#endif
