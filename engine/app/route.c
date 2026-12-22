/* Benchmark route playback, see route.h and bench/routes/README.md. Owner: perf agent P0. */
#include "app/route.h"

#include <ctype.h>
#include "osk_build_id.h" /* generated per build: OSK_BUILD_ID */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actor/actor.h"
#include "asset/resource.h"
#include "asset/stream.h"
#include "core/jobs.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "fx/particles.h"
#include "game/settings.h"
#include "platform/file.h"
#include "platform/platform.h"
#include "ui/ui_console.h"
#include "world/world.h"
#ifdef __vita__
#include "gfx/gfx.h"
#endif

#define MAX_ROUTES 24
#define MAX_WP 64
#define NAME_MAX_LEN 48
#define FILE_MAX (64 * 1024)
#define LATE_BUCKET 9        /* stream latency histogram bucket 9 = [256, 512) ms */
#define LATE_MS 256          /* a request is "late" when it completes >= 256 ms (~8 frames at 30 Hz) */
#define DEG (3.14159265358979f / 180.f)
#define PI_F 3.14159265358979f
#define YAW_PATH 1e9f        /* waypoint yaw token "path": face the direction of travel */
#define Z_GROUND -1e10f

typedef struct Waypoint {
    f32 t, pos[3], yaw, pitch; /* yaw/pitch in radians, yaw 0 = north (+y), clockwise */
} Waypoint;

typedef struct Route {
    char name[NAME_MAX_LEN];
    char requires[NAME_MAX_LEN];
    int free_cam;
    f32 dt;          /* fixed sim step; 0 = real frame dt */
    f32 warmup;      /* seconds at the start pose before recording */
    f32 hour;        /* < 0: leave the clock alone */
    int time_lock;
    u32 weather;     /* 0 = climate default */
    int weather_instant; /* T-LIGHT: "weather ID instant" = no transition from the previous sky (Skyrim fw, not sw) */
    f32 duration;    /* recorded seconds; 0 = last waypoint time */
    f32 lookahead;   /* walk: carrot distance ahead of the path projection (units) */
    f32 stuck_s;     /* walk: give up when the player makes no progress for this long (0 = never) */
    u32 interior;    /* CELL form id: play the route inside this interior (osk_app_travel); 0 = exterior */
    u32 world;       /* T-WORLD: exterior worldspace form id (city worlds, Blackreach, ...); 0 = the app's start world */
    Waypoint wp[MAX_WP];
    u32 wp_count;
    struct { f32 t; char line[96]; } con[4]; /* "console T LINE": a console line T seconds into the warm-up */
    u32 con_n;
} Route;

/* Per-frame record. Column order = COLS below. */
enum {
    C_FRAME_MS, C_CPU_MS, C_HITCH,
    C_STREAM, C_GAME, C_ENV, C_RESIDENCY, C_WORLD, C_AUDIO, C_GFX, C_GFX_SUBMIT,
    C_DRAWS, C_TRIS, C_PROG, C_TEX, C_VISIBLE, C_REFS_PENDING, C_CELLS_QUEUED,
    C_MESH_KB, C_TEX_KB, C_TERRAIN_KB, C_GPU_KB, C_MAIN_KB,
    C_STREAM_KB, C_STREAM_QUEUE, C_STREAM_STALLS, C_CELL_HEAP_STALLS, C_BUDGET_STALLS, C_RES_FAIL, C_ALLOC_FAIL,
    C_GPU_ALLOC_FAIL,
    C_DRAWS_OVERFLOW, C_GPU_US, C_UB_BINDS, C_SORT_US, C_DRAW_US, C_CAM_X, C_CAM_Y, C_CAM_Z, C_TRACK_ERR,
    /* T-S1 streaming readiness (additive) */
    C_REFS_PLACEHOLDER, C_REFS_WAIT_TEX, C_REFS_LOW_MIP, C_REFS_FADING, C_SCENE_COMPLETE, C_INCOMPLETE_MS,
    C_GATE_WAITING, C_RES_REQUESTS, C_TAIL_HITS, C_TEX_UPGRADES, C_TEX_DOWNGRADES,
    /* T-P3 hitch attribution (additive): the app zones run 1-2 lacked, the CPU time no zone covers, GPU timing
     * sample flag, CPU blocked on GPU/display, draw-loop sceGxm stalls, lazy program creation, synchronous file IO
     * and log writes on the game thread */
    C_ACTORS, C_COMBAT, C_ITEMS, C_GRASS, C_QUEST, C_UNTRACKED, C_GPU_SAMPLED, C_GFX_WAIT, C_GXM_STALL,
    C_GXM_STALL_CHUNKS, C_STALL_GPU_DONE, C_MAX_CHUNK_US, C_GPU_BUSY_AT_SUBMIT, C_PROGRAMS, C_PROGRAM_MS,
    C_SYNC_IO, C_SYNC_IO_KB, C_SYNC_IO_MS, C_LOG_BLOCK_MS,
    /* T-E6 (additive, Vita gfx only) */
    C_PL_DRAWS, C_MESH_LOD_DRAWS, C_MESH_LOD_SAVED, C_STREAM_CB_US, C_STREAM_LOCK_US,
    /* T-O1 occlusion culling (additive) */
    C_OCC_REFS, C_OCC_DRAWS, C_OCC_BOXES, C_OCC_US,
    /* T-SPIKE frame-cost governor (additive; gfx/gfx_governor.h; HOST from osk-sim's mock submit) */
    C_GOV_PX, C_GOV_LOD, C_GOV_CULLED, C_GOV_CULLED_TRIS, C_GOV_SCALED, C_GOV_PRED_MS, C_GOV_KEPT_MS,
    /* T-V3b / T-M2 (additive): key-build part of sort_us (Vita), per-draw blocks built (Vita; HOST: mock estimate) */
    C_SORT_PREP_US, C_BLK_BUILDS, C_INST_DRAWS, C_INST_ITEMS,
    /* T-CPU60 (additive): job workers, submit prep path (Vita: 0 serial, 1 parallel, 2 checked) + cumulative check
     * mismatches, worker-run prep chunks and game-thread join wait this frame, actor animation job time / update time */
    C_JOBS_WORKERS, C_PAR_PREP, C_PAR_MISMATCH, C_PAR_HELPER_CHUNKS, C_PAR_WAIT_US, C_ACTOR_ANIM_US, C_ACTOR_UPDATE_US,
    /* T-LODHOLE (additive): object LOD blocks hidden / partly covered (selected), LOD draws given a cell cut (world),
     * draws drawn with the cut program twin (Vita gfx; HOST mock submit) and their triangles (HOST only), exterior cells
     * whose full detail covers their LOD, drawn ready cells still streaming (LOD kept under them) */
    C_LOD_HIDDEN, C_LOD_PARTIAL, C_LOD_CUT_DRAWS, C_LOD_CUT_GFX, C_LOD_CUT_TRIS, C_LOD_CELLS_COVERED,
    C_LOD_CELLS_STREAMING, C_LOD_HOLE_CELLS,
    C_LOD_RANGE_DRAWS, C_LOD_RANGE_TRIS_SKIPPED,
    /* T-PARTICLES (additive): particle zone time, active / visible emitters, live / drawn particles, particle draw items,
     * estimated blended pixels of the drawn particles (fx/particles.h) */
    C_PTC_MS, C_PTC_EMITTERS, C_PTC_VISIBLE, C_PTC_LIVE, C_PTC_DRAWN, C_PTC_DRAWS, C_PTC_PX, C_PTC_GFX_DRAWS,
    C_PTC_RING_FAIL,
    C_GOV_PL_PX, C_GOV_PL_SHED, C_FLIPS_MISSED, C_FLIP_LATE, C_GOV_BUDGET,
    /* C2 (additive): eye adaptation exposure k x 1000, the measured screen luma x 1000 (Vita; -1000 on the host, which
     * estimates it from the view) and the point lights in view (OskFrameView.light_set_count): pumping shows here */
    C_EXP_X1000, C_LUMA_X1000, C_VIEW_LIGHTS,
    /* the particle fill budget of the frame (fx/ptc_budget.h: follows the GPU's headroom between ptc_px and ptc_px_max) */
    C_PTC_BUDGET,
    /* eye adaptation: Avg.x (the slow channel, the contrast pivot), Avg.y and the measured scene luminance, x 1000 */
    C_ADAPT_X1000, C_ADAPT_FAST_X1000, C_SCENE_LUMA_X1000,
    C_RUN_DRAWS, C_RUN_OUT_DRAWS, C_RUN_TRIS_SKIPPED,
    C_COUNT
};
static const char *const COLS[C_COUNT] = {
    "frame_ms", "cpu_ms", "hitch",
    "stream_ms", "game_ms", "env_ms", "residency_ms", "world_ms", "audio_ms", "gfx_ms", "gfx_submit_ms",
    "draw_calls", "triangles", "program_changes", "texture_changes", "visible_objects", "refs_pending",
    "cells_queued", "mesh_resident_kb", "tex_resident_kb", "terrain_resident_kb", "gpu_mem_used_kb",
    "mem_main_used_kb", "stream_read_kb", "stream_queue", "stream_stalls", "cell_heap_stalls",
    "budget_stalls", "res_failures", "alloc_failures", "gpu_alloc_failures", "draws_overflow", "gpu_us", "ub_binds", "sort_us", "draw_us", "cam_x", "cam_y", "cam_z", "track_err",
    "refs_placeholder", "refs_wait_tex", "refs_low_mip", "refs_fading", "scene_complete", "incomplete_ms",
    "gate_waiting", "res_requests", "tail_hits", "tex_upgrades", "tex_downgrades",
    "actors_ms", "combat_ms", "items_ms", "grass_ms", "quest_ms", "untracked_ms", "gpu_sampled", "gfx_wait_ms",
    "gxm_stall_ms", "gxm_stall_chunks", "stall_gpu_done", "max_chunk_us", "gpu_busy_at_submit", "programs_created",
    "program_ms", "sync_io", "sync_io_kb", "sync_io_ms", "log_block_ms",
    "pl_draws", "mesh_lod_draws", "mesh_lod_tris_saved", "stream_max_cb_us", "stream_lock_us",
    "occ_refs_culled", "occ_draws_culled", "occ_boxes", "occ_us",
    "gov_cull_px", "gov_lod_mult", "gov_culled_draws", "gov_culled_tris", "gov_scaled_draws", "gov_pred_ms",
    "gov_kept_ms", "sort_prep_us", "blk_builds", "inst_draws", "inst_items",
    "jobs_workers", "par_prep", "par_mismatch", "par_helper_chunks", "par_wait_us", "actor_anim_us", "actor_update_us",
    "lod_hidden", "lod_partial", "lod_cut_draws", "lod_cut_gfx", "lod_cut_tris", "lod_cells_covered",
    "lod_cells_streaming", "lod_hole_cells", "lod_range_draws", "lod_range_tris_skipped",
    "particles_ms", "ptc_emitters", "ptc_visible", "ptc_live", "ptc_drawn", "ptc_draws", "ptc_est_px",
    "ptc_gfx_draws", "ptc_ring_fail", "gov_pl_px", "gov_pl_shed", "flips_missed", "flip_late_us", "gov_budget_ms",
    "exposure_x1000", "screen_luma_x1000", "view_lights", "ptc_budget_px",
    "adapt_x1000", "adapt_fast_x1000", "scene_luma_x1000",
    "run_draws", "run_out_draws", "run_tris_skipped"};
/* columns written with 3 decimals (times in ms) */
static int col_is_ms(u32 c) {
    return (c <= C_GFX_SUBMIT && c != C_HITCH) || (c >= C_ACTORS && c <= C_UNTRACKED) || c == C_GFX_WAIT ||
           c == C_GXM_STALL || c == C_PROGRAM_MS || c == C_SYNC_IO_MS || c == C_LOG_BLOCK_MS || c == C_GOV_PX ||
           c == C_GOV_LOD || c == C_GOV_PRED_MS || c == C_GOV_KEPT_MS || c == C_PTC_MS;
}
/* zones reported in the JSON "zones" block (index range in the row) */
#define ZONE_FIRST C_STREAM
#define ZONE_LAST C_GFX_SUBMIT
#define COUNTER_FIRST C_DRAWS
#define COUNTER_LAST C_DRAW_US

/* T-M3 quality profile of the run */
static struct { char name[48]; f32 budget_ms, frame_dt; } s_quality = {"m1", 33.3f, 1.f / 30.f};

typedef enum Phase { PH_INIT, PH_NEXT, PH_SETTLE, PH_APPROACH, PH_RECORD, PH_DONE } Phase;

