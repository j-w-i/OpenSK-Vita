/* World streaming, spatial database, visibility, LOD and draw-list building (engine/world, owner D).
 *
 * Exterior: a grid of cells around the camera. Cells within detail_radius (Chebyshev, in cells) load
 * their OSKC (refs, CPU memory) and terrain; cells within terrain_radius load terrain only (OSKL via
 * the residency manager). With lod_align_terrain the terrain region is expanded to whole 4x4-cell LOD
 * blocks so distant LOD blocks are either fully replaced by real terrain (hidden) or fully drawn.
 * A predicted camera position (pos + vel * prefetch_seconds) extends both regions (prefetch) and
 * cells ahead of the motion get higher priority. Regions unload with `hysteresis` cells of slack.
 * Beyond the terrain region, Skyrim LOD blocks (OskWorldLodEntry, levels 4/8/16/32) are selected
 * quadtree-style by distance (world/lod_select.h: blocks above L4 never overlap loaded cells, no terrain holes).
 *
 * Static batches (O1, osk/world.h v1.4): an exterior OSKC may carry an OskCellBatchTable. Batched refs are kept in a
 * second SoA segment that is only culled when a batch falls back (mesh missing/failed); otherwise each batch is
 * culled as one sphere and drawn as one mesh (its LOD beyond lod_distance). Meshes of batched refs are not acquired
 * unless their batch falls back.
 *
 * Spatial DB: per loaded cell, renderable refs in SoA (x/y/z/r padded to 4, mesh index, source ref
 * index for the converter's 3x4 matrix). Visibility: frustum vs cell AABB, then 4-wide sphere culling
 * with a projected-size threshold. Draws reference matrices inside the cell payload, which stays
 * valid until the next osk_world_update() (i.e. past this frame's osk_gfx_submit).
 *
 * Requires osk_stream_init() and osk_res_init() first. Main thread only. No heap allocation outside
 * init/open/close; cell payloads and SoA arrays come from a fixed cell heap.
 */
#ifndef OSK_WORLD_WORLD_H
#define OSK_WORLD_WORLD_H

#include "asset/resource.h"
#include "asset/stream.h"
#include "common/draw.h"

