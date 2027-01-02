/* Private renderer state shared by the engine/gfx/vita sources. */
#ifndef OSK_GFX_INTERNAL_H
#define OSK_GFX_INTERNAL_H

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#include "gfx/gfx.h"
#include "gfx/gfx_alloc.h"

#include <osk/mesh.h>

/* check_no_gl.sh matches "GLES" inside TRIANGLES; this is the single whitelisted spelling. */
#define GFX_TRIS SCE_GXM_PRIMITIVE_TRIANGLES /* NO_GL_ALLOW */

/* Display buffers are allocated for the full panel size. T-M3: the scene may render at a smaller size (g_gfx.rw/rh,
 * 720x408 / 640x368) that the display scaler upscales; UI / text coordinates (OSK_F_SCREEN) stay in GFX_W x GFX_H
 * units and the per-mesh LOD / governor pixel thresholds stay in 544-line reference pixels. */
#define GFX_W 960
#define GFX_H 544
#define GFX_STRIDE 960
#define GFX_RES_COUNT 4          /* T-M3 render sizes: 960x544, 720x408, 640x368, 480x272 (diagnostics) */
#define GFX_DISPLAY_BUFFERS 3
#define GFX_MAX_PENDING_SWAPS 2
#define GFX_FRAMES_IN_FLIGHT 3   /* frame ring segments; CPU never gets further ahead than this */
#define GFX_NOTIFY_SLOTS 8       /* notification words used for per-frame completion fences */

#define GFX_MAX_MESHES 8192
#define GFX_MAX_TEXTURES 8192
#define GFX_MAX_PENDING 256
#define GFX_FRAME_TEXUNIT_FIRST 6u /* fragment units >= this are frame-bound (TEXUNIT6 uShadowMap), not material samplers */
#define GFX_MAX_PROGRAMS 3584  /* ~2350 are made at the start (twins and debug variants included), the rest as they are
                                * first drawn. The sort key holds 11 bits: programs 2048 apart only share a bucket */
#define GFX_POOL_NODES 16384
#define GFX_MAIN_POOL_BYTES (32u << 20) /* what is above it: osk_gfx_spare_mb */
#define GFX_DEFER_CAP 8192
#define GFX_CPU_ARENA_BYTES (4u << 20) /* cached CPU memory for per-submesh draw records */

/* Private log helpers (to be swapped for core/log.h once engine/core lands). */
void gfx_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define GFX_LOGI(...) gfx_log("[gfx] " __VA_ARGS__)
#define GFX_LOGE(...) gfx_log("[gfx] ERROR: " __VA_ARGS__)
u64 gfx_time_us(void);

/* ---- GPU memory ------------------------------------------------------------------------------- */
/* T-VMEM: GFX_POOL_CDRAM2 is an optional second CDRAM block made from the CDRAM the OS still reports free after init
 * (HARDWARE hwcal: 110 MiB CDRAM free at start, largest block 96 MiB; the primary pool takes 80, the 16 MiB parameter
 * buffer another 16). Allocation order CDRAM -> CDRAM2 -> MAIN. Size 0 / base NULL when absent. */
enum { GFX_POOL_CDRAM = 0, GFX_POOL_MAIN = 1, GFX_POOL_CDRAM2 = 2, GFX_POOL_COUNT = 3 };

typedef struct GfxPool {
    SceUID uid;
    u8 *base;
    u32 size;
    GfxRange range;
    GfxRangeNode *nodes;
    const char *name;
} GfxPool;

typedef struct GfxMem {
    void *ptr;
    u32 node;
    u8 pool;
} GfxMem;

/* Allocates GPU-mapped memory. `prefer` = GFX_POOL_CDRAM falls back to CDRAM2, then MAIN when CDRAM is full;
 * `prefer` = GFX_POOL_MAIN uses the main pool only (low-bandwidth data: UI images, T-VMEM). */
int gfx_mem_alloc(u32 size, u32 align, int prefer, GfxMem *out);
/* Frees once the GPU has finished the frame currently being built (deferred). */
void gfx_mem_free_deferred(const GfxMem *m);
/* Immediate free: only for memory the GPU has never seen. */
void gfx_mem_free_now(const GfxMem *m);
u32 gfx_cdram2_kb(void); /* the second CDRAM pool, also while it is still to come (osk_gfx_boot_over) */
void gfx_mem_trim(const GfxMem *m, u32 size); /* gives back what lies beyond its first `size` bytes, which the GPU never saw */
/* Per-frame transient GPU memory (uncached main memory), valid for the current frame only. */
void *gfx_frame_alloc(u32 size, u32 align);

/* ---- Programs --------------------------------------------------------------------------------- */
/* Internal vertex layouts (OskVertexFormat values 1..4 plus private ones). */
enum {
    GFX_VL_STATIC = OSK_VF_STATIC,
    GFX_VL_STATIC_NM = OSK_VF_STATIC_NM,
    GFX_VL_SKINNED = OSK_VF_SKINNED,
    GFX_VL_TERRAIN = OSK_VF_TERRAIN,
    GFX_VL_FLOAT = 8,  /* bench: f32 pos3, f32 nrm3, f32 uv2, u8n col4 (36 B) */
    GFX_VL_TEXT = 9,   /* f32 pos2, f32 uv2, u8n col4, u8n add4 (24 B) */
    GFX_VL_CLEAR = 10, /* f32 pos2 */
    GFX_VL_PARTICLE = 11, /* T-PARTICLES: stream 0 = OSK_VF_STATIC quad corners (aPos only), stream 1 = 32 B instances
                           * (fx/particles.h OskParticleInst, INSTANCE_16BIT); particle_v */
    GFX_VL_STATIC_SUN = 12, GFX_VL_STATIC_NM_SUN = 13, /* OSK_VF_STATIC / _NM + stream 1 = aSun */
    GFX_VL_POS3 = 14, /* f32 pos3: shadow prisms */
    GFX_VL_COUNT = 15
};

enum { GFX_BLEND_NONE = 0, GFX_BLEND_ALPHA = 1, GFX_BLEND_ADD = 2, GFX_BLEND_ADD_ALPHA = 3, GFX_BLEND_MUL = 4,
       GFX_BLEND_DEPTH_ONLY = 5, /* T-ALPHA: colour mask NONE, no blending (alpha-test depth pre-pass programs) */
       GFX_BLEND_SHADOW_F16 = 6  /* real-time shadow map depth writer (F16_R color target, HALF2 output, no blend) */ };
/* Any other NiAlphaProperty src/dst pair (0..10 each, NiAlphaProperty::AlphaFunction) as a blend id. */
#define GFX_BLEND_NI(src, dst) (0x100 | (((src) & 0xF) << 4) | ((dst) & 0xF))

/* Cached default-uniform locations: offset in 32-bit words, or -1 when the program lacks it. */
enum {
    GFX_UV_MVP, GFX_UV_WORLD, GFX_UV_POS_SCALE, GFX_UV_POS_BIAS, GFX_UV_SUN_DIR_OBJ, GFX_UV_SUN_DIR,
    GFX_UV_SUN_COLOR, GFX_UV_AMBIENT, GFX_UV_FOG_PARAMS, GFX_UV_UV_XFORM, GFX_UV_SCREEN, GFX_UV_EXTRA,
    GFX_UV_CAM_POS, GFX_UV_COUNT
};
enum { GFX_UF_FOG_COLOR, GFX_UF_ALPHA_REF, GFX_UF_CLEAR_COLOR, GFX_UF_COUNT };

typedef struct GfxUniform {
    const SceGxmProgramParameter *param;
    s16 offset;  /* words; valid only when f32 */
    u8 f32;      /* direct-write fast path allowed */
    u16 comps;   /* component count * array size */
} GfxUniform;

