/* osk-sim: headless host driver for the integration layer (owner: lead).
 * Runs the real pipeline (paks -> stream -> residency -> world -> game -> draw list) against a mock
 * GPU (heap memory) along a scripted walk/flight, then prints stats and exports profiler CSV/JSON.
 *   osk-sim [--data DIR/] [--frames N] [--free] [--fly] [--x X --y Y [--z Z]] [--heading H] [--world FORMID]
 *           [--still] [--activate FRAME]... [--travel WORLD|0 INTERIOR X Y Z HEADING] [--door-test riverwood|whiterun]
 *           [--csv out.csv] [--json out.json] [--save FILE] [--load FILE] [--save-test DIR]
 *           [--probe X0 Y0 X1 Y1 STEP [--probe-interior CELL]] [--autoloot]
 *   --still       no scripted movement (stand and look)
 *   --pose X Y Z YAW PITCH HOUR WEATHER   fixed camera like ux0:data/opensk/gpu_matrix.txt poses (degrees; WEATHER form
 *                 id as a decimal or 0 = keep); with OSK_VCACHE_STATS=out.json for per-draw vertex statistics (T-E6)
 *   --activate F  press CROSS at frame F (door under the crosshair)
 *   --travel      teleport through the loading state at frame 0 (INTERIOR != 0 opens that interior cell)
 *   --door-test   scripted round trip through a real door (Riverwood Sleeping Giant Inn 0x133C6 or Whiterun
 *                 Breezehome 0x165A8): walk into the door (static collision must stop the player), activate,
 *                 wait for the interior, turn around, activate the exit door, wait for the exterior.
 *   --save FILE   write a save (engine/save format) at the end of the run (atomic temp + rename)
 *   --load FILE   load a save after init (location, player, clock/weather, quests) before the run
 *   --save-test D headless round trip: play, save to D/slot1.oss through the save worker, perturb the state
 *                 (teleport, time, weather, quest stage), load, compare; then corrupt the file and check it is
 *                 rejected. Exit code 0 = pass.
 *   --probe       occupancy map for authoring walk routes (T-P2): places the player capsule on every grid point
 *                 (exterior: on the terrain; --probe-interior: at z 8 inside that CELL, travelled to first) and
 *                 prints rows "MAP <y> <cells>" (north first): '.' free, '#' pushed out > 8 units (collision),
 *                 'v'/'^' fell/rose > 40 units (interiors). bench/routes/plan_walk.py turns it into waypoints.
 *   --new-game    T-NEWGAME: start a new game with the intro (MQ101 from stage 0: cart ride to Helgen ...), no
 *                 scripted movement; --race-accept S accepts the placeholder race menu after S seconds (default 5)
 *   --autoloot    I1 item capture script headless (as autoloot.txt): take the nearest item, open the nearest
 *                 container, search the nearest corpse; transfer screens are emulated (take all). Prints HOST timings.
 *   --people LEVELS FILE   who every placed actor is at these player levels (1,12,35), as CSV: level, ref, ACHR.npc, dressed,
 *                 base, entry, traits, stats, inventory, name source, its level, name, weapon, shield, ammunition, slots,
 *                 worn ARMAs, loot; then exits
 * OSK_REACH="PLACE X Y Z GX GY GZ [doors]": could a player with a controller get from there to there? (host/reach.h)
 * OSK_HOLES=FILE: what is hidden although it is in plain view, from the places in FILE (host/holes.h, scripts/holes_sweep.py).
 * OSK_FACTS=1: tells who stands in a T-pose or is frozen (host/facts.h, scripts/side_by_side.py).
 * OSK_PACE=FILE: where everybody walks and who sends them there, ten times a second (host/pace.h, scripts/pace_report.py).
 * OSK_SOAK="DIR [every=S burst=N health=S seed=N]": random saves and loads, compared, and memory lines (host/soak.h).
 * Benchmark routes: OSK_ROUTE=file [OSK_ROUTE_OUT=dir] [OSK_ROUTE_ONLY=name] osk-sim ... (route.h,
 * scripts/bench_slice.sh); the run then lasts until the routes finish.
 * Timings are HOST numbers (Mac), not Vita. */
#include "app/app_saves.h"
#include "dialogue/dialogue.h"
#include "app/host/facts.h"
#include "app/host/holes.h"
#include "app/host/pace.h"
#include "app/host/reach.h"
#include "app/host/soak.h"
#include "app/host/ui_shots.h"
#include "app/app.h"
#include "app/app_magic.h"
#include "app/app_script.h"
#include "ui/ui.h"
#include "ui/menu_art.h"
#include "game/player_body.h"
#include "ui/ui_console.h"
#include "app/people.h"
#include "app/route.h"
#include "app/quality.h"
#include "actor/actor.h"
#include "combat/combat.h"
#include "inventory/inventory.h"
#include "game/rec_lookup.h"
#include "quest/quest.h"
#include "save/save.h"
#include "core/jobs.h"
#include "core/log.h"
#include "fx/particles.h"
#include "core/profile.h"
#include "platform/platform.h"
#include "platform/thread.h"

#include <unistd.h>
#include <osk/mesh.h>
#include <osk/records_magic.h>
#include <osk/script.h>
#include <osk/texture.h>
#include <osk/world.h>

#include "gpu_pools.h"
#include "mock_submit.h"
#include "occ_oracle.h"
#include "vcache_stats.h"
#include "offview_stats.h"
#include "gfx/gxmcheck/gxc_sim.h"
#include "world/world.h"
#include "world/world_prop.h"
#include "asset/pak.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_H 65536
static void *g_mem[MAX_H];
static u32 g_next = 1;
static u64 g_bytes, g_peak;
static u32 g_creates[3], g_bad_magic;

/* Payloads carry a 16-byte header in front: [0] the T-VMEM pool block id (gpu_pools.h, 0 = model off), [1] the size. */
#define M_HDR 16u
static void *m_alloc_kind(u32 size, void **cookie, int kind) {
    u32 id = 0;
    if (hgp_alloc(size, kind, &id) < 0) return NULL; /* T-VMEM: no simulated GPU pool can hold it (as on the Vita) */
    u8 *p = (u8 *)malloc(M_HDR + (size ? size : 16));
    if (!p) { hgp_free(id, 0); return NULL; }
    ((u32 *)p)[0] = id;
    ((u32 *)p)[1] = size;
    *cookie = p + M_HDR;
    g_bytes += size;
    if (g_bytes > g_peak) g_peak = g_bytes;
    return p + M_HDR;
}
static void *m_alloc(void *u, u32 size, void **cookie) { return m_alloc_kind(size, cookie, HGP_MESH); }
static void *m_alloc_tex(void *u, u32 size, void **cookie) { return m_alloc_kind(size, cookie, HGP_TEX); }
static void *m_alloc_terr(void *u, u32 size, void **cookie) { return m_alloc_kind(size, cookie, HGP_TERRAIN); }
/* deferred: the renderer frees a created object's memory behind the GPU fence, a cancelled read at once */
static void m_release(void *cookie, int deferred) {
    u8 *p = (u8 *)cookie - M_HDR;
    hgp_free(((u32 *)p)[0], deferred);
    g_bytes -= ((u32 *)p)[1];
    free(p);
}
static void m_cancel(void *u, void *cookie) { m_release(cookie, 0); }
static u32 m_take(void *cookie, u32 magic, int kind) {
    if (*(u32 *)cookie != magic) g_bad_magic++;
    u32 h = 0; /* next free handle slot (a live slot is never reused: its payload would leak from the pool model) */
    for (u32 tries = 0; tries < MAX_H && (!h || g_mem[h]); tries++) h = g_next++ % MAX_H;
    g_mem[h] = cookie;
    g_creates[kind]++;
    return h;
}
static void m_destroy(void *u, u32 h) { if (h < MAX_H && g_mem[h]) { mock_submit_forget(h); m_release(g_mem[h], 1); g_mem[h] = NULL; } }
static OskGpuMesh m_mesh_create(void *u, void *c, const OskMaterialTextures *t) {
    u32 h = m_take(c, OSK_MESH_MAGIC, 0);
    mock_submit_mesh(h, c, t);
    return h;
}
static u8 g_first_mip[MAX_H];
static OskGpuTexture m_tex_create(void *u, void *c, u32 first_mip) {
    const u32 h = m_take(c, OSK_TEXTURE_MAGIC, 1);
    g_first_mip[h] = (u8)first_mip;
    return h;
}
const void *ui_shots_texture(u32 h, u32 *size, u32 *first_mip) { /* a texture's payload: header, then the mips from first_mip */
    if (h >= MAX_H || !g_mem[h]) return NULL;
    *size = ((u32 *)((u8 *)g_mem[h] - M_HDR))[1];
    *first_mip = g_first_mip[h];
    return g_mem[h];
}
static OskGpuMesh m_terr_create(void *u, void *c, const OskGpuTexture lt[4][5]) {
    u32 h = m_take(c, OSK_TERRAIN_MAGIC, 2);
    mock_submit_terrain(h, c, lt);
    return h;
}
static void m_mesh_set(void *u, OskGpuMesh m, const OskMaterialTextures *t) { mock_submit_mesh_textures(m, t); }
static void m_terr_set(void *u, OskGpuMesh m, const OskGpuTexture lt[4][5]) { if (m < MAX_H && g_mem[m]) mock_submit_terrain(m, g_mem[m], lt); }

static f32 g_frame_dt = 1.f / 30.f; /* T-M3: the quality profile's frame time (OSK_QUALITY; m1 = 1/30 s) */

static f32 dist2d(const f32 *a, const f32 *b) { return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1])); }

/* The map's places are discovered by walking near them, as on the Vita (main_vita.c): quest conditions read them
 * (GetMapMarkerVisible: MQ105 points at High Hrothgar once Ivarstead is discovered) and saves carry them. */
static void map_tick(const OskAppFrame *F) {
    if (F && !osk_app_is_paused()) osk_ui_map_update(F->player_pos, F->location_form, (int)F->interior);
}
static void map_extra(void *user, OskSaveWriter *w) {
    (void)user;
    osk_ui_map_write_chunk(w);
}

static const OskAppFrame *step(const OskInput *in, int realtime) {
    u64 fs = osk_time_us();
    osk_prof_frame_begin();
    const OskAppFrame *F = osk_app_frame(in, 1.f / 30.f);
    map_tick(F);
    osk_prof_frame_end();
    if (realtime) {
        u64 el = osk_time_us() - fs;
        if (el < 33333) osk_thread_sleep_us((u32)(33333 - el));
    }
    return F;
}

static void print_location(const char *what, const OskAppFrame *F) {
    const OskFrameView *v = &F->view;
    printf("[%s] %s %08x  pos %.0f %.0f %.0f  load %u ms  static inst %u  plights %u  env %u\n", what,
           F->interior ? "interior" : "world", F->location_form, F->player_pos[0], F->player_pos[1], F->player_pos[2],
           F->last_load_ms, F->static_instances, v->point_light_count, F->env_active);
    printf("    ambient %.3f %.3f %.3f  sun %.3f %.3f %.3f dir %.2f %.2f %.2f  fog %.3f %.3f %.3f %.0f..%.0f\n",
           v->ambient_color[0], v->ambient_color[1], v->ambient_color[2], v->sun_color[0], v->sun_color[1], v->sun_color[2],
           v->sun_dir[0], v->sun_dir[1], v->sun_dir[2], v->fog_color[0], v->fog_color[1], v->fog_color[2], v->fog_near, v->fog_far);
    for (u32 i = 0; i < v->point_light_count; i++)
        printf("    light %u: %.0f %.0f %.0f r %.0f  rgb %.3f %.3f %.3f\n", i, v->point_lights[i][0], v->point_lights[i][1],
               v->point_lights[i][2], v->point_lights[i][3], v->point_lights[i][4], v->point_lights[i][5], v->point_lights[i][6]);
}

