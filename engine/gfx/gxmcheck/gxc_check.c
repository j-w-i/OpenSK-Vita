/* gxmcheck: everything a draw needs, checked before the GPU would find out. What does not change from frame to frame (a
 * mesh's indices and vertices, a texture's descriptor) is looked at once and remembered with the memory it lies in. */
#include "gxc_internal.h"

#include "gfx/gfx_meshlod.h"

#include <math.h>
#include <osk/mesh.h>
#include <osk/world.h>
#include <stdlib.h>

/* ---- textures ------------------------------------------------------------------------------------------------------------- */

u32 gxc_format_bits(SceGxmTextureFormat f, u32 *block) {
    *block = 1;
    switch ((u32)f & 0x9F000000u) {
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8: case SCE_GXM_TEXTURE_BASE_FORMAT_S8: return 8;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U4U4U4U4: case SCE_GXM_TEXTURE_BASE_FORMAT_U8U3U3U2: case SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5:
    case SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5: case SCE_GXM_TEXTURE_BASE_FORMAT_S5S5U6: case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8:
    case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8: case SCE_GXM_TEXTURE_BASE_FORMAT_U16: case SCE_GXM_TEXTURE_BASE_FORMAT_S16:
    case SCE_GXM_TEXTURE_BASE_FORMAT_F16: return 16;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8: case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8S8S8: case SCE_GXM_TEXTURE_BASE_FORMAT_U2U10U10U10:
    case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16: case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16: case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16:
    case SCE_GXM_TEXTURE_BASE_FORMAT_F32: case SCE_GXM_TEXTURE_BASE_FORMAT_F32M: case SCE_GXM_TEXTURE_BASE_FORMAT_X8S8S8U8:
    case SCE_GXM_TEXTURE_BASE_FORMAT_X8U24: case SCE_GXM_TEXTURE_BASE_FORMAT_U32: case SCE_GXM_TEXTURE_BASE_FORMAT_S32:
    case SCE_GXM_TEXTURE_BASE_FORMAT_SE5M9M9M9: case SCE_GXM_TEXTURE_BASE_FORMAT_F11F11F10: return 32;
    case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16F16F16: case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16U16U16: case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16S16S16:
    case SCE_GXM_TEXTURE_BASE_FORMAT_F32F32: case SCE_GXM_TEXTURE_BASE_FORMAT_U32U32: return 64;
    case SCE_GXM_TEXTURE_BASE_FORMAT_UBC1: case SCE_GXM_TEXTURE_BASE_FORMAT_UBC4: case SCE_GXM_TEXTURE_BASE_FORMAT_SBC4:
        *block = 4;
        return 64;
    case SCE_GXM_TEXTURE_BASE_FORMAT_UBC2: case SCE_GXM_TEXTURE_BASE_FORMAT_UBC3: case SCE_GXM_TEXTURE_BASE_FORMAT_UBC5:
    case SCE_GXM_TEXTURE_BASE_FORMAT_SBC5:
        *block = 4;
        return 128;
    default: return 0; /* palettes, YUV, PVRTC: the renderer uses none */
    }
}

static u32 level_bytes(u32 w, u32 h, u32 bits, u32 block, u32 align) {
    if (!w) w = 1;
    if (!h) h = 1;
    if (align > 1u && block == 1u) w = (w + align - 1u) & ~(align - 1u), h = align > 8u ? (h + align - 1u) & ~(align - 1u) : h;
    return ((w + block - 1u) / block) * ((h + block - 1u) / block) * bits / 8u;
}

#define TEXTURES 8192u
static GxcTexture s_tex[TEXTURES];

static GxcTexture texture(const u32 k[4]) {
    SceGxmTexture desc;
    const SceGxmTexture *t = &desc;
    memcpy(&desc, k, sizeof desc);
    const u32 i = (u32)((((u64)k[0] ^ (u64)k[1] << 13 ^ (u64)k[2] << 27) * 0x9E3779B97F4A7C15ull) >> 51) & (TEXTURES - 1u);
    GxcTexture *e = &s_tex[i];
    if (e->set && !memcmp(e->key, k, sizeof e->key) && e->ok && e->mem->live && e->mem->gen == e->gen) return *e;
    GxcTexture r;
    memset(&r, 0, sizeof r);
    memcpy(r.key, k, sizeof r.key);
    r.set = r.checked = 1;
    gxc_st.textures++;
    const u32 type = t->generic2.type, pot = type == (u32)SCE_GXM_TEXTURE_SWIZZLED >> 29 || type == (u32)SCE_GXM_TEXTURE_CUBE >> 29;
    const u32 w = pot ? 1u << t->swizzled_cube.width_pot : t->generic2.width + 1u;
    const u32 h = pot ? 1u << t->swizzled_cube.height_pot : t->generic2.height + 1u;
    const u32 fmt = (u32)t->generic.format0 << 31 | (u32)t->generic2.base_format << 24, mips = (t->generic.mip_count + 1u) & 15u;
    u32 block;
    const u32 bits = gxc_format_bits((SceGxmTextureFormat)fmt, &block);
    r.cube = type == (u32)SCE_GXM_TEXTURE_CUBE >> 29;
    if (!bits || !t->generic.unk0) {
        GXC_FAULT(TEXTURE_BAD, 10, "a texture descriptor that was never set up");
        return r;
    }
    u32 most = 1;
    while ((w | h) >> most) most++;
    if (!mips || mips > most) {
        GXC_FAULT(TEXTURE_BAD, 11, "a texture of %ux%u with %u mips", w, h, mips);
        return r;
    }
    const u32 align = type == (u32)SCE_GXM_TEXTURE_LINEAR >> 29 ? 8u : type == (u32)SCE_GXM_TEXTURE_TILED >> 29 ? 32u : 1u;
    u32 chain = 0, full = 0;
    for (u32 l = 0; l < most; l++) {
        const u32 b = level_bytes(w >> l, h >> l, bits, block, align);
        if (l < mips) chain += b;
        full += b;
    }
    r.bytes = chain;
    if (r.cube) { /* each face has room for its whole chain and starts at a multiple of 2 KB unless it is tiny (gfx_resource.c) */
        const u32 side = block > 1u || bits == 8u ? 32u : bits <= 32u ? 16u : 8u;
        const u32 face = w >= side ? (full + 2047u) & ~2047u : full;
        r.bytes = face * 5u + chain;
    }
    r.data = (u8 *)gxc_cpu_address((u32)t->data_addr << 2);
    u32 room;
    r.mem = gxc_resolve(r.data, r.bytes, "texture", &room);
    if (!r.mem) return r;
    gxc_payload_parse(r.mem);
    r.gen = r.mem->gen;
    r.ok = 1;
    r.watch = r.mem->payload != GXC_PAYLOAD_TEXTURE && r.bytes <= (64u << 10);
    *e = r;
    return r;
}