static struct {
    Phase phase;
    Route routes[MAX_ROUTES];
    u32 route_count, cur, ran, skipped;
    char out_dir[256];
    const char *label;
    OskGameSettings gs;
    /* current route */
    f32 t;            /* sim seconds in the phase */
    u32 con_done;     /* console lines of the route run so far */
    u32 frames;       /* frames simulated in the phase */
    u32 settle_frames;
    int free_enabled;
    f32 *rows;        /* capacity * C_COUNT */
    u32 capacity, rec;
    u32 seg;          /* walk mode: path progress (segment index) */
    int arrived;
    f32 arrive_t;
    f32 stuck_pos[2], stuck_t; /* walk: last position that counted as progress, seconds since */
    int blocked;               /* walk: ended early by the stuck detector */
    f32 blocked_pos[2];
    int was_interior;          /* the app's last frame was inside an interior */
    u32 cur_world, start_world; /* T-WORLD: exterior world of the last frame / of the first exterior frame */
    int travel, travel_snap;   /* waiting for an osk_app_travel; snap to the ground when it completes */
    int steer_legacy;          /* T-FLICKER: recorded free-cam frames steered with sticks (pre-fix) instead of placed */
    f32 travel_t;
    f32 err_max, err_sum;
    /* counter baselines */
    u64 bytes0, failed0, requests0;
    u32 late_hist0, res_fail0, heap_stall0;
    u32 prev_late, prev_res_fail, prev_heap_stall, prev_gpu_alloc_fail;
    u32 prev_requests, prev_tail_hits, prev_upgrades, prev_downgrades; /* T-S1 */
    u32 prev_par_helper, prev_par_wait; /* T-CPU60 */
    u32 prev_programs, prev_program_us, prev_sync_reads, prev_sync_opens; /* T-P3 */
    u64 prev_sync_bytes, prev_sync_us, prev_log_us;
    u32 route_sync0; /* T-P4: game-thread sync file calls at route start (settle / travel frames are not CSV rows) */
    u64 prev_bytes;
    u32 late_total, alloc_total;
    u32 mem_peak_kb[3];
    /* T-R2: cell settle times recorded during the route (ms) + stream counters at route start */
    u32 settle_seen, settle_n, unsettled0;
    u16 settle_ms[2048];
    OskStreamStats st0;
    /* T-P5: appear counters at route start (route-window appear + phase blocks) */
    OskWorldStats ws0;
    OskResStats rs0;
} R;

/* ------------------------------------------------------------------ parsing */
static int parse_yaw(const char *tok, f32 *out) {
    if (!strcmp(tok, "path")) { *out = YAW_PATH; return 1; }
    char *end;
    *out = strtof(tok, &end) * DEG;
    return end != tok;
}

static int parse_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *buf = (char *)malloc(FILE_MAX + 1);
    if (!buf) { fclose(f); return 0; }
    size_t n = fread(buf, 1, FILE_MAX, f);
    fclose(f);
    buf[n] = 0;
    Route *r = NULL;
    u32 line_no = 0;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line_no++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        if (r && !strncmp(line, "console ", 8)) { /* the rest of the line is the command */
            char *end;
            const f32 t = strtof(line + 8, &end);
            while (*end == ' ' || *end == '\t') end++;
            if (end != line + 8 && *end && r->con_n < 4) {
                r->con[r->con_n].t = t;
                snprintf(r->con[r->con_n].line, sizeof r->con[r->con_n].line, "%s", end);
                for (char *c = r->con[r->con_n].line; *c; c++)
                    if (*c == '\r') *c = 0;
                r->con_n++;
            } else OSK_LOGW("route: %s:%u: console T LINE (at most 4)", path, (unsigned)line_no);
            continue;
        }
        char *tok[8];
        int nt = 0;
        for (char *p = strtok(line, " \t\r"); p && nt < 8; p = strtok(NULL, " \t\r")) tok[nt++] = p;
        if (!nt) continue;
        if (!strcmp(tok[0], "route") && nt >= 2) {
            if (R.route_count == MAX_ROUTES) { OSK_LOGW("route: more than %d routes, rest ignored", MAX_ROUTES); break; }
            r = &R.routes[R.route_count++];
            memset(r, 0, sizeof *r);
            snprintf(r->name, sizeof r->name, "%s", tok[1]);
            for (char *c = r->name; *c; c++)
                if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') *c = '_';
            r->dt = 1.f / 30.f;
            r->warmup = 5.f;
            r->hour = -1.f;
            r->time_lock = 1;
            r->lookahead = 80.f;
            r->stuck_s = 3.f;
            continue;
        }
        if (!r) { OSK_LOGW("route: %s:%u: '%s' before any 'route' line", path, (unsigned)line_no, tok[0]); continue; }
        if (!strcmp(tok[0], "mode") && nt >= 2) r->free_cam = !strcmp(tok[1], "free");
        else if (!strcmp(tok[0], "dt") && nt >= 2) r->dt = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "warmup") && nt >= 2) r->warmup = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "hour") && nt >= 2) r->hour = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "time_lock") && nt >= 2) r->time_lock = !strcmp(tok[1], "on") || !strcmp(tok[1], "1");
        else if (!strcmp(tok[0], "weather") && nt >= 2) {
            r->weather = (u32)strtoul(tok[1], NULL, 16);
            r->weather_instant = nt >= 3 && !strcmp(tok[2], "instant");
        }
        else if (!strcmp(tok[0], "duration") && nt >= 2) r->duration = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "interior") && nt >= 2) r->interior = (u32)strtoul(tok[1], NULL, 16);
        else if (!strcmp(tok[0], "world") && nt >= 2) r->world = (u32)strtoul(tok[1], NULL, 16);
        else if (!strcmp(tok[0], "lookahead") && nt >= 2) r->lookahead = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "stuck") && nt >= 2) r->stuck_s = strtof(tok[1], NULL);
        else if (!strcmp(tok[0], "requires") && nt >= 2) snprintf(r->requires, sizeof r->requires, "%s", tok[1]);
        else if (!strcmp(tok[0], "wp") && nt >= 5) {
            if (r->wp_count == MAX_WP) { OSK_LOGW("route: %s: too many waypoints", r->name); continue; }
            Waypoint *w = &r->wp[r->wp_count];
            w->t = strtof(tok[1], NULL);
            w->pos[0] = strtof(tok[2], NULL);
            w->pos[1] = strtof(tok[3], NULL);
            w->pos[2] = !strcmp(tok[4], "ground") ? Z_GROUND : strtof(tok[4], NULL);
            w->yaw = YAW_PATH;
            w->pitch = 0;
            if (nt >= 6 && !parse_yaw(tok[5], &w->yaw)) w->yaw = YAW_PATH;
            if (nt >= 7) w->pitch = strtof(tok[6], NULL) * DEG;
            if (r->wp_count && w->t <= r->wp[r->wp_count - 1].t) {
                OSK_LOGW("route: %s:%u: waypoint times must increase", path, (unsigned)line_no);
                continue;
            }
            r->wp_count++;
        } else {
            OSK_LOGW("route: %s:%u: unknown directive '%s'", path, (unsigned)line_no, tok[0]);
        }
    }
    free(buf);
    /* drop routes without waypoints */
    u32 kept = 0;
    for (u32 i = 0; i < R.route_count; i++) {
        Route *q = &R.routes[i];
        if (!q->wp_count) { OSK_LOGW("route: %s has no waypoints, ignored", q->name); continue; }
        if (q->duration <= 0) q->duration = q->wp[q->wp_count - 1].t;
        if (q->duration <= 0) q->duration = 10.f;
        if (q->dt < 0 || q->dt > 0.1f) q->dt = 1.f / 30.f;
        /* T-M3: the default 30 Hz step follows the quality profile's frame rate (same seconds, more frames) */
        if (fabsf(q->dt - 1.f / 30.f) < 1e-4f && fabsf(s_quality.frame_dt - 1.f / 30.f) > 1e-4f) q->dt = s_quality.frame_dt;
        if (q->lookahead < 16.f) q->lookahead = 16.f;
        if (kept != i) R.routes[kept] = *q;
        kept++;
    }
    R.route_count = kept;
    return 1;
}

#ifdef __vita__
static int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}
#endif

/* Features a route may `require`. Add a name here when the app gains the hook it needs. */
static int has_feature(const char *name) {
    return !strcmp(name, "interior") || /* T-P2: interior routes via osk_app_travel ("interior CELL") */
           !strcmp(name, "world");      /* T-WORLD: routes in other exterior worldspaces ("world WRLD") */
}

static void detect_label(void) {
#ifdef __vita__
    char p[300];
    snprintf(p, sizeof p, "%sbench_predicted", osk_data_root());
    if (file_exists(p)) { R.label = "PREDICTED"; return; }
    snprintf(p, sizeof p, "%sbench_emulator", osk_data_root());
    if (file_exists(p)) { R.label = "EMULATOR"; return; }
    /* Homebrew on a retail Vita runs under taiHEN; Vita3K has no tai config. */
    if (file_exists("ur0:tai/config.txt") || file_exists("ux0:tai/config.txt")) { R.label = "HARDWARE"; return; }
    R.label = "UNVERIFIED";
#else
    R.label = "HOST";
#endif
}

static int load_routes(void) {
    char path[300];
#ifdef __vita__
    snprintf(path, sizeof path, "%sroute.txt", osk_data_root());
    snprintf(R.out_dir, sizeof R.out_dir, "%s", osk_data_root());
    const char *only = NULL;
#else
    const char *env = getenv("OSK_ROUTE");
    if (!env || !*env) return 0;
    snprintf(path, sizeof path, "%s", env);
    const char *out = getenv("OSK_ROUTE_OUT");
    if (out && *out) snprintf(R.out_dir, sizeof R.out_dir, "%s%s", out, out[strlen(out) - 1] == '/' ? "" : "/");
    const char *only = getenv("OSK_ROUTE_ONLY");
#endif
    if (!parse_file(path)) return 0;
    if (only && *only) {
        u32 kept = 0;
        for (u32 i = 0; i < R.route_count; i++)
            if (!strcmp(R.routes[i].name, only)) R.routes[kept++] = R.routes[i];
        R.route_count = kept;
    }
    detect_label();
#ifdef __vita__
    {
        char sp[300];
        snprintf(sp, sizeof sp, "%sroute_steer_legacy.txt", osk_data_root());
        FILE *sf = fopen(sp, "rb");
        if (sf) { R.steer_legacy = 1; fclose(sf); }
    }
#else
    { const char *sl = getenv("OSK_ROUTE_STEER_LEGACY"); R.steer_legacy = sl && *sl == '1'; }
#endif
    if (R.steer_legacy) OSK_LOGI("route: free-cam stick steering (legacy)");
    osk_game_settings_defaults(&R.gs);
    R.gs.stick_y_down_positive = 0; /* as app.c */
    R.gs.btn_sprint = 0x2000;       /* as app.c combat mapping (G1): CIRCLE sprints, L blocks */
    OSK_LOGI("route: %s: %u route(s), label %s, output %s", path, (unsigned)R.route_count, R.label,
             R.out_dir[0] ? R.out_dir : "./");
    return R.route_count > 0;
}

/* ------------------------------------------------------------------ path evaluation */
static f32 wrap_pi(f32 a) {
    a = fmodf(a + PI_F, 2 * PI_F);
    if (a < 0) a += 2 * PI_F;
    return a - PI_F;
}

/* Position at time t (linear between waypoints, clamped). */
static void path_pos(const Route *r, f32 t, f32 out[3]) {
    const Waypoint *w = r->wp;
    if (r->wp_count == 1 || t <= w[0].t) { memcpy(out, w[0].pos, 12); return; }
    for (u32 i = 1; i < r->wp_count; i++) {
        if (t <= w[i].t) {
            f32 u = (t - w[i - 1].t) / (w[i].t - w[i - 1].t);
            for (int k = 0; k < 3; k++) out[k] = w[i - 1].pos[k] + (w[i].pos[k] - w[i - 1].pos[k]) * u;
            return;
        }
    }
    memcpy(out, w[r->wp_count - 1].pos, 12);
}

/* Look direction at time t. Explicit yaw/pitch interpolate (shortest arc); "path" faces the motion
 * over the next second (or keeps the last explicit/segment direction when stationary). */