#include <osk/cell_ext.h>
#include <osk/landscape.h>
#include <osk/world.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskWorldConfig {
    u32 detail_radius;        /* default 2 -> 5x5 cells with refs */
    u32 terrain_radius;       /* default 4 -> terrain-only ring */
    u32 hysteresis;           /* default 1 */
    f32 prefetch_seconds;     /* default 1.5 */
    f32 prefetch_max_cells;   /* clamp of the prediction distance, default 1.5 */
    f32 look_prefetch_cells;  /* predictive look-direction cell lookahead when moving slowly (default 0) */
    u32 preload_halo;         /* 1 = preload detail_radius+1 cells & velocity/gaze lead into RAM without drawing (default 0) */
    f32 preload_seconds;      /* deeper velocity preload lead time in seconds (default 0 = disabled) */
    f32 preload_max_cells;    /* clamp of deeper velocity preload lead in cells (default 0 = disabled) */
    u32 lod_align_terrain;    /* default 1 */
    u32 lod_enabled;          /* default 1 */
    f32 lod_switch_cells[3];  /* recurse into level 4/8/16 children when the block is closer than this
                                 (cells, xy distance); default {5, 8, 32} (was {8, 16, 32}; HARDWARE A/B). T-L1: any value is safe: blocks
                                 above L4 that overlap the loaded cells always split (world/lod_select.h) */
    f32 lod_radius_cells;     /* T-L1: 0 (default) = LOD roots are the L32 blocks over the converted grid; > 0 = every
                                 L32 block whose nearest xy distance is below this (cells), i.e. LOD beyond the grid */
    f32 lod_obj_radius_cells; /* > 0: decouple L16 .bto object LOD from L32 .btr splitting out to this distance (cells) */
    u32 update_every;         /* default 1; outside, streaming and distant-land choices are made every so many updates (a jump: at once) */
    u32 lod_linger_frames;    /* unselected LOD blocks are released after this many updates */
    u32 max_lod_active;       /* default 512 */
    u32 max_cells;            /* cell slots; 0 = derived from radii */
    u32 cell_heap_bytes;      /* CPU memory for OSKC payloads + SoA; default 12 MB */
    u32 max_cell_requests;    /* concurrent OSKC reads; default 4 */
    u32 max_refs_per_cell;    /* scratch size; default 8192 (<= 65532) */
    f32 min_screen_px;        /* size culling: projected radius threshold in pixels; default 1.0 */
    f32 viewport_height;      /* default 544 */
    u32 cell_stream_priority; /* stream priority for OSKC reads (above res stream_priority_base) */
    u32 batches_enabled;      /* O1: draw OSKC static batches (osk/world.h v1.4) instead of their refs; default 1 */
    u32 batch_lod_enabled;    /* O1: use a batch's simplified mesh beyond OskCellBatch.lod_distance; default 1 */
    /* W2: contract v1.4 landscape data (world_landscape.c). Synthetic meshes (world/synth_mesh.h) are created
     * through `gpu`; NULL disables tree LOD and water planes. */
    const OskGpuApi *gpu;
    u32 tree_lod_enabled;     /* default 1: OSKB tree billboards (OskWorldLodEntry kind 2) */
    f32 tree_lod_cells;       /* load full-density 4x4 tree LOD blocks closer than this (cells, xy); default 16 */
    f32 tree_far_cells;       /* > tree_lod_cells: merged thinned 16x16 far tree super-blocks out to this (cells); 0 = off */
    f32 tree_far_density;     /* fraction of trees kept in far 16x16 super-blocks (default 0.30) */
    u32 water_enabled;        /* default 1: cell water planes with OSKQ water types */
    u32 landscape_heap_bytes; /* staging heap for OSKB reads; default 512 KB */
    /* T-S1: appearance of streamed refs. A ref whose mesh just became drawable is scaled in about its sphere centre
     * over fade_frames updates (ease-out) when its radius <= fade_max_radius; larger refs, batches and LOD pop.
     * No alpha (alpha test/blend cost ~15x opaque fill on hardware). fade_frames 0 disables. The first
     * fade_grace_frames updates after osk_world_open* never fade (initial load). */
    u32 fade_frames;          /* default 8 (~0.27 s at 30 Hz) */
    f32 fade_max_radius;      /* default 160 units */
    u32 fade_grace_frames;    /* default 30 */
    u32 fade_unseen;          /* T-P5: 0 (default) = scale in only refs that would pop (seen while loading, or their cell
                                 just became ready in view); 1 = every ref the first time its mesh is drawable in view */
    /* T-O1 occlusion culling of exterior refs with the OSKO occluder table (osk/occluder.h, occluders.osk; absent =
     * off). Boxes inside large static refs are rasterised into a small depth buffer (world/occlusion.h); visible refs
     * hidden behind them are not emitted. occlusion_measure: emit them anyway and report them through
     * osk_world_occ_debug (HOST oracle). occlusion_lod_px: per-mesh LOD threshold of the renderer (T-E6, 0 = no LOD):
     * a box is skipped where LOD could move its contributors' surfaces by more than its inset. */
    u32 occlusion_enabled;    /* default 1 (read at init: loads the table if mounted; the app default is off, T-O1) */
    u32 occlusion_measure;    /* default 0 (read at init) */
    f32 occlusion_lod_px;     /* default 2.0 (= the renderer default, T-LOD2) */
    u32 occlusion_width, occlusion_height; /* occlusion buffer; default 128 x 72 (max 320 x 192) */
    /* T-W3: cells kept only by `hysteresis` (outside the wanted detail squares of the camera and the prediction)
     * stay resident but are not drawn and do not hide object LOD blocks, so what is drawn depends only on the
     * camera, not on where it came from (Skyrim uGridsToLoad 5 = detail_radius 2). 1 = draw them (pre-T-W3; HARDWARE
     * riverwood_bridge after the routes: up to 24 extra detail cells, +650 draws). Switch: host
     * OSK_WORLD_DRAW_KEEP_RING=1, Vita ux0:data/opensk/draw_keep_ring.txt (exists = 1). */
    u32 draw_keep_ring;       /* default 0 */
    /* T-GRIDHYST: the detail / terrain squares keep their centre cell until the camera is 1 cell (detail_radius >= 2) or
     * 0.75 cell (detail_radius 1) from its middle (Skyrim's loaded-grid recentre rule). Switch: host
     * OSK_WORLD_GRID_HYST=0, Vita ux0:data/opensk/world_grid_hyst.txt containing 0. */
    u32 grid_hyst;            /* default 1 */
    /* T-FADERANGE (clean-room behaviour report / 00472d50 + 00c6b620 + 00c6ba40: Skyrim's per-object fade range): an
     * exterior ref of world radius r has far = min(2048 * (N - 1) - r, 10 r) (what has a distant version: no end),
     * near = 0.6 far (near floor 500, raising far below 1000 to 1000), N = 5 (OSK_FADE_GRID); with k = fade_range *
     * fade_range_mult it stops being drawn beyond k (near + 0.7 (far - near)) (fade score 0.3) and comes back inside
     * k (near + 0.3 (far - near)) (score 0.7) — engine/world/lod_select.h osk_fade_range. HOST env OSK_WORLD_FADE_RANGE,
     * Vita ux0:data/opensk/world_fade_range.txt (a number: 0 = off, 1 = Skyrim's range). */
    f32 fade_range;           /* default 1 (cut at the far end); 0 = off */
    f32 fade_range_mult;      /* default 5 (fLODFadeOutMultObjects) */
    f32 lod_cover_timeout;    /* T-BLOTCH: s after a cell is ready + drawn when its LOD is hidden even if meshes still wait (2) */
    u32 range_fade_frames;    /* default 30 (non-zero): a ref coming back inside its range dissolves in linearly by Skyrim's
                               * min(dt / fFadeInTime 1.2 s, 0.1) per update (frame-rate independent); 0 = pops */
    /* T-WORLD: osk_world_open of a different exterior worldspace than the last one frees every cached residency item
     * (osk_res_drop_cached) once the old cells are released, so the new world starts from coalesced GPU pools.
     * Interiors and re-opening the same world keep the cache. Switch: host OSK_WORLD_KEEP_CACHE=1, Vita
     * ux0:data/opensk/world_keep_cache.txt (exists = keep). */
    u32 drop_cache_on_switch; /* default 1 */
    /* T-LODHOLE: how loaded cells hide object LOD (.bto blocks) and tree LOD. A cell "covers" its LOD only when it is
     * drawn (T-W3 wanted squares) AND every acquired mesh / static batch of it is drawable or failed (the T-R2 settle
     * test), so LOD stays visible (briefly doubled) while full detail streams in.
     *   0 = pre-T-LODHOLE: a whole object block hidden as soon as ANY of its cells is ready and drawn, tree LOD per
     *       ready cell (holes of up to 15 cells per L4 block around the detail square, and while cells stream)
     *   1 = per cell (default): fully covered blocks hidden; partly covered L4 blocks draw only uncovered cell ranges
     *       (legacy paks fall back to OskDrawItem.lod_cut); tree LOD hidden per covered cell
     *   2 = A/B control for the cut's GPU cost: as 1, but partly covered blocks drawn whole (doubled, no discard)
     *   3 = as 1, force the legacy fragment cut even with cell tables (A/B)
     * Switch: host OSK_LOD_CELL_HIDE=0|1|2|3, Vita ux0:data/opensk/lod_cell_hide.txt (first digit). */
    f32 lod_object_delay; /* v1.9: sim seconds after drawable/drawn, default 1.2; 0 = immediate A/B */
    u32 lod_cell_hide;        /* default 1 */
    /* T-FADERANGE parity: Skyrim's separate fade multipliers (fLODFadeOutMultObjects 5 = fade_range_mult, Items 3,
     * Actors 6). Items (pickable refs, see osk_world_set_ref_candidate_fn) use fade_range_mult * items / 5; actors are
     * drawn by the actor system, which can ask osk_world_fade_range_limit(radius, OSK_WORLD_FADE_ACTOR). */
    f32 fade_range_mult_items;  /* default 3 */
    f32 fade_range_mult_actors; /* default 6 */
    /* 0 (default): a ref out of range comes back at Skyrim's fade score 0.7 (osk_fade_range enter); (0, 1]: override, it
     * comes back inside range_hyst * its leave distance. */
    f32 range_hyst;
    /* 1 (default): a ref leaving its range dissolves out by min(dt / 2, 0.1) per update (Skyrim) instead of popping. */
    u32 range_fade_out;
} OskWorldConfig;