/* ---- a mesh's indices and vertices --------------------------------------------------------------------------------------------- */

typedef struct Geometry {
    const void *vb, *ib;
    u32 count, layout;
    GxcAlloc *va, *ia;
    u32 vgen, igen, epoch; /* epoch: of memory that is good for one frame, 0 = lasting */
    u32 max_index;
    s16 submesh, material;
    u8 used, bones, nothing, pos_f32;
    u32 faults[2];         /* kinds found, one bit each: counted again with every draw */
    f32 lo[3], hi[3];      /* positions as stored */
} Geometry;

#define GEOMETRIES 32768u
static Geometry s_geo[GEOMETRIES];

static void geo_fault(Geometry *g, GxcKind k) { g->faults[k >> 5] |= 1u << (k & 31u); }

static int finite_bits(u32 v) { return (v & 0x7F800000u) != 0x7F800000u; }

/* which submesh of a payload the indices belong to; the number of vertices it has from vb on */
static u32 find_submesh(const GxcAlloc *a, const u8 *vb, const u8 *ib, u32 count, Geometry *g, u32 stride) {
    if (a->payload == GXC_PAYLOAD_TERRAIN) {
        const OskTerrainHeader *h = (const OskTerrainHeader *)(const void *)a->ptr;
        for (u32 q = 0; q < 4; q++)
            if (vb == a->ptr + h->quad[q].vertex_offset) {
                g->submesh = (s16)q;
                return 17u * 17u;
            }
        return ~0u;
    }
    if (a->payload != GXC_PAYLOAD_MESH) return ~0u;
    const OskMeshHeader *h = (const OskMeshHeader *)(const void *)a->ptr;
    if (vb < a->ptr + h->vertex_offset || stride != h->vertex_stride) return ~0u;
    const u32 first = (u32)(vb - (a->ptr + h->vertex_offset)) / stride;
    const OskSubmesh *sm = (const OskSubmesh *)(const void *)(a->ptr + h->submesh_offset);
    const u32 ifirst = ib >= a->ptr + h->index_offset && ib < a->ptr + a->size ? (u32)(ib - (a->ptr + h->index_offset)) / 2u : ~0u;
    int best = -1;
    for (u32 i = 0; i < h->submesh_count; i++) {
        if (sm[i].vertex_first != first) continue;
        if (best < 0) best = (int)i;
        if (ifirst >= sm[i].index_first && ifirst + count <= sm[i].index_first + sm[i].index_count) {
            best = (int)i;
            break;
        }
    }
    if (best < 0) return h->vertex_count > first ? h->vertex_count - first : 0;
    /* a level of detail or a cell of one: the range table says whose. A level of a skinned mesh may hold later submeshes'
     * triangles too, whose own range is then empty (osk/actorlod.h) */
    int on = ifirst == ~0u; /* indices the renderer put together itself (several submeshes in one draw) reach on as well */
    const OskMeshLodTable *lt = ifirst != ~0u ? osk_meshlod_table(h, a->size) : NULL;
    if (lt) {
        const OskMeshLodRange *r = osk_meshlod_ranges(lt);
        for (u32 i = 0; i < (u32)lt->level_count * lt->submesh_count; i++)
            if (ifirst >= r[i].index_first && ifirst < r[i].index_first + r[i].index_count && sm[i % lt->submesh_count].vertex_first == first)
                best = (int)(i % lt->submesh_count), on |= h->vertex_format == OSK_VF_SKINNED;
    }
    g->submesh = (s16)best;
    g->material = (s16)(h->material_count ? sm[best].material : -1);
    return on ? h->vertex_count - first : sm[best].vertex_count;
}

/* the vertices the indices name: those in between may belong to another draw, with other bones */
static u64 s_named[65536 / 64];
#define NAMED(j) (s_named[(j) >> 6 & 1023u] >> ((j) & 63u) & 1u)

