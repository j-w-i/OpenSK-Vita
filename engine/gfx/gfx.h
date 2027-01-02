/* engine/gfx public API (owner: Agent A). Vita only; main-thread only.
 *
 * Frame protocol (one display scene per frame, no sceGxmFinish in the loop):
 *   osk_gfx_begin_frame();                      // retires finished frames, begins the display scene
 *   osk_gfx_submit(&view, &list);               // sorts + draws (may be called more than once)
 *   osk_gfx_debug_text(8, 8, 0xffffffff, ...);  // queued; drawn on top in end_frame
 *   osk_gfx_end_frame();                        // ends the scene, queues the flip
 *
 * Clip space convention (decision D-007): D3D-style clip coordinates, z_clip in [0, w] (NDC z in
 * [0, 1], 0 = near), y up, x right. The app's camera must be built with depth_zero_to_one = 1. The
 * viewport maps NDC z 1:1 to depth (scale 1, offset 0; depth cleared to 1.0, test LESS_EQUAL) and
 * flips y for window space. Front faces are counter-clockwise in NDC (converted meshes and terrain
 * wind CCW around outward normals); the y flip is accounted for in the cull mode (verified in
 * Vita3K: back faces of cubes and the underside of single-sided terrain are culled). Matrices are
 * row-major acting on column vectors (see common/draw.h). Agent E's shader programs additionally
 * use camera-relative world space: gfx uploads view_proj * translate(cam_pos) per frame and
 * world - cam_pos per draw, so OskFrameView.cam_pos must be the eye position used for view.
 */
#ifndef OSK_GFX_H
#define OSK_GFX_H

#include <math.h>
#include "gfx/gfx_governor.h"
#include "common/draw.h"

#include <osk/landscape.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OSK_GFX_F_GPU_SYNC_TIMING = 1u << 0, /* wait for each frame's GPU completion to measure gpu_frame_ms
                                            (serialises CPU/GPU: benchmarks/diagnostics only) */
    OSK_GFX_F_NO_CLEAR = 1u << 1,        /* skip the colour clear (sky covers the screen) */
    OSK_GFX_F_FRONT_CW = 1u << 2,        /* front faces are clockwise in NDC (default: counter-clockwise) */
    OSK_GFX_F_BRINGUP_SHADERS = 1u << 3, /* ignore Agent E's material programs; draw everything with the
                                            bring-up shaders (debug / A-B comparisons) */
    OSK_GFX_F_WORLD_ORDER = 1u << 4      /* use the producer's sort keys verbatim (default: opaque, terrain and
                                            alpha-test passes are re-keyed by program/texture/mesh, see submit) */
};

typedef struct OskGfxConfig {
    u32 cdram_bytes;       /* CDRAM pool for display buffers + static meshes/textures (0 = default: 80 MB, falling back
                              to 72 / 64 MB if the allocation fails; 80 MiB of CDRAM was verified allocatable on
                              hardware next to a 16 MiB parameter buffer, HARDWARE_CONSTRAINTS.md). Diagnostics file
                              ux0:data/opensk/gfx_cdram_mb overrides the default. */
    u32 main_gpu_bytes;    /* uncached main-memory GPU pool: overflow + depth + rings (0 = default 32 MB;
                              * more is tried once and shows in osk_gfx_spare_mb) */
    u32 frame_ring_bytes;  /* per-frame dynamic data, per frame in flight (0 = default 256 KB) */
    u32 vblank_interval;   /* display callback waits this many vblanks per flip: 1 = 60 Hz cap, 2 = 30 Hz,
                              0 = no wait (benchmarks; may tear on real HW) */
    u32 flags;             /* OSK_GFX_F_* */
    u32 clear_rgba;        /* clear colour, 0xAABBGGRR */
    void (*log_fn)(const char *msg); /* optional sink for gfx log lines (default: sceClibPrintf) */
    /* T-M3 quality profile (engine/app/quality.h). 0 = the built-in default for each field, so a zeroed config is the
     * renderer without a quality profile. The per-knob switch files (gfx_mesh_lod_px, gfx_nm_lod.txt, gfx_at_solid.txt,
     * gfx_at_order.txt, gfx_governor.txt) still override these. */
    u32 render_w, render_h;   /* 960x544 (0), 720x408 or 640x368: scene + UI rendered at this size, the display
                                 scaler upscales to the panel. UI / text coordinates stay in 960x544 units. */
    u32 pacing;               /* OSK_GFX_PACING_*: 0 = every flip waits vblank_interval vblanks */
    f32 mesh_lod_px;          /* per-mesh LOD threshold (0 = default 2.0 px) */
    f32 nm_lod_px;            /* normal-map program LOD radius (0 = off) */
    f32 lodblk_px;            /* distant land blocks: error on the screen (0 = OSK_LODBLK_PX) */
    u32 at_solid, at_order;   /* T-ALPHA run defaults + 1 (0 = engine default: at_solid 2, bands on; N = mode N - 1) */
    f32 gov_budget_ms;        /* frame-cost governor budget (0 = default 34 ms; < 0 = off) */
    f32 gov_base_ms;          /* governor model constant (0 = default 7.2 ms) */
    f32 gov_auto_ms;          /* closed loop on the display's timing up to this budget (0 = fixed) */
    f32 gov_max_px, gov_lod_max; /* governor radius ceiling / LOD multiplier ceiling (0 = defaults 6 px, x2) */
    u32 boot_cdram_bytes;     /* CDRAM that something else has until osk_gfx_boot_over (the film before the title): the
                                 second CDRAM pool, made of what is free after init, is made there instead */
} OskGfxConfig;

enum {
    OSK_GFX_PACING_VBLANK = 0, /* flips wait vblank_interval vblanks (2 = 30 fps, 1 = 60 fps) */
    OSK_GFX_PACING_40 = 1      /* T-M3: flips alternate 2 / 1 vblank waits = 3 vblanks per 2 frames = 40 fps on 60 Hz */
};

OskResult osk_gfx_init(const OskGfxConfig *cfg);
/* Game thread, before the first frame, when boot_cdram_bytes was given: puts the renderer's own black picture on the screen,
 * calls `give_back` for the other one's memory and makes the second CDRAM pool. */
void osk_gfx_boot_over(void (*give_back)(void));
void osk_gfx_shutdown(void);

/* Function table for the asset layer (engine/asset); see common/gpu_api.h. */
const OskGpuApi *osk_gfx_gpu_api(void);

