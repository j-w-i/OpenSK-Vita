/* GPU attribution matrix (E5), see gpu_matrix.h and docs/perf/E5_GPU_MATRIX.md. Owner: E5 (perf/gfx). */
#include "gfx/gfx_bench.h"
#include "app/app.h"
#include "app/vita/gpu_matrix.h"

#include <math.h>
#include "osk_build_id.h" /* generated per build: OSK_BUILD_ID */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/profile.h"
#include "fx/particles.h"
#include "gfx/gfx.h"
#include "platform/platform.h"
#include "world/world.h"

#define MAX_POSES 48
#define MAX_SAMPLES 64
#define DEG (3.14159265358979f / 180.f)

typedef struct Pose {
    char name[32];
    f32 pos[3], yaw, pitch, hour; /* eye position, degrees (osk-view / capture.txt convention) */
    u32 weather;
    u32 cell; /* T-P3: interior CELL form id (pos = cell-local eye), 0 = exterior */
    u32 world; /* T-WORLD: exterior worldspace form id (world=WRLD), 0 = the start world */
} Pose;

typedef struct Variant {
    const char *name;
    u32 flags;       /* OSK_GFX_DBG_* */
    u8 legacy;       /* run1 timing method: vblank 2, sample every 6th frame, display queue not drained */
    const char *what;
} Variant;

/* T-ALPHA switches of a row (rows not listed keep the run defaults = switch files): 0 = run default, else 1 + the forced
 * value (pre-pass: 1 off, 2 late, 3 early; bands: 1 off, 2 on; at_solid: 1 off, 2 same image, 3 material program);
 * nm_px: 0 = run default, 255 = off, else the normal-map program LOD radius in px */
static const struct { const char *name; u8 at_prepass, at_order, at_solid, nm_px; } k_talpha[] = {
    {"at_solid_1", 0, 0, 2, 0}, {"at_solid_2", 0, 0, 3, 0},  {"at_prepass", 2, 0, 0, 0}, {"at_prepass_early", 3, 0, 0, 0},
    {"at_f2b", 0, 2, 0, 0},     {"nm_lod_32", 0, 0, 0, 32},  {"talpha_all", 0, 2, 3, 0}, {"talpha_off", 1, 1, 1, 255},
};

/* T-M3 quality-profile renderer knobs of a row (the world-side knobs - detail radius, LOD switch, grass, light picking -
 * need a run with quality.txt): render size (0 = run default), point-light cap (0 = run default, else 1 + cap), per-mesh
 * LOD threshold px (0 = run default), normal-map program LOD px (0 = run default, 255 = off), at_solid (0 = run default,
 * else 1 + mode), alpha-test bands (0 = run default, else 1 + on). */
static const struct { const char *name; u16 w, h; u8 pl, meshlod, nm_px, at_solid, at_order; } k_quality[] = {
    {"res_720", 720, 408, 0, 0, 0, 0, 0},       {"res_640", 640, 368, 0, 0, 0, 0, 0},
    {"pl_cap_2", 0, 0, 3, 0, 0, 0, 0},          {"meshlod_3", 0, 0, 0, 3, 0, 0, 0},
    {"meshlod_4", 0, 0, 0, 4, 0, 0, 0},         {"nm_lod_64", 0, 0, 0, 0, 64, 0, 0},
    {"nm_lod_128", 0, 0, 0, 0, 128, 0, 0},      {"nm_lod_250", 0, 0, 0, 0, 250, 0, 0},
    {"meshlod_8", 0, 0, 0, 8, 0, 0, 0},         {"meshlod_16", 0, 0, 0, 16, 0, 0, 0},
    {"q_m2_gfx", 720, 408, 0, 3, 32, 0, 0},     /* = quality.h m2's renderer knobs (T-ALPHA: run defaults) */
    {"q_m3_gfx", 640, 368, 3, 4, 128, 0, 0},    /* = quality.h m3's renderer knobs */
};

