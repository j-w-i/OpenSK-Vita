/* The wheels of the prisoners' carts. In the original each axle is a node of its own that the cart's physics turns; the
 * converter keeps them in one submesh with the rest of the wood. Here the triangles of the wheels are moved to the end of
 * that submesh's index lists and become two submeshes more, front and rear axle, which world.c draws turned by the way the
 * cart has gone (world/idle_motion.h, OSK_IDLE_CART_FRONT / _REAR).
 * No new data and no larger payload: the place for the longer tables comes from the coarsest detail level, which goes (the
 * finer reduced one is drawn in its place). Anything unexpected in the file leaves the mesh as it was. */
#ifndef OSK_ASSET_CART_WHEELS_H
#define OSK_ASSET_CART_WHEELS_H

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <osk/hash.h>
#include <osk/mesh.h>

#include "gfx/gfx_meshlod.h"
#include "world/idle_motion.h"

/* 0 body, 1 front, 2 rear: a triangle belongs to a wheel when all of it lies in the wheel's cylinder */
static inline int osk_cart_axle(const OskMeshHeader *h, const u8 *vb, const u16 t[3]) {
    int is = 0;
    for (int k = 0; k < 3; k++) {
        s16 q[3];
        f32 p[3];
        memcpy(q, vb + (size_t)t[k] * h->vertex_stride, sizeof q);
        for (int a = 0; a < 3; a++) p[a] = q[a] * h->pos_scale[a] + h->pos_bias[a];
        int in = 0;
        for (int w = 0; w < 2 && fabsf(p[0]) > OSK_CART_WHEEL_X; w++) {
            const f32 dy = p[1] - osk_cart_axles[w].y, dz = p[2] - osk_cart_axles[w].z, r = osk_cart_axles[w].radius + 1.5f;
            if (dy * dy + dz * dz < r * r) in = w + 1;
        }
        if (!in || (k && in != is)) return 0;
        is = in;
    }
    return is;
}

/* Sorts one index list: body, front, rear. n[] = indices of each. */
static inline void osk_cart_sort(const OskMeshHeader *h, const u8 *vb, u16 *ib, u32 count, u16 *tmp, u32 n[3]) {
    u32 at = 0;
    for (int w = 0; w < 3; w++) {
        const u32 from = at;
        for (u32 i = 0; i + 2 < count; i += 3)
            if (osk_cart_axle(h, vb, ib + i) == w) memcpy(tmp + at, ib + i, 6), at += 3;
        n[w] = at - from;
    }
    memcpy(ib, tmp, at * 2u);
}

/* `pl` is the whole payload in writable memory. 1 = wheels taken apart. */
static inline int osk_cart_wheels_split(u64 key, u8 *pl, u32 size) {
    OskMeshHeader *h = (OskMeshHeader *)(void *)pl;
    if (key != osk_path_key(OSK_CART_MODEL) || size < sizeof *h || h->flags != OSK_MESH_F_LODS || h->vertex_stride < 8u ||
        (h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM) || !h->submesh_count || h->submesh_count > 30u ||
        (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > size)
        return 0;
    const u32 ns = h->submesh_count;
    const OskMeshLodTable *lt = osk_meshlod_table(h, size);
    if (!lt || lt->level_count != 2u) return 0;
    OskSubmesh sm[32];
    OskMeshLodRange lr[64];
    memcpy(sm, pl + h->submesh_offset, ns * sizeof *sm);
    memcpy(lr, osk_meshlod_ranges(lt), 2u * ns * sizeof *lr);
    const f32 err = lt->error[0];
    /* the coarsest level has to be the last thing in the index array, and the wood the largest submesh */
    u32 used = 0, wood = 0;
    for (u32 i = 0; i < ns; i++) {
        if ((u64)sm[i].vertex_first + sm[i].vertex_count > h->vertex_count) return 0;
        if (sm[i].index_first + sm[i].index_count > used) used = sm[i].index_first + sm[i].index_count;
        if (lr[i].index_first + lr[i].index_count > used) used = lr[i].index_first + lr[i].index_count;
        if (sm[i].index_count > sm[wood].index_count) wood = i;
    }
    for (u32 i = 0; i < ns; i++)
        if (lr[ns + i].index_count && lr[ns + i].index_first < used) return 0;
    const u32 sub_at = (h->index_offset + used * 2u + 15u) & ~15u;
    const u32 lod_at = (u32)(sub_at + (ns + 2u) * sizeof(OskSubmesh) + 15u) & ~15u;
    if ((u64)lod_at + sizeof *lt + (ns + 2u) * sizeof(OskMeshLodRange) > size) return 0;
    const u8 *vb = pl + h->vertex_offset + (size_t)sm[wood].vertex_first * h->vertex_stride;
    u16 *ib = (u16 *)(void *)(pl + h->index_offset), *list[2] = {ib + sm[wood].index_first, ib + lr[wood].index_first};
    const u32 count[2] = {sm[wood].index_count, lr[wood].index_count};
    for (int l = 0; l < 2; l++)
        for (u32 i = 0; i < count[l]; i++)
            if (list[l][i] >= sm[wood].vertex_count) return 0;
    u16 *tmp = (u16 *)malloc((count[0] > count[1] ? count[0] : count[1]) * 2u + 2u);
    if (!tmp) return 0;
    u32 n[2][3];
    for (int l = 0; l < 2; l++) osk_cart_sort(h, vb, list[l], count[l], tmp, n[l]);
    free(tmp);
    if (!n[0][1] || !n[0][2]) return 0; /* (sorted lists draw the same as before) */
    for (u32 w = 0; w < 2; w++) {
        const u32 i = ns + w;
        sm[i] = sm[wood];
        sm[i].flags |= OSK_SUBMESH_ANIMATED;
        sm[i].index_first += n[0][0] + (w ? n[0][1] : 0u), sm[i].index_count = n[0][1 + w];
        sm[i].sphere[0] = 0.f, sm[i].sphere[1] = osk_cart_axles[w].y, sm[i].sphere[2] = osk_cart_axles[w].z, sm[i].sphere[3] = 110.f;
        lr[ns + w].index_first = lr[wood].index_first + n[1][0] + (w ? n[1][1] : 0u), lr[ns + w].index_count = n[1][1 + w];
    }
    sm[wood].index_count = n[0][0], lr[wood].index_count = n[1][0];
    OskMeshLodTable nt;
    memset(&nt, 0, sizeof nt);
    nt.magic = OSK_MESH_LOD_MAGIC, nt.level_count = 1, nt.submesh_count = (u16)(ns + 2u), nt.error[0] = err;
    memcpy(pl + sub_at, sm, (ns + 2u) * sizeof *sm);
    memcpy(pl + lod_at, &nt, sizeof nt);
    memcpy(pl + lod_at + sizeof nt, lr, (ns + 2u) * sizeof *lr);
    h->submesh_offset = sub_at, h->reserved[0] = lod_at, h->submesh_count = (u16)(ns + 2u);
    return 1;
}

#endif /* OSK_ASSET_CART_WHEELS_H */