static void path_look(const Route *r, f32 t, f32 *yaw, f32 *pitch) {
    const Waypoint *w = r->wp;
    u32 i = 1;
    while (i < r->wp_count && t > w[i].t) i++;
    const Waypoint *a = &w[i - 1 < r->wp_count ? i - 1 : r->wp_count - 1];
    const Waypoint *b = i < r->wp_count ? &w[i] : a;
    if (t <= w[0].t) { a = b = &w[0]; }
    f32 u = (b != a && b->t > a->t) ? (t - a->t) / (b->t - a->t) : 0;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    *pitch = a->pitch + (b->pitch - a->pitch) * u;
    if (a->yaw != YAW_PATH && b->yaw != YAW_PATH) {
        *yaw = wrap_pi(a->yaw + wrap_pi(b->yaw - a->yaw) * u);
        return;
    }
    f32 p0[3], p1[3];
    path_pos(r, t, p0);
    path_pos(r, t + 1.f, p1);
    f32 dx = p1[0] - p0[0], dy = p1[1] - p0[1], dz = p1[2] - p0[2];
    f32 h = sqrtf(dx * dx + dy * dy);
    if (h < 1.f) { /* stationary: face along the route's first moving segment */
        for (u32 k = 1; k < r->wp_count; k++) {
            dx = r->wp[k].pos[0] - r->wp[k - 1].pos[0];
            dy = r->wp[k].pos[1] - r->wp[k - 1].pos[1];
            if (dx * dx + dy * dy > 1.f) break;
        }
        *yaw = atan2f(dx, dy);
        return;
    }
    *yaw = atan2f(dx, dy);
    if (r->free_cam && a->yaw == YAW_PATH && r->wp[0].pos[2] > -1e9f) *pitch = atan2f(dz, h) + *pitch;
}

/* ------------------------------------------------------------------ stick model (camera.c look_curve) */
static f32 curve(f32 v) {
    const OskGameSettings *s = &R.gs;
    f32 a = fabsf(v);
    if (!(a > s->stick_deadzone)) return 0;
    a = (a - s->stick_deadzone) / (1.0f - s->stick_deadzone);
    if (a > 1) a = 1;
    a = powf(a, s->look_response);
    return v < 0 ? -a : a;
}
/* Stick value whose curve() output is `a` (|a| <= 1). */
static f32 inv_curve(f32 a) {
    const OskGameSettings *s = &R.gs;
    if (a > 1) a = 1;
    if (a < -1) a = -1;
    f32 m = fabsf(a);
    if (m < 1e-6f) return 0;
    f32 v = s->stick_deadzone + (1.0f - s->stick_deadzone) * powf(m, 1.0f / s->look_response);
    if (v > 1) v = 1;
    return a < 0 ? -v : v;
}

static void cam_angles(const OskFrameView *v, f32 *yaw, f32 *pitch) {
    /* view row 2 = -forward (camera.c osk_camera_frame_view) */
    f32 fx = -v->view[8], fy = -v->view[9], fz = -v->view[10];
    *yaw = atan2f(fx, fy);
    *pitch = asinf(fz < -1 ? -1 : fz > 1 ? 1 : fz);
}

/* Right stick that turns the camera from (yaw,pitch) to (ty,tp) in one step of dt (rate limited).
 * Returns the predicted angles after the step. */
static void steer_look(OskInput *in, f32 dt, f32 yaw, f32 pitch, f32 ty, f32 tp, f32 *ny, f32 *np) {
    const OskGameSettings *s = &R.gs;
    if (dt <= 0) { *ny = yaw; *np = pitch; return; }
    f32 ax = wrap_pi(ty - yaw) / (s->look_speed_x * dt);
    f32 ay = (tp - pitch) / (s->look_speed_y * dt);
    if (s->invert_y) ay = -ay;
    in->rx = inv_curve(ax);
    in->ry = inv_curve(ay);
    *ny = wrap_pi(yaw + curve(in->rx) * s->look_speed_x * dt);
    f32 cy = curve(in->ry);
    if (s->invert_y) cy = -cy;
    *np = pitch + cy * s->look_speed_y * dt;
    if (*np > s->pitch_limit) *np = s->pitch_limit;
    if (*np < -s->pitch_limit) *np = -s->pitch_limit;
}

/* Free camera: sticks + L/R/CROSS that move cam from `pos` to `target` in one step (camera.c
 * osk_camera_free_move with the post-look angles). */
static void steer_free(OskInput *in, f32 dt, const f32 pos[3], const f32 target[3], f32 yaw, f32 pitch) {
    const OskGameSettings *s = &R.gs;
    f32 d[3] = {target[0] - pos[0], target[1] - pos[1], target[2] - pos[2]};
    f32 len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dt <= 0 || len < 0.01f) return;
    f32 sy = sinf(yaw), cy = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    f32 fwd[3] = {sy * cp, cy * cp, sp}, right[3] = {cy, -sy, 0};
    f32 best = 1e30f, bx = 0, by = 0;
    int bz = 0, bfast = 0;
    for (int fast = 0; fast <= 1; fast++) {
        f32 step = s->free_speed * (fast ? s->free_fast_mult : 1.f) * dt;
        for (int z = -1; z <= 1; z++) {
            f32 r[3] = {d[0], d[1], d[2] - (f32)z * step};
            f32 y = (r[0] * fwd[0] + r[1] * fwd[1] + r[2] * fwd[2]) / step;
            f32 x = (r[0] * right[0] + r[1] * right[1]) / step;
            y = y > 1 ? 1 : y < -1 ? -1 : y;
            x = x > 1 ? 1 : x < -1 ? -1 : x;
            f32 e[3];
            for (int k = 0; k < 3; k++) e[k] = r[k] - (fwd[k] * y + right[k] * x) * step;
            f32 err = e[0] * e[0] + e[1] * e[1] + e[2] * e[2];
            if (err < best - 1e-3f) { best = err; bx = x; by = y; bz = z; bfast = fast; }
        }
    }
    in->lx = inv_curve(bx);
    in->ly = inv_curve(by); /* stick_y_down_positive = 0 in the app */
    if (bfast) in->buttons |= s->btn_free_fast;
    if (bz > 0) in->buttons |= s->btn_free_up;
    if (bz < 0) in->buttons |= s->btn_free_down;
}

/* Walk mode: path following by projection (collision makes exact timing impossible). Returns the
 * distance of the player from the path. */
static f32 steer_walk(const Route *r, OskInput *in, const f32 p[3], f32 new_yaw, f32 *look_yaw) {
    const OskGameSettings *s = &R.gs;
    const Waypoint *w = r->wp;
    if (r->wp_count < 2) { /* stand still */
        if (!R.arrived) { R.arrived = 1; R.arrive_t = R.t; }
        return 0;
    }
    /* advance the segment while the player is past its end */
    f32 dist = 0, proj[2] = {w[0].pos[0], w[0].pos[1]};
    for (;;) {
        u32 i = R.seg;
        const f32 *a = w[i].pos, *b = w[i + 1].pos;
        f32 ex = b[0] - a[0], ey = b[1] - a[1], l2 = ex * ex + ey * ey;
        f32 u = l2 > 0 ? ((p[0] - a[0]) * ex + (p[1] - a[1]) * ey) / l2 : 1;
        if (u > 1 && R.seg + 2 < r->wp_count) { R.seg++; continue; }
        if (u < 0) u = 0;
        if (u > 1) u = 1;
        proj[0] = a[0] + ex * u;
        proj[1] = a[1] + ey * u;
        dist = sqrtf((p[0] - proj[0]) * (p[0] - proj[0]) + (p[1] - proj[1]) * (p[1] - proj[1]));
        break;
    }
    /* carrot `lookahead` units ahead of the projection along the polyline. Short: with static
     * collision a long carrot cuts corners into walls (riverwood_walk stuck at 200, T-P2). */
    f32 carrot[2] = {proj[0], proj[1]}, left = r->lookahead;
    for (u32 i = R.seg; i + 1 < r->wp_count && left > 0; i++) {
        const f32 *b = w[i + 1].pos;
        f32 ex = b[0] - carrot[0], ey = b[1] - carrot[1], l = sqrtf(ex * ex + ey * ey);
        if (l >= left) { carrot[0] += ex / l * left; carrot[1] += ey / l * left; left = 0; }
        else { carrot[0] = b[0]; carrot[1] = b[1]; left -= l; }
    }
    const f32 *end = w[r->wp_count - 1].pos;
    f32 to_end = sqrtf((end[0] - p[0]) * (end[0] - p[0]) + (end[1] - p[1]) * (end[1] - p[1]));
    if (R.seg + 2 >= r->wp_count && to_end < 48.f) {
        if (!R.arrived) { R.arrived = 1; R.arrive_t = R.t; }
        return dist;
    }
    f32 dx = carrot[0] - p[0], dy = carrot[1] - p[1], l = sqrtf(dx * dx + dy * dy);
    if (l < 1.f) return dist;
    dx /= l;
    dy /= l;
    *look_yaw = atan2f(dx, dy);
    /* gait from the segment's scheduled speed */
    const Waypoint *a = &w[R.seg], *b = &w[R.seg + 1];
    f32 sx = b->pos[0] - a->pos[0], syy = b->pos[1] - a->pos[1];
    f32 speed = sqrtf(sx * sx + syy * syy) / (b->t - a->t);
    f32 mag = speed > 200.f ? 1.f : 0.5f;
    if (speed > 435.f) in->buttons |= s->btn_sprint;
    f32 fy = sinf(new_yaw), fc = cosf(new_yaw);
    in->ly = (dx * fy + dy * fc) * mag;  /* forward = (sin yaw, cos yaw) */
    in->lx = (dx * fc - dy * fy) * mag;  /* right   = (cos yaw, -sin yaw) */
    return dist;
}

/* ------------------------------------------------------------------ recording */
static f32 zone(const char *n) { return osk_prof_zone_last_ms(n); }

static void counters_baseline(void) {
    const OskWorldStats *w = osk_world_stats();
    const OskStreamStats *st = w ? w->stream : NULL;
    const OskResStats *rs = w ? w->res : NULL;
    u32 late = 0;
    if (st) for (u32 b = LATE_BUCKET; b < OSK_STREAM_LAT_BUCKETS; b++) late += st->latency_hist[b];
    R.prev_late = late;
    R.prev_bytes = st ? st->bytes_total : 0;
    R.prev_res_fail = rs ? rs->failures : 0;
    R.prev_gpu_alloc_fail = rs ? rs->gpu_alloc_failures : 0;
    R.prev_heap_stall = w ? w->cell_heap_stalls : 0;
    R.bytes0 = R.prev_bytes;
    R.failed0 = st ? st->failed_total : 0;
    R.requests0 = st ? st->requests_total : 0;
    R.late_total = R.alloc_total = 0;
    memset(R.mem_peak_kb, 0, sizeof R.mem_peak_kb);
    R.settle_seen = w ? w->cell_settle_events : 0; /* T-R2 */
    R.settle_n = 0;
    R.unsettled0 = w ? w->cell_unload_unsettled : 0;
    if (st) R.st0 = *st;
    else memset(&R.st0, 0, sizeof R.st0);
    if (w) R.ws0 = *w; /* T-P5 */
    else memset(&R.ws0, 0, sizeof R.ws0);
    if (rs) R.rs0 = *rs;
    else memset(&R.rs0, 0, sizeof R.rs0);
    { /* T-P3 cumulative counters */
        const OskFileSyncStats *fs = osk_file_game_thread_stats();
        R.prev_sync_reads = fs->reads;
        R.prev_sync_opens = fs->opens;
        R.prev_sync_bytes = fs->bytes;
        R.prev_sync_us = fs->us;
        R.prev_log_us = osk_log_stats()->blocking_us;
#ifdef __vita__
        const OskGfxExtraStats *gx = osk_gfx_extra_stats();
        if (gx) { R.prev_programs = gx->programs_created; R.prev_program_us = gx->program_us; }
#endif
    }
}

/* T-SPIKE: HOST (osk-sim) renderer counters for the frame just built, from the mock submit (the Vita build reads gfx). */
static struct { int set; u32 draws, tris, blk_builds, inst_draws, inst_items, gpu_kb, cut_draws, cut_tris, range_draws, range_skipped; OskGovStats gov; } s_host_submit;
void osk_route_set_host_gpu_kb(u32 kb) { s_host_submit.gpu_kb = kb; }
void osk_route_set_host_lod_ranges(u32 draws, u32 skipped) { s_host_submit.range_draws = draws; s_host_submit.range_skipped = skipped; }
void osk_route_set_host_lod_cut(u32 draws, u32 tris) { s_host_submit.cut_draws = draws, s_host_submit.cut_tris = tris; }

void osk_route_set_quality(const char *name, f32 budget_ms, f32 frame_dt) {
    snprintf(s_quality.name, sizeof s_quality.name, "%s", name && *name ? name : "m1");
    if (budget_ms > 0.f) s_quality.budget_ms = budget_ms;
    if (frame_dt > 0.f && frame_dt <= 0.1f) s_quality.frame_dt = frame_dt;
}
void osk_route_set_host_blocks(u32 blk_builds, u32 inst_draws, u32 inst_items) {
    s_host_submit.blk_builds = blk_builds;
    s_host_submit.inst_draws = inst_draws;
    s_host_submit.inst_items = inst_items;
}
void osk_route_set_host_submit(u32 draws, u32 tris, const OskGovStats *gov) {
    s_host_submit.set = 1;
    s_host_submit.draws = draws;
    s_host_submit.tris = tris;
    if (gov) s_host_submit.gov = *gov;
    else memset(&s_host_submit.gov, 0, sizeof s_host_submit.gov);
}

