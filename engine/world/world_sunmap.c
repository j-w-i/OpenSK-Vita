/* Dynamic Skyrim-style Macro Sun-Visibility Map (world_sunmap.h). */
#include "world/world_sunmap.h"

#include <math.h>
#include <string.h>

#define N OSK_SUNMAP_SIZE
#define STEP OSK_SUNMAP_STEP
#define SNAP (STEP * 8.0f)          /* 2048 units grid snap */
#define RECENTER_THRESH (STEP * 16.0f) /* 4096 units (1 cell) before starting background recenter */
/* Rows marched in a frame: 8 take a Vita 2.3 ms. Only a load, a teleport or a time skip waits for its map; the sun's drift (0.6 degrees,
 * every 17 seconds) and a map moved along under the player have seconds, and are seen only when they are whole. */
#define ROWS_PER_FRAME 8u
#define ROWS_MOVED 2u
#define ROWS_DRIFT 1u

static struct {
    int init;
    int valid;
    int height_dirty;
    int stage;           /* 0=idle, 1=fill heights, 2=march rows into staging buffer */
    u32 stage_row;
    f32 ox, oy;          /* world origin of texel (0,0) */
    f32 next_ox, next_oy;
    f32 sun[3];          /* sun direction currently baked */
    f32 next_sun[3];
    f32 strength;        /* 0..1 */
    u32 row_cursor;      /* next row to raymarch in amortized sun-drift sweep */
    u32 generation;
    OskSunMapHeightFn height_fn;
    void *height_user;
    u32 sweep_dirty;     /* the in-flight drift sweep changed at least one texel (publish at sweep end) */
    u32 cur;             /* active bank; the other bank is the staged rebuild (eliminates 38 ms recenter spikes) */
    f32 *h_terr;         /* active terrain elevation (bank[cur]) */
    f32 *h_canopy;       /* active max(terrain, landmark canopy top) */
    u8 *vis;             /* active 0..255 sun visibility */
    f32 *next_h_terr;    /* staged rebuild buffers (bank[cur ^ 1]) */
    f32 *next_h_canopy;
    u8 *next_vis;
    struct {
        f32 h_terr[N * N];
        f32 h_canopy[N * N];
        u8 vis[N * N];
    } bank[2];
    /* C2: what the renderer and osk_sunmap_sample see. A new map (sun drift sweep, recentre) is blended into it over
     * BLEND_FRAMES; it used to replace it in one frame: at dawn on the Throat of the World a 0.6 deg sweep moved a
     * ridge's shadow by up to 75/255 over ~80 texels (1.3 cells of slope) at once, every few seconds (HOST, the
     * descent from High Hrothgar: the user's "periodic screen flickering"). A load, teleport or time skip still snaps. */
    u8 shown[N * N];
    u8 from[N * N];
    u32 blend;           /* frames of the blend done; BLEND_FRAMES = none running */
    int next_snap;       /* the rebuild in flight is for a load / teleport / time skip: commit without a blend */
} SM;
#define BLEND_FRAMES 40u

/* Commits are a pointer swap of the two banks (was 3 memcpy = 144 KiB per recenter). */
static void bind_banks(void) {
    const u32 a = SM.cur & 1u, b = a ^ 1u;
    SM.h_terr = SM.bank[a].h_terr;
    SM.h_canopy = SM.bank[a].h_canopy;
    SM.vis = SM.bank[a].vis;
    SM.next_h_terr = SM.bank[b].h_terr;
    SM.next_h_canopy = SM.bank[b].h_canopy;
    SM.next_vis = SM.bank[b].vis;
}

/* The shown map becomes vis at once. */
static void show_snap(void) {
    memcpy(SM.shown, SM.vis, N * N);
    SM.blend = BLEND_FRAMES;
}