void osk_gfx_begin_frame(void);
void osk_gfx_submit(const OskFrameView *view, OskDrawList *list);
/* A few things in front of the scene that was just submitted, under a view of their own: what a menu shows while the game goes on behind it. */
void osk_gfx_submit_over(const OskFrameView *view, OskDrawList *list);
void osk_gfx_debug_text(int x, int y, u32 rgba, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
void osk_gfx_end_frame(void);
/* What the system draws over the pictures itself (its dialogs): fn gets every finished one before it is shown, on the
 * thread that ends the frame. NULL: nobody. */
typedef struct OskGfxPicture {
    void *pixels; /* A8B8G8R8, linear */
    u32 width, height, stride; /* in pixels */
    void *sync;   /* SceGxmSyncObject: the picture is drawn when it says so */
} OskGfxPicture;
void osk_gfx_over_picture(void (*fn)(const OskGfxPicture *p));

/* T-RT render thread (gfx_rt.c). Start once after osk_gfx_init. Per frame, instead of begin / submit / UI / end:
 *   if (osk_gfx_rt_record()) { gfx setters, fade, text / rect / ui_quad calls; osk_gfx_rt_kick(view, list); }
 * osk_gfx_rt_sync waits until the kicked frame is submitted (cheap when idle); required before any other use of gfx. */
int osk_gfx_rt_start(u32 core_mask, int priority);
int osk_gfx_rt_on(void);
void osk_gfx_rt_sync(void);
int osk_gfx_rt_record(void);
void osk_gfx_rt_kick(const OskFrameView *view, const OskDrawList *list);
void osk_gfx_rt_over(const OskFrameView *view, const OskDrawList *list); /* before the kick: osk_gfx_submit_over. The things listed stay as they are
                                                                          * until the next osk_gfx_rt_sync */
void osk_gfx_rt_times(u32 *busy_us, u32 *wait_us); /* last kicked frame: render thread busy, game thread waited for it */

/* Stats of the last completed osk_gfx_end_frame(). */
const OskRenderStats *osk_gfx_stats(void);
/* Mean luminance before the colour grade of the newest finished picture of the world (gfx/gfx_luma.h; call it once a frame);
 * *shown = the pictures' own (0..1). < 0: not known. */
f32 osk_gfx_scene_luma(f32 *shown);
/* ... and the picture it was measured from, 32 x 18 points, top left first: the frame's number (0: none yet), its lumas as shown, 0..255. */
u32 osk_gfx_luma_points(u8 luma[32 * 18]);
/* Renderer counters OskRenderStats has no field for (last completed frame). */
typedef struct OskGfxExtraStats {
    u32 skipped_submeshes;   /* submeshes disabled at mesh creation (refraction/emitter/editor heuristic, total live+dead) */
    u32 sky_draws, skinned_draws, translucent_draws;
    u32 point_lights;        /* point lights bound this frame (0 = no-point-light program variants) */
    u32 ub_binds;            /* material uniform-buffer rebinds */
    u32 ub_reuses;           /* default uniform buffers neither reserved nor written again: the bound one was the draw's */
    /* E4 */
    u32 terrain_draws, terrain_tex_binds;  /* terrain quadrant draws and the texture binds they caused */
    u32 mat_blocks_unique;   /* live shared material blocks (128 B each) */
    u32 mat_block_refs;      /* submeshes referencing them (unique < refs = blocks deduplicated) */
    u32 sort_us, draw_us;    /* osk_gfx_submit split: key build + sort, draw loop (sceKernelGetProcessTimeWide,
                                1 us resolution; per-draw CPU cost = (sort_us + draw_us) / draw_calls on HARDWARE) */
    u32 step_us[8];          /* steps of sort_us: items, their order, governor, keys, what is kept, sorting, runs of one kind, waiting for the blocks */
    u32 prep_us;             /* T-V3b: the key-build passes of sort_us (LOD, governor, keys, per-ref blocks); the rest of
                                sort_us is the radix sort + terrain greedy order */
    u32 blk_builds;          /* T-V3b: per-draw vertex blocks built this frame (block cache: one per (world, mesh) run;
                                else one per block draw) */
    u32 inst_draws, inst_items; /* T-M2: sceGxmDrawInstanced calls this frame and the draw items they drew (included
                                   once per call in draw_calls: draw_calls = separate draws + inst_draws) */
    /* E5 */
    f32 scene_ms;            /* GPU timing sample frames: sceGxmBeginScene -> fragment done (GPU was idle at begin, so
                                this is the whole frame incl. vertex work overlapped with CPU submission); -1 elsewhere */
    u32 debug_flags;         /* OSK_GFX_DBG_* active this frame */
    u32 dbg_skipped_draws;   /* draws dropped by debug skip flags */
    /* T-P3 hitch attribution (always on; ~50 timer reads per frame) */
    u32 wait_begin_us;       /* osk_gfx_begin_frame: frame-ring fence wait + sceGxmBeginScene (+ the drain of a GPU
                                timing sample frame): CPU blocked on the GPU / display */
    u32 wait_end_us;         /* osk_gfx_end_frame: sceGxmEndScene + sceGxmDisplayQueueAddEntry (pending-flip limit),
                                excluding the GPU timing sample wait */
    u32 stall_us;            /* draw loop: time in 32-draw chunks that took > 1 ms (our per-draw code is ~3-4 us, so
                                such a chunk = a blocking sceGxm call: VDM / vertex ring full = GPU backpressure) */
    u32 stall_chunks;        /* chunks counted in stall_us */
    u32 stall_gpu_done;      /* stall chunks during which an earlier frame finished on the GPU (backpressure proof) */
    u32 max_chunk_us;        /* slowest 32-draw chunk */
    u32 gpu_busy_at_submit;  /* 1 = the previous frame was still on the GPU when the draw loop started */
    u32 programs_created;    /* cumulative: shader patcher program pairs created (lazy, on the game thread) */
    u32 program_us;          /* cumulative time in those creations */
    /* T-E6 */
    u32 mesh_lod_draws[2];   /* draws at per-mesh LOD level 1 / 2 (osk/mesh.h v1.5) */
    u32 mesh_lod_tris_saved; /* triangles not drawn thanks to per-mesh LODs */
    u32 pl_draws;            /* draws that used a point-light program variant: only draws whose bounding sphere meets a
                                frame point light's radius (the light terms are exactly 0 outside it) */
    /* T-D1 */
    u32 dbg_extra_draws;     /* draws added by OSK_GFX_DBG_DRAW_DUP / DRAW_SPLIT this frame (included in draw_calls) */
    u32 split_unique_verts;  /* DRAW_SPLIT, measured on the first frame after the flag turned on (persistent): distinct
                                vertices referenced per world draw, summed */
    u32 split_extra_verts;   /* ... vertices referenced by both halves of a split draw (shaded twice), summed */
    u32 lodblk_lod_draws;    /* distant LOD block draws (OskDrawItem.lod != 0) at a per-mesh LOD level */
    u32 lodblk_tris_saved;   /* triangles those LOD block draws saved */
    /* T-SPIKE */
    OskGovStats gov;         /* frame-cost governor (gfx/gfx_governor.h): threshold, LOD multiplier, culled/shrunk draws,
                                predicted cost of the whole list and of what was drawn */
    /* T-FXANIM */
    u32 matanim_evals;       /* animated material blocks evaluated this frame (one per drawn animated submesh) */
    u32 matanim_live;        /* animated submeshes of live meshes (material animation slots in use) */
    u32 at_depth_draws;      /* T-ALPHA: alpha-test depth pre-pass draws (instanced runs count once) */
    u32 at_colour_draws;     /* T-ALPHA: their EQUAL colour-pass repeats */
    u32 nm_far_draws;        /* T-ALPHA: normal-mapped draws given the per-vertex lit twin (normal-map program LOD) */
    u32 at_solid_draws;      /* T-ALPHA: alpha-tested draws drawn opaque (OSK_MAT_AT_SOLID, osk_gfx_set_at_solid) */
    u32 par_prep;            /* T-CPU60: submit prep path this frame: 0 serial, 1 job workers, 2 workers + serial check */
    u32 par_mismatch;        /* T-CPU60: cumulative frames where the check found parallel != serial (must stay 0) */
    u32 lod_range_draws, lod_range_tris_skipped; /* v1.9: actual ranges and covered triangles omitted */
    u32 run_draws, run_out_draws, run_tris_skipped; /* asset/mesh_runs.h: draw calls added / dropped, triangles outside the view */
    u32 lod_cut_draws;       /* T-LODHOLE: object LOD draws with the cell-cut program twin (OskDrawItem.lod_cut) */
    u32 particle_draws;      /* T-PARTICLES: instanced particle draws (one per emitter batch, OskDrawItem.particles) */
    u32 particles_drawn;     /* T-PARTICLES: particle instances drawn */
    u32 flips_missed;        /* cumulative: vblanks the panel showed an old frame because the next was not ready (display
                                callback; the truth about dropped frames, unlike the game loop's frame time) */
    s32 flip_late_us;        /* worst arrival of a finished frame after a vblank since the last submit; -1 none */
    f32 gov_budget_ms;       /* the governor budget in use (gov_auto moves it) */
    u32 particle_ring_fail;  /* T-PARTICLES: particle draws dropped because the frame ring was full */
    u32 sun_shade_draws;     /* T-CHARS3: actor draws with a shaded frame block (OskDrawItem.sun_shade) */
    u32 sun_vert_draws;      /* draws with each vertex's own share of the sun (OskDrawItem.sun_verts) */
    u32 sun_shade_blocks;    /* T-CHARS3: shaded frame-block copies made this frame (<= 15, 1 KiB each) */
    /* T-NEON */
    u32 cpu_skin_draws;      /* skinned draws executed on CPU (NEON) -> static uDraw[8] programs */
    u32 cpu_skin_verts;      /* vertices skinned on CPU this frame */
    u32 cpu_skin_us;         /* wall time (us) of the parallel NEON CPU skinning pass */
    u32 cpu_skin_fallback;   /* eligible draws that fell back to GPU skinning (ring or block cap) */
    u32 cpu_skin_ring_kb;    /* peak per-frame CPU-skinning ring usage (KiB) since init */
    u32 actor_pl_culled;     /* skinned actor draws spared _pl2/_pl4 variants by conservative sphere test */
    u32 fast_frag_draws;     /* draws using trimmed *_fast_f normal-map fragment twins */
    /* T-NEON2 */
    u32 plv_draws;           /* T-LIGHTSETS: point-lit per vertex at the unlit fragment cost (_plv, terrain_pl4) */
    u32 pl1_draws;           /* Plan #5: draws using _pl1 single-light specialised twins */
    u32 foliage_nosoft_draws;/* Plan #5: foliage draws using foliage_nosoft_v (wrap == 0, identical image) */
    u32 merged_draws_saved;  /* Plan #6: draw calls eliminated by same-ref identical-state submesh merging */
    u32 spec_dropped_draws;  /* Plan #7: specular static draws dropped to non-specular twin beyond spec_dist */
    /* T-LIGHTSETS (OskFrameView.light_sets): lights, distinct sets, frame-block copies, draws a light reaches before the
     * point-lit draw cap, and the cap's threshold (projected radius px, 0 = none) */
    u32 lset_lights, lset_sets, lset_blocks, lset_lit, lset_boxes; /* boxes: gfx_lightbox.h builds since start */
    f32 lset_px;
    u32 shadow_draws, shadow_tris, shadow_us; /* real-time directional shadow map pass */
    u32 fp_draws;        /* 1st-person depth-isolated draw runs (osk_gfx_set_first_person) */
    u32 decal_draws;     /* dynamic decal draws (osk_gfx_decal_add) */
    u32 precip_draws;    /* rain / snow batch draws (osk_gfx_set_weather) */
    u32 unseen;          /* cloud banks left out: something stands before them (gfx_unseen.h) */
    u32 clouds, clouds_us, clouds_new_us, clouds_cut; /* those drawn; what they took, of it: finding what of them is clear; those drawn without it */
    u32 membrane_draws;  /* effect shaders over bodies (OskDrawList.membranes) */
    u32 shine_draws;     /* metals that mirror their surroundings */
} OskGfxExtraStats;
const OskGfxExtraStats *osk_gfx_extra_stats(void);

/* Sky: the renderer draws a built-in dome (OskFrameView sky/sun/cloud fields) at the start of OSK_PASS_SKY.
 * Cloud layers are added when both textures are set (e.g. the current WTHR cloud textures, resolved by the
 * asset layer); 0, 0 disables them. Handles must stay alive while set. */
void osk_gfx_set_sky_textures(OskGpuTexture cloud0, OskGpuTexture cloud1);
/* T-SKY: Skyrim's cloud layers on the meshes/sky/clouds.nif shapes (osk/sky.h OSKY payload, copied to GPU memory).
 * Once a valid payload is set the planar fallback above is off and every frame draws the layers given to
 * osk_gfx_set_sky_clouds (one alpha-blended draw each, after the dome). Returns 0, or < 0 for an invalid payload /
 * out of memory (the fallback stays). NULL removes the geometry. */
int osk_gfx_set_sky_cloud_mesh(const void *payload, u32 size);
/* This frame's layers in draw order (copied; count is clamped to 32). Layers without a texture are skipped. */
void osk_gfx_set_sky_clouds(const OskSkyCloudDraw *layers, u32 count);
/* Stars and moons, additive, between the dome and the clouds. The star payload (osk/sky.h, stars.nif) as above: copied,
 * returns 0 or < 0, NULL removes it. Without it osk_gfx_set_sky_night draws nothing, moons included. */
int osk_gfx_set_sky_star_mesh(const void *payload, u32 size);
/* This frame's night sky (copied). */
void osk_gfx_set_sky_night(const OskSkyNightDraw *night);
/* C6: this frame's weather sky models (copied, at most OSK_SKY_STATIC_DRAWS): each submesh with its own effect program
 * and material animation, camera-centred, on the far plane (behind everything drawn before the sky pass), without
 * fog, after the stars and moons and before the clouds. count 0 = none. */
void osk_gfx_set_sky_statics(const OskSkyStaticDraw *draws, u32 count);

/* Weather the renderer animates by itself (gfx_weather.c): the wind sways the grass (Skyrim's grass wind, frame row
 * OSK_F_GRASS_WIND) and the weather's particles (its SPGD record) fall around the camera as in Skyrim, drawn after the
 * translucent pass; nothing indoors, on the maps or below what `roof` knows. Copied; call once per frame (from engine/env OskEnvState: wind_dir, wind_speed, precip).
 * Never called: a light breeze, no precipitation. */
typedef struct OskGfxWeather {
    f32 wind_dir[2];   /* unit xy the wind blows towards */
    f32 wind_speed;    /* 0..1 */
    f32 cover;         /* 0 .. 1: nothing falls at all (indoors) */
    /* The weather's SPGD (records:SPGD). spgd_type < 0 (or a zero-filled struct with precip 0): nothing falls. */
    f32 precip;        /* 0..1: how much of it falls (a weather coming or going) */
    s32 spgd_type;     /* OSK_SPGD_RAIN 0 / OSK_SPGD_SNOW 1, -1 none */
    f32 spgd_gravity;  /* fall speed, units / s (negative rises) */
    f32 spgd_size[2];  /* particle size x (width), y (streak length) */
    f32 spgd_box;      /* box around the camera */
    f32 spgd_density;  /* layers of 1000 particles in the box */
    OskGpuTexture spgd_texture; /* the record's picture (ICON, in skyfx.osk), resident; 0 = not yet: nothing is drawn */
    f32 spgd_subtex[2];   /* columns, rows of it (SPGD DATA @28, @32; 0 = 1); each particle shows one cell */
    f32 spgd_rotation[2]; /* rotation velocity (degrees / s), initial rotation range (degrees) */
    f32 spgd_swing;       /* how far a flake swings round its place (centre offset max - min, units) */
    const struct OskRoofMap *roof; /* what stands above each spot (env/roof_map.h), read while drawing; NULL = nothing does */
} OskGfxWeather;
void osk_gfx_set_weather(const OskGfxWeather *w);

/* 1st-person depth isolation: items [first, first + count) of `list` (the 1st-person arms, weapon, shield and hand
 * spells) are drawn with their depth compressed into [0, 0.1] of the depth range, so they never clip into the walls
 * and props in front of the camera (they still sort and occlude among themselves). For the next osk_gfx_submit of
 * that list only; count 0 = none. */
void osk_gfx_set_first_person(const OskDrawList *list, u32 first, u32 count);

/* Dynamic decals (gfx_decal.c): a pool of up to OSK_GFX_MAX_DECALS small quads laid on surfaces (blood splatters,
 * scorch marks, frost patches), drawn in a few alpha-blended draws after the solid passes with the lit
 * family's programs (sun with its shadows, ambient, the lamps near them), depth-biased onto the surface. The oldest decal is replaced when the pool is full. */
#define OSK_GFX_MAX_DECALS 100 /* Skyrim's own number (uMaxDecals) */
typedef struct OskGfxDecal {
    f32 pos[3];          /* world centre on the surface */
    f32 normal[3];       /* surface normal (unit) */
    f32 size[2];         /* half width and height, world units; 0 with an id: takes that one away */
    f32 angle;           /* rotation about the normal, radians */
    f32 color[4];        /* tint rgb, alpha */
    OskGpuTexture texture; /* 0 = a soft round splat (no texture) */
    OskGpuTexture relief, glow; /* 0 none: its normal map, and what of it shines by itself */
    f32 gloss;           /* the power of its specular light (the normal map's alpha says where), 0 none */
    OskGpuTexture was;   /* not 0: nothing new; those with this texture have `texture` from now on (it was read in full) */
    f32 life;            /* seconds until gone (fades out over the last quarter); <= 0 = until replaced */
    u32 id;              /* not 0: the only one of that id, and none of the others takes its place */
    u8 quarter;          /* 0 the whole texture, 1..4 one of its four pictures */
    u16 bare;            /* a bit for each of those points without a surface: it ends there */
    f32 lift[9];         /* how far the surface lies above the plane at 3 x 3 points: v = -1, 0, 1, in each u = -1, 0, 1 */
    const struct OskMarkVert *vert; /* not NULL: its own triangles in place of those (osk/placed_marks.h; they must outlive it) */
    const u16 *index;
    u16 verts, indices;
} OskGfxDecal;
static inline void osk_gfx_decal_frame(const f32 n[3], f32 angle, f32 u[3], f32 v[3]) { /* its axes on the surface (n: unit) */
    f32 ref[3] = {0.f, 0.f, 1.f};
    if (fabsf(n[2]) > 0.9f) ref[0] = 1.f, ref[2] = 0.f;
    f32 a[3] = {ref[1] * n[2] - ref[2] * n[1], ref[2] * n[0] - ref[0] * n[2], ref[0] * n[1] - ref[1] * n[0]};
    const f32 l = 1.f / sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), c = cosf(angle), s = sinf(angle);
    for (int k = 0; k < 3; k++) a[k] *= l;
    const f32 b[3] = {n[1] * a[2] - n[2] * a[1], n[2] * a[0] - n[0] * a[2], n[0] * a[1] - n[1] * a[0]};
    for (int k = 0; k < 3; k++) u[k] = a[k] * c + b[k] * s, v[k] = b[k] * c - a[k] * s;
}
/* Adds a decal (copied); returns its slot + 1, or 0 when it cannot be placed (degenerate normal / size). */
u32 osk_gfx_decal_add(const OskGfxDecal *d);
void osk_gfx_decal_clear(void); /* e.g. on a cell or worldspace change */
u32 osk_gfx_decal_count(void);
/* Advances decal lifetimes by dt seconds (osk_gfx_submit calls it with the view's clock). */
void osk_gfx_decal_update(f32 dt);