static void put_gov(f32 *row, const OskGovStats *g) {
    row[C_GOV_PX] = g->cull_px;
    row[C_GOV_LOD] = g->lod_mult;
    row[C_GOV_CULLED] = (f32)g->culled_draws;
    row[C_GOV_CULLED_TRIS] = (f32)g->culled_tris;
    row[C_GOV_SCALED] = (f32)g->scaled_draws;
    row[C_GOV_PRED_MS] = g->pred_ms;
    row[C_GOV_KEPT_MS] = g->kept_ms;
    row[C_GOV_PL_PX] = g->pl_px;
    row[C_GOV_PL_SHED] = (f32)g->pl_shed;
}

static void record(const OskAppFrame *prev, f32 track_err) {
    if (R.rec >= R.capacity) return;
    f32 *row = &R.rows[(size_t)R.rec * C_COUNT];
    memset(row, 0, sizeof(f32) * C_COUNT);
    const OskWorldStats *w = osk_world_stats();
    const OskStreamStats *st = w ? w->stream : NULL;
    const OskResStats *rs = w ? w->res : NULL;
    row[C_FRAME_MS] = osk_prof_last_frame_ms();
    {
        f32 ex[6];
        osk_app_exposure_probe(ex);
        row[C_EXP_X1000] = ex[0] * 1000.f;
        row[C_LUMA_X1000] = ex[1] * 1000.f;
        row[C_VIEW_LIGHTS] = ex[2];
        row[C_ADAPT_X1000] = ex[3] * 1000.f;
        row[C_ADAPT_FAST_X1000] = ex[4] * 1000.f;
        row[C_SCENE_LUMA_X1000] = ex[5] * 1000.f;
    }
    row[C_HITCH] = (f32)osk_prof_last_was_hitch();
    row[C_STREAM] = zone("stream");
    if (st) { /* T-P4: what a stream-zone spike was (one slow callback or a lock wait) */
        row[C_STREAM_CB_US] = (f32)st->last_pump_max_cb_us;
        row[C_STREAM_LOCK_US] = (f32)st->last_pump_lock_us;
    }
    row[C_GAME] = zone("game");
    row[C_ENV] = zone("env");
    row[C_RESIDENCY] = zone("residency");
    row[C_WORLD] = zone("world");
    row[C_AUDIO] = zone("audio");
    row[C_GFX] = zone("gfx");
    f32 sim = zone("frame_sim");
    /* no frame_sim zone (osk-sim): the profiler's frame begin..end, which wraps exactly osk_app_frame
     * there (the old zone sum missed the actors/quest zones) */
    if (sim <= 0) sim = osk_prof_last_cpu_ms();
    if (sim <= 0) sim = row[C_STREAM] + row[C_GAME] + row[C_RESIDENCY] + row[C_WORLD] + row[C_AUDIO];
    row[C_CPU_MS] = sim + row[C_GFX];
    if (w) {
        row[C_DRAWS] = (f32)w->draws;
        row[C_VISIBLE] = (f32)w->refs_visible;
        row[C_REFS_PENDING] = (f32)w->refs_pending;
        row[C_CELLS_QUEUED] = (f32)w->cells_detail_queued;
        row[C_DRAWS_OVERFLOW] = (f32)w->draws_overflow;
        u32 hs = w->cell_heap_stalls;
        row[C_CELL_HEAP_STALLS] = (f32)(hs - R.prev_heap_stall);
        R.prev_heap_stall = hs;
        row[C_REFS_PLACEHOLDER] = (f32)w->refs_placeholder;
        row[C_REFS_WAIT_TEX] = (f32)w->refs_wait_tex;
        row[C_REFS_LOW_MIP] = (f32)w->refs_low_mip;
        row[C_REFS_FADING] = (f32)w->refs_fading;
        row[C_OCC_REFS] = (f32)w->occ_refs_culled;
        row[C_OCC_DRAWS] = (f32)w->occ_draws_culled;
        row[C_OCC_BOXES] = (f32)w->occ_boxes_used;
        row[C_OCC_US] = (f32)w->occ_us;
        row[C_SCENE_COMPLETE] = (f32)w->scene_complete;
        row[C_INCOMPLETE_MS] = (f32)w->incomplete_ms;
        row[C_LOD_HIDDEN] = (f32)w->lod_hidden; /* T-LODHOLE */
        row[C_LOD_PARTIAL] = (f32)w->lod_partial;
        row[C_LOD_CUT_DRAWS] = (f32)w->lod_cut_draws;
        row[C_LOD_CELLS_COVERED] = (f32)w->lod_cells_covered;
        row[C_LOD_CELLS_STREAMING] = (f32)w->lod_cells_streaming;
        row[C_LOD_HOLE_CELLS] = (f32)w->lod_hole_cells;
    }
    { /* T-PARTICLES */
        const OskParticlesStats *ps = osk_particles_stats();
        row[C_PTC_MS] = zone("particles");
        row[C_PTC_EMITTERS] = (f32)ps->active;
        row[C_PTC_VISIBLE] = (f32)ps->visible;
        row[C_PTC_LIVE] = (f32)ps->live;
        row[C_PTC_DRAWN] = (f32)ps->drawn;
        row[C_PTC_DRAWS] = (f32)ps->draws;
        row[C_PTC_PX] = ps->est_px;
        row[C_PTC_BUDGET] = ps->budget_px;
    }
#ifdef __vita__
    const OskRenderStats *g = osk_gfx_stats();
    if (g) {
        row[C_DRAWS] = (f32)g->draw_calls;
        row[C_TRIS] = (f32)g->triangles;
        row[C_PROG] = (f32)g->program_changes;
        row[C_TEX] = (f32)g->texture_changes;
        row[C_GPU_KB] = (f32)g->gpu_mem_used_kb;
        row[C_GFX_SUBMIT] = g->cpu_submit_ms;
        row[C_GPU_US] = g->gpu_frame_ms > 0 ? g->gpu_frame_ms * 1000.f : 0;
        /* the gfx zone includes waiting for a free display buffer (vsync): count submit only */
        row[C_CPU_MS] = sim + g->cpu_submit_ms;
        if (osk_gfx_rt_on()) { /* T-RT: two threads side by side: the longer one, without the game thread's wait */
            u32 busy, wait;
            osk_gfx_rt_times(&busy, &wait);
            const f32 game = sim - (f32)wait * 1e-3f;
            row[C_CPU_MS] = game > g->cpu_submit_ms ? game : g->cpu_submit_ms;
        }
    }
    const OskGfxExtraStats *gx = osk_gfx_extra_stats(); /* E4: material UB rebinds, submit split timers */
    if (gx) {
        row[C_UB_BINDS] = (f32)gx->ub_binds;
        row[C_SORT_US] = (f32)gx->sort_us;
        row[C_DRAW_US] = (f32)gx->draw_us;
        row[C_SORT_PREP_US] = (f32)gx->prep_us; /* T-V3b */
        row[C_BLK_BUILDS] = (f32)gx->blk_builds;
        row[C_INST_DRAWS] = (f32)gx->inst_draws; /* T-M2 */
        row[C_INST_ITEMS] = (f32)gx->inst_items;
        row[C_PAR_PREP] = (f32)gx->par_prep; /* T-CPU60 */
        row[C_PAR_MISMATCH] = (f32)gx->par_mismatch;
        {
            static u32 prev_missed;
            row[C_FLIPS_MISSED] = (f32)(gx->flips_missed - prev_missed);
            prev_missed = gx->flips_missed;
            row[C_FLIP_LATE] = (f32)gx->flip_late_us;
            row[C_GOV_BUDGET] = gx->gov_budget_ms;
        }
        row[C_PL_DRAWS] = (f32)gx->pl_draws;                                   /* T-E6 */
        row[C_MESH_LOD_DRAWS] = (f32)(gx->mesh_lod_draws[0] + gx->mesh_lod_draws[1]);
        row[C_MESH_LOD_SAVED] = (f32)gx->mesh_lod_tris_saved;
        row[C_LOD_RANGE_DRAWS] = (f32)gx->lod_range_draws;
        row[C_LOD_RANGE_TRIS_SKIPPED] = (f32)gx->lod_range_tris_skipped;
        row[C_RUN_DRAWS] = (f32)gx->run_draws;
        row[C_RUN_OUT_DRAWS] = (f32)gx->run_out_draws;
        row[C_RUN_TRIS_SKIPPED] = (f32)gx->run_tris_skipped;
        row[C_LOD_CUT_GFX] = (f32)gx->lod_cut_draws; /* T-LODHOLE */
        row[C_PTC_GFX_DRAWS] = (f32)gx->particle_draws; /* T-PARTICLES: instanced draws the renderer submitted */
        row[C_PTC_RING_FAIL] = (f32)gx->particle_ring_fail;
        put_gov(row, &gx->gov); /* T-SPIKE */
    }
#else
    if (s_host_submit.set) { /* T-SPIKE: HOST draws/triangles = mock submit (actual draws, after LOD + governor) */
        row[C_DRAWS] = (f32)s_host_submit.draws;
        row[C_TRIS] = (f32)s_host_submit.tris;
        row[C_BLK_BUILDS] = (f32)s_host_submit.blk_builds;
        row[C_INST_DRAWS] = (f32)s_host_submit.inst_draws;
        row[C_INST_ITEMS] = (f32)s_host_submit.inst_items;
        if (s_host_submit.gpu_kb) row[C_GPU_KB] = (f32)s_host_submit.gpu_kb; /* T-VMEM pool model (OSK_GPU_POOLS) */
        row[C_LOD_CUT_GFX] = (f32)s_host_submit.cut_draws; /* T-LODHOLE */
        row[C_LOD_CUT_TRIS] = (f32)s_host_submit.cut_tris;
        row[C_LOD_RANGE_DRAWS] = (f32)s_host_submit.range_draws;
        row[C_LOD_RANGE_TRIS_SKIPPED] = (f32)s_host_submit.range_skipped;
        put_gov(row, &s_host_submit.gov);
    }
#endif
    if (rs) {
        row[C_MESH_KB] = (f32)(rs->type[OSK_RES_MESH].resident_bytes >> 10);
        row[C_TEX_KB] = (f32)(rs->type[OSK_RES_TEXTURE].resident_bytes >> 10);
        row[C_TERRAIN_KB] = (f32)(rs->type[OSK_RES_TERRAIN].resident_bytes >> 10);
        for (int k = 0; k < 3; k++)
            if ((u32)row[C_MESH_KB + k] > R.mem_peak_kb[k]) R.mem_peak_kb[k] = (u32)row[C_MESH_KB + k];
        row[C_BUDGET_STALLS] = (f32)rs->budget_stalls;
        u32 f = rs->failures;
        row[C_RES_FAIL] = (f32)(f - R.prev_res_fail);
        R.prev_res_fail = f;
        u32 ga = rs->gpu_alloc_failures;
        row[C_GPU_ALLOC_FAIL] = (f32)(ga - R.prev_gpu_alloc_fail);
        R.prev_gpu_alloc_fail = ga;
        row[C_GATE_WAITING] = (f32)rs->gate_waiting;
        row[C_RES_REQUESTS] = (f32)(rs->requests_issued - R.prev_requests);
        R.prev_requests = rs->requests_issued;
        row[C_TAIL_HITS] = (f32)(rs->tail_hits - R.prev_tail_hits);
        R.prev_tail_hits = rs->tail_hits;
        row[C_TEX_UPGRADES] = (f32)(rs->tex_upgrades - R.prev_upgrades);
        R.prev_upgrades = rs->tex_upgrades;
        row[C_TEX_DOWNGRADES] = (f32)(rs->tex_downgrades - R.prev_downgrades);
        R.prev_downgrades = rs->tex_downgrades;
    }
    /* alloc_failures: memory that was needed and not available this frame = world cell heap full
     * (OSKC load deferred) + draw list overflow + renderer heap allocations that failed although the
     * residency budget allowed them (gpu_alloc_failures, OskResStats, T-P2). */
    row[C_ALLOC_FAIL] = row[C_CELL_HEAP_STALLS] + (row[C_DRAWS_OVERFLOW] > 0 ? 1.f : 0.f) + row[C_GPU_ALLOC_FAIL];
    R.alloc_total += (u32)row[C_ALLOC_FAIL];
    row[C_MAIN_KB] = (f32)(osk_mem_total_used() >> 10);
    { /* T-CPU60 */
        OskJobsParStats ps;
        osk_jobs_par_stats(&ps);
        row[C_JOBS_WORKERS] = (f32)osk_jobs_worker_count();
        row[C_PAR_HELPER_CHUNKS] = (f32)(ps.helper_chunks - R.prev_par_helper);
        row[C_PAR_WAIT_US] = (f32)(ps.wait_us - R.prev_par_wait);
        R.prev_par_helper = ps.helper_chunks;
        R.prev_par_wait = ps.wait_us;
        const OskActorStats *as = osk_actors_stats();
        if (as) {
            row[C_ACTOR_ANIM_US] = (f32)as->anim_us;
            row[C_ACTOR_UPDATE_US] = (f32)as->update_us;
        }
    }
    if (st) {
        row[C_STREAM_KB] = (f32)((st->bytes_total - R.prev_bytes) >> 10);
        R.prev_bytes = st->bytes_total;
        row[C_STREAM_QUEUE] = (f32)(st->queued + st->in_flight);
        u32 late = 0;
        for (u32 b = LATE_BUCKET; b < OSK_STREAM_LAT_BUCKETS; b++) late += st->latency_hist[b];
        row[C_STREAM_STALLS] = (f32)(late - R.prev_late);
        R.late_total += late - R.prev_late;
        R.prev_late = late;
    }
    if (w) { /* T-R2: drain the world's cell settle ring (last 32 values) */
        u32 ev = w->cell_settle_events;
        if (ev - R.settle_seen > 32u) R.settle_seen = ev - 32u;
        for (; R.settle_seen != ev; R.settle_seen++)
            if (R.settle_n < OSK_ARRAY_COUNT(R.settle_ms)) R.settle_ms[R.settle_n++] = w->cell_settle_ring[R.settle_seen % 32u];
    }
    if (prev) {
        row[C_CAM_X] = prev->view.cam_pos[0];
        row[C_CAM_Y] = prev->view.cam_pos[1];
        row[C_CAM_Z] = prev->view.cam_pos[2];
    }
    { /* T-P3 hitch attribution */
        row[C_ACTORS] = zone("actors");
        row[C_COMBAT] = zone("combat");
        row[C_ITEMS] = zone("items");
        row[C_GRASS] = zone("grass");
        row[C_QUEST] = zone("quest");
        f32 zsum = row[C_STREAM] + row[C_GAME] + row[C_RESIDENCY] + row[C_WORLD] + row[C_AUDIO] + row[C_ACTORS] +
                   row[C_COMBAT] + row[C_ITEMS] + row[C_GRASS] + row[C_QUEST] + row[C_PTC_MS]; /* env is nested in game */
        row[C_UNTRACKED] = sim > zsum ? sim - zsum : 0.f;
        row[C_GPU_SAMPLED] = row[C_GPU_US] > 0 ? 1.f : 0.f;
#ifdef __vita__
        const OskGfxExtraStats *gx3 = osk_gfx_extra_stats();
        if (gx3) {
            row[C_GFX_WAIT] = (f32)(gx3->wait_begin_us + gx3->wait_end_us) * 1e-3f;
            row[C_GXM_STALL] = (f32)gx3->stall_us * 1e-3f;
            row[C_GXM_STALL_CHUNKS] = (f32)gx3->stall_chunks;
            row[C_STALL_GPU_DONE] = (f32)gx3->stall_gpu_done;
            row[C_MAX_CHUNK_US] = (f32)gx3->max_chunk_us;
            row[C_GPU_BUSY_AT_SUBMIT] = (f32)gx3->gpu_busy_at_submit;
            row[C_PROGRAMS] = (f32)(gx3->programs_created - R.prev_programs);
            row[C_PROGRAM_MS] = (f32)(gx3->program_us - R.prev_program_us) * 1e-3f;
            R.prev_programs = gx3->programs_created;
            R.prev_program_us = gx3->program_us;
        }
#endif
        const OskFileSyncStats *fs = osk_file_game_thread_stats();
        row[C_SYNC_IO] = (f32)((fs->reads - R.prev_sync_reads) + (fs->opens - R.prev_sync_opens));
        row[C_SYNC_IO_KB] = (f32)((fs->bytes - R.prev_sync_bytes) >> 10);
        row[C_SYNC_IO_MS] = (f32)(fs->us - R.prev_sync_us) * 1e-3f;
        R.prev_sync_reads = fs->reads;
        R.prev_sync_opens = fs->opens;
        R.prev_sync_bytes = fs->bytes;
        R.prev_sync_us = fs->us;
        const OskLogStats *ls = osk_log_stats();
        row[C_LOG_BLOCK_MS] = (f32)(ls->blocking_us - R.prev_log_us) * 1e-3f;
        R.prev_log_us = ls->blocking_us;
    }
    row[C_TRACK_ERR] = track_err;
    if (track_err > R.err_max) R.err_max = track_err;
    R.err_sum += track_err;
    R.rec++;
}