typedef struct GfxProgram {
    char vname[48], fname[48];
    u8 layout, used, fold_dequant, bones_cap;
    u16 blend;               /* GFX_BLEND_* or GFX_BLEND_NI(src, dst) */
    SceGxmShaderPatcherId vid, fid;
    const SceGxmProgram *vgxp, *fgxp;
    SceGxmVertexProgram *vp;
    SceGxmFragmentProgram *fp;
    GfxUniform vu[GFX_UV_COUNT];
    GfxUniform fu[GFX_UF_COUNT];
    GfxUniform model;        /* E ABI: per-draw uModel[3] (camera-relative 3x4 world) */
    GfxUniform draw;         /* T-V3: per-draw block uDraw[8|9] instead of uModel (shader_abi.h PER-DRAW BLOCK) */
    GfxUniform pl_u;         /* Object-space omni point lights uPL[1|2|4] alongside uDraw (default uniform buffer) */
    GfxUniform bones;        /* skinned programs: uBones[OSK_SKIN_PALETTE * 3] (default buffer) */
    GfxUniform tint;         /* T-CHARS: per-draw actor colour uTint (default buffer), OskDrawItem.actor_tint */
    GfxUniform snow;         /* T-SNOW point-light snow twins: vertex default-buffer uSnow (ramp scale, ramp bias) */
    GfxUniform cut;          /* T-LODHOLE cut twins: FRAGMENT default-buffer uCut (OskLodCut.rows); with uDraw[10] */
    GfxUniform fade;         /* Screen-door dither fade twins: FRAGMENT default-buffer uFade (0..1) */
    GfxUniform veil;         /* ... and uVeil: hue and weight of the film over a see-through actor (OskDrawItem.tint on a dithered body) */
    GfxUniform shbias;       /* shadow casters: vertex default-buffer uShBias (normal offset in object units) */
    s8 sampler_diffuse, sampler_normal, sampler_glow, sampler_font;
    s8 sampler_facetint, sampler_detail; /* T-CHARS FaceGen programs: uFaceTint / uDetail (GfxSubDraw.layer[0] / [1]) */
    s8 sampler_subspec, sampler_env, sampler_envmask; /* T-CHARS2: uSubSpec (layer[2]), uEnv (cube, layer[3]),
                                                        uEnvMask (layer[2]) */
    u8 has_vdefault, has_fdefault, discard;
    u8 abi;                  /* 1 = Agent E shader ABI (shaders/shader_abi.h): frame UB 0, material UB 1, uModel or uDraw */
    u8 tex_units;            /* number of fragment texture units sampled (ABI programs: 1..5) */
    u8 cat;                  /* GFX_CAT_* (from the vertex program name), E5 attribution */
    u32 dbg_skip;            /* OSK_GFX_DBG_* skip bits that drop draws with this program (E5) */
    u8 inst_rows;            /* T-M2 instanced twin: block rows from per-instance attributes iD0.. (0 = not a twin) */
    u8 is_snow;              /* T-SNOW: 1 = *_snow_* twin: uDraw row 8 is OSK_D_SNOW, not the eye (or uSnow) */
    u8 is_pl1;               /* T-NEON2 (Plan #5): 1 = single-light _pl1 twin (reads point light 0 only) */
    u8 is_fol_nosoft;        /* T-NEON2 (Plan #5): 1 = foliage_nosoft_v / foliage_nosoft_inst_v */
    u8 is_shv;               /* 1 = per-vertex shadow program (lit_shv_v / foliage_shv_v); box-culled via s_nosh */
    u8 pl_n;                 /* T-NEON2: point lights the program reads (4 = *_pl4_*, 2 = *_pl2_*, 1 = *_pl1_*, 0 none) */
    u8 fast_f;               /* T-NEON2: fragment program is a *_fast_f twin (stats; no per-draw strstr) */
    u8 is_lodsnowpx;         /* 1 = lodsnowpx_v (avoids per-draw strcmp in item_prog_q) */
    u8 has_spec;             /* 1 = specular program (*_spec*), avoids probing no_spec twin on diffuse programs */
    u16 v_ub_mask, f_ub_mask;/* bitmask of BUFFER[0..13] containers referenced by vgxp / fgxp (exact GXM reflection) */
    s16 sun_twin;            /* as inst_twin: the *_sun_v twin (OskDrawItem.sun_verts) */
    s16 inst_twin;           /* T-M2: 0 unresolved, -1 none, else index + 1 of this program's instanced twin */
} GfxProgram;

/* Renderer categories of a program (E5 GPU attribution; see OSK_GFX_DBG_SKIP_*). */
enum {
    GFX_CAT_OTHER = 0, GFX_CAT_TERRAIN, GFX_CAT_STATIC, GFX_CAT_ACTOR, GFX_CAT_LOD, GFX_CAT_TREELOD, GFX_CAT_GRASS,
    GFX_CAT_WATER, GFX_CAT_SKY, GFX_CAT_EFFECT, GFX_CAT_UI
};
/* E5: program to draw with under the active debug flags (the same index when no variant applies). */
int gfx_dbg_program(int idx);
/* T-PARDBG: worker-safe lookup. lazy = 1: gfx_dbg_program (may create, game thread only). lazy = 0: the built remap or -2
 * when it does not exist yet (the caller defers to the game thread). gfx_dbg_remap_sync resets the table after a
 * g_gfx.dbg change; call it on the game thread before workers read it. */
