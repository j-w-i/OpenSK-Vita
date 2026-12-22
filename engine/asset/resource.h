/* Residency manager over OskGpuApi (engine/asset, owner D).
 *
 * key -> handle table (open addressing) for meshes, textures and terrain. Each resource has a
 * refcount, a state and a per-frame priority; osk_res_update() issues stream requests in priority
 * order under per-type byte budgets, evicting least-recently-released unreferenced resources (LRU).
 *
 * Handles: OskResHandle = index:20 | generation:12 (0 = invalid). Stale handles are detected.
 *
 * Priority (HIGHER = more important) is a projected-size metric; use osk_res_priority(). A mesh
 * propagates its priority to its textures each time it is touched.
 *
 * Texture dependencies. A mesh payload is read in place into GPU memory; on completion its
 * OskMaterial table is scanned and every referenced texture is acquired (the mesh holds one
 * reference per material slot, so a texture can never be evicted while a mesh that may be bound
 * to it is alive). Two binding modes:
 *  - v1 contract (cfg.ext all NULL): the mesh is created once all its textures are resident or
 *    failed, or after tex_wait_frames (then missing textures are bound as 0 = renderer default and
 *    stay so until the mesh is reloaded). Mip-tail streaming is disabled (handles must stay stable).
 *  - late binding (cfg.ext.mesh_set_textures / terrain_set_textures, proposed OskGpuApi addition):
 *    the mesh is created as soon as its payload is resident with whatever textures are ready
 *    (0 = placeholder); when a texture becomes resident, is upgraded to full resolution, or changes
 *    handle, every resident mesh/terrain using it is rebound in osk_res_update(). Mip-tail-first
 *    loading is enabled: a texture first loads only mips whose size <= tex_tail_max_dim, then
 *    upgrades to the full chain once its priority reaches tex_upgrade_priority.
 *
 * Draw readiness gate (T-S1, default on): a resident mesh/terrain is not reported drawable (osk_res_mesh_gpu,
 * osk_res_terrain_gpu, osk_res_mesh_draw_info return 0) until every texture it references is resident (a mip tail
 * counts) or failed, so the renderer's white fallback never shows for a texture that is still streaming.
 *
 * Mip-tail sidecar (T-S1, osk/textail.h): when a mounted pak holds the OSTT entry (textures_tail.osk), it is read
 * once at init (~2.4 MB CPU memory) and every texture acquire creates the texture from its 16x16 tail at once (memcpy,
 * no storage read). Better levels are then read in priority order (progressive mips: only the levels the projected
 * size needs, one contiguous range at the end of the payload, see tex_dim_per_priority; upgrades queue behind reads
 * that make objects drawable); under texture budget pressure low-priority textures are downgraded back to their
 * tail (screen-importance eviction) before an upgrade is refused. Without the sidecar the header + tail read path
 * above is used.
 *
 * Request order: pending requests are issued by priority decayed with the frames since their last touch (refs that
 * left the view lose to visible ones; see stale_decay_frames).
 *
 * Memory: all tables are allocated in osk_res_init(); per-mesh draw info and dependency lists come
 * from a fixed CPU heap (meta_heap_bytes). No heap traffic from acquire/touch/update. Main thread only.
 */
#ifndef OSK_ASSET_RESOURCE_H
#define OSK_ASSET_RESOURCE_H

#include "common/gpu_api.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef u32 OskResHandle;
typedef OskResHandle OskResMesh;
typedef OskResHandle OskResTexture;
typedef OskResHandle OskResTerrain;

typedef enum OskResType { OSK_RES_MESH = 0, OSK_RES_TEXTURE = 1, OSK_RES_TERRAIN = 2, OSK_RES_TYPE_COUNT = 3 } OskResType;

typedef enum OskResState {
    OSK_RES_UNLOADED = 0, /* wanted, request not issued yet (waiting for budget/IO slot) */
    OSK_RES_QUEUED = 1,   /* stream request issued */
    OSK_RES_LOADING = 2,  /* payload resident, waiting for texture dependencies before gpu create (v1 mode) */
    OSK_RES_RESIDENT = 3,
    OSK_RES_EVICTING = 4, /* released while its read was in flight; freed when the read completes */
    OSK_RES_FAILED = 5    /* missing key / bad payload / gpu create failed; gpu handle stays 0 */
} OskResState;