/* Order: cheap structural variants first, the drift check (baseline_end) last. */
static const Variant k_variants[] = {
    {"baseline", 0, 0, "normal renderer (clean timing: vblank 0, display queue drained before each sample)"},
    {"baseline_run1", 0, 1, "normal renderer timed like hardware run 1 (vblank 2, every 6th frame, queue not drained)"},
    {"clear_only", OSK_GFX_DBG_SKIP_ALL, 0, "no world/sky draws: scene + clear + overlay floor"},
    {"flat_frag", OSK_GFX_DBG_FLAT_FRAG, 0, "all fragment programs constant colour: vertex + raster + HSR floor"},
    {"half_res_viewport", OSK_GFX_DBG_QUARTER_VIEWPORT, 0, "480x272 viewport: same vertices, 1/4 of the pixels"},
    {"flat_half_res", OSK_GFX_DBG_FLAT_FRAG | OSK_GFX_DBG_QUARTER_VIEWPORT, 0, "vertex-bound floor"},
    {"no_discard", OSK_GFX_DBG_NO_DISCARD, 0, "alpha-test programs drawn opaque (no discard)"},
    {"unlit_frag", OSK_GFX_DBG_UNLIT_FRAG, 0, "lit/terrain fragment -> 1 texture sample, no light/fog/grade"},
    {"no_normalmap", OSK_GFX_DBG_NO_NORMALMAP, 0, "normal-mapped pairs -> per-vertex lit pairs"},
    {"no_specular", OSK_GFX_DBG_NO_SPECULAR, 0, "litnm_spec -> litnm"},
    {"terrain_1layer", OSK_GFX_DBG_TERRAIN_1LAYER, 0, "terrain base layer only (1 of 5 samples)"},
    {"terrain_off", OSK_GFX_DBG_SKIP_TERRAIN, 0, "terrain not drawn"},
    {"statics_off", OSK_GFX_DBG_SKIP_STATIC, 0, "full-detail static meshes not drawn"},
    {"occlusion_off", 0, 0, "T-O1: occlusion culling of exterior refs off (positive = what occlusion saves; needs occluders.osk)"},
    {"actors_off", OSK_GFX_DBG_SKIP_ACTORS, 0, "skinned meshes not drawn"},
    {"lod_off", OSK_GFX_DBG_SKIP_LOD, 0, "object LOD not drawn"},
    {"treelod_off", OSK_GFX_DBG_SKIP_TREELOD, 0, "tree LOD billboards not drawn"},
    {"grass_off", OSK_GFX_DBG_SKIP_GRASS, 0, "grass not drawn"},
    {"water_off", OSK_GFX_DBG_SKIP_WATER, 0, "water not drawn"},
    {"sky_off", OSK_GFX_DBG_SKIP_SKY, 0, "sky dome + clouds not drawn"},
    {"blended_off", OSK_GFX_DBG_SKIP_BLENDED, 0, "alpha-blended draws (effects, translucent) not drawn"},
    {"discard_off", OSK_GFX_DBG_SKIP_DISCARD, 0, "alpha-tested draws not drawn"},
    {"tex_tiny", OSK_GFX_DBG_TEX_TINY, 0, "every texture unit -> 8x8 white (no fetch bandwidth)"},
    {"tex_lod_bias", OSK_GFX_DBG_TEX_LOD_BIAS, 0, "maximum LOD bias (coarse mips)"},
    {"depth_store", OSK_GFX_DBG_DEPTH_FORCE_STORE, 0, "depth force store (store cost; partial-render probe control)"},
    {"no_point_lights", OSK_GFX_DBG_NO_POINT_LIGHTS, 0, "frame point lights off: _pl programs -> base programs (T-P3)"},
    {"no_point_lights_unlit", OSK_GFX_DBG_NO_POINT_LIGHTS | OSK_GFX_DBG_UNLIT_FRAG, 0,
     "point lights off + unlit fragment: lighting/fog/grade ALU floor (T-P3)"},
    {"flat_no_blend", OSK_GFX_DBG_FLAT_FRAG | OSK_GFX_DBG_SKIP_BLENDED, 0,
     "constant colour, no blended draws: vertex + raster floor without FX overdraw (T-P3)"},
    /* T-E6 A/B: the pre-E6 behaviour (positive = what E6 saves) */
    {"pl_framewide", OSK_GFX_DBG_PL_FRAMEWIDE, 0, "pre-E6: point-light program variants for every draw when the frame has a light"},
    {"terrain_rowmajor", OSK_GFX_DBG_TERRAIN_ROWMAJOR, 0, "pre-E6: terrain row-major index order (ACMR 1.06 vs 0.66)"},
    {"mesh_lod_off", OSK_GFX_DBG_MESH_LOD_OFF, 0, "pre-E6: per-mesh LOD levels off (full-detail statics at every distance)"},
    /* T-V3 A/B: positive = what the per-draw block saves (GPU vertex time; CPU per draw goes the other way) */
    {"vs_legacy", OSK_GFX_DBG_VS_LEGACY, 0, "pre-T-V3 static vertex programs (uModel world-space path, *_legacy_v)"},
    /* T-D1 per-draw GPU cost: (variant - baseline) / extra draws (the CSV draws column includes them) */
    {"draw_dup", OSK_GFX_DBG_DRAW_DUP, 0, "T-D1: +1 draw per draw (same state, own vertex block, degenerate triangle)"},
    {"draw_split", OSK_GFX_DBG_DRAW_SPLIT, 0, "T-D1: every draw split in two index halves (same tris/pixels, +1 draw)"},
    {"draw_cpu_pad", OSK_GFX_DBG_DRAW_CPU_PAD, 0, "T-D1 control: draw_dup's extra vertex-block build on the CPU, no draw"},
    /* T-D1 A/B: positive = what the LOD-block levels save (needs meshes_lodblk.osk; ~0 without it) */
    {"lodblk_lod_off", OSK_GFX_DBG_LODBLK_LOD_OFF, 0, "T-D1: distant LOD blocks at full detail (meshes_lodblk.osk levels off)"},
    /* T-SPIKE: negative = what the frame-cost governor saves at the pose (gov_* log line: threshold, culled draws) */
    {"governor", OSK_GFX_DBG_GOVERNOR, 0, "T-SPIKE: frame-cost governor on (normal play default; off for the other variants)"},
    /* T-V3b: positive = what the T-V3b submit CPU path saves (submit CPU ms; GPU scene time where submission paces it) */
    {"v3b_off", OSK_GFX_DBG_V3B_OFF, 0, "T-V3b off: T-V3 block builder per draw, no block cache / prefetch, LOD ranges from CDRAM"},
    {"tree_shade_off", 0, 0, "no sun shadows on the crowns of trees"},
    {"inst_off", 0, 0, "T-M2 static instancing off (one draw per item)"},
    {"light_sets_off", 0, 0, "T-LIGHTSETS: frame-wide point lights (needs light_sets.txt 1, else same as baseline)"},
    {"gov_light_sets_off", OSK_GFX_DBG_GOVERNOR, 0, "T-LIGHTSETS: the governor row with frame-wide point lights (the point-lit draw cap needs the governor)"},
    /* T-ALPHA (negative = what the change saves against baseline = the run defaults, all off unless switch files) */
    {"at_solid_1", 0, 0, "T-ALPHA: never-discarding alpha test (atsolid.osk) drawn opaque, same image (lit_f)"},
    {"at_solid_2", 0, 0, "T-ALPHA: never-discarding alpha test drawn opaque with the material program (normal maps back)"},
    {"at_prepass", 0, 0, "T-ALPHA: alpha-test depth pre-pass after opaque + terrain (late) + EQUAL colour pass (lit_f)"},
    {"at_prepass_early", 0, 0, "T-ALPHA: alpha-test depth pre-pass before every other draw (early) + EQUAL colour pass"},
    {"at_f2b", 0, 0, "T-ALPHA: alpha-test pass in 16 front-to-back distance bands"},
    {"nm_lod_32", 0, 0, "T-ALPHA: normal-mapped statics below 32 px radius -> per-vertex lit twin"},
    {"talpha_all", 0, 0, "T-ALPHA: at_solid 2 + front-to-back bands (the predicted keepers)"},
    {"talpha_off", 0, 0, "T-ALPHA: every T-ALPHA change off (pre-T-ALPHA renderer)"},
    /* T-M3 quality-profile renderer knobs (negative = what the knob saves against the run's profile) */
    {"res_720", 0, 0, "T-M3: render 720x408 (display scaler upscale)"},
    {"res_640", 0, 0, "T-M3: render 640x368 (display scaler upscale)"},
    {"pl_cap_2", 0, 0, "T-M3: at most 2 frame point lights"},
    {"meshlod_3", 0, 0, "T-M3: per-mesh LOD threshold 3 px"},
    {"meshlod_4", 0, 0, "T-M3: per-mesh LOD threshold 4 px"},
    {"nm_lod_64", 0, 0, "T-M3: normal-mapped statics below 64 px radius -> per-vertex lit twin"},
    {"nm_lod_128", 0, 0, "T-M3: normal-mapped statics below 128 px radius -> per-vertex lit twin"},
    {"nm_lod_250", 0, 0, "T-M3: normal-mapped statics below 250 px radius (nearly all) -> per-vertex lit twin"},
    {"meshlod_8", 0, 0, "T-M3: per-mesh LOD threshold 8 px"},
    {"meshlod_16", 0, 0, "T-M3: per-mesh LOD threshold 16 px"},
    {"q_m2_gfx", 0, 0, "T-M3: m2 renderer knobs (720x408, mesh LOD 3 px, NM LOD 32 px)"},
    {"q_m3_gfx", 0, 0, "T-M3: m3 renderer knobs (640x368, 2 point lights, mesh LOD 4 px, NM LOD 128 px)"},
    /* T-PARTICLES (positive = what the NIF particle systems cost at the pose; ~0 without particles.osk / particles.txt 0) */
    {"actor_lod_off", 0, 0, "T-ACTORLOD: skinned meshes at full detail (needs actor_lod.txt > 0 and actorlod.osk, else same as baseline)"},
    {"actor_lod_3", 0, 0, "T-ACTORLOD: skinned mesh LOD threshold 3 px (needs actor_lod.txt > 0 and actorlod.osk, else same as baseline)"},
    {"runs_off", 0, 0, "large meshes drawn whole when any of them is in the view (asset/mesh_runs.h off)"},
    {"snow_off", 0, 0, "T-SNOW: no projected snow (needs snow.osk, else same as baseline)"},
    {"particles_off", 0, 0, "T-PARTICLES: NIF particle systems off (no simulation, no billboard draws)"},
    {"sun_85", 0, 0, "exterior sunlight at 85 %"},
    {"sun_70", 0, 0, "exterior sunlight at 70 %"},
    {"baseline_end", 0, 0, "normal renderer again (drift check)"},
};
#define NVAR (sizeof k_variants / sizeof k_variants[0])

