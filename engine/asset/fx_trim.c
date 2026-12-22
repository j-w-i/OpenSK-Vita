/* See fx_trim.h. */
#include "asset/fx_trim.h"

#include <stdlib.h>
#include <string.h>

#include "gfx/gfx_matanim.h"

typedef struct Vert { /* object space, normal of any length */
    f32 p[3];
    s8 n[3];
    u8 a;
} Vert;

enum { MAX_VERTS = 2048 };

static const Vert *verts_of(const OskFxTrim *t) { return (const Vert *)((const OskFxTrimList *)(t + 1) + t->submeshes); }

/* Does an animation change the falloff of this material? */
static int falloff_moves(const OskMeshHeader *h, u32 size, u32 material) {
    const OskMatAnimTable *at = osk_matanim_table(h, size);
    if (!at) return 0;
    const OskMatAnimMaterial *am = (const OskMatAnimMaterial *)(at + 1);
    const OskMatAnimTrack *tr = (const OskMatAnimTrack *)(am + at->material_count);
    for (u32 i = 0; i < at->material_count; i++)
        for (u32 k = 0; am[i].material == material && k < am[i].track_count; k++) {
            const u8 g = tr[am[i].track_first + k].target;
            if (g >= OSK_MATANIM_FALLOFF_START && g <= OSK_MATANIM_FALLOFF_STOP_OPACITY) return 1;
        }
    return 0;
}

static int fades_out(const OskMeshHeader *h, u32 size, const OskMaterial *m, u32 index) {
    const u32 need = OSK_MAT_EFFECT | OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT_FALLOFF;
    const f32 d = m->specular[0] - m->specular[1];
    return (m->flags & need) == need && !(m->flags & OSK_MAT_PALETTE_ALPHA) && m->blend_src == 6 && /* source alpha onto ... */
           (m->blend_dst == 0 || m->blend_dst == 7) &&                                               /* ... one, or 1 - alpha */
           m->specular[3] == 0.f && (d > 0.01f || d < -0.01f) && !falloff_moves(h, size, index);
}

OskFxTrim *osk_fx_trim_build(const void *payload, u32 size) {
    const u8 *pl = (const u8 *)payload;
    const OskMeshHeader *h = (const OskMeshHeader *)payload;
    if (size < sizeof *h || h->magic != OSK_MESH_MAGIC || h->version != OSK_MESH_VERSION || !h->submesh_count ||
        (h->vertex_format != OSK_VF_STATIC && h->vertex_format != OSK_VF_STATIC_NM) || h->vertex_stride < 20u ||
        (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size ||
        (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) > size ||
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride > size || (h->index_offset & 1u))
        return NULL;
    const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset);
    const OskMaterial *mt = (const OskMaterial *)(pl + h->material_offset);
    u32 nv = 0, ni = 0;
    OskFxTrim *t = NULL;
    for (int pass = 0; pass < 2; pass++) { /* counts, then copies */
        if (pass) {
            if (!nv) return NULL;
            const u32 bytes = (u32)(sizeof *t + h->submesh_count * sizeof(OskFxTrimList) + nv * sizeof(Vert) + ni * sizeof(u16));
            t = (OskFxTrim *)calloc(1, bytes);
            if (!t) return NULL;
            t->bytes = bytes;
            t->submeshes = h->submesh_count;
            t->vertices = nv;
        }
        Vert *vo = t ? (Vert *)verts_of(t) : NULL;
        u16 *io = t ? (u16 *)(vo + nv) : NULL;
        u32 v = 0, i = 0;
        for (u32 s = 0; s < h->submesh_count; s++) {
            const OskSubmesh *q = &sm[s];
            if (q->material >= h->material_count || !fades_out(h, size, &mt[q->material], q->material) || !q->index_count ||
                q->index_count % 3u || q->vertex_count > MAX_VERTS || (u64)q->vertex_first + q->vertex_count > h->vertex_count ||
                (u64)h->index_offset + ((u64)q->index_first + q->index_count) * 2u > size) continue;
            const u16 *ix = (const u16 *)(pl + h->index_offset) + q->index_first;
            u32 bad = 0;
            for (u32 k = 0; k < q->index_count; k++) bad |= ix[k] >= q->vertex_count;
            if (bad) continue;
            if (t) {
                const f32 cs = mt[q->material].specular[0], ce = mt[q->material].specular[1];
                OskFxTrimList *l = (OskFxTrimList *)(t + 1) + s;
                l->vertex_first = v, l->vertices = q->vertex_count, l->index_first = i, l->indices = q->index_count;
                l->beyond = cs < ce;
                l->edge = ce + (ce - cs) * 0.01f; /* a little inside, for the shader's rounding */
                for (u32 k = 0; k < q->vertex_count; k++) {
                    const u8 *b = pl + h->vertex_offset + (size_t)(q->vertex_first + k) * h->vertex_stride;
                    s16 p[3];
                    memcpy(p, b, sizeof p);
                    for (int a = 0; a < 3; a++) vo[v + k].p[a] = (f32)p[a] * h->pos_scale[a] + h->pos_bias[a];
                    memcpy(vo[v + k].n, b + 8, 3);
                    vo[v + k].a = b[19];
                }
                memcpy(io + i, ix, q->index_count * sizeof *ix);
            }
            v += q->vertex_count;
            i += q->index_count;
        }
        nv = v, ni = i;
    }
    return t;
}

u32 osk_fx_trim(const OskFxTrim *t, const OskFxTrimList *l, const f32 eye[3], u16 *out) {
    const Vert *all = verts_of(t), *v = all + l->vertex_first;
    const u16 *ix = (const u16 *)(all + t->vertices) + l->index_first;
    u8 none[MAX_VERTS];
    const f32 e2 = l->edge > 0.f ? l->edge * l->edge : 0.f;
    for (u32 i = 0; i < l->vertices; i++) {
        const f32 d[3] = {v[i].p[0] - eye[0], v[i].p[1] - eye[1], v[i].p[2] - eye[2]};
        const f32 n[3] = {(f32)v[i].n[0], (f32)v[i].n[1], (f32)v[i].n[2]};
        const f32 dn = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
        const f32 lim = e2 * (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        none[i] = !v[i].a || (l->beyond ? dn * dn > lim : l->edge > 0.f && dn * dn < lim);
    }
    u32 k = 0;
    for (u32 i = 0; i < l->indices; i += 3u) {
        if (none[ix[i]] & none[ix[i + 1u]] & none[ix[i + 2u]]) continue;
        out[k] = ix[i], out[k + 1u] = ix[i + 1u], out[k + 2u] = ix[i + 2u];
        k += 3u;
    }
    return k;
}
