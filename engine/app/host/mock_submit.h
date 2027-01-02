/* osk-sim: replays a frame's draw list the way engine/gfx/vita/gfx_submit.c does (sort by key, redundant state
 * filtering) against the mock GPU's payloads, to estimate draws / texture binds / program changes / material
 * uniform-buffer binds / triangles on the HOST. Approximation (O1): the program id is derived from
 * (shader class, vertex format, alpha test, blend) instead of gfx's real program table, the normal-map unit is
 * bound for NORMAL_MAP / LIT_NM materials, terrain binds its 5 layer textures. Labelled HOST, not hardware. */
#ifndef OSK_APP_MOCK_SUBMIT_H
#define OSK_APP_MOCK_SUBMIT_H

#include "common/draw.h"
#include "common/gpu_api.h"
#include "gfx/gfx_governor.h"

typedef struct MockSubmitStats {
    u32 pl_draws; /* point-lit draws (before instancing / merging, like gfx ext.pl_draws) */
    u32 draws, triangles, texture_binds, program_changes, material_binds, state_changes;
    u32 terrain_draws, terrain_binds, lod_draws, lod_tris, ref_draws, ref_tris;
    u32 mesh_lod_draws[2], mesh_lod_tris_saved; /* T-E6 per-mesh LODs (osk/mesh.h v1.5) */
    OskGovStats gov;                            /* T-SPIKE frame-cost governor (gfx/gfx_governor.h) */
    u32 blk_builds;                             /* T-V3b block cache estimate: runs of drawn non-skinned mesh / terrain
                                                   items with the same (world, mesh) in producer order */
    u32 inst_draws, inst_items;                 /* T-M2 static instancing (OSK_INST, gfx_submit.c rule): instanced
                                                   draws and the items they drew; draws counts each instanced draw once */
    u32 matanim_evals;                          /* T-FXANIM: animated material blocks evaluated (one per drawn animated
                                                   mesh + submesh per frame, the gfx_matanim_ub rule; each is a distinct
                                                   material bind) */
    u32 matanim_ns;                             /* HOST CPU time of those evaluations (gfx/gfx_matanim.h, ns) */
    u32 lod_range_draws, lod_range_tris_skipped; /* v1.9 */
    u32 run_draws, run_tris_skipped; /* asset/mesh_runs.h: draw calls added, triangles outside the view left out */
    u32 lod_cut_draws, lod_cut_tris;            /* T-LODHOLE: LOD draws with a cell cut (gfx: the cut program twin,
                                                   a discard fragment program) and their triangles */
} MockSubmitStats;

/* Mock GPU hooks: remember a mesh/terrain payload and its texture handles. */
void mock_submit_mesh(u32 handle, const void *payload, const OskMaterialTextures *tex);
void mock_submit_mesh_textures(u32 handle, const OskMaterialTextures *tex);
void mock_submit_terrain(u32 handle, const void *payload, const OskGpuTexture lt[4][5]);
void mock_submit_forget(u32 handle);
/* T-E6: camera for the per-mesh LOD selection (gfx/gfx_meshlod.h, same rule as gfx_submit.c). NULL = full detail. */
void mock_submit_set_view(const OskFrameView *view);
/* T-O1 occlusion oracle: payload of a mock handle (kind 1 mesh, 2 terrain, 0 none) and an item's triangle count
 * after the per-mesh LOD choice mock_submit_frame makes. */
const void *mock_submit_payload(u32 handle, u32 *kind);
u32 mock_submit_item_tris(const OskDrawItem *it);
const OskMaterialTextures *mock_submit_textures(u32 handle); /* a mesh's, one per material */
/* Replays `list` (not modified). */
void mock_submit_frame(const OskDrawList *list, MockSubmitStats *out);
/* T-M3: quality profile renderer defaults (call before the first frame; OSK_MESH_LOD_PX / OSK_GOVERNOR still win):
 * per-mesh LOD threshold (px) and the frame-cost governor (budget <= 0 = off, base / max_px / lod_max 0 = default). */
void mock_submit_set_actor_lod(f32 px); /* T-ACTORLOD, osk_gfx_set_actor_lod */
void mock_submit_set_quality(f32 mesh_lod_px, f32 gov_budget_ms, f32 gov_base_ms, f32 gov_max_px, f32 gov_lod_max);
/* T-SPIKE: governor stats of the last mock_submit_frame. */
const OskGovStats *mock_submit_governor(void);
f32 mock_submit_gov_px(const OskDrawItem *it, const OskFrameView *view); /* what it counts for on screen, px; < 0: never left out */

#endif