int gfx_dbg_program_q(int idx, int lazy);
void gfx_dbg_remap_sync(void);
/* T-V3: pre-T-V3 twin of a per-draw-block vertex program ("lit_v" -> "lit_legacy_v"), NULL for any other name. */
const char *gfx_dbg_legacy_vs(const char *vs);
extern GfxProgram g_gfx_progs[GFX_MAX_PROGRAMS];
static inline GfxProgram *gfx_program(int idx) {
    return (u32)idx < GFX_MAX_PROGRAMS ? &g_gfx_progs[idx] : NULL;
}
extern s16 g_gfx_twin_nm_far[GFX_MAX_PROGRAMS], g_gfx_twin_cut[GFX_MAX_PROGRAMS], g_gfx_twin_dither[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_cpuskin[GFX_MAX_PROGRAMS], g_gfx_twin_fast_frag[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_pl1[GFX_MAX_PROGRAMS], g_gfx_twin_plv[GFX_MAX_PROGRAMS], g_gfx_twin_plx[GFX_MAX_PROGRAMS], g_gfx_twin_fol_nosoft[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_no_spec[GFX_MAX_PROGRAMS], g_gfx_twin_nosh[GFX_MAX_PROGRAMS], g_gfx_twin_shi[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_nosm[GFX_MAX_PROGRAMS], g_gfx_twin_skin_nosh[GFX_MAX_PROGRAMS], g_gfx_twin_snow[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_nmtilt[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_nosun[GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_pl_omni[3][GFX_MAX_PROGRAMS], g_gfx_twin_plx_few[2][GFX_MAX_PROGRAMS];
extern s16 g_gfx_twin_water[3][GFX_MAX_PROGRAMS];

static inline int gfx_twin_lookup_q(const s16 *tab, int idx, int lazy, int (*slow)(int)) {
    if ((u32)idx >= GFX_MAX_PROGRAMS) return -1;
    const s16 v = tab[idx];
    if (v) return v > 0 ? (int)v - 1 : -1;
    if (!g_gfx_progs[idx].used) return -1;
    return lazy ? slow(idx) : -2;
}

/* T-M2: instanced twin (same fragment program / layout / blend, *_inst_v vertex program) of a per-draw-block program,
 * created on first use (prewarmed with its original); -1 when the program has none. */
int gfx_program_inst(int idx);
/* The twin whose vertices have their own share of the sun (*_sun_v, OskDrawItem.sun_verts); -1 when there is none. */
int gfx_program_sun(int idx);
/* T-ALPHA alpha-test depth pre-pass split of an alpha-tested lit program (fragment lit_at_f, no blending): *depth = the same
 * vertex program + at_depth_f (colour mask NONE), *colour = the same vertex program + lit_f (no discard). Returns 0 (both
 * -1) for any other program; resolved once per program. */
int gfx_program_at_split(int idx, int *depth, int *colour);
/* T-ALPHA distance program LOD: per-vertex lit twin of a tangent-space normal-mapped static program (litnm_v /
 * litnm_spec_v -> lit_v, litnm_pl2_v -> lit_pl4_v, fragment -> lit_f; same layout and blend), -1 when none. */
int gfx_program_nm_far(int idx);
/* T-CPU60: the same lookups without creating anything (job workers): -2 = not resolved yet (call the lazy one on the
 * game thread). Inlined fast paths hit the cached s16 twin tables directly without a cross-TU call. */
static inline int gfx_program_inst_q(int idx, int lazy) {
    if ((u32)idx >= GFX_MAX_PROGRAMS) return -1;
    const s16 v = g_gfx_progs[idx].inst_twin;
    if (v) return v > 0 ? (int)v - 1 : -1;
    if (!g_gfx_progs[idx].used) return -1;
    return lazy ? gfx_program_inst(idx) : -2;
}
static inline int gfx_program_sun_q(int idx, int lazy) {
    if ((u32)idx >= GFX_MAX_PROGRAMS) return -1;
    const s16 v = g_gfx_progs[idx].sun_twin;
    if (v) return v > 0 ? (int)v - 1 : -1;
    if (!g_gfx_progs[idx].used) return -1;
    return lazy ? gfx_program_sun(idx) : -2;
}
static inline int gfx_program_nm_far_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_nm_far, idx, lazy, gfx_program_nm_far);
}
int gfx_program_at_split_q(int idx, int *depth, int *colour, int lazy);
/* T-LODHOLE: cell-cut twin of an object-LOD program (lodmsn_v + lodmsn_f -> lodmsn_cut_v + lodmsn_cut_f, lod_v + lit_f /
 * lit_at_f -> lod_cut_v + lit_cut_f / lit_at_cut_f; same layout and blend), -1 when none. _q: -2 = not resolved yet. */
int gfx_program_cut(int idx);
static inline int gfx_program_cut_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_cut, idx, lazy, gfx_program_cut);
}
int gfx_program_dither(int idx);
int gfx_program_at_depth(int idx); /* the depth of a program's own triangles where its alpha test lets them be, -1 = none */
int gfx_program_holes(int idx);    /* the same where an effect shader's holes let them be (holes_depth_f) */
int gfx_program_veil(int idx, int *depth, int *colour);
static inline int gfx_program_dither_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_dither, idx, lazy, gfx_program_dither);
}
/* T-NEON: static uDraw[8] twin (GFX_VL_STATIC_NM) of a non-MSN skinned program, and trimmed *_fast_f fragment twin. */
int gfx_program_cpuskin(int idx);
static inline int gfx_program_cpuskin_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_cpuskin, idx, lazy, gfx_program_cpuskin);
}
int gfx_program_fast_frag(int idx);
int gfx_program_nmtilt(int idx);
static inline int gfx_program_nmtilt_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_nmtilt, idx, lazy, gfx_program_nmtilt);
}
static inline int gfx_program_fast_frag_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_fast_frag, idx, lazy, gfx_program_fast_frag);
}
/* T-NEON2 (Plan #5): single-light _pl1 twins and soft-light-free foliage twins. */
int gfx_program_pl1(int idx);
static inline int gfx_program_pl1_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_pl1, idx, lazy, gfx_program_pl1);
}
int gfx_program_plv(int idx); /* T-LIGHTSETS: per-vertex point-light twin */
static inline int gfx_program_plv_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_plv, idx, lazy, gfx_program_plv);
}
int gfx_program_plx(int idx); /* a large lit effect's per-pixel twin */
static inline int gfx_program_plx_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_plx, idx, lazy, gfx_program_plx);
}
int gfx_program_plx_one(int idx); /* the twin of that twin for one lamp, for two */
int gfx_program_plx_two(int idx);
static inline int gfx_program_plx_few_q(int idx, u32 lamps, int lazy) {
    return lamps == 1u || lamps == 2u ? gfx_twin_lookup_q(g_gfx_twin_plx_few[lamps - 1u], idx, lazy, lamps == 1u ? gfx_program_plx_one : gfx_program_plx_two) : -1;
}
int gfx_program_foliage_nosoft(int idx);
static inline int gfx_program_foliage_nosoft_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_fol_nosoft, idx, lazy, gfx_program_foliage_nosoft);
}
/* T-NEON2 (Plan #7, spec_dist.txt): non-specular twin of litnm_spec_v + litnm_spec*_f. */
int gfx_program_no_spec(int idx);
static inline int gfx_program_no_spec_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_no_spec, idx, lazy, gfx_program_no_spec);
}
int gfx_program_nosh(int idx);
static inline int gfx_program_nosh_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_nosh, idx, lazy, gfx_program_nosh);
}
int gfx_program_shi(int idx);
static inline int gfx_program_shi_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_shi, idx, lazy, gfx_program_shi);
}
int gfx_program_nosm(int idx);
static inline int gfx_program_nosm_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_nosm, idx, lazy, gfx_program_nosm);
}
int gfx_program_skin_nosh(int idx);
static inline int gfx_program_skin_nosh_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_skin_nosh, idx, lazy, gfx_program_skin_nosh);
}
/* Omni (no spotlight cone) point-light specialisation (pl_mode: 0 = 3-4 lights, 1 = <=2 lights, 2 = 1 light in slot 0). */
int gfx_program_pl_omni(int idx, int pl_mode);
static inline int gfx_program_pl_omni_q(int idx, int pl_mode, int lazy) {
    if ((u32)idx >= GFX_MAX_PROGRAMS) return -1;
    if (pl_mode < 0) pl_mode = 0;
    else if (pl_mode > 2) pl_mode = 2;
    const s16 v = g_gfx_twin_pl_omni[pl_mode][idx];
    if (v) return v > 0 ? (int)v - 1 : -1;
    if (!g_gfx_progs[idx].used) return -1;
    return lazy ? gfx_program_pl_omni(idx, pl_mode) : -2;
}
/* Water specialisations: mode 0 = noglint (sun_disc==0), 1 = far opaque (>8200 u), 2 = far opaque noglint (0 tex2D). */
int gfx_program_water(int idx, int mode);
static inline int gfx_program_water_q(int idx, int mode, int lazy) {
    if ((u32)idx >= GFX_MAX_PROGRAMS || (u32)mode >= 3u) return -1;
    const s16 v = g_gfx_twin_water[mode][idx];
    if (v) return v > 0 ? (int)v - 1 : -1;
    if (!g_gfx_progs[idx].used) return -1;
    return lazy ? gfx_program_water(idx, mode) : -2;
}
/* Interior zero-sun twin (drops vSunTS varying and sun TBN/dot/mul while keeping 1-2 per-pixel point lights). */
int gfx_program_nosun(int idx);
static inline int gfx_program_nosun_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_nosun, idx, lazy, gfx_program_nosun);
}
/* Compact skinned palette twins (1-bone rigid / 4-bone 2-weight / 4-bone / 24-bone) */
int gfx_program_edge(int idx);
int gfx_program_edge_q(int idx, int lazy);
int gfx_program_skin_compact(int idx, u32 bone_count, u32 max_weights);
int gfx_program_skin_compact_q(int idx, u32 bone_count, u32 max_weights, int lazy);
/* T-SNOW (osk/snow.h): projected-snow twin of a static lit / normal-mapped program, opaque or alpha-tested; -1 when none. */
int gfx_program_snow(int idx);
static inline int gfx_program_snow_q(int idx, int lazy) {
    return gfx_twin_lookup_q(g_gfx_twin_snow, idx, lazy, gfx_program_snow);
}
void gfx_programs_prewarm_snow(void); /* the snow twins (+ instanced) of every program made so far */
void gfx_cpuskin_selftime(void);
/* T-V3: log the per-draw block's CPU cost on this device (gfx_submit.c, called once by osk_gfx_init). */
void gfx_drawblock_selftime(void);
/* T-FXANIM (osk/mesh.h v1.6, gfx/gfx_matanim.h): this frame's material block of an animated submesh (d->anim != 0):
 * built once per frame per slot into the frame ring from the rest block + the material's tracks at the clock set by
 * gfx_matanim_set_clock (OskFrameView.time_seconds); `fallback` when the ring is full. */