/* vis (origin ox, oy) changed: blend the shown map (origin old_ox, old_oy: a whole number of texels away) into it. */
static void show_blend(f32 old_ox, f32 old_oy) {
    const int sx = (int)lrintf((SM.ox - old_ox) / STEP), sy = (int)lrintf((SM.oy - old_oy) / STEP);
    for (u32 y = 0; y < N; y++) {
        const int py = (int)y + sy;
        for (u32 x = 0; x < N; x++) {
            const int px = (int)x + sx;
            const int in = px >= 0 && py >= 0 && px < (int)N && py < (int)N;
            SM.from[y * N + x] = in ? SM.shown[py * N + px] : SM.vis[y * N + x]; /* new ground: no history, as it is */
        }
    }
    memcpy(SM.shown, SM.from, N * N);
    SM.blend = 0;
}

/* One frame of the blend (the renderer re-uploads the map on each generation). */
static void show_step(void) {
    if (SM.blend >= BLEND_FRAMES) return;
    SM.blend++;
    const u32 t = (SM.blend * 256u + BLEND_FRAMES / 2u) / BLEND_FRAMES; /* 0..256 */
    for (u32 i = 0; i < N * N; i++) SM.shown[i] = (u8)(((u32)SM.from[i] * (256u - t) + (u32)SM.vis[i] * t + 128u) >> 8);
    SM.generation++;
}

/* 24 accelerating raymarch steps in texels starting at 2.5 texels (640 u..33,280 u) so local terrain
 * bumps right next to roads/houses never falsely self-shadow; near shadows cover 0..2300 u cleanly. */
static const f32 k_steps[24] = {
    2.5f,  3.5f,  4.5f,  6.0f,  7.5f,  9.5f,  11.5f, 14.0f,
    17.0f, 20.5f, 24.5f, 29.0f, 34.0f, 40.0f, 46.5f, 54.0f,
    62.0f, 71.0f, 81.0f, 92.0f, 104.0f, 117.0f, 130.0f, 144.0f,
};

void osk_sunmap_init(void) {
    memset(&SM, 0, sizeof SM);
    bind_banks();
    memset(SM.vis, 255, N * N);
    show_snap();
    SM.init = 1;
    SM.height_dirty = 1;
    SM.generation = 1;
}

void osk_sunmap_shutdown(void) {
    memset(&SM, 0, sizeof SM);
    bind_banks();
}

void osk_sunmap_reset(void) {
    if (!SM.init) osk_sunmap_init();
    SM.valid = 0;
    SM.height_dirty = 1;
    SM.stage = 0;
    SM.stage_row = 0;
    SM.row_cursor = 0;
    SM.sweep_dirty = 0;
    SM.strength = 0.0f;
    memset(SM.vis, 255, N * N);
    show_snap();
    SM.next_snap = 1;
    SM.generation++;
}

void osk_sunmap_set_height_fn(OskSunMapHeightFn fn, void *user) {
    SM.height_fn = fn;
    SM.height_user = user;
    SM.height_dirty = 1;
}

void osk_sunmap_mark_dirty(void) {
    SM.height_dirty = 1;
}

static OskSunMapFillFn s_fill_override;
void osk_sunmap_set_fill_override(OskSunMapFillFn fn) { s_fill_override = fn; }

static void fill_heights_buf(f32 ox, f32 oy, f32 *h_terr, f32 *h_canopy) {
    /* Fill coarse terrain + colossal landmark canopy directly from engine/world 5x5 cell tables (< 0.8 ms). */
    (s_fill_override ? s_fill_override : w_sunmap_fill_heights)(ox, oy, STEP, N, h_terr, h_canopy);
}