/* Default poses: the two benchmark routes' views plus W2's grass/tree LOD captures (docs/visual/W2_REPORT.md). */
static const Pose k_default_poses[] = {
    {"riverwood_bridge", {21600, -45600, -3}, 20, 0, 12, 0x81A, 0, 0},       /* bench route riverwood_bridge_idle */
    {"whiterun_vista", {24500, -30500, 1600}, -15, -6, 12, 0x81A, 0, 0},     /* bench route whiterun_plains_vista */
    {"meadow_grass", {14336, -22528, -3280}, 0, -8, 12, 0x81A, 0, 0},        /* W2 pose B: grass + tree LOD */
    {"riverwood_overlook", {17500, -53500, 4600}, 30, -15, 12, 0x81A, 0, 0}, /* W2 pose A: ~1.9k tree LOD cards */
    /* T-P3: bench route riverwood_interior (Sleeping Giant Inn, cell-local), its heaviest HARDWARE run 2 view
     * (frame 53: 137k tris); last, so the matrix ends inside without travelling back out */
    {"riverwood_inn", {-285, -168, 118}, -60, -5, 12, 0x81A, 0x133C6, 0},
};

typedef enum Phase { PH_OFF, PH_IDLE, PH_POSE, PH_TRAVEL, PH_SETTLE, PH_VARIANT, PH_DONE } Phase;

static struct {
    Phase phase;
    Pose poses[MAX_POSES];
    u32 npose;
    u8 var_on[NVAR];
    u32 samples_want, warmup, passes, settle_max_frames;
    u32 shots; /* "shots 1": first pass saves ux0:data/opensk/shot_6PPVV.bmp per (pose PP, variant VV) */
    const char *label;
    FILE *csv;
    u32 rows;
    /* progress */
    u32 pose, pass, var, frames;
    u32 settle_stable, settle_ref_draws, settle_idle;
    u32 settle_frame[MAX_POSES];
    OskGfxAudit audit[MAX_POSES];
    /* current variant */
    u32 n, vframes;
    f32 gpu[MAX_SAMPLES], scene[MAX_SAMPLES], cpu[MAX_SAMPLES];
    u32 draws, tris, prog, tex, ub, terrain, transl, skin, skipped;
    u32 extra_draws, lodblk_draws, lodblk_saved; /* T-D1 (log line only; the CSV schema is unchanged) */
    u32 at_depth, at_colour, nm_far, at_solid;   /* T-ALPHA (log line only) */
    int probe_armed, probe;
    u32 travel_frames;
    u64 t0_us;
} M;

/* ------------------------------------------------------------------ setup */
static int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void detect_label(void) { /* same rule as route.c */
    char p[300];
    snprintf(p, sizeof p, "%sbench_predicted", osk_data_root());
    if (file_exists(p)) { M.label = "PREDICTED"; return; }
    snprintf(p, sizeof p, "%sbench_emulator", osk_data_root());
    if (file_exists(p)) { M.label = "EMULATOR"; return; }
    if (file_exists("ur0:tai/config.txt") || file_exists("ux0:tai/config.txt")) { M.label = "HARDWARE"; return; }
    M.label = "UNVERIFIED";
}

