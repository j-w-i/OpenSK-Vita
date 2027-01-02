/* OskGpuApi implementation: in-place mesh / texture / terrain payloads.
 *
 * Payload memory comes from the GPU pools (CDRAM preferred). The asset layer's IO thread reads the
 * pak payload straight into it; *_create only validates headers, copies the small per-submesh draw
 * records into cached CPU memory and builds SceGxmTexture descriptors. Vertex/index/texel data are
 * used exactly where they were read. *_destroy defers the GPU free behind the frame fence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/stat.h>

#include <math.h>

#include <osk/effpal.h>
#include <osk/landscape.h>
#include <osk/skin.h>
#include <osk/world.h>

#include "asset/mesh_brim.h"
#include "asset/mesh_edge.h"
#include "asset/resource.h"
#include "gfx/gfx_actorshade.h"
#include "gfx/gfx_lightset.h"
#include "gfx/gfx_matpool.h"
#include "gfx/gfx_texlayout.h"
#include "gfx_internal.h"
#include "world/synth_mesh.h"
#include "gfx/gfx_meshlod.h"
#include "gfx/gfx_matanim.h"
#include "gfx/nm_tilt_table.h"

enum { PEND_FREE = 0, PEND_MESH, PEND_TEX, PEND_TERRAIN };

typedef struct Pending {
    GfxMem mem;
    u32 size;
    u8 kind;
} Pending;

static Pending s_pend[GFX_MAX_PENDING];
static GfxMeshObj s_mesh[GFX_MAX_MESHES];
static GfxTextureObj s_tex[GFX_MAX_TEXTURES];
static u16 s_mesh_gen[GFX_MAX_MESHES], s_tex_gen[GFX_MAX_TEXTURES];
static u32 s_mesh_free[GFX_MAX_MESHES], s_tex_free[GFX_MAX_TEXTURES];
static GfxHandles s_mesh_h, s_tex_h;

/* cached CPU arena for submesh draw records */
static u8 *s_cpu_arena;
static GfxRange s_cpu_range;
static GfxRangeNode s_cpu_nodes[GFX_MAX_MESHES * 2];

static OskGpuTexture s_default_tex, s_default_normal;

/* ---- shared material blocks (E4) --------------------------------------------------------------- */
/* Every E-ABI submesh used to own a private 128 B OskShMaterial, so the material uniform buffer was rebound on
 * every mesh change even when the contents were identical. Blocks are now content-addressed and refcounted:
 * 64-block pages (8 KB) are allocated from CDRAM on demand, up to GFX_MB_MAX_PAGES. */
#define GFX_MB_PAGE_BLOCKS 64u
#define GFX_MB_MAX_PAGES 256u /* 16384 blocks, 2 MB */
static GfxMatPool s_mb;
static u8 *s_mb_pages[GFX_MB_MAX_PAGES];
static u8 *s_mb_cpu_pages[GFX_MB_MAX_PAGES]; /* cached copies: acquire compares + CPU readers never touch CDRAM */
static GfxMatSlot s_mb_slots[GFX_MB_MAX_PAGES * GFX_MB_PAGE_BLOCKS];
static u32 s_mb_buckets[8192];

static void *mb_page_alloc(void *user, u32 bytes) {
    (void)user;
    GfxMem m;
    if (gfx_mem_alloc(bytes, 16, GFX_POOL_CDRAM, &m) < 0) return NULL;
    return m.ptr; /* pages live for the renderer's lifetime */
}

const void *gfx_matblock_acquire(const void *block128, u16 *slot) {
    u32 s = gfx_matpool_acquire(&s_mb, block128, g_gfx.frame, g_gfx.completed);
    if (s == GFX_MATPOOL_NONE) {
        *slot = GFX_MAT_SLOT_NONE;
        return NULL;
    }
    *slot = (u16)s;
    return gfx_matpool_ptr(&s_mb, s);
}

const void *gfx_matblock_cpu(u16 slot, const void *gpu_block) {
    return slot != GFX_MAT_SLOT_NONE ? gfx_matpool_cpu_ptr(&s_mb, slot) : gpu_block;
}

void gfx_matblock_release(u16 slot) {
    if (slot != GFX_MAT_SLOT_NONE) gfx_matpool_release(&s_mb, slot, gfx_release_frame());
}

void gfx_matblock_stats(u32 *unique_live, u32 *refs_live, u32 *zero_cached, u32 *pages) {
    if (unique_live) *unique_live = s_mb.unique_live;
    if (refs_live) *refs_live = s_mb.refs_live;
    if (zero_cached) *zero_cached = s_mb.zero_cached;
    if (pages) *pages = s_mb.page_count;
}

/* ---- T-FXANIM material animation slots (osk/mesh.h v1.6, gfx/gfx_matanim.h) ----------------------------------
 * One slot per animated submesh of a live mesh: CPU copies of the rest OskMaterial and rest block, the material's tracks
 * and keys (in the mesh's CPU arena node, after the draw records), and this frame's block in the frame ring. */
#define GFX_MAX_MATANIM 512
typedef struct GfxMatAnimSlot {
    OskMaterial rest;
    f32 base[8][4];               /* rest OskShMaterial (OSK_M_COUNT float4) */
    const OskMatAnimTrack *tracks; /* the material's tracks (CPU copy) */
    const OskMatAnimKey *keys;    /* the mesh's key array (CPU copy), indexed by track.key_first */
    const void *ub;               /* block of frame `frame` (frame ring) */
    u32 frame;
    u16 track_count, next_free;   /* next_free: 1 + next free slot, 0 = end */
    /* issue #4: osk_gfx_mesh_anim_time's clock (f32 bits) instead of the global one, MATANIM_GLOBAL = none. Written by
     * the game thread while the render thread reads it (T-RT): one atomic word, read once per evaluation. */
    u32 clock_bits;
    u32 ub_bits;                  /* clock_bits `ub` was evaluated with */
    f32 ub_alpha;                 /* EMIT.a of `ub` */
    u32 same;                     /* what it is made of (rest state, tracks, keys), as a number: equal ones share their block */
} GfxMatAnimSlot;
/* This frame's blocks by GfxMatAnimSlot.same: 112 cloud banks have one material between them, and so have the torches of a hall. */
static struct { const void *ub; u32 same, frame, clock_bits; f32 v[8][4]; } s_anim_done[16];
#define MATANIM_GLOBAL 0xFFFFFFFFu /* a NaN pattern: never the bits of a clock >= 0 */
static GfxMatAnimSlot s_anim[GFX_MAX_MATANIM];
static u16 s_anim_free;           /* 1 + first free slot, 0 = none */
static u32 s_anim_init, s_anim_live, s_anim_full_logged, s_anim_off;
static u32 s_hairnm_off;  /* T-CHARS3 A/B: ux0:data/opensk/gfx_hairnm_off = normal-mapped hair untinted (pre-T-CHARS3) */
static u32 s_glowmap_off; /* T-INTROVIS A/B: ux0:data/opensk/gfx_glowmap_off = uniform EMIT (pre-T-INTROVIS look) */
static u32 s_skinspec_off; /* A/B: ux0:data/opensk/gfx_skinspec_off = skinned armour without sun specular */
static u32 s_mlp_on;       /* C6 opt-in: ux0:data/opensk/gfx_mlp_on = multi-layer parallax inner layer (+5.7-6.0 ms GPU in
                            * Alftand on hardware, darker than Skyrim there; off = the outer layer only, as before C6) */
static f32 s_anim_clock;

static u32 hash_bytes(u32 h, const void *p, size_t n) {
    const u8 *b = (const u8 *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}
static u32 matanim_same(const GfxMatAnimSlot *a) {
    u32 h = hash_bytes(hash_bytes(2166136261u, &a->rest, sizeof a->rest), a->base, sizeof a->base);
    for (u32 i = 0; i < a->track_count; i++) {
        OskMatAnimTrack t = a->tracks[i];
        const u32 first = t.key_first;
        t.key_first = 0;
        h = hash_bytes(hash_bytes(h, &t, sizeof t), a->keys + first, t.key_count * sizeof *a->keys);
    }
    return h;
}

static u16 matanim_alloc(const OskMaterial *rest, const OskShMaterial *blk, const OskMatAnimTrack *tracks, u32 n,
                         const OskMatAnimKey *keys) {
    if (!s_anim_init) {
        for (u32 i = 0; i < GFX_MAX_MATANIM; i++) s_anim[i].next_free = (u16)(i + 2u < GFX_MAX_MATANIM + 1u ? i + 2u : 0u);
        s_anim_free = 1;
        s_anim_init = 1;
    }
    if (!s_anim_free) {
        if (!s_anim_full_logged++) GFX_LOGE("T-FXANIM: %u material animation slots in use, new ones stay static", GFX_MAX_MATANIM);
        return 0;
    }
    u16 id = s_anim_free;
    GfxMatAnimSlot *a = &s_anim[id - 1];
    s_anim_free = a->next_free;
    a->rest = *rest;
    memcpy(a->base, blk, sizeof a->base);
    a->tracks = tracks;
    a->keys = keys;
    a->track_count = (u16)n;
    a->ub = NULL;
    a->frame = 0;
    a->next_free = 0;
    __atomic_store_n(&a->clock_bits, MATANIM_GLOBAL, __ATOMIC_RELAXED);
    a->ub_bits = MATANIM_GLOBAL;
    a->same = matanim_same(a);
    s_anim_live++;
    return id;
}

static void matanim_free(u16 id) {
    if (!id || id > GFX_MAX_MATANIM) return;
    GfxMatAnimSlot *a = &s_anim[id - 1];
    a->ub = NULL; /* frame-ring memory: nothing to fence */
    a->tracks = NULL;
    a->next_free = s_anim_free;
    s_anim_free = id;
    s_anim_live--;
}

void gfx_matanim_set_clock(f32 seconds) { s_anim_clock = seconds; }
u32 gfx_matanim_live(void) { return s_anim_live; }

const void *gfx_matanim_ub(u16 id, const void *fallback) {
    if (!id || id > GFX_MAX_MATANIM || s_anim_off) return fallback;
    GfxMatAnimSlot *a = &s_anim[id - 1];
    const u32 cb = __atomic_load_n(&a->clock_bits, __ATOMIC_RELAXED);
    if (a->frame == g_gfx.frame && a->ub && a->ub_bits == cb) return a->ub;
    const u32 k = a->same & 15u;
    if (s_anim_done[k].same == a->same && s_anim_done[k].frame == g_gfx.frame && s_anim_done[k].clock_bits == cb && s_anim_done[k].ub) {
        a->ub = s_anim_done[k].ub, a->ub_alpha = s_anim_done[k].v[OSK_M_EMIT][3], a->ub_bits = cb, a->frame = g_gfx.frame;
        return a->ub;
    }
    OskShMaterial *b = (OskShMaterial *)gfx_frame_alloc(sizeof(OskShMaterial), 16);
    if (!b) return fallback;
    f32 clock = s_anim_clock;
    if (cb != MATANIM_GLOBAL) memcpy(&clock, &cb, sizeof clock);
    f32 tmp[8][4]; /* built in cached memory, written to the uncached ring once */
    memcpy(tmp, a->base, sizeof tmp);
    osk_matanim_eval(tmp, &a->rest, a->tracks, a->track_count, a->keys, clock, cb != MATANIM_GLOBAL ? cb & 15u : 0u);
    memcpy(b, tmp, sizeof tmp);
    memcpy(s_anim_done[k].v, tmp, sizeof tmp);
    s_anim_done[k].same = a->same, s_anim_done[k].frame = g_gfx.frame, s_anim_done[k].clock_bits = cb, s_anim_done[k].ub = b;
    a->ub = b;
    a->ub_alpha = tmp[OSK_M_EMIT][3];
    a->ub_bits = cb;
    a->frame = g_gfx.frame;
    g_gfx_extra_building.matanim_evals++;
    return b;
}

/* The material block a submesh is drawn with in this frame, and the same in cached memory (the ring's is slow to read). */
const void *gfx_sub_block(const GfxSubDraw *d, const f32 (**cpu)[4]) {
    const void *ub = d->anim ? gfx_matanim_ub(d->anim, d->mat_ub) : d->mat_ub;
    *cpu = (const f32 (*)[4])gfx_matblock_cpu(d->mat_slot, d->mat_ub);
    if (ub == d->mat_ub) return ub;
    const u32 k = s_anim[d->anim - 1].same & 15u;
    *cpu = s_anim_done[k].ub == ub && s_anim_done[k].frame == g_gfx.frame ? (const f32 (*)[4])s_anim_done[k].v : (const f32 (*)[4])ub;
    return ub;
}

/* Nothing of the submesh shows this frame (blended by an alpha that is 0). */
int gfx_sub_unseen(const GfxSubDraw *d) {
    if (d->sheer != GFX_SHEER_ANIM) return d->sheer == GFX_SHEER_GONE;
    if (s_anim_off || !gfx_matanim_ub(d->anim, NULL)) return 0;
    return s_anim[d->anim - 1].ub_alpha <= 0.0f;
}

/* T-CHARS2 A/B (mesh.h [v1.8]): ux0:data/opensk/gfx_skinss_off draws skin with the T-CHARS programs (no soft light /
 * specular), gfx_eyeenv_off draws eyes without the cube map. Read before any mesh is created. */
u32 g_gfx_actorshade_flags;
u32 g_gfx_skin_compact_off; /* A/B: ux0:data/opensk/gfx_skin_compact_off = every skinned draw uses the full palette program */
void gfx_actorshade_init(void) {
    SceIoStat st;
    g_gfx_actorshade_flags = 0;
    if (sceIoGetstat("ux0:data/opensk/gfx_skinss_off", &st) >= 0) g_gfx_actorshade_flags |= OSK_GFX_ACTORSHADE_NO_SS;
    if (sceIoGetstat("ux0:data/opensk/gfx_eyeenv_off", &st) >= 0) g_gfx_actorshade_flags |= OSK_GFX_ACTORSHADE_NO_EYE;
    s_glowmap_off = sceIoGetstat("ux0:data/opensk/gfx_glowmap_off", &st) >= 0;
    GFX_LOGI("T-INTROVIS glow maps %s", s_glowmap_off ? "OFF (gfx_glowmap_off)" : "on");
    g_gfx_skin_compact_off = sceIoGetstat("ux0:data/opensk/gfx_skin_compact_off", &st) >= 0;
    GFX_LOGI("compact 1/4/24-bone skinning %s", g_gfx_skin_compact_off ? "OFF (gfx_skin_compact_off)" : "on");
    s_hairnm_off = sceIoGetstat("ux0:data/opensk/gfx_hairnm_off", &st) >= 0;
    GFX_LOGI("T-CHARS3 normal-mapped hair tint %s", s_hairnm_off ? "OFF (gfx_hairnm_off)" : "on");
    s_skinspec_off = sceIoGetstat("ux0:data/opensk/gfx_skinspec_off", &st) >= 0;
    GFX_LOGI("skinned specular %s", s_skinspec_off ? "OFF (gfx_skinspec_off)" : "on");
    s_mlp_on = sceIoGetstat("ux0:data/opensk/gfx_mlp_on", &st) >= 0;
    GFX_LOGI("C6 multi-layer parallax %s", s_mlp_on ? "ON (gfx_mlp_on)" : "off");
    GFX_LOGI("T-CHARS2 skin soft light + specular %s, eye env map %s",
             (g_gfx_actorshade_flags & OSK_GFX_ACTORSHADE_NO_SS) ? "OFF (gfx_skinss_off)" : "on",
             (g_gfx_actorshade_flags & OSK_GFX_ACTORSHADE_NO_EYE) ? "OFF (gfx_eyeenv_off)" : "on");
}

/* CPU cost of one animated material block (cached-memory build, no ring write), logged once at init. Cases: a two-track
 * UV scroll (rapids: linear V + 2-key U), and a 4-track material with full 32-key curves (worst case the converter
 * writes). */
void gfx_matanim_selftime(void) {
    SceIoStat st; /* A/B: ux0:data/opensk/gfx_matanim_off draws every material at its rest state (pre-T-FXANIM look) */
    s_anim_off = sceIoGetstat("ux0:data/opensk/gfx_matanim_off", &st) >= 0;
    if (s_anim_off) GFX_LOGI("T-FXANIM material animation OFF (gfx_matanim_off)");
    static OskMatAnimTrack tr[4];
    static OskMatAnimKey keys[4 * OSK_MATANIM_MAX_KEYS];
    OskMaterial m;
    memset(&m, 0, sizeof m);
    m.flags = OSK_MAT_EFFECT | OSK_MAT_EFFECT_FALLOFF;
    m.shader_class = OSK_SHADER_EFFECT;
    m.uv_scale[0] = m.uv_scale[1] = 1.0f;
    m.emissive[0] = m.emissive[1] = m.emissive[2] = m.emissive[3] = m.alpha = 1.0f;
    static const u8 tg[4] = {OSK_MATANIM_UV_OFFSET_V, OSK_MATANIM_UV_OFFSET_U, OSK_MATANIM_ALPHA, OSK_MATANIM_FALLOFF_STOP};
    for (u32 t = 0; t < 4; t++) {
        memset(&tr[t], 0, sizeof tr[t]);
        tr[t].target = tg[t];
        tr[t].components = 1;
        tr[t].frequency = 1.0f;
        tr[t].stop = 5.333f + (f32)t;
        tr[t].key_first = (u16)(t * OSK_MATANIM_MAX_KEYS);
        for (u32 k = 0; k < OSK_MATANIM_MAX_KEYS; k++) {
            keys[t * OSK_MATANIM_MAX_KEYS + k].time = tr[t].stop * (f32)k / (f32)(OSK_MATANIM_MAX_KEYS - 1);
            keys[t * OSK_MATANIM_MAX_KEYS + k].value[0] = (f32)((k * 7u) % 5u) * 0.2f;
        }
    }
    f32 blk[8][4], sum = 0.0f;
    memset(blk, 0, sizeof blk);
    double us[2];
    for (int v = 0; v < 2; v++) {
        u32 nt = v ? 4u : 2u;
        tr[0].key_count = tr[1].key_count = (u16)(v ? OSK_MATANIM_MAX_KEYS : 2u);
        tr[2].key_count = tr[3].key_count = OSK_MATANIM_MAX_KEYS;
        u64 t0 = gfx_time_us();
        for (int i = 0; i < 2048; i++) {
            f32 tmp[8][4];
            memcpy(tmp, blk, sizeof tmp);
            osk_matanim_eval(tmp, &m, tr, nt, keys, (f32)i * 0.0333f, 0);
            sum += tmp[OSK_M_UV][3] + tmp[OSK_M_EMIT][3];
        }
        us[v] = (double)(gfx_time_us() - t0) / 2048.0;
    }
    GFX_LOGI("T-FXANIM material animation block: %.3f us (2-track UV scroll), %.3f us (4 tracks x 32 keys) per material "
             "per frame (2048 evals; checksum %.1f)", us[0], us[1], (double)sum);
}

static void subs_release_blocks(GfxSubDraw *subs, u32 n) {
    for (u32 i = 0; i < n; i++) {
        gfx_matblock_release(subs[i].mat_slot);
        subs[i].mat_slot = GFX_MAT_SLOT_NONE;
        subs[i].mat_ub = NULL;
        matanim_free(subs[i].anim); /* T-FXANIM */
        subs[i].anim = 0;
    }
}
static GfxMem s_terrain_ib_mem;
static u32 s_terrain_ib_count;
static GfxMem s_terrain_ib_lod_mem;
static u32 s_terrain_ib_lod_count;

/* ---- material -> program mapping ------------------------------------------------------------- */
/* Agent E's programs (engine/shaders, ABI in shaders/shader_abi.h) are tried first; when a pairing
 * cannot be built (blob missing, mesh layout lacks an attribute the program reads) the bring-up
 * shaders take over so the object still renders. */
#include "shaders/embed_shaders.h"
#include "shaders/shader_abi.h"

static int has_blob(const char *n) { return osk_shader_blob(n, NULL) != NULL; }

static int blend_from_ni(u8 src, u8 dst) {
    /* NiAlphaProperty: 0 ONE 1 ZERO 2 SRC_COLOR 3 INV_SRC_COLOR 4 DEST_COLOR 5 INV_DEST_COLOR
     * 6 SRC_ALPHA 7 INV_SRC_ALPHA 8 DEST_ALPHA 9 INV_DEST_ALPHA 10 SRC_ALPHA_SATURATE.
     * The common pairs map onto the shared ids (fewer distinct fragment programs); every other pair is
     * reproduced exactly with GFX_BLEND_NI. */
    if (src == 6 && dst == 7) return GFX_BLEND_ALPHA;
    if (src == 6 && dst == 0) return GFX_BLEND_ADD_ALPHA;
    if (src == 0 && dst == 0) return GFX_BLEND_ADD;
    if (src == 4 && dst == 1) return GFX_BLEND_MUL;
    if (src > 10 || dst > 10) return GFX_BLEND_ALPHA;
    return GFX_BLEND_NI(src, dst);
}

static int blend_is_additive(int blend) {
    return blend == GFX_BLEND_ADD || blend == GFX_BLEND_ADD_ALPHA || ((blend & 0x100) && (blend & 0xF) == 0);
}

/* Submeshes that Skyrim never draws as surfaces (counted in osk_gfx_extra_stats().skipped_submeshes):
 *  (a) OSK_MAT_REFRACTION (contract v1.3): refraction-only heat shimmer; there is no distortion pass yet.
 *      The diffuse == normal test stays as a fallback for paks converted before v1.3.
 *  (b) BSSkyShaderProperty shapes (OSK_MAT_SKY): sky-dome parts. sky_v treats geometry as directions
 *      weighted by vertex colour, which these meshes do not carry, so the built-in dome (gfx_sky.c) replaces
 *      them. meshes/sky/clouds.nif cloud layers come from sky.osk instead (T-SKY, osk/sky.h, gfx_sky.c).
 * Editor markers and particle-emitter source shapes are dropped by the converter since v1.3, so the
 * earlier osk-view-style effect heuristics (no NiAlphaProperty / untextured) are gone. */
u32 g_gfx_skipped_submeshes;
static int material_skipped(const OskMaterial *m) {
    if ((m->flags & OSK_MAT_SKY) || m->shader_class == OSK_SHADER_SKY) return 1;
    if (m->flags & OSK_MAT_REFRACTION) return 1;
    if (!(m->flags & OSK_MAT_EFFECT) && m->diffuse_key && m->diffuse_key == m->normal_key) return 1;
    return 0;
}

static f32 half_to_f32(u16 h) {
    u32 s = (u32)(h & 0x8000u) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, u;
    if (!e) { /* zero / subnormal */
        f32 v = (f32)m * (1.0f / 16777216.0f);
        return s ? -v : v;
    }
    if (e == 31) u = s | 0x7F800000u | (m << 13);
    else u = s | ((e + 112) << 23) | (m << 13);
    f32 f;
    memcpy(&f, &u, 4);
    return f;
}

/* T-INTROVIS: an opaque static lit material with a glow map (Skyrim shader type 2 / SLSF2 Glow_Map, OSK_MAT_GLOW +
 * glow_key) draws with a *_glow_f program that samples it on unit 2 (GfxSubDraw.xtex GLOW): emissive = EMIT * glow
 * instead of a uniform EMIT, which drew burnt planks / rubble flat orange. Skinned FACEGEN reuses glow_key for the
 * facetint and is excluded by the layout. */
static int glow_mapped(const OskMaterial *m, int layout) {
    /* skinned glow (Draugr eyes, Daedric armour, atronachs, dragon priest masks) draws with the *_glow_nosh_f twins;
     * only the plain LIT / LIT_NM classes (FACEGEN / SKIN / HAIR reuse their extra texture slots) */
    return (layout == OSK_VF_STATIC || layout == OSK_VF_STATIC_NM || layout == OSK_VF_SKINNED) &&
           (m->flags & OSK_MAT_GLOW) && m->glow_key &&
           !(m->flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_EFFECT | OSK_MAT_WATER | OSK_MAT_SKY |
                         OSK_MAT_TREE_ANIM | OSK_MAT_LAYER_PARALLAX)) &&
           (m->shader_class == OSK_SHADER_LIT || m->shader_class == OSK_SHADER_LIT_NM) &&
           !(g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS) && !s_glowmap_off;
}