/* Water types (W2, contract v1.4 OSKQ): water materials (cell planes from engine/world and converted .btr water
 * shapes) take shallow/deep/reflection colours, fresnel, opacity, normal scroll and sun specular from this table
 * (osk_world_water_table()). Copied; cheap to call every frame (pointer compare). NULL = built-in defaults. */
void osk_gfx_set_water_types(const OskWaterHeader *table);

/* Real-time directional shadow map + dynamic Skyrim-style macro sun-visibility map. */
#define OSK_SH_WANT_MOVERS 1
#define OSK_SH_WANT_STATIC 2
void osk_gfx_set_sunmap(const u8 *pixels, u32 w, u32 h, f32 ox, f32 oy, f32 span, f32 strength, u32 gen);
void osk_gfx_shadow_prepare(const OskFrameView *view, const OskDrawList *list);
int osk_gfx_shadow_wants_casters(void); /* bitmask: OSK_SH_WANT_MOVERS | OSK_SH_WANT_STATIC */
void osk_gfx_set_shadow_quality(u32 quality);
/* The settings menu's switch. live = the shadows of what moves are drawn anew in every frame (quality 4), for modes of 30 fps; in every
 * second one while the governor has to leave things out.
 * ux0:data/opensk/shadow_quality.txt (0..4) wins over it. */