const void *gfx_matanim_ub(u16 anim, const void *fallback);
void gfx_matanim_set_clock(f32 seconds);
u32 gfx_matanim_live(void);
void gfx_matanim_selftime(void);
void gfx_actorshade_init(void); /* T-CHARS2: reads the A/B trigger files into g_gfx_actorshade_flags */
/* E5: per-frame debug state switch (called by begin_frame). */
void gfx_dbg_begin_frame(void);

/* Returns program index or -1. Shaders are looked up by blob name ("<vname>" / "<fname>"). */
int gfx_program_get(const char *vname, const char *fname, int layout, int blend);
int gfx_program_lit(const char *vname, const char *fname, int layout, int blend);
/* Program/texture/draw counters that OskRenderStats has no field for (logged + HUD). */
typedef struct GfxExtraStats {
    u32 skipped_fx;          /* submeshes never drawn: refraction-only / emitter / editor shapes (heuristic) */
    u32 sky_draws;           /* built-in sky dome draws */
    u32 skinned_draws;
    u32 translucent_draws;
    u32 point_lights;        /* frame point lights bound */
    u32 mesh_lod_draws[OSK_MESH_MAX_LODS], mesh_lod_tris_saved; /* T-E6 per-mesh LOD draws per level, triangles saved */
    u32 pl_draws;            /* T-E6: draws that used a point-light program variant (a light sphere reaches them) */
    u32 ub_binds;            /* material uniform buffer rebinds */
    u32 ub_reuses;           /* default uniform buffers a draw found written already */
    u32 sort_us, draw_us;    /* submit split: key build + radix sort, draw loop (gfx_time_us, 1 us resolution) */
    u32 prep_us, blk_builds; /* T-V3b: key-build passes of sort_us; per-draw blocks built */
    u32 step_us[8];          /* OskGfxExtraStats */
    u32 inst_draws, inst_items; /* T-M2: instanced draws, the items they drew */
    u32 terrain_draws, terrain_tex_binds;
    f32 scene_ms;            /* E5: sample frames, BeginScene -> fragment done (-1 elsewhere) */
    u32 debug_flags, dbg_skipped;
    u32 wait_begin_us, wait_end_us, stall_us, stall_chunks, stall_gpu_done, max_chunk_us, gpu_busy_at_submit; /* T-P3 */
    u32 dbg_extra_draws, lodblk_lod_draws, lodblk_tris_saved; /* T-D1 */
    OskGovStats gov;         /* T-SPIKE frame-cost governor (gfx/gfx_governor.h) */
    u32 matanim_evals;       /* T-FXANIM: animated material blocks evaluated this frame */
    u32 at_depth_draws, at_colour_draws, nm_far_draws, at_solid_draws; /* T-ALPHA */
    u8 par_prep;             /* T-CPU60: this frame's prep path (0 serial, 1 parallel, 2 parallel + check) */
    u32 par_mismatch;        /* T-CPU60: cumulative parallel-vs-serial check mismatches (gfx_par_prep.txt 2) */
    u32 lod_range_draws, lod_range_tris_skipped; /* v1.9: actual ranges and covered triangles omitted */
    u32 fx_tris_skipped; /* asset/fx_trim.h */
    u32 run_draws, run_out_draws, run_tris_skipped; /* asset/mesh_runs.h: draw calls added / dropped, triangles outside the view */
    u32 lod_cut_draws;       /* T-LODHOLE: draws with a cell-cut program twin */
    u32 particle_draws, particles_drawn, particle_ring_fail; /* T-PARTICLES */
    u32 sun_shade_draws, sun_shade_blocks; /* T-CHARS3 */
    u32 sun_vert_draws;
    /* T-NEON */
    u32 cpu_skin_draws, cpu_skin_verts, cpu_skin_us, cpu_skin_fallback;
    u32 actor_pl_culled, fast_frag_draws;
    /* T-NEON2 */
    u32 plv_draws; /* T-LIGHTSETS */
    u32 pl1_draws, foliage_nosoft_draws, merged_draws_saved, spec_dropped_draws;
    u32 lset_lights, lset_sets, lset_blocks, lset_lit, lset_boxes; /* T-LIGHTSETS (gfx.h) */
    f32 lset_px;
    u32 flips_missed;
    s32 flip_late_us;
    f32 gov_budget_ms;
    u32 shadow_draws, shadow_tris, shadow_us;
    u32 fp_draws, decal_draws, precip_draws; /* 1st-person isolation switches, dynamic decal draws, rain/snow draws */
    u32 membrane_draws;
    u32 unseen, clouds, clouds_us, clouds_new_us, clouds_cut;
    u32 shine_draws;
} GfxExtraStats;
extern GfxExtraStats g_gfx_extra, g_gfx_extra_building, g_gfx_extra_pub;
/* T-RT: copies the finished frame's stats and front buffer for game-thread readers (osk_gfx_stats, osk_gfx_extra_stats,
 * osk_gfx_scene_luma). end_frame publishes at once off the render thread; on it, the next osk_gfx_rt_sync does. */
void gfx_publish_frame(void);
void gfx_light_pass(void);   /* after the frame's last scene (gfx_post.c) */
f32 gfx_light_range(void);
void gfx_light_note(const OskFrameView *view); /* the world view this frame draws (osk_gfx_scene_luma) */
/* gfx_rt.c: end_frame's publish request (on the render thread: deferred to the game thread's osk_gfx_rt_sync) */
void gfx_rt_frame_done(void);
int gfx_flip_late_take(void);
void gfx_governor_again(void);
extern u32 g_gfx_programs_created, g_gfx_program_us; /* T-P3: cumulative patcher creations (gfx_program.c) */
extern u32 g_gfx_skipped_submeshes; /* total submeshes disabled at mesh creation (heuristic skip list) */
int gfx_programs_init(void);
void gfx_programs_shutdown(void);
/* Writes `n` floats of uniform `u` into a reserved default uniform buffer. */
static inline void gfx_uniform_write(void *buf, const GfxUniform *u, const float *v, u32 n) {
    if (!u->param) return;
    if (u->f32) {
        float *d = (float *)buf + u->offset;
        for (u32 i = 0; i < n; i++) d[i] = v[i];
    } else {
        sceGxmSetUniformDataF(buf, u->param, 0, n, v);
    }
}

/* ---- Resources -------------------------------------------------------------------------------- */
enum { GFX_ST_TWO_SIDED = 1, GFX_ST_NO_ZWRITE = 2, GFX_ST_NO_ZTEST = 4, GFX_ST_DECAL = 8,
       GFX_ST_DEPTH_EQUAL = 16, /* T-ALPHA colour pass after the depth pre-pass (never stored in GfxSubDraw.state) */
       GFX_ST_LOD_BIAS = 32     /* partially covered L4 LOD runs pushed back in depth (never stored in GfxSubDraw.state) */ };

