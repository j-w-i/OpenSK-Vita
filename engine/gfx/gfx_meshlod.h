/* Per-mesh LOD selection (T-E6, osk/mesh.h v1.5 OskMeshLodTable). Header-only and platform-independent so the Vita
 * renderer (gfx_submit.c) and osk-sim's mock submit (HOST counts) select exactly the same level.
 *
 * Level l + 1 may be drawn when its projected geometric error, error[l] * ref_scale * proj_scale / distance (distance to
 * the bounding sphere's surface, osk_meshlod_k), is below
 * `thr_px` (proj_scale = viewport_height / 2 / tan(fov_y / 2), pixels per unit at distance 1). Hysteresis: a draw
 * only moves to a coarser level when the error is below thr_px * (1 - OSK_MESHLOD_HYST), and stays at its level while
 * that level's error is below thr_px, so a camera hovering at a threshold does not flicker. Per-instance state lives in
 * a small direct-mapped cache keyed by (world matrix pointer, mesh handle); a collision only loses the hysteresis. */
#ifndef OSK_GFX_MESHLOD_H
#define OSK_GFX_MESHLOD_H

#include <math.h>
#include <osk/actorlod.h>
#include <osk/mesh.h>
#include <osk/mesh_cells.h>

#define OSK_MESHLOD_HYST 0.25f
#define OSK_LODBLK_PX 24.0f /* (48: cliffs missing; 16: twice the triangles this adds) a distant LOD block's level: its error on screen stays below this many pixels */
#define OSK_MESHLOD_CACHE 4096u /* power of two */

typedef struct OskMeshLodCache {
    u32 key[OSK_MESHLOD_CACHE];
    u8 level[OSK_MESHLOD_CACHE];
} OskMeshLodCache;

/* Finest level whose projected error is below `limit` (0 = full detail). */
static inline u32 osk_meshlod_pick(const f32 *err, u32 levels, f32 k, f32 limit) {
    u32 l = 0;
    for (u32 i = 0; i < levels; i++)
        if (err[i] * k < limit) l = i + 1;
    return l;
}

/* k = ref_scale * proj_scale / distance. prev = the instance's previous level (or ~0u for none). */
static inline u32 osk_meshlod_select(const f32 *err, u32 levels, f32 k, f32 thr_px, u32 prev) {
    if (!levels || !(thr_px > 0.0f)) return 0;
    u32 coarse = osk_meshlod_pick(err, levels, k, thr_px * (1.0f - OSK_MESHLOD_HYST));
    if (prev > levels) return coarse;           /* no history */
    if (coarse > prev) return coarse;           /* far enough past the threshold to coarsen */
    if (prev == 0 || err[prev - 1] * k < thr_px) return prev; /* current level still acceptable */
    return osk_meshlod_pick(err, levels, k, thr_px);
}

/* The level of a piece of somebody (k = osk_meshlod_k of it, thr_px = the people's threshold). Close up (128 units taller than
 * 200 px: who sits across from the player, whoever they speak to) only a level less than a pixel off will do; of the
 * ordinary ones none is. From there to 110 px none coarser than 1.3 units, which would show in the folds. Faces and eyes
 * keep their full detail down to 45 px. */
#define OSK_MESHLOD_CLEAN 1.3f
static inline u32 osk_meshlod_person(const f32 *err, u32 levels, f32 k, f32 thr_px, int face) {
    const f32 h = 128.0f * k;
    if (!levels || (face && h > 45.0f)) return 0;
    if (h > 200.0f) return err[0] * k < 1.0f ? 1u : 0u;
    u32 lv = osk_meshlod_select(err, levels, k, thr_px, ~0u);
    if (h >= 110.0f)
        while (lv > 1u && err[lv - 1u] > OSK_MESHLOD_CLEAN) lv--;
    return lv;
}

/* k for osk_meshlod_select: ref_scale * proj_scale / distance, where distance is from the camera to the nearest point of
 * the instance's bounding sphere (not its centre), so a large mesh seen from close to its surface keeps full detail.
 * W = object->world 3x4 row-major (NULL = identity); sphere = mesh-space bounding sphere (OskMeshHeader.sphere). */