/* Fade-range categories for osk_world_fade_range_limit */
enum { OSK_WORLD_FADE_OBJECT = 0, OSK_WORLD_FADE_ITEM = 1, OSK_WORLD_FADE_ACTOR = 2 };
/* Distance beyond which an exterior thing of world radius `radius` of the given category is not drawn (Skyrim's fade
 * range with the category multiplier); 0 when fade ranges are off or the world is not exterior. */
f32 osk_world_fade_range_limit(f32 radius, int category);

/* ---- Zero-Cost World Parity (0.000 ms per-frame overhead) ----
 * 1. 9 Skyrim LE fade-node sub-context multipliers (Complex / City / Interior + SkyCell), selected once on cell enter.
 * 2. Camera FOV LOD scale C computed once per frame in view setup (1 multiply).
 * 3. fLODLandDropAmount (230) & fLandLOFadeSeconds (15) grid-origin transition offset (computed once on recenter).
 * 4. Event-driven per-tree-reference BTT hide tracking on full-detail ref load/unload (zero per-frame loop). */
typedef enum OskWorldFadeContext {
    OSK_FADE_CTX_DEFAULT  = 0,
    OSK_FADE_CTX_COMPLEX  = 1,
    OSK_FADE_CTX_CITY     = 2,
    OSK_FADE_CTX_INTERIOR = 3,
    OSK_FADE_CTX_SKYCELL  = 4
} OskWorldFadeContext;

typedef struct OskWorldFadeCtxMults {
    f32 obj_complex, item_complex, actor_complex;     /* fLODFadeOut*MultComplex (1.0) */
    f32 obj_city, item_city, actor_city;              /* fLODFadeOut*MultCity (1.0) */
    f32 obj_interior, item_interior, actor_interior;  /* fLODFadeOut*MultInterior (1.0) */
    f32 sky_cell;                                     /* fLODFadeOutMultSkyCell (1.0) */
} OskWorldFadeCtxMults;

void osk_world_fade_ctx_defaults(OskWorldFadeCtxMults *m);
void osk_world_set_fade_ctx_mults(const OskWorldFadeCtxMults *m);
/* Selects active fade-node sub-context ONCE on cell enter (0 per-frame cost). */
void osk_world_set_fade_context(OskWorldFadeContext ctx);
OskWorldFadeContext osk_world_fade_context(void);
void osk_world_active_fade_mults(f32 *out_obj, f32 *out_item, f32 *out_actor);

/* Camera FOV LOD scale C (1.0 at default 65 deg vertical FOV; < 1.0 when zoomed in). Updated once in view setup. */
f32 osk_world_camera_lod_scale(void);
/* Computes C from vertical projection scale proj_y = 1 / tan(fov_y / 2). */
f32 osk_world_compute_fov_lod_scale(f32 proj_y);

/* fLODLandDropAmount (default 230.0) & fLandLOFadeSeconds (default 15.0) grid-origin transition state. */
void osk_world_set_land_lod_params(f32 drop_amount, f32 fade_seconds);
void osk_world_lod_grid_origin(f32 out_origin[2], f32 *out_drop_amount, f32 *out_blend_t);

/* Event-driven per-tree-reference BTT hide tracking (call on full-detail tree ref load/unload; 0 per-frame cost). */
void osk_world_tree_ref_set_hidden(u32 ref_form_id, int hidden);
int osk_world_tree_ref_is_hidden(u32 ref_form_id);
u32 osk_world_tree_ref_hidden_count(void);
void osk_world_tree_ref_clear_hidden(void);

/* T-P5 pop-in attribution: each appear event (a ref visible before its mesh was drawable, see appear_* below) is split
 * into consecutive phases from the request timeline (OskResTimeline). Every boundary is clamped to >= the first-visible
 * time and to the previous boundary, so the phases sum exactly to the event's visible -> drawn time:
 *   RES_QUEUE  visible -> issue     pending in the residency manager (in-flight cap, issue cap per update, priority order,
 *                                   budget stalls)
 *   IO_QUEUE   issue -> read start  queued in the stream thread behind other reads
 *   IO_READ    read start -> end    device read (storage model on HOST)
 *   PUMP       read end -> callback waiting for osk_stream_pump on the main thread (frame boundary, pump budget)
 *   GATE       callback -> ready    GPU create done, textures not all resident yet (draw gate)
 *   DRAW       ready -> drawn       until the next osk_world_build_draws
 * Times in microseconds (wall clock of the running device). */
enum {
    OSK_AP_RES_QUEUE = 0, OSK_AP_IO_QUEUE, OSK_AP_IO_READ, OSK_AP_PUMP, OSK_AP_GATE, OSK_AP_DRAW, OSK_AP_PHASES
};
#define OSK_AP_HIST 9 /* total visible -> drawn ms: <16, <32, <64, <128, <256, <512, <1024, <2048, >= 2048 */
typedef struct OskWorldAppearPhases {
    u32 events;                    /* events with a timeline (subset of appear_events) */
    u32 frames_sum;                /* visible -> drawn frames */
    u64 total_us;                  /* visible -> drawn */
    u64 phase_us[OSK_AP_PHASES];
    u32 phase_max_us[OSK_AP_PHASES];
    u32 dominant[OSK_AP_PHASES];   /* events whose longest phase was this one */
    u32 hist[OSK_AP_HIST];
    u32 req_after_visible;         /* mesh first wanted after the ref was already visible (e.g. evicted, re-acquired) */
    u64 lead_us;                   /* sum over the others: visible time - want time (how early the request was made) */
    u32 at_cell_ready;             /* visible from the first build after its cell became ready */
    u64 cell_pre_us;               /* for those: cell ready - first time the loading cell's box was in view (estimate of
                                      the time the ref could have been on screen before its refs were known) */
    u32 faded;                     /* events followed by the vertex scale-in (fade_frames more frames to full size) */
} OskWorldAppearPhases;