typedef struct GfxSubDraw {
    const void *vb;          /* vertex stream pointer (vertex_first applied) */
    const u16 *ib;
    u32 index_count;
    s16 program;
    u16 state;               /* GFX_ST_* */
    OskGpuTexture diffuse;   /* 0 = renderer default (white) */
    OskGpuTexture normal;
    f32 alpha_ref;           /* 0..1 */
    const void *vb2;         /* second vertex stream (terrain splat weights), NULL = none */
    const void *mat_ub;      /* E ABI: OskShMaterial block in GPU memory (uniform buffer 1) */
    OskGpuTexture layer[4];  /* terrain layers 1..4 (layer 0 = diffuse) */
    u16 material;            /* index into the mesh's OskMaterial[] (late texture binding) */
    s16 program_pl;          /* point-light variant of `program` (used when the frame has point lights), -1 = none */
    u16 bone_count;          /* skinned: palette size of this submesh (osk/skin.h OskSkinSubmesh.palette_count) */
    s16 program_pal;         /* T-CHARS2: or the eye env-map variant (xtex EYE), used while layer[3] holds the cube;
                                greyscale-to-palette effect variant (OSK_MAT_PALETTE_COLOR), used while layer[0]
                                holds the palette texture (OskMaterialTextures.env); -1 = none */
    s16 program_sum;         /* the same, lighter, for an additive one that never gets far above 1, while the grade allows
                                it (GfxState.sum_ok); 0 = none */
    u16 mat_slot;            /* shared material block id (gfx_matblock_*), GFX_MAT_SLOT_NONE = private block */
    u8 xtex;                 /* GFX_XTEX_*: extra texture layers of actor materials (fills padding, size unchanged):
                                FACEGEN (T-CHARS): layer[0] = facetint (OskMaterialTextures.glow), layer[1] = detail map
                                (.env); T-CHARS2 (mesh v1.8): layer[2] = subsurface + specular (.extra) for FACEGEN /
                                SKIN; EYE: layer[2] = env mask (.extra), layer[3] = eye cube map (.env) */
    u16 anim;                /* T-FXANIM: 1 + material animation slot (gfx_matanim_ub), 0 = static material */
    s16 program_solid;       /* T-ALPHA: OSK_MAT_AT_SOLID (alpha test never discards): 1 + the material's program without
                                the alpha test (osk_gfx_set_at_solid 2); 0 = not such a submesh (zero-filled records of
                                every other create path stay off) */
    s16 program_solid_pl;    /* 1 + its point-light variant, 0 = none */
    f32 sphere[4];           /* T-E6: object-space bounding sphere (OskSubmesh.sphere) for the per-draw point-light test;
                                w < 0 = unknown (skinned: bind-space bounds are not world-meaningful) -> always lit */
    const void *cpu_vb;      /* T-NEON: cached MAIN-RAM bind-pose vertices for CPU skinning (NULL when off) */
    u32 vertex_count;        /* T-NEON: OskSubmesh.vertex_count */
    u8 hair_tint[4];         /* T-NEON: [0..2] NIF hair tint bytes (/128), [3] = 1 when HAIR tinted */
    u8 clamp;                /* OSK_CLAMP_* of the material (its diffuse texture does not repeat) */
    u8 tree_shade;           /* a tree's crown: its foliage_shv_v shadow can be switched off (osk_gfx_set_tree_shade) */
    u8 no_soft_light;        /* T-NEON2 (Plan #5): 1 when material soft-light wrap == 0 (foliage_nosoft_v exact) */
    u8 max_weights;          /* skinned: max non-zero bone weights per vertex in this submesh (1, 2, or 4) */
    u8 nm_tilt;              /* 1 = the normal map leans on average (mat_ub EXTRA1.xy): the far twin keeps that lean */
    u8 eff_plain;            /* effect without Effect_Lighting, so without External_Emittance (the two always come together in Skyrim's
                              * models): a placement's emittance colour is not for it */
    f32 eff_edge;            /* eff_lit: how far apart its vertices are (the mean longest edge of a triangle, the mesh's own units) */
    u8 eff_lit;              /* effect (or particle) with SLSF2 Effect_Lighting and a lighting influence: lit by its light set
                                through the _pl_v twin of its program (gfx_program_plv, osk_effect_light) */
    u8 at_two;               /* armour and weapons with holes: program_solid is their normal-mapped program; on a body they draw in two
                                steps, the holes first (gfx_program_at_depth), then that at the depth left */
    u8 shine;                /* GFX_SHINE_*: mirrors its surroundings (osk_material_shines): layer[2] = its mask, layer[3] = the cube */
    u8 pal_level;            /* which level of its palette it reads (small_palette) */
    u8 sheer;                /* GFX_SHEER_*: blended by its material's alpha, which can be 0: nothing to draw then (gfx_sub_unseen) */
    u8 edge;                 /* skinned: its material has soft, rim or back light (edge_light), which the _edge twins add */
} GfxSubDraw;
enum { GFX_SHEER_GONE = 1 /* always 0 */, GFX_SHEER_ANIM = 2 /* as its tracks say */ };
int gfx_sub_unseen(const GfxSubDraw *d);
enum { GFX_SHINE = 1, GFX_SHINE_MASK = 2, GFX_SHINE_CLEAR = 4 };

#define GFX_MAT_SLOT_NONE 0xFFFFu
enum { GFX_XTEX_NONE = 0, GFX_XTEX_FACEGEN = 1, GFX_XTEX_SKIN = 2, GFX_XTEX_EYE = 3, GFX_XTEX_GLOW = 4 /* T-INTROVIS: layer[0] = glow map */,
       GFX_XTEX_WATER = 5 /* diffuse = normal map */ };

typedef struct GfxMeshObj {
    GfxMem mem;              /* payload (header + tables + vertices + indices) */
    GfxMem mat_mem;          /* E ABI material blocks (sub_count * 128 B), node GFX_NONE when absent */
    GfxSubDraw *subs;
    u32 subs_node;           /* node in the CPU arena */
    u16 sub_count;
    u8 is_terrain, layout;
    f32 pos_scale[3], pos_bias[3];
    f32 uv_xform[4];         /* terrain only */
    u32 tri_count;
    f32 model_bias[3];       /* added to the per-draw uModel translation (rotated by the draw's world): terrain
                                carries its cell origin + z bias here instead of in the material block, so every
                                quadrant with the same z step shares one block (E4) */
    u8 has_model_bias;
    u8 plant;                /* undergrowth: all of it alpha-tested foliage (osk_gov_weight) */
    u8 synth;                /* OSK_SYNTH_* (W2 runtime-built meshes), 0 = converted */
    /* T-E6 [v1.5] per-mesh LODs (osk/mesh.h OskMeshLodTable, selected per draw in gfx_submit.c) */
    u8 lod_levels;           /* 0 = none */
    const OskMeshLodRange *lod_ranges; /* [level][sub] into lod_ib: T-V3b cached CPU copy (CPU arena, after subs[]) when
                                          it could be allocated, else lod_ranges_gpu */
    const OskMeshLodRange *lod_ranges_gpu; /* the payload's own table (CDRAM: ~uncached CPU reads; pre-T-V3b) */
    const OskMeshCellRange *lod_cells; /* v1.9 CPU copy [base + levels][submesh], NULL without table */
    const u16 *lod_ib;       /* the payload's index array (header.index_offset), or lod_mem */
    GfxMem lod_mem;          /* the levels' lists with their brims (asset/mesh_brim.h), ptr NULL = they are the payload's own */
    f32 lod_err[OSK_MESH_MAX_LODS];
    f32 sphere[4];           /* object-space mesh sphere (LOD distance) */
    f32 bmin[3], bmax[3];    /* object-space box (a distant LOD block's LOD distance) */
    const u8 *vb_base;       /* vertex 0 */
    u32 vertex_count;
    struct OskSkinView *skv;  /* asset/skin_view.h: spheres around a body's pieces (malloc), NULL = none */
    struct OskFxTrim *fx;     /* asset/fx_trim.h: haze whose transparent parts are left out (malloc), NULL = none */
    GfxMem fx_mem;            /* its cloud bank's lists (clear_seen) */
    struct GfxCutouts *cutouts; /* gfx_cutout.c (malloc), NULL = none of its pieces has holes */
    struct OskMeshRuns *runs; /* asset/mesh_runs.h: large index lists in runs with their boxes (malloc), NULL = none */
    void *cpu_skin_vb;       /* T-NEON: cached MAIN-RAM bind-pose vertex copy for OSK_VF_SKINNED (0 B CDRAM) */
    u32 cpu_skin_vb_bytes;
} GfxMeshObj;