static inline f32 osk_meshlod_k(const f32 *W, const f32 *sphere, const f32 *cam_pos, f32 proj_scale) {
    f32 c[3], s = 1.0f;
    if (W) {
        for (int k = 0; k < 3; k++) c[k] = W[k * 4] * sphere[0] + W[k * 4 + 1] * sphere[1] + W[k * 4 + 2] * sphere[2] + W[k * 4 + 3];
        f32 s2 = 0.0f; /* largest column length (conservative for non-uniform scale) */
        for (int k = 0; k < 3; k++) {
            f32 l2 = W[k] * W[k] + W[4 + k] * W[4 + k] + W[8 + k] * W[8 + k];
            if (l2 > s2) s2 = l2;
        }
        s = sqrtf(s2);
    } else {
        c[0] = sphere[0]; c[1] = sphere[1]; c[2] = sphere[2];
    }
    f32 dx = c[0] - cam_pos[0], dy = c[1] - cam_pos[1], dz = c[2] - cam_pos[2];
    f32 d = sqrtf(dx * dx + dy * dy + dz * dz) - (sphere[3] > 0.0f ? sphere[3] * s : 0.0f);
    if (d < 1.0f) d = 1.0f;
    return s * proj_scale / d;
}

/* osk_meshlod_k for a distant LOD block: the distance to its box instead of its sphere. A block is a wide flat square, so
 * its sphere reaches far past it and would call a block with its nearest edge 20000 units away "here". */
static inline f32 osk_meshlod_k_block(const f32 *W, const f32 *sphere, const f32 *bmin, const f32 *bmax, const f32 *cam_pos,
                                      f32 proj_scale) {
    const f32 ks = osk_meshlod_k(W, sphere, cam_pos, proj_scale);
    if (!(bmax[0] > bmin[0]) || !(bmax[1] > bmin[1])) return ks; /* no box */
    f32 d2 = 0.0f, s2 = W ? 0.0f : 1.0f;
    for (int k = 0; k < 3; k++) {
        f32 c = 0.0f, e = 0.0f;
        if (W) {
            c = W[k * 4 + 3];
            for (int a = 0; a < 3; a++) {
                c += W[k * 4 + a] * 0.5f * (bmin[a] + bmax[a]);
                e += fabsf(W[k * 4 + a]) * 0.5f * (bmax[a] - bmin[a]);
            }
            const f32 l2 = W[k] * W[k] + W[4 + k] * W[4 + k] + W[8 + k] * W[8 + k];
            if (l2 > s2) s2 = l2;
        } else {
            c = 0.5f * (bmin[k] + bmax[k]);
            e = 0.5f * (bmax[k] - bmin[k]);
        }
        const f32 o = fabsf(cam_pos[k] - c) - e;
        if (o > 0.0f) d2 += o * o;
    }
    const f32 d = sqrtf(d2);
    if (d < 1.0f) return ks;
    const f32 kb = sqrtf(s2) * proj_scale / d;
    return kb < ks ? kb : ks;
}

static inline u32 osk_meshlod_key(const void *world, u32 mesh) {
    u32 p = (u32)(uintptr_t)world;
    u32 h = (p >> 4) * 0x9E3779B1u ^ mesh * 0x85EBCA77u;
    return h ? h : 1u;
}

/* Selects with hysteresis and remembers the result. world == NULL: no state (no hysteresis). */
static inline u32 osk_meshlod_select_cached(OskMeshLodCache *c, const void *world, u32 mesh, const f32 *err, u32 levels,
                                            f32 k, f32 thr_px) {
    if (!world || !c) return osk_meshlod_select(err, levels, k, thr_px, ~0u);
    u32 key = osk_meshlod_key(world, mesh), slot = key & (OSK_MESHLOD_CACHE - 1u);
    u32 prev = c->key[slot] == key ? c->level[slot] : ~0u;
    u32 l = osk_meshlod_select(err, levels, k, thr_px, prev);
    c->key[slot] = key;
    c->level[slot] = (u8)l;
    return l;
}

/* The mesh's LOD table, or NULL (validates against the payload size). Skinned meshes: the attached T-ACTORLOD sidecar
 * entry (osk/actorlod.h), else none. */
static inline const OskMeshLodTable *osk_meshlod_table(const OskMeshHeader *h, u32 payload_size) {
    const int skinned = h->vertex_format == OSK_VF_SKINNED;
    if (!(h->flags & (skinned ? OSK_MESH_F_ACTORLOD : OSK_MESH_F_LODS))) return NULL;
    u32 to = h->reserved[skinned];
    if (!to || (to & 15u) || (u64)to + sizeof(OskMeshLodTable) > payload_size) return NULL;
    const OskMeshLodTable *t = (const OskMeshLodTable *)((const u8 *)h + to);
    if (t->magic != OSK_MESH_LOD_MAGIC || !t->level_count || t->level_count > OSK_MESH_MAX_LODS ||
        t->submesh_count != h->submesh_count ||
        (u64)to + sizeof *t + (u64)t->level_count * t->submesh_count * sizeof(OskMeshLodRange) > payload_size)
        return NULL;
    return t;
}

static inline const OskMeshLodRange *osk_meshlod_ranges(const OskMeshLodTable *t) {
    return (const OskMeshLodRange *)(t + 1);
}

#endif