static void march_rows_buf(const f32 *h_terr, const f32 *h_canopy, u8 *vis_out, u32 y0, u32 count, const f32 sun_dir[3]) {
    const f32 sx = sun_dir[0], sy = sun_dir[1], sz = sun_dir[2];
    const f32 hlen = sqrtf(sx * sx + sy * sy);
    if (sz <= 0.03f) {
        for (u32 y = y0; y < y0 + count && y < N; y++)
            memset(vis_out + y * N, 0, N);
        return;
    }
    if (hlen < 0.02f) {
        /* Sun nearly straight overhead: only tall overhangs/canopies shade the ground. */
        for (u32 y = y0; y < y0 + count && y < N; y++) {
            for (u32 x = 0; x < N; x++) {
                const u32 idx = y * N + x;
                if (h_terr[idx] < -1.0e8f) {
                    vis_out[idx] = 255u;
                    continue;
                }
                const f32 diff = h_canopy[idx] - h_terr[idx];
                f32 v = diff > 160.0f ? 0.35f : 1.0f;
                vis_out[idx] = (u8)(v * 255.0f + 0.5f);
            }
        }
        return;
    }
    const f32 dx = sx / hlen;
    const f32 dy = sy / hlen;
    const f32 slope = sz / hlen; /* rise per horizontal world unit */
    const f32 slope_step = slope * STEP;
    f32 step_dx[24], step_dy[24], step_dz[24], pen[24], inv_2pen[24];
    for (u32 s = 0; s < 24u; s++) {
        const f32 t = k_steps[s];
        step_dx[s] = dx * t;
        step_dy[s] = dy * t;
        step_dz[s] = t * slope_step;
        pen[s] = t * (STEP * 0.065f) + 96.0f;
        inv_2pen[s] = 0.5f / pen[s];
    }

    for (u32 y = y0; y < y0 + count && y < N; y++) {
        const f32 fy = (f32)y + 0.5f;
        u8 *out_row = vis_out + y * N;
        for (u32 x = 0; x < N; x++) {
            const u32 idx0 = y * N + x;
            if (h_terr[idx0] < -1.0e8f) {
                out_row[x] = 255u;
                continue;
            }
            const f32 z0 = h_terr[idx0] + 128.0f; /* above local ground ripples so only true hills/ridges occlude */
            const f32 fx = (f32)x + 0.5f;
            f32 vis = 1.0f;

            for (u32 s = 0; s < 24u; s++) {
                const f32 tx = fx + step_dx[s];
                const f32 ty = fy + step_dy[s];
                if (tx < 0.0f || ty < 0.0f || tx >= (f32)N || ty >= (f32)N) break;
                const u32 ix = (u32)tx;
                const u32 iy = (u32)ty;
                const f32 z_occ = h_canopy[iy * N + ix];
                if (z_occ < -1.0e8f) continue;
                const f32 diff = (z0 + step_dz[s]) - z_occ;
                if (diff < pen[s]) {
                    f32 sv = 0.5f + diff * inv_2pen[s];
                    if (sv < 0.0f) sv = 0.0f;
                    if (sv < vis) {
                        vis = sv;
                        if (vis <= 0.02f) {
                            vis = 0.0f;
                            break;
                        }
                    }
                }
            }
            /* Keep realistic sky-scatter bounce floor inside macro mountain valleys (matches Skyrim atmosphere). */
            const f32 final_vis = 0.25f + 0.75f * vis;
            out_row[x] = (u8)(final_vis * 255.0f + 0.5f);
        }
    }
}