/* The bytes of an item's sun_verts for the vertices from `vb` on of mesh m, NULL when it has none (or they do not fit). */
const void *gfx_sun_verts(const OskDrawItem *it, const GfxMeshObj *m, const void *vb);

typedef struct GfxTextureObj {
    SceGxmTexture tex;
    GfxMem mem;
    u16 width, height;
    u8 mips, format, owned;
    u8 first;                /* how many of the picture's larger levels are not here (yet) */
} GfxTextureObj;

/* Shared material blocks (gfx_resource.c over engine/gfx/gfx_matpool.c): identical OskShMaterial blocks are
 * stored once. Acquire returns the GPU pointer (NULL when the pool is exhausted) and the block id. */
const void *gfx_matblock_acquire(const void *block128, u16 *slot);
void gfx_matblock_release(u16 slot);
const void *gfx_matblock_cpu(u16 slot, const void *gpu_block); /* cached copy of a shared block (else gpu_block) */
void gfx_matblock_stats(u32 *unique_live, u32 *refs_live, u32 *zero_cached, u32 *pages);

const void *gfx_sub_block(const GfxSubDraw *d, const f32 (**cpu)[4]); /* this frame's material block, and it in cached memory */
int gfx_texture_alpha(OskGpuTexture h, u8 *a, u32 cap, u32 *w, u32 *hh);
/* The blocks (16 bytes each, swizzled) of a BC2 or BC3 picture's first level and how many; NULL = it is something else. */
const void *gfx_texture_blocks(OskGpuTexture h, u32 *bw, u32 *bh, int *bc2);
/* A piece with holes (gfx_cutout.h): ib[0, solid) never shows one, ib[solid, count) may. */
typedef struct GfxCutoutPart {
    GfxMem mem;
    const u16 *ib;
    u32 solid, count;
    const void *data; /* the picture it was made from */
} GfxCutoutPart;
/* Of level `lod` of the submesh, `d` with that level's list; NULL = not known yet, or nothing gained. The same answer until gfx_cutout_work. */
const GfxCutoutPart *gfx_cutout_part(OskGpuMesh h, u32 sub, u32 lod, const GfxSubDraw *d);
void gfx_cutout_work(void); /* once a frame, after the draws */
void gfx_cutout_free(GfxMeshObj *m);

int gfx_resources_init(void);
void gfx_resources_shutdown(void);
GfxMeshObj *gfx_mesh_get(OskGpuMesh h);
/* T-V3b: the mesh table for inline lookups in the submit loops (same checks as gfx_handles_index; set by
 * gfx_resources_init) and the slot address of a handle without validation (prefetch hints only). */
typedef struct GfxMeshTable {
    GfxMeshObj *obj;
    const u16 *gen;
    u32 cap;
} GfxMeshTable;
extern GfxMeshTable g_gfx_mesh_tab;
static inline GfxMeshObj *gfx_mesh_fast(OskGpuMesh h) {
    u32 idx = h & 0xFFFFFu;
    if (!idx || idx > g_gfx_mesh_tab.cap) return NULL;
    idx--;
    if ((g_gfx_mesh_tab.gen[idx] & 0xFFFu) != (h >> 20)) return NULL;
    return &g_gfx_mesh_tab.obj[idx];
}
static inline const void *gfx_mesh_slot_hint(OskGpuMesh h) {
    return &g_gfx_mesh_tab.obj[((h & 0xFFFFFu) - 1u) & (GFX_MAX_MESHES - 1u)];
}
typedef struct GfxTexTable {
    GfxTextureObj *obj;
    const u16 *gen;
    u32 cap;
    const SceGxmTexture *def_tex;
    const SceGxmTexture *def_norm;
} GfxTexTable;
extern GfxTexTable g_gfx_tex_tab;
static inline const SceGxmTexture *gfx_texture_get(OskGpuTexture h) {
    u32 idx = h & 0xFFFFFu;
    if (idx && idx <= g_gfx_tex_tab.cap) {
        idx--;
        if ((g_gfx_tex_tab.gen[idx] & 0xFFFu) == (h >> 20)) return &g_gfx_tex_tab.obj[idx].tex;
    }
    return g_gfx_tex_tab.def_tex;
}
static inline const SceGxmTexture *gfx_default_texture(void) { return g_gfx_tex_tab.def_tex; }
static inline const SceGxmTexture *gfx_normal_texture_get(OskGpuTexture h) {
    u32 idx = h & 0xFFFFFu;
    if (idx && idx <= g_gfx_tex_tab.cap) {
        idx--;
        if ((g_gfx_tex_tab.gen[idx] & 0xFFFu) == (h >> 20)) return &g_gfx_tex_tab.obj[idx].tex;
    }
    return g_gfx_tex_tab.def_norm;
}
/* Creates a texture over memory owned by gfx (font atlas, bench). */
OskGpuTexture gfx_texture_create_raw(const void *data, SceGxmTextureFormat fmt, u32 w, u32 h, u32 mips, int swizzled);
const u16 *gfx_terrain_indices(u32 *count);
const u16 *gfx_terrain_lod_indices(u32 *count);
/* Single-submesh mesh over caller-owned GPU memory (bench / built-in geometry). */
OskGpuMesh gfx_mesh_create_raw(const void *vb, const u16 *ib, u32 index_count, int layout, int program,
                               OskGpuTexture diffuse, u16 state, float alpha_ref);
/* Built-in sky dome (gfx_sky.c): created at init, drawn by submit at the start of OSK_PASS_SKY. */
int gfx_sky_init(void);
/* Returns the dome mesh and the program to draw it with this frame (cloud variant when textures are set). */
OskGpuMesh gfx_sky_mesh(int *program);
/* Localized additive sun disc + glow quad (after the plain sky dome, before stars/clouds). */
u32 gfx_sky_glare_draw(const OskFrameView *view, f32 grade_alpha, const GfxSubDraw **out, const f32 **world);
/* T-SKY: this frame's cloud-layer draws (after the dome, in order); 0 without the OSKY payload. */
u32 gfx_sky_cloud_draws(const OskFrameView *view, const GfxSubDraw **out);
/* This frame's stars and moons (after the dome, before the clouds): 3x4 world i * 12 goes with draw i. */
/* C6: this frame's weather sky models (osk_gfx_set_sky_statics). */
u32 gfx_sky_static_draws(const OskSkyStaticDraw **out);
u32 gfx_sky_night_draws(const OskFrameView *view, f32 grade_alpha, const GfxSubDraw **out, const f32 **worlds);

/* gfx_weather.c: grass wind row (OSK_F_GRASS_WIND) of the frame block, and this frame's precipitation draws (their count). */
void gfx_weather_grass_wind(f32 out[4], f32 time_seconds);
u32 gfx_weather_precip_draw(const OskFrameView *view, const GfxSubDraw **out);
/* gfx_decal.c: this frame's decal draws (camera-relative, no world matrix) and the light set of each; count returned. */
#define GFX_DECAL_RANGE 4096.0f /* its vertices are s16 over +- this, from the camera */
u32 gfx_decal_draws(const OskFrameView *view, const GfxSubDraw **out, const u8 **sets);
u32 gfx_decal_lights(const f32 at[3], f32 r, u8 *set); /* gfx_submit.c: 1 = lamps reach it: their set (0 the frame's own) */
u32 gfx_decal_prewarm(void); /* its programs, so that none is made at the first mark */
void gfx_decal_init(void); /* osk_gfx_init: the decal quads' static index buffer in GPU memory */
#define GFX_LOCALMAP_W 640 /* the local map's picture */
#define GFX_LOCALMAP_H 368
/* gfx_gxm.c: the viewport (the screen's; in gfx_localmap_render the picture's) with depth range [0, zscale] (1 = normal, 0.1 = 1st-person isolation). */
void gfx_viewport_depth(f32 zscale);
void gfx_viewport_far(void); /* C6: depth pinned to the far plane (sky models); gfx_viewport_depth(1) restores */