static void check_vertices(Geometry *g, const struct SceGxmVertexProgram *vp, u32 n) {
    const u32 stride = vp->stride[0];
    const u8 *v = (const u8 *)g->vb;
    for (u32 k = 0; k < 3; k++) g->lo[k] = 1e30f, g->hi[k] = -1e30f;
    for (u32 i = 0; i < vp->nattr; i++) {
        const GxcAttr *a = &vp->attr[i];
        if (a->stream) continue;
        const u8 *p = v + a->offset;
        u32 bad = ~0u;
        if (a->format == SCE_GXM_ATTRIBUTE_FORMAT_F32) {
            for (u32 j = 0; j < n; j++, p += stride) {
                if (!NAMED(j)) continue;
                f32 f[4];
                u32 u[4], ok = 1;
                memcpy(f, p, a->comps * 4u), memcpy(u, p, a->comps * 4u);
                for (u32 c = 0; c < a->comps; c++) ok &= (u32)finite_bits(u[c]);
                if (!ok && bad == ~0u) bad = j;
                if ((s8)i == vp->pos && ok)
                    for (u32 c = 0; c < 3u && c < a->comps; c++) g->lo[c] = fminf(g->lo[c], f[c]), g->hi[c] = fmaxf(g->hi[c], f[c]);
            }
            if ((s8)i == vp->pos) {
                g->pos_f32 = 1;
                if (a->comps < 3u) g->lo[2] = g->hi[2] = 0.0f;
            }
        } else if (a->format == SCE_GXM_ATTRIBUTE_FORMAT_F16) {
            for (u32 j = 0; j < n; j++, p += stride) {
                if (!NAMED(j)) continue;
                u16 h[4] = {0, 0, 0, 0};
                memcpy(h, p, a->comps * 2u);
                for (u32 c = 0; c < a->comps; c++)
                    if ((h[c] & 0x7C00u) == 0x7C00u && bad == ~0u) bad = j;
            }
        } else if ((s8)i == vp->pos && a->format == SCE_GXM_ATTRIBUTE_FORMAT_S16) {
            s16 lo[3] = {32767, 32767, 32767}, hi[3] = {-32768, -32768, -32768};
            for (u32 j = 0; j < n; j++, p += stride) {
                if (!NAMED(j)) continue;
                s16 q[4];
                memcpy(q, p, 6);
                for (u32 c = 0; c < 3; c++) lo[c] = q[c] < lo[c] ? q[c] : lo[c], hi[c] = q[c] > hi[c] ? q[c] : hi[c];
            }
            for (u32 c = 0; c < 3; c++) g->lo[c] = lo[c], g->hi[c] = hi[c];
        }
        if (bad != ~0u) {
            geo_fault(g, GXC_BAD_VERTEX);
            f32 f[4] = {0, 0, 0, 0};
            for (u32 c = 0; c < a->comps; c++) {
                const u8 *q = v + (size_t)bad * stride + a->offset + c * a->elem;
                u16 b16;
                if (a->elem == 4u) memcpy(&f[c], q, 4);
                else memcpy(&b16, q, 2), f[c] = (b16 & 0x7C00u) != 0x7C00u ? 0.0f : (b16 & 0x3FFu) ? NAN : (b16 & 0x8000u) ? -INFINITY : INFINITY;
            }
            GXC_FAULT(BAD_VERTEX, 0, "vertex %u of %u, at byte %u: %g %g %g %g (0 where it is fine)", bad, n, a->offset, (double)f[0], (double)f[1],
                      (double)f[2], (double)f[3]);
        }
    }
    if (vp->bones >= 0) {
        const u32 b = vp->attr[vp->bones].offset, w = vp->weights >= 0 ? vp->attr[vp->weights].offset : 0;
        u32 most = 0;
        for (u32 j = 0; j < n; j++, v += stride)
            for (u32 c = 0; c < 4 && NAMED(j); c++)
                if ((vp->weights < 0 || v[w + c]) && v[b + c] > most) most = v[b + c];
        g->bones = (u8)(most + 1u > 255u ? 255u : most + 1u);
    }
}