/* Proposed OskGpuApi v2 additions (see final report "Interface change requests"). Main thread only.
 * After the call the renderer must use the new handles for every subsequently submitted draw. */
typedef struct OskResGpuExt {
    void (*mesh_set_textures)(void *user, OskGpuMesh mesh, const OskMaterialTextures *textures);
    void (*terrain_set_textures)(void *user, OskGpuMesh terrain, const OskGpuTexture layer_tex[4][5]);
} OskResGpuExt;

typedef struct OskResConfig {
    const OskGpuApi *gpu;
    OskResGpuExt ext;            /* optional; all NULL = v1 contract */
    u32 max_resources;           /* slots (<= 1<<20); default 8192 */
    u32 budget[OSK_RES_TYPE_COUNT]; /* payload bytes per type */
    u32 max_in_flight;           /* outstanding stream requests issued by the residency manager */
    u32 max_issue_per_update;    /* <= 32 */
    u32 max_evict_per_update;
    u32 meta_heap_bytes;         /* CPU memory for per-mesh draw info + dependency lists */
    u32 max_tex_headers;         /* cached OSKT headers for mip-tail streaming */
    u32 tex_tail_max_dim;        /* 0 disables mip-tail loading */
    f32 tex_upgrade_priority;    /* tail -> full when priority >= this */
    u32 tex_wait_frames;         /* v1 mode: max frames a mesh waits for its textures */
    u32 stream_priority_base;    /* added to every stream priority (lets world cells outrank meshes) */
    /* T-S1 */
    u32 draw_gate;               /* 1 (default): not drawable until all texture deps are resident/failed */
    f32 tail_upgrade_priority;   /* sidecar tails: no upgrade read below this priority (default 2) */
    f32 tex_dim_per_priority;    /* progressive mips: wanted level = smallest with max(w,h) >= priority * this
                                    (default 8; priority = projected radius px x slot weight); 0 = full chains */
    f32 stale_decay_frames;      /* issue order: priority * max(0.25, 1 / (1 + age / this)); 0 disables (default 8) */
    /* T-P5 pop-in latency */
    f32 visible_boost;           /* issue + stream order weight of reads that make an on-screen object drawable (touched in
                                    the last update), vs 1 for prefetch and 0.25 for texture upgrades (default 64; 1 = off) */
    u32 max_upgrades_in_flight;  /* texture upgrade reads outstanding at once (default 4; 0 = no cap) */
    u32 max_upgrades_idle;       /* the same limit while no read that makes something drawable is pending or in flight */
    u32 shared_mesh_texture;     /* T-WORLD: 1 (default) = mesh and texture share budget[MESH] + budget[TEXTURE]; a type
                                    may exceed its own by up to 1/4 of the other's (both live in the same renderer pools) */
} OskResConfig;

/* Cached per-submesh draw info (CPU side, so visibility never reads GPU memory). */
typedef struct OskResSubmeshInfo {
    u32 material_sort; /* 30-bit grouping id for OskDrawItem sort keys (diffuse texture identity) */
    u16 submesh;
    u8 pass;           /* OskPass derived from material flags */
    u8 shader;         /* OskShaderClass */
    u8 no_sun;         /* OSK_SUBMESH_NO_SUN */
    u8 billboard;      /* osk/mesh.h [v1.10]: 1 + index into osk_res_mesh_billboards(), 0 = drawn as stored */
    u8 pad[2];
} OskResSubmeshInfo;

typedef struct OskResTypeStats {
    u32 resident_count;
    u32 resident_bytes;
    u32 in_flight_bytes;
    u32 budget_bytes;
    u32 evictions;
    u32 loads;
} OskResTypeStats;