static int variant_index(const char *name) {
    for (u32 i = 0; i < NVAR; i++)
        if (!strcmp(k_variants[i].name, name)) return (int)i;
    return -1;
}

int osk_gpu_matrix_init(void) {
    char path[300];
    snprintf(path, sizeof path, "%sgpu_matrix.txt", osk_data_root());
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    memset(&M, 0, sizeof M);
    M.samples_want = 16;
    M.warmup = 6;
    M.passes = 2;
    M.settle_max_frames = 1800;
    int subset = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *tok[64]; /* a "variants" line lists many names (10 silently dropped the 10th onward, HARDWARE 1648 m3_matrix) */
        int nt = 0;
        for (char *p = strtok(line, " \t\r\n"); p && nt < 64; p = strtok(NULL, " \t\r\n")) tok[nt++] = p;
        if (!nt) continue;
        if (!strcmp(tok[0], "samples") && nt >= 2) M.samples_want = (u32)atoi(tok[1]);
        else if (!strcmp(tok[0], "warmup") && nt >= 2) M.warmup = (u32)atoi(tok[1]);
        else if (!strcmp(tok[0], "passes") && nt >= 2) M.passes = (u32)atoi(tok[1]);
        else if (!strcmp(tok[0], "shots") && nt >= 2) M.shots = (u32)atoi(tok[1]);
        else if (!strcmp(tok[0], "settle_max_s") && nt >= 2) M.settle_max_frames = (u32)(atof(tok[1]) * 30.0);
        else if (!strcmp(tok[0], "pose") && nt >= 8 && M.npose < MAX_POSES) {
            Pose *p = &M.poses[M.npose++];
            snprintf(p->name, sizeof p->name, "%s", tok[1]);
            for (int k = 0; k < 3; k++) p->pos[k] = (f32)atof(tok[2 + k]);
            p->yaw = (f32)atof(tok[5]);
            p->pitch = (f32)atof(tok[6]);
            p->hour = (f32)atof(tok[7]);
            p->weather = 0x81A;
            p->cell = 0;
            p->world = 0;
            for (int k = 8; k < nt; k++) { /* [weather] [cell=CELL]: interior pose, pos cell-local; [world=WRLD] (T-WORLD) */
                if (!strncmp(tok[k], "cell=", 5)) p->cell = (u32)strtoul(tok[k] + 5, NULL, 16);
                else if (!strncmp(tok[k], "world=", 6)) p->world = (u32)strtoul(tok[k] + 6, NULL, 16);
                else p->weather = (u32)strtoul(tok[k], NULL, 16);
            }
        } else if (!strcmp(tok[0], "variants")) {
            for (int k = 1; k < nt; k++) {
                int v = variant_index(tok[k]);
                if (v < 0) { OSK_LOGW("gpu_matrix: unknown variant '%s'", tok[k]); continue; }
                M.var_on[v] = 1;
                subset = 1;
            }
        } else {
            OSK_LOGW("gpu_matrix: unknown line '%s'", tok[0]);
        }
    }
    fclose(f);
    if (M.samples_want < 4) M.samples_want = 4;
    if (M.samples_want > MAX_SAMPLES) M.samples_want = MAX_SAMPLES;
    if (M.passes < 1) M.passes = 1;
    if (M.settle_max_frames < 300) M.settle_max_frames = 300;
    if (!M.npose) {
        memcpy(M.poses, k_default_poses, sizeof k_default_poses);
        M.npose = sizeof k_default_poses / sizeof k_default_poses[0];
    }
    if (!subset) memset(M.var_on, 1, sizeof M.var_on);
    M.var_on[0] = 1; /* baseline is always measured */
    detect_label();
    u32 nv = 0;
    for (u32 i = 0; i < NVAR; i++) nv += M.var_on[i];
    OSK_LOGI("gpu_matrix: %u poses x %u variants x %u passes, %u samples each (warm-up %u), label %s", (unsigned)M.npose,
             (unsigned)nv, (unsigned)M.passes, (unsigned)M.samples_want, (unsigned)M.warmup, M.label);
    M.phase = PH_IDLE;
    return 1;
}

int osk_gpu_matrix_running(void) { return M.phase >= PH_POSE && M.phase < PH_DONE; }
int osk_gpu_matrix_done(void) { return M.phase == PH_DONE; }

/* ------------------------------------------------------------------ output */
static int cmp_f32(const void *a, const void *b) {
    f32 x = *(const f32 *)a, y = *(const f32 *)b;
    return x < y ? -1 : x > y;
}

typedef struct St { f32 mean, med, p95, min, max; } St;
static St stats(const f32 *v, u32 n) {
    St s = {0, 0, 0, 0, 0};
    if (!n) return s;
    f32 t[MAX_SAMPLES];
    memcpy(t, v, n * sizeof *t);
    qsort(t, n, sizeof *t, cmp_f32);
    double sum = 0;
    for (u32 i = 0; i < n; i++) sum += t[i];
    s.mean = (f32)(sum / n);
    s.med = (n & 1) ? t[n / 2] : 0.5f * (t[n / 2 - 1] + t[n / 2]);
    s.p95 = t[(n * 95 + 99) / 100 - 1];
    s.min = t[0];
    s.max = t[n - 1];
    return s;
}

static void open_csv(void) {
    char p[300];
    snprintf(p, sizeof p, "%sgpu_matrix.csv", osk_data_root());
    M.csv = fopen(p, "wb");
    if (!M.csv) { OSK_LOGE("gpu_matrix: cannot write %s", p); return; }
    fprintf(M.csv, "pose,variant,pass,flags,timing,samples,gpu_us_mean,gpu_us_median,gpu_us_p95,gpu_us_min,gpu_us_max,"
                   "scene_us_mean,scene_us_median,cpu_submit_ms_mean,draws,tris,program_changes,texture_changes,ub_binds,"
                   "terrain_draws,translucent_draws,skinned_draws,dbg_skipped,depth_probe_words,frames,label,build\n");
    fflush(M.csv);
}

