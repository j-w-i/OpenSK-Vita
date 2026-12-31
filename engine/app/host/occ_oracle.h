/* T-O1 HOST occlusion oracle (osk-sim only, HOST labels). A full-resolution (960x544) software depth reference of
 * the frame's opaque draws (terrain, opaque statics, object LOD; no alpha test, blend, skinned or effects), used to
 *  (a) measure how many static ref draws/triangles are hidden (0 visible pixels) and how many a perfect AABB test
 *      would cull (upper bounds for any occlusion culling);
 *  (b) check the runtime occlusion (engine/world/occlusion.c): refs the world culled as occluded (reported by
 *      osk_world_occ_debug in measure mode) are rasterised against the reference; any visible pixel = false cull.
 * Enabled with OSK_OCC_ORACLE=<every N frames>. */
#ifndef OSK_APP_OCC_ORACLE_H
#define OSK_APP_OCC_ORACLE_H

#include "common/draw.h"

typedef struct OccOracleResult {
    u32 frames;
    u32 refs, ref_draws, ref_tris;                /* static ref groups in the draw list */
    u32 hidden_refs, hidden_draws, hidden_tris;   /* 0 visible pixels at full resolution */
    u32 box_refs, box_draws, box_tris;            /* hidden by an exact full-resolution AABB test */
    u32 rt_refs, rt_draws, rt_tris;               /* culled by the runtime (measure mode) */
    u32 rt_false, rt_false_px, rt_false_px_max;   /* runtime culls with visible pixels (count, sum, max) */
    u32 rt_missing;                               /* culled refs the oracle could not find (no payload) */
    u32 occ_terrain_px;                           /* reference pixels covered by terrain/statics/LOD */
} OccOracleResult;

/* culled = world-matrix pointers + mesh handles of refs the runtime culled this frame (measure mode keeps them in
 * the list, so the oracle can rasterise them). */
void occ_oracle_frame(const OskDrawList *list, const OskFrameView *view, const f32 *const *culled_world,
                      const u32 *culled_mesh, u32 n_culled, OccOracleResult *acc);
/* What stands nearest in each pixel of a w x h picture (at most 960 x 544): 1/depth (0 = nothing) and the draw-list item. */
void occ_depth_frame(const OskDrawList *list, const OskFrameView *view, int w, int h, const f32 **z, const u32 **item);
void occ_void_frame(const OskDrawList *list, const OskFrameView *view, u32 frame);
void occ_oracle_print(const char *tag, const OccOracleResult *r);

#endif