static int geometry_make(Geometry *g, const SceGxmContext *c, const void *ib, SceGxmIndexFormat fmt, u32 count) {
    const struct SceGxmVertexProgram *vp = c->vp;
    u32 vroom, iroom;
    memset(g, 0, sizeof *g);
    g->submesh = g->material = -1;
    g->vb = c->stream[0], g->ib = ib, g->count = count, g->layout = vp->layout;
    const u32 isize = fmt == SCE_GXM_INDEX_FORMAT_U32 ? 4u : 2u;
    if ((uintptr_t)ib & (isize - 1u)) GXC_FAULT(MISALIGNED, 40, "an index buffer at %p", ib);
    GxcAlloc *va = gxc_resolve(c->stream[0], vp->end[0], "vertex stream 0", &vroom);
    if (va) {
        gxc_payload_parse(va);
        gxc_draw.mesh = va, gxc_draw.mesh_id = va->id;
    }
    GxcAlloc *ia = gxc_resolve(ib, count * isize, "index buffer", &iroom);
    if (!va || !ia) return 0;
    const u32 stride = vp->stride[0];
    const u32 have = find_submesh(va, (const u8 *)c->stream[0], (const u8 *)ib, count, g, stride);
    gxc_draw.submesh = g->submesh, gxc_draw.material = g->material;
    const u32 fit = vroom >= vp->end[0] ? (vroom - vp->end[0]) / (stride ? stride : 1u) + 1u : 0;
    if (va->payload == GXC_PAYLOAD_MESH) {
        const OskMeshHeader *h = (const OskMeshHeader *)(const void *)va->ptr;
        const u8 *v0 = va->ptr + h->vertex_offset;
        if ((const u8 *)c->stream[0] >= v0 && stride != h->vertex_stride) {
            GXC_FAULT(VERTEX_FORMAT, 1, "the program steps %u bytes from vertex to vertex, the mesh has %u", stride, h->vertex_stride);
            return 0;
        }
    }
    u32 lo = ~0u, hi = 0;
    if (isize == 2u) {
        const u16 *p = (const u16 *)ib;
        u16 l = 65535, m = 0;
        for (u32 i = 0; i < count; i++) l = p[i] < l ? p[i] : l, m = p[i] > m ? p[i] : m;
        lo = l, hi = m;
    } else {
        const u32 *p = (const u32 *)ib;
        for (u32 i = 0; i < count; i++) lo = p[i] < lo ? p[i] : lo, hi = p[i] > hi ? p[i] : hi;
    }
    g->max_index = hi;
    if (hi >= have || hi >= fit) {
        geo_fault(g, GXC_INDEX_RANGE);
        GXC_FAULT(INDEX_RANGE, 0, "index %u, there are %u vertices (%u indices, stride %u)", hi, have < fit ? have : fit, count, stride);
        if (hi >= fit) hi = fit ? fit - 1u : 0;
    } else if (isize == 2u && hi >= 64000u && vp->raw_stream[0].indexSource == SCE_GXM_INDEX_SOURCE_INDEX_16BIT) {
        geo_fault(g, GXC_INDEX_RANGE);
        GXC_FAULT(INDEX_RANGE, 1, "index %u: with 16-bit indexing it must be below 64000 (psp2/gxm.h SceGxmIndexSource)", hi);
    }
    memset(s_named, isize == 2u ? 0 : 0xFF, isize == 2u ? (hi / 64u + 1u) * 8u : sizeof s_named);
    if (isize == 2u)
        for (u32 i = 0; i < count; i++) s_named[((const u16 *)ib)[i] >> 6] |= 1ull << (((const u16 *)ib)[i] & 63u);
    if (fit) check_vertices(g, vp, hi + 1u);
    g->nothing = lo == g->max_index && count > 3u; /* every triangle is one point */
    g->va = va, g->ia = ia, g->vgen = va->gen, g->igen = ia->gen;
    g->epoch = va->frame_ring || ia->frame_ring ? gxc_frame_epoch() : 0;
    g->used = 1;
    return 1;
}

static Geometry *geometry(const SceGxmContext *c, const void *ib, SceGxmIndexFormat fmt, u32 count) {
    const u64 h = ((u64)(uintptr_t)c->stream[0] * 0x9E3779B97F4A7C15ull) ^ ((u64)(uintptr_t)ib * 0xC2B2AE3D27D4EB4Full) ^ ((u64)count << 32) ^ c->vp->layout;
    Geometry *set = &s_geo[(u32)((h * 0xD6E8FEB86659FD93ull) >> 50) << 1 & (GEOMETRIES - 1u)];
    for (u32 i = 0; i < 2; i++) {
        Geometry *g = &set[i];
        if (g->used && g->vb == c->stream[0] && g->ib == ib && g->count == count && g->layout == c->vp->layout && g->va->live && g->va->gen == g->vgen &&
            g->ia->live && g->ia->gen == g->igen && (!g->epoch || g->epoch == gxc_frame_epoch())) {
            gxc_draw.mesh = g->va, gxc_draw.mesh_id = g->va->id, gxc_draw.submesh = g->submesh, gxc_draw.material = g->material;
            for (u32 k = 0; k < 2; k++)
                for (u32 m = g->faults[k]; m; m &= m - 1u) gxc_fault_new((GxcKind)(k * 32u + (u32)__builtin_ctz(m)), 0);
            return g;
        }
    }
    static u32 turn;
    Geometry *g = !set[0].used ? &set[0] : !set[1].used ? &set[1] : &set[turn++ & 1u];
    return geometry_make(g, c, ib, fmt, count) ? g : NULL;
}

/* ---- uniforms -------------------------------------------------------------------------------------------------------------------- */

typedef struct Buffer { /* a BUFFER[n] block looked at in this scene */
    const void *p;
    u32 scene, bytes;
    u64 bad, unwritten; /* rows of 4 floats */
    GxcAlloc *mem;
} Buffer;
#define BUFFERS 8192u
static Buffer s_buf[BUFFERS];

static Buffer *buffer(const void *p, u32 need, const char *what) {
    Buffer *b = &s_buf[(u32)(((uintptr_t)p >> 4) * 0x9E3779B1u) >> 19];
    if (b->p == p && b->scene == gxc_scene_now() && b->bytes >= need) return b;
    u32 room;
    if ((uintptr_t)p & 15u) GXC_FAULT(MISALIGNED, 41, "%s at %p (16 bytes are needed)", what, p);
    GxcAlloc *a = gxc_resolve(p, 1, what, &room);
    if (!a) return NULL;
    if (room < need) {
        GXC_FAULT(BUFFER_SMALL, gxc_hash(what, (u32)strlen(what)), "%s: %u bytes, the program reads %u", what, room, need);
        return NULL;
    }
    b->p = p, b->scene = gxc_scene_now(), b->bytes = need, b->mem = a, b->bad = b->unwritten = 0;
    const u32 *w = (const u32 *)p;
    for (u32 r = 0; r < need / 16u && r < 64u; r++, w += 4) {
        const int ok = finite_bits(w[0]) & finite_bits(w[1]) & finite_bits(w[2]) & finite_bits(w[3]);
        if (ok) continue;
        if (w[0] == GXC_POISON || w[1] == GXC_POISON || w[2] == GXC_POISON || w[3] == GXC_POISON) b->unwritten |= 1ull << r;
        else b->bad |= 1ull << r;
    }
    gxc_note_content(p, need, what);
    return b;
}