typedef struct OskResStats {
    OskResTypeStats type[OSK_RES_TYPE_COUNT];
    u32 slots_used;
    u32 pending;          /* wanted, not yet issued */
    u32 in_flight;        /* stream requests outstanding */
    u32 waiting_deps;     /* meshes/terrain payload-resident, waiting for textures (v1 mode) */
    u32 failures;
    u32 tex_tail_resident;
    u32 tex_upgrades;
    u32 rebinds;          /* set_textures calls */
    u32 budget_stalls;    /* issue attempts blocked by budget or a full renderer heap this update */
    u32 meta_heap_used;
    u32 gpu_alloc_failures; /* total: the renderer's *_alloc returned NULL although the budget allowed it
                               (GPU heap exhausted/fragmented); also counted in budget_stalls */
    /* T-S1 */
    u32 gate_waiting;       /* resident meshes/terrain held back by the draw gate (textures still loading) */
    u32 tail_entries;       /* sidecar entries loaded (0 = no textures_tail.osk) */
    u32 tail_bytes;         /* sidecar CPU memory */
    u32 tail_hits;          /* total textures created from a sidecar tail (no storage read) */
    u32 tail_stale;         /* total sidecar entries rejected: the mounted pak entry differs (rebuild the sidecar) */
    u32 tex_downgrades;     /* total full textures dropped back to their tail under budget pressure */
    u32 requests_issued;    /* total stream requests issued by the residency manager */
    /* T-P5: main-thread cost of creating resources in completion callbacks (renderer *_create + dependency acquire),
     * totals since init */
    u32 creates;
    u32 create_us_total, create_us_max;
    u32 upgrades_in_flight;      /* T-P5: texture upgrade reads outstanding now (<= max_upgrades_in_flight) */
    u32 budget_borrows;          /* T-WORLD total: issues admitted over their own type budget (shared_mesh_texture) */
    u32 cache_drops;             /* T-WORLD total: cached items freed by osk_res_drop_cached (world switches) */
    /* T-ALPHA atsolid.osk */
    u32 at_solid_entries;        /* sidecar meshes loaded (0 = no sidecar or at_solid off) */
    u32 at_solid_meshes;         /* total mesh payloads patched */
    u32 at_solid_materials;      /* total materials turned opaque */
    u32 at_solid_stale;          /* total entries rejected: the mounted mesh entry differs (rebuild the sidecar) */
    /* T-LODSNOW lodsnow.osk (totals) */
    u32 lod_snow_meshes;         /* object-LOD payloads patched */
    u32 lodsnow_vertices;       /* vertices of those that have snow */
    u32 lod_snow_stale;          /* entries rejected: the mounted mesh differs (rebuild with osk-lodsnow) */
    /* T-ACTORLOD actorlod.osk (totals) */
    u32 actor_lod_meshes;        /* skinned meshes that got reduced-detail levels */
    u32 actor_lod_bytes;         /* bytes added to their allocations */
    u32 actor_lod_rejected;      /* entries ignored: stale, malformed or unreadable (full detail, as without the file) */
} OskResStats;

/* T-P5 request timeline of a mesh/terrain/texture slot (pop-in attribution). Times are the low 32 bits of
 * oskshim_time_us() with bit 0 forced to 1 (0 = not reached yet); differences are wrap-safe up to ~71 min.
 *   want     first acquire while not resident (or re-request after a cancelled read)
 *   issue    the residency manager issued the stream request (in-flight slot taken)
 *   io_start the IO thread started the device read; io_done it finished (HOST storage model included)
 *   cb       the completion callback ran on the main thread (payload resident, GPU object created)
 *   ready    drawable: every texture resident or failed (draw gate passed) */
typedef struct OskResTimeline {
    u32 want, issue, io_start, io_done, cb, ready;
} OskResTimeline;
/* Returns 1 and fills `out` for a live handle (fields not reached are 0). */
int osk_res_timeline(OskResHandle h, OskResTimeline *out);

/* Draw state of a mesh/terrain handle (T-S1): 0 = payload not resident (or failed/stale handle), 1 = payload resident
 * but some texture is still loading (drawing it now would show the placeholder), 2 = drawable with at least one
 * texture still at its low-resolution mip tail, 3 = drawable at full resolution. */
enum { OSK_RES_DRAW_NONE = 0, OSK_RES_DRAW_WAIT_TEX = 1, OSK_RES_DRAW_LOW_MIP = 2, OSK_RES_DRAW_FULL = 3 };

void osk_res_default_config(OskResConfig *cfg);
OskResult osk_res_init(const OskResConfig *cfg);
/* Destroys every GPU resource; waits for outstanding reads (pumps the stream). */
void osk_res_shutdown(void);

