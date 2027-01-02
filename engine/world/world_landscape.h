/* engine/world internals for contract v1.4 landscape data (W2): tree LOD billboards (OSKB), cell water planes
 * (OSKQ water types) and XESP enable parents. Kept out of world.c so the cell/draw code there stays small; world.c
 * calls these hooks. Main thread only. */
#ifndef OSK_WORLD_LANDSCAPE_H
#define OSK_WORLD_LANDSCAPE_H

#include "world/cull.h"
#include "world/world.h"

/* ---- tree LOD + water (world_landscape.c) ---- */
OskResult wl_init(const OskWorldConfig *cfg);
void wl_set_reach(const OskWorldConfig *cfg); /* the trees' distances, from now on */
void wl_shutdown(void);
/* hdr = the world index (NULL for interiors), lod_world = world whose LOD keys the entries use. */
void wl_open(const OskWorldHeader *hdr, const OskWorldLodEntry *lods, u32 world_form, int interior);
void wl_close(void);
void wl_update(const f32 cam[3], u32 frame);
/* Appends tree LOD and water draws (tree cells whose full detail covers their LOD are skipped, w_cell_hides_lod). */
void wl_build_draws(const OskFrameView *v, const OskFrustum *fr, OskDrawList *out, OskWorldStats *st);
/* Tree LOD instances left out as disabled refs (OSKB ref_form_id table + we_ref_state), cumulative since wl_init. */
u32 wl_tree_lod_hidden(void);
/* world.c, T-LODHOLE: the exterior cell (x, y) hides its tree LOD: drawn + every mesh drawable (lod_cell_hide 1/2), or
 * ready (0, pre-T-LODHOLE). */
int w_cell_hides_lod(s32 x, s32 y);
/* world.c: complementary IGN fade-out opacity for a cell transitioning from tree LOD to full-detail trees:
 * 0 = full opaque tree LOD, 1..254 = outgoing IGN dissolve alpha, 255 = fully hidden (replaced by 3D trees). */
u8 w_cell_lod_fade(s32 x, s32 y);
/* world.c: 1 if LOD table entry `entry` with AABB [bmin, bmax] is occluded (PVS / NEON / Core-3 OA). */
int w_lod_occluded(u32 entry, const f32 bmin[3], const f32 bmax[3]);
/* world.c: 1 if a far horizon block (> 16 cells) lies strictly below the conservative nearby terrain ridge. */
int w_horizon_occluded(const f32 bmin[3], const f32 bmax[3]);
/* world.c: the draws of a distant mesh. Returns 1 when drawable. */
int w_emit_lod(OskDrawList *out, OskResMesh m, const f32 *world, f32 dist, const OskFrameView *v, u8 level);

/* ---- enable parents + external ref state (world_enable.c) ---- */
OskResult we_init(u32 max_cells);
void we_shutdown(void);
void we_cell_event(u32 cell_id, const OskWorldCell *c, int ready, u32 payload_size);
void we_update(u32 frame);
/* Per cell id: hidden flag per OskCellRef index, NULL when nothing in the cell is hidden. */
const u8 *we_mask(u32 cell_id);
u32 we_hidden_count(void);
const u8 *we_cand(u32 cell_id); /* per OskCellRef index: 0 = no candidate, 1 = candidate, 2 = pickable item; or NULL */
int we_ref_candidate(const OskCellRef *ref);
int we_ref_off(u32 cell_id, u32 ref_index); /* 1 = the ref is disabled now (its own state, its enable parent or a script) */
int we_has_state_fn(void); /* Q3: an external ref state source is installed (persistent disabled refs may appear) */
/* State of a ref that need not be in a loaded cell (tree LOD instances): the script state, else the resolved initial
 * state from the parent source; 1 = disabled, 0 = enabled, -1 = unknown. we_ref_state_known: either source installed. */
int we_ref_state(u32 form_id);
int we_ref_state_known(void);
int we_enable_gen(u32 *out);

#endif