void osk_gfx_set_shadows(int on, int live);

/* The settings' brightness: everything shown ^ gamma (gfx/gfx_gamma.h); 1 = as it is, and free. Else the frame's last triangle does it. */
void osk_gfx_set_gamma(f32 gamma);

/* Full-screen black overlay (0 = off .. 1 = fully black), drawn at osk_gfx_end_frame over the scene and
 * under the debug text. Persistent until changed (door / loading transitions: pass OskAppFrame.fade). */
void osk_gfx_fade(f32 alpha);
void osk_gfx_black(void); /* now, over what was drawn so far; later draws go on top */
/* Full-screen colour overlay (rgba, alpha blended: c = lerp(c, rgb, a)) drawn just before the black fade: the
 * imagespace fade colour (IMAD). Persistent until changed; NULL or alpha 0 = off. */
void osk_gfx_overlay(const f32 rgba[4]);
/* Radial blur, blur and double vision over the world, under the fades and the HUD. Persistent until changed; NULL = none. */
void osk_gfx_post(const OskPostFx *fx);
void osk_gfx_blood(const OskScreenBlood *b); /* copied; persistent until changed; NULL or n 0 = none */

/* Sampled GPU frame timing for benchmark routes on hardware (E4): every `period` frames (0 = off) the renderer
 * drains the previous frame before building the sample frame and waits for that frame after its scene ends, so
 * OskRenderStats.gpu_frame_ms (route CSV gpu_us) is set on sample frames only (-1 / 0 elsewhere) and measures
 * sceGxmEndScene -> fragment completion of that frame alone (a lower bound if GXM kicked vertex work mid-scene).
 * Only the sample frames are perturbed (CPU waits); other frames keep the normal pipelining. Also enabled at init
 * by ux0:data/opensk/gfx_gpu_timing (contents = period, empty = 30). OSK_GFX_F_GPU_SYNC_TIMING still times every
 * frame. */