OskResMesh osk_res_mesh_acquire(u64 key, f32 priority);
OskResTexture osk_res_texture_acquire(u64 key, f32 priority);
OskResTerrain osk_res_terrain_acquire(u64 key, f32 priority);
void osk_res_release(OskResHandle h);
/* T-CHARGEN: mesh from a CPU-built OSKM payload (copied into a renderer allocation, textures acquired as usual).
 * Never cached or evicted; freed on its last release. `key` must be unused (e.g. a synthetic key per build).
 * Returns 0 when over budget (never at OSK_RES_PRIORITY_MUST and up) / out of slots / bad payload. */
#define OSK_RES_PRIORITY_MUST 1e5f
OskResMesh osk_res_mesh_from_memory(u64 key, const void *payload, u32 size, f32 priority);
/* Marks the resource as wanted this frame with `priority` (max over the frame is kept). */
void osk_res_touch(OskResHandle h, f32 priority);
/* The same for something not on screen (hidden behind walls): keeps it loaded, never counts as waited for. */
void osk_res_touch_ahead(OskResHandle h, f32 priority);

/* 0 unless RESIDENT. */
OskGpuMesh osk_res_mesh_gpu(OskResMesh h);
OskGpuTexture osk_res_texture_gpu(OskResTexture h);
OskGpuMesh osk_res_terrain_gpu(OskResTerrain h);
typedef struct OskResMeshOcc {
    const f32 *verts;
    const u16 *tris;
    u16 vert_count, tri_count;
    f32 area_score;
} OskResMeshOcc;
/* Runtime conservative opaque triangle occluder built from static meshes (0 if unavailable). */
int osk_res_mesh_occ(OskResMesh h, OskResMeshOcc *out);
/* Conservative 5x5 coarse occlusion heightfield built from the terrain payload when resident (NULL if unavailable). */
const f32 *osk_res_terrain_occ(OskResTerrain h, f32 *z_min, f32 *z_max);
/* Draw info for a resident mesh: returns the gpu handle (0 if not resident) and its submeshes.
 * sphere (optional) receives the object-space bounding sphere from the mesh header. */
OskGpuMesh osk_res_mesh_draw_info(OskResMesh h, const OskResSubmeshInfo **subs, u32 *count, f32 sphere[4]);
/* Combined draw/bounds/state query in a single slot lookup (hot world emit loop).
 * Always writes *draw_state_out (if non-NULL); returns gpu handle (0 if not drawable).
 * If drawable and bmin/bmax are non-NULL, copies the mesh's object-space AABB (sets *has_bounds if non-NULL). */
OskGpuMesh osk_res_mesh_emit_info(OskResMesh h, const OskResSubmeshInfo **subs, u32 *count,
                                  f32 bmin[3], f32 bmax[3], int *has_bounds, u32 *draw_state_out);
/* Combined touch + emit_info in a single slot_of() lookup (hot world ref loop). */
OskGpuMesh osk_res_mesh_touch_emit_info(OskResMesh h, f32 priority, int ahead, const OskResSubmeshInfo **subs,
                                        u32 *count, f32 bmin[3], f32 bmax[3], int *has_bounds, u32 *draw_state_out);
/* issue #4: the weapon-blood submeshes (osk/mesh.h OSK_SUBMESH_WEAPON_BLOOD) of a drawable mesh, which
 * osk_res_mesh_draw_info leaves out: their count (0 = none, *subs untouched). Drawn with the same gpu handle. */
u32 osk_res_mesh_blood_subs(OskResMesh h, const OskResSubmeshInfo **subs);
/* osk/mesh.h [v1.10] camera-facing frames of a resident mesh's billboard submeshes (CPU copy), NULL when it has none
 * (OskResSubmeshInfo.billboard indexes it). */