void osk_sunmap_update(const f32 cam_pos[3], const f32 sun_dir[3], int interior) {
    if (!SM.init) osk_sunmap_init();
    show_step();
    if (interior || !sun_dir || sun_dir[2] <= 0.03f) {
        if (SM.strength > 0.0f) {
            SM.strength = 0.0f;
            SM.generation++;
        }
        return;
    }

    /* Smooth strength ramp at sunrise/sunset (sun_dir.z in [0.03, 0.14]). */
    f32 str = (sun_dir[2] - 0.03f) * (1.0f / 0.11f);
    if (str < 0.0f) str = 0.0f;
    if (str > 1.0f) str = 1.0f;
    SM.strength = str;

    const f32 want_ox = floorf(cam_pos[0] / SNAP) * SNAP - OSK_SUNMAP_SPAN * 0.5f;
    const f32 want_oy = floorf(cam_pos[1] / SNAP) * SNAP - OSK_SUNMAP_SPAN * 0.5f;
    const f32 cur_cx = SM.ox + OSK_SUNMAP_SPAN * 0.5f;
    const f32 cur_cy = SM.oy + OSK_SUNMAP_SPAN * 0.5f;
    const f32 dx_c = fabsf(cam_pos[0] - cur_cx);
    const f32 dy_c = fabsf(cam_pos[1] - cur_cy);
    const int need_recenter = SM.height_dirty || dx_c >= RECENTER_THRESH || dy_c >= RECENTER_THRESH;
    const f32 sdot = SM.valid ? (SM.sun[0] * sun_dir[0] + SM.sun[1] * sun_dir[1] + SM.sun[2] * sun_dir[2]) : -1.0f;

    /* Teleport / sun-jump detection runs against the rebuild TARGET while one is in flight: SM.ox/oy/sun
     * only commit when stage 2 finishes, so testing against them restarted stage 1 every frame forever. */
    const int busy = SM.valid && SM.stage != 0;
    const f32 ref_cx = (busy ? SM.next_ox : SM.ox) + OSK_SUNMAP_SPAN * 0.5f;
    const f32 ref_cy = (busy ? SM.next_oy : SM.oy) + OSK_SUNMAP_SPAN * 0.5f;
    const f32 *ref_sun = busy ? SM.next_sun : SM.sun;
    const f32 rdx = fabsf(cam_pos[0] - ref_cx), rdy = fabsf(cam_pos[1] - ref_cy);
    const int teleported = !SM.valid || rdx > OSK_SUNMAP_SPAN * 0.35f || rdy > OSK_SUNMAP_SPAN * 0.35f;
    const f32 rdot = SM.valid ? (ref_sun[0] * sun_dir[0] + ref_sun[1] * sun_dir[1] + ref_sun[2] * sun_dir[2]) : -1.0f;
    const int sun_jumped = !SM.valid || rdot < 0.996f; /* > ~5 deg jump (wait / time-skip / boot) */

    if (teleported || sun_jumped) {
        /* Cold boot, teleport, or time-skip: seed sunlit if invalid and run the amortized double-buffered
         * pass (8 rows/frame, < 0.8 ms/frame, ready in ~130 ms) so frame 1 NEVER hits a 34 ms synchronous spike! */
        if (!SM.valid) {
            SM.ox = want_ox;
            SM.oy = want_oy;
            memcpy(SM.sun, sun_dir, sizeof SM.sun);
            memset(SM.vis, 255, N * N);
            show_snap();
            SM.valid = 1;
            SM.generation++;
        }
        SM.next_snap = 1;
        SM.next_ox = want_ox;
        SM.next_oy = want_oy;
        memcpy(SM.next_sun, sun_dir, sizeof SM.next_sun);
        SM.height_dirty = 0;
        SM.stage = 1;
        SM.stage_row = 0;
    }

    /* Amortized background recenter into double-buffered staging arrays (< 0.8 ms peak, ZERO 38 ms hitches!). */
    if (SM.stage == 0 && need_recenter) {
        SM.next_snap = 0;
        SM.next_ox = want_ox;
        SM.next_oy = want_oy;
        memcpy(SM.next_sun, sun_dir, sizeof SM.next_sun);
        SM.height_dirty = 0;
        SM.stage = 1;
        SM.stage_row = 0;
    }
    if (SM.stage == 1) {
        fill_heights_buf(SM.next_ox, SM.next_oy, SM.next_h_terr, SM.next_h_canopy);
        SM.stage = 2;
        SM.stage_row = 0;
        return;
    }
    if (SM.stage == 2) {
        const u32 rows = SM.next_snap ? ROWS_PER_FRAME : ROWS_MOVED;
        march_rows_buf(SM.next_h_terr, SM.next_h_canopy, SM.next_vis, SM.stage_row, rows, SM.next_sun);
        SM.stage_row += rows;
        if (SM.stage_row >= N) {
            const f32 old_ox = SM.ox, old_oy = SM.oy;
            SM.ox = SM.next_ox;
            SM.oy = SM.next_oy;
            memcpy(SM.sun, SM.next_sun, sizeof SM.sun);
            SM.cur ^= 1u; /* swap banks: the staged map becomes active, the old one is the next staging area */
            bind_banks();
            if (SM.next_snap) show_snap();
            else show_blend(old_ox, old_oy);
            SM.next_snap = 0;
            SM.stage = 0;
            SM.stage_row = 0;
            SM.row_cursor = 0;
            SM.sweep_dirty = 0;
            SM.generation++;
        }
        return;
    }

    /* Amortized sweep: a row per frame when sun drifts or sweep is in progress. */
    const int sun_drifted = sdot < 0.99995f; /* ~0.6 deg */
    if (SM.row_cursor == 0 && !sun_drifted) return;

    if (SM.row_cursor == 0) {
        memcpy(SM.sun, sun_dir, sizeof SM.sun);
        SM.sweep_dirty = 0;
    }
    /* March into the idle staging bank's rows (free while stage == 0: a rebuild rewrites every row), then copy
     * only rows that really changed. The generation (= the renderer's texture re-upload) moves once per sweep
     * when something changed, not on each of its frames. */
    const u32 y0 = SM.row_cursor;
    const u32 cnt = (y0 + ROWS_DRIFT <= N) ? ROWS_DRIFT : (N - y0);
    march_rows_buf(SM.h_terr, SM.h_canopy, SM.next_vis, y0, cnt, SM.sun);
    for (u32 y = y0; y < y0 + cnt && !SM.sweep_dirty; y++) SM.sweep_dirty = memcmp(SM.vis + y * N, SM.next_vis + y * N, N) != 0;
    SM.row_cursor += cnt;
    if (SM.row_cursor >= N) { /* the whole new map at once, blended in (vis is what a blend runs towards: never half-swept) */
        SM.row_cursor = 0;
        if (SM.sweep_dirty) {
            memcpy(SM.vis, SM.next_vis, N * N);
            show_blend(SM.ox, SM.oy);
            SM.generation++;
        }
        SM.sweep_dirty = 0;
    }
}