static void check_buffers(const SceGxmContext *c, u32 stage, const SceGxmProgram *g) {
    static const char *const k_what[2][3] = {{"vertex uniform buffer 0 (frame)", "vertex uniform buffer 1 (material)", "vertex uniform buffer"},
                                             {"fragment uniform buffer 0 (frame)", "fragment uniform buffer 1 (material)", "fragment uniform buffer"}};
    for (u32 m = g->buffers; m; m &= m - 1u) {
        const u32 i = (u32)__builtin_ctz(m);
        const char *what = k_what[stage][i < 2u ? i : 2u];
        if (!c->ub[stage][i]) {
            GXC_FAULT(BUFFER_UNSET, stage * 16u + i, "%s: this scene did not set it", what);
            continue;
        }
        const u32 rows = i < 2u ? g->buffer_rows[i] : 1u;
        const Buffer *b = buffer(c->ub[stage][i], rows * 16u, what);
        if (!b) continue;
        b->mem->last_scene = gxc_scene_now();
        const u64 read = i < 2u ? g->rows[i] : 1u;
        if (b->unwritten & read)
            GXC_FAULT(UNIFORM_UNWRITTEN, stage * 16u + i, "%s, row %u", what, (u32)__builtin_ctzll(b->unwritten & read));
        if (b->bad & read) {
            const u32 r = (u32)__builtin_ctzll(b->bad & read);
            const f32 *v = (const f32 *)c->ub[stage][i] + r * 4u;
            GXC_FAULT(BAD_UNIFORM, stage * 16u + i, "%s, row %u: %g %g %g %g", what, r, (double)v[0], (double)v[1], (double)v[2], (double)v[3]);
        }
    }
}

/* n 3x4 world matrices (camera-relative or to the light's box): 0 = fine */
static void check_matrices(const f32 *m, u32 n, const char *what) {
    for (u32 i = 0; i < n; i++, m += 12) {
        const f32 a = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], b = m[1] * m[1] + m[5] * m[5] + m[9] * m[9],
                  c = m[2] * m[2] + m[6] * m[6] + m[10] * m[10];
        const f32 most = a > b ? (a > c ? a : c) : (b > c ? b : c);
        if (most < 1e-14f) GXC_FAULT(MATRIX_SCALE, 1, "%s %u has no size: it draws a point", what, i);
        else if (most > 1e10f) GXC_FAULT(MATRIX_SCALE, 2, "%s %u scales by %g", what, i, (double)sqrtf(most));
    }
}

static void check_default(SceGxmContext *c, u32 stage, const SceGxmProgram *g, const Geometry *geo) {
    if (!g->default_words) return;
    const char *side = stage ? "fragment" : "vertex";
    if (!c->def[stage]) {
        GXC_FAULT(DEFAULT_UNSET, stage, "the %s program needs %u bytes", side, g->default_words * 4u);
        return;
    }
    const u32 bones = geo ? geo->bones : 0;
    if (c->def_checked[stage] && (stage || c->def_checked[stage] >= bones)) return;
    c->def_checked[stage] = (u8)(bones ? bones : 1u);
    const u32 *base = (const u32 *)c->def[stage];
    for (u32 i = 0; i < g->nparams; i++) {
        const SceGxmProgramParameter *q = &g->param[i];
        if (q->category != SCE_GXM_PARAMETER_CATEGORY_UNIFORM || q->buffer != GXC_DEFAULT_BUFFER) continue;
        const u32 *w = base + q->resource;
        u32 rows = q->array;
        if (q->role == GXC_ROLE_BONES) {
            if (bones * 3u > rows) {
                GXC_FAULT(BONE_RANGE, 0, "a vertex names bone %u, the program has %u", bones - 1u, rows / 3u);
                continue;
            }
            rows = bones * 3u;
        }
        if (q->type != SCE_GXM_PARAMETER_TYPE_F32) {
            const u32 n = (q->comps * rows + 1u) / 2u;
            for (u32 k = 0; k < n; k++)
                if (w[k] == GXC_POISON) {
                    GXC_FAULT(UNIFORM_UNWRITTEN, 0x100u + i, "%s (%s default buffer)", q->name, side);
                    break;
                }
            continue;
        }
        u32 bad = ~0u;
        int unwritten = 0;
        for (u32 r = 0; r < rows && bad == ~0u; r++) {
            if (!(q->rows >> (r < 63u ? r : 63u) & 1u)) continue;
            for (u32 k = 0; k < q->comps; k++) {
                const u32 v = w[r * q->comps + k];
                if (!finite_bits(v)) bad = r, unwritten = v == GXC_POISON;
            }
        }
        if (bad != ~0u && unwritten) GXC_FAULT(UNIFORM_UNWRITTEN, 0x100u + i, "%s[%u] (%s default buffer)", q->name, bad, side);
        else if (bad != ~0u) GXC_FAULT(BAD_UNIFORM, 0x100u + i, "%s[%u] (%s default buffer)", q->name, bad, side);
        else if (q->role == GXC_ROLE_MODEL) check_matrices((const f32 *)(const void *)w, 1, "the draw's world matrix");
        else if (q->role == GXC_ROLE_BONES) check_matrices((const f32 *)(const void *)w, bones, "bone matrix");
    }
    gxc_note_content(base, g->default_words * 4u, stage ? "the fragment default uniform buffer" : "the vertex default uniform buffer");
}

