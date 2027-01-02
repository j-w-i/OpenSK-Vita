/* Draw-list submission: radix sort by sort_key, redundant state filtering, per-draw uniforms written
 * straight into the reserved default uniform buffer at cached offsets. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <psp2/io/fcntl.h>

#include "core/fidelity.h"
#include "gfx_internal.h"
#include "core/jobs.h"
#include "gfx/gfx_drawblock.h"
#include "gfx/gfx_luma.h"
#include "gfx/gfx_gamma.h"
#include "gfx/gfx_actorshade.h"
#include "gfx/gfx_cpuskin.h"
#include "gfx/gfx_merge.h"
#include "gfx/gfx_governor.h"
#include "gfx/gfx_lightset.h"
#include "gfx/gfx_meshlod.h"
#include "asset/fx_clear.h"
#include "asset/fx_trim.h"
#include "asset/mesh_runs.h"
#include "asset/skin_view.h"
#include "gfx/gfx_sort.h"
#include "gfx/gfx_unseen.h"
#include "shaders/shader_abi.h"
#include "world/synth_mesh.h"

#include <osk/sunshade.h>

#define GFX_MAX_DRAWS 16384
_Static_assert(GFX_MAX_DRAWS <= OSK_SORT_MAX, "osk_sort_keys scratch");

GfxExtraStats g_gfx_extra, g_gfx_extra_building, g_gfx_extra_pub;
const OskGfxExtraStats *osk_gfx_extra_stats(void) {
    static OskGfxExtraStats out;
    out.skipped_submeshes = g_gfx_skipped_submeshes;
    out.fp_draws = g_gfx_extra_pub.fp_draws;
    out.decal_draws = g_gfx_extra_pub.decal_draws;
    out.precip_draws = g_gfx_extra_pub.precip_draws;
    out.membrane_draws = g_gfx_extra_pub.membrane_draws;
    out.unseen = g_gfx_extra_pub.unseen;
    out.clouds = g_gfx_extra_pub.clouds, out.clouds_us = g_gfx_extra_pub.clouds_us;
    out.clouds_new_us = g_gfx_extra_pub.clouds_new_us, out.clouds_cut = g_gfx_extra_pub.clouds_cut;
    out.shine_draws = g_gfx_extra_pub.shine_draws;
    out.sky_draws = g_gfx_extra_pub.sky_draws;
    out.skinned_draws = g_gfx_extra_pub.skinned_draws;
    out.translucent_draws = g_gfx_extra_pub.translucent_draws;
    out.point_lights = g_gfx_extra_pub.point_lights;
    out.pl_draws = g_gfx_extra_pub.pl_draws;
    out.mesh_lod_draws[0] = g_gfx_extra_pub.mesh_lod_draws[0];
    out.mesh_lod_draws[1] = g_gfx_extra_pub.mesh_lod_draws[1];
    out.mesh_lod_tris_saved = g_gfx_extra_pub.mesh_lod_tris_saved;
    out.ub_binds = g_gfx_extra_pub.ub_binds;
    out.ub_reuses = g_gfx_extra_pub.ub_reuses;
    out.matanim_evals = g_gfx_extra_pub.matanim_evals; /* T-FXANIM */
    out.matanim_live = gfx_matanim_live();
    out.terrain_draws = g_gfx_extra_pub.terrain_draws;
    out.terrain_tex_binds = g_gfx_extra_pub.terrain_tex_binds;
    gfx_matblock_stats(&out.mat_blocks_unique, &out.mat_block_refs, NULL, NULL);
    out.sort_us = g_gfx_extra_pub.sort_us;
    out.prep_us = g_gfx_extra_pub.prep_us;
    memcpy(out.step_us, g_gfx_extra_pub.step_us, sizeof out.step_us);
    out.blk_builds = g_gfx_extra_pub.blk_builds;
    out.inst_draws = g_gfx_extra_pub.inst_draws;
    out.inst_items = g_gfx_extra_pub.inst_items;
    out.draw_us = g_gfx_extra_pub.draw_us;
    out.scene_ms = g_gfx_extra_pub.scene_ms;
    out.debug_flags = g_gfx_extra_pub.debug_flags;
    out.dbg_skipped_draws = g_gfx_extra_pub.dbg_skipped;
    out.wait_begin_us = g_gfx_extra_pub.wait_begin_us;
    out.wait_end_us = g_gfx_extra_pub.wait_end_us;
    out.stall_us = g_gfx_extra_pub.stall_us;
    out.stall_chunks = g_gfx_extra_pub.stall_chunks;
    out.stall_gpu_done = g_gfx_extra_pub.stall_gpu_done;
    out.max_chunk_us = g_gfx_extra_pub.max_chunk_us;
    out.gpu_busy_at_submit = g_gfx_extra_pub.gpu_busy_at_submit;
    out.programs_created = g_gfx_programs_created;
    out.program_us = g_gfx_program_us;
    out.dbg_extra_draws = g_gfx_extra_pub.dbg_extra_draws;
    out.split_unique_verts = g_gfx.split_unique_verts;
    out.split_extra_verts = g_gfx.split_extra_verts;
    out.lodblk_lod_draws = g_gfx_extra_pub.lodblk_lod_draws;
    out.lodblk_tris_saved = g_gfx_extra_pub.lodblk_tris_saved;
    out.gov = g_gfx_extra_pub.gov;
    out.at_depth_draws = g_gfx_extra_pub.at_depth_draws;
    out.at_colour_draws = g_gfx_extra_pub.at_colour_draws;
    out.nm_far_draws = g_gfx_extra_pub.nm_far_draws;
    out.at_solid_draws = g_gfx_extra_pub.at_solid_draws;
    out.par_prep = g_gfx_extra_pub.par_prep;
    out.par_mismatch = g_gfx_extra_pub.par_mismatch;
    out.lod_range_draws = g_gfx_extra_pub.lod_range_draws;
    out.lod_range_tris_skipped = g_gfx_extra_pub.lod_range_tris_skipped;
    out.run_draws = g_gfx_extra_pub.run_draws;
    out.run_out_draws = g_gfx_extra_pub.run_out_draws;
    out.run_tris_skipped = g_gfx_extra_pub.run_tris_skipped;
    out.lod_cut_draws = g_gfx_extra_pub.lod_cut_draws;
    out.particle_draws = g_gfx_extra_pub.particle_draws;
    out.particles_drawn = g_gfx_extra_pub.particles_drawn;
    out.particle_ring_fail = g_gfx_extra_pub.particle_ring_fail;
    out.sun_shade_draws = g_gfx_extra_pub.sun_shade_draws;
    out.sun_shade_blocks = g_gfx_extra_pub.sun_shade_blocks;
    out.sun_vert_draws = g_gfx_extra_pub.sun_vert_draws;
    out.cpu_skin_draws = g_gfx_extra_pub.cpu_skin_draws;
    out.cpu_skin_verts = g_gfx_extra_pub.cpu_skin_verts;
    out.cpu_skin_us = g_gfx_extra_pub.cpu_skin_us;
    out.cpu_skin_fallback = g_gfx_extra_pub.cpu_skin_fallback;
    out.cpu_skin_ring_kb = g_gfx.cskin_peak >> 10;
    out.actor_pl_culled = g_gfx_extra_pub.actor_pl_culled;
    out.fast_frag_draws = g_gfx_extra_pub.fast_frag_draws;
    out.pl1_draws = g_gfx_extra_pub.pl1_draws;
    out.plv_draws = g_gfx_extra_pub.plv_draws;
    out.foliage_nosoft_draws = g_gfx_extra_pub.foliage_nosoft_draws;
    out.merged_draws_saved = g_gfx_extra_pub.merged_draws_saved;
    out.spec_dropped_draws = g_gfx_extra_pub.spec_dropped_draws;
    out.lset_lights = g_gfx_extra_pub.lset_lights;
    out.lset_sets = g_gfx_extra_pub.lset_sets;
    out.lset_blocks = g_gfx_extra_pub.lset_blocks;
    out.lset_lit = g_gfx_extra_pub.lset_lit;
    out.lset_boxes = g_gfx_extra_pub.lset_boxes;
    out.lset_px = g_gfx_extra_pub.lset_px;
    out.flips_missed = g_gfx_extra_pub.flips_missed;
    out.flip_late_us = g_gfx_extra_pub.flip_late_us;
    out.gov_budget_ms = g_gfx_extra_pub.gov_budget_ms;
    out.shadow_draws = g_gfx_extra_pub.shadow_draws;
    out.shadow_tris = g_gfx_extra_pub.shadow_tris;
    out.shadow_us = g_gfx_extra_pub.shadow_us;
    return &out;
}

static int s_shine_off, s_shine_verts; /* s_shine_verts: only its vertices' work, every pixel turned away (measuring) */
void osk_gfx_set_shine(int on) { s_shine_off = !on, s_shine_verts = on == 2; }
static u64 s_keys[2][GFX_MAX_DRAWS];
static u16 s_idx[2][GFX_MAX_DRAWS];

/* Cache-line-packed per-draw-list-item prep state (replaces 31 separate static arrays to avoid 4-way L1 set thrashing
 * and cross-core false sharing across par_a / par_b / prep_finish / draw loop; 64 B on 32-bit ARM = 2 L1 lines). */
#define PLV_EFFECT_PX 2          /* PrepItem.plv of an effect lit per pixel (gfx_program_plx) */
#define EFFECT_PX_EDGE 0.6f      /* an effect whose triangles are longer than this share of its lamps' reach is lit per pixel */
typedef struct PrepItem {
    /* Line 0 (bytes 0..31 on ARM): hot draw-loop + pass A/B fields */
    GfxMeshObj *mesh_of;
    const GfxSubDraw *sub_of;
    f32 rpx;
    u32 tris;
    u16 blk_of;
    u16 fade;
    u16 cskin_job_of;
    s16 prog_of;
    u8 lod;
    u8 pf;
    u8 pl;
    u8 lset;
    u8 plv;
    u8 inst;
    u8 nosh;
    u8 cut_item;
    /* Line 1 (bytes 32..63 on ARM): pass A/B auxiliary fields */
    OskLsetKey lkey;
    f32 lpx;
    f32 k;
    u16 lbox_of;
    s16 cskin_prog;
    u8 pl_spot;
    u8 at;
    u8 nospec;
    u8 shi;
    u8 pl_shed;
    u8 scale;
    u8 nm;
    u8 no_nmtilt;
    u8 pcache_miss;
    u8 snow;
    u8 snow_blk;
    u8 actor_pl_culled;
    u8 water_mode;
    u8 zero_sun : 1;
    u8 out : 1; /* none of it is in the view (asset/mesh_runs.h) */
    u8 two : 1; /* a body's piece with GfxSubDraw.at_two */
    u8 inside : 1; /* the sphere around its mesh lies inside the view: drawn whole */
} __attribute__((aligned(64))) PrepItem;
static PrepItem s_pi[GFX_MAX_DRAWS] __attribute__((aligned(64)));
static const PrepItem k_pi_zero = {
    .rpx = -1.0f,
    .fade = 255u,
    .prog_of = -1,
    .lpx = -1.0f,
    .cskin_prog = -1,
    .scale = 255u,
};
/* T-LIGHTSETS (gfx/gfx_lightset.h): this frame's lights, the point-lit draw cap, and per draw-list item its light set
 * (key, set by pass A's workers), the set's number (game thread) and its projected radius (px, < 0 = no light reaches it) */
static OskLightSets s_ls;
static OskLightSetTable s_lst;
static OskLightCap s_lcap;
extern u32 g_gfx_skin_compact_off;
static int s_lset_on = 1; /* osk_gfx_set_light_sets */
static OskLightBoxCache s_lbox; /* boxes around the triangles of large submeshes (gfx_lightbox.h) */
void gfx_submit_shutdown(void) { osk_lbox_free(&s_lbox); }
static int s_lbox_ok;
#define LBOX_WANT 0xFFFFu

/* OskDrawItem.bones shares its word with lod_cut (LOD blocks, lod != 0) and particles (OSK_SYNTH_PARTICLE): only a
 * skinned mesh's full-detail item carries a bone palette there. Every "is this a skinned draw" test goes through this;
 * tests that reject all three union members at once (instancing, merging) keep the raw `!it->bones`. */
static inline int is_skinned_item(const OskDrawItem *it, const GfxMeshObj *m) {
    return m && m->layout == GFX_VL_SKINNED && it->bones != NULL && it->lod == 0;
}
static OskMeshLodCache s_lod_cache;
/* T-SPIKE frame-cost governor (gfx/gfx_governor.h): per draw-list item projected radius (px, < 0 = not eligible),
 * triangles it draws, and draw scale (255 = as is, 1..254 = shrunk; culled items never reach the draw loop) */
static OskGov s_gov;
static int s_gov_ready, s_gov_enabled = 1;
static f32 s_gov_start_ms; /* gov_load's budget: GPU benchmarks (no vblank wait) run open loop at it */
/* T-V3b: per draw-list item, its mesh and submesh (looked up once, in pass A; NULL = not drawable) and 1 + the index of
 * its cached per-draw vertex block (0 = built at draw time); the blocks of this frame (cached memory, one per
 * (world, mesh, governor scale) run in producer order: the producer emits a ref's submeshes together). */
#define GFX_BLK_MAX 4096u
static f32 s_blk[GFX_BLK_MAX][OSK_D_COUNT_EYE * 4] __attribute__((aligned(16)));
static u32 s_v3b; /* GFX_V3B_* parts active this frame */
/* T-M2: per draw-list item, an instancing candidate (cached block, twin program, <= max tris; its key's low 24 bits are
 * mesh | submesh | LOD level so a group is adjacent after the sort) */
static int s_inst_on = 1; /* osk_gfx_set_instancing */
/* T-ALPHA (gfx.h osk_gfx_set_at_prepass / _at_order / _nm_lod): live switches, per draw-list item "use the per-vertex lit
 * twin" (normal-map program LOD), and per sorted position of the alpha-test run the depth pre-pass decision of phase 1
 * that phase 2 (colour) repeats: mode, instanced run length, the colour twin, the run's per-instance block buffer. */
static int s_at_prepass, s_at_order; /* pre-pass 0 off, 1 late, 2 early */
static int s_at_solid;               /* OSK_MAT_AT_SOLID submeshes opaque: 0 off, 1 same image, 2 material program */
static f32 s_nm_lod_px;
/* T-LODHOLE: per draw-list item, an object LOD block draw with a cell cut (OskDrawItem.lod_cut): drawn with the cut
 * program twin, its per-draw block built at draw time (uDraw[10], never cached, never instanced) */
#define DRAW_SPANS_MAX 16u
static OskRunSpan s_draw_span[DRAW_SPANS_MAX]; /* the index ranges of the draw abi_draw is about to make (asset/mesh_runs.h) */
static u32 s_draw_spans;                       /* 0 = all of it */
static OskRunView s_sides;                     /* this frame's view */
static u8 s_cut_off;                           /* the last frames were held up by the CPU, not by the GPU: everything as without cutting */
static u16 s_draw_fade = 255;     /* active dither fade value for abi_draw */
static u8 s_gov_drop[GFX_MAX_DRAWS];
static u8 s_gov_fade[GFX_MAX_DRAWS];
#define GOV_VIS_SETS 4096u
#define GOV_VIS_WAYS 4u     /* 16,384 slots (4-way set-associative LRU): zero hash collisions -> nothing ever stuck in fade! */
#define GOV_FADE_FRAMES 12u /* 0.20 s crisp smooth IGN fade-in, then 100% solid opaque forever */
typedef struct GovVisSlot {
    u32 key;
    u32 last_seen;    /* frame+1 when last drawn visible */
    u32 last_drop;    /* frame+1 when last dropped by governor */
    u32 appear_frame; /* frame+1 when object began IGN fade-in; 0 = solid opaque; GOV_FO_BIT | frame+1: fading out */
} GovVisSlot;
/* A visible small/medium object the governor drops dissolves out over GOV_FADE_OUT_FRAMES instead of vanishing in one
 * frame (Skyrim fades objects out as well as in). Short on purpose: the governor drops to save GPU time, and a fade
 * keeps paying for the draw until it ends. */
#define GOV_FADE_OUT_FRAMES 8u
#define GOV_FO_BIT 0x80000000u
static GovVisSlot s_gov_vis[GOV_VIS_SETS][GOV_VIS_WAYS];
static GovVisSlot s_gov_vis_snap[GOV_VIS_SETS][GOV_VIS_WAYS];
static f32 s_gov_vis_cam[3];
static u32 s_gov_vis_grace_until;
static u32 s_gov_active_fades;
static u32 s_gov_drop_until;
static int s_gov_vis_init;
/* T-NEON: CPU-skinned submesh jobs for this frame (pre-skinned on job workers into g_gfx.cskin_seg, each with its own
 * uDraw[8] block built from its dynamic out_pos_scale). Separate from s_blk so static block runs stay untouched. */
#define GFX_CSKIN_MAX 1024u
typedef struct CpuSkinJob {
    u16 item_idx;
    void *dst_vb;
    u8 skin_tangent;
    u8 has_hair_tint;
    f32 hair_tint[3];
} CpuSkinJob;
static CpuSkinJob s_cskin_jobs[GFX_CSKIN_MAX];
static f32 s_cskin_blk[GFX_CSKIN_MAX][OSK_D_COUNT * 4] __attribute__((aligned(16)));
/* T-SNOW (osk/snow.h): the ramps given by osk_gfx_set_snow; per draw-list item its 1 + ramp index (0 = no snow), and the
 * same where the program it draws with is a snow twin (its cached block's row 8 is then the snow row, not the eye) */
static const f32 (*s_snow_ramp)[4];
static u32 s_snow_n;
static OskGpuTexture s_snow_noise;
void osk_gfx_set_snow_noise(OskGpuTexture t) { s_snow_noise = t; }
static OskGpuTexture s_snow_glow;
void osk_gfx_set_snow_glow(OskGpuTexture t) { s_snow_glow = t; }
enum { GFX_AT_NONE = 0, GFX_AT_FULL = 1, GFX_AT_SPLIT = 2, GFX_AT_SPLIT_INST = 3 };
static u8 s_at_mode[GFX_MAX_DRAWS], s_at_run[GFX_MAX_DRAWS];
static s16 s_at_cp[GFX_MAX_DRAWS];
static void *s_at_buf[GFX_MAX_DRAWS];
static u16 s_state_or; /* GFX_ST_* ORed into every draw's state (the depth pre-pass colour pass) */
/* debug flags whose program swaps / extra draws the depth pre-pass does not combine with (it is off for those frames) */
#define GFX_AT_PREPASS_DBG_OFF                                                                                        \
    (OSK_GFX_DBG_FLAT_FRAG | OSK_GFX_DBG_NO_DISCARD | OSK_GFX_DBG_UNLIT_FRAG | OSK_GFX_DBG_NO_NORMALMAP |              \
     OSK_GFX_DBG_NO_SPECULAR | OSK_GFX_DBG_TERRAIN_1LAYER | OSK_GFX_DBG_VS_LEGACY | OSK_GFX_DBG_DRAW_DUP |             \
     OSK_GFX_DBG_DRAW_SPLIT | OSK_GFX_DBG_DRAW_CPU_PAD)

void osk_gfx_set_mesh_lod(f32 px) { g_gfx.mesh_lod_px = px > 0.0f ? px : 0.0f; }
void osk_gfx_set_actor_lod(f32 px) { g_gfx.actor_lod_px = px > 0.0f ? px : 0.0f; }
void osk_gfx_set_lodblk_lod(f32 px) { g_gfx.lodblk_lod_px = px > 0.0f ? px : 0.0f; }
void osk_gfx_set_governor(int on) { s_gov_enabled = on != 0; }
void gfx_governor_again(void) { s_gov_ready = 0; } /* by the configuration as it is now */
void osk_gfx_set_light_sets(int on) { s_lset_on = on != 0; }
void osk_gfx_set_snow(const f32 (*ramp)[4], u32 count) {
    s_snow_ramp = ramp;
    s_snow_n = ramp ? count : 0;
    static u8 s_warm;
    if (s_snow_n && !s_warm) {
        s_warm = 1;
        gfx_programs_prewarm_snow();
    }
}
void osk_gfx_set_instancing(int on) { s_inst_on = on != 0; }
void osk_gfx_set_at_prepass(int mode) { s_at_prepass = mode < 0 ? 0 : (mode > 2 ? 2 : mode); }
void osk_gfx_set_at_order(int on) { s_at_order = on != 0; }
void osk_gfx_set_at_solid(int mode) { s_at_solid = mode < 0 ? 0 : (mode > 2 ? 2 : mode); }
void osk_gfx_set_nm_lod(f32 px) { s_nm_lod_px = px > 0.0f ? px : 0.0f; }
void osk_gfx_set_actor_pl_cull(int on) { g_gfx.actor_pl_cull = on != 0 ? 1u : 0u; }
void osk_gfx_set_cpu_skin(int on) { g_gfx.cpu_skin = (on != 0 && g_gfx.cskin_base != NULL) ? 1u : 0u; }
void osk_gfx_set_fast_frag(int on) { g_gfx.fast_frag = on != 0 ? 1u : 0u; }
void osk_gfx_set_pl1_spec(int on) { g_gfx.pl1_spec = on != 0 ? 1u : 0u; }
void osk_gfx_set_tree_shade(int on) { g_gfx.tree_shade = on != 0; }
void osk_gfx_set_foliage_nosoft(int on) { g_gfx.foliage_nosoft = on != 0 ? 1u : 0u; }
void osk_gfx_set_mesh_runs(int on) { g_gfx.mesh_runs = on ? 15u : 0u; }
void osk_gfx_set_inst_merge(int on) {
    g_gfx.inst_merge = on != 0 ? 1u : 0u;
    g_gfx.inst_max_tris = g_gfx.inst_merge ? 2048u : GFX_INST_DEFAULT_TRIS;
}
void osk_gfx_set_spec_dist(f32 dist) { g_gfx.spec_dist = dist > 0.0f ? dist : 0.0f; }
void osk_gfx_talpha_defaults(void) {
    s_at_prepass = g_gfx.at_prepass_def;
    s_at_order = g_gfx.at_order_def;
    s_nm_lod_px = g_gfx.nm_lod_px_def;
    s_at_solid = g_gfx.at_solid_def;
}

/* This frame's look of a body that its material does not have (OskBodyLook), NULL = none. */
static const OskBodyLook *s_looks;
static inline const OskBodyLook *look_of(u32 i) { return (s_pi[i].fade & OSK_FADE_LOOK) && s_looks ? &s_looks[s_pi[i].fade >> 11] : NULL; }
/* T-ALPHA: the submesh's alpha test never discards and the switch is on -> opaque pass, non-discard program */
static inline int at_two_on(u32 i, const GfxSubDraw *d) { /* drawn in two steps this frame (GfxSubDraw.at_two) */
    return d->at_two && s_pi[i].two && !s_pi[i].nm && s_at_solid == 2 && (s_pi[i].fade & 0xFFu) == 255u && !(s_pi[i].fade & OSK_FADE_LOOK);
}
static inline int at_solid_on(u32 i, const GfxSubDraw *d) {
    return s_at_solid && d->program_solid > 0 && !(s_pi[i].fade & OSK_FADE_LOOK) && (!d->at_two || at_two_on(i, d));
}

/* Compact direct-mapped cache for item_prog_q() (4 KB in L1) so prep_b skips probing up to 15 scattered 4 KB twin
 * tables per draw. Key packs every input bit losslessly into 32 bits; global flags invalidate via O(1) gen bump.
 * Read-only during par_b (workers set s_pi[i].pcache_miss); populated serially on the render thread in prep_b_finish
 * or lazy==1 so frames 2+ get ~99.9% L1 hits across all 32-item grains with zero locks and zero stack memset. */
enum { PROG_CACHE_SIZE = 512u, PROG_CACHE_MASK = PROG_CACHE_SIZE - 1u };
typedef struct ProgCacheEntry {
    u32 key;
    s16 prog;
    u16 gen;
} ProgCacheEntry;
static ProgCacheEntry s_pcache[PROG_CACHE_SIZE];
static u16 s_pcache_gen = 1u;
static u8 s_pcache_gflags = 0xFFu;

static inline void pcache_sync_globals(int zero_sun) {
    const u8 gf = (u8)((g_gfx.fast_frag ? 1u : 0u) | (g_gfx.pl1_spec ? 2u : 0u) |
                       (g_gfx.foliage_nosoft ? 4u : 0u) | (g_gfx_skin_compact_off ? 8u : 0u) |
                       (zero_sun ? 16u : 0u));
    if (gf != s_pcache_gflags) {
        s_pcache_gflags = gf;
        if (++s_pcache_gen == 0u) {
            memset(s_pcache, 0, sizeof s_pcache);
            s_pcache_gen = 1u;
        }
    }
}

static inline int item_prog_ckey(u32 i, const GfxSubDraw *d, int *out_p, u32 *out_at1, u32 *out_stier, u32 *out_fol,
                                 u32 *out_dith, u32 *out_nmt, u32 *out_shi, u32 *out_key) {
    int p = gfx_sub_program(d, s_pi[i].pl);
    if (p < 0) return 0;
    u32 at1 = 0u;
    if (at_solid_on(i, d)) { /* T-ALPHA: alpha test that never discards */
        if (s_at_solid == 2) {
            p = (s_pi[i].pl && d->program_solid_pl > 0 ? d->program_solid_pl : d->program_solid) - 1;
            if (p < 0) return 0;
        } else {
            at1 = 1u;
        }
        if (d->at_two) at1 = 1u; /* its program keeps the opacity where the depth step looks for it */
    }
    u32 stier = (d->bone_count && !g_gfx_skin_compact_off)
                          ? (d->bone_count <= 1u ? 1u : d->bone_count <= 4u ? ((d->max_weights && d->max_weights <= 2u) ? 2u : 3u) : d->bone_count <= 24u ? 4u : 0u)
                          : 0u;
    if (d->edge) stier = stier ? 5u : 6u; /* 5: and the twin for 24 bones */
    const u32 fol_ns = (g_gfx.foliage_nosoft && d->no_soft_light) ? 1u : 0u;
    const u32 dither = ((s_pi[i].fade & 0xFFu) < 255u) ? 1u : 0u;
    const u32 nmtilt = (d->nm_tilt && !s_pi[i].no_nmtilt) ? 1u : 0u;
    const u32 shi = (!s_pi[i].nosh && s_pi[i].shi) ? 1u : 0u;
    *out_p = p;
    *out_at1 = at1;
    *out_stier = stier;
    *out_fol = fol_ns;
    *out_dith = dither;
    *out_nmt = nmtilt;
    *out_shi = shi;
    *out_key = ((u32)p) | (at1 << 11) | ((u32)(s_pi[i].nm != 0 || s_pi[i].plv == PLV_EFFECT_PX) << 12) | ((u32)(s_pi[i].plv != 0) << 13) |
               ((u32)(s_pi[i].nospec != 0) << 14) | ((u32)(s_pi[i].cut_item != 0) << 15) | (fol_ns << 16) |
               ((u32)(s_pi[i].pl & 0xFu) << 17) | ((u32)(s_pi[i].pl_spot != 0) << 21) |
               ((u32)(s_pi[i].snow != 0) << 22) | ((u32)(s_pi[i].nosh & 7u) << 23) | (stier << 26) |
               (dither << 29) | (nmtilt << 30) | (shi << 31);
    return 1;
}

static inline void pcache_store_item(u32 i, const GfxSubDraw *d, int prog) {
    int bp;
    u32 at1, stier, fol_ns, dither, nmtilt, shi, ckey;
    if (!d || !item_prog_ckey(i, d, &bp, &at1, &stier, &fol_ns, &dither, &nmtilt, &shi, &ckey) || (u32)bp >= 2048u) return;
    const u32 gslot = (ckey ^ (ckey >> 9) ^ (ckey >> 18)) & PROG_CACHE_MASK;
    s_pcache[gslot].key = ckey;
    s_pcache[gslot].prog = (s16)prog;
    s_pcache[gslot].gen = s_pcache_gen;
}

/* Program a draw-list item draws with this frame: gfx_sub_program, then (T-ALPHA) the per-vertex lit twin when the
 * normal-map program LOD picked it in pass A. */
static inline int item_prog_q(u32 i, const GfxSubDraw *d, int lazy) {
    if (s_pi[i].water_mode) {
        int wp = gfx_sub_program(d, 0);
        if (wp < 0) return -1;
        int wt = gfx_program_water_q(wp, (int)s_pi[i].water_mode - 1, lazy);
        if (wt == -2) return -2;
        return wt >= 0 ? wt : wp;
    }
    int p;
    u32 at1, stier, fol_ns, dither, nmtilt, shi, ckey;
    if (!item_prog_ckey(i, d, &p, &at1, &stier, &fol_ns, &dither, &nmtilt, &shi, &ckey)) return -1;
    const int cacheable = ((u32)p < 2048u);
    u32 gslot = 0u;
    if (cacheable) {
        gslot = (ckey ^ (ckey >> 9) ^ (ckey >> 18)) & PROG_CACHE_MASK;
        if (s_pcache[gslot].gen == s_pcache_gen && s_pcache[gslot].key == ckey) return s_pcache[gslot].prog;
    }
    if (at1) {
        int dp, cp, r = gfx_program_at_split_q(p, &dp, &cp, lazy);
        if (r == -2) return -2; /* T-CPU60: twin not resolved yet (job worker) */
        if (r) p = cp;
    }
    if (s_pi[i].nm) {
        int f = gfx_program_nm_far_q(p, lazy);
        if (f == -2) return -2;
        if (f >= 0) p = f;
    }
    if (s_pi[i].plv) { /* T-LIGHTSETS: after the far LOD, whose lit_pl4 program is per vertex already */
        int pv = -1;
        if (s_pi[i].plv == PLV_EFFECT_PX) {
            pv = gfx_program_plx_q(p, lazy);
            if (pv == -2) return -2;
            const int few = pv >= 0 ? gfx_program_plx_few_q(pv, (u32)__builtin_popcount(s_pi[i].pl), lazy) : -1;
            if (few == -2) return -2;
            if (few >= 0) pv = few;
        }
        if (pv < 0) pv = gfx_program_plv_q(p, lazy);
        if (pv == -2) return -2;
        if (pv >= 0) p = pv;
    }
    if (s_pi[i].nospec) { /* T-NEON2 (Plan #7, spec_dist.txt): drop sun specular on distant static meshes */
        int ns = gfx_program_no_spec_q(p, lazy);
        if (ns == -2) return -2;
        if (ns >= 0) p = ns;
    }
    if (s_pi[i].cut_item) { /* T-LODHOLE: no twin (e.g. a water shape of the block) = drawn whole (doubled, never a hole) */
        int c = gfx_program_cut_q(p, lazy);
        if (c == -2) return -2;
        if (c >= 0) p = c;
    }
    if (fol_ns) { /* T-NEON2 (Plan #5): foliage_v without soft-light wrap */
        int fn = gfx_program_foliage_nosoft_q(p, lazy);
        if (fn == -2) return -2;
        if (fn >= 0) p = fn;
    }
    /* T-NEON2 (Plan #5): single-light _pl1 twin. The base program reads lights 0..pl_n-1 (pl4 4, litnm pl2 2), so a
     * single light it would not have read (litnm and light 2 or 3) keeps the base program: same image as off. */
    if (g_gfx.pl1_spec && s_pi[i].pl && !(s_pi[i].pl & (s_pi[i].pl - 1u))) {
        const GfxProgram *gp = gfx_program(p);
        if (gp && s_pi[i].pl < (1u << gp->pl_n)) {
            int p1 = gfx_program_pl1_q(p, lazy);
            if (p1 == -2) return -2;
            if (p1 >= 0) p = p1;
        }
    }
    if (g_gfx.fast_frag) { /* T-NEON: trimmed *_fast_f normal-map fragment twins */
        int ff = gfx_program_fast_frag_q(p, lazy);
        if (ff == -2) return -2;
        if (ff >= 0) p = ff;
    }
    if (s_pi[i].snow) { /* T-SNOW: last, so it replaces whichever program the switches above chose */
        int sn = gfx_program_snow_q(p, lazy);
        if (sn == -2) return -2;
        if (sn >= 0) p = sn;
    }
    if (s_pi[i].nosh >= 3u) { /* Distant LOD outside 8x8-cell uSunMap: drop vertex tex2Dlod(uSunMap) */
        const GfxProgram *gp = gfx_program(p);
        if (gp && !gp->is_lodsnowpx) {
            int nsm = gfx_program_nosm_q(p, lazy);
            if (nsm == -2) return -2;
            if (nsm >= 0) p = nsm;
        }
    } else if (s_pi[i].nosh == 2u) { /* Out-of-shadow-box / interior / night skinned actor: drop vertex tex2Dlod + exp2 too! */
        int sn = gfx_program_skin_nosh_q(p, lazy);
        if (sn == -2) return -2;
        if (sn >= 0) {
            p = sn;
        } else {
            int nsh = gfx_program_nosh_q(p, lazy);
            if (nsh == -2) return -2;
            if (nsh >= 0) p = nsh;
        }
    } else if (s_pi[i].nosh) { /* Out-of-shadow-box / interior / night: zero shadow ALU & texture fetches */
        int nsh = gfx_program_nosh_q(p, lazy);
        if (nsh == -2) return -2;
        if (nsh >= 0) p = nsh;
    }
    if (fol_ns) { /* the shadow-free twin of foliage_shv_v is foliage_v */
        int fn = gfx_program_foliage_nosoft_q(p, lazy);
        if (fn == -2) return -2;
        if (fn >= 0) p = fn;
    }
    if (s_pi[i].pl && !s_pi[i].pl_spot) { /* Omni lights (w==0): skip spotlight cone/sqrt divisions + unused slots */
        const int pl_mode = (s_pi[i].pl == 1u) ? 2 : ((s_pi[i].pl & ~3u) == 0 ? 1 : 0);
        int om = gfx_program_pl_omni_q(p, pl_mode, lazy);
        if (om == -2) return -2;
        if (om >= 0) p = om;
    }
    if (s_pi[i].zero_sun && s_pi[i].pl && !s_pi[i].plv && !at1) { /* Zero-sun interiors: drop dead vSunTS varying & sun lighting */
        int ns = gfx_program_nosun_q(p, lazy);
        if (ns == -2) return -2;
        if (ns >= 0) p = ns;
    }
    if (stier) { /* Compact 1/4/24-bone actor shaders */
        if (stier >= 5u) { /* soft, rim and back light */
            const int eg = gfx_program_edge_q(p, lazy);
            if (eg == -2) return -2;
            if (eg >= 0) p = eg;
        }
        const GfxProgram *gp = stier < 6u ? gfx_program(p) : NULL;
        if (gp && gp->bones.param) {
            int sc = gfx_program_skin_compact_q(p, d->bone_count, d->max_weights, lazy);
            if (sc == -2) return -2;
            if (sc >= 0) p = sc;
        }
    }
    if (dither) { /* Interleaved Gradient Noise (IGN) cross-fade at 1:1 scale */
        int dt = gfx_program_dither_q(p, lazy);
        if (dt == -2) return -2;
        if (dt >= 0) p = dt;
    }
    if (nmtilt) { /* per-vertex lit (far, or alpha-tested); last: the twins above go by the lit_* names */
        int nt = gfx_program_nmtilt_q(p, lazy);
        if (nt == -2) return -2;
        if (nt >= 0) p = nt;
    }
    if (shi) { /* strictly inside shadow box & before far fade -> -12..-34 USSE insns */
        int sh = gfx_program_shi_q(p, lazy);
        if (sh == -2) return -2;
        if (sh >= 0) p = sh;
    }
    if (cacheable) {
        if (lazy) {
            s_pcache[gslot].key = ckey;
            s_pcache[gslot].prog = (s16)p;
            s_pcache[gslot].gen = s_pcache_gen;
        } else {
            s_pi[i].pcache_miss = 1u;
        }
    }
    return p;
}
static inline int item_prog(u32 i, const GfxSubDraw *d) { return item_prog_q(i, d, 1); }

/* T-ALPHA front-to-back bands: 2 coarse distance bands (<650 u foreground vs >=650 u mid/far) preserve
 * near-over-far TBDR HSR while slashing program/texture switches (~165 -> ~115) & doubling tree instancing runs. */
static inline u32 at_band(u32 d24, f32 z_near, f32 z_range) {
    f32 dist = z_near + (f32)d24 * (1.0f / 16777215.0f) * z_range;
    if (dist < 250.0f) return 0u;
    if (dist < 500.0f) return 1u;
    if (dist < 850.0f) return 2u;
    if (dist < 1400.0f) return 3u;
    if (dist < 2400.0f) return 4u;
    return 5u;
}

/* ux0:data/opensk/gfx_governor.txt: "0" = off for the whole run, else "budget_ms [max_px [lod_max [min_px]]]" */
static void gov_load(void) {
    OskGovConfig c;
    osk_gov_defaults(&c);
    { /* T-M3: the quality profile's governor (cfg 0 = default; budget < 0 = off); gfx_governor.txt still wins */
        const OskGfxConfig *q = &g_gfx.cfg;
        if (q->gov_budget_ms != 0.0f) c.budget_ms = q->gov_budget_ms > 0.0f ? q->gov_budget_ms : 0.0f;
        if (q->gov_base_ms > 0.0f) c.base_ms = q->gov_base_ms;
        if (q->gov_max_px > 0.0f) c.max_px = q->gov_max_px;
        if (q->gov_lod_max > 0.0f) c.lod_max = q->gov_lod_max;
    }
    if (g_gfx.gov_at_us > 0.0f) c.at_us = g_gfx.gov_at_us; /* T-NEON2 (Plan #7, gov_at.txt) */
    if (g_gfx.cfg.vblank_interval > 1u) { /* a frame has that much more time, and there are fewer to react in */
        const f32 k = (f32)g_gfx.cfg.vblank_interval;
        c.busy_ms *= k, c.auto_lo *= k, c.auto_up *= 2.0f * k, c.lod_up *= 2.0f * k, c.rise_px *= k;
    }
    c.band = 0.0f; /* zero stationary zoom/dither band: governor never leaves objects frozen half-dithered! */
    SceUID fd = sceIoOpen("ux0:data/opensk/gfx_governor.txt", SCE_O_RDONLY, 0);
    if (fd >= 0) {
        char buf[96] = {0};
        sceIoRead(fd, buf, sizeof buf - 1);
        sceIoClose(fd);
        osk_gov_parse(&c, buf);
    }
    { /* gov_auto.txt: closed loop; "0" = the fixed budget, "N" = highest budget (1 = 36 model ms).
       * Default ON (28 model ms ceiling, 2.0 ms late threshold) on 60 FPS vblank 1 so the governor
       * adapts to real hardware display arrival instead of pinning at max cull/LOD on open-loop estimates. */
        char buf[24];
        snprintf(buf, sizeof buf, "%.1f 1.2", (double)g_gfx.cfg.gov_auto_ms);
        SceUID af = sceIoOpen("ux0:data/opensk/gov_auto.txt", SCE_O_RDONLY, 0);
        if (af >= 0) {
            const int n = sceIoRead(af, buf, sizeof buf - 1);
            buf[n > 0 ? n : 0] = 0;
            sceIoClose(af);
        }
        char *end = buf;
        const f32 hi = (f32)strtod(buf, &end);
        const f32 late = (f32)strtod(end, NULL); /* "N LATE": arrival this many ms after the vblank cuts detail */
        if (late > 0.0f) c.auto_late_ms = late;
        c.auto_hi = hi <= 0.0f || c.budget_ms <= 0.0f ? 0.0f : hi == 1.0f ? 36.0f : hi;
    }
    { /* gov_quick.txt "0": detail comes back in the old fixed steps (A/B) */
        SceUID qf = sceIoOpen("ux0:data/opensk/gov_quick.txt", SCE_O_RDONLY, 0);
        if (qf >= 0) {
            char b = '1';
            if (sceIoRead(qf, &b, 1) == 1 && b == '0') c.quick = 0;
            sceIoClose(qf);
        }
    }
    osk_gov_init(&s_gov, &c);
    s_gov_start_ms = c.budget_ms;
    if (c.auto_hi > 0.0f) GFX_LOGI("governor: closed loop on the display timing, budget %.1f..%.1f ms", (double)c.auto_lo, (double)c.auto_hi);
    GFX_LOGI("T-SPIKE frame-cost governor %s (budget %.1f ms, model base %.1f ms, pl %.1f us, at %.1f us, radius %.2f..%.2f px, LOD x%.2f max%s)",
             c.budget_ms > 0.0f ? "on" : "off", (double)c.budget_ms, (double)s_gov.cfg.base_ms, (double)s_gov.cfg.pl_us,
             (double)s_gov.cfg.at_us, (double)s_gov.cfg.min_px, (double)s_gov.cfg.max_px, (double)s_gov.cfg.lod_max,
             fd >= 0 ? ", gfx_governor.txt" : "");
    s_gov_ready = 1;
}

/* T-E6: per-mesh LOD level of a draw (gfx/gfx_meshlod.h), from the mesh sphere's distance and the ref's scale. */
static u32 draw_mesh_lod(const OskDrawItem *it, const GfxMeshObj *m, f32 k, f32 px) {
    return osk_meshlod_select_cached(&s_lod_cache, it->world, it->mesh, m->lod_err, m->lod_levels, k, px);
}

/* T-E6: does any frame point light reach this draw? Point-light terms are saturate(1 - d^2/r^2) (inc_common.cg,
 * inc_litnm_frag.cg), exactly 0 outside the light sphere, so a draw whose bounding sphere misses every light sphere
 * renders identically with the base program, which is 1.7-2.6x cheaper per vertex (lit_v 37 vs lit_pl4_v 96 USSE
 * instructions, foliage 67 vs 131, litnm 51/69 vs 93) and has fewer varyings (litnm_f vs litnm_pl2_f). */
/* Returns a 4-bit mask (bit l set iff frame point light l reaches the draw's bounding sphere). */
static u8 draw_point_lit(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, const OskFrameView *v, u32 nl,
                         int actor_pl_cull, u8 *actor_culled) {
    if (!nl) return 0;
    if (nl > 4u) nl = 4u;
    if (d->sphere[3] < 0.0f) {
        if (actor_pl_cull && m && m->sphere[3] > 0.0f) {
            u8 mask = osk_actor_pl_sphere_mask(m->sphere, it->world, v->point_lights, nl);
            if (!mask && actor_culled) *actor_culled = 1;
            return mask;
        }
        return (u8)((1u << nl) - 1u); /* unknown bounds (skinned, toggle off) */
    }
    f32 c[3];
    const f32 r = osk_draw_world_sphere(it->world, d->sphere, c);
    u8 mask = 0;
    for (u32 l = 0; l < nl; l++) {
        const f32 *L = v->point_lights[l];
        f32 dx = c[0] - L[0], dy = c[1] - L[1], dz = c[2] - L[2], rr = r + L[3];
        if (dx * dx + dy * dy + dz * dz < rr * rr) mask |= (u8)(1u << l);
    }
    return mask;
}

/* T-LIGHTSETS: the light set (key) of a draw. Same spheres as draw_point_lit; actors take their mesh's root sphere, so all
 * partitions of a mesh agree. A large still draw is tested against the boxes around its triangles: *box = 1 + their cache
 * slot, or LBOX_WANT when they are not built yet. */
static OskLsetKey draw_light_set(const OskLightSets *ls, const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d,
                                 f32 col0_scale, u16 *box) {
    f32 c[3], r;
    if (d->sphere[3] < 0.0f) {
        r = osk_actor_pl_sphere(m->sphere, it->world, c);
        return osk_lset_pick(ls, c, r < 0.0f ? 1e6f : r, 1, NULL);
    }
    if (it->world) {
        const f32 *W = it->world;
        c[0] = W[0] * d->sphere[0] + W[1] * d->sphere[1] + W[2] * d->sphere[2] + W[3];
        c[1] = W[4] * d->sphere[0] + W[5] * d->sphere[1] + W[6] * d->sphere[2] + W[7];
        c[2] = W[8] * d->sphere[0] + W[9] * d->sphere[1] + W[10] * d->sphere[2] + W[11];
        r = d->sphere[3] * col0_scale;
    } else {
        c[0] = d->sphere[0]; c[1] = d->sphere[1]; c[2] = d->sphere[2];
        r = d->sphere[3];
    }
    const u32 mhit = osk_lset_hits(ls, c, r);
    if (!mhit) return 0;
    if (r < OSK_LBOX_MIN_R || !s_lbox_ok) return osk_lset_pick_masked(ls, mhit, c, r, 0, NULL);
    const u32 s = osk_lbox_find(&s_lbox, it->mesh, it->submesh);
    if (s == 0xFFFFu) {
        *box = LBOX_WANT;
        return osk_lset_pick_masked(ls, mhit, c, r, 0, NULL);
    }
    *box = (u16)(1u + s);
    const OskLightBoxDraw bx = {&s_lbox.e[s].b, it->world, m->pos_scale, m->pos_bias};
    return osk_lset_pick_masked(ls, mhit, c, r, 0, s_lbox.tag[s].state == OSK_LBOX_READY ? &bx : NULL);
}

/* The frame's box builds, on a worker while the draws go out (osk_gfx_submit waits for it before it returns, so no mesh is
 * destroyed under it). */
static void par_lbox(void *ctx, u32 b, u32 e) {
    (void)b;
    (void)e;
    osk_lbox_run((OskLightBoxCache *)ctx);
}

/* ---- state cache ------------------------------------------------------------------------------ */

static int s_frag_dirty;
static f32 s_cur_alpha_ref;

static SceGxmCullMode cull_back(void) {
    /* Window space has y flipped relative to NDC (negative viewport y scale), which mirrors winding. */
    return (g_gfx.cfg.flags & OSK_GFX_F_FRONT_CW) ? SCE_GXM_CULL_CCW : SCE_GXM_CULL_CW;
}

/* Lossless reuse of the default uniform buffers (gfx_bind_filter.txt bit 4): a reserved buffer stays bound until the next
 * reservation or program, so a draw whose block is the one already there (a distant mesh's index runs, the submeshes of one
 * thing, terrain quadrants of a cell) neither reserves nor writes it again. blk: the cached block the vertex buffer holds. */
static const f32 *s_vdef_blk;
static u8 s_vdef_lset, s_vdef_pl_mask, s_vdef_has_pl;
static struct {
    const f32 *world;
    const GfxMeshObj *bias_mesh;
    const f32 *bones;
    u32 nb, tint;
    u8 snow, valid;
} s_vdef_m;
static struct { int prog; u32 off, n; f32 v[4]; } s_fdef = {.prog = -1};
/* ... and of tinted copies of material blocks: the same block and tint give the same copy all through a submit */
static struct { const void *mat, *ub; u32 tint; int unlit; } s_tint_ub[4];
static u32 s_tint_next;
/* ... and of a body's look (OskBodyLook): `holes` = the one its depth is drawn with */
static struct { const void *mat, *ub; const OskBodyLook *look; int holes; } s_look_ub[8];
static u32 s_look_next;
static const OskBodyLook *s_draw_look; /* of the draw to come */
static int s_draw_holes;
static const void *look_block(const void *mat_ub, const OskShMaterial *cpu, int tested) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_look_ub); i++)
        if (s_look_ub[i].ub && s_look_ub[i].mat == mat_ub && s_look_ub[i].look == s_draw_look && s_look_ub[i].holes == s_draw_holes) return s_look_ub[i].ub;
    OskShMaterial *t = (OskShMaterial *)gfx_frame_alloc(sizeof *t, 16), m = *cpu; /* (the ring is uncached: edited here) */
    if (!t) return mat_ub;
    const OskBodyLook *k = s_draw_look;
    if (k->cut >= 0.0f && tested) m.v[OSK_M_PARAMS][0] = k->cut * (1.0f / 255.0f);
    if (k->glow[0] >= 0.0f) memcpy(m.v[OSK_M_EMIT], k->glow, sizeof k->glow);
    if (k->alpha >= 0.0f) m.v[OSK_M_EMIT][3] = k->alpha;
    if (s_draw_holes) {
        m.v[OSK_M_EXTRA1][3] = k->holes_at * (1.0f / 255.0f);
        if (!tested) m.v[OSK_M_PARAMS][0] = -1.0f;
    }
    memcpy(t, &m, sizeof m);
    s_look_ub[s_look_next].mat = mat_ub, s_look_ub[s_look_next].ub = t, s_look_ub[s_look_next].look = k, s_look_ub[s_look_next].holes = s_draw_holes;
    s_look_next = (s_look_next + 1u) % OSK_ARRAY_COUNT(s_look_ub);
    return t;
}
static inline void defaults_forget(void) {
    s_vdef_blk = NULL;
    s_vdef_m.valid = 0;
    s_fdef.prog = -1;
}

void gfx_state_reset(void) {
    defaults_forget();
    g_gfx.cur_program = -1;
    g_gfx.cur_state = -1;
    g_gfx.cur_vp = g_gfx.cur_fp = NULL;
    for (int i = 0; i < 5; i++) g_gfx.cur_tex[i] = NULL;
    g_gfx.cur_vb[0] = g_gfx.cur_vb[1] = NULL;
    g_gfx.cur_vmat_ub = NULL;
    g_gfx.cur_fmat_ub = NULL;
    if (g_gfx.ctx) {
        sceGxmSetFragmentTexture(g_gfx.ctx, 5, gfx_texture_get(s_snow_noise)); /* only the snow programs read it */
        gfx_shadow_bind_textures(); /* TEXUNIT6 = near shadow map, TEXUNIT7 = dynamic macro sun-visibility map */
    }
    s_frag_dirty = 1;
    s_cur_alpha_ref = -1.0f;
}

void gfx_set_program(int idx) {
    if (idx == g_gfx.cur_program) return;
    defaults_forget();
    GfxProgram *p = gfx_program(idx);
    /* T-CPU60 (gfx_bind_filter.txt bit 1): an instanced twin (T-M2) or a point-light variant shares one of the two
     * programs with its original, so switching between them sets only the one that changed */
    const int f = g_gfx.bind_filter & 1u;
    if (!f || (const void *)p->vp != g_gfx.cur_vp) sceGxmSetVertexProgram(g_gfx.ctx, p->vp);
    if (!f || (const void *)p->fp != g_gfx.cur_fp) sceGxmSetFragmentProgram(g_gfx.ctx, p->fp);
    g_gfx.cur_vp = p->vp;
    g_gfx.cur_fp = p->fp;
    g_gfx.cur_program = idx;
    g_gfx.stats_building.program_changes++;
    s_frag_dirty = 1;
}

static void set_state(int st) {
    if (st == g_gfx.cur_state) return;
    int diff = g_gfx.cur_state < 0 ? 0xFFFF : (st ^ g_gfx.cur_state);
    SceGxmContext *c = g_gfx.ctx;
    if (diff & GFX_ST_TWO_SIDED) sceGxmSetCullMode(c, (st & GFX_ST_TWO_SIDED) ? SCE_GXM_CULL_NONE : cull_back());
    if (diff & GFX_ST_NO_ZWRITE)
        sceGxmSetFrontDepthWriteEnable(c, (st & GFX_ST_NO_ZWRITE) ? SCE_GXM_DEPTH_WRITE_DISABLED : SCE_GXM_DEPTH_WRITE_ENABLED);
    if (diff & (GFX_ST_NO_ZTEST | GFX_ST_DEPTH_EQUAL))
        sceGxmSetFrontDepthFunc(c, (st & GFX_ST_NO_ZTEST)      ? SCE_GXM_DEPTH_FUNC_ALWAYS
                                   : (st & GFX_ST_DEPTH_EQUAL) ? SCE_GXM_DEPTH_FUNC_EQUAL
                                                               : SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
    if (diff & (GFX_ST_DECAL | GFX_ST_LOD_BIAS)) { /* one state bit each: a decal draw never wipes the L4 bias */
        if (st & GFX_ST_DECAL) sceGxmSetFrontDepthBias(c, -2, -4);
        else if (st & GFX_ST_LOD_BIAS) sceGxmSetFrontDepthBias(c, 2, 4);
        else sceGxmSetFrontDepthBias(c, 0, 0);
    }
    g_gfx.cur_state = st;
}

/* Per-unit bind cache: GXM fragment texture units are context state that survives program changes, so a unit is
 * only rebound when the descriptor differs from the last one bound to it (across draws and programs). */
static int s_terrain_draw;
static void set_texture(int unit, const SceGxmTexture *t) {
    if (unit < 0 || unit > 4) return;
    if (g_gfx.dbg & OSK_GFX_DBG_TEX_TINY) t = gfx_default_texture(); /* E5: no texture fetch bandwidth */
    if (g_gfx.cur_tex[unit] == t) return;
    sceGxmSetFragmentTexture(g_gfx.ctx, (unsigned)unit, t);
    g_gfx.cur_tex[unit] = t;
    g_gfx.stats_building.texture_changes++;
    g_gfx_extra_building.terrain_tex_binds += (u32)s_terrain_draw;
}

/* Diffuse texture of a material whose texture must not repeat (OskMaterial.clamp_mode: most effects): the bound copy of
 * the descriptor gets the clamp, the shared texture object keeps its wrap. */
static void set_diffuse(const GfxSubDraw *d) {
    const SceGxmTexture *t = gfx_texture_get(d->diffuse);
    if (!d->clamp || !d->diffuse || d->vb2) { set_texture(0, t); return; }
    if (g_gfx.dbg & OSK_GFX_DBG_TEX_TINY) { set_texture(0, t); return; }
    const SceGxmTexture *tag = (const SceGxmTexture *)((uintptr_t)t | d->clamp); /* bind cache: 4-byte aligned pointer */
    if (g_gfx.cur_tex[0] == tag) return;
    SceGxmTexture c = *t;
    if (d->clamp & OSK_CLAMP_S) sceGxmTextureSetUAddrMode(&c, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (d->clamp & OSK_CLAMP_T) sceGxmTextureSetVAddrMode(&c, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmSetFragmentTexture(g_gfx.ctx, 0, &c);
    g_gfx.cur_tex[0] = tag;
    g_gfx.stats_building.texture_changes++;
}

static inline void set_vb(unsigned idx, const void *vb) {
    if (g_gfx.cur_vb[idx] == vb) return;
    sceGxmSetVertexStream(g_gfx.ctx, idx, vb);
    g_gfx.cur_vb[idx] = vb;
}

/* ---- clear ------------------------------------------------------------------------------------ */

static void unseen_test(u32 id);
void gfx_clear_screen(void) {
    GfxProgram *p = gfx_program(g_gfx.prog_clear);
    gfx_set_program(g_gfx.prog_clear);
    set_state(GFX_ST_TWO_SIDED | GFX_ST_NO_ZWRITE | GFX_ST_NO_ZTEST);
    void *fb;
    sceGxmReserveFragmentDefaultUniformBuffer(g_gfx.ctx, &fb);
    u32 c = g_gfx.cfg.clear_rgba;
    float col[4] = {(c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f, (c >> 24) / 255.0f};
    gfx_uniform_write(fb, &p->fu[GFX_UF_CLEAR_COLOR], col, 4);
    set_vb(0, g_gfx.clear_tri);
    unseen_test(OSK_UNSEEN_SURE);
    sceGxmDraw(g_gfx.ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, (const u16 *)g_gfx.clear_tri + 12, 3);
    unseen_test(OSK_UNSEEN_IDS);
    s_frag_dirty = 1;
}

void osk_gfx_fade(f32 alpha) { g_gfx.fade = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha); }

void osk_gfx_black(void) {
    if (!g_gfx.in_scene || !gfx_rt_render_side()) return;
    const f32 fade = g_gfx.fade;
    g_gfx.fade = 1.0f;
    gfx_fade_screen();
    g_gfx.fade = fade;
}

void osk_gfx_overlay(const f32 rgba[4]) {
    for (int i = 0; i < 4; i++) g_gfx.overlay[i] = rgba ? (rgba[i] < 0.0f ? 0.0f : rgba[i] > 1.0f ? 1.0f : rgba[i]) : 0.0f;
}

static void full_screen(int prog, const float col[4]) {
    GfxProgram *p = gfx_program(prog);
    gfx_set_program(prog);
    set_state(GFX_ST_TWO_SIDED | GFX_ST_NO_ZWRITE | GFX_ST_NO_ZTEST);
    void *fb;
    sceGxmReserveFragmentDefaultUniformBuffer(g_gfx.ctx, &fb);
    gfx_uniform_write(fb, &p->fu[GFX_UF_CLEAR_COLOR], col, 4);
    set_vb(0, g_gfx.clear_tri);
    sceGxmDraw(g_gfx.ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, (const u16 *)g_gfx.clear_tri + 12, 3);
    s_frag_dirty = 1;
}

/* Imagespace colour overlay (osk_gfx_overlay), then the black overlay for osk_gfx_fade (end of frame, before the
 * debug text). Alpha blended full-screen triangles: one each, only when on. */
void gfx_fade_screen(void) {
    if (g_gfx.prog_fade < 0) return;
    if (g_gfx.overlay[3] > 0.0f) full_screen(g_gfx.prog_fade, g_gfx.overlay);
    if (g_gfx.fade > 0.0f) {
        const float col[4] = {0.0f, 0.0f, 0.0f, g_gfx.fade};
        full_screen(g_gfx.prog_fade, col);
    }
}

void osk_gfx_set_gamma(f32 gamma) { g_gfx.gamma = gamma; }

/* All that is on the screen so far ^ gamma (gfx/gfx_gamma.h); back: takes that out of it again. */
void gfx_gamma_screen(f32 gamma, int back) {
    if (g_gfx.prog_gamma < 0 || !osk_gamma_on(gamma)) return;
    static float s_k[2][4], s_of[2];
    float *const k = s_k[back != 0];
    if (s_of[back != 0] != gamma) (back ? osk_gamma_back_k : osk_gamma_k)(gamma, k), s_of[back != 0] = gamma;
    gfx_state_reset(); /* (the text before it sets its state by itself) */
    full_screen(g_gfx.prog_gamma, k);
}

/* ---- sort ------------------------------------------------------------------------------------- */

/* Terrain pass refinement (E4): after the key sort, walk the terrain run and pick as next quadrant the one among the
 * next GFX_TERRAIN_GREEDY_WINDOW that changes the fewest of the 5 texture units (ties keep key order). Key order
 * alone leaves units 3/4 changing on most draws; the window costs ~window*5 compares per terrain draw. */
#define GFX_TERRAIN_GREEDY_WINDOW 16u
#define GFX_TERRAIN_GREEDY_MAX 1024u
static void terrain_greedy(const u64 *keys, u16 *order, u32 n) {
    static OskGpuTexture tex[GFX_TERRAIN_GREEDY_MAX][5]; /* unit tuples of the terrain run, in `order` positions */
    u32 a = 0;
    while (a < n && (u32)(keys[a] >> OSK_SORT_PASS_SHIFT) < OSK_PASS_TERRAIN) a++;
    u32 b = a;
    while (b < n && (u32)(keys[b] >> OSK_SORT_PASS_SHIFT) == OSK_PASS_TERRAIN) b++;
    if (b - a < 3 || b - a > GFX_TERRAIN_GREEDY_MAX) return;
    for (u32 i = a; i < b; i++) {
        const GfxSubDraw *d = s_pi[order[i]].sub_of; /* pass A's lookup (gfx_mesh_get + bounds check) */
        OskGpuTexture *t = tex[i - a];
        if (d) {
            t[0] = d->diffuse; t[1] = d->layer[0]; t[2] = d->layer[1]; t[3] = d->layer[2]; t[4] = d->layer[3];
        } else {
            memset(t, 0, sizeof tex[0]);
        }
    }
    osk_sort_greedy5(order + a, tex, b - a, GFX_TERRAIN_GREEDY_WINDOW);
}

/* ---- matrices --------------------------------------------------------------------------------- */

/* out = A(4x4) * B where B is a 3x4 affine (implicit last row 0 0 0 1). Row-major. */
static inline void mul44_34(float *out, const float *A, const float *B) {
    for (int r = 0; r < 4; r++) {
        const float a0 = A[r * 4 + 0], a1 = A[r * 4 + 1], a2 = A[r * 4 + 2], a3 = A[r * 4 + 3];
        out[r * 4 + 0] = a0 * B[0] + a1 * B[4] + a2 * B[8];
        out[r * 4 + 1] = a0 * B[1] + a1 * B[5] + a2 * B[9];
        out[r * 4 + 2] = a0 * B[2] + a1 * B[6] + a2 * B[10];
        out[r * 4 + 3] = a0 * B[3] + a1 * B[7] + a2 * B[11] + a3;
    }
}

static const float k_identity34[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

/* Colour grade folded for the shaders (OSK_F_GRADE, shader_abi.h). engine/env's grade matrix is M = alpha I + u w^T
 * (w = luma weights, env.c finish_grade) with an offset b; with y = alpha c + beta, M c + b = y + V (w . y) for
 * V = u / alpha and beta = b - V (w . b) / (1 + w . V). u comes from the off-diagonal terms. A colourless grade
 * (alpha ~ 0) keeps a small alpha so V stays in half-float range: at most a 5 % error on the diagonal. */
static void grade_fold(OskShFrame *f) {
    static const float w[3] = {0.2125f, 0.7154f, 0.0721f};
    float u[3], b[3], V[3], alpha = 0.0f, umax = 0.0f, wb = 0.0f, wV = 0.0f;
    for (int r = 0; r < 3; r++) {
        const float *M = f->v[OSK_F_GRADE + r];
        int c1 = (r + 1) % 3, c2 = (r + 2) % 3;
        u[r] = (M[c1] * w[c1] + M[c2] * w[c2]) / (w[c1] * w[c1] + w[c2] * w[c2]);
        b[r] = M[3];
        alpha += (M[r] - u[r] * w[r]) * (1.0f / 3.0f);
        if (fabsf(u[r]) > umax) umax = fabsf(u[r]);
    }
    if (alpha < 0.05f * umax) alpha = 0.05f * umax;
    if (alpha < 1e-3f) alpha = 1e-3f;
    for (int r = 0; r < 3; r++) {
        V[r] = u[r] / alpha;
        wb += w[r] * b[r];
        wV += w[r] * V[r];
    }
    const float k = fabsf(1.0f + wV) > 1e-3f ? wb / (1.0f + wV) : 0.0f;
    for (int r = 0; r < 3; r++) {
        f->v[OSK_F_GRADE + 0][r] = V[r];
        f->v[OSK_F_GRADE + 1][r] = b[r] - V[r] * k;
        f->v[OSK_F_GRADE + 2][r] = 0.0f;
        f->v[OSK_F_FOG_NEAR][r] *= alpha;
        f->v[OSK_F_FOG_FAR][r] *= alpha;
    }
    f32 light[2];
    osk_light_fold(alpha, f->v[OSK_F_GRADE + 1], gfx_light_range(), light);
    f->v[OSK_F_GRADE + 0][3] = light[0];
    f->v[OSK_F_SUN_DIR][3] = light[1];
    f->v[OSK_F_CAM_RIGHT][3] = 1.0f / alpha;
    f->v[OSK_F_GRADE + 1][3] = alpha;
    f->v[OSK_F_GRADE + 2][3] = 0.0f;
}

/* T-LODLIGHT: row GRADE+2, after grade_fold: rgb the tree LOD's light, w the terrain LOD's albedo scale.
 * lod_light.txt: 0 = both as before (trees lit like near foliage, scale 1), 1 = terrain only,
 * 2 = trees only, 3 (default) = both. */
int g_gfx_lod_light = 3;
#define GFX_LOD_LAND_SCALE 0.5475f /* 0.8333 * 0.213 + 0.37 */

static void lod_light(OskShFrame *f, const OskFrameView *v) {
    f32 *r = f->v[OSK_F_GRADE + 2];
    if (v->env_valid && (g_gfx_lod_light & 2)) {
        for (int i = 0; i < 3; i++) r[i] = v->tree_lod_light[i];
    } else {
        const f32 z = f->v[OSK_F_SUN_DIR][2] > 0.0f ? f->v[OSK_F_SUN_DIR][2] : 0.0f;
        for (int i = 0; i < 3; i++)
            r[i] = f->v[OSK_F_AMBIENT + i][2] + f->v[OSK_F_AMBIENT + i][3] + f->v[OSK_F_SUN_COLOR][i] * z;
    }
    const f32 scale = v->world_map == 2 ? 1.0f : GFX_LOD_LAND_SCALE; /* the map's own land textures have it in them */
    r[3] = (g_gfx_lod_light & 1) ? scale : 1.0f;
    /* mean of the three channels' ambient slopes, already x scale */
    f->v[OSK_F_CAM_POS][3] = (g_gfx_lod_light & 1) ? (f->v[OSK_F_AMBIENT][2] + f->v[OSK_F_AMBIENT + 1][2] +
                                                     f->v[OSK_F_AMBIENT + 2][2]) * (scale / 3.0f) : 0.0f;
}

/* The mountains' snow on the original's map, measured on pictures of it: it ends on steeper slopes than in the world; its
 * colour is blended with a whiter one (its Lighting technique 0x1A90001). */
#define GFX_MAP_LAND_PX 4.0f /* the map draws nothing but this land: its shores and ridges as they are */
#define GFX_MAP_SNOW_EDGE -0.56f
#define GFX_MAP_SNOW_WHITE 0.42f

/* OskShFrame (shader_abi.h) from the frame view. Values the view does not carry yet use the
 * documented defaults (E's interface requests 1-3: one fog colour, flat ambient, fixed sky). */
static void build_frame_block(OskShFrame *f, const OskFrameView *v) {
    memset(f, 0, sizeof *f);
    const float *c = v->cam_pos;
    /* view_proj * translate(+cam_pos): camera-relative world -> clip, without cancelling ~1e5 terms (gfx_drawblock.h) */
    osk_viewproj_crw(&f->v[OSK_F_VIEWPROJ], v->view, v->proj, v->view_proj, c);
    for (int i = 0; i < 3; i++) {
        f->v[OSK_F_SUN_DIR][i] = v->sun_dir[i];
        f->v[OSK_F_SUN_COLOR][i] = v->sun_color[i];
        f->v[OSK_F_AMBIENT + i][3] = v->ambient_color[i];
        f->v[OSK_F_FOG_NEAR][i] = f->v[OSK_F_FOG_FAR][i] = v->fog_color[i];
        f->v[OSK_F_CAM_POS][i] = c[i];
        f->v[OSK_F_GRADE + i][i] = 1.0f;
    }
    float range = v->fog_far - v->fog_near;
    if (range > 1e-3f) {
        f->v[OSK_F_FOG_PARAMS][0] = v->fog_near / range;
        f->v[OSK_F_FOG_PARAMS][1] = 1.0f / range;
        f->v[OSK_F_FOG_PARAMS][3] = 1.0f;
    }
    f->v[OSK_F_FOG_PARAMS][2] = 1.0f;
    f->v[OSK_F_WIND][0] = f->v[OSK_F_WIND][3] = v->time_seconds;
    gfx_weather_grass_wind(f->v[OSK_F_GRASS_WIND], v->time_seconds); /* grass_v sway (osk_gfx_set_weather) */
    if (v->world_map) f->v[OSK_F_WIND][1] = GFX_MAP_SNOW_EDGE, f->v[OSK_F_WIND][2] = GFX_MAP_SNOW_WHITE;
    static const float sky[3][4] = {{0.30f, 0.45f, 0.70f, 0}, {0.70f, 0.75f, 0.80f, 0}, {0.45f, 0.50f, 0.55f, 0}};
    memcpy(f->v[OSK_F_SKY_COLOR], sky, sizeof sky);
    /* sun disc: same constants as tools/oskview/shade.h ShFrame (sky_params, sun_glow_exp) */
    const float sky_params[4] = {1.0f, 0.99996f, 0.9997f, 0.25f}, disc[4] = {1.0f, 0.95f, 0.85f, 64.0f};
    memcpy(f->v[OSK_F_SKY_PARAMS], sky_params, 16);
    memcpy(f->v[OSK_F_SUN_DISC], disc, 16);
    for (int i = 0; i < 3; i++) f->v[OSK_F_SUN_DISC_DIR][i] = v->env_valid ? v->sun_disc_dir[i] : v->sun_dir[i];
    /* point lights (camera-relative position, w = 1/radius); unused slots stay zero = no contribution */
    u32 npl = v->point_light_count < OSK_MAX_POINT_LIGHTS ? v->point_light_count : OSK_MAX_POINT_LIGHTS;
    if (g_gfx.dbg & OSK_GFX_DBG_NO_POINT_LIGHTS) npl = 0;
    if (npl > g_gfx.pl_cap) npl = g_gfx.pl_cap; /* T-M3 gpu_matrix rows */
    for (u32 l = 0; l < npl; l++) {
        const f32 *pl = v->point_lights[l];
        float *dp = f->v[OSK_F_POINT_LIGHT + 2 * l], *dc = f->v[OSK_F_POINT_LIGHT + 2 * l + 1];
        dp[0] = pl[0] - c[0]; dp[1] = pl[1] - c[1]; dp[2] = pl[2] - c[2];
        dp[3] = pl[3] > 1e-3f ? 1.0f / pl[3] : 0.0f;
        dc[0] = pl[4]; dc[1] = pl[5]; dc[2] = pl[6];
        static const f32 k_down[3] = {0.0f, 0.0f, 1.0f}; /* these have no beam but the one straight down */
        f32 beam[4];
        dc[3] = osk_lamp_beam(pl[8], k_down, beam);
#ifdef OSK_F_POINT_LIGHT_DIR
        memcpy(f->v[OSK_F_POINT_LIGHT_DIR + l], beam, sizeof beam);
#endif
    }
    if (v->env_valid) { /* D-009: full environment from engine/env */
        for (int i = 0; i < 3; i++) {
            memcpy(f->v[OSK_F_AMBIENT + i], v->ambient_matrix[i], 16);
            memcpy(f->v[OSK_F_GRADE + i], v->grade[i], 16);
            memcpy(f->v[OSK_F_SKY_COLOR + i], v->sky_color[i], 16);
            f->v[OSK_F_FOG_NEAR][i] = v->fog_near_color[i];
        }
        /* osk_fog: pow(f, power) = exp2(power * log2(f)) is NaN for power 0 where f = 0 (at the camera); clamped here, on
         * the CPU once a frame, instead of a max() in every vertex program */
        f->v[OSK_F_FOG_PARAMS][2] = v->fog_power > 1e-3f ? v->fog_power : 1e-3f;
        f->v[OSK_F_FOG_PARAMS][3] = v->fog_max;
        f->v[OSK_F_FOG_NEAR][3] = v->mist / OSK_MIST_FAR;
        f->v[OSK_F_FOG_FAR][3] = v->mist;
        f->v[OSK_F_SKY_PARAMS][3] = v->sun_disc[3];
        memcpy(f->v[OSK_F_SUN_DISC], v->sun_disc, 12);
        memcpy(f->v[OSK_F_CLOUD_UV], v->cloud_uv, 16);
        memcpy(f->v[OSK_F_CLOUD0], v->cloud_color[0], 16);
        memcpy(f->v[OSK_F_CLOUD1], v->cloud_color[1], 16);
    }
    for (int i = 0; i < 3; i++) { /* T-PARTICLES: billboard axes (view rows 0 and 1, osk_mat4_look_at) */
        f->v[OSK_F_CAM_RIGHT][i] = v->view[i];
        f->v[OSK_F_CAM_UP][i] = v->view[4 + i];
    }
    grade_fold(f);
    const f32 *off = f->v[OSK_F_GRADE + 1]; /* (inc_effect2_pal_frag.cg takes a fifth of it from the light, less 0.05) */
    g_gfx.sum_ok = off[0] >= -0.25f && off[1] >= -0.25f && off[2] >= -0.25f;
    lod_light(f, v);
    for (int i = 0; i < 3; i++) f->v[OSK_F_WATER][i] = v->env_valid ? v->water_mult[i] : 1.0f;
    for (int i = 0; i < 3; i++) f->v[OSK_F_EFFECT_LIGHT][i] = v->env_valid ? v->effect_light[i] : 1.0f;
    f32 mirror = 0.0f; /* (osk_unpack_rgb) */
    if (v->env_valid)
        for (int i = 0; i < 3; i++) mirror = mirror * 256.0f + floorf(fminf(fmaxf(v->room_mirror[i], 0.0f), 1.0f) * 255.0f + 0.5f);
    f->v[OSK_F_EFFECT_LIGHT][3] = mirror;
    { /* where the light is between the places the vertices' shares were made for */
        static const f32 kx[OSK_SUNVERT_KNOTS] = OSK_SUNVERT_X;
        const f32 x = v->sun_dir[2] > 0.05f ? v->sun_dir[0] / v->sun_dir[2] * 150.0f : 0.0f;
        u32 k = 0;
        while (k < OSK_SUNVERT_KNOTS - 2u && x < kx[k + 1]) k++;
        f32 t = (kx[k] - x) / (kx[k] - kx[k + 1]);
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        for (u32 i = 0; i < OSK_SUNVERT_KNOTS; i++) f->v[OSK_F_SUNVERT][i] = i == k ? 1.0f - t : i == k + 1u ? t : 0.0f;
    }
    f->v[OSK_F_WATER][3] = (v->interior || v->sky_mode == OSK_SKY_NONE) && !(mirror > 0.0f) ? 0.0f : 1.0f; /* no sky to reflect indoors */
    f->v[OSK_F_SCREEN][0] = 2.0f / GFX_W;
    f->v[OSK_F_SCREEN][1] = -2.0f / GFX_H;
    f->v[OSK_F_SCREEN][2] = -1.0f;
    f->v[OSK_F_SCREEN][3] = 1.0f;
    gfx_shadow_fill_frame(f, v);
}

/* ---- E ABI draw ------------------------------------------------------------------------------- */

/* Indoors there is no sky: where nothing is drawn shows the far fog's colour (from the next frame's clear on). */
static void interior_clear(const OskShFrame *f, int interior) {
    static u32 outdoors;
    if (!outdoors) outdoors = g_gfx.cfg.clear_rgba;
    if (!interior) {
        g_gfx.cfg.clear_rgba = outdoors;
        return;
    }
    const float *fog = f->v[OSK_F_FOG_FAR], *V = f->v[OSK_F_GRADE + 0], *b = f->v[OSK_F_GRADE + 1];
    const float m = f->v[OSK_F_FOG_PARAMS][3] < 1.0f ? f->v[OSK_F_FOG_PARAMS][3] : 1.0f;
    const float luma = (fog[0] * 0.2125f + fog[1] * 0.7154f + fog[2] * 0.0721f) * m;
    const float light = (luma + 0.2125f * b[0] + 0.7154f * b[1] + 0.0721f * b[2]) * V[3] + f->v[OSK_F_SUN_DIR][3]; /* OSK_LIGHT */
    u32 c = (u32)((light < 0.0f ? 0.0f : light > 1.0f ? 1.0f : light) * 255.0f + 0.5f) << 24;
    for (int i = 0; i < 3; i++) {
        float x = fog[i] * m + V[i] * luma + b[i];
        x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        c |= (u32)(x * 255.0f + 0.5f) << (8 * i);
    }
    g_gfx.cfg.clear_rgba = c;
}

static int s_frame_bound;
static OskShFrame s_frame_cpu; /* this frame's frame block in cached memory (T-CPU60: file scope, built before pass B) */
static const OskShFrame *s_bound_vframe, *s_bound_fframe; /* T-CHARS3: frame block currently bound per stage */
/* T-CHARS3: per frame, frame-block copies with OSK_F_SUN_COLOR scaled for actors in shade (OskDrawItem.sun_shade), one
 * per quantised level 1..15 (17 shade units each), made on first use. Every program reading the sun (diffuse, soft
 * light, specular) then sees the dimmed sun; nothing else in the block changes. */
static OskShFrame *s_shade_ub[16];
/* T-NEON2 (pl1_spec): frame copies with the single hitting light k (1..3) moved to slot 0, per sun-shade level
 * (0 = unshaded, else shaded_frame's quantised level 1..15), made on first use in this frame's ring */
static OskShFrame *s_pl1_ub[16][4];

static const OskShFrame *pl1_frame(const OskShFrame *base, u8 pl_mask, u8 shade) {
    if (!base || pl_mask <= 1u || (pl_mask & (pl_mask - 1u))) return base;
    const u32 k = (pl_mask == 2u) ? 1u : (pl_mask == 4u) ? 2u : 3u;
    u32 q = shade ? (shade + 8u) / 17u : 0u; /* shaded_frame's quantisation */
    if (q > 15u) q = 15u;
    if (!s_pl1_ub[q][k]) {
        OskShFrame *f = (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16);
        if (!f) return base;
        /* `base` is the frame block or its shaded copy (both in the uncached ring): rebuilt from the cached frame block
         * (shaded_frame's sun scale), the ring copy only written */
        memcpy(f, &s_frame_cpu, sizeof *f);
        if (q) {
            const f32 ks = 1.0f - (f32)q * (1.0f / 15.0f);
            f32 sun[4];
            memcpy(sun, s_frame_cpu.v[OSK_F_SUN_COLOR], sizeof sun);
            for (int i = 0; i < 3; i++) sun[i] *= ks;
            memcpy(f->v[OSK_F_SUN_COLOR], sun, sizeof sun);
        }
        memcpy(f->v[OSK_F_POINT_LIGHT + 0], s_frame_cpu.v[OSK_F_POINT_LIGHT + 2 * k], 32);
#ifdef OSK_F_POINT_LIGHT_DIR
        memcpy(f->v[OSK_F_POINT_LIGHT_DIR + 0], s_frame_cpu.v[OSK_F_POINT_LIGHT_DIR + k], 16);
#endif
        s_pl1_ub[q][k] = f;
    }
    return s_pl1_ub[q][k];
}

/* T-LIGHTSETS: frame copies per (light set, sun-shade level), made on first use in this frame's ring (at most
 * GFX_LSET_BLOCKS: gfx_gxm.c makes the ring that much larger when light_sets is on) */
static const OskShFrame *s_lset_ub[OSK_LSET_MAX + 1][16];
static u8 s_draw_lset; /* the light set of the draw abi_draw is about to make (0 = the frame block's own lights) */
static u8 s_draw_lset_eff; /* effective light set bound to frame_ub inside abi_draw (0 if lset_frame fell back) */

static inline void copy_block(f32 *dst, const f32 *src, u32 nvec);

static const OskShFrame *lset_frame(const OskShFrame *base, u32 set, u8 shade) {
    u32 q = shade ? (shade + 8u) / 17u : 0u; /* shaded_frame's quantisation */
    if (!base) return base;
    if (q > 15u) q = 15u;
    if (!s_lset_ub[set][q]) {
        OskShFrame *f = g_gfx_extra_building.lset_blocks < GFX_LSET_BLOCKS ? (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16) : NULL;
        if (!f) return shade ? NULL : base; /* NULL: abi_draw takes the sun-shade copy instead */
        /* Assemble in cached L1 memory, then stream once with NEON 16B stores to uncached ring (no ring stalls). */
        OskShFrame tmp = s_frame_cpu;
        osk_lset_rows(&s_ls, s_lst.key[set], s_frame_cpu.v[OSK_F_CAM_POS], &((f32(*)[4])tmp.v)[OSK_F_POINT_LIGHT],
#ifdef OSK_F_POINT_LIGHT_V
                      &((f32(*)[4])tmp.v)[OSK_F_POINT_LIGHT_V], &((f32(*)[4])tmp.v)[OSK_F_POINT_LIGHT_DIR]);
#else
                      NULL, NULL);
#endif
        if (q) {
            const f32 k = 1.0f - (f32)q * (1.0f / 15.0f);
            for (int i = 0; i < 3; i++) tmp.v[OSK_F_SUN_COLOR][i] = s_frame_cpu.v[OSK_F_SUN_COLOR][i] * k;
            g_gfx_extra_building.sun_shade_blocks++;
        }
        copy_block((f32 *)f, (const f32 *)&tmp, OSK_F_LAST + 1);
        s_lset_ub[set][q] = f;
        g_gfx_extra_building.lset_blocks++;
    }
    if (q) g_gfx_extra_building.sun_shade_draws++;
    return s_lset_ub[set][q];
}

static u8 s_draw_pl_mask; /* T-NEON2: per-draw point-light hit mask for pl1_frame inside abi_draw */

static const OskShFrame *shaded_frame(const OskShFrame *base, u8 shade) {
    u32 q = (shade + 8u) / 17u;
    if (!q || !base) return base;
    if (!s_shade_ub[q]) {
        OskShFrame *f = (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16);
        if (!f) return base;
        memcpy(f, &s_frame_cpu, sizeof *f);
        const f32 k = 1.0f - (f32)q * (1.0f / 15.0f);
        f32 sun[4]; /* from the cached block: `f` is uncached ring memory, never read back */
        memcpy(sun, s_frame_cpu.v[OSK_F_SUN_COLOR], sizeof sun);
        for (int i = 0; i < 3; i++) sun[i] *= k;
        memcpy(f->v[OSK_F_SUN_COLOR], sun, sizeof sun);
        s_shade_ub[q] = f;
        g_gfx_extra_building.sun_shade_blocks++;
    }
    g_gfx_extra_building.sun_shade_draws++;
    return s_shade_ub[q];
}
static OskDrawBlockFrame s_dbf; /* T-V3: this frame's inputs of the per-draw block (gfx_drawblock.h) */
static inline void copy_block(f32 *dst, const f32 *src, u32 nvec);

static void drawblock_frame(const OskShFrame *f) {
    osk_drawblock_frame(&s_dbf, &f->v[OSK_F_VIEWPROJ], f->v[OSK_F_SUN_DIR], &f->v[OSK_F_AMBIENT], f->v[OSK_F_CAM_POS]);
}

/* T-V3 / T-V3b: CPU cost of the per-draw block on this device, logged once at init: 2048 builds (64 rotated test
 * matrices) into cached memory with the T-V3 builder, the T-V3b builder, and the T-V3b block-cache copy of a cached
 * block (the renderer writes the same 128 B into the uncached default uniform buffer). */
void gfx_drawblock_selftime(void) {
    static f32 out[64][OSK_D_COUNT_EYE * 4] __attribute__((aligned(16))), W[64][12];
    const f32 S[3] = {0.01f, 0.012f, 0.009f}, B[3] = {12.f, -40.f, 3.f};
    f32 sum = 0.f;
    OskShFrame f;
    memset(&f, 0, sizeof f);
    for (int i = 0; i < 16; i++) f.v[OSK_F_VIEWPROJ + i / 4][i % 4] = (f32)((i * 7) % 5) * 0.3f - 0.5f;
    f.v[OSK_F_SUN_DIR][2] = 1.0f;
    drawblock_frame(&f);
    for (int i = 0; i < 64; i++) {
        f32 c = cosf((f32)i * 0.1f), sn = sinf((f32)i * 0.1f);
        const f32 w[12] = {c, -sn, 0, (f32)i, sn, c, 0, 5.f, 0, 0, 1, 7.f};
        memcpy(W[i], w, sizeof w);
    }
    double us[3];
    for (int v = 0; v < 3; v++) {
        u64 t0 = gfx_time_us();
        for (int i = 0; i < 2048; i++) {
            if (v == 0) osk_drawblock_build_v1(out[i & 63], OSK_D_COUNT, &s_dbf, W[i & 63], S, B);
            else if (v == 1) osk_drawblock_build(out[i & 63], OSK_D_COUNT, &s_dbf, W[i & 63], S, B);
            else copy_block(out[(i + 1) & 63], out[i & 63], OSK_D_COUNT);
        }
        us[v] = (double)(gfx_time_us() - t0) / 2048.0;
        for (int i = 0; i < 64; i++) sum += out[i][3];
    }
    GFX_LOGI("T-V3 per-draw block: %.3f us per draw (2048 builds, %s; checksum %.1f)", us[0],
#ifdef OSK_DRAWBLOCK_NEON
             "NEON",
#else
             "scalar",
#endif
             (double)sum);
    GFX_LOGI("T-V3b per-draw block: build %.3f us, cached-block copy %.3f us per draw (T-V3 %.3f; run parts 0x%X)", us[1],
             us[2], us[0], (unsigned)g_gfx.v3b);
}

/* T-NEON: logs NEON vs scalar CPU skinning throughput once at init when cpu_skin.txt / OSK_CPU_SKIN is on. */
void gfx_cpuskin_selftime(void) {
    enum { NVERTS = 1024 };
    static OskVertSkinned src[NVERTS];
    static OskVertStaticNm dst_neon[NVERTS], dst_ref[NVERTS];
    static f32 bones[8 * 12];
    const f32 sc[3] = {0.01f, 0.01f, 0.01f}, bi[3] = {0.0f, 0.0f, 64.0f};
    for (u32 b = 0; b < 8; b++) {
        f32 a = (f32)b * 0.25f, c = cosf(a), s = sinf(a);
        f32 *m = &bones[b * 12];
        m[0] = c; m[1] = -s; m[2] = 0; m[3] = (f32)b * 2.0f;
        m[4] = s; m[5] = c;  m[6] = 0; m[7] = -1.5f;
        m[8] = 0; m[9] = 0;  m[10] = 1; m[11] = (f32)b;
    }
    for (u32 i = 0; i < NVERTS; i++) {
        src[i].pos[0] = (s16)((i * 97u) % 20000u - 10000);
        src[i].pos[1] = (s16)((i * 53u) % 20000u - 10000);
        src[i].pos[2] = (s16)((i * 29u) % 20000u - 10000);
        src[i].pos[3] = 0;
        src[i].nrm[0] = 0; src[i].nrm[1] = 0; src[i].nrm[2] = 127; src[i].nrm[3] = 0;
        src[i].tan[0] = 127; src[i].tan[1] = 0; src[i].tan[2] = 0; src[i].tan[3] = 127;
        src[i].uv[0] = (u16)i; src[i].uv[1] = (u16)(i * 3u);
        src[i].col[0] = src[i].col[1] = src[i].col[2] = src[i].col[3] = 255;
        src[i].bone_idx[0] = (u8)(i & 7u);
        src[i].bone_idx[1] = (u8)((i + 1u) & 7u);
        src[i].bone_idx[2] = (u8)((i + 2u) & 7u);
        src[i].bone_idx[3] = (u8)((i + 3u) & 7u);
        u32 r = i % 100u; /* matches actors_npc.osk: 73% 1-bone, 18% 2-bone, 9% 4-bone */
        if (r < 73u) { src[i].bone_wt[0] = 255; src[i].bone_wt[1] = src[i].bone_wt[2] = src[i].bone_wt[3] = 0; }
        else if (r < 91u) { src[i].bone_wt[0] = 170; src[i].bone_wt[1] = 85; src[i].bone_wt[2] = src[i].bone_wt[3] = 0; }
        else { src[i].bone_wt[0] = 100; src[i].bone_wt[1] = 80; src[i].bone_wt[2] = 50; src[i].bone_wt[3] = 25; }
    }
    OskCpuSkinPalette pal;
    f32 out_sc[3];
    osk_cpuskin_prep_palette(&pal, bones, 8, sc, bi, out_sc);
    osk_cpuskin_submesh_ref(src, dst_ref, NVERTS, &pal, 1, NULL);
    osk_cpuskin_submesh(src, dst_neon, NVERTS, &pal, 1, NULL);
    int max_pdiff = 0;
    for (u32 i = 0; i < NVERTS; i++)
        for (int c = 0; c < 3; c++) {
            int d = (int)dst_neon[i].pos[c] - (int)dst_ref[i].pos[c];
            if (d < 0) d = -d;
            if (d > max_pdiff) max_pdiff = d;
        }
    /* T-NEON2: v2 (stall-free) vs v1 (first NEON kernel) vs scalar into cached memory, and v2 into the uncached
     * cpu_skin ring (where the frame's skinning writes go) when it is allocated; us per 1024 verts */
    u64 t0 = gfx_time_us();
    for (int it = 0; it < 32; it++) osk_cpuskin_submesh(src, dst_neon, NVERTS, &pal, 1, NULL);
    u64 dt_n = gfx_time_us() - t0;
    u64 dt_v1 = 0, dt_u = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    t0 = gfx_time_us();
    for (int it = 0; it < 32; it++) osk_cpuskin_submesh_v1(src, dst_neon, NVERTS, &pal, 1, NULL);
    dt_v1 = gfx_time_us() - t0;
#endif
    if (g_gfx.cskin_base && g_gfx.cskin_seg_size >= NVERTS * sizeof(OskVertStaticNm)) {
        t0 = gfx_time_us();
        for (int it = 0; it < 32; it++) osk_cpuskin_submesh(src, (OskVertStaticNm *)g_gfx.cskin_base, NVERTS, &pal, 1, NULL);
        dt_u = gfx_time_us() - t0;
    }
    t0 = gfx_time_us();
    for (int it = 0; it < 32; it++) osk_cpuskin_submesh_ref(src, dst_ref, NVERTS, &pal, 1, NULL);
    u64 dt_s = gfx_time_us() - t0;
    GFX_LOGI("T-NEON cpu_skin selftime (1024 verts, 73/18/9%% 1/2/4-bone, NM): %s %.1f us (%.2f Mv/s) vs scalar %.1f us (max pos diff %d)",
             osk_cpuskin_is_neon() ? "NEON" : "scalar", (double)dt_n / 32.0,
             dt_n ? (32.0 * NVERTS) / (double)dt_n : 0.0, (double)dt_s / 32.0, max_pdiff);
    GFX_LOGI("T-NEON2 cpu_skin selftime: v2 %.3f us/vert (cached), v2 %.3f us/vert (uncached ring), v1 %.3f us/vert, "
             "scalar %.3f us/vert",
             (double)dt_n / (32.0 * NVERTS), (double)dt_u / (32.0 * NVERTS), (double)dt_v1 / (32.0 * NVERTS),
             (double)dt_s / (32.0 * NVERTS));
}

static void write_vertex_default(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, const GfxProgram *p,
                                 const OskFrameView *view, const f32 *blk);
static void dbg_draw(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, const GfxProgram *p,
                     const OskFrameView *view, const u16 *ib, u32 dd, const f32 *blk);

/* One draw with an E-ABI program: frame block (buffer 0), material block (buffer 1), per-draw uModel
 * (camera-relative 3x4 world) [+ uBones palette] in the vertex default uniform buffer. State, program,
 * texture and uniform-buffer binds are filtered against the cache (the sort groups them). */
static GfxProgram *abi_bind(const GfxSubDraw *d, int prog, const OskShFrame *frame_ub, const u8 *tint, int unlit) {
    SceGxmContext *ctx = g_gfx.ctx;
    GfxProgram *p = gfx_program(prog);
    if (prog != g_gfx.cur_program || !s_frame_bound) {
        gfx_set_program(prog);
        /* T-CPU60 (gfx_bind_filter.txt bit 2): uniform-buffer bindings are context state like texture units, so
         * each stage's frame and material blocks are bound only when the program actually references that BUFFER[n]
         * container and the bound pointer changed. */
        if (!(g_gfx.bind_filter & 2u) || !s_frame_bound) {
            s_bound_vframe = NULL;
            s_bound_fframe = NULL;
            g_gfx.cur_vmat_ub = NULL;
            g_gfx.cur_fmat_ub = NULL;
        }
        s_frame_bound = 1;
    }
    if ((p->v_ub_mask & (1u << OSK_UB_FRAME)) && frame_ub != s_bound_vframe) {
        sceGxmSetVertexUniformBuffer(ctx, OSK_UB_FRAME, frame_ub);
        s_bound_vframe = frame_ub;
    }
    if ((p->f_ub_mask & (1u << OSK_UB_FRAME)) && frame_ub != s_bound_fframe) {
        sceGxmSetFragmentUniformBuffer(ctx, OSK_UB_FRAME, frame_ub);
        s_bound_fframe = frame_ub;
    }
    u16 st = (u16)(d->state | s_state_or);
    if (p->cat == GFX_CAT_WATER && p->blend == GFX_BLEND_NONE) st &= (u16)~GFX_ST_NO_ZWRITE;
    set_state(st);
    const void *mat_ub = d->mat_ub;
    if (d->anim) mat_ub = gfx_matanim_ub(d->anim, mat_ub); /* T-FXANIM: this frame's animated copy (same for a whole
                                                             instanced run: one mesh + submesh, one clock) */
    if (tint && tint[3]) { /* external emittance (osk/emittance.h): a frame copy of the material block, EMIT rgb tinted */
        u32 tv, ti = 0;
        memcpy(&tv, tint, sizeof tv);
        while (ti < 4u && !(s_tint_ub[ti].ub && s_tint_ub[ti].mat == mat_ub && s_tint_ub[ti].tint == tv && s_tint_ub[ti].unlit == unlit)) ti++;
        OskShMaterial *t = ti < 4u ? NULL : (OskShMaterial *)gfx_frame_alloc(sizeof(OskShMaterial), 16);
        if (ti < 4u) {
            mat_ub = s_tint_ub[ti].ub;
        } else if (t) {
            OskShMaterial tmp; /* edited in cached memory: the ring is uncached, read back it would stall */
            /* the shared block's cached copy when this is it (an animated copy lives in the ring: read that) */
            memcpy(&tmp, mat_ub == d->mat_ub ? gfx_matblock_cpu(d->mat_slot, mat_ub) : mat_ub, sizeof tmp);
            for (int c = 0; c < 3; c++) tmp.v[OSK_M_EMIT][c] *= (f32)tint[c] * (1.0f / 255.0f);
            tmp.v[OSK_M_EMIT][3] *= (f32)tint[3] * (1.0f / 255.0f); /* issue #4: weapon blood fades (emittance: 255) */
            if (unlit) tmp.v[OSK_M_PARAMS][2] = 0.0f; /* Effect_Lighting influence */
            memcpy(t, &tmp, sizeof tmp);
            s_tint_ub[s_tint_next].mat = mat_ub, s_tint_ub[s_tint_next].ub = t, s_tint_ub[s_tint_next].tint = tv, s_tint_ub[s_tint_next].unlit = unlit;
            s_tint_next = (s_tint_next + 1u) & 3u;
            mat_ub = t;
        }
    }
    if (s_draw_look) mat_ub = look_block(mat_ub, mat_ub == d->mat_ub ? (const OskShMaterial *)gfx_matblock_cpu(d->mat_slot, mat_ub) : (const OskShMaterial *)mat_ub, d->alpha_ref > 0.0f);
    {
        const int need_vm = (p->v_ub_mask & (1u << OSK_UB_MATERIAL)) && mat_ub != g_gfx.cur_vmat_ub;
        const int need_fm = (p->f_ub_mask & (1u << OSK_UB_MATERIAL)) && mat_ub != g_gfx.cur_fmat_ub;
        if (need_vm) {
            sceGxmSetVertexUniformBuffer(ctx, OSK_UB_MATERIAL, mat_ub);
            g_gfx.cur_vmat_ub = mat_ub;
        }
        if (need_fm) {
            sceGxmSetFragmentUniformBuffer(ctx, OSK_UB_MATERIAL, mat_ub);
            g_gfx.cur_fmat_ub = mat_ub;
        }
        if (need_vm || need_fm) g_gfx_extra_building.ub_binds++;
    }
    s_terrain_draw = d->vb2 != NULL;
    if (p->tex_units) set_diffuse(d);
    if (d->vb2) {
        for (int l = 0; l < 4 && l + 1 < p->tex_units; l++) set_texture(l + 1, gfx_texture_get(d->layer[l]));
    } else if (p->sampler_normal >= 0) {
        set_texture(p->sampler_normal, gfx_normal_texture_get(d->normal));
        /* T-CHARS FaceGen: facetint + detail map (white fallback = neutral tint 1 / detail off via material EXTRA0.x) */
        if (p->sampler_facetint >= 0) set_texture(p->sampler_facetint, gfx_texture_get(d->layer[0]));
        if (p->sampler_detail >= 0) set_texture(p->sampler_detail, gfx_texture_get(d->layer[1]));
        /* T-CHARS2: subsurface + specular (black / white fallbacks never happen: the programs are chosen only with
         * the texture key present), eye cube + mask */
        if (p->sampler_subspec >= 0) set_texture(p->sampler_subspec, gfx_texture_get(d->layer[2]));
        if (p->sampler_envmask >= 0) set_texture(p->sampler_envmask, gfx_texture_get(d->layer[2]));
        if (p->sampler_env >= 0) set_texture(p->sampler_env, gfx_texture_get(d->layer[3]));
        if (p->sampler_glow >= 0) set_texture(p->sampler_glow, gfx_texture_get(d->layer[0])); /* T-INTROVIS */
    } else if (p->sampler_glow >= 0) { /* T-INTROVIS lit_glow_f */
        set_texture(p->sampler_glow, gfx_texture_get(d->layer[0]));
    } else if (p->tex_units > 1) { /* second plain sampler (sky cloud layer 1) */
        set_texture(1, gfx_texture_get(d->layer[0]));
    }
    s_terrain_draw = 0;
    return p;
}

/* 1st-person depth isolation (osk_gfx_set_first_person): the items of this range draw with depth in [0, 0.1].
 * Matched by the list's item array, not the list: T-RT submits a copy of the game's OskDrawList (RT.list). */
static const OskDrawItem *s_fp_items;
static u32 s_fp_first, s_fp_count;
static const OskDrawItem *s_fp_lo, *s_fp_hi;
static int s_fp_vp; /* the viewport currently compressed */
static int s_fp_copy = -1; /* draw_membranes: its items are copies; 1 = of one in that range, 0 = not */

void osk_gfx_set_first_person(const OskDrawList *list, u32 first, u32 count) {
    s_fp_items = (count && list) ? list->items : NULL;
    s_fp_first = first;
    s_fp_count = count;
}

static inline int fp_item(const OskDrawItem *it) { return s_fp_copy >= 0 ? s_fp_copy : it >= s_fp_lo && it < s_fp_hi; }

static void fp_viewport(const OskDrawItem *it) {
    const int fp = fp_item(it);
    if (fp == s_fp_vp) return;
    gfx_viewport_depth(fp ? 0.1f : 1.0f);
    s_fp_vp = fp;
    if (fp) g_gfx_extra_building.fp_draws++;
}

/* Draws outside abi_draw's per-item test (instanced runs, shadow volumes, sky, decals, weather) use the full range. */
static inline void fp_viewport_reset(void) {
    if (s_fp_vp) {
        gfx_viewport_depth(1.0f);
        s_fp_vp = 0;
    }
}

/* The fragment default uniform buffer of program `prog` (bound): n floats at `off`. */
static void frag_default(int prog, u32 off, const f32 *v, u32 n) {
    if ((g_gfx.bind_filter & 4u) && s_fdef.prog == prog && s_fdef.off == off && s_fdef.n == n && !memcmp(s_fdef.v, v, n * sizeof *v)) {
        g_gfx_extra_building.ub_reuses++;
        return;
    }
    void *fb = NULL;
    s_fdef.prog = -1;
    if (sceGxmReserveFragmentDefaultUniformBuffer(g_gfx.ctx, &fb) < 0 || !fb) return;
    memcpy((float *)fb + off, v, n * sizeof *v);
    memcpy(s_fdef.v, v, n * sizeof *v);
    s_fdef.prog = prog, s_fdef.off = off, s_fdef.n = n;
}

static const u16 *fx_seen(const OskDrawItem *it, const GfxMeshObj *m, const OskFrameView *view, u32 lod, u32 *n);
/* gfx_unseen.h's numbers in the chip's visibility buffer: each slot has OSK_UNSEEN_IDS of them, each core all slots. */
#define UNSEEN_STRIDE (OSK_UNSEEN_SLOTS * OSK_UNSEEN_IDS)
static OskUnseen s_unseen;
static GfxMem s_unseen_mem;
static int s_unseen_on; /* 0 = not asked for yet, -1 = no memory */
static f32 s_unseen_dir[3], s_unseen_at[3];
static int s_unseen_turns, s_unseen_jumps;

void gfx_unseen_begin(void) { /* before the picture's scene */
    if (!s_unseen_on) {
        s_unseen_on = gfx_mem_alloc(OSK_UNSEEN_CORES * UNSEEN_STRIDE * sizeof(u32), 256, GFX_POOL_MAIN, &s_unseen_mem) ? -1 : 1;
        if (s_unseen_on > 0) {
            memset(s_unseen_mem.ptr, 0, OSK_UNSEEN_CORES * UNSEEN_STRIDE * sizeof(u32));
            if (sceGxmSetVisibilityBuffer(g_gfx.ctx, s_unseen_mem.ptr, UNSEEN_STRIDE * sizeof(u32)) < 0) s_unseen_on = -1;
        }
        s_unseen.read = g_gfx.frame - 1u, s_unseen.blind = 1;
        GFX_LOGI("visibility test: %s", s_unseen_on > 0 ? "on" : "not to be had");
    }
    if (s_unseen_on < 0) return;
    u32 *base = (u32 *)s_unseen_mem.ptr;
    for (u32 f = s_unseen.read + 1u; (s32)(g_gfx.completed - f) >= 0 && f != g_gfx.frame; f++)
        osk_unseen_answer(&s_unseen, f, base + (f % OSK_UNSEEN_SLOTS) * OSK_UNSEEN_IDS, UNSEEN_STRIDE);
    osk_unseen_begin(&s_unseen, g_gfx.frame);
    for (u32 c = 0; c < OSK_UNSEEN_CORES; c++)
        memset(base + c * UNSEEN_STRIDE + (g_gfx.frame % OSK_UNSEEN_SLOTS) * OSK_UNSEEN_IDS, 0, OSK_UNSEEN_IDS * sizeof(u32));
}
static void unseen_test(u32 id) { /* what is drawn from here on counts for this number; OSK_UNSEEN_IDS = no more */
    SceGxmContext *ctx = g_gfx.ctx;
    if (s_unseen_on <= 0) return;
    if (id == OSK_UNSEEN_IDS) {
        sceGxmSetFrontVisibilityTestEnable(ctx, SCE_GXM_VISIBILITY_TEST_DISABLED);
        return;
    }
    sceGxmSetFrontVisibilityTestIndex(ctx, (g_gfx.frame % OSK_UNSEEN_SLOTS) * OSK_UNSEEN_IDS + id);
    sceGxmSetFrontVisibilityTestOp(ctx, SCE_GXM_VISIBILITY_TEST_OP_SET);
    sceGxmSetFrontVisibilityTestEnable(ctx, SCE_GXM_VISIBILITY_TEST_ENABLED);
}
static void unseen_view(const OskFrameView *v) { /* once a frame: does the view turn (0.2 degrees a frame), does it jump */
    f32 dot = 0.0f, d2 = 0.0f;
    for (int a = 0; a < 3; a++) {
        const f32 f = v->view[8 + a], d = v->cam_pos[a] - s_unseen_at[a];
        dot += f * s_unseen_dir[a], d2 += d * d;
        s_unseen_dir[a] = f, s_unseen_at[a] = v->cam_pos[a];
    }
    s_unseen_turns = dot < 0.999994f;
    s_unseen_jumps = d2 > 100.0f * 100.0f;
}
/* How much of 1/OSK_UNSEEN_FULL of it to draw. */
static u32 unseen_ask(const OskManyOne *o) {
    int fresh = s_unseen_jumps;
    if (s_unseen_on <= 0) return OSK_UNSEEN_FULL;
    if (s_unseen_turns && !fresh) fresh = osk_run_sphere(&s_sides, o->ball, o->ball[3]) != 1;
    return osk_unseen_ask(&s_unseen, o->id, o->world, g_gfx.frame, fresh);
}

/* OSK_DRAW_MANY, after the first one's program, state, texture and frame block are set (abi_draw). */
static void many_draw(const OskDrawItem *it, const GfxSubDraw *d, int prog, const GfxProgram *p, const OskFrameView *view) {
    struct { const void *from, *ub; u32 tint; } mat[4]; /* the last tinted copies of the material block (they have one between them) */
    u32 mat_next = 0;
    SceGxmContext *ctx = g_gfx.ctx;
    OskRenderStats *st = &g_gfx.stats_building;
    const OskManyDraw *l = it->many;
    const int plain = d->eff_plain && osk_draw_emittance(it), unlit = d->eff_lit && osk_draw_emittance(it);
    const int in_v = (p->v_ub_mask & (1u << OSK_UB_MATERIAL)) != 0, in_f = (p->f_ub_mask & (1u << OSK_UB_MATERIAL)) != 0;
    const u64 t0 = gfx_time_us();
    OskDrawItem t = *it;
    t.many = NULL, t.snow = 0;
    memset(mat, 0, sizeof mat);
    for (u32 i = 0; i < l->count; i++) {
        const OskManyOne *o = &l->one[i];
        if (osk_run_sphere(&s_sides, o->ball, o->ball[3]) < 0) continue; /* (the list is of more than the view, see clouds_emit) */
        const u32 show = o->tint[3] && !plain ? unseen_ask(o) : OSK_UNSEEN_FULL; /* (first: four in five are behind something, and their meshes not in the cache) */
        if (!show) continue;
        const GfxMeshObj *m = gfx_mesh_fast(o->mesh);
        if (!m || o->submesh >= m->sub_count || o->model >= OSK_MANY_MODELS) continue;
        const GfxSubDraw *s = &m->subs[o->submesh];
        if (s->program != d->program || s->state != d->state || s->diffuse != d->diffuse || !s->mat_ub || !s->index_count) continue; /* (never: one material) */
        t.mesh = o->mesh, t.submesh = o->submesh, t.world = o->world;
        memcpy(t.tint, o->tint, 4);
        if (show < OSK_UNSEEN_FULL) t.tint[3] = (u8)(o->tint[3] * show / OSK_UNSEEN_FULL), t.tint[3] += !t.tint[3];
        u32 n = 0;
        const u16 *ib = m->fx ? fx_seen(&t, m, view, 0, &n) : NULL;
        if (!ib || n + (m->fx->clear ? 0u : 48u) >= s->index_count) ib = s->ib, n = s->index_count;
        else g_gfx_extra_building.fx_tris_skipped += (s->index_count - n) / 3u;
        if (!n) continue;
        const f32 (*own)[4];
        const void *ub = gfx_sub_block(s, &own);
        if (o->tint[3] && !plain) {
            u32 tv, c = 0;
            memcpy(&tv, t.tint, 4);
            while (c < 4u && !(mat[c].from == ub && mat[c].tint == tv)) c++;
            OskShMaterial *copy = c < 4u ? NULL : (OskShMaterial *)gfx_frame_alloc(sizeof(OskShMaterial), 16);
            if (copy) { /* as abi_bind */
                OskShMaterial tmp;
                memcpy(&tmp, own, sizeof tmp);
                for (int k = 0; k < 3; k++) tmp.v[OSK_M_EMIT][k] *= (f32)t.tint[k] * (1.0f / 255.0f);
                tmp.v[OSK_M_EMIT][3] *= (f32)t.tint[3] * (1.0f / 255.0f);
                if (unlit) tmp.v[OSK_M_PARAMS][2] = 0.0f;
                memcpy(copy, &tmp, sizeof tmp);
                c = mat_next++ & 3u;
                mat[c].from = ub, mat[c].tint = tv, mat[c].ub = copy;
            }
            if (c < 4u) ub = mat[c].ub;
        }
        if (in_v && ub != g_gfx.cur_vmat_ub) sceGxmSetVertexUniformBuffer(ctx, OSK_UB_MATERIAL, ub), g_gfx.cur_vmat_ub = ub;
        if (in_f && ub != g_gfx.cur_fmat_ub) sceGxmSetFragmentUniformBuffer(ctx, OSK_UB_MATERIAL, ub), g_gfx.cur_fmat_ub = ub;
        write_vertex_default(&t, m, s, p, view, NULL);
        set_vb(0, s->vb);
        unseen_test(o->id < OSK_UNSEEN_SURE ? o->id : OSK_UNSEEN_IDS);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, n);
        st->draw_calls++;
        st->triangles += n / 3;
        g_gfx_extra_building.clouds++;
        g_gfx_extra_building.clouds_cut += n < s->index_count;
    }
    unseen_test(OSK_UNSEEN_IDS);
    g_gfx_extra_building.unseen = s_unseen.hidden;
    g_gfx_extra_building.clouds_us += (u32)(gfx_time_us() - t0);
    (void)prog;
}
static void abi_draw(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, int prog, const OskFrameView *view,
                     const OskShFrame *frame_ub, const f32 *blk) {
    SceGxmContext *ctx = g_gfx.ctx;
    if (d->sheer && !s_draw_look && gfx_sub_unseen(d)) return;
    if (s_fp_lo || s_fp_copy >= 0) fp_viewport(it);
    OskRenderStats *st = &g_gfx.stats_building;
    u8 shade = it->sun_shade;
    const void *sv = it->sun_verts ? gfx_sun_verts(it, m, d->vb) : NULL;
    if (sv) { /* each vertex its own share of the sun */
        const int tw = gfx_program_sun(prog);
        if (tw >= 0) prog = tw, shade = 0;
        else sv = NULL;
    }
    const OskShFrame *orig_ub = frame_ub;
    const OskShFrame *ls_ub = s_draw_lset ? lset_frame(frame_ub, s_draw_lset, shade) : NULL; /* T-LIGHTSETS */
    if (ls_ub) frame_ub = ls_ub;
    else if (shade) frame_ub = shaded_frame(frame_ub, shade); /* T-CHARS3 */
    if (!s_draw_lset && gfx_program(prog)->is_pl1 && s_draw_pl_mask > 1u)
        frame_ub = pl1_frame(frame_ub, s_draw_pl_mask, shade); /* T-NEON2 (Plan #5) */
    s_draw_lset_eff = (ls_ub && ls_ub != orig_ub) ? s_draw_lset : 0u;
    GfxProgram *p = abi_bind(d, prog, frame_ub, d->eff_plain && osk_draw_emittance(it) ? NULL : it->tint, d->eff_lit && osk_draw_emittance(it));
    if (it->snow == OSK_DRAW_MANY) {
        many_draw(it, d, prog, p, view);
        return;
    }
    if (p->bones.param || is_skinned_item(it, m)) g_gfx_extra_building.skinned_draws++;
    write_vertex_default(it, m, d, p, view, blk);
    if (p->fade.param) { /* IGN cross-fade (positive = incoming fade-in, negative = complementary outgoing LOD fade-out) */
        void *fb = NULL;
        if (sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fb) >= 0 && fb) {
            f32 fv = (f32)(s_draw_fade & 0xFFu) * (1.0f / 255.0f);
            if (s_draw_fade & 0x100u) fv = -fv;
            memcpy((float *)fb + p->fade.offset, &fv, sizeof(f32));
            if (p->veil.param) {
                f32 vl[4] = {0.f, 0.f, 0.f, 0.f};
                if (it->snow == OSK_DRAW_BODY && it->tint[3] && !it->lod) {
                    const u8 *t = it->tint, rg = t[0] > t[1] ? t[0] : t[1], top = rg > t[2] ? rg : t[2]; /* the hue, and how bright the shader is */
                    for (int k = 0; k < 3 && top; k++) vl[k] = (f32)t[k] / (f32)top;
                    vl[3] = (f32)top * (f32)t[3] * (0.75f / (255.0f * 255.0f));
                }
                memcpy((float *)fb + p->veil.offset, vl, sizeof vl);
            }
        }
        s_frag_dirty = 1;
    }
    if (p->cut.param) { /* T-LODHOLE: hidden-cell mask rows (the ABI's only fragment default-buffer uniform) */
        static const f32 k_none[4] = {0, 0, 0, 0};
        frag_default(prog, p->cut.offset, (it->lod && it->lod_cut) ? it->lod_cut->rows : k_none, 4);
        s_frag_dirty = 1; /* the bring-up path re-reserves its own fragment defaults */
        g_gfx_extra_building.lod_cut_draws++;
    }
    if (m && m->synth == OSK_SYNTH_RIBBON) { /* its triangles are this frame's: copied into the frame ring */
        const OskParticleDraw *pd = it->particles;
        void *vb = pd && pd->nidx ? gfx_frame_alloc(pd->nverts * 20u, 16) : NULL;
        u16 *ri = vb ? (u16 *)gfx_frame_alloc(pd->nidx * 2u, 16) : NULL;
        if (!ri) {
            if (pd && pd->nidx) g_gfx_extra_building.particle_ring_fail++;
            return;
        }
        memcpy(vb, pd->verts, pd->nverts * 20u);
        memcpy(ri, pd->idx, pd->nidx * 2u);
        set_vb(0, vb);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ri, pd->nidx);
        st->draw_calls++;
        st->triangles += pd->nidx / 3;
        g_gfx_extra_building.particle_draws++;
        return;
    }
    set_vb(0, d->vb);
    if (p->layout == GFX_VL_PARTICLE) { /* T-PARTICLES: one instance per particle, copied into the frame ring */
        const OskParticleDraw *pd = it->particles;
        u32 n = pd ? pd->count : 0;
        if (n > 65535u) n = 65535u;
        void *ibuf = n ? gfx_frame_alloc(n * 32u, 16) : NULL;
        if (!ibuf) {
            if (n) g_gfx_extra_building.particle_ring_fail++;
            return;
        }
        memcpy(ibuf, pd->inst, n * 32u);
        set_vb(1, ibuf);
        sceGxmDrawInstanced(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, d->ib, d->index_count * n, d->index_count);
        st->draw_calls++;
        st->triangles += d->index_count / 3 * n;
        g_gfx_extra_building.particle_draws++;
        g_gfx_extra_building.particles_drawn += n;
        return;
    }
    const u16 *ib = d->ib;
    if (sv) {
        set_vb(1, sv);
        g_gfx_extra_building.sun_vert_draws++;
    }
    if (d->vb2) {
        set_vb(1, d->vb2);
        if (g_gfx.dbg & OSK_GFX_DBG_TERRAIN_ROWMAJOR) ib += d->index_count; /* pre-E6 row-major copy (gfx_resource.c) */
    }
    const u32 dd = g_gfx.dbg & (OSK_GFX_DBG_DRAW_DUP | OSK_GFX_DBG_DRAW_SPLIT | OSK_GFX_DBG_DRAW_CPU_PAD);
    if (dd) {
        dbg_draw(it, m, d, p, view, ib, dd, blk);
    } else {
        if (s_draw_spans) {
            u32 n = 0;
            for (u32 i = 0; i < s_draw_spans; i++) {
                sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib + s_draw_span[i].first, s_draw_span[i].count);
                n += s_draw_span[i].count;
            }
            st->draw_calls += s_draw_spans;
            st->triangles += n / 3;
            g_gfx_extra_building.run_draws += s_draw_spans - 1u;
            g_gfx_extra_building.run_tris_skipped += (d->index_count - n) / 3;
            return;
        }
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, d->index_count);
        st->draw_calls++;
    }
    st->triangles += d->index_count / 3;
}

/* The runs of level `lod` of a submesh, one = the box around all of it (NULL: none, drawn whole). */
static inline const OskMeshRun *sub_runs(const GfxMeshObj *m, u32 sub, u32 lod, u32 *n) {
    const OskMeshRuns *r = m->runs;
    if (!r || !(g_gfx.mesh_runs & 1u) || lod >= r->levels || sub >= r->submeshes) return NULL;
    const u32 *first = osk_mesh_runs_first(r) + lod * r->submeshes + sub;
    *n = first[1] - first[0];
    return *n ? osk_mesh_runs_run(r) + first[0] : NULL;
}

static inline int fp_item(const OskDrawItem *it);
/* What the runs' boxes hold for: a mesh that stands still in its own place, drawn with the world's camera. */
static inline int run_item(const OskDrawItem *it, const GfxSubDraw *d) {
    return d && !it->bones && !it->particles && !d->vb2 && it->pass != OSK_PASS_SKY && !fp_item(it);
}

/* Haze (asset/fx_trim.h): the triangles with any opacity from here, in the frame's ring; NULL = drawn as it is. */
/* A cloud bank (asset/fx_clear.h): its triangles that show, one list a frame for all its places. */
static const u16 *clear_seen(GfxMeshObj *m, const GfxSubDraw *d, u32 *n) {
    enum { MOST = 64 * 512, A_FRAME = 2 };
    static u8 *map[2];
    static struct { OskGpuTexture tex; const void *data; const u8 *most; u32 id, w, h; } at;
    static u32 frame, done;
    OskFxClear *c = osk_fx_trim_clear(m->fx);
    if (d->program_pal < 0 || !d->layer[0] || d->index_count != c->tris * 3u) return NULL; /* (its palette is not there yet: another program) */
    if (frame != g_gfx.frame) {
        frame = g_gfx.frame, done = 0;
        const SceGxmTexture *t = gfx_texture_get(d->diffuse);
        const void *data = t ? sceGxmTextureGetData(t) : NULL;
        if (at.tex != d->diffuse || at.data != data) { /* it came, or came larger: once, about a millisecond */
            at.tex = d->diffuse, at.data = data, at.most = NULL;
            for (int i = 0; i < 2; i++)
                if (!map[i]) map[i] = (u8 *)malloc(MOST);
            u8 *a = (u8 *)malloc(MOST);
            u8 *to = map[++at.id & 1u];
            if (a && to && gfx_texture_alpha(d->diffuse, a, MOST, &at.w, &at.h)) osk_fx_clear_map(a, to, at.w, at.h), at.most = to;
            free(a);
        }
    }
    if (!at.most || at.tex != d->diffuse) return NULL;
    const f32 (*b)[4];
    gfx_sub_block(d, &b);
    const f32 *fo = b[OSK_M_EXTRA0], k = b[OSK_M_EMIT][3] * (fo[2] > fo[3] ? fo[2] : fo[3]);
    if (!osk_fx_clear_holds(c, at.id, at.w, at.h, b[OSK_M_UV], k)) {
        if (done >= A_FRAME) return NULL; /* the others in the next frames: whole until then */
        if (!c->ib[0]) {
            const u32 one = OSK_ALIGN_UP(c->tris * 6u, 16u);
            if (c->frame == ~0u || gfx_mem_alloc(2u * one, 16, GFX_POOL_MAIN, &m->fx_mem) < 0) { c->frame = ~0u; return NULL; }
            c->ib[0] = (u16 *)m->fx_mem.ptr, c->ib[1] = (u16 *)(void *)((u8 *)m->fx_mem.ptr + one);
        } else if (g_gfx.frame - c->frame < 4u) return NULL; /* (the chip may still read the other one) */
        done++;
        const u64 t0 = gfx_time_us();
        osk_fx_clear_update(c, at.id, at.most, at.w, at.h, b[OSK_M_UV], k);
        c->now ^= 1u, c->frame = g_gfx.frame;
        osk_fx_clear_list(c, c->ib[c->now]);
        g_gfx_extra_building.clouds_new_us += (u32)(gfx_time_us() - t0);
    }
    *n = c->left * 3u;
    return c->ib[c->now];
}

/* A place in the world -> in the mesh's own space; returns 1 / its scale, 0 = none. */
static f32 into_mesh(const f32 *w, f32 p[3]) {
    const f32 s2 = w[0] * w[0] + w[4] * w[4] + w[8] * w[8];
    if (!(s2 > 1e-8f)) return 0.0f;
    const f32 d[3] = {p[0] - w[3], p[1] - w[7], p[2] - w[11]};
    for (int a = 0; a < 3; a++) p[a] = (w[a] * d[0] + w[4 + a] * d[1] + w[8 + a] * d[2]) / s2;
    return 1.0f / sqrtf(s2);
}
/* The camera in the mesh's own space (refs are uniformly scaled); 0 = it covers too little of the picture to be worth the time. */
static int fx_eye(const OskDrawItem *it, const GfxMeshObj *m, const OskFrameView *view, const OskFxTrimList *l, f32 eye[3]) {
    memcpy(eye, view->cam_pos, 3 * sizeof(f32));
    if (it->world && !into_mesh(it->world, eye)) return 0;
    const f32 *b = m->subs[it->submesh].sphere; /* only where it covers so much that the GPU saves more than this costs */
    const f32 c[3] = {b[0] - eye[0], b[1] - eye[1], b[2] - eye[2]};
    return !(b[3] >= 0.0f && 7000.0f * b[3] * b[3] < (f32)l->vertices * (c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
}
static const u16 *fx_seen(const OskDrawItem *it, const GfxMeshObj *m, const OskFrameView *view, u32 lod, u32 *n) {
    if (m->fx->clear) return lod || !(g_gfx.mesh_runs & 8u) ? NULL : clear_seen((GfxMeshObj *)m, &m->subs[it->submesh], n);
    if (!m->fx || lod || !(g_gfx.mesh_runs & 8u) || it->bones || it->particles || fp_item(it)) return NULL;
    const OskFxTrimList *l = osk_fx_trim_list(m->fx, it->submesh);
    f32 eye[3];
    if (!l || !fx_eye(it, m, view, l, eye)) return NULL;
    const u32 bytes = l->indices * (u32)sizeof(u16);
    if (OSK_ALIGN_UP(g_gfx.ring_used, 16u) + bytes + GFX_INST_RING_RESERVE > g_gfx.ring_seg_size) return NULL;
    u16 *out = (u16 *)gfx_frame_alloc(bytes, 16);
    if (!out) return NULL;
    *n = osk_fx_trim(m->fx, l, eye, out);
    return out;
}

/* An effect lit per pixel (PLV_EFFECT_PX) with a list of its triangles: the ones its lamps reach in ib[0], the others, which take the
 * cheap program and look the same, in ib[1]; both in the frame's ring. The mist over a camp is 1600 units wide, its fire reaches 400:
 * 1.5 ms. 0 = drawn as it is. */
static int fx_lit_split(const OskDrawItem *it, const GfxMeshObj *m, const OskFrameView *view, u32 lod, OskLsetKey key, const u16 *ib[2], u32 n[2]) {
    enum { MOST = 12288 };
    static u16 seen[MOST];
    if (!m->fx || m->fx->clear || lod || !(g_gfx.mesh_runs & 8u) || it->bones || it->particles || fp_item(it)) return 0;
    const OskFxTrimList *l = osk_fx_trim_list(m->fx, it->submesh);
    f32 eye[3], ball[OSK_LSET_SLOTS][4];
    if (!l || l->indices > MOST || !fx_eye(it, m, view, l, eye)) return 0;
    u32 balls = 0;
    for (key = osk_lset_lights(key); key && balls < OSK_LSET_SLOTS; key >>= 8, balls++) {
        const u32 q = (u32)(key & 255u) >> OSK_LSET_WSHIFT;
        f32 *b = ball[balls], k = 1.0f;
        b[0] = s_ls.x[q], b[1] = s_ls.y[q], b[2] = s_ls.z[q];
        if (it->world && !((k = into_mesh(it->world, b)) > 0.0f)) return 0;
        b[3] = s_ls.r[q] * k * 1.01f + 1.0f; /* (the shader's rounding) */
    }
    const u32 most = osk_fx_trim(m->fx, l, eye, seen), bytes = most * 2u * (u32)sizeof(u16);
    n[0] = n[1] = 0;
    if (!most) return 1;
    if (OSK_ALIGN_UP(g_gfx.ring_used, 16u) + bytes + GFX_INST_RING_RESERVE > g_gfx.ring_seg_size) return 0;
    u16 *out = (u16 *)gfx_frame_alloc(bytes, 16);
    if (!out) return 0;
    n[0] = osk_fx_split(m->fx, l, seen, most, (const f32(*)[4])ball, balls, out), n[1] = most - n[0];
    ib[0] = out, ib[1] = out + most;
    return 1;
}

static void fx_lit_draw(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, u32 i, int prog, const OskFrameView *view, const OskShFrame *frame_ub,
                        const u16 *const ib[2], const u32 n[2]) {
    GfxSubDraw part = *d;
    s_draw_spans = 0;
    s_draw_fade = s_pi[i].fade;
    if (n[1]) {
        const u8 plv = s_pi[i].plv, pl = s_pi[i].pl;
        s_pi[i].plv = 0, s_pi[i].pl = 0;
        const int dark = item_prog(i, d);
        s_pi[i].plv = plv, s_pi[i].pl = pl;
        part.ib = ib[1], part.index_count = n[1];
        s_draw_pl_mask = 0, s_draw_lset = dark >= 0 ? 0u : s_pi[i].lset;
        abi_draw(it, m, &part, dark >= 0 ? dark : prog, view, frame_ub, s_pi[i].blk_of ? s_blk[s_pi[i].blk_of - 1] : NULL);
    }
    if (n[0]) {
        g_gfx_extra_building.plv_draws++;
        part.ib = ib[0], part.index_count = n[0];
        s_draw_pl_mask = s_pi[i].pl, s_draw_lset = s_pi[i].lset;
        abi_draw(it, m, &part, prog, view, frame_ub, s_pi[i].blk_of ? s_blk[s_pi[i].blk_of - 1] : NULL);
    }
    s_draw_fade = 255, s_draw_pl_mask = 0, s_draw_lset = 0;
    if (it->pass == OSK_PASS_TRANSLUCENT) g_gfx_extra_building.translucent_draws++;
}

#define CUT_MIN_TRIS 256u /* fewer aren't worth a draw of its own: it stays with its neighbours (merged, instanced) */
/* The spans to draw of a piece that is cut at the edge of the view, 0 = nothing of it, -1 = draw it whole. */
static int cut_runs(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, u32 lod, int inside, OskRunSpan *span) {
    u32 n;
    if (s_cut_off || inside || !m->runs || !run_item(it, d)) return -1;
    const OskMeshRun *run = sub_runs(m, it->submesh, lod, &n);
    if (!run || n < 2u) return -1;
    const u32 index_count = lod ? m->lod_ranges[(lod - 1u) * m->sub_count + it->submesh].index_count : d->index_count;
    OskRunView v;
    osk_run_view(&v, &s_sides, it->world, m->pos_scale, m->pos_bias);
    const u32 ns = osk_mesh_runs_visible(&v, run, n, index_count, span, DRAW_SPANS_MAX);
    u32 kept = 0;
    for (u32 i = 0; i < ns; i++) kept += span[i].count;
    return index_count - kept >= CUT_MIN_TRIS * 3u || !ns ? (int)ns : -1;
}

/* T-V3 per-draw block of a draw (terrain's model_bias is its dequantisation bias, terrain_create): T-V3b or T-V3 builder */
static void build_block_raw(f32 *out, u32 nvec, const GfxMeshObj *m, const f32 *world) {
    static const f32 k_one[3] = {1, 1, 1}, k_zero[3] = {0, 0, 0};
    const f32 *S = m ? m->pos_scale : k_one;
    const f32 *B = m ? (m->has_model_bias ? m->model_bias : m->pos_bias) : k_zero;
    if (s_v3b & GFX_V3B_BUILDER) osk_drawblock_build(out, nvec, &s_dbf, world, S, B);
    else osk_drawblock_build_v1(out, nvec, &s_dbf, world, S, B);
}
static void build_block(f32 *out, u32 nvec, const GfxMeshObj *m, const f32 *world) {
    build_block_raw(out, nvec, m, world);
    g_gfx_extra_building.blk_builds++;
}

/* T-V3b: copy of a cached block into the default uniform buffer (uncached ring memory: 16 B stores, written once) */
static inline void copy_block(f32 *dst, const f32 *src, u32 nvec) {
#ifdef OSK_DRAWBLOCK_NEON
    for (u32 i = 0; i < nvec; i++) vst1q_f32(dst + i * 4u, vld1q_f32(src + i * 4u));
#else
    memcpy(dst, src, nvec * 16u);
#endif
}

/* T-LODHOLE: uDraw rows OSK_D_CUT..+1 of a cut twin (gfx_drawblock.h osk_drawblock_lodcut_rows; B as build_block) */
static void lod_cut_rows(f32 *o, const GfxMeshObj *m, const f32 *W, const OskLodCut *c) {
    static const f32 k_one[3] = {1, 1, 1}, k_zero[3] = {0, 0, 0};
    if (!c) { /* never with a cut item: all-zero rows put every fragment in cell (0, 0), mask rows 0 = nothing hidden */
        memset(o, 0, 8 * sizeof(f32));
        return;
    }
    const f32 *S = m ? m->pos_scale : k_one;
    const f32 *B = m ? (m->has_model_bias ? m->model_bias : m->pos_bias) : k_zero;
    osk_drawblock_lodcut_rows(o, W, S, B, c->origin, c->inv_cell);
}

/* uModel: the camera-relative 3x4 world */
static void write_model_rows(float *u, const OskDrawItem *it, const GfxMeshObj *m, const OskFrameView *view) {
    const f32 *W = it->world ? it->world : k_identity34;
    const float *cp = view->cam_pos;
    float t0 = W[3] - cp[0], t1 = W[7] - cp[1], t2 = W[11] - cp[2];
    if (m && m->has_model_bias) { /* terrain: cell origin + z bias (see gfx_resource.c terrain_create) */
        const float *b = m->model_bias;
        t0 += W[0] * b[0] + W[1] * b[1] + W[2] * b[2];
        t1 += W[4] * b[0] + W[5] * b[1] + W[6] * b[2];
        t2 += W[8] * b[0] + W[9] * b[1] + W[10] * b[2];
    }
    u[0] = W[0]; u[1] = W[1]; u[2] = W[2];  u[3] = t0;
    u[4] = W[4]; u[5] = W[5]; u[6] = W[6];  u[7] = t1;
    u[8] = W[8]; u[9] = W[9]; u[10] = W[10]; u[11] = t2;
}

/* Pre-compose camera-relative world matrix M (3x4) with bone palette B[0..nb) directly into uncached uniform ring. */
static void mul34_palette(float *dst, const float *M, const float *bones, u32 nb) {
#ifdef OSK_DRAWBLOCK_NEON
    const float32x4_t m00 = vdupq_n_f32(M[0]), m01 = vdupq_n_f32(M[1]), m02 = vdupq_n_f32(M[2]);
    const float32x4_t m10 = vdupq_n_f32(M[4]), m11 = vdupq_n_f32(M[5]), m12 = vdupq_n_f32(M[6]);
    const float32x4_t m20 = vdupq_n_f32(M[8]), m21 = vdupq_n_f32(M[9]), m22 = vdupq_n_f32(M[10]);
    const float32x4_t t0 = {0.0f, 0.0f, 0.0f, M[3]};
    const float32x4_t t1 = {0.0f, 0.0f, 0.0f, M[7]};
    const float32x4_t t2 = {0.0f, 0.0f, 0.0f, M[11]};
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
    for (u32 j = 0; j < nb; j++) {
        const float *B = bones + j * 12u;
        float *out = dst + j * 12u;
        for (int r = 0; r < 3; r++) {
            const float m0 = M[r * 4 + 0], m1 = M[r * 4 + 1], m2 = M[r * 4 + 2], m3 = M[r * 4 + 3];
            out[r * 4 + 0] = m0 * B[0] + m1 * B[4] + m2 * B[8];
            out[r * 4 + 1] = m0 * B[1] + m1 * B[5] + m2 * B[9];
            out[r * 4 + 2] = m0 * B[2] + m1 * B[6] + m2 * B[10];
            out[r * 4 + 3] = m0 * B[3] + m1 * B[7] + m2 * B[11] + m3;
        }
    }
#endif
}

/* Object-space omni point lights uPL[0..npl-1] alongside uDraw (inc_litnm_obj_pl.cg / inc_lit_obj_pl.cg). */
static void write_pl_obj(f32 *out, u32 npl, const GfxProgram *p, const OskDrawItem *it, const GfxMeshObj *m) {
    static const f32 k_zero[3] = {0.0f, 0.0f, 0.0f};
    const f32 *W = it->world;
    const f32 *B = m ? (m->has_model_bias ? m->model_bias : m->pos_bias) : k_zero;
    f32 d_invr[4][4];
    if (npl > 4u) npl = 4u;
    if (s_draw_lset_eff) {
        const OskLsetKey key = s_lst.key[s_draw_lset_eff];
        const f32 tx = W ? W[3] : 0.0f, ty = W ? W[7] : 0.0f, tz = W ? W[11] : 0.0f;
        for (u32 j = 0; j < npl; j++) {
            const u32 e = (u32)((key >> (j * 8u)) & 0xFFu);
            if (!e) { d_invr[j][0] = d_invr[j][1] = d_invr[j][2] = d_invr[j][3] = 0.0f; continue; }
            const u32 l = e >> OSK_LSET_WSHIFT;
            d_invr[j][0] = s_ls.x[l] - tx;
            d_invr[j][1] = s_ls.y[l] - ty;
            d_invr[j][2] = s_ls.z[l] - tz;
            d_invr[j][3] = 1.0f / s_ls.r[l];
        }
    } else {
        const f32 *cp = s_frame_cpu.v[OSK_F_CAM_POS];
        const f32 tcx = (W ? W[3] : 0.0f) - cp[0];
        const f32 tcy = (W ? W[7] : 0.0f) - cp[1];
        const f32 tcz = (W ? W[11] : 0.0f) - cp[2];
        for (u32 j = 0; j < npl; j++) {
            u32 slot = j;
            if (j == 0u && !s_draw_lset && p->is_pl1 && s_draw_pl_mask > 1u && !(s_draw_pl_mask & (s_draw_pl_mask - 1u)))
                slot = (s_draw_pl_mask == 2u) ? 1u : (s_draw_pl_mask == 4u) ? 2u : 3u;
            const f32 *lp = s_frame_cpu.v[OSK_F_POINT_LIGHT + 2u * slot];
            d_invr[j][0] = lp[0] - tcx;
            d_invr[j][1] = lp[1] - tcy;
            d_invr[j][2] = lp[2] - tcz;
            d_invr[j][3] = lp[3];
        }
    }
    osk_drawblock_pl_obj(out, npl, W, B, d_invr);
}

/* Per-draw vertex default uniform buffer: T-V3 block (cached copy or built here), or the legacy camera-relative uModel
 * [+ uBones palette]. Reserves a new buffer, unless the one bound was written from the same cached block for the same
 * program: the block and the program say everything it holds (world, mesh, scale, snow; the camera is the frame's). */
static void write_vertex_default(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, const GfxProgram *p,
                                 const OskFrameView *view, const f32 *blk) {
    if (!p->has_vdefault) return; /* rain and snow: everything is in their uniform blocks */
    void *vb = NULL;
    const int whole = blk && p->draw.param && !p->cut.param && !p->model.param;
    const int has_pl = p->pl_u.param != NULL;
    if (whole && blk == s_vdef_blk && (g_gfx.bind_filter & 4u) && !g_gfx.dbg &&
        (!has_pl || (s_vdef_has_pl && s_vdef_lset == s_draw_lset_eff && s_vdef_pl_mask == s_draw_pl_mask))) {
        g_gfx_extra_building.ub_reuses++;
        return;
    }
    const int is_model = !p->draw.param;
    const GfxMeshObj *bm = (is_model && m && m->has_model_bias) ? m : NULL;
    const f32 *bp = (is_model && (p->bones.param || d->bone_count == 1u) && is_skinned_item(it, m)) ? it->bones : NULL;
    const u32 mnb = (is_model && (p->bones.param || bp)) ? (d->bone_count ? d->bone_count : 1u) : 0u;
    u32 mtv = 0u;
    if (is_model && p->tint.param) memcpy(&mtv, it->actor_tint, 4u);
    const u8 msn = (is_model && p->snow.param) ? it->snow : 0u;
    if (is_model && s_vdef_m.valid && (g_gfx.bind_filter & 4u) && !g_gfx.dbg &&
        s_vdef_m.world == it->world && s_vdef_m.bias_mesh == bm && s_vdef_m.bones == bp &&
        s_vdef_m.nb == mnb && s_vdef_m.snow == msn && s_vdef_m.tint == mtv) {
        g_gfx_extra_building.ub_reuses++;
        return;
    }
    s_vdef_blk = NULL;
    s_vdef_m.valid = 0;
    if (sceGxmReserveVertexDefaultUniformBuffer(g_gfx.ctx, &vb) < 0 || !vb) {
        /* a program without a vertex default uniform buffer reached a per-draw path (never write through NULL) */
        static u32 s_logged;
        if (s_logged++ < 4)
            GFX_LOGE("draw: no vertex default uniform buffer for %s + %s (layout %d blend %d), draw skipped uniforms",
                     p->vname, p->fname, (int)p->layout, (int)p->blend);
        return;
    }
    if (p->draw.param && p->cut.param) { /* T-LODHOLE cut twin: the 8-row block + the 2 cell rows */
        float *o = (float *)vb + p->draw.offset;
        build_block(o, OSK_D_COUNT, m, it->world);
        lod_cut_rows(o + OSK_D_CUT * 4, m, it->world, it->lod ? it->lod_cut : NULL);
    } else if (p->draw.param) {
        u32 nvec = p->draw.comps / 4u;
        if (nvec > OSK_D_COUNT_EYE) nvec = OSK_D_COUNT_EYE;
        if (blk) copy_block((float *)vb + p->draw.offset, blk, nvec);
        else {
            build_block((float *)vb + p->draw.offset, nvec, m, it->world);
            if (p->is_snow && it->snow && it->snow <= s_snow_n) {
                osk_drawblock_snow((float *)vb + p->draw.offset + OSK_D_SNOW * 4, it->world, s_snow_ramp[it->snow - 1u]);
                ((float *)vb + p->draw.offset)[OSK_D_SUN * 4 + 3] = s_snow_ramp[it->snow - 1u][2];
            }
        }
        if (p->model.param) write_model_rows((float *)vb + p->model.offset, it, m, view); /* terrain_pl4_v */
        if (has_pl) write_pl_obj((float *)vb + p->pl_u.offset, p->pl_u.comps / 4u, p, it, m);
        if (whole) {
            s_vdef_blk = blk;
            s_vdef_has_pl = (u8)has_pl;
            s_vdef_lset = s_draw_lset_eff;
            s_vdef_pl_mask = s_draw_pl_mask;
        }
    } else {
        if (p->bones.param && !p->model.param) {
            /* OSK_SKIN_WORLD: pre-compose camera-relative world * bone[j] into uBones (0 uModel, 1 VS transform!) */
            float M[12];
            write_model_rows(M, it, m, view);
            float *bo = (float *)vb + p->bones.offset;
            u32 cap = p->bones_cap ? p->bones_cap : OSK_SKIN_PALETTE;
            u32 nb = d->bone_count ? d->bone_count : 1;
            if (nb > cap) nb = cap;
            if (is_skinned_item(it, m)) {
                mul34_palette(bo, M, it->bones, nb);
            } else {
                for (u32 j = 0; j < nb; j++) memcpy(bo + j * 12u, M, sizeof M);
            }
            if (cap <= 4u && nb < cap) memset(bo + nb * 12u, 0, (cap - nb) * 12u * sizeof(float)); /* inc_common: unused slots */
        } else {
            if (p->model.param) {
                if (d->bone_count == 1u && is_skinned_item(it, m) && !p->bones.param) {
                    /* 1-bone rigid actor fast path: pre-compose camera-relative world * bone[0] into uModel[3] (48 B, 0 uBones) */
                    float M[12];
                    write_model_rows(M, it, m, view);
                    mul34_palette((float *)vb + p->model.offset, M, it->bones, 1u);
                } else {
                    float *rows = (float *)vb + p->model.offset;
                    write_model_rows(rows, it, m, view);
                    if (m && m->synth == OSK_SYNTH_GRASS) /* it does not turn: its light goes there (inc_grass_vert.cg) */
                        for (int c = 0; c < 3; c++) {
                            rows[c] = view->env_valid ? view->grass_light[0][c] : view->ambient_color[c];
                            rows[4 + c] = view->env_valid ? view->grass_light[1][c] : view->sun_color[c];
                        }
                }
            }
            if (p->bones.param) {
                float *bo = (float *)vb + p->bones.offset;
                u32 cap = p->bones_cap ? p->bones_cap : OSK_SKIN_PALETTE;
                u32 nb = d->bone_count ? d->bone_count : 1;
                if (nb > cap) nb = cap;
                if (is_skinned_item(it, m)) {
                    memcpy(bo, it->bones, nb * 12 * sizeof(float));
                } else {
                    for (u32 j = 0; j < nb; j++) memcpy(bo + j * 12, k_identity34, sizeof k_identity34);
                }
                if (cap <= 4u && nb < cap) memset(bo + nb * 12u, 0, (cap - nb) * 12u * sizeof(float)); /* inc_common: unused slots */
            }
        }
        if (p->snow.param && it->snow && it->snow <= s_snow_n) { /* T-SNOW point-light twins */
            float *u = (float *)vb + p->snow.offset;
            u[0] = s_snow_ramp[it->snow - 1u][0];
            u[1] = s_snow_ramp[it->snow - 1u][1];
            u[2] = s_snow_ramp[it->snow - 1u][2];
            u[3] = 0.0f;
        }
        if (p->tint.param) /* T-CHARS: actor colour (draw.h OskDrawItem.actor_tint), w = 0 = none */
            osk_actorshade_tint_uniform((float *)vb + p->tint.offset, it->actor_tint);
        s_vdef_m.world = it->world;
        s_vdef_m.bias_mesh = bm;
        s_vdef_m.bones = bp;
        s_vdef_m.nb = mnb;
        s_vdef_m.tint = mtv;
        s_vdef_m.snow = msn;
        s_vdef_m.valid = 1;
    }
}

/* T-D1: distinct vertices referenced by idx[0..n) (frame-stamp set; u16 indices). */
static u32 count_unique(const u16 *idx, u32 n) {
    static u32 stamp[65536], gen;
    if (++gen == 0) { memset(stamp, 0, sizeof stamp); gen = 1; }
    u32 u = 0;
    for (u32 i = 0; i < n; i++)
        if (stamp[idx[i]] != gen) { stamp[idx[i]] = gen; u++; }
    return u;
}

/* T-D1 per-draw cost variants (OSK_GFX_DBG_DRAW_DUP / DRAW_SPLIT / DRAW_CPU_PAD, gfx.h). The first vertex block is
 * already written and the streams are set. */
static void dbg_draw(const OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, const GfxProgram *p,
                     const OskFrameView *view, const u16 *ib, u32 dd, const f32 *blk) {
    SceGxmContext *ctx = g_gfx.ctx;
    OskRenderStats *st = &g_gfx.stats_building;
    u32 n = d->index_count;
    if ((dd & OSK_GFX_DBG_DRAW_SPLIT) && n >= 6) {
        u32 n1 = n / 6 * 3; /* first half, whole triangles */
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, n1);
        write_vertex_default(it, m, d, p, view, blk);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib + n1, n - n1);
        st->draw_calls += 2;
        g_gfx_extra_building.dbg_extra_draws++;
        if (g_gfx.split_measure_frame == g_gfx.frame) { /* once per switch: CPU reads of the index buffers */
            u32 uf = count_unique(ib, n), u1 = count_unique(ib, n1), u2 = count_unique(ib + n1, n - n1);
            g_gfx.split_unique_verts += uf;
            g_gfx.split_extra_verts += u1 + u2 - uf;
        }
        return;
    }
    sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, n);
    st->draw_calls++;
    if (dd & OSK_GFX_DBG_DRAW_DUP) { /* same state, new vertex block, one degenerate triangle (no coverage) */
        write_vertex_default(it, m, d, p, view, blk);
        sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, g_gfx.zero_idx, 3);
        st->draw_calls++;
        g_gfx_extra_building.dbg_extra_draws++;
    } else if ((dd & OSK_GFX_DBG_DRAW_CPU_PAD) && p->draw.param) { /* control: the extra block build, no draw */
        static f32 scratch[OSK_D_COUNT_EYE * 4];
        static const f32 k_one[3] = {1, 1, 1}, k_zero[3] = {0, 0, 0};
        const f32 *S = m ? m->pos_scale : k_one;
        const f32 *B = m ? (m->has_model_bias ? m->model_bias : m->pos_bias) : k_zero;
        u32 rows = p->draw.comps / 4u;
        osk_drawblock_build(scratch, rows < OSK_D_COUNT_EYE ? rows : OSK_D_COUNT_EYE, &s_dbf, it->world, S, B);
        __asm__ volatile("" : : "r"(scratch) : "memory");
    }
}

static void draw_sky_layers(OskDrawItem *it, const GfxMeshObj *m, const GfxSubDraw *d, u32 n, const f32 *worlds,
                            const OskFrameView *view, const OskShFrame *frame_ub) {
    for (u32 i = 0; i < n; i++) {
        int prog = d[i].program;
        if (g_gfx.dbg) {
            if (gfx_program(prog)->dbg_skip & g_gfx.dbg) { g_gfx_extra_building.dbg_skipped++; continue; }
            prog = gfx_dbg_program(prog);
        }
        it->world = worlds ? worlds + i * 12 : NULL;
        abi_draw(it, m, &d[i], prog, view, frame_ub, NULL);
        g_gfx_extra_building.sky_draws++;
    }
}

/* Dynamic decals (gfx_decal.c), after the solid passes (from draw_sky, at the start of the sky pass). */
static const OskLightSets *s_decal_ls; /* this frame's lights by draw; NULL: the frame's own few */
static u32 s_decal_npl;
u32 gfx_decal_lights(const f32 at[3], f32 r, u8 *set) {
    *set = 0;
    if (!s_decal_ls) return s_decal_npl != 0;
    const u32 had = s_lst.n;
    const OskLsetKey key = s_decal_ls->n ? osk_lset_lights(osk_lset_pick(s_decal_ls, at, r, 0, NULL)) : 0;
    if (!key) return 0;
    *set = (u8)osk_lset_id(&s_lst, key);
    if (s_lst.n != had) memset(s_lset_ub[s_lst.n], 0, sizeof s_lset_ub[0]); /* (the others were emptied before the draws) */
    return *set != 0;
}
static void draw_decals(const OskFrameView *view, const OskShFrame *frame_ub) {
    if (g_gfx.in_over) return;
    const GfxSubDraw *d;
    const u8 *sets;
    u32 n = gfx_decal_draws(view, &d, &sets);
    if (!n) return;
    fp_viewport_reset();
    static f32 w[12];
    memset(w, 0, sizeof w);
    w[0] = w[5] = w[10] = 1.0f; /* identity translated to the camera: uModel = identity (camera-relative vertices) */
    w[3] = view->cam_pos[0], w[7] = view->cam_pos[1], w[11] = view->cam_pos[2];
    OskDrawItem it = {0};
    it.pass = OSK_PASS_TRANSLUCENT;
    it.world = w;
    static GfxMeshObj quads; /* the lit programs' per-draw matrix has the vertices' scale in it */
    for (int a = 0; a < 3; a++) quads.pos_scale[a] = GFX_DECAL_RANGE / 32767.0f;
    for (u32 i = 0; i < n; i++) {
        int prog = d[i].program;
        if (g_gfx.dbg) {
            if (gfx_program(prog)->dbg_skip & g_gfx.dbg) { g_gfx_extra_building.dbg_skipped++; continue; }
            prog = gfx_dbg_program(prog);
        }
        s_draw_lset = sets[i];
        abi_draw(&it, &quads, &d[i], prog, view, frame_ub, NULL);
        g_gfx_extra_building.decal_draws++;
    }
    s_draw_lset = 0;
}

/* Effect shaders over bodies (OskMembraneItem): the body's own triangles with membrane*_v / _f. Those over solid bodies after
 * the solid passes, a see-through body's right after itself (`veiled`: the low bits of its sort key, < 0 the solid ones). */
static int membrane_blend(u8 src, u8 dst) { /* D3DBLEND: 1 ZERO, 2 ONE, 3 SRCCOLOR .. 10 INVDESTCOLOR; what is drawn on has the alpha 1 */
    static const u8 ni[11] = {0, 1, 0, 2, 3, 6, 7, 0, 1, 4, 5};
    const u8 s = src < 11 ? ni[src] : 6u, d = dst < 11 ? ni[dst] : 7u;
    if (s == 6u && d == 0u) return GFX_BLEND_ADD_ALPHA;
    if (s == 6u && d == 7u) return GFX_BLEND_ALPHA;
    if (s == 0u && d == 0u) return GFX_BLEND_ADD;
    return GFX_BLEND_NI(s, d);
}
static void draw_membranes(const OskDrawList *list, const OskFrameView *view, const OskShFrame *frame_ub, s32 veiled) {
    if (!list->membranes || !list->membrane_count || view->local_map || view->world_map) return;
    for (u32 i = 0; i < list->membrane_count; i++) {
        const OskMembraneItem *mi = &list->membranes[i];
        const OskMembrane *k = mi->look;
        const int veil = (mi->item.dither_fade & OSK_FADE_VEIL) != 0;
        if (veil ? veiled < 0 || ((u32)mi->item.sort_key & 0xFFFFFFu) != (u32)veiled : veiled >= 0) continue;
        const GfxMeshObj *m = gfx_mesh_fast(mi->item.mesh);
        if (!k || !m || mi->item.submesh >= m->sub_count) continue;
        const GfxSubDraw *b = &m->subs[mi->item.submesh];
        const GfxProgram *bp = gfx_program(b->program);
        const int skinned = is_skinned_item(&mi->item, m);
        if (!bp || !b->index_count || (!skinned && m->layout != GFX_VL_STATIC && m->layout != GFX_VL_STATIC_NM && m->layout != GFX_VL_SKINNED)) continue;
        const int blend = membrane_blend(k->src, k->dst), add = blend == GFX_BLEND_ADD_ALPHA || blend == GFX_BLEND_ADD;
        const int pal = k->palette && (k->flags & 6u);
        const OskBodyLook *own = osk_look_of(list, &mi->item);
        const OskGpuTexture holes = own ? own->holes : 0;
        const f32 ref = own && own->cut >= 0.0f ? own->cut * (1.0f / 255.0f) : b->alpha_ref;
        const int cut = !holes && !(k->flags & 0x100u) && strstr(bp->fname, "_at_") != NULL && b->alpha_ref > 0.0f && ref > 0.0f;
        const int fire = pal && !add && (k->flags & 6u) == 6u && k->texture && k->edge[3] <= 0.002f && !cut && !holes; /* no edge, nothing cut */
        const int rim = add && !k->texture && !k->palette && !cut && !holes;
        const char *fs = rim ? "membrane_rim_f" : fire ? "membrane_fire_f" : pal ? (add ? "membrane_pal_add_f" : "membrane_pal_f") : (add ? "membrane_add_f" : "membrane_f");
        const char *vs = m->layout == GFX_VL_SKINNED ? (rim ? "membrane_rim_skin_v" : "membrane_skin_v") : rim ? "membrane_rim_v" : "membrane_v";
        int prog = gfx_program_lit(vs, fs, m->layout, blend);
        if (prog >= 0 && m->layout == GFX_VL_SKINNED) {
            const int small = gfx_program_skin_compact(prog, b->bone_count ? b->bone_count : 1u, 4u);
            if (small >= 0) prog = small;
        }
        if (prog < 0 || (g_gfx.dbg && (gfx_program(prog)->dbg_skip & g_gfx.dbg))) continue;
        OskShMaterial *gb = (OskShMaterial *)gfx_frame_alloc(sizeof *gb, 16), mb;
        if (!gb) return;
        const OskShMaterial *body = (const OskShMaterial *)(b->mat_ub ? gfx_matblock_cpu(b->mat_slot, b->mat_ub) : NULL);
        if (!body) continue;
        mb = *body;
        memcpy(mb.v[OSK_M_EXTRA0], body->v[OSK_M_UV], sizeof mb.v[0]);
        memcpy(mb.v[OSK_M_EMIT], k->fill, sizeof mb.v[0]);
        memcpy(mb.v[OSK_M_SPEC], k->edge, sizeof mb.v[0]);
        mb.v[OSK_M_PARAMS][0] = k->falloff;
        mb.v[OSK_M_PARAMS][1] = k->texture ? 1.0f : 0.0f;
        mb.v[OSK_M_PARAMS][2] = holes ? -(own->holes_at + 0.5f) * (1.0f / 255.0f) : cut ? ref : 0.0f;
        mb.v[OSK_M_PARAMS][3] = pal && (k->flags & 2u) ? k->scale : 1.0f;
        memcpy(mb.v[OSK_M_UV], k->uv, sizeof mb.v[0]);
        memset(mb.v[OSK_M_EXTRA1], 0, sizeof mb.v[0]);
        if (k->flags & 0x80u) { /* round the body and up it: which way it is from the camera, and the height */
            const f32 *w = mi->item.world;
            mb.v[OSK_M_UV][0] = mb.v[OSK_M_UV][1] = 0.0f;
            mb.v[OSK_M_UV][2] = fabsf(atan2f(w[7] - view->cam_pos[1], w[3] - view->cam_pos[0])) * 0.318309f * k->uv[0] + k->uv[2];
            mb.v[OSK_M_UV][3] = 0.0f;
            mb.v[OSK_M_EXTRA1][0] = k->up[0];
            mb.v[OSK_M_EXTRA1][1] = (view->cam_pos[2] - k->up[1]) * k->up[0];
        }
        mb.v[OSK_M_EXTRA1][2] = pal && (k->flags & 4u) ? 1.0f : 0.0f;
        mb.v[OSK_M_EXTRA1][3] = pal && (k->flags & 2u) ? 1.0f : 0.0f;
        memcpy(gb, &mb, sizeof mb);
        GfxSubDraw d = *b;
        d.program = (s16)prog;
        d.program_pl = d.program_pal = -1;
        d.program_solid = d.program_solid_pl = 0;
        d.state = (u16)((b->state & GFX_ST_TWO_SIDED) | GFX_ST_NO_ZWRITE | GFX_ST_DECAL);
        d.diffuse = k->texture;
        d.layer[0] = k->palette;
        d.mat_ub = gb;
        d.mat_slot = GFX_MAT_SLOT_NONE;
        d.anim = 0;
        d.clamp = 0;
        OskDrawItem it = mi->item;
        memset(it.tint, 0, sizeof it.tint);
        it.sun_shade = 0, it.sun_verts = 0, it.dither_fade = 0;
        it.pass = OSK_PASS_TRANSLUCENT;
        if (cut || holes) set_texture(2, gfx_texture_get(holes ? holes : b->diffuse));
        s_fp_copy = mi->first_person != 0;
        abi_draw(&it, m, &d, prog, view, frame_ub, NULL);
        g_gfx_extra_building.membrane_draws++;
    }
    s_fp_copy = 0;
    fp_viewport_reset();
    s_fp_copy = -1;
}

/* What metals and glass mirror (osk_material_shines): a piece's own triangles once more with shine*_v / _f, added. Solid ones
 * all together after the solid passes, see-through ones each after itself. s_pi has how the piece itself was drawn. */
#define SHINE_FAR 3000.0f   /* fEnvmapLODFadeEnd, 0.1 of 30000 units; it fades out from 2700 */
#define SHINE_MIN_PX 3.0f   /* a radius this small on the screen shows nothing of it */
/* The vertex program with the least that lights this one: is it in the sun's shadow box, how many lamps, is any a beam? */
static const char *shine_vert(const OskDrawItem *it, u32 i, int skinned) {
    const u32 pl = s_pi[i].pl;
    const int nosh = s_pi[i].nosh != 0;
    if (skinned) return nosh ? (pl ? "shine_skin_nosh_v" : "shine_skin_nosh_l0_v") : pl ? "shine_skin_v" : "shine_skin_l0_v";
    if (!pl) return nosh ? "shine_nosh_l0_v" : "shine_l0_v";
    if (!nosh || it->sun_verts) return "shine_v";
    int beam = s_pi[i].pl_spot;
    u32 n = pl & ~3u ? 4u : 2u;
    if (s_pi[i].lset && s_pi[i].lkey) { /* (pl_spot and pl say more than that of a set whose lights are half per vertex) */
        beam = 0, n = 0;
        for (OskLsetKey k = osk_lset_lights(s_pi[i].lkey); k; k >>= 8, n++)
            if ((k & 255u) && s_ls.cone[(u32)(k & 255u) >> OSK_LSET_WSHIFT] != 0.0f) beam = 1;
    }
    if (n <= 2u) return beam ? "shine_nosh_l2_v" : "shine_nosh_l2_o_v";
    return beam ? "shine_nosh_v" : "shine_nosh_o_v";
}
static void shine_draw(const OskDrawList *list, u32 i, const OskFrameView *view, const OskShFrame *frame_ub) {
    const OskDrawItem *src = &list->items[i];
    const GfxMeshObj *m = s_pi[i].mesh_of;
    const GfxSubDraw *b = s_pi[i].sub_of;
    if (!b->layer[3] || ((b->shine & GFX_SHINE_MASK) && !b->layer[2]) || !b->index_count || !b->mat_ub) return;
    f32 c[3];
    const f32 r = osk_draw_world_sphere(src->world, m->sphere, c);
    const f32 x = c[0] - view->cam_pos[0], y = c[1] - view->cam_pos[1], z = c[2] - view->cam_pos[2];
    const f32 d2 = x * x + y * y + z * z, far = SHINE_FAR + r;
    if (d2 > far * far || r * r * view->proj[5] * view->proj[5] * (GFX_H * 0.5f) * (GFX_H * 0.5f) < d2 * SHINE_MIN_PX * SHINE_MIN_PX) return;
    const f32 far_k = (SHINE_FAR - (sqrtf(d2) - r)) * (1.0f / 300.0f); /* its nearest side */
    const u32 full = (u32)((f32)(s_pi[i].fade & 0xFFu) * (far_k < 1.0f ? far_k > 0.0f ? far_k : 0.0f : 1.0f));
    if (!full) return;
    const u32 posed = s_pi[i].cskin_job_of; /* its vertices as the processor has already moved them with the bones */
    const int skinned = m->layout == GFX_VL_SKINNED && !posed;
    const int cut = b->alpha_ref > 0.0f && (b->at_two || !at_solid_on(i, b));
    static const char *const k_fs[2][3] = {{"shine_f", "shine_cut_f", "shine_clear_f"}, {"shine_mask_f", "shine_mask_cut_f", "shine_mask_clear_f"}};
    int prog = gfx_program_lit(shine_vert(src, i, skinned),
                               k_fs[(b->shine & GFX_SHINE_MASK) != 0][(b->shine & GFX_SHINE_CLEAR) ? 2 : cut ? 1 : 0], posed ? GFX_VL_STATIC_NM : m->layout, GFX_BLEND_ADD);
    if (prog >= 0 && skinned) {
        const int small = gfx_program_skin_compact(prog, b->bone_count ? b->bone_count : 1u, 4u);
        if (small >= 0) prog = small;
    }
    if (prog < 0 || (g_gfx.dbg && (gfx_program(prog)->dbg_skip & g_gfx.dbg))) return;
    GfxSubDraw d = *b;
    d.program = (s16)prog;
    d.state = (u16)((b->state & GFX_ST_TWO_SIDED) | GFX_ST_NO_ZWRITE | (s_shine_verts ? GFX_ST_DEPTH_EQUAL : GFX_ST_DECAL));
    if (posed) d.vb = s_cskin_jobs[posed - 1u].dst_vb;
    if (s_pi[i].lod) {
        const OskMeshLodRange *rg = &m->lod_ranges[(s_pi[i].lod - 1) * m->sub_count + src->submesh];
        if (!rg->index_count) return;
        d.ib = m->lod_ib + rg->index_first;
        d.index_count = rg->index_count;
    }
    OskDrawItem it = *src;
    memset(it.tint, 0, sizeof it.tint);
    if (m->layout == GFX_VL_SKINNED || full != 255u) {
        it.sun_verts = 0;
        osk_actorshade_fade(it.actor_tint, full);
    }
    const int cut_n = cut_runs(src, m, b, s_pi[i].lod, s_pi[i].inside, s_draw_span); /* only what of it lies in the view */
    if (!cut_n) return;
    s_draw_spans = cut_n > 0 ? (u32)cut_n : 0u;
    s_fp_copy = fp_item(src);
    s_draw_pl_mask = s_pi[i].pl;
    s_draw_lset = s_pi[i].lset;
    abi_draw(&it, m, &d, prog, view, frame_ub, posed ? s_cskin_blk[posed - 1u] : NULL);
    s_draw_spans = 0;
    s_draw_pl_mask = 0;
    s_draw_lset = 0;
    s_fp_copy = -1;
    g_gfx_extra_building.shine_draws++;
}
static void draw_shine(const OskDrawList *list, const u16 *order, u32 n, const OskFrameView *view, const OskShFrame *frame_ub) {
    if (s_shine_off || view->local_map || view->world_map) return;
    for (u32 k = 0; k < n; k++) {
        const u32 i = order[k];
        const GfxSubDraw *b = s_pi[i].sub_of;
        if (!b || !b->shine || look_of(i) || (list->items[i].sort_key >> OSK_SORT_PASS_SHIFT) >= OSK_PASS_SKY) continue;
        shine_draw(list, i, view, frame_ub);
    }
}

/* The lichen of Falmer caves (osk/snow.h OSK_SNOWF_GLOW): the triangles of the rock it is on once more, its light added. */
#define LICHEN_FAR 4000.0f
static void draw_lichen(const OskDrawList *list, const u16 *order, u32 n, const OskFrameView *view, const OskShFrame *frame_ub) {
    if (!s_snow_glow || view->local_map || view->world_map) return;
    for (u32 k = 0; k < n; k++) {
        const u32 i = order[k];
        const OskDrawItem *src = &list->items[i];
        const GfxSubDraw *b = s_pi[i].sub_of;
        const GfxMeshObj *m = s_pi[i].mesh_of;
        if (!src->snow || src->snow > s_snow_n || s_snow_ramp[src->snow - 1u][3] == 0.0f || !b || !b->index_count || !b->mat_ub || b->alpha_ref > 0.0f ||
            m->layout == GFX_VL_SKINNED || (src->sort_key >> OSK_SORT_PASS_SHIFT) >= OSK_PASS_SKY) continue;
        f32 c[3];
        const f32 r = osk_draw_world_sphere(src->world, m->sphere, c);
        const f32 x = c[0] - view->cam_pos[0], y = c[1] - view->cam_pos[1], z = c[2] - view->cam_pos[2];
        const f32 near_d = sqrtf(x * x + y * y + z * z) - r, far_k = (LICHEN_FAR - near_d) * (1.0f / 800.0f);
        if (far_k <= 0.0f) continue;
        const int prog = gfx_program_lit("lichen_v", "lichen_f", m->layout, GFX_BLEND_ADD);
        if (prog < 0 || (g_gfx.dbg && (gfx_program(prog)->dbg_skip & g_gfx.dbg))) return;
        GfxSubDraw d = *b;
        d.program = (s16)prog;
        d.program_pl = d.program_pal = -1;
        d.program_solid = d.program_solid_pl = 0;
        d.diffuse = s_snow_glow;
        d.layer[0] = 0;
        d.xtex = 0;
        d.state = (u16)((b->state & GFX_ST_TWO_SIDED) | GFX_ST_NO_ZWRITE | GFX_ST_DECAL);
        if (s_pi[i].lod) {
            const OskMeshLodRange *rg = &m->lod_ranges[(s_pi[i].lod - 1) * m->sub_count + src->submesh];
            if (!rg->index_count) continue;
            d.ib = m->lod_ib + rg->index_first;
            d.index_count = rg->index_count;
        }
        OskDrawItem it = *src;
        memset(it.tint, 0, sizeof it.tint);
        it.sun_verts = 0, it.sun_shade = 0;
        osk_actorshade_fade(it.actor_tint, (u32)((f32)(s_pi[i].fade & 0xFFu) * (far_k < 1.0f ? far_k : 1.0f)));
        const int cut_n = cut_runs(src, m, b, s_pi[i].lod, s_pi[i].inside, s_draw_span);
        if (!cut_n) continue;
        s_draw_spans = cut_n > 0 ? (u32)cut_n : 0u;
        s_fp_copy = 0;
        abi_draw(&it, m, &d, prog, view, frame_ub, NULL);
        s_draw_spans = 0;
        s_fp_copy = -1;
        g_gfx_extra_building.shine_draws++;
    }
}

/* Rain / snow (gfx_weather.c), after everything else of the scene. */
static void draw_weather(const OskFrameView *view, const OskShFrame *frame_ub) {
    if (g_gfx.in_over) return;
    const GfxSubDraw *d;
    const u32 n = gfx_weather_precip_draw(view, &d);
    if (!n) return;
    fp_viewport_reset();
    OskDrawItem it = {0};
    it.pass = OSK_PASS_TRANSLUCENT;
    for (u32 i = 0; i < n; i++) {
        int prog = d[i].program;
        if (g_gfx.dbg) {
            if (gfx_program(prog)->dbg_skip & g_gfx.dbg) { g_gfx_extra_building.dbg_skipped++; continue; }
            prog = gfx_dbg_program(prog);
        }
        abi_draw(&it, NULL, &d[i], prog, view, frame_ub, NULL); /* no world: uModel's translation is -camera */
        g_gfx_extra_building.precip_draws++;
    }
}

/* C6: the weathers' sky models (osk_gfx_set_sky_statics): every submesh with its own effect program, material
 * animation and blend, the model's origin at the eye (world = identity at the camera), depth pinned to the far plane
 * (gfx_viewport_far: behind everything, early-rejected where the scene covers the sky) and a frame block without fog
 * (Skyrim draws the aurora over Sovngarde's thick fog unfaded). tint scales the colour and the alpha (abi_bind). */
static void draw_sky_statics(const OskFrameView *view, const OskShFrame *frame_ub) {
    const OskSkyStaticDraw *sd;
    const u32 ns = gfx_sky_static_draws(&sd);
    if (!ns || !frame_ub) return;
    OskShFrame *nofog = NULL;
    static f32 w[12];
    memset(w, 0, sizeof w);
    w[0] = w[5] = w[10] = 1.0f;
    w[3] = view->cam_pos[0], w[7] = view->cam_pos[1], w[11] = view->cam_pos[2];
    int far_vp = 0;
    for (u32 k = 0; k < ns; k++) {
        GfxMeshObj *m = gfx_mesh_get(sd[k].mesh);
        if (!m || m->is_terrain || !sd[k].tint[3]) continue;
        if (!nofog) {
            nofog = (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16);
            if (!nofog) return;
            OskShFrame tmp; /* edited in cached memory, written to the (uncached) ring once */
            memcpy(&tmp, &s_frame_cpu, sizeof tmp);
            static const f32 k_nofog[4] = {0.0f, 0.0f, 1.0f, 0.0f};
            memcpy(tmp.v[OSK_F_FOG_PARAMS], k_nofog, sizeof k_nofog);
            tmp.v[OSK_F_FOG_NEAR][3] = 0.0f;
            tmp.v[OSK_F_FOG_FAR][3] = 0.0f;
            memcpy(nofog, &tmp, sizeof tmp);
        }
        if (!far_vp) gfx_viewport_far(), far_vp = 1;
        OskDrawItem it = {0};
        it.mesh = sd[k].mesh;
        it.pass = OSK_PASS_SKY;
        it.world = w;
        memcpy(it.tint, sd[k].tint, sizeof it.tint);
        for (u32 i = 0; i < m->sub_count; i++) {
            const GfxSubDraw *d = &m->subs[i];
            int prog = gfx_sub_program(d, 0);
            if (prog < 0 || !d->index_count) continue;
            if (g_gfx.dbg) {
                if (gfx_program(prog)->dbg_skip & g_gfx.dbg) { g_gfx_extra_building.dbg_skipped++; continue; }
                prog = gfx_dbg_program(prog);
            }
            it.submesh = (u16)i;
            abi_draw(&it, m, d, prog, view, nofog, NULL);
            g_gfx_extra_building.sky_draws++;
        }
    }
    if (far_vp) gfx_viewport_depth(1.0f);
}

static void draw_sky(const OskFrameView *view, const OskShFrame *frame_ub) {
    fp_viewport_reset();
    int prog;
    OskGpuMesh h = gfx_sky_mesh(&prog);
    GfxMeshObj *m = gfx_mesh_get(h);
    if (!m || prog < 0 || !m->subs[0].mat_ub) return;
    if (g_gfx.dbg) { /* E5 attribution variants */
        if (gfx_program(prog)->dbg_skip & g_gfx.dbg) { g_gfx_extra_building.dbg_skipped++; return; }
        prog = gfx_dbg_program(prog);
    }
    OskDrawItem it = {0};
    it.mesh = h;
    it.pass = OSK_PASS_SKY;
    abi_draw(&it, m, &m->subs[0], prog, view, frame_ub, NULL);
    g_gfx_extra_building.sky_draws++;
    const GfxSubDraw *d;
    const f32 *worlds;
    const f32 grade_alpha = s_frame_cpu.v[OSK_F_GRADE + 1][3];
    u32 n = gfx_sky_night_draws(view, grade_alpha, &d, &worlds); /* stars, moons, sun: additive */
    draw_sky_layers(&it, m, d, n, worlds, view, frame_ub);
    draw_sky_statics(view, frame_ub);
    /* T-SKY: the weather's cloud layers on their clouds.nif shapes, alpha blended over the dome in layer order */
    n = gfx_sky_cloud_draws(view, &d);
    draw_sky_layers(&it, m, d, n, NULL, view, frame_ub);
    n = gfx_sky_glare_draw(view, grade_alpha, &d, &worlds);
    draw_sky_layers(&it, m, d, n, worlds, view, frame_ub);
}

/* ---- shadows of bodies (OskDrawList.shadow) -----------------------------------------------------
 * Stencil: bit 7 = a body is what is seen here (set by the draws of OSK_DRAW_BODY items, cleared by every other one in
 * front of it), bits 0..3 = how many prisms the thing seen here is inside of. After everything solid, the prisms' front
 * and back faces count up and down (no colour, no fragment program), then one triangle over the screen darkens what has
 * a count. Without a shadow in the list the stencil is left alone. */
#define GFX_STENCIL_BODY 0x80u
static u32 s_stencil_ref;
static int s_stencil_on;
static void stencil_body(u32 ref) {
    if (!s_stencil_on || ref == s_stencil_ref) return;
    s_stencil_ref = ref;
    sceGxmSetFrontStencilRef(g_gfx.ctx, ref);
}
static void stencil_begin(const OskShadowDraw *sh) {
    s_stencil_on = sh != NULL && sh->nbatch;
    s_stencil_ref = 0;
    if (!s_stencil_on) return;
    sceGxmSetFrontStencilFunc(g_gfx.ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE, 0xFF, 0xFF);
    sceGxmSetFrontStencilRef(g_gfx.ctx, 0);
}
static void stencil_end(void) {
    if (!s_stencil_on) return;
    s_stencil_on = 0;
    sceGxmSetFrontStencilFunc(g_gfx.ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
    sceGxmSetFrontStencilRef(g_gfx.ctx, 0);
}
static void draw_shadows(const OskShadowDraw *sh) {
    static int vol = -2, dark = -2;
    SceGxmContext *c = g_gfx.ctx;
    if (!s_stencil_on) return;
    stencil_end();
    fp_viewport_reset();
    if (vol == -2) {
        vol = gfx_program_get("shadowvol_v", "bringup_clear_f", GFX_VL_POS3, GFX_BLEND_DEPTH_ONLY);
        dark = gfx_program_get("bringup_clear_v", "bringup_clear_f", GFX_VL_CLEAR, GFX_BLEND_MUL);
    }
    f32 *vb = vol >= 0 && dark >= 0 ? (f32 *)gfx_frame_alloc(sh->nverts * 12u, 16) : NULL;
    u16 *ib = vb ? (u16 *)gfx_frame_alloc(sh->nidx * 2u, 16) : NULL;
    if (!ib) return;
    memcpy(vb, sh->verts, sh->nverts * 12u);
    memcpy(ib, sh->idx, sh->nidx * 2u);

    GfxProgram *p = gfx_program(vol);
    gfx_set_program(vol);
    set_state(GFX_ST_TWO_SIDED | GFX_ST_NO_ZWRITE);
    const float none[4] = {0, 0, 0, 0};
    void *ub;
    if (sceGxmReserveFragmentDefaultUniformBuffer(c, &ub) >= 0) gfx_uniform_write(ub, &p->fu[GFX_UF_CLEAR_COLOR], none, 4);
    sceGxmSetTwoSidedEnable(c, SCE_GXM_TWO_SIDED_ENABLED);
    sceGxmSetBackDepthFunc(c, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
    sceGxmSetBackDepthWriteEnable(c, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontFragmentProgramEnable(c, SCE_GXM_FRAGMENT_PROGRAM_DISABLED);
    sceGxmSetBackFragmentProgramEnable(c, SCE_GXM_FRAGMENT_PROGRAM_DISABLED);
    sceGxmSetFrontStencilRef(c, 0);
    sceGxmSetBackStencilRef(c, 0);
    for (u32 i = 0; i < sh->nbatch; i++) {
        const SceGxmStencilOp keep = SCE_GXM_STENCIL_OP_KEEP, up = SCE_GXM_STENCIL_OP_INCR_WRAP, down = SCE_GXM_STENCIL_OP_DECR_WRAP;
        const int zf = sh->batch[i].zfail != 0;
        sceGxmSetFrontStencilFunc(c, SCE_GXM_STENCIL_FUNC_EQUAL, keep, zf ? down : keep, zf ? keep : up, GFX_STENCIL_BODY, 0x0F);
        sceGxmSetBackStencilFunc(c, SCE_GXM_STENCIL_FUNC_EQUAL, keep, zf ? up : keep, zf ? keep : down, GFX_STENCIL_BODY, 0x0F);
        if (sceGxmReserveVertexDefaultUniformBuffer(c, &ub) < 0) break;
        gfx_uniform_write(ub, &p->vu[GFX_UV_MVP], &s_frame_cpu.v[OSK_F_VIEWPROJ][0], 16);
        set_vb(0, vb + sh->batch[i].base * 3u);
        sceGxmDraw(c, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib + sh->batch[i].first, sh->batch[i].count);
        g_gfx.stats_building.draw_calls++;
        g_gfx.stats_building.triangles += sh->batch[i].count / 3u;
    }
    sceGxmSetFrontFragmentProgramEnable(c, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetBackFragmentProgramEnable(c, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetTwoSidedEnable(c, SCE_GXM_TWO_SIDED_DISABLED);

    p = gfx_program(dark);
    gfx_set_program(dark);
    set_state(GFX_ST_TWO_SIDED | GFX_ST_NO_ZWRITE | GFX_ST_NO_ZTEST);
    sceGxmSetFrontStencilFunc(c, SCE_GXM_STENCIL_FUNC_NOT_EQUAL, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0x0F, 0);
    const float tint[4] = {sh->tint[0], sh->tint[1], sh->tint[2], 1.0f};
    if (sceGxmReserveFragmentDefaultUniformBuffer(c, &ub) >= 0) {
        gfx_uniform_write(ub, &p->fu[GFX_UF_CLEAR_COLOR], tint, 4);
        set_vb(0, g_gfx.clear_tri);
        sceGxmDraw(c, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, (const u16 *)g_gfx.clear_tri + 12, 3);
        g_gfx.stats_building.draw_calls++;
    }
    s_frag_dirty = 1;
    s_stencil_on = 1;
    stencil_end();
}

/* ---- T-M2 static instancing ------------------------------------------------------------------- */

/* Length of the instancing run starting at sorted position k: candidates with the same key (pass, program, diffuse,
 * material group, mesh, submesh, LOD level) and the same mesh / submesh / LOD (the key fields are truncated). */
static u32 inst_run(const OskDrawList *list, const u64 *keys, const u16 *order, u32 k, u32 n) {
    const u32 i0 = order[k];
    const OskDrawItem *a = &list->items[i0];
    u32 e = k + 1;
    while (e < n && e - k < GFX_INST_RUN_MAX && keys[e] == keys[k] && s_pi[order[e]].inst) {
        const u32 ie = order[e];
        const OskDrawItem *b = &list->items[ie];
        if (b->mesh != a->mesh || b->submesh != a->submesh || s_pi[ie].lod != s_pi[i0].lod ||
            b->sun_shade != a->sun_shade || s_pi[ie].lset != s_pi[i0].lset || s_pi[ie].pl != s_pi[i0].pl || b->snow != a->snow ||
            fp_item(a) || fp_item(b)) break; /* 1st-person items draw alone (their own depth range) */
        e++;
    }
    return e - k;
}

/* Partition each contiguous (pass, [at_band,] sort_prog) bucket in OPAQUE / ALPHA_TEST so all singletons draw
 * before all instanced runs (r >= 2), preserving diffuse/material order in both halves and eliminating prog <->
 * prog_inst vertex-program ping-pong (often 150-350 extra sceGxmSetVertexProgram + defaults_forget calls/frame). */
static void inst_group_runs(const OskDrawList *list, u64 *keys, u16 *order, u64 *tmp_k, u16 *tmp_o, u32 n, int at_bands) {
    u32 a = 0;
    while (a < n) {
        const u32 pass = (u32)(keys[a] >> OSK_SORT_PASS_SHIFT);
        if (pass >= OSK_PASS_SKY) break;
        if (pass != OSK_PASS_OPAQUE && pass != OSK_PASS_ALPHA_TEST) {
            while (a < n && (u32)(keys[a] >> OSK_SORT_PASS_SHIFT) == pass) a++;
            continue;
        }
        const u64 mask = (at_bands && pass == OSK_PASS_ALPHA_TEST) ? ~(((u64)1 << 45) - 1u) : ~(((u64)1 << 48) - 1u);
        const u64 tag = keys[a] & mask;
        u32 b = a + 1;
        while (b < n && (keys[b] & mask) == tag) b++;
        if (b - a >= 3u) {
            u32 ns = a, ni = 0;
            for (u32 k = a; k < b;) {
                u32 r = 1u;
                if (s_pi[order[k]].inst && k + 1u < b) r = inst_run(list, keys, order, k, b);
                if (r >= 2u) {
                    memcpy(tmp_k + ni, keys + k, r * sizeof(u64));
                    memcpy(tmp_o + ni, order + k, r * sizeof(u16));
                    ni += r;
                    k += r;
                } else {
                    if (ns != k) {
                        keys[ns] = keys[k];
                        order[ns] = order[k];
                    }
                    ns++;
                    k++;
                }
            }
            if (ni && ns > a) {
                memcpy(keys + ns, tmp_k, ni * sizeof(u64));
                memcpy(order + ns, tmp_o, ni * sizeof(u16));
            }
        }
        a = b;
    }
}

/* The items at ord[0..r) are one instanced draw, which draws each of them whole: 1 = by themselves, without what lies outside
 * the view, they cost the GPU less (a draw call is worth about 64 triangles). */
static int inst_better_apart(const OskDrawList *list, const u16 *ord, u32 r) {
    const GfxMeshObj *m = s_pi[ord[0]].mesh_of;
    const u32 sub = list->items[ord[0]].submesh, lod = s_pi[ord[0]].lod;
    u32 n;
    s32 gain = 64;
    const OskMeshRun *run = sub_runs(m, sub, lod, &n);
    if (!run || n < 2u || !(g_gfx.mesh_runs & 4u) || s_cut_off) return 0;
    const u32 ic = lod ? m->lod_ranges[(lod - 1u) * m->sub_count + sub].index_count : m->subs[sub].index_count;
    for (u32 j = 0; j < r; j++) {
        OskRunView v;
        OskRunSpan sp[DRAW_SPANS_MAX];
        if (s_pi[ord[j]].inside) {
            gain -= 64;
            continue;
        }
        osk_run_view(&v, &s_sides, list->items[ord[j]].world, m->pos_scale, m->pos_bias);
        const u32 ns = osk_mesh_runs_visible(&v, run, n, ic, sp, DRAW_SPANS_MAX);
        gain += (s32)(ic / 3u) - 64 * (s32)ns;
        for (u32 i = 0; i < ns; i++) gain -= (s32)(sp[i].count / 3u);
    }
    return gain > 0;
}

/* One sceGxmDrawInstanced for the r items at ord[0..r): same submesh / LOD range / state as a separate draw of ord[0];
 * the per-instance stream holds each item's cached T-V3 block (8/9 rows) or camera-relative uModel[3] (3 rows for
 * point-light static shaders). Returns 0 when the frame ring cannot take the blocks. */
static int inst_draw(const OskDrawList *list, const u16 *ord, u32 r, int prog, const OskFrameView *view,
                     const OskShFrame *frame_ub, void **buf_io) {
    const u32 i0 = ord[0];
    const OskDrawItem *it = &list->items[i0];
    const GfxMeshObj *m = s_pi[i0].mesh_of;
    const GfxSubDraw *d = s_pi[i0].sub_of;
    const int tw = gfx_program_inst(prog);
    if (tw < 0 || !frame_ub || !d->mat_ub) return 0;
    fp_viewport_reset();
    const u32 rows = gfx_program(tw)->inst_rows, bytes = r * rows * 16u;
    const u16 *ib = d->ib;
    u32 ic = d->index_count;
    const u32 lod = s_pi[i0].lod;
    if (lod) {
        const OskMeshLodRange *rg =
            &((s_v3b & GFX_V3B_LOD_CPU) ? m->lod_ranges : m->lod_ranges_gpu)[(lod - 1) * m->sub_count + it->submesh];
        if (!rg->index_count) return 0;
        ib = m->lod_ib + rg->index_first;
        ic = rg->index_count;
    }
    f32 *buf = buf_io ? (f32 *)*buf_io : NULL; /* T-ALPHA colour pass: the depth pass's instance blocks */
    if (!buf) {
        if (OSK_ALIGN_UP(g_gfx.ring_used, 16) + bytes + GFX_INST_RING_RESERVE > g_gfx.ring_seg_size) return 0;
        buf = (f32 *)gfx_frame_alloc(bytes, 16);
        if (!buf) return 0;
        if (rows == 3u) {
            for (u32 j = 0; j < r; j++)
                write_model_rows(buf + j * 12u, &list->items[ord[j]], s_pi[ord[j]].mesh_of, view);
        } else {
            for (u32 j = 0; j < r; j++) copy_block(buf + j * rows * 4u, s_blk[s_pi[ord[j]].blk_of - 1], rows);
        }
        if (buf_io) *buf_io = buf;
    }
    SceGxmContext *ctx = g_gfx.ctx;
    const OskShFrame *ls_ub = s_pi[i0].lset ? lset_frame(frame_ub, s_pi[i0].lset, it->sun_shade) : NULL;
    if (ls_ub) frame_ub = ls_ub;
    else if (it->sun_shade) frame_ub = shaded_frame(frame_ub, it->sun_shade);
    if (!s_pi[i0].lset && gfx_program(tw)->is_pl1 && s_pi[i0].pl > 1u)
        frame_ub = pl1_frame(frame_ub, s_pi[i0].pl, it->sun_shade);
    abi_bind(d, tw, frame_ub, NULL, 0); /* tinted draws are never instanced */
    set_vb(0, d->vb);
    set_vb(1, buf);
    sceGxmDrawInstanced(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, ib, ic * r, ic);
    OskRenderStats *st = &g_gfx.stats_building;
    GfxExtraStats *ex = &g_gfx_extra_building;
    st->draw_calls++;
    st->triangles += ic / 3 * r;
    ex->inst_draws++;
    ex->inst_items += r;
    if (s_pi[i0].plv) ex->plv_draws += r;
    else if (s_pi[i0].pl && d->program_pl >= 0 && gfx_sub_program(d, s_pi[i0].pl) == d->program_pl) ex->pl_draws += r;
    if (gfx_program(tw)->is_pl1) ex->pl1_draws += r;
    if (gfx_program(tw)->is_fol_nosoft) ex->foliage_nosoft_draws += r;
    if (lod) {
        ex->mesh_lod_draws[lod - 1] += r;
        ex->mesh_lod_tris_saved += (u32)(((s32)d->index_count - (s32)ic) / 3 * (s32)r);
        for (u32 j = 0; j < r; j++)
            if (list->items[ord[j]].lod) {
                ex->lodblk_lod_draws++;
                ex->lodblk_tris_saved += (d->index_count - ic) / 3;
            }
    }
    return 1;
}

/* T-NEON2 (Plan #6, inst_merge.txt): 1 when two sorted items of the same ref/mesh share identical draw state. */
static inline int same_ref_state_match(const OskDrawItem *a, const GfxSubDraw *da,
                                       const OskDrawItem *b, const GfxSubDraw *db) {
    return a->world && a->world == b->world && a->mesh == b->mesh && da->state == db->state &&
           da->diffuse == db->diffuse && da->clamp == db->clamp && da->normal == db->normal && da->mat_ub == db->mat_ub &&
           !da->anim && !db->anim && memcmp(da->layer, db->layer, sizeof da->layer) == 0 &&
           memcmp(a->tint, b->tint, 4) == 0 && a->sun_shade == b->sun_shade && a->sun_verts == b->sun_verts &&
           a->snow == b->snow && fp_item(a) == fp_item(b);
}

/* ---- submit ----------------------------------------------------------------------------------- */

/* ---- submit prep (T-SPIKE passes A / B, T-V3b blocks, T-M2 instancing keys) ------------------------------------------
 * T-CPU60: the per-item work of both passes is a pure function of the item, the frame and state that does not change
 * during the prep, so it runs on the job workers (gfx_par_prep.txt 1, default) in chunks; the parts whose result depends
 * on item order stay on the game thread and run in item order after each parallel pass:
 *   pass A  workers: mesh / submesh lookup, sphere distance k, normal-map program LOD, governor radius, and a guess of the
 *                    per-mesh LOD level from the hysteresis cache as the previous frame left it (read only)
 *           game:    the cached LOD select (cache writes in item order, exactly the serial result; the guess only saves
 *                    the range lookup when it was right), triangles, governor histogram -> resolve
 *   pass B  workers: governor scale, point-light reach, state key, block eligibility, instancing candidate
 *           game:    governor counters, block runs (numbering in item order), instancing keys, compaction
 *   blocks  workers build the per-run blocks while the game thread runs the radix sort + terrain greedy order.
 * Items whose program twins were never resolved (created lazily on first use: shader patcher = game thread only) are
 * redone on the game thread with lazy creation. Same outputs as the serial path bit for bit (gfx_par_prep.txt 2 checks it
 * every frame). Debug variant remaps (g_gfx.dbg) are read-only on the workers (T-PARDBG); frames without the
 * state-sorted keys take the serial path. */
typedef struct PrepCtx {
    const OskDrawList *list;
    const OskFrameView *view;
    u32 n, npl, dbg_b, inst_max;
    f32 proj_scale, lod_px, lod_px_base, lodblk_lod_px, actor_lod_px, nm_px, spec_dist, z_range;
    int mesh_lod, pf, lodcpu, pl_framewide, rekey, legacy, at_bands, blk_cache;
    int actor_pl_cull, cpu_skin, sh_active, zero_sun, zero_sun_disc;
    const OskLightSets *ls; /* T-LIGHTSETS: this frame's lights, NULL = the frame-wide point lights */
} PrepCtx;

typedef struct PrepWorldCache {
    const f32 *world;
    OskGpuMesh mesh;
    f32 wx, wy, wz, sr_col0, d2;
    f32 s0, s_max, dist;
    f32 lod_k, lod_k_block;
    OskLsetKey actor_lkey;
    u8 have_sp, have_s0, have_smax, have_dist, have_k, have_kb, have_actor_lkey, have_view, have_in, inside;
    s8 sh_in, sun_in;
    OskRunView view; /* the view as this mesh in its place sees it */
} PrepWorldCache;

static inline void prep_wc_bind(PrepWorldCache *wc, const OskDrawItem *it) {
    if (wc->world != it->world || wc->mesh != it->mesh) {
        const int same_w = (wc->world == it->world);
        wc->world = it->world;
        wc->mesh = it->mesh;
        wc->have_sp = wc->have_smax = wc->have_dist = wc->have_k = wc->have_kb = wc->have_actor_lkey = wc->have_view = wc->have_in = 0;
        if (!same_w) wc->have_s0 = 0;
        wc->sh_in = wc->sun_in = -1;
    }
}

static inline f32 prep_wc_s0(PrepWorldCache *wc, const f32 *W) {
    if (wc->have_s0) return wc->s0;
    f32 s0 = 1.0f;
    if (W) {
        const f32 l0 = W[0] * W[0] + W[4] * W[4] + W[8] * W[8];
        s0 = l0 > 0.0f ? sqrtf(l0) : 1.0f;
    }
    wc->s0 = s0;
    wc->have_s0 = 1;
    return s0;
}

static inline void prep_wc_sphere(PrepWorldCache *wc, const OskDrawItem *it, const GfxMeshObj *m, const f32 *cam) {
    if (wc->have_sp) return;
    const f32 *W = it->world;
    f32 cx = m->sphere[0], cy = m->sphere[1], cz = m->sphere[2], r = m->sphere[3];
    if (W) {
        f32 sx = W[0] * cx + W[1] * cy + W[2] * cz + W[3];
        f32 sy = W[4] * cx + W[5] * cy + W[6] * cz + W[7];
        f32 sz = W[8] * cx + W[9] * cy + W[10] * cz + W[11];
        cx = sx; cy = sy; cz = sz;
        f32 l0 = W[0] * W[0] + W[4] * W[4] + W[8] * W[8];
        f32 l1 = W[1] * W[1] + W[5] * W[5] + W[9] * W[9];
        f32 l2 = W[2] * W[2] + W[6] * W[6] + W[10] * W[10];
        f32 sm = l0 > l1 ? l0 : l1;
        if (l2 > sm) sm = l2;
        if (l0 > 0.0f) {
            f32 s0 = wc->have_s0 ? wc->s0 : sqrtf(l0);
            wc->s0 = s0;
            wc->have_s0 = 1;
            r *= s0;
            wc->s_max = (sm == l0) ? s0 : sqrtf(sm);
        } else {
            wc->s0 = 1.0f;
            wc->have_s0 = 1;
            wc->s_max = sqrtf(sm);
        }
    } else {
        wc->s0 = 1.0f;
        wc->have_s0 = 1;
        wc->s_max = 1.0f;
    }
    wc->have_smax = 1;
    wc->wx = cx; wc->wy = cy; wc->wz = cz; wc->sr_col0 = r;
    f32 dx = cx - cam[0], dy = cy - cam[1], dz = cz - cam[2];
    wc->d2 = dx * dx + dy * dy + dz * dz;
    wc->have_sp = 1;
}

static inline f32 prep_wc_dist(PrepWorldCache *wc, const OskDrawItem *it, const GfxMeshObj *m, const f32 *cam) {
    prep_wc_sphere(wc, it, m, cam);
    if (!wc->have_dist) {
        wc->dist = sqrtf(wc->d2);
        wc->have_dist = 1;
    }
    return wc->dist;
}

static inline f32 prep_wc_lod_k(PrepWorldCache *wc, const OskDrawItem *it, const GfxMeshObj *m, const PrepCtx *c) {
    if (wc->have_k) return wc->lod_k;
    const f32 dist = prep_wc_dist(wc, it, m, c->view->cam_pos);
    const f32 s = wc->s_max;
    f32 d = dist - (m->sphere[3] > 0.0f ? m->sphere[3] * s : 0.0f);
    if (d < 1.0f) d = 1.0f;
    wc->lod_k = s * c->proj_scale / d;
    wc->have_k = 1;
    return wc->lod_k;
}

static inline f32 prep_wc_lod_k_block(PrepWorldCache *wc, const OskDrawItem *it, const GfxMeshObj *m, const PrepCtx *c) {
    if (wc->have_kb) return wc->lod_k_block;
    wc->lod_k_block = osk_meshlod_k_block(it->world, m->sphere, m->bmin, m->bmax, c->view->cam_pos, c->proj_scale);
    wc->have_kb = 1;
    return wc->lod_k_block;
}

enum { PF_DEF_A = 1, PF_WANT_LOD = 2, PF_DEF_B = 4, PF_DROP = 8, PF_BELIG = 16, PF_INSTC = 32, PF_CSKIN = 64, PF_MINST = 128 };
static u16 s_blk_src[GFX_BLK_MAX];    /* parallel path: the item each block is built from */

/* T-NEON: resolves hair tint RGB for CPU skinning; returns 0 (not hair), 1 (fits u8n [0,1]), or -1 (>1.0 -> GPU). */
static int resolve_cskin_hair_tint(const OskDrawItem *it, const GfxSubDraw *d, f32 out[3]) {
    if (!d->hair_tint[3]) return 0;
    if (it->actor_tint[3]) {
        f32 ut[4];
        osk_actorshade_tint_uniform(ut, it->actor_tint);
        out[0] = ut[0];
        out[1] = ut[1];
        out[2] = ut[2];
    } else {
        out[0] = (f32)d->hair_tint[0] * (1.0f / 128.0f);
        out[1] = (f32)d->hair_tint[1] * (1.0f / 128.0f);
        out[2] = (f32)d->hair_tint[2] * (1.0f / 128.0f);
    }
    if (out[0] > 1.0f || out[1] > 1.0f || out[2] > 1.0f) return -1;
    return 1;
}

static inline u32 lod_range_tris(const PrepCtx *c, const GfxMeshObj *m, u32 sub, u32 lv) {
    const OskMeshLodRange *rgt = c->lodcpu ? m->lod_ranges : m->lod_ranges_gpu;
    return rgt[(lv - 1) * m->sub_count + sub].index_count / 3;
}

/* Meshes are culled by the sphere around all of them; a fifth of the triangles drawn belonged to pieces that lie outside
 * the view altogether. All detail levels are looked at: which one is drawn is not known yet. */
static int item_outside(const PrepCtx *c, u32 i, PrepWorldCache *wc) {
    const OskDrawItem *it = &c->list->items[i];
    const GfxMeshObj *m = s_pi[i].mesh_of;
    const GfxSubDraw *d = s_pi[i].sub_of;
    if (s_cut_off || !m->runs || !(g_gfx.mesh_runs & 1u) || !run_item(it, d) || it->snow == OSK_DRAW_MANY) return 0; /* (many: this is only the first of them) */
    if (!wc->have_in) { /* most things lie inside the view as a whole: one test for all of their pieces */
        f32 ctr[3];
        const f32 r = m->sphere[3] > 0.f ? osk_draw_world_sphere(it->world, m->sphere, ctr) : 0.f;
        wc->inside = r > 0.f && osk_run_sphere(&s_sides, ctr, r + OSK_RUN_SWAY * r / m->sphere[3]) == 1;
        wc->have_in = 1;
    }
    int in = wc->inside;
    if (!in && d->sphere[3] > 0.f) { /* the sphere around this piece settles most of the rest */
        f32 ctr[3];
        const f32 r = osk_draw_world_sphere(it->world, d->sphere, ctr);
        in = osk_run_sphere(&s_sides, ctr, r + OSK_RUN_SWAY * r / d->sphere[3]);
    }
    if (in) {
        s_pi[i].inside = in > 0;
        return in < 0;
    }
    for (u32 lv = 0; lv < m->runs->levels; lv++) {
        u32 n;
        const OskMeshRun *run = sub_runs(m, it->submesh, lv, &n);
        if (!run) {
            if (!lv) return 0; /* nothing known about it */
            continue;
        }
        if (!wc->have_view) {
            osk_run_view(&wc->view, &s_sides, it->world, m->pos_scale, m->pos_bias);
            wc->have_view = 1;
        }
        if (osk_mesh_runs_any(&wc->view, run, n)) return 0;
    }
    return 1;
}

/* Pass A for a piece outside the view: only what the governor's model of the frame counts. */
static void prep_a_outside(const PrepCtx *c, u32 i, u32 pass, PrepWorldCache *wc) {
    const OskDrawItem *it = &c->list->items[i];
    const GfxMeshObj *m = s_pi[i].mesh_of;
    const GfxSubDraw *d = s_pi[i].sub_of;
    s_pi[i].out = 1;
    s_pi[i].tris = d->index_count / 3;
    if (pass == OSK_PASS_ALPHA_TEST && at_solid_on(i, d)) pass = OSK_PASS_OPAQUE;
    s_pi[i].at = pass == OSK_PASS_ALPHA_TEST && !(d->state & GFX_ST_DECAL);
    const int elig = s_gov.on && !it->lod && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST ||
                                              (pass == OSK_PASS_TRANSLUCENT && m->sphere[3] < 160.0f));
    const f32 lod_px = it->lod && c->lodblk_lod_px > 0.0f ? c->lodblk_lod_px : c->lod_px;
    const int want_lod = c->mesh_lod && m->lod_levels && lod_px > 0.0f && !(it->lod && (g_gfx.dbg & OSK_GFX_DBG_LODBLK_LOD_OFF));
    if (!want_lod && !elig) return;
    const f32 k = prep_wc_lod_k(wc, it, m, c);
    if (want_lod) {
        s_pi[i].k = it->lod ? prep_wc_lod_k_block(wc, it, m, c) : k;
        s_pi[i].pf |= PF_WANT_LOD;
    }
    if (elig && osk_gov_far(k, c->proj_scale)) s_pi[i].rpx = m->sphere[3] * k * osk_gov_weight(m->sphere[3], m->plant, osk_draw_shuts(it));
}

/* Pass A, order-independent part. guess = also guess the per-mesh LOD level (read-only cache lookup). Returns 0 when the
 * item needs a program twin resolved on the game thread (lazy = 0 only). */
static int prep_a_item(const PrepCtx *c, u32 i, int lazy, int guess, PrepWorldCache *wc) {
    const OskDrawList *list = c->list;
    const u32 n = c->n;
    const OskDrawItem *it = &list->items[i];
    if (c->pf) { /* T-V3b: the item 8 ahead, the mesh slot / world / LOD-cache slot 4 ahead, the submesh 2 ahead */
        if (i + 8 < n) __builtin_prefetch(&list->items[i + 8]);
        if (i + 4 < n) {
            const OskDrawItem *a = &list->items[i + 4];
            const u8 *ms = (const u8 *)gfx_mesh_slot_hint(a->mesh);
            __builtin_prefetch(ms);
            __builtin_prefetch(ms + 96);
            if (a->world) __builtin_prefetch(a->world);
            u32 slot = osk_meshlod_key(a->world, a->mesh) & (OSK_MESHLOD_CACHE - 1u);
            __builtin_prefetch(&s_lod_cache.key[slot]);
        }
        if (i + 2 < n) {
            const GfxMeshObj *m2 = gfx_mesh_fast(list->items[i + 2].mesh);
            if (m2 && list->items[i + 2].submesh < m2->sub_count) __builtin_prefetch(&m2->subs[list->items[i + 2].submesh]);
        }
    }
    u32 pass = (u32)(it->sort_key >> OSK_SORT_PASS_SHIFT);
    s_pi[i] = k_pi_zero;
    s_pi[i].zero_sun = (u8)(c->zero_sun != 0);
    s_pi[i].snow = it->snow && it->snow <= s_snow_n && s_snow_ramp[it->snow - 1u][3] == 0.0f ? it->snow : 0; /* (what glows: draw_lichen) */
    s_pi[i].cut_item = it->lod && it->lod_cut;
    s_pi[i].two = it->snow == OSK_DRAW_BODY;
    GfxMeshObj *m = gfx_mesh_fast(it->mesh);
    if (!m || it->submesh >= m->sub_count) return 1;
    const GfxSubDraw *d = &m->subs[it->submesh];
    s_pi[i].mesh_of = m;
    s_pi[i].sub_of = d;
    prep_wc_bind(wc, it);
    if (item_outside(c, i, wc) || (i - list->through_first < list->through_count && !g_gfx.in_localmap)) { /* (those: gfx_glow_render) */
        prep_a_outside(c, i, pass, wc);
        return 1;
    }
    /* T-E6 point-light reach (T-GOVPL: in pass A so the governor's model counts the point-light variant's cost).
     * Never switch daytime shadowed shrubs/grass (is_shv) to shadowless program_pl near street braziers! */
    const int skip_day_shv_pl = c->sh_active && d->program >= 0 && gfx_program(d->program)->is_shv;
    if (c->ls && d->eff_lit && d->program >= 0) { /* Effect_Lighting: the light set, per vertex (osk_effect_light) */
        if (c->ls->n && !osk_draw_emittance(it)) {
            f32 ec[3], er;
            if (it->particles) { /* T-PARTICLES: the world sphere around the batch's particles (fx/particles.c) */
                memcpy(ec, it->particles->sphere, sizeof ec);
                er = it->particles->sphere[3];
            } else {
                er = osk_draw_world_sphere(it->world, d->sphere[3] > 0.0f ? d->sphere : m->sphere, ec);
            }
            OskLsetKey key = er > 0.0f ? osk_lset_pick_fx(c->ls, ec, er) : 0;
            if (key) {
                const int pv = gfx_program_plv_q(d->program, lazy);
                if (pv == -2) {
                    s_pi[i].pf = PF_DEF_A;
                    return 0;
                }
                if (pv >= 0) {
                    s_pi[i].lkey = key;
                    s_pi[i].plv = !it->particles && !d->bone_count && d->eff_edge * prep_wc_s0(wc, it->world) > EFFECT_PX_EDGE * osk_lset_reach(c->ls, key) ? PLV_EFFECT_PX : 1;
                    s_pi[i].pl = (u8)((1u << osk_lset_count(key)) - 1u);
                }
            }
        }
    } else if (c->ls && !skip_day_shv_pl) { /* T-LIGHTSETS: this draw's own lights */
        if (c->ls->n && (d->program_pl >= 0 || d->vb2)) {
            OskLsetKey key;
            if (d->sphere[3] < 0.0f && wc->have_actor_lkey) {
                key = wc->actor_lkey;
            } else {
                const f32 s0 = d->sphere[3] >= 0.0f ? prep_wc_s0(wc, it->world) : 1.0f;
                key = draw_light_set(c->ls, it, m, d, s0, &s_pi[i].lbox_of);
                if (d->sphere[3] < 0.0f) {
                    wc->actor_lkey = key;
                    wc->have_actor_lkey = 1;
                }
            }
            if (key) {
                /* per-pixel programs fall back to per-vertex light below the cap; terrain is always per vertex */
                const int pp = d->vb2 ? d->program
                               : at_solid_on(i, d) && s_at_solid == 2 && d->program_solid_pl > 0 ? d->program_solid_pl - 1 : d->program_pl;
                int pv = -1;
                const int eye = d->xtex == GFX_XTEX_EYE && gfx_sub_program(d, 1) == d->program_pal; /* lit per vertex, whatever its size */
                if (d->vb2 || eye || gfx_program(pp)->pl_n == 2u) {
                    pv = gfx_program_plv_q(eye ? d->program_pal : pp, lazy);
                    if (pv == -2) {
                        s_pi[i].pf = PF_DEF_A;
                        return 0;
                    }
                }
                f32 px;
                if (!d->vb2 && !is_skinned_item(it, m)) {
                    const f32 dist = prep_wc_dist(wc, it, m, c->view->cam_pos);
                    const f32 mr = m->sphere[3] * wc->s_max;
                    f32 reach = 0.0f;
                    for (OskLsetKey tk = osk_lset_lights(key); tk; tk >>= 8) {
                        const f32 q = c->ls->r[(u32)(tk & 255u) >> OSK_LSET_WSHIFT] *
                                      (f32)(u32)(tk & OSK_LSET_WMAX) * (1.0f / (f32)OSK_LSET_WMAX);
                        if (q > reach) reach = q;
                    }
                    f32 dd = dist - mr;
                    if (dd < 1.0f) dd = 1.0f;
                    px = (mr < reach ? mr : reach) * c->proj_scale / dd;
                } else {
                    f32 mc[3]; /* size on screen, at the mesh's distance */
                    const f32 mr = osk_lset_px_sphere(it->world, d->vb2 ? d->sphere : m->sphere, is_skinned_item(it, m), mc);
                    px = osk_lset_px(c->ls, key, mc, mr, c->view->cam_pos, c->proj_scale);
                }
                if (d->vb2) {
                    s_pi[i].plv = 1;
                    key = pv >= 0 ? osk_lset_lights(key) : 0;
                } else if (eye) {
                    s_pi[i].plv = pv >= 0;
                    key = pv >= 0 ? osk_lset_mode(c->ls, key, px, 0, &(u8){0}) : 0;
                } else {
                    key = osk_lset_mode(c->ls, key, px, pv >= 0, &s_pi[i].plv);
                    if (pv >= 0) s_pi[i].lpx = px;
                }
                s_pi[i].lkey = key;
                s_pi[i].pl = (u8)((1u << osk_lset_count(key)) - 1u); /* lights in slots 0.. */
                if (!key) {
                    s_pi[i].plv = 0;
                } else if (osk_lset_mixed(key)) { /* the general _pl2 program: it alone lights slots 0-1 per vertex as well */
                    s_pi[i].pl_spot = 1;
                    s_pi[i].pl = 15u; /* no twin for fewer lights */
                } else {
                    for (OskLsetKey tk = key; tk; tk >>= 8) /* an empty slot (0) is not light 0 */
                        if ((tk & 255u) && c->ls->cone[(u32)(tk & 255u) >> OSK_LSET_WSHIFT] != 0.0f) { s_pi[i].pl_spot = 1; break; }
                }
            } else if (is_skinned_item(it, m)) {
                s_pi[i].actor_pl_culled = 1;
            }
        }
    } else if (c->npl && d->program_pl >= 0 && !skip_day_shv_pl) {
        s_pi[i].pl = c->pl_framewide ? (u8)((1u << c->npl) - 1u)
                                  : draw_point_lit(it, m, d, c->view, c->npl, c->actor_pl_cull, &s_pi[i].actor_pl_culled);
        for (u32 l = 0; l < c->npl && !s_pi[i].pl_spot; l++)
            if ((s_pi[i].pl >> l & 1u) && c->view->point_lights[l][8] != 0.0f) s_pi[i].pl_spot = 1;
    }
    u32 tris = d->index_count / 3;
    if (pass == OSK_PASS_WATER && d->xtex == GFX_XTEX_WATER) {
        int wfar = 0;
        if (m->sphere[3] > 0.0f) {
            const f32 dist = prep_wc_dist(wc, it, m, c->view->cam_pos);
            if (dist - m->sphere[3] * wc->s_max > 8200.0f) wfar = 1;
        }
        s_pi[i].water_mode = (u8)((wfar ? 2u : 0u) | (c->zero_sun_disc ? 1u : 0u));
    }
    if (pass == OSK_PASS_ALPHA_TEST && at_solid_on(i, d)) pass = OSK_PASS_OPAQUE; /* T-ALPHA */
    s_pi[i].at = (pass == OSK_PASS_ALPHA_TEST && !(d->state & GFX_ST_DECAL)) ? 1u : 0u; /* T-NEON2: true discard draws only */
    /* Governor-cull opaque, alpha-test, and tiny translucent clutter (<160 u: distant cobwebs/glow cards),
     * while NEVER culling or dithering river rapids, waterfall foam, or water meshes (sphere >= 160 u)! */
    int elig = s_gov.on && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST ||
                            (pass == OSK_PASS_TRANSLUCENT && !it->particles && m->sphere[3] < 160.0f)) &&
               !it->lod && !is_skinned_item(it, m) && !d->vb2;
    /* Zero-sun mathematically bit-identical litnm -> lit optimization (interiors & black-sun night):
     * When uSunColor == 0 and a draw has no per-pixel point lights (!pl || plv), inc_litnm_frag evaluates
     * direct = 0 and spec = 0 identically, and inc_litnm_vert/obj compute ambient + emit [+ per-vertex PL]
     * from the untitled vertex normal — 100% identical to lit_nosh_f without uNormal fetch or TBN ALU.
     * Setting no_nmtilt keeps the exact untitled vertex normal (skipping lit_nt_*). */
    if (c->zero_sun && !s_pi[i].snow && (!s_pi[i].pl || s_pi[i].plv) && !d->vb2 && d->program >= 0 &&
        d->xtex == GFX_XTEX_NONE) {
        const int solid = at_solid_on(i, d) && s_at_solid == 2;
        const int bp = s_pi[i].pl
                           ? (solid && d->program_solid_pl > 0 ? d->program_solid_pl - 1 : d->program_pl)
                           : (solid ? d->program_solid - 1 : d->program);
        const GfxProgram *bgp = gfx_program(bp);
        if (bgp && bgp->sampler_normal >= 0) {
            int f = gfx_program_nm_far_q(bp, lazy);
            if (f == -2) {
                s_pi[i].pf = PF_DEF_A;
                return 0;
            }
            if (f >= 0) {
                s_pi[i].nm = 1;
                s_pi[i].no_nmtilt = 1;
            }
        }
    }
    /* T-NEON2 (Plan #7, spec_dist.txt): drop specular on static meshes when directional light is black or beyond spec_dist */
    if (!s_pi[i].nm && !is_skinned_item(it, m) && !d->vb2 && d->program >= 0 && (c->spec_dist > 0.0f || c->zero_sun)) {
        const int solid = at_solid_on(i, d) && s_at_solid == 2;
        int base_p = solid ? d->program_solid - 1 : d->program;
        if (s_pi[i].pl) base_p = solid && d->program_solid_pl > 0 ? d->program_solid_pl - 1 : d->program_pl;
        const GfxProgram *bgp = gfx_program(base_p);
        if (bgp && bgp->has_spec) {
            int far_ok = c->zero_sun;
            if (!far_ok) {
                prep_wc_sphere(wc, it, m, c->view->cam_pos);
                f32 lim = c->spec_dist + (wc->sr_col0 > 0.0f ? wc->sr_col0 : 0.0f);
                far_ok = wc->d2 > lim * lim;
            }
            if (far_ok) {
                if (s_pi[i].pl && s_pi[i].plv) {
                    const int pv = gfx_program_plv_q(base_p, lazy);
                    if (pv == -2) {
                        s_pi[i].pf = PF_DEF_A;
                        return 0;
                    }
                    if (pv >= 0) base_p = pv;
                }
                int ns = gfx_program_no_spec_q(base_p, lazy);
                if (ns == -2) {
                    s_pi[i].pf = PF_DEF_A;
                    return 0;
                }
                if (ns >= 0) s_pi[i].nospec = 1;
            }
        }
    }
    f32 ak_act = 0.0f;
    if (is_skinned_item(it, m)) {
        ak_act = prep_wc_lod_k(wc, it, m, c);
        const f32 act_h_px = 128.0f * ak_act;
        const int is_face = (d->xtex == GFX_XTEX_FACEGEN || d->xtex == GFX_XTEX_EYE);
        if (m->lod_levels && c->actor_lod_px > 0.0f) {
            const u32 lv = osk_meshlod_person(m->lod_err, m->lod_levels, ak_act, c->actor_lod_px, is_face);
            if (lv) {
                s_pi[i].lod = (u8)lv;
                tris = lod_range_tris(c, m, it->submesh, lv);
            }
        }
        /* Keep normal-maps on faces >= 60 px and near/mid armor >= 100 px so NPCs never pop shading on approach. */
        const f32 nm_cut = is_face ? 60.0f : 100.0f;
        if (!s_pi[i].nm && c->nm_px > 0.0f && pass == OSK_PASS_OPAQUE && act_h_px < nm_cut && d->program >= 0) {
            const int bp = at_solid_on(i, d) && s_at_solid == 2 ? d->program_solid - 1 : d->program;
            const GfxProgram *bgp = gfx_program(bp);
            if (bgp && bgp->sampler_normal >= 0) {
                int f = gfx_program_nm_far_q(bp, lazy);
                if (f == -2) {
                    s_pi[i].pf = PF_DEF_A;
                    return 0;
                }
                if (f >= 0) s_pi[i].nm = 1;
            }
        }
    }
    int want_lod = c->mesh_lod && m->lod_levels && !is_skinned_item(it, m) && !(it->lod && (g_gfx.dbg & OSK_GFX_DBG_LODBLK_LOD_OFF)); /* T-D1 A/B */
    f32 item_lod_px = (it->lod && c->lodblk_lod_px > 0.0f) ? c->lodblk_lod_px : c->lod_px;
    if (want_lod && item_lod_px <= 0.0f) want_lod = 0;
    /* T-ALPHA: static normal-mapped draws (programs with a per-vertex lit twin) below nm_px projected radius */
    int want_nm = 0;
    if (!s_pi[i].nm && c->nm_px > 0.0f && pass == OSK_PASS_OPAQUE && !is_skinned_item(it, m) && !d->vb2 && d->program >= 0) {
        const int bp = at_solid_on(i, d) && s_at_solid == 2 ? d->program_solid - 1 : d->program;
        const GfxProgram *bgp = gfx_program(bp);
        if (bgp && bgp->sampler_normal >= 0) {
            int f = gfx_program_nm_far_q(bp, lazy);
            if (f == -2) {
                s_pi[i].pf = PF_DEF_A;
                return 0;
            }
            want_nm = f >= 0;
        }
    }
    if (want_lod || elig || want_nm) {
        f32 k = prep_wc_lod_k(wc, it, m, c);
        const int gov_far = osk_gov_far(k, c->proj_scale); /* issue #4: near objects keep their detail */
        if (!gov_far && !it->lod) item_lod_px = c->lod_px_base;
        if (want_nm) s_pi[i].nm = m->sphere[3] * k < c->nm_px;
        if (want_lod) {
            if (it->lod) k = prep_wc_lod_k_block(wc, it, m, c);
            s_pi[i].k = k;
            s_pi[i].pf |= PF_WANT_LOD;
            if (guess) {
                u32 prev = ~0u;
                if (it->world) {
                    u32 key = osk_meshlod_key(it->world, it->mesh), slot = key & (OSK_MESHLOD_CACHE - 1u);
                    if (s_lod_cache.key[slot] == key) prev = s_lod_cache.level[slot];
                }
                f32 eff_lod_px = item_lod_px;
                /* Protect foreground opaque hero architecture (r_px > 120 px) at <=2.2 px; allow alpha-test pine canopy
                 * cards (NON-character) up to 5.5 px to trim SGX543 TBDR punch-through overdraw without harming silhouettes. */
                if (!it->lod) {
                    const f32 rpx = m->sphere[3] * k;
                    if (pass == OSK_PASS_ALPHA_TEST) {
                        if (eff_lod_px > 7.0f) eff_lod_px = 7.0f;
                    } else if (rpx > 120.0f && eff_lod_px > 2.2f) {
                        eff_lod_px = 2.2f;
                    }
                }
                u32 lv = osk_meshlod_select(m->lod_err, m->lod_levels, k, eff_lod_px, prev);
                s_pi[i].lod = (u8)lv;
                if (lv) tris = lod_range_tris(c, m, it->submesh, lv);
            }
        }
        if (elig && gov_far) {
            s_pi[i].rpx = m->sphere[3] * k * osk_gov_weight(m->sphere[3], m->plant, osk_draw_shuts(it));
        }
    }
    if (s_pi[i].pl && !c->ls && !osk_gov_pl_keep(&s_gov, s_pi[i].rpx >= 0.0f, s_pi[i].rpx)) { /* T-GOVPL third lever */
        s_pi[i].pl = 0;
        s_pi[i].pl_shed = 1;
    }
    /* Route interiors, night (no live shadow box) and distant LOD to *_nosh. Keep foreground & mid-ground NPCs (>= 75 px) on
     * real-time shadows so courtyard NPCs never pop between shadow-map and sun-probe modes.
     * C2: alpha-tested statics of any height receive shadows, as in Skyrim (only TREE refs do not: bTreesReceiveShadows 0,
     * and the tree programs, foliage_*_v, never sample the map). The 60 fps pass (2b3d0b55) had sent every alpha-tested
     * draw 160+ units tall to *_nosh: ferns and plant statics, hanging moss, fences, thatch stood lit in tree and house
     * shadow. */
    if (is_skinned_item(it, m)) {
        if (!c->sh_active || (128.0f * ak_act) < 50.0f) {
            /* Out-of-shadow-box, interior, night, or very far actors (<50 px, >~1100 u): use shadow-free vertex+frag
             * twin (*_skin_nosh_v); every near & mid-ground NPC inside the shadow box stays on smooth real-time EVSM
             * with zero mid-range transition pop-in! */
            s_pi[i].nosh = 2;
        } else {
            const f32 *W = it->world;
            f32 wx = W ? W[3] : 0.0f, wy = W ? W[7] : 0.0f, wz = W ? W[11] : 0.0f;
            f32 sr = m->sphere[3] > 64.0f ? m->sphere[3] : 128.0f;
            s_pi[i].nosh = gfx_shadow_sphere_in_box(wx, wy, wz, sr) ? 1u : 2u; /* world position */
        }
    } else if (it->lod) {
        if (wc->sun_in < 0) {
            prep_wc_sphere(wc, it, m, c->view->cam_pos);
            wc->sun_in = (s8)gfx_sunmap_sphere_in_box(wc->wx, wc->wy, wc->sr_col0);
        }
        /* Outside the 8x8-cell sunmap: 3 drops uSunMap vertex fetch (lodmsn/treelod). The snow per pixel stays: without it
         * far mountains are smooth. */
        const int far_nosm = !s_pi[i].cut_item && !wc->sun_in;
        s_pi[i].nosh = far_nosm ? 3u : 1u;
    } else if (!c->sh_active) {
        s_pi[i].nosh = 1;
    } else if (d->vb2) {
        if (d->sphere[3] > 0.0f) {
            const f32 *W = it->world;
            f32 wx = d->sphere[0], wy = d->sphere[1], wz = d->sphere[2], sr = d->sphere[3];
            if (W) {
                f32 tx = W[0] * wx + W[1] * wy + W[2] * wz + W[3];
                f32 ty = W[4] * wx + W[5] * wy + W[6] * wz + W[7];
                f32 tz = W[8] * wx + W[9] * wy + W[10] * wz + W[11];
                wx = tx; wy = ty; wz = tz;
                f32 s2 = W[0] * W[0] + W[4] * W[4] + W[8] * W[8];
                if (s2 > 0.0f) sr *= sqrtf(s2);
            }
            const int sh_in = gfx_shadow_sphere_in_box(wx, wy, wz, sr);
            if (!sh_in)
                s_pi[i].nosh = 1;
            else if (sh_in == 2)
                s_pi[i].shi = 1;
        }
    } else if (m->sphere[3] > 0.0f) {
        if (wc->sh_in < 0) {
            prep_wc_sphere(wc, it, m, c->view->cam_pos);
            wc->sh_in = (s8)gfx_shadow_sphere_in_box(wc->wx, wc->wy, wc->wz, wc->sr_col0);
        }
        if (!wc->sh_in)
            s_pi[i].nosh = 1;
        else if (wc->sh_in == 2)
            s_pi[i].shi = 1;
    }
    if (d->tree_shade && !g_gfx.tree_shade) s_pi[i].nosh = 1; /* gpu_matrix "tree_shade_off" */
    if (d->vb2 && s_pi[i].nosh) {
        u32 lic = 0;
        if (gfx_terrain_lod_indices(&lic) && lic) tris = lic / 3u;
    }
    s_pi[i].tris = tris;
    return 1;
}

/* Pass A, item-order part (game thread): the cached per-mesh LOD select (hysteresis cache writes) and the governor. */
static void prep_a_finish(const PrepCtx *c, u32 i) {
    if (s_pi[i].pf & PF_WANT_LOD) {
        const OskDrawItem *it = &c->list->items[i];
        const GfxMeshObj *m = s_pi[i].mesh_of;
        f32 item_lod_px = (it->lod && c->lodblk_lod_px > 0.0f) ? c->lodblk_lod_px : c->lod_px;
        /* issue #4, as prep_a_item: near objects keep the ungoverned mesh LOD threshold (this final select overrode the
         * guess with the governor's raised one, coarsening clutter right in front of the player) */
        if (!it->lod && !osk_gov_far(s_pi[i].k, c->proj_scale)) item_lod_px = c->lod_px_base;
        if (!it->lod) {
            const u32 p0 = (u32)(it->sort_key >> OSK_SORT_PASS_SHIFT);
            const f32 rpx = m->sphere[3] * s_pi[i].k;
            if (p0 == OSK_PASS_ALPHA_TEST && !at_solid_on(i, s_pi[i].sub_of)) {
                if (item_lod_px > 7.0f) item_lod_px = 7.0f;
            } else if (rpx > (is_skinned_item(it, m) ? 240.0f : 120.0f)) {
                if (item_lod_px > 2.2f) item_lod_px = 2.2f;
            }
        }
        u32 lv = draw_mesh_lod(it, m, s_pi[i].k, item_lod_px);
        if (lv != s_pi[i].lod) {
            s_pi[i].lod = (u8)lv;
            s_pi[i].tris = lv ? lod_range_tris(c, m, it->submesh, lv) : s_pi[i].sub_of->index_count / 3;
        }
    }
    { /* v1.9: governor sees only submitted triangles, at the final selected mesh LOD level. */
        const OskDrawItem *it = &c->list->items[i];
        const GfxMeshObj *m = s_pi[i].mesh_of;
        if (it->lod && it->lod_cell_mask && m && m->lod_cells) {
            const OskMeshCellRange *cr = &m->lod_cells[s_pi[i].lod * m->sub_count + it->submesh];
            OskMeshLodRange runs[16];
            u32 skipped;
            osk_mesh_cell_runs(cr, it->lod_cell_mask, runs, &skipped);
            s_pi[i].tris -= skipped;
        }
    }
    if (!s_pi[i].tris) return; /* empty LOD level: no draw (counted as saved in the draw loop) */
    if (s_pi[i].lpx >= 0.0f && (!s_pi[i].nm || s_pi[i].no_nmtilt) && !(s_pi[i].rpx >= 0.0f && s_pi[i].rpx < s_gov.cull_px)) osk_lcap_add(&s_lcap, s_pi[i].lpx); /* T-LIGHTSETS */
    if (s_pi[i].lbox_of == LBOX_WANT) {
        const GfxSubDraw *d = s_pi[i].sub_of;
        const GfxMeshObj *m = s_pi[i].mesh_of;
        osk_lbox_request(&s_lbox, c->list->items[i].mesh, c->list->items[i].submesh, d->vb, osk_vertex_stride(m->layout), d->vertex_count,
                         d->ib, d->index_count, m->pos_scale);
    } else if (s_pi[i].lbox_of) {
        s_lbox.e[s_pi[i].lbox_of - 1u].frame = s_lbox.frame;
    }
    if (s_pi[i].lkey) s_pi[i].lset = (u8)osk_lset_id(&s_lst, s_pi[i].lkey);
    if (s_pi[i].pl_shed) osk_gov_pl_shed(&s_gov);
    osk_gov_add_ex(&s_gov, s_pi[i].rpx >= 0.0f, s_pi[i].rpx, s_pi[i].tris, s_pi[i].plv ? 0u : s_pi[i].pl, s_pi[i].at);
}

/* Pass B, order-independent part: governor scale, point-light reach, state key (into s_keys[1][i]), block eligibility,
 * instancing candidate. Returns 0 when a program twin must be resolved on the game thread (lazy = 0 only). */
static int prep_b_item(const PrepCtx *c, u32 i, int lazy) {
    const OskDrawItem *it = &c->list->items[i];
    u64 key = it->sort_key;
    u32 pass = (u32)(key >> OSK_SORT_PASS_SHIFT);
    s_pi[i].blk_of = 0;
    s_pi[i].inst = 0;
    s_pi[i].snow_blk = 0;
    s_pi[i].cskin_job_of = 0;
    s_pi[i].cskin_prog = -1;
    s_pi[i].prog_of = -1;
    s_pi[i].pcache_miss = 0;
    s_pi[i].pf &= (u8)PF_WANT_LOD;
    if (s_pi[i].lod && !s_pi[i].tris && is_skinned_item(it, s_pi[i].mesh_of)) { /* T-ACTORLOD: a hidden or merged piece at this level */
        s_pi[i].pf |= PF_DROP;
        return 1;
    }
    if (s_gov_drop[i]) { /* T-SPIKE governor drop (with 0.85x hysteresis from gov_fade_update) */
        s_pi[i].pf |= PF_DROP;
        return 1;
    }
    s_pi[i].scale = 255;
    /* a boot, a glove, a shield beyond the edge of the picture (at full detail: the levels move triangles between pieces) */
    if (!s_pi[i].lod && s_pi[i].mesh_of && s_pi[i].mesh_of->skv && (g_gfx.mesh_runs & 1u) && !g_gfx.in_localmap &&
        is_skinned_item(it, s_pi[i].mesh_of) && !fp_item(it) && it->pass != OSK_PASS_SKY &&
        osk_skin_view_outside(s_pi[i].mesh_of->skv, it->submesh, &s_sides, it->world, it->bones)) s_pi[i].out = 1;
    if (s_pi[i].out) {
        s_pi[i].pf |= PF_DROP;
        return 1;
    }
    /* Strictly time-based IGN cross-fade (world cell/range/treelod OR governor appear fade-in):
     * ALWAYS finishes cleanly to 255 solid within <=0.37 s — never freezes when standing still, never pops in! */
    {
        u16 fd = 255u;
        if (pass != OSK_PASS_TRANSLUCENT || (!it->lod && (it->dither_fade & OSK_FADE_VEIL))) {
            if (!it->lod && it->dither_fade && (it->dither_fade & 0xFFu) < 255u) {
                fd = it->dither_fade;
            } else if (s_gov_fade[i] < 255u) {
                fd = s_gov_fade[i];
            }
        }
        const OskBodyLook *k = osk_look_of(c->list, it);
        if (k) fd = (u16)(fd | (it->dither_fade & ~0x3FFu));
        s_pi[i].fade = fd;
        if (((fd & 0xFFu) < 255u || (k && k->holes)) && pass == OSK_PASS_OPAQUE) {
            pass = OSK_PASS_ALPHA_TEST;
            key = (key & ~((u64)0xFu << OSK_SORT_PASS_SHIFT)) | ((u64)OSK_PASS_ALPHA_TEST << OSK_SORT_PASS_SHIFT);
        }
    }
    const GfxSubDraw *d = s_pi[i].sub_of;
    if ((s_pi[i].fade & 0xFFu) == 255u && pass == OSK_PASS_ALPHA_TEST && d && at_solid_on(i, d) && !d->at_two) { /* T-ALPHA: into the opaque pass */
        pass = OSK_PASS_OPAQUE;
        key = (key & ~((u64)0xFu << OSK_SORT_PASS_SHIFT)) | ((u64)OSK_PASS_OPAQUE << OSK_SORT_PASS_SHIFT);
    }
    int prog = -3; /* not looked up yet */
    /* T-NEON: CPU-skin eligibility (non-MSN, non-PL skinned submesh -> static uDraw[8] program). Not at a T-ACTORLOD level:
     * few triangles are left, a level has no vertex list of its own and its ranges may use other submeshes' vertices */
    if (c->cpu_skin && !s_pi[i].lod && d && !at_two_on(i, d) && d->cpu_vb && d->vertex_count && d->program >= 0 && d->index_count && d->mat_ub &&
        s_pi[i].tris && it->pass != OSK_PASS_SKY && !(s_at_prepass && pass == OSK_PASS_ALPHA_TEST) && !(s_pi[i].fade & (OSK_FADE_VEIL | OSK_FADE_LOOK)) &&
        !(c->dbg_b & OSK_GFX_DBG_VS_LEGACY)) {
        prog = item_prog_q(i, d, lazy);
        if (prog == -2) goto defer;
        f32 ht[3];
        if (resolve_cskin_hair_tint(it, d, ht) >= 0) {
            int cp = gfx_program_cpuskin_q(prog, lazy);
            if (cp == -2) goto defer;
            if (cp >= 0) {
                s_pi[i].cskin_prog = (s16)cp;
                s_pi[i].pf |= PF_CSKIN;
            }
        }
    }
    if (c->rekey && pass < OSK_PASS_SKY && d) {
        if (prog == -3) {
            prog = item_prog_q(i, d, lazy);
            if (prog == -2) goto defer;
        }
        int sort_prog = (s_pi[i].pf & PF_CSKIN) ? (int)s_pi[i].cskin_prog : (prog >= 0 ? prog : 0);
        if (prog >= 0 && it->sun_verts && !(s_pi[i].pf & PF_CSKIN) && gfx_sun_verts(it, s_pi[i].mesh_of, d->vb)) {
            /* abi_draw draws it with the per-vertex sun twin: sorted with that program's draws */
            const int sp = gfx_program_sun_q(prog, lazy);
            if (sp == -2) goto defer;
            if (sp >= 0) sort_prog = sp;
        }
        /* pass(4) | program(12) | diffuse(12) | group(12) | producer depth(24) */
        _Static_assert(GFX_MAX_PROGRAMS <= 4096, "12 bits of the sort key");
        u64 hi = ((u64)pass << 60) | ((u64)((u32)sort_prog & 0xFFFu) << 48) | ((u64)(d->diffuse & 0xFFFu) << 36);
        if (c->legacy) {
            key = hi | ((u64)(it->mesh & 0xFFFu) << 24) | (key & 0xFFFFFFu);
        } else if (d->vb2) {
            u32 l34 = (d->layer[2] & 0x1FFFu) * 0x9E37u ^ (d->layer[3] & 0x1FFFu);
            key = hi | ((u64)(d->layer[0] & 0xFFFu) << 24) | ((u64)(d->layer[1] & 0xFFFu) << 12) |
                  (u64)((l34 ^ (l34 >> 14)) & 0xFFFu);
        } else if (c->at_bands && pass == OSK_PASS_ALPHA_TEST) {
            /* T-ALPHA: pass(4) | band(3) | program(12) | diffuse(12) | material group(9) | producer depth(24).
             * NO_ZWRITE step-alpha decals (impdirt01, impwall02) never write depth and never discard: place them in
             * band 7 (after all z-writing punch-through draws) so SGX543 avoids ISP pass ping-pong & instances merge! */
            u32 grp = d->mat_slot != GFX_MAT_SLOT_NONE ? d->mat_slot : (0x100u | (it->mesh & 0xFFu));
            u32 band = (d->state & GFX_ST_NO_ZWRITE) ? 7u : at_band((u32)(key & 0xFFFFFFu), c->view->z_near, c->z_range);
            if (!(d->state & GFX_ST_NO_ZWRITE) && band > 6u) band = 6u;
            if (at_two_on(i, d)) /* side by side and before all others: most of them is solid (gfx_cutout.h) */
                key = ((u64)pass << 60) | ((u64)((u32)sort_prog & 0xFFFu) << 33) | ((u64)(d->diffuse & 0x1FFu) << 24) | (key & 0xFFFFFFu);
            else
                key = ((u64)pass << 60) | ((u64)(band & 7u) << 57) | ((u64)((u32)sort_prog & 0xFFFu) << 45) |
                      ((u64)(d->diffuse & 0xFFFu) << 33) | ((u64)(grp & 0x1FFu) << 24) | (key & 0xFFFFFFu);
        } else {
            u32 grp = d->mat_slot != GFX_MAT_SLOT_NONE ? d->mat_slot : (0x800u | (it->mesh & 0x7FFu));
            key = hi | ((u64)(grp & 0xFFFu) << 24) | (key & 0xFFFFFFu);
        }
    }
    if (s_pi[i].lset && c->rekey && pass < OSK_PASS_SKY && !(d && d->vb2)) /* T-LIGHTSETS: equal sets adjacent within a material group */
        key = (key & ~(u64)0xFFFFFFu) | ((u64)(s_pi[i].lset < 127u ? s_pi[i].lset : 127u) << 17) | ((key & 0xFFFFFFu) >> 7);
    /* T-V3b: the draw's per-draw block, built once per (world, mesh, scale) run (a ref's submeshes are adjacent in
     * producer order and share it); same program choice as the draw loop */
    if (c->blk_cache && !(s_pi[i].pf & PF_CSKIN) && d && d->program >= 0 && d->index_count && d->mat_ub && s_pi[i].tris &&
        it->pass != OSK_PASS_SKY) {
        if (prog == -3) {
            prog = item_prog_q(i, d, lazy);
            if (prog == -2) goto defer;
        }
        const GfxProgram *p = gfx_program(prog);
        if (p && p->abi && c->dbg_b) {
            if (p->dbg_skip & c->dbg_b) {
                p = NULL;
            } else {
                const int dp = gfx_dbg_program_q(prog, lazy); /* T-PARDBG: remap not built yet -> game thread */
                if (dp == -2) goto defer;
                p = gfx_program(dp);
            }
        }
        if (p && p->abi && p->draw.param && !p->cut.param) { /* T-LODHOLE: cut blocks at draw time */
            s_pi[i].pf |= PF_BELIG;
            if (p->is_snow) s_pi[i].snow_blk = s_pi[i].snow;
        } else if (p && p->abi && p->model.param && !p->draw.param && !p->bones.param && !it->bones && !p->snow.param && !p->tint.param) {
            /* raw `!it->bones`: instancing takes none of the union's members (palette, lod_cut, particles) */
            s_pi[i].pf |= PF_MINST;
        }
    }
    /* T-M2: instancing candidate (uDraw[8] block or uModel[3] point-light static shader). Raw `!it->bones`: rejects every
     * member of the bones / lod_cut / particles union, none of which an instance block carries. */
    if (c->inst_max && (s_pi[i].pf & (PF_BELIG | PF_MINST)) && !at_two_on(i, d) && s_pi[i].tris <= c->inst_max && !d->vb2 && !it->bones && !it->lod_cell_mask && !it->tint[3] &&
        (s_pi[i].fade & 0xFFu) == 255u && !(s_pi[i].fade & OSK_FADE_LOOK) && !(it->sun_verts && gfx_sun_verts(it, s_pi[i].mesh_of, d->vb)) && it->submesh < 256u && (pass == OSK_PASS_OPAQUE || pass == OSK_PASS_ALPHA_TEST)) {
        /* skip variants (E5 SKIP_*) must reach the draw loop's skip test: instanced runs bypass it (fixed by T-ALPHA;
         * before, matrix *_off variants still drew instanced items of the skipped category) */
        const int dp = c->dbg_b ? gfx_dbg_program_q(prog, lazy) : prog;
        if (dp == -2) goto defer;
        const GfxProgram *pg = gfx_program(prog);
        if (pg && (!c->dbg_b || (dp == prog && !(pg->dbg_skip & c->dbg_b)))) {
            int t = gfx_program_inst_q(prog, lazy);
            if (t == -2) goto defer;
            if (t >= 0) s_pi[i].pf |= PF_INSTC;
        }
    }
    if (prog >= 0) s_pi[i].prog_of = (s16)prog;
    s_keys[1][i] = key;
    return 1;
defer:
    s_pi[i].pf |= PF_DEF_B;
    return 0;
}

/* The per-draw block of item i (always 1:1 scale; fading uses 4x4 Bayer screen-door dither, never zoom-in). */
static void prep_build_item_block(const PrepCtx *c, u32 i, f32 *out) {
    const OskDrawItem *it = &c->list->items[i];
    const GfxMeshObj *m = s_pi[i].mesh_of;
    const f32 *w = it->world;
    build_block_raw(out, OSK_D_COUNT_EYE, m, w);
    if (s_pi[i].snow_blk) {
        osk_drawblock_snow(out + OSK_D_SNOW * 4, w, s_snow_ramp[s_pi[i].snow_blk - 1u]);
        out[OSK_D_SUN * 4 + 3] = s_snow_ramp[s_pi[i].snow_blk - 1u][2];
    }
}

typedef struct PrepRun {
    const f32 *world;
    OskGpuMesh mesh;
    u32 scale, nblk, ncskin, kept;
    u32 snow;
} PrepRun;

/* Pass B, item-order part (game thread): governor counters, block runs, CPU-skin ring reservation, instancing key,
 * compaction into s_keys[0] / s_idx[0]. build_now = build a new block here (serial path). */
static void prep_b_finish(const PrepCtx *c, u32 i, PrepRun *r, int build_now) {
    const u8 f = s_pi[i].pf;
    if (s_pi[i].pcache_miss && s_pi[i].prog_of >= 0) pcache_store_item(i, s_pi[i].sub_of, s_pi[i].prog_of);
    if (s_pi[i].rpx >= 0.0f && s_pi[i].tris && s_gov.on)
        osk_gov_count_ex(&s_gov, (f & PF_DROP) && !s_pi[i].out ? 0.0f : (f32)s_pi[i].scale / 255.0f, s_pi[i].tris, s_pi[i].plv ? 0u : s_pi[i].pl, s_pi[i].at);
    if (s_pi[i].out) { /* the governor's model counts it as drawn, as it always has: what it keeps doesn't change */
        g_gfx_extra_building.run_out_draws++;
        g_gfx_extra_building.run_tris_skipped += s_pi[i].tris;
    }
    if (f & PF_DROP) return;
    const OskDrawItem *it = &c->list->items[i];
    if (f & PF_CSKIN) {
        const GfxSubDraw *d = s_pi[i].sub_of;
        u32 bytes = d->vertex_count * (u32)sizeof(OskVertStaticNm);
        /* T-NEON2 (inst_merge): 48-byte alignment = LCM(16, 24) guarantees NEON 16B alignment AND
         * exact 24B vertex-stride alignment so same-actor partitions can share one vertex stream. */
        u32 align = g_gfx.inst_merge ? 48u : 16u;
        u32 off = (g_gfx.cskin_used + align - 1u) / align * align;
        if (r->ncskin < GFX_CSKIN_MAX && g_gfx.cskin_seg && off + bytes <= g_gfx.cskin_seg_size) {
            CpuSkinJob *job = &s_cskin_jobs[r->ncskin];
            job->item_idx = (u16)i;
            job->dst_vb = g_gfx.cskin_seg + off;
            const GfxProgram *cp = gfx_program(s_pi[i].cskin_prog);
            job->skin_tangent = d->shine || (cp && cp->sampler_normal >= 0) ? 1u : 0u;
            job->has_hair_tint = resolve_cskin_hair_tint(it, d, job->hair_tint) > 0 ? 1u : 0u;
            g_gfx.cskin_used = off + bytes;
            if (g_gfx.cskin_used > g_gfx.cskin_peak) g_gfx.cskin_peak = g_gfx.cskin_used;
            r->ncskin++;
            s_pi[i].cskin_job_of = (u16)r->ncskin;
        } else {
            g_gfx_extra_building.cpu_skin_fallback++;
        }
    }
    if (f & PF_BELIG) {
        if (!r->nblk || it->world != r->world || it->mesh != r->mesh || s_pi[i].scale != r->scale || s_pi[i].snow_blk != r->snow) {
            if (r->nblk < GFX_BLK_MAX) {
                if (build_now) prep_build_item_block(c, i, s_blk[r->nblk]);
                else s_blk_src[r->nblk] = (u16)i;
                r->world = it->world;
                r->mesh = it->mesh;
                r->scale = s_pi[i].scale;
                r->snow = s_pi[i].snow_blk;
                r->nblk++;
                s_pi[i].blk_of = (u16)r->nblk;
            }
        } else {
            s_pi[i].blk_of = (u16)r->nblk;
        }
    }
    u64 key = s_keys[1][i];
    /* T-M2: instancing candidate -> the key's low 24 bits (producer depth; opaque order is free on the TBDR) become
     * mesh index | submesh | LOD level, so a group's items are adjacent after the sort */
    if ((f & PF_INSTC) && (s_pi[i].blk_of || (f & PF_MINST))) {
        if (s_pi[i].lset) {
            key = (key & ~(u64)0xFFFFFFu) | ((u64)(s_pi[i].lset < 127u ? s_pi[i].lset : 127u) << 17) |
                  ((u64)((((it->mesh & 0xFFFFFu) - 1u) & 0x3FFu)) << 7) |
                  ((u64)(it->submesh & 0x1Fu) << 2) | (u64)(s_pi[i].lod & 3u);
        } else {
            key = (key & ~(u64)0xFFFFFFu) | ((u64)((((it->mesh & 0xFFFFFu) - 1u) & 0x1FFFu)) << 11) |
                  ((u64)it->submesh << 3) | (u64)(s_pi[i].lod & 7u);
        }
        s_pi[i].inst = 1;
    }
    s_keys[0][r->kept] = key;
    s_idx[0][r->kept] = (u16)i;
    r->kept++;
}

/* T-NEON: job worker kernel — NEON-skin each reserved submesh into its uncached MAIN ring slice + build its uDraw[8]. */
static void par_cskin(void *vc, u32 b, u32 e) {
    static const f32 k_zero[3] = {0.0f, 0.0f, 0.0f};
    const PrepCtx *c = (const PrepCtx *)vc;
    for (u32 k = b; k < e; k++) {
        const CpuSkinJob *job = &s_cskin_jobs[k];
        const OskDrawItem *it = &c->list->items[job->item_idx];
        const GfxMeshObj *m = s_pi[job->item_idx].mesh_of;
        const GfxSubDraw *d = s_pi[job->item_idx].sub_of;
        OskCpuSkinPalette pal;
        f32 out_sc[3];
        f32 min_sc = 0.0f;
        if (g_gfx.inst_merge && m->sphere[3] > 0.0f) {
            f32 rad = sqrtf(m->sphere[0] * m->sphere[0] + m->sphere[1] * m->sphere[1] + m->sphere[2] * m->sphere[2]) +
                      m->sphere[3] + 128.0f;
            min_sc = rad * (1.0f / 32700.0f);
        }
        osk_cpuskin_prep_palette_minscale(&pal, is_skinned_item(it, m) ? it->bones : NULL, d->bone_count, m->pos_scale, m->pos_bias, min_sc, out_sc);
        osk_cpuskin_submesh((const OskVertSkinned *)d->cpu_vb, (OskVertStaticNm *)job->dst_vb, d->vertex_count, &pal,
                            job->skin_tangent, job->has_hair_tint ? job->hair_tint : NULL);
        if (s_v3b & GFX_V3B_BUILDER) osk_drawblock_build(s_cskin_blk[k], OSK_D_COUNT, &s_dbf, it->world, out_sc, k_zero);
        else osk_drawblock_build_v1(s_cskin_blk[k], OSK_D_COUNT, &s_dbf, it->world, out_sc, k_zero);
    }
}

/* Collision-free 4-way set-associative governor visibility + IGN appear fade-in (after osk_gov_resolve):
 *   - 4096 x 4 = 16,384 LRU slots: zero collisions -> nothing EVER gets stuck in fade-in or flickers!
 *   - 0.70x hysteresis + fade-in lock: once an object begins fading in, it finishes smoothly to 100% solid
 *     and never bounces back out mid-fade!
 *   - Only small/medium governor-dropped objects fade in (never large foreground architecture/roads/sky!). */
static GovVisSlot *gov_vis_find(u32 key, int *found) {
    GovVisSlot *set = s_gov_vis[key & (GOV_VIS_SETS - 1u)];
    u32 best = 0;
    u32 oldest = 0xFFFFFFFFu;
    for (u32 w = 0; w < GOV_VIS_WAYS; w++) {
        if (set[w].key == key && (set[w].last_seen || set[w].last_drop)) {
            *found = 1;
            return &set[w];
        }
        const u32 ts = set[w].last_seen > set[w].last_drop ? set[w].last_seen : set[w].last_drop;
        if (ts < oldest) {
            oldest = ts;
            best = w;
        }
    }
    *found = 0;
    return &set[best];
}

static void gov_fade_update(const PrepCtx *c) {
    if (g_gfx.in_localmap) { /* local map pictures: nothing dropped or fading, the main scene's table untouched */
        memset(s_gov_drop, 0, c->n);
        memset(s_gov_fade, 255, c->n);
        return;
    }
    const u32 fnow = g_gfx.frame + 1u;
    const f32 *cp = c->view->cam_pos;
    f32 dx = cp[0] - s_gov_vis_cam[0], dy = cp[1] - s_gov_vis_cam[1], dz = cp[2] - s_gov_vis_cam[2];
    if (!s_gov_vis_init || dx * dx + dy * dy + dz * dz > 256.0f * 256.0f) {
        memset(s_gov_vis, 0, sizeof s_gov_vis);
        s_gov_vis_grace_until = fnow + 4u;
        s_gov_active_fades = 0;
        s_gov_drop_until = 0;
        s_gov_vis_init = 1;
    }
    s_gov_vis_cam[0] = cp[0];
    s_gov_vis_cam[1] = cp[1];
    s_gov_vis_cam[2] = cp[2];
    const int in_grace = (fnow <= s_gov_vis_grace_until);
    const f32 cull_px = s_gov.on ? s_gov.cull_px : 0.0f;
    /* Fast path: when governor is idle (cull_px <= 0) and no fades or recent drops are active, skip
     * probing the 256 KB s_gov_vis L2 table completely! */
    if (!s_gov.on || (cull_px <= 0.01f && !s_gov_active_fades && fnow > s_gov_drop_until)) {
        memset(s_gov_drop, 0, c->n);
        memset(s_gov_fade, 255, c->n);
        return;
    }
    const f32 drop_px = cull_px * 0.60f;            /* wide hysteresis prevents fade-in -> fade-out bounce */
    const f32 enter_px = cull_px <= 1.5f ? 0.0f : (cull_px * 1.15f + 2.0f);
    const f32 rejoin_px = cull_px * 1.35f + 6.0f;   /* clear growth required to cut short a drop dwell */
    const f32 cancel_fo_px = cull_px * 1.40f + 8.0f;
    const OskDrawItem *items = c->list->items;
    u32 fades_now = 0, drops_now = 0;
    enum { GOV_LOCK_FRAMES = 90u, GOV_DROP_DWELL = 90u };

    for (u32 i = 0; i < c->n; i++) {
        if (i + 4u < c->n && s_pi[i + 4u].rpx >= 0.0f && s_pi[i + 4u].tris &&
            !(s_pi[i + 4u].rpx > 110.0f && s_pi[i + 4u].rpx > cull_px)) {
            const OskDrawItem *it4 = &items[i + 4u];
            if (it4->world) {
                const u32 k4 = osk_meshlod_key(it4->world, it4->mesh) ^ ((u32)(it4->submesh + 1u) * 0x9E3779B1u);
                __builtin_prefetch(&s_gov_vis[k4 & (GOV_VIS_SETS - 1u)]);
            }
        }
        s_gov_drop[i] = 0;
        s_gov_fade[i] = 255u;
        if (s_pi[i].rpx < 0.0f || !s_pi[i].tris) continue;
        /* Large/foreground objects (s_rpx > 110 px) never drop or fade: skip 256 KB L2 hash probe! */
        if (s_pi[i].rpx > 110.0f && s_pi[i].rpx > cull_px) continue;
        const OskDrawItem *it = &items[i];
        if (!it->world) {
            if (s_pi[i].rpx < cull_px) { s_gov_drop[i] = 1; drops_now++; }
            continue;
        }
        /* Key per (world, mesh, submesh): opaque and alpha-test submeshes of the same rock/tree have different tier_w
         * screen weights and must never fight over a shared GovVisSlot (which caused an 18-frame fade-out/in strobe). */
        const u32 key = osk_meshlod_key(it->world, it->mesh) ^ ((u32)(it->submesh + 1u) * 0x9E3779B1u);
        int match = 0;
        GovVisSlot *v = gov_vis_find(key, &match);
        const int same_frame = match && (v->last_seen == fnow);
        const int was_vis = match && v->last_seen && (v->last_seen + 1u >= fnow);
        const int recently_vis = match && !v->last_drop && v->last_seen && (fnow - v->last_seen <= 45u);
        if (match && (v->appear_frame & GOV_FO_BIT)) { /* fading out after a governor drop */
            const u32 start = v->appear_frame & ~GOV_FO_BIT;
            const u32 age = fnow - start;
            if (!same_frame && s_pi[i].rpx >= cancel_fo_px) {
                /* Clearly back inside range: reverse smoothly into a fade-in from the current opacity instead of snapping. */
                const f32 cur_k = age >= GOV_FADE_OUT_FRAMES ? 0.0f
                                  : 1.0f - (f32)(age + 1u) / (f32)(GOV_FADE_OUT_FRAMES + 1u);
                const u32 in_age = (u32)(cur_k * (f32)GOV_FADE_FRAMES);
                v->appear_frame = fnow > in_age ? fnow - in_age : 1u;
                v->last_seen = fnow;
                if (in_age < GOV_FADE_FRAMES) {
                    const f32 t = (f32)(in_age + 1u) / (f32)(GOV_FADE_FRAMES + 1u);
                    const f32 k = 1.0f - (1.0f - t) * (1.0f - t);
                    u32 a = (u32)(k * 253.0f + 1.5f);
                    s_gov_fade[i] = (u8)(a < 1u ? 1u : a > 254u ? 254u : a);
                    fades_now++;
                }
                continue;
            }
            if (age >= GOV_FADE_OUT_FRAMES) { /* dissolved: dropped from now on */
                s_gov_drop[i] = 1;
                drops_now++;
                if (!same_frame) {
                    v->appear_frame = 0;
                    v->last_drop = fnow;
                    v->last_seen = 0;
                }
                continue;
            }
            const f32 k = 1.0f - (f32)(age + 1u) / (f32)(GOV_FADE_OUT_FRAMES + 1u);
            u32 a = (u32)(k * 253.0f + 1.5f);
            s_gov_fade[i] = (u8)(a < 1u ? 1u : a > 254u ? 254u : a);
            fades_now++;
            if (!same_frame) v->last_seen = fnow;
            continue;
        }
        /* Once dropped by the governor, stay dropped until clearly above cull_px (wide hysteresis + 1.5 s dwell).
         * Prevents closed-loop budget jitter or punch-through fade cost from bouncing distant rocks on/off/on/off. */
        if (!was_vis && match && v->last_drop) {
            const f32 need_px = (fnow - v->last_drop < GOV_DROP_DWELL) ? rejoin_px : enter_px;
            if (s_pi[i].rpx < need_px) {
                s_gov_drop[i] = 1;
                drops_now++;
                continue;
            }
        }
        /* Lock visible while actively fading in AND for GOV_LOCK_FRAMES (1.5 s) after so it NEVER fades in then out! */
        const int fade_locked = was_vis && v->appear_frame && (fnow - v->appear_frame < GOV_FADE_FRAMES + GOV_LOCK_FRAMES);
        const f32 thr = was_vis ? drop_px : cull_px;
        if (!same_frame && !fade_locked && s_pi[i].rpx < thr && was_vis && !in_grace && s_pi[i].rpx <= 110.0f) {
            const GfxMeshObj *m = s_pi[i].mesh_of;
            if (!(m && m->sphere[3] > 420.0f)) { /* was on screen: dissolve out instead of popping */
                v->appear_frame = GOV_FO_BIT | fnow;
                v->last_seen = fnow;
                const f32 k = 1.0f - 1.0f / (f32)(GOV_FADE_OUT_FRAMES + 1u);
                u32 a = (u32)(k * 253.0f + 1.5f);
                s_gov_fade[i] = (u8)(a < 1u ? 1u : a > 254u ? 254u : a);
                fades_now++;
                continue;
            }
        }
        if (!same_frame && !fade_locked && s_pi[i].rpx < thr) {
            s_gov_drop[i] = 1;
            drops_now++;
            if (!match) {
                v->key = key;
                v->last_seen = 0;
            }
            v->last_drop = fnow;
            v->appear_frame = 0;
            continue;
        }
        if (!same_frame) {
            if (!was_vis) {
                /* IGN-fade only objects that were genuinely governor-dropped or newly arrived near the horizon.
                 * Never restart fade-in after a brief occlusion/frustum gap (recently_vis && !last_drop). */
                const GfxMeshObj *m = s_pi[i].mesh_of;
                const int is_large = (m && m->sphere[3] > 420.0f) || (s_pi[i].rpx > 110.0f);
                const int was_dropped = match && v->last_drop != 0;
                const int near_edge = !recently_vis && (cull_px > 2.0f && s_pi[i].rpx <= cull_px * 1.35f + 6.0f);
                v->key = key;
                v->appear_frame = (!in_grace && !is_large && (was_dropped || near_edge)) ? fnow : 0u;
                v->last_drop = 0;
            }
            v->last_seen = fnow;
        }
        if (v->appear_frame) {
            const u32 age = fnow - v->appear_frame;
            if (age < GOV_FADE_FRAMES) {
                const f32 t = (f32)(age + 1u) / (f32)(GOV_FADE_FRAMES + 1u);
                const f32 k = 1.0f - (1.0f - t) * (1.0f - t); /* smooth ease-out IGN dissolve */
                u32 a = (u32)(k * 253.0f + 1.5f);
                if (a < 1u) a = 1u;
                if (a > 254u) a = 254u;
                s_gov_fade[i] = (u8)a;
                fades_now++;
            } else if (age >= GOV_FADE_FRAMES + GOV_LOCK_FRAMES) {
                /* Keep appear_frame nonzero through the lock window so fade_locked actually holds for GOV_LOCK_FRAMES! */
                v->appear_frame = 0;
            }
        }
    }
    s_gov_active_fades = fades_now;
    if (drops_now) s_gov_drop_until = fnow + GOV_DROP_DWELL + 30u;
}

/* Serial prep (the pre-T-CPU60 loop order): returns the kept count, *nblk = blocks built, *ncskin = CPU-skin jobs. */
static u32 prep_serial(const PrepCtx *c, u32 *nblk, u32 *ncskin) {
    osk_lset_table_begin(&s_lst);
    osk_lcap_begin(&s_lcap);
    PrepWorldCache wc = {.mesh = ~0u};
    for (u32 i = 0; i < c->n; i++) {
        prep_a_item(c, i, 1, 0, &wc);
        prep_a_finish(c, i);
    }
    osk_gov_resolve(&s_gov);
    gov_fade_update(c);
    PrepRun r = {0};
    for (u32 i = 0; i < c->n; i++) {
        prep_b_item(c, i, 1);
        prep_b_finish(c, i, &r, 1);
    }
    *nblk = r.nblk;
    *ncskin = r.ncskin;
    return r.kept;
}

static void par_a(void *vc, u32 b, u32 e) {
    const PrepCtx *c = vc;
    PrepWorldCache wc = {.mesh = ~0u};
    for (u32 i = b; i < e; i++) prep_a_item(c, i, 0, 1, &wc);
}
static void par_b(void *vc, u32 b, u32 e) {
    const PrepCtx *c = vc;
    for (u32 i = b; i < e; i++) prep_b_item(c, i, 0);
}
static void par_blk(void *vc, u32 b, u32 e) {
    const PrepCtx *c = vc;
    for (u32 k = b; k < e; k++) {
        if (k + 2 < e) __builtin_prefetch(c->list->items[s_blk_src[k + 2]].world);
        prep_build_item_block(c, s_blk_src[k], s_blk[k]);
    }
}

#define PREP_GRAIN 32u
#define PREP_BLK_GRAIN 16u
/* Parallel prep up to the block builds; the caller starts them (osk_jobs_par_begin(par_blk, ...)) and sorts meanwhile. */
static u64 step_took(u32 k, u64 since) {
    const u64 now = gfx_time_us();
    g_gfx_extra_building.step_us[k] += (u32)(now - since);
    return now;
}
static u32 prep_parallel(const PrepCtx *c, u32 *nblk, u32 *ncskin) {
    const u32 n = c->n;
    u64 t = gfx_time_us();
    osk_lset_table_begin(&s_lst);
    osk_lcap_begin(&s_lcap);
    osk_jobs_par_for_r(1, par_a, (void *)c, n, PREP_GRAIN, 2);
    t = step_took(0, t);
    PrepWorldCache wc = {.mesh = ~0u};
    for (u32 i = 0; i < n; i++) {
        if (s_pi[i].pf & PF_DEF_A) prep_a_item(c, i, 1, 0, &wc);
        prep_a_finish(c, i);
    }
    t = step_took(1, t);
    osk_gov_resolve(&s_gov);
    gov_fade_update(c);
    t = step_took(2, t);
    osk_jobs_par_for_r(1, par_b, (void *)c, n, PREP_GRAIN, 2);
    t = step_took(3, t);
    PrepRun r = {0};
    for (u32 i = 0; i < n; i++) {
        if (s_pi[i].pf & PF_DEF_B) prep_b_item(c, i, 1);
        prep_b_finish(c, i, &r, 0);
    }
    step_took(4, t);
    *nblk = r.nblk;
    *ncskin = r.ncskin;
    return r.kept;
}

/* gfx_par_prep.txt 2: every frame the serial prep runs first on a snapshot of the order-dependent state (LOD hysteresis
 * cache, governor), its outputs are hashed, the state is restored, the parallel prep runs, and the two are compared.
 * Mismatches are counted (log + route column par_mismatch). */
static u32 prep_hash(u32 h, const void *p, u32 bytes) {
    const u8 *b = (const u8 *)p;
    for (u32 i = 0; i < bytes; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}
static u32 prep_digest(const PrepCtx *c, u32 kept, u32 nblk) {
    u32 h = 2166136261u;
    h = prep_hash(h, &kept, 4);
    h = prep_hash(h, &nblk, 4);
    h = prep_hash(h, s_keys[0], kept * 8u);
    h = prep_hash(h, s_idx[0], kept * 2u);
    for (u32 k = 0; k < kept; k++) {
        u32 i = s_idx[0][k];
        u8 v[7] = {s_pi[i].lod, s_pi[i].scale, s_pi[i].pl, s_pi[i].nm, s_pi[i].inst, s_pi[i].lset, s_pi[i].plv};
        h = prep_hash(h, v, 7);
        h = prep_hash(h, &s_pi[i].blk_of, 2);
        h = prep_hash(h, &s_pi[i].tris, 4);
        h = prep_hash(h, &s_pi[i].mesh_of, sizeof s_pi[i].mesh_of);
        h = prep_hash(h, &s_pi[i].sub_of, sizeof s_pi[i].sub_of);
    }
    for (u32 i = 0; i < c->n; i++) h = prep_hash(h, &s_pi[i].rpx, 4);
    h = prep_hash(h, s_lst.key + 1, s_lst.n * 4u); /* T-LIGHTSETS */
    h = prep_hash(h, s_lcap.h, sizeof s_lcap.h);
    h = prep_hash(h, s_blk, nblk * (u32)sizeof s_blk[0]);
    return h;
}
/* which inputs/outputs differ (log only) */
static void prep_digest_parts(const PrepCtx *c, u32 kept, u32 nblk, u32 *d) {
    for (int j = 0; j < 8; j++) d[j] = 2166136261u;
    d[0] = prep_hash(d[0], s_keys[0], kept * 8u);
    d[1] = prep_hash(d[1], s_idx[0], kept * 2u);
    for (u32 k = 0; k < kept; k++) {
        u32 i = s_idx[0][k];
        u8 v[7] = {s_pi[i].lod, s_pi[i].scale, s_pi[i].pl, s_pi[i].nm, s_pi[i].inst, s_pi[i].lset, s_pi[i].plv};
        d[2] = prep_hash(d[2], v, 7);
        d[3] = prep_hash(d[3], &s_pi[i].blk_of, 2);
        d[4] = prep_hash(d[4], &s_pi[i].mesh_of, sizeof s_pi[i].mesh_of);
        d[4] = prep_hash(d[4], &s_pi[i].sub_of, sizeof s_pi[i].sub_of);
    }
    for (u32 i = 0; i < c->n; i++) d[5] = prep_hash(d[5], &s_pi[i].rpx, 4);
    d[6] = prep_hash(d[6], s_lcap.h, sizeof s_lcap.h);
    d[7] = prep_hash(d[7], s_blk, nblk * (u32)sizeof s_blk[0]);
}
static OskMeshLodCache s_lod_cache_snap, s_lod_cache_ser;
static u32 s_par_frames, s_par_mismatch, s_par_logged;

void osk_gfx_submit(const OskFrameView *view, OskDrawList *list) {
    if (!g_gfx.in_scene || !list || !list->count) return;
    u64 t0 = gfx_time_us();
    OskRenderStats *st = &g_gfx.stats_building;
    const int localmap = g_gfx.in_localmap; /* a local map picture (gfx_localmap_render): no main-scene state changes */
    s_fp_lo = s_fp_hi = NULL;
    /* a map's list can lie where the game's last one did (the frame memory is used in turn): nobody's hands are on it */
    const int fp_mine = s_fp_items && s_fp_items == list->items && s_fp_count && s_fp_first < list->count && !view->local_map && !view->world_map;
    if (fp_mine) {
        s_fp_lo = list->items + s_fp_first;
        s_fp_hi = list->items + (s_fp_first + s_fp_count < list->count ? s_fp_first + s_fp_count : list->count);
    }
    if (!localmap) { /* decal lifetimes follow the view's clock */
        static f32 s_decal_t = -1.0f;
        if (s_decal_t >= 0.0f) osk_gfx_decal_update(view->time_seconds - s_decal_t);
        s_decal_t = view->time_seconds;
        if (view->env_valid && !view->local_map && !view->world_map) gfx_light_note(view);
    }
    u32 n = list->count < GFX_MAX_DRAWS ? list->count : GFX_MAX_DRAWS;
    u32 npl = view->point_light_count < OSK_MAX_POINT_LIGHTS ? view->point_light_count : OSK_MAX_POINT_LIGHTS;
    int pl_framewide = (g_gfx.dbg & OSK_GFX_DBG_PL_FRAMEWIDE) != 0;
    if (g_gfx.dbg & OSK_GFX_DBG_NO_POINT_LIGHTS) npl = 0; /* T-P3 */
    if (npl > g_gfx.pl_cap) npl = g_gfx.pl_cap;            /* T-M3 gpu_matrix rows */
    int mesh_lod = (g_gfx.mesh_lod_px > 0.0f || g_gfx.lodblk_lod_px > 0.0f) && !(g_gfx.dbg & OSK_GFX_DBG_MESH_LOD_OFF);
    f32 proj_scale = (f32)GFX_H * 0.5f / tanf(0.5f * (view->fov_y > 0.01f ? view->fov_y : 1.134f));
    /* State sort. SGX543 is a tile-based deferred renderer: hidden-surface removal makes opaque draw order
     * irrelevant for overdraw, so the opaque passes (OPAQUE, TERRAIN, ALPHA_TEST) are re-keyed by what costs
     * CPU/GPU state. Sky, water and translucent keep the producer's keys (translucent: strict back-to-front).
     * Alpha-tested (discard) draws defeat HSR either way. Keys (E4):
     *   meshes : pass(4) | program(7) | diffuse(13) | shared material block id(14) | producer depth(24)
     *   terrain: pass(4) | program(7) | layer0(13) | layer1(13) | layer2(13) | hash(layer3, layer4)(14)
     *            -> quadrants with the same layer set are adjacent and units 0..2 change in lexicographic
     *               order (the producer only gave distance, which bound ~4 of 5 units per quadrant).
     * Texture fields are the low 13 bits of the handle (index + 1). Ties keep producer order (stable sort).
     * ux0:data/opensk/gfx_sort_legacy restores the pre-E4 mesh key (diffuse | mesh handle) for A/B runs. */
    gfx_matanim_set_clock(view->time_seconds); /* T-FXANIM */
    u64 t_sort = gfx_time_us();
    int rekey = !(g_gfx.cfg.flags & OSK_GFX_F_WORLD_ORDER);
    int legacy = gfx_sort_legacy();
    /* T-SPIKE pass A: per-mesh LOD level (moved here), projected radius and triangles of every item -> governor
     * (same decisions as osk-sim's mock submit, gfx/gfx_governor.h); pass B: governor drop / shrink, point-light reach,
     * state keys and (T-V3b) the per-ref vertex blocks. T-CPU60: both on the job workers (prep_parallel above). */
    if (!s_gov_ready) gov_load();
    s_v3b = (g_gfx.dbg & OSK_GFX_DBG_V3B_OFF) ? 0u : g_gfx.v3b;
    static OskGov s_gov_main; /* local map pictures: the main scene's governor, restored after them */
    if (localmap) s_gov_main = s_gov;
    osk_gov_begin(&s_gov, !localmap && (s_gov_enabled || (g_gfx.dbg & OSK_GFX_DBG_GOVERNOR)));
    const int pf = (s_v3b & GFX_V3B_PREFETCH) != 0;
    const int lodcpu = (s_v3b & GFX_V3B_LOD_CPU) != 0;
    /* T-CPU60: cached blocks need this frame's block inputs before pass B builds them (gfx_blk_fresh.txt 0 = the old
     * order: built after the sort, so pass B used the previous frame's camera) */
    const int blk_fresh = g_gfx.blk_fresh || g_gfx.cpu_skin;
    if (blk_fresh) { /* (audit #1 on main did the same: frame block before pass B) */
        build_frame_block(&s_frame_cpu, view);
        drawblock_frame(&s_frame_cpu);
    }
    PrepCtx pc;
    pc.list = list;
    s_looks = list->looks;
    pc.view = view;
    pc.n = n;
    pc.npl = npl;
    pc.dbg_b = g_gfx.dbg;
    pc.proj_scale = proj_scale;
    pc.lod_px = osk_gov_lod_px(&s_gov, g_gfx.mesh_lod_px);
    pc.lod_px_base = g_gfx.mesh_lod_px;
    pc.lodblk_lod_px = view->world_map ? GFX_MAP_LAND_PX : g_gfx.lodblk_lod_px; /* not the governor's: the mountains would change shape with the frame time */
    pc.actor_lod_px = (g_gfx.dbg & OSK_GFX_DBG_MESH_LOD_OFF) ? 0.0f : g_gfx.actor_lod_px; /* T-ACTORLOD: without the governor's multiplier (x5 in m3), which would reach people close to the camera */
    /* Full normal maps in interiors (zero shadow cost -> locked 60 FPS with rich stone/wood relief!);
     * outdoors uses s_nm_lod_px to balance fragment cost at 60 FPS. */
    pc.nm_px = (view->interior && s_nm_lod_px > 48.0f) ? 48.0f : s_nm_lod_px;
    pc.spec_dist = g_gfx.spec_dist; /* T-NEON2 (Plan #7): distance specular drop */
    pc.z_range = view->z_far > view->z_near ? view->z_far - view->z_near : 1.0f;
    pc.mesh_lod = mesh_lod;
    pc.pf = pf;
    pc.lodcpu = lodcpu;
    pc.pl_framewide = pl_framewide;
    pc.rekey = rekey;
    pc.legacy = legacy;
    pc.blk_cache = (s_v3b & GFX_V3B_BLOCK_CACHE) != 0;
    pc.actor_pl_cull = g_gfx.actor_pl_cull != 0;
    pc.cpu_skin = g_gfx.cpu_skin && g_gfx.cskin_seg != NULL;
    pc.sh_active = gfx_shadow_active();
    pc.zero_sun = (view->sun_color[0] + view->sun_color[1] + view->sun_color[2] < 1e-4f);
    pc.zero_sun_disc = view->env_valid && (view->sun_disc[0] + view->sun_disc[1] + view->sun_disc[2] < 1e-4f);
    /* T-LIGHTSETS: per-draw light sets (the E6 frame-wide debug variant and the _off variant keep the frame's lights) */
    pc.ls = NULL;
    if (view->light_sets && s_lset_on && !pl_framewide) {
        osk_lset_begin(&s_ls, view, (g_gfx.dbg & OSK_GFX_DBG_NO_POINT_LIGHTS) || !g_gfx.pl_cap ? 0u : OSK_LSET_SLOTS);
        s_ls.px = osk_lcap_px(&s_lcap, view->light_set_cap);
        s_lbox_ok = osk_lbox_begin(&s_lbox, g_gfx.frame);
        pc.ls = &s_ls;
    }
    s_decal_ls = pc.ls, s_decal_npl = npl;
    /* T-M2: needs the block cache and the state-sorted keys; not with the T-D1 per-draw cost variants */
    pc.inst_max = s_inst_on && pc.blk_cache && rekey && !legacy &&
                          !(pc.dbg_b & (OSK_GFX_DBG_DRAW_DUP | OSK_GFX_DBG_DRAW_SPLIT | OSK_GFX_DBG_DRAW_CPU_PAD))
                      ? g_gfx.inst_max_tris
                      : 0u;
    /* T-ALPHA front-to-back bands for the alpha-test pass (state-sorted keys only) */
    pc.at_bands = s_at_order && rekey && !legacy;
    /* T-PARDBG: debug variants run in parallel too: the remap table is reset here on the game thread, workers only read
     * it and defer items whose variant was never built (shader patcher = game thread). Before, any g_gfx.dbg bit forced
     * the serial prep (+2 ms CPU in the city), which skewed every frame-pacing A/B run with a dbg flag. */
    osk_run_sides(&s_sides, view->view_proj);
    unseen_view(view);
    gfx_dbg_remap_sync();
    pcache_sync_globals(pc.zero_sun);
    const int par = g_gfx.par_prep && (osk_jobs_worker_count() || g_gfx.par_prep == 2);
    u32 kept, nblk = 0, ncskin = 0;
    int blocks_pending = 0;
    if (par && g_gfx.par_prep == 2) {
        const OskGov gov0 = s_gov;
        const u32 cskin_used0 = g_gfx.cskin_used, cskin_fb0 = g_gfx_extra_building.cpu_skin_fallback;
        memcpy(&s_lod_cache_snap, &s_lod_cache, sizeof s_lod_cache);
        memcpy(s_gov_vis_snap, s_gov_vis, sizeof s_gov_vis);
        const f32 gvc0 = s_gov_vis_cam[0], gvc1 = s_gov_vis_cam[1], gvc2 = s_gov_vis_cam[2];
        const u32 gvg0 = s_gov_vis_grace_until, gvf0 = s_gov_active_fades, gvd0 = s_gov_drop_until;
        const int gvi0 = s_gov_vis_init;
        u32 nblk_s, ncskin_s;
        const u32 kept_s = prep_serial(&pc, &nblk_s, &ncskin_s);
        const u32 h_s = prep_digest(&pc, kept_s, nblk_s);
        u32 d_s[8], d_p[8];
        prep_digest_parts(&pc, kept_s, nblk_s, d_s);
        const OskGov gov_s = s_gov;
        memcpy(&s_lod_cache_ser, &s_lod_cache, sizeof s_lod_cache);
        s_gov = gov0;
        g_gfx.cskin_used = cskin_used0;
        g_gfx_extra_building.cpu_skin_fallback = cskin_fb0;
        memcpy(&s_lod_cache, &s_lod_cache_snap, sizeof s_lod_cache);
        memcpy(s_gov_vis, s_gov_vis_snap, sizeof s_gov_vis);
        s_gov_vis_cam[0] = gvc0; s_gov_vis_cam[1] = gvc1; s_gov_vis_cam[2] = gvc2;
        s_gov_vis_grace_until = gvg0;
        s_gov_active_fades = gvf0;
        s_gov_drop_until = gvd0;
        s_gov_vis_init = gvi0;
        kept = prep_parallel(&pc, &nblk, &ncskin);
        osk_jobs_par_for_r(1, par_blk, &pc, nblk, PREP_BLK_GRAIN, 2);
        const u32 h_p = prep_digest(&pc, kept, nblk);
        const int bad = h_s != h_p || ncskin != ncskin_s || memcmp(&gov_s, &s_gov, sizeof s_gov) != 0 ||
                        memcmp(&s_lod_cache_ser, &s_lod_cache, sizeof s_lod_cache) != 0;
        s_par_frames++;
        if (bad) {
            s_par_mismatch++;
            if (s_par_logged < 8) {
                s_par_logged++;
                GFX_LOGE("T-CPU60 check: frame %u parallel prep differs from serial (kept %u/%u, blocks %u/%u, digest %08x/%08x)",
                         (unsigned)g_gfx.frame, (unsigned)kept, (unsigned)kept_s, (unsigned)nblk, (unsigned)nblk_s,
                         (unsigned)h_p, (unsigned)h_s);
                prep_digest_parts(&pc, kept, nblk, d_p);
                GFX_LOGE("  differs: keys %d order %d levels %d blockidx %d mesh %d size %d lcap %d blocks %d cskin %d gov %d lodcache %d",
                         d_s[0] != d_p[0], d_s[1] != d_p[1], d_s[2] != d_p[2], d_s[3] != d_p[3], d_s[4] != d_p[4],
                         d_s[5] != d_p[5], d_s[6] != d_p[6], d_s[7] != d_p[7], ncskin != ncskin_s,
                         memcmp(&gov_s, &s_gov, sizeof s_gov) != 0,
                         memcmp(&s_lod_cache_ser, &s_lod_cache, sizeof s_lod_cache) != 0);
            }
        }
        if ((s_par_frames % 600u) == 0)
            GFX_LOGI("T-CPU60 check: %u frames, %u mismatches", (unsigned)s_par_frames, (unsigned)s_par_mismatch);
    } else if (par) {
        kept = prep_parallel(&pc, &nblk, &ncskin);
        blocks_pending = nblk != 0;
    } else {
        kept = prep_serial(&pc, &nblk, &ncskin);
    }
    g_gfx_extra_building.blk_builds += nblk + ncskin;
    g_gfx_extra_building.par_prep = (u8)(par ? g_gfx.par_prep : 0);
    g_gfx_extra_building.par_mismatch = s_par_mismatch;
    if (localmap) {
        s_gov = s_gov_main; /* the picture's governor pass (off) never feeds the main scene's */
    } else {
        osk_gov_end(&s_gov);
        /* budget: what the frame-cost governor took out of a frame (the game draws all of it) */
        if (s_gov.last.culled_draws) osk_fid_note("budget", "governor.culled_draws");
        if (s_gov.last.pl_shed) osk_fid_note("budget", "governor.pointlight_shed");
        osk_gov_submit_time(&s_gov, g_gfx.stats.cpu_submit_ms);
        const int flip_late = gfx_flip_late_take();
        g_gfx_extra_building.flip_late_us = flip_late;
        if (g_gfx.cfg.vblank_interval) osk_gov_feedback(&s_gov, (f32)flip_late * 1e-3f);
        else s_gov.cfg.budget_ms = s_gov_start_ms;
        g_gfx_extra_building.gov = s_gov.last;
        g_gfx_extra_building.gov_budget_ms = s_gov.cfg.budget_ms;
    }
    if (pc.ls) { /* T-LIGHTSETS: next frame's point-lit draw cap */
        if (!localmap)
            osk_lcap_end(&s_lcap, osk_lcap_max(view->light_set_cap, s_gov.on ? s_gov.pl_px : 0.0f, s_gov.cfg.pl_max_px));
        g_gfx_extra_building.lset_lights = s_ls.n;
        g_gfx_extra_building.lset_sets = s_lst.n;
        g_gfx_extra_building.lset_lit = s_lcap.lit;
        g_gfx_extra_building.lset_boxes = s_lbox.built;
        g_gfx_extra_building.lset_px = s_ls.px;
        memset(s_lset_ub, 0, (s_lst.n + 1u) * sizeof s_lset_ub[0]);
    }
    g_gfx_extra_building.prep_us += (u32)(gfx_time_us() - t_sort);
    const u32 n_all = n;
    n = kept;
    /* T-CPU60: the workers build the cached blocks while this thread sorts */
    if (blocks_pending) osk_jobs_par_begin_r(1, par_blk, &pc, nblk, PREP_BLK_GRAIN, 2);
    u64 t_step = gfx_time_us();
    const int sorted = osk_sort_keys(s_keys[0], s_keys[1], s_idx[0], s_idx[1], n);
    u16 *order = s_idx[sorted];
    t_step = step_took(5, t_step);
    if (rekey && !legacy) terrain_greedy(s_keys[sorted], order, n);
    if (pc.inst_max && rekey && !legacy && n >= 3u)
        inst_group_runs(list, s_keys[sorted], order, s_keys[sorted ^ 1], s_idx[sorted ^ 1], n, pc.at_bands);
    t_step = step_took(6, t_step);
    if (blocks_pending) osk_jobs_par_end_r(1);
    step_took(7, t_step);
    /* T-NEON: skin all eligible skinned submeshes across job workers + main thread (grain 1 for load balance) */
    if (ncskin) {
        u64 t_cs = gfx_time_us();
        osk_jobs_par_for_r(1, par_cskin, &pc, ncskin, 1, 2);
        g_gfx_extra_building.cpu_skin_us += (u32)(gfx_time_us() - t_cs);
    }
    const int lbox_pending = pc.ls && s_lbox.nreq;
    if (lbox_pending) osk_jobs_par_begin_r(1, par_lbox, &s_lbox, 1, 1, 1); /* T-LIGHTSETS: ended after the draws */
    u64 t_draw = gfx_time_us();
    g_gfx_extra_building.sort_us += (u32)(t_draw - t_sort);

    /* per-frame constants */
    const float *vp = view->view_proj;
    float fog_range = view->fog_far - view->fog_near;
    float fog_params[4] = {0, 0, 0, 0};
    if (fog_range > 1e-3f) { fog_params[0] = 1.0f / fog_range; fog_params[1] = -view->fog_near / fog_range; }
    float sun_color[4] = {view->sun_color[0], view->sun_color[1], view->sun_color[2], 0};
    float ambient[4] = {view->ambient_color[0], view->ambient_color[1], view->ambient_color[2], 0};
    float fog_color[4] = {view->fog_color[0], view->fog_color[1], view->fog_color[2], 1};
    float sun_dir[4] = {view->sun_dir[0], view->sun_dir[1], view->sun_dir[2], 0};
    float cam_pos[4] = {view->cam_pos[0], view->cam_pos[1], view->cam_pos[2], 1};

    SceGxmContext *ctx = g_gfx.ctx;
    OskShFrame *frame_ub = (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16);
    if (frame_ub) { /* built in cached memory (T-V3 reads it back for the per-draw block), then copied to the ring */
        if (!blk_fresh) build_frame_block(&s_frame_cpu, view);
        interior_clear(&s_frame_cpu, (view->interior || view->sky_mode == OSK_SKY_NONE) && !view->local_map && !view->world_map);
        memcpy(frame_ub, &s_frame_cpu, sizeof s_frame_cpu);
        if (!blk_fresh) drawblock_frame(&s_frame_cpu);
    }
    s_frame_bound = 0;
    s_bound_vframe = NULL;
    s_bound_fframe = NULL;
    memset(s_shade_ub, 0, sizeof s_shade_ub); /* T-CHARS3: shaded copies live in this frame's ring */
    memset(s_pl1_ub, 0, sizeof s_pl1_ub);     /* T-NEON2: pl1 light-reordered frame copies */
    s_draw_pl_mask = 0;
    s_draw_lset = 0;
    defaults_forget(); /* the cached blocks and the ring are this submit's own */
    memset(s_tint_ub, 0, sizeof s_tint_ub);
    memset(s_look_ub, 0, sizeof s_look_ub);
    /* interiors: no sky pass (OskFrameView.interior), unless they show the sky; a no-sky worldspace: none */
    int sky_done = view->sky_mode == OSK_SKY_INDOORS ? 0 : view->sky_mode == OSK_SKY_NONE ? 1 : view->interior != 0;
    int decals_done = 0;                /* draw_decals ran (it used to run inside draw_sky: interiors had no decals) */
    g_gfx_extra_building.point_lights = view->point_light_count < OSK_MAX_POINT_LIGHTS ? view->point_light_count : OSK_MAX_POINT_LIGHTS;
    const u32 dbg = g_gfx.dbg; /* E5 attribution variants (0 in normal play) */
    const f32 *last_world = (const f32 *)1; /* sentinel */
    const GfxMeshObj *last_mesh = NULL;
    int last_fold = -1;
    float mvp[16], sun_obj[4];
    /* T-P3: 32-draw chunk timer. A chunk > 1 ms means a sceGxm call blocked (ring full); record whether an earlier
     * frame completed on the GPU meanwhile (= the CPU was waiting for the GPU to drain). */
    u32 chunk_done0 = osk_gfx_completed_frame();
    g_gfx_extra_building.gpu_busy_at_submit = chunk_done0 + 1 < g_gfx.frame;
    u64 chunk_t0 = t_draw;
    const u64 *skeys = s_keys[sorted];
    u32 chunk_k = 31; /* T-M2: instanced runs advance k by more than one */
    /* T-ALPHA alpha-test depth pre-pass: the sorted alpha-test run [at_a, at_b) is walked twice. Phase 1 draws only the
     * splittable items (lit_at_f, depth writes on) with their depth twin (same vertex program + at_depth_f, colour mask
     * NONE) and records each decision; phase 2 repeats exactly those draws with the colour twin (lit_f, no discard) at
     * depth EQUAL without depth writes, and draws the other alpha-test items normally. Mode 1 (late): phase 1 right
     * after the opaque + terrain passes. Mode 2 (early): phase 1 before every other draw, so opaque and terrain
     * fragments behind solid foliage are removed by HSR instead of being shaded when punch-through flushes the tile. */
    u32 at_a = n, at_b = n;
    if (s_at_prepass && frame_ub && !(dbg & GFX_AT_PREPASS_DBG_OFF)) {
        u32 a = 0;
        while (a < n && (u32)(skeys[a] >> OSK_SORT_PASS_SHIFT) < OSK_PASS_ALPHA_TEST) a++;
        u32 b = a;
        while (b < n && (u32)(skeys[b] >> OSK_SORT_PASS_SHIFT) == OSK_PASS_ALPHA_TEST) b++;
        if (b > a) { at_a = a; at_b = b; }
    }
    struct { u32 a, b, ph; } seg[4];
    u32 nseg = 0;
#define GFX_SEG(A, B, P) do { seg[nseg].a = (A); seg[nseg].b = (B); seg[nseg].ph = (P); nseg++; } while (0)
    if (at_a < at_b && s_at_prepass == 2) {
        GFX_SEG(at_a, at_b, 1); GFX_SEG(0, at_a, 0); GFX_SEG(at_a, at_b, 2); GFX_SEG(at_b, n, 0);
    } else if (at_a < at_b) {
        GFX_SEG(0, at_a, 0); GFX_SEG(at_a, at_b, 1); GFX_SEG(at_a, at_b, 2); GFX_SEG(at_b, n, 0);
    } else {
        GFX_SEG(0, n, 0);
    }
#undef GFX_SEG
    s_state_or = 0;
    const OskShadowDraw *shadow = frame_ub ? list->shadow : NULL;
    stencil_begin(shadow);

    for (u32 si = 0; si < nseg; si++) {
        const u32 at_phase = seg[si].ph;
        chunk_k = seg[si].a + 31u;
        u32 next_cut_i = ~0u;
        int next_cut = -1;
        OskRunSpan next_span[DRAW_SPANS_MAX];
        u32 apart_to = 0; /* items before it are not drawn instanced (inst_better_apart) */
        u32 veil_a = 0, veil_b = 0, veil_ph = 0; /* a see-through body: its pieces' depth (1), then again their colour (2). Pieces with holes: first what of them has none (3) */
        s32 veil_of = -1; /* that body, while what it wears is still to be drawn */
        for (u32 k = seg[si].a; (veil_ph & 1u) && k >= veil_b ? (k = veil_a, veil_ph = veil_ph == 3 ? 1 : 2, 1) : k < seg[si].b || veil_of >= 0; k++) {
            if (veil_of >= 0 && veil_ph == 2 && k >= veil_b) {
                if (frame_ub) draw_membranes(list, view, frame_ub, veil_of);
                veil_of = -1;
                if (k >= seg[si].b) break;
            }
            if (k >= chunk_k) {
                chunk_k = k + 32u;
                u64 now = gfx_time_us();
                u32 cu = (u32)(now - chunk_t0);
                u32 done = osk_gfx_completed_frame();
                if (cu > g_gfx_extra_building.max_chunk_us) g_gfx_extra_building.max_chunk_us = cu;
                if (cu > 1000u) {
                    g_gfx_extra_building.stall_us += cu;
                    g_gfx_extra_building.stall_chunks++;
                    if (done != chunk_done0) g_gfx_extra_building.stall_gpu_done++;
                }
                chunk_t0 = now;
                chunk_done0 = done;
            }
            const u32 ii = order[k];
            if (pf && k + 3 < n) { /* T-V3b: item, PrepItem, submesh record and cached block of the draw 3 ahead */
                const u32 ia = order[k + 3];
                __builtin_prefetch(&list->items[ia]);
                __builtin_prefetch((const u8 *)&list->items[ia] + 32);
                __builtin_prefetch(&s_pi[ia]);
                __builtin_prefetch((const u8 *)&s_pi[ia] + 32);
                const u8 *sd = (const u8 *)s_pi[ia].sub_of;
                if (sd) { __builtin_prefetch(sd); __builtin_prefetch(sd + 32); __builtin_prefetch(sd + 64); }
                if (s_pi[ia].blk_of) {
                    const u8 *b = (const u8 *)s_blk[s_pi[ia].blk_of - 1];
                    __builtin_prefetch(b); __builtin_prefetch(b + 32); __builtin_prefetch(b + 64); __builtin_prefetch(b + 96);
                    __builtin_prefetch(b + 128);
                }
            }
            const OskDrawItem *it = &list->items[ii];
            GfxMeshObj *m = s_pi[ii].mesh_of; /* pass A lookup */
            const GfxSubDraw *d = s_pi[ii].sub_of;
            stencil_body(it->snow == OSK_DRAW_BODY ? GFX_STENCIL_BODY : 0u);
            int at_split = 0; /* T-ALPHA: this draw is the EQUAL colour repeat of a phase-1 depth draw */
            if (at_phase == 1) { /* phase 1 decision of this position (default: drawn normally in phase 2, one item) */
                s_at_mode[k] = GFX_AT_FULL;
                s_at_run[k] = 1;
            } else if (at_phase == 2) { /* split draws of phase 1 at the same positions / instanced runs, the rest as usual */
                const u32 md = s_at_mode[k];
                if (md == GFX_AT_SPLIT_INST) {
                    const u32 r = s_at_run[k];
                    s_state_or = GFX_ST_DEPTH_EQUAL | GFX_ST_NO_ZWRITE;
                    if (inst_draw(list, order + k, r, s_at_cp[k], view, frame_ub, &s_at_buf[k])) g_gfx_extra_building.at_colour_draws++;
                    s_state_or = 0;
                    k += r - 1;
                    continue;
                }
                at_split = md == GFX_AT_SPLIT;
            }
            const int veiled = (s_pi[ii].fade & OSK_FADE_VEIL) != 0;
            const OskBodyLook *look = look_of(ii);
            const int holed = look && look->holes && !veiled && m && d;
            const int two = !veiled && m && d && at_phase != 1 && (holed || at_two_on(ii, d)); /* the same way, its holes first */
            GfxSubDraw holes_d;
            if ((veiled || two) && k >= veil_b) {
                veil_a = k, veil_ph = two && !holed ? 3 : 1;
                veil_of = veiled ? (s32)(skeys[k] & 0xFFFFFFu) : -1;
                for (veil_b = k + 1; veiled && veil_b < seg[si].b && (s_pi[order[veil_b]].fade & OSK_FADE_VEIL) && !((skeys[veil_b] ^ skeys[k]) & 0xFFFFFFu);) veil_b++;
                while (veil_ph == 3 && veil_b < seg[si].b && s_pi[order[veil_b]].sub_of && !(s_pi[order[veil_b]].fade & OSK_FADE_VEIL) && at_two_on(order[veil_b], s_pi[order[veil_b]].sub_of)) veil_b++;
            }
            if (!m || !d) continue;
            if (d->program < 0 || !d->index_count) continue;
            GfxProgram *p = gfx_program(d->program);
            if (p->abi) {
                int pl = s_pi[ii].pl;
                int prog = s_pi[ii].prog_of >= 0 ? (int)s_pi[ii].prog_of : item_prog(ii, d);
                if (s_pi[ii].actor_pl_culled && at_phase == 0) g_gfx_extra_building.actor_pl_culled++;
                if (g_gfx.fast_frag && at_phase == 0 && gfx_program(prog)->fast_f)
                    g_gfx_extra_building.fast_frag_draws++;
                if (s_pi[ii].nm && at_phase == 0) g_gfx_extra_building.nm_far_draws++;
                if (s_pi[ii].nospec && !s_pi[ii].nm && at_phase == 0) g_gfx_extra_building.spec_dropped_draws++;
                if (at_solid_on(ii, d)) g_gfx_extra_building.at_solid_draws++;
                /* Cut-out decals write no depth and come last of all that is solid (band 7): the sky goes before them, or it
                 * would draw over those with nothing behind (the bars of a skylight, roots and moss that hang free). */
                if (!sky_done && pc.at_bands && frame_ub && at_phase != 1 && (d->state & GFX_ST_NO_ZWRITE) && (u32)(skeys[k] >> 57) == ((u32)OSK_PASS_ALPHA_TEST << 3 | 7u)) {
                    stencil_body(0u);
                    draw_sky(view, frame_ub);
                    sky_done = 1;
                    stencil_body(it->snow == OSK_DRAW_BODY ? GFX_STENCIL_BODY : 0u);
                }
                if (s_stencil_on && (it->sort_key >> OSK_SORT_PASS_SHIFT) >= OSK_PASS_SKY) draw_shadows(shadow);
                /* decals: after every opaque / alpha-test / terrain draw, before sky, water and translucent (interiors too) */
                if (!decals_done && frame_ub && (it->sort_key >> OSK_SORT_PASS_SHIFT) >= OSK_PASS_SKY && at_phase != 1) { draw_shine(list, order, n, view, frame_ub), draw_lichen(list, order, n, view, frame_ub), draw_decals(view, frame_ub), draw_membranes(list, view, frame_ub, -1); decals_done = 1; }
                if (!sky_done && (it->sort_key >> OSK_SORT_PASS_SHIFT) >= OSK_PASS_SKY) { draw_sky(view, frame_ub); sky_done = 1; }
                if (s_pi[ii].cskin_job_of && at_phase == 0) { /* T-NEON: pre-skinned vertex stream + static uDraw[8] program */
                    u32 ji = s_pi[ii].cskin_job_of - 1u;
                    if (!frame_ub || !d->mat_ub) continue;
                    if (dbg && (gfx_program(prog)->dbg_skip & dbg)) { g_gfx_extra_building.dbg_skipped++; continue; }
                    int cprog = s_pi[ii].cskin_prog;
                    if (dbg) cprog = gfx_dbg_program(cprog);
                    /* T-NEON2 (Plan #6): merge adjacent identical-state CPU-skinned partitions of the same actor. */
                    if (g_gfx.inst_merge && !dbg && k + 1 < seg[si].b) {
                        enum { MRG_MAX = 16, MRG_IC_MAX = 16384 };
                        uintptr_t min_vb = (uintptr_t)s_cskin_jobs[ji].dst_vb;
                        u32 total_ic = d->index_count, sum_verts = d->vertex_count, r = 1;
                        while (k + r < seg[si].b && r < MRG_MAX) { /* never past this draw segment (T-ALPHA phases) */
                            u32 ij = order[k + r];
                            if (!s_pi[ij].cskin_job_of || s_pi[ij].cskin_prog != cprog) break;
                            const OskDrawItem *itj = &list->items[ij];
                            const GfxSubDraw *dj = s_pi[ij].sub_of;
                            u32 jj = s_pi[ij].cskin_job_of - 1u;
                            if (!dj || !same_ref_state_match(it, d, itj, dj)) break;
                            if (memcmp(s_cskin_blk[ji], s_cskin_blk[jj], OSK_D_COUNT * 16u) != 0) break;
                            if (total_ic + dj->index_count > MRG_IC_MAX) break;
                            uintptr_t vbj = (uintptr_t)s_cskin_jobs[jj].dst_vb;
                            if (vbj < min_vb) min_vb = vbj;
                            total_ic += dj->index_count;
                            sum_verts += dj->vertex_count;
                            r++;
                        }
                        if (r >= 2) {
                            u16 base_v[MRG_MAX];
                            int span_ok = 1;
                            for (u32 j = 0; j < r; j++) {
                                u32 ij = order[k + j];
                                u32 jj = s_pi[ij].cskin_job_of - 1u;
                                if (!osk_merge_span_ok(min_vb, (uintptr_t)s_cskin_jobs[jj].dst_vb,
                                                       s_pi[ij].sub_of->vertex_count, (u32)sizeof(OskVertStaticNm), &base_v[j])) {
                                    span_ok = 0;
                                    break;
                                }
                            }
                            u32 ib_bytes = total_ic * 2u;
                            u16 *mib = (span_ok && OSK_ALIGN_UP(g_gfx.ring_used, 16u) + ib_bytes + GFX_INST_RING_RESERVE <= g_gfx.ring_seg_size)
                                           ? (u16 *)gfx_frame_alloc(ib_bytes, 16)
                                           : NULL;
                            if (mib) {
                                u32 out_ic = 0;
                                for (u32 j = 0; j < r; j++) {
                                    const GfxSubDraw *dj = s_pi[order[k + j]].sub_of;
                                    osk_merge_rebase_u16(mib + out_ic, dj->ib, dj->index_count, base_v[j]);
                                    out_ic += dj->index_count;
                                }
                                GfxSubDraw csd = *d;
                                csd.vb = (const void *)min_vb;
                                csd.ib = mib;
                                csd.index_count = total_ic;
                                abi_draw(it, m, &csd, cprog, view, frame_ub, s_cskin_blk[ji]);
                                g_gfx_extra_building.cpu_skin_draws += r;
                                g_gfx_extra_building.cpu_skin_verts += sum_verts;
                                g_gfx_extra_building.skinned_draws++;
                                g_gfx_extra_building.merged_draws_saved += r - 1u;
                                if (it->pass == OSK_PASS_TRANSLUCENT) g_gfx_extra_building.translucent_draws++;
                                k += r - 1u;
                                continue;
                            }
                        }
                    }
                    GfxSubDraw csd = *d;
                    csd.vb = s_cskin_jobs[ji].dst_vb;
                    abi_draw(it, m, &csd, cprog, view, frame_ub, s_cskin_blk[ji]);
                    g_gfx_extra_building.cpu_skin_draws++;
                    g_gfx_extra_building.cpu_skin_verts += d->vertex_count;
                    g_gfx_extra_building.skinned_draws++;
                    if (it->pass == OSK_PASS_TRANSLUCENT) g_gfx_extra_building.translucent_draws++;
                    continue;
                }
                if (at_phase == 1) {
                    int dp, cp;
                    if (d->state & GFX_ST_NO_ZWRITE || holed || (dbg && (gfx_program(prog)->dbg_skip & dbg)) ||
                        !gfx_program_at_split(prog, &dp, &cp))
                        continue; /* GFX_AT_FULL: drawn as usual in phase 2 */
                    s_at_mode[k] = GFX_AT_SPLIT;
                    s_at_cp[k] = (s16)cp;
                    prog = dp;
                } else if (at_split) {
                    prog = s_at_cp[k];
                } else if (veiled) {
                    int dp, cp;
                    if (gfx_program_veil(prog, &dp, &cp)) {
                        prog = veil_ph == 1 ? dp : cp;
                        if (veil_ph == 2) at_split = 1;
                    } else if (veil_ph == 1) continue; /* no such twin: the pattern of holes */
                } else if (two && veil_ph != 3) {
                    const int dp = holed ? gfx_program_holes(prog) : gfx_program_at_depth(prog);
                    if (veil_ph == 2) at_split = dp >= 0;
                    else if (dp >= 0) {
                        prog = dp;
                        if (holed) holes_d = *d, holes_d.layer[0] = look->holes, d = &holes_d;
                    } else continue; /* no such twin: once, whole */
                }
                if (s_pi[ii].inst && k + 1 < n && !at_split) { /* T-M2: a run of >= 2 candidates -> one instanced draw */
                    u32 r = k < apart_to ? 1u : inst_run(list, skeys, order, k, n);
                    if (r >= 2 && inst_better_apart(list, order + k, r)) {
                        apart_to = k + r;
                        r = 1;
                    }
                    if (at_phase == 1 && s_at_mode[k] == GFX_AT_SPLIT) {
                        /* T-ALPHA: instanced in both phases or in neither (instanced and separate vertex programs need not
                         * give bit-identical positions); phase 2 reuses this run's instance blocks */
                        void *buf = NULL;
                        if (r >= 2 && gfx_program_inst(s_at_cp[k]) >= 0 && inst_draw(list, order + k, r, prog, view, frame_ub, &buf)) {
                            s_at_mode[k] = GFX_AT_SPLIT_INST;
                            s_at_run[k] = (u8)r;
                            s_at_buf[k] = buf;
                            g_gfx_extra_building.at_depth_draws++;
                            k += r - 1;
                            continue;
                        }
                    } else if (r >= 2 && inst_draw(list, order + k, r, prog, view, frame_ub, NULL)) {
                        k += r - 1;
                        continue;
                    }
                }
                /* T-NEON2 (Plan #6): merge adjacent identical-state submeshes of the same ref (static or GPU-skinned). */
                const int mrg_skin = is_skinned_item(it, m);
                /* cut at the edge of the view: drawn by itself */
                int cut;
                if (next_cut_i == ii) { /* looked at already, as the one that ended a merge */
                    cut = next_cut;
                    if (cut > 0) memcpy(s_draw_span, next_span, (u32)cut * sizeof next_span[0]);
                } else if (it->lod && it->lod_cell_mask) cut = -1; /* its cells first, below */
                else cut = cut_runs(it, m, d, s_pi[ii].lod, s_pi[ii].inside, s_draw_span);
                u32 fx_n = 0;
                const u16 *lit_ib[2] = {NULL, NULL};
                u32 lit_n[2] = {0, 0};
                const int lit = cut && s_pi[ii].plv == PLV_EFFECT_PX && s_pi[ii].lset && !it->lod_cell_mask && at_phase == 0 && !at_split && !dbg && frame_ub && d->mat_ub &&
                                fx_lit_split(it, m, view, s_pi[ii].lod, s_pi[ii].lkey, lit_ib, lit_n);
                if (lit) {
                    g_gfx_extra_building.fx_tris_skipped += (d->index_count - lit_n[0] - lit_n[1]) / 3u;
                    fx_lit_draw(it, m, d, ii, prog, view, frame_ub, lit_ib, lit_n);
                    continue;
                }
                const u16 *fx_ib = m->fx && cut < 0 ? fx_seen(it, m, view, s_pi[ii].lod, &fx_n) : NULL;
                if (fx_ib && fx_n + 48u > d->index_count) fx_ib = NULL; /* all of it, or nearly: as before */
                if (g_gfx.inst_merge && !fx_ib && at_phase == 0 && !at_split && !veiled && !two && !dbg && k + 1 < seg[si].b && frame_ub && d->mat_ub &&
                    !d->vb2 && (mrg_skin || !it->bones) && !it->lod_cell_mask && !it->particles && !s_pi[ii].cut_item && cut < 0) {
                    u32 stride = osk_vertex_stride(m->layout);
                    if (stride) {
                        enum { MRG_MAX = 16, MRG_IC_MAX = 16384 };
                        const u16 *ibs[MRG_MAX];
                        u32 ics[MRG_MAX];
                        uintptr_t min_vb = (uintptr_t)d->vb;
                        u32 total_ic = 0, r = 0;
                        while (k + r < seg[si].b && r < MRG_MAX) { /* never past this draw segment (T-ALPHA phases) */
                            u32 ij = order[k + r];
                            if (s_pi[ij].cskin_job_of || s_pi[ij].cut_item || s_pi[ij].scale != s_pi[ii].scale || s_pi[ij].pl != pl || s_pi[ij].lset != s_pi[ii].lset || s_pi[ij].plv != s_pi[ii].plv ||
                                s_pi[ij].fade != s_pi[ii].fade) break; /* sun_verts, snow, 1st-person range: same_ref_state_match */
                            const OskDrawItem *itj = &list->items[ij];
                            const GfxSubDraw *dj = s_pi[ij].sub_of;
                            if (!dj || dj->vb2 || itj->lod_cell_mask || itj->particles) break;
                            if (mrg_skin) {
                                if (itj->lod || itj->bones != it->bones || dj->bone_count != d->bone_count || dj->max_weights != d->max_weights) break;
                            } else if (itj->bones) {
                                break;
                            }
                            if (r > 0) {
                                /* same pass (sorted key): a faded opaque item re-keyed into alpha-test never joins */
                                if ((u32)(skeys[k + r] >> OSK_SORT_PASS_SHIFT) != (u32)(skeys[k] >> OSK_SORT_PASS_SHIFT)) break;
                                int progj = s_pi[ij].prog_of >= 0 ? (int)s_pi[ij].prog_of : item_prog(ij, dj);
                                if (!same_ref_state_match(it, d, itj, dj) || progj != prog) break;
                            }
                            const u16 *ibj = dj->ib;
                            u32 icj = dj->index_count;
                            u32 lj = s_pi[ij].lod;
                            if (!mrg_skin && (next_cut = cut_runs(itj, m, dj, lj, s_pi[ij].inside, next_span)) >= 0) {
                                next_cut_i = ij;
                                break;
                            }
                            if (lj) {
                                const OskMeshLodRange *rg = &(lodcpu ? m->lod_ranges : m->lod_ranges_gpu)[(lj - 1) * m->sub_count + itj->submesh];
                                if (!rg->index_count) break;
                                ibj = m->lod_ib + rg->index_first;
                                icj = rg->index_count;
                            }
                            if (total_ic + icj > MRG_IC_MAX) break;
                            ibs[r] = ibj;
                            ics[r] = icj;
                            if ((uintptr_t)dj->vb < min_vb) min_vb = (uintptr_t)dj->vb;
                            total_ic += icj;
                            r++;
                        }
                        if (r >= 2) {
                            u16 base_v[MRG_MAX];
                            int span_ok = 1, contig = 1;
                            u32 contig_r = 1, contig_ic = ics[0]; /* zero-copy prefix: same vertex base, abutting indices */
                            const uintptr_t vb0 = (uintptr_t)d->vb;
                            for (u32 j = 0; j < r; j++) {
                                const GfxSubDraw *dj = s_pi[order[k + j]].sub_of;
                                if (!osk_merge_span_ok(min_vb, (uintptr_t)dj->vb, dj->vertex_count, stride, &base_v[j])) {
                                    span_ok = 0;
                                    break;
                                }
                                if (base_v[j] != 0 || (j > 0 && ibs[j] != ibs[j - 1] + ics[j - 1])) contig = 0;
                                if (j > 0 && contig_r == j && (uintptr_t)dj->vb == vb0 && ibs[j] == ibs[j - 1] + ics[j - 1]) {
                                    contig_r++;
                                    contig_ic += ics[j];
                                }
                            }
                            /* Rebasing copies the indices out of uncached GPU memory every frame (~18 ns per index on the
                             * Vita's CDRAM bus): only worth it while that stays below the ~10 us a saved draw costs. */
                            const int rebase_ok = total_ic <= 512u * (r - 1u);
                            const u16 *draw_ib = NULL;
                            if (span_ok && !contig && !rebase_ok && contig_r >= 2u) {
                                /* the zero-copy prefix alone (the rest draws one by one) */
                                r = contig_r;
                                total_ic = contig_ic;
                                min_vb = vb0;
                                draw_ib = ibs[0];
                            } else if (span_ok) {
                                if (contig) {
                                    draw_ib = ibs[0];
                                } else if (rebase_ok) {
                                    u32 ib_bytes = total_ic * 2u;
                                    u16 *mib = (OSK_ALIGN_UP(g_gfx.ring_used, 16u) + ib_bytes + GFX_INST_RING_RESERVE <= g_gfx.ring_seg_size)
                                                   ? (u16 *)gfx_frame_alloc(ib_bytes, 16)
                                                   : NULL;
                                    if (mib) {
                                        u32 out_ic = 0;
                                        for (u32 j = 0; j < r; j++) {
                                            osk_merge_rebase_u16(mib + out_ic, ibs[j], ics[j], base_v[j]);
                                            out_ic += ics[j];
                                        }
                                        draw_ib = mib;
                                    }
                                }
                            }
                            if (draw_ib) {
                                GfxSubDraw md = *d;
                                md.vb = (const void *)min_vb;
                                md.ib = draw_ib;
                                md.index_count = total_ic;
                                if (s_pi[ii].plv) g_gfx_extra_building.plv_draws++;
                                else if (pl && d->program_pl >= 0 && gfx_sub_program(d, pl) == d->program_pl) g_gfx_extra_building.pl_draws++;
                                if (gfx_program(prog)->is_pl1) g_gfx_extra_building.pl1_draws++;
                                if (gfx_program(prog)->is_fol_nosoft) g_gfx_extra_building.foliage_nosoft_draws += r;
                                for (u32 j = 0; j < r; j++) {
                                    u32 ij = order[k + j], lj = s_pi[ij].lod;
                                    if (lj) {
                                        const GfxSubDraw *dj = s_pi[ij].sub_of;
                                        g_gfx_extra_building.mesh_lod_draws[lj - 1]++;
                                        g_gfx_extra_building.mesh_lod_tris_saved += (u32)(((s32)dj->index_count - (s32)ics[j]) / 3);
                                        if (list->items[ij].lod) {
                                            g_gfx_extra_building.lodblk_lod_draws++;
                                            g_gfx_extra_building.lodblk_tris_saved += (dj->index_count - ics[j]) / 3;
                                        }
                                    }
                                }
                                s_draw_pl_mask = pl;
                                s_draw_lset = s_pi[ii].lset;
                                s_draw_fade = s_pi[ii].fade;
                                s_draw_look = look;
                                const f32 *blk = s_pi[ii].blk_of ? s_blk[s_pi[ii].blk_of - 1] : NULL;
                                abi_draw(it, m, &md, prog, view, frame_ub, blk);
                                s_draw_fade = 255;
                                s_draw_look = NULL;
                                s_draw_pl_mask = 0;
                                s_draw_lset = 0;
                                g_gfx_extra_building.merged_draws_saved += r - 1u;
                                if (it->pass == OSK_PASS_TRANSLUCENT) g_gfx_extra_building.translucent_draws++;
                                k += r - 1u;
                                continue;
                            }
                        }
                    }
                }
                GfxSubDraw lod_d;
                u32 lod = s_pi[ii].lod;
                if (lod) { /* T-E6 [v1.5]: same vertices/material, the level's index range */
                    const OskMeshLodRange *rg = &(lodcpu ? m->lod_ranges : m->lod_ranges_gpu)[(lod - 1) * m->sub_count + it->submesh];
                    if (!rg->index_count) { g_gfx_extra_building.mesh_lod_tris_saved += d->index_count / 3; continue; }
                    lod_d = *d;
                    lod_d.ib = m->lod_ib + rg->index_first;
                    lod_d.index_count = rg->index_count;
                    g_gfx_extra_building.mesh_lod_draws[lod - 1]++;
                    g_gfx_extra_building.mesh_lod_tris_saved += (u32)(((s32)d->index_count - (s32)rg->index_count) / 3); /* < 0: merged pieces */
                    if (it->lod) { /* T-D1: distant LOD block at a per-mesh LOD level (meshes_lodblk.osk) */
                        g_gfx_extra_building.lodblk_lod_draws++;
                        g_gfx_extra_building.lodblk_tris_saved += (d->index_count - rg->index_count) / 3;
                    }
                    d = &lod_d;
                } else if (d->vb2 && s_pi[ii].nosh && !(dbg & OSK_GFX_DBG_TERRAIN_ROWMAJOR)) {
                    u32 lic = 0;
                    const u16 *lib = gfx_terrain_lod_indices(&lic);
                    if (lib && lic) {
                        lod_d = *d;
                        lod_d.ib = lib;
                        lod_d.index_count = lic;
                        d = &lod_d;
                    }
                }
                if (!frame_ub || !d->mat_ub) continue;
                if (!cut) {
                    g_gfx_extra_building.run_tris_skipped += d->index_count / 3;
                    continue;
                }
                GfxSubDraw part_d;
                if (two && !holed) { /* what of it has no holes is drawn by itself, once (the same answer in all three turns) */
                    const GfxCutoutPart *cp = cut < 0 ? gfx_cutout_part(it->mesh, it->submesh, lod, d) : NULL;
                    if (veil_ph == 3 ? !cp : cp && cp->solid == cp->count) continue;
                    if (cp) {
                        part_d = *d;
                        part_d.ib = cp->ib + (veil_ph == 3 ? 0 : cp->solid);
                        part_d.index_count = veil_ph == 3 ? cp->solid : cp->count - cp->solid;
                        d = &part_d;
                    }
                }
                s_draw_spans = cut > 0 ? (u32)cut : 0u;
                GfxSubDraw fx_d;
                if (fx_ib) {
                    g_gfx_extra_building.fx_tris_skipped += (d->index_count - fx_n) / 3u;
                    if (!fx_n) continue;
                    fx_d = *d;
                    fx_d.ib = fx_ib;
                    fx_d.index_count = fx_n;
                    d = &fx_d;
                }
                if (dbg) {
                    if (gfx_program(prog)->dbg_skip & dbg) { g_gfx_extra_building.dbg_skipped++; s_draw_spans = 0; continue; }
                    prog = gfx_dbg_program(prog);
                }
                if (s_pi[ii].plv) g_gfx_extra_building.plv_draws++;
                                else if (pl && d->program_pl >= 0 && gfx_sub_program(d, pl) == d->program_pl) g_gfx_extra_building.pl_draws++;
                if (gfx_program(prog)->is_pl1) g_gfx_extra_building.pl1_draws++;
                if (gfx_program(prog)->is_fol_nosoft) g_gfx_extra_building.foliage_nosoft_draws++;
                s_draw_pl_mask = pl;
                s_draw_lset = s_pi[ii].lset;
                s_draw_fade = s_pi[ii].fade;
                s_draw_look = look, s_draw_holes = holed && veil_ph == 1;
                if (at_phase == 1) g_gfx_extra_building.at_depth_draws++;
                else if (at_split) g_gfx_extra_building.at_colour_draws++;
                if (at_split) s_state_or = GFX_ST_DEPTH_EQUAL | GFX_ST_NO_ZWRITE;
                const f32 *blk = s_pi[ii].blk_of ? s_blk[s_pi[ii].blk_of - 1] : NULL;
                if (it->lod && it->lod_cell_mask && m->lod_cells) {
                    const OskMeshCellRange *cr = &m->lod_cells[lod * m->sub_count + it->submesh];
                    OskMeshLodRange runs[16];
                    u32 skipped;
                    u32 nr = osk_mesh_cell_runs(cr, it->lod_cell_mask, runs, &skipped);
                    g_gfx_extra_building.lod_range_tris_skipped += skipped;
                    /* Push partially covered L4 terrain LOD slightly back in depth so any cell-straddling L4 triangle
                     * loses the depth test cleanly to full-detail terrain (zero ground Z-fighting!). */
                    const int lod_bias = (nr > 0 && !(d->state & GFX_ST_DECAL));
                    if (lod_bias) s_state_or |= GFX_ST_LOD_BIAS; /* applied by set_state (abi_bind) after any other state */
                    OskRunSpan seen[DRAW_SPANS_MAX];
                    const int ns = cut_runs(it, m, s_pi[ii].sub_of, lod, s_pi[ii].inside, seen);
                    for (u32 r = 0; r < nr; r++) {
                        if (ns >= 0) { /* what of these cells lies in the view */
                            s_draw_spans = osk_mesh_runs_part(seen, (u32)ns, runs[r].index_first - cr->offsets[0], runs[r].index_count, s_draw_span);
                            if (!s_draw_spans) {
                                g_gfx_extra_building.run_tris_skipped += runs[r].index_count / 3u;
                                continue;
                            }
                        }
                        GfxSubDraw rd = *d;
                        rd.ib = m->lod_ib + runs[r].index_first;
                        rd.index_count = runs[r].index_count;
                        abi_draw(it, m, &rd, prog, view, frame_ub, blk);
                        g_gfx_extra_building.lod_range_draws++;
                    }
                    s_state_or &= (u16)~GFX_ST_LOD_BIAS;
                } else {
                    /* (whole blocks too: their cells at the edge of the real land lie under it, world.c land_inner) */
                    const int lod_bias = it->lod == 4 && m->lod_cells && !(d->state & GFX_ST_DECAL);
                    if (lod_bias) s_state_or |= GFX_ST_LOD_BIAS;
                    abi_draw(it, m, d, prog, view, frame_ub, blk);
                    if (lod_bias) s_state_or &= (u16)~GFX_ST_LOD_BIAS;
                }
                s_draw_spans = 0;
                s_draw_fade = 255;
                s_draw_look = NULL, s_draw_holes = 0;
                s_state_or = 0;
                s_draw_pl_mask = 0;
                s_draw_lset = 0;
                if (d->vb2) g_gfx_extra_building.terrain_draws++;
                if (it->pass == OSK_PASS_TRANSLUCENT) g_gfx_extra_building.translucent_draws++;
                if (d->shine && decals_done && !(veil_ph & 1u) && !look && !s_shine_off && !view->local_map && !view->world_map) shine_draw(list, ii, view, frame_ub);
                continue;
            }
            if (at_phase == 1) continue; /* T-ALPHA: non-ABI (bring-up) items draw in phase 2 */
            if (dbg && (p->dbg_skip & dbg)) { g_gfx_extra_building.dbg_skipped++; continue; }
            gfx_set_program(d->program);
            set_state(d->state);
            if (p->sampler_diffuse >= 0) set_texture(p->sampler_diffuse, gfx_texture_get(d->diffuse));
            if (p->sampler_normal >= 0) set_texture(p->sampler_normal, gfx_normal_texture_get(d->normal));

            /* MVP (+ dequantisation folded in when the program has no uPosScale), recomputed only when the
             * object or program family changes. */
            const f32 *W = it->world ? it->world : k_identity34;
            if (W != last_world || m != last_mesh || p->fold_dequant != last_fold) {
                float w2[12];
                memcpy(w2, W, sizeof w2);
                if (p->fold_dequant) {
                    for (int r = 0; r < 3; r++) {
                        const float *row = &W[r * 4];
                        w2[r * 4 + 0] = row[0] * m->pos_scale[0];
                        w2[r * 4 + 1] = row[1] * m->pos_scale[1];
                        w2[r * 4 + 2] = row[2] * m->pos_scale[2];
                        w2[r * 4 + 3] = row[3] + row[0] * m->pos_bias[0] + row[1] * m->pos_bias[1] + row[2] * m->pos_bias[2];
                    }
                }
                mul44_34(mvp, vp, w2);
                /* object-space sun direction: R^T * L (rotation part of W, renormalised) */
                float lx = W[0] * sun_dir[0] + W[4] * sun_dir[1] + W[8] * sun_dir[2];
                float ly = W[1] * sun_dir[0] + W[5] * sun_dir[1] + W[9] * sun_dir[2];
                float lz = W[2] * sun_dir[0] + W[6] * sun_dir[1] + W[10] * sun_dir[2];
                float len2 = lx * lx + ly * ly + lz * lz;
                float inv = len2 > 1e-12f ? 1.0f / sqrtf(len2) : 0.0f;
                sun_obj[0] = lx * inv; sun_obj[1] = ly * inv; sun_obj[2] = lz * inv; sun_obj[3] = 0;
                last_world = W;
                last_mesh = m;
                last_fold = p->fold_dequant;
            }

            if (p->has_vdefault) {
                void *vb;
                sceGxmReserveVertexDefaultUniformBuffer(ctx, &vb);
                gfx_uniform_write(vb, &p->vu[GFX_UV_MVP], mvp, 16);
                if (p->vu[GFX_UV_SUN_DIR_OBJ].param) gfx_uniform_write(vb, &p->vu[GFX_UV_SUN_DIR_OBJ], sun_obj, 4);
                if (p->vu[GFX_UV_SUN_COLOR].param) gfx_uniform_write(vb, &p->vu[GFX_UV_SUN_COLOR], sun_color, 4);
                if (p->vu[GFX_UV_AMBIENT].param) gfx_uniform_write(vb, &p->vu[GFX_UV_AMBIENT], ambient, 4);
                if (p->vu[GFX_UV_FOG_PARAMS].param) gfx_uniform_write(vb, &p->vu[GFX_UV_FOG_PARAMS], fog_params, 4);
                if (p->vu[GFX_UV_WORLD].param) {
                    float w16[16];
                    memcpy(w16, W, 12 * sizeof(float));
                    w16[12] = w16[13] = w16[14] = 0; w16[15] = 1;
                    gfx_uniform_write(vb, &p->vu[GFX_UV_WORLD], w16, p->vu[GFX_UV_WORLD].comps >= 16 ? 16 : 12);
                }
                if (p->vu[GFX_UV_POS_SCALE].param) {
                    float s4[4] = {m->pos_scale[0], m->pos_scale[1], m->pos_scale[2], 0};
                    float b4[4] = {m->pos_bias[0], m->pos_bias[1], m->pos_bias[2], 0};
                    gfx_uniform_write(vb, &p->vu[GFX_UV_POS_SCALE], s4, p->vu[GFX_UV_POS_SCALE].comps >= 4 ? 4 : 3);
                    gfx_uniform_write(vb, &p->vu[GFX_UV_POS_BIAS], b4, p->vu[GFX_UV_POS_BIAS].comps >= 4 ? 4 : 3);
                }
                if (p->vu[GFX_UV_SUN_DIR].param) gfx_uniform_write(vb, &p->vu[GFX_UV_SUN_DIR], sun_dir, 4);
                if (p->vu[GFX_UV_CAM_POS].param) gfx_uniform_write(vb, &p->vu[GFX_UV_CAM_POS], cam_pos, 4);
                if (p->vu[GFX_UV_UV_XFORM].param) gfx_uniform_write(vb, &p->vu[GFX_UV_UV_XFORM], m->uv_xform, 4);
                if (p->vu[GFX_UV_EXTRA].param) {
                    /* bench: per-draw payload of comps floats (tiny values so geometry is unaffected) */
                    float extra[64];
                    u32 c = p->vu[GFX_UV_EXTRA].comps > 64 ? 64 : p->vu[GFX_UV_EXTRA].comps;
                    for (u32 i = 0; i < c; i++) extra[i] = (float)(k & 7) * 1e-7f;
                    gfx_uniform_write(vb, &p->vu[GFX_UV_EXTRA], extra, c);
                }
            }
            if (p->has_fdefault && (s_frag_dirty || d->alpha_ref != s_cur_alpha_ref)) {
                void *fb;
                sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fb);
                gfx_uniform_write(fb, &p->fu[GFX_UF_FOG_COLOR], fog_color, 4);
                if (p->fu[GFX_UF_ALPHA_REF].param) gfx_uniform_write(fb, &p->fu[GFX_UF_ALPHA_REF], &d->alpha_ref, 1);
                s_frag_dirty = 0;
                s_cur_alpha_ref = d->alpha_ref;
            }

            set_vb(0, d->vb);
            sceGxmDraw(ctx, GFX_TRIS, SCE_GXM_INDEX_FORMAT_U16, d->ib, d->index_count);
            st->draw_calls++;
            st->triangles += d->index_count / 3;
        }
    }
    gfx_cutout_work();
    draw_shadows(shadow);
    if (!decals_done && frame_ub) draw_shine(list, order, n, view, frame_ub), draw_lichen(list, order, n, view, frame_ub), draw_decals(view, frame_ub), draw_membranes(list, view, frame_ub, -1);
    if (!sky_done && frame_ub) draw_sky(view, frame_ub);
    if (frame_ub) draw_weather(view, frame_ub);
    fp_viewport_reset();
    s_fp_lo = s_fp_hi = NULL;
    if (fp_mine) s_fp_items = NULL; /* consumed (a local map picture's submit leaves the game's range alone) */
    g_gfx_extra_building.draw_us += (u32)(gfx_time_us() - t_draw);
    st->visible_objects += n_all;
    const u32 took = (u32)(gfx_time_us() - t0);
    st->cpu_submit_ms += (float)took / 1000.0f;
    if (!localmap) { /* of the 16.7 ms a frame has: off after three such frames running, and tried again every two seconds. Only
                      * while the GPU had nothing left to do: where it is the late one, all of the large meshes would make it later
                      * still (up to 100,000 triangles more for a second after every cell border, in 1.3.0) */
        static u8 slow, off;
        const int gpu_late = g_gfx_extra_building.gpu_busy_at_submit != 0;
        slow = took > 12500u && !gpu_late ? (u8)(slow < 3u ? slow + 1u : 3u) : 0u;
        if (!s_cut_off) s_cut_off = slow == 3u, off = 0;
        else if (took < 10500u || gpu_late || ++off >= 120u) s_cut_off = slow = 0;
    }
    if (lbox_pending) osk_jobs_par_end_r(1);
}

void osk_gfx_submit_over(const OskFrameView *view, OskDrawList *list) {
    if (!list || !list->count) return;
    osk_gfx_set_first_person(list, 0, list->count);
    g_gfx.in_over = g_gfx.in_localmap = 1;
    osk_gfx_submit(view, list);
    g_gfx.in_over = g_gfx.in_localmap = 0;
}

/* The particles that are seen through everything, into the scene that is open (gfx_post.c gfx_glow_render). */
void gfx_through_items(const OskFrameView *view, const OskDrawList *list) {
    static OskShFrame cpu;
    OskShFrame *ub = (OskShFrame *)gfx_frame_alloc(sizeof(OskShFrame), 16);
    if (!ub) return;
    build_frame_block(&cpu, view);
    memcpy(ub, &cpu, sizeof cpu);
    s_frame_bound = 0;
    s_bound_vframe = s_bound_fframe = NULL;
    s_draw_pl_mask = 0, s_draw_lset = 0, s_draw_look = NULL;
    s_fp_lo = s_fp_hi = NULL;
    defaults_forget();
    memset(s_tint_ub, 0, sizeof s_tint_ub);
    for (u32 i = list->through_first; i < list->through_first + list->through_count && i < list->count; i++) {
        const OskDrawItem *it = &list->items[i];
        const GfxMeshObj *m = gfx_mesh_fast(it->mesh);
        if (!m || it->submesh >= m->sub_count || m->subs[it->submesh].program < 0) continue;
        abi_draw(it, m, &m->subs[it->submesh], gfx_sub_program(&m->subs[it->submesh], 0), view, ub, NULL);
    }
}