typedef struct OskWorldStats {
    u32 cells_active;         /* slots in use */
    u32 cells_detail_ready;
    u32 cells_detail_queued;
    u32 cells_terrain;        /* terrain acquired */
    u32 cells_terrain_resident;
    u32 cell_loads;           /* total OSKC loads completed */
    u32 cell_unloads;
    u32 cell_heap_used;
    u32 cell_heap_stalls;     /* OSKC loads deferred: heap full */
    u32 pending_cell_requests;
    /* last build_draws */
    u32 cells_tested, cells_culled, cells_inside;
    u32 cells_ring_hidden;    /* T-W3: ready cells kept only by hysteresis, not drawn (last build_draws) */
    u32 refs_tested, refs_visible, refs_culled_frustum, refs_culled_size, refs_pending;
    u32 draws, draws_overflow, draws_terrain, draws_lod;
    u32 draws_cloud;          /* the weather's cloud banks (last build_draws) */
    u32 clouds_us;            /* finding and listing them */
    u32 draws_emit;           /* draws tinted by external emittance (last build_draws) */
    u32 billboards;           /* issue #4: billboard submeshes turned to the camera (last build_draws) */
    u32 refs_shaded;          /* refs drawn out of the sun (sunshade.osk) */
    u32 emit_batched;         /* cumulative: emittance refs inside static batches (drawn untinted) */
    u32 lod_active, lod_selected, lod_hidden, lod_culled;
    /* T-LODHOLE (last update / build): selected object LOD blocks partly covered by loaded cells, LOD draws emitted with
     * a cell cut, exterior cells whose full detail covers their LOD (drawn + every mesh drawable), and drawn ready cells
     * still streaming (LOD kept under them) */
    u32 lod_waiting; /* distant blocks in the view that are still being loaded */
    u32 lod_partial, lod_cut_draws, lod_cells_covered, lod_cells_streaming;
    u32 lod_hole_cells;       /* T-LODHOLE: cells of hidden object LOD blocks without drawable full detail (holes; > 0
                                 only with lod_cell_hide 0) */
    u32 build_us, update_us;  /* measured with the platform clock on the running device */
    u32 cells_with_ext;       /* ready cells that carry an OSKX side table */
    u32 ext_failures;         /* OSKX payloads missing/invalid although the cell flags announced one */
    u32 rooms_visible, rooms_total; /* interior room/portal culling (last build_draws, 0 when unused) */
    u32 refs_culled_room;
    u32 refs_culled_range;    /* T-FADERANGE: exterior refs beyond their Skyrim fade range (cfg.fade_range) */
    u32 refs_range_fading;    /* T-FADERANGE: refs scaling in after coming back inside their range */
    /* O1 static batches (last build_draws, except the two totals) */
    u32 batches_tested, batches_visible, batch_draws, batch_lod; /* batch_lod = visible batches drawn with the LOD */
    u32 refs_batched;         /* refs of tested cells represented by batches (not culled individually) */
    u32 batch_fallbacks;      /* total: batches whose mesh was missing/failed -> refs drawn individually */
    u32 batch_failures;       /* total: malformed batch tables ignored */
    /* W2 (last build_draws) */
    u32 refs_hidden_enable;   /* refs skipped: disabled through an enable parent or the ref state callback */
    u32 tree_blocks, tree_blocks_culled, tree_instances, tree_cells_hidden;
    u32 water_draws;
    /* T-S1 streaming readiness (last build_draws unless noted). "Objects" = refs, batches and LOD blocks. */
    u32 refs_placeholder;     /* objects drawn while a texture was still loading (white fallback): 0 with the gate */
    u32 refs_wait_tex;        /* visible objects hidden because their textures are loading (subset of refs_pending) */
    u32 refs_low_mip;         /* objects drawn with at least one texture at its low-res mip tail */
    u32 refs_fading;          /* refs drawn scaled-in */
    u32 scene_complete;       /* 1 = every visible object drawable and no cell/terrain load outstanding */
    u32 incomplete_ms;        /* current incomplete streak (wall clock), 0 when complete */
    u32 incomplete_frames;
    u32 last_complete_ms;     /* duration of the last incomplete streak that ended (time to scene complete) */
    u32 last_complete_frames;
    u32 complete_events;      /* total streaks that ended */
    /* appear latency (totals since init): refs (per cell mesh) that were visible before they were drawable; frames
     * from first visible to drawable. hist buckets: <2, <4, <8, <16, <32, <64, >=64 frames */
    u32 appear_events, appear_frames_sum, appear_frames_max;
    u32 appear_hist[7];
    u32 appear_big_events, appear_big_frames_sum, appear_big_frames_max; /* same, refs >= 8 px projected radius */
    /* T-P5 phase attribution of the appear events (totals since init): all refs, refs >= 8 px */
    OskWorldAppearPhases appear_ph, appear_ph_big;
    /* T-P5 cells whose (grid square x index z range) box was in the view frustum while their detail load was wanted
     * but not ready (refs unknown: nothing of the cell can draw): count, wait from first in view to ready (us) */
    u32 cell_late_events;
    u64 cell_late_us_sum;
    u32 cell_late_us_max;
    u32 fade_starts;          /* T-P5 totals: scale-ins started (refs <= fade_max_radius) */
    u32 fade_skipped_unseen;  /* first drawn at full size: the mesh was already drawable when the ref entered the view */
    /* T-R2 cell settle (totals since init): wall time from a cell's OSKC request to the first update where every mesh
     * it acquired is drawable (resident with its textures, or failed). cell_settle_ring holds the last 32 values (ms,
     * saturating), written at index cell_settle_events % 32 before the counter increments. */
    u32 cell_settle_events, cell_settle_ms_sum, cell_settle_ms_max;
    u32 cell_unload_unsettled; /* cells unloaded before they settled */
    u16 cell_settle_ring[32];
    /* T-O1 occlusion (last build_draws, except the table sizes and occ_stale_cells total) */
    u32 occ_boxes_considered; /* boxes of ready cells in view */
    u32 occ_boxes_used;       /* boxes rasterised (passed the runtime rules, on screen) */
    u32 occ_refs_tested;      /* drawable visible refs tested against the occlusion buffer */
    u32 occ_refs_culled;      /* refs hidden by occlusion (not emitted unless occlusion_measure) */
    u32 occ_draws_culled;     /* their draws (submeshes) */
    u32 occ_us;               /* occlusion CPU time: box raster + tests + deferred emission */
    u32 occ_table_cells, occ_table_boxes, occ_stale_cells;
    u32 occ_reject[9];        /* boxes by outcome: 0 used, 1 stale, 2 frame ref outside the frustum, 3 camera outside
                                 the slab, 4 camera in keep-out, 5 a contributor LOD level coarser than the inset is
                                 drawable, 6 contributor in view but not drawn, 7 off screen / near plane, 8 frame
                                 ref in view but not drawn (loading, fading, hidden, size-culled) */
    /* T-WORLD: last osk_world_open (exterior): wall time incl. a synchronous index read, OSKW payload size, derived
     * lookup tables (grid, LOD keys/order/z bounds) */
    u32 open_us, index_bytes, derived_bytes;
    const OskResStats *res;
    const OskStreamStats *stream;
} OskWorldStats;