void osk_gfx_set_gpu_timing(u32 period);
/* What is wrong with how a mesh's parts draw (a program that ignores bones, a map read that is not bound ...), in words;
 * the number of faults. And the same for the programs that stand in for others: to the log (gfx_audit.inc.h). */
int osk_gfx_mesh_check(OskGpuMesh mesh, char *buf, u32 cap);
void osk_gfx_program_check(void);
void osk_gfx_set_shine(int on); /* what metals mirror (osk_material_shines), on from the start; 0 to measure what it costs */
/* Filled screen-space rectangle (pixels, 960x544, colour 0xAABBGGRR, alpha blended), queued with the debug text and
 * drawn in call order with it at osk_gfx_end_frame (G1: HUD bars / compass / crosshair). Reuses the text program and the
 * font atlas' solid cell: no new program, no extra draw call. */
void osk_gfx_rect(int x, int y, int w, int h, u32 rgba);
/* T-HUD UI images: copies `pixels` (w*h RGBA8 straight alpha, R in byte 0; or w*h A8 coverage drawn as white*a when
 * a8) into CDRAM once (init time) and returns an image id > 0, or -1 (at most 23 images). osk_gfx_ui_quad queues a
 * textured screen-space quad (pixels, 960x544; uv 0..1 of the image) modulated by rgba (0xAABBGGRR), drawn with the
 * debug text / rects in call order at osk_gfx_end_frame (same program; one draw per run of equal images). */
int osk_gfx_ui_image(const void *pixels, u32 w, u32 h, int a8, int bilinear);
void osk_gfx_ui_quad(int image, float x, float y, float w, float h, float u0, float v0, float u1, float v1, u32 rgba);
/* Menu backdrop. arm(1) before the last frame of the world: that one keeps its depth. grab copies the last presented frame
 * (outside a scene; waits for the GPU, CPU work once a menu; z_near, z_far of its view): 0, -1 = none. draw fills the screen
 * with it (right after osk_gfx_begin_frame, instead of the world), sharp or as 'ISMTween' has the world behind a menu. */
void osk_gfx_backdrop_arm(int on);
int osk_gfx_backdrop_grab(f32 z_near, f32 z_far);
void osk_gfx_backdrop_draw(int soft);
/* A small picture of the world for a save, RGB565 from the top left. want: of the next frame, before what lies over it (fades,
 * HUD). The other returns the newest, *age = frames since; NULL = none yet, or the one asked for is still being drawn. */
#define OSK_SAVE_PICTURE_W 256
#define OSK_SAVE_PICTURE_H 144
void osk_gfx_save_picture_want(void);
const u16 *osk_gfx_save_picture(u32 *age);
/* The local map: the next frame first draws `list` seen through `view` into a picture; returns its UI image (0 = no
 * memory). It shows grey with outlines, where `fog` (OSK_LOCAL_MAP_FOG_W x H) lets it. _under: the same for a plain picture. */
int osk_gfx_local_map(const OskFrameView *view, OskDrawList *list, const u8 *fog);
int osk_gfx_local_map_under(const OskFrameView *view, OskDrawList *list);
void osk_gfx_local_map_close(void);
/* A BC3 image, w x h powers of two, GXM-swizzled. Copied once into the main pool (CDRAM if main is full), bilinear,
 * clamped. Returns an id for osk_gfx_ui_quad, or -1 (no slot / memory). */
int osk_gfx_ui_image_bc3(const void *blocks, u32 w, u32 h);
int osk_gfx_ui_image_bc4(const void *blocks, u32 w, u32 h); /* the same with BC4 blocks: white * coverage */
void osk_gfx_ui_image_free(int image); /* once the GPU is done with it; the id may be handed out again */
/* A quad with any corners (top-left, top-right, bottom-right, bottom-left): image * rgba + add (0x00BBGGRR). Image 0 =
 * plain colour. */
void osk_gfx_ui_poly(int image, const float x[4], const float y[4], float u0, float v0, float u1, float v1, u32 rgba,
                     u32 add);

/* ---- GPU attribution variants (E5, docs/perf/E5_GPU_MATRIX.md) ----
 * Debug flags that change what the renderer draws so per-feature GPU cost can be measured on hardware without a
 * second renderer. All off (0) in normal play; the cost when off is one AND per draw. Set with osk_gfx_set_debug();
 * applied from the next osk_gfx_begin_frame. Skip flags drop draws by renderer category (program family), the
 * program flags swap fragment (and for NO_NORMALMAP vertex) programs for cheaper twins with the same blend state,
 * the rest change sampling / viewport / depth surface state. */