/* ---- the draw ------------------------------------------------------------------------------------------------------------------------ */

static void check_textures(SceGxmContext *c, u32 stage, const SceGxmProgram *g) {
    static const char *const k_side[2] = {"vertex", "fragment"};
    for (u32 m = g->samplers; m; m &= m - 1u) {
        const u32 i = (u32)__builtin_ctz(m);
        GxcTexture *t = &c->tex[stage][i];
        if (!t->set) {
            GXC_FAULT(TEXTURE_UNSET, stage * 16u + i, "%s texture unit %u: this scene did not set it", k_side[stage], i);
            continue;
        }
        if (t->mem && (!t->mem->live || t->mem->gen != t->gen)) {
            GXC_FAULT(FREED, 0x200u + stage * 16u + i, "the texture in %s unit %u was released after it was set", k_side[stage], i);
            continue;
        }
        if (!t->checked) *t = texture(t->key);
        if (!t->ok) {
            if (!t->mem) t->checked = 0; /* reported again with the next draw that reads it */
            continue;
        }
        t->mem->last_scene = gxc_scene_now();
        const int cube = (g->cubes >> i) & 1;
        if (cube != t->cube) GXC_FAULT(TEXTURE_KIND, stage * 16u + i, "unit %u: the program reads a %s, a %s is set", i, cube ? "cube map" : "flat texture", t->cube ? "cube map" : "flat texture");
        const u32 at = t->key[2] & ~3u;
        if ((c->colour_bytes && at < c->colour_gpu + c->colour_bytes && c->colour_gpu < at + t->bytes) ||
            (c->depth_kept && c->depth_bytes && at < c->depth_gpu + c->depth_bytes && c->depth_gpu < at + t->bytes))
            GXC_FAULT(TARGET_READ, stage * 16u + i, "%s texture unit %u is the surface this scene draws into", k_side[stage], i);
        if (t->watch) gxc_note_content(t->data, t->bytes, "a texture the CPU writes");
        if (!stage) {
            u32 scene;
            int signals;
            if (gxc_rendered_unfinished(at, t->bytes, &scene, &signals))
                GXC_FAULT(VERTEX_WAIT, i, "vertex texture unit %u was drawn %u scenes ago and may not be finished: %s", i, gxc_scene_now() - scene,
                          signals ? "this scene does not set VERTEX_WAIT_FOR_DEPENDENCY" : "no scene since then set FRAGMENT_SET_DEPENDENCY");
        }
    }
}

/* Streams besides the first, whose vertices are remembered: 1 = usable */
static void check_stream(const SceGxmContext *c, u32 s, u32 elements, u32 instances) {
    static const char *const k_what[4] = {"vertex stream 0", "vertex stream 1", "vertex stream 2", "vertex stream 3"};
    const struct SceGxmVertexProgram *vp = c->vp;
    if (!c->stream[s]) {
        GXC_FAULT(STREAM_UNSET, s, "%s: this scene did not set it", k_what[s]);
        return;
    }
    const int inst = (vp->stream_inst >> s) & 1;
    const u32 n = inst ? instances : elements, bytes = n ? (n - 1u) * vp->stride[s] + vp->end[s] : 0;
    u32 room;
    if ((vp->float_stream >> s & 1) && ((uintptr_t)c->stream[s] & 3u)) GXC_FAULT(MISALIGNED, 50u + s, "%s at %p", k_what[s], c->stream[s]);
    GxcAlloc *a = gxc_resolve(c->stream[s], bytes, k_what[s], &room);
    if (!a) return;
    a->last_scene = gxc_scene_now();
    if (a->frame_ring) gxc_note_content(c->stream[s], bytes, k_what[s]);
    if (!inst) return;
    for (u32 i = 0; i < vp->nattr; i++) {
        const GxcAttr *t = &vp->attr[i];
        if (t->stream != s || t->format != SCE_GXM_ATTRIBUTE_FORMAT_F32) continue;
        const u8 *p = (const u8 *)c->stream[s] + t->offset;
        for (u32 j = 0; j < n; j++, p += vp->stride[s]) {
            u32 v[4] = {0, 0, 0, 0};
            memcpy(v, p, t->comps * 4u);
            if (finite_bits(v[0]) & finite_bits(v[1]) & finite_bits(v[2]) & finite_bits(v[3])) continue;
            const int unwritten = v[0] == GXC_POISON;
            if (unwritten) GXC_FAULT(UNIFORM_UNWRITTEN, 0x200u + i, "instance %u of %u, byte %u", j, n, t->offset);
            else GXC_FAULT(BAD_UNIFORM, 0x200u + i, "instance %u of %u, byte %u", j, n, t->offset);
            return;
        }
    }
    if (vp->inst_rows == 3u && vp->stride[s] == 48u) check_matrices((const f32 *)c->stream[s], n, "instance matrix");
}

/* 1 = the box lies wholly on the far side of one of the view's six planes; clip: 4 rows, applied to stored positions */
static int box_outside(const f32 *clip, const Geometry *g) {
    const f32 cx = 0.5f * (g->lo[0] + g->hi[0]), cy = 0.5f * (g->lo[1] + g->hi[1]), cz = 0.5f * (g->lo[2] + g->hi[2]);
    const f32 ex = g->hi[0] - cx, ey = g->hi[1] - cy, ez = g->hi[2] - cz;
    const f32 *w = clip + 12;
    for (u32 a = 0; a < 3; a++) {
        const f32 *r = clip + a * 4u;
        for (int s = -1; s <= 1; s += 2) {
            f32 p[4];
            if (a == 2 && s == 1) memcpy(p, r, sizeof p); /* z >= 0 */
            else
                for (u32 k = 0; k < 4; k++) p[k] = w[k] + (f32)s * r[k];
            if (p[0] * cx + p[1] * cy + p[2] * cz + p[3] + fabsf(p[0]) * ex + fabsf(p[1]) * ey + fabsf(p[2]) * ez < 0.0f) return 1;
        }
    }
    return 0;
}