void osk_world_default_config(OskWorldConfig *cfg);
/* How far things are loaded and drawn, from now on: cfg's radii, switch distances, tree reach, fade ranges, min_screen_px and
 * preload_halo (max_cells of the init has to hold the widest). */
void osk_world_set_reach(const OskWorldConfig *cfg);
OskResult osk_world_init(const OskWorldConfig *cfg);
void osk_world_shutdown(void);

/* Load-time: reads the OSKW index synchronously and starts grid streaming at the next update. */
OskResult osk_world_open(u64 world_key);
/* The map screen's view (world_map.c): a worldspace's distant terrain and mountains, and the clouds over them, as draws.
 * The world need not be open. Returns 0 until what is in view has loaded. */
int osk_world_map_draw(u32 world_form, OskFrameView *v, OskDrawList *out);
int osk_world_map_whole(void); /* everything of the last picture was there */
void osk_world_map_close(void);
/* A worldspace's distant blocks; the world need not be open (its index stays in memory). 0 = none. */
u32 osk_world_lod_blocks(u32 world_form, const OskWorldLodEntry **out);
/* Switches to a single interior cell (key osk_synth_key(OSK_ASSET_CELL, 0, form_id, 0)); no terrain/LOD. */
OskResult osk_world_open_interior(u32 cell_form_id);
/* Releases every cell/LOD reference (resources stay cached in the residency manager until evicted). */
void osk_world_close(void);
/* T-RT: the render thread is idle (core/frame.h): memory of unloaded cells is freed for real. Once per frame. */
void osk_world_render_idle(void);
void osk_world_idle_update(void); /* T-RTIDLE: after osk_render_sync, once a frame (no-op without a render thread) */

/* Streaming decisions for this frame. cam_vel in units/second (may be NULL). */
/* Simulation step for the next world update (default 1/30 for standalone callers). */
void osk_world_set_frame_dt(f32 dt);
void osk_world_cells_hurry(int on); /* behind a loading screen: what was read is unpacked at once, not a step per frame */
void osk_world_update(const f32 cam_pos[3], const f32 cam_vel[3]);
/* Visibility + LOD + sort keys. Appends to out (items[count..capacity)). Returns items appended. */
u32 osk_world_build_draws(const OskFrameView *view, OskDrawList *out);
/* Instead of osk_world_build_draws for a frame nobody is to see (a test run in fast forward): the next picture follows on
 * the last one. Without it everything in it would fade in anew, as after a gap. */
void osk_world_unseen(void);
/* Frustum-independent light-space shadow casters (static batches, refs, moved carts/props, swinging doors). */
#define OSK_WORLD_SH_MOVERS 1u
#define OSK_WORLD_SH_STATIC 2u
u32 osk_world_build_shadow_casters(const OskFrameView *view, f32 radius, OskDrawList *out);
u32 osk_world_build_shadow_casters_ex(const OskFrameView *view, f32 radius, OskDrawList *out, u32 flags);
const OskWorldStats *osk_world_stats(void);

/* Debug/test: 0 = not loaded, bit0 = terrain acquired, bit1 = detail (refs) ready. */
u32 osk_world_cell_state(s32 gx, s32 gy);

/* ---------------- cell data access (R1: collision, doors, lights) ----------------
 * A cell becomes "ready" when its OSKC payload AND (if the header sets OSK_CELLF_HAS_EXT, or the cell is an
 * interior) its OSKX side table (osk/cell_ext.h) are loaded. All pointers point into the cell payloads and
 * stay valid until the UNLOADING event for that cell (fired before the memory is released, also from
 * osk_world_close/open/open_interior). `id` is stable while the cell is loaded (slot + 1, reused later). */
typedef struct OskWorldCell {
    u32 id;
    u32 form_id;                     /* CELL form id */
    s32 grid_x, grid_y;              /* exterior grid; 0,0 for interiors */
    int interior;
    const OskCellHeader *hdr;
    const OskCellRef *refs;
    u32 ref_count;
    const u64 *mesh_keys;            /* OSK_ASSET_MESH keys, indexed by OskCellRef.mesh_index */
    u32 mesh_count;
    const OskCellLight *lights;
    u32 light_count;
    const OskCellExtHeader *ext;     /* NULL when the cell has no side table */
    const OskDoorLink *doors;
    u32 door_count;
    const OskCellLightExt *light_ext; /* parallel to lights (NULL if absent or count mismatch) */
    const OskCellPrim *prims;
    u32 prim_count;
    const u32 *links;
    u32 link_count;
} OskWorldCell;

enum { OSK_WORLD_CELL_READY = 1, OSK_WORLD_CELL_UNLOADING = 2 };
typedef void (*OskWorldCellListener)(void *user, int event, const OskWorldCell *cell);
/* One listener (the app). Called on the main thread from osk_stream_pump (READY) and from
 * osk_world_update/close (UNLOADING). Setting a listener does not replay already-ready cells. */
void osk_world_set_cell_listener(OskWorldCellListener fn, void *user);
/* Ready cell by id, NULL if not loaded. */
const OskWorldCell *osk_world_cell(u32 id);
/* Iteration: fills up to `max` pointers to ready cells, returns the count. */
u32 osk_world_ready_cells(const OskWorldCell **out, u32 max);
/* Loaded exterior cells drawn as terrain alone (their cell payload is not loaded): grid coordinates. */
u32 osk_world_terrain_only_cells(s16 (*xy)[2], u32 max);

