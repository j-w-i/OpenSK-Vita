/* Real-time shadow map of the sun: blurred moments, read by the receivers as a line (shadow_blur_f.cg) with one tap.
 *
 * The map (S.res square, 1024) covers the view's shadow_radius around a point ahead of the camera and then stays where it is. Two
 * maps belong to a box (ShBox): the moments of what stands still (raw), and what the receivers read (lit). There are two
 * boxes: the live one, and the one being made when the camera has moved SH_RECENTER from where its box wants to be, the sun
 * has moved, or the set of casters in the box has changed.
 *
 * A map is a grid of SH_GRID x SH_GRID tiles. Every tile is one run of memory (the maps are swizzled), so a small scene can
 * draw a single one, and no frame pays for more than a few:
 *   the next box   its raw tiles, one or two a frame, then its lit ones; it goes live when all are there.
 *   the movers     people, animals, moved props, doors. Every few frames: the raw moments of the tiles they touch copied into
 *                  the atlas with a margin, the movers drawn over them; a frame later each is blurred into its lit tile.
 * At a load or a jump it is all done at once, in whole-map scenes.
 * Quality 4 (live): the movers are drawn and blurred in every frame, next to the step of the next box, not in its place. While the
 * graphics chip has more than it can do they are drawn in one frame and blurred in the next.
 * Receivers fade at a fixed distance from the camera (OSK_SHADOW_MARGIN short of the radius), inside the box wherever it stands, so neither its
 * steps nor its edge show.
 *
 * Also here: the upload of the macro sun-visibility map (128x128 U8_RRRR, one a frame in flight). */
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define SH_NEON 1
#endif

#include <psp2/io/fcntl.h>
#include <psp2/kernel/sysmem.h>

#include "gfx_internal.h"
#include "asset/mesh_runs.h"
#include "gfx/gfx_shadow_math.h"
#include "shaders/shader_abi.h"

#define SH_MAX_CASTERS 2560u
#define SH_KEEP_ON_FULL (SH_MAX_CASTERS / 2u) /* best casters kept when the candidate buffer fills (>= any draw cap) */
#define SH_SUNMAP_MAX  128u
#define SH_GRID        4u  /* tiles across a map */
#define SH_TILES       (SH_GRID * SH_GRID)
#define SH_ATLAS_N     2u  /* slots across the movers' atlas */
#define SH_SLOTS       (SH_ATLAS_N * SH_ATLAS_N)
#define SH_RING        3u  /* clear texels around the map: a receiver beyond its box reads them (clamped) and is lit */
#define SH_PAD         16u /* a slot's margin, so a blurred tile meets its neighbours */
#define SH_BLUR_TAP    1.10f /* texels from the blur's centre to its taps (crisp penumbra without aliasing) */
#define SH_ST_MAX      2560u
#define SH_RAW_DRAWS   10u       /* a second raw tile in the same frame only if both tiles are tiny (draws & tris) */
#define SH_RAW_TRIS    3000u     /* triangle ceiling for doubling up a second raw tile in the same frame */
#define SH_LIT_A_FRAME 1u        /* 1 lit tile blurred per frame: avoids 2-scene blur GPU bursts (0.26s total) */
#define SH_LIVE_BLURS  6u        /* quality 4: lit tiles a frame for the movers; with 2 raw ones that is all of rt_tile's 8 scenes */
#define SH_LIVE_NEAR   300.0f    /* quality 4: tiles of movers this much farther than the nearest (a dragon: 1300) go first with it ... */
#define SH_LIVE_FIRST  4000.0f   /* ... as if they were this much nearer (10 passes of waiting outweigh it) */
#define SH_ST_AT_MAX   700u      /* alpha-tested ones (they discard) among the static casters */
#define SH_RECENTER    300.0f    /* the box's centre may be this far from where the camera wants it */
#define SH_ST_MIN_GAP  45u       /* frames between rebuilds for a changed caster set (cells coming in) */
#define SH_SUN_STEP    OSK_SHADOW_SUN_STEP /* gfx_shadow_math.h: a new static layer for every move of the sun past it */
#define SH_FADE        540.0f    /* the shadows fade over the last this many units before they end */
#define SH_FAR_GROW    25.0f     /* units a frame their end moves out at most */
#define SH_Z_MIN      -1800.0f   /* the box along the light: towards the sun (casters beyond are flattened onto it) */
#define SH_Z_MAX       2000.0f
#define SH_BIAS_MIN    4.0f      /* receivers' depth bias on ground that faces the sun (tight boot and cart contact) ... */
#define SH_BIAS_SLOPE  24.0f     /* ... and what it grows by where the light grazes (towers, stairs) */
#define SH_GROUND_DROP 25.0f     /* the land lies this much deeper in the map: it must not shade itself */
#define SH_LOD_ERR     2.8f      /* units (1.43x crisper static shadow silhouettes vs 4.0) */
#define SH_MAX_DYN     72u

static const f32 k_id34[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
static const f32 k_sh_bias = 0.85f; /* casters' inward normal offset, world units */

typedef struct ShCaster {
    u32 item_idx;
    f32 score;
    f32 dist_cam;
    u8 bucket; /* 0 = opaque, 1 = alpha-test, 2 = skinned, 3 = land */
} ShCaster;

/* A static caster kept for the frames its layer's rebuild takes (the draw list lives one frame). */
typedef struct ShStatic {
    OskGpuMesh mesh;
    u16 submesh;
    u16 tiles;             /* the ones it reaches */
    u8 bucket, lod;
    u32 sort_key;          /* state-sort key: (pass_order | layout | cull | mat/tex | mesh) */
    f32 light_model[12];
    f32 bias;
} ShStatic;

/* Where a map stands. */
typedef struct ShBox {
    f32 ndc[3][4];         /* camera-relative world -> NDC of the map (z: 0 = nearest the sun, 1 = deepest) */
    f32 tex[3][4];         /* -> uv and depth */
    f32 cam[3];            /* the camera it was made for */
    f32 want[3];           /* the centre asked for */
    f32 radius;            /* half its width */
    f32 center[3];         /* the centre, on the light's texel grid */
    f32 r[3], u[3], l[3];  /* the light's basis */
} ShBox;

static int cmp_caster_score(const void *a, const void *b) {
    const f32 sa = ((const ShCaster *)a)->score;
    const f32 sb = ((const ShCaster *)b)->score;
    return (sa < sb) ? -1 : (sa > sb ? 1 : 0);
}

static int cmp_static_sort(const void *a, const void *b) {
    const ShStatic *sa = (const ShStatic *)a, *sb = (const ShStatic *)b;
    if (sa->sort_key != sb->sort_key) return sa->sort_key < sb->sort_key ? -1 : 1;
    if (sa->mesh != sb->mesh) return sa->mesh < sb->mesh ? -1 : 1;
    if (sa->submesh != sb->submesh) return sa->submesh < sb->submesh ? -1 : 1;
    if (sa->lod != sb->lod) return sa->lod < sb->lod ? -1 : 1;
    return (sa->bias < sb->bias) ? -1 : (sa->bias > sb->bias ? 1 : 0);
}

static u32 static_sort_key(const GfxMeshObj *m, u32 submesh, u8 bucket, OskGpuMesh mesh) {
    const GfxSubDraw *sd = &m->subs[submesh];
    const u32 ord = bucket == 3u ? 0u : (bucket == 0u ? 1u : 2u); /* land -> opaque -> alpha-test (TBDR HSR) */
    const u32 nm = m->layout == GFX_VL_STATIC_NM ? 1u : 0u;
    const u32 cull = ((sd->state & GFX_ST_TWO_SIDED) || bucket == 3u) ? 1u : 0u;
    const u32 mat = bucket == 1u ? (sd->diffuse & 0x3FFFu) : (((u32)((uintptr_t)sd->mat_ub >> 6)) & 0x3FFFu);
    return (ord << 30) | (nm << 29) | (cull << 28) | (mat << 14) | (mesh & 0x3FFFu);
}

/* Half pairs (G << 16 | R): no caster, in the moment maps (depth 1: x = 0.5, x^2 = 0.25) and in the blurred one (b = 1, k = 0:
 * the sun reaches every depth). */
#define SH_CLEAR_MOMENTS 0x34003800u
#define SH_CLEAR_LIT     0x00003C00u

enum { SH_IDLE = 0, SH_RAW, SH_LIT, SH_MOVERS, SH_READY }; /* stages of the next box */

static struct {
    int ready;
    int own_quality;       /* shadow_quality.txt's, whatever the mode; -1 = no file */
    u32 quality;           /* 0 = off, 1 = low, 2 = med, 3 = high (movers as often as they can be),
                            * 4 = live (movers drawn and blurred every frame; for 30 fps) */
    u32 live;              /* quality 4: a pass of the movers in every frame (1) or in every second one (2) now; else 0 */
    OskShadowLive live_pace;
    u32 res, tile;         /* map and tile width in texels */
    f32 far;               /* where the shadows end now */
    int allow_at;          /* cast alpha-tested foliage/trees into shadow map */

    SceUID block;          /* physically contiguous memory of their own for the maps (the pools have none to spare) */
    u8 *block_base;
    GfxMem pool_mem;       /* or, without it, smaller ones from the pools */
    SceGxmRenderTarget *rt_full, *rt_tile, *rt_atlas;
    u32 *raw[2], *lit[2];  /* F16F16_GR, swizzled */
    SceGxmTexture raw_tex[2], lit_tex[2];
    SceGxmColorSurface atlas_color;
    SceGxmTexture atlas_tex;
    void *depth_mem;       /* for partial renders only: no scene loads or stores depth */
    SceGxmDepthStencilSurface depth_full, depth_tile, depth_atlas;

    GfxMem clear_mem;      /* clear triangle VB + IB + OskShMaterial + 8x8 EVSM/U8 fallbacks */
    const void *clear_vb;
    const u16 *clear_ib;
    const void *clear_mat;
    SceGxmTexture white_f16;
    SceGxmTexture white_u8;

    /* Triple-buffered 128x128 U8_RRRR dynamic macro sun-visibility map */
    GfxMem sun_mem[GFX_FRAMES_IN_FLIGHT];
    SceGxmTexture sun_tex[GFX_FRAMES_IN_FLIGHT];
    u32 sun_w, sun_h;
    f32 sun_ox, sun_oy, sun_span, sun_strength;
    u32 sun_gen;
    u32 sun_slot_gen[GFX_FRAMES_IN_FLIGHT];
    u8 sun_cpu[SH_SUNMAP_MAX * SH_SUNMAP_MAX];
    int sun_valid;

    /* Shadow caster & blur programs */
    int prog_op[2];        /* [0] STATIC, [1] STATIC_NM */
    int prog_op_inst[2];   /* instanced static opaque casters (48 B/instance) */
    int prog_at[2];        /* [0] STATIC, [1] STATIC_NM */
    int prog_at_inst[2];   /* instanced static alpha-tested casters (48 B/instance) */
    int prog_land;         /* TERRAIN */
    int prog_skin;         /* SKINNED (64 bones) */
    int prog_skin_b1;      /* SKINNED 1-bone rigid (48 B) */
    int prog_skin_b4w2;    /* SKINNED <=4 bones, <=2 weights (192 B) */
    int prog_skin_b4;      /* SKINNED <=4 bones (192 B) */
    int prog_skin_b24;     /* SKINNED <=24 bones (1152 B) */
    int prog_blur;         /* shadow_blur_v + shadow_blur_f */
    int prog_copy;         /* shadow_copy_v + shadow_copy_f */

    /* The boxes */
    ShBox box[2];
    u32 cur;               /* the live one */
    int active;            /* box[cur] is fit to be read */
    int stage;             /* of box[cur ^ 1] */
    u32 next_tile;         /* its raw or lit tiles so far */
    u32 st_n;              /* s_static[] */
    u32 st_hash;           /* of the casters in the newer box */
    u32 st_frame;          /* frame it was begun */
    u32 lit_frame;         /* frame of its last blur */

    /* Movers */
    u32 mv_tiles[2];       /* tiles of a box's lit map with movers in them */
    u8 mv_age[SH_TILES];   /* updates a tile has waited for */
    u32 mv_box;            /* the box the atlas was drawn for */
    u32 mv_n;              /* slots waiting for their blur */
    u32 mv_blur_i;         /* next slot in [0..mv_n) to blur (paced to SH_LIT_A_FRAME per frame) */
    u8 mv_slot[SH_SLOTS];  /* their tiles */
    u32 mv_drawn;          /* quality 4: tiles of the pass before this one, if it was in the frame before */
    int mv_more;           /* quality 4: some that go first are in neither of the two: the next frame has a pass as well */
    u32 mv_clear;          /* tiles whose movers have left: blurred again from the raw map */
    int mv_behind;         /* more tiles than slots last time */

    /* Pending inputs for gfx_shadow_render() (set before osk_gfx_begin_frame) */
    const OskFrameView *in_view;
    const OskDrawList *in_list;

    int has_hold_sun;
    u32 last_render_frame;
    f32 hold_sun[3];            /* the sun direction of the newest layer (SH_SUN_STEP) */
    f32 last_cam[3];            /* the camera of the frame before (its speed) */
    f32 view_cam[3], view_fwd[3]; /* this frame's camera (gfx_shadow_sphere_in_box) */
    volatile int want_casters_now;
    f32 strength;
} S;

/* Game-thread view of the caster cadence (osk_gfx_shadow_wants_casters runs while the render thread is inside
 * gfx_shadow_render under T-RT): one 64-bit word, published with release after every change.
 *   bits  0..31: last_render_frame
 *   bits 32..35: mv_mode (SH_PUB_*)
 *   bits 36..43: mv_gap
 *   bit  44    : want_static (need static casters on the next frame for initial build / recenter / hash check) */
enum { SH_PUB_NEVER = 0, SH_PUB_ALWAYS = 1, SH_PUB_CADENCE = 2 };
static atomic_ullong s_pub;

/* Live ones step back while frames really are late (Ustengrav's marsh: 26 of 60), to every second frame. At the pace of quality 2,
 * two tiles every 4 to 6 frames, somebody's shadow among a few others comes to 3 or 4 pictures a second at 30 fps. */
static void live_or_not(void) {
    const u32 was = S.live;
    if (S.quality < 4u) S.live = S.live_pace.live = 0;
    else S.live = osk_shadow_live(&S.live_pace, g_gfx_extra.flip_late_us, 16683 * (s32)(g_gfx.cfg.vblank_interval ? g_gfx.cfg.vblank_interval : 1u));
    if (S.live != was) GFX_LOGI("shadow: people's in every frame: %s", !S.live ? "no" : S.live == 1u ? "yes" : "every second");
}

static void shadow_publish(void) {
    u32 mv_mode = SH_PUB_NEVER, mv_gap = 0u, want_st = 0u;
    if (S.ready && S.rt_full && S.quality != 0u) {
        if (S.want_casters_now || !S.active) {
            mv_mode = SH_PUB_ALWAYS;
            want_st = 1u;
        } else {
            if (S.stage == SH_IDLE && (g_gfx.frame - S.st_frame) + 2u >= SH_ST_MIN_GAP) want_st = 1u;
            if (S.quality >= 4u) {
                mv_mode = SH_PUB_ALWAYS;
            } else if (S.mv_n || S.mv_clear) {
                mv_mode = SH_PUB_NEVER;
            } else if (S.stage == SH_MOVERS) {
                mv_mode = SH_PUB_ALWAYS;
            } else {
                mv_gap = S.quality >= 3u ? 2u : (S.mv_behind ? 4u : 6u);
                mv_mode = SH_PUB_CADENCE;
            }
        }
    }
    const unsigned long long hi = (unsigned long long)(mv_mode | (mv_gap << 4) | (want_st << 12));
    atomic_store_explicit(&s_pub, (hi << 32) | S.last_render_frame, memory_order_release);
}

static int read_quality_toggle(void) {
    const char *env = getenv("OSK_SHADOW_QUALITY");
    if (env && env[0]) {
        u32 q = (u32)strtoul(env, NULL, 10);
        return q > 4u ? 4 : (int)q;
    }
    SceUID fd = sceIoOpen("ux0:data/opensk/shadow_quality.txt", SCE_O_RDONLY, 0);
    if (fd >= 0) {
        char buf[16] = {0};
        sceIoRead(fd, buf, sizeof buf - 1);
        sceIoClose(fd);
        u32 q = (u32)strtoul(buf, NULL, 10);
        return q > 4u ? 4 : (int)q;
    }
    return -1;
}

/* Medium+ (1024x1024 + foliage + crisp 2.0u LOD + 15 Hz movers, locked 60 FPS), or live where a frame has the time of two. */
static u32 mode_quality(int live) { return S.own_quality >= 0 ? (u32)S.own_quality : live ? 4u : 2u; }

static void apply_quality_params(u32 q) {
    S.quality = q > 4u ? 4u : q;
    S.res = S.quality == 0u ? 0u : S.quality == 1u ? 512u : 1024u;
    S.allow_at = S.quality >= 2u;
}

static u32 slot_size(void) { return S.tile + 2u * SH_PAD; }
static u32 atlas_size(void) { return slot_size() * SH_ATLAS_N; }
static u32 map_bytes(void) { return S.res * S.res * 4u; }

static void free_maps(void) {
    SceGxmRenderTarget **rt[3] = {&S.rt_full, &S.rt_tile, &S.rt_atlas};
    for (u32 i = 0; i < 3; i++)
        if (*rt[i]) {
            sceGxmDestroyRenderTarget(*rt[i]);
            *rt[i] = NULL;
        }
    if (S.block >= 0) {
        if (S.block_base) sceGxmUnmapMemory(S.block_base);
        sceKernelFreeMemBlock(S.block);
    }
    S.block = -1;
    S.block_base = NULL;
    if (S.pool_mem.ptr) gfx_mem_free_now(&S.pool_mem);
    memset(&S.pool_mem, 0, sizeof S.pool_mem);
}

/* The maps' memory: a block of physically contiguous main memory, which nothing else here uses, else the pools. */
static u8 *alloc_maps(u32 bytes) {
    const u32 size = OSK_ALIGN_UP(bytes, 1024u * 1024u);
    S.block = sceKernelAllocMemBlock("osk_shadow", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, size, NULL);
    if (S.block >= 0) {
        void *base = NULL;
        if (sceKernelGetMemBlockBase(S.block, &base) >= 0 && base &&
            sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE) >= 0)
            return S.block_base = (u8 *)base;
        sceKernelFreeMemBlock(S.block);
        S.block = -1;
    }
    GFX_LOGI("shadow: no block of %u KB of its own", (unsigned)(size >> 10));
    if (S.res > 512u) return NULL;
    return gfx_mem_alloc(bytes, 1024, GFX_POOL_CDRAM, &S.pool_mem) == 0 ||
           gfx_mem_alloc(bytes, 1024, GFX_POOL_MAIN, &S.pool_mem) == 0 ? (u8 *)S.pool_mem.ptr : NULL;
}