/* The same for the per-vertex lit programs, which plants and everything with an alpha test draw with (Blackreach's
 * mushrooms, burnt rubble, spriggans): lit_glow*_f, lit_glow_at*_f. */
static int glow_mapped_vl(const OskMaterial *m, int layout) {
    OskMaterial t = *m;
    if (osk_material_shines(m) && !(m->flags & OSK_MAT_ALPHA_TEST)) return 0;
    t.flags &= ~(u32)(OSK_MAT_ALPHA_TEST | OSK_MAT_AT_SOLID | OSK_MAT_TREE_ANIM);
    if (t.shader_class == OSK_SHADER_FOLIAGE) t.shader_class = OSK_SHADER_LIT;
    else if (!(m->flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_TREE_ANIM))) return 0;
    return glow_mapped(&t, layout);
}

/* C6 (mesh.h [v1.11]): an opaque static normal-mapped material with Skyrim's multi-layer parallax draws with the
 * *_mlp_f twins of the specular programs: the inner layer (glow_key, unit 2 like a glow map: GfxSubDraw.xtex GLOW) shows
 * through where the outer diffuse alpha is low, offset by the view slope (ice cave walls, glaciers, windows). */
static int layer_parallax(const OskMaterial *m, int layout) {
    return layout == OSK_VF_STATIC_NM && (m->flags & OSK_MAT_LAYER_PARALLAX) && m->glow_key &&
           (m->flags & OSK_MAT_NORMAL_MAP) && (m->flags & OSK_MAT_SPECULAR) && m->specular[3] > 0.0f &&
           !(m->flags & (OSK_MAT_ALPHA_TEST | OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT | OSK_MAT_WATER | OSK_MAT_SKY |
                         OSK_MAT_TREE_ANIM | OSK_MAT_MODEL_SPACE_NORMALS)) &&
           m->shader_class == OSK_SHADER_LIT_NM && !(g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS) && s_mlp_on;
}

/* ---- T-EFFECT2 (effect_fast.txt): fitted effect palettes (osk/effpal.h), copied by osk_gfx_set_effect_palettes ---- */
#define GFX_MAX_EFFPALS 1024
static OskEffPal s_effpal[GFX_MAX_EFFPALS];
static u32 s_effpal_count;

void osk_gfx_set_effect_palettes(const OskEffPal *fits, u32 count) {
    s_effpal_count = fits ? (count < GFX_MAX_EFFPALS ? count : GFX_MAX_EFFPALS) : 0;
    if (s_effpal_count) memcpy(s_effpal, fits, s_effpal_count * sizeof *fits);
    GFX_LOGI("T-EFFECT2: %u fitted palettes", s_effpal_count);
}

static const OskEffPal *effpal_find(u64 key) {
    u32 lo = 0, hi = s_effpal_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (s_effpal[mid].palette_key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < s_effpal_count && s_effpal[lo].palette_key == key ? &s_effpal[lo] : NULL;
}

/* The folded effect programs draw this material: every alpha-blended effect except a greyscale-to-palette colour that
 * has no fit or is brightened past 1 (*_pal_f rescales those per pixel). *fit = its palette fit, NULL = no palette
 * colour. */
static int effect_fast(const OskMaterial *m, const OskEffPal **fit) {
    *fit = NULL;
    if (!g_gfx.effect_fast || !((m->flags & OSK_MAT_EFFECT) || m->shader_class == OSK_SHADER_EFFECT) ||
        !(m->flags & OSK_MAT_ALPHA_BLEND) || (g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS))
        return 0;
    if (!(m->flags & OSK_MAT_PALETTE_COLOR)) return 1;
    if (m->emissive[3] > 1.0f || (m->flags & OSK_MAT_SHADER_ANIM)) return 0; /* (an animated one: mesh_create has a look) */
    *fit = effpal_find(m->env_mask_key);
    return *fit != NULL;
}

/* Bit-identical zero-specular-RGB guard: 343 materials in meshes.osk set OSK_MAT_SPECULAR with gloss > 0 but
 * specular RGB = (0,0,0), where sun * (0 * s) == 0 identically. Animated materials keep specular in case a track sets it. */
static inline int mat_has_specular(const OskMaterial *m) {
    return (m->flags & OSK_MAT_SPECULAR) && m->specular[3] > 0.0f &&
           (m->specular[0] > 1e-4f || m->specular[1] > 1e-4f || m->specular[2] > 1e-4f ||
            (m->flags & OSK_MAT_SHADER_ANIM));
}

/* E program pairing for a material (see the pairing table in shader_abi.h). */
static void abi_pair(const OskMaterial *m, int layout, int blend, const char **vs, const char **fs) {
    int at = (m->flags & OSK_MAT_ALPHA_TEST) != 0;
    int nm = (layout == OSK_VF_STATIC_NM || layout == OSK_VF_SKINNED) && (m->flags & OSK_MAT_NORMAL_MAP) && !at &&
             !(m->flags & OSK_MAT_MODEL_SPACE_NORMALS);
    if (m->shader_class == OSK_SHADER_MAP_CLOUD) { *vs = "mapcloud_v"; *fs = "mapcloud_f"; return; }
    if ((m->flags & OSK_MAT_EFFECT) || m->shader_class == OSK_SHADER_EFFECT) {
        const OskEffPal *fit;
        if (blend != GFX_BLEND_NONE && effect_fast(m, &fit)) { /* T-EFFECT2 */
            const int add = !fit && blend_is_additive(blend);
            *vs = fit ? "effect2_fit_v" : (add ? "effect2_add_v" : "effect2_v");
            *fs = fit ? "effect2_fit_f" : (add ? "effect2_add_f" : "effect2_f");
            return;
        }
        *vs = "effect_v";
        if (blend == GFX_BLEND_NONE) *fs = "effect_at_f";
        else *fs = blend_is_additive(blend) ? "effect_add_f" : "effect_f";
        return;
    }
    if (m->flags & OSK_MAT_WATER) { /* .btr water shapes may carry another shader class */
        *vs = m->flags & OSK_MAT_WATER_FLOW ? "water_flow_v" : "water_v";
        *fs = "water_f";
        return;
    }
    if (layout == OSK_VF_SKINNED) { /* actors: skin / hair / armour */
        /* T-CHARS (mesh.h [v1.6]): model-space normal maps (FaceGen heads, bodies, hands) get their own vertex
         * program instead of the vertex-lit fallback; FACEGEN combines the facetint + detail maps, SKIN takes the
         * actor's skin colour per draw (uTint), HAIR tints by the vertex-green mask. */
        int msn = (m->flags & OSK_MAT_NORMAL_MAP) && (m->flags & OSK_MAT_MODEL_SPACE_NORMALS) && !at;
        /* T-CHARS2 (mesh.h [v1.8]): soft light through the _sk subsurface map + _s specular when the derived texture
         * is present (older paks keep the T-CHARS programs) */
        int ss = osk_actorshade_subsurface(m) && !(g_gfx_actorshade_flags & OSK_GFX_ACTORSHADE_NO_SS);
        /* Issue 4: alpha-tested skin / FaceGen (Khajiit heads) keep their programs with an _at fragment twin */
        const int sat = at && osk_actorshade_alpha_twin(m);
        if (sat) {
            msn = (m->flags & OSK_MAT_MODEL_SPACE_NORMALS) != 0;
            nm = !msn;
        }
        if (m->shader_class == OSK_SHADER_FACEGEN && msn) {
            *vs = ss ? "litnm_skin_msn_ss_v" : "litnm_skin_msn_v";
            *fs = ss ? (sat ? "litnm_facegen_ss_at_f" : "litnm_facegen_ss_f") : (sat ? "litnm_facegen_at_f" : "litnm_facegen_f");
            return;
        }
        if (m->shader_class == OSK_SHADER_SKIN && (msn || nm)) {
            if (ss) *vs = msn ? "litnm_skin_msn_tint_ss_v" : "litnm_skin_tint_ss_v";
            else *vs = msn ? "litnm_skin_msn_tint_v" : "litnm_skin_tint_v";
            *fs = ss ? (sat ? "litnm_tint_ss_at_f" : "litnm_tint_ss_f") : (sat ? "litnm_tint_at_f" : "litnm_tint_f");
            return;
        }
        /* hair tint only with v1.6 tint bytes: older paks keep the vertex-colour multiply (lit_skin_v) */
        if (!nm && !msn && osk_actorshade_hair_tinted(m)) {
            *vs = "lit_skin_hair_v";
            *fs = at ? "lit_at_nosh_f" : "lit_nosh_f";
            return;
        }
        /* T-CHARS3: normal-mapped HAIR layers (alpha-blended shells / hairlines: 3122 of 4754 NPC hair materials)
         * tint too; they drew the bare grey texture over the tinted alpha-tested strands */
        if (nm && osk_actorshade_hair_tinted(m) && !s_hairnm_off) { *vs = "litnm_skin_hair_v"; *fs = "litnm_fast_nosh_f"; return; }
        if (msn) { *vs = "litnm_skin_msn_v"; *fs = "litnm_f"; return; }
        if (!at && glow_mapped(m, layout)) { /* skinned glow map (emissive * glow texture on unit 2) */
            *vs = nm ? "litnm_skin_v" : "lit_skin_v";
            *fs = nm ? "litnm_glow_nosh_f" : "lit_glow_nosh_f";
            return;
        }
        /* worn metal armour, shields, dragons, automatons: sun specular like the static litnm_spec pair */
        if (nm && mat_has_specular(m) && !s_skinspec_off) {
            *vs = "litnm_skin_spec_v";
            *fs = "litnm_spec_fast_nosh_f";
            return;
        }
        *vs = nm ? "litnm_skin_v" : "lit_skin_v";
        *fs = nm ? "litnm_fast_nosh_f" : at ? (glow_mapped_vl(m, layout) ? "lit_glow_at_nosh_f" : "lit_at_nosh_f") : "lit_nosh_f";
        return;
    }
    switch (m->shader_class) {
    case OSK_SHADER_FOLIAGE:
        if (osk_material_shines(m)) { *vs = "lit_v"; *fs = at ? (glow_mapped_vl(m, layout) ? "lit_glow_at_f" : "lit_at_f") : "lit_f"; return; } /* two-sided metal, no plant: foliage_v fades close by */
        *vs = "foliage_v";
        if (glow_mapped_vl(m, layout)) *fs = at ? "lit_glow_at_nosh_f" : "lit_glow_nosh_f";
        else *fs = at ? "lit_at_nosh_f" : "lit_nosh_f";
        return;
    case OSK_SHADER_WATER: *vs = m->flags & OSK_MAT_WATER_FLOW ? "water_flow_v" : "water_v"; *fs = "water_f"; return;
    case OSK_SHADER_SKY: *vs = "sky_v"; *fs = "sky_f"; return;
    case OSK_SHADER_LOD:
        if (m->flags & OSK_MAT_MODEL_SPACE_NORMALS) { *vs = "lodmsn_v"; *fs = "lodmsn_f"; }
        else if ((m->flags & OSK_MAT_LOD_SNOW) && (m->flags & OSK_MAT_NORMAL_MAP) && layout == OSK_VF_STATIC && !at) {
            *vs = "lodsnowpx_v"; *fs = "lodsnowpx_f"; /* T-LODSNOW per pixel */
        }
        else { *vs = (m->flags & OSK_MAT_LOD_SNOW) && layout == OSK_VF_STATIC ? "lodsnow_v" : "lod_v"; *fs = at ? "lit_at_nosh_f" : "lit_nosh_f"; }
        return;
    default: /* LIT, LIT_NM, SKIN, HAIR */
        if (nm && layer_parallax(m, layout)) { *vs = "litnm_spec_v"; *fs = "litnm_spec_mlp_f"; return; } /* C6 */
        if (glow_mapped(m, layout)) { /* T-INTROVIS */
            if (nm && mat_has_specular(m)) { *vs = "litnm_spec_v"; *fs = "litnm_spec_glow_f"; }
            else if (nm) { *vs = "litnm_v"; *fs = "litnm_glow_f"; }
            else { *vs = "lit_v"; *fs = "lit_glow_f"; }
            return;
        }
        if (nm && mat_has_specular(m)) { *vs = "litnm_spec_v"; *fs = "litnm_spec_f"; }
        else if (nm) { *vs = "litnm_v"; *fs = "litnm_f"; }
        else if (m->flags & OSK_MAT_TREE_ANIM) {
            *vs = "foliage_v";
            if (glow_mapped_vl(m, layout)) *fs = at ? "lit_glow_at_nosh_f" : "lit_glow_nosh_f";
            else *fs = at ? "lit_at_nosh_f" : "lit_nosh_f";
        } else { *vs = "lit_v"; *fs = at ? (glow_mapped_vl(m, layout) ? "lit_glow_at_f" : "lit_at_f") : "lit_f"; }
        return;
    }
}

/* Point-light variant of a pairing (interiors). NULL vs = no variant (the base program is used). */
static void abi_pair_pl(const char *vs, const char *fs, const char **pvs, const char **pfs) {
    *pvs = NULL;
    *pfs = fs;
    if (!strcmp(fs, "litnm_spec_mlp_f")) { /* C6 multi-layer parallax keeps its inner layer with the lights */
        *pvs = "litnm_spec_pl2_v";
        *pfs = "litnm_spec_pl2_mlp_f";
        return;
    }
    /* Glow-mapped materials keep the glow sampler in their point-light twins (lit glow fragments are per-vertex lit,
     * so the lit_pl4_v family feeds them unchanged; the normal-mapped ones take the pl2 glow fragments). */
    if (strstr(fs, "_glow_f") || strstr(fs, "_glow_nosh_f") || strstr(fs, "_glow_at_")) {
        if (!strcmp(vs, "lit_v") || !strcmp(vs, "lit_shv_v")) *pvs = "lit_pl4_v";
        else if (!strcmp(vs, "foliage_v") || !strcmp(vs, "foliage_shv_v")) *pvs = "foliage_pl4_v";
        else if (!strcmp(vs, "lit_skin_v")) *pvs = "lit_skin_pl4_v";
        else if ((!strcmp(vs, "litnm_v") || !strcmp(vs, "litnm_spec_v")) && strstr(fs, "_glow_f")) {
            *pvs = "litnm_pl2_v";
            *pfs = "litnm_pl2_glow_f";
        } else if (!strcmp(vs, "litnm_skin_v") && !strcmp(fs, "litnm_glow_nosh_f")) {
            *pvs = "litnm_skin_pl2_v";
            *pfs = "litnm_pl2_glow_nosh_f";
        }
        return;
    }
    const int at_twin = strstr(fs, "_at_f") != NULL; /* issue 4: alpha-tested actor skin keeps the test */
    if (!strcmp(vs, "lit_v") || !strcmp(vs, "lit_shv_v")) *pvs = "lit_pl4_v";
    else if (!strcmp(vs, "foliage_v") || !strcmp(vs, "foliage_shv_v")) *pvs = "foliage_pl4_v";
    else if (!strcmp(vs, "lit_skin_v")) *pvs = "lit_skin_pl4_v";
    else if (!strcmp(vs, "litnm_skin_v") || !strcmp(vs, "litnm_skin_spec_v")) { *pvs = "litnm_skin_pl2_v"; *pfs = "litnm_pl2_fast_nosh_f"; }
    /* T-CHARS actor programs */
    else if (!strcmp(vs, "lit_skin_hair_v")) *pvs = "lit_skin_hair_pl4_v";
    else if (!strcmp(vs, "litnm_skin_hair_v")) { *pvs = "litnm_skin_hair_pl2_v"; *pfs = "litnm_pl2_fast_nosh_f"; }
    else if (!strcmp(vs, "litnm_skin_msn_v")) {
        *pvs = "litnm_skin_msn_pl2_v";
        *pfs = !strcmp(fs, "litnm_facegen_f") ? "litnm_facegen_pl2_f" : !strcmp(fs, "litnm_facegen_at_f") ? "litnm_facegen_at_pl2_f" : "litnm_pl2_f";
    }
    else if (!strcmp(vs, "litnm_skin_msn_tint_v")) { *pvs = "litnm_skin_msn_tint_pl2_v"; *pfs = at_twin ? "litnm_tint_at_pl2_f" : "litnm_tint_pl2_f"; }
    else if (!strcmp(vs, "litnm_skin_tint_v")) { *pvs = "litnm_skin_tint_pl2_v"; *pfs = at_twin ? "litnm_tint_at_pl2_f" : "litnm_tint_pl2_f"; }
    /* T-CHARS2 */
    else if (!strcmp(vs, "litnm_skin_msn_ss_v")) { *pvs = "litnm_skin_msn_ss_pl2_v"; *pfs = at_twin ? "litnm_facegen_ss_at_pl2_f" : "litnm_facegen_ss_pl2_f"; }
    else if (!strcmp(vs, "litnm_skin_msn_tint_ss_v")) { *pvs = "litnm_skin_msn_tint_ss_pl2_v"; *pfs = at_twin ? "litnm_tint_ss_at_pl2_f" : "litnm_tint_ss_pl2_f"; }
    else if (!strcmp(vs, "litnm_skin_tint_ss_v")) { *pvs = "litnm_skin_tint_ss_pl2_v"; *pfs = at_twin ? "litnm_tint_ss_at_pl2_f" : "litnm_tint_ss_pl2_f"; }
    else if (!strcmp(vs, "litnm_spec_v") && strcmp(fs, "litnm_spec_glow_f")) { *pvs = "litnm_spec_pl2_v"; *pfs = "litnm_spec_pl2_f"; }
    else if (!strcmp(vs, "litnm_v") || !strcmp(vs, "litnm_spec_v")) { *pvs = "litnm_pl2_v"; *pfs = "litnm_pl2_f"; }
}

static int is_water(const OskMaterial *m) { return m->shader_class == OSK_SHADER_WATER || (m->flags & OSK_MAT_WATER); }

#define PLANT_LOW_U 240.0f /* lower plants are left out of the shadow casters */
static int material_program(const OskMaterial *m, int layout, u16 *state, s16 *program_pl, u32 synth, f32 height_u) {
    int at = (m->flags & OSK_MAT_ALPHA_TEST) != 0;
    int blend = (m->flags & OSK_MAT_ALPHA_BLEND) ? blend_from_ni(m->blend_src, m->blend_dst) : GFX_BLEND_NONE;
    *program_pl = -1;
    if (is_water(m) && blend == GFX_BLEND_NONE) blend = GFX_BLEND_ALPHA;
    *state = 0;
    if (m->flags & OSK_MAT_TWO_SIDED) *state |= GFX_ST_TWO_SIDED;
    if ((m->flags & OSK_MAT_NO_ZWRITE) || blend != GFX_BLEND_NONE) *state |= GFX_ST_NO_ZWRITE;
    if (m->flags & OSK_MAT_DECAL) *state |= GFX_ST_DECAL;
    if (m->flags & OSK_MAT_NO_ZTEST) *state |= GFX_ST_NO_ZTEST;
    if (m->shader_class == OSK_SHADER_SKY || (m->flags & OSK_MAT_SKY)) *state |= GFX_ST_NO_ZWRITE | GFX_ST_TWO_SIDED;
    int p = -1;
    if (synth == OSK_SYNTH_PARTICLE) { /* T-PARTICLES: particle_v + the effect fragment program; no fallback (never lit_v) */
        if (layout != OSK_VF_STATIC || (g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS)) return -1;
        const char *vs, *fs;
        OskMaterial em = *m;
        em.flags |= OSK_MAT_EFFECT;
        abi_pair(&em, layout, blend, &vs, &fs);
        const char *pv = !strcmp(vs, "effect2_v") ? "particle2_v"
                       : !strcmp(vs, "effect2_add_v") ? "particle2_add_v"
                       : !strcmp(vs, "effect2_fit_v") ? "particle2_fit_v" : "particle_v";
        if (!has_blob(pv) || !has_blob(fs)) return -1;
        return gfx_program_get(pv, fs, GFX_VL_PARTICLE, blend);
    }
    if (!(g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS)) {
        const char *vs, *fs;
        abi_pair(m, layout, blend, &vs, &fs);
        /* Zero-discard step-alpha decals (impdirt01 moss/dirt overlays, road skirts, and verified coplanar Imperial
         * corridor wall overlay impwall02.dds sitting 0.3 u in front of opaque walls): replace SGX543 punch-through
         * (discard + zwrite) with exact step-alpha blend (NO_ZWRITE, a = (a > ref) ? 1 : 0, 100% pixel-identical). */
        const int coplanar_at = (m->flags & OSK_MAT_DECAL) != 0 ||
                                (m->diffuse_key == 0x409a293723ac9293ULL && !(m->flags & OSK_MAT_TWO_SIDED));
        if (!synth && at && coplanar_at && blend == GFX_BLEND_NONE &&
            !strcmp(vs, "lit_v") && !strcmp(fs, "lit_at_f")) {
            blend = GFX_BLEND_ALPHA;
            *state |= GFX_ST_NO_ZWRITE;
            fs = "lit_decal_at_f";
        }
        /* Zero-discard alpha-tested blended draws (NO_ZWRITE + SRC_ALPHA blend, e.g. cobwebs, cloth/foliage overlays):
         * a = (a > ref) ? a : 0.0 is identical under SRC_ALPHA/INV_SRC_ALPHA and SRC_ALPHA/ONE blending without discard. */
        if (!synth && at && (blend == GFX_BLEND_ALPHA || blend == GFX_BLEND_ADD_ALPHA) && (*state & GFX_ST_NO_ZWRITE)) {
            if (!strcmp(fs, "lit_at_f")) fs = "lit_blend_at_f";
            else if (!strcmp(fs, "lit_at_nosh_f")) fs = "lit_blend_at_nosh_f";
        }
        /* Plants receive the near sun shadow per vertex (0 fragment cost), as Skyrim's do: low ones (height < 240 u, not
         * shadow casters) and the crowns of trees, which also shade themselves (OSK_TREE_SHADE_BIAS). */
        if (!synth && height_u > 8.0f && !(m->flags & OSK_MAT_DECAL)) {
            if (!strcmp(vs, "foliage_v")) {
                vs = "foliage_shv_v";
                if (!strstr(fs, "_glow_")) fs = at ? "lit_at_nosh_f" : "lit_nosh_f";
            } else if (height_u < PLANT_LOW_U && !strcmp(vs, "lit_v") && at && (m->flags & OSK_MAT_TWO_SIDED)) {
                vs = "lit_shv_v";
                fs = strstr(fs, "_glow_") ? "lit_glow_at_nosh_f" : "lit_at_nosh_f";
            }
        }
        /* W2 synthetic meshes (world/synth_mesh.h): dedicated vertex programs, fast 3-varying fragment */
        if (synth == OSK_SYNTH_TREELOD && layout == OSK_VF_STATIC) { vs = "treelod_v"; fs = "lit_at_nosh_f"; }
        else if (synth == OSK_SYNTH_GRASS && layout == OSK_VF_STATIC) { vs = "grass_v"; fs = "lit_at_nosh_f"; }
        if (has_blob(vs) && has_blob(fs)) p = gfx_program_get(vs, fs, layout, blend);
        if (p >= 0 && !synth) {
            const char *pvs, *pfs;
            abi_pair_pl(vs, fs, &pvs, &pfs);
            if (pvs && has_blob(pvs) && has_blob(pfs)) *program_pl = (s16)gfx_program_get(pvs, pfs, layout, blend);
        }
        if (p < 0 && (layout == OSK_VF_STATIC || layout == OSK_VF_STATIC_NM)) /* generic lit fallback */
            p = gfx_program_get("lit_v", at ? "lit_at_f" : "lit_f", layout, blend);
    }
    if (p < 0) p = gfx_program_get("bringup_static_v", at ? "bringup_alphatest_f" : "bringup_static_f", layout, blend);
    return p;
}

/* Armour, weapons and the like with an alpha test that does cut something: their normal map needs the two steps of
 * GfxSubDraw.at_two (the per-pixel lit programs have no such test, and the vertex-lit ones with it no normal map). */
static int at_two_step(const OskMaterial *m, int layout) {
    return (m->flags & OSK_MAT_ALPHA_TEST) && !(m->flags & OSK_MAT_AT_SOLID) && (m->flags & OSK_MAT_NORMAL_MAP) && m->normal_key &&
           !(m->flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_NO_ZWRITE | OSK_MAT_DECAL | OSK_MAT_EFFECT | OSK_MAT_MODEL_SPACE_NORMALS |
                         OSK_MAT_TREE_ANIM | OSK_MAT_WATER)) &&
           (layout == OSK_VF_STATIC_NM || layout == OSK_VF_SKINNED) &&
           (m->shader_class == OSK_SHADER_LIT || m->shader_class == OSK_SHADER_LIT_NM || m->shader_class == OSK_SHADER_FOLIAGE);
}