/* ---- Global state ----------------------------------------------------------------------------- */
typedef struct GfxState {
    OskGfxConfig cfg;
    int initialised;
    SceGxmContext *ctx;
    SceGxmShaderPatcher *patcher;
    SceGxmRenderTarget *rt;   /* render target of the current render size (rt_res[res]) */
    SceGxmRenderTarget *rt_res[GFX_RES_COUNT]; /* T-M3: created on first use */
    u32 res, res_def, res_next; /* T-M3: render size index in use / run default / requested for the next frame */
    u32 rw, rh, rstride;      /* T-M3: render size of the frame being built (stride: multiple of 64 px) */
    u32 disp_w[GFX_DISPLAY_BUFFERS], disp_h[GFX_DISPLAY_BUFFERS], disp_stride[GFX_DISPLAY_BUFFERS];
    u32 pl_cap;               /* T-M3: frame point lights used at most (4 = no cap; gpu_matrix rows) */
    u32 vblank_def;           /* T-M3: run default vblank interval (OskGfxConfig) */
    f32 mesh_lod_def;         /* T-M3: run default per-mesh LOD threshold (profile / gfx_mesh_lod_px) */
    f32 lodblk_lod_def;       /* T-NEON2 (Plan #4): run default LOD-block threshold (lodblk_opt.txt; 0 = off) */
    GfxPool pool[GFX_POOL_COUNT];
    void *ctx_host_mem;

    GfxMem disp_mem[GFX_DISPLAY_BUFFERS];
    SceGxmColorSurface disp_surf[GFX_DISPLAY_BUFFERS];
    SceGxmSyncObject *disp_sync[GFX_DISPLAY_BUFFERS];
    u32 front, back;
    GfxMem depth_mem;
    SceGxmDepthStencilSurface depth;

    /* frame fences */
    volatile unsigned int *notify;
    u32 frame;           /* frame being built (>= 1) */
    u32 completed;       /* last frame the GPU finished */
    int in_scene;
    int frame_open;      /* osk_gfx_begin_frame .. osk_gfx_end_frame of g_gfx.frame (its pre-scenes included) */
    int in_over;         /* osk_gfx_submit_over: in_localmap as well, and nothing of the world (decals, weather) is drawn a second time */
    int in_localmap;     /* gfx_localmap_render's osk_gfx_submit calls: no main-scene governor / decal / flip state */
    int shadow_wait;     /* this frame's shadow blur set a fragment dependency: the main scene's vertex work waits on it */
    /* frame ring */
    GfxMem ring_mem;
    u32 ring_seg_size, ring_used;
    u32 ring_peak, ring_fail;  /* T-VMEM: highest per-frame ring use (bytes) and failed gfx_frame_alloc calls, since init */
    u8 *ring_seg;

    GfxDefer defer;

    /* per-frame stats */
    OskRenderStats stats, stats_building, stats_pub;
    u64 frame_t0;
    u64 end_scene_us;

    /* state cache */
    int cur_program, cur_state;
    const void *cur_vp, *cur_fp; /* T-CPU60: programs last set on the context (gfx_bind_filter.txt bit 1) */
    const SceGxmTexture *cur_tex[5];
    const void *cur_vb[2];
    const void *cur_vmat_ub;
    const void *cur_fmat_ub;

    /* built-in programs */
    int prog_clear, prog_text, prog_fade, prog_localmap, prog_gamma;
    void *clear_tri;     /* static clear triangle vertices */
    const u16 *zero_idx; /* T-D1: 3 zero indices (degenerate triangle of OSK_GFX_DBG_DRAW_DUP) */
    u32 split_measure_frame;            /* T-D1: frame whose DRAW_SPLIT draws count shared vertices (0 = none) */
    u32 split_unique_verts, split_extra_verts; /* T-D1: result of that frame (persistent) */
    f32 fade;            /* osk_gfx_fade: black overlay alpha, 0 = off */
    f32 gamma, gamma_shown; /* osk_gfx_set_gamma; that of the last frame drawn (0 = none yet) */
    OskPostFx post;      /* osk_gfx_post */
    OskScreenBlood blood; /* osk_gfx_blood */
    f32 overlay[4];      /* osk_gfx_overlay: colour overlay (rgba) under the black one, 0 alpha = off */

    /* diagnostics (E4) */
    int sort_legacy;          /* ux0:data/opensk/gfx_sort_legacy: pre-E4 mesh sort key (A/B) */
    u32 gpu_timing_period;    /* osk_gfx_set_gpu_timing / ux0:data/opensk/gfx_gpu_timing */
    int gpu_timing_frame;     /* the frame being built is a GPU timing sample */
    /* E5 */
    int gpu_timing_clean;     /* sample frames also drain the display queue first */
    u64 begin_scene_us;       /* sceGxmBeginScene time of the frame being built */
    u32 dbg, dbg_next;        /* OSK_GFX_DBG_* active this frame / requested */
    u32 bd_store;             /* osk_gfx_backdrop_arm */
    u32 dbg_sticky;           /* OSK_GFX_DBG_* ORed into every frame (T-V3: gfx_vs_legacy file) */
    u32 param_buffer_bytes;
    u32 fixed_kb[GFX_POOL_COUNT]; /* pool bytes held by gfx itself right after init (display, rings, depth, ...) */
    u32 os_free_cdram_kb[2];  /* T-VMEM: CDRAM the OS reports free before the pools / after init (sceKernelGetFreeMemorySize) */
    u32 depth_probe_frame;    /* frame armed by osk_gfx_depth_probe_arm (0 = none) */
    u32 rings_bytes, patcher_bytes; /* VDM + vertex + fragment rings, shader patcher buffer (main pool) */
    f32 mesh_lod_px;          /* T-E6: per-mesh LOD projected-error threshold in pixels (0 = full detail only) */
    f32 actor_lod_px;         /* T-ACTORLOD: projected-error threshold of skinned meshes' levels (0 = full detail) */
    f32 lodblk_lod_px;        /* T-NEON2 (Plan #4): separate threshold for OskDrawItem.lod != 0 (0 = use mesh_lod_px) */
    u32 v3b;                  /* T-V3b submit CPU parts enabled for the run (GFX_V3B_*; ux0:data/opensk/gfx_v3b.txt) */
    u32 inst_max_tris;        /* T-M2 instancing for the run: max triangles per instance (0 = off; gfx_inst.txt) */
    u8 par_prep;              /* T-CPU60 submit prep: 0 serial, 1 job workers, 2 workers + serial check (gfx_par_prep.txt) */
    u8 blk_fresh;             /* T-CPU60: cached blocks use this frame's camera (gfx_blk_fresh.txt 0 = previous frame's) */
    u8 bind_filter;           /* T-CPU60 gfx_bind_filter.txt: 1 = set only the changed one of vertex / fragment program,
                                 2 = keep the frame / material uniform-buffer bindings across program changes,
                                 4 = a default uniform buffer that would be written the same again stays bound */
    /* T-ALPHA run defaults (gfx_gxm.c switch files; osk_gfx_set_at_prepass / _at_order / _nm_lod change the live value) */
    u8 at_prepass_def;        /* gfx_at_prepass.txt: alpha-test depth pre-pass 0 off, 1 late, 2 early (+ EQUAL colour pass) */
    u8 at_order_def;          /* gfx_at_order.txt: alpha-test pass in coarse front-to-back distance bands */
    f32 nm_lod_px_def;        /* gfx_nm_lod.txt: normal-mapped statics below this projected radius (px) -> lit twin */
    u8 at_solid_def;          /* gfx_at_solid.txt: OSK_MAT_AT_SOLID submeshes drawn opaque, 1 same image, 2 material program */
    /* T-NEON toggles (default 0 = off) & dedicated uncached MAIN-memory pre-skinned ring (0 B CDRAM) */
    u8 actor_pl_cull;         /* actor_pl_cull.txt / OSK_ACTOR_PL_CULL */
    u8 cpu_skin;              /* cpu_skin.txt / OSK_CPU_SKIN */
    u8 fast_frag;             /* fast_frag.txt / OSK_FAST_FRAG */
    /* T-NEON2 toggles (all default 0 = off) */
    u8 light_sets;            /* T-LIGHTSETS light_sets.txt / OSK_LIGHT_SETS (the frame view's flag decides per frame) */
    u8 pl1_spec;              /* pl1_spec.txt / OSK_PL1_SPEC */
    u8 tree_shade;            /* tree_shade.txt / OSK_TREE_SHADE */
    u8 foliage_nosoft;        /* foliage_nosoft.txt / OSK_FOLIAGE_NOSOFT */
    u8 effect_fast;           /* T-EFFECT2: effect_fast.txt / OSK_EFFECT_FAST */
    u8 sum_ok;                /* this frame's grade takes so little that GfxSubDraw.program_sum is right */
    u8 mesh_runs;             /* mesh_runs.txt / OSK_MESH_RUNS: leave out the parts of large meshes outside the view */
    u8 inst_merge;            /* inst_merge.txt / OSK_INST_MERGE (cap 256->1024 + same-ref submesh merge) */
    f32 spec_dist, spec_dist_def; /* spec_dist.txt / OSK_SPEC_DIST (distance specular drop, 0 = off) */
    f32 gov_at_us;            /* gov_at.txt / OSK_GOV_AT (alpha-test governor cost us, 0 = off) */
    SceUID cskin_uid;         /* USER_RW_UNCACHE block (-1 when unused) */
    u8 *cskin_base, *cskin_seg;
    u32 cskin_seg_size, cskin_used, cskin_peak;
    u32 cskin_bind_bytes;     /* live cached MAIN-RAM bind-pose copies */
} GfxState;