/* Runs frames until cond holds (or max frames). */
#define RUN_UNTIL(cond, maxf)                                          \
    do {                                                               \
        for (int _i = 0; _i < (maxf); _i++) {                          \
            F = step(&in, realtime);                                   \
            frames++;                                                  \
            if (cond) break;                                           \
            if (!realtime) osk_thread_sleep_us(500); /* give IO time */ \
        }                                                              \
    } while (0)

/* --probe: see the header comment. */
static int probe_grid(const f32 box[5], u32 interior) {
    OskInput in = {0};
    const OskAppFrame *F = NULL;
    for (int i = 0; i < 60; i++) { F = step(&in, 0); osk_thread_sleep_us(2000); }
    if (interior) {
        f32 a[3] = {box[0], box[1], 8.f};
        if (osk_app_travel(0, interior, a, 0) != OSK_OK) { fprintf(stderr, "probe: interior %08x not found\n", interior); return 1; }
        for (int k = 0; k < 3000 && (F->transition != OSK_APP_TRANSITION_NONE || !F->interior); k++) {
            F = step(&in, 0);
            osk_thread_sleep_us(300);
        }
    }
    printf("MAP # x0 %.0f y0 %.0f step %.0f interior %08x: '.' free '#' pushed 'v' fell '^' rose\n", (double)box[0],
           (double)box[3], (double)box[4], (unsigned)interior);
    for (f32 y = box[3]; y >= box[1]; y -= box[4]) {
        char row[1024];
        int n = 0;
        for (f32 x = box[0]; x <= box[2] && n < (int)sizeof row - 1; x += box[4]) {
            f32 p[3] = {x, y, interior ? 8.f : -1e10f};
            osk_app_teleport(p, 0);
            int k = 0;
            do { F = step(&in, 0); osk_thread_sleep_us(300); } while ((F->static_cells_pending || k < 3) && ++k < 200);
            f32 dx = F->player_pos[0] - x, dy = F->player_pos[1] - y, dz = F->player_pos[2] - p[2];
            row[n++] = dx * dx + dy * dy > 64.f ? '#' : (interior && dz < -40.f) ? 'v' : (interior && dz > 40.f) ? '^' : '.';
        }
        row[n] = 0;
        printf("MAP %7.0f %s\n", (double)y, row);
        fflush(stdout);
    }
    return 0;
}

/* Door round trip. Returns 0 on success. */
static int door_test(int realtime, f32 walk_heading) {
    OskInput in = {0};
    const OskAppFrame *F = NULL;
    int frames = 0, fails = 0;
    RUN_UNTIL(F->transition == OSK_APP_TRANSITION_NONE, 40000);
    print_location("spawn", F);
    /* 1. walk into the door for 2 s: static collision must stop the player */
    f32 start[3];
    memcpy(start, F->player_pos, sizeof start);
    in.ly = 1.0f;
    for (int i = 0; i < 60; i++) { F = step(&in, realtime); frames++; }
    in.ly = 0.f;
    f32 moved = dist2d(start, F->player_pos);
    printf("[walk] pushed forward 2 s toward the door (heading %.2f): moved %.0f units, door target %08x -> %08x\n",
           walk_heading, moved, F->door_target, F->door_dest_cell);
    if (moved > 200.f) { printf("FAIL: player was not stopped by the door/wall\n"); fails++; }
    /* 2. activate */
    if (!F->door_target) { printf("FAIL: no door under the crosshair\n"); return 1; }
    u32 before = F->transitions_done, outside = F->location_form;
    in.pressed = OSK_BTN_CROSS;
    F = step(&in, realtime);
    in.pressed = 0;
    RUN_UNTIL(F->transitions_done > before && F->transition == OSK_APP_TRANSITION_NONE, 40000);
    print_location("entered", F);
    if (!F->interior) { printf("FAIL: not inside after activation\n"); return 1; }
    /* settle a second, check the player does not fall through the floor */
    f32 z0 = F->player_pos[2];
    for (int i = 0; i < 30; i++) { F = step(&in, realtime); frames++; }
    printf("[floor] z after 1 s inside: %.1f (arrival %.1f)\n", F->player_pos[2], z0);
    if (F->player_pos[2] < z0 - 64.f) { printf("FAIL: fell through the interior floor\n"); fails++; }
    /* 3. turn around towards the exit door */
    f32 here[3];
    memcpy(here, F->player_pos, sizeof here);
    f32 hd = 0;
    int found = 0;
    for (int k = 0; k < 16 && !found; k++) { /* sweep headings until the exit door is targeted */
        hd = 3.14159265f + (f32)((k + 1) / 2) * ((k & 1) ? 0.2f : -0.2f);
        osk_app_teleport(here, hd);
        for (int i = 0; i < 3; i++) { F = step(&in, realtime); frames++; }
        found = F->door_target != 0;
    }
    if (!found) {
        printf("FAIL: exit door not found from the arrival marker (pos %.0f %.0f %.0f, static %u)\n", F->player_pos[0],
               F->player_pos[1], F->player_pos[2], F->static_instances);
        return 1;
    }
    printf("[exit] door %08x -> %08x (turned to heading %.2f)\n", F->door_target, F->door_dest_cell, hd);
    before = F->transitions_done;
    in.pressed = OSK_BTN_CROSS;
    F = step(&in, realtime);
    in.pressed = 0;
    RUN_UNTIL(F->transitions_done > before && F->transition == OSK_APP_TRANSITION_NONE, 40000);
    print_location("exited", F);
    if (F->interior || F->location_form != outside) { printf("FAIL: not back in world %08x\n", outside); fails++; }
    printf("door test: %s (%d frames)\n", fails ? "FAILED" : "OK", frames);
    return fails ? 1 : 0;
}

/* ------------------------------------------------------------------ save / load (U1) */
#define SAVE_CAP (8u << 20)
static u8 *g_save_buf;

typedef struct StateDigest {
    f32 pos[3], heading_unused;
    u32 interior, location;
    f32 hour;
    u32 weather;
    u32 quest_bytes, quest_crc; /* quest module state (quests, stages, objectives, aliases, globals, refs, values) */
    u32 vm_bytes, vm_crc;       /* embedded script VM blob (osk_script_save) */
    u32 running;
    u32 inv_crc, witems_crc, loot_crc; /* I1: INVT / WITM / LOOT blobs */
    const u8 *quest; /* its bytes, for quest_equal */
} StateDigest;

static void digest(StateDigest *d, const OskAppFrame *F) {
    memset(d, 0, sizeof *d);
    memcpy(d->pos, F->player_pos, sizeof d->pos);
    d->interior = F->interior;
    d->location = F->location_form;
    d->hour = F->hour;
    d->weather = F->weather_form_id;
    {
        static u8 ib[256u << 10];
        u32 n = osk_inv_save(ib, sizeof ib);
        d->inv_crc = osk_crc32(0, ib, n);
        n = osk_witems_save(ib, sizeof ib);
        d->witems_crc = osk_crc32(0, ib, n);
        n = osk_loot_save(ib, sizeof ib);
        d->loot_crc = osk_crc32(0, ib, n);
    }
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        static u8 qb[4u << 20];
        u32 n = osk_quest_save(qs, qb, sizeof qb), split = n;
        /* the VM blob is the tail: [u32 vm_bytes][OSCS header ...] */
        for (u32 o = n >= 8 ? n - 8 : 0; o >= 8; o--) {
            u32 magic, len;
            memcpy(&magic, qb + o, 4);
            memcpy(&len, qb + o - 4, 4);
            if (magic == OSK_SCR_MAGIC_SAVE && o + len == n) { split = o - 4; break; }
        }
        if (getenv("OSK_SIM_DUMP_QUEST")) { /* debugging aid: quest blobs per digest */
            static int k;
            char fn[600];
            snprintf(fn, sizeof fn, "%s%d.bin", getenv("OSK_SIM_DUMP_QUEST"), k++);
            FILE *f = fopen(fn, "wb");
            if (f) { fwrite(qb, 1, n, f); fclose(f); }
        }
        d->quest_bytes = split;
        d->vm_crc = osk_crc32(0, qb + split, n - split);
        if (split >= 12) memset(qb + 8, 0, 4); /* total size field includes the VM blob */
        static u8 *kept[8]; /* (a digest stays good until eight later ones) */
        static u32 at;
        at = (at + 1u) % 8u;
        kept[at] = (u8 *)realloc(kept[at], split ? split : 1u);
        if (kept[at]) memcpy(kept[at], qb, split);
        d->quest = kept[at];
        d->quest_crc = osk_crc32(0, qb, split);
        d->vm_bytes = n - split;
        OskQuestStats st;
        osk_quest_sys_stats(qs, &st);
        d->running = st.quests_running;
    }
}

static void print_digest(const char *what, const StateDigest *d) {
    printf("[%s] %s %08x pos %.2f %.2f %.2f hour %.4f weather %08x quests running %u state %u B crc %08x vm %u B crc %08x "
           "items inv %08x witm %08x loot %08x\n",
           what, d->interior ? "interior" : "world", d->location, d->pos[0], d->pos[1], d->pos[2], d->hour, d->weather,
           d->running, d->quest_bytes, d->quest_crc, d->vm_bytes, d->vm_crc, d->inv_crc, d->witems_crc, d->loot_crc);
}

/* The same quest state, but for whether somebody's scripts were told yet that they loaded (RS_LOADED, RS_UNLOADED: bits 17
 * and 18 of a reference's flags): loading a game tells all who are there at once, a running one a few an update. */
static int quest_equal(const StateDigest *a, const StateDigest *b) {
    if (a->quest_bytes != b->quest_bytes) return 0;
    if (a->quest_crc == b->quest_crc) return 1;
    u32 told = 0;
    for (u32 i = 0; a->quest && b->quest && i < a->quest_bytes; i++) {
        const u8 x = a->quest[i] ^ b->quest[i];
        if (x & ~6u) return 0;
        told += x != 0;
    }
    if (told) printf("quest state: %u references told of their loading only by the load\n", (unsigned)told);
    return told && told <= 64u;
}
static int digest_equal(const StateDigest *a, const StateDigest *b) {
    int ok = 1;
    for (int i = 0; i < 3; i++) ok &= fabsf(a->pos[i] - b->pos[i]) < 0.01f;
    ok &= a->interior == b->interior && a->location == b->location;
    ok &= fabsf(a->hour - b->hour) < 1e-3f && a->weather == b->weather;
    ok &= quest_equal(a, b);
    ok &= a->inv_crc == b->inv_crc && a->witems_crc == b->witems_crc && a->loot_crc == b->loot_crc;
    return ok;
}

static u32 save_now(void) {
    OskSaveMeta m;
    memset(&m, 0, sizeof m);
    m.label = "OSK-SIM";
    m.save_index = 1;
    u64 t0 = osk_time_us();
    u32 n = osk_app_save_state(g_save_buf, SAVE_CAP, &m, map_extra, NULL);
    printf("HOST: serialise %u bytes in %.3f ms (game thread)\n", n, (double)(osk_time_us() - t0) / 1000.0);
    return n;
}

/* Runs paused frames until the load's location switch has happened and the arrival is ready (FADE_IN) or idle. */
static const OskAppFrame *finish_load(int realtime) {
    OskInput in = {0};
    const OskAppFrame *F = NULL;
    u64 t0 = osk_time_us();
    for (int i = 0; i < 40000; i++) {
        F = step(&in, realtime);
        if (i > 0 && (F->transition == OSK_APP_TRANSITION_FADE_IN || F->transition == OSK_APP_TRANSITION_NONE)) break;
        if (!realtime) osk_thread_sleep_us(500);
    }
    printf("HOST: load (switch + stream + arrival) %.1f ms wall, last_load_ms %u\n", (double)(osk_time_us() - t0) / 1000.0,
           F->last_load_ms);
    return F;
}

