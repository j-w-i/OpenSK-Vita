/* Runs of neighbouring triangles inside a static mesh, so that a draw can leave out the parts that lie outside the view.
 *
 * Meshes are only tested against the view as a whole; standing in a street or a hall, 35-57 % of the triangles sent to the
 * GPU were beyond the edge of the picture (osk-sim, OSK_OFFVIEW). When a mesh arrives, osk_mesh_runs_build cuts the index
 * list of each large submesh (and of its detail levels) into runs of OSK_RUN_TRIS triangles as they stand and keeps the box
 * of each run. The converter ordered the lists for the vertex cache, so the triangles of a run mostly lie together. (Sorting
 * them by place first leaves out a few percent more triangles, but computes more vertices and takes loading time.)
 * osk_mesh_runs_visible gives the index ranges of the runs that can be in the view. */
#ifndef OSK_ASSET_MESH_RUNS_H
#define OSK_ASSET_MESH_RUNS_H

#include <osk/mesh.h>
#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_RUN_TRIS 128u
#define OSK_RUN_MIN_TRIS (OSK_RUN_TRIS + OSK_RUN_TRIS / 2u) /* smaller lists stay whole: one run */

/* How far trees move in the wind, in the mesh's own units (osk_tree_sway: 1.1 along the normal at most); their boxes have it
 * around them. */
#define OSK_RUN_SWAY 1.2f

typedef struct OskMeshRun { /* box of a run in the mesh's quantised positions; its triangles follow from its place */
    s16 lo[3], hi[3];
} OskMeshRun;

typedef struct OskMeshRuns {
    u32 bytes;        /* of the whole block */
    u16 submeshes, levels; /* levels: 1 + detail levels */
    /* u32 first[levels * submeshes + 1]: the runs of (level, submesh) are run[first[k] .. first[k + 1]) (one =
     * the box of all of it), then OskMeshRun run[] */
} OskMeshRuns;

static inline const u32 *osk_mesh_runs_first(const OskMeshRuns *r) { return (const u32 *)(r + 1); }
static inline const OskMeshRun *osk_mesh_runs_run(const OskMeshRuns *r) {
    return (const OskMeshRun *)(osk_mesh_runs_first(r) + (u32)r->levels * r->submeshes + 1u);
}

/* The table for a whole, valid OSKM payload in cached memory (free() it), or NULL when the mesh is not static or its lists are
 * cut up already. IO thread. */
OskMeshRuns *osk_mesh_runs_build(const void *payload, u32 size);

/* The four sides of the view, inside = x*X + y*Y + z*Z + w > 0 (what lies behind the eye is beyond one of them). */
typedef struct OskRunView {
    f32 x[4], y[4], z[4], w[4];
} OskRunView;
/* In the world, once a frame; then for the quantised positions of one mesh in one place (world = row-major 3x4, NULL =
 * identity). */
void osk_run_sides(OskRunView *sides, const f32 view_proj[16]);
void osk_run_view(OskRunView *v, const OskRunView *sides, const f32 *world, const f32 pos_scale[3], const f32 pos_bias[3]);
/* A sphere in the world: 1 = inside all four sides, -1 = beyond one of them, 0 = its parts need a look. */
int osk_run_sphere(const OskRunView *sides, const f32 c[3], f32 r);
/* The same for a part of a sun shadow map: m = row-major 3x4 whose first two rows put a place of the mesh at -1..1 across the
 * map, rect = the part's x0, x1, y0, y1 there, half = units from the map's middle to its edge. */
void osk_run_view_rect(OskRunView *v, const f32 m[12], const f32 rect[4], f32 half, const f32 pos_scale[3], const f32 pos_bias[3]);

typedef struct OskRunSpan { u32 first, count; } OskRunSpan; /* indices, relative to the list's first */
/* Spans of the runs [0, n) of a list of index_count indices that can be in the view, neighbours joined; at most `cap` (the
 * last one then takes in the rest). Returns their number. */
int osk_mesh_runs_any(const OskRunView *v, const OskMeshRun *run, u32 n); /* 0 = none of them can be in the view */
u32 osk_mesh_runs_visible(const OskRunView *v, const OskMeshRun *run, u32 n, u32 index_count, OskRunSpan *out, u32 cap);
/* What of `spans` lies in the part [first, first + count) of the list, from the part's start; returns the number (at most
 * n). */
u32 osk_mesh_runs_part(const OskRunSpan *spans, u32 n, u32 first, u32 count, OskRunSpan *out);

#ifdef __cplusplus
}
#endif

#endif