static int cmp_f32(const void *a, const void *b) {
    f32 x = *(const f32 *)a, y = *(const f32 *)b;
    return x < y ? -1 : x > y;
}

typedef struct Stats { f32 avg, p50, p95, p99, min, max, low1, low01; u32 hitches; } Stats;

/* Same definitions as engine/core/profile.c and bench/host/bench_compare.py: median of the two
 * middle values, nearest-rank p95/p99, low = mean of the slowest 1% / 0.1% (at least one frame),
 * hitch = frame > 1.5 x median. */
static void stats_of(u32 col, f32 *scratch, Stats *s) {
    u32 n = R.rec;
    memset(s, 0, sizeof *s);
    if (!n) return;
    double sum = 0;
    for (u32 i = 0; i < n; i++) { scratch[i] = R.rows[(size_t)i * C_COUNT + col]; sum += scratch[i]; }
    qsort(scratch, n, sizeof *scratch, cmp_f32);
    s->avg = (f32)(sum / n);
    s->p50 = (n & 1) ? scratch[n / 2] : 0.5f * (scratch[n / 2 - 1] + scratch[n / 2]);
    s->p95 = scratch[(n * 95 + 99) / 100 - 1];
    s->p99 = scratch[(n * 99 + 99) / 100 - 1];
    s->min = scratch[0];
    s->max = scratch[n - 1];
    u32 k1 = (n + 99) / 100, k01 = (n + 999) / 1000;
    double a = 0, b = 0;
    for (u32 i = 0; i < k1; i++) a += scratch[n - 1 - i];
    for (u32 i = 0; i < k01; i++) b += scratch[n - 1 - i];
    s->low1 = (f32)(a / k1);
    s->low01 = (f32)(b / k01);
    /* paced profiles (m2 alternates 16.7 / 33.4 ms flips): the median lands on either flip length, so 1.5 x median
     * counted every 33.4 ms flip as a hitch on some routes (m2 bridge: 300-599 "hitches" with pair_late 0-1). Frame
     * columns use 1.5 x max(median, profile budget); m1 is unchanged (median 33.37 >= budget 33.3). */
    f32 base = s->p50;
    if (col == C_FRAME_MS && s_quality.budget_ms > base) base = s_quality.budget_ms;
    for (u32 i = 0; i < n; i++) s->hitches += scratch[i] > 1.5f * base;
}

/* T-P3: "hitch_attribution" summary block.
 *  - window_unsampled: frame statistics without the GPU timing sample frames (gfx_gpu_timing drains the GPU before
 *    and after a sampled frame: those frames are measurement artefacts, 100-117 ms on HARDWARE run 2);
 *  - hitch classes (frame > 1.5 x median of all frames), first match wins: gpu_sample, sync_io (>= 2 ms of
 *    synchronous file IO on the game thread), log_write (>= 2 ms blocking log write), cpu_sim (simulation > 12 ms),
 *    gxm_stall (draw loop blocked > 5 ms = GPU backpressure), gpu_wait (begin/end frame waits > 5 ms = GPU-bound
 *    frame or display queue), other;
 *  - per-zone avg/p95/max for the zones added in T-P3. */
/* T-P5: one OskWorldAppearPhases block as JSON (route window = a - b). */
static void write_ap(FILE *f, const char *name, const OskWorldAppearPhases *a, const OskWorldAppearPhases *b) {
    static const char *const names[OSK_AP_PHASES] = {"res_queue", "io_queue", "io_read", "pump", "gate", "draw"};
    u32 n = a->events - b->events;
    double inv = n ? 1.0 / (double)n : 0.0;
    double tot = (double)(a->total_us - b->total_us);
    fprintf(f, "\"%s\": {\"events\": %u, \"avg_frames\": %.2f, \"avg_ms\": %.1f, \"phases_avg_ms\": {", name, n,
            (double)(a->frames_sum - b->frames_sum) * inv, tot * inv / 1000.0);
    for (u32 k = 0; k < OSK_AP_PHASES; k++)
        fprintf(f, "%s\"%s\": %.1f", k ? ", " : "", names[k], (double)(a->phase_us[k] - b->phase_us[k]) * inv / 1000.0);
    fprintf(f, "}, \"phases_share\": {");
    for (u32 k = 0; k < OSK_AP_PHASES; k++)
        fprintf(f, "%s\"%s\": %.3f", k ? ", " : "", names[k], tot > 0 ? (double)(a->phase_us[k] - b->phase_us[k]) / tot : 0.0);
    fprintf(f, "}, \"phases_max_ms_since_init\": {");
    for (u32 k = 0; k < OSK_AP_PHASES; k++) fprintf(f, "%s\"%s\": %.1f", k ? ", " : "", names[k], a->phase_max_us[k] / 1000.0);
    fprintf(f, "}, \"dominant\": {");
    for (u32 k = 0; k < OSK_AP_PHASES; k++) fprintf(f, "%s\"%s\": %u", k ? ", " : "", names[k], a->dominant[k] - b->dominant[k]);
    fprintf(f, "}, \"hist_ms_lt16_32_64_128_256_512_1024_2048_ge\": [");
    for (u32 k = 0; k < OSK_AP_HIST; k++) fprintf(f, "%s%u", k ? ", " : "", a->hist[k] - b->hist[k]);
    u32 rav = a->req_after_visible - b->req_after_visible, atr = a->at_cell_ready - b->at_cell_ready;
    fprintf(f, "], \"requested_after_visible\": %u, \"lead_avg_ms\": %.1f, \"at_cell_ready\": %u, "
               "\"cell_pre_avg_ms\": %.1f, \"faded\": %u}",
            rav, n > rav ? (double)(a->lead_us - b->lead_us) / (double)(n - rav) / 1000.0 : 0.0, atr,
            atr ? (double)(a->cell_pre_us - b->cell_pre_us) / (double)atr / 1000.0 : 0.0, a->faded - b->faded);
}

static void write_hitch_attribution(FILE *f, f32 *scratch) {
    u32 n = R.rec, m = 0;
    if (!n) return;
    for (u32 i = 0; i < n; i++)
        if (R.rows[(size_t)i * C_COUNT + C_GPU_SAMPLED] <= 0) scratch[m++] = R.rows[(size_t)i * C_COUNT + C_FRAME_MS];
    double sum = 0;
    for (u32 i = 0; i < m; i++) sum += scratch[i];
    qsort(scratch, m, sizeof *scratch, cmp_f32);
    f32 p50 = 0, p95 = 0, p99 = 0, mx = 0;
    u32 h = 0;
    if (m) {
        p50 = (m & 1) ? scratch[m / 2] : 0.5f * (scratch[m / 2 - 1] + scratch[m / 2]);
        p95 = scratch[(m * 95 + 99) / 100 - 1];
        p99 = scratch[(m * 99 + 99) / 100 - 1];
        mx = scratch[m - 1];
        f32 hb = p50 > s_quality.budget_ms ? p50 : s_quality.budget_ms; /* see stats_of */
        for (u32 i = 0; i < m; i++) h += scratch[i] > 1.5f * hb;
    }
    fprintf(f, "  \"hitch_attribution\": {\n    \"window_unsampled\": {\"frames\": %u, \"avg_ms\": %.3f, \"p50_ms\": %.3f, "
               "\"p95_ms\": %.3f, \"p99_ms\": %.3f, \"max_ms\": %.3f, \"hitches\": %u},\n",
            m, m ? sum / m : 0.0, (double)p50, (double)p95, (double)p99, (double)mx, h);
    /* median of all frames for the hitch threshold (same as the "window" block) */
    for (u32 i = 0; i < n; i++) scratch[i] = R.rows[(size_t)i * C_COUNT + C_FRAME_MS];
    qsort(scratch, n, sizeof *scratch, cmp_f32);
    f32 med = (n & 1) ? scratch[n / 2] : 0.5f * (scratch[n / 2 - 1] + scratch[n / 2]);
    if (s_quality.budget_ms > med) med = s_quality.budget_ms; /* see stats_of */
    enum { H_SAMPLE, H_SYNC_IO, H_LOG, H_CPU, H_STALL, H_WAIT, H_OTHER, H_N };
    static const char *const hn[H_N] = {"gpu_sample", "sync_io", "log_write", "cpu_sim", "gxm_stall", "gpu_wait", "other"};
    u32 cls[H_N] = {0};
    for (u32 i = 0; i < n; i++) {
        const f32 *row = &R.rows[(size_t)i * C_COUNT];
        if (row[C_FRAME_MS] <= 1.5f * med) continue;
        f32 sim = row[C_CPU_MS] - row[C_GFX_SUBMIT];
        int c = row[C_GPU_SAMPLED] > 0         ? H_SAMPLE
                : row[C_SYNC_IO_MS] >= 2.f     ? H_SYNC_IO
                : row[C_LOG_BLOCK_MS] >= 2.f   ? H_LOG
                : sim > 12.f                   ? H_CPU
                : row[C_GXM_STALL] > 5.f       ? H_STALL
                : row[C_GFX_WAIT] > 5.f        ? H_WAIT
                                               : H_OTHER;
        cls[c]++;
    }
    fprintf(f, "    \"hitch_classes\": {");
    for (int c = 0; c < H_N; c++) fprintf(f, "%s\"%s\": %u", c ? ", " : "", hn[c], cls[c]);
    fprintf(f, "},\n    \"zones\": {");
    static const u32 zc[] = {C_ACTORS, C_COMBAT, C_ITEMS, C_GRASS, C_QUEST, C_UNTRACKED, C_GFX_WAIT, C_GXM_STALL,
                             C_PROGRAM_MS, C_SYNC_IO_MS, C_LOG_BLOCK_MS};
    for (u32 k = 0; k < sizeof zc / sizeof zc[0]; k++) {
        Stats zs;
        stats_of(zc[k], scratch, &zs);
        char zn[32];
        snprintf(zn, sizeof zn, "%s", COLS[zc[k]]);
        zn[strlen(zn) - 3] = 0; /* strip _ms */
        fprintf(f, "%s\n      \"%s\": {\"avg_ms\": %.3f, \"p95_ms\": %.3f, \"max_ms\": %.3f}", k ? "," : "", zn,
                (double)zs.avg, (double)zs.p95, (double)zs.max);
    }
    double io = 0, prog = 0;
    for (u32 i = 0; i < n; i++) {
        io += R.rows[(size_t)i * C_COUNT + C_SYNC_IO];
        prog += R.rows[(size_t)i * C_COUNT + C_PROGRAMS];
    }
    const OskFileSyncStats *fsr = osk_file_game_thread_stats();
    fprintf(f, "\n    },\n    \"sync_io_total\": %.0f, \"sync_io_route\": %u, \"programs_created\": %.0f\n  },\n", io,
            (unsigned)(fsr->reads + fsr->opens - R.route_sync0), prog); /* T-P4: sync_io_route includes settle/travel */
}