/* Palettes whose red is nowhere less than their green and blue (looked through texel by texel): effect2_pal_warm_f. */
static int warm_palette(u64 key) {
    static u64 fire;
    if (!fire) fire = osk_path_key("textures/effects/gradients/graddragonholesskinbits.dds"); /* burning dragons, flame atronachs */
    return key == fire;
}

/* Which level of a palette says the same as the whole of it. Its texels are read in the order of the picture's opacities, all over the
 * place: a large one is never in the chip's cache and every pixel waits for it. Those whose smaller levels were compared with the
 * full one over the whole table: 99 of 100 places within 3 of 255 for the opacity and 5 for the colour (osk_path_key, sorted;
 * the clouds round the mountains read 256 x 512 texels for one smooth slope). The others have edges only the full one keeps. */
static u8 small_palette(u64 key) {
    static const struct { u64 key; u8 level; } k[] = {
        {0x146c270cbca86792ull, 2}, {0x1a4b0b70faf868f4ull, 2}, {0x1d225ed6ab568831ull, 2}, {0x348d64d658c53f07ull, 1},
        {0x35b3b564e6e9cc36ull, 1}, {0x49a020d46f220789ull, 1}, {0x4f7a5e5feca87676ull, 2}, {0x7a6aa4dbf28fc561ull, 3}};
    for (u32 i = 0; i < sizeof k / sizeof *k; i++)
        if (k[i].key == key) return k[i].level;
    return 0;
}

/* Greyscale-to-palette variant of an effect (OSK_MAT_PALETTE_COLOR and/or _ALPHA), -1 = none. Opaque ones too (hot coals:
 * grey without it); alpha-tested ones have no such program. Selected per draw
 * only while the palette texture is bound (gfx_sub_program); until then the base effect program draws the
 * raw greyscale texture * BaseColor. */
static s16 palette_program(const OskMaterial *m, int layout, int base_program, u32 synth) {
    if (base_program < 0 || !(m->flags & (OSK_MAT_PALETTE_COLOR | OSK_MAT_PALETTE_ALPHA)) ||
        (!(m->flags & OSK_MAT_ALPHA_BLEND) && ((m->flags & OSK_MAT_ALPHA_TEST) || !(m->flags & OSK_MAT_PALETTE_COLOR))) ||
        (g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS))
        return -1;
    int blend = (m->flags & OSK_MAT_ALPHA_BLEND) ? blend_from_ni(m->blend_src, m->blend_dst) : GFX_BLEND_NONE;
    const char *fs = blend_is_additive(blend) ? "effect_pal_add_f" : "effect_pal_f";
    const char *vs = synth == OSK_SYNTH_PARTICLE ? "particle_v" : "effect_v"; /* T-PARTICLES */
    const OskEffPal *fit;
    if (effect_fast(m, &fit)) { /* T-EFFECT2: only a palette alpha still reads the palette */
        if (!(m->flags & OSK_MAT_PALETTE_ALPHA)) return -1;
        const int add = !fit && blend_is_additive(blend);
        fs = fit ? "effect2_fit_pa_f" : (add ? "effect2_pa_add_f" : "effect2_pa_f");
        if (synth == OSK_SYNTH_PARTICLE) vs = fit ? "particle2_fit_v" : (add ? "particle2_add_v" : "particle2_v");
        else vs = fit ? "effect2_fit_v" : (add ? "effect2_add_v" : "effect2_v");
    } else if (g_gfx.effect_fast && (m->flags & OSK_MAT_PALETTE_COLOR) &&
               ((m->flags & OSK_MAT_EFFECT) || m->shader_class == OSK_SHADER_EFFECT)) {
        /* Specialized branchless folded palette shaders (fires, braziers, torches, dragon breath, hot coals):
         * pixel-identical to effect_pal(_add)_f, -34%..-67% USSE instrs, -40% PA/SA, zero branches. */
        const int pa = (m->flags & OSK_MAT_PALETTE_ALPHA) != 0;
        const int add = blend_is_additive(blend);
        vs = synth == OSK_SYNTH_PARTICLE ? "particle2_pal_v" : "effect2_pal_v";
        fs = add ? (pa ? "effect2_pal_ca_add_f" : "effect2_pal_c_add_f")
                 : (pa ? "effect2_pal_ca_f" : "effect2_pal_c_f");
        if (!add && pa && synth == OSK_SYNTH_PARTICLE && warm_palette(m->env_mask_key) && has_blob("effect2_pal_warm_f")) fs = "effect2_pal_warm_f";
    }
    if (!has_blob(vs) || !has_blob(fs)) return -1;
    return (s16)gfx_program_get(vs, fs, synth == OSK_SYNTH_PARTICLE ? GFX_VL_PARTICLE : layout, blend);
}

/* GfxSubDraw.program_sum: palette colours x a brightness of at most 1.3, whatever its animation does. */
static s16 sum_program(const OskMaterial *m, int layout, const OskMatAnimTable *at, const OskMatAnimMaterial *ma, u32 synth) {
    const int blend = (m->flags & OSK_MAT_ALPHA_BLEND) ? blend_from_ni(m->blend_src, m->blend_dst) : GFX_BLEND_NONE;
    const OskEffPal *fit;
    if (!g_gfx.effect_fast || !(m->flags & OSK_MAT_PALETTE_COLOR) || !((m->flags & OSK_MAT_EFFECT) || m->shader_class == OSK_SHADER_EFFECT) ||
        blend != GFX_BLEND_ADD_ALPHA || m->emissive[3] > 1.3f || ((m->flags & OSK_MAT_EFFECT_LIT) && m->effect_lighting) || effect_fast(m, &fit) ||
        (at && osk_matanim_peak(at, ma) > 1.3f))
        return 0;
    const char *fs = (m->flags & OSK_MAT_PALETTE_ALPHA) ? "effect2_pal_ca_sum_f" : "effect2_pal_c_sum_f";
    const char *vs = synth == OSK_SYNTH_PARTICLE ? "particle2_pal_v" : "effect2_pal_v";
    if (!has_blob(vs) || !has_blob(fs)) return 0;
    const int p = gfx_program_get(vs, fs, synth == OSK_SYNTH_PARTICLE ? GFX_VL_PARTICLE : layout, GFX_BLEND_ADD);
    return (s16)(p > 0 ? p : 0);
}

const void *gfx_texture_blocks(OskGpuTexture h, u32 *bw, u32 *bh, int *bc2) {
    const int i = gfx_handles_index(&s_tex_h, h);
    if (i < 0 || h == s_default_tex || h == s_default_normal) return NULL;
    const SceGxmTexture *t = &s_tex[i].tex;
    const u32 w = sceGxmTextureGetWidth(t), hh = sceGxmTextureGetHeight(t);
    if ((s_tex[i].format != OSK_TEX_UBC2 && s_tex[i].format != OSK_TEX_UBC3) || sceGxmTextureGetType(t) != SCE_GXM_TEXTURE_SWIZZLED || !gfx_tl_is_pot(w) || !gfx_tl_is_pot(hh) || w < 4u || hh < 4u || w > 1024u || hh > 1024u) return NULL;
    *bw = w / 4u, *bh = hh / 4u, *bc2 = s_tex[i].format == OSK_TEX_UBC2;
    return sceGxmTextureGetData(t);
}

/* The opacities of a swizzled BC3 picture's first level into a[w * h]; 0 = it is something else, or larger than `cap`. */
int gfx_texture_alpha(OskGpuTexture h, u8 *a, u32 cap, u32 *w, u32 *hh) {
    const int i = gfx_handles_index(&s_tex_h, h);
    if (i < 0 || h == s_default_tex || h == s_default_normal) return 0;
    const SceGxmTexture *t = &s_tex[i].tex;
    const u32 tw = sceGxmTextureGetWidth(t), th = sceGxmTextureGetHeight(t);
    if (s_tex[i].format != OSK_TEX_UBC3 || sceGxmTextureGetType(t) != SCE_GXM_TEXTURE_SWIZZLED || !gfx_tl_is_pot(tw) || !gfx_tl_is_pot(th) || tw < 4u || th < 4u || tw * th > cap) return 0;
    const u64 *b = (const u64 *)sceGxmTextureGetData(t);
    for (u32 y = 0; y < th; y += 4u)
        for (u32 x = 0; x < tw; x += 4u) {
            const u64 v = b[gfx_tl_swizzle_index(x / 4u, y / 4u, tw / 4u, th / 4u) * 2u]; /* (one slow read a block) */
            const u32 p = (u32)(v & 255u), q = (u32)(v >> 8 & 255u);
            u32 l[8] = {p, q};
            for (u32 k = 1; k < 7u; k++) l[k + 1u] = p > q ? ((7u - k) * p + k * q + 6u) / 7u : k < 5u ? ((5u - k) * p + k * q + 4u) / 5u : k == 5u ? 0u : 255u;
            for (u32 k = 0; k < 16u; k++) a[(y + k / 4u) * tw + x + k % 4u] = (u8)l[v >> (16u + 3u * k) & 7u];
        }
    *w = tw, *hh = th;
    return 1;
}

static void tex_sampling_palette(OskGpuTexture h, u32 level);
static OskGpuTexture palette_texture(const GfxSubDraw *d, const OskMaterialTextures *textures) {
    OskGpuTexture h = (d->program_pal >= 0 && textures) ? textures[d->material].env : 0;
    if (h) tex_sampling_palette(h, d->pal_level);
    return h;
}

/* T-CHARS2 eye env map program (class EYE, mesh.h [v1.8]); -1 = none. Used per draw only while the cube map is bound
 * (gfx_sub_program, like the palette variant), so a pending cube never meets the cube sampler. */
static s16 eye_program(const OskMaterial *m, int layout, int base_program) {
    if (base_program < 0 || layout != OSK_VF_SKINNED || m->shader_class != OSK_SHADER_EYE || !m->env_key ||
        !(m->flags & OSK_MAT_NORMAL_MAP) || (m->flags & (OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_ALPHA_TEST)) ||
        (g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS) || (g_gfx_actorshade_flags & OSK_GFX_ACTORSHADE_NO_EYE))
        return -1;
    int blend = (m->flags & OSK_MAT_ALPHA_BLEND) ? blend_from_ni(m->blend_src, m->blend_dst) : GFX_BLEND_NONE;
    if (!has_blob("litnm_skin_eye_v") || !has_blob("litnm_eye_f")) return -1;
    return (s16)gfx_program_get("litnm_skin_eye_v", "litnm_eye_f", layout, blend);
}

/* Extra texture layers of a submesh: palette (greyscale-to-palette effects), T-CHARS FaceGen facetint + detail,
 * T-CHARS2 subsurface + specular (FACEGEN / SKIN) and the eye cube + mask (GfxSubDraw.xtex). */
static void extra_textures(GfxSubDraw *d, const OskMaterialTextures *textures) {
    const OskMaterialTextures *t = textures ? &textures[d->material] : NULL;
    switch (d->xtex) {
    case GFX_XTEX_FACEGEN:
        d->layer[0] = t ? t->glow : 0;  /* facetint (mesh.h [v1.6] FACEGEN glow_key) */
        d->layer[1] = t ? t->env : 0;   /* detail map (env_key) */
        d->layer[2] = t ? t->extra : 0; /* [v1.8] subsurface + specular (env_mask_key) */
        break;
    case GFX_XTEX_SKIN: d->layer[2] = t ? t->extra : 0; break;
    case GFX_XTEX_GLOW: d->layer[0] = t ? t->glow : 0; break; /* T-INTROVIS glow map (unit 2) */
    case GFX_XTEX_WATER: /* the base sampler holds the normal map: a water mesh names it as its normal map, a water plane as
                          * both; none = flat water (a white one would tilt every wave the same way) */
        d->diffuse = t && t->normal ? t->normal : t && t->diffuse ? t->diffuse : s_default_normal;
        break;
    case GFX_XTEX_EYE:
        d->layer[2] = t ? t->extra : 0; /* env mask (env_mask_key) */
        d->layer[3] = t ? t->env : 0;   /* eye cube map (env_key) */
        break;
    default: d->layer[0] = palette_texture(d, textures); break;
    }
    if (d->shine) {
        d->layer[2] = t ? t->extra : 0; /* its mask (env_mask_key) */
        d->layer[3] = t ? t->env : 0;   /* the cube map (env_key) */
    }
}

/* OskShMaterial (128 B, uniform buffer 1) for an ABI program, built once at create time. */
/* ---- water types (W2): OSKQ table copied by osk_gfx_set_water_types ---- */
#define GFX_MAX_WATER_TYPES 64
static OskWaterType s_wtypes[GFX_MAX_WATER_TYPES];
static u32 s_wtype_count, s_wdefault, s_wlod;
static const void *s_wtable_src;

static const OskWaterType *water_type_find(u32 form) {
    for (u32 i = 0; i < s_wtype_count; i++)
        if (s_wtypes[i].form_id == form) return &s_wtypes[i];
    return NULL;
}

/* Water material block from a WATR type (shader_abi.h water block): the authored colours (/255), fresnel, reflectivity,
 * depth fog, depth control of the reflection and noise falloff go in as they are. Normal layers 0 and 2 (fine detail)
 * tiled at their noise uv scale and scrolled by wind speed (uv/s, MEASURED in the real game: Whiterun's pool moves 40
 * units/s towards 213 degrees = -0.036 uv/s x 1196 units, its layer 1) along wind direction (degrees, 0 = north); the
 * amplitude is the sum of the three layers'. */