static void check_state(const SceGxmContext *c, const Geometry *geo, u32 count) {
    static const struct { u32 bit; const char *name; } k_need[] = {{GXC_ST_VIEWPORT, "viewport"}, {GXC_ST_CULL, "cull mode"},
                                                                  {GXC_ST_DEPTH_FUNC, "depth function"}, {GXC_ST_DEPTH_WRITE, "depth write"},
                                                                  {GXC_ST_BACK_FUNC, "back depth function"}, {GXC_ST_BACK_WRITE, "back depth write"},
                                                                  {GXC_ST_BACK_STENCIL, "back stencil"}};
    const u32 need = GXC_ST_VIEWPORT | GXC_ST_CULL | (c->has_depth ? GXC_ST_DEPTH_FUNC | GXC_ST_DEPTH_WRITE : 0u) |
                     (c->two_sided && c->has_depth ? GXC_ST_BACK_FUNC | GXC_ST_BACK_WRITE | GXC_ST_BACK_STENCIL : 0u);
    const u32 miss = need & ~c->set;
    if (miss)
        for (u32 i = 0; i < sizeof k_need / sizeof *k_need; i++)
            if (miss & k_need[i].bit) GXC_FAULT(STATE_UNSET, i, "%s: not set in this scene", k_need[i].name);
    const char *why = NULL;
    u32 id = 0;
    const int stencil = c->has_depth && c->stencil.write && (c->stencil.sfail | c->stencil.zfail | c->stencil.pass);
    const int back_stencil = c->two_sided && c->has_depth && c->back_stencil.write && (c->back_stencil.sfail | c->back_stencil.zfail | c->back_stencil.pass);
    const int writes = (c->front_frag && c->fp->writes_colour) || (c->has_depth && c->depth_write) || stencil || back_stencil;
    if (geo && geo->nothing) why = "every triangle is a single point", id = 1;
    else if (!writes) why = "it writes neither colour nor depth nor stencil", id = 2;
    else if (c->has_depth && !c->depth_func && !c->two_sided && !c->stencil.zfail) why = "the depth test never passes", id = 3;
    else if ((c->set & GXC_ST_VIEWPORT) && (c->vp_scale[0] == 0.0f || c->vp_scale[1] == 0.0f)) why = "the viewport has no size", id = 4;
    else if ((c->set & GXC_ST_VIEWPORT) && c->target &&
             (c->vp_off[0] + fabsf(c->vp_scale[0]) <= 0.0f || c->vp_off[1] + fabsf(c->vp_scale[1]) <= 0.0f ||
              c->vp_off[0] - fabsf(c->vp_scale[0]) >= (f32)c->colour_w || c->vp_off[1] - fabsf(c->vp_scale[1]) >= (f32)c->colour_h) &&
             c->colour_bytes)
        why = "the viewport lies outside the picture", id = 5;
    else if (c->clip_mode == 1u) why = "the region clip takes everything", id = 6;
    if (why) GXC_FAULT(DRAWS_NOTHING, id, "%s (%u indices)", why, count);
    /* one picture's viewport in another's scene: a part of it, blown up. (Square ones: a shadow map drawn tile by tile.) */
    if ((c->set & GXC_ST_VIEWPORT) && c->target && c->colour_bytes && fabsf(c->vp_scale[0]) != fabsf(c->vp_scale[1]) &&
        (fabsf(c->vp_scale[0]) * 2.0f > (f32)c->colour_w + 0.5f || fabsf(c->vp_scale[1]) * 2.0f > (f32)c->colour_h + 0.5f))
        GXC_FAULT(BAD_VALUE, 55, "a viewport of %g x %g in a picture of %u x %u", (double)fabsf(c->vp_scale[0]) * 2.0, (double)fabsf(c->vp_scale[1]) * 2.0,
                  (unsigned)c->colour_w, (unsigned)c->colour_h);
}

/* Seen again now and then: a mesh whose bytes changed after it was checked is checked again. */
static void recheck_some(void) {
    static u32 at;
    static u64 sum[GEOMETRIES];
    for (u32 n = 0; n < 4u; n++, at = (at + 1u) & (GEOMETRIES - 1u)) {
        Geometry *g = &s_geo[at];
        if (!g->used || g->epoch || !g->va->live || g->va->gen != g->vgen || !g->ia->live || g->ia->gen != g->igen) {
            sum[at] = 0;
            continue;
        }
        const u64 h = gxc_hash(g->ib, g->count * 2u) ^ (u64)(uintptr_t)g->ib ^ g->count;
        if (sum[at] && sum[at] != h && gxc_find_alloc(g->ib)) g->used = 0;
        sum[at] = h;
    }
}

void gxc_check_scene_begin(void) { recheck_some(); }