const OskMeshBillboard *osk_res_mesh_billboards(OskResMesh h, u32 *count);
/* T-L1: object-space AABB from the mesh header; 0 until the mesh's metadata is parsed. */
/* v1.9: metadata has a validated object LOD cell table. */
int osk_res_mesh_has_lod_cells(OskResMesh h);
int osk_res_mesh_bounds(OskResMesh h, f32 mn[3], f32 mx[3]);
OskResState osk_res_state(OskResHandle h);
u32 osk_res_texture_first_mip(OskResTexture h); /* resident base level (0 = full chain) */
u32 osk_res_draw_state(OskResHandle h);         /* OSK_RES_DRAW_* (ignores the draw gate setting) */
/* (Re)loads the mip-tail sidecar from the mounted paks (osk_res_init does this once). Returns entries loaded. */
u32 osk_res_load_tails(void);
/* T-ALPHA: (re)loads the atsolid.osk sidecar from the mounted paks (osk_res_init does this once): listed materials get the
 * OSK_MAT_AT_SOLID hint when their mesh payload arrives. Returns meshes loaded. */
u32 osk_res_load_atsolid(void);
/* T-LODSNOW (osk/lodsnow.h): loads lodsnow.osk from the mounted paks; it applies to the distant-object meshes loaded from
 * now on. mode 0 = off (as without the file), 1 = own normals only, 2 = and snow per vertex, 3 = snow per pixel (normal map). Returns meshes listed. */
u32 osk_res_load_lodsnow(u32 mode);
/* T-ACTORLOD (osk/actorlod.h): the mounted sidecar pak whose levels are attached to the skinned meshes loaded from now on
 * (a second async read per mesh, part of its GPU allocation); NULL = none, the default. The pak must stay mounted. */
struct OskPak;
void osk_res_set_actor_lod_pak(const struct OskPak *pak);

/* Per-frame: rebinding, dependency waits, eviction and request issue. Call after osk_stream_pump. */
void osk_res_update(void);
/* Defers GPU cancel/destroy calls triggered by osk_res_release() until osk_res_set_defer_gpu(0) (after osk_render_sync)
 * or osk_res_update(), preventing mid-frame render-thread stalls during parallel game-thread world/cell unloads. */
void osk_res_set_defer_gpu(int on);
/* T-WORLD: frees every cached (unreferenced, resident) mesh, terrain and texture at once; returns how many. Called on
 * an exterior worldspace switch: the old world's cache is mostly useless there, and evicting it piecemeal under
 * the budget leaves the GPU pools fragmented (EMULATOR: 12.8 MB CDRAM free, largest block 472 KB, 99 failed
 * allocations at WindhelmWorld after three Tamriel teleports). GPU memory is freed after the frame fence as usual. */
u32 osk_res_drop_cached(void);
const OskResStats *osk_res_stats(void);

/* Optional IO-thread precomputed mesh create hints (valid only during R.gpu->mesh_create on the main thread). */
typedef struct OskResMeshIoHint {
    const void *btr_cells;   /* OskMeshCellRange[btr_cell_count] pre-bucketed in place on IO thread (NULL = none) */
    u32 btr_cell_count;
    const u8 *skin_mw;       /* u8[skin_mw_count] pre-scanned max_weights (2 or 4, 0 = unscanned) */
    u32 skin_mw_count;
    void **skin_vb_ptr;      /* malloc'd bind-pose VB copy from cached IO buffer; renderer claims by nulling *skin_vb_ptr */
    u32 skin_vb_bytes;
    struct OskSkinView **skv_ptr;  /* asset/skin_view.h: a body's pieces against the view (NULL = none); claimed the same way */
    struct OskFxTrim **fx_ptr;     /* asset/fx_trim.h: haze that is partly transparent (NULL = none); claimed the same way */
    struct OskMeshRuns **runs_ptr; /* asset/mesh_runs.h: the mesh's index lists cut into runs (NULL = none); claimed like skin_vb_ptr */
} OskResMeshIoHint;
const OskResMeshIoHint *osk_res_mesh_io_hint(void);

/* Projected-radius priority: class_weight * radius * proj_scale / max(distance, radius, 1).
 * proj_scale = viewport_height / (2 * tan(fov_y / 2)) (~427 for 544 px and 65 deg). */
static inline f32 osk_res_priority(f32 distance, f32 radius, f32 proj_scale, f32 class_weight) {
    f32 d = distance > radius ? distance : radius;
    if (d < 1.0f) d = 1.0f;
    return class_weight * radius * proj_scale / d;
}

#ifdef __cplusplus
}
#endif
#endif