void osk_sunmap_get_view(OskSunMapView *out) {
    if (!out) return;
    if (!SM.init) osk_sunmap_init();
    out->pixels = SM.shown;
    out->width = N;
    out->height = N;
    out->origin_x = SM.ox;
    out->origin_y = SM.oy;
    out->world_span = OSK_SUNMAP_SPAN;
    out->strength = SM.valid ? SM.strength : 0.0f;
    out->generation = SM.generation;
}

f32 osk_sunmap_sample(f32 wx, f32 wy) {
    if (!SM.init || !SM.valid || SM.strength <= 0.001f) return 1.0f;
    const f32 fx = (wx - SM.ox) * (1.0f / STEP) - 0.5f;
    const f32 fy = (wy - SM.oy) * (1.0f / STEP) - 0.5f;
    if (fx < 0.0f || fy < 0.0f || fx >= (f32)(N - 1u) || fy >= (f32)(N - 1u)) return 1.0f;
    const u32 x0 = (u32)fx, y0 = (u32)fy;
    const f32 tx = fx - (f32)x0, ty = fy - (f32)y0;
    const f32 v00 = (f32)SM.shown[y0 * N + x0];
    const f32 v10 = (f32)SM.shown[y0 * N + x0 + 1u];
    const f32 v01 = (f32)SM.shown[(y0 + 1u) * N + x0];
    const f32 v11 = (f32)SM.shown[(y0 + 1u) * N + x0 + 1u];
    const f32 vx0 = v00 + (v10 - v00) * tx;
    const f32 vx1 = v01 + (v11 - v01) * tx;
    const f32 v = (vx0 + (vx1 - vx0) * ty) * (1.0f / 255.0f);
    return 1.0f + (v - 1.0f) * SM.strength;
}