static void write_row(const Pose *p, const Variant *v) {
    St g = stats(M.gpu, M.n), sc = stats(M.scene, M.n), c = stats(M.cpu, M.n);
#ifdef OSK_BUILD_ID
    const char *build = OSK_BUILD_ID;
#else
    const char *build = "";
#endif
    if (M.csv) {
        fprintf(M.csv, "%s,%s,%u,%08x,%s,%u,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.3f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%u,%s,%s\n",
                p->name, v->name, (unsigned)M.pass, (unsigned)v->flags, v->legacy ? "run1" : "clean", (unsigned)M.n,
                (double)(g.mean * 1000.f), (double)(g.med * 1000.f), (double)(g.p95 * 1000.f), (double)(g.min * 1000.f),
                (double)(g.max * 1000.f), (double)(sc.mean * 1000.f), (double)(sc.med * 1000.f), (double)c.mean,
                (unsigned)M.draws, (unsigned)M.tris, (unsigned)M.prog, (unsigned)M.tex, (unsigned)M.ub,
                (unsigned)M.terrain, (unsigned)M.transl, (unsigned)M.skin, (unsigned)M.skipped, M.probe,
                (unsigned)M.vframes, M.label, build);
        fflush(M.csv);
    }
    M.rows++;
    OSK_LOGI("gpu_matrix: %s %s pass %u [%s]: gpu med %.2f mean %.2f p95 %.2f ms | scene med %.2f ms | submit %.2f ms | "
             "draws %u tris %u prog %u tex %u skipped %u | depth probe %d | n %u",
             p->name, v->name, (unsigned)M.pass, M.label, (double)g.med, (double)g.mean, (double)g.p95, (double)sc.med,
             (double)c.mean, (unsigned)M.draws, (unsigned)M.tris, (unsigned)M.prog, (unsigned)M.tex, (unsigned)M.skipped,
             M.probe, (unsigned)M.n);
    /* T-D1: per-draw cost inputs (extra draws of draw_dup / draw_split, shared vertices of the split halves) and the
     * LOD-block levels in use */
    const OskGfxExtraStats *ex = osk_gfx_extra_stats();
    OSK_LOGI("gpu_matrix: %s %s pass %u: T-D1 extra draws %u | split verts %u shared %u | lod-block level draws %u "
             "tris saved %u | T-ALPHA depth draws %u colour draws %u nm far draws %u at-solid draws %u",
             p->name, v->name, (unsigned)M.pass, (unsigned)M.extra_draws,
             (unsigned)((v->flags & OSK_GFX_DBG_DRAW_SPLIT) ? ex->split_unique_verts : 0u),
             (unsigned)((v->flags & OSK_GFX_DBG_DRAW_SPLIT) ? ex->split_extra_verts : 0u), (unsigned)M.lodblk_draws,
             (unsigned)M.lodblk_saved, (unsigned)M.at_depth, (unsigned)M.at_colour, (unsigned)M.nm_far,
             (unsigned)M.at_solid);
}

static void write_meta(void) {
    char p[300];
    snprintf(p, sizeof p, "%sgpu_matrix_meta.json", osk_data_root());
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"schema\": \"osk-gpu-matrix/1\",\n  \"label\": \"%s\",\n", M.label);
#ifdef OSK_BUILD_ID
    fprintf(f, "  \"build\": \"%s\",\n", OSK_BUILD_ID);
#endif
    fprintf(f, "  \"samples\": %u,\n  \"warmup\": %u,\n  \"passes\": %u,\n  \"rows\": %u,\n  \"duration_s\": %.1f,\n",
            (unsigned)M.samples_want, (unsigned)M.warmup, (unsigned)M.passes, (unsigned)M.rows,
            (double)(osk_time_us() - M.t0_us) * 1e-6);
    fprintf(f, "  \"variants\": [");
    for (u32 i = 0, k = 0; i < NVAR; i++) {
        if (!M.var_on[i]) continue;
        fprintf(f, "%s\n    {\"name\": \"%s\", \"flags\": \"%08x\", \"timing\": \"%s\", \"what\": \"%s\"}", k++ ? "," : "",
                k_variants[i].name, (unsigned)k_variants[i].flags, k_variants[i].legacy ? "run1" : "clean",
                k_variants[i].what);
    }
    fprintf(f, "\n  ],\n  \"poses\": [");
    for (u32 i = 0; i < M.npose; i++) {
        const Pose *q = &M.poses[i];
        const OskGfxAudit *a = &M.audit[i];
        fprintf(f, "%s\n    {\"name\": \"%s\", \"pos\": [%.0f, %.0f, %.0f], \"yaw\": %.1f, \"pitch\": %.1f, \"hour\": %.2f, "
                   "\"weather\": \"%08x\", \"cell\": \"%08x\", \"settle_frame\": %u,\n     \"audit\": {\"textures\": %u, \"tex_no_mips\": %u, "
                   "\"tex_partial_mips\": %u, \"tex_in_main\": %u, \"tex_kb_cdram\": %u, \"tex_kb_main\": %u, \"meshes\": %u, "
                   "\"mesh_in_main\": %u, \"mesh_kb_cdram\": %u, \"mesh_kb_main\": %u, \"synth_meshes\": %u, \"synth_kb\": %u, "
                   "\"terrains\": %u, \"terrain_in_main\": %u, \"terrain_kb_cdram\": %u, \"terrain_kb_main\": %u, "
                   "\"display_kb\": %u, \"rings_kb\": %u, \"depth_kb\": %u, \"frame_ring_kb\": %u, \"patcher_kb\": %u, "
                   "\"matblock_kb\": %u, \"pending_free_kb\": %u, \"other_kb\": %u, \"cdram_kb\": %u, \"cdram_used_kb\": %u, "
                   "\"cdram_peak_kb\": %u, \"main_kb\": %u, \"main_used_kb\": %u, \"main_peak_kb\": %u, "
                   "\"param_buffer_kb\": %u}}",
                i ? "," : "", q->name, (double)q->pos[0], (double)q->pos[1], (double)q->pos[2], (double)q->yaw,
                (double)q->pitch, (double)q->hour, (unsigned)q->weather, (unsigned)q->cell, (unsigned)M.settle_frame[i], a->textures,
                a->tex_no_mips, a->tex_partial_mips, a->tex_in_main, a->tex_kb_cdram, a->tex_kb_main, a->meshes,
                a->mesh_in_main, a->mesh_kb_cdram, a->mesh_kb_main, a->synth_meshes, a->synth_kb, a->terrains,
                a->terrain_in_main, a->terrain_kb_cdram, a->terrain_kb_main, a->display_kb, a->rings_kb, a->depth_kb,
                a->frame_ring_kb, a->patcher_kb, a->matblock_kb, a->pending_free_kb, a->other_kb, a->pool_kb[0],
                a->pool_used_kb[0], a->pool_peak_kb[0], a->pool_kb[1], a->pool_used_kb[1], a->pool_peak_kb[1],
                a->param_buffer_kb);
    }
    fprintf(f, "\n  ]\n}\n");
    fclose(f);
}