static SceGxmRenderTarget *make_rt(u32 size, u32 scenes) {
    SceGxmRenderTarget *rt = NULL;
    SceGxmRenderTargetParams rp;
    memset(&rp, 0, sizeof rp);
    rp.width = rp.height = (u16)size;
    rp.scenesPerFrame = (u16)scenes;
    rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rp.driverMemBlock = -1;
    return sceGxmCreateRenderTarget(&rp, &rt) < 0 ? NULL : rt;
}

static void sampler_linear_clamp(SceGxmTexture *t) {
    sceGxmTextureSetMinFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
}

static int surface(SceGxmColorSurface *s, SceGxmColorSurfaceType type, u32 size, void *mem) {
    return sceGxmColorSurfaceInit(s, SCE_GXM_COLOR_FORMAT_F16F16_GR, type, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                  SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, size, size, size, mem) == 0;
}

/* Nothing drawn so far is valid any more. The next gfx_shadow_render sees !active and makes a whole map. */
static void forget_maps(void) {
    S.cur = 0;
    S.active = 0;
    S.stage = SH_IDLE;
    S.mv_n = S.mv_blur_i = S.mv_clear = 0;
    S.mv_tiles[0] = S.mv_tiles[1] = 0;
    S.has_hold_sun = 0;
}

