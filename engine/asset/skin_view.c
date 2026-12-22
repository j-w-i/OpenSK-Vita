/* See skin_view.h. */
#include "asset/skin_view.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <osk/skin.h>

enum { AT_BONES = 24, AT_WEIGHTS = 28, STRIDE = 32 };

OskSkinView *osk_skin_view_build(const void *payload, u32 size) {
    const u8 *pl = (const u8 *)payload;
    const OskMeshHeader *h = (const OskMeshHeader *)payload;
    if (size < sizeof *h || h->magic != OSK_MESH_MAGIC || h->version != OSK_MESH_VERSION || !h->submesh_count ||
        h->vertex_format != OSK_VF_SKINNED || h->vertex_stride != STRIDE ||
        (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size ||
        (u64)h->vertex_offset + (u64)h->vertex_count * STRIDE > size)
        return NULL;
    const OskSubmesh *sm = (const OskSubmesh *)(pl + h->submesh_offset);
    u32 total = 0;
    for (u32 s = 0; s < h->submesh_count; s++) { /* the palette ends with the last bone in use */
        if ((u64)sm[s].vertex_first + sm[s].vertex_count > h->vertex_count) return NULL;
        const u8 *v = pl + h->vertex_offset + (size_t)sm[s].vertex_first * STRIDE;
        u32 n = 0;
        for (u32 i = 0; i < sm[s].vertex_count; i++, v += STRIDE)
            for (int k = 0; k < 4; k++)
                if (v[AT_WEIGHTS + k] && v[AT_BONES + k] >= n) n = v[AT_BONES + k] + 1u;
        total += n;
    }
    if (!total) return NULL;
    const u32 bytes = (u32)(sizeof(OskSkinView) + (h->submesh_count + 1u) * 4u + total * 16u);
    OskSkinView *o = (OskSkinView *)malloc(bytes);
    if (!o) return NULL;
    o->bytes = bytes;
    o->submeshes = h->submesh_count;
    u32 *first = (u32 *)(o + 1), at = 0;
    f32(*sph)[4] = (f32(*)[4])(first + h->submesh_count + 1u);
    for (u32 s = 0; s < h->submesh_count; s++) {
        const u8 *v0 = pl + h->vertex_offset + (size_t)sm[s].vertex_first * STRIDE;
        f32 lo[256][3], hi[256][3];
        u8 used[256] = {0};
        u32 n = 0;
        first[s] = at;
        for (int pass = 0; pass < 2; pass++) { /* the box of each bone's vertices, then the farthest from its middle */
            const u8 *v = v0;
            for (u32 i = 0; i < sm[s].vertex_count; i++, v += STRIDE) {
                s16 q[3];
                f32 p[3];
                memcpy(q, v, sizeof q);
                for (int a = 0; a < 3; a++) p[a] = (f32)q[a] * h->pos_scale[a] + h->pos_bias[a];
                for (int k = 0; k < 4; k++) {
                    if (!v[AT_WEIGHTS + k]) continue;
                    const u32 b = v[AT_BONES + k];
                    if (!pass) {
                        if (b >= n) n = b + 1u;
                        for (int a = 0; a < 3; a++) {
                            if (!used[b] || p[a] < lo[b][a]) lo[b][a] = p[a];
                            if (!used[b] || p[a] > hi[b][a]) hi[b][a] = p[a];
                        }
                        used[b] = 1;
                    } else {
                        f32 *c = sph[at + b];
                        const f32 d2 = (p[0] - c[0]) * (p[0] - c[0]) + (p[1] - c[1]) * (p[1] - c[1]) + (p[2] - c[2]) * (p[2] - c[2]);
                        if (d2 > c[3]) c[3] = d2;
                    }
                }
            }
            for (u32 b = 0; b < n; b++) {
                f32 *c = sph[at + b];
                if (!pass) {
                    for (int a = 0; a < 3; a++) c[a] = used[b] ? 0.5f * (lo[b][a] + hi[b][a]) : 0.f;
                    c[3] = 0.f;
                } else c[3] = used[b] ? sqrtf(c[3]) : -1.f;
            }
        }
        at += n;
    }
    first[h->submesh_count] = at;
    return o;
}

int osk_skin_view_outside(const OskSkinView *s, u32 sub, const OskRunView *sides, const f32 *world, const f32 *bones) {
    static const f32 k_one[3] = {1.f, 1.f, 1.f}, k_zero[3] = {0.f, 0.f, 0.f};
    if (sub >= s->submeshes || !bones) return 0;
    const u32 *first = (const u32 *)(s + 1), n = first[sub + 1u] - first[sub];
    if (!n) return 0;
    const f32(*sph)[4] = (const f32(*)[4])(first + s->submeshes + 1u) + first[sub];
    OskRunView v; /* the view in the figure's own space */
    osk_run_view(&v, sides, world, k_one, k_zero);
    f32 len[4];
    for (int k = 0; k < 4; k++) len[k] = sqrtf(v.x[k] * v.x[k] + v.y[k] * v.y[k] + v.z[k] * v.z[k]);
    u32 out = 15u;
    for (u32 j = 0; j < n && out; j++) {
        const f32 *c = sph[j], *b = bones + j * 12u;
        if (c[3] < 0.f) continue;
        f32 p[3], grow = 0.f;
        for (int a = 0; a < 3; a++) {
            p[a] = b[a * 4] * c[0] + b[a * 4 + 1] * c[1] + b[a * 4 + 2] * c[2] + b[a * 4 + 3];
            const f32 l2 = b[a] * b[a] + b[4 + a] * b[4 + a] + b[8 + a] * b[8 + a];
            if (l2 > grow) grow = l2;
        }
        const f32 r = (c[3] + OSK_SKIN_VIEW_SPARE) * (grow > 1.02f || grow < 0.98f ? sqrtf(grow) : 1.01f);
        for (int k = 0; k < 4; k++)
            if (!(v.x[k] * p[0] + v.y[k] * p[1] + v.z[k] * p[2] + v.w[k] < -r * len[k])) out &= ~(1u << k);
    }
    return out != 0;
}