static void water_block(OskShMaterial *b, const OskWaterType *t, int flow) {
    for (int i = 0; i < 3; i++) {
        b->v[OSK_M_EMIT][i] = t->shallow_color[i] / 255.0f;
        b->v[OSK_M_SPEC][i] = t->deep_color[i] / 255.0f;
        b->v[OSK_M_PARAMS][i] = t->reflection_color[i] / 255.0f;
    }
    b->v[OSK_M_EMIT][3] = t->fresnel > 0.0f && t->fresnel < 1.0f ? t->fresnel : 0.02f;
    b->v[OSK_M_SPEC][3] = t->depth[0];
    b->v[OSK_M_PARAMS][3] = t->reflectivity > 0.0f ? (t->reflectivity < 1.0f ? t->reflectivity : 1.0f) : 0.5f;
    static const int layer[2] = {0, 2};
    for (int l = 0; l < 2; l++) {
        int k = layer[l];
        f32 sc = t->noise_uv_scale[k] > 1.0f ? t->noise_uv_scale[k] : 1024.0f;
        b->v[OSK_M_UV][l] = (flow ? 1000.0f : 1.0f) / sc; /* the original: coordinates x 1000 instead of the position */
        f32 a = t->noise_wind_dir[k] * (3.14159265f / 180.0f), sp = t->noise_wind_speed[k];
        b->v[OSK_M_EXTRA0][l * 2 + 0] = sinf(a) * sp;
        b->v[OSK_M_EXTRA0][l * 2 + 1] = cosf(a) * sp;
    }
    f32 nf = t->noise_falloff < 8000.0f ? t->noise_falloff : 8000.0f;
    b->v[OSK_M_UV][2] = 1.0f / (8192.0f - nf);
    b->v[OSK_M_UV][3] = t->fog_above_amount;
    b->v[OSK_M_EXTRA1][0] = t->sun_specular_power > 1.0f ? t->sun_specular_power : 64.0f;
    b->v[OSK_M_EXTRA1][1] = t->noise_amplitude[0] + t->noise_amplitude[1] + t->noise_amplitude[2];
    b->v[OSK_M_EXTRA1][2] = t->sun_sparkle_magnitude;
    /* cos^p of a small tilt a = 2^-(a^2 p / 2 ln 2) */
    b->v[OSK_M_EXTRA1][3] = sqrtf((t->sun_sparkle_power > 1.0f ? t->sun_sparkle_power : 64.0f) * 0.7213f);
}