enum {
    OSK_GFX_DBG_SKIP_ALL = 1u << 0,        /* no world/sky draws: clear + overlay only (scene + display floor) */
    OSK_GFX_DBG_SKIP_TERRAIN = 1u << 1,    /* terrain quadrants (splat) */
    OSK_GFX_DBG_SKIP_STATIC = 1u << 2,     /* full-detail meshes: lit / litnm / litnm_spec / foliage programs (includes
                                              rigid actor attachments, trees and alpha-tested statics) */
    OSK_GFX_DBG_SKIP_ACTORS = 1u << 3,     /* skinned meshes (NPC bodies, heads, armour) */
    OSK_GFX_DBG_SKIP_LOD = 1u << 4,        /* object LOD (lod_v / lodmsn programs) */
    OSK_GFX_DBG_SKIP_TREELOD = 1u << 5,    /* W2 tree LOD billboard blocks */
    OSK_GFX_DBG_SKIP_GRASS = 1u << 6,      /* W2 grass chunks */
    OSK_GFX_DBG_SKIP_WATER = 1u << 7,      /* water planes and converted water shapes */
    OSK_GFX_DBG_SKIP_SKY = 1u << 8,        /* built-in sky dome + cloud layers */
    OSK_GFX_DBG_SKIP_BLENDED = 1u << 9,    /* every alpha-blended draw except water and sky (effects, translucent) */
    OSK_GFX_DBG_SKIP_DISCARD = 1u << 10,   /* every alpha-tested (discard) draw */
    OSK_GFX_DBG_FLAT_FRAG = 1u << 11,      /* every E-ABI fragment program -> constant colour (vertex-only proxy) */
    OSK_GFX_DBG_NO_DISCARD = 1u << 12,     /* alpha-test fragment programs -> their opaque twin (same inputs) */
    OSK_GFX_DBG_UNLIT_FRAG = 1u << 13,     /* lit families + terrain -> one diffuse sample, no light/fog/grade (discard
                                              kept where the original discards) */
    OSK_GFX_DBG_NO_NORMALMAP = 1u << 14,   /* litnm / litnm_spec / litnm_skin pairs -> per-vertex lit pairs */
    OSK_GFX_DBG_NO_SPECULAR = 1u << 15,    /* litnm_spec -> litnm */
    OSK_GFX_DBG_TERRAIN_1LAYER = 1u << 16, /* terrain: base layer only (lit + fog), 1 texture unit instead of 5 */
    OSK_GFX_DBG_QUARTER_VIEWPORT = 1u << 17, /* viewport 480x272: same vertex work, 1/4 of the covered pixels */
    OSK_GFX_DBG_TEX_TINY = 1u << 18,       /* every unit bound to the 8x8 white texture (no fetch bandwidth; alpha-tested
                                              cards become solid) */
    OSK_GFX_DBG_TEX_LOD_BIAS = 1u << 19,   /* streamed textures sampled with the maximum LOD bias (coarse mips) */
    OSK_GFX_DBG_DEPTH_FORCE_STORE = 1u << 20, /* depth buffer stored to memory at scene end (cost of a depth store;
                                                positive control for the partial-render probe) */
    OSK_GFX_DBG_NO_POINT_LIGHTS = 1u << 21, /* T-P3: frame point lights dropped: _pl program twins -> base programs, light
                                               slots zeroed (interior torch/fire cost) */
    /* T-E6 A/B flags: restore the pre-E6 behaviour (normal play = off = the cheaper E6 path) */
    OSK_GFX_DBG_PL_FRAMEWIDE = 1u << 22,     /* every draw with a point-light variant uses it whenever the frame has a
                                                point light (pre-E6), instead of only draws a light sphere reaches */
    OSK_GFX_DBG_TERRAIN_ROWMAJOR = 1u << 23, /* terrain quadrants use the row-major index order (pre-E6; post-transform
                                                cache ACMR 1.06) instead of the 4-quad column bands (0.66) */
    OSK_GFX_DBG_MESH_LOD_OFF = 1u << 24,     /* per-mesh LODs (osk/mesh.h v1.5) off: every mesh at full detail (pre-E6) */
    /* T-V3 A/B: the 7 static vertex programs on the per-draw block (lit_v, lod_v, foliage_v, litnm_v, litnm_spec_v,
     * terrain_v, lodmsn_v) -> their pre-T-V3 uModel twins (*_legacy_v, same varyings). Also forced for a whole run by
     * ux0:data/opensk/gfx_vs_legacy (any content), which ORs it into every frame's flags (osk_gfx_set_debug cannot
     * clear it). */
    OSK_GFX_DBG_VS_LEGACY = 1u << 25,
    /* T-D1 per-draw GPU cost (gpu_matrix variants draw_dup / draw_split / draw_cpu_pad; never set in normal play):
     *   DRAW_DUP     every world draw is followed by one extra draw with the same state, its own per-draw vertex
     *                block (reserved + rebuilt like a real draw) and one degenerate triangle (indices 0,0,0: no
     *                coverage). (draw_dup - baseline) / extra draws = fixed per-draw cost (vertex/tiling side).
     *   DRAW_SPLIT   every world draw of >= 2 triangles is drawn as two draws over its two index halves, each with its
     *                own vertex block: same triangles and pixels, one more draw (fixed + per-tile state cost). Vertices
     *                shared by both halves are shaded twice; OskGfxExtraStats.split_* counts them.
     *   DRAW_CPU_PAD control: the extra vertex-block build of DRAW_DUP into CPU scratch, no extra draw. If GPU time
     *                moves here, part of the GPU work overlaps CPU submission and dup/split must be read against it. */
    OSK_GFX_DBG_DRAW_DUP = 1u << 26,
    OSK_GFX_DBG_DRAW_SPLIT = 1u << 27,
    OSK_GFX_DBG_DRAW_CPU_PAD = 1u << 28,
    /* T-D1 A/B: distant LOD blocks (OskDrawItem.lod != 0) at full detail even when their mesh has v1.5 LOD levels
     * (meshes_lodblk.osk); also forced for a whole run by ux0:data/opensk/gfx_lodblk_off (any content) */
    OSK_GFX_DBG_LODBLK_LOD_OFF = 1u << 29,
    /* T-SPIKE: frame-cost governor on for this frame even when osk_gfx_set_governor(0) turned it off (gpu_matrix variant
     * "governor": the matrix measures the full scene by default) */
    OSK_GFX_DBG_GOVERNOR = 1u << 30,
    /* T-V3b A/B: the T-V3 submit CPU path for this frame (T-V3 NEON block builder at draw time, no per-ref block cache,
     * no prefetch hints, per-mesh LOD ranges read from the CDRAM payload); gpu_matrix variant v3b_off. The parts can
     * also be chosen for a whole run with ux0:data/opensk/gfx_v3b.txt (bit mask, see INTERFACES "T-V3b"). */
    OSK_GFX_DBG_V3B_OFF = 1u << 31
};
void osk_gfx_set_debug(u32 flags);
/* T-E6: per-mesh LOD threshold (osk/mesh.h v1.5). A mesh draws LOD level l when that level's object-space error,
 * projected at the draw's distance, is below `px` pixels (hysteresis 25%, gfx/gfx_meshlod.h). Default 2.0 (HARDWARE
 * A/B 2026-12-08: -1.0 ms bridge/overlook vs 1.0, PSNR 42.8-52.8 dB; 3.0 rejected: 37.2 dB at the bridge);
 * ux0:data/opensk/gfx_mesh_lod_px holds tenths of a pixel (e.g. 5 = 0.5 px); 0 = full detail only. */