/* T-SPIKE: "governor" summary block (gfx/gfx_governor.h): how often and how hard the frame-cost governor acted, and
 * the predicted frame cost (HARDWARE-fitted model) of the whole list vs what was drawn. */
static void write_governor(FILE *f, f32 *scratch) {
    u32 n = R.rec, active = 0, over_pred = 0, over_kept = 0;
    if (!n) return;
    double culled = 0, culled_tris = 0, scaled = 0, lod = 0;
    f32 px_max = 0, lod_max = 0;
    for (u32 i = 0; i < n; i++) {
        const f32 *row = &R.rows[(size_t)i * C_COUNT];
        if (row[C_GOV_CULLED] > 0) active++;
        culled += row[C_GOV_CULLED];
        culled_tris += row[C_GOV_CULLED_TRIS];
        scaled += row[C_GOV_SCALED];
        lod += row[C_GOV_LOD];
        if (row[C_GOV_PX] > px_max) px_max = row[C_GOV_PX];
        if (row[C_GOV_LOD] > lod_max) lod_max = row[C_GOV_LOD];
        over_pred += row[C_GOV_PRED_MS] > 34.f;
        over_kept += row[C_GOV_KEPT_MS] > 34.f;
    }
    Stats ps, ks;
    stats_of(C_GOV_PRED_MS, scratch, &ps);
    stats_of(C_GOV_KEPT_MS, scratch, &ks);
    fprintf(f, "  \"governor\": {\"note\": \"T-SPIKE frame-cost governor; pred = whole list, kept = drawn (model ms)\", "
               "\"frames_culling\": %u, \"culled_draws_avg\": %.1f, \"culled_tris_avg\": %.0f, \"scaled_draws_avg\": %.1f, "
               "\"cull_px_max\": %.2f, \"lod_mult_avg\": %.3f, \"lod_mult_max\": %.2f, "
               "\"pred_ms\": {\"avg\": %.2f, \"p95\": %.2f, \"max\": %.2f, \"frames_over_34\": %u}, "
               "\"kept_ms\": {\"avg\": %.2f, \"p95\": %.2f, \"max\": %.2f, \"frames_over_34\": %u}},\n",
            active, culled / n, culled_tris / n, scaled / n, (double)px_max, lod / n, (double)lod_max, (double)ps.avg,
            (double)ps.p95, (double)ps.max, over_pred, (double)ks.avg, (double)ks.p95, (double)ks.max, over_kept);
}

/* T-M3 "quality" block: the run's profile and how the frames met its budget. late = frame > 1.25 x budget (m1: 41.6 ms,
 * the T-SPIKE "> 40 ms" lateness line); pair = mean of two consecutive frames (the 40 fps pacing alternates 33.3 / 16.7 ms
 * flips, so single frames are not the measure there); GPU = sampled frames only (gpu_sampled, gpu_us > 0). */
static void write_quality(FILE *f, f32 *scratch) {
    u32 n = R.rec, late = 0, pair_late = 0, ng = 0, gpu_over = 0;
    if (!n) return;
    const f32 b = s_quality.budget_ms;
    for (u32 i = 0; i < n; i++) {
        const f32 *row = &R.rows[(size_t)i * C_COUNT];
        late += row[C_FRAME_MS] > 1.25f * b;
        scratch[i] = i ? 0.5f * (row[C_FRAME_MS] + R.rows[(size_t)(i - 1) * C_COUNT + C_FRAME_MS]) : row[C_FRAME_MS];
        pair_late += scratch[i] > 1.25f * b;
    }
    qsort(scratch, n, sizeof *scratch, cmp_f32);
    const f32 pair_p50 = scratch[(n - 1) / 2], pair_p95 = scratch[(n * 95 + 99) / 100 - 1];
    for (u32 i = 0; i < n; i++) {
        const f32 *row = &R.rows[(size_t)i * C_COUNT];
        if (row[C_GPU_US] > 0.f) {
            scratch[ng++] = row[C_GPU_US] * 1e-3f;
            gpu_over += row[C_GPU_US] * 1e-3f > b;
        }
    }
    f32 g50 = 0.f, g95 = 0.f;
    if (ng) {
        qsort(scratch, ng, sizeof *scratch, cmp_f32);
        g50 = scratch[(ng - 1) / 2];
        g95 = scratch[(ng * 95 + 99) / 100 - 1];
    }
    fprintf(f, "  \"quality\": {\"profile\": \"%s\", \"budget_ms\": %.2f, \"frame_dt\": %.5f, \"late_frames\": %u, "
               "\"late_pct\": %.2f, \"pair_p50_ms\": %.3f, \"pair_p95_ms\": %.3f, \"pair_late\": %u, \"gpu_samples\": %u, "
               "\"gpu_p50_ms\": %.3f, \"gpu_p95_ms\": %.3f, \"gpu_over_budget\": %u},\n",
            s_quality.name, (double)b, (double)s_quality.frame_dt, late, 100.0 * late / n, (double)pair_p50,
            (double)pair_p95, pair_late, ng, (double)g50, (double)g95, gpu_over);
}

static void out_path(char *buf, size_t n, const char *name, const char *suffix) {
    snprintf(buf, n, "%sbench_%s_%s", R.out_dir, name, suffix);
}

static void write_skip(const Route *r, const char *why) {
    char p[400];
    out_path(p, sizeof p, r->name, "summary.json");
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"schema\": \"osk-bench/1\",\n  \"route\": \"%s\",\n  \"label\": \"%s\",\n  \"skipped\": \"%s\"\n}\n",
            r->name, R.label, why);
    fclose(f);
}