/* ------------------------------------------------------------------ state machine */
static void apply_variant_gfx(const Variant *v) {
    osk_gfx_set_debug(v->flags);
    osk_gfx_talpha_defaults(); /* T-ALPHA: run defaults, then this row's forced switches */
    for (u32 i = 0; i < sizeof k_talpha / sizeof k_talpha[0]; i++) {
        if (strcmp(k_talpha[i].name, v->name)) continue;
        if (k_talpha[i].at_prepass) osk_gfx_set_at_prepass(k_talpha[i].at_prepass - 1);
        if (k_talpha[i].at_order) osk_gfx_set_at_order(k_talpha[i].at_order - 1);
        if (k_talpha[i].at_solid) osk_gfx_set_at_solid(k_talpha[i].at_solid - 1);
        if (k_talpha[i].nm_px) osk_gfx_set_nm_lod(k_talpha[i].nm_px == 255 ? 0.0f : (f32)k_talpha[i].nm_px);
    }
    osk_gfx_quality_defaults(); /* T-M3: run profile's render size / point-light cap / mesh LOD, then this row's */
    for (u32 i = 0; i < sizeof k_quality / sizeof k_quality[0]; i++) {
        if (strcmp(k_quality[i].name, v->name)) continue;
        if (k_quality[i].w) osk_gfx_set_render_size(k_quality[i].w, k_quality[i].h);
        if (k_quality[i].pl) osk_gfx_set_point_light_cap(k_quality[i].pl - 1u);
        if (k_quality[i].meshlod) osk_gfx_set_mesh_lod((f32)k_quality[i].meshlod);
        if (k_quality[i].nm_px) osk_gfx_set_nm_lod(k_quality[i].nm_px == 255 ? 0.0f : (f32)k_quality[i].nm_px);
        if (k_quality[i].at_solid) osk_gfx_set_at_solid(k_quality[i].at_solid - 1);
        if (k_quality[i].at_order) osk_gfx_set_at_order(k_quality[i].at_order - 1);
    }
    osk_app_set_sun_scale(!strcmp(v->name, "sun_85") ? 0.85f : !strcmp(v->name, "sun_70") ? 0.7f : 0.f);
    osk_world_set_occlusion(strcmp(v->name, "occlusion_off") != 0); /* T-O1 */
    osk_gfx_set_tree_shade(strcmp(v->name, "tree_shade_off") != 0);
    osk_gfx_set_instancing(strcmp(v->name, "inst_off") != 0);       /* T-M2 */
    osk_gfx_set_light_sets(strstr(v->name, "light_sets_off") == NULL); /* T-LIGHTSETS */
    osk_gfx_set_mesh_runs(strcmp(v->name, "runs_off") != 0);
    { /* T-ACTORLOD: the run's threshold (actor_lod.txt) is the default; 0 = off, every row the same */
        const f32 px = osk_app_actor_lod_px();
        osk_gfx_set_actor_lod(strcmp(v->name, "actor_lod_off") == 0 ? 0.f : px > 0.f && strcmp(v->name, "actor_lod_3") == 0 ? 3.f : px);
    }
    { /* T-SNOW: the run's switch (snow.txt) is the default; snow_off draws every ref as without snow.osk */
        u32 nr = 0;
        const f32 (*ramps)[2] = osk_world_snow_ramps(&nr);
        osk_gfx_set_snow(strcmp(v->name, "snow_off") != 0 ? ramps : NULL, nr);
    }
    { /* T-PARTICLES: the run's switch (particles.txt) is the default; particles_off turns the systems off */
        static int ptc_default = -1;
        if (ptc_default < 0) ptc_default = osk_particles_enabled();
        if (ptc_default) osk_particles_set_enabled(strcmp(v->name, "particles_off") != 0);
    }
    osk_gfx_set_vblank_interval(v->legacy ? 2 : 0);
    osk_gfx_set_gpu_timing_ex(v->legacy ? 6 : 1, !v->legacy);
}

static void start_variant(void) {
    while (M.var < NVAR && !M.var_on[M.var]) M.var++;
    if (M.var >= NVAR) return;
    M.n = M.vframes = 0;
    M.probe_armed = 0;
    M.probe = -1;
    apply_variant_gfx(&k_variants[M.var]);
}

static void pin_pose(const Pose *p) {
    f32 eye[3] = {p->pos[0], p->pos[1], p->pos[2]};
    osk_app_set_camera(eye, p->yaw * DEG, p->pitch * DEG);
    osk_app_set_time(p->hour);
}

/* T-P3: 1 when the app is at the pose's location (its interior cell, or any exterior) and no travel runs */
static u32 s_start_world; /* T-WORLD: first exterior world seen (poses without world= return to it) */
static int at_location(const OskAppFrame *prev, const Pose *p) {
    if (!prev || prev->transition != OSK_APP_TRANSITION_NONE) return 0;
    if (!prev->interior && !s_start_world) s_start_world = prev->location_form;
    if (p->cell) return prev->interior && prev->location_form == p->cell;
    u32 want = p->world ? p->world : s_start_world;
    return !prev->interior && (!want || prev->location_form == want);
}