static int load_file(const char *path, int realtime) {
    s64 n = osk_save_read_file(path, g_save_buf, SAVE_CAP);
    if (n < 0) { fprintf(stderr, "load %s failed (%d)\n", path, (int)n); return 1; }
    osk_app_pause(1);
    OskResult r = osk_app_load_state(g_save_buf, (u32)n);
    if (r != OSK_OK) { fprintf(stderr, "load state rejected (%d)\n", (int)r); osk_app_pause(0); return 1; }
    OskSaveImage img;
    if (osk_save_parse(g_save_buf, (u32)n, &img) == OSK_OK) osk_ui_map_read_chunk(&img);
    const OskAppFrame *F = finish_load(realtime);
    osk_app_pause(0);
    StateDigest d;
    digest(&d, F);
    print_digest("loaded", &d);
    return 0;
}

/* I1: emulates the transfer screen headlessly (take everything); returns the stacks moved. */
static u32 sim_loot(const OskAppLootRequest *r) {
    if (osk_app_script_put(r->ref, r->base, r->kind)) return 0;
    u64 t0 = osk_time_us();
    OskInventory *c = osk_loot_open(r->ref, r->base, r->kind);
    u32 open_us = (u32)(osk_time_us() - t0), moved = 0, stacks = c ? c->n : 0;
    t0 = osk_time_us();
    while (c && c->n) {
        OskInvStack s = c->s[c->n - 1];
        s32 n = osk_inv_transfer(c, (u32)(c->n - 1), s.count, osk_inv_player(), r->owned ? OSK_INVF_STOLEN : 0);
        if (n <= 0) break;
        osk_app_item_acquired(s.form, n, r->ref, (int)r->owned);
        moved++;
    }
    if (moved) osk_loot_touch(r->ref);
    printf("HOST loot %s %08x (%s): open+resolve %u us, %u stacks, take all %u us\n",
           r->kind == OSK_CONT_KIND_CORPSE ? "corpse" : "container", (unsigned)r->ref, r->name, open_us, stacks,
           (unsigned)(osk_time_us() - t0));
    return moved;
}

/* I1: takes the nearest loose item and empties the nearest container (direct API, no aiming); 0 if none found. */
static int sim_take_nearby(const f32 pos[3], u32 *item_ref, u32 *cont_ref) {
    const OskWorldCell *cells[64];
    u32 nc = osk_world_ready_cells(cells, 64);
    f32 bi = 1e12f, bc = 1e12f;
    OskWorldItemTarget ti, tc;
    memset(&ti, 0, sizeof ti);
    memset(&tc, 0, sizeof tc);
    for (u32 c = 0; c < nc; c++)
        for (u32 r = 0; r < cells[c]->ref_count; r++) {
            const OskCellRef *ref = &cells[c]->refs[r];
            if ((ref->flags & OSK_REFF_MARKER) || !osk_world_ref_enabled(cells[c]->id, r)) continue;
            f32 dx = ref->pos[0] - pos[0], dy = ref->pos[1] - pos[1], d2 = dx * dx + dy * dy;
            if (osk_items_is_container(ref->base_form_id)) {
                if (d2 < bc) bc = d2, tc.type = OSK_WTARGET_CONTAINER, tc.ref = ref->form_id, tc.base = ref->base_form_id;
            } else if (osk_items_kind(ref->base_form_id) != OSK_ITEM_NONE && !osk_witems_is_taken(ref->form_id)) {
                if (d2 < bi) bi = d2, ti.type = OSK_WTARGET_ITEM, ti.ref = ref->form_id, ti.base = ref->base_form_id, ti.count = 1;
            }
        }
    if (!ti.type || !tc.type) return 0;
    if (osk_witems_take(&ti) <= 0) return 0;
    OskAppLootRequest lr;
    memset(&lr, 0, sizeof lr);
    lr.ref = tc.ref, lr.base = tc.base, lr.kind = OSK_CONT_KIND_CONTAINER;
    snprintf(lr.name, sizeof lr.name, "save-test");
    sim_loot(&lr);
    *item_ref = ti.ref;
    *cont_ref = tc.ref;
    printf("items: took %08x (base %08x), emptied container %08x (base %08x)\n", (unsigned)ti.ref, (unsigned)ti.base,
           (unsigned)tc.ref, (unsigned)tc.base);
    return 1;
}

/* issue #16: nobody shouts before a word of power is unlocked. The magic menu's view of Unrelenting Force as its words go
 * from unknown to taught to unlocked in the quest state: -1 = not in the menu, else the words the player can use. */
static int shout_words_shown(u32 shout) {
    OskUiSpell s[128];
    const u32 n = osk_app_ui_magic()->list(s, 128);
    for (u32 i = 0; i < n; i++)
        if (s[i].kind == OSK_UI_SHOUT && s[i].form == shout) return s[i].words;
    return -1;
}
static int shout_test(void) {
    enum { FORCE = 0x00013E07 };
    OskRecLookup shou;
    OskRecShou rec;
    osk_rec_lookup_open(&shou, OSK_FOURCC('S', 'H', 'O', 'U'));
    const int known = osk_rec_lookup_row(&shou, FORCE, &rec, sizeof rec);
    osk_rec_lookup_close(&shou);
    if (!known) return 0; /* no magic records in this data */
    const u32 *woop = rec.words;
    OskQuestSys *qs = osk_quest_app_sys();
    OskUiSpell s[128];
    int fails = 0;
    if (!qs) return 0;
    osk_app_new_game(0);
    qs = osk_quest_app_sys();
    const u32 n = osk_app_ui_magic()->list(s, 128);
    for (u32 i = 0; i < n; i++) fails += s[i].kind == OSK_UI_SHOUT;
    if (fails) printf("FAIL: %d shouts in the menu of a new game\n", fails);
    osk_quest_set_word_state(qs, woop[0], OSK_QWORD_LEARNED);
    int got[4] = {shout_words_shown(FORCE)};
    for (int k = 0; k < 3; k++) {
        osk_quest_set_word_state(qs, woop[k], OSK_QWORD_UNLOCKED);
        got[k + 1] = shout_words_shown(FORCE);
    }
    if (got[0] != 0 || got[1] != 1 || got[2] != 2 || got[3] != 3) fails++;
    printf("%sshouts: none in a new game; Unrelenting Force taught %d, then %d %d %d words\n", fails ? "FAIL: " : "", got[0], got[1],
           got[2], got[3]);
    return fails;
}

static int save_test(const char *dir, int realtime, int frames) {
    int fails = 0;
    OskInput in = {0};
    const OskAppFrame *F = NULL;
    /* 1. play: settle the spawn, walk a bit */
    for (int i = 0; i < 40000; i++) {
        F = step(&in, realtime);
        if (F->transition == OSK_APP_TRANSITION_NONE) break;
        if (!realtime) osk_thread_sleep_us(500);
    }
    in.ly = 1.f;
    for (int i = 0; i < frames; i++) F = step(&in, realtime);
    in.ly = 0.f;
    for (int i = 0; i < 30; i++) F = step(&in, realtime); /* come to rest */
    /* 2. pause: nothing may advance */
    StateDigest before_pause, after_pause, saved, perturbed, loaded;
    osk_app_pause(1);
    F = step(&in, realtime);
    digest(&before_pause, F);
    in.ly = 1.f;
    in.pressed = OSK_BTN_CROSS;
    for (int i = 0; i < 60; i++) F = step(&in, realtime);
    in.ly = 0.f;
    in.pressed = 0;
    digest(&after_pause, F);
    if (!digest_equal(&before_pause, &after_pause)) { printf("FAIL: state advanced while paused\n"); fails++; }
    else printf("pause: 60 frames with input, state unchanged (time %.4f)\n", after_pause.hour);
    /* A1: kill one loaded actor before saving: it must be dead (and lie where it fell) after the load */
    u32 victim = 0;
    f32 vpos[3] = {0, 0, 0};
    {
        OskActorState as[64];
        u32 na = osk_actors_list(as, 64);
        for (u32 i = 0; i < na && !victim; i++)
            if (!as[i].dead) { victim = as[i].ref_id; memcpy(vpos, as[i].pos, sizeof vpos); }
        if (victim) {
            osk_actors_command(victim, OSK_ACTOR_CMD_DIE);
            printf("actors: killed %08x at %.0f %.0f %.0f before saving (%u loaded)\n", (unsigned)victim, (double)vpos[0],
                   (double)vpos[1], (double)vpos[2], na);
        } else {
            printf("actors: none loaded (actor check skipped)\n");
        }
    }
    /* I1: take a loose item and loot a container before saving: both must come back after the load */
    u32 item_ref = 0, cont_ref = 0;
    int have_items = sim_take_nearby(F->player_pos, &item_ref, &cont_ref);
    if (!have_items) printf("items: no loose item + container loaded (item check skipped)\n");
    F = step(&in, realtime);
    /* 3. save through the worker */
    OskQuestSys *qs = osk_quest_app_sys();
    digest(&saved, F);
    print_digest("saved", &saved);
    u32 n = save_now();
    if (!n) { printf("FAIL: save image\n"); return 1; }
    if (osk_save_io_init(dir, SAVE_CAP) != OSK_OK) { printf("FAIL: save io init\n"); return 1; }
    u64 t0 = osk_time_us();
    if (osk_save_io_write(1, g_save_buf, n) != OSK_OK) { printf("FAIL: queue write\n"); fails++; }
    u32 polls = 0;
    OskSaveIoResult res;
    memset(&res, 0, sizeof res);
    while (!osk_save_io_poll(&res)) { F = step(&in, realtime); polls++; if (!realtime) osk_thread_sleep_us(200); }
    printf("HOST: worker write %u bytes: result %d, io %.2f ms, %u game frames ran meanwhile (%.2f ms wall)\n", n,
           (int)res.result, (double)res.io_us / 1000.0, polls, (double)(osk_time_us() - t0) / 1000.0);
    if (res.result != OSK_OK) fails++;
    const OskSaveSlotInfo *si = osk_save_io_slot(1);
    if (!si || !si->valid || si->hdr.file_size != n) { printf("FAIL: slot scan after write\n"); fails++; }
    else printf("slot 1: label %s playtime %llu ms day %u %.2f h\n", si->hdr.label, (unsigned long long)si->hdr.playtime_ms,
                si->hdr.game_day, (double)si->hdr.game_hour);
    /* 4. perturb */
    osk_app_pause(0);
    f32 far[3] = {F->player_pos[0] + 3000.f, F->player_pos[1] - 2500.f, -1e10f};
    osk_app_teleport(far, 1.0f);
    osk_app_set_time(3.5f);
    if (qs) {
        osk_quest_start(qs, 0x0003372B); /* MQ101 (no-op on synthetic data) */
        osk_quest_set_stage(qs, 0x0003372B, 5);
        u32 forms[8];
        u32 nt = osk_quest_list_touched(qs, forms, 8);
        if (nt) osk_quest_stop(qs, forms[0]);
    }
    osk_actors_revive_all(); /* A1: perturb the actor state too */
    if (have_items) { /* I1: perturb inventory / taken refs / containers */
        osk_witems_set_taken(item_ref, 0);
        osk_inv_add(osk_inv_player(), OSK_FORM_GOLD, 1234, 0);
        OskInventory *c = osk_loot_open(cont_ref, 0, OSK_CONT_KIND_CONTAINER);
        if (c) osk_inv_add(c, OSK_FORM_GOLD, 99, 0);
    }
    for (int i = 0; i < 90; i++) F = step(&in, realtime);
    digest(&perturbed, F);
    print_digest("perturbed", &perturbed);
    if (digest_equal(&perturbed, &saved)) { printf("FAIL: perturbation did not change the state\n"); fails++; }
    /* 5. load through the worker */
    if (osk_save_io_read(1) != OSK_OK) { printf("FAIL: queue read\n"); return 1; }
    while (!osk_save_io_poll(&res)) { F = step(&in, realtime); if (!realtime) osk_thread_sleep_us(200); }
    printf("HOST: worker read+validate %u bytes in %.2f ms -> %d\n", res.size, (double)res.io_us / 1000.0, (int)res.result);
    if (res.result != OSK_OK) { printf("FAIL: read\n"); return 1; }
    osk_app_pause(1);
    t0 = osk_time_us();
    if (osk_app_load_state(res.data, res.size) != OSK_OK) { printf("FAIL: load state\n"); fails++; }
    printf("HOST: load_state (parse + quest restore) %.3f ms (game thread)\n", (double)(osk_time_us() - t0) / 1000.0);
    F = finish_load(realtime);
    digest(&loaded, F);
    print_digest("loaded", &loaded);
    if (!digest_equal(&saved, &loaded)) { printf("FAIL: loaded state differs from the saved state\n"); fails++; }
    else printf("round trip: player/location/time/weather/quest/inventory/taken/container state identical\n");
    if (have_items) {
        if (!osk_witems_is_taken(item_ref)) { printf("FAIL: taken item ref back after load\n"); fails++; }
        else printf("items: %08x still taken, %u taken refs, %u stored containers, %u stacks carried\n", (unsigned)item_ref,
                    osk_witems_taken_count(), osk_loot_stored(), (unsigned)osk_inv_player()->n);
    }
    if (victim) { /* A1: dead again, respawned where it fell */
        for (int i = 0; i < 120; i++) F = step(&in, realtime);
        OskActorState st;
        int known = osk_actors_get(victim, &st);
        f32 dx = st.pos[0] - vpos[0], dy = st.pos[1] - vpos[1];
        printf("actors: after load %08x dead %d loaded %d at %.0f %.0f %.0f (%.1f units from where it fell)\n",
               (unsigned)victim, osk_actors_is_dead(victim), known ? st.loaded : -1, (double)st.pos[0], (double)st.pos[1],
               (double)st.pos[2], (double)sqrtf(dx * dx + dy * dy));
        if (!osk_actors_is_dead(victim)) { printf("FAIL: killed actor alive after load\n"); fails++; }
        if (known && st.loaded && dx * dx + dy * dy > 4.f) { printf("FAIL: killed actor moved\n"); fails++; }
    }
    /* Q3: osk_quest_load resets the VM (osk_script_reset) and restores live script threads (STK2), so the VM blob
     * must come back byte for byte (instances, variables, timers, threads) */
    if (saved.vm_bytes != loaded.vm_bytes || saved.vm_crc != loaded.vm_crc) {
        printf("FAIL: script VM state differs after load (%u B crc %08x -> %u B crc %08x)\n", saved.vm_bytes, saved.vm_crc,
               loaded.vm_bytes, loaded.vm_crc);
        fails++;
    } else if (qs) {
        OskScriptStats ss;
        osk_script_stats(osk_quest_vm(qs), &ss);
        printf("round trip: script VM identical (%u B, %u instances, %u threads restored, %u dropped)\n", loaded.vm_bytes,
               ss.instances, ss.stacks_restored, ss.stacks_dropped_on_load);
        if (ss.stacks_dropped_on_load) { printf("FAIL: script threads dropped on load\n"); fails++; }
    }
    osk_app_pause(0);
    /* 6. corruption: body byte flip -> rejected on load; header corruption -> flagged by fast header-only scan */
    char path[512];
    snprintf(path, sizeof path, "%sslot1.oss", dir);
    g_save_buf[n / 2] ^= 0x5A;
    int mem_rejected = osk_app_load_state(g_save_buf, n) == OSK_ERR_FORMAT;
    if (osk_save_write_file(path, g_save_buf, n) != OSK_OK) fails++;
    char bak[520];
    snprintf(bak, sizeof bak, "%s.bak", path);
    osk_savefs_remove(bak);
    s64 rr = osk_save_read_file(path, g_save_buf, SAVE_CAP);
    printf("corruption: in-memory %s, file read -> %d (%s)\n", mem_rejected ? "rejected" : "ACCEPTED", (int)rr,
           rr == OSK_ERR_FORMAT ? "rejected" : "ACCEPTED");
    if (!mem_rejected || rr != OSK_ERR_FORMAT) fails++;
    /* Corrupt the header magic to verify header-only slot scan flags damaged headers without reading multi-MB bodies. */
    g_save_buf[0] ^= 0xFF;
    if (osk_savefs_write(path, g_save_buf, n) != OSK_OK) fails++;
    osk_savefs_remove(bak);
    osk_save_io_scan();
    while (!osk_save_io_poll(&res)) osk_thread_sleep_us(200);
    if (!osk_save_io_slot(1)->corrupt) { printf("FAIL: scan did not flag the corrupt slot\n"); fails++; }
    osk_save_io_delete(1);
    while (!osk_save_io_poll(&res)) osk_thread_sleep_us(200);
    osk_save_io_shutdown();
    fails += shout_test();
    printf("save test: %s\n", fails ? "FAILED" : "OK");
    return fails ? 1 : 0;
}