static void write_results(const Route *r) {
    char p[400];
    u32 n = R.rec;
    out_path(p, sizeof p, r->name, "frames.csv");
    FILE *f = fopen(p, "wb");
    if (f) {
        /* T-P3: one large buffer (HARDWARE run 2 spent ~8 s per route writing ~300 KB with the default buffer) */
        static char csv_buf[64 * 1024];
        setvbuf(f, csv_buf, _IOFBF, sizeof csv_buf);
        fprintf(f, "frame,t_s");
        for (u32 c = 0; c < C_COUNT; c++) fprintf(f, ",%s", COLS[c]);
        fprintf(f, "\n");
        for (u32 i = 0; i < n; i++) {
            const f32 *row = &R.rows[(size_t)i * C_COUNT];
            fprintf(f, "%u,%.4f", (unsigned)i, (double)((f32)i * (r->dt > 0 ? r->dt : 0)));
            for (u32 c = 0; c < C_COUNT; c++) {
                if (col_is_ms(c)) fprintf(f, ",%.3f", (double)row[c]);
                else if (c >= C_CAM_X && c <= C_TRACK_ERR) fprintf(f, ",%.1f", (double)row[c]);
                else fprintf(f, ",%.0f", (double)row[c]);
            }
            fprintf(f, "\n");
        }
        fclose(f);
    } else {
        OSK_LOGE("route: cannot write %s", p);
    }

    f32 *scratch = (f32 *)malloc(sizeof(f32) * (n ? n : 1));
    if (!scratch) return;
    Stats fs, cs, zs;
    stats_of(C_FRAME_MS, scratch, &fs);
    stats_of(C_CPU_MS, scratch, &cs);
    const OskWorldStats *w = osk_world_stats();
    const OskStreamStats *st = w ? w->stream : NULL;
    out_path(p, sizeof p, r->name, "summary.json");
    f = fopen(p, "wb");
    if (!f) { OSK_LOGE("route: cannot write %s", p); free(scratch); return; }
    fprintf(f, "{\n  \"schema\": \"osk-bench/1\",\n  \"route\": \"%s\",\n  \"label\": \"%s\",\n", r->name, R.label);
#ifdef __vita__
    fprintf(f, "  \"platform\": \"vita\",\n");
#else
    fprintf(f, "  \"platform\": \"host\",\n");
#endif
#ifdef OSK_BUILD_ID
    fprintf(f, "  \"build\": \"%s\",\n", OSK_BUILD_ID);
#endif
    {
        OskClocks ck;
        osk_platform_get_clocks(&ck);
        fprintf(f, "  \"device\": {\"arm_mhz\": %d, \"bus_mhz\": %d, \"gpu_mhz\": %d, \"xbar_mhz\": %d, "
                   "\"battery_pct\": %d, \"charging\": %d, \"batt_temp_raw\": %d},\n",
                ck.cpu_mhz, ck.bus_mhz, ck.gpu_mhz, ck.gpu_xbar_mhz, ck.batt_pct, ck.charging, ck.batt_temp_raw);
    }
    fprintf(f, "  \"mode\": \"%s\",\n  \"dt_fixed\": %.6f,\n  \"duration_s\": %.3f,\n", r->free_cam ? "free" : "walk",
            (double)r->dt, (double)r->duration);
    fprintf(f, "  \"total_frames\": %u,\n  \"total_hitches\": %u,\n", (unsigned)n, (unsigned)fs.hitches);
    fprintf(f, "  \"window\": {\"frames\": %u, \"avg_ms\": %.3f, \"median_ms\": %.3f, \"p50_ms\": %.3f, "
               "\"p95_ms\": %.3f, \"p99_ms\": %.3f, \"min_ms\": %.3f, \"max_ms\": %.3f, \"low1_ms\": %.3f, "
               "\"low01_ms\": %.3f, \"avg_fps\": %.2f, \"low1_fps\": %.2f, \"low01_fps\": %.2f, \"hitches\": %u},\n",
            (unsigned)n, (double)fs.avg, (double)fs.p50, (double)fs.p50, (double)fs.p95, (double)fs.p99,
            (double)fs.min, (double)fs.max, (double)fs.low1, (double)fs.low01,
            fs.avg > 0 ? 1000.0 / fs.avg : 0.0, fs.low1 > 0 ? 1000.0 / fs.low1 : 0.0,
            fs.low01 > 0 ? 1000.0 / fs.low01 : 0.0, (unsigned)fs.hitches);
    fprintf(f, "  \"cpu\": {\"avg_ms\": %.3f, \"p50_ms\": %.3f, \"p95_ms\": %.3f, \"p99_ms\": %.3f, \"max_ms\": %.3f, "
               "\"low1_ms\": %.3f, \"low01_ms\": %.3f},\n",
            (double)cs.avg, (double)cs.p50, (double)cs.p95, (double)cs.p99, (double)cs.max, (double)cs.low1,
            (double)cs.low01);
    fprintf(f, "  \"history_frames\": %u,\n  \"zones\": {", (unsigned)n);
    for (u32 c = ZONE_FIRST; c <= ZONE_LAST; c++) {
        stats_of(c, scratch, &zs);
        char zn[32];
        snprintf(zn, sizeof zn, "%s", COLS[c]);
        zn[strlen(zn) - 3] = 0; /* strip _ms */
        fprintf(f, "%s\n    \"%s\": {\"avg_ms\": %.3f, \"p95_ms\": %.3f, \"max_ms\": %.3f}", c > ZONE_FIRST ? "," : "",
                zn, (double)zs.avg, (double)zs.p95, (double)zs.max);
    }
    fprintf(f, "\n  },\n  \"counters\": {");
    for (u32 c = COUNTER_FIRST; c <= COUNTER_LAST; c++) {
        stats_of(c, scratch, &zs);
        fprintf(f, "%s\n    \"%s\": {\"avg\": %.3f, \"max\": %.3f}", c > COUNTER_FIRST ? "," : "", COLS[c],
                (double)zs.avg, (double)zs.max);
    }
    fprintf(f, "\n  },\n");
    fprintf(f, "  \"stream\": {\"late_threshold_ms\": %d, \"late_requests\": %u, \"requests\": %llu, "
               "\"read_kb\": %llu, \"failed\": %llu},\n",
            LATE_MS, (unsigned)R.late_total, st ? (unsigned long long)(st->requests_total - R.requests0) : 0ull,
            st ? (unsigned long long)((st->bytes_total - R.bytes0) >> 10) : 0ull,
            st ? (unsigned long long)(st->failed_total - R.failed0) : 0ull);
    if (st) { /* T-R2: physical reads, coalescing, sequential share, device bytes (incl. coalescing gaps) */
        const OskStreamStats *a = &R.st0;
        fprintf(f, "  \"stream_io\": {\"reads\": %llu, \"coalesced_reads\": %llu, \"coalesced_members\": %llu, "
                   "\"seq_reads\": %llu, \"device_kb\": %llu, \"gap_kb\": %llu, \"io_busy_ms\": %llu},\n",
                (unsigned long long)(st->reads_total - a->reads_total),
                (unsigned long long)(st->coalesced_reads - a->coalesced_reads),
                (unsigned long long)(st->coalesced_members - a->coalesced_members),
                (unsigned long long)(st->seq_reads - a->seq_reads),
                (unsigned long long)((st->device_bytes_total - a->device_bytes_total) >> 10),
                (unsigned long long)((st->gap_bytes_total - a->gap_bytes_total) >> 10),
                (unsigned long long)((st->io_busy_us - a->io_busy_us) / 1000u));
    }
    { /* T-R2 cell settle: OSKC request -> every mesh of the cell drawable, cells that settled during the route */
        u16 v[OSK_ARRAY_COUNT(R.settle_ms)];
        u32 k = R.settle_n;
        memcpy(v, R.settle_ms, k * sizeof v[0]);
        for (u32 i = 1; i < k; i++) { /* insertion sort, k <= 2048 */
            u16 x = v[i];
            u32 j = i;
            for (; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
            v[j] = x;
        }
        double sum = 0;
        for (u32 i = 0; i < k; i++) sum += v[i];
        const OskWorldStats *ws = osk_world_stats();
        fprintf(f, "  \"cell_settle\": {\"cells\": %u, \"avg_ms\": %.0f, \"p50_ms\": %u, \"p90_ms\": %u, \"max_ms\": %u, "
                   "\"unloaded_unsettled\": %u},\n",
                k, k ? sum / k : 0.0, k ? v[k / 2] : 0u, k ? v[(k * 9) / 10 < k ? (k * 9) / 10 : k - 1] : 0u,
                k ? v[k - 1] : 0u, ws ? ws->cell_unload_unsettled - R.unsettled0 : 0u);
    }
    fprintf(f, "  \"alloc_failures\": %u,\n", (unsigned)R.alloc_total);
    { /* T-S1 streaming readiness: placeholder (white fallback) draws must be 0; time to scene complete */
        double ph = 0, wt = 0, lm = 0, req = 0, tails = 0, up = 0, down = 0;
        u32 ph_frames = 0, complete = 0, inc_max = 0, wt_max = 0;
        for (u32 i = 0; i < n; i++) {
            const f32 *row = &R.rows[(size_t)i * C_COUNT];
            ph += row[C_REFS_PLACEHOLDER];
            ph_frames += row[C_REFS_PLACEHOLDER] > 0;
            wt += row[C_REFS_WAIT_TEX];
            if ((u32)row[C_REFS_WAIT_TEX] > wt_max) wt_max = (u32)row[C_REFS_WAIT_TEX];
            lm += row[C_REFS_LOW_MIP];
            complete += row[C_SCENE_COMPLETE] > 0;
            if ((u32)row[C_INCOMPLETE_MS] > inc_max) inc_max = (u32)row[C_INCOMPLETE_MS];
            req += row[C_RES_REQUESTS];
            tails += row[C_TAIL_HITS];
            up += row[C_TEX_UPGRADES];
            down += row[C_TEX_DOWNGRADES];
        }
        const OskWorldStats *ws = osk_world_stats();
        fprintf(f, "  \"readiness\": {\"placeholder_draws\": %.0f, \"placeholder_frames\": %u, \"wait_tex_avg\": %.1f, "
                   "\"wait_tex_max\": %u, \"low_mip_avg\": %.1f, \"complete_frames\": %u, \"incomplete_ms_max\": %u, "
                   "\"last_complete_ms\": %u, \"res_requests\": %.0f, \"tail_hits\": %.0f, \"tex_upgrades\": %.0f, "
                   "\"tex_downgrades\": %.0f},\n",
                ph, ph_frames, n ? wt / n : 0.0, wt_max, n ? lm / n : 0.0, complete, inc_max,
                ws ? ws->last_complete_ms : 0u, req, tails, up, down);
        if (ws)
            fprintf(f, "  \"appear\": {\"note\": \"totals since init: refs visible before drawable, frames to drawable\", "
                       "\"events\": %u, \"avg_frames\": %.2f, \"max_frames\": %u, \"hist_lt2_lt4_lt8_lt16_lt32_lt64_ge64\": "
                       "[%u, %u, %u, %u, %u, %u, %u], \"big_ge8px\": {\"events\": %u, \"avg_frames\": %.2f, \"max_frames\": %u}},\n",
                    ws->appear_events, ws->appear_events ? (double)ws->appear_frames_sum / ws->appear_events : 0.0,
                    ws->appear_frames_max, ws->appear_hist[0], ws->appear_hist[1], ws->appear_hist[2], ws->appear_hist[3],
                    ws->appear_hist[4], ws->appear_hist[5], ws->appear_hist[6], ws->appear_big_events,
                    ws->appear_big_events ? (double)ws->appear_big_frames_sum / ws->appear_big_events : 0.0,
                    ws->appear_big_frames_max);
        if (ws) { /* T-P5: the same counters over the route window, plus the phase attribution */
            const OskWorldStats *b = &R.ws0;
            u32 ev = ws->appear_events - b->appear_events, bev = ws->appear_big_events - b->appear_big_events;
            fprintf(f, "  \"appear_route\": {\"note\": \"route window (warm-up excluded)\", \"events\": %u, \"avg_frames\": %.2f, "
                       "\"hist_lt2_lt4_lt8_lt16_lt32_lt64_ge64\": [",
                    ev, ev ? (double)(ws->appear_frames_sum - b->appear_frames_sum) / ev : 0.0);
            for (u32 k = 0; k < 7; k++) fprintf(f, "%s%u", k ? ", " : "", ws->appear_hist[k] - b->appear_hist[k]);
            fprintf(f, "], \"big_ge8px\": {\"events\": %u, \"avg_frames\": %.2f}},\n", bev,
                    bev ? (double)(ws->appear_big_frames_sum - b->appear_big_frames_sum) / bev : 0.0);
            const OskResStats *rs = ws->res;
            u32 cl = ws->cell_late_events - b->cell_late_events;
            u32 cr = rs ? rs->creates - R.rs0.creates : 0;
            fprintf(f, "  \"appear_phases\": {\"note\": \"route window; visible -> drawn split into phases (world.h OskWorldAppearPhases)\", ");
            write_ap(f, "all", &ws->appear_ph, &b->appear_ph);
            fprintf(f, ", ");
            write_ap(f, "big_ge8px", &ws->appear_ph_big, &b->appear_ph_big);
            fprintf(f, ", \"cells_late\": {\"events\": %u, \"avg_ms\": %.1f, \"max_ms_since_init\": %.1f}, "
                       "\"creates\": {\"count\": %u, \"avg_us\": %.1f, \"max_us_since_init\": %u}, "
                       "\"scale_in\": {\"starts\": %u, \"skipped_unseen\": %u}},\n",
                    cl, cl ? (double)(ws->cell_late_us_sum - b->cell_late_us_sum) / cl / 1000.0 : 0.0,
                    ws->cell_late_us_max / 1000.0, cr,
                    cr ? (double)(rs->create_us_total - R.rs0.create_us_total) / cr : 0.0, rs ? rs->create_us_max : 0u,
                    ws->fade_starts - b->fade_starts, ws->fade_skipped_unseen - b->fade_skipped_unseen);
        }
    }
    write_hitch_attribution(f, scratch);
    write_governor(f, scratch);
    write_quality(f, scratch); /* T-M3 */
    fprintf(f, "  \"resident_peak_kb\": {\"mesh\": %u, \"texture\": %u, \"terrain\": %u},\n",
            (unsigned)R.mem_peak_kb[0], (unsigned)R.mem_peak_kb[1], (unsigned)R.mem_peak_kb[2]);
    fprintf(f, "  \"mem_tags_kb\": {");
    for (u32 t = 0; t < OSK_MEM_COUNT; t++)
        fprintf(f, "%s\"%s\": {\"used\": %u, \"peak\": %u}", t ? ", " : "", osk_mem_tag_name((OskMemTag)t),
                (unsigned)(osk_mem_used((OskMemTag)t) >> 10), (unsigned)(osk_mem_peak((OskMemTag)t) >> 10));
    fprintf(f, "},\n");
    fprintf(f, "  \"tracking\": {\"max_err\": %.1f, \"avg_err\": %.1f, \"arrived\": %d", (double)R.err_max,
            n ? (double)(R.err_sum / (f32)n) : 0.0, r->free_cam ? 1 : R.arrived);
    if (R.blocked)
        fprintf(f, ", \"blocked\": {\"x\": %.0f, \"y\": %.0f, \"segment\": %u, \"t_s\": %.2f}", (double)R.blocked_pos[0],
                (double)R.blocked_pos[1], (unsigned)R.seg, (double)R.t);
    fprintf(f, "}\n}\n");
    fclose(f);
    OSK_LOGI("route: %s [%s] %u frames  frame avg %.2f p50 %.2f p95 %.2f p99 %.2f low1 %.2f low0.1 %.2f ms  "
             "cpu avg %.2f p95 %.2f  hitches %u  late %u  allocfail %u  track max %.0f  sync_io route %u",
             r->name, R.label, (unsigned)n, (double)fs.avg, (double)fs.p50, (double)fs.p95, (double)fs.p99,
             (double)fs.low1, (double)fs.low01, (double)cs.avg, (double)cs.p95, (unsigned)fs.hitches,
             (unsigned)R.late_total, (unsigned)R.alloc_total, (double)R.err_max,
             (unsigned)(osk_file_game_thread_stats()->reads + osk_file_game_thread_stats()->opens - R.route_sync0));
    free(scratch);
}

/* ------------------------------------------------------------------ state machine */
/* Returns 0 if the route cannot start (interior cell not in the mounted paks). */
static int start_route(const Route *r) {
    { const OskFileSyncStats *fs0 = osk_file_game_thread_stats(); R.route_sync0 = fs0->reads + fs0->opens; } /* T-P4 */
    R.t = 0;
    R.frames = 0;
    R.settle_frames = 0;
    R.free_enabled = 0;
    R.seg = 0;
    R.arrived = 0;
    R.blocked = 0;
    R.stuck_t = 0;
    R.stuck_pos[0] = r->wp[0].pos[0];
    R.stuck_pos[1] = r->wp[0].pos[1];
    R.err_max = R.err_sum = 0;
    R.rec = 0;
    free(R.rows);
    f32 step = r->dt > 0 ? r->dt : 1.f / 60.f;
    /* walk routes may run past the schedule (timeout = 1.5x + 10 s) */
    f32 secs = r->free_cam ? r->duration : r->duration * 1.5f + 10.f;
    R.capacity = (u32)(secs / step) + 64;
    R.rows = (f32 *)malloc(sizeof(f32) * C_COUNT * R.capacity);
    if (!R.rows) R.capacity = 0;
    osk_app_set_route_active(1);
    osk_app_set_free_camera(0);
    const Waypoint *w0 = &r->wp[0];
    f32 yaw, pitch;
    path_look(r, 0, &yaw, &pitch);
    f32 feet[3] = {w0->pos[0], w0->pos[1], Z_GROUND};
    R.travel = R.travel_snap = 0;
    R.travel_t = 0;
    const u32 want_world = r->world ? r->world : R.start_world; /* T-WORLD */
    if (r->interior) {
        /* interiors have no terrain to snap to: the first waypoint's Z is the floor height */
        f32 p[3] = {w0->pos[0], w0->pos[1], w0->pos[2] > -1e9f ? w0->pos[2] : 0.f};
        if (osk_app_travel(0, r->interior, p, yaw) != OSK_OK) {
            OSK_LOGW("route: %s: interior %08x not in the mounted paks", r->name, (unsigned)r->interior);
            return 0;
        }
        R.travel = 1;
    } else if (R.was_interior || (want_world && want_world != R.cur_world)) {
        /* back outside (previous route ended in an interior) or into another worldspace (T-WORLD): travel, then snap */
        f32 p[3] = {w0->pos[0], w0->pos[1], 0.f};
        if (osk_app_travel(want_world, 0, p, yaw) == OSK_OK) R.travel = R.travel_snap = 1;
        else {
            if (want_world) OSK_LOGW("route: %s: world %08x not in the mounted paks", r->name, (unsigned)want_world);
            osk_app_teleport(feet, yaw);
        }
    } else {
        osk_app_teleport(feet, yaw);
    }
    if (r->hour >= 0) osk_app_set_time(r->hour);
    if (r->weather && r->weather_instant) osk_app_force_weather_now(r->weather);
    else osk_app_force_weather(r->weather);
    OSK_LOGI("route: start %s (%s, %u waypoints, %.1f s, dt %s%s)", r->name, r->free_cam ? "free" : "walk",
             (unsigned)r->wp_count, (double)r->duration, r->dt > 0 ? "fixed" : "real", r->interior ? ", interior" : "");
    return 1;
}

int osk_route_record_frame(void) { return R.phase == PH_RECORD && R.rows ? (int)R.frames - 1 : -1; }

OskRouteState osk_route_tick(const OskAppFrame *prev, OskInput *in, f32 *dt) {
    if (R.phase == PH_DONE) return OSK_ROUTE_OFF;
    if (prev) R.was_interior = prev->interior != 0;
    if (prev && !prev->interior) {
        R.cur_world = prev->location_form;
        if (!R.start_world) R.start_world = prev->location_form;
    }
    if (R.phase == PH_INIT) {
        if (!load_routes()) { R.phase = PH_DONE; return OSK_ROUTE_OFF; }
        osk_file_mark_game_thread(); /* T-P3: count synchronous file IO issued by this (the game) thread */
        R.cur = 0;
        R.phase = PH_NEXT;
    }
    for (;;) {
        if (R.phase != PH_NEXT) break;
        if (R.cur >= R.route_count) {
            free(R.rows);
            R.rows = NULL;
            R.phase = PH_DONE;
            osk_app_set_route_active(0);
            OSK_LOGI("route: all done (%u run, %u skipped)", (unsigned)R.ran, (unsigned)R.skipped);
            osk_log_flush();
            return OSK_ROUTE_FINISHED;
        }
        const Route *r = &R.routes[R.cur];
        if (r->requires[0] && !has_feature(r->requires)) {
            OSK_LOGW("route: skip %s (requires %s)", r->name, r->requires);
            char why[80];
            snprintf(why, sizeof why, "requires %s", r->requires);
            write_skip(r, why);
            R.skipped++;
            R.cur++;
            continue;
        }
        if (!start_route(r)) {
            write_skip(r, "interior not found");
            R.skipped++;
            R.cur++;
            continue;
        }
        R.phase = PH_SETTLE;
        R.con_done = 0;
    }

    const Route *r = &R.routes[R.cur];
    f32 step = r->dt > 0 ? r->dt : *dt;
    memset(in, 0, sizeof *in);
    *dt = step;
    int have = prev != NULL;
    f32 yaw = 0, pitch = 0;
    if (have) cam_angles(&prev->view, &yaw, &pitch);
    if (r->time_lock && r->hour >= 0) osk_app_set_time(r->hour);

    if (R.phase == PH_SETTLE && R.travel) {
        /* osk_app_travel: fade out, load, fade in (player frozen). The warm-up starts on arrival. The
         * location check also rejects the stale frame from before the travel began. */
        R.travel_t += step;
        int done = have && prev->transition == OSK_APP_TRANSITION_NONE && (prev->interior != 0) == (r->interior != 0);
        if (!done && R.travel_t < 60.f) return OSK_ROUTE_RUNNING;
        if (!done) OSK_LOGW("route: %s: travel did not complete in %.0f s", r->name, (double)R.travel_t);
        if (R.travel_snap) {
            f32 ty, tp, feet[3] = {r->wp[0].pos[0], r->wp[0].pos[1], Z_GROUND};
            path_look(r, 0, &ty, &tp);
            osk_app_teleport(feet, ty);
        }
        OSK_LOGI("route: %s: in %s after %.1f s", r->name, r->interior ? "the interior" : "the world", (double)R.travel_t);
        R.travel = R.travel_snap = 0;
        R.t = 0;
        R.frames = 0;
        return OSK_ROUTE_RUNNING;
    }

    if (R.phase == PH_SETTLE) {
        osk_app_eye_settle(); /* a jump to a new place and sky: no flash that no player would see */
        /* standing at the first waypoint (walk mode) while streaming settles; free routes then fly
         * the camera to the start pose */
        R.t += step;
        R.frames++;
        f32 ty, tp;
        path_look(r, 0, &ty, &tp);
        if (have) { f32 ny, np; steer_look(in, step, yaw, pitch, ty, r->free_cam ? 0 : tp, &ny, &np); }
        f32 hold = r->free_cam && !r->con_n ? 1.0f : r->warmup; /* what the console lines set up needs its time */
        for (; R.con_done < r->con_n && R.t >= r->con[R.con_done].t; R.con_done++) { /* (mages to fight, ...) */
            const int ok = osk_console_exec(r->con[R.con_done].line);
            OSK_LOGI("route: %s: console \"%s\" %s", r->name, r->con[R.con_done].line, ok ? "done" : "failed");
        }
        /* Also wait (up to 30 s more) until the arrival is ready: no loading transition and the static
         * collision around the player resident. The warm-up is sim time; with slow storage (hwsim,
         * a real memory card) the IO may not have caught up yet and the player would start frozen or
         * without walls. */
        int ready = have && prev->transition == OSK_APP_TRANSITION_NONE && prev->static_cells_pending == 0;
        if (R.t >= hold && !ready && R.t < hold + 30.f) return OSK_ROUTE_RUNNING;
        if (R.t >= hold) {
            if (!ready) OSK_LOGW("route: %s: arrival not ready after %.0f s, starting anyway", r->name, (double)R.t);
            else if (R.t > hold + 1.5f * step)
                OSK_LOGI("route: %s: warm-up extended to %.2f s waiting for streaming", r->name, (double)R.t);
            if (r->free_cam) {
                osk_app_set_free_camera(1);
                R.free_enabled = 1;
                R.phase = PH_APPROACH;
                R.t = 0;
            } else {
                R.phase = PH_RECORD;
                R.t = 0;
                R.frames = 0;
                counters_baseline();
            }
        }
        return OSK_ROUTE_RUNNING;
    }

    if (R.phase == PH_APPROACH) {
        osk_app_eye_settle(); /* a jump to a new place and sky: no flash that no player would see */
        R.t += step;
        f32 target[3], ty, tp, ny = yaw, np = pitch;
        path_pos(r, 0, target);
        path_look(r, 0, &ty, &tp);
        if (have) {
            steer_look(in, step, yaw, pitch, ty, tp, &ny, &np);
            steer_free(in, step, prev->view.cam_pos, target, ny, np);
        }
        f32 err = 1e9f;
        if (have) {
            f32 dx = target[0] - prev->view.cam_pos[0], dy = target[1] - prev->view.cam_pos[1],
                dz = target[2] - prev->view.cam_pos[2];
            err = sqrtf(dx * dx + dy * dy + dz * dz) + fabsf(wrap_pi(ty - yaw)) * 100.f + fabsf(tp - pitch) * 100.f;
        }
        /* start recording once near the start pose (25 units, yaw/pitch weighted 100/rad) and the warm-up
         * time has passed (or after a 20 s cap) */
        if ((err < 25.f && R.t >= r->warmup) || R.t > r->warmup + 20.f) {
            if (err >= 25.f) OSK_LOGW("route: %s: start pose not reached (err %.0f)", r->name, (double)err);
            R.phase = PH_RECORD;
            R.t = 0;
            R.frames = 0;
            counters_baseline();
        }
        return OSK_ROUTE_RUNNING;
    }

    /* PH_RECORD: record the frame that just finished (it belongs to the route from the second call) */
    f32 track_err = 0;
    if (have && R.frames > 0) {
        f32 want[3];
        path_pos(r, R.t, want);
        if (r->free_cam) {
            f32 dx = want[0] - prev->view.cam_pos[0], dy = want[1] - prev->view.cam_pos[1],
                dz = want[2] - prev->view.cam_pos[2];
            track_err = sqrtf(dx * dx + dy * dy + dz * dz);
        }
    }
    /* walk: no progress (< 32 units) for stuck_s seconds = blocked by collision; end the route now
     * instead of running into the timeout. Sim time, so the result does not depend on the clock. */
    if (!r->free_cam && have && R.frames > 0 && !R.arrived && r->stuck_s > 0) {
        f32 dx = prev->player_pos[0] - R.stuck_pos[0], dy = prev->player_pos[1] - R.stuck_pos[1];
        if (dx * dx + dy * dy > 32.f * 32.f) {
            R.stuck_pos[0] = prev->player_pos[0];
            R.stuck_pos[1] = prev->player_pos[1];
            R.stuck_t = 0;
        } else if ((R.stuck_t += step) >= r->stuck_s && !R.blocked) {
            R.blocked = 1;
            R.blocked_pos[0] = prev->player_pos[0];
            R.blocked_pos[1] = prev->player_pos[1];
        }
    }
    int finished = 0;
    if (r->free_cam) finished = R.frames > 0 && R.t >= r->duration - 1e-4f;
    else finished = R.frames > 0 && ((R.arrived && R.t >= r->duration) || R.t >= r->duration * 1.5f + 10.f || R.blocked);

    if (!r->free_cam && have) {
        f32 ty, tp, ny, np;
        path_look(r, R.t, &ty, &tp);
        f32 look_yaw = ty;
        /* walk: predict the post-look yaw first using the path yaw, then steer toward the carrot */
        f32 walk_yaw = ty;
        OskInput tmp = *in;
        track_err = steer_walk(r, &tmp, prev->player_pos, yaw, &walk_yaw);
        if (r->wp[R.seg].yaw == YAW_PATH || (R.seg + 1 < r->wp_count && r->wp[R.seg + 1].yaw == YAW_PATH))
            look_yaw = walk_yaw;
        steer_look(in, step, yaw, pitch, look_yaw, tp, &ny, &np);
        if (!finished) steer_walk(r, in, prev->player_pos, ny, &walk_yaw);
    }
    if (R.frames > 0) record(prev, track_err);
    if (finished) {
        if (!r->free_cam && R.blocked)
            OSK_LOGW("route: %s: walk blocked at %.0f %.0f (segment %u, no progress for %.1f s, t %.1f s)", r->name,
                     (double)R.blocked_pos[0], (double)R.blocked_pos[1], (unsigned)R.seg, (double)r->stuck_s, (double)R.t);
        else if (!r->free_cam && !R.arrived)
            OSK_LOGW("route: %s: walk timed out before the last waypoint", r->name);
        write_results(r);
        free(R.rows);
        R.rows = NULL;
        R.ran++;
        R.cur++;
        R.phase = PH_NEXT;
        memset(in, 0, sizeof *in);
        return OSK_ROUTE_RUNNING; /* the next call starts the next route (or reports FINISHED) */
    }
    if (r->free_cam && have) {
        f32 target[3], ty, tp, ny, np;
        path_pos(r, R.t + step, target);
        path_look(r, R.t + step, &ty, &tp);
        if (R.steer_legacy) {
            steer_look(in, step, yaw, pitch, ty, tp, &ny, &np);
            steer_free(in, step, prev->view.cam_pos, target, ny, np);
        } else {
            /* T-FLICKER: recorded free-camera frames put the camera exactly on the path. The stick steering could only
             * press "up / down / fast" as whole steps, so it bounced ~30 units up and down every frame and alternated the
             * speed (visible jitter; it also exposed the velocity-dependent cell drawing fixed in world.c). The approach
             * still flies there with the sticks. route_steer_legacy.txt / OSK_ROUTE_STEER_LEGACY=1: old behaviour. */
            osk_app_set_camera(target, ty, tp);
        }
    }
    R.t += step;
    R.frames++;
    return OSK_ROUTE_RUNNING;
}