/* Interior poses travel into their cell (osk_app_travel, as a door would; interiors have no terrain: the player
 * stands at z = 0 under the camera, like the route's first waypoint); exterior poses after an interior travel back
 * out. Returns 1 if a travel started. */
static int travel_to(const OskAppFrame *prev, const Pose *p) {
    if (at_location(prev, p)) return 0;
    f32 pos[3] = {p->pos[0], p->pos[1], 0.f};
    u32 world = p->cell ? 0 : (p->world ? p->world : s_start_world);
    OskResult r = osk_app_travel(world, p->cell, pos, p->yaw * DEG);
    OSK_LOGI("gpu_matrix: %s: travel to %s %08x (%s)", p->name, p->cell ? "interior" : "exterior",
             (unsigned)(p->cell ? p->cell : world), r == OSK_OK ? "started" : "failed");
    return r == OSK_OK;
}

static void start_pose(const OskAppFrame *prev) {
    const Pose *p = &M.poses[M.pose];
    osk_gfx_set_debug(0);
    osk_gfx_set_gpu_timing_ex(0, 0);
    osk_gfx_quality_defaults(); /* T-M3: run profile's vblank interval (m1: 2), render size, mesh LOD */
    if (M.phase == PH_POSE && travel_to(prev, p)) {
        M.travel_frames = 0;
        M.phase = PH_TRAVEL;
        return;
    }
    if (!p->cell) {
        f32 feet[3] = {p->pos[0], p->pos[1], -1e10f}; /* player under the camera, snapped to the ground */
        osk_app_teleport(feet, p->yaw * DEG);
    }
    osk_app_force_weather_now(p->weather); /* audit #28: instant, so every variant measures the pose in the same weather (a transition from the previous pose varied with settle time) */
    pin_pose(p);
    M.frames = M.settle_stable = M.settle_idle = M.settle_ref_draws = 0;
    M.phase = PH_SETTLE;
    OSK_LOGI("gpu_matrix: pose %u/%u %s (%.0f %.0f %.0f yaw %.1f pitch %.1f hour %.1f weather %08x cell %08x)",
             (unsigned)M.pose + 1, (unsigned)M.npose, p->name, (double)p->pos[0], (double)p->pos[1], (double)p->pos[2],
             (double)p->yaw, (double)p->pitch, (double)p->hour, (unsigned)p->weather, (unsigned)p->cell);
}

static void finish(void) {
    osk_gfx_set_debug(0);
    osk_gfx_set_governor(1);
    osk_gfx_set_instancing(1);
    osk_gfx_set_light_sets(1);
    osk_app_set_sun_scale(0.f);
    {
        u32 nr = 0;
        const f32 (*ramps)[2] = osk_world_snow_ramps(&nr);
        osk_gfx_set_snow(ramps, nr); /* T-SNOW */
    }
    osk_gfx_talpha_defaults();
    osk_gfx_set_gpu_timing_ex(0, 0);
    osk_gfx_quality_defaults(); /* T-M3: run profile's vblank interval (m1: 2) */
    if (M.csv) fclose(M.csv);
    M.csv = NULL;
    write_meta();
    M.phase = PH_DONE;
    OSK_LOGI("gpu_matrix: done (%u rows, %.0f s) -> gpu_matrix.csv, gpu_matrix_meta.json", (unsigned)M.rows,
             (double)(osk_time_us() - M.t0_us) * 1e-6);
    osk_log_flush();
}

int osk_gpu_matrix_pre(const OskAppFrame *prev, OskInput *in, f32 *dt) {
    if (M.phase == PH_OFF || M.phase == PH_DONE) return 0;
    if (M.phase == PH_IDLE) {
        /* wait for a running travel to end (routes may end inside an interior: each pose travels to its own
         * location, see travel_to) */
        if (prev && prev->transition != OSK_APP_TRANSITION_NONE) return 0;
        M.t0_us = osk_time_us();
        osk_gfx_set_governor(0); /* T-SPIKE: poses measure the full scene; variant "governor" turns it on */
        open_csv();
        M.pose = 0;
        M.phase = PH_POSE;
    }
    if (M.phase == PH_POSE) start_pose(prev);
    memset(in, 0, sizeof *in);
    if (M.phase == PH_TRAVEL) { /* fade out, load, fade in; the location check rejects the frame before it began */
        const Pose *p = &M.poses[M.pose];
        if (!at_location(prev, p) && ++M.travel_frames < 60u * 30u) return 1;
        if (!at_location(prev, p))
            OSK_LOGW("gpu_matrix: %s: travel did not complete in %u frames", p->name, (unsigned)M.travel_frames);
        OSK_LOGI("gpu_matrix: %s: arrived after %u frames", p->name, (unsigned)M.travel_frames);
        start_pose(prev); /* phase is PH_TRAVEL: no second travel */
    }
    pin_pose(&M.poses[M.pose]);
    if (M.phase == PH_SETTLE) {
        if (*dt > 0.1f) *dt = 0.1f;
        return 1;
    }
    *dt = 0.f; /* measuring: frozen simulation (no NPC motion, clouds, water scroll) so every variant sees one scene */
    return 1;
}

void osk_gpu_matrix_overlay(void) {
    if (!osk_gpu_matrix_running()) return;
    const Pose *p = &M.poses[M.pose];
    if (M.phase == PH_TRAVEL)
        osk_gfx_debug_text(8, 8, 0xff80ffffu, "GPU MATRIX %u/%u %s: travelling %u", (unsigned)M.pose + 1,
                           (unsigned)M.npose, p->name, (unsigned)M.travel_frames);
    else if (M.phase == PH_SETTLE)
        osk_gfx_debug_text(8, 8, 0xff80ffffu, "GPU MATRIX %u/%u %s: settling %u", (unsigned)M.pose + 1, (unsigned)M.npose,
                           p->name, (unsigned)M.frames);
    else if (M.var < NVAR)
        osk_gfx_debug_text(8, 8, 0xff80ffffu, "GPU MATRIX %u/%u %s pass %u/%u: %s (%u/%u)", (unsigned)M.pose + 1,
                           (unsigned)M.npose, p->name, (unsigned)M.pass + 1, (unsigned)M.passes, k_variants[M.var].name,
                           (unsigned)M.n, (unsigned)M.samples_want);
}