static u32 soak_save(u8 **image) { *image = g_save_buf; return save_now(); }
static const OskAppFrame *reach_step(void) { const OskInput none = {0}; return step(&none, 0); }
static int soak_load(const char *path) { return load_file(path, 0); }

#ifdef __APPLE__
#include <mach-o/getsect.h>
#include <mach-o/dyld.h>
#include <malloc/malloc.h>
extern const struct mach_header_64 _mh_execute_header;
/* Every static variable of the program, as raw memory: scripts/load_leaks.py names those that a load left behind. */
static void dump_statics(const char *file) {
    static const char *const sec[] = {"__data", "__bss", "__common"};
    FILE *f = fopen(file, "wb");
    for (int i = 0; f && i < 3; i++) {
        unsigned long n = 0;
        const u8 *p = getsectiondata(&_mh_execute_header, "__DATA", sec[i], &n);
        const u64 h[3] = {p ? (u64)(p - (const u8 *)_dyld_get_image_vmaddr_slide(0)) : 0, n, (u64)_dyld_get_image_vmaddr_slide(0)};
        fwrite(h, 1, sizeof h, f);
        if (p) fwrite(p, 1, n, f);
    }
    const void *qs = osk_quest_app_sys(); /* and the quest system, which is not static: at an address of its own */
    if (f && qs) {
        const u64 h[3] = {0x7e0000000000ull, malloc_size(qs), 0};
        fwrite(h, 1, sizeof h, f);
        fwrite(qs, 1, h[1], f);
    }
    if (f) fclose(f);
}
#else
static void dump_statics(const char *file) { (void)file; }
#endif
/* the steps of OSK_SIM_SCRIPT (app/app_script.h) that are the simulator's own */
static int script_other(const char *cmd, const char *a, const OskAppFrame *F, f32 waited, f32 limit) {
    (void)F;
    if (!strcmp(cmd, "mode")) { /* 0 Performance, 1 Visuals, 2 Battery: the settings menu's mode, without the renderer */
        static OskQuality q;
        osk_quality_preset(&q, osk_quality_mode(atoi(a)));
        osk_app_set_quality(&q);
    } else if (!strcmp(cmd, "autosave")) { /* as main_vita's autosave: waits for the quests still starting, 10 s at most */
        if (!osk_app_save_settled() && waited < 10.f) return 0;
        printf("script: autosave after waiting %.2f s for quest starts\n", (double)waited);
        const u32 n = save_now();
        if (!n || osk_save_write_file(a, g_save_buf, n) != OSK_OK) printf("script: save FAILED\n");
    } else if (!strcmp(cmd, "save")) {
        const u32 n = save_now();
        if (!n || osk_save_write_file(a, g_save_buf, n) != OSK_OK) printf("script: save FAILED\n");
    }
    else if (!strcmp(cmd, "statics")) dump_statics(a);
    else if (!strcmp(cmd, "load")) {
        osk_app_load_check(1);
        if (load_file(a, 0)) printf("script: load FAILED\n");
    }
    else if (!strcmp(cmd, "reload")) {
        if (!osk_app_death_over() && waited < limit) return 0;
        printf("script: dead %d, death over %d after %.1f s, health %.0f\n", osk_app_player_dead(), osk_app_death_over(), (double)waited, (double)osk_app_combat_info()->av[0]);
        if (load_file(a, 0)) printf("script: load FAILED\n");
        printf("script: after the load: dead %d, health %.0f\n", osk_app_player_dead(), (double)osk_app_combat_info()->av[0]);
    }
    else if (!strcmp(cmd, "hostiles")) {
        char in[100] = "", out[100] = "", row[512];
        sscanf(a, "%99s %99s", in, out);
        FILE *fi = fopen(in, "r"), *fo = fi ? fopen(out, "w") : NULL;
        u32 n = 0, yes = 0, ref, base, npc;
        while (fo && fgets(row, sizeof row, fi)) {
            if (sscanf(row, "%x,%x,%x", &ref, &base, &npc) != 3) continue; /* the header, the rest of a long row */
            const f32 range = osk_quest_actor_aggro_range(osk_quest_app_sys(), ref, npc, 1024.f);
            fprintf(fo, "%08X,%.0f\n", ref, (double)range);
            n++, yes += range > 0.f;
        }
        if (fo) fclose(fo);
        if (fi) fclose(fi);
        printf("script: %u of %u actors attack the player\n", yes, n);
    } else return -1;
    return 1;
}

static int people_census(const char *levels, const char *file) {
    OskRecLookup t;
    FILE *f = fopen(file, "w");
    u32 *ids, n;
    if (!f || !osk_rec_lookup_open(&t, OSK_FOURCC('A', 'C', 'H', 'R'))) return 1;
    n = t.hdr.count, ids = t.keys;
    for (const char *p = levels; p && *p; p = strchr(p, ','), p = p ? p + 1 : NULL) {
        const int level = atoi(p);
        char cmd[48];
        snprintf(cmd, sizeof cmd, "player.setlevel %d", level);
        osk_console_exec(cmd);
        for (u32 i = 0; i < n; i++) {
            OskRecActorRef r;
            OskQuestPerson q;
            static OskActorPerson a;
            char name[64];
            if (!osk_rec_lookup_row(&t, ids[i], &r, sizeof r)) continue;
            memset(&a, 0, sizeof a);
            const int own = app_person_dress(ids[i], r.npc, 0, &a);
            osk_quest_person(osk_quest_app_sys(), ids[i], r.npc, 0, &q);
            app_person_name(ids[i], own ? a.npc : r.npc, name, sizeof name);
            u32 h[3] = {0, 0, 0};
            for (u32 k = 0; k < a.held_n; k++) {
                const u8 kd = osk_items_kind(a.held[k][3]);
                h[kd == OSK_ITEM_WEAPON ? 0 : kd == OSK_ITEM_ARMOR ? 1 : 2] = a.held[k][3];
                const u64 key = (u64)a.held[k][0] | (u64)a.held[k][1] << 32;
                if (key && !osk_assets_find(key, NULL)) printf("people: %08x holds %08x: no mesh\n", ids[i], a.held[k][3]);
            }
            fprintf(f, "%d,%08X,%08X,%d,%08X,%08X,%08X,%08X,%08X,%08X,%d,%s,%08X,%08X,%08X,%X,", level, ids[i], r.npc, own, q.base, q.entry,
                    q.traits, q.stats, q.inventory, q.named, q.level, name, h[0], h[1], h[2], a.covered);
            u32 meshes = 0;
            for (u32 k = 0; k < a.worn_n; k++) {
                const u64 key = (u64)a.worn[k][0] | (u64)a.worn[k][1] << 32;
                if (!osk_assets_find(key, NULL)) printf("people: %08x wears %08x: no mesh\n", ids[i], a.worn[k][3]);
                fprintf(f, "%s%08X", k ? " " : "", a.worn[k][3]);
                meshes += !(a.worn[k][2] & 0x200u) || (a.worn[k][2] & 4u);
            }
            const OskRecNpcLook *b = own ? osk_actors_body(a.traits) : NULL;
            fprintf(f, ",%u,%u", meshes, b ? b->meshes.count : 0);
            fprintf(f, ",");
            OskInventory *c = osk_loot_open(ids[i], own ? a.npc : r.npc, OSK_CONT_KIND_CORPSE);
            for (u32 k = 0; c && k < c->n; k++) fprintf(f, "%s%08X*%d", k ? " " : "", osk_item_base(c->s[k].form), (int)c->s[k].count);
            osk_loot_forget(ids[i]);
            fprintf(f, "\n");
        }
    }
    fclose(f);
    osk_rec_lookup_close(&t);
    return 0;
}