/* 0 closed, 1 exterior, 2 interior. */
int osk_world_mode(void);
/* Exterior: world form id. Interior: interior cell form id. */
u32 osk_world_current_form(void);
/* World id used for terrain keys (WhiterunWorld uses Tamriel's LAND: OskWorldHeader.reserved[0] when
 * reserved[1] (PNAM) has bit 0). Equals osk_world_current_form() otherwise; 0 for interiors. */
u32 osk_world_terrain_world(void);
/* Exterior: the worldspace's WRLD DATA flags (OskWorldHeader.flags, OSK_WRLD_*); 0 for interiors. */
u32 osk_world_flags(void);
enum { OSK_WRLD_NO_SKY = 0x20u }; /* WRLD DATA: Blackreach, AlftandWorld, Labyrinthian, Brinewater Grotto */
/* 1 when (x, y) lies in a land quadrant the game does not draw (landhide.osk) in the open exterior world: an
 * OskCollisionHoleFn (osk_collision_set_hole_fn(col, osk_world_land_hole, NULL)), user unused. */
int osk_world_land_hole(void *user, f32 x, f32 y);
/* The water over and under (x, y) here, from cellwater.osk: the exterior cell's own and what is placed (ponds, creeks, the water of
 * caves). An OskCollisionWaterFn (osk_collision_set_water_fn(col, osk_world_water_surfaces, NULL)), user unused. */
u32 osk_world_water_surfaces(void *user, f32 x, f32 y, f32 z[8], u32 *open);
/* The WATR type of the water at (x, y) whose surface is at z (NULL: not known). */
const struct OskWaterType *osk_world_water_type(f32 x, f32 y, f32 z);
/* 1 when the cell containing pos (exterior) or the interior cell is ready (refs + OSKX). Exterior cells that
 * do not exist in the world index count as ready (nothing to load). */
int osk_world_ready_at(const f32 pos[3]);

/* Door picking: nearest door with an OskDoorLink whose reference sphere the ray (origin, unit dir) passes
 * through within `reach` units of the sphere surface. Returns the link (NULL none); optional outputs: the
 * door's OskCellRef, the owning cell id, the ray distance to the sphere centre's closest approach. */
const OskDoorLink *osk_world_pick_door(const f32 origin[3], const f32 dir[3], f32 reach, const OskCellRef **ref_out,
                                       u32 *cell_id_out, f32 *dist_out);
/* Looks up a door link by (cell id, ref index), e.g. from a collision ray owner. */
const OskDoorLink *osk_world_door_for_ref(u32 cell_id, u32 ref_index);

/* Up to `max` (<= 4) point lights from the ready cells for a camera at cam, ranked by estimated
 * contribution (luminance * fade * radius / distance) among lights whose radius reaches within
 * `range_pad` of the camera. Lights flagged off-by-default or negative (OSKX) are skipped.
 * out[i] = {x, y, z, radius, r, g, b, 0} with linear colour (sRGB 2.2 decode) * fade. */
u32 osk_world_pick_lights(const f32 cam[3], f32 range_pad, f32 out[][9], u32 max);
/* T-LIGHTFADE: the same ranking as candidates for osk_light_slots_update (world/light_slots.h), best first, at most
 * OSK_LSLOT_CAND. l[7] = 1 near, falling linearly to 0 over the last 40% of range_pad (where the light is dropped).
 * view_proj: only the lights whose sphere meets this view (NULL = all). */
struct OskLightCand;
u32 osk_world_light_candidates(const f32 cam[3], f32 range_pad, const f32 *view_proj, struct OskLightCand *out, u32 max);

/* Interior room/portal culling (OSK_PRIM_ROOM / OSK_PRIM_PORTAL). On by default; 0 disables. */
void osk_world_set_portal_culling(int enabled);
/* Form id of the room marker (REFR) around a point of the interior, the smallest of several; 0 = none. */
u32 osk_world_room_at(const f32 pos[3]);
/* Returns 1 if an interior sphere touches a visible room (or no room / exterior / culling off). */
int osk_world_room_visible_sphere(const f32 pos[3], f32 radius);

/* ---------------- reference enable state (W2, contract v1.4 XESP) ----------------
 * External state source (the app wires the quest system; world does not depend on it): return 1 when `form_id` is
 * disabled, 0 when enabled, -1 when unknown. Q3: both explicit answers override the converter's initial state and
 * enable-parent chains (scripts can Enable() initially-disabled persistent refs); -1 keeps them (see world_enable.c).
 * Called on the main thread from osk_world_update. */
typedef int (*OskWorldRefStateFn)(void *user, u32 form_id);
void osk_world_set_ref_state_fn(OskWorldRefStateFn fn, void *user);
/* T-GLITCH2: state of an XESP enable parent that is in no ready cell (same return values). Unlike the state callback
 * it answers for refs no script touched: the parent's own initial state (quest REFL table). Without it, or when it
 * answers -1, such a child keeps its own initial flag (before: Whiterun drew the intact and the Civil War destroyed
 * variant of ~90 refs on top of each other while their markers' cell was not loaded). */
void osk_world_set_ref_parent_fn(OskWorldRefStateFn fn, void *user);
/* The resolved state of any ref by form id (loaded or not): the script state, else its initial state from the parent
 * source; 1 = disabled, 0 = enabled, -1 = unknown. Signature of an OskWorldRefStateFn / OskNavRefStateFn (user unused). */
int osk_world_ref_form_state(void *user, u32 form_id);
/* Placed things that stand in for one from a levelled list (osk/actors.h 'XLIB'): asked for every reference of a cell as
 * it loads. what: 0 = it is what it is; else `base` (0 = nothing came of it: it is not there), its model and a guess at its
 * radius, and the cell's table has that from then on (OskCellRef, mesh_keys). Once the model is in, `bounds` hears the
 * sphere it really has. Arrows that lie about (osk/mesh.h OSK_STACK_KEY) stay what they are and get another model. */
typedef struct OskWorldStandIn { u32 base; f32 radius; u64 mesh; } OskWorldStandIn;
typedef int (*OskWorldStandInFn)(void *user, const OskCellRef *ref, u64 mesh, OskWorldStandIn *out); /* mesh: 0 = it has none */
typedef void (*OskWorldStandInBoundsFn)(void *user, u32 cell_id, u32 ref_index, const f32 sphere[4]);
/* A cell's payload is in, nothing of it is made yet: whoever keeps things about its references may put them right first. */
typedef void (*OskWorldCellComesFn)(void *user, const OskCellHeader *cell, const OskCellRef *refs);
void osk_world_set_stand_in_fns(OskWorldCellComesFn comes, OskWorldStandInFn what, OskWorldStandInBoundsFn bounds, void *user);
/* Plants that were picked, and look it (osk/mesh.h OSK_PICKED_KEY). picked: this reference was; gen: changes whenever one
 * was or has grown again, asked every frame. */