void gxc_check_draw(SceGxmContext *c, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt, const void *ib, u32 count, u32 wrap) {
    struct SceGxmVertexProgram *vp = (struct SceGxmVertexProgram *)(uintptr_t)c->vp;
    struct SceGxmFragmentProgram *fp = (struct SceGxmFragmentProgram *)(uintptr_t)c->fp;
    const u32 per = wrap ? wrap : count, instances = wrap ? count / wrap : 1u, now = gxc_scene_now();
    gxc_draw.vgxp = vp->gxp, gxc_draw.fgxp = fp->gxp;
    gxc_draw.mesh = NULL, gxc_draw.mesh_id = 0, gxc_draw.submesh = gxc_draw.material = -1;
    gxc_st.draws++;
    gxc_st.indices += count;
    gxc_st.instances += instances;
    if (!vp->refs || !fp->refs) {
        GXC_FAULT(PROGRAM_RELEASED, 0, "%s was released", vp->refs ? fp->gxp->name : vp->gxp->name);
        return;
    }
    vp->last_scene = fp->last_scene = now;
    if (fp->vertex && fp->vertex != vp->gxp && (fp->gxp->varyings & ~vp->gxp->varyings))
        GXC_FAULT(PROGRAM_PAIR, 0, "%s was made for %s and reads what %s does not write", fp->gxp->name, fp->vertex->name, vp->gxp->name);
    if (!count || (prim == SCE_GXM_PRIMITIVE_TRIANGLES && per % 3u)) {
        GXC_FAULT(INDEX_COUNT, 2, "%u indices%s", per, count ? ": no whole triangles" : "");
        if (!count) return;
    }
    if (instances > 1u && !vp->stream_inst) GXC_FAULT(INDEX_COUNT, 3, "%u instances, but nothing differs between them", instances);
    if (instances > 64000u) GXC_FAULT(INDEX_COUNT, 4, "%u instances (below 64000 with 16-bit indexing)", instances);

    Geometry *geo = NULL;
    if (!(vp->stream_index & 1u)) {
        /* the first stream is per instance or unread */
    } else if (!c->stream[0]) {
        GXC_FAULT(STREAM_UNSET, 0, "vertex stream 0: this scene did not set it");
    } else {
        if (vp->nattr && ((uintptr_t)c->stream[0] & ((vp->float_stream & 1u) && vp->pos >= 0 ? (u32)vp->attr[vp->pos].elem - 1u : 1u)))
            GXC_FAULT(MISALIGNED, 50, "vertex stream 0 at %p", c->stream[0]);
        geo = geometry(c, ib, fmt, per);
    }
    if (geo) {
        geo->va->last_scene = geo->ia->last_scene = now;
        if (geo->epoch) {
            const u32 isize = fmt == SCE_GXM_INDEX_FORMAT_U32 ? 4u : 2u;
            if (geo->ia->frame_ring) gxc_note_content(ib, per * isize, "an index buffer of this frame");
            if (geo->va->frame_ring && !(geo->faults[GXC_INDEX_RANGE >> 5] >> (GXC_INDEX_RANGE & 31) & 1u))
                gxc_note_content(geo->vb, geo->max_index * vp->stride[0] + vp->end[0], "vertices of this frame");
        }
    }
    for (u32 m = (u32)(vp->stream_index | vp->stream_inst) & ~1u; m; m &= m - 1u)
        check_stream(c, (u32)__builtin_ctz(m), geo ? geo->max_index + 1u : 1u, instances);

    check_buffers(c, 0, vp->gxp);
    check_buffers(c, 1, fp->gxp);
    check_default(c, 0, vp->gxp, geo);
    check_default(c, 1, fp->gxp, NULL);

    if (c->tex_fp != fp || c->tex_vp != vp || c->tex_seen[0] != c->tex_serial[0] || c->tex_seen[1] != c->tex_serial[1] || c->tex_scene != now ||
        c->tex_epoch != gxc_free_serial()) {
        check_textures(c, 0, vp->gxp);
        check_textures(c, 1, fp->gxp);
        c->tex_fp = fp, c->tex_vp = vp, c->tex_scene = now, c->tex_epoch = gxc_free_serial();
        c->tex_seen[0] = c->tex_serial[0], c->tex_seen[1] = c->tex_serial[1];
    }
    check_state(c, geo, count);

    /* wholly outside the view: only the per-draw block has the matrix from stored positions to the screen */
    if (geo && geo->hi[0] >= geo->lo[0]) {
        const f32 *clip = NULL;
        u32 n = 1, step = 0;
        if (vp->inst_rows >= 8u) {
            for (u32 s = 1; s < 4; s++)
                if (vp->stream_inst >> s & 1) clip = (const f32 *)c->stream[s], n = instances, step = vp->stride[s] / 4u;
            if (clip && !gxc_find_alloc(clip)) clip = NULL;
        } else if (c->def[0]) {
            for (u32 i = 0; i < vp->gxp->nparams && !clip; i++)
                if (vp->gxp->param[i].role == GXC_ROLE_BLOCK) clip = (const f32 *)c->def[0] + vp->gxp->param[i].resource;
        }
        if (clip) {
            u32 out = 0;
            for (u32 i = 0; i < n; i++, clip += step) {
                const f32 s = fabsf(clip[0]) + fabsf(clip[1]) + fabsf(clip[2]) + fabsf(clip[4]) + fabsf(clip[5]) + fabsf(clip[6]);
                if (s == 0.0f) GXC_FAULT(MATRIX_SCALE, 3, "the draw's matrix has no size: it draws a point");
                out += (u32)box_outside(clip, geo);
            }
            if (out == n) gxc_st.draws_offscreen++;
        }
    }
}

void gxc_check_reset(void) {
    memset(s_tex, 0, sizeof s_tex);
    memset(s_geo, 0, sizeof s_geo);
    memset(s_buf, 0, sizeof s_buf);
}