static void settle_frame(void) {
    const OskWorldStats *ws = osk_world_stats();
    const OskRenderStats *rs = osk_gfx_stats();
    M.frames++;
    /* idle = nothing streaming. Requests still pending with nothing in flight are blocked by a residency budget
     * (they will not load at this pose): counted as idle, reported in the log. */
    int idle = ws && ws->res && !ws->res->in_flight && !ws->pending_cell_requests && !ws->cells_detail_queued;
    M.settle_idle = idle ? M.settle_idle + 1 : 0;
    u32 d = rs->draw_calls, ref = M.settle_ref_draws;
    u32 tol = ref / 200 > 4 ? ref / 200 : 4;
    if (idle && ref && (d > ref ? d - ref : ref - d) <= tol) M.settle_stable++;
    else { M.settle_stable = 0; M.settle_ref_draws = d; }
    int settled = M.frames >= 150 && M.settle_idle >= 30 && M.settle_stable >= 90;
    if (!settled && M.frames < M.settle_max_frames) return;
    if (!settled)
        OSK_LOGW("gpu_matrix: %s not settled after %u frames (idle %u, stable %u); measuring anyway",
                 M.poses[M.pose].name, (unsigned)M.frames, (unsigned)M.settle_idle, (unsigned)M.settle_stable);
    M.settle_frame[M.pose] = M.frames;
    OSK_LOGI("gpu_matrix: %s settled at frame %u (draws %u, residency pending %u blocked by budget)",
             M.poses[M.pose].name, (unsigned)M.frames, (unsigned)d, ws && ws->res ? (unsigned)ws->res->pending : 0u);
    if (ws && ws->res) {
        const OskResStats *r = ws->res;
        OSK_LOGI("gpu_matrix: residency mesh %u/%u KB (%u, ev %u) tex %u/%u KB (%u, ev %u) terrain %u/%u KB (%u, ev %u) "
                 "stalls %u gpu_alloc_fail %u",
                 r->type[0].resident_bytes >> 10, r->type[0].budget_bytes >> 10, r->type[0].resident_count,
                 r->type[0].evictions, r->type[1].resident_bytes >> 10, r->type[1].budget_bytes >> 10,
                 r->type[1].resident_count, r->type[1].evictions, r->type[2].resident_bytes >> 10,
                 r->type[2].budget_bytes >> 10, r->type[2].resident_count, r->type[2].evictions, r->budget_stalls,
                 r->gpu_alloc_failures);
    }
    OSK_LOGI("%s", osk_app_hud_text());
    osk_gfx_audit(&M.audit[M.pose], M.pose == 0);
    M.pass = 0;
    M.var = 0;
    M.phase = PH_VARIANT;
    start_variant();
}

void osk_gpu_matrix_post(void) {
    if (M.phase == PH_SETTLE) { settle_frame(); return; }
    if (M.phase != PH_VARIANT) return;
    const Variant *v = &k_variants[M.var];
    const OskRenderStats *rs = osk_gfx_stats();
    const OskGfxExtraStats *ex = osk_gfx_extra_stats();
    if (ex->debug_flags != v->flags) return; /* flags apply from the next begin_frame */
    M.vframes++;
    if (M.vframes == M.warmup) { /* GPU idle after a sample frame: arm the partial-render probe for the next frame */
        osk_gfx_depth_probe_arm();
        M.probe_armed = 1;
    } else if (M.probe_armed && M.vframes > M.warmup) {
        int r = osk_gfx_depth_probe_result();
        if (r >= 0) { M.probe = r; M.probe_armed = 0; }
    }
    if (M.vframes > M.warmup && rs->gpu_frame_ms > 0.f && M.n < MAX_SAMPLES) {
        M.gpu[M.n] = rs->gpu_frame_ms;
        M.scene[M.n] = ex->scene_ms > 0.f ? ex->scene_ms : 0.f;
        M.cpu[M.n] = rs->cpu_submit_ms;
        M.n++;
        M.draws = rs->draw_calls;
        M.tris = rs->triangles;
        M.prog = rs->program_changes;
        M.tex = rs->texture_changes;
        M.ub = ex->ub_binds;
        M.terrain = ex->terrain_draws;
        M.transl = ex->translucent_draws;
        M.skin = ex->skinned_draws;
        M.skipped = ex->dbg_skipped_draws;
        M.extra_draws = ex->dbg_extra_draws;
        M.lodblk_draws = ex->lodblk_lod_draws;
        M.lodblk_saved = ex->lodblk_tris_saved;
        M.at_depth = ex->at_depth_draws;
        M.at_colour = ex->at_colour_draws;
        M.nm_far = ex->nm_far_draws;
        M.at_solid = ex->at_solid_draws;
    }
    u32 cap = M.warmup + M.samples_want * (v->legacy ? 6u : 1u) * 3u + 60u;
    if (M.n < M.samples_want && M.vframes < cap) return;
    if (M.n < M.samples_want)
        OSK_LOGW("gpu_matrix: %s %s: only %u samples in %u frames", M.poses[M.pose].name, v->name, (unsigned)M.n,
                 (unsigned)M.vframes);
    write_row(&M.poses[M.pose], v);
    if (M.shots && M.pass == 0 && M.pose < 100 && M.var < 100) { /* the frame just shown was drawn with this variant */
        char shot[64];
        snprintf(shot, sizeof shot, "ux0:data/opensk/shot_%05u.bmp", 60000u + (unsigned)M.pose * 100u + (unsigned)M.var);
        OSK_LOGI("gpu_matrix shot %s = %s / %s: %s", shot, M.poses[M.pose].name, v->name,
                 gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
    }
    M.var++;
    start_variant();
    if (M.var < NVAR) return;
    if (++M.pass < M.passes) {
        M.var = 0;
        start_variant();
        return;
    }
    if (++M.pose < M.npose) { M.phase = PH_POSE; return; }
    finish();
}