typedef int (*OskWorldPickedFn)(void *user, u32 ref);
typedef u32 (*OskWorldPickedGenFn)(void *user);
void osk_world_set_picked_fns(OskWorldPickedFn picked, OskWorldPickedGenFn gen, void *user);
int osk_world_ref_looks_picked(u32 ref); /* it is drawn so */
/* I1: extra refs for which the state callback is consulted besides persistent / enable-parent refs (pickable
 * items: taken refs report disabled). Evaluated once per ref when its cell becomes ready (and for loaded cells when
 * either callback is installed). Returns 0 or OSK_WORLD_CAND_*. */
enum { OSK_WORLD_CAND_ITEM = 1, /* drawn as far as the items fade (fade_range_mult_items) */
       OSK_WORLD_CAND_REF = 2   /* drawn as far as any other ref */ };
typedef int (*OskWorldRefCandidateFn)(void *user, const OskCellRef *ref);
void osk_world_set_ref_candidate_fn(OskWorldRefCandidateFn fn, void *user);
/* I1: re-evaluate the ref masks on the next osk_world_update (instead of waiting up to 30 updates). */
void osk_world_ref_state_changed(void);
/* Somebody has a word about these refs now (forms NULL: about any): loaded ones that were no candidates are asked about again. */
void osk_world_refs_turned(const u32 *forms, u32 n);
/* T-NEON2 (cpu_opt.txt / OSK_CPU_OPT): optional generation counter callback (e.g. osk_quest_enable_gen) + gate
 * (default OFF). When gated ON and a callback is installed, we_update skips the 30-frame periodic rescan while
 * the generation is unchanged and rescans immediately whenever it changes. */
typedef u32 (*OskWorldRefGenFn)(void *user);
/* The forms switched since this was asked last (0 = one that lies in no cell), at most max; more, or not known: a count above max
 * (all are judged again). Asked once whenever the generation has changed. */
typedef u32 (*OskWorldRefChangesFn)(void *user, u32 *forms, u32 max);
void osk_world_set_ref_changes_fn(OskWorldRefChangesFn fn, void *user);
/* References a script lets fade away: drawn as what leaves its fade range is (forms: kept by the caller, 0 = none). */
void osk_world_set_vanishing(const u32 *forms, u32 n);
void osk_world_set_ref_gen_fn(OskWorldRefGenFn fn, void *user);
void osk_world_enable_set_gen_gate(int on);
int osk_world_enable_gen_gate(void);
u32 osk_world_enable_eval_count(void);
/* The masks as of now, if the generation has moved on since they were made: for who asks osk_world_ref_enabled before the next
 * osk_world_update (the collision). */
void osk_world_enable_catch_up(void);
/* The refs of ready cells that appeared or went since this was asked last (the collision follows); 0xFFFFFFFF = too many to list. */
typedef struct OskWorldSwitched { u32 cell, ref; } OskWorldSwitched;
u32 osk_world_enable_switched(OskWorldSwitched *out, u32 max);
u32 osk_world_enable_judged(void);
/* 1 when the ref (cell id, OskCellRef index) is currently enabled (enable parents + state callback applied). */
int osk_world_ref_enabled(u32 cell_id, u32 ref_index);
void osk_world_late_trace_dump(void); /* OSK_LATE_TRACE (world.c): writes what it has and starts anew */
/* T-INTROVIS: refs a script moved (quest tethered carts, MoveTo props) are drawn at the given transform instead of their
 * placement (rot = REFR Euler radians, the placement's scale is kept). Replaces the list (max 32); call every frame
 * while it is not empty, with count 0 to clear. Only persistent refs of loaded cells are found. */
typedef struct OskWorldMovedRef { u32 form_id; f32 pos[3], rot[3]; } OskWorldMovedRef;
void osk_world_set_moved_refs(const OskWorldMovedRef *refs, u32 count);
/* Refs the physics moved (engine/app/app_physics.c): drawn at `world` (object -> world, the placement's scale included)
 * instead of their placement, which is hidden from the draws and the shadow casters. Keyed by ready cell id and
 * OskCellRef index; batched refs are ignored. Replaces the list; call every frame while it is not empty. */
#define OSK_WORLD_PHYS_REFS 256
typedef struct OskWorldPhysRef { u32 cell_id, ref_index; f32 world[12]; } OskWorldPhysRef;
void osk_world_set_phys_refs(const OskWorldPhysRef *refs, u32 count);
/* Doors that stand open or swing: each is drawn as these meshes instead of its placement, as soon as all of them are
 * loaded. Replaces the list (max OSK_WORLD_DOORS); call every frame. */
#define OSK_WORLD_DOORS 64
#define OSK_WORLD_DOOR_PARTS 13
typedef struct OskWorldDoorPart { u64 mesh; f32 world[12], sphere[4]; /* radius < 0: not seen now */ } OskWorldDoorPart;
/* Several entries may share a form_id, each with a `slot` of its own (a set piece's dozens of stones): they show, and the
 * reference itself goes, once all of them are in memory. `hold`: only kept in memory, for when it is needed. */
typedef struct OskWorldDoor { u32 form_id, base_form_id, parts; u8 wall /* not a DOOR */, slot, hold, pad; OskWorldDoorPart part[OSK_WORLD_DOOR_PARTS]; } OskWorldDoor;
void osk_world_set_doors(const OskWorldDoor *doors, u32 count);
/* How much of the sun a thing a script moved loses where it is now (0 none, 255 all); NULL = it stands in full sun. */
void osk_world_set_sun_probe(u8 (*fn)(u32 key, const f32 p[3]));
/* OSKQ water table of the open world (interiors.osk table for interiors), NULL when absent. Valid until the next
 * osk_world_open/open_interior/close. The app hands it to the renderer (osk_gfx_set_water_types). */
const OskWaterHeader *osk_world_water_table(void);

