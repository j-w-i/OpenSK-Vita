/* The lists gfx_cutout.h speaks of: a piece's index list with the solid triangles first, made once it is drawn, a little every frame
 * (a shirt of 3600 triangles with a picture of 512 x 512 takes about 3 ms in all). Until then, and where nothing is gained, the piece is
 * drawn in two steps whole. */
#include "gfx/gfx_cutout.h"

#include <stdlib.h>
#include <string.h>

#include "gfx/gfx_texlayout.h"
#include "gfx/vita/gfx_internal.h"
#include "shaders/shader_abi.h"

enum { A_FRAME_US = 60, MAP_MOST = 256 * 256 };

struct GfxCutouts {
    u32 parts;
    GfxCutoutPart part[]; /* [level][submesh] */
};

static struct {
    GfxCutoutPart *part; /* NULL = nothing to do */
    OskGpuMesh mesh;
    const void *vb;
    const u16 *ib;
    u32 count, at, solid, cut, stride;
    OskGpuTexture tex;
    const void *data;
    f32 uv[4], ref;
    u8 opacity, clamp;
    u16 *out;
    u32 room;
} J;
static struct {
    u8 *least;
    const u64 *blocks;
    u32 w, h, at, room;
    OskGpuTexture tex;
    int bc2;
} M;

static f32 half(u16 v) { /* (no texture coordinate is infinite) */
    const u32 e = (v >> 10) & 31u;
    const f32 f = ldexpf((f32)((v & 1023u) | (e ? 1024u : 0u)), (int)(e ? e : 1u) - 25);
    return v & 0x8000u ? -f : f;
}

const GfxCutoutPart *gfx_cutout_part(OskGpuMesh h, u32 sub, u32 lod, const GfxSubDraw *d) {
    GfxMeshObj *m = gfx_mesh_fast(h);
    if (!m || d->anim || !d->diffuse || sub >= m->sub_count || lod > m->lod_levels) return NULL;
    u32 w, hh;
    int bc2;
    const void *data = gfx_texture_blocks(d->diffuse, &w, &hh, &bc2);
    if (!m->cutouts) {
        const u32 n = (m->lod_levels + 1u) * m->sub_count;
        m->cutouts = (struct GfxCutouts *)calloc(1, sizeof *m->cutouts + n * sizeof m->cutouts->part[0]);
        if (!m->cutouts) return NULL;
        m->cutouts->parts = n;
    }
    GfxCutoutPart *p = &m->cutouts->part[lod * m->sub_count + sub];
    if (data && p->data != data && !J.part) { /* its picture came, or came larger */
        const f32 (*b)[4];
        gfx_sub_block(d, &b);
        if (J.room < d->index_count) {
            u16 *o = (u16 *)realloc(J.out, d->index_count * sizeof *o);
            if (!o) return NULL;
            J.out = o, J.room = d->index_count;
        }
        const f32 a = b[OSK_M_EMIT][3];
        J.part = p, J.mesh = h, J.vb = d->vb, J.ib = d->ib, J.count = d->index_count, J.at = J.solid = J.cut = 0;
        J.stride = osk_vertex_stride(m->layout), J.tex = d->diffuse, J.data = data, J.ref = b[OSK_M_PARAMS][0] * 255.0f;
        memcpy(J.uv, b[OSK_M_UV], sizeof J.uv);
        J.opacity = (u8)(a >= 1.0f ? 255.0f : a > 0.0f ? a * 255.0f : 0.0f), J.clamp = d->clamp;
        if (M.tex != d->diffuse || (const void *)M.blocks != data) M.tex = d->diffuse, M.blocks = (const u64 *)data, M.w = w, M.h = hh, M.bc2 = bc2, M.at = 0;
    }
    return p->solid ? p : NULL;
}

static void done(void) {
    GfxCutoutPart *p = J.part;
    J.part = NULL;
    GfxMem was = p->mem, now = {0};
    /* a few solid triangles are not worth a draw of their own */
    const int good = J.solid * 8u >= J.count && gfx_mem_alloc(J.count * 2u, 16, GFX_POOL_CDRAM, &now) == 0;
    if (good) memcpy(now.ptr, J.out, J.count * 2u);
    p->mem = now, p->ib = (const u16 *)now.ptr, p->solid = good ? J.solid : 0, p->count = J.count, p->data = J.data;
    if (was.ptr) gfx_mem_free_deferred(&was);
}

void gfx_cutout_work(void) {
    if (!J.part) return;
    u32 w, h;
    int bc2;
    const GfxMeshObj *m = gfx_mesh_fast(J.mesh);
    if (!m || !m->cutouts || J.part < m->cutouts->part || J.part >= m->cutouts->part + m->cutouts->parts || gfx_texture_blocks(J.tex, &w, &h, &bc2) != J.data) {
        J.part = NULL; /* one of them is gone */
        M.tex = 0;
        return;
    }
    const u64 t0 = gfx_time_us();
    const u32 blocks = M.w * M.h;
    if (M.at < blocks && M.room < blocks) {
        u8 *l = (u8 *)realloc(M.least, blocks);
        if (!l) { J.part = NULL, M.tex = 0; return; }
        M.least = l, M.room = blocks;
    }
    while (M.at < blocks) {
        for (u32 i = 0; i < 64u && M.at < blocks; i++, M.at++) {
            const u32 x = M.at % M.w, y = M.at / M.w;
            M.least[M.at] = osk_cutout_block(M.blocks[gfx_tl_swizzle_index(x, y, M.w, M.h) * 2u], M.bc2);
        }
        if (gfx_time_us() - t0 > A_FRAME_US) return;
    }
    const OskCutout c = {M.least, M.w, M.h, (J.clamp & OSK_CLAMP_S) != 0, (J.clamp & OSK_CLAMP_T) != 0};
    while (J.at < J.count) {
        for (u32 i = 0; i < 16u && J.at < J.count; i++, J.at += 3u) {
            u16 ix[3];
            f32 uv[3][2];
            u32 a = 255u;
            for (u32 k = 0; k < 3u; k++) {
                ix[k] = J.ib[J.at + k];
                const u8 *v = (const u8 *)J.vb + ix[k] * J.stride;
                const u32 t = *(const u32 *)(const void *)(v + 12), o = *(const u32 *)(const void *)(v + 16) >> 24; /* (two reads: that memory is slow) */
                uv[k][0] = half((u16)t) * J.uv[0] + J.uv[2], uv[k][1] = half((u16)(t >> 16)) * J.uv[1] + J.uv[3];
                if (o < a) a = o;
            }
            u16 *to = J.out + (osk_cutout_touches(&c, (const f32(*)[2])uv, a * J.opacity / 255u, J.ref) ? J.count - (J.cut += 3u) : (J.solid += 3u) - 3u);
            memcpy(to, ix, sizeof ix);
        }
        if (gfx_time_us() - t0 > A_FRAME_US) return;
    }
    done();
}

void gfx_cutout_free(GfxMeshObj *m) {
    struct GfxCutouts *c = m->cutouts;
    if (!c) return;
    if (J.part >= c->part && J.part < c->part + c->parts) J.part = NULL;
    for (u32 i = 0; i < c->parts; i++)
        if (c->part[i].mem.ptr) gfx_mem_free_deferred(&c->part[i].mem);
    free(c);
    m->cutouts = NULL;
}