/* Mean tilt of a static's normal map (nm_tilt_table.h), NULL when it has none worth keeping */
static const OskNmTilt *nm_tilt_find(const OskMaterial *m) {
    const u32 key = (u32)(m->normal_key >> 32);
    if (!key || m->shader_class != OSK_SHADER_LIT_NM) return NULL;
    u32 lo = 0, hi = OSK_ARRAY_COUNT(k_nm_tilt);
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (k_nm_tilt[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < OSK_ARRAY_COUNT(k_nm_tilt) && k_nm_tilt[lo].key == key ? &k_nm_tilt[lo] : NULL;
}

/* Soft, rim and back light of a body (osk_edge_light): its numbers into `b`. Returns whether it has any, and so needs the _edge programs. */
static int edge_light(OskShMaterial *b, const OskMaterial *m) {
    if ((m->shader_class != OSK_SHADER_LIT && m->shader_class != OSK_SHADER_LIT_NM) || (m->flags & OSK_MAT_TREE_ANIM)) return 0;
    const OskEffPal *e = effpal_find(osk_edge_key(m->diffuse_key));
    if (!e) e = effpal_find(osk_edge_key(m->normal_key));
    b->v[OSK_M_PARAMS][2] = 0.0f;
    if (!e) return 0;
    const u8 *s = e->corner[0], *k = e->corner[1];
    const int on = (m->flags & (OSK_MAT_SOFT_LIGHT | OSK_MAT_RIM_LIGHT)) != 0;
    b->v[OSK_M_PARAMS][1] = m->flags & OSK_MAT_RIM_LIGHT ? 1.0f + half_to_f32(m->param_h[1]) : 1.0f;
    b->v[OSK_M_PARAMS][2] = m->flags & OSK_MAT_SOFT_LIGHT ? half_to_f32(m->param_h[0]) : 0.0f;
    b->v[OSK_M_EXTRA1][2] = on ? (f32)((u32)s[0] << 16 | (u32)s[1] << 8 | s[2]) : 0.0f;
    b->v[OSK_M_EXTRA1][3] = (f32)((u32)k[0] << 16 | (u32)k[1] << 8 | k[2]);
    if (b->v[OSK_M_EXTRA1][2] + b->v[OSK_M_EXTRA1][3] > 0.0f) return 1;
    b->v[OSK_M_PARAMS][1] = 0.0f;
    return 0;
}

static void build_material_block(OskShMaterial *b, const OskMaterial *m, const f32 pos_scale[3], const f32 pos_bias[3],
                                 u32 synth, f32 height_u) {
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 3; i++) { b->v[OSK_M_POS_SCALE][i] = pos_scale[i]; b->v[OSK_M_POS_BIAS][i] = pos_bias[i]; }
    b->v[OSK_M_POS_BIAS][3] = 1.0f;
    f32 emult = m->emissive[3];
    int effect = (m->flags & OSK_MAT_EFFECT) || m->shader_class == OSK_SHADER_EFFECT;
    for (int i = 0; i < 3; i++) {
        /* Effects: EMIT is Skyrim's BaseColor * BaseColorScale (effect_v multiplies the texture by it), so
         * it must not depend on GLOW; it was 0 for every effect before, which drew them black. */
        if (effect) b->v[OSK_M_EMIT][i] = m->emissive[i] * (emult > 0.0f ? emult : 1.0f);
        else b->v[OSK_M_EMIT][i] = (m->flags & OSK_MAT_GLOW) ? m->emissive[i] * emult : 0.0f;
        b->v[OSK_M_SPEC][i] = (m->flags & (OSK_MAT_SPECULAR | OSK_MAT_LOD_SNOW)) ? m->specular[i] : 0.0f;
    }
    /* 0 is meant: models rest that way (a standing stone's glow, a word wall's) until a clip fades them in, and some are
     * never seen at all (fxemptyexplosionart, which stood as a white box where Storm Call struck) */
    b->v[OSK_M_EMIT][3] = m->alpha > 0.0f ? m->alpha : 0.0f;
    b->v[OSK_M_SPEC][3] = m->specular[3] > 0.0f ? m->specular[3] : 1.0f;
    b->v[OSK_M_PARAMS][0] = (m->flags & OSK_MAT_ALPHA_TEST) ? m->alpha_ref / 255.0f : 0.0f;
    /* FOLIAGE is every alpha-tested two-sided shape: only Tree_Anim ones sway (vertex alpha = weight); in the others it
     * is opacity (thin scrub, drawn as solid yellow tufts before) */
    b->v[OSK_M_PARAMS][1] = (m->flags & OSK_MAT_TREE_ANIM) ? 1.0f : 0.0f;
    b->v[OSK_M_PARAMS][3] = !(m->flags & OSK_MAT_TREE_ANIM) && (m->flags & OSK_MAT_VERTEX_ALPHA) ? 0.0f : 1.0f;
    if (effect) {
        b->v[OSK_M_PARAMS][1] = (m->flags & OSK_MAT_PALETTE_ALPHA) ? 1.0f : 0.0f; /* effect_pal*_f */
        b->v[OSK_M_PARAMS][2] = (m->flags & OSK_MAT_EFFECT_LIT) ? m->effect_lighting / 255.0f : 0.0f; /* effect_v */
        b->v[OSK_M_PARAMS][3] = (m->flags & OSK_MAT_PALETTE_COLOR) ? (emult > 0.0f ? emult : 1.0f) : 0.0f; /* effect_pal*_f */
    }
    b->v[OSK_M_UV][0] = m->uv_scale[0] != 0.0f ? m->uv_scale[0] : 1.0f;
    b->v[OSK_M_UV][1] = m->uv_scale[1] != 0.0f ? m->uv_scale[1] : 1.0f;
    b->v[OSK_M_UV][2] = m->uv_offset[0];
    b->v[OSK_M_UV][3] = m->uv_offset[1];
    /* effect view-angle falloff (shader_abi.h Effect block), disabled = (0, 1, 1, 1) */
    b->v[OSK_M_EXTRA0][0] = 0.0f;
    b->v[OSK_M_EXTRA0][1] = b->v[OSK_M_EXTRA0][2] = b->v[OSK_M_EXTRA0][3] = 1.0f;
    if (effect && (m->flags & OSK_MAT_EFFECT_FALLOFF)) {
        /* contract v1.3: specular[0..3] = falloff start cos, stop cos, start opacity, stop opacity */
        f32 cs = m->specular[0], ce = m->specular[1], d = cs - ce;
        if (d > 1e-4f || d < -1e-4f) {
            b->v[OSK_M_EXTRA0][0] = 1.0f / d;
            b->v[OSK_M_EXTRA0][1] = -ce / d;
        } else { /* degenerate range: step at the start angle */
            b->v[OSK_M_EXTRA0][0] = 1e4f;
            b->v[OSK_M_EXTRA0][1] = -cs * 1e4f;
        }
        b->v[OSK_M_EXTRA0][2] = m->specular[2];
        b->v[OSK_M_EXTRA0][3] = m->specular[3];
    }
    if (effect) { /* effects reuse specular[] for falloff: no specular colour */
        b->v[OSK_M_SPEC][0] = b->v[OSK_M_SPEC][1] = b->v[OSK_M_SPEC][2] = 0.0f;
        if (synth == OSK_SYNTH_PARTICLE && (m->flags & OSK_MAT_SOFT_EFFECT)) b->v[OSK_M_EXTRA1][1] = 0.35f; /* particle_v */
        const OskEffPal *fit;
        if (effect_fast(m, &fit)) { /* T-EFFECT2 (inc_effect2_vert.cg) */
            b->v[OSK_M_EXTRA1][0] = blend_is_additive(blend_from_ni(m->blend_src, m->blend_dst)) ? 1.0f : 0.0f;
            for (int i = 0; fit && i < 4; i++)
                b->v[OSK_M_SPEC][i] = (f32)((u32)fit->corner[i][0] << 16 | (u32)fit->corner[i][1] << 8 | fit->corner[i][2]);
        }
    } else if (m->flags & OSK_MAT_SOFT_LIGHT) {
        /* soft-light wrap (LightingEffect1, contract v1.3), consumed by the foliage programs */
        b->v[OSK_M_PARAMS][2] = half_to_f32(m->param_h[0]);
        if (m->shader_class == OSK_SHADER_FOLIAGE || (m->shader_class == OSK_SHADER_LIT && (m->flags & OSK_MAT_TREE_ANIM))) {
            /* the subsurface map of a plant is its own diffuse texture (151 of Skyrim's 163): its mean colour. White made
             * every lit plant too bright */
            const OskEffPal *e = effpal_find(m->diffuse_key);
            for (int i = 0; i < 3; i++) b->v[OSK_M_SPEC][i] = e ? e->corner[0][i] / 255.0f : 1.0f;
        }
    }
    if (!effect && !synth) edge_light(b, m);
    /* foliage_shv_v's shadow bias over the shadow map's depth (~2350 u): 20 u clears roots sunk into the ground; a crown
     * is a caster itself and sways, so what shades a branch is at least 60 u nearer to the sun */
    if (!effect && !synth && (m->shader_class == OSK_SHADER_FOLIAGE || (m->flags & OSK_MAT_TREE_ANIM)))
        b->v[OSK_M_EXTRA1][2] = height_u >= PLANT_LOW_U ? 0.0255f : 0.0085f;
    const OskNmTilt *nt = effect || synth ? NULL : nm_tilt_find(m);
    if (nt) { b->v[OSK_M_EXTRA1][0] = nt->x / 127.0f; b->v[OSK_M_EXTRA1][1] = nt->y / 127.0f; }
    if (!synth && osk_material_shines(m)) b->v[OSK_M_EXTRA0][0] = m->env_scale; /* shine_*_v */
    if (!effect) osk_actorshade_block(b->v[OSK_M_EXTRA0], m); /* T-CHARS: HAIR tint / FACEGEN detail flag */
    if (s_mlp_on && !effect && !synth && (m->flags & OSK_MAT_LAYER_PARALLAX)) { /* C6: *_mlp_f (shader_abi.h) */
        osk_material_layer_parallax(m, b->v[OSK_M_EXTRA0]);
        b->v[OSK_M_EXTRA0][0] *= 1.0f / 1024.0f; /* Skyrim: uv offset = thickness / 1024 x view slope */
    }
    if (synth == OSK_SYNTH_TREELOD) b->v[OSK_M_EXTRA0][0] = m->env_scale;
    if (synth == OSK_SYNTH_GRASS) {
        f32 band = m->specular[3] > 1.0f ? m->specular[3] : 1.0f;
        b->v[OSK_M_EXTRA0][0] = m->env_scale / band;
        b->v[OSK_M_EXTRA0][1] = 1.0f / band;
        b->v[OSK_M_SPEC][0] = b->v[OSK_M_SPEC][1] = b->v[OSK_M_SPEC][2] = 0.0f;
        b->v[OSK_M_SPEC][3] = 1.0f;
    }
    if (is_water(m)) {
        /* W2: OSKQ water type (synthetic planes and water activators' meshes name it in env_mask_key, osk-mesh variants;
         * converted .btr water uses the world's LOD water), defaults when no table is set */
        const OskWaterType *t = m->env_mask_key >> 32 ? NULL : water_type_find((u32)m->env_mask_key);
        if (!t) t = water_type_find(s_wlod);
        if (!t) t = water_type_find(s_wdefault);
        if (t) { water_block(b, t, (m->flags & OSK_MAT_WATER_FLOW) != 0); return; }
    }
    if (is_water(m)) { /* defaults until WATR records reach the format (E's request 4) */
        const f32 shallow[4] = {0.10f, 0.22f, 0.22f, 0.02f}, deep[4] = {0.02f, 0.06f, 0.08f, 0.9f};
        const f32 refl[4] = {0.45f, 0.55f, 0.65f, 0.5f}, extra1[4] = {64.0f, 1.0f, 1.0f, 60.0f};
        const f32 scroll[4] = {0.010f, 0.006f, -0.007f, 0.004f}; /* uv/s; water_v multiplies EXTRA0 by time */
        memcpy(b->v[OSK_M_EXTRA0], scroll, 16);
        memcpy(b->v[OSK_M_EMIT], shallow, 16);
        memcpy(b->v[OSK_M_SPEC], deep, 16);
        memcpy(b->v[OSK_M_PARAMS], refl, 16);
        b->v[OSK_M_UV][0] = b->v[OSK_M_UV][1] = (m->flags & OSK_MAT_WATER_FLOW ? 1000.0f : 1.0f) / 1024.0f;
        b->v[OSK_M_UV][2] = 1.0f / 8192.0f;
        b->v[OSK_M_UV][3] = 1.0f;
        memcpy(b->v[OSK_M_EXTRA1], extra1, 16);
    }
}

/* ---- pending allocations --------------------------------------------------------------------- */

static void *pend_alloc(u32 size, void **cookie, int kind) {
    for (int i = 0; i < GFX_MAX_PENDING; i++) {
        if (s_pend[i].kind != PEND_FREE) continue;
        if (gfx_mem_alloc(size, 128, GFX_POOL_CDRAM, &s_pend[i].mem) < 0) return NULL; /* budget exhausted */
        s_pend[i].size = size;
        s_pend[i].kind = (u8)kind;
        *cookie = (void *)(uintptr_t)(i + 1);
        return s_pend[i].mem.ptr;
    }
    return NULL;
}

static Pending *pend_get(void *cookie, int kind) {
    uintptr_t i = (uintptr_t)cookie;
    if (!i || i > GFX_MAX_PENDING) return NULL;
    Pending *p = &s_pend[i - 1];
    return p->kind == kind ? p : NULL;
}

static void pend_cancel(void *cookie, int kind) {
    Pending *p = pend_get(cookie, kind);
    if (!p) return;
    gfx_mem_free_now(&p->mem); /* the GPU never saw it */
    p->kind = PEND_FREE;
}

/* ---- meshes ---------------------------------------------------------------------------------- */

static void *api_mesh_alloc(void *user, u32 size, void **cookie) { osk_gfx_rt_sync(); return pend_alloc(size, cookie, PEND_MESH); }
static void api_mesh_alloc_cancel(void *user, void *cookie) { osk_gfx_rt_sync(); pend_cancel(cookie, PEND_MESH); }

/* `extra` bytes after the records (T-V3b: the per-mesh LOD ranges' CPU copy) */
static GfxSubDraw *subs_alloc(u32 count, u32 *node, u32 extra) {
    u32 off;
    *node = gfx_range_alloc(&s_cpu_range, count * (u32)sizeof(GfxSubDraw) + extra, 8, &off);
    if (*node == GFX_NONE) return NULL;
    memset(s_cpu_arena + off, 0, count * sizeof(GfxSubDraw)); /* fields a create path does not set read as 0 */
    return (GfxSubDraw *)(s_cpu_arena + off);
}

/* Takes the detail levels' lists that reach to the mesh's open edges (asset/mesh_brim.h). The payload's own come last in it,
 * with tables that are read by now: they go, so the mesh needs hardly more memory than before. */
static void take_levels(GfxMeshObj *m, const OskMeshHeader *h, const OskMeshLevels *l) {
    if (!m->subs || m->lod_cells || l->submeshes != m->sub_count || l->levels != m->lod_levels ||
        gfx_mem_alloc(l->index_count * 2u, 16, GFX_POOL_CDRAM, &m->lod_mem) < 0) {
        free(m->runs); /* their boxes are for those lists */
        m->runs = NULL;
        return;
    }
    OskMeshLodRange *rg = (OskMeshLodRange *)(m->subs + m->sub_count); /* (the cached copy of the payload's) */
    const u32 n = (u32)l->levels * l->submeshes;
    u32 own = ~0u;
    for (u32 k = 0; k < n; k++)
        if (rg[k].index_count && rg[k].index_first < own) own = rg[k].index_first;
    memcpy(rg, osk_mesh_levels_ranges(l), n * sizeof *rg);
    memcpy(m->lod_mem.ptr, osk_mesh_levels_indices(l), l->index_count * 2u);
    m->lod_ranges = m->lod_ranges_gpu = rg;
    m->lod_ib = (const u16 *)m->lod_mem.ptr;
    const u32 end = h->index_offset + h->index_count * 2u;
    if (own >= h->index_count && own != ~0u && h->submesh_offset < end && h->material_offset < end && h->vertex_offset < end)
        gfx_mem_trim(&m->mem, h->index_offset + own * 2u);
}

GfxMeshTable g_gfx_mesh_tab;
GfxTexTable g_gfx_tex_tab;

static int validate_mesh(const OskMeshHeader *h, const OskSubmesh *sm, u32 size) {
    if (size < sizeof *h || h->magic != OSK_MESH_MAGIC || h->version != OSK_MESH_VERSION) return -1;
    u32 stride = osk_vertex_stride(h->vertex_format);
    if (!stride || stride != h->vertex_stride) return -2;
    if ((u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) > size) return -3;
    if ((u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) > size) return -4;
    if ((u64)h->vertex_offset + (u64)h->vertex_count * stride > size) return -5;
    if ((u64)h->index_offset + (u64)h->index_count * 2 > size) return -6;
    if ((h->vertex_offset & 3) || (h->index_offset & 1) || (h->submesh_offset & 3) || (h->material_offset & 7)) return -7;
    for (u32 i = 0; i < h->submesh_count; i++) {
        if ((u64)sm[i].index_first + sm[i].index_count > h->index_count) return -8;
        if ((u64)sm[i].vertex_first + sm[i].vertex_count > h->vertex_count) return -9;
        if (h->material_count && sm[i].material >= h->material_count) return -10;
    }
    return 0;
}

static OskGpuMesh api_mesh_create(void *user, void *cookie, const OskMaterialTextures *textures) { osk_gfx_rt_sync();
    Pending *p = pend_get(cookie, PEND_MESH);
    if (!p) return 0;
    const OskMeshHeader *h_gpu = (const OskMeshHeader *)p->mem.ptr;
    const u8 *base = (const u8 *)h_gpu;
    if (p->size < sizeof(OskMeshHeader)) {
        GFX_LOGE("mesh_create: invalid OSKM payload (-1)");
        return 0;
    }
    /* Stage header, submesh table, and material table from uncached CDRAM into cached RAM once. */
    OskMeshHeader hdr;
    memcpy(&hdr, h_gpu, sizeof hdr);
    const OskMeshHeader *h = &hdr;
    OskSubmesh sm_stack[64];
    OskMaterial mat_stack[64];
    OskSubmesh *sm_heap = NULL;
    OskMaterial *mat_heap = NULL;
    const OskSubmesh *sm = NULL;
    const OskMaterial *mat = NULL;
    if (h->submesh_count && (u64)h->submesh_offset + (u64)h->submesh_count * sizeof(OskSubmesh) <= p->size) {
        OskSubmesh *dst = h->submesh_count <= 64u ? sm_stack : (sm_heap = (OskSubmesh *)malloc(h->submesh_count * sizeof(OskSubmesh)));
        if (dst) { memcpy(dst, base + h->submesh_offset, h->submesh_count * sizeof(OskSubmesh)); sm = dst; }
        else sm = (const OskSubmesh *)(base + h->submesh_offset);
    } else if (h->submesh_count) {
        GFX_LOGE("mesh_create: invalid OSKM payload (-3)");
        return 0;
    }
    int v = validate_mesh(h, sm, p->size);
    if (v < 0) {
        free(sm_heap);
        GFX_LOGE("mesh_create: invalid OSKM payload (%d)", v);
        return 0; /* caller cancels the allocation */
    }
    if (h->material_count) {
        OskMaterial *dst = h->material_count <= 64u ? mat_stack : (mat_heap = (OskMaterial *)malloc(h->material_count * sizeof(OskMaterial)));
        if (dst) { memcpy(dst, base + h->material_offset, h->material_count * sizeof(OskMaterial)); mat = dst; }
        else mat = (const OskMaterial *)(base + h->material_offset);
    }
    u32 node = GFX_NONE;
    /* T-E6 [v1.5] per-mesh LOD table (converted statics; never skinned or synthetic) */
    const OskMeshLodTable *lt = osk_synth_kind(h) ? NULL : osk_meshlod_table(h_gpu, p->size);
    const u32 lod_bytes = lt ? (u32)lt->level_count * lt->submesh_count * (u32)sizeof(OskMeshLodRange) : 0u;
    /* T-FXANIM [v1.6] material animation: tracks + keys copied after the LOD ranges (CPU reads every frame) */
    const OskMatAnimTable *at = h->material_count ? osk_matanim_table(h_gpu, p->size) : NULL;
    const OskMeshCellRange *ct = osk_mesh_cell_table(h_gpu, p->size);
    const OskMaterial *mat0 = mat;
    int btr_l4 = 0;
    if (!ct && !osk_synth_kind(h) && h->vertex_format == OSK_VF_STATIC && h->vertex_stride >= 8u &&
        mat0 && h->submesh_count > 0 && mat0[0].shader_class == OSK_SHADER_LOD &&
        (mat0[0].flags & OSK_MAT_MODEL_SPACE_NORMALS)) {
        f32 sx = h->bounds_max[0] - h->bounds_min[0], sy = h->bounds_max[1] - h->bounds_min[1];
        if (sx >= 14000.0f && sx <= 17000.0f && sy >= 14000.0f && sy <= 17000.0f &&
            h->bounds_min[0] >= -512.0f && h->bounds_min[1] >= -512.0f)
            btr_l4 = 1;
    }
    /* levels with cell ranges: full detail + the LOD table's (reserved[0] is that table only when lt says so) */
    u32 cell_levels = (ct || btr_l4) ? 1u + (lt ? (u32)lt->level_count : 0u) : 0u;
    const u32 cell_bytes = cell_levels ? cell_levels * h->submesh_count * (u32)sizeof(OskMeshCellRange) : 0u;
    const u32 anim_bytes = at ? osk_matanim_data_bytes(at) : 0u;
    GfxSubDraw *subs = h->submesh_count ? subs_alloc(h->submesh_count, &node, lod_bytes + anim_bytes + cell_bytes) : NULL;
    const OskMatAnimTrack *anim_tracks = NULL;
    const OskMatAnimKey *anim_keys = NULL;
    if (subs && anim_bytes) {
        u8 *dst = (u8 *)(subs + h->submesh_count) + lod_bytes;
        memcpy(dst, osk_matanim_tracks(at), anim_bytes);
        anim_tracks = (const OskMatAnimTrack *)dst;
        anim_keys = (const OskMatAnimKey *)(anim_tracks + at->track_count);
    }
    if (h->submesh_count && !subs) {
        free(sm_heap);
        free(mat_heap);
        GFX_LOGE("mesh_create: CPU draw-record arena full");
        return 0;
    }
    OskGpuMesh handle = gfx_handles_alloc(&s_mesh_h);
    if (!handle) {
        if (subs) gfx_range_free(&s_cpu_range, node);
        free(sm_heap);
        free(mat_heap);
        GFX_LOGE("mesh_create: handle pool full");
        return 0;
    }
    GfxMeshObj *m = &s_mesh[gfx_handles_index(&s_mesh_h, handle)];
    memset(m, 0, sizeof *m);
    m->mem = p->mem;
    m->subs = subs;
    m->subs_node = subs ? node : GFX_NONE;
    m->sub_count = h->submesh_count;
    m->layout = (u8)h->vertex_format;
    m->synth = (u8)osk_synth_kind(h);
    m->vb_base = base + h->vertex_offset;
    m->vertex_count = h->vertex_count;
    memcpy(m->pos_scale, h->pos_scale, sizeof m->pos_scale);
    memcpy(m->pos_bias, h->pos_bias, sizeof m->pos_bias);
    memcpy(m->sphere, h->sphere, sizeof m->sphere);
    memcpy(m->bmin, h->bounds_min, sizeof m->bmin);
    memcpy(m->bmax, h->bounds_max, sizeof m->bmax);
    {   /* T-E6 [v1.5] per-mesh LOD index ranges */
        if (lt) {
            m->lod_levels = (u8)lt->level_count;
            m->lod_ranges = m->lod_ranges_gpu = osk_meshlod_ranges(lt);
            if (subs && lod_bytes) { /* T-V3b: cached copy after the draw records (one CDRAM read, at creation) */
                OskMeshLodRange *cpu = (OskMeshLodRange *)(subs + h->submesh_count);
                memcpy(cpu, m->lod_ranges_gpu, lod_bytes);
                m->lod_ranges = cpu;
            }
            m->lod_ib = (const u16 *)(base + h->index_offset);
            for (u32 l = 0; l < lt->level_count; l++) m->lod_err[l] = lt->error[l];
            for (u32 l = 0; l < (u32)lt->level_count * lt->submesh_count; l++) /* ranges must stay inside the payload */
                if ((u64)h->index_offset + ((u64)m->lod_ranges[l].index_first + m->lod_ranges[l].index_count) * 2 > p->size) {
                    GFX_LOGE("mesh_create: LOD range outside the payload, LODs ignored");
                    m->lod_levels = 0;
                    cell_levels = 0; /* the cell ranges index those levels: none */
                    break;
                }
        }
    }
    const OskResMeshIoHint *io_hint = osk_res_mesh_io_hint();
    if (io_hint && io_hint->skv_ptr) {
        m->skv = *io_hint->skv_ptr;
        *io_hint->skv_ptr = NULL;
    }
    if (io_hint && io_hint->fx_ptr) {
        m->fx = *io_hint->fx_ptr;
        *io_hint->fx_ptr = NULL;
    }
    if (io_hint && io_hint->runs_ptr) {
        m->runs = *io_hint->runs_ptr;
        *io_hint->runs_ptr = NULL;
    }
    if (ct && subs && cell_levels) {
        OskMeshCellRange *cpu = (OskMeshCellRange *)((u8 *)(subs + h->submesh_count) + lod_bytes + anim_bytes);
        memcpy(cpu, ct, cell_bytes);
        m->lod_cells = cpu;
        m->lod_ib = (const u16 *)(base + h->index_offset);
    } else if (btr_l4 && subs && cell_levels && io_hint && io_hint->btr_cells &&
               io_hint->btr_cell_count == cell_levels * h->submesh_count) {
        /* IO thread already bucketed the index runs in place on cached S.bounce before writing CDRAM. */
        OskMeshCellRange *cpu = (OskMeshCellRange *)((u8 *)(subs + h->submesh_count) + lod_bytes + anim_bytes);
        memcpy(cpu, io_hint->btr_cells, cell_bytes);
        m->lod_cells = cpu;
        m->lod_ib = (const u16 *)(base + h->index_offset);
    } else if (btr_l4 && subs && cell_levels) {
        /* Bucket L4 .btr terrain triangles into 4x4 cell index runs at load time so partially covered terrain LOD
         * skips covered cells on the CPU and draws 100% opaque (hardware TBDR HSR, ZERO lodmsn_cut_f discard!).
         * Outer loop over submeshes reads the uncached CDRAM vertex buffer ONCE instead of cell_levels (4) times! */
        free(m->runs); /* their boxes are for the order the lists had */
        m->runs = NULL;
        OskMeshCellRange *cpu = (OskMeshCellRange *)((u8 *)(subs + h->submesh_count) + lod_bytes + anim_bytes);
        u16 *ib_base = (u16 *)((u8 *)p->mem.ptr + h->index_offset);
        const f32 sx3 = h->pos_scale[0] * (1.0f / (3.0f * 4096.0f)), bx = h->pos_bias[0] * (1.0f / 4096.0f);
        const f32 sy3 = h->pos_scale[1] * (1.0f / (3.0f * 4096.0f)), by = h->pos_bias[1] * (1.0f / 4096.0f);
        int ok = 1;
        for (u32 s = 0; s < h->submesh_count && ok; s++) {
            u32 max_ic = 0;
            for (u32 lv = 0; lv < cell_levels; lv++) {
                const u32 count = lv == 0 ? sm[s].index_count
                                          : m->lod_ranges[(lv - 1u) * h->submesh_count + s].index_count;
                if (count >= 3u && (count % 3u) == 0u && count > max_ic) max_ic = count;
            }
            if (!max_ic) {
                for (u32 lv = 0; lv < cell_levels; lv++) {
                    const u32 first = lv == 0 ? sm[s].index_first
                                              : m->lod_ranges[(lv - 1u) * h->submesh_count + s].index_first;
                    const u32 count = lv == 0 ? sm[s].index_count
                                              : m->lod_ranges[(lv - 1u) * h->submesh_count + s].index_count;
                    OskMeshCellRange *cr = &cpu[lv * h->submesh_count + s];
                    cr->offsets[0] = first;
                    for (u32 c = 1; c <= OSK_MESH_LOD_CELLS; c++) cr->offsets[c] = first + count;
                }
                continue;
            }
            const u8 *svb = base + h->vertex_offset + (size_t)sm[s].vertex_first * h->vertex_stride;
            const u32 vcnt = sm[s].vertex_count, vstr = h->vertex_stride;
            const size_t vb_sz = (size_t)vcnt * vstr;
            const size_t max_ib_sz = (size_t)max_ic * sizeof(u16);
            u8 *scratch = (u8 *)malloc(vb_sz + max_ib_sz * 2u + (max_ic / 3u));
            if (!scratch) { ok = 0; break; }
            u8 *vb_cpu = scratch;
            u16 *src_cpu = (u16 *)(scratch + vb_sz);
            u16 *tmp = src_cpu + max_ic;
            u8 *tcell = (u8 *)(tmp + max_ic);
            memcpy(vb_cpu, svb, vb_sz);
            for (u32 lv = 0; lv < cell_levels; lv++) {
                const u32 first = lv == 0 ? sm[s].index_first
                                          : m->lod_ranges[(lv - 1u) * h->submesh_count + s].index_first;
                const u32 count = lv == 0 ? sm[s].index_count
                                          : m->lod_ranges[(lv - 1u) * h->submesh_count + s].index_count;
                OskMeshCellRange *cr = &cpu[lv * h->submesh_count + s];
                if (count < 3u || (count % 3u) != 0u) {
                    cr->offsets[0] = first;
                    for (u32 c = 1; c <= OSK_MESH_LOD_CELLS; c++) cr->offsets[c] = first + count;
                    continue;
                }
                const u32 ntri = count / 3u;
                const size_t ib_sz = (size_t)count * sizeof(u16);
                memcpy(src_cpu, ib_base + first, ib_sz);
                u32 cnt[OSK_MESH_LOD_CELLS] = {0};
                for (u32 t = 0; t < ntri; t++) {
                    u16 i0 = src_cpu[t * 3u], i1 = src_cpu[t * 3u + 1u], i2 = src_cpu[t * 3u + 2u];
                    u32 c = 0;
                    if (i0 < vcnt && i1 < vcnt && i2 < vcnt) {
                        const s16 *p0 = (const s16 *)(vb_cpu + (size_t)i0 * vstr);
                        const s16 *p1 = (const s16 *)(vb_cpu + (size_t)i1 * vstr);
                        const s16 *p2 = (const s16 *)(vb_cpu + (size_t)i2 * vstr);
                        s32 gx = (s32)floorf((f32)((s32)p0[0] + p1[0] + p2[0]) * sx3 + bx);
                        s32 gy = (s32)floorf((f32)((s32)p0[1] + p1[1] + p2[1]) * sy3 + by);
                        if (gx < 0) gx = 0; else if (gx > 3) gx = 3;
                        if (gy < 0) gy = 0; else if (gy > 3) gy = 3;
                        c = (u32)(gy * 4 + gx);
                    }
                    tcell[t] = (u8)c;
                    cnt[c]++;
                }
                u32 pos[OSK_MESH_LOD_CELLS];
                u32 acc = 0;
                cr->offsets[0] = first;
                for (u32 c = 0; c < OSK_MESH_LOD_CELLS; c++) {
                    pos[c] = acc;
                    acc += cnt[c] * 3u;
                    cr->offsets[c + 1u] = first + acc;
                }
                for (u32 t = 0; t < ntri; t++) {
                    u32 dst = pos[tcell[t]];
                    tmp[dst] = src_cpu[t * 3u];
                    tmp[dst + 1u] = src_cpu[t * 3u + 1u];
                    tmp[dst + 2u] = src_cpu[t * 3u + 2u];
                    pos[tcell[t]] = dst + 3u;
                }
                memcpy(ib_base + first, tmp, ib_sz);
            }
            free(scratch);
        }
        if (ok) {
            m->lod_cells = cpu;
            m->lod_ib = (const u16 *)(base + h->index_offset);
        }
    }
    m->mat_mem.node = GFX_NONE; /* material blocks come from the shared pool */
    static const OskMaterial k_default_mat = {.shader_class = OSK_SHADER_LIT, .alpha = 1.0f};
    /* skinned meshes: per-submesh palette sizes (osk/skin.h) + optional cached MAIN bind-pose vertex copy (T-NEON).
     * Skip the uncached-CDRAM copy for FaceGen/Skin/Eye/MSN/Effect meshes that gfx_program_cpuskin never uses. */
    const OskSkinSubmesh *skin_sub = NULL;
    if (h->vertex_format == OSK_VF_SKINNED && g_gfx.cpu_skin && h->vertex_count && h->vertex_stride == 32u &&
        (u64)h->vertex_offset + (u64)h->vertex_count * h->vertex_stride <= p->size) {
        int want_cskin = (h->material_count == 0);
        for (u32 mi = 0; mi < h->material_count && !want_cskin; mi++) {
            const OskMaterial *mt = &mat[mi];
            if ((mt->flags & (OSK_MAT_EFFECT | OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_SKY | OSK_MAT_REFRACTION)) ||
                mt->shader_class == OSK_SHADER_FACEGEN || mt->shader_class == OSK_SHADER_SKIN ||
                mt->shader_class == OSK_SHADER_EYE || mt->shader_class == OSK_SHADER_EFFECT)
                continue;
            want_cskin = 1;
        }
        if (want_cskin) {
            u32 vb_bytes = h->vertex_count * h->vertex_stride;
            void *cvb = NULL;
            if (io_hint && io_hint->skin_vb_ptr && *io_hint->skin_vb_ptr && io_hint->skin_vb_bytes == vb_bytes) {
                cvb = *io_hint->skin_vb_ptr;
                *io_hint->skin_vb_ptr = NULL;
            } else {
                cvb = malloc(vb_bytes);
                if (cvb) memcpy(cvb, base + h->vertex_offset, vb_bytes);
            }
            if (cvb) {
                m->cpu_skin_vb = cvb;
                m->cpu_skin_vb_bytes = vb_bytes;
                g_gfx.cskin_bind_bytes += vb_bytes;
            }
        }
    }
    if (h->vertex_format == OSK_VF_SKINNED && (h->flags & OSK_MESH_F_SKINNED) && h->reserved[0] &&
        (u64)h->reserved[0] + sizeof(OskSkinHeader) <= p->size && !(h->reserved[0] & 3)) {
        const OskSkinHeader *sk = (const OskSkinHeader *)(base + h->reserved[0]);
        if (sk->magic == OSK_SKIN_MAGIC && sk->version == OSK_SKIN_VERSION && sk->submesh_count == h->submesh_count &&
            !(sk->palette_offset & 3) && (u64)sk->palette_offset + (u64)sk->submesh_count * sizeof(OskSkinSubmesh) <= p->size)
            skin_sub = (const OskSkinSubmesh *)(base + sk->palette_offset);
        else
            GFX_LOGE("mesh_create: skinned mesh with an invalid OskSkinHeader (bind pose only)");
    }
    int plant = h->submesh_count > 0;
    for (u32 i = 0; i < h->submesh_count; i++) {
        GfxSubDraw *d = &subs[i];
        const OskMaterial *mt = h->material_count ? &mat[sm[i].material] : &k_default_mat;
        OskMaterial dim;
        const OskMatAnimMaterial *ma = at && (mt->flags & OSK_MAT_SHADER_ANIM) ? osk_matanim_find(at, sm[i].material) : NULL;
        if (ma && ((mt->flags & OSK_MAT_EFFECT) || mt->shader_class == OSK_SHADER_EFFECT) && osk_matanim_dim(at, ma)) {
            dim = *mt; /* never brighter than 1 (waterfalls, rapids, mist): the folded programs, as for one that stands still */
            dim.flags &= ~(u32)OSK_MAT_SHADER_ANIM;
            mt = &dim;
        }
        d->vb = base + h->vertex_offset + (size_t)sm[i].vertex_first * h->vertex_stride;
        d->cpu_vb = m->cpu_skin_vb ? ((const u8 *)m->cpu_skin_vb + (size_t)sm[i].vertex_first * h->vertex_stride) : NULL;
        d->vertex_count = sm[i].vertex_count;
        if (h->material_count && osk_actorshade_hair_tinted(mt)) {
            d->hair_tint[0] = mt->effect_lighting;
            d->hair_tint[1] = mt->sky_object;
            d->hair_tint[2] = mt->sky_layer;
            d->hair_tint[3] = 1;
        } else {
            memset(d->hair_tint, 0, sizeof d->hair_tint);
        }
        d->no_soft_light = (!h->material_count || !(mt->flags & OSK_MAT_SOFT_LIGHT) || half_to_f32(mt->param_h[0]) <= 0.0f) ? 1u : 0u;
        d->ib = (const u16 *)(base + h->index_offset) + sm[i].index_first;
        d->index_count = sm[i].index_count;
        memcpy(d->sphere, sm[i].sphere, sizeof d->sphere);
        if (h->vertex_format == OSK_VF_SKINNED || !(d->sphere[3] > 0.0f)) d->sphere[3] = -1.0f; /* always point-lit */
        const f32 mesh_h = h->bounds_max[2] - h->bounds_min[2];
        d->program = (s16)material_program(mt, h->vertex_format, &d->state, &d->program_pl, osk_synth_kind(h), mesh_h);
        d->tree_shade = mesh_h >= PLANT_LOW_U && d->program >= 0 && !strcmp(gfx_program(d->program)->vname, "foliage_shv_v");
        d->bone_count = 0;
        d->max_weights = 0;
        OskShMaterial lit;
        d->edge = (u8)(h->vertex_format == OSK_VF_SKINNED && h->material_count && edge_light(&lit, mt));
        if (h->vertex_format == OSK_VF_SKINNED) {
            u32 bc = skin_sub ? skin_sub[i].palette_count : 1;
            d->bone_count = (u16)(bc > OSK_SKIN_PALETTE ? OSK_SKIN_PALETTE : bc);
            if (d->bone_count <= 1u) {
                d->max_weights = 1u;
            } else if (d->bone_count <= 4u) {
                /* Scan bone_wt[2..3] only for <=4-bone meshes (b4w2 vs b4): use IO-thread cached-RAM scan when available! */
                if (io_hint && io_hint->skin_mw && i < io_hint->skin_mw_count && io_hint->skin_mw[i]) {
                    d->max_weights = io_hint->skin_mw[i];
                } else {
                    u8 mw = 2u;
                    if (d->cpu_vb) {
                        const u8 *svb = (const u8 *)d->cpu_vb;
                        for (u32 vi = 0; vi < sm[i].vertex_count; vi++) {
                            const u8 *wt = svb + (size_t)vi * 32u + 28u;
                            if (wt[2] | wt[3]) { mw = 4u; break; }
                        }
                    } else {
                        u32 chunk[128 * 8]; /* 128 vertices of 32 B */
                        const u8 *svb = (const u8 *)d->vb;
                        for (u32 v0 = 0; v0 < sm[i].vertex_count && mw == 2u; v0 += 128u) {
                            const u32 nv = sm[i].vertex_count - v0 < 128u ? sm[i].vertex_count - v0 : 128u;
                            memcpy(chunk, svb + (size_t)v0 * 32u, (size_t)nv * 32u);
                            for (u32 vi = 0; vi < nv; vi++)
                                if (chunk[vi * 8u + 7u] & 0xFFFF0000u) { mw = 4u; break; } /* bytes 30..31: bone_wt[2..3] (LE) */
                        }
                    }
                    d->max_weights = mw;
                }
            } else {
                d->max_weights = 4u;
            }
        }
        d->pal_level = h->material_count ? small_palette(mt->env_mask_key) : 0;
        d->program_pal = h->material_count ? palette_program(mt, h->vertex_format, d->program, osk_synth_kind(h)) : -1;
        if (d->program_pal >= 0) d->program_sum = sum_program(mt, h->vertex_format, ma ? at : NULL, ma, osk_synth_kind(h));
        if (h->material_count && d->program_pal < 0) d->program_pal = eye_program(mt, h->vertex_format, d->program);
        if (material_skipped(mt)) { d->program = d->program_pl = d->program_pal = -1, d->program_sum = 0; g_gfx_skipped_submeshes++; }
        d->eff_lit = h->material_count && (mt->flags & OSK_MAT_EFFECT_LIT) && mt->effect_lighting &&
                     ((mt->flags & OSK_MAT_EFFECT) || mt->shader_class == OSK_SHADER_EFFECT || osk_synth_kind(h) == OSK_SYNTH_PARTICLE);
        d->eff_edge = !d->eff_lit || h->vertex_format == OSK_VF_SKINNED ? 0.0f : io_hint && io_hint->edges ? io_hint->edges[i] : osk_mesh_edge(h, base, &sm[i]);
        d->eff_plain = h->material_count && !(mt->flags & OSK_MAT_EFFECT_LIT) && ((mt->flags & OSK_MAT_EFFECT) || mt->shader_class == OSK_SHADER_EFFECT || osk_synth_kind(h) == OSK_SYNTH_PARTICLE);
        d->program_solid = d->program_solid_pl = 0;
        d->at_two = 0;
        if (d->program >= 0 && d->program_pal < 0 && h->material_count && !osk_synth_kind(h) && at_two_step(mt, h->vertex_format)) {
            OskMaterial m2 = *mt;
            m2.flags &= ~(u32)(OSK_MAT_ALPHA_TEST | OSK_MAT_AT_SOLID);
            m2.shader_class = OSK_SHADER_LIT_NM;
            u16 st2;
            s16 pl2;
            const int p2 = material_program(&m2, h->vertex_format, &st2, &pl2, 0, mesh_h);
            if (p2 >= 0 && st2 == d->state && gfx_program(p2)->abi && gfx_program(p2)->sampler_normal >= 0) {
                d->program_solid = (s16)(p2 + 1);
                d->program_solid_pl = (s16)(pl2 >= 0 ? pl2 + 1 : 0);
                d->at_two = 1;
            }
        }
        if (!d->at_two && d->program >= 0 && d->program_pal < 0 && (mt->flags & OSK_MAT_AT_SOLID) && (mt->flags & OSK_MAT_ALPHA_TEST) &&
            !osk_synth_kind(h)) { /* T-ALPHA: the same material without its (never failing) alpha test */
            OskMaterial m2 = *mt;
            m2.flags &= ~(u32)(OSK_MAT_ALPHA_TEST | OSK_MAT_AT_SOLID);
            u16 st2;
            s16 pl2;
            int p2 = material_program(&m2, h->vertex_format, &st2, &pl2, 0, mesh_h);
            if (p2 >= 0 && st2 == d->state && gfx_program(p2)->abi) {
                d->program_solid = (s16)(p2 + 1);
                d->program_solid_pl = (s16)(pl2 >= 0 ? pl2 + 1 : 0);
            }
        }
        d->diffuse = (textures && h->material_count) ? textures[sm[i].material].diffuse : 0;
        d->clamp = h->material_count ? (mt->clamp_mode & (OSK_CLAMP_S | OSK_CLAMP_T)) : 0;
        d->normal = (textures && h->material_count) ? textures[sm[i].material].normal : 0;
        d->alpha_ref = (mt->flags & OSK_MAT_ALPHA_TEST) ? mt->alpha_ref / 255.0f : 0.0f;
        d->material = h->material_count ? sm[i].material : 0;
        d->xtex = GFX_XTEX_NONE;
        /* the program without the alpha test (program_solid) samples the glow map that the tested one has no use for:
         * spriggans, flame atronachs */
        OskMaterial solid = *mt;
        if (d->program_solid) {
            solid.flags &= ~(u32)(OSK_MAT_ALPHA_TEST | OSK_MAT_AT_SOLID);
            if (d->at_two) solid.shader_class = OSK_SHADER_LIT_NM;
        }
        if (h->material_count && h->vertex_format == OSK_VF_SKINNED) {
            if (mt->shader_class == OSK_SHADER_FACEGEN) d->xtex = GFX_XTEX_FACEGEN;
            else if (mt->shader_class == OSK_SHADER_SKIN && osk_actorshade_subsurface(mt)) d->xtex = GFX_XTEX_SKIN;
            else if (d->program_pal >= 0 && mt->shader_class == OSK_SHADER_EYE) d->xtex = GFX_XTEX_EYE;
            else if (d->program >= 0 && (glow_mapped(&solid, h->vertex_format) || glow_mapped_vl(mt, h->vertex_format))) d->xtex = GFX_XTEX_GLOW;
        } else if (h->material_count && d->program >= 0 &&
                   ((glow_mapped(&solid, h->vertex_format) || glow_mapped_vl(mt, h->vertex_format)) || layer_parallax(&solid, h->vertex_format))) {
            d->xtex = GFX_XTEX_GLOW; /* C6: the multi-layer parallax inner layer binds as a glow map (unit 2) */
        } else if (is_water(mt)) d->xtex = GFX_XTEX_WATER;
        d->shine = 0;
        if (h->material_count && d->program >= 0 && d->program_pal < 0 && !osk_synth_kind(h) && osk_material_shines(mt) &&
            (h->vertex_format == OSK_VF_STATIC_NM || h->vertex_format == OSK_VF_SKINNED))
            d->shine = (u8)(GFX_SHINE | (mt->env_mask_key ? GFX_SHINE_MASK : 0) | (mt->flags & OSK_MAT_ALPHA_BLEND ? GFX_SHINE_CLEAR : 0));
        extra_textures(d, textures);
        OskShMaterial blk;
        build_material_block(&blk, mt, h->pos_scale, h->pos_bias, osk_synth_kind(h), h->bounds_max[2] - h->bounds_min[2]);
        d->nm_tilt = h->vertex_format == OSK_VF_STATIC_NM && !osk_synth_kind(h) && nm_tilt_find(mt) != NULL;
        d->anim = 0;
        d->mat_ub = gfx_matblock_acquire(&blk, &d->mat_slot);
        if (d->mat_ub && anim_tracks && d->program >= 0) { /* T-FXANIM */
            const OskMatAnimMaterial *am = osk_matanim_find(at, sm[i].material);
            if (am) d->anim = matanim_alloc(mt, &blk, anim_tracks + am->track_first, am->track_count, anim_keys);
        }
        /* (a palette's alpha row 0 need not be clear) */
        const int sheer = h->material_count && !osk_synth_kind(h) && (mt->flags & OSK_MAT_ALPHA_BLEND) && !(mt->flags & (OSK_MAT_PALETTE_ALPHA | OSK_MAT_WATER)) &&
                          mt->blend_src == 6 && (mt->blend_dst == 7 || mt->blend_dst == 0);
        d->sheer = (u8)(!sheer ? 0 : d->anim ? GFX_SHEER_ANIM : mt->alpha > 0.0f ? 0 : GFX_SHEER_GONE);
        if (!d->mat_ub) {
            subs_release_blocks(subs, i);
            if (m->cpu_skin_vb) {
                free(m->cpu_skin_vb);
                g_gfx.cskin_bind_bytes -= m->cpu_skin_vb_bytes;
            }
            gfx_range_free(&s_cpu_range, node);
            gfx_handles_free(&s_mesh_h, handle);
            memset(m, 0, sizeof *m);
            free(sm_heap);
            free(mat_heap);
            GFX_LOGE("mesh_create: material block pool exhausted");
            return 0;
        }
        m->tri_count += sm[i].index_count / 3;
        plant &= (mt->flags & OSK_MAT_ALPHA_TEST) && !(d->program_solid > 0) &&
                 (mt->shader_class == OSK_SHADER_FOLIAGE || (mt->flags & OSK_MAT_TREE_ANIM));
    }
    m->plant = (u8)plant;
    if (io_hint && io_hint->levels) take_levels(m, h, io_hint->levels);
    free(sm_heap);
    free(mat_heap);
    p->kind = PEND_FREE; /* memory ownership moves to the mesh */
    return handle;
}

/* ---- each vertex's share of the sun (OskDrawItem.sun_verts) ---- */
#define SUN_BLOCKS 32u /* OskDrawItem.actor_tint shares the word: with its alpha it would be a block beyond these */
static struct { GfxMem mem; u32 bytes; } s_sunv[SUN_BLOCKS];

u32 osk_gfx_sunverts_alloc(u32 bytes) {
    static u32 at;
    osk_gfx_rt_sync();
    for (u32 k = 0; k < SUN_BLOCKS; k++) { /* not the one freed last: its number may still be in a list */
        const u32 b = (at + 1u + k) % SUN_BLOCKS;
        if (!b || s_sunv[b].bytes) continue;
        if (!bytes || gfx_mem_alloc(bytes, 16, GFX_POOL_MAIN, &s_sunv[b].mem) < 0) return 0;
        s_sunv[b].bytes = bytes;
        at = b;
        return b;
    }
    return 0;
}

void osk_gfx_sunverts_write(u32 block, u32 at, const void *data, u32 bytes) {
    if (block < SUN_BLOCKS && (u64)at + bytes <= s_sunv[block].bytes) memcpy((u8 *)s_sunv[block].mem.ptr + at, data, bytes);
}

void osk_gfx_sunverts_free(u32 block) {
    if (block >= SUN_BLOCKS || !s_sunv[block].bytes) return;
    osk_gfx_rt_sync();
    gfx_mem_free_deferred(&s_sunv[block].mem);
    memset(&s_sunv[block], 0, sizeof s_sunv[block]);
}

const void *gfx_sun_verts(const OskDrawItem *it, const GfxMeshObj *m, const void *vb) {
    const u32 h = it->sun_verts, b = h >> 26;
    if (!b || b >= SUN_BLOCKS || (m->layout != OSK_VF_STATIC && m->layout != OSK_VF_STATIC_NM) || it->lod) return NULL;
    const u64 at = (u64)(h & 0x3FFFFFFu) * 4u;
    if (at + (u64)m->vertex_count * 4u > s_sunv[b].bytes) return NULL;
    return (const u8 *)s_sunv[b].mem.ptr + at + (size_t)((const u8 *)vb - m->vb_base) / osk_vertex_stride(m->layout) * 4u;
}

static void api_mesh_destroy(void *user, OskGpuMesh mesh) { osk_gfx_rt_sync();
    int i = gfx_handles_index(&s_mesh_h, mesh);
    if (i < 0) return;
    GfxMeshObj *m = &s_mesh[i];
    if (m->subs) subs_release_blocks(m->subs, m->sub_count); /* recycled after this frame retires */
    if (m->subs_node != GFX_NONE) gfx_range_free(&s_cpu_range, m->subs_node); /* CPU-only */
    gfx_cutout_free(m);
    free(m->runs);
    free(m->fx);
    free(m->skv);
    if (m->cpu_skin_vb) {
        free(m->cpu_skin_vb);
        g_gfx.cskin_bind_bytes -= m->cpu_skin_vb_bytes;
    }
    gfx_mem_free_deferred(&m->mem);
    gfx_mem_free_deferred(&m->lod_mem);
    if (m->fx_mem.ptr) gfx_mem_free_deferred(&m->fx_mem);
    if (m->mat_mem.node != GFX_NONE) gfx_mem_free_deferred(&m->mat_mem);
    memset(m, 0, sizeof *m);
    gfx_handles_free(&s_mesh_h, mesh);
}

/* v2 late texture binding: later draws sample the new handles (old ones may be destroyed right after;
 * their memory is fenced). */
static void api_mesh_set_textures(void *user, OskGpuMesh mesh, const OskMaterialTextures *textures) { osk_gfx_rt_sync();
    int i = gfx_handles_index(&s_mesh_h, mesh);
    if (i < 0 || !textures || s_mesh[i].is_terrain) return;
    GfxMeshObj *m = &s_mesh[i];
    for (u32 k = 0; k < m->sub_count; k++) {
        m->subs[k].diffuse = textures[m->subs[k].material].diffuse;
        m->subs[k].normal = textures[m->subs[k].material].normal;
        extra_textures(&m->subs[k], textures);
    }
}

/* W2: water types for water materials. The table is copied (the world frees its OSKQ payload on close); water
 * material blocks of live meshes are rebuilt when it changes (rare: world switches). */
void osk_gfx_set_water_types(const OskWaterHeader *table) {
    if (table == s_wtable_src) return;
    s_wtable_src = table;
    s_wtype_count = s_wdefault = s_wlod = 0;
    if (table && table->magic == OSK_WATER_MAGIC) {
        const OskWaterType *t = (const OskWaterType *)((const u8 *)table + table->type_offset);
        u32 n = table->type_count < GFX_MAX_WATER_TYPES ? table->type_count : GFX_MAX_WATER_TYPES;
        memcpy(s_wtypes, t, n * sizeof *t);
        s_wtype_count = n;
        s_wdefault = table->default_water_form_id;
        s_wlod = table->lod_water_form_id;
    }
    u32 rebuilt = 0;
    for (u32 i = 0; i < GFX_MAX_MESHES; i++) {
        GfxMeshObj *m = &s_mesh[i];
        if (!m->subs || m->is_terrain || !m->mem.ptr) continue;
        const OskMeshHeader *h = (const OskMeshHeader *)m->mem.ptr;
        if (h->magic != OSK_MESH_MAGIC || !h->material_count) continue;
        const OskSubmesh *sm = (const OskSubmesh *)((const u8 *)h + h->submesh_offset);
        const OskMaterial *mat = (const OskMaterial *)((const u8 *)h + h->material_offset);
        for (u32 k = 0; k < m->sub_count; k++) {
            const OskMaterial *mt = &mat[sm[k].material];
            if (!is_water(mt)) continue;
            GfxSubDraw *d = &m->subs[k];
            if (d->mat_slot == GFX_MAT_SLOT_NONE) continue; /* private block (bring-up ABI) */
            OskShMaterial blk;
            build_material_block(&blk, mt, h->pos_scale, h->pos_bias, osk_synth_kind(h), h->bounds_max[2] - h->bounds_min[2]);
            u16 slot;
            const void *ub = gfx_matblock_acquire(&blk, &slot); /* shared blocks: swap, never write in place */
            if (!ub) continue;
            gfx_matblock_release(d->mat_slot); /* deferred until the GPU is done with it */
            d->mat_ub = ub;
            d->mat_slot = slot;
            rebuilt++;
        }
    }
    GFX_LOGI("water: %u WATR types (default %08x, lod %08x), %u material blocks rebuilt", (unsigned)s_wtype_count,
             (unsigned)s_wdefault, (unsigned)s_wlod, (unsigned)rebuilt);
}

GfxMeshObj *gfx_mesh_get(OskGpuMesh h) {
    int i = gfx_handles_index(&s_mesh_h, h);
    return i < 0 ? NULL : &s_mesh[i];
}

/* issue #4: an effect model the game starts (dragon breath) runs its material animations (an AutoPlay sequence that fades
 * in, holds, fades out: clamp cycle) from its own start, not on the world clock that leaves it at its last key. */
static void mesh_clock(OskGpuMesh mesh, u32 cb) {
    GfxMeshObj *m = gfx_mesh_get(mesh);
    if (!m) return;
    for (u32 i = 0; i < m->sub_count; i++) {
        const u16 id = m->subs[i].anim;
        if (!id || id > GFX_MAX_MATANIM) continue;
        GfxMatAnimSlot *a = &s_anim[id - 1];
        /* the render thread may be evaluating it (T-RT): only this word changes; gfx_matanim_ub evaluates again
         * whenever it differs from the bits its block was built with */
        __atomic_store_n(&a->clock_bits, cb, __ATOMIC_RELAXED);
    }
}
void osk_gfx_mesh_anim_time(OskGpuMesh mesh, f32 seconds) {
    u32 cb = MATANIM_GLOBAL;
    if (seconds >= 0.f) memcpy(&cb, &seconds, sizeof cb);
    mesh_clock(mesh, cb);
}
void osk_gfx_mesh_anim_state(OskGpuMesh mesh, u32 state, f32 seconds) {
    mesh_clock(mesh, osk_matanim_state_bits(seconds > 0.f ? seconds : 0.f, state));
}

/* ---- textures -------------------------------------------------------------------------------- */

static void *api_texture_alloc(void *user, u32 size, void **cookie) { osk_gfx_rt_sync(); return pend_alloc(size, cookie, PEND_TEX); }
static void api_texture_alloc_cancel(void *user, void *cookie) { osk_gfx_rt_sync(); pend_cancel(cookie, PEND_TEX); }

static SceGxmTextureFormat gxm_format(u32 fmt) {
    switch (fmt) {
    case OSK_TEX_UBC1: return SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR;
    case OSK_TEX_UBC2: return SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR;
    case OSK_TEX_UBC3: return SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR;
    case OSK_TEX_UBC4: return SCE_GXM_TEXTURE_FORMAT_UBC4_1RRR;
    case OSK_TEX_UBC5: return SCE_GXM_TEXTURE_FORMAT_UBC5_00GR;
    case OSK_TEX_RGBA8: return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    case OSK_TEX_RGB565: return SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB;
    case OSK_TEX_L8: return SCE_GXM_TEXTURE_FORMAT_U8_1RRR;
    default: return (SceGxmTextureFormat)0xFFFFFFFFu;
    }
}

int g_gfx_mip_nearest; /* tex_mip_nearest.txt: nearest mip instead of trilinear (A/B: trilinear = 2 bilinear fetches) */
/* tex_sharp.txt: mips picked N/8 of a level sharper (0-31). The real game samples the ground anisotropically, which GXM
 * cannot; a small bias gets part of the crispness of grazing surfaces back, for more texture cache misses. */
int g_gfx_tex_sharp;
static void tex_sampling(SceGxmTexture *t, u32 mips) {
    if (mips > 1 && g_gfx_tex_sharp) sceGxmTextureSetLodBias(t, g_gfx_tex_sharp < 31 ? 31u - (u32)g_gfx_tex_sharp : 0u); /* 31 = no bias */
    sceGxmTextureSetMinFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMipFilter(t, mips > 1 && !g_gfx_mip_nearest ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_REPEAT);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_REPEAT);
}