#include "app/side_brain.h"
void side_player_init(const char *data); /* host/side_player.c */
/* The converted data, as every host test names it: $OSK_DATA, else the folder the build was configured with
 * (OSK_DEFAULT_DATA, which a release build keeps relative so no folder of the build machine goes out with it).
 * --data overrides it. */
static const char *default_data_dir(void) {
    static char buf[1024];
    const char *d = getenv("OSK_DATA");
    if (d && *d) { /* paths are joined by concatenation, so the folder needs its trailing slash */
        size_t n = strlen(d);
        snprintf(buf, sizeof buf, "%s%s", d, n && d[n - 1] == '/' ? "" : "/");
        return buf;
    }
    snprintf(buf, sizeof buf, "%s/", OSK_DEFAULT_DATA);
    return buf;
}

/* The map screen's local map around the player, once all of it is there. */
static void local_map_shot(const OskAppFrame *F, const char *png) {
    const OskUiLocalMap *l = osk_app_local_map();
    const OskDrawItem *game = F->draws.items;
    const u32 hands = F->fp_first, hand_count = F->fp_count;
    const f32 at[2] = {F->player_pos[0], F->player_pos[1]}, all = l->area[2] - l->area[0];
    f32 width = (f32)atof(getenv("OSK_SHOT_LOCAL"));
    if (width <= 0.f) width = all < 5333.f ? 5333.f : all > 12288.f ? 12288.f : all;
    const OskAppFrame *M = NULL;
    u32 least = ~0u, most = 0, same = 0, land = 0;
    for (u32 i = 0; i < 400u; i++) {
        M = osk_app_local_map_frame(at, width);
        if (i < 300u) continue;
        if (M->draws.count < least) least = M->draws.count;
        if (M->draws.count > most) most = M->draws.count;
        same += M->draws.items == game;
    }
    for (u32 i = 0; i < M->draws.count; i++) land += M->draws.items[i].pass == OSK_PASS_TERRAIN;
    printf("local map: %s: %.0f wide of %.0f x %.0f, %u to %u draws, %u of land; in the game's list's memory %u of 100 times (its hands: %u from %u)\n", png,
           (double)width, (double)all, (double)(l->area[3] - l->area[1]), (unsigned)least, (unsigned)most, (unsigned)land, (unsigned)same, (unsigned)hand_count, (unsigned)hands);
    if (ui_shots_world(&M->view, &M->draws, png)) printf("shot: %s FAILED\n", png);
}