static void setup_rt(void) {
    free_maps();
    forget_maps();
    for (; S.res; S.res = S.res > 512u ? 512u : 0u) {
        S.tile = S.res / SH_GRID;
        const u32 an = atlas_size(), abytes = OSK_ALIGN_UP(an * an * 4u, 4096u);
        u8 *p = alloc_maps(map_bytes() * 5u + abytes);
        if (!p) continue;
        int ok = 1;
        for (u32 b = 0; b < 2; b++, p += 2u * map_bytes()) {
            S.raw[b] = (u32 *)p;
            S.lit[b] = (u32 *)(p + map_bytes());
            for (u32 i = 0; i < S.res * S.res; i++) S.raw[b][i] = SH_CLEAR_MOMENTS, S.lit[b][i] = SH_CLEAR_LIT;
            ok = ok && sceGxmTextureInitSwizzled(&S.raw_tex[b], S.raw[b], SCE_GXM_TEXTURE_FORMAT_F16F16_00GR, S.res, S.res, 1) == 0 &&
                 sceGxmTextureInitSwizzled(&S.lit_tex[b], S.lit[b], SCE_GXM_TEXTURE_FORMAT_F16F16_00GR, S.res, S.res, 1) == 0;
            sampler_linear_clamp(&S.raw_tex[b]);
            sampler_linear_clamp(&S.lit_tex[b]);
        }
        S.depth_mem = p;
        p += map_bytes();
        ok = ok && surface(&S.atlas_color, SCE_GXM_COLOR_SURFACE_TILED, an, p) &&
             sceGxmTextureInitTiled(&S.atlas_tex, p, SCE_GXM_TEXTURE_FORMAT_F16F16_00GR, an, an, 1) == 0;
        sampler_linear_clamp(&S.atlas_tex);
        struct { SceGxmDepthStencilSurface *s; u32 w; } ds[3] = {{&S.depth_full, S.res}, {&S.depth_tile, S.tile}, {&S.depth_atlas, an}};
        for (u32 i = 0; i < 3; i++) {
            sceGxmDepthStencilSurfaceInit(ds[i].s, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,
                                          OSK_ALIGN_UP(ds[i].w, SCE_GXM_TILE_SIZEX), S.depth_mem, NULL);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(ds[i].s, 1.0f);
            sceGxmDepthStencilSurfaceSetBackgroundStencil(ds[i].s, 0);
            sceGxmDepthStencilSurfaceSetForceLoadMode(ds[i].s, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(ds[i].s, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
        }
        S.rt_full = ok ? make_rt(S.res, 2) : NULL;
        S.rt_tile = ok ? make_rt(S.tile, 8) : NULL;
        S.rt_atlas = ok ? make_rt(an, 2) : NULL;
        if (S.rt_full && S.rt_tile && S.rt_atlas) return;
        GFX_LOGE("shadow: no maps at %u", (unsigned)S.res);
        free_maps();
    }
}

int gfx_shadow_init(void) {
    memset(&S, 0, sizeof S);
    S.block = -1;
    S.prog_op[0] = S.prog_op[1] = S.prog_op_inst[0] = S.prog_op_inst[1] = -1;
    S.prog_at[0] = S.prog_at[1] = S.prog_at_inst[0] = S.prog_at_inst[1] = -1;
    S.prog_skin = S.prog_blur = S.prog_copy = S.prog_land = -1;
    S.prog_skin_b1 = S.prog_skin_b4w2 = S.prog_skin_b4 = S.prog_skin_b24 = -1;

    S.own_quality = read_quality_toggle();
    apply_quality_params(mode_quality(0));

    /* Small shared GPU block for clear triangle VB (60B), IB (6B), OskShMaterial (128B), EVSM & U8 fallbacks */
    if (gfx_mem_alloc(1024, 64, GFX_POOL_MAIN, &S.clear_mem) < 0) {
        GFX_LOGE("shadow: failed to allocate clear/fallback memory");
        return -1;
    }
    u8 *base = (u8 *)S.clear_mem.ptr;
    memset(base, 0, 1024);

    /* Clear triangle in OSK_VF_STATIC (20 B stride): pos s16x3 at 0, normal s8x3 at 8 */
    static const s16 k_clear_pos[3][3] = {{-1, -1, 1}, {3, -1, 1}, {-1, 3, 1}};
    for (int i = 0; i < 3; i++) {
        s16 *vp = (s16 *)(base + (u32)i * 20u);
        vp[0] = k_clear_pos[i][0];
        vp[1] = k_clear_pos[i][1];
        vp[2] = k_clear_pos[i][2];
    }
    S.clear_vb = base;

    u16 *ci = (u16 *)(base + 64);
    ci[0] = 0; ci[1] = 1; ci[2] = 2;
    S.clear_ib = ci;

    OskShMaterial *cm = (OskShMaterial *)(base + 128);
    cm->v[OSK_M_POS_SCALE][0] = 1.0f;
    cm->v[OSK_M_POS_SCALE][1] = 1.0f;
    cm->v[OSK_M_POS_SCALE][2] = 1.0f;
    cm->v[OSK_M_POS_BIAS][3]  = 1.0f;
    S.clear_mat = cm;

    u32 *wf16 = (u32 *)(base + 256);
    for (int i = 0; i < 64; i++) wf16[i] = SH_CLEAR_LIT;
    sceGxmTextureInitLinear(&S.white_f16, wf16, SCE_GXM_TEXTURE_FORMAT_F16F16_00GR, 8, 8, 1);
    sceGxmTextureSetMinFilter(&S.white_f16, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&S.white_f16, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(&S.white_f16, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&S.white_f16, SCE_GXM_TEXTURE_ADDR_CLAMP);

    u8 *wu8 = base + 512;
    memset(wu8, 255, 64);
    sceGxmTextureInitLinear(&S.white_u8, wu8, SCE_GXM_TEXTURE_FORMAT_U8_RRRR, 8, 8, 1);
    sceGxmTextureSetMinFilter(&S.white_u8, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&S.white_u8, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(&S.white_u8, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&S.white_u8, SCE_GXM_TEXTURE_ADDR_CLAMP);

    /* Triple-buffered 128x128 U8_RRRR macro sun-visibility map in CDRAM (16 KB x 3 = 48 KB) */
    const u32 sm_bytes = SH_SUNMAP_MAX * SH_SUNMAP_MAX;
    for (u32 i = 0; i < GFX_FRAMES_IN_FLIGHT; i++) {
        if (gfx_mem_alloc(sm_bytes, 64, GFX_POOL_CDRAM, &S.sun_mem[i]) == 0 ||
            gfx_mem_alloc(sm_bytes, 64, GFX_POOL_MAIN, &S.sun_mem[i]) == 0) {
            memset(S.sun_mem[i].ptr, 255, sm_bytes);
            sceGxmTextureInitLinear(&S.sun_tex[i], S.sun_mem[i].ptr, SCE_GXM_TEXTURE_FORMAT_U8_RRRR,
                                    SH_SUNMAP_MAX, SH_SUNMAP_MAX, 1);
            sceGxmTextureSetMinFilter(&S.sun_tex[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetMagFilter(&S.sun_tex[i], SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetUAddrMode(&S.sun_tex[i], SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmTextureSetVAddrMode(&S.sun_tex[i], SCE_GXM_TEXTURE_ADDR_CLAMP);
        }
    }
    memset(S.sun_cpu, 255, sizeof S.sun_cpu);

    /* Prewarm shadow caster & separable blur programs */
    S.prog_op[0] = gfx_program_get("shadow_v", "shadow_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);
    S.prog_op[1] = gfx_program_get("shadow_v", "shadow_f", GFX_VL_STATIC_NM, GFX_BLEND_SHADOW_F16);
    S.prog_op_inst[0] = gfx_program_get("shadow_inst_v", "shadow_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);
    S.prog_op_inst[1] = gfx_program_get("shadow_inst_v", "shadow_f", GFX_VL_STATIC_NM, GFX_BLEND_SHADOW_F16);
    S.prog_at[0] = gfx_program_get("shadow_at_v", "shadow_at_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);
    S.prog_at[1] = gfx_program_get("shadow_at_v", "shadow_at_f", GFX_VL_STATIC_NM, GFX_BLEND_SHADOW_F16);
    S.prog_at_inst[0] = gfx_program_get("shadow_at_inst_v", "shadow_at_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);
    S.prog_at_inst[1] = gfx_program_get("shadow_at_inst_v", "shadow_at_f", GFX_VL_STATIC_NM, GFX_BLEND_SHADOW_F16);
    S.prog_land  = gfx_program_get("shadow_v", "shadow_f", GFX_VL_TERRAIN, GFX_BLEND_SHADOW_F16);
    S.prog_skin      = gfx_program_get("shadow_skin_v", "shadow_f", GFX_VL_SKINNED, GFX_BLEND_SHADOW_F16);
    S.prog_skin_b1   = gfx_program_get("shadow_skin_b1_v", "shadow_f", GFX_VL_SKINNED, GFX_BLEND_SHADOW_F16);
    S.prog_skin_b4w2 = gfx_program_get("shadow_skin_b4w2_v", "shadow_f", GFX_VL_SKINNED, GFX_BLEND_SHADOW_F16);
    S.prog_skin_b4   = gfx_program_get("shadow_skin_b4_v", "shadow_f", GFX_VL_SKINNED, GFX_BLEND_SHADOW_F16);
    S.prog_skin_b24  = gfx_program_get("shadow_skin_b24_v", "shadow_f", GFX_VL_SKINNED, GFX_BLEND_SHADOW_F16);
    S.prog_blur  = gfx_program_get("shadow_blur_v", "shadow_blur_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);
    S.prog_copy  = gfx_program_get("shadow_copy_v", "shadow_copy_f", GFX_VL_STATIC, GFX_BLEND_SHADOW_F16);

    setup_rt();
    S.ready = 1;
    shadow_publish();
    GFX_LOGI("shadow: init OK (quality %u, %ux%u F16F16_GR in %s, at=%d, macro sunmap 128x128)",
             (unsigned)S.quality, (unsigned)S.res, (unsigned)S.res, S.block_base ? "its own block" : "the pools",
             S.allow_at);
    return 0;
}

void gfx_shadow_shutdown(void) {
    if (!S.ready) return;
    /* the GPU is idle here (gfx shutdown finishes it first): free the maps and the clear / sun blocks now */
    free_maps();
    gfx_mem_free_now(&S.clear_mem);
    for (u32 b = 0; b < GFX_FRAMES_IN_FLIGHT; b++) gfx_mem_free_now(&S.sun_mem[b]);
    memset(&S, 0, sizeof S);
    shadow_publish();
}

void osk_gfx_set_shadow_quality(u32 quality) {
    if (!S.ready) return;
    if (quality > 4u) quality = 4u;
    if (quality == S.quality) return;
    osk_gfx_rt_sync();
    sceGxmFinish(g_gfx.ctx);
    const u32 res = S.res;
    apply_quality_params(quality);
    if (S.res == res && S.rt_full) forget_maps(); /* the same maps: their memory is not given back and asked for again */
    else setup_rt();
    shadow_publish();
    GFX_LOGI("shadow: quality %u", (unsigned)S.quality);
}

void osk_gfx_set_shadows(int on, int live) { osk_gfx_set_shadow_quality(on ? mode_quality(live) : 0u); }

void osk_gfx_set_sunmap(const u8 *pixels, u32 w, u32 h, f32 ox, f32 oy, f32 span, f32 strength, u32 gen) {
    if (!S.ready || !pixels || w != SH_SUNMAP_MAX || h != SH_SUNMAP_MAX || span < 1.0f) {
        S.sun_valid = 0;
        S.sun_strength = 0.0f;
        return;
    }
    if (gen != S.sun_gen || !S.sun_valid) {
        memcpy(S.sun_cpu, pixels, SH_SUNMAP_MAX * SH_SUNMAP_MAX);
        S.sun_gen = gen;
    }
    S.sun_w = w;
    S.sun_h = h;
    S.sun_ox = ox;
    S.sun_oy = oy;
    S.sun_span = span;
    S.sun_strength = strength;
    S.sun_valid = (strength > 0.001f);
}

void gfx_shadow_set_inputs(const OskFrameView *view, const OskDrawList *list) {
    S.in_view = view;
    S.in_list = list;
    gfx_glow_set(view, list);
}

void osk_gfx_shadow_prepare(const OskFrameView *view, const OskDrawList *list) {
    gfx_shadow_set_inputs(view, list);
}

static void cross3(const f32 a[3], const f32 b[3], f32 o[3]) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

static void norm3(f32 v[3]) {
    f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-6f) { f32 inv = 1.0f / l; v[0] *= inv; v[1] *= inv; v[2] *= inv; }
}

static f32 dot3(const f32 a[3], const f32 b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Compose 3x4 light NDC matrix with 3x4 CRW model matrix -> 3x4 result */
static void mul34_34(const f32 A[3][4], const f32 B[12], f32 out[12]) {
    for (int r = 0; r < 3; r++) {
        const f32 a0 = A[r][0], a1 = A[r][1], a2 = A[r][2], a3 = A[r][3];
        out[r * 4 + 0] = a0 * B[0] + a1 * B[4] + a2 * B[8];
        out[r * 4 + 1] = a0 * B[1] + a1 * B[5] + a2 * B[9];
        out[r * 4 + 2] = a0 * B[2] + a1 * B[6] + a2 * B[10];
        out[r * 4 + 3] = a0 * B[3] + a1 * B[7] + a2 * B[11] + a3;
    }
}

static void make_box(ShBox *B, const OskFrameView *v, int force_sun) {
    /* The sun of the last layer unless it has moved (SH_SUN_STEP): a still sun keeps the light-space basis (R, U, L) and the
     * world texel grid bit for bit, so a rebuild for the camera alone moves no shadow. */
    f32 L[3] = {v->sun_dir[0], v->sun_dir[1], v->sun_dir[2]};
    norm3(L);
    if (!S.has_hold_sun || force_sun || osk_shadow_sun_moved(L, S.hold_sun)) {
        memcpy(S.hold_sun, L, 12);
        S.has_hold_sun = 1;
    } else {
        memcpy(L, S.hold_sun, 12);
    }
    f32 up0[3] = {0.0f, 0.0f, 1.0f};
    if (fabsf(L[2]) > 0.98f) { up0[0] = 0.0f; up0[1] = 1.0f; up0[2] = 0.0f; }
    f32 R[3], U[3];
    cross3(up0, L, R);
    norm3(R);
    cross3(L, R, U);
    norm3(U);

    const f32 rad = B->radius = osk_shadow_radius(v);
    f32 want[3];
    osk_shadow_center(v, want);
    /* The centre on whole texels of the map: still things fall on the same ones in every box. In double: at Helgen the
     * dot products are ~9e4, where a float's step (0.008) would put each box's grid a little off the last one's, and the
     * centre minus the camera would cancel ~1e5 in float. */
    const f32 inner_res = (f32)(S.res - 2u * SH_RING);
    const double texel = (2.0 * (double)rad) / (double)inner_res;
    double Rd[3], Ud[3], Ld[3], wd[3];
    for (int a = 0; a < 3; a++) Rd[a] = R[a], Ud[a] = U[a], Ld[a] = L[a], wd[a] = want[a];
    const double cx = floor((Rd[0] * wd[0] + Rd[1] * wd[1] + Rd[2] * wd[2]) / texel + 0.5) * texel;
    const double cy = floor((Ud[0] * wd[0] + Ud[1] * wd[1] + Ud[2] * wd[2]) / texel + 0.5) * texel;
    const double cz = floor((Ld[0] * wd[0] + Ld[1] * wd[1] + Ld[2] * wd[2]) / 8.0 + 0.5) * 8.0;
    double c[3];
    for (int a = 0; a < 3; a++) {
        const double ctr = Rd[a] * cx + Ud[a] * cy + Ld[a] * cz;
        B->center[a] = (f32)ctr;
        c[a] = ctr - (double)v->cam_pos[a];
    }

    const f32 inv_r = 1.0f / rad, inv_z = 1.0f / (SH_Z_MAX - SH_Z_MIN);
    /* u = 0.5 * scale * ndc_x + 0.5, v = -0.5 * scale * ndc_y + 0.5: SH_RING clear texels stay around the box */
    const f32 uv = 0.5f * inner_res / (f32)S.res;
    for (int a = 0; a < 3; a++) {
        B->ndc[0][a] = R[a] * inv_r;
        B->ndc[1][a] = U[a] * inv_r;
        B->ndc[2][a] = -L[a] * inv_z;
    }
    B->ndc[0][3] = (f32)(-(Rd[0] * c[0] + Rd[1] * c[1] + Rd[2] * c[2]) / (double)rad);
    B->ndc[1][3] = (f32)(-(Ud[0] * c[0] + Ud[1] * c[1] + Ud[2] * c[2]) / (double)rad);
    B->ndc[2][3] = (f32)(((Ld[0] * c[0] + Ld[1] * c[1] + Ld[2] * c[2]) - (double)SH_Z_MIN) / (double)(SH_Z_MAX - SH_Z_MIN));
    for (int i = 0; i < 4; i++) {
        B->tex[0][i] = uv * B->ndc[0][i];
        B->tex[1][i] = -uv * B->ndc[1][i];
        B->tex[2][i] = B->ndc[2][i];
    }
    B->tex[0][3] += 0.5f;
    B->tex[1][3] += 0.5f;
    memcpy(B->cam, v->cam_pos, 12);
    memcpy(B->want, want, 12);
    memcpy(B->r, R, 12);
    memcpy(B->u, U, 12);
    memcpy(B->l, L, 12);
}

static u32 hash_u32(u32 h, u32 v) {
    h ^= v;
    h *= 0x9E3779B1u;
    return h ^ (h >> 15);
}

/* The bounds of a caster (the sphere s of its mesh, or of the part that moves) against a box: 0 = outside, or too small to
 * matter. */
static int caster_in_box(const ShBox *B, const OskDrawItem *it, const GfxMeshObj *m, const f32 *s, int skinned, f32 *radius,
                         f32 *scale, f32 *dist2) {
    const f32 *W = it->world ? it->world : k_id34;
    f32 sx = sqrtf(W[0] * W[0] + W[4] * W[4] + W[8] * W[8]);
    if (!(sx > 0.01f)) sx = 1.0f;
    f32 r = m->sphere[3] * sx;
    if (skinned) {
        if (r < 64.0f) r = 128.0f; /* skinned actors use conservative actor radius */
    } else if (r < 42.0f) {
        return 0; /* skip tiny clutter (cups, plates, pebbles) while keeping medium props (barrels/crates/stalls) */
    }
    r = s == m->sphere ? r : s[3] * sx;
    const f32 d[3] = {W[0] * s[0] + W[1] * s[1] + W[2] * s[2] + W[3] - B->center[0],
                      W[4] * s[0] + W[5] * s[1] + W[6] * s[2] + W[7] - B->center[1],
                      W[8] * s[0] + W[9] * s[1] + W[10] * s[2] + W[11] - B->center[2]};
    if (fabsf(dot3(B->r, d)) > B->radius + r || fabsf(dot3(B->u, d)) > B->radius + r) return 0;
    const f32 lz = -dot3(B->l, d);
    if (lz > SH_Z_MAX + r || lz < SH_Z_MIN - 4500.0f) return 0;
    *radius = r;
    *scale = sx;
    *dist2 = dot3(d, d);
    return 1;
}

/* Of a thing that moves, the sphere of the part drawn: the sails turn, and the mill they belong to is much larger. */
static const f32 *moving_sphere(const GfxMeshObj *m, const OskDrawItem *it) {
    const f32 *s = m->subs[it->submesh].sphere;
    return m->layout != GFX_VL_SKINNED && s[3] > 0.0f ? s : m->sphere;
}

/* The level of detail a still or moved thing casts with: the coarsest that stays within SH_LOD_ERR of the real surface. One
 * that strays farther pokes out of the mesh it stands for, or out of the land, and shades it. */
static u32 caster_lod(const GfxMeshObj *m, f32 scale) {
    u32 lv = m->lod_ranges ? m->lod_levels : 0u;
    while (lv && !(m->lod_err[lv - 1u] * scale <= SH_LOD_ERR)) lv--;
    return lv;
}

static f32 mat_scale(const f32 *W) { return sqrtf(W[0] * W[0] + W[4] * W[4] + W[8] * W[8]); }

/* What a skinned piece draws into the map: at a reduced level the first of several alike draws all of them (osk/actorlod.h). */
static u32 skin_indices(const GfxMeshObj *m, u32 si, f32 scale, f32 dist) {
    const u32 lv = osk_shadow_skin_lod(m->lod_err, m->lod_ranges ? m->lod_levels : 0u, scale, dist, SH_LOD_ERR);
    return lv ? m->lod_ranges[(lv - 1u) * m->sub_count + si].index_count : m->subs[si].index_count;
}

/* Whether a thing that is not skinned casts, and in which bucket. */
static int static_bucket(const OskDrawItem *it, const GfxMeshObj *m, f32 scale) {
    const GfxSubDraw *sd = &m->subs[it->submesh];
    const f32 mh = (m->bmax[2] - m->bmin[2]) * scale;
    const u32 lv = caster_lod(m, scale);
    if (lv && m->lod_ranges[(lv - 1u) * m->sub_count + it->submesh].index_count < 3u) return -1;
    if (it->pass == OSK_PASS_ALPHA_TEST && !(sd->program_solid > 0)) /* tree crowns, thatch, lattices; no undergrowth */
        return S.allow_at && mh >= 104.0f && sd->index_count >= 14u ? 1 : -1;
    /* Skip flat ground/road slabs (height < 20 u) and tiny trim submeshes (< 16 indices) */
    return mh < 20.0f || sd->index_count < 16u ? -1 : 0;
}

static const GfxMeshObj *caster_mesh(const OskDrawItem *it) {
    if ((it->pass != OSK_PASS_OPAQUE && it->pass != OSK_PASS_ALPHA_TEST) || it->lod) return NULL;
    const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
    if (!m || m->synth || m->is_terrain || it->submesh >= m->sub_count) return NULL;
    return m;
}

/* A quadrant of land. It stands in the map behind everything else (SH_GROUND_DROP): the edge of a blurred shadow is right
 * only against the depth of the ground the shadow falls on. Against an empty map every shadow shrank by the blur's width and
 * thin things (lattices, branches, rails) had none. */
static const GfxMeshObj *land_mesh(const OskDrawItem *it) {
    if (it->pass != OSK_PASS_TERRAIN) return NULL;
    const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
    return m && m->layout == GFX_VL_TERRAIN && it->submesh < m->sub_count ? m : NULL;
}

static u32 static_item_hash(const OskDrawItem *it) {
    u32 h = hash_u32(it->mesh, it->submesh), w[3] = {0, 0, 0};
    if (it->world) {
        const f32 t[3] = {it->world[3], it->world[7], it->world[11]};
        memcpy(w, t, sizeof w);
    }
    return hash_u32(hash_u32(hash_u32(h, w[0]), w[1]), w[2]);
}

/* What stands in the box now, as one number whatever the order. */
static u32 static_set_hash(const ShBox *B, const OskDrawItem *items, u32 n) {
    u32 sum = 0;
    for (u32 i = 0; i < n; i++) {
        const GfxMeshObj *m = caster_mesh(&items[i]);
        f32 r, sc, d2;
        if (land_mesh(&items[i])) sum += static_item_hash(&items[i]);
        if (!m || m->layout == GFX_VL_SKINNED || !caster_in_box(B, &items[i], m, m->sphere, 0, &r, &sc, &d2)) continue;
        if (static_bucket(&items[i], m, sc) >= 0) sum += static_item_hash(&items[i]);
    }
    return sum;
}

/* LightNDC * model for a caster, relative to the camera the box was made for. */
static void caster_matrix(const ShBox *B, const OskDrawItem *it, const GfxMeshObj *m, f32 out[12], f32 *bias) {
    f32 c[12];
    memcpy(c, it->world ? it->world : k_id34, sizeof c);
    if (m->has_model_bias) {
        const f32 *mb = m->model_bias;
        for (int a = 0; a < 3; a++) c[a * 4 + 3] += c[a * 4] * mb[0] + c[a * 4 + 1] * mb[1] + c[a * 4 + 2] * mb[2];
    }
    for (int a = 0; a < 3; a++) c[a * 4 + 3] -= B->cam[a];
    mul34_34(B->ndc, c, out);
    /* normal offset in object units: k_sh_bias in the world whatever the ref's scale (0 for a degenerate one) */
    const f32 sc = sqrtf(c[0] * c[0] + c[4] * c[4] + c[8] * c[8]);
    *bias = sc > 1e-4f ? k_sh_bias / sc : 0.0f;
}

/* The tiles (bit y * SH_GRID + x) an NDC rectangle reaches, with the blur's width around it. */
static u32 tiles_of(f32 x, f32 y, f32 ex, f32 ey) {
    const f32 g = 0.5f * (f32)SH_GRID, pad = 4.0f * 2.0f / (f32)S.res;
    const f32 x0 = (x - ex - pad + 1.0f) * g, x1 = (x + ex + pad + 1.0f) * g;
    const f32 y0 = (1.0f - y - ey - pad) * g, y1 = (1.0f - y + ey + pad) * g; /* rows run down the map */
    if (!(x1 > 0.0f && y1 > 0.0f && x0 < (f32)SH_GRID && y0 < (f32)SH_GRID)) return 0;
    const u32 ix0 = x0 > 0.0f ? (u32)x0 : 0u, iy0 = y0 > 0.0f ? (u32)y0 : 0u;
    const u32 ix1 = x1 < (f32)SH_GRID ? (u32)x1 : SH_GRID - 1u, iy1 = y1 < (f32)SH_GRID ? (u32)y1 : SH_GRID - 1u;
    const u32 row = ((2u << ix1) - 1u) & ~((1u << ix0) - 1u);
    u32 t = 0;
    for (u32 iy = iy0; iy <= iy1; iy++) t |= row << (iy * SH_GRID);
    return t;
}

/* The same for a thing that stands still, from the box around its mesh (a quadrant of land: its own). */
static u32 static_tiles(const GfxMeshObj *m, u32 si, int land, const f32 *lm) {
    f32 lo[3], hi[3];
    if (land) {
        const f32 *s = m->subs[si].sphere, half = OSK_CELL_SIZE * 0.25f;
        if (!(s[3] > 0.0f)) return (1u << SH_TILES) - 1u;
        const f32 hz2 = s[3] * s[3] - 2.0f * half * half, hz = hz2 > 0.0f ? sqrtf(hz2) : 0.0f;
        const f32 h[3] = {half, half, hz + 8.0f};
        for (int a = 0; a < 3; a++) lo[a] = s[a] - h[a], hi[a] = s[a] + h[a];
    } else {
        memcpy(lo, m->bmin, sizeof lo);
        memcpy(hi, m->bmax, sizeof hi);
    }
    f32 c[3], e[3], o[2], x[2];
    for (int a = 0; a < 3; a++) {
        c[a] = 0.5f * (lo[a] + hi[a]) - (m->has_model_bias ? m->model_bias[a] : 0.0f);
        e[a] = 0.5f * (hi[a] - lo[a]);
    }
    for (int r = 0; r < 2; r++) {
        o[r] = lm[r * 4] * c[0] + lm[r * 4 + 1] * c[1] + lm[r * 4 + 2] * c[2] + lm[r * 4 + 3];
        x[r] = fabsf(lm[r * 4]) * e[0] + fabsf(lm[r * 4 + 1]) * e[1] + fabsf(lm[r * 4 + 2]) * e[2];
    }
    return tiles_of(o[0], o[1], x[0], x[1]);
}

static ShCaster s_cast[SH_MAX_CASTERS];
static ShStatic s_static[SH_ST_MAX];
static u16 s_tile_idx[SH_ST_MAX * SH_TILES];
static u32 s_tile_off[SH_TILES + 1u];
static u32 s_tile_draws[SH_TILES];
static u32 s_tile_tris[SH_TILES];

static void static_build_tile_buckets(void) {
    u32 cnt[SH_TILES] = {0};
    memset(s_tile_draws, 0, sizeof s_tile_draws);
    memset(s_tile_tris, 0, sizeof s_tile_tris);
    for (u32 i = 0; i < S.st_n; i++) {
        u32 mask = s_static[i].tiles;
        if (!mask) continue;
        const GfxMeshObj *m = gfx_mesh_fast(s_static[i].mesh);
        u32 ic = 0;
        if (m && s_static[i].submesh < m->sub_count) {
            if (s_static[i].lod && m->lod_ranges)
                ic = m->lod_ranges[(s_static[i].lod - 1u) * m->sub_count + s_static[i].submesh].index_count;
            else
                ic = m->subs[s_static[i].submesh].index_count;
        }
        const u32 tr = ic / 3u;
        while (mask) {
            const u32 t = (u32)__builtin_ctz(mask);
            mask &= mask - 1u;
            cnt[t]++;
            s_tile_tris[t] += tr;
        }
    }
    u32 off = 0;
    for (u32 t = 0; t < SH_TILES; t++) {
        s_tile_off[t] = off;
        off += cnt[t];
        cnt[t] = s_tile_off[t];
    }
    s_tile_off[SH_TILES] = off;
    for (u32 i = 0; i < S.st_n; i++) {
        u32 mask = s_static[i].tiles;
        while (mask) {
            const u32 t = (u32)__builtin_ctz(mask);
            mask &= mask - 1u;
            s_tile_idx[cnt[t]++] = (u16)i;
        }
    }
    for (u32 t = 0; t < SH_TILES; t++) {
        u32 dr = 0;
        for (u32 k = s_tile_off[t], e = s_tile_off[t + 1u]; k < e; ) {
            const ShStatic *q = &s_static[s_tile_idx[k]];
            u32 r = 1u;
            if (q->bucket <= 1u) {
                while (k + r < e && r < 64u) {
                    const ShStatic *qj = &s_static[s_tile_idx[k + r]];
                    if (qj->mesh != q->mesh || qj->submesh != q->submesh || qj->bucket != q->bucket ||
                        qj->lod != q->lod || fabsf(qj->bias - q->bias) > 1e-3f) break;
                    r++;
                }
            }
            dr++;
            k += r;
        }
        s_tile_draws[t] = dr;
    }
}

/* A new box around the camera and the list of what stands in it. */
static void static_begin(const OskFrameView *view, const OskDrawItem *items, u32 n, int force_sun) {
    ShBox *B = &S.box[S.cur ^ 1u];
    make_box(B, view, force_sun);
    S.st_n = 0;
    u32 total = 0, hash = 0;
    int have_cut = 0;
    f32 score_cut = 0.0f;
    for (u32 i = 0; i < n; i++) {
        const OskDrawItem *it = &items[i];
        const GfxMeshObj *m = caster_mesh(it);
        f32 r, sc, d2;
        if (land_mesh(it) && S.st_n < SH_ST_MAX) { /* drawn first; osk_world_build_shadow_casters sent only what is near */
            const GfxMeshObj *lm = land_mesh(it);
            ShStatic *q = &s_static[S.st_n++];
            *q = (ShStatic){.mesh = it->mesh, .submesh = it->submesh, .bucket = 3};
            caster_matrix(B, it, lm, q->light_model, &q->bias);
            q->light_model[11] += SH_GROUND_DROP / (SH_Z_MAX - SH_Z_MIN);
            q->tiles = (u16)static_tiles(lm, it->submesh, 1, q->light_model);
            q->sort_key = static_sort_key(lm, it->submesh, 3u, it->mesh);
            hash += static_item_hash(it);
            continue;
        }
        if (!m || m->layout == GFX_VL_SKINNED || !caster_in_box(B, it, m, m->sphere, 0, &r, &sc, &d2)) continue;
        const int b = static_bucket(it, m, sc);
        if (b < 0) continue;
        hash += static_item_hash(it);
        /* Houses, towers, walls (height >= 96 u) before clutter; nearer and larger first. */
        const f32 mh = (m->bmax[2] - m->bmin[2]) * sc;
        const f32 score = (mh >= 96.0f ? -100000.0f : 0.0f) + sqrtf(d2) - fminf(r, 900.0f) * 0.8f - fminf(mh, 900.0f) * 1.2f;
        if (have_cut && score >= score_cut) continue;
        if (total == SH_MAX_CASTERS) { /* full: the best SH_KEEP_ON_FULL stay, later ones must beat the worst of them */
            qsort(s_cast, total, sizeof(ShCaster), cmp_caster_score);
            total = SH_KEEP_ON_FULL;
            score_cut = s_cast[total - 1u].score;
            have_cut = 1;
            if (score >= score_cut) continue;
        }
        s_cast[total++] = (ShCaster){i, score, 0.0f, (u8)b};
    }
    qsort(s_cast, total, sizeof(ShCaster), cmp_caster_score);
    u32 at = 0;
    for (u32 i = 0; i < total && S.st_n < SH_ST_MAX; i++) {
        if (s_cast[i].bucket == 1 && at++ >= SH_ST_AT_MAX) continue;
        const OskDrawItem *it = &items[s_cast[i].item_idx];
        ShStatic *q = &s_static[S.st_n++];
        q->mesh = it->mesh;
        q->submesh = it->submesh;
        q->bucket = s_cast[i].bucket;
        const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
        const f32 *W = it->world ? it->world : k_id34;
        q->lod = (u8)caster_lod(m, sqrtf(W[0] * W[0] + W[4] * W[4] + W[8] * W[8]));
        caster_matrix(B, it, m, q->light_model, &q->bias);
        q->tiles = (u16)static_tiles(m, it->submesh, 0, q->light_model);
        q->sort_key = static_sort_key(m, it->submesh, q->bucket, it->mesh);
    }
    if (S.st_n > 1u) qsort(s_static, S.st_n, sizeof(ShStatic), cmp_static_sort);
    static_build_tile_buckets();
    S.stage = SH_RAW;
    S.next_tile = 0;
    S.mv_tiles[S.cur ^ 1u] = 0;
    S.st_hash = hash;
    S.st_frame = g_gfx.frame;
}

/* ---- drawing ---------------------------------------------------------------------------------- */

typedef struct ShDraw { /* state of the open caster scene */
    int prog, cull;
    const void *mat, *fmat;
    const SceGxmTexture *tex;
    u32 draws, tris;
} ShDraw;

/* A square of the open scene's target, in texels, filled from a piece of `src` (u0, v0, size in uv; tap: the blur's taps) or
 * with clear moments. */
static void fill_square(int prog, f32 x, f32 y, f32 size, const SceGxmTexture *src, f32 u0, f32 v0, f32 uvs, f32 tap) {
    SceGxmContext *ctx = g_gfx.ctx;
    GfxProgram *p = prog >= 0 ? gfx_program(prog) : NULL;
    if (!p || !p->vp || !p->fp) return;
    const f32 h = size * 0.5f;
    sceGxmSetViewport(ctx, x + h, h, y + h, -h, 0.0f, 1.0f);
    sceGxmSetVertexProgram(ctx, p->vp);
    sceGxmSetFragmentProgram(ctx, p->fp);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    void *vb = NULL;
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) < 0 || !vb || !p->model.param) return;
    float *m = (float *)vb + p->model.offset;
    if (src) {
        m[0] = m[1] = uvs, m[2] = u0, m[3] = v0;
        if (prog == S.prog_blur) m[4] = m[5] = tap, m[6] = m[7] = 0.0f;
        sceGxmSetFragmentTexture(ctx, 0, src);
    } else {
        sceGxmSetVertexUniformBuffer(ctx, OSK_UB_MATERIAL, S.clear_mat);
        memcpy(m, k_id34, sizeof k_id34);
        gfx_uniform_write(vb, &p->shbias, &k_sh_bias, 1);
    }
    sceGxmSetVertexStream(ctx, 0, S.clear_vb);
    sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, S.clear_ib, 3);
}

/* Ready for casters: the box's viewport, with texel (x, y) of the map at the target's corner; its outer ring stays clear. */
static void caster_state(f32 x, f32 y) {
    SceGxmContext *ctx = g_gfx.ctx;
    const f32 c = S.res * 0.5f, half_in = c - (f32)SH_RING;
    sceGxmSetViewport(ctx, c - x, half_in, c - y, -half_in, 0.0f, 1.0f);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
}

static int begin_scene(SceGxmRenderTarget *rt, const SceGxmColorSurface *color, const SceGxmDepthStencilSurface *depth, unsigned flags) {
    SceGxmContext *ctx = g_gfx.ctx;
    if (sceGxmBeginScene(ctx, flags, rt, NULL, NULL, NULL, color, depth) < 0) return 0;
    sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetFrontDepthBias(ctx, 0, 0);
    sceGxmSetFrontDepthWriteEnable(ctx, depth ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    return 1;
}

/* Where a tile lies in a swizzled map (x on the odd bits), in words. */
static u32 tile_word(u32 t) {
    const u32 x = t % SH_GRID, y = t / SH_GRID;
    return ((y & 1u) | (x & 1u) << 1 | (y & 2u) << 1 | (x & 2u) << 2) * S.tile * S.tile;
}

static void mul34_palette_sh(float *dst, const f32 A[12], const float *bones, u32 nb) {
#ifdef SH_NEON
    const float32x4_t m00 = vdupq_n_f32(A[0]), m01 = vdupq_n_f32(A[1]), m02 = vdupq_n_f32(A[2]);
    const float32x4_t m10 = vdupq_n_f32(A[4]), m11 = vdupq_n_f32(A[5]), m12 = vdupq_n_f32(A[6]);
    const float32x4_t m20 = vdupq_n_f32(A[8]), m21 = vdupq_n_f32(A[9]), m22 = vdupq_n_f32(A[10]);
    const float32x4_t t0 = {0.0f, 0.0f, 0.0f, A[3]};
    const float32x4_t t1 = {0.0f, 0.0f, 0.0f, A[7]};
    const float32x4_t t2 = {0.0f, 0.0f, 0.0f, A[11]};
    for (u32 j = 0; j < nb; j++) {
        const float *B = bones + j * 12u;
        const float32x4_t b0 = vld1q_f32(B + 0);
        const float32x4_t b1 = vld1q_f32(B + 4);
        const float32x4_t b2 = vld1q_f32(B + 8);
        vst1q_f32(dst + j * 12u + 0, vmlaq_f32(vmlaq_f32(vmlaq_f32(t0, m00, b0), m01, b1), m02, b2));
        vst1q_f32(dst + j * 12u + 4, vmlaq_f32(vmlaq_f32(vmlaq_f32(t1, m10, b0), m11, b1), m12, b2));
        vst1q_f32(dst + j * 12u + 8, vmlaq_f32(vmlaq_f32(vmlaq_f32(t2, m20, b0), m21, b1), m22, b2));
    }
#else
    for (u32 j = 0; j < nb; j++) mul34_34((const f32 (*)[4])A, bones + j * 12u, dst + j * 12u);
#endif
}

/* What of a large list lies in tile t (gfx_submit.c does the same with the view): spans, 0 = nothing, -1 = draw it whole. */
static int tile_spans(const GfxMeshObj *m, u32 si, u32 lod, const f32 *lm, u32 t, OskRunSpan *out, u32 cap) {
    const OskMeshRuns *r = m->runs;
    if (!r || !(g_gfx.mesh_runs & 2u) || t >= SH_TILES || lod >= r->levels || si >= r->submeshes) return -1;
    const u32 *first = osk_mesh_runs_first(r) + lod * r->submeshes + si, n = first[1] - first[0];
    if (!n) return -1;
    const f32 g = 2.0f / (f32)SH_GRID, pad = 4.0f * 2.0f / (f32)S.res; /* as in tiles_of */
    const f32 x = (f32)(t % SH_GRID) * g - 1.0f, y = 1.0f - (f32)(t / SH_GRID) * g;
    const f32 rect[4] = {x - pad, x + g + pad, y - g - pad, y + pad};
    f32 bias[3];
    for (int a = 0; a < 3; a++) bias[a] = m->pos_bias[a] - (m->has_model_bias ? m->model_bias[a] : 0.0f);
    OskRunView v;
    osk_run_view_rect(&v, lm, rect, S.box[S.cur ^ 1u].radius, m->pos_scale, bias);
    if (n == 1u) return osk_mesh_runs_any(&v, osk_mesh_runs_run(r) + first[0], 1u) ? -1 : 0;
    const u32 ic = lod && m->lod_ranges ? m->lod_ranges[(lod - 1u) * m->sub_count + si].index_count : m->subs[si].index_count;
    return (int)osk_mesh_runs_visible(&v, osk_mesh_runs_run(r) + first[0], n, ic, out, cap);
}

static void draw_caster(ShDraw *c, const GfxMeshObj *m, u32 si, u8 bucket, u32 lod, const f32 *light_model, f32 bias, const f32 *bones,
                        const OskRunSpan *span, int spans) {
    SceGxmContext *ctx = g_gfx.ctx;
    const GfxSubDraw *d = &m->subs[si];
    if (d->program < 0 || !d->mat_ub) return;
    const u16 *ib = d->ib;
    u32 ic = d->index_count;
    if (lod && m->lod_ranges) {
        const OskMeshLodRange *lr = &m->lod_ranges[(lod - 1u) * m->sub_count + si];
        ib = m->lod_ib + lr->index_first;
        ic = lr->index_count;
    }
    if (ic < 3) return;

    const int nm = m->layout == GFX_VL_STATIC_NM;
    int pid;
    if (bucket == 2) {
        if (d->bone_count == 1u && S.prog_skin_b1 >= 0) pid = S.prog_skin_b1;
        else if (d->bone_count <= 4u && d->max_weights <= 2u && S.prog_skin_b4w2 >= 0) pid = S.prog_skin_b4w2;
        else if (d->bone_count <= 4u && S.prog_skin_b4 >= 0) pid = S.prog_skin_b4;
        else if (d->bone_count <= 24u && S.prog_skin_b24 >= 0) pid = S.prog_skin_b24;
        else pid = S.prog_skin;
    } else {
        pid = bucket == 3 ? S.prog_land : bucket == 1 ? S.prog_at[nm] : S.prog_op[nm];
    }
    GfxProgram *p = pid >= 0 ? gfx_program(pid) : NULL;
    if (!p || !p->vp || !p->fp) return;
    if (pid != c->prog) {
        sceGxmSetVertexProgram(ctx, p->vp);
        sceGxmSetFragmentProgram(ctx, p->fp);
        c->prog = pid;
    }
    const int cull = (d->state & GFX_ST_TWO_SIDED) || bucket == 3 ? 1 : 0;
    if (cull != c->cull) {
        sceGxmSetCullMode(ctx, cull ? SCE_GXM_CULL_NONE
                                    : (g_gfx.cfg.flags & OSK_GFX_F_FRONT_CW) ? SCE_GXM_CULL_CCW : SCE_GXM_CULL_CW);
        c->cull = cull;
    }
    if (d->mat_ub != c->mat) sceGxmSetVertexUniformBuffer(ctx, OSK_UB_MATERIAL, c->mat = d->mat_ub);
    if (bucket == 1) {
        if (d->mat_ub != c->fmat) sceGxmSetFragmentUniformBuffer(ctx, OSK_UB_MATERIAL, c->fmat = d->mat_ub);
        const SceGxmTexture *t = gfx_texture_get(d->diffuse);
        if (t != c->tex) sceGxmSetFragmentTexture(ctx, 0, c->tex = t);
    }

    void *vb = NULL;
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) < 0 || !vb) return;
    gfx_uniform_write(vb, &p->shbias, &bias, 1);
    if (p->model.param) {
        float *out = (float *)vb + p->model.offset;
        if (bucket == 2 && d->bone_count == 1u && bones && !p->bones.param)
            mul34_34((const f32 (*)[4])light_model, bones, out);
        else
            memcpy(out, light_model, 12u * sizeof(f32));
    }
    if (bucket == 2 && p->bones.param) {
        float *bo = (float *)vb + p->bones.offset;
        const u32 cap = p->bones_cap ? p->bones_cap : OSK_SKIN_PALETTE;
        u32 nb = d->bone_count ? d->bone_count : 1u;
        if (nb > cap) nb = cap;
        if (p->model.param && bones) {
            memcpy(bo, bones, nb * 12u * sizeof(float));
        } else if (!p->model.param && bones) {
            /* without uModel the palette carries the light matrix: LightNDC_CRW * M_crw * bone[j] */
            mul34_palette_sh(bo, light_model, bones, nb);
        } else {
            const f32 *src = p->model.param ? k_id34 : light_model;
            for (u32 j = 0; j < nb; j++) memcpy(bo + j * 12u, src, 12u * sizeof(f32));
        }
        if (cap <= 4u && nb < cap) memset(bo + nb * 12u, 0, (cap - nb) * 12u * sizeof(float)); /* inc_common: unused slots */
    }
    sceGxmSetVertexStream(ctx, 0, d->vb);
    if (spans > 0) {
        for (int i = 0; i < spans; i++) {
            sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib + span[i].first, span[i].count);
            c->tris += span[i].count / 3u;
        }
        c->draws += (u32)spans;
        return;
    }
    sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, ic);
    c->draws++;
    c->tris += ic / 3u;
}

static int draw_caster_inst(ShDraw *c, const GfxMeshObj *m, const ShStatic *q0, const u16 *idxs, u32 r) {
    SceGxmContext *ctx = g_gfx.ctx;
    const GfxSubDraw *d = &m->subs[q0->submesh];
    if (d->program < 0 || !d->mat_ub) return 0;
    const u16 *ib = d->ib;
    u32 ic = d->index_count;
    if (q0->lod && m->lod_ranges) {
        const OskMeshLodRange *lr = &m->lod_ranges[(q0->lod - 1u) * m->sub_count + q0->submesh];
        ib = m->lod_ib + lr->index_first;
        ic = lr->index_count;
    }
    if (ic < 3u) return 1;
    const int nm = m->layout == GFX_VL_STATIC_NM;
    const int pid = q0->bucket == 1u ? S.prog_at_inst[nm] : S.prog_op_inst[nm];
    GfxProgram *p = pid >= 0 ? gfx_program(pid) : NULL;
    if (!p || !p->vp || !p->fp) return 0;
    f32 *ibuf = (f32 *)gfx_frame_alloc(r * 12u * sizeof(f32), 16);
    if (!ibuf) return 0;
    for (u32 j = 0; j < r; j++) {
        const ShStatic *qj = idxs ? &s_static[idxs[j]] : &q0[j];
        memcpy(ibuf + j * 12u, qj->light_model, 12u * sizeof(f32));
    }
    if (pid != c->prog) {
        sceGxmSetVertexProgram(ctx, p->vp);
        sceGxmSetFragmentProgram(ctx, p->fp);
        c->prog = pid;
    }
    const int cull = (d->state & GFX_ST_TWO_SIDED) ? 1 : 0;
    if (cull != c->cull) {
        sceGxmSetCullMode(ctx, cull ? SCE_GXM_CULL_NONE
                                    : (g_gfx.cfg.flags & OSK_GFX_F_FRONT_CW) ? SCE_GXM_CULL_CCW : SCE_GXM_CULL_CW);
        c->cull = cull;
    }
    if (d->mat_ub != c->mat) sceGxmSetVertexUniformBuffer(ctx, OSK_UB_MATERIAL, c->mat = d->mat_ub);
    if (q0->bucket == 1u) {
        if (d->mat_ub != c->fmat) sceGxmSetFragmentUniformBuffer(ctx, OSK_UB_MATERIAL, c->fmat = d->mat_ub);
        const SceGxmTexture *t = gfx_texture_get(d->diffuse);
        if (t != c->tex) sceGxmSetFragmentTexture(ctx, 0, c->tex = t);
    }
    void *vb = NULL;
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb) < 0 || !vb) return 0;
    gfx_uniform_write(vb, &p->shbias, &q0->bias, 1);
    sceGxmSetVertexStream(ctx, 0, d->vb);
    sceGxmSetVertexStream(ctx, 1, ibuf);
    sceGxmDrawInstanced(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, ic * r, ic);
    c->draws++;
    c->tris += (ic / 3u) * r;
    return 1;
}

/* What stands still, into one tile of the next box's raw map, or (t = SH_TILES) all of it. Returns the draws. */
static u32 raw_scene(u32 t, u32 *tris_out) {
    if (tris_out) *tris_out = 0;
    const int all = t == SH_TILES;
    const u32 size = all ? S.res : S.tile;
    SceGxmColorSurface cs;
    if (!surface(&cs, SCE_GXM_COLOR_SURFACE_SWIZZLED, size, S.raw[S.cur ^ 1u] + (all ? 0u : tile_word(t))) ||
        !begin_scene(all ? S.rt_full : S.rt_tile, &cs, all ? &S.depth_full : &S.depth_tile, 0))
        return 0;
    fill_square(S.prog_op[0], 0.0f, 0.0f, (f32)size, NULL, 0, 0, 0, 0);
    caster_state(all ? 0.0f : (f32)(t % SH_GRID * S.tile), all ? 0.0f : (f32)(t / SH_GRID * S.tile));
    ShDraw d = {.prog = -1, .cull = -1};
    const u32 k0 = all ? 0u : s_tile_off[t];
    const u32 k1 = all ? S.st_n : s_tile_off[t + 1u];
    for (u32 k = k0; k < k1; ) {
        const ShStatic *q = &s_static[all ? k : s_tile_idx[k]];
        const GfxMeshObj *m = gfx_mesh_fast(q->mesh); /* gone since: the caster set has changed, the next hash shows it */
        if (!m || q->submesh >= m->sub_count) { k++; continue; }
        OskRunSpan span[16];
        const int spans = q->bucket <= 1u ? tile_spans(m, q->submesh, q->lod, q->light_model, t, span, 16u) : -1;
        if (!spans) { k++; continue; }
        if (spans < 0 && q->bucket <= 1u && k + 1u < k1) {
            u32 r = 1u;
            while (k + r < k1 && r < 64u) {
                const ShStatic *qj = &s_static[all ? (k + r) : s_tile_idx[k + r]];
                if (qj->mesh != q->mesh || qj->submesh != q->submesh || qj->bucket != q->bucket ||
                    qj->lod != q->lod || fabsf(qj->bias - q->bias) > 1e-3f) break;
                r++;
            }
            if (r >= 2u && draw_caster_inst(&d, m, q, all ? NULL : &s_tile_idx[k], r)) {
                k += r;
                continue;
            }
        }
        draw_caster(&d, m, q->submesh, q->bucket, q->lod, q->light_model, q->bias, NULL, span, spans);
        k++;
    }
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
    g_gfx_extra_building.shadow_draws += d.draws;
    g_gfx_extra_building.shadow_tris += d.tris;
    if (tris_out) *tris_out = d.tris;
    return d.draws;
}

/* One tile of a box's lit map (t = SH_TILES: all of it) blurred from its raw one, or from a slot of the atlas.
 * dep = 1 sets FRAGMENT_SET_DEPENDENCY (only on the final blur tile of a box about to be promoted). */
static void lit_scene(u32 b, u32 t, int slot, int dep) {
    const int all = t == SH_TILES;
    const u32 size = all ? S.res : S.tile;
    SceGxmColorSurface cs;
    if (!surface(&cs, SCE_GXM_COLOR_SURFACE_SWIZZLED, size, S.lit[b] + (all ? 0u : tile_word(t))) ||
        !begin_scene(all ? S.rt_full : S.rt_tile, &cs, NULL, dep ? SCE_GXM_SCENE_FRAGMENT_SET_DEPENDENCY : 0u))
        return;
    const f32 in = 1.0f / (f32)(slot >= 0 ? atlas_size() : S.res);
    const f32 x = all ? 0.0f : slot >= 0 ? (f32)((u32)slot % SH_ATLAS_N * slot_size() + SH_PAD) : (f32)(t % SH_GRID * S.tile);
    const f32 y = all ? 0.0f : slot >= 0 ? (f32)((u32)slot / SH_ATLAS_N * slot_size() + SH_PAD) : (f32)(t / SH_GRID * S.tile);
    fill_square(S.prog_blur, 0.0f, 0.0f, (f32)size, slot >= 0 ? &S.atlas_tex : &S.raw_tex[b], x * in, y * in, (f32)size * in,
                SH_BLUR_TAP * in);
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
}

/* People and moved things in box b: the tiles they touch, drawn into the atlas over what stands still there.
 * all_now = 1 on initial/jump whole-map rebuilds draws all SH_SLOTS; incremental updates pace to 2 slots at quality <= 2. */
static void mover_scene(const OskFrameView *view, u32 b, const OskDrawItem *items, u32 first, u32 count,
                        int dynamic_near, int all_now) {
    const ShBox *B = &S.box[b];
    u32 total = 0;
    for (u32 i = first; i < count && total < SH_MAX_CASTERS; i++) {
        const OskDrawItem *it = &items[i];
        const GfxMeshObj *m = caster_mesh(it);
        if (!m) continue;
        const int skinned = m->layout == GFX_VL_SKINNED;
        f32 r, sc, d2;
        if (!caster_in_box(B, it, m, moving_sphere(m, it), skinned, &r, &sc, &d2)) continue;
        const f32 *W = it->world ? it->world : k_id34;
        const f32 wx = W[3] - view->cam_pos[0], wy = W[7] - view->cam_pos[1], wz = W[11] - view->cam_pos[2];
        const f32 dcam = sqrtf(wx * wx + wy * wy + wz * wz);
        if (skinned) {
            /* Near actors cast with every visible part (head, hair, hands, helmets: a 450-index floor dropped the
             * FaceGen head and drew headless shadows); farther ones keep only the major torso/armour/horse
             * submeshes so actors never steal shadow slots from each other. Eyes never cast. */
            const GfxSubDraw *sd = &m->subs[it->submesh];
            const int large = r > 180.0f; /* dragon/giant/mammoth */
            if (sd->xtex == GFX_XTEX_EYE) continue;
            const u32 need = dcam < 640.0f ? 72u : 450u;
            if (!large && (dcam > S.far || (sd->index_count < need && skin_indices(m, it->submesh, sc, dcam) < need))) continue;
            /* small parts (head, hands, hair) rank as if 250 u farther: a nearby actor's body still wins the slot */
            s_cast[total++] = (ShCaster){i, (large ? -1000.0f : 0.0f) + dcam + (sd->index_count < 450u ? 250.0f : 0.0f), dcam, 2};
        } else {
            const int k = static_bucket(it, m, sc);
            if (k >= 0) s_cast[total++] = (ShCaster){i, dcam, dcam, (u8)k};
        }
    }
    if (total > 1u) qsort(s_cast, total, sizeof(ShCaster), cmp_caster_score);
    /* heads / hands of the nearest actors, and movers, each with slots of their own */
    const u32 skin_cap = dynamic_near ? 12u : 40u;
    u32 n = 0, skin = 0, rigid = 0, touched = 0;
    u16 tiles[SH_MAX_DYN];
    f32 rank[SH_TILES]; /* nearest mover first, sooner the longer a tile has waited */
    for (u32 t = 0; t < SH_TILES; t++) rank[t] = 1e30f;
    for (u32 i = 0; i < total && n < SH_MAX_DYN; i++) {
        if (s_cast[i].bucket == 2 ? skin++ >= skin_cap : rigid++ >= SH_MAX_DYN / 2u) continue;
        const OskDrawItem *it = &items[s_cast[i].item_idx];
        const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
        const f32 *W = it->world ? it->world : k_id34, *s = moving_sphere(m, it);
        f32 r, sc, d2, c[3];
        caster_in_box(B, it, m, s, s_cast[i].bucket == 2, &r, &sc, &d2);
        for (int a = 0; a < 3; a++) c[a] = W[a * 4] * s[0] + W[a * 4 + 1] * s[1] + W[a * 4 + 2] * s[2] + W[a * 4 + 3] - B->cam[a];
        const f32 e = r / B->radius;
        const u32 mask = tiles_of(dot3(B->ndc[0], c) + B->ndc[0][3], dot3(B->ndc[1], c) + B->ndc[1][3], e, e);
        if (!mask) continue;
        s_cast[n] = s_cast[i];
        tiles[n++] = (u16)mask;
        touched |= mask;
        for (u32 t = 0; t < SH_TILES; t++)
            if ((mask >> t & 1u) && s_cast[i].score < rank[t]) rank[t] = s_cast[i].score;
    }
    S.mv_box = b;
    S.mv_clear = S.mv_tiles[b] & ~touched;
    S.mv_n = 0;
    S.mv_blur_i = 0;
    const u32 max_slots = (all_now || S.quality >= 3u) ? SH_SLOTS : 2u;
    /* live: the player, who stands by him and a dragon go first, in turns, however long the others have waited */
    u32 first_ones = 0;
    if (S.quality >= 4u) {
        f32 nearest = 1e30f;
        for (u32 i = 0; i < n; i++) nearest = fminf(nearest, s_cast[i].dist_cam);
        for (u32 i = 0; i < n; i++)
            if (s_cast[i].score <= nearest + SH_LIVE_NEAR) first_ones |= tiles[i];
        for (u32 t = 0; t < SH_TILES; t++)
            if (first_ones >> t & 1u) rank[t] = rank[t] * 0.05f - SH_LIVE_FIRST;
    }
    while (S.mv_n < max_slots) {
        u32 best = SH_TILES;
        f32 bk = 1e29f;
        for (u32 t = 0; t < SH_TILES; t++) {
            const f32 k = rank[t] - 400.0f * (f32)S.mv_age[t];
            if (rank[t] < 1e29f && k < bk) bk = k, best = t;
        }
        if (best == SH_TILES) break;
        rank[best] = 1e30f;
        S.mv_slot[S.mv_n++] = (u8)best;
    }
    u32 drawn = 0;
    for (u32 i = 0; i < S.mv_n; i++) drawn |= 1u << S.mv_slot[i];
    S.mv_behind = (touched & ~drawn) != 0;
    S.mv_more = (first_ones & ~drawn & ~S.mv_drawn) != 0;
    S.mv_drawn = drawn;
    for (u32 t = 0; t < SH_TILES; t++)
        S.mv_age[t] = (u8)((touched & ~drawn) >> t & 1u ? (S.mv_age[t] < 200u ? S.mv_age[t] + 1u : 200u) : 0u);
    if (!S.mv_n) return;

    if (!begin_scene(S.rt_atlas, &S.atlas_color, &S.depth_atlas, 0)) {
        S.mv_n = 0;
        return;
    }
    S.mv_tiles[b] |= drawn;
    /* Hoist light matrices & LOD out of the per-tile loop (an actor spanning 2-4 tiles computes once, not 4x). */
    f32 dyn_lm[SH_MAX_DYN][12];
    f32 dyn_bias[SH_MAX_DYN];
    u8 dyn_lod[SH_MAX_DYN];
    const GfxMeshObj *dyn_mesh[SH_MAX_DYN];
    for (u32 i = 0; i < n; i++) {
        const OskDrawItem *it = &items[s_cast[i].item_idx];
        const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
        dyn_mesh[i] = m;
        caster_matrix(B, it, m, dyn_lm[i], &dyn_bias[i]);
        const f32 *W = it->world ? it->world : k_id34;
        dyn_lod[i] = (u8)(s_cast[i].bucket == 2
                              ? osk_shadow_skin_lod(m->lod_err, m->lod_ranges ? m->lod_levels : 0u, mat_scale(W), s_cast[i].dist_cam, SH_LOD_ERR)
                              : caster_lod(m, mat_scale(W)));
    }
    ShDraw d = {.prog = -1, .cull = -1};
    const u32 ss = slot_size();
    const f32 in = 1.0f / (f32)S.res;
    for (u32 k = 0; k < S.mv_n; k++) {
        const u32 t = S.mv_slot[k], sx = k % SH_ATLAS_N * ss, sy = k / SH_ATLAS_N * ss;
        const f32 x = (f32)(t % SH_GRID * S.tile) - (f32)SH_PAD, y = (f32)(t / SH_GRID * S.tile) - (f32)SH_PAD;
        sceGxmSetRegionClip(g_gfx.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, sx, sy, sx + ss - 1u, sy + ss - 1u);
        fill_square(S.prog_copy, (f32)sx, (f32)sy, (f32)ss, &S.raw_tex[b], x * in, y * in, (f32)ss * in, 0);
        caster_state(x - (f32)sx, y - (f32)sy);
        d.prog = d.cull = -1;
        d.mat = NULL;
        d.tex = NULL;
        for (u8 bk = 0; bk < 3; bk++)
            for (u32 i = 0; i < n; i++) {
                if (s_cast[i].bucket != bk || !(tiles[i] >> t & 1u)) continue;
                const OskDrawItem *it = &items[s_cast[i].item_idx];
                draw_caster(&d, dyn_mesh[i], it->submesh, bk, dyn_lod[i], dyn_lm[i], dyn_bias[i], it->bones, NULL, -1);
            }
    }
    const u32 an = atlas_size();
    sceGxmSetRegionClip(g_gfx.ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, an - 1u, an - 1u);
    sceGxmEndScene(g_gfx.ctx, NULL, NULL);
    g_gfx_extra_building.shadow_draws += d.draws;
    g_gfx_extra_building.shadow_tris += d.tris;
}

/* The movers' tiles into the lit map of the box they were drawn for, at most `limit` tiles now: SH_LIT_A_FRAME a frame
 * (all of them on an initial/jump rebuild, SH_LIVE_BLURS at quality 4) so no single frame pays a 6-scene GPU blur burst. */
static void mover_blur(u32 limit) {
    const u32 b = S.mv_box;
    u32 done = 0;
    while (S.mv_blur_i < S.mv_n && done < limit) {
        const u32 i = S.mv_blur_i++;
        done++;
        const int last_of_box = (b != S.cur) && (S.mv_blur_i >= S.mv_n) && (S.mv_clear == 0);
        lit_scene(b, S.mv_slot[i], (int)i, last_of_box);
    }
    if (S.mv_blur_i >= S.mv_n) {
        S.mv_n = S.mv_blur_i = 0;
        while (S.mv_clear && done < limit) {
            const u32 t = (u32)__builtin_ctz(S.mv_clear);
            S.mv_clear &= ~(1u << t);
            S.mv_tiles[b] &= ~(1u << t);
            done++;
            const int last_of_box = (b != S.cur) && (S.mv_clear == 0);
            lit_scene(b, t, -1, last_of_box);
        }
    }
    if (b != S.cur && S.mv_n == 0 && S.mv_clear == 0 && done > 0) S.lit_frame = g_gfx.frame;
}

/* The next box's next raw tile, or two small ones: paced by what the tiles hold, not by what was drawn: a mesh cut at a
 * tile's edge counts more draws, and a map that takes longer is one the camera can outrun (then all of it is drawn in one
 * frame). */
static void raw_step(void) {
    const u32 d0 = s_tile_draws[S.next_tile], rt = s_tile_tris[S.next_tile];
    raw_scene(S.next_tile++, NULL);
    if (S.next_tile < SH_TILES && d0 < SH_RAW_DRAWS && rt < SH_RAW_TRIS &&
        d0 + s_tile_draws[S.next_tile] <= SH_RAW_DRAWS && rt + s_tile_tris[S.next_tile] <= SH_RAW_TRIS)
        raw_scene(S.next_tile++, NULL);
    if (S.next_tile >= SH_TILES) S.stage = SH_LIT, S.next_tile = 0;
}

/* Its next lit tile. After the last one: `then`. */
static void lit_step(int then) {
    for (u32 k = 0; k < SH_LIT_A_FRAME && S.next_tile < SH_TILES; k++) {
        const u32 ti = S.next_tile++;
        lit_scene(S.cur ^ 1u, ti, -1, S.next_tile >= SH_TILES);
    }
    if (S.next_tile >= SH_TILES) S.stage = then, S.lit_frame = g_gfx.frame;
}

/* The GPU has finished the next box's map. */
static int next_box_done(void) { return (s32)(osk_gfx_completed_frame() - S.lit_frame) >= 0; }

/* The next box goes live. This frame's vertex shaders read its map (uShadowMap): while its last blur may still be running
 * they wait for it (osk_gfx_begin_frame), which holds the whole frame's vertex work until the frame before is drawn. Only a
 * jump does that; in play the box goes live once the map is done, a frame or two later (shadow_render). */
static void promote(void) {
    if (!next_box_done()) g_gfx.shadow_wait = 1;
    S.cur ^= 1u;
    S.active = 1;
    S.stage = SH_IDLE;
    S.mv_tiles[S.cur ^ 1u] = 0;
}

/* What the maps take from the pools beyond the 1.25 MB the residency budgets were measured with: it comes out of the
 * CDRAM2 headroom, not out of the textures' share (osk_gfx_suggest_budgets). */
u32 gfx_shadow_headroom_kb(void) {
    if (!S.ready || S.res == 0 || !S.pool_mem.ptr) return 0;
    const u32 kb = (map_bytes() * 5u) >> 10;
    return kb > 1280u ? kb - 1280u : 0u;
}

/* Where the shadows end: where the view wants it, inside the live box, and no farther out than `most`. */
static f32 shadow_far(const OskFrameView *v, f32 most) {
    const f32 in = S.box[S.cur].radius - OSK_SHADOW_MARGIN, want = v->shadow_radius > 1.0f ? v->shadow_far : in;
    return fminf(most, fminf(in, want));
}

static void shadow_off(void) {
    S.active = 0;
    S.stage = SH_IDLE; /* a stale map never goes live after a pause */
    S.mv_n = S.mv_blur_i = S.mv_clear = 0;
}

static void shadow_render(void) {
    /* Sync triple-buffered macro sunmap into this frame's GPU slot */
    const u32 slot = g_gfx.frame % GFX_FRAMES_IN_FLIGHT;
    if (S.sun_valid && S.sun_mem[slot].ptr && S.sun_slot_gen[slot] != S.sun_gen) {
        memcpy(S.sun_mem[slot].ptr, S.sun_cpu, SH_SUNMAP_MAX * SH_SUNMAP_MAX);
        S.sun_slot_gen[slot] = S.sun_gen;
    }

    const OskFrameView *view = S.in_view;
    const OskDrawList *list = S.in_list;
    S.in_view = NULL;
    S.in_list = NULL;

    if (!S.ready || !S.rt_full || !view || !list || S.quality == 0 || view->interior || view->world_map ||
        (g_gfx.dbg & OSK_GFX_DBG_SKIP_ALL)) {
        shadow_off();
        S.strength = 0.0f;
        return;
    }
    for (int a = 0; a < 3; a++) {
        S.view_cam[a] = view->cam_pos[a];
        S.view_fwd[a] = -view->view[8 + a];
    }

    /* Smooth dawn/dusk fade: zero shadow cost at night or horizon */
    const f32 sz = view->sun_dir[2];
    const f32 sun_lum = view->sun_color[0] + view->sun_color[1] + view->sun_color[2];
    if (sz <= 0.05f || sun_lum <= 0.02f) {
        shadow_off();
        return;
    }
    f32 str = (sz - 0.05f) * (1.0f / 0.11f);
    if (str > 1.0f) str = 1.0f;
    /* Night: the directional light is moonlight (env keeps it >= 37 degrees up) and still casts. Its shadows are
     * already faint in absolute terms, so the strength only eases toward 0.6 with the light rather than to zero;
     * near-black light (sum <= 0.02) still skips the pass. */
    if (sun_lum < 0.15f) {
        const f32 k = sun_lum * (1.0f / 0.15f);
        str *= 0.6f + 0.4f * k;
    }
    if (str <= 0.01f) {
        shadow_off();
        return;
    }
    S.strength = str;
    const u64 t0 = gfx_time_us();

    const f32 went[3] = {view->cam_pos[0] - S.last_cam[0], view->cam_pos[1] - S.last_cam[1], view->cam_pos[2] - S.last_cam[2]};
    const f32 speed = sqrtf(dot3(went, went));
    memcpy(S.last_cam, view->cam_pos, sizeof S.last_cam);
    if (S.stage == SH_READY && next_box_done()) promote();
    S.far = shadow_far(view, S.far + SH_FAR_GROW);

    /* Where the box should be and where the newer one is */
    f32 want[3], sun[3] = {view->sun_dir[0], view->sun_dir[1], view->sun_dir[2]};
    osk_shadow_center(view, want);
    norm3(sun);
    const int have_box = S.active || S.stage != SH_IDLE;
    const ShBox *N = &S.box[S.stage != SH_IDLE ? S.cur ^ 1u : S.cur];
    const f32 dx = want[0] - N->want[0], dy = want[1] - N->want[1], dz = want[2] - N->want[2];
    const f32 off2 = have_box ? dx * dx + dy * dy + dz * dz : 1e30f;
    const f32 dsun = have_box ? fabsf(sun[0] - S.hold_sun[0]) + fabsf(sun[1] - S.hold_sun[1]) + fabsf(sun[2] - S.hold_sun[2]) : 9.0f;
    const int have = list->shadow_casters != NULL && list->shadow_caster_capacity > 0;
    const int have_st = have && list->shadow_has_static;
    const u32 nst = list->shadow_static_count < list->shadow_caster_count ? list->shadow_static_count : list->shadow_caster_count;

    /* A load, a fast travel, hours waited: all now. Only a jump of the camera itself counts, not of the centre it wants: that
     * swings by up to 0.4 radius when the view turns round (and by the velocity lead), which the background rebuild below
     * follows without a whole-map stall. */
    if (!S.active || osk_shadow_cam_jumped(view->cam_pos, N->cam, N->radius) || dsun > 0.06f) {
        if (!have_st) { /* hold what there is; the lists come with the next frames */
            S.want_casters_now = 1;
            goto done;
        }
        const u32 b = S.cur ^ 1u;
        if (S.active) {
            const f32 d[3] = {view->cam_pos[0] - N->cam[0], view->cam_pos[1] - N->cam[1], view->cam_pos[2] - N->cam[2]};
            GFX_LOGI("shadow: the whole map at once (camera %.0f units from the last one's, sun %.3f)", (double)sqrtf(dot3(d, d)), (double)dsun);
        }
        static_begin(view, list->shadow_casters, nst, 1);
        raw_scene(SH_TILES, NULL);
        lit_scene(b, SH_TILES, -1, 1);
        S.lit_frame = g_gfx.frame;
        mover_scene(view, b, list->shadow_casters, nst, list->shadow_caster_count, list->shadow_dynamic_near, 1);
        mover_blur(SH_SLOTS + SH_TILES);
        promote();
        S.far = shadow_far(view, 1e9f);
        S.want_casters_now = 0;
        S.last_render_frame = g_gfx.frame;
        goto done;
    }
    live_or_not();
    const u32 live = S.live;
    if (S.stage == SH_READY && !live) goto done; /* the GPU is still on the next box's map */
    if ((S.mv_n || S.mv_clear) && !live) {
        mover_blur(SH_LIT_A_FRAME);
        if (S.stage == SH_MOVERS && S.mv_box != S.cur && !S.mv_n && !S.mv_clear) S.stage = SH_READY;
        goto done;
    }
    const u32 mv_gap = S.quality >= 3u ? 2u : (S.mv_behind ? 4u : 6u);
    int begun = 0;
    if (S.stage == SH_IDLE) {
        int rebuild = off2 > SH_RECENTER * SH_RECENTER || N->radius != osk_shadow_radius(view) || dsun > SH_SUN_STEP;
        if (rebuild && !have_st) S.want_casters_now = 1;
        if (!rebuild && have_st)
            rebuild = g_gfx.frame - S.st_frame >= SH_ST_MIN_GAP && static_set_hash(&S.box[S.cur], list->shadow_casters, nst) != S.st_hash;
        if (rebuild && have_st) {
            S.want_casters_now = 0;
            static_begin(view, list->shadow_casters, nst, dsun > SH_SUN_STEP);
            if (!live) goto done; /* split static_begin() CPU sort/bucket off raw_scene() tile 0 */
            begun = 1;
        }
    }
    if (live) {
        /* A step of the next box and the live one's movers, in every frame: the box is never late for them, nor they for it.
         * It goes live without movers of its own: this very pass draws them in the frame it does. */
        if (S.stage == SH_RAW && !begun) raw_step();
        else if (S.stage == SH_LIT) lit_step(SH_READY);
        const int fresh = S.mv_box != S.cur; /* it has just gone live, and there are none of them in it yet: all of the pass now */
        if ((S.mv_n || S.mv_clear) && !fresh) { /* drawn in the frame before: blurred in this one */
            mover_blur(SH_LIVE_BLURS);
            S.mv_n = S.mv_blur_i = S.mv_clear = 0; /* tiles left to clear are still in mv_tiles: the next pass finds them */
            if (live > 1u && !S.mv_more) {
                S.mv_drawn = 0;
                goto done;
            }
        }
        if (!have) goto done;
        if (fresh) S.mv_drawn = 0;
        mover_scene(view, S.cur, list->shadow_casters, nst, list->shadow_caster_count, list->shadow_dynamic_near, 0);
        S.last_render_frame = g_gfx.frame;
        if (live > 1u && !fresh) goto done;
        mover_blur(SH_LIVE_BLURS);
        S.mv_n = S.mv_blur_i = S.mv_clear = 0;
        if (fresh && S.mv_more) { /* a dragon is on more tiles than a pass has: half of its shadow would be gone for a frame */
            mover_scene(view, S.cur, list->shadow_casters, nst, list->shadow_caster_count, list->shadow_dynamic_near, 0);
            mover_blur(SH_LIVE_BLURS);
            S.mv_n = S.mv_blur_i = S.mv_clear = 0;
        }
        goto done;
    }
    int hurry = 0;
    if (S.stage == SH_RAW || S.stage == SH_LIT) {
        const f32 d[3] = {view->cam_pos[0] - N->cam[0], view->cam_pos[1] - N->cam[1], view->cam_pos[2] - N->cam[2]};
        const u32 steps = (S.stage == SH_RAW ? 2u * SH_TILES : SH_TILES) - S.next_tile + 6u; /* and the movers of the new map */
        hurry = osk_shadow_hurry(sqrtf(dot3(d, d)), speed, steps, mv_gap, N->radius) && g_gfx.frame - S.last_render_frame < 24u;
    }
    if (S.stage != SH_IDLE && !hurry &&
        have && (S.stage == SH_MOVERS || g_gfx.frame - S.last_render_frame >= (S.quality >= 3u ? 3u : mv_gap))) {
        /* Never starve SH_RAW/SH_LIT background rebuilds even at quality 3 (wait >=3 frames between mover passes). */
        goto movers;
    }
    if (S.stage == SH_RAW) {
        raw_step();
        goto done;
    }
    if (S.stage == SH_LIT) {
        lit_step(SH_MOVERS);
        goto done;
    }
    if (!have || S.stage != SH_IDLE || g_gfx.frame - S.last_render_frame < mv_gap) goto done;
movers:
    mover_scene(view, S.stage == SH_MOVERS ? S.cur ^ 1u : S.cur, list->shadow_casters, nst, list->shadow_caster_count,
                list->shadow_dynamic_near, 0);
    if (S.stage == SH_MOVERS && !S.mv_n && !S.mv_clear) S.stage = SH_READY;
    S.last_render_frame = g_gfx.frame;
done:
    g_gfx_extra_building.shadow_us = (u32)(gfx_time_us() - t0);
}

void gfx_shadow_render(void) {
    shadow_render();
    shadow_publish();
}

void gfx_shadow_fill_frame(OskShFrame *f, const OskFrameView *v) {
    /* Default: neutral (no near shadow, no macro shadow) */
    for (int r = 0; r < 3; r++) memset(f->v[OSK_F_SHADOW_M + r], 0, 16);
    memset(f->v[OSK_F_SHADOW_PARAMS], 0, 16);
    for (int r = 0; r < 2; r++) memset(f->v[OSK_F_SUNMAP_M + r], 0, 16);
    memset(f->v[OSK_F_SUNMAP_PARAMS], 0, 16);

    if (!S.ready || v->interior || v->world_map) return;

    const int need_near = (S.active && S.res > 0 && S.strength > 0.001f);
    const int need_macro = (S.sun_valid && S.sun_span > 1.0f && S.sun_strength > 0.001f);
    if (!need_near && !need_macro) return;

    /* Invert ViewProj_CRW (already stored in f->v[OSK_F_VIEWPROJ + 0..3], gfx_drawblock.h osk_viewproj_crw) in double */
    double inv_d[16];
    if (!osk_viewproj_inv_d(&f->v[OSK_F_VIEWPROJ], inv_d)) return;

    if (need_near) {
        /* M_shadow = box rows moved to this frame's camera * inv(ViewProj_CRW), in double (gfx_shadow_math.h) */
        const ShBox *B = &S.box[S.cur];
        osk_shadow_receiver_rows(&f->v[OSK_F_SHADOW_M], inv_d, B->tex, B->cam, v->cam_pos);
        const f32 iz = 1.0f / (SH_Z_MAX - SH_Z_MIN);
        f->v[OSK_F_SHADOW_PARAMS][1] = SH_BIAS_MIN * iz;
        f->v[OSK_F_SHADOW_PARAMS][2] = S.strength;
        f->v[OSK_F_SHADOW_PARAMS][3] = SH_BIAS_SLOPE * iz;
        f->v[OSK_F_SUNMAP_PARAMS][1] = S.far / SH_FADE;
        f->v[OSK_F_SUNMAP_PARAMS][2] = 1.0f / SH_FADE;
    }

    if (need_macro) {
        /* SunMapUV_CRW: u = (wp_crw.x + cam.x - ox) / span, v = (wp_crw.y + cam.y - oy) / span */
        const double inv_s = 1.0 / (double)S.sun_span;
        double sm[2][4] = {
            {inv_s, 0.0, 0.0, ((double)v->cam_pos[0] - (double)S.sun_ox) * inv_s},
            {0.0, inv_s, 0.0, ((double)v->cam_pos[1] - (double)S.sun_oy) * inv_s}
        };
        for (int r = 0; r < 2; r++) {
            for (int c = 0; c < 4; c++) {
                double s = 0.0;
                for (int k = 0; k < 4; k++) s += sm[r][k] * inv_d[k * 4 + c];
                f->v[OSK_F_SUNMAP_M + r][c] = (f32)s;
            }
        }
        f->v[OSK_F_SUNMAP_PARAMS][0] = S.sun_strength;
    }
}

void gfx_shadow_bind_textures(void) {
    if (!S.ready || !g_gfx.ctx) return;
    const u32 slot = g_gfx.frame % GFX_FRAMES_IN_FLIGHT;
    const SceGxmTexture *sh_t = (S.active && S.rt_full) ? &S.lit_tex[S.cur] : &S.white_f16;
    const SceGxmTexture *sm_t = (S.sun_valid && S.sun_mem[slot].ptr) ? &S.sun_tex[slot] : &S.white_u8;
    sceGxmSetFragmentTexture(g_gfx.ctx, 6, sh_t);
    sceGxmSetVertexTexture(g_gfx.ctx, 0, sm_t);
    sceGxmSetVertexTexture(g_gfx.ctx, 1, sh_t);
}

int gfx_shadow_active(void) {
    return S.ready && S.active && S.res > 0 && S.strength > 0.001f;
}

int osk_gfx_shadow_wants_casters(void) {
    const unsigned long long w = atomic_load_explicit(&s_pub, memory_order_acquire);
    const u32 hi = (u32)(w >> 32), last = (u32)w;
    const u32 mv_mode = hi & 15u, mv_gap = (hi >> 4) & 255u, want_st = (hi >> 12) & 1u;
    int flags = 0;
    if (mv_mode == SH_PUB_ALWAYS ||
        (mv_mode == SH_PUB_CADENCE && (__atomic_load_n(&g_gfx.frame, __ATOMIC_RELAXED) - last) + 2u >= mv_gap))
        flags |= OSK_SH_WANT_MOVERS;
    if (want_st) flags |= OSK_SH_WANT_STATIC;
    return flags;
}

/* World position, against the live box.
 * Returns: 0 = outside shadow box, 1 = inside/straddling box or far fade,
 *          2 = strictly inside box AND before far fade AND full shadow strength (k_sh == 1.0 on every vertex). */
int gfx_shadow_sphere_in_box(f32 world_x, f32 world_y, f32 world_z, f32 r) {
    if (!S.active || S.res == 0) return 0;
    const ShBox *B = &S.box[S.cur];
    const f32 dx = world_x - B->center[0];
    const f32 dy = world_y - B->center[1];
    const f32 dz = world_z - B->center[2];
    /* beyond the shadow distance along the view? */
    const f32 w = (world_x - S.view_cam[0]) * S.view_fwd[0] + (world_y - S.view_cam[1]) * S.view_fwd[1] +
                  (world_z - S.view_cam[2]) * S.view_fwd[2];
    if (w - r > S.far) return 0;
    const f32 lim = B->radius + r;
    const f32 lx = fabsf(B->r[0] * dx + B->r[1] * dy + B->r[2] * dz);
    if (lx > lim) return 0;
    const f32 ly = fabsf(B->u[0] * dx + B->u[1] * dy + B->u[2] * dz);
    if (ly > lim) return 0;
    /* Interior fast path: osk_shadow_box saturates to 1.0 when |u-0.5| <= 0.3867 (<= 0.773*radius) and
     * sh.z in [-0.50, +0.44] (lz in [SH_Z_MIN+32, SH_Z_MAX-256]); far fade saturates to 1.0 when w <= S.far - SH_FADE. */
    if (S.strength >= 0.999f && w + r <= S.far - SH_FADE - 8.0f) {
        const f32 in_lim = B->radius * 0.76f - r;
        if (lx <= in_lim && ly <= in_lim) {
            const f32 lz = -(B->l[0] * dx + B->l[1] * dy + B->l[2] * dz);
            if (lz - r >= SH_Z_MIN + 64.0f && lz + r <= SH_Z_MAX - 280.0f) return 2;
        }
    }
    return 1;
}

int gfx_sunmap_sphere_in_box(f32 world_x, f32 world_y, f32 r) {
    if (!S.sun_valid || S.sun_span < 1.0f) return 0;
    const f32 pad = r + 512.0f;
    return world_x >= S.sun_ox - pad && world_x <= S.sun_ox + S.sun_span + pad &&
           world_y >= S.sun_oy - pad && world_y <= S.sun_oy + S.sun_span + pad;
}