/* A colour table: no wrap (the transparent first row or column would blend with the opaque last one, which drew fire and
 * smoke as hard-edged squares) and no mips (the lookup coordinate jumps between pixels). */
static void tex_sampling_palette(OskGpuTexture h, u32 level) {
    int i = gfx_handles_index(&s_tex_h, h);
    if (i < 0 || h == s_default_tex || h == s_default_normal) return;
    SceGxmTexture *t = &s_tex[i].tex;
    const GfxTextureObj *o = &s_tex[i];
    /* `level` is the whole table's. Until that is read there is a tail of 16 x 16: its own third level, 2 x 2, gives some opacity where
     * the picture has none, and the title's fog was a heap of bright squares for its first seconds. */
    level = level > o->first ? level - o->first : 0u;
    if (level && level < o->mips && o->owned && sceGxmTextureGetType(t) == SCE_GXM_TEXTURE_SWIZZLED && sceGxmTextureGetWidth(t) == o->width) { /* (once) */
        SceGxmTexture small;
        const u8 *data = (const u8 *)sceGxmTextureGetData(t) + gfx_tl_level_offset(o->format, o->width, o->height, level);
        if (sceGxmTextureInitSwizzled(&small, data, sceGxmTextureGetFormat(t), (u32)o->width >> level, (u32)o->height >> level, 1) >= 0) {
            tex_sampling(&small, 1);
            *t = small;
        }
    }
    sceGxmTextureSetMipFilter(t, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    sceGxmTextureSetMipmapCount(t, 1); /* the filter off still picks the nearest mip: every 2x2 pixels took another one */
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
}

/* E5 TEX_LOD_BIAS variant: every streamed texture sampled with the coarsest LOD bias. GXM copies descriptors into
 * the command stream when bound, so editing them between frames (GPU idle, see gfx_dbg_begin_frame) is safe. */
#define GFX_LOD_BIAS_MAX 63u /* 6-bit field; sceGxmTextureInit's default is restored from s_tex_bias_orig */
static int s_lod_bias_on;
static u8 s_tex_bias_orig[GFX_MAX_TEXTURES];

void gfx_textures_set_lod_bias(int on) {
    s_lod_bias_on = on;
    u32 n = 0;
    for (u32 i = 0; i < GFX_MAX_TEXTURES; i++) {
        GfxTextureObj *o = &s_tex[i];
        if (!o->owned || !o->mem.ptr) continue;
        if (on) {
            s_tex_bias_orig[i] = (u8)sceGxmTextureGetLodBias(&o->tex);
            sceGxmTextureSetLodBias(&o->tex, GFX_LOD_BIAS_MAX);
        } else {
            sceGxmTextureSetLodBias(&o->tex, s_tex_bias_orig[i]);
        }
        n++;
    }
    GFX_LOGI("dbg: LOD bias %s on %u textures", on ? "max" : "restored", n);
}

static OskGpuTexture tex_register(const SceGxmTexture *t, const GfxMem *mem, u32 w, u32 h, u32 mips, u32 fmt) {
    OskGpuTexture handle = gfx_handles_alloc(&s_tex_h);
    if (!handle) { GFX_LOGE("texture handle pool full"); return 0; }
    GfxTextureObj *o = &s_tex[gfx_handles_index(&s_tex_h, handle)];
    memset(o, 0, sizeof *o);
    o->tex = *t;
    if (mem) { o->mem = *mem; o->owned = 1; }
    else o->mem.node = GFX_NONE;
    o->width = (u16)w;
    o->height = (u16)h;
    o->mips = (u8)mips;
    o->format = (u8)fmt;
    if (s_lod_bias_on && o->owned) { /* E5 variant active */
        u32 idx = (u32)gfx_handles_index(&s_tex_h, handle);
        s_tex_bias_orig[idx] = (u8)sceGxmTextureGetLodBias(&o->tex);
        sceGxmTextureSetLodBias(&o->tex, GFX_LOD_BIAS_MAX);
    }
    return handle;
}

/* A cube map's faces, for the GPU: each face has room for all its levels down to 1 x 1 and, unless it is tiny, starts at
 * a multiple of 2048 bytes (packed, as the pak has them, the GPU read most faces from whatever came next: the eyes shone
 * yellow or white, depending on which way they looked). 1 = repacked into *out, 0 = they already are where they should
 * be, -1 = no memory for the repacked copy (the packed one would sample the wrong faces). */
static int cube_faces(const OskTextureHeader *h, const u8 *data, u32 w, u32 hh, u32 mips, GfxMem *out) {
    const u32 chain = gfx_tl_chain_size(h->format, w, hh, mips);
    u32 bw, bh, full = 1, bytes = gfx_tl_element(h->format, &bw, &bh);
    while ((w >> full) || (hh >> full)) full++;
    u32 face = gfx_tl_chain_size(h->format, w, hh, full);
    const u32 side = bw > 1 || bytes == 1u ? 32u : bytes <= 4u ? 16u : 8u;
    if (w >= side && hh >= side) face = (face + 2047u) & ~2047u;
    if (face == chain) return 0;
    if (gfx_mem_alloc(face * 6u, 128, GFX_POOL_CDRAM, out) < 0) return -1;
    for (u32 f = 0; f < 6; f++) memcpy((u8 *)out->ptr + f * face, data + f * chain, chain);
    return 1;
}

static OskGpuTexture api_texture_create(void *user, void *cookie, u32 first_mip) { osk_gfx_rt_sync();
    Pending *p = pend_get(cookie, PEND_TEX);
    if (!p) return 0;
    if (p->size < sizeof(OskTextureHeader)) {
        GFX_LOGE("texture_create: invalid OSKT header");
        return 0;
    }
    /* Copy header once from uncached CDRAM onto cached stack (avoids ~20 uncached CDRAM reads per upload/downgrade). */
    const OskTextureHeader hdr = *(const OskTextureHeader *)p->mem.ptr;
    const OskTextureHeader *h = &hdr;
    if (h->magic != OSK_TEXTURE_MAGIC || h->version != OSK_TEXTURE_VERSION || !h->mip_count ||
        h->mip_count > OSK_TEXTURE_MAX_MIPS || first_mip >= h->mip_count || (h->data_offset & 15)) {
        GFX_LOGE("texture_create: invalid OSKT header");
        return 0;
    }
    SceGxmTextureFormat f = gxm_format(h->format);
    if (f == (SceGxmTextureFormat)0xFFFFFFFFu) { GFX_LOGE("texture_create: unsupported format %u", h->format); return 0; }
    u32 w = h->width >> first_mip, hh = h->height >> first_mip;
    if (!w) w = 1;
    if (!hh) hh = 1;
    u32 mips = h->mip_count - first_mip;
    /* Full payload: level k sits at data_offset + mip_offset[k]. Tail-only buffer (size smaller than the
     * full payload): the streamer placed level first_mip at data_offset. */
    const u8 *data = (const u8 *)p->mem.ptr + h->data_offset;
    u32 avail;
    if ((u64)h->data_offset + h->data_size <= p->size) {
        if (first_mip && h->mip_offset[first_mip] > h->data_size) { /* audit #13: avail would wrap */
            GFX_LOGE("texture_create: mip %u offset outside the payload", first_mip);
            return 0;
        }
        data += first_mip ? h->mip_offset[first_mip] : 0;
        avail = h->data_size - (first_mip ? h->mip_offset[first_mip] : 0);
    } else {
        avail = p->size > h->data_offset ? p->size - h->data_offset : 0;
    }
    if (((uintptr_t)data & (SCE_GXM_TEXTURE_ALIGNMENT - 1))) { GFX_LOGE("texture_create: misaligned level %u", first_mip); return 0; }
    SceGxmTexture t;
    int err;
    int is_cube = (h->flags & OSK_TEXF_CUBE) != 0;
    if (h->layout == OSK_TEX_LAYOUT_SWIZZLED) {
        if (!gfx_tl_is_pot(w) || !gfx_tl_is_pot(hh)) { GFX_LOGE("texture_create: swizzled NPOT %ux%u", w, hh); return 0; }
        u32 need = gfx_tl_chain_size(h->format, w, hh, mips) * (is_cube ? 6u : 1u);
        if (need > avail) {
            GFX_LOGE("texture_create: %ux%u fmt %u x%u mips needs %u B, payload has %u", w, hh, h->format, mips, need, avail);
            return 0;
        }
        GfxMem cube;
        const int faces = is_cube ? cube_faces(h, data, w, hh, mips, &cube) : 0;
        if (faces < 0) {
            GFX_LOGE("texture_create: no memory to align the faces of a %ux%u cube map", w, hh);
            return 0;
        }
        if (faces > 0) {
            if (sceGxmTextureInitCube(&t, cube.ptr, f, w, hh, mips) < 0) { gfx_mem_free_now(&cube); return 0; }
            tex_sampling(&t, mips);
            OskGpuTexture handle = tex_register(&t, &cube, w, hh, mips, h->format);
            if (!handle) { gfx_mem_free_now(&cube); return 0; }
            gfx_mem_free_now(&p->mem); /* the GPU never saw it */
            p->kind = PEND_FREE;
            return handle;
        }
        err = is_cube ? sceGxmTextureInitCube(&t, data, f, w, hh, mips) : sceGxmTextureInitSwizzled(&t, data, f, w, hh, mips);
    } else {
        /* tiled / linear: at least the packed chain (GXM's tile and row padding only add to it) */
        const u32 need = gfx_tl_chain_size(h->format, w, hh, mips) * (is_cube ? 6u : 1u);
        if (need > avail) {
            GFX_LOGE("texture_create: %s %ux%u fmt %u x%u mips needs >= %u B, payload has %u",
                     h->layout == OSK_TEX_LAYOUT_TILED ? "tiled" : "linear", w, hh, h->format, mips, need, avail);
            return 0;
        }
        err = h->layout == OSK_TEX_LAYOUT_TILED ? sceGxmTextureInitTiled(&t, data, f, w, hh, mips)
                                                : sceGxmTextureInitLinear(&t, data, f, w, hh, mips);
    }
    if (err < 0) { GFX_LOGE("texture_create: sceGxmTextureInit 0x%08X", err); return 0; }
    tex_sampling(&t, mips);
    OskGpuTexture handle = tex_register(&t, &p->mem, w, hh, mips, h->format);
    if (handle) p->kind = PEND_FREE, s_tex[gfx_handles_index(&s_tex_h, handle)].first = (u8)first_mip;
    return handle;
}

static void api_texture_destroy(void *user, OskGpuTexture tex) { osk_gfx_rt_sync();
    int i = gfx_handles_index(&s_tex_h, tex);
    if (i < 0 || tex == s_default_tex || tex == s_default_normal) return;
    GfxTextureObj *o = &s_tex[i];
    if (o->owned) gfx_mem_free_deferred(&o->mem);
    memset(o, 0, sizeof *o);
    gfx_handles_free(&s_tex_h, tex);
}

OskGpuTexture gfx_texture_create_raw(const void *data, SceGxmTextureFormat fmt, u32 w, u32 h, u32 mips, int swizzled) {
    SceGxmTexture t;
    int err = swizzled ? sceGxmTextureInitSwizzled(&t, data, fmt, w, h, mips) : sceGxmTextureInitLinear(&t, data, fmt, w, h, mips);
    if (err < 0) { GFX_LOGE("raw texture init 0x%08X", err); return 0; }
    tex_sampling(&t, mips);
    return tex_register(&t, NULL, w, h, mips, 0);
}

/* gfx_texture_get / gfx_default_texture / gfx_normal_texture_get are static inline in gfx_internal.h */

/* ---- terrain --------------------------------------------------------------------------------- */

static void *api_terrain_alloc(void *user, u32 size, void **cookie) { osk_gfx_rt_sync(); return pend_alloc(size, cookie, PEND_TERRAIN); }
static void api_terrain_alloc_cancel(void *user, void *cookie) { osk_gfx_rt_sync(); pend_cancel(cookie, PEND_TERRAIN); }

const u16 *gfx_terrain_indices(u32 *count) {
    *count = s_terrain_ib_count;
    return (const u16 *)s_terrain_ib_mem.ptr;
}

const u16 *gfx_terrain_lod_indices(u32 *count) {
    *count = s_terrain_ib_lod_count;
    return (const u16 *)s_terrain_ib_lod_mem.ptr;
}

/* terrain program by layer count: terrain_f (5 samples) or terrain4_f..terrain1_f. Layer l of a quadrant is slot l, so the
 * count is the highest used slot + 1. Cached so terrain texture rebinds never scan shader/program tables. */
static int s_terr_prog[5] = {-1, -1, -1, -1, -1};
static int terrain_program(const OskGpuTexture t[5]) {
    static const char *const fs[5] = {"terrain1_f", "terrain2_f", "terrain3_f", "terrain4_f", "terrain_f"};
    int n = 5;
    while (n > 1 && !t[n - 1]) n--;
    if (s_terr_prog[n - 1] >= 0) return s_terr_prog[n - 1];
    int idx = n - 1;
    if (!has_blob(fs[idx])) idx = 4;
    int p = gfx_program_get("terrain_v", fs[idx], GFX_VL_TERRAIN, GFX_BLEND_NONE);
    if (p >= 0) s_terr_prog[n - 1] = p;
    return p;
}

static OskGpuMesh api_terrain_create(void *user, void *cookie, const OskGpuTexture layer_tex[4][5]) { osk_gfx_rt_sync();
    Pending *p = pend_get(cookie, PEND_TERRAIN);
    if (!p) return 0;
    const OskTerrainHeader *h = (const OskTerrainHeader *)p->mem.ptr;
    const u32 nverts = OSK_TERRAIN_QUAD_VERTS * OSK_TERRAIN_QUAD_VERTS;
    if (p->size < sizeof *h || h->magic != OSK_TERRAIN_MAGIC || h->version != OSK_WORLD_VERSION ||
        h->vertex_format != OSK_VF_TERRAIN) {
        GFX_LOGE("terrain_create: invalid OSKL header");
        return 0;
    }
    for (int q = 0; q < 4; q++)
        if ((u64)h->quad[q].vertex_offset + nverts * 16 > p->size || (h->quad[q].vertex_offset & 3) ||
            (u64)h->quad[q].weight_offset + nverts * 4 > p->size || (h->quad[q].weight_offset & 3)) {
            GFX_LOGE("terrain_create: quadrant %d out of range", q);
            return 0;
        }
    /* Diagonal of quad (1,0) in the pak's row-major indices: without both its SW (1) and NE (1 + 17 + 1) corner it is
     * split SE-NW, i.e. the pak uses checkerboard diagonals. */
    int checker = 0;
    if (h->index_count >= 12u && !(h->index_offset & 1u) && (u64)h->index_offset + 24u <= p->size) {
        const u16 *pi = (const u16 *)((const u8 *)h + h->index_offset) + 6;
        const u16 sw = 1u, ne = (u16)(1u + OSK_TERRAIN_QUAD_VERTS + 1u);
        int has_sw = 0, has_ne = 0;
        for (int k = 0; k < 6; k++) has_sw |= pi[k] == sw, has_ne |= pi[k] == ne;
        checker = !(has_sw && has_ne);
    }
    u32 node;
    GfxSubDraw *subs = subs_alloc(4, &node, 0);
    if (!subs) return 0;
    OskGpuMesh handle = gfx_handles_alloc(&s_mesh_h);
    if (!handle) { gfx_range_free(&s_cpu_range, node); return 0; }
    GfxMeshObj *m = &s_mesh[gfx_handles_index(&s_mesh_h, handle)];
    memset(m, 0, sizeof *m);
    m->mem = p->mem;
    m->subs = subs;
    m->subs_node = node;
    m->sub_count = 4;
    m->is_terrain = 1;
    m->layout = OSK_VF_TERRAIN;
    memcpy(m->pos_scale, h->pos_scale, sizeof m->pos_scale);
    memcpy(m->pos_bias, h->pos_bias, sizeof m->pos_bias);
    /* base layer tiles every 512 units: uv = (q * scale + bias) / 512 */
    const float tile = 1.0f / 512.0f;
    m->uv_xform[0] = h->pos_scale[0] * tile;
    m->uv_xform[1] = h->pos_scale[1] * tile;
    m->uv_xform[2] = h->pos_bias[0] * tile;
    m->uv_xform[3] = h->pos_bias[1] * tile;
    m->mat_mem.node = GFX_NONE;
    /* The cell origin and z bias go to the per-draw model translation (bias - cam_pos, computed on the CPU in
     * abi_draw), not into the material block: the block then only depends on the z step, so all quadrants of all
     * cells share one block (one UB bind for the whole terrain pass). Also better precision: the shader no
     * longer adds the ~1e5 cell origin to q * scale in float. */
    memcpy(m->model_bias, h->pos_bias, sizeof m->model_bias);
    m->has_model_bias = 1;
    int prog = -1;
    if (!(g_gfx.cfg.flags & OSK_GFX_F_BRINGUP_SHADERS) && has_blob("terrain_v") && has_blob("terrain_f"))
        prog = gfx_program_get("terrain_v", "terrain_f", GFX_VL_TERRAIN, GFX_BLEND_NONE);
    const int prog5 = prog;
    if (prog < 0) prog = gfx_program_get("bringup_terrain_v", "bringup_static_f", GFX_VL_TERRAIN, GFX_BLEND_NONE);
    /* material block: dequantisation scale + layer uv rows (q.xyz,1) -> uv, 24 repeats per cell side
     * (docs/visual/TERRAIN_UV.md, same as osk-view --terrain-uv 24): u = (x - cell_x0) * 24/4096,
     * v = -(y - cell_y0) * 24/4096 (texture v grows south). Identical for the 4 quadrants. */
    OskShMaterial blk;
    memset(&blk, 0, sizeof blk);
    for (int i = 0; i < 3; i++) blk.v[OSK_M_POS_SCALE][i] = h->pos_scale[i];
    blk.v[OSK_M_POS_BIAS][3] = 1.0f; /* xyz bias -> model_bias */
    blk.v[OSK_M_EMIT][3] = 1.0f;
    blk.v[OSK_M_UV][0] = blk.v[OSK_M_UV][1] = 1.0f;
    {
        const f32 uvs = 24.0f / (f32)OSK_CELL_SIZE;
        const f32 x0 = (f32)h->grid_x * (f32)OSK_CELL_SIZE, y0 = (f32)h->grid_y * (f32)OSK_CELL_SIZE;
        blk.v[OSK_M_EXTRA0][0] = h->pos_scale[0] * uvs;
        blk.v[OSK_M_EXTRA0][3] = (h->pos_bias[0] - x0) * uvs;
        blk.v[OSK_M_EXTRA1][1] = -h->pos_scale[1] * uvs;
        blk.v[OSK_M_EXTRA1][3] = -(h->pos_bias[1] - y0) * uvs;
    }
    for (int q = 0; q < 4; q++) {
        GfxSubDraw *d = &subs[q];
        d->vb = (const u8 *)h + h->quad[q].vertex_offset;
        d->vb2 = (const u8 *)h + h->quad[q].weight_offset;
        d->ib = (const u16 *)s_terrain_ib_mem.ptr + (checker ? 2u * s_terrain_ib_count : 0u);
        d->index_count = s_terrain_ib_count;
        d->vertex_count = nverts;
        osk_lset_terrain_sphere(h, (u32)q, d->sphere); /* T-LIGHTSETS */
        d->program = (s16)prog;
        if (prog5 >= 0 && layer_tex) {
            const int tp = terrain_program(layer_tex[q]);
            if (tp >= 0) d->program = (s16)tp;
        }
        d->program_pl = d->program_pal = -1;
        d->diffuse = layer_tex ? layer_tex[q][0] : 0;
        for (int l = 0; l < 4; l++) d->layer[l] = layer_tex ? layer_tex[q][l + 1] : 0;
        d->mat_ub = gfx_matblock_acquire(&blk, &d->mat_slot);
        if (!d->mat_ub) {
            subs_release_blocks(subs, (u32)q);
            gfx_range_free(&s_cpu_range, node);
            gfx_handles_free(&s_mesh_h, handle);
            memset(m, 0, sizeof *m);
            GFX_LOGE("terrain_create: material block pool exhausted");
            return 0;
        }
        m->tri_count += s_terrain_ib_count / 3;
    }
    p->kind = PEND_FREE;
    return handle;
}

OskGpuMesh gfx_mesh_create_raw(const void *vb, const u16 *ib, u32 index_count, int layout, int program,
                               OskGpuTexture diffuse, u16 state, float alpha_ref) {
    u32 node;
    GfxSubDraw *d = subs_alloc(1, &node, 0);
    if (!d) return 0;
    OskGpuMesh handle = gfx_handles_alloc(&s_mesh_h);
    if (!handle) { gfx_range_free(&s_cpu_range, node); return 0; }
    GfxMeshObj *m = &s_mesh[gfx_handles_index(&s_mesh_h, handle)];
    memset(m, 0, sizeof *m);
    m->mem.node = GFX_NONE; /* not owned */
    m->mat_mem.node = GFX_NONE;
    m->subs = d;
    m->subs_node = node;
    m->sub_count = 1;
    m->layout = (u8)layout;
    m->pos_scale[0] = m->pos_scale[1] = m->pos_scale[2] = 1.0f;
    d->vb = vb;
    d->ib = ib;
    d->index_count = index_count;
    d->program = (s16)program;
    d->state = state;
    d->diffuse = diffuse;
    d->alpha_ref = alpha_ref;
    d->program_pl = d->program_pal = -1;
    d->mat_slot = GFX_MAT_SLOT_NONE;
    m->tri_count = index_count / 3;
    return handle;
}

static void api_terrain_destroy(void *user, OskGpuMesh terrain) { osk_gfx_rt_sync(); api_mesh_destroy(user, terrain); }

static void api_terrain_set_textures(void *user, OskGpuMesh terrain, const OskGpuTexture layer_tex[4][5]) { osk_gfx_rt_sync();
    int i = gfx_handles_index(&s_mesh_h, terrain);
    if (i < 0 || !layer_tex || !s_mesh[i].is_terrain) return;
    for (int q = 0; q < 4; q++) {
        s_mesh[i].subs[q].diffuse = layer_tex[q][0];
        for (int l = 0; l < 4; l++) s_mesh[i].subs[q].layer[l] = layer_tex[q][l + 1];
        const GfxProgram *p = gfx_program(s_mesh[i].subs[q].program);
        if (p && p->abi) {
            const int tp = terrain_program(layer_tex[q]);
            if (tp >= 0) s_mesh[i].subs[q].program = (s16)tp;
        }
    }
}

/* ---- API table ------------------------------------------------------------------------------- */

static const OskGpuApi k_api = {
    .user = NULL,
    .mesh_alloc = api_mesh_alloc,
    .mesh_alloc_cancel = api_mesh_alloc_cancel,
    .mesh_create = api_mesh_create,
    .mesh_destroy = api_mesh_destroy,
    .texture_alloc = api_texture_alloc,
    .texture_alloc_cancel = api_texture_alloc_cancel,
    .texture_create = api_texture_create,
    .texture_destroy = api_texture_destroy,
    .terrain_alloc = api_terrain_alloc,
    .terrain_alloc_cancel = api_terrain_alloc_cancel,
    .terrain_create = api_terrain_create,
    .terrain_destroy = api_terrain_destroy,
    .mesh_set_textures = api_mesh_set_textures,
    .terrain_set_textures = api_terrain_set_textures,
};

const OskGpuApi *osk_gfx_gpu_api(void) { return &k_api; }

void osk_gfx_resource_counts(u32 *meshes, u32 *textures, u32 *pending_frees) {
    if (meshes) *meshes = s_mesh_h.live;
    if (textures) *textures = s_tex_h.live;
    if (pending_frees) *pending_frees = g_gfx.defer.count;
}

int gfx_resources_init(void) {
    gfx_handles_init(&s_mesh_h, s_mesh_gen, s_mesh_free, GFX_MAX_MESHES);
    g_gfx_mesh_tab.obj = s_mesh;
    g_gfx_mesh_tab.gen = s_mesh_gen;
    g_gfx_mesh_tab.cap = GFX_MAX_MESHES;
    gfx_handles_init(&s_tex_h, s_tex_gen, s_tex_free, GFX_MAX_TEXTURES);
    g_gfx_tex_tab.obj = s_tex;
    g_gfx_tex_tab.gen = s_tex_gen;
    g_gfx_tex_tab.cap = GFX_MAX_TEXTURES;
    memset(s_pend, 0, sizeof s_pend);
    s_cpu_arena = (u8 *)malloc(GFX_CPU_ARENA_BYTES);
    if (!s_cpu_arena) return -1;
    gfx_range_init(&s_cpu_range, GFX_CPU_ARENA_BYTES, s_cpu_nodes, OSK_ARRAY_COUNT(s_cpu_nodes));
    gfx_matpool_init(&s_mb, (u32)sizeof(OskShMaterial), GFX_MB_PAGE_BLOCKS, GFX_MB_MAX_PAGES, s_mb_pages, s_mb_slots,
                     s_mb_buckets, OSK_ARRAY_COUNT(s_mb_buckets), mb_page_alloc, NULL);
    gfx_matpool_set_cpu_shadow(&s_mb, s_mb_cpu_pages);

    /* default white texture (8x8 RGBA8) */
    GfxMem wm;
    if (gfx_mem_alloc(8 * 8 * 4, 128, GFX_POOL_CDRAM, &wm) < 0) return -1;
    memset(wm.ptr, 0xFF, 8 * 8 * 4);
    SceGxmTexture t;
    sceGxmTextureInitSwizzled(&t, wm.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1);
    tex_sampling(&t, 1);
    s_default_tex = tex_register(&t, &wm, 8, 8, 1, OSK_TEX_RGBA8);
    /* default flat tangent-space normal (128,128,255) for materials without a normal map */
    GfxMem nm;
    if (gfx_mem_alloc(8 * 8 * 4, 128, GFX_POOL_CDRAM, &nm) < 0) return -1;
    for (int i = 0; i < 64; i++) ((u32 *)nm.ptr)[i] = 0xFFFF8080u;
    sceGxmTextureInitSwizzled(&t, nm.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1);
    tex_sampling(&t, 1);
    s_default_normal = tex_register(&t, &nm, 8, 8, 1, OSK_TEX_RGBA8);
    g_gfx_tex_tab.def_tex = &s_tex[gfx_handles_index(&s_tex_h, s_default_tex)].tex;
    g_gfx_tex_tab.def_norm = &s_tex[gfx_handles_index(&s_tex_h, s_default_normal)].tex;

    /* shared 17x17 terrain quadrant topology: 16x16 quads, 512 triangles, CCW seen from +Z (same triangles and diagonal
     * as the converter's OSKL indices). T-E6 order: 4-quad-wide column bands, rows within a band, so the previous row's
     * 5 vertices are still in the post-transform cache: ACMR 0.66 for any FIFO/LRU cache of >= 12 entries vs 1.06 for
     * row-major (the 17-vertex rows do not fit a 16-entry cache). The row-major copy follows at +index_count
     * (OSK_GFX_DBG_TERRAIN_ROWMAJOR A/B). */
    const u32 n = OSK_TERRAIN_QUAD_VERTS, quads = n - 1;
    /* Two topologies follow each other: uniform SW-NE diagonals (paks converted before the checkerboard change) and
     * Skyrim's alternating checkerboard ((x + y) & 1: odd quads split SE-NW), each as banded + row-major copy.
     * api_terrain_create picks the one matching the pak's own OSKL indices, so the drawn triangles always equal the
     * collision triangles (collision.c reads the diagonals from those indices). */
    s_terrain_ib_count = quads * quads * 6;
    if (gfx_mem_alloc(s_terrain_ib_count * 2 * 4, 16, GFX_POOL_CDRAM, &s_terrain_ib_mem) < 0) return -1;
    u16 *ib = (u16 *)s_terrain_ib_mem.ptr;
    for (u32 checker = 0; checker < 2; checker++) {
#define TERR_QUAD(x, y)                                                                          \
    do {                                                                                         \
        u16 a = (u16)((y) * n + (x)), b = (u16)(a + 1), c = (u16)(a + n), d = (u16)(c + 1);       \
        if (checker && (((x) + (y)) & 1u)) { /* SE-NW diagonal, CCW from +Z */                   \
            *ib++ = a; *ib++ = b; *ib++ = c;                                                     \
            *ib++ = b; *ib++ = d; *ib++ = c;                                                     \
        } else {                                                                                 \
            *ib++ = a; *ib++ = b; *ib++ = d;                                                     \
            *ib++ = a; *ib++ = d; *ib++ = c;                                                     \
        }                                                                                        \
    } while (0)
        for (u32 x0 = 0; x0 < quads; x0 += 4)
            for (u32 y = 0; y < quads; y++)
                for (u32 x = x0; x < x0 + 4 && x < quads; x++) TERR_QUAD(x, y);
        for (u32 y = 0; y < quads; y++)
            for (u32 x = 0; x < quads; x++) TERR_QUAD(x, y);
#undef TERR_QUAD
    }
    /* Watertight half-res ring-2 terrain IB (160 tris = 480 indices, -68.75% vs 512 tris):
     * preserves all 17 vertices on every border edge (0 T-junctions / 0 seams against full-res ring-1
     * neighbours) while stepping 2x2 across the interior 6x6 grid (72 inner + 72 side + 16 corner = 160 tris). */
    if (n == 17u) {
        s_terrain_ib_lod_count = 160u * 3u;
        if (gfx_mem_alloc(s_terrain_ib_lod_count * 2u, 16, GFX_POOL_CDRAM, &s_terrain_ib_lod_mem) < 0) return -1;
        u16 *lb = (u16 *)s_terrain_ib_lod_mem.ptr;
#define TV(vx, vy) ((u16)((vy) * 17u + (vx)))
        /* Inner 6x6 quads of step 2: x,y in {2,4,6,8,10,12} (72 tris) */
        for (u32 x = 2u; x <= 12u; x += 2u)
            for (u32 y = 2u; y <= 12u; y += 2u) {
                u16 a = TV(x, y), b = TV(x + 2u, y), c = TV(x, y + 2u), d = TV(x + 2u, y + 2u);
                *lb++ = a; *lb++ = b; *lb++ = d;
                *lb++ = a; *lb++ = d; *lb++ = c;
            }
        /* Bottom & top stitched strips (y=0..2 and y=14..16, x=2..12: 36 tris) */
        for (u32 x = 2u; x <= 12u; x += 2u) {
            *lb++ = TV(x, 0u);      *lb++ = TV(x + 1u, 0u); *lb++ = TV(x, 2u);
            *lb++ = TV(x + 1u, 0u); *lb++ = TV(x + 2u, 2u); *lb++ = TV(x, 2u);
            *lb++ = TV(x + 1u, 0u); *lb++ = TV(x + 2u, 0u); *lb++ = TV(x + 2u, 2u);
            *lb++ = TV(x, 14u);     *lb++ = TV(x + 2u, 14u); *lb++ = TV(x + 1u, 16u);
            *lb++ = TV(x, 14u);     *lb++ = TV(x + 1u, 16u); *lb++ = TV(x, 16u);
            *lb++ = TV(x + 2u, 14u); *lb++ = TV(x + 2u, 16u); *lb++ = TV(x + 1u, 16u);
        }
        /* Left & right stitched strips (x=0..2 and x=14..16, y=2..12: 36 tris) */
        for (u32 y = 2u; y <= 12u; y += 2u) {
            *lb++ = TV(0u, y);      *lb++ = TV(2u, y);      *lb++ = TV(0u, y + 1u);
            *lb++ = TV(0u, y + 1u); *lb++ = TV(2u, y);      *lb++ = TV(2u, y + 2u);
            *lb++ = TV(0u, y + 1u); *lb++ = TV(2u, y + 2u); *lb++ = TV(0u, y + 2u);
            *lb++ = TV(14u, y);     *lb++ = TV(16u, y);     *lb++ = TV(16u, y + 1u);
            *lb++ = TV(14u, y);     *lb++ = TV(16u, y + 1u); *lb++ = TV(14u, y + 2u);
            *lb++ = TV(14u, y + 2u); *lb++ = TV(16u, y + 1u); *lb++ = TV(16u, y + 2u);
        }
        /* 4 stitched corners (4 tris each = 16 tris, all CCW from +Z) */
        *lb++ = TV(0u, 0u);   *lb++ = TV(1u, 0u);   *lb++ = TV(2u, 2u);
        *lb++ = TV(1u, 0u);   *lb++ = TV(2u, 0u);   *lb++ = TV(2u, 2u);
        *lb++ = TV(0u, 1u);   *lb++ = TV(0u, 0u);   *lb++ = TV(2u, 2u);
        *lb++ = TV(0u, 2u);   *lb++ = TV(0u, 1u);   *lb++ = TV(2u, 2u);

        *lb++ = TV(14u, 0u);  *lb++ = TV(15u, 0u);  *lb++ = TV(14u, 2u);
        *lb++ = TV(15u, 0u);  *lb++ = TV(16u, 0u);  *lb++ = TV(14u, 2u);
        *lb++ = TV(16u, 0u);  *lb++ = TV(16u, 1u);  *lb++ = TV(14u, 2u);
        *lb++ = TV(16u, 1u);  *lb++ = TV(16u, 2u);  *lb++ = TV(14u, 2u);

        *lb++ = TV(16u, 14u); *lb++ = TV(16u, 15u); *lb++ = TV(14u, 14u);
        *lb++ = TV(16u, 15u); *lb++ = TV(16u, 16u); *lb++ = TV(14u, 14u);
        *lb++ = TV(16u, 16u); *lb++ = TV(15u, 16u); *lb++ = TV(14u, 14u);
        *lb++ = TV(15u, 16u); *lb++ = TV(14u, 16u); *lb++ = TV(14u, 14u);

        *lb++ = TV(2u, 16u);  *lb++ = TV(1u, 16u);  *lb++ = TV(2u, 14u);
        *lb++ = TV(1u, 16u);  *lb++ = TV(0u, 16u);  *lb++ = TV(2u, 14u);
        *lb++ = TV(0u, 16u);  *lb++ = TV(0u, 15u);  *lb++ = TV(2u, 14u);
        *lb++ = TV(0u, 15u);  *lb++ = TV(0u, 14u);  *lb++ = TV(2u, 14u);
#undef TV
    }
    return s_default_tex ? 0 : -1;
}

void gfx_resources_shutdown(void) {
    for (u32 i = 0; i < GFX_MAX_MESHES; i++) {
        if (s_mesh[i].cpu_skin_vb) {
            free(s_mesh[i].cpu_skin_vb);
            s_mesh[i].cpu_skin_vb = NULL;
            s_mesh[i].cpu_skin_vb_bytes = 0;
        }
    }
    g_gfx.cskin_bind_bytes = 0;
    gfx_matpool_free_cpu_shadow(&s_mb);
    free(s_cpu_arena);
    s_cpu_arena = NULL;
    for (int i = 0; i < 5; i++) s_terr_prog[i] = -1;
}

/* ---- E5: static audit + residency budgets ---------------------------------------------------------- */

static u32 mem_kb(const GfxMem *m) {
    if (!m->ptr || m->node == GFX_NONE || m->pool >= GFX_POOL_COUNT) return 0;
    return g_gfx.pool[m->pool].nodes[m->node].size >> 10;
}

static u32 log2_floor(u32 v) {
    u32 r = 0;
    while (v > 1) { v >>= 1; r++; }
    return r;
}

void gfx_resource_audit(OskGfxAudit *a, int log_details) {
    u32 logged_nomip = 0, logged_main = 0;
    for (u32 i = 0; i < GFX_MAX_TEXTURES; i++) {
        const GfxTextureObj *o = &s_tex[i];
        if (!o->owned || !o->mem.ptr) continue;
        u32 kb = mem_kb(&o->mem), mn = o->width < o->height ? o->width : o->height;
        u32 full = log2_floor(mn ? mn : 1) + 1;
        a->textures++;
        if (o->mem.pool == GFX_POOL_MAIN) {
            a->tex_in_main++;
            a->tex_kb_main += kb;
            if (log_details && logged_main++ < 16)
                GFX_LOGI("audit: texture in main memory: %ux%u fmt %u mips %u (%u KB)", o->width, o->height, o->format,
                         o->mips, kb);
        } else {
            a->tex_kb_cdram += kb;
        }
        /* full chain = down to 1x1; UBC chains that stop at 4x4 (2 levels short) count as full */
        if (o->mips <= 1 && mn > 8) { /* the 8x8 default white / flat-normal textures are not counted */
            a->tex_no_mips++;
            if (log_details && logged_nomip++ < 32)
                GFX_LOGI("audit: texture without mips: %ux%u fmt %u (%u KB, %s)", o->width, o->height, o->format, kb,
                         o->mem.pool == GFX_POOL_MAIN ? "main" : "CDRAM");
        } else if (mn > 8 && (u32)o->mips + 2 < full) {
            if (log_details && a->tex_partial_mips < 8)
                GFX_LOGI("audit: texture with a short mip chain: %ux%u fmt %u mips %u of %u", o->width, o->height,
                         o->format, (u32)o->mips, full);
            a->tex_partial_mips++;
        }
    }
    for (u32 i = 0; i < GFX_MAX_MESHES; i++) {
        const GfxMeshObj *m = &s_mesh[i];
        if (!m->subs || !m->mem.ptr || m->mem.node == GFX_NONE) continue; /* raw meshes (sky dome, bench) are not owned */
        u32 kb = mem_kb(&m->mem) + mem_kb(&m->mat_mem) + mem_kb(&m->lod_mem);
        int main = m->mem.pool == GFX_POOL_MAIN;
        if (m->is_terrain) {
            a->terrains++;
            a->terrain_in_main += main;
            if (main) a->terrain_kb_main += kb;
            else a->terrain_kb_cdram += kb;
        } else if (m->synth) {
            a->synth_meshes++;
            a->synth_kb += kb;
        } else {
            a->meshes++;
            a->mesh_in_main += main;
            if (main) a->mesh_kb_main += kb;
            else a->mesh_kb_cdram += kb;
            if (main && log_details && logged_main++ < 16)
                GFX_LOGI("audit: mesh in main memory: %u submeshes, %u tris (%u KB)", m->sub_count, m->tri_count, kb);
        }
    }
    a->matblock_kb = (s_mb.page_count * GFX_MB_PAGE_BLOCKS * (u32)sizeof(OskShMaterial)) >> 10;
}

/* Residency budgets from the real pools. Reserves (KB): material pages not yet allocated (max 2 MB), W2 synthetic
 * meshes (tree LOD blocks + grass chunks + water planes, outside the residency budgets; Vita3K audit: 0.75 MB at the
 * Riverwood bridge, 1.5 MB in the Whiterun meadow), deferred frees in flight and fragmentation headroom (1/32 of the
 * pools; the main pool keeps a large contiguous block for overflow). Terrain gets a fixed 5 MB (81 cells of OSKL ~ 2.8 MB measured on hardware), the rest is split 3:5
 * mesh : texture (first hardware run, bridge: 21 MB mesh, 35 MB texture resident). */
u32 osk_gfx_spare_mb(void) {
    const u32 size = g_gfx.pool[GFX_POOL_MAIN].size;
    return size > GFX_MAIN_POOL_BYTES ? (size - GFX_MAIN_POOL_BYTES) >> 20 : 0;
}

void osk_gfx_suggest_budgets(u32 *mesh_mb, u32 *texture_mb, u32 *terrain_mb) {
    /* T-VMEM: the secondary CDRAM pool is NOT counted. It is headroom for the residency overshoot (synthetic meshes,
     * in-flight reads, deferred frees, shared-budget borrows) and for fragmentation, and keeps payloads out of the main
     * pool. HOST pool model, new data set, 80 + 32 MB: 17-29 GPU alloc failures; + a 10 MB CDRAM2 with budgets grown from
     * it: 132; + 5 or 10 MB CDRAM2 with these budgets: 0 (BENCHMARK_RESULTS T-VMEM). It also keeps the budgets equal
     * on Vita3K (which reports 112 MB CDRAM free) and hardware. ux0:data/opensk/gfx_cdram2_budget (exists) counts it.
     * A secondary pool under 4 MB (gfx_cdram2_off, or no free CDRAM) reserves the shortfall: 29 / 50 MB without it. */
    SceIoStat st;
    int count_cdram2 = sceIoGetstat("ux0:data/opensk/gfx_cdram2_budget", &st) >= 0;
    u32 total_kb = 0, used_kb = 0;
    for (int i = 0; i < GFX_POOL_COUNT; i++) {
        if (i == GFX_POOL_CDRAM2 && !count_cdram2) continue;
        total_kb += g_gfx.pool[i].size >> 10;
        used_kb += g_gfx.pool[i].range.used_bytes >> 10;
    }
    total_kb -= osk_gfx_spare_mb() << 10;
    const u32 sh_kb = gfx_shadow_headroom_kb();
    used_kb -= sh_kb < used_kb ? sh_kb : 0u;
    u32 mb_max_kb = (GFX_MB_MAX_PAGES * GFX_MB_PAGE_BLOCKS * (u32)sizeof(OskShMaterial)) >> 10;
    u32 mb_now_kb = (s_mb.page_count * GFX_MB_PAGE_BLOCKS * (u32)sizeof(OskShMaterial)) >> 10;
    GfxBudgets b; /* gfx/gfx_alloc.h: same formula as the osk-sim pool model (T-VMEM) */
    const u32 cdram2_kb = gfx_cdram2_kb();
    gfx_budgets_from_pools(total_kb, used_kb, mb_max_kb - mb_now_kb, cdram2_kb, &b);
    /* Rebalance unused terrain budget (5x5 terrain + preload uses <2.2 MB) into textures (+2 MB: 52 -> 54 MB)
     * without touching CDRAM2 headroom -> zero GPU alloc failures and zero terrain eviction during high-speed travel! */
    u32 t_mb = b.terrain_mb > 3u ? 3u : b.terrain_mb;
    *terrain_mb = t_mb;
    *mesh_mb = b.mesh_mb;
    *texture_mb = b.texture_mb + (b.terrain_mb - t_mb);
    GFX_LOGI("budgets: pools %u KB (CDRAM %u, main %u; CDRAM2 %u KB %s), gfx-held %u KB, reserve %u KB (material pages %u, synthetic %u, "
             "headroom %u, CDRAM2 shortfall %u) -> mesh %u MB, texture %u MB, terrain %u MB",
             total_kb, g_gfx.pool[GFX_POOL_CDRAM].size >> 10, g_gfx.pool[GFX_POOL_MAIN].size >> 10,
             cdram2_kb, count_cdram2 ? "counted (gfx_cdram2_budget)" : "headroom, not counted", used_kb, b.reserve_kb, mb_max_kb - mb_now_kb, GFX_BUDGET_SYNTH_KB,
             b.headroom_kb, b.cdram2_short_kb, *mesh_mb, *texture_mb, *terrain_mb);
}

#include "gfx_audit.inc.h"