/* T-NEON: per-frame uncached MAIN ring segment for CPU-skinned OSK_VF_STATIC_NM vertices (1.5 MiB/frame = 65,536 verts,
 * 4.5 MiB total across GFX_FRAMES_IN_FLIGHT = 3; 0 B CDRAM; allocated only when cpu_skin is on). */
#define GFX_CSKIN_RING_SEG (1536u << 10)

/* T-V3b submit CPU path (gfx_submit.c). Each part on its own bit so one file A/Bs any of them; the per-frame debug flag
 * OSK_GFX_DBG_V3B_OFF (gpu_matrix variant v3b_off) turns all of them off for a frame = the T-V3 submit path. */
enum {
    GFX_V3B_BUILDER = 1u,     /* per-draw block: T-V3b NEON builder (else the T-V3 one) */
    GFX_V3B_BLOCK_CACHE = 2u, /* blocks built once per (world, mesh, governor scale) run in key-build order into cached
                                 memory; the draw loop copies them into the default uniform buffer */
    GFX_V3B_PREFETCH = 4u,    /* PLD hints in the key-build pass and the draw loop */
    GFX_V3B_LOD_CPU = 8u,     /* per-mesh LOD ranges read from the cached CPU copy, not the CDRAM payload */
    GFX_V3B_ALL = 15u
};

/* T-LIGHTSETS: frame-block copies (1 KiB) per frame at most; with light_sets.txt on the frame ring grows by as much */
#ifdef OSK_MANY_LIGHTS
#define GFX_LSET_BLOCKS 250u
#else
#define GFX_LSET_BLOCKS 200u /* = OSK_LSET_MAX: Dragonsreach uses up to ~130 (HOST) */
#endif

/* T-M2 static instancing (gfx_submit.c): default max triangles per instance; instance blocks leave at least
 * GFX_INST_RING_RESERVE bytes of the frame ring for later users (text: ~123 KB); at most GFX_INST_RUN_MAX instances per
 * sceGxmDrawInstanced (<= 49,152 indices at 256 triangles). Needs the T-V3b block cache (GFX_V3B_BLOCK_CACHE). */
#define GFX_INST_DEFAULT_TRIS 256u
#define GFX_INST_RING_RESERVE (128u << 10)
#define GFX_INST_RUN_MAX 64u

extern GfxState g_gfx;

/* Program for a submesh this frame: palette variant once its palette texture is bound, else the point-light
 * variant when a frame point light reaches the draw (gfx_submit.c draw_point_lit, T-E6), else the base program. */
static inline int gfx_sub_program(const GfxSubDraw *d, int pl_active) {
    /* texture-gated variant: palette effect (layer[0] = palette) or T-CHARS2 eye (layer[3] = eye cube map) */
    if (d->program_pal >= 0 && d->layer[d->xtex == GFX_XTEX_EYE ? 3 : 0]) return d->program_sum > 0 && g_gfx.sum_ok ? d->program_sum : d->program_pal;
    return (pl_active && d->program_pl >= 0) ? d->program_pl : d->program;
}
static inline int gfx_sort_legacy(void) { return g_gfx.sort_legacy; }

/* submit/text internals */
void gfx_state_reset(void);
void gfx_clear_screen(void);
void gfx_unseen_begin(void);
void gfx_fade_screen(void);
void gfx_gamma_screen(f32 gamma, int back);
int gfx_text_init(void);
u32 gfx_ui_image_kb(void); /* T-VMEM: GPU memory of the UI images (osk_gfx_ui_image), KB */
int gfx_ui_image_of(const GfxMem *m, u32 w, u32 h); /* RGBA8, w a multiple of 8; osk_gfx_ui_image_free frees m */
void gfx_localmap_render(void);
int gfx_localmap_image(void);
void gfx_localmap_bind_fog(void);
/* Real-time directional shadow map + dynamic macro sun-visibility map (gfx_shadow.c). */
int gfx_shadow_init(void);
void gfx_shadow_shutdown(void);
void gfx_submit_shutdown(void);
u32 gfx_release_frame(void);     /* gfx_gxm.c: fence stamp for memory released now (deferred frees, material blocks) */  /* light-box cache + scratch */
void gfx_text_shutdown(void);    /* T-RT UI recording buffer */
void gfx_post_init(void); /* gfx_post.c: radial blur, blur */
void gfx_post_shutdown(void);
int gfx_post_wanted(void);
void gfx_post_copy(void);
void gfx_post_mix(void);
int gfx_save_picture_wanted(void);
void gfx_save_picture_copy(void);
void gfx_blood_draw(void);
void gfx_glow_set(const OskFrameView *view, const OskDrawList *list); /* with gfx_shadow_set_inputs, for this frame */
void gfx_glow_render(void);      /* before the main scene */
void gfx_glow_mix(void);         /* at its end */
void gfx_through_items(const OskFrameView *view, const OskDrawList *list); /* gfx_submit.c: draws only those */
void gfx_localmap_shutdown(void); /* local / world map pictures + render target */
int gfx_rt_render_side(void);    /* gfx_rt.c: caller owns the open scene (render thread, or no T-RT) */
void gfx_shadow_set_inputs(const OskFrameView *view, const OskDrawList *list);
void gfx_shadow_render(void);
struct OskShFrame;
void gfx_shadow_fill_frame(struct OskShFrame *f, const OskFrameView *v);
void gfx_shadow_bind_textures(void);
int gfx_shadow_active(void);
u32 gfx_shadow_headroom_kb(void);
int gfx_shadow_sphere_in_box(f32 world_x, f32 world_y, f32 world_z, f32 r); /* world position (not camera-relative) */
int gfx_sunmap_sphere_in_box(f32 world_x, f32 world_y, f32 r);
void gfx_text_flush(void);
void gfx_text_begin_frame(void);
int gfx_text_record_begin(void);
void gfx_text_record_end(void);
void gfx_set_program(int idx);
/* E5: texture descriptor table walk for debug sampling variants (gfx_resource.c). */
void gfx_textures_set_lod_bias(int on);
/* E5: adds live texture/mesh/terrain/material-page counts and sizes to *a (gfx_resource.c). */
void gfx_resource_audit(OskGfxAudit *a, int log_details);

#endif