int main(int argc, char **argv) {
    const char *data = default_data_dir(), *csv = NULL, *json = NULL;
    int frames = 1800, free_cam = 0, fly = 0, realtime = 1;
    f32 x = 0, y = 0, z = -1e10f, heading = 0.35f;
    int have_xy = 0, still = 0, have_heading = 0, have_pose = 0;
    f32 pose[7] = {0};
    int activate[16], nact = 0;
    u32 world = 0;
    int travel = 0;
    u32 travel_world = 0, travel_int = 0;
    f32 travel_pos[3] = {0, 0, 0}, travel_h = 0;
    const char *door = NULL;
    f32 probe[5] = {0};
    int do_probe = 0;
    u32 probe_interior = 0;
    const char *save_path = NULL, *load_path = NULL, *save_test_dir = NULL;
    int autoloot = 0;
    const char *people_levels = NULL, *people_file = NULL;
    const char *menus = NULL; /* --menus SCRIPT: pictures of the menus (ui_shots.cpp), then quit */
    int new_game = 0; /* T-NEWGAME: --new-game = MQ101 intro from stage 0 (player input: none) */
    f32 race_accept_s = 5.f; /* --race-accept S: accept the placeholder race menu after S seconds */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--free")) free_cam = 1;
        else if (!strcmp(argv[i], "--fast")) realtime = 0;
        else if (!strcmp(argv[i], "--fly")) { fly = 1; free_cam = 1; }
        else if (!strcmp(argv[i], "--x") && i + 1 < argc) { x = (f32)atof(argv[++i]); have_xy = 1; }
        else if (!strcmp(argv[i], "--y") && i + 1 < argc) y = (f32)atof(argv[++i]);
        else if (!strcmp(argv[i], "--csv") && i + 1 < argc) csv = argv[++i];
        else if (!strcmp(argv[i], "--json") && i + 1 < argc) json = argv[++i];
        else if (!strcmp(argv[i], "--z") && i + 1 < argc) z = (f32)atof(argv[++i]);
        else if (!strcmp(argv[i], "--heading") && i + 1 < argc) { heading = (f32)atof(argv[++i]); have_heading = 1; }
        else if (!strcmp(argv[i], "--world") && i + 1 < argc) world = (u32)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--still")) still = 1;
        else if (!strcmp(argv[i], "--pose") && i + 7 < argc) { /* T-E6: gpu_matrix pose (eye x y z, yaw/pitch deg, hour, weather) */
            for (int k = 0; k < 7; k++) pose[k] = (f32)atof(argv[++i]);
            have_pose = 1; still = 1; free_cam = 1;
            x = pose[0]; y = pose[1]; z = pose[2]; have_xy = 1;
        }
        else if (!strcmp(argv[i], "--activate") && i + 1 < argc) { if (nact < 16) activate[nact++] = atoi(argv[++i]); else i++; }
        else if (!strcmp(argv[i], "--door-test") && i + 1 < argc) door = argv[++i];
        else if (!strcmp(argv[i], "--probe") && i + 5 < argc) {
            for (int k = 0; k < 5; k++) probe[k] = (f32)atof(argv[++i]);
            do_probe = probe[4] > 0;
        } else if (!strcmp(argv[i], "--probe-interior") && i + 1 < argc) probe_interior = (u32)strtoul(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) save_path = argv[++i];
        else if (!strcmp(argv[i], "--load") && i + 1 < argc) load_path = argv[++i];
        else if (!strcmp(argv[i], "--save-test") && i + 1 < argc) save_test_dir = argv[++i];
        else if (!strcmp(argv[i], "--menus") && i + 1 < argc) menus = argv[++i], still = 1;
        else if (!strcmp(argv[i], "--people") && i + 2 < argc) people_levels = argv[++i], people_file = argv[++i];
        else if (!strcmp(argv[i], "--autoloot")) { autoloot = 1; still = 1; }
        else if (!strcmp(argv[i], "--new-game")) { new_game = 1; still = 1; }
        else if (!strcmp(argv[i], "--race-accept") && i + 1 < argc) race_accept_s = (f32)atof(argv[++i]);
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc) osk_app_watch((u32)strtoul(argv[++i], NULL, 16), 4.f); /* log lines only: no pictures here */
        else if (!strcmp(argv[i], "--travel") && i + 6 < argc) {
            travel = 1;
            travel_world = (u32)strtoul(argv[++i], NULL, 0);
            travel_int = (u32)strtoul(argv[++i], NULL, 0);
            for (int k = 0; k < 3; k++) travel_pos[k] = (f32)atof(argv[++i]);
            travel_h = (f32)atof(argv[++i]);
        }
    }
    if (getenv("OSK_BOT")) still = 1; /* the test player walks by himself: no pushed stick */
    if (do_probe && !probe_interior && !have_xy) { /* spawn in the middle of the probed box */
        x = 0.5f * (probe[0] + probe[2]); y = 0.5f * (probe[1] + probe[3]); have_xy = 1;
    }
    f32 door_walk_heading = 0;
    if (door) {
        /* Spawn on the door's exterior XTEL marker (where the game puts you when leaving) facing the door. */
        if (!strcmp(door, "whiterun")) { /* Breezehome door 0x1A6F9 in WhiterunWorld (5,-2) */
            world = 0x1A26F; x = 21895.f; y = -7884.f; z = -3511.f; heading = -0.30f + 3.14159265f;
        } else { /* Riverwood: Sleeping Giant Inn door 0x13424 (5,-11) */
            x = 23260.f; y = -44476.f; z = -8.f; heading = -0.84f + 3.14159265f;
        }
        have_xy = 1; have_heading = 1; free_cam = 0; fly = 0;
        door_walk_heading = heading;
    }
    osk_platform_init();
    if (getenv("OSK_SIM_SCRIPT") && !app_script_open(getenv("OSK_SIM_SCRIPT"), script_other)) fprintf(stderr, "cannot read %s\n", getenv("OSK_SIM_SCRIPT"));
    { /* T-CPU60: job workers (actor animation batches), OSK_JOBS=<n> (default 2, 0 = all on the game thread) */
        u32 workers = getenv("OSK_JOBS") ? (u32)atoi(getenv("OSK_JOBS")) : 2u;
        if (workers && osk_jobs_init(workers) != OSK_OK) fprintf(stderr, "T-CPU60: job workers failed to start\n");
        printf("HOST: T-CPU60 job workers %u%s\n", (unsigned)osk_jobs_worker_count(), getenv("OSK_JOBS") ? " (OSK_JOBS)" : "");
    }
    OskGpuApi api = {0};
    api.mesh_alloc = m_alloc; api.mesh_alloc_cancel = m_cancel; api.mesh_create = m_mesh_create; api.mesh_destroy = m_destroy;
    api.texture_alloc = m_alloc_tex; api.texture_alloc_cancel = m_cancel; api.texture_create = m_tex_create; api.texture_destroy = m_destroy;
    api.terrain_alloc = m_alloc_terr; api.terrain_alloc_cancel = m_cancel; api.terrain_create = m_terr_create; api.terrain_destroy = m_destroy;
    api.mesh_set_textures = m_mesh_set; api.terrain_set_textures = m_terr_set;

    OskAppConfig cfg;
    osk_app_default_config(&cfg);
    cfg.gpu = &api;
    cfg.data_root = data;
    cfg.free_camera = free_cam;
    if (have_xy) { cfg.spawn[0] = x; cfg.spawn[1] = y; cfg.spawn[2] = z; }
    if (have_heading) cfg.spawn_heading = heading;
    if (world) cfg.world_form_id = world;
    /* T-VMEM: OSK_GPU_POOLS="cdram_mb main_mb [cdram2_mb]" places payloads in simulated Vita GPU pools; without
     * OSK_BUDGETS the budgets are derived from them like main_vita does */
    cfg.budget_spare_mb = 64;
    if (hgp_init() && !getenv("OSK_BUDGETS")) hgp_budgets(&cfg.budget_mesh_mb, &cfg.budget_texture_mb, &cfg.budget_terrain_mb);
    if (getenv("OSK_BUDGETS")) /* T-WORLD: residency budgets in MB "mesh tex terrain", e.g. the Vita's "31 52 5" */
        sscanf(getenv("OSK_BUDGETS"), "%u %u %u", &cfg.budget_mesh_mb, &cfg.budget_texture_mb, &cfg.budget_terrain_mb);
    if (getenv("OSK_LOD_SWITCH")) /* T-E6: LOD switch distances (cells), e.g. "5 8 32"; T-L1: optional 4th = LOD radius */
        sscanf(getenv("OSK_LOD_SWITCH"), "%f %f %f %f", &cfg.lod_switch_cells[0], &cfg.lod_switch_cells[1],
               &cfg.lod_switch_cells[2], &cfg.lod_radius_cells);
    /* T-O1 (opt-in): OSK_OCCLUSION=1 mounts occluders.osk and culls; the oracle (OSK_OCC_ORACLE) runs it in measure
     * mode (hidden refs still drawn and checked against a full-resolution depth reference) */
    if (getenv("OSK_OCCLUSION") && atoi(getenv("OSK_OCCLUSION")) != 0) cfg.occlusion_on = 1;
    if (getenv("OSK_OCC_ORACLE")) cfg.occlusion_on = 1, cfg.occlusion_measure = 1;
    if (getenv("OSK_MESH_LOD_PX")) cfg.occlusion_lod_px = (f32)atof(getenv("OSK_MESH_LOD_PX"));
    /* T-M3 quality profile: OSK_QUALITY="m1" | "m2" | "m3" [key=value ...] (app/quality.h); absent = m1 */
    static OskQuality q;
    osk_quality_parse(&q, getenv("OSK_QUALITY"));
    { /* Runtime A/B draw-distance multiplier: OSK_DRAWDIST or <data_root>/drawdist.txt ("1" = default, up to "10"). */
        f32 dd = 1.f;
        const char *de = getenv("OSK_DRAWDIST");
        if (de && *de) {
            osk_quality_parse_drawdist(de, &dd);
        } else {
            char dp[512];
            snprintf(dp, sizeof dp, "%sdrawdist.txt", data);
            FILE *df = fopen(dp, "r");
            if (df) {
                char dt[32] = {0};
                size_t dn = fread(dt, 1, sizeof dt - 1, df);
                dt[dn] = 0;
                fclose(df);
                osk_quality_parse_drawdist(dt, &dd);
            }
        }
        osk_quality_apply_drawdist(&q, dd);
    }
    osk_quality_log(&q, getenv("OSK_QUALITY") ? "OSK_QUALITY" : "default");
    osk_app_apply_quality(&cfg, &q); /* after OSK_LOD_SWITCH (the env var wins) */
    osk_route_set_quality(q.name, q.frame_budget_ms, q.frame_dt);
    mock_submit_set_quality(q.mesh_lod_px, q.gov_budget_ms, q.gov_base_ms, q.gov_max_px, q.gov_lod_max);
    g_frame_dt = q.frame_dt;
    if (gxs_init(&cfg, &q)) return 1; /* osk-sim-gxm: the real renderer, checked (engine/gfx/gxmcheck) */
    if (getenv("OSK_READ_AHEAD")) osk_app_read_ahead(cfg.data_root); /* as main_vita.c does */
    const OskResult started = osk_app_init(&cfg);
    osk_pak_ahead_end();
    if (started != OSK_OK) { fprintf(stderr, "init failed\n"); return save_test_dir ? 77 : 1; } /* 77 = ctest skip */
    osk_ui_map_load(data);
    side_player_init(data);
    if (people_levels) return people_census(people_levels, people_file);
    mock_submit_set_actor_lod(osk_app_actor_lod_px());
    gxs_start(data);

    g_save_buf = (u8 *)malloc(SAVE_CAP);
    if (save_test_dir) {
        char mk[600];
        snprintf(mk, sizeof mk, "%s", save_test_dir);
        osk_savefs_mkdir(mk);
        int rc = save_test(save_test_dir, realtime, frames < 600 ? frames : 120);
        osk_app_shutdown();
        free(g_save_buf);
        return rc;
    }
    if (load_path && load_file(load_path, realtime)) { osk_app_shutdown(); return 1; }
    if (do_probe) {
        int rc = probe_grid(probe, probe_interior);
        osk_app_shutdown();
        return rc;
    }
    if (door) {
        int rc = door_test(realtime, door_walk_heading);
        osk_prof_report();
        osk_app_shutdown();
        return rc;
    }
    if (have_pose) { /* same calls as engine/app/vita/gpu_matrix.c start_pose/pin_pose */
        f32 feet[3] = {pose[0], pose[1], -1e10f};
        osk_app_teleport(feet, pose[3] * 0.017453293f);
        if (pose[6] != 0.f) osk_app_force_weather((u32)pose[6]);
    }
    if (travel && osk_app_travel(travel_world, travel_int, travel_pos, travel_h) != OSK_OK)
        fprintf(stderr, "travel destination not found\n");
    if (autoloot) osk_app_items_autoloot(1);
    if (getenv("OSK_BODY_TRACE")) osk_body_trace(1);
    if (menus && ui_shots_init(menus, data) != 0) { fprintf(stderr, "cannot open %s\n", menus); return 1; }
    if (new_game) osk_app_new_game(1);
    f32 race_open_t = 0.f;
    int sim_rm_open = 0;

    if (getenv("OSK_HOLES")) return holes_run(getenv("OSK_HOLES"), reach_step);
    if (getenv("OSK_REACH")) return reach_run(getenv("OSK_REACH"), reach_step);
    const SoakHost soak = {soak_save, soak_load};
    soak_init(&soak);
    u64 t0 = osk_time_us();
    u32 max_draws = 0, sum_draws = 0;
    MockSubmitStats ms_last = {0};
    u64 anim_evals = 0, anim_ns = 0, anim_frames = 0;
    u32 anim_evals_max = 0, anim_ns_max = 0;
    double ms_sum[6] = {0}, rt_sum[3] = {0}; /* rt_*: whole-route averages (T-E6 mesh LOD) */
    u32 ms_frames = 0, rt_frames = 0;
    double ptc_sum[7] = {0}, ptc_px_max = 0; /* T-PARTICLES */
    u32 ptc_frames = 0, ptc_us_max = 0, ptc_live_max = 0;
    const OskAppFrame *F = NULL;
    /* T-O1: OSK_OCC_ORACLE=N runs the full-resolution occlusion oracle every N frames (second half / route frames) */
    const char *occ_env = getenv("OSK_OCC_ORACLE");
    int occ_every = occ_env ? atoi(occ_env) : 0;
    OccOracleResult occ_acc;
    memset(&occ_acc, 0, sizeof occ_acc);
    OskRouteState route = OSK_ROUTE_OFF;
    /* T-WORLD summary: peaks over the run */
    u32 pk_res[3] = {0, 0, 0}, pk_cell_heap = 0, pk_incomplete_ms = 0, pk_lod_active = 0, first_complete_ms = 0, stall_frames = 0;
    for (int f = 0; f < frames || route == OSK_ROUTE_RUNNING; f++) {
        { /* main-quest run: OSK_MQ_SAVES=DIR keeps a save at the start of every main quest (DIR/MQ105.sav), to go back to */
            static char mq_was[32];
            const char *dir = osk_app_mq_state() == 1 ? getenv("OSK_MQ_SAVES") : NULL;
            if (dir && strcmp(osk_app_mq_quest(), mq_was) && strcmp(osk_app_mq_quest(), "-")) {
                char path[512];
                snprintf(mq_was, sizeof mq_was, "%s", osk_app_mq_quest());
                snprintf(path, sizeof path, "%s/%s.sav", dir, mq_was);
                FILE *had = osk_side_brain ? fopen(path, "rb") : NULL; /* (a side quest he comes back to: its beginning stays) */
                if (had) fclose(had);
                const u32 n = had ? 0 : save_now();
                if (!had) printf("HOST: mq save %s: %s\n", path, n && osk_save_write_file(path, g_save_buf, n) == OSK_OK ? "ok" : "FAILED");
            }
            static int ended; /* (and one at the end of a line of side quests: what is open to its members starts from there) */
            const char *end = osk_side_brain && !ended && osk_app_mq_state() == 2 ? getenv("OSK_MQ_SAVES") : NULL;
            if (end) {
                char path[512];
                ended = 1;
                snprintf(path, sizeof path, "%s/end.sav", end);
                const u32 n = save_now();
                printf("HOST: mq save %s: %s\n", path, n && osk_save_write_file(path, g_save_buf, n) == OSK_OK ? "ok" : "FAILED");
            }
            static int at_done; /* OSK_MQ_SAVE_AT=MQ206:10: one more save once that stage is reached (DIR/MQ206_10.sav) */
            const char *at = dir ? getenv("OSK_MQ_SAVE_AT") : NULL;
            for (int k = 0; at && k < at_done; k++) at = strchr(at, ',') ? strchr(at, ',') + 1 : NULL; /* (several, in the order they come) */
            const char *colon = at ? strchr(at, ':') : NULL;
            if (colon && osk_app_mq_stage_of(at, (u32)(colon - at)) >= atoi(colon + 1)) {
                char path[512];
                at_done++;
                snprintf(path, sizeof path, "%s/%.*s_%d.sav", dir, (int)(colon - at), at, atoi(colon + 1));
                const u32 n = save_now();
                printf("HOST: mq save %s: %s\n", path, n && osk_save_write_file(path, g_save_buf, n) == OSK_OK ? "ok" : "FAILED");
            }
            static int every, since, nth; /* OSK_MQ_SAVE_EVERY=1350: and one every so many frames, where a player could (DIR/mid/MQ206_003.sav) */
            if (!every) every = getenv("OSK_MQ_SAVE_EVERY") ? atoi(getenv("OSK_MQ_SAVE_EVERY")) : -1;
            if (dir && every > 0 && ++since >= every && osk_app_save_settled() && osk_app_saves_allowed() && !osk_dialogue_active() && F && F->transition == OSK_APP_TRANSITION_NONE) {
                char path[512];
                since = 0;
                snprintf(path, sizeof path, "%s/mid/%s_%03d.sav", dir, osk_app_mq_quest(), ++nth);
                const u32 n = save_now();
                printf("HOST: mq save %s: %s\n", path, n && osk_save_write_file(path, g_save_buf, n) == OSK_OK ? "ok" : "FAILED");
            }
            static u32 nearly;
            if (dir && osk_app_mq_nearly_stuck() != nearly) { /* 30 s before a STUCK: DIR/stuck_<n>_<quest>.sav */
                char path[512];
                nearly = osk_app_mq_nearly_stuck();
                snprintf(path, sizeof path, "%s/stuck_%u_%s.sav", dir, (unsigned)nearly, osk_app_mq_quest());
                const u32 n = save_now();
                printf("HOST: mq save %s: %s\n", path, n && osk_save_write_file(path, g_save_buf, n) == OSK_OK ? "ok" : "FAILED");
            }
        }
        if (osk_side_brain && osk_app_mq_state() == 2) break; /* a side quest's run is over */
        OskInput in = {0};
        in.ly = still ? 0.f : 1.0f;         /* push forward */
        for (int k = 0; k < nact; k++)
            if (activate[k] == f) in.pressed |= OSK_BTN_CROSS;
        if (!fly) in.buttons = (f / 300) % 2 ? 0 : 0; /* walk/run alternate (reserved) */
        in.rx = (!still && (f % 600) < 60) ? 0.6f : 0.f; /* periodic turn */
        if (fly) in.ly = 1.0f;
        f32 dt = g_frame_dt; /* T-M3: profile frame time (m1: 1/30) */
        if ((route = osk_route_tick(F, &in, &dt)) == OSK_ROUTE_FINISHED) break;
        u64 fs = osk_time_us();
        osk_prof_frame_begin();
        if (have_pose) {
            f32 eye[3] = {pose[0], pose[1], pose[2]};
            osk_app_set_camera(eye, pose[3] * 0.017453293f, pose[4] * 0.017453293f);
            osk_app_set_time(pose[5]);
        }
        if (osk_app_race_menu()->open) { /* T-NEWGAME: the simulated player accepts the placeholder race menu */
            if ((race_open_t += dt) >= race_accept_s) { in.pressed |= OSK_BTN_CROSS; race_open_t = 0.f; }
        }
        { /* T-CHARGEN race menu requests (New Game / Game.ShowRaceMenu): osk-sim has no menu UI, closed after --race-accept */
            int ng = 0;
            if (osk_app_take_race_menu_request(&ng)) { sim_rm_open = 1; race_open_t = 0.f; printf("race menu requested (%s)\n", ng ? "new game" : "settings"); }
            if (sim_rm_open && (race_open_t += dt) >= race_accept_s) { osk_app_race_menu_closed(); sim_rm_open = 0; race_open_t = 0.f; }
        }
        if (f == 120 && getenv("OSK_QUEST_SET")) { /* debug: "<quest form hex>:<stage>[,...]" set at frame 120 */
            const char *qp = getenv("OSK_QUEST_SET");
            while (qp && *qp) {
                char *end;
                u32 q = (u32)strtoul(qp, &end, 16);
                u32 st = *end == ':' ? (u32)strtoul(end + 1, &end, 10) : 0;
                OskQuestSys *qs = osk_quest_app_sys();
                if (qs) {
                    if (!osk_quest_is_running(qs, q)) osk_quest_start(qs, q);
                    printf("quest set %08x stage %u: %d\n", (unsigned)q, (unsigned)st, osk_quest_set_stage(qs, q, st));
                }
                qp = *end == ',' ? end + 1 : NULL;
            }
        }
        app_script_input(&in);
        const u64 frame_t = osk_time_us();
        static int ffwd = -1; /* OSK_FFWD=N: N - 1 frames nobody sees before each, as the Vita's ffwd.txt does */
        if (ffwd < 0) ffwd = getenv("OSK_FFWD") ? atoi(getenv("OSK_FFWD")) : 1;
        for (int k = 1; k < ffwd && F && F->transition == OSK_APP_TRANSITION_NONE && !osk_app_is_paused(); k++) {
            OskInput again = in;
            again.pressed = 0;
            osk_app_undrawn(1);
            F = osk_app_frame(&again, dt);
            osk_app_undrawn(0);
        }
        F = osk_app_frame(&in, dt);
        if (ffwd > 1 && f % 60 == 59) printf("ffwd: picture %d, %u refs fading\n", f, (unsigned)osk_world_stats()->refs_fading);
        map_tick(F);
        soak_frame(F, dt, (u32)(osk_time_us() - frame_t));
        pace_frame((u32)f, dt);
        facts_frame(dt);
        if (F && F->transition == OSK_APP_TRANSITION_LOADING && app_script_state() == 1) usleep(1000); /* with --fast a load was a minute of the script */
        if (app_script_frame(F, dt)) break;
        hgp_frame(); /* T-VMEM */
        osk_prof_frame_end();
        if (realtime) { /* pace to the profile's frame rate (m1: 30 Hz) so the IO thread gets realistic wall time */
            u64 el = osk_time_us() - fs, frame_us = (u64)(g_frame_dt * 1e6f + 0.5f);
            if (el < frame_us) osk_thread_sleep_us((u32)(frame_us - el));
        }
        if (getenv("OSK_ACTOR_KILL")) { /* T-CHARS4: OSK_ACTOR_KILL=<hex ref>:<frame> kills a loaded actor (dragon air death) */
            const char *e = getenv("OSK_ACTOR_KILL"), *c = strchr(e, ':');
            if (c && f == (u32)atoi(c + 1)) {
                u32 ref = (u32)strtoul(e, NULL, 16);
                printf("HOST: OSK_ACTOR_KILL %08x at frame %u: %d\n", ref, f, osk_actors_command(ref, OSK_ACTOR_CMD_DIE));
            }
        }
        if (getenv("OSK_ACTOR_DUMP") && f == (u32)atoi(getenv("OSK_ACTOR_DUMP"))) { /* loaded actors at frame N */
            OskActorState as[64];
            u32 na = osk_actors_list(as, 64);
            for (u32 k = 0; k < na; k++)
                printf("actor %08x npc %08x pos %.0f %.0f %.0f heading %.0f deg world %08x cell %08x\n", as[k].ref_id,
                       as[k].npc_id, (double)as[k].pos[0], (double)as[k].pos[1], (double)as[k].pos[2],
                       (double)(as[k].heading * 57.29578f), as[k].world, as[k].cell);
            for (u32 k = 0; k < 256; k++) { /* T-CHARS3: sun visibility + head tracking of the loaded actors */
                OskActorInfo ai;
                if (!osk_actors_debug_info(k, &ai)) continue;
                printf("actor %08x sun_vis %.2f hits %u look yaw %.2f pitch %.2f w %.2f target %08x\n", ai.ref_id,
                       (double)ai.sun_vis, ai.sun_hits, (double)ai.look_yaw, (double)ai.look_pitch, (double)ai.look_w,
                       ai.look_target);
                printf("actor %08x set %s bones %u meshes %u/%u failed %u unmapped %u mode %u combat %u dead %u speed %.0f "
                       "hover %.0f dragon %u\n", ai.ref_id, ai.skeleton ? ai.skeleton + (strncmp(ai.skeleton, "meshes/actors/", 14) ? 0 : 14) : "?",
                       ai.bone_count, ai.meshes_ready, ai.mesh_count, ai.meshes_failed, ai.skin_unmapped, ai.mode, ai.combat,
                       ai.dead, (double)ai.speed, (double)ai.hover, ai.dragon_state); /* T-CHARS4 */
            }
            const OskActorStats *ast = osk_actors_stats();
            printf("actors: head tracking %u, sun rays %u (total), sun-shaded actors %u\n", ast->head_tracking, ast->sun_rays,
                   ast->sun_shaded);
        }
        if (getenv("OSK_GROUND_AUDIT")) { /* actor feet vs walkable surface (OskActorStats ground_*) */
            static u32 gc, gs, gf;
            static f32 gsm, gfm;
            const OskActorStats *as = osk_actors_stats();
            if (as->ground_checked && (f % 30) == 0) {
                gc += as->ground_checked, gs += as->ground_sunk, gf += as->ground_floating;
                if (as->ground_sunk_max > gsm) gsm = as->ground_sunk_max;
                if (as->ground_float_max > gfm) gfm = as->ground_float_max;
            }
            if (f + 1 == frames)
                printf("ground audit: %u actor checks, sunk %u (max %.1f), floating %u (max %.1f)\n", gc, gs, (double)gsm, gf,
                       (double)gfm);
        }
        { /* OSK_SHOTS="F1 F2 ..." (frames): pictures of the game frame, OSK_SHOT_DIR/shot_<frame>.png (soft_draw.h) */
            static const char *shots;
            static int init;
            if (!init) init = 1, shots = getenv("OSK_SHOTS");
            for (const char *p = shots; p && *p;) {
                char *e;
                const long want = strtol(p, &e, 10);
                if (e == p) break;
                if (want == (long)f) {
                    char png[512];
                    const char *dir = getenv("OSK_SHOT_DIR");
                    snprintf(png, sizeof png, "%s/shot_%05d.png", dir ? dir : ".", f);
                    printf("shot: %s %s\n", png, ui_shots_world(&F->view, &F->draws, png) ? "FAILED" : "written");
                }
                p = e;
                while (*p == ' ' || *p == ',') p++;
            }
        }
        if (getenv("OSK_SIM_SCRIPT") && getenv("OSK_SHOT_DIR")) { /* a script's `shot` */
            const u32 n = app_script_shot();
            char png[512];
            snprintf(png, sizeof png, "%s/shot_%04u.png", getenv("OSK_SHOT_DIR"), (unsigned)n);
            if (n && getenv("OSK_SHOT_LOCAL")) local_map_shot(F, png); /* of the local map instead, this many units wide (0 = all of it) */
            else if (n && ui_shots_world(&F->view, &F->draws, png)) printf("shot: %s FAILED\n", png);
        }
        if (menus && (f > 900 || (f > 150 && F->fade <= 0.f))) { /* the game has settled */
            OskUiContext c;
            memset(&c, 0, sizeof c);
            memcpy(c.player_pos, F->player_pos, sizeof c.player_pos);
            c.world_form = F->interior ? 0x3C : F->location_form;
            memcpy(c.map_pos, F->map_pos, sizeof c.map_pos);
            c.map_heading = F->map_heading;
            c.map_world = F->map_world;
            c.map_shown = 1;
            c.local = osk_app_local_map();
            c.version = osk_app_version();
            c.hour = F->hour;
            c.day = F->day;
            c.quests = osk_quest_app_sys();
            c.skills = osk_app_player_skills();
            c.level_up = osk_app_level_up;
            c.take_perk = osk_app_take_perk;
            c.has_perk = osk_app_has_perk;
            c.train = osk_app_train;
            c.crafted = osk_app_crafted;
            c.picked = osk_app_lock_picked;
            c.pick_broke = osk_app_pick_broke;
            c.take_book = osk_app_take_book;
            c.magic = osk_app_ui_magic();
            osk_app_form_menus(&c);
            const OskAppCombatInfo *ci = osk_app_combat_info();
            memcpy(c.av, ci->av, sizeof c.av);
            memcpy(c.av_max, ci->av_max, sizeof c.av_max);
            osk_app_pause(1);
            if (!ui_shots_frame(&c, &F->view, dt)) break;
        }
        OskAppLootRequest lr;
        if (osk_app_take_loot_request(&lr)) sim_loot(&lr);
        if (autoloot && f == 600) { /* stands in for autocombat: kill the nearest live actor for the corpse step */
            OskActorState as[64];
            u32 na = osk_actors_list(as, 64), victim = 0;
            f32 best = 4000.f * 4000.f;
            for (u32 i = 0; i < na; i++) {
                f32 dx = as[i].pos[0] - F->player_pos[0], dy = as[i].pos[1] - F->player_pos[1];
                if (!as[i].dead && dx * dx + dy * dy < best) best = dx * dx + dy * dy, victim = as[i].ref_id;
            }
            if (victim) osk_actors_command(victim, OSK_ACTOR_CMD_DIE);
            printf("autoloot: killed %08x (%.0f units away) for the corpse step\n", (unsigned)victim, (double)sqrtf(best));
        }
        {
            const OskWorldStats *ws = osk_world_stats();
            for (int k = 0; k < 3 && ws->res; k++)
                if (ws->res->type[k].resident_bytes > pk_res[k]) pk_res[k] = ws->res->type[k].resident_bytes;
            if (ws->cell_heap_used > pk_cell_heap) pk_cell_heap = ws->cell_heap_used;
            if (ws->incomplete_ms > pk_incomplete_ms) pk_incomplete_ms = ws->incomplete_ms;
            if (ws->lod_active > pk_lod_active) pk_lod_active = ws->lod_active;
            if (ws->res && ws->res->budget_stalls) stall_frames++;
            if (!first_complete_ms && ws->complete_events) first_complete_ms = ws->last_complete_ms ? ws->last_complete_ms : 1;
        }
        if (F->draws.count > max_draws) max_draws = F->draws.count;
        sum_draws += F->draws.count;
        vcs_frame(&F->view);
        offview_frame(&F->view);
        mock_submit_set_view(&F->view);
        mock_submit_frame(&F->draws, &ms_last);
        gxs_frame(F, (u32)f);
        osk_route_set_host_submit(ms_last.draws, ms_last.triangles, &ms_last.gov); /* T-SPIKE route columns */
        osk_route_set_host_blocks(ms_last.blk_builds, ms_last.inst_draws, ms_last.inst_items); /* T-V3b / T-M2 */
        osk_route_set_host_gpu_kb(hgp_used_kb()); /* T-VMEM */
        osk_route_set_host_lod_ranges(ms_last.lod_range_draws, ms_last.lod_range_tris_skipped);
        osk_route_set_host_lod_cut(ms_last.lod_cut_draws, ms_last.lod_cut_tris); /* T-LODHOLE */
        {
            static int void_every = -1;
            if (void_every < 0) { const char *e = getenv("OSK_VOID"); void_every = e ? atoi(e) : 0; }
            if (void_every > 0 && F->view.interior && f % void_every == 0) occ_void_frame(&F->draws, &F->view, (u32)f);
        }
        if (occ_every > 0 && (route == OSK_ROUTE_RUNNING || f >= frames / 2 || getenv("OSK_SIM_SCRIPT")) && f % occ_every == 0) {
            const f32 *const *cw = NULL;
            const u32 *cm = NULL;
            u32 nc = osk_world_occ_debug(&cw, &cm);
            occ_oracle_frame(&F->draws, &F->view, cw, cm, nc, &occ_acc);
            const OskWorldStats *ws = osk_world_stats();
            if (getenv("OSK_OCC_VERBOSE"))
                printf("occ world f%u: boxes %u considered %u used, refs %u tested %u culled (%u draws), %u us\n", f,
                       ws->occ_boxes_considered, ws->occ_boxes_used, ws->occ_refs_tested, ws->occ_refs_culled,
                       ws->occ_draws_culled, ws->occ_us);
            if (getenv("OSK_OCC_VERBOSE"))
                printf("occ world reject: stale %u frustum %u slab %u keep %u lod %u contrib %u offscreen %u notdrawn %u\n",
                       ws->occ_reject[1], ws->occ_reject[2], ws->occ_reject[3], ws->occ_reject[4], ws->occ_reject[5],
                       ws->occ_reject[6], ws->occ_reject[7], ws->occ_reject[8]);
        }
        if (f >= frames / 2) { /* second half: streaming settled */
            ms_sum[0] += ms_last.draws; ms_sum[1] += ms_last.triangles; ms_sum[2] += ms_last.texture_binds;
            ms_sum[3] += ms_last.program_changes; ms_sum[4] += ms_last.material_binds; ms_sum[5] += osk_world_stats()->build_us;
            ms_frames++;
        }
        { /* T-FXANIM: animated material evaluations (HOST CPU, gfx/gfx_matanim.h) */
            anim_evals += ms_last.matanim_evals;
            anim_ns += ms_last.matanim_ns;
            if (ms_last.matanim_evals > anim_evals_max) anim_evals_max = ms_last.matanim_evals;
            if (ms_last.matanim_ns > anim_ns_max) anim_ns_max = ms_last.matanim_ns;
            anim_frames++;
        }
        { /* T-PARTICLES (HOST counts; fill is the module's projected-quad estimate) */
            const OskParticlesStats *ps = osk_particles_stats();
            if (ps->enabled) {
                ptc_sum[0] += ps->active; ptc_sum[1] += ps->visible; ptc_sum[2] += ps->live; ptc_sum[3] += ps->drawn;
                ptc_sum[4] += ps->draws; ptc_sum[5] += ps->est_px; ptc_sum[6] += ps->sim_us + ps->build_us;
                if (ps->est_px > ptc_px_max) ptc_px_max = ps->est_px;
                if (ps->sim_us + ps->build_us > ptc_us_max) ptc_us_max = ps->sim_us + ps->build_us;
                if (ps->live > ptc_live_max) ptc_live_max = ps->live;
                ptc_frames++;
            }
        }
        if (route == OSK_ROUTE_RUNNING) {
            rt_sum[0] += ms_last.draws; rt_sum[1] += ms_last.triangles; rt_sum[2] += ms_last.mesh_lod_tris_saved;
            rt_frames++;
        }
        if (f % 300 == 0 || f == frames - 1) {
            printf("--- frame %d ---\n%s\n", f, osk_app_hud_text());
            printf("mock submit: draws %u tris %u tex binds %u prog changes %u mat binds %u state changes %u | terrain draws %u "
                   "binds %u | lod draws %u tris %u | ref draws %u tris %u | mesh lod draws %u/%u saved %u tris\n",
                   ms_last.draws, ms_last.triangles,
                   ms_last.texture_binds, ms_last.program_changes, ms_last.material_binds, ms_last.state_changes,
                   ms_last.terrain_draws, ms_last.terrain_binds, ms_last.lod_draws, ms_last.lod_tris, ms_last.ref_draws,
                   ms_last.ref_tris, ms_last.mesh_lod_draws[0], ms_last.mesh_lod_draws[1], ms_last.mesh_lod_tris_saved);
            printf("governor: cull radius %.2f px, LOD x%.2f, culled %u draws / %u tris, shrinking %u, predicted %.1f -> "
                   "%.1f ms (model)\n", (double)ms_last.gov.cull_px, (double)ms_last.gov.lod_mult, ms_last.gov.culled_draws,
                   ms_last.gov.culled_tris, ms_last.gov.scaled_draws, (double)ms_last.gov.pred_ms,
                   (double)ms_last.gov.kept_ms);
            const OskParticlesStats *ps = osk_particles_stats();
            if (ps->enabled && getenv("OSK_PTC_SLOTS") && f == frames - 1) osk_particles_log_slots();
            if (ps->enabled)
                printf("particles: candidates %u, emitters %u (visible %u), live %u, drawn %u, draws %u, est fill %.0f px, "
                       "dropped %u shrunk %u, meshes %u, sim %u us + build %u us%s\n", ps->candidates, ps->active, ps->visible, ps->live,
                       ps->drawn, ps->draws, (double)ps->est_px, ps->dropped_budget, ps->shrunk, ps->meshes, ps->sim_us, ps->build_us,
                       ps->par ? " (jobs)" : "");
            const OskWorldStats *ws = osk_world_stats();
            printf("world batches: tested %u visible %u (lod %u) draws %u, refs batched %u, fallbacks %u, bad tables %u, "
                   "res mesh %.1f MB\n", ws->batches_tested, ws->batches_visible, ws->batch_lod, ws->batch_draws,
                   ws->refs_batched, ws->batch_fallbacks, ws->batch_failures,
                   ws->res ? ws->res->type[OSK_RES_MESH].resident_bytes / 1048576.0 : 0.0);
        }
    }
    if (ms_frames)
        printf("HOST mock submit avg (last %u frames): draws %.0f tris %.0f tex binds %.0f prog changes %.0f mat binds %.0f "
               "world build %.0f us\n", ms_frames, ms_sum[0] / ms_frames, ms_sum[1] / ms_frames, ms_sum[2] / ms_frames,
               ms_sum[3] / ms_frames, ms_sum[4] / ms_frames, ms_sum[5] / ms_frames);
    if (ptc_frames)
        printf("T-PARTICLES HOST avg (%u frames): emitters %.1f visible %.1f live %.0f (max %u) drawn %.0f draws %.1f est fill "
               "%.0f px (max %.0f) CPU %.0f us (max %u)\n", ptc_frames, ptc_sum[0] / ptc_frames, ptc_sum[1] / ptc_frames,
               ptc_sum[2] / ptc_frames, ptc_live_max, ptc_sum[3] / ptc_frames, ptc_sum[4] / ptc_frames, ptc_sum[5] / ptc_frames,
               ptc_px_max, ptc_sum[6] / ptc_frames, ptc_us_max);
    if (rt_frames)
        printf("HOST mock submit route avg (%u frames): draws %.0f tris %.0f mesh lod saved %.0f tris\n", rt_frames,
               rt_sum[0] / rt_frames, rt_sum[1] / rt_frames, rt_sum[2] / rt_frames);
    if (anim_frames)
        printf("T-FXANIM HOST material animation: %llu frames, evals avg %.1f max %u per frame, eval CPU avg %.2f us max %.2f us "
               "per frame (%.0f ns per eval)\n", (unsigned long long)anim_frames, (double)anim_evals / anim_frames,
               anim_evals_max, (double)anim_ns / anim_frames / 1000.0, anim_ns_max / 1000.0,
               anim_evals ? (double)anim_ns / anim_evals : 0.0);
    if (occ_acc.frames) occ_oracle_print("run", &occ_acc);
    double secs = (double)(osk_time_us() - t0) / 1e6;
    frames = (int)osk_prof_total_frames();
    printf("\nHOST: %d frames in %.2f s (%.3f ms/frame CPU incl. IO pump), draws avg %.0f max %u\n", frames, secs,
           secs * 1000.0 / frames, (double)sum_draws / frames, max_draws);
    printf("mock GPU: creates mesh %u tex %u terrain %u, payload bytes live %.1f MB peak %.1f MB, bad magic %u\n",
           g_creates[0], g_creates[1], g_creates[2], g_bytes / 1048576.0, g_peak / 1048576.0, g_bad_magic);
    if (osk_app_actor_lod_px() > 0.f) /* T-ACTORLOD */
        printf("T-ACTORLOD (HOST, %.1f px): %u skinned mesh loads with levels (+%.2f MB over the run), %u entries rejected\n",
               (double)osk_app_actor_lod_px(), osk_res_stats()->actor_lod_meshes, osk_res_stats()->actor_lod_bytes / 1048576.0,
               osk_res_stats()->actor_lod_rejected);
    hgp_report();
    soak_report();
    { /* T-GLITCH3: sun enclosure (last frame) */
        const OskDrawList *dl = F ? &F->draws : NULL;
        u32 shaded = 0;
        for (u32 i = 0; dl && i < dl->count; i++) shaded += dl->items[i].sun_shade != 0;
        printf("shade: refs %u, draws with sun_shade %u of %u\n", osk_world_stats()->refs_shaded, shaded,
               dl ? dl->count : 0);
    }
    {
        const OskWorldStats *ws = osk_world_stats();
        u64 toc = 0;
        u32 entries = 0;
        for (u32 i = 0;; i++) { /* pak TOCs resident in CPU memory */
            OskPak *pk = osk_pak_mounted(i);
            if (!pk) break;
            entries += osk_pak_entry_count(pk);
            toc += (u64)osk_pak_entry_count(pk) * sizeof(OskPakEntry);
        }
        printf("T-WORLD summary: world %08x mode %d open %u us index %u KB derived %u KB | peak resident mesh %u KB tex %u KB "
               "terrain %u KB | cell heap peak %u KB stalls %u | lod active peak %u | res failures %u gpu alloc failures %u "
               "budget-stall frames %u borrows %u | first scene complete %u ms, longest incomplete streak %u ms, cell late events %u (max %u ms) | "
               "paks %u, TOC entries %u = %u KB\n",
               (unsigned)osk_world_current_form(), osk_world_mode(), ws->open_us, ws->index_bytes >> 10, ws->derived_bytes >> 10,
               pk_res[0] >> 10, pk_res[1] >> 10, pk_res[2] >> 10, pk_cell_heap >> 10, ws->cell_heap_stalls, pk_lod_active,
               ws->res ? ws->res->failures : 0, ws->res ? ws->res->gpu_alloc_failures : 0,
               stall_frames, ws->res ? ws->res->budget_borrows : 0, first_complete_ms, pk_incomplete_ms, ws->cell_late_events,
               ws->cell_late_us_max / 1000, osk_pak_mount_count(), entries, (unsigned)(toc >> 10));
    }
    if (autoloot) {
        const OskAppItemInfo *ii = osk_app_item_info();
        OskWitemsStats ws;
        osk_witems_stats(&ws);
        printf("HOST items: %u activations, last activation %u us, items_frame last %u us max %u us, pick %u us (%u index "
               "entries), %u taken, %u stacks carried, static storage %u KB\n", ii->activations, ii->last_activate_us,
               ii->frame_us, ii->max_frame_us, ii->pick_us, ws.indexed, ws.taken, (unsigned)osk_inv_player()->n,
               osk_inventory_static_bytes() >> 10);
        /* taken refs must be hidden by the world ref masks */
        const OskWorldCell *cells[64];
        u32 nc = osk_world_ready_cells(cells, 64), hidden = 0, visible = 0;
        for (u32 c = 0; c < nc; c++)
            for (u32 r = 0; r < cells[c]->ref_count; r++)
                if (osk_witems_is_taken(cells[c]->refs[r].form_id)) {
                    if (osk_world_ref_enabled(cells[c]->id, r)) visible++;
                    else hidden++;
                }
        printf("HOST items: taken refs in loaded cells: %u hidden, %u still visible%s\n", hidden, visible,
               visible ? " (FAIL)" : "");
    }
    vcs_write();
    osk_prof_report();
    if (csv) osk_prof_export_csv(csv);
    if (json) osk_prof_export_json(json);
    if (save_path) {
        osk_app_pause(1); /* a paused frame: the digest below is exactly the saved state */
        StateDigest d;
        digest(&d, step(&(OskInput){0}, 0));
        u32 n = save_now();
        OskResult wr = n ? osk_save_write_file(save_path, g_save_buf, n) : OSK_ERR_NOMEM;
        printf("save %s: %s (%u bytes)\n", save_path, wr == OSK_OK ? "ok" : "FAILED", n);
        print_digest("saved", &d);
    }
    osk_app_shutdown();
    free(g_save_buf);
    return gxs_finish();
}