void osk_gfx_set_mesh_lod(f32 px);
/* issue #4: the material animations of `mesh` run at `seconds` (its own clock; < 0: the world clock again). For effect
 * models the game starts (dragon breath): their AutoPlay fade in / hold / fade out from the moment they start. */
void osk_gfx_mesh_anim_time(OskGpuMesh mesh, f32 seconds);
/* The same for one whose tracks belong to states (osk/castart.h): which one, and how long it has been in it. */
void osk_gfx_mesh_anim_state(OskGpuMesh mesh, u32 state, f32 seconds);
/* T-ACTORLOD: the same for skinned meshes whose levels come from actorlod.osk (osk/actorlod.h); no hysteresis. 0 (default)
 * = full detail. Independent of the static threshold and of the governor's LOD multiplier (up to x5 in m3: too coarse for
 * people near the camera); MESH_LOD_OFF turns both off. */
void osk_gfx_set_actor_lod(f32 px);
/* T-NEON2 (Plan #4, lodblk_opt.txt / OSK_LODBLK_OPT): separate per-mesh LOD threshold (px) for distant LOD blocks
 * (OskDrawItem.lod != 0; 0 = use mesh_lod_px, default OFF). */
void osk_gfx_set_lodblk_lod(f32 px);
/* T-SPIKE frame-cost governor (gfx/gfx_governor.h): keeps the predicted GPU-side frame cost (HARDWARE-fitted model) under
 * a budget by dropping / shrinking the smallest static objects on screen, then coarsening per-mesh LODs. On by default
 * (budget 34 ms, radius 1..6 px, LOD x2 max); ux0:data/opensk/gfx_governor.txt = "0" turns it off for the whole run
 * (pre-T-SPIKE renderer), "budget_ms [max_px [lod_max [min_px]]]" changes it. osk_gfx_set_governor(0) suspends it
 * (gpu_matrix), 1 resumes the file/default setting. */
void osk_gfx_set_governor(int on);
/* T-M2 static instancing: opaque / alpha-test draw items of one (mesh, submesh, LOD level, program) with at most
 * max_tris triangles (after LOD) become one sceGxmDrawInstanced (their T-V3 per-draw blocks as per-instance vertex
 * attributes, *_inst_v twins). Default on, 256 triangles; ux0:data/opensk/gfx_inst.txt = "0" turns it off for the
 * whole run, "N" sets max_tris. osk_gfx_set_instancing(0) suspends it (gpu_matrix inst_off), 1 resumes. */
void osk_gfx_set_instancing(int on);
/* T-ALPHA (alpha-tested fragment cost, TASK_GRAPH T-ALPHA, INTERFACES.md "T-ALPHA"). Run defaults come from switch
 * files in ux0:data/opensk/ (absent = off); the setters change the live value (gpu_matrix variants) and
 * osk_gfx_talpha_defaults() restores the run defaults.
 * - alpha-test depth pre-pass (gfx_at_prepass.txt "1" late / "2" early): the alpha-test pass is drawn twice, first
 *   with a depth-only discard program (at_depth_f, colour mask NONE), then with the opaque twin (lit_f, no discard) at
 *   depth EQUAL without depth writes. Same image. Late: the depth pass follows the opaque + terrain passes (foliage
 *   layers hidden behind nearer foliage are no longer lit). Early: the depth pass is the first thing drawn, so opaque and
 *   terrain fragments behind solid foliage are removed by HSR instead of being shaded when punch-through flushes them.
 * - alpha-test front-to-back bands (gfx_at_order.txt "1"): the alpha-test pass is sorted by 16 log2 distance bands first
 *   (then program / texture / material as before), so nearer foliage fills depth before farther foliage is shaded.
 * - normal-map program LOD (gfx_nm_lod.txt = N px): static normal-mapped draws whose projected bounding-sphere radius is
 *   below N px use the per-vertex lit twin (litnm[_spec]_v -> lit_v, litnm_pl2_v -> lit_pl4_v, lit_f). */
/* - alpha test that never discards (gfx_at_solid.txt "1" / "2"; needs atsolid.osk mounted, which marks those materials
 *   OSK_MAT_AT_SOLID, osk/atsolid.h): such submeshes move from the alpha-test pass to the opaque pass. 1 = same vertex
 *   program + lit_f (the alpha-test program minus the discard: same image); 2 = the material's own non-alpha-test
 *   program (normal / specular maps restored as in Skyrim, e.g. litnm_spec_v + litnm_spec_f). */
void osk_gfx_set_at_solid(int mode); /* 0 off, 1 same image, 2 material program */
void osk_gfx_set_at_prepass(int mode); /* 0 off, 1 late, 2 early */
void osk_gfx_set_at_order(int on);
void osk_gfx_set_nm_lod(f32 px);
void osk_gfx_talpha_defaults(void);
/* T-NEON runtime toggles (ux0:data/opensk/<name>.txt + env OSK_<NAME>; "0" turns a default-ON one off):
 * - actor_pl_cull.txt / OSK_ACTOR_PL_CULL (default ON): conservative sphere culling for skinned actors vs point lights.
 * - cpu_skin.txt / OSK_CPU_SKIN (default OFF): ARM NEON job-worker CPU skinning into a 4.5 MiB uncached MAIN ring
 *   (0 B CDRAM); too slow on the Vita so far (0.6 Mverts/s).
 * - fast_frag.txt / OSK_FAST_FRAG (default ON): trimmed *_fast_f normal-map fragment twins (drops redundant normalize()). */
void osk_gfx_set_actor_pl_cull(int on);
void osk_gfx_set_cpu_skin(int on);
void osk_gfx_set_fast_frag(int on);
/* T-NEON2 runtime toggles (all default OFF; ux0:data/opensk/<name>.txt + env OSK_<NAME>): */
void osk_gfx_set_pl1_spec(int on);
void osk_gfx_set_foliage_nosoft(int on);
void osk_gfx_set_tree_shade(int on); /* sun shadows on the crowns of trees (default on; tree_shade.txt 0) */
void osk_gfx_set_inst_merge(int on);
/* asset/mesh_runs.h: 0 = large meshes are drawn whole when any of them is in the view (mesh_runs.txt: 1 cut at the edge of the
 * view + 2 in the tiles of the sun map + 4 instanced groups taken apart for it + 8 the fully transparent parts of haze left out, asset/fx_trim.h; default 15). */