/* T-O1 occlusion (measure mode): world matrices + GPU mesh handles of the refs the occlusion test hid in the last
 * build_draws. Returns the count; pointers valid until the next build. */
u32 osk_world_occ_debug(const f32 *const **worlds, const u32 **meshes);
/* T-O1: runtime switch (gpu_matrix variant occlusion_off); takes effect at the next build_draws. */
void osk_world_set_occlusion(int enabled);
/* T-PVS: precomputed visibility (osk/pvs.h, used when pvs.osk is mounted; default on). pvs.txt 0 / OSK_PVS=0 = off. */
void osk_world_set_pvs(int enabled);

/* T-NEON2 (Plan #8, default OFF, occ_neon.txt / OSK_OCC_NEON): NEON software triangle + terrain occlusion
 * (osk/occmesh.h, occmesh.osk). Call before osk_world_init() (or toggle at runtime once loaded). */
void osk_world_set_occ_neon(int enabled);
/* T-CORE3: the occ_neon test on a thread of its own with that OSK_CORE_* affinity (0 = off): the game thread never waits, the
 * answer removes draws from the next frame on and is dropped when the camera has moved away from it. Needs occmesh.osk;
 * off while occ_neon is on. Call before osk_world_init(). */
void osk_world_set_occ_async(u32 core_mask);
/* 1 = nobody sees the picture (loading): a test now and then, its core makes the shapes of the new place instead (osk_res_set_occluders). */
void osk_world_set_occ_rest(int rest);
int osk_world_occ_neon_active(void);
int osk_world_occ_neon_test_aabb(const f32 mn[3], const f32 mx[3]);

/* T-NEON2 (cpu_opt.txt / OSK_CPU_OPT): single NEON->ARM lane transfer in world/cull.c (default OFF). */
void osk_cull_set_single_transfer(int on);
int osk_cull_single_transfer(void);

/* External emittance (osk/emittance.h, world_emit.c): `payload` (OSK_EMIT_KEY_PATH entry) must outlive the world;
 * NULL clears. Returns the ref count, -1 when invalid. Cells parsed afterwards tint the draws of listed refs
 * (OskDrawItem.tint). osk_world_emit_update blends the curves with the time-of-day weights (sunrise, day, sunset,
 * night; env OskEnvState.tod_weight) once per frame. lookup: current rgb + [3] = 255, NULL = not listed. */
int osk_world_emit_set(const void *payload, u32 size);
u32 osk_world_emit_count(void);
void osk_world_emit_update(const f32 tod_weight[4]);
const u8 *osk_world_emit_lookup(u32 ref_form_id);
s32 osk_world_emit_curve_index(u32 ref_form_id); /* -1 = not listed; O(1) lookup via osk_world_emit_curve_color */
const u8 *osk_world_emit_curve_color(u32 curve);
/* Weather clouds (osk/env.h OSK_ENV_CLOUDS_KEY_PATH, world_clouds.c): the cloud banks around the mountains, there at any
 * distance, each while the weather lists it. `payload` must outlive the world, NULL clears; returns their number, -1 =
 * invalid. _update, once a frame: the weather, the one before, how far it has come (0..1) and its sky statics colour. */
int osk_world_clouds_set(const void *payload, u32 size);
void osk_world_clouds_update(u32 weather, u32 previous, f32 share, const f32 rgb[3]);
extern int g_osk_world_clouds; /* 0: the cloud banks around the mountains are not drawn, a known cut (HANDOFF.md); the settings' "Mountain Clouds" */
u32 osk_world_cloud_count(void);
/* A placed reference: its kind (_color: what tints it now, [3] = 0: not drawn), -1 = no cloud. Those drawn by the layer
 * itself get a kind that is never drawn. */
s32 osk_world_cloud_kind(u32 base_form_id, u16 ref_flags);
const u8 *osk_world_cloud_color(u32 kind);
#define OSK_WORLD_CLOUD_CURVES 0x4000u /* + the kind: the curve of such a reference */
s32 osk_world_emit_ref_curve(u32 ref_form_id, u32 base_form_id, u16 ref_flags); /* its cloud's, else its emittance's, else -1 */
const u8 *osk_world_emit_light(u32 ref_form_id); /* a placed light whose colour follows an XEMI target, else NULL */

/* T-SNOW projected snow (osk/snow.h, world_snow.c): `payload` (OSK_SNOW_KEY_PATH entry) must outlive the world; NULL = none.
 * Returns the STAT count, -1 = invalid (no snow). Set before the first cell is parsed: cells read it as they load. _ramps:
 * (ramp_scale, ramp_bias, colour, glows) per parameter index, for osk_gfx_set_snow. _lookup: OskDrawItem.snow of a base form (0 = none). */
int osk_world_snow_set(const void *payload, u32 size);
u32 osk_world_snow_count(void);
const f32 (*osk_world_snow_ramps(u32 *count))[4];
u8 osk_world_snow_lookup(u32 base_form_id);

/* osk/sunshade.h (OSK_SUNSHADE_KEY_PATH), the same way: the references the sun does not reach; returns how many. _lookup:
 * OskSunShade bits of a reference, 0 = all in the sun. */
int osk_world_shade_set(const void *payload, u32 size);
u32 osk_world_shade_lookup(u32 form_id);

/* osk/sunshade.h OSK_SUNVERTS, the same shade per vertex for what is near: read by the world as the camera moves, into
 * memory of the renderer. alloc returns a block (1..63, 0 = none left), write fills it. Not set = not used. */
typedef struct OskWorldSunVertsGpu {
    u32 (*alloc)(u32 bytes);
    void (*write)(u32 block, u32 at, const void *data, u32 bytes);
    void (*free)(u32 block);
} OskWorldSunVertsGpu;
void osk_world_set_sunverts_gpu(const OskWorldSunVertsGpu *gpu);
/* world's own */
void w_sunverts_update(u32 world, const f32 *cam); /* a frame; world 0 = indoors */
void w_sunverts_close(void);
const void *w_sunverts_cell(s32 gx, s32 gy); /* opaque ready SvCell* for (gx,gy), or NULL */
u32 w_sunverts_find_in(const void *cell, u32 form, u64 mesh);
u32 w_sunverts_find(s32 gx, s32 gy, u32 form, u64 mesh); /* OskDrawItem.sun_verts of a reference, 0 = none */

#ifdef __cplusplus
}
#endif
#endif