void osk_gfx_set_mesh_runs(int on);
void osk_gfx_set_spec_dist(f32 dist);
/* T-LIGHTSETS (gfx/gfx_lightset.h): 0 = ignore OskFrameView.light_sets and bind the frame-wide point lights (gpu_matrix). */
void osk_gfx_set_light_sets(int on);
void osk_gfx_set_snow_glow(OskGpuTexture t); /* OSK_SNOW_GLOW_TEX, each frame (0 = none) */
/* T-SNOW (osk/snow.h): (ramp_scale, ramp_bias, colour, glows) per snow parameter; OskDrawItem.snow indexes it (+ 1). `ramp` must outlive
 * the renderer. count 0 (default) = every item draws as if its snow were 0. Call before the first submit. */
/* GPU memory for what each vertex of placed models gets of the sun (osk/sunshade.h OSK_SUNVERTS, OskDrawItem.sun_verts):
 * world.h OskWorldSunVertsGpu. prewarm: makes the programs for it (after the others are made). */
u32 osk_gfx_sunverts_alloc(u32 bytes);
void osk_gfx_sunverts_write(u32 block, u32 at, const void *data, u32 bytes);
void osk_gfx_sunverts_free(u32 block);
void osk_gfx_sunverts_prewarm(void);
void osk_gfx_set_snow(const f32 (*ramp)[4], u32 count);
void osk_gfx_set_snow_noise(OskGpuTexture t); /* the texture that breaks its edge up (each frame: it may be streamed) */
/* T-EFFECT2 (osk/effpal.h): fitted effect palettes, sorted by key, copied. Used with effect_fast.txt 1 by every mesh created
 * afterwards. */
struct OskEffPal;
void osk_gfx_set_effect_palettes(const struct OskEffPal *fits, u32 count);
u32 osk_gfx_debug(void);
/* What the settings' mode changes while the game runs: pacing, the governor, level-of-detail errors (cfg's fields of these). */
void osk_gfx_set_detail(const OskGfxConfig *cfg);
/* Display pacing at runtime (OskGfxConfig.vblank_interval). */
void osk_gfx_set_vblank_interval(u32 vblanks);
/* T-M3: pacing mode at runtime (OSK_GFX_PACING_*; PACING_40 ignores vblank_interval). */
void osk_gfx_set_pacing(u32 pacing);
/* T-M3: render size from the next frame on (960x544, 720x408, 640x368; anything else = 960x544). Each size's render
 * target is created on first use (load-time cost, not per frame). The run default is OskGfxConfig.render_w/h. */
void osk_gfx_set_render_size(u32 w, u32 h);
void osk_gfx_render_size(u32 *w, u32 *h); /* size of the frame being built / last built */
void osk_gfx_render_size_default(void);   /* back to the run default (gpu_matrix) */
/* T-M3: frame point lights used by the renderer at most (0..4; gpu_matrix rows). 4 = no cap (the default; the app
 * already picks at most its quality profile's count). */
void osk_gfx_set_point_light_cap(u32 n);
/* T-M3: restores the run defaults of the knobs above plus vblank interval and per-mesh LOD threshold (the values
 * osk_gfx_init settled on from OskGfxConfig and the switch files); gpu_matrix rows / pose changes call it. */
void osk_gfx_quality_defaults(void);
/* GPU timing samples (see osk_gfx_set_gpu_timing). clean = 1 also waits for the display queue to drain before the
 * sample frame's scene begins, so no time is spent waiting for a display buffer (with vblank_interval > 0 the
 * default sample can include that wait). */
void osk_gfx_set_gpu_timing_ex(u32 period, int clean);

/* Partial-render probe (E5): with no force store, GXM only writes the depth buffer's memory when the parameter buffer
 * overflows mid-scene (a partial render: colour + depth stored and reloaded). arm() waits for the GPU, fills the
 * depth memory with a sentinel; result() waits for the next frame begun after arm() and returns how many sampled
 * words changed (0 = no partial render that frame), or -1 if that frame has not been submitted yet. */
void osk_gfx_depth_probe_arm(void);
int osk_gfx_depth_probe_result(void);

/* Static GPU audit (E5): textures without a full mip chain, payloads that spilled to main memory, GPU pool usage by
 * category, scene/depth setup. log_details = 1 also logs every non-mipmapped texture (first 32) and the first 16
 * payloads in main memory. Walks every live mesh/texture (~0.1 ms per 1000 objects): diagnostics only. */
typedef struct OskGfxAudit {
    u32 textures, tex_no_mips, tex_partial_mips; /* no_mips: 1 level and min side > 4; partial: < full chain */
    u32 tex_in_main, tex_kb_cdram, tex_kb_main;
    u32 meshes, mesh_in_main, mesh_kb_cdram, mesh_kb_main; /* converted meshes (OSKM from the paks) */
    u32 synth_meshes, synth_kb;                         /* W2 tree LOD / water / grass (outside residency budgets) */
    u32 terrains, terrain_in_main, terrain_kb_cdram, terrain_kb_main;
    u32 display_kb, rings_kb, depth_kb, frame_ring_kb, patcher_kb, matblock_kb, other_kb;
    u32 pool_kb[2], pool_used_kb[2], pool_peak_kb[2], pool_largest_free_kb[2]; /* [0] CDRAM, [1] main */
    u32 pending_free_kb;                                /* freed, waiting for the GPU fence */
    u32 scenes_per_frame, depth_force_store, depth_force_load, color_bpp, param_buffer_kb;
    /* T-VMEM (appended): pool_* [0] above sums the primary CDRAM pool and the secondary one (cdram2_*); the frame ring's
     * highest per-frame use and failed frame allocations since init; UI images (main pool); OS free CDRAM after init */
    u32 cdram2_kb, cdram2_used_kb;
    u32 frame_ring_peak_kb, frame_ring_fail;
    u32 ui_kb;
    u32 os_free_cdram_kb;
} OskGfxAudit;
void osk_gfx_audit(OskGfxAudit *out, int log_details);

/* Residency budgets derived from the real GPU pools (E5): pool capacity minus what gfx already holds (display
 * buffers, rings, depth), minus reserves for shared material pages, W2 synthetic meshes and fragmentation headroom,
 * split mesh / texture / terrain. Call after osk_gfx_init and pass the result to the asset layer so its budgets can
 * never exceed what the renderer can allocate (the old fixed 48 + 64 + 6 MB exceeded the 96 MB of pools). */
void osk_gfx_suggest_budgets(u32 *mesh_mb, u32 *texture_mb, u32 *terrain_mb);
/* Memory taken beyond that (main_gpu_bytes over 32 MB): not in the budgets, for who wants to see farther. */
u32 osk_gfx_spare_mb(void);

/* ---- Diagnostics / tooling (bench + loading screens) ---- */
/* Frame counter of the frame being built (starts at 1) and last frame the GPU has finished. */
u32 osk_gfx_frame_index(void);
u32 osk_gfx_completed_frame(void);
/* Blocks until the GPU has finished frame `frame` (never call in the shipping frame loop). */
void osk_gfx_wait_frame(u32 frame);
/* Number of mesh/texture objects alive and pending deferred frees. */
void osk_gfx_resource_counts(u32 *meshes, u32 *textures, u32 *pending_frees);

#ifdef __cplusplus
}
#endif

#endif
