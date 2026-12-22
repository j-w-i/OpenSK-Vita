/* Integration layer, see app.h. Owner: lead. */
#include "app/people.h"
#include "app/app.h"
#include "core/fidelity.h"
#include "app/imod.h"
#include "app/arrows.h"
#include "app/fx_art.h"
#include "app/strike_sounds.h"
#include "app/mover_shadows.h"
#include "app/app_magic.h" /* M1 */
#include "app/app_physics.h"
#include "game/physics.h"
#include "app/quality.h"   /* T-M3 */
#include "world/light_slots.h"
#include "world/world_prop.h"
#include "world/world_prop_ambush.h"
#include "world/world_prop_col.h"

#include <osk/collision.h>
#include <osk/fpcam.h>
#include <osk/hash.h>
#include <osk/records_subrec.h>
#include <osk/records.h>
#include <osk/records_ai.h>
#include <osk/records_door.h>
#include <osk/records_ext.h>
#include <osk/records_quest.h>
#include <osk/world.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset/pak.h"
#include "asset/resource.h"
#include "asset/stream.h"
#include "core/frame.h"
#include "core/heap.h"
#include "core/log.h"
#include "core/math.h"
#include "core/mem.h"
#include "core/profile.h"
#include "actor/nav.h"
#include "actor/actor.h"
#include "actor/schedule.h"
#include "anim/anim.h"
#include "audio/audio.h"
#include "audio/soundscape.h"
#include "dialogue/dialogue.h"
#include "env/env.h"
#include "combat/combat.h"
#include "game/camera.h"
#include "game/collision.h"
#include "game/perks.h"
#include "game/perk_engine.h"
#include "game/combat_perks.h"
#include "game/play_perks.h"
#include "game/av_stack.h"
#include "game/blessings.h"
#include "game/crime.h"
#include "game/mount.h"
#include "chargen/chargen.h"
#include "game/player.h"
#include "game/player_body.h"
#include "game/player_combat.h"
#include "game/rec_lookup.h"
#include "hud/hud.h"
#include "inventory/inventory.h"
#include "game/favorites.h"
#include "game/settings.h"
#include "game/stats.h"
#include "game/stealth.h"
#include "grass/grass.h"
#include "fx/particles.h"
#include "fx/ptc_budget.h"
#ifdef __vita__
#include "gfx/gfx.h" /* OskGfxExtraStats.flip_late_us for the particle budget */
#endif
#include "magic/magic_fx.h"
#include "platform/file.h"
#include "platform/platform.h"
#include "platform/thread.h"
#include "quest/quest.h"
#include "save/save.h"
#include "ui/ui.h" /* T-QUEST6: book hook */
#include "ui/ui_data.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"
#include "ui/ui_console.h"
#ifdef __vita__
#include "gfx/gfx.h"
#endif
#include "app/app_chargen.h"
#include "app/app_skills.h"
#include "world/pieces.h"
#include "world/world.h"
#include "world/world_sunmap.h"
#include <osk/emittance.h>
#include <osk/effpal.h>
#include <osk/landhide.h>
#include <osk/snow.h>
#include <osk/sunshade.h>
#include <osk/particles.h>
#include <osk/sky.h>

/* Helpers added in owned modules (headers app_magic.h / ui.h are outside this agent's file ownership). */
extern void app_magic_set_frame_mods(int in_combat, f32 shout_cd_mult, f32 rest_pct, f32 ill_pct);
extern void app_magic_mark_soul_trap(u32 ref, f32 duration_s);
extern int app_magic_try_capture_soul(u32 ref, u32 npc_id);
extern void app_magic_set_soul_capture_fn(int (*fn)(u32 soul_level, int is_black, u32 *out_gem_form));
extern f32 app_magic_ward_absorb_dir(f32 dmg, const f32 travel_dir[3], int *broke, f32 *mp_restored);
extern void osk_ui_lock_set_penalty(f32 penalty_pct);
extern void osk_ui_set_blessing_mods(f32 barter_bonus_pct, f32 pp_penalty_pct, f32 carry_weight_bonus, int weightless_armor);
extern void osk_ui_set_trade_cb(void (*fn)(s32 gold_value, int is_buy));
extern void osk_ui_set_pickpocket_cb(void (*fn)(u32 target_ref, int success, u32 item_form, s32 count, s32 item_value));
extern void osk_ui_set_pickpocket(int active, u32 target_ref, int target_skill, int target_sleeping, int player_detected);

/* Collision terrain is streamed by the app for the 3x3 cells around the player (the renderer's
 * terrain lives in GPU memory). Hysteresis keeps cells up to COL_KEEP_RADIUS away (5x5 = 25 cells),
 * so COL_SLOTS and OskCollisionConfig.max_cells must cover that full keep window plus in-flight/stale
 * reads; otherwise crossing two orthogonal cell borders exhausts slots and leaves ahead cells
 * permanently unloaded (invisible walls at cell edges). Read buffers are pooled and held only while
 * an IO request is in flight. */
#define COL_RADIUS 1
#define COL_KEEP_RADIUS (COL_RADIUS + 1)
#define COL_IO_BUFS 12
#define COL_SLOTS ((2 * COL_KEEP_RADIUS + 1) * (2 * COL_KEEP_RADIUS + 1) + COL_IO_BUFS)
#define COL_PAYLOAD_MAX (64 * 1024)

typedef struct ColSlot {
    s32 gx, gy;
    u8 state;  /* 0 free, 1 loading, 2 added, 3 missing, 4 loading but stale (location changed) */
    u8 bare;   /* state 3: the cell is there without land, and the collision knows (col_landless) */
    s8 io_buf; /* index into A.col_io_bufs while state == 1 || state == 4, else -1 */
    OskStreamId req;
} ColSlot;

#define SKY_TEX_SLOTS 24u /* a weather change draws the clouds of two weathers; + 4 star and 2 moon textures */
static struct {
    OskAppConfig cfg;
    OskGameSettings settings;
    OskPlayer player;
    OskCamera camera;
    OskCollisionWorld *col;
    void *col_mem;
    ColSlot col_slots[COL_SLOTS];
    u8 *col_io_bufs[COL_IO_BUFS];
    u8 col_io_used[COL_IO_BUFS];
    void *frame_mem;
    void *prof_mem;
    OskAppFrame frame;
    int snap_pending;
    f32 last_cam[3];
    int have_last_cam;
    char hud[1280];
    u32 frame_index;
    OskEnv env;
    f32 actor_lod_px; /* T-ACTORLOD (actor_lod.txt), 0 = off */
    OskEnvState env_state;
    void *env_payload;
    int env_ok;
    int audio_ok;
    u64 sky_key[2];
    OskResTexture sky_res[2];
    void *sky_payload;          /* T-SKY: OSKY cloud-layer geometry (sky.osk), NULL = planar fallback */
    u32 sky_payload_size;
    struct { u64 key; OskResTexture res; u32 last_frame; } sky_cache[SKY_TEX_SLOTS]; /* cloud, star and moon textures */
    void *stars_payload;        /* star dome geometry (stars.osk), NULL = no stars and moons */
    u32 stars_payload_size;
    void *skyfx_table;          /* C6: the weathers' sky models (skyfx.osk, osk/sky.h), NULL = none drawn */
    struct { u64 key; OskResMesh res; u32 last_frame; } skyfx_cache[OSK_SKY_STATIC_DRAWS + 1];
    OskQuality quality;         /* T-M3 profile in use (m1 unless cfg->quality) */
} A;

void osk_app_default_config(OskAppConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->data_root = "";
    cfg->world_form_id = 0x3C;
    cfg->occlusion_lod_px = -1.0f;
    /* Riverwood, by the bridge (B2: map marker grid (5,-11) at 21941,-44792). */
    cfg->spawn[0] = 21600.f;
    cfg->spawn[1] = -45600.f;
    cfg->spawn[2] = -1e10f;
    cfg->spawn_heading = 0.35f;
    cfg->detail_radius = 2;
    cfg->terrain_radius = 4;
    cfg->budget_mesh_mb = 48;
    cfg->budget_texture_mb = 64;
    cfg->budget_terrain_mb = 6;
    cfg->max_draws = 8192;
    cfg->start_hour = 12.f;
    cfg->timescale = 20.f;
    cfg->budget_collision_mb = 6;
}

void osk_app_apply_quality(OskAppConfig *cfg, const OskQuality *q) {
    if (!q) return;
    cfg->detail_radius = q->detail_radius;
    cfg->terrain_radius = q->terrain_radius;
    if (!(cfg->lod_switch_cells[0] > 0.f || cfg->lod_switch_cells[1] > 0.f || cfg->lod_switch_cells[2] > 0.f)) {
        for (int k = 0; k < 3; k++) cfg->lod_switch_cells[k] = q->lod_switch_cells[k];
        if (!(cfg->lod_radius_cells > 0.f)) cfg->lod_radius_cells = q->lod_radius_cells;
    }
    cfg->quality = q;
}

f32 osk_app_actor_lod_px(void) { return A.actor_lod_px; }
const OskQuality *osk_app_quality(void) {
    if (!A.quality.id) osk_quality_preset(&A.quality, OSK_QUALITY_M1);
    return &A.quality;
}

static void mount(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s%s", A.cfg.data_root, name);
    if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s", path);
    else OSK_LOGW("app: missing pak %s", path);
}

/* ------------------------------------------------------------------ collision terrain streaming */
static u64 terrain_key(s32 gx, s32 gy) {
    u32 tw = osk_world_terrain_world();
    return osk_synth_key(OSK_ASSET_TERRAIN, tw ? tw : A.cfg.world_form_id, (u32)gx, (u32)gy);
}

static s8 col_io_acquire(void) {
    for (int i = 0; i < COL_IO_BUFS; i++) {
        if (!A.col_io_used[i] && A.col_io_bufs[i]) {
            A.col_io_used[i] = 1;
            return (s8)i;
        }
    }
    return -1;
}

static void col_io_release(ColSlot *s) {
    if (s->io_buf >= 0 && s->io_buf < COL_IO_BUFS) A.col_io_used[s->io_buf] = 0;
    s->io_buf = -1;
}

static void col_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    ColSlot *s = (ColSlot *)user;
    (void)id;
    if (s->state == 4) {
        col_io_release(s);
        s->state = 0;
        return; /* location changed while reading: drop */
    }
    if (s->state != 1) {
        col_io_release(s);
        return;
    }
    if (r != OSK_OK) {
        col_io_release(s);
        s->state = (r == OSK_ERR_BUSY || r == OSK_ERR_NOMEM) ? 0 : 3;
        return;
    }
    const int ar = osk_collision_add_terrain(A.col, dst, size);
    col_io_release(s);
    if (ar == OSK_OK) {
        s->state = 2;
    } else if (ar == OSK_ERR_NOMEM) {
        OSK_LOGW("app: collision terrain cell table full for (%d,%d), retrying", (int)s->gx, (int)s->gy);
        s->state = 0;
    } else {
        s->state = 3;
    }
}

static void col_update(const f32 pos[3], int sync) {
    s32 pgx = (s32)floorf(pos[0] / OSK_CELL_SIZE), pgy = (s32)floorf(pos[1] / OSK_CELL_SIZE);
    /* evict slots outside the hysteresis keep window */
    for (u32 i = 0; i < COL_SLOTS; i++) {
        ColSlot *s = &A.col_slots[i];
        if (s->state != 2 && s->state != 3) continue;
        if (abs(s->gx - pgx) > COL_KEEP_RADIUS || abs(s->gy - pgy) > COL_KEEP_RADIUS) {
            if (s->state == 2 || s->bare) osk_collision_remove_cell(A.col, s->gx, s->gy);
            s->state = s->bare = 0;
        }
    }
    /* request cells in the active 3x3 ring: center first, then cardinal borders, then corners */
    for (s32 manhattan = 0; manhattan <= 2 * COL_RADIUS; manhattan++) {
        for (s32 dy = -COL_RADIUS; dy <= COL_RADIUS; dy++) {
            for (s32 dx = -COL_RADIUS; dx <= COL_RADIUS; dx++) {
                if (abs(dx) + abs(dy) != manhattan) continue;
                s32 gx = pgx + dx, gy = pgy + dy;
                int have = 0;
                ColSlot *free_slot = NULL;
                for (u32 i = 0; i < COL_SLOTS; i++) {
                    ColSlot *s = &A.col_slots[i];
                    if (s->state != 0 && s->state != 4 && s->gx == gx && s->gy == gy) { have = 1; break; }
                    if (s->state == 0 && !free_slot) free_slot = s;
                }
                if (have) continue;
                if (!free_slot) {
                    /* defensive fallback: reclaim the furthest hysteresis cell outside COL_RADIUS */
                    s32 best_d2 = -1;
                    for (u32 i = 0; i < COL_SLOTS; i++) {
                        ColSlot *s = &A.col_slots[i];
                        if (s->state != 2 && s->state != 3) continue;
                        if (abs(s->gx - pgx) <= COL_RADIUS && abs(s->gy - pgy) <= COL_RADIUS) continue;
                        s32 d2 = (s->gx - pgx) * (s->gx - pgx) + (s->gy - pgy) * (s->gy - pgy);
                        if (d2 > best_d2) { best_d2 = d2; free_slot = s; }
                    }
                    if (!free_slot) continue;
                    if (free_slot->state == 2 || free_slot->bare) osk_collision_remove_cell(A.col, free_slot->gx, free_slot->gy);
                    free_slot->state = free_slot->bare = 0;
                }
                u64 key = terrain_key(gx, gy);
                OskPak *pak = NULL;
                const OskPakEntry *e = osk_assets_find(key, &pak);
                if (!e || e->size > COL_PAYLOAD_MAX) {
                    free_slot->gx = gx;
                    free_slot->gy = gy;
                    free_slot->state = 3;
                    continue;
                }
                s8 io = col_io_acquire();
                if (io < 0) continue; /* all IO buffers in flight: retry next frame */
                free_slot->gx = gx;
                free_slot->gy = gy;
                free_slot->io_buf = io;
                free_slot->state = 1;
                if (sync) {
                    s64 n = osk_pak_read_sync(pak, e, 0, A.col_io_bufs[io], e->size);
                    col_done(free_slot, 0, n == (s64)e->size ? OSK_OK : OSK_ERR_IO, A.col_io_bufs[io], e->size);
                } else {
                    free_slot->req = osk_stream_request(key, A.col_io_bufs[io], e->size, 0x7fffff00u, col_done, free_slot);
                    if (!free_slot->req) {
                        col_io_release(free_slot);
                        free_slot->state = 0; /* pool full: retry next frame */
                    }
                }
            }
        }
    }
}

/* A cell with no LAND of its own (Karthspire's: the door from Sky Haven's path puts him on rock there): no terrain will
 * come, so the arrival does not wait for it (it waited out the 20 s timeout). */
static int col_cell_landless(const f32 pos[3]) {
    const s32 gx = (s32)floorf(pos[0] / OSK_CELL_SIZE), gy = (s32)floorf(pos[1] / OSK_CELL_SIZE);
    for (u32 i = 0; i < COL_SLOTS; i++)
        if (A.col_slots[i].state == 3 && A.col_slots[i].gx == gx && A.col_slots[i].gy == gy) return 1;
    return 0;
}

static void *s_landhide_buf;
static const OskLandHideEntry *s_landhide_entries;
static u32 s_landhide_count;

static void app_landhide_free(void) {
    free(s_landhide_buf);
    s_landhide_buf = NULL;
    s_landhide_entries = NULL;
    s_landhide_count = 0;
}

static void app_landhide_load(void) {
    app_landhide_free();
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_synth_key(OSK_ASSET_RAW, OSK_LANDHIDE_MAGIC, 0, 0), &pak);
    if (!e || e->size < sizeof(OskLandHideHeader)) return;
    void *buf = malloc(e->size);
    if (!buf) return;
    if (osk_pak_read_sync(pak, e, 0, buf, e->size) != (s64)e->size) { free(buf); return; }
    const OskLandHideHeader *h = (const OskLandHideHeader *)buf;
    if (h->magic != OSK_LANDHIDE_MAGIC || h->version != OSK_LANDHIDE_VERSION || h->entry_size != sizeof(OskLandHideEntry) ||
        sizeof(OskLandHideHeader) + (u64)h->count * sizeof(OskLandHideEntry) > e->size) {
        free(buf);
        return;
    }
    s_landhide_buf = buf;
    s_landhide_entries = (const OskLandHideEntry *)((const u8 *)buf + sizeof(OskLandHideHeader));
    s_landhide_count = h->count;
}

/* Returns non-zero if (x, y) lies inside a hidden landscape quadrant (walled city ground mesh or cave hole). */
static int app_landhide_quad_hidden(u32 world, f32 x, f32 y) {
    if (!s_landhide_entries || !s_landhide_count || !world) return 0;
    const s32 gx = (s32)floorf(x / OSK_CELL_SIZE);
    const s32 gy = (s32)floorf(y / OSK_CELL_SIZE);
    u32 lo = 0, hi = s_landhide_count;
    while (lo < hi) {
        const u32 mid = lo + ((hi - lo) >> 1);
        const OskLandHideEntry *e = &s_landhide_entries[mid];
        int cmp = (e->world_form_id < world) ? -1 : (e->world_form_id > world) ? 1 :
                  (e->grid_y < gy) ? -1 : (e->grid_y > gy) ? 1 :
                  (e->grid_x < gx) ? -1 : (e->grid_x > gx) ? 1 : 0;
        if (cmp < 0) lo = mid + 1;
        else if (cmp > 0) hi = mid;
        else {
            const f32 lx = x - (f32)gx * OSK_CELL_SIZE;
            const f32 ly = y - (f32)gy * OSK_CELL_SIZE;
            const u32 q = (ly >= 2048.f ? 2u : 0u) | (lx >= 2048.f ? 1u : 0u);
            return (e->quads & (1u << q)) != 0;
        }
    }
    return 0;
}

static int snap_to_ground(f32 pos[3]) {
    f32 z, n[3];
    if (!osk_collision_terrain_height(A.col, pos[0], pos[1], &z, n)) return 0;
    /* Check landhide / cave hole mask before snapping upward onto hidden landscape quadrants. */
    const u32 wform = osk_world_mode() == 1 ? osk_world_current_form() : 0u;
    if (wform && app_landhide_quad_hidden(wform, pos[0], pos[1])) {
        const f32 orig[3] = {pos[0], pos[1], pos[2] + 96.f};
        const f32 down[3] = {0.f, 0.f, -1.f};
        OskRayHit rh;
        if (osk_collision_raycast(A.col, orig, down, 512.f, &rh) && !rh.terrain) {
            pos[2] = rh.point[2] + 2.f;
            return 1;
        }
        if (z > pos[2]) return 0; /* never snap upward onto a hidden terrain quadrant / cave roof */
    }
    pos[2] = z + 2.f;
    return 1;
}

/* Location change: forget every collision terrain cell (in-flight reads are dropped on completion). */
static void col_reset_terrain(void) {
    for (u32 i = 0; i < COL_SLOTS; i++) {
        ColSlot *s = &A.col_slots[i];
        if (s->state == 2 || s->bare) osk_collision_remove_cell(A.col, s->gx, s->gy);
        s->bare = 0;
        if (s->state == 1) s->state = 4;
        else if (s->state != 4) s->state = 0;
    }
}

/* ------------------------------------------------------------------ static collision (R1)
 * Havok-converted OSKH payloads (collision.osk, osk/collision.h) for the references of loaded cells.
 * One payload per base mesh key, shared by every ref and cell using it (refcount), read once with the
 * stream IO thread into a fixed heap (budget_collision_mb), evicted LRU when unreferenced. A cell becomes
 * "collision-active" when it is within SCOL_RADIUS cells of the player (interiors: always); its instances
 * are added in one pass once every mesh it uses is resolved (ready or known to have no collision), with
 * the same 3x4 world matrix as rendering, group = world cell id, owner = (cell id << 16) | ref index. */
#ifndef SCOL_TABLE /* tests shrink it to reach a full table quickly */
#define SCOL_TABLE 4096u /* open addressing, power of two */
#endif
#define SCOL_CELLS 96
#define SCOL_RADIUS 1
#define SCOL_MAX_INFLIGHT 8
#define SCOL_PRIORITY 0x7fffff00u

enum { SC_EMPTY = 0, SC_IDLE, SC_WAIT, SC_LOADING, SC_READY, SC_NONE, SC_BAD };

typedef struct SColMesh {
    u64 key;   /* render mesh key */
    u8 *buf;
    u32 size;
    u32 lru;
    OskStreamId req;
    u16 refs;
    u8 state;
    u8 own; /* buf is a block of its own, not in SC.heap */
} SColMesh;

typedef struct SColCell {
    u32 id;    /* world cell id, 0 = free slot */
    const OskWorldCell *c;
    u8 *in;    /* a bit per ref: its collision is there */
    u32 sweep; /* the next ref to look at again (scol_sweep) */
    u8 active; /* meshes acquired */
    u8 added;  /* instances in the collision world */
    u32 instances;
    u32 next_ref; /* T-COLSLICE: refs before it are in */
    f32 born;     /* when the cell came in (s_play_t) */
} SColCell;
static int s_scol_came; /* a cell has come in (wprops_restore) */
static int s_prop_came, s_wake_came; /* ... (prop_rests, prop_wake_frame) */
static f32 s_play_t; /* seconds of play since the start: a cell that has just come in is told by it */

static struct {
    OskHeap *heap;
    void *heap_mem;
    size_t heap_bytes;
    SColMesh mesh[SCOL_TABLE];
    u32 used, waiting, inflight, clock;
    SColCell cell[SCOL_CELLS];
    u32 instances, add_failures, budget_stalls, bad_payloads, evictions, reclaimed, table_full;
    int dirty;
} SC;

/* A piece the heap has no hole for although nothing in it can go any more gets a block of its own. The payloads in use lie
 * where others were let go, all over the heap: Sky Haven Temple's hall is one piece of 0.48 MB, four times the next, and after
 * hours of play there was no such hole in 6 MB. The loading screen waited its 20 s and the player stood there without a floor
 * (MQ203 230). */
#define SCOL_OWN_MAX (4u << 20)
static u32 s_scol_own; /* bytes in blocks of their own */
static void scol_buf_free(u8 *buf, u32 size, int own) {
    if (own) s_scol_own -= size, free(buf);
    else osk_heap_free(SC.heap, buf);
}

static u32 scol_hash(u64 k) { return (u32)(k ^ (k >> 29) ^ (k >> 47)) & (SCOL_TABLE - 1); }

/* Removes the entry at slot i (backward-shift deletion: linear probing stays tombstone-free). Entries move, so only
 * with nothing in flight (scol_done holds its entry's address). */
static void scol_delete_at(u32 i) {
    u32 j = i;
    for (;;) {
        j = (j + 1) & (SCOL_TABLE - 1);
        const SColMesh *m = &SC.mesh[j];
        if (m->state == SC_EMPTY) break;
        const u32 h = scol_hash(m->key);
        if (i <= j ? (i < h && h <= j) : (i < h || h <= j)) continue; /* already between its home and here */
        SC.mesh[i] = *m;
        i = j;
    }
    memset(&SC.mesh[i], 0, sizeof SC.mesh[i]);
    SC.used--;
}

/* Entries were never removed: after ~3.5k distinct meshes (a long session: Whiterun, Dragonsreach arrived with 242
 * of its 831 instances) every new mesh got no collision and the player fell through floors. Drops the entries no
 * cell uses: first those without a payload (idle, known to have none, bad), then unreferenced payloads, LRU first. */
static u32 scol_reclaim(u32 target) {
    if (SC.inflight || SC.used <= target) return 0;
    u32 freed = 0;
    for (int pass = 0; pass < 2 && SC.used > target; pass++) {
        for (u32 i = 0; i < SCOL_TABLE && SC.used > target;) {
            SColMesh *m = &SC.mesh[i];
            const int drop = !m->refs && (m->state == SC_IDLE || m->state == SC_NONE || m->state == SC_BAD ||
                                          (pass == 1 && m->state == SC_READY));
            if (!drop) { i++; continue; }
            if (m->state == SC_READY) {
                scol_buf_free(m->buf, m->size, m->own);
                osk_mem_track(OSK_MEM_PHYSICS, -(ptrdiff_t)m->size);
                SC.evictions++;
            }
            scol_delete_at(i); /* slot i may now hold a shifted entry: look at it again */
            freed++;
        }
    }
    SC.reclaimed += freed;
    if (freed) OSK_LOGI("app: static collision table: %u unused meshes dropped, %u in use", freed, SC.used);
    return freed;
}

static SColMesh *scol_find(u64 key, int insert) {
    u32 h = scol_hash(key);
    for (u32 i = 0; i < SCOL_TABLE; i++, h = (h + 1) & (SCOL_TABLE - 1)) {
        SColMesh *m = &SC.mesh[h];
        if (m->state == SC_EMPTY) {
            if (!insert) return NULL;
            if (SC.used >= SCOL_TABLE * 7 / 8) {
                if (!scol_reclaim(SCOL_TABLE / 2)) {
                    if (!(SC.table_full++ & 255u))
                        OSK_LOGW("app: static collision table full (%u in use, %u loading): mesh %016llx has no collision",
                                 SC.used, SC.inflight, (unsigned long long)key);
                    return NULL;
                }
                return scol_find(key, 1); /* entries moved */
            }
            memset(m, 0, sizeof *m);
            m->key = key;
            m->state = SC_IDLE;
            SC.used++;
            return m;
        }
        if (m->key == key) return m;
    }
    return NULL;
}

/* Validates the part chain once (offsets, magic, counts) so queries never read out of bounds. */
static int scol_payload_ok(const u8 *p, u32 size) {
    u32 off = 0;
    for (u32 guard = 0; guard < 64; guard++) {
        if ((off & 3u) || (u64)off + sizeof(OskColShape) > size) return 0;
        const OskColShape *s = (const OskColShape *)(p + off);
        u32 rem = size - off;
        if (s->magic != OSK_COLSHAPE_MAGIC || !s->tri_count || !s->node_count) return 0;
        if ((u64)s->node_offset + (u64)s->node_count * sizeof(OskColNode) > rem ||
            (u64)s->vert_offset + (u64)s->vert_count * 12u > rem || (u64)s->index_offset + (u64)s->tri_count * 6u > rem ||
            (s->node_offset & 3u) || (s->vert_offset & 3u) || (s->index_offset & 1u))
            return 0;
        if (!s->ext_offset) return 1;
        if ((s->ext_offset & 3u) || (u64)s->ext_offset + sizeof(OskColShapeExt) > rem) return 0;
        const OskColShapeExt *x = (const OskColShapeExt *)(p + off + s->ext_offset);
        if (x->magic != OSK_COLEXT_MAGIC || !x->next_part_offset) return 1;
        off += x->next_part_offset;
    }
    return 0;
}

static void scol_done(void *user, OskStreamId id, OskResult r, void *dst, u32 size) {
    SColMesh *m = (SColMesh *)user;
    (void)id;
    (void)dst;
    SC.inflight--;
    m->req = 0;
    if (r != OSK_OK || !scol_payload_ok(m->buf, size)) {
        if (r == OSK_OK) {
            SC.bad_payloads++;
            OSK_LOGW("app: bad collision payload for mesh %016llx", (unsigned long long)m->key);
        }
        scol_buf_free(m->buf, m->size, m->own);
        osk_mem_track(OSK_MEM_PHYSICS, -(ptrdiff_t)m->size);
        m->buf = NULL;
        m->state = SC_BAD;
    } else {
        m->state = SC_READY;
    }
    SC.dirty = 1;
}

static void scol_acquire(u64 key) {
    SColMesh *m = scol_find(key, 1);
    if (!m) return; /* table full: this mesh simply has no collision (logged by stats) */
    m->refs++;
    if (m->state == SC_IDLE) { /* scol_pump looks the key up: a city cell has hundreds of meshes, all in one frame here */
        m->state = SC_WAIT;
        SC.waiting++;
    }
}

static void scol_release(u64 key) {
    SColMesh *m = scol_find(key, 0);
    if (!m || !m->refs) return;
    m->refs--;
    m->lru = ++SC.clock;
}

static int scol_evict_one(void) {
    SColMesh *best = NULL;
    for (u32 i = 0; i < SCOL_TABLE; i++) {
        SColMesh *m = &SC.mesh[i];
        if (m->state == SC_READY && !m->refs && (!best || m->lru < best->lru)) best = m;
    }
    if (!best) return 0;
    scol_buf_free(best->buf, best->size, best->own);
    osk_mem_track(OSK_MEM_PHYSICS, -(ptrdiff_t)best->size);
    best->buf = NULL;
    best->state = SC_IDLE;
    SC.evictions++;
    return 1;
}

static int scol_hurry(void); /* behind a loading screen: no slicing */
#define SCOL_PUMP_US 500u /* pak lookups and evictions, per frame in play */
static void scol_pump(void) {
    static u32 cursor;
    if (!SC.waiting) return;
    const u64 t_end = scol_hurry() ? 0 : osk_time_us() + SCOL_PUMP_US;
    for (u32 k = 0; k < SCOL_TABLE && SC.waiting && SC.inflight < SCOL_MAX_INFLIGHT; k++) {
        const u32 i = cursor;
        SColMesh *m = &SC.mesh[i];
        if (m->state == SC_WAIT && t_end && osk_time_us() >= t_end) return;
        cursor = (cursor + 1u) & (SCOL_TABLE - 1u);
        if (m->state != SC_WAIT) continue;
        if (!m->refs) { /* nobody wants it any more */
            m->state = SC_IDLE;
            SC.waiting--;
            continue;
        }
        OskPak *pak = NULL;
        const OskPakEntry *e = osk_assets_find(osk_collision_key(m->key), &pak);
        if (!e || e->type != OSK_ASSET_COLLISION || e->size < sizeof(OskColShape)) {
            m->state = SC_NONE;
            SC.waiting--;
            SC.dirty = 1; /* a cell may have waited for this one only */
            continue;
        }
        u8 *buf;
        while (!(buf = (u8 *)osk_heap_alloc(SC.heap, e->size, 16)) && scol_evict_one()) {
            if (t_end && osk_time_us() >= t_end) { /* go on evicting next frame */
                cursor = i;
                return;
            }
        }
        const int own = !buf && s_scol_own + e->size <= SCOL_OWN_MAX && (buf = (u8 *)malloc(e->size)) != NULL;
        if (own) {
            s_scol_own += e->size;
            OSK_LOGI("app: static collision: no room for %u bytes in one piece, a block of its own (%u KB in such)", (unsigned)e->size, (unsigned)(s_scol_own >> 10));
        }
        if (!buf) {
            SC.budget_stalls++;
            return; /* budget exhausted by referenced payloads: retry when something is released */
        }
        OskStreamId id = osk_stream_request_entry(pak, e, 0, buf, e->size, SCOL_PRIORITY, scol_done, m);
        if (!id) {
            scol_buf_free(buf, e->size, own);
            return; /* request pool full: retry next frame */
        }
        osk_mem_track(OSK_MEM_PHYSICS, (ptrdiff_t)e->size);
        m->buf = buf;
        m->size = e->size;
        m->own = (u8)own;
        m->req = id;
        m->state = SC_LOADING;
        SC.waiting--;
        SC.inflight++;
    }
}

static void swing_col_out(u32 cell);
static int s_bot, s_bot_press; /* the test player is on; presses CROSS */
static int s_bot_lost; /* the bot found no way over the navmesh to its target: mq_frame counts it */
static f32 s_bot_lost_t;
static u32 s_swing_walls; /* walls that can come down, about */
static int swing_open_at(u32 cell_id, u32 idx); /* doors, below: it stands open, or moves */
/* Invisible walls: CollisionMarker boxes (doors.osk 'DWAL': those a person runs into). A unit box, each ref's own size. */
#define SCOL_WALL_BASE 0x21u
static const OskCellPrim *scol_wall(const OskWorldCell *c, u32 i) {
    u32 layer;
    if (c->refs[i].base_form_id != SCOL_WALL_BASE || !ui_row("DWAL", c->refs[i].form_id, &layer, sizeof layer)) return NULL;
    for (u32 k = 0; k < c->prim_count; k++)
        if (c->prims[k].ref_index == i && c->prims[k].ref_form_id == c->refs[i].form_id) return &c->prims[k];
    return NULL;
}
static const OskColShape *scol_unit_box(void) {
    static u32 mem[512], scratch[16];
    static const OskColShape *box;
    if (!box) {
        static const f32 v[24] = {-1, -1, -1, 1, -1, -1, -1, 1, -1, 1, 1, -1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1};
        static const u16 t[36] = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
        if (osk_colshape_size(8, 12) <= sizeof mem && osk_colshape_scratch_size(12) <= sizeof scratch)
            box = osk_colshape_build(mem, sizeof mem, v, 8, t, 12, scratch, sizeof scratch);
    }
    return box;
}
static u32 scol_wall_add(const OskWorldCell *c, u32 i) {
    const OskCellPrim *p = scol_wall(c, i);
    const OskColShape *box = p ? scol_unit_box() : NULL;
    if (!box) return 0;
    f32 m[12];
    memcpy(m, c->refs[i].world, sizeof m);
    for (int a = 0; a < 3; a++) {
        const f32 h = p->extents[a] < 1.f ? 1.f : p->extents[a];
        m[a] *= h, m[4 + a] *= h, m[8 + a] *= h;
    }
    const u32 id = osk_collision_add_instance(A.col, box, m, c->id, (c->id << 16) | i);
    osk_collision_set_unseen(A.col, id);
    return id != 0;
}
/* Safeguard for pre-existing collision.osk packs built before the bhkConvexVerticesShape 3D hull fix: thin door leaves
 * (e.g. farmhouseanimdoor01/02 in Sleeping Giant Inn) had only edge triangles and zero face area across the panel. */
static u32 scol_door_hollow_box(const OskColShape *shape, const f32 world[12], u32 group, u32 owner) {
    const f32 d[3] = {shape->max[0] - shape->min[0], shape->max[1] - shape->min[1], shape->max[2] - shape->min[2]};
    int thin = d[1] < d[0] ? 1 : 0;
    if (d[2] < d[thin]) thin = 2;
    const int a1 = (thin + 1) % 3, a2 = (thin + 2) % 3;
    const f32 lo = d[a1] < d[a2] ? d[a1] : d[a2], hi = d[a1] > d[a2] ? d[a1] : d[a2];
    if (d[thin] >= 24.f || lo < 40.f || hi < 60.f) return 0;
    const f32 *v = (const f32 *)((const u8 *)shape + shape->vert_offset);
    const u16 *idx = (const u16 *)((const u8 *)shape + shape->index_offset);
    f32 area = 0.f;
    for (u32 t = 0; t < shape->tri_count; t++) {
        const f32 *p0 = v + (u32)idx[t * 3 + 0] * 3u, *p1 = v + (u32)idx[t * 3 + 1] * 3u, *p2 = v + (u32)idx[t * 3 + 2] * 3u;
        const f32 u0 = p1[a1] - p0[a1], u1 = p1[a2] - p0[a2], w0 = p2[a1] - p0[a1], w1 = p2[a2] - p0[a2];
        area += 0.5f * fabsf(u0 * w1 - u1 * w0);
    }
    if (area >= 0.1f * lo * hi) return 0;
    const OskColShape *box = scol_unit_box();
    if (!box) return 0;
    f32 c[3], h[3], m[12];
    for (int a = 0; a < 3; a++) {
        c[a] = 0.5f * (shape->min[a] + shape->max[a]);
        h[a] = 0.5f * d[a];
        if (h[a] < 2.f) h[a] = 2.f;
    }
    for (int r = 0; r < 3; r++) {
        m[r * 4 + 0] = world[r * 4 + 0] * h[0];
        m[r * 4 + 1] = world[r * 4 + 1] * h[1];
        m[r * 4 + 2] = world[r * 4 + 2] * h[2];
        m[r * 4 + 3] = world[r * 4 + 0] * c[0] + world[r * 4 + 1] * c[1] + world[r * 4 + 2] * c[2] + world[r * 4 + 3];
    }
    return osk_collision_add_instance(A.col, box, m, group, owner) != 0;
}
static int scol_ref_solid(const OskWorldCell *c, u32 i) {
    const OskCellRef *r = &c->refs[i];
    if (r->base_form_id == SCOL_WALL_BASE) return osk_world_ref_enabled(c->id, i) && scol_wall(c, i);
    return r->mesh_index < c->mesh_count && !(r->flags & OSK_REFF_MARKER) && c->mesh_keys[r->mesh_index] != 0 &&
           osk_world_ref_enabled(c->id, i) && !(((r->flags & OSK_REFF_DOOR) || s_swing_walls) && swing_open_at(c->id, i));
}
static int scol_ref_collides(const OskWorldCell *c, u32 i) { /* ... and where it was placed (else engine/world has put it in) */
    return !osk_world_prop_owns_collision(c->id, i) && scol_ref_solid(c, i);
}
/* The parts of a payload. */
static u32 scol_add(const SColMesh *sm, const f32 world[12], u32 group, u32 owner, int is_door) {
    u32 n = 0;
    const u8 *part = sm->buf;
    for (u32 guard = 0; guard < 64; guard++) {
        const OskColShape *shape = (const OskColShape *)part;
        if (osk_collision_add_instance(A.col, shape, world, group, owner)) n++;
        else SC.add_failures++;
        if (is_door && scol_door_hollow_box(shape, world, group, owner)) n++;
        const OskColShapeExt *x = shape->ext_offset ? (const OskColShapeExt *)(part + shape->ext_offset) : NULL;
        if (!x || x->magic != OSK_COLEXT_MAGIC || !x->next_part_offset) break;
        part += x->next_part_offset;
    }
    return n;
}
/* A ref that appeared, went (a script, its enable parent: Helgen before and after the dragon) or swung open since its
 * cell came in: its collision follows. */
static void scol_ref_set(SColCell *cc, u32 i, int want) {
    const OskCellRef *r = &cc->c->refs[i];
    const int have = cc->in[i >> 3] >> (i & 7u) & 1;
    if (want == have) return;
    const u32 owner = (cc->id << 16) | i;
    if (have) { /* (the counts follow it: SC.instances used to wrap below 0 after a city's doors swung) */
        u32 k = osk_collision_remove_owner(A.col, cc->id, owner);
        if (k > cc->instances) k = cc->instances;
        cc->instances -= k;
        SC.instances -= k < SC.instances ? k : SC.instances;
        cc->in[i >> 3] &= (u8)~(1u << (i & 7u));
        return;
    }
    const SColMesh *sm = r->base_form_id == SCOL_WALL_BASE ? NULL : scol_find(cc->c->mesh_keys[r->mesh_index], 0);
    if (r->base_form_id != SCOL_WALL_BASE && (!sm || sm->state != SC_READY)) return;
    const u32 n = sm ? scol_add(sm, r->world, cc->id, owner, (r->flags & OSK_REFF_DOOR) != 0) : scol_wall_add(cc->c, i);
    cc->instances += n;
    SC.instances += n;
    cc->in[i >> 3] |= (u8)(1u << (i & 7u));
}
static void scol_ref_sync(SColCell *cc, u32 i) { scol_ref_set(cc, i, scol_ref_collides(cc->c, i)); }
static SColCell *scol_cell_of(u32 id) { /* with its collision in, NULL = not yet */
    for (u32 k = 0; id && k < SCOL_CELLS; k++)
        if (SC.cell[k].id == id) return SC.cell[k].added && SC.cell[k].in ? &SC.cell[k] : NULL;
    return NULL;
}
/* All refs of the cells in play, a few a frame. */
static void scol_sweep(u32 refs) {
    static u32 cell;
    for (u32 k = 0; k < SCOL_CELLS && refs; k++) {
        SColCell *cc = &SC.cell[cell % SCOL_CELLS];
        if (!cc->id || !cc->added || !cc->in) { cell++; continue; }
        const u32 n = cc->c->ref_count < 0x10000u ? cc->c->ref_count : 0x10000u;
        for (; cc->sweep < n && refs; cc->sweep++, refs--) {
            const u32 f = cc->c->refs[cc->sweep].flags;
            if (f & (OSK_REFF_ENABLE_PARENT | OSK_REFF_PERSISTENT | OSK_REFF_DISABLED | OSK_REFF_DOOR)) scol_ref_sync(cc, cc->sweep);
        }
        if (cc->sweep < n) return;
        cc->sweep = 0;
        cell++;
    }
}

static void scol_cell_activate(SColCell *cc) {
    const OskWorldCell *c = cc->c;
    for (u32 m = 0; m < c->mesh_count; m++)
        if (c->mesh_keys[m]) scol_acquire(c->mesh_keys[m]);
    cc->active = 1;
    cc->added = 0;
    cc->next_ref = 0;
}

static void scol_cell_deactivate(SColCell *cc) {
    const OskWorldCell *c = cc->c;
    swing_col_out(cc->id);
    free(cc->in);
    cc->in = NULL;
    cc->sweep = 0;
    if (cc->added || cc->instances) {
        osk_collision_remove_group(A.col, cc->id);
        SC.instances -= cc->instances < SC.instances ? cc->instances : SC.instances;
    }
    for (u32 m = 0; m < c->mesh_count; m++)
        if (c->mesh_keys[m]) scol_release(c->mesh_keys[m]);
    cc->active = cc->added = 0;
    cc->instances = cc->next_ref = 0;
}

/* Adds the instances of the cell once all of its meshes are resolved, until the time t_end (0 = all of them; T-COLSLICE:
 * a city cell took 30 ms in one frame). Returns 1 when all are in. */
static int scol_cell_try_add(SColCell *cc, u64 t_end) {
    const OskWorldCell *c = cc->c;
    for (u32 m = 0; m < c->mesh_count; m++) {
        if (!c->mesh_keys[m]) continue;
        const SColMesh *sm = scol_find(c->mesh_keys[m], 0);
        if (sm && (sm->state == SC_WAIT || sm->state == SC_LOADING)) return 0;
    }
    if (!cc->in && !(cc->in = (u8 *)calloc(1, c->ref_count / 8u + 1u))) return 0;
    u32 n = 0, i = cc->next_ref;
    for (; i < c->ref_count && i < 0x10000u; i++) {
        if (t_end && (i & 7u) == 7u && osk_time_us() >= t_end) break;
        const OskCellRef *r = &c->refs[i];
        if (!scol_ref_collides(c, i)) continue;
        const SColMesh *sm = r->base_form_id == SCOL_WALL_BASE ? NULL : scol_find(c->mesh_keys[r->mesh_index], 0);
        if (r->base_form_id != SCOL_WALL_BASE && (!sm || sm->state != SC_READY)) continue;
        n += sm ? scol_add(sm, r->world, cc->id, (cc->id << 16) | i, (r->flags & OSK_REFF_DOOR) != 0) : scol_wall_add(c, i);
        cc->in[i >> 3] |= (u8)(1u << (i & 7u));
    }
    cc->instances += n;
    SC.instances += n;
    cc->next_ref = i;
    if (i < c->ref_count && i < 0x10000u) return 0;
    cc->added = 1;
    return 1;
}

static void scol_listener(void *user, int event, const OskWorldCell *c) {
    (void)user;
    if (event == OSK_WORLD_CELL_READY) {
        for (u32 i = 0; i < SCOL_CELLS; i++) {
            if (SC.cell[i].id) continue;
            memset(&SC.cell[i], 0, sizeof SC.cell[i]);
            SC.cell[i].id = c->id;
            SC.cell[i].c = c;
            SC.cell[i].born = s_play_t;
            s_scol_came = s_prop_came = s_wake_came = 1;
            SC.dirty = 1;
            return;
        }
        OSK_LOGW("app: static collision cell table full, cell %08x has no collision", (unsigned)c->form_id);
    } else if (event == OSK_WORLD_CELL_UNLOADING) {
        for (u32 i = 0; i < SCOL_CELLS; i++) {
            SColCell *cc = &SC.cell[i];
            if (cc->id != c->id) continue;
            if (cc->active) scol_cell_deactivate(cc);
            cc->id = 0;
            cc->c = NULL;
            s_prop_came = 1;
            return;
        }
    }
}

/* World cell listener (one per world): static collision + soundscape interior attach/detach. */
static void swing_cell_event(int event, const OskWorldCell *c);
/* Characters for the physics (the player, the NPCs near him that live and walk) and its step. Their velocities come
 * from where they were last frame. */
static int app_paused(void);
static void phys_frame(f32 dt) {
    static struct { u32 ref; f32 pos[3]; } last[32];
    static u32 nlast;
    const int paused = app_paused();
    if (!paused && A.camera.mode != OSK_CAMERA_FREE) {
        const OskGameSettings *gs = A.player.settings;
        app_phys_char(A.player.pos, gs ? gs->radius : 22.f, gs ? gs->height : 128.f, A.player.vel);
    }
    if (!paused && dt > 0.f && app_phys_near()) { /* (nothing loose about: no need to list them) */
        OskActorState as[64];
        const u32 na = osk_actors_list(as, 64);
        u32 nl = 0;
        static struct { u32 ref; f32 pos[3]; } now[32];
        for (u32 i = 0; i < na && nl < 32; i++) {
            if (!as[i].loaded || as[i].dead || !(as[i].cap_radius > 0.f)) continue;
            const f32 dx = as[i].pos[0] - A.player.pos[0], dy = as[i].pos[1] - A.player.pos[1];
            if (dx * dx + dy * dy > 2600.f * 2600.f) continue;
            now[nl].ref = as[i].ref_id;
            memcpy(now[nl].pos, as[i].pos, 12);
            f32 v[3] = {0, 0, 0};
            for (u32 k = 0; k < nlast; k++)
                if (last[k].ref == as[i].ref_id) {
                    for (int a = 0; a < 3; a++) v[a] = (as[i].pos[a] - last[k].pos[a]) / dt;
                    break;
                }
            if (v[0] * v[0] + v[1] * v[1] > 2000.f * 2000.f) v[0] = v[1] = v[2] = 0.f; /* a teleport */
            app_phys_char(as[i].pos, as[i].cap_radius, as[i].cap_height, v);
            nl++;
        }
        memcpy(last, now, sizeof(now[0]) * nl);
        nlast = nl;
    }
    if (!paused && dt > 0.f && app_phys_near()) { /* the dead falling limp knock what lies about (as in Skyrim) */
        OskActorRagBall rb[24];
        const u32 n = osk_actors_ragdoll_balls(rb, 24);
        for (u32 i = 0; i < n; i++) {
            const f32 feet[3] = {rb[i].c[0], rb[i].c[1], rb[i].c[2] - rb[i].r};
            app_phys_char(feet, rb[i].r * 0.6f, rb[i].r * 2.f, rb[i].v);
        }
    }
    { /* physblast.txt "PERIOD [RADIUS [SPEED]]" (captures, stress): every PERIOD s everything loose about the player is
       * thrown, as by a blast at his feet */
        static int read;
        static f32 period, radius = 900.f, speed = 600.f, t;
        if (!read) {
            read = 1;
            char path[512];
            snprintf(path, sizeof path, "%sphysblast.txt", A.cfg.data_root);
            FILE *f = fopen(path, "rb");
            if (f) {
                float a = 0, b = 900, c = 600;
                if (fscanf(f, "%f %f %f", &a, &b, &c) >= 1) period = a, radius = b, speed = c;
                fclose(f);
                OSK_LOGI("physics: physblast every %.1f s, radius %.0f, %.0f units/s", (double)period, (double)radius, (double)speed);
            }
        }
        if (period > 0.f && !paused && (t += dt) >= period) {
            t = 0.f;
            const u32 n = app_phys_blast(A.player.pos, radius, NULL, speed, speed * 0.5f);
            OSK_LOGI("physics: physblast threw %u things", (unsigned)n);
        }
    }
    app_phys_frame(A.col, paused ? 0.f : dt, A.player.pos);
    { /* every 10 s: what the physics did */
        static f32 t, worst, worst_step;
        static u32 most;
        AppPhysStats ps;
        app_phys_stats(&ps);
        if (ps.step_us > worst_step) {
            const OskPhysStats *pst = osk_phys_stats();
            if (ps.step_us > 200.f)
                OSK_LOGI("physics: slow step %.0f us: awake %u tris %u kept %u contacts %u gather %.0f find %.0f (held %u stale %u reused %u)",
                         (double)ps.step_us, ps.awake, pst->tris, pst->kept, pst->contacts, (double)pst->gather_us, (double)pst->find_us,
                         pst->held, pst->stale, pst->reused);
        }
        worst = fmaxf(worst, ps.us), worst_step = fmaxf(worst_step, ps.step_us);
        if (ps.awake > most) most = ps.awake;
        if ((t += dt) >= 10.f) {
            t = 0.f;
            const OskPhysStats *pst = osk_phys_stats();
            if (ps.candidates)
                OSK_LOGI("physics: last step %u tris %u contacts, gather %.0f us find %.0f us", pst->tris, pst->contacts, (double)pst->gather_us, (double)pst->find_us);
            if (ps.candidates)
                OSK_LOGI("physics: loose %u (near %u) | moved %u bodies %u awake %u (most %u) | frame %.0f us (worst %.0f, step %.0f)",
                         ps.candidates, ps.near, ps.moved, ps.bodies, ps.awake, most, (double)ps.us, (double)worst, (double)worst_step);
            worst = worst_step = 0.f, most = 0;
        }
    }
}

static void app_cell_listener(void *user, int event, const OskWorldCell *c) {
    scol_listener(user, event, c);
    swing_cell_event(event, c);
    osk_witems_cell_event(event == OSK_WORLD_CELL_READY, c); /* I1: pickable item / container index */
    app_phys_cell_event(event, c);                            /* loose things as rigid bodies */
    osk_particles_cell_event(event, c);                       /* T-PARTICLES: refs with particle systems */
    if (c->interior) {
        if (event == OSK_WORLD_CELL_READY) osk_soundscape_on_cell_attached(c->form_id);
        else if (event == OSK_WORLD_CELL_UNLOADING) osk_soundscape_on_cell_detached(c->form_id);
    }
}

#define SCOL_SLICE_US 1500u
static u32 app_ref_gen(void *user);
static void scol_update(const f32 pos[3]) {
    const u64 t0 = osk_time_us();
    if (SC.used > SCOL_TABLE / 2) scol_reclaim(SCOL_TABLE * 3 / 8); /* headroom for a city cell's meshes at once */
    int interior = osk_world_mode() == 2;
    s32 pgx = (s32)floorf(pos[0] / OSK_CELL_SIZE), pgy = (s32)floorf(pos[1] / OSK_CELL_SIZE);
    int changed = 0;
    for (u32 i = 0; i < SCOL_CELLS; i++) {
        SColCell *cc = &SC.cell[i];
        if (!cc->id) continue;
        s32 d = interior ? 0 : abs(cc->c->grid_x - pgx);
        if (!interior && abs(cc->c->grid_y - pgy) > d) d = abs(cc->c->grid_y - pgy);
        if (!cc->active && d <= SCOL_RADIUS) {
            scol_cell_activate(cc);
            changed = 1;
        } else if (cc->active && d > SCOL_RADIUS + 1) {
            scol_cell_deactivate(cc);
        }
    }
    const u64 t1 = osk_time_us();
    scol_pump();
    const u64 t2 = osk_time_us();
    if (SC.dirty || changed) {
        SC.dirty = 0;
        const u64 t_end = scol_hurry() ? 0 : osk_time_us() + SCOL_SLICE_US;
        for (u32 i = 0; i < SCOL_CELLS; i++) {
            if (!SC.cell[i].id || !SC.cell[i].active || SC.cell[i].added) continue;
            scol_cell_try_add(&SC.cell[i], t_end);
            if (t_end && osk_time_us() >= t_end) {
                SC.dirty = 1; /* the rest next frame */
                break;
            }
        }
    }
    static u32 s_last_col_gen;
    const u32 cur_gen = app_ref_gen(NULL);
    if (cur_gen && cur_gen != s_last_col_gen) {
        s_last_col_gen = cur_gen;
        /* Instant 0-frame collision sync whenever a quest enables/disables barriers (e.g. Helgen towercollision,
         * collisionbmarker/collisioncmarker/houseblockermarker) instead of waiting 2.6 s for scol_sweep(96)! */
        for (u32 ci = 0; ci < SCOL_CELLS; ci++) {
            SColCell *cc = &SC.cell[ci];
            if (!cc->id || !cc->added || !cc->in) continue;
            const u32 n = cc->c->ref_count < 0x10000u ? cc->c->ref_count : 0x10000u;
            for (u32 ri = 0; ri < n; ri++) {
                const u32 f = cc->c->refs[ri].flags;
                if (f & (OSK_REFF_ENABLE_PARENT | OSK_REFF_PERSISTENT | OSK_REFF_DISABLED | OSK_REFF_DOOR))
                    scol_ref_sync(cc, ri);
            }
        }
    } else {
        scol_sweep(96);
    }
    if (!scol_hurry() && osk_time_us() - t0 > 5000u)
        OSK_LOGW("app: static collision took %u us (cells in/out %u, payloads %u, instances %u)", (unsigned)(osk_time_us() - t0),
                 (unsigned)(t1 - t0), (unsigned)(t2 - t1), (unsigned)(osk_time_us() - t2));
}

static u32 scol_pending_cells(void) {
    u32 n = 0;
    for (u32 i = 0; i < SCOL_CELLS; i++) n += SC.cell[i].id && SC.cell[i].active && !SC.cell[i].added;
    return n;
}

static OskResult scol_init(u32 budget_mb) {
    memset(&SC, 0, sizeof SC);
    SC.heap_bytes = (size_t)(budget_mb ? budget_mb : 6) << 20;
#if !defined(__vita__)
    if (getenv("OSK_SCOL_KB")) SC.heap_bytes = (size_t)atoi(getenv("OSK_SCOL_KB")) << 10; /* tests: a heap that is too small */
#endif
    SC.heap_mem = malloc(SC.heap_bytes);
    SC.heap = SC.heap_mem ? osk_heap_create(SC.heap_mem, SC.heap_bytes) : NULL;
    if (!SC.heap) return OSK_ERR_NOMEM;
    osk_world_set_cell_listener(app_cell_listener, NULL);
    return OSK_OK;
}

static void scol_shutdown(void) {
    osk_world_set_cell_listener(NULL, NULL);
    for (u32 i = 0; i < SCOL_TABLE; i++)
        if (SC.mesh[i].own && SC.mesh[i].buf) scol_buf_free(SC.mesh[i].buf, SC.mesh[i].size, 1);
    memset(SC.mesh, 0, sizeof SC.mesh);
    free(SC.heap_mem); /* outstanding reads were drained by osk_world_close / stream shutdown */
    SC.heap_mem = NULL;
    SC.heap = NULL;
}

/* ------------------------------------------------------------------ doors & location changes (R1)
 * CROSS on a door with an OSKX OskDoorLink within fActivatePickLength: fade out, switch exterior/interior
 * (osk_world_open / osk_world_open_interior), place the player at the XTEL marker, then hold the player in
 * a loading state until the destination cell, its collision terrain and its static collision are in
 * place (bounded by DOOR_LOAD_TIMEOUT), and fade back in. No blocking reads except the world index
 * (osk_world_open) and draining in-flight cell reads at the switch, both inside the black screen. */
/* Skyrim LE EXE fade defaults (exe_defaults.json) */
#define NORMAL_DOOR_FADE_S    0.4f  /* fNormalDoorFadeSecs:General */
#define NORMAL_DOOR_FADE_WAIT 0.01f /* fNormalDoorFadeWait:General */
#define AUTO_DOOR_FADE_S      0.5f  /* fAutoDoorFadeSecs:General */
#define FAST_TRAVEL_FADE_S    0.5f  /* fFastTravelFadeSecs:General */
#define LOAD_GAME_FADE_S      1.0f  /* fLoadGameFadeSecs:General */
#define MIN_LOAD_FADE_IN_S    1.5f  /* fMinSecondsForLoadFadeIn:Interface */
#define DOOR_LOAD_TIMEOUT_S   20.f

typedef struct Travel {
    u32 world;          /* destination world (exterior) */
    u32 interior_cell;  /* destination interior, 0 = exterior */
    f32 pos[3];
    f32 heading;
} Travel;

static struct {
    int phase;
    f32 t;
    f32 fade_out_s, fade_wait_s, fade_in_s;
    Travel dest;
    u32 target_ref, target_dest;
    u32 swing; /* the target is SW.d[swing - 1] */
    const OskDoorLink *target;
    u32 cur_world;      /* current/last exterior world */
    int interior;
    u32 interior_cell;
    int env_interior;   /* env drives interior lighting (env.osk has the cell) */
    u64 load_start_us;
    u64 solid_us;       /* when the arrival became solid (collision); 0 = not yet */
    u32 visual_frames;  /* consecutive frames with the scene complete and the stream queue drained */
    u32 last_load_ms;
    u32 done;
    f32 fade;
    u8 save_on_arrival; /* a load door (OSK_AUTOSAVE_CELL) or fast travel (_TRAVEL): autosave once there (TESV.exe, bSaveOnTravel) */
} DR;
/* New game: the stage-0 MoveTo of MQ101 is the game's new-game load (loading screen, scripts wait as in menu mode);
 * 1 = the next player MoveTo loads, 2 = that load is running. */
static int s_ng_load;
static int s_route_active;
void osk_app_set_route_active(int on) { s_route_active = on ? 1 : 0; }
static int s_hide_fp_geometry; /* Game.ShowFirstPersonGeometry(false): no first-person arms */
static OskEnvImod s_imod; /* imagespace modifiers in effect this frame (imod.c) */
static void qg_hold_black(void);
static const char *qg_help_text(f32 *alpha);

/* U1 pause/save hooks (implemented in the pause / save / load section at the end of the file). */
static void save_after_switch(void);
static const OskInput *pause_filter(const OskInput *in, f32 *dt);
static const OskInput *quest_filter_input(const OskInput *in, OskInput *tmp, f32 *dt); /* T-QUEST (quest section) */
static int app_paused(void);
static void save_reset(void);

static int scol_hurry(void) { return DR.phase != OSK_APP_TRANSITION_NONE; }

const OskCollisionWorld *osk_app_collision(void) { return A.col; }
u32 osk_app_static_collision(u32 *table_used, u32 *pending, u32 *reclaimed, u32 *table_full) {
    if (table_used) *table_used = SC.used;
    if (pending) *pending = SC.waiting + SC.inflight;
    if (reclaimed) *reclaimed = SC.reclaimed;
    if (table_full) *table_full = SC.table_full;
    return SC.instances;
}

static void col_reset_terrain(void);

static u32 ref_lock(u32 ref);
/* ------------------------------------------------------------------ doors that swing (doors.osk, osk/records_door.h)
 * A DOOR ref that leads nowhere (no OskDoorLink) opens and shuts where it stands. Whether it is open is the quest
 * system's to say (osk_quest_door_open: saves, scripts and levers are in it too); here it is seen to move, its
 * collision goes while it does (the frame's stays) and people open the ones in their way. */
#define SWING_DOORS 192
#define SWING_ANIMS 16
typedef struct Swing {
    u32 cell, idx, form, base;
    f32 t;            /* 0 shut .. 1 open */
    u8 open, col, frame; /* open: where it is going; col: its own collision is out; frame: 0 no, 1 asked for, 2 in, 3 has none */
    u8 world;         /* a script's animation moves it (osk_world_prop_play): what is drawn and bumped into is engine/world's */
    u8 parts;         /* OSK_DOORF_REVERSED, raised: the parts' own collision: 0 no, 1 asked for, 2 in */
    f32 col_t;        /* its own collision goes past this (0: as it begins) */
    f32 age;          /* s since its cell came in: what a script's OnLoad sets is there at once */
    f32 leaf[4];      /* sphere of the first part as it stands */
} Swing;
static struct {
    Swing d[SWING_DOORS];
    u32 n, gen, clock;
    struct { u32 base, used; OskRecDoorAnim a; f32 key[OSK_DOOR_PARTS][OSK_DOOR_KEYS][7]; } anim[SWING_ANIMS];
    struct { u32 ref; f32 pos[3]; } was[64]; /* where people were a moment ago */
    u32 nwas;
} SW;
static int swing_anim(u32 base) { /* index in SW.anim, -1 = none */
    u32 old = 0;
    for (u32 i = 0; i < SWING_ANIMS; i++) {
        if (SW.anim[i].base == base) { SW.anim[i].used = ++SW.clock; return (int)i; }
        if (SW.anim[i].used < SW.anim[old].used) old = i;
    }
    OskRecDoorAnim a;
    if (!ui_row("DRAN", base, &a, sizeof a) || (!a.parts && !(a.flags & OSK_DOORF_PIECES)) || a.parts > OSK_DOOR_PARTS) return -1;
    SW.anim[old].base = 0;
    for (u32 p = 0; p < a.parts; p++) {
        const OskRecList l = {a.part[p].keys, OSK_DOOR_KEYS * 7};
        if (osk_rec_lookup_list(ui_tab("DRAN"), l, 1, (u32 *)SW.anim[old].key[p], OSK_DOOR_KEYS * 7) != OSK_DOOR_KEYS * 7) return -1;
    }
    SW.anim[old].a = a;
    SW.anim[old].base = base;
    SW.anim[old].used = ++SW.clock;
    return (int)old;
}
static Swing *swing_at(u32 cell, u32 idx) {
    for (u32 i = 0; i < SW.n; i++)
        if (SW.d[i].cell == cell && SW.d[i].idx == idx) return &SW.d[i];
    return NULL;
}
static int swing_gone(const Swing *s) { return s->world ? 0 : s->col_t > 0.f ? s->t > s->col_t : s->open || s->t > 0.f; }
static int swing_open_at(u32 cell, u32 idx) {
    const Swing *s = swing_at(cell, idx);
    return s && swing_gone(s);
}
static u64 swing_frame_key(const OskRecDoorAnim *a) { return (u64)a->frame[1] << 32 | a->frame[0]; }
static u64 swing_part_key(const OskRecDoorPart *p) { return (u64)p->mesh[1] << 32 | p->mesh[0]; }
static void swing_parts_release(Swing *s, const OskRecDoorAnim *a) {
    for (u32 p = 0; s->parts && p < a->parts; p++) scol_release(swing_part_key(&a->part[p]));
    s->parts = 0;
}
static void swing_give_back(Swing *s) {
    const int a = s->frame || s->parts ? swing_anim(s->base) : -1;
    if (a >= 0) swing_parts_release(s, &SW.anim[a].a);
    if (a >= 0 && s->frame) scol_release(swing_frame_key(&SW.anim[a].a));
    s->frame = 0;
}
/* The cell's collision goes (or the cell): so did the frame's. */
static void swing_col_out(u32 cell) {
    for (u32 i = 0; i < SW.n; i++) {
        if (SW.d[i].cell != cell) continue;
        swing_give_back(&SW.d[i]);
        SW.d[i].col = 0;
    }
}
/* 1 = a script has played one of the model's own animations on it: engine/world has it, until its state is cleared. */
static int swing_world_moves(u32 form) {
    OskWorldPropState st;
    return osk_world_prop_state(form, &st) && st.source == OSK_PROP_PLAY_TRACK;
}
static void swing_cell_event(int event, const OskWorldCell *c) {
    const OskQuestSys *qs = osk_quest_app_sys();
    if (event == OSK_WORLD_CELL_UNLOADING) {
        for (u32 i = 0; i < SW.n;)
            if (SW.d[i].cell == c->id) SW.d[i] = SW.d[--SW.n];
            else i++;
        return;
    }
    const OskRecLookup *dran = qs ? ui_tab("DRAN") : NULL;
    if (!dran || !dran->ok) return;
    const OskRecLookup *dpce = ui_tab("DPCE");
    for (u32 i = 0; i < c->ref_count && i < 0x10000u && SW.n < SWING_DOORS; i++) {
        const OskCellRef *r = &c->refs[i];
        OskRecDoorAnim a;
        const int door = (r->flags & OSK_REFF_DOOR) != 0; /* else a wall a dragon breaks through */
        if (!r->base_form_id || (door && osk_world_door_for_ref(c->id, i)) || !osk_rec_lookup_row(dran, r->base_form_id, &a, sizeof a)) continue;
        s_swing_walls += !door;
        Swing *s = &SW.d[SW.n++];
        memset(s, 0, sizeof *s);
        s->cell = c->id;
        s->idx = i;
        s->form = r->form_id;
        s->base = r->base_form_id;
        s->open = (u8)osk_quest_door_open(qs, s->form);
        s->t = s->open ? 1.f : 0.f;
        OskRecPieces pc;
        if ((a.flags & OSK_DOORF_PIECES) && dpce && osk_rec_lookup_row(dpce, s->base, &pc, sizeof pc)) s->col_t = pc.col_t;
    }
}
static const OskCellRef *swing_ref(const Swing *s) {
    const OskWorldCell *c = osk_world_cell(s->cell);
    return c && s->idx < c->ref_count ? &c->refs[s->idx] : NULL;
}
/* A part, t of the way through the opening, in the model's space. */
static void swing_part(const f32 key[OSK_DOOR_KEYS][7], f32 t, f32 m[12]) {
    const f32 x = t * (OSK_DOOR_KEYS - 1);
    u32 k = (u32)x;
    if (k > OSK_DOOR_KEYS - 2) k = OSK_DOOR_KEYS - 2;
    const f32 u = x - (f32)k, *a = key[k], *b = key[k + 1];
    f32 p[7], dot = a[3] * b[3] + a[4] * b[4] + a[5] * b[5] + a[6] * b[6], n = 0.f;
    for (int i = 0; i < 7; i++) p[i] = a[i] + ((i > 2 && dot < 0.f ? -b[i] : b[i]) - a[i]) * u;
    for (int i = 3; i < 7; i++) n += p[i] * p[i];
    n = n > 1e-9f ? 1.f / sqrtf(n) : 0.f;
    const f32 X = p[3] * n, Y = p[4] * n, Z = p[5] * n, Q = p[6] * n;
    m[0] = 1.f - 2.f * (Y * Y + Z * Z), m[1] = 2.f * (X * Y - Q * Z), m[2] = 2.f * (X * Z + Q * Y), m[3] = p[0];
    m[4] = 2.f * (X * Y + Q * Z), m[5] = 1.f - 2.f * (X * X + Z * Z), m[6] = 2.f * (Y * Z - Q * X), m[7] = p[1];
    m[8] = 2.f * (X * Z - Q * Y), m[9] = 2.f * (Y * Z + Q * X), m[10] = 1.f - 2.f * (X * X + Y * Y), m[11] = p[2];
}
static void swing_mul(const f32 a[12], const f32 b[12], f32 o[12]) {
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            o[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + (j == 3 ? a[i * 4 + 3] : 0.f);
}
static void swing_sphere(const f32 m[12], const f32 s[4], f32 scale, f32 o[4]) {
    for (int i = 0; i < 3; i++) o[i] = m[i * 4] * s[0] + m[i * 4 + 1] * s[1] + m[i * 4 + 2] * s[2] + m[i * 4 + 3];
    o[3] = s[3] * scale;
}
/* A set piece's row, in place (NULL: the base is none). */
static const OskRecPieces *swing_pieces(u32 base) {
    const OskRecLookup *t = ui_tab("DPCE");
    return t ? (const OskRecPieces *)osk_rec_lookup_row_ptr(t, base) : NULL;
}
/* RACE DATA flag 0x100000, "Can't Open Doors": wolves, skeevers, spiders, giants, horses .. (bears and trolls can) */
static int opens_doors(u32 actor) {
    OskActorHeard o;
    OskRecRace r;
    return !osk_actors_heard(actor, &o) || !o.race || !ui_row("RACE", o.race, &r, sizeof r) || !(r.flags & 0x00100000u);
}
/* People open the doors they walk up to. */
static void swing_people(OskQuestSys *qs) {
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    for (u32 i = 0; i < SW.n; i++) {
        const Swing *s = &SW.d[i];
        const OskCellRef *r = s->open ? NULL : swing_ref(s);
        if (!r) continue;
        const f32 px = r->sphere[0] - A.player.pos[0], py = r->sphere[1] - A.player.pos[1];
        if (px * px + py * py > 3000.f * 3000.f) continue;
        for (u32 k = 0; k < n; k++) {
            const f32 dx = r->sphere[0] - as[k].pos[0], dy = r->sphere[1] - as[k].pos[1], d2 = dx * dx + dy * dy;
            if (as[k].dead || as[k].dragon || d2 > 130.f * 130.f || fabsf(r->pos[2] - as[k].pos[2]) > 130.f) continue;
            u32 w = 0;
            while (w < SW.nwas && SW.was[w].ref != as[k].ref_id) w++;
            if (w == SW.nwas) continue;
            const f32 mx = as[k].pos[0] - SW.was[w].pos[0], my = as[k].pos[1] - SW.was[w].pos[1];
            if (mx * mx + my * my < 25.f || mx * dx + my * dy <= 0.f || !opens_doors(as[k].ref_id)) continue; /* not on the way to it, or paws */
            OskRecDoorAnim a;
            if (ui_row("DRAN", s->base, &a, sizeof a) && !(a.flags & OSK_DOORF_HIDDEN) && !ref_lock(s->form) && osk_world_ref_enabled(s->cell, s->idx))
                osk_quest_door_use(qs, s->form, s->base, as[k].ref_id);
            break;
        }
    }
    SW.nwas = n;
    for (u32 k = 0; k < n; k++) {
        SW.was[k].ref = as[k].ref_id;
        memcpy(SW.was[k].pos, as[k].pos, sizeof as[k].pos);
    }
}
static void swing_frame(f32 dt) {
    static OskWorldDoor draw[OSK_WORLD_DOORS];
    u32 nd = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && SW.n && dt > 0.f && A.frame_index % 4u == 0) swing_people(qs);
    const u32 gen = qs ? osk_quest_door_gen(qs) : 0;
    const int moved = gen != SW.gen;
    SW.gen = gen;
    for (u32 i = 0; i < SW.n; i++) {
        Swing *s = &SW.d[i];
        const OskCellRef *r = swing_ref(s);
        if (!r) continue;
        const f32 dx = r->pos[0] - A.player.pos[0], dy = r->pos[1] - A.player.pos[1], d2 = dx * dx + dy * dy;
        if (s->age < 1.f) s->age += dt;
        if (moved) {
            const u8 open = (u8)osk_quest_door_open(qs, s->form);
            if (open != s->open) {
                s->open = open;
                const int a = swing_anim(s->base);
                const OskSoundDesc *sd = a >= 0 ? osk_audio_find_desc(open ? SW.anim[a].a.open_sound : SW.anim[a].a.close_sound) : NULL;
                if (sd && DR.phase == OSK_APP_TRANSITION_NONE) osk_audio_play_desc(sd, r->pos, 1.f);
                OSK_LOGI("app: door %08x %s", (unsigned)s->form, open ? "opens" : "shuts");
            }
        }
        const f32 to = s->open ? 1.f : 0.f;
        if (swing_world_moves(s->form)) {
            SColCell *const wc = scol_cell_of(s->cell);
            if (!s->world) { /* from here on it is engine/world's */
                if (wc && s->col) osk_collision_remove_owner(A.col, s->cell, (s->cell << 16) | s->idx);
                swing_give_back(s);
                s->world = 1, s->col = 0;
            }
            s->t = to;
            if (wc) scol_ref_sync(wc, s->idx);
            continue;
        }
        s->world = 0;
        const int out = s->open || s->t > 0.f;
        const OskRecPieces *pc = d2 < 12000.f * 12000.f ? swing_pieces(s->base) : NULL;
        if (!out && !s->col && !pc) continue;
        const int ai = swing_anim(s->base);
        if (ai < 0) continue;
        const OskRecDoorAnim *a = &SW.anim[ai].a;
        if (s->t != to) {
            const f32 len = s->open ? a->open_s : a->close_s, step = d2 > 6000.f * 6000.f || len < 0.05f || s->age < 1.f ? 1.f : dt / len;
            s->t = s->t < to ? (s->t + step > to ? to : s->t + step) : (s->t - step < to ? to : s->t - step);
        }
        /* what one bumps into */
        SColCell *cc = NULL;
        for (u32 k = 0; k < SCOL_CELLS && !cc; k++)
            if (SC.cell[k].id == s->cell) cc = &SC.cell[k];
        if (cc && cc->added && cc->in) {
            const int now = swing_gone(s);
            if (now != s->col) {
                if (!now && s->frame) {
                    osk_collision_remove_owner(A.col, s->cell, (s->cell << 16) | s->idx);
                    swing_parts_release(s, a);
                    scol_release(swing_frame_key(a));
                    s->frame = 0;
                }
                s->col = (u8)now;
                scol_ref_sync(cc, s->idx);
            }
            const int raised = a->flags & OSK_DOORF_REVERSED && s->t >= 1.f;
            if (now && s->parts && !raised) { /* it comes down: what stood in the way does no longer (the frame goes back in below) */
                if (s->parts == 2) {
                    osk_collision_remove_owner(A.col, s->cell, (s->cell << 16) | s->idx);
                    if (s->frame == 2) s->frame = 1;
                }
                swing_parts_release(s, a);
            }
            if (now && s->frame < 2) {
                if (!s->frame) scol_acquire(swing_frame_key(a)), s->frame = 1;
                const SColMesh *m = scol_find(swing_frame_key(a), 0);
                if (!m || m->state == SC_NONE || m->state == SC_BAD) s->frame = 3;
                else if (m->state == SC_READY) scol_add(m, r->world, s->cell, (s->cell << 16) | s->idx, 0), s->frame = 2;
            }
            if (now && raised && s->parts < 2) {
                for (u32 p = 0; !s->parts && p < a->parts; p++) scol_acquire(swing_part_key(&a->part[p]));
                s->parts = 1;
                u32 wait = 0;
                for (u32 p = 0; p < a->parts; p++) {
                    const SColMesh *m = scol_find(swing_part_key(&a->part[p]), 0);
                    wait += m && m->state != SC_NONE && m->state != SC_BAD && m->state != SC_READY;
                }
                for (u32 p = 0; !wait && p < a->parts; p++) {
                    const SColMesh *m = scol_find(swing_part_key(&a->part[p]), 0);
                    f32 at[12], world[12];
                    if (!m || m->state != SC_READY) continue;
                    swing_part((const f32(*)[7])SW.anim[ai].key[p], 1.f, at);
                    swing_mul(r->world, at, world);
                    scol_add(m, world, s->cell, (s->cell << 16) | s->idx, 0);
                }
                if (!wait) s->parts = 2;
            }
        }
        if ((s->t <= 0.f && !pc) || d2 > 12000.f * 12000.f || nd == OSK_WORLD_DOORS || !osk_world_ref_enabled(s->cell, s->idx)) continue;
        if (pc) {
            u32 n;
            const u32 *data = (const u32 *)osk_rec_lookup_list_ptr(ui_tab("DPCE"), (OskRecList){pc->first, pc->count * OSK_PIECE_U32S(pc->keys)}, 1, &n);
            nd += osk_pieces_draw(pc, data, s->t, d2 < 3000.f * 3000.f, s->form, s->base, r->world, r->scale > 0.f ? r->scale : 1.f, draw + nd, OSK_WORLD_DOORS - nd);
            continue;
        }
        OskWorldDoor *o = &draw[nd++];
        o->form_id = s->form;
        o->base_form_id = s->base;
        o->wall = !(r->flags & OSK_REFF_DOOR);
        o->slot = o->hold = 0;
        o->parts = 0;
        const f32 scale = r->scale > 0.f ? r->scale : 1.f;
        for (u32 p = 0; p < a->parts; p++) {
            OskWorldDoorPart *q = &o->part[o->parts++];
            f32 m[12];
            swing_part((const f32(*)[7])SW.anim[ai].key[p], s->t, m);
            swing_mul(r->world, m, q->world);
            swing_sphere(q->world, a->part[p].sphere, scale, q->sphere);
            q->mesh = (u64)a->part[p].mesh[1] << 32 | a->part[p].mesh[0];
            if (!p) memcpy(s->leaf, q->sphere, sizeof s->leaf);
        }
        if (a->frame_sphere[3] > 0.f) {
            OskWorldDoorPart *q = &o->part[o->parts++];
            memcpy(q->world, r->world, sizeof q->world);
            swing_sphere(r->world, a->frame_sphere, scale, q->sphere);
            q->mesh = swing_frame_key(a);
        }
    }
    osk_world_set_doors(draw, nd);
}
/* The one the player looks at: what the ray hit (NULL: an open one's leaf, which one walks through), index + 1. */
static u32 swing_pick(const OskRayHit *hit, const f32 eye[3], const f32 fwd[3], f32 reach, f32 wall) {
    Swing *s = hit ? swing_at(hit->owner >> 16, hit->owner & 0xFFFFu) : NULL;
    if (hit && (!s || s->t > 0.f)) return 0;
    f32 best = reach;
    for (u32 i = 0; !hit && i < SW.n; i++) {
        if (SW.d[i].t <= 0.f) continue;
        const f32 *c = SW.d[i].leaf, v[3] = {c[0] - eye[0], c[1] - eye[1], c[2] - eye[2]};
        const f32 t = v[0] * fwd[0] + v[1] * fwd[1] + v[2] * fwd[2], perp2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - t * t;
        if (t < 0.f || t >= best || t - c[3] > wall || perp2 > 0.36f * c[3] * c[3]) continue;
        best = t;
        s = &SW.d[i];
    }
    OskRecDoorAnim a;
    if (!s || !osk_world_ref_enabled(s->cell, s->idx) || !ui_row("DRAN", s->base, &a, sizeof a) || a.flags & OSK_DOORF_HIDDEN) return 0;
    return (u32)(s - SW.d) + 1u;
}

/* osk_actors_set_door_callback: a door between somebody and whom they hunt */
static int cb_hunt_door(void *user, u32 actor, u32 owner) {
    (void)user;
    const Swing *s = NULL;
    for (u32 i = 0; i < SW.n && !s; i++)
        if (((SW.d[i].cell << 16) | SW.d[i].idx) == owner) s = &SW.d[i];
    OskQuestSys *qs = osk_quest_app_sys();
    OskRecDoorAnim a;
    if (!s || !qs || !osk_world_ref_enabled(s->cell, s->idx) || !ui_row("DRAN", s->base, &a, sizeof a) || (a.flags & OSK_DOORF_WALL)) return 0;
    if (s->open) return s->t < 1.f; /* on its way; open, its leaf is a wall like any */
    if ((a.flags & OSK_DOORF_HIDDEN) || ref_lock(s->form)) return 2;
    if (!opens_doors(actor)) return 3;
    osk_quest_door_use(qs, s->form, s->base, actor);
    return 1;
}
static const OskDoorLink kSwingLink; /* DR.target while DR.swing is set */
static void swing_target(u32 i) {
    DR.swing = i;
    DR.target = &kSwingLink;
    DR.target_ref = SW.d[i - 1].form;
}
/* What the crosshair looks along: from the eye; in third person from where the view ray passes the head (as camera.c). */
static OskQuestUse s_use; /* the lever, altar, pillar .. under the crosshair (items_frame), ref 0 = none */
static void aim_ray(const OskFrameView *v, f32 fwd[3], f32 eye[3]) {
    osk_camera_basis(&A.camera, fwd, NULL, NULL);
    memcpy(eye, A.player.pos, 12);
    eye[2] += osk_player_eye_height(&A.player);
    if (A.camera.mode != OSK_CAMERA_THIRD) return;
    const f32 rel[3] = {eye[0] - v->cam_pos[0], eye[1] - v->cam_pos[1], eye[2] - v->cam_pos[2]};
    const f32 along = fmaxf(0.f, rel[0] * fwd[0] + rel[1] * fwd[1] + rel[2] * fwd[2]);
    for (int i = 0; i < 3; i++) eye[i] = v->cam_pos[i] + fwd[i] * along;
}
/* The placed reference a ray ran into, 0 = terrain, or nothing one can name. */
static u32 hit_ref(const OskRayHit *h, u32 *base) {
    if (base) *base = 0;
    if (h->terrain || h->owner == OSK_COL_OWNER_NONE) return 0;
    const OskWorldCell *c = osk_world_cell(h->owner >> 16);
    const u32 i = h->owner & 0xFFFFu;
    if (!c || i >= c->ref_count) return 0;
    if (base) *base = c->refs[i].base_form_id;
    return c->refs[i].form_id;
}
/* REFR.XAPD: only what it is the child of (a lever, a pressure plate) may use it, not the player's hand. */
static int parent_only(u32 ref) { return osk_quest_parent_only(osk_quest_app_sys(), ref); }
static void door_find_target(const OskFrameView *v) {
    DR.target = NULL;
    DR.target_ref = DR.target_dest = DR.swing = 0;
    if (A.camera.mode == OSK_CAMERA_FREE) return;
    f32 fwd[3], eye[3];
    aim_ray(v, fwd, eye);
    f32 reach = A.settings.activate_length;
    OskRayHit hit;
    int got = osk_collision_raycast(A.col, eye, fwd, reach + 64.f, &hit);
    /* exact: the ray hits the door's own (baked ANIMSTATIC) collision */
    if (got && hit.owner != OSK_COL_OWNER_NONE && hit.distance <= reach) {
        const OskDoorLink *l = osk_world_door_for_ref(hit.owner >> 16, hit.owner & 0xFFFFu);
        const u32 sw = l ? 0 : swing_pick(&hit, eye, fwd, reach, reach);
        if (sw) {
            if (!parent_only(SW.d[sw - 1u].form)) swing_target(sw);
            return;
        }
        if (l && parent_only(l->ref_form_id)) return;
        if (l && osk_world_ref_enabled(hit.owner >> 16, hit.owner & 0xFFFFu)) {
            DR.target = l;
            DR.target_ref = l->ref_form_id;
            DR.target_dest = l->dest_cell_form_id;
            return;
        }
    }
    const u32 sw = swing_pick(NULL, eye, fwd, reach, got ? hit.distance : 1e9f);
    if (sw && !parent_only(SW.d[sw - 1u].form)) {
        swing_target(sw);
        return;
    }
    /* fallback: door reference sphere along the ray (doors without collision), unless a wall is closer */
    const OskCellRef *ref = NULL;
    f32 t = 0;
    u32 cell = 0;
    const OskDoorLink *l = osk_world_pick_door(eye, fwd, reach, &ref, &cell, &t);
    if (!l || !osk_world_ref_enabled(cell, l->ref_index) || parent_only(l->ref_form_id)) return;
    f32 rad = ref->sphere[3] < 192.f ? ref->sphere[3] : 192.f;
    if (got && hit.distance < t - rad) return;
    DR.target = l;
    DR.target_ref = l->ref_form_id;
    DR.target_dest = l->dest_cell_form_id;
}

/* A ref's lock in the data; a load door's may be on its other side (most shops: on the inside only). */
static int lock_row(u32 ref, OskRecLock *l) {
    if (ui_row("ULCK", ref, l, sizeof *l)) return 1;
    const OskQuestSys *qs = osk_quest_app_sys();
    const u32 other = qs ? osk_quest_door_partner(qs, ref) : 0;
    return other && ui_row("ULCK", other, l, sizeof *l);
}
/* The lock on a ref: its level, 0 = open. */
static u32 ref_lock(u32 ref) {
    OskQuestSys *qs = osk_quest_app_sys();
    s32 lv = 0;
    const int st = qs ? osk_quest_ref_lock(qs, ref, &lv) : -1;
    OskRecLock l;
    if (st == 0) return 0;
    if (lock_row(ref, &l) && lv <= 0) lv = (s32)(l.level ? l.level : 1);
    return st == 1 || lv > 0 ? (u32)(lv > 0 ? lv : 50) : 0;
}
static int app_in_jail(void);
/* A load door's. Somebody inside always gets out: the bolt is on their side (issue #13: shops that shut for the night with
 * the player in them). Only a jail cell holds. */
static u32 door_lock(const OskDoorLink *l) {
    if (DR.interior && !(l->flags & OSK_DOORLINK_DEST_INTERIOR) && !app_in_jail()) return 0;
    const u32 lv = ref_lock(l->ref_form_id);
    OskQuestSys *qs = osk_quest_app_sys();
    return lv ? lv : (l->flags & OSK_DOORLINK_LOCKED) && qs && osk_quest_ref_lock(qs, l->ref_form_id, NULL) < 0 ? 50u : 0;
}
static void lock_set(u32 ref, int how) { /* 1 locked, 0 unlocked, -1 forced open; the scripts hear of it */
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !ref) return;
    if (how < 0) osk_quest_ref_set_lock_broken(qs, ref);
    else osk_quest_ref_set_locked(qs, ref, how);
    osk_quest_ref_lock_changed(qs, ref);
}
static void lock_line(u32 level, char *out, u32 cap) {
    snprintf(out, cap, "\n%s", level > 100 ? "Requires Key" : level > 75 ? "Master" : level > 50 ? "Expert" : level > 25 ? "Adept" : level > 1 ? "Apprentice" : "Novice");
}
/* The player at a locked thing: 1 = it is open now (a key), else it stays shut and the lock menu may come. */
static int s_lock_ui;
static u32 s_lock_ref, s_lock_level, s_open_now; /* s_open_now: just picked, it opens by itself */
void osk_app_lock_ui(int on) { s_lock_ui = on; }
int osk_app_take_lock_request(u32 *ref, u32 *level) {
    *ref = s_lock_ref;
    *level = s_lock_level;
    s_lock_ref = 0;
    return *ref != 0;
}
static int unlock(u32 ref, u32 level) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskRecLock l;
    if (lock_row(ref, &l) && l.key && osk_inv_count(osk_inv_player(), l.key) > 0) {
        OskItemInfo it;
        char t[96];
        osk_items_get(l.key, &it);
        snprintf(t, sizeof t, "Unlocked with %s.", it.name);
        osk_app_message(t);
        if (qs && osk_quest_door_hours(qs, ref) < 0) lock_set(ref, 0); /* a shop's door falls shut behind who has its key */
        return 1;
    }
    if (level > 100) osk_app_message("This lock cannot be picked. It requires a key to open.");
    else if (!s_lock_ui) { /* nobody to pick it */
        app_skills_action(OSK_SKA_LOCK_PICKED, (f32)level);
        lock_set(ref, -1);
        return 1;
    } else if (osk_inv_count(osk_inv_player(), 0xA) <= 0) osk_app_message("You are out of lockpicks.");
    else s_lock_ref = ref, s_lock_level = level;
    return 0;
}
static void form_name(u32 form, char *out, u32 cap) {
    OskRecUnam u;
    out[0] = 0;
    if (ui_row("UNAM", form, &u, sizeof u)) ui_stru(u.name, out, cap);
}
static void door_prompt(char *out, u32 cap) {
    char name[48], lock[24] = "";
    const Swing *s = DR.swing ? &SW.d[DR.swing - 1] : NULL;
    const u32 lv = !s ? door_lock(DR.target) : s->open ? 0 : ref_lock(DR.target_ref);
    if (s) form_name(s->base, name, sizeof name);
    else form_name(DR.target_dest, name, sizeof name);
    if (!name[0]) form_name(DR.target->dest_world_form_id, name, sizeof name);
    if (lv) lock_line(lv, lock, sizeof lock);
    snprintf(out, cap, "~ %s\n%s%s", lv ? "Unlock" : s && s->open ? "Close" : "Open", name[0] ? name : "Door", lock);
}

static int door_dest_exists(const Travel *d) {
    if (d->interior_cell) return osk_assets_find(osk_synth_key(OSK_ASSET_CELL, 0, d->interior_cell, 0), NULL) != NULL;
    return osk_assets_find(osk_synth_key(OSK_ASSET_WORLD, d->world, 0, 0), NULL) != NULL;
}

static void env_enter(void) {
    DR.env_interior = 0;
    if (!A.env_ok) return;
    if (DR.interior) {
        DR.env_interior = osk_env_set_interior(&A.env, DR.interior_cell) == OSK_OK;
        if (!DR.env_interior) OSK_LOGW("app: env has no interior %08x, using the cell's OSKX lighting", (unsigned)DR.interior_cell);
    } else if (osk_env_set_exterior(&A.env, DR.cur_world) != OSK_OK) {
        osk_env_set_exterior(&A.env, A.cfg.world_form_id);
    }
}

/* Performs the switch (screen is black). Returns 0 if the destination is not converted. */
static void load_check_switch(void); /* the load check's arrival half (osk_app_load_check) */
static int travel_switch(const Travel *d) {
    if (!door_dest_exists(d)) {
        OSK_LOGW("app: destination %s %08x not in the mounted paks", d->interior_cell ? "interior" : "world",
                 (unsigned)(d->interior_cell ? d->interior_cell : d->world));
        return 0;
    }
    OskResult r;
    if (d->interior_cell) {
        r = osk_world_open_interior(d->interior_cell);
        col_reset_terrain();
        osk_collision_set_exterior(A.col, 0);
        DR.interior = 1;
        DR.interior_cell = d->interior_cell;
    } else {
        r = OSK_OK;
        if (DR.interior || d->world != osk_world_current_form())
            r = osk_world_open(osk_synth_key(OSK_ASSET_WORLD, d->world, 0, 0));
        col_reset_terrain();
        osk_collision_set_exterior(A.col, 1);
    osk_collision_set_hole_fn(A.col, osk_world_land_hole, NULL);
        DR.interior = 0;
        DR.interior_cell = 0;
        DR.cur_world = d->world;
    }
    if (r != OSK_OK) OSK_LOGE("app: location switch failed (%d)", (int)r);
    osk_world_set_fade_context(DR.interior ? OSK_FADE_CTX_INTERIOR : OSK_FADE_CTX_DEFAULT);
    env_enter();
    osk_player_place(&A.player, d->pos, d->heading);
    A.camera.yaw = d->heading;
    A.camera.pitch = 0;
    A.camera.has_smooth = 0;
    A.snap_pending = 0;
    A.have_last_cam = 0;
    OSK_LOGI("app: entered %s %08x at %.0f %.0f %.0f", DR.interior ? "interior" : "world",
             (unsigned)(DR.interior ? DR.interior_cell : DR.cur_world), (double)d->pos[0], (double)d->pos[1],
             (double)d->pos[2]);
    A.frame.decal_clear = 1;
    osk_actors_followers_teleport(d->pos, d->heading, DR.interior ? 0 : DR.cur_world, DR.interior ? DR.interior_cell : 0);
    save_after_switch(); /* U1: restore saved env/camera after env_enter re-rolled the weather */
    load_check_switch();
    return 1;
}

static void mount_left(void);
static void travel_begin_ex(const Travel *d, f32 fade_out_s, f32 fade_wait_s, f32 fade_in_s) {
    mount_left();
    DR.dest = *d;
    DR.save_on_arrival = 0; /* (a door or fast travel sets it after this) */
    DR.phase = OSK_APP_TRANSITION_FADE_OUT;
    DR.t = 0.f;
    DR.fade_out_s = fade_out_s > 0.f ? fade_out_s : NORMAL_DOOR_FADE_S;
    DR.fade_wait_s = fade_wait_s > 0.f ? fade_wait_s : 0.f;
    DR.fade_in_s = fade_in_s > 0.f ? fade_in_s : DR.fade_out_s;
}
static void travel_begin(const Travel *d) {
    travel_begin_ex(d, NORMAL_DOOR_FADE_S, NORMAL_DOOR_FADE_WAIT, NORMAL_DOOR_FADE_S);
}

static int door_go_ex(const OskDoorLink *l, int is_auto);
static int door_go(const OskDoorLink *l) { return door_go_ex(l, 0); }
int osk_app_activate(void) {
    if (DR.phase != OSK_APP_TRANSITION_NONE || !DR.target) return 0;
    if (DR.swing) {
        const Swing s = SW.d[DR.swing - 1];
        OskQuestSys *qs = osk_quest_app_sys();
        const u32 lv = s.open ? 0 : ref_lock(s.form);
        if (!qs) return 0;
        if (lv && !unlock(s.form, lv)) {
            /* a door that wants a key is still activated: its scripts hear of it, it stays shut (Esbern's door in the
             * Ratway Warrens starts the talk through its slot, MQ202 100; nothing happened) */
            if (lv > 100) osk_quest_door_use(qs, s.form, s.base, 0x14u);
            return 0;
        }
        osk_quest_door_use(qs, s.form, s.base, 0x14u);
        return 1;
    }
    return door_go(DR.target);
}
/* A door the player used whose scripts blocked it, for a moment: DefaultNoFollowDoorScript (the Underforge, 2657 blocked
 * tries in one main-quest run) answers the player's OnActivate with Activate(player, true), which goes through. */
static OskDoorLink s_door_held;
static f32 s_door_held_t;
static struct { u32 ref, n; } s_door_barred; /* the door that did not open last, and how often (for the test player) */
static int s_door_default; /* door_go_ex: the scripts have had it, through */
static int s_door_arrival; /* through a door: where it lets him out (s_door_out) holds the auto doors there (door_auto) */
static f32 s_door_out[3];
/* Through a door to where it leads. */
static int door_go_ex(const OskDoorLink *l, int is_auto) {
    Travel d;
    memset(&d, 0, sizeof d);
    d.interior_cell = (l->flags & OSK_DOORLINK_DEST_INTERIOR) ? l->dest_cell_form_id : 0;
    d.world = d.interior_cell ? DR.cur_world : l->dest_world_form_id;
    memcpy(d.pos, l->dest_pos, sizeof d.pos);
    d.heading = l->dest_rot[2];
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) { /* T-QUEST6: the door's scripts hear the activation (OnActivate / alias scripts); a locked door is picked */
        const u32 lv = door_lock(l);
        if (lv && !unlock(l->ref_form_id, lv)) return 0;
        /* issue #4: a script's BlockActivation holds the door shut (MQ101 stage 250 on Helgen Keep's doors: the
         * alias script shows "The door is blocked from the other side."); the scripts heard it, nobody goes through */
        if (!s_door_default && !osk_quest_activate(qs, l->ref_form_id, 0x14u)) {
            /* the scripts may still let the player through (Activate(player, true)): qcb_default_activate */
            s_door_held = *l, s_door_held_t = 3.f;
            OSK_LOGI("app: door %08x: activation blocked", (unsigned)l->ref_form_id);
            if (l->ref_form_id != s_door_barred.ref) s_door_barred.ref = l->ref_form_id, s_door_barred.n = 0;
            if (!is_auto) s_door_barred.n++;
            return 0;
        }
        /* out of a locked place: the door is unlocked behind them, but where the owner's hours lock it, it stays so */
        if (!lv && DR.interior && !d.interior_cell && ref_lock(l->ref_form_id) && osk_quest_door_hours(qs, l->ref_form_id) < 0)
            lock_set(l->ref_form_id, 0);
    }
    OSK_LOGI("app: door %08x -> %s cell %08x (dest door %08x)", (unsigned)l->ref_form_id,
             d.interior_cell ? "interior" : "exterior", (unsigned)l->dest_cell_form_id, (unsigned)l->dest_door_form_id);
    if (is_auto) travel_begin_ex(&d, AUTO_DOOR_FADE_S, 0.f, AUTO_DOOR_FADE_S);
    else travel_begin_ex(&d, NORMAL_DOOR_FADE_S, NORMAL_DOOR_FADE_WAIT, NORMAL_DOOR_FADE_S);
    DR.save_on_arrival = OSK_AUTOSAVE_CELL;
    osk_app_arrival_hold(d.pos);
    return 1;
}

/* Whoever is put down at pos without having walked there (a save, the test sweep) is not taken by an automatic door in
 * reach: the autosave made on the way into Fenn's Gulch Mine, 120 units from its mouth, threw the player out again. */
void osk_app_arrival_hold(const f32 pos[3]) { s_door_arrival = 1, memcpy(s_door_out, pos, sizeof s_door_out); }

static void door_auto(void);
OskResult osk_app_travel(u32 world_form_id, u32 interior_cell, const f32 pos[3], f32 heading) {
    Travel d;
    memset(&d, 0, sizeof d);
    d.world = world_form_id ? world_form_id : DR.cur_world;
    d.interior_cell = interior_cell;
    memcpy(d.pos, pos, sizeof d.pos);
    d.heading = heading;
    if (!door_dest_exists(&d)) return OSK_ERR_NOT_FOUND;
    travel_begin(&d);
    return OSK_OK;
}

static int arrival_ready(void) {
    if (!osk_world_ready_at(A.player.pos)) return 0;
    if (!DR.interior && osk_collision_is_blocked_unloaded(A.col, A.player.pos[0], A.player.pos[1]) && !col_cell_landless(A.player.pos)) return 0;
    return scol_pending_cells() == 0 && SC.waiting == 0 && SC.inflight == 0;
}

/* Cells Skyrim has without LAND, where he walks on what is placed there (the ledge out of Karthspire on the way to Sky
 * Haven Temple, Shalidor's Maze, the Blue Palace's wing in "The Mind of Madness"): waiting for their land he could not take a step. Where there is no cell at all, or its
 * land or what is placed there did not load yet, he is still held. */
static void col_landless(void) {
    const OskWorldCell *cells[64];
    u32 n = 0;
    int have = 0;
    if (DR.interior || scol_pending_cells() || SC.waiting || SC.inflight) return;
    for (u32 i = 0; i < COL_SLOTS; i++) {
        ColSlot *s = &A.col_slots[i];
        if (s->state != 3 || s->bare) continue;
        if (!have) n = osk_world_ready_cells(cells, 64), have = 1;
        OskPak *pak = NULL;
        for (u32 k = 0; k < n; k++)
            if (cells[k]->grid_x == s->gx && cells[k]->grid_y == s->gy && !osk_assets_find(terrain_key(s->gx, s->gy), &pak)) {
                s->bare = osk_collision_set_landless(A.col, s->gx, s->gy) == OSK_OK;
                break;
            }
    }
}

/* Advances the transition state machine. Returns 1 while the player must stay frozen. */
static int door_update(const OskInput *in, f32 dt) {
    switch (DR.phase) {
    case OSK_APP_TRANSITION_NONE:
        door_auto();
        if (DR.phase != OSK_APP_TRANSITION_NONE) return 1;
        if (s_open_now && DR.target && DR.target_ref == s_open_now) s_open_now = 0, osk_app_activate();
        else if (in && (in->pressed & OSK_BTN_CROSS)) osk_app_activate();
        DR.fade = 0;
        return DR.phase != OSK_APP_TRANSITION_NONE;
    case OSK_APP_TRANSITION_FADE_OUT: {
        const f32 fo = DR.fade_out_s > 0.f ? DR.fade_out_s : NORMAL_DOOR_FADE_S;
        DR.t += dt;
        DR.fade = DR.t < fo ? DR.t / fo : 1.f;
        if (DR.t >= fo + DR.fade_wait_s) {
            DR.fade = 1.f;
            if (travel_switch(&DR.dest)) {
                DR.phase = OSK_APP_TRANSITION_LOADING;
                DR.load_start_us = osk_time_us();
            } else {
                DR.phase = OSK_APP_TRANSITION_FADE_IN;
            }
            DR.t = 0.f;
        }
        return 1;
    }
    case OSK_APP_TRANSITION_LOADING: /* completion is checked by door_loading_check() after streaming */
        DR.t += dt;
        DR.fade = 1.f;
        return 1;
    case OSK_APP_TRANSITION_FADE_IN:
    default: {
        const f32 fi = DR.fade_in_s > 0.f ? DR.fade_in_s : NORMAL_DOOR_FADE_S;
        DR.t += dt;
        DR.fade = 1.f - DR.t / fi;
        if (DR.t >= fi) {
            DR.fade = 0.f;
            DR.phase = OSK_APP_TRANSITION_NONE;
        }
        return DR.phase != OSK_APP_TRANSITION_NONE;
    }
    }
}

/* Called after collision/world streaming for the frame: ends the loading phase once the arrival is solid. */
/* Pop-in: like Skyrim's loading screen, the black screen also waits for the visible scene. Every visible object
 * drawable, no cell / terrain load outstanding, and the stream queue drained (texture upgrades of what is on
 * screen) for ARRIVAL_VISUAL_FRAMES in a row. Bounded by DOOR_VISUAL_TIMEOUT_S after the arrival is solid, so a
 * slow card can't hold the player forever. Before, the fade-in started at collision-ready and the player watched
 * 2-5 s of objects, low mips and normal maps (lighting) streaming in (HARDWARE capture 2026-12-09). */
#define ARRIVAL_VISUAL_FRAMES 4u
#define ARRIVAL_MIP_WAIT_S 1.2f
#define DOOR_VISUAL_TIMEOUT_S 4.f
static int arrival_visual_ready(u64 solid_elapsed_us) {
    const OskWorldStats *ws = osk_world_stats();
    /* Wait until every visible object is drawable with textures (zero missing meshes or white placeholders).
     * Give high-res mip upgrades up to ARRIVAL_MIP_WAIT_S (1.2 s) after solid so foreground textures arrive
     * sharp before fade-in without blocking 4-8 seconds on a single distant low-mip edge texture! */
    int mips_ok = ws->refs_low_mip == 0 || solid_elapsed_us >= (u64)(ARRIVAL_MIP_WAIT_S * 1e6f);
    int ok = ws->scene_complete && ws->refs_placeholder == 0 && ws->refs_wait_tex == 0 && mips_ok;
    DR.visual_frames = ok ? DR.visual_frames + 1u : 0u;
    return DR.visual_frames >= ARRIVAL_VISUAL_FRAMES;
}

static void door_loading_check(void) {
    if (DR.phase == OSK_APP_TRANSITION_LOADING) {
        u64 now = osk_time_us();
        int timeout = (now - DR.load_start_us) > (u64)(DOOR_LOAD_TIMEOUT_S * 1e6f); /* wall clock */
        int solid = arrival_ready();
        if (!solid) DR.solid_us = 0, DR.visual_frames = 0;
        else if (!DR.solid_us) DR.solid_us = now;
        int visual = solid && arrival_visual_ready(now - DR.solid_us);
        f32 vto = DOOR_VISUAL_TIMEOUT_S;
#if !defined(__vita__)
        if (getenv("OSK_VISUAL_TIMEOUT_S")) vto = (f32)atof(getenv("OSK_VISUAL_TIMEOUT_S")); /* T-INTROVIS: osk-sim has no GPU uploads */
#endif
        int visual_timeout = solid && (now - DR.solid_us) > (u64)(vto * 1e6f);
        if (visual || visual_timeout || timeout) {
            DR.last_load_ms = (u32)((now - DR.load_start_us) / 1000u);
            if (timeout)
                OSK_LOGW("app: arrival not fully loaded after %.0f s (collision: %u cells, %u meshes waiting, %u being read, %u times no room, %u KB in blocks of their own)",
                         (double)DOOR_LOAD_TIMEOUT_S, scol_pending_cells(), SC.waiting, SC.inflight, SC.budget_stalls, s_scol_own >> 10);
            else if (!visual) OSK_LOGW("app: arrival scene still streaming after %.0f s solid", (double)DOOR_VISUAL_TIMEOUT_S);
            OSK_LOGI("app: arrival ready in %u ms (solid after %u ms, static collision %u instances)", (unsigned)DR.last_load_ms,
                     (unsigned)(DR.solid_us ? (DR.solid_us - DR.load_start_us) / 1000u : DR.last_load_ms), (unsigned)SC.instances);
            DR.solid_us = 0;
            DR.visual_frames = 0;
            DR.done++;
            if (DR.save_on_arrival) {
                const int ok = osk_save_request_autosave((OskAutosaveReason)DR.save_on_arrival);
                OSK_LOGI("app: autosave on arrival (%s)%s", DR.save_on_arrival == OSK_AUTOSAVE_CELL ? "load door" : "fast travel",
                         ok ? "" : ": off in the settings");
                DR.save_on_arrival = 0;
            }
            DR.phase = OSK_APP_TRANSITION_FADE_IN;
            DR.t = 0;
            osk_env_adapt_reset(&A.env); /* a new place: Skyrim clears the adapted light on a load */
            if (s_ng_load == 2) { /* the new game's load: black until the opening's own fade (FadeOutGame) */
                s_ng_load = 0;
                DR.phase = OSK_APP_TRANSITION_NONE;
                DR.fade = 0;
                qg_hold_black();
                osk_trace("ui", "new game load done (%u ms)", (unsigned)DR.last_load_ms);
            }
        }
    }
}

/* ------------------------------------------------------------------ interior lighting & point lights (R1) */
static f32 c255(u8 v) { return (f32)v / 255.f; }

/* Fallback when env.osk lacks the interior: the cell's resolved XCLL/LGTM lighting (OSKX, else the OSKC
 * header colours). Flat fields only (env_valid = 0); the renderer derives the rest. */
static void fill_interior_lighting(OskFrameView *v) {
    const OskWorldCell *cells[1];
    v->env_valid = 0;
    if (!osk_world_ready_cells(cells, 1)) {
        for (int i = 0; i < 3; i++) v->ambient_color[i] = 0.2f, v->sun_color[i] = 0.f, v->fog_color[i] = 0.f;
        v->sun_dir[0] = 0, v->sun_dir[1] = 0, v->sun_dir[2] = 1;
        v->fog_near = 0, v->fog_far = 1e6f;
        return;
    }
    const OskCellHeader *h = cells[0]->hdr;
    const OskCellLighting *L = cells[0]->ext ? &cells[0]->ext->lighting : NULL;
    const u8 *amb = L ? L->ambient : h->ambient, *dir = L ? L->directional : h->directional;
    const u8 *ffar = L ? L->fog_far_color : h->fog_far_color, *fnear = L ? L->fog_near_color : h->fog_near_color;
    for (int i = 0; i < 3; i++) {
        v->ambient_color[i] = c255(amb[i]);
        v->sun_color[i] = c255(dir[i]);
        v->fog_color[i] = c255(ffar[i]);
        v->fog_near_color[i] = c255(fnear[i]);
    }
    f32 az = L ? L->directional_rot[0] : 0.f, el = L ? L->directional_rot[1] : 0.7f;
    v->sun_dir[0] = cosf(el) * sinf(az);
    v->sun_dir[1] = cosf(el) * cosf(az);
    v->sun_dir[2] = sinf(el);
    v->fog_near = L ? L->fog_near : h->fog_near;
    v->fog_far = L ? L->fog_far : h->fog_far;
    if (!(v->fog_far > v->fog_near)) v->fog_far = v->fog_near + 100000.f;
    v->fog_power = L && L->fog_power > 0 ? L->fog_power : 1.f;
    v->fog_max = L && L->fog_max > 0 ? L->fog_max : 1.f;
}

static f32 s_exp_probe[3] = {1.f, -1.f, 0.f}; /* osk_app_exposure_probe */
void osk_app_exposure_probe(f32 out[6]) {
    out[0] = A.env.exposure_scale > 0.f ? A.env.exposure_scale : 1.f;
    out[1] = s_exp_probe[1];
    out[2] = s_exp_probe[2];
    out[3] = A.env.adapt_luma;
    out[4] = A.env.fast_luma;
    out[5] = A.env.scene_luma;
}

/* T-LIGHTSETS (gfx/gfx_lightset.h): light_sets.txt / OSK_LIGHT_SETS "1 [cap]": the renderer chooses the point lights per
 * draw from up to 16 in view (up to 3 of them magic lights, app_magic.c). Default 1 since 2026-12-10 (the user: per pixel
 * up close, per vertex far away); 0 = the old frame-wide pick of 2 to 4 lights, which left most lamps dark. A light fades
 * over the last 40% of LSET_RANGE, and comes and goes at once where it cannot be seen (its sphere outside the view).
 * cap = draws lit per PIXEL when the governor has nothing left to shed, OSK_LCAP_OPEN x that while the frame fits its
 * budget, 0 = no cap; the others are lit per vertex, at the fragment cost of an unlit draw. "2" = all per vertex.
 * "3" = all per pixel that can be (normal-mapped draws, their 2 strongest lights; pictures only). */
#define LSET_RANGE 3072.f /* past a light's radius: the 3x3 loaded cells always reach 4096 units */
#define LSET_CAP 8u       /* HOST: less screen area lit per pixel than without light_sets (BENCHMARK_RESULTS T-LIGHTSETS) */
static u32 fill_light_sets(OskFrameView *v, f32 dt, OskLightCand *cand_out, u32 cand_cap) {
    static OskLightSlots slots;
    static int init, on = 1;
    static u32 cap = LSET_CAP;
    if (!init) {
        init = 1;
        char b[32] = "", path[512];
        snprintf(path, sizeof path, "%slight_sets.txt", A.cfg.data_root ? A.cfg.data_root : "");
#ifdef __vita__
        snprintf(path, sizeof path, "ux0:data/opensk/light_sets.txt");
#endif
        FILE *f = fopen(path, "rb");
        if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
        const char *e = getenv("OSK_LIGHT_SETS");
        if (e && *e) snprintf(b, sizeof b, "%s", e);
        sscanf(b, "%d %u", &on, &cap);
        if (on == 2) cap = OSK_LSET_CAP_VERTEX;
        if (on == 3) cap = OSK_LSET_CAP_PIXEL;
        if (on) OSK_LOGI("app: T-LIGHTSETS on: per-draw point lights, cap %d draws lit per pixel", (int)cap);
    }
    v->light_sets = on != 0;
    v->light_set_count = 0;
    v->light_set_shadow = 0;
    for (u32 i = 0; i < OSK_VIEW_LIGHTS; i++) v->light_set_age[i] = v->light_set_level[i] = 1.f; /* magic and torch lights: settled */
    /* Inside interiors (e.g. Helgen Keep, dungeons: 5 ms CPU, locked 60 FPS), allow up to 12 per-pixel
     * torch/brazier draws so indoor stone corridors match Skyrim's warm torchlight at locked 60 FPS. */
    v->light_set_cap = (v->interior && cap != OSK_LSET_CAP_VERTEX && cap < 12u) ? 12u : cap;
    if (!on) return 0;
    OskLightCand all[OSK_LSLOT_CAND], in_view[OSK_LSLOT_CAND];
    /* Full Skyrim point-light radius, range, and per-pixel LightCap outdoors & indoors (day and night):
     * OskLightCap + the GPU governor already throttle per-pixel draws smoothly if a scene approaches budget,
     * and osk_lset_eps() scales visibility against ambient+sun, so shaded towers/forges/night torches stay bright. */
    const f32 lrange = LSET_RANGE;
    /* Single world light scan (view_proj=NULL avoids duplicate rooms_update since build_draws already updated rooms). */
    u32 n_all = osk_world_light_candidates(v->cam_pos, lrange, NULL, all, OSK_LSLOT_CAND);
    OskFrustum fr;
    OskMat4 vp_mat;
    memcpy(&vp_mat, v->view_proj, sizeof(vp_mat));
    osk_frustum_from_view_proj(&fr, &vp_mat);
    u32 n_view = 0, copied = 0;
    for (u32 i = 0; i < n_all; i++) {
        const f32 dx = all[i].l[0] - v->cam_pos[0], dy = all[i].l[1] - v->cam_pos[1], dz = all[i].l[2] - v->cam_pos[2];
        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        /* Omnidirectional near candidates (<= 1024 + radius) reused by fill_point_lights(). */
        if (cand_out && copied < cand_cap && dist <= 1024.f + all[i].l[3]) {
            OskLightCand nc = all[i];
            const f32 fade_start = 0.6f * (1024.f + nc.l[3]);
            const f32 fade_span = 0.4f * (1024.f + nc.l[3]);
            nc.l[7] = (dist <= fade_start || fade_span <= 1e-3f) ? 1.f : fmaxf(0.f, 1.f - (dist - fade_start) / fade_span);
            cand_out[copied++] = nc;
        }
        /* Frustum-culled candidates for per-draw light_set. */
        const OskSphere lsp = {all[i].l[0], all[i].l[1], all[i].l[2], all[i].l[3]};
        if (dist <= lrange + all[i].l[3] && osk_frustum_test_sphere(&fr, &lsp)) {
            in_view[n_view++] = all[i];
        }
    }
    /* 3 of the 16 are kept for magic lights, so a spell never pushes a world light out */
    v->light_set_count = osk_light_slots_update3(&slots, in_view, n_view, OSK_VIEW_LIGHTS - 3u, dt, 1, v->light_set, v->light_set_age,
                                                 v->light_set_level);
    v->light_set_shadow = 0;
    for (u32 l = 0; l < v->light_set_count; l++) /* the rows keep their light's position: find its candidate */
        for (u32 i = 0; i < n_view; i++)
            if (in_view[i].shadow && in_view[i].l[0] == v->light_set[l][0] && in_view[i].l[1] == v->light_set[l][1] &&
                in_view[i].l[2] == v->light_set[l][2]) {
                v->light_set_shadow |= 1u << l;
                break;
            }
    return copied;
}

/* Emit dynamic Torch01 (0x0001d4ec) point lights for the player's equipped torch and nearby NPCs with lit torches.
 * Exact Skyrim.esm Torch01 values: rad=512, rgb=(250,190,131), fade=1.35, flicker period=0.6667s. */
static void append_torch_lights(OskFrameView *v) {
    f32 tl[2][9];
    u32 nt = 0;
    const f32 flick = 1.0f + 0.14f * sinf(v->time_seconds * 9.424778f) + 0.08f * sinf(v->time_seconds * 15.70796f);
    const f32 tr = (250.f / 255.f) * 1.35f * flick;
    const f32 tg = (190.f / 255.f) * 1.35f * flick;
    const f32 tb = (131.f / 255.f) * 1.35f * flick;
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    if (es.torch && A.camera.mode != OSK_CAMERA_FREE) {
        const f32 cy = sinf(A.camera.yaw), sy = cosf(A.camera.yaw);
        tl[nt][0] = A.player.pos[0] + cy * 28.f - sy * 18.f;
        tl[nt][1] = A.player.pos[1] + sy * 28.f + cy * 18.f;
        tl[nt][2] = A.player.pos[2] + osk_player_eye_height(&A.player) - 10.f;
        tl[nt][3] = 512.f;
        tl[nt][4] = tr; tl[nt][5] = tg; tl[nt][6] = tb;
        tl[nt][7] = -1.f; /* moving */
        tl[nt][8] = 0.f;
        nt++;
    }
    if (nt < 2u) {
        OskActorState actors[32];
        const u32 na = osk_actors_list(actors, 32);
        f32 best_d2 = 1600.f * 1600.f;
        const OskActorState *best = NULL;
        for (u32 i = 0; i < na; i++) {
            if (!actors[i].loaded || !osk_actors_has_torch_lit(actors[i].ref_id)) continue;
            const f32 dx = actors[i].pos[0] - v->cam_pos[0], dy = actors[i].pos[1] - v->cam_pos[1], dz = actors[i].pos[2] - v->cam_pos[2];
            const f32 d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < best_d2) { best_d2 = d2; best = &actors[i]; }
        }
        if (best) {
            tl[nt][0] = best->pos[0];
            tl[nt][1] = best->pos[1];
            tl[nt][2] = best->pos[2] + (best->cap_height > 10.f ? best->cap_height * 0.78f : 96.f);
            tl[nt][3] = 512.f;
            tl[nt][4] = tr; tl[nt][5] = tg; tl[nt][6] = tb;
            tl[nt][7] = -1.f;
            tl[nt][8] = 0.f;
            nt++;
        }
    }
    if (!nt) return;
    for (u32 i = 0; v->light_sets && i < nt && v->light_set_count < OSK_VIEW_LIGHTS - 3u; i++)
        memcpy(v->light_set[v->light_set_count++], tl[i], sizeof tl[i]);
    for (u32 i = 0; i < nt && v->point_light_count < 4u; i++) {
        memcpy(v->point_lights[v->point_light_count], tl[i], sizeof tl[i]);
        v->point_lights[v->point_light_count++][7] = 0.f;
    }
}

/* T-LIGHTFADE: lights fade in and out of their slots instead of switching (world/light_slots.h). light_fade.txt "0" /
 * OSK_LIGHT_FADE=0: the old per-frame pick (A/B). */
static void fill_point_lights(OskFrameView *v, f32 dt) {
    static OskLightSlots slots;
    static f32 last_cam[3];
    static u32 last_form;
    static int init, on = 1;
    /* Interiors have huge 60 FPS headroom (5 ms CPU) and rely on torches/braziers: allow all 4 point lights indoors. */
    const u32 cap = v->interior ? 4u : (A.quality.point_lights_max < 4 ? A.quality.point_lights_max : 4);
    if (!init) {
        init = 1;
        char b[8] = "", path[512];
        snprintf(path, sizeof path, "%slight_fade.txt", A.cfg.data_root ? A.cfg.data_root : "");
#ifdef __vita__
        snprintf(path, sizeof path, "ux0:data/opensk/light_fade.txt");
#endif
        FILE *f = fopen(path, "rb");
        if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
        const char *e = getenv("OSK_LIGHT_FADE");
        if (b[0] == '0' || (e && e[0] == '0')) on = 0;
        dt = -1.f;
    }
    if (!cap) { v->point_light_count = 0; v->light_sets = v->light_set_count = 0; return; }
    f32 d2 = 0.f;
    for (int i = 0; i < 3; i++) { f32 d = v->cam_pos[i] - last_cam[i]; d2 += d * d; last_cam[i] = v->cam_pos[i]; }
    u32 form = osk_world_current_form();
    if (form != last_form || d2 > 1000.f * 1000.f) dt = -1.f; /* door, load, teleport */
    last_form = form;
    OskLightCand c[OSK_LSLOT_CAND_FRAME];
    const u32 reused = fill_light_sets(v, dt, c, OSK_LSLOT_CAND_FRAME);
    if (!on) { v->point_light_count = osk_world_pick_lights(v->cam_pos, 1024.f, v->point_lights, cap); append_torch_lights(v); return; }
    const u32 n = v->light_sets ? reused : osk_world_light_candidates(v->cam_pos, 1024.f, NULL, c, OSK_LSLOT_CAND_FRAME);
    v->point_light_count = osk_light_slots_update(&slots, c, n, cap, dt, v->point_lights);
    append_torch_lights(v);
}

#ifndef __vita__
/* Darkens everything the renderer lights or tints (fade to black for location changes). */
static void apply_fade(OskFrameView *v, f32 fade) {
    if (fade <= 0.f) return;
    f32 k = fade >= 1.f ? 0.f : 1.f - fade;
    for (int i = 0; i < 3; i++) {
        v->sun_color[i] *= k;
        v->ambient_color[i] *= k;
        v->fog_color[i] *= k;
        v->fog_near_color[i] *= k;
        v->water_mult[i] *= k;
        v->effect_light[i] *= k;
        v->sun_disc[i] *= k;
        for (int j = 0; j < 4; j++) {
            v->ambient_matrix[i][j] *= k;
            v->grade[i][j] *= k;
            v->sky_color[i][j] *= k;
        }
    }
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < 3; i++) v->cloud_color[c][i] *= k;
    for (u32 l = 0; l < v->point_light_count; l++)
        for (int i = 4; i < 7; i++) v->point_lights[l][i] *= k;
    for (u32 l = 0; l < v->light_set_count; l++)
        for (int i = 4; i < 7; i++) v->light_set[l][i] *= k;
}
#endif


/* ------------------------------------------------------------------ environment */
static void *s_emit_payload;

/* External emittance (osk/emittance.h): window glows and other XEMI refs follow the time of day. */
static void emit_init_from_pak(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_EMIT_KEY_PATH), &pak);
    if (!e) { OSK_LOGI("app: no emittance.osk, XEMI glows untinted"); return; }
    s_emit_payload = malloc(e->size);
    if (!s_emit_payload) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    int n = osk_pak_read_sync(pak, e, 0, s_emit_payload, e->size) == (s64)e->size
                ? osk_world_emit_set(s_emit_payload, e->size) : -1;
    if (n < 0) OSK_LOGW("app: emittance payload invalid");
    else OSK_LOGI("app: external emittance: %d refs", n);
}

/* T-SNOW (osk/snow.h): snow on the upward faces of the STATs that carry a snow material. Switch "<data_root>snow.txt" or
 * ux0:data/opensk/snow.txt (host env OSK_SNOW wins): 0 = off. No file = on when snow.osk is mounted. Off leaves the table
 * unset: no cell stores anything and every draw is as before. */
static void *s_snow_payload;
static OskResTexture s_snow_noise;
OskGpuTexture osk_app_snow_noise(void) {
    if (!s_snow_noise) return 0;
    osk_res_touch(s_snow_noise, OSK_RES_PRIORITY_MUST);
    return osk_res_texture_gpu(s_snow_noise);
}
static void quest_on_kill(u32 victim, u32 killer);                  /* Q3 (quest section) */
static int app_toggle_str(const char *file, const char *env, char *buf, size_t cap);

static void snow_init_from_pak(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_SNOW_KEY_PATH), &pak);
    if (!e) { OSK_LOGI("app: no snow.osk, no projected snow"); return; }
    char sw[32];
    if (app_toggle_str("snow.txt", "OSK_SNOW", sw, sizeof sw) && sw[0] == '0') { OSK_LOGI("app: projected snow off (snow.txt 0)"); return; }
    s_snow_payload = malloc(e->size);
    if (!s_snow_payload) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    int n = osk_pak_read_sync(pak, e, 0, s_snow_payload, e->size) == (s64)e->size
                ? osk_world_snow_set(s_snow_payload, e->size) : -1;
    if (n < 0) OSK_LOGW("app: snow payload invalid");
    else s_snow_noise = osk_res_texture_acquire(osk_path_key("textures/effects/projectednoise.dds"), OSK_RES_PRIORITY_MUST), OSK_LOGI("app: projected snow: %d STATs", n); /* the Vita main gives the ramps to the renderer */
}

/* sunshade.osk (osk/sunshade.h, legacy offline precomputed shade): disabled by default in favor of
 * the real-time directional shadow map + dynamic macro sun-visibility map; opt in with sunshade.txt / OSK_SUNSHADE = 1. */
static int s_legacy_sunshade;
static void shade_init_from_pak(void) {
    char sw[32];
    s_legacy_sunshade = app_toggle_str("sunshade.txt", "OSK_SUNSHADE", sw, sizeof sw) && sw[0] == '1';
    if (!s_legacy_sunshade) { OSK_LOGI("app: legacy sunshade.osk OFF (using dynamic sunmap + real-time shadows)"); return; }
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_SUNSHADE_KEY_PATH), &pak);
    if (!e) { OSK_LOGI("app: no shade (sunshade.osk)"); return; }
    void *p = malloc(e->size);
    if (!p) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    OSK_LOGI("app: %d references in the shade", osk_pak_read_sync(pak, e, 0, p, e->size) == (s64)e->size ? osk_world_shade_set(p, e->size) : -1);
}

static int app_sunmap_height(void *user, f32 wx, f32 wy, f32 *out_z) {
    (void)user;
    if (!A.col) return 0;
    return osk_collision_terrain_height(A.col, wx, wy, out_z, NULL);
}

/* sun.txt (host env OSK_SUN): strength of the exterior sunlight in percent, 100 = Skyrim's own (default) */
static f32 s_sun_scale = 1.f, s_sun_scale_run = 1.f;
void osk_app_set_sun_scale(f32 k) { s_sun_scale = k > 0.f ? k : s_sun_scale_run; }

/* T-EFFECT2 (osk/effpal.h): fitted effect palettes; the Vita main gives them to the renderer (effect_fast.txt uses them) */
static void *s_effpal_payload;
static u32 s_effpal_n;

static void effpal_init_from_pak(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_EFFPAL_KEY_PATH), &pak);
    if (!e || e->size < sizeof(OskEffPalHeader)) return;
    s_effpal_payload = malloc(e->size);
    if (!s_effpal_payload) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    const OskEffPalHeader *h = (const OskEffPalHeader *)s_effpal_payload;
    if (osk_pak_read_sync(pak, e, 0, s_effpal_payload, e->size) == (s64)e->size && h->magic == OSK_EFFPAL_MAGIC &&
        h->version == OSK_EFFPAL_VERSION && sizeof *h + (u64)h->count * sizeof(OskEffPal) <= e->size)
        s_effpal_n = h->count;
    OSK_LOGI("app: %u fitted effect palettes", (unsigned)s_effpal_n);
}

const OskEffPal *osk_app_effect_palettes(u32 *count) {
    *count = s_effpal_n;
    return s_effpal_n ? (const OskEffPal *)((const u8 *)s_effpal_payload + sizeof(OskEffPalHeader)) : NULL;
}

/* T-PARTICLES (fx/particles.h): OSPS table from particles.osk. Switch "<data_root>particles.txt" (Vita
 * ux0:data/opensk/particles.txt; host env OSK_PARTICLES wins): 0 = off, 1 = on (profile budget), N > 1 = on with a fill
 * budget of N estimated pixels per frame. No file = on when particles.osk is mounted. */
static void *s_ptc_payload;
static OskPtcBudget s_ptc_budget; /* the fill budget follows the GPU's headroom (fx/ptc_budget.h; off unless ptc_px_max) */

static s32 particles_switch(void) {
    s32 v = -1;
    char path[512];
    snprintf(path, sizeof path, "%sparticles.txt", A.cfg.data_root ? A.cfg.data_root : "");
    FILE *f = fopen(path, "rb");
    if (f) {
        char buf[32] = {0};
        if (fread(buf, 1, sizeof buf - 1, f) > 0) v = (s32)strtol(buf, NULL, 10);
        fclose(f);
    }
#if !defined(__vita__)
    if (getenv("OSK_PARTICLES")) v = (s32)strtol(getenv("OSK_PARTICLES"), NULL, 10);
#endif
    return v;
}

/* optional: the particle systems of the models the menus show */
static void *s_menu_ptc;
static void menu_particles_init(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_PSYS_MENU_KEY_PATH), &pak);
    if (!e || !(s_menu_ptc = malloc(e->size))) return;
    if (osk_pak_read_sync(pak, e, 0, s_menu_ptc, e->size) == (s64)e->size && osk_particles_menu_init(s_menu_ptc, e->size) == OSK_OK) {
        osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
        return;
    }
    OSK_LOGW("app: the menus' particles cannot be used");
    free(s_menu_ptc);
    s_menu_ptc = NULL;
}

static void particles_init_from_pak(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_PSYS_KEY_PATH), &pak);
    if (!e) { OSK_LOGI("app: no particles.osk, NIF particle systems off"); return; }
    s32 sw = particles_switch();
    if (sw == 0) { OSK_LOGI("app: particles off (particles.txt 0)"); return; }
    s_ptc_payload = malloc(e->size);
    if (!s_ptc_payload) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    if (osk_pak_read_sync(pak, e, 0, s_ptc_payload, e->size) != (s64)e->size) {
        OSK_LOGW("app: particles payload read failed");
        return;
    }
    OskParticlesConfig pc;
    osk_particles_default_config(&pc);
    pc.max_particles = A.quality.ptc_max;
    pc.max_emitters = A.quality.ptc_emitters;
    pc.radius = A.quality.ptc_radius;
    pc.fill_budget_px = A.quality.ptc_px;
    pc.birth_scale = A.quality.ptc_birth;
    if (sw > 1) pc.fill_budget_px = (f32)sw;
    osk_ptc_budget_init(&s_ptc_budget, pc.fill_budget_px, sw > 1 || pc.fill_budget_px <= 0.f ? 0.f : A.quality.ptc_px_max);
    if (osk_particles_init(&pc, s_ptc_payload, e->size) != OSK_OK) {
        OSK_LOGW("app: particles disabled (invalid payload or no memory)");
        return;
    }
    OSK_LOGI("app: particles on: max %u, emitters %u, radius %.0f, fill budget %.0f px, birth x%.2f%s", pc.max_particles,
             pc.max_emitters, (double)pc.radius, (double)pc.fill_budget_px, (double)pc.birth_scale,
             sw > 1 ? " (particles.txt budget)" : "");
}

static void emit_frame(void) {
    if (!osk_world_emit_count()) return;
    f32 w[OSK_TOD_COUNT] = {0, 1, 0, 0};
    if (A.env_ok) osk_env_tod_weights(osk_env_current_climate(&A.env), A.env_state.hour, w);
    osk_world_emit_update(w);
}

static f32 app_env_global(void *u, u32 glob) {
    (void)u;
    OskQuestSys *qs = osk_quest_app_sys();
    return qs ? osk_quest_global(qs, glob) : 0.f;
}

static void env_init_from_pak(void) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_ENV_KEY_PATH), &pak);
    if (!e) { OSK_LOGW("app: env.osk missing, placeholder lighting"); return; }
    A.env_payload = malloc(e->size); /* malloc is >= 8-byte aligned (env requirement) */
    if (!A.env_payload) return;
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    if (osk_pak_read_sync(pak, e, 0, A.env_payload, e->size) != (s64)e->size ||
        osk_env_init(&A.env, A.env_payload, e->size) != OSK_OK) {
        OSK_LOGW("app: env payload invalid, placeholder lighting");
        return;
    }
    e = osk_assets_find(osk_path_key(OSK_ENV_ROOMS_KEY_PATH), &pak);
    void *rooms = e ? malloc(e->size) : NULL;
    if (rooms) {
        if (osk_pak_read_sync(pak, e, 0, rooms, e->size) != (s64)e->size ||
            osk_env_init_rooms(&A.env, rooms, e->size) != OSK_OK) {
            OSK_LOGW("app: room lighting invalid");
            free(rooms);
        } else {
            osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
            OSK_LOGI("app: %u rooms with lighting of their own", (unsigned)A.env.room_table_count);
        }
    }
    {   /* T-LIGHT A/B (docs/env/LIGHTING.md): "<data_root>light_off" (host: OSK_LIGHT_OFF=1) = pre-T-LIGHT lighting */
        char path[512];
        snprintf(path, sizeof path, "%slight_off", A.cfg.data_root ? A.cfg.data_root : "");
        FILE *f = fopen(path, "rb");
        int off = f != NULL;
        if (f) fclose(f);
        const char *ev = getenv("OSK_LIGHT_OFF");
        if (ev && atoi(ev) != 0) off = 1;
        osk_env_set_legacy_lighting(&A.env, off);
        OSK_LOGI("app: T-LIGHT HDR sun scale + tonemap white + pivot %s", off ? "OFF (light_off)" : "on");
    }
    osk_env_set_time(&A.env, A.cfg.start_hour, 0);
    osk_env_set_timescale(&A.env, A.cfg.timescale);
    osk_env_set_global_fn(&A.env, app_env_global, NULL);
    osk_env_set_position(&A.env, A.cfg.spawn[0], A.cfg.spawn[1]);
    if (osk_env_set_exterior(&A.env, A.cfg.world_form_id) != OSK_OK) {
        OSK_LOGW("app: env has no climate for world %08x", (unsigned)A.cfg.world_form_id);
        return;
    }
    osk_env_evaluate(&A.env, &A.env_state);
    A.env_ok = 1;
    OSK_LOGI("app: env ok (%u bytes), weather %08x hour %.1f", (unsigned)e->size,
             (unsigned)A.env_state.weather_form_id, (double)A.env_state.hour);
}

void osk_app_set_time(f32 hour) {
    if (A.env_ok) osk_env_set_time(&A.env, hour, A.env_state.day);
}

void osk_app_force_weather(u32 id) {
    if (!A.env_ok) return;
    if (id) osk_env_force_weather(&A.env, id, 0);
    else osk_env_release_weather(&A.env);
}

void osk_app_force_weather_now(u32 id) {
    if (!A.env_ok) return;
    if (id) osk_env_force_weather(&A.env, id, 1);
    else osk_env_release_weather(&A.env);
}

/* ------------------------------------------------------------------ sky cloud textures (E3 request) */
/* T-SKY: optional sky.osk (osk/sky.h): Skyrim's clouds.nif cloud shapes, one per weather cloud layer. */
static void *sky_payload_load(const char *key_path, const char *what, u32 *size) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(key_path), &pak);
    if (!e) { OSK_LOGI("app: no %s payload", what); return NULL; }
    void *p = malloc(e->size);
    if (!p) return NULL;
    if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size || osk_sky_validate(p, e->size) != 0) {
        OSK_LOGW("app: %s payload invalid", what);
        free(p);
        return NULL;
    }
    osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    *size = e->size;
    OSK_LOGI("app: %s: %u layers", what, (unsigned)((const OskSkyHeader *)p)->layer_count);
    return p;
}

static void sky_init_from_pak(void) {
    char sw[8];
    A.sky_payload = sky_payload_load(OSK_SKY_KEY_PATH, "sky.osk clouds", &A.sky_payload_size); /* NULL: planar fallback */
    if (app_toggle_str("stars.txt", "OSK_STARS", sw, sizeof sw) && sw[0] == '0') {
        OSK_LOGI("app: stars and moons off (stars.txt 0)");
        return;
    }
    A.stars_payload = sky_payload_load(OSK_SKY_STARS_KEY_PATH, "stars.osk star dome", &A.stars_payload_size);
    if (A.stars_payload && !osk_sky_texture_keys(A.stars_payload)) { /* a cloud payload under the wrong name */
        free(A.stars_payload);
        A.stars_payload = NULL;
    }
    if (app_toggle_str("skyfx.txt", "OSK_SKYFX", sw, sizeof sw) && sw[0] == '0') {
        OSK_LOGI("app: weather sky models off (skyfx.txt 0)");
        return;
    }
    OskPak *pak = NULL; /* C6: the weathers' sky models (skyfx.osk): which weather shows which model */
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_SKY_STATICS_KEY_PATH), &pak);
    void *t = e ? malloc(e->size) : NULL;
    if (t && (osk_pak_read_sync(pak, e, 0, t, e->size) != (s64)e->size || osk_sky_statics_validate(t, e->size) != 0)) {
        OSK_LOGW("app: skyfx.osk sky model table invalid");
        free(t);
        t = NULL;
    }
    A.skyfx_table = t;
    if (t) {
        const OskSkyStaticsHeader *h = (const OskSkyStaticsHeader *)t;
        OSK_LOGI("app: skyfx.osk: %u weathers with a sky model, night fade %.2f..%.2f / %.2f..%.2f h", (unsigned)h->count,
                 (double)h->fade_in_start, (double)h->fade_in_end, (double)h->fade_out_start, (double)h->fade_out_end);
    }
}

/* C6: resident GPU mesh of a sky model (kept while used, released 600 frames after its last use); 0 until it and its
 * textures are in (no placeholder texture on the sky). */
static OskGpuMesh sky_model_mesh(u64 key) {
    const u32 n = OSK_ARRAY_COUNT(A.skyfx_cache);
    u32 s = n;
    for (u32 i = 0; i < n; i++)
        if (A.skyfx_cache[i].key == key) { s = i; break; }
    if (s == n) {
        for (u32 i = 0; i < n && s == n; i++)
            if (!A.skyfx_cache[i].key) s = i;
        for (u32 i = 0; i < n && s == n; i++)
            if (A.skyfx_cache[i].last_frame != A.frame_index) s = i;
        if (s == n) return 0;
        if (A.skyfx_cache[s].res) osk_res_release(A.skyfx_cache[s].res);
        A.skyfx_cache[s].key = key;
        A.skyfx_cache[s].res = osk_res_mesh_acquire(key, 1e6f);
    }
    A.skyfx_cache[s].last_frame = A.frame_index;
    if (!A.skyfx_cache[s].res) A.skyfx_cache[s].res = osk_res_mesh_acquire(key, 1e6f); /* not in a pak yet: retried */
    if (!A.skyfx_cache[s].res) return 0;
    osk_res_touch(A.skyfx_cache[s].res, 1e6f);
    return osk_res_draw_state(A.skyfx_cache[s].res) >= OSK_RES_DRAW_LOW_MIP ? osk_res_mesh_gpu(A.skyfx_cache[s].res) : 0;
}

/* C6: the sky models of the blended weather state (osk/sky.h "Weather sky models"): the current weather's and, during a
 * transition, the outgoing one's, each faded by its share of the transition and (night models) by the hour. */
static void sky_statics_frame(OskAppFrame *F, int sky) {
    F->sky_static_count = 0;
    if (!A.skyfx_table) return;
    if (sky) {
        const OskSkyStaticsHeader *h = (const OskSkyStaticsHeader *)A.skyfx_table;
        const OskEnvState *s = &A.env_state;
        const u32 ids[2] = {s->weather_form_id, s->previous_weather_form_id};
        const f32 share[2] = {s->transition, 1.0f - s->transition};
        for (u32 k = 0; k < 2; k++) {
            const OskSkyStatic *e = ids[k] ? osk_sky_static_find(A.skyfx_table, ids[k]) : NULL;
            if (!e || (k == 1 && ids[1] == ids[0])) continue;
            f32 a = (k == 0 && ids[1] == ids[0]) ? 1.0f : share[k];
            if (!(e->flags & OSK_SKY_STATIC_ALWAYS)) a *= osk_sky_static_night(h, s->hour);
            if (a < 0.004f) continue;
            const OskGpuMesh m = sky_model_mesh(e->model);
            if (!m) continue;
            OskSkyStaticDraw *d = &F->sky_statics[F->sky_static_count++];
            d->mesh = m;
            d->tint[0] = d->tint[1] = d->tint[2] = 255;
            d->tint[3] = (u8)(a > 1.0f ? 255.0f : a * 255.0f + 0.5f);
        }
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(A.skyfx_cache); i++) /* weather left: drop models unused for 600 frames */
        if (A.skyfx_cache[i].key && A.frame_index - A.skyfx_cache[i].last_frame > 600) {
            if (A.skyfx_cache[i].res) osk_res_release(A.skyfx_cache[i].res);
            memset(&A.skyfx_cache[i], 0, sizeof A.skyfx_cache[i]);
        }
}

const void *osk_app_sky_cloud_mesh(u32 *size) {
    if (size) *size = A.sky_payload_size;
    return A.sky_payload;
}

const void *osk_app_sky_star_mesh(u32 *size) {
    if (size) *size = A.stars_payload_size;
    return A.stars_payload;
}

/* Resident texture for a sky layer (kept while used, released 600 frames after the last use). */
static OskGpuTexture sky_layer_texture(u64 key) {
    u32 free_slot = 0xFFFFFFFFu, oldest = 0xFFFFFFFFu;
    for (u32 i = 0; i < SKY_TEX_SLOTS; i++) {
        if (A.sky_cache[i].key == key) {
            A.sky_cache[i].last_frame = A.frame_index;
            osk_res_touch(A.sky_cache[i].res, 1e6f);
            return osk_res_texture_gpu(A.sky_cache[i].res);
        }
        if (!A.sky_cache[i].key) { if (free_slot == 0xFFFFFFFFu) free_slot = i; }
        else if (oldest == 0xFFFFFFFFu || A.sky_cache[i].last_frame < A.sky_cache[oldest].last_frame) oldest = i;
    }
    u32 s = free_slot != 0xFFFFFFFFu ? free_slot : oldest;
    if (s == 0xFFFFFFFFu || A.sky_cache[s].last_frame == A.frame_index) return 0;
    if (A.sky_cache[s].res) osk_res_release(A.sky_cache[s].res);
    memset(&A.sky_cache[s], 0, sizeof A.sky_cache[s]);
    OskResTexture res = osk_res_texture_acquire(key, 1e6f);
    if (!res) return 0; /* not in any pak: retried next frame (cheap lookup) */
    A.sky_cache[s].key = key;
    A.sky_cache[s].res = res;
    A.sky_cache[s].last_frame = A.frame_index;
    return osk_res_texture_gpu(res);
}

/* The stars and the moons of the blended weather state. Nothing is drawn or kept resident by day. */
static void sky_night_frame(OskSkyNightDraw *nd, int sky) {
    /* tangent of half the quad's angular size, 12.8 and 5.7 degrees: ASSUMPTION, only the 90 : 40 ratio has a source (the
     * usual iMasserSize / iSecundaSize values) */
    static const f32 k_size[2] = {0.1125f, 0.05f};
    memset(nd, 0, sizeof *nd);
    if (!sky || !A.stars_payload) return;
    const OskEnvState *s = &A.env_state;
    /* Never by day: many weathers (every SkyrimCloudy*, SkyrimOvercastRain*) have a white stars row in the day columns
     * too, so the row alone would put stars on the day sky. INFERRED: the real game must hide them by the hour. */
    f32 c[3];
    /* Stars vanish once the sun rises above the horizon (sun_dir.z >= 0.05): eliminates 4 full-screen
     * additive star dome passes (2.1M pixels/frame) during overcast/cloudy morning daylight! */
    f32 sun_fade = (0.05f - s->sun_dir[2]) * 10.f;
    if (sun_fade < 0.f) sun_fade = 0.f;
    if (sun_fade > 1.f) sun_fade = 1.f;
    for (int k = 0; k < 3; k++) {
        const f32 night = s->tod_weight[OSK_TOD_NIGHT] * sun_fade;
        c[k] = s->colors[OSK_WC_STARS][k] < night ? s->colors[OSK_WC_STARS][k] : night;
    }
    if (c[0] > 0.08f || c[1] > 0.08f || c[2] > 0.08f) {
        const u64 *keys = osk_sky_texture_keys(A.stars_payload);
        nd->star_layers = ((const OskSkyHeader *)A.stars_payload)->layer_count;
        if (nd->star_layers > OSK_SKY_MAX_STAR_LAYERS) nd->star_layers = OSK_SKY_MAX_STAR_LAYERS;
        for (u32 i = 0; i < nd->star_layers; i++) nd->stars_tex[i] = keys[i] ? sky_layer_texture(keys[i]) : 0;
        memcpy(nd->stars_color, c, sizeof nd->stars_color);
        memcpy(nd->stars_rot, s->stars_rot, sizeof nd->stars_rot);
    }
    for (u32 m = 0; m < 2; m++) {
        const f32 *dir = m ? s->secunda_dir : s->masser_dir;
        if (!(s->moons >> m & 1u) || dir[2] <= 0.f) continue;
        const f32 fade = dir[2] < 0.1f ? dir[2] * 10.f : 1.f; /* rises and sets over the lowest 6 degrees (no source) */
        OskSkyMoonDraw *o = &nd->moons[nd->moon_count++];
        o->texture = sky_layer_texture(osk_path_key(osk_sky_moon_texture(m, m ? s->secunda_phase : s->moon_phase)));
        o->half_size = k_size[m];
        for (int k = 0; k < 3; k++) {
            o->dir[k] = dir[k];
            o->color[k] = s->colors[OSK_WC_MOON_GLARE][k] * fade; /* the real game's BlendColor (1, .647, .490) is this row */
        }
    }
}

/* Planar fallback (no sky.osk): keeps the current weather's two most opaque cloud layers resident and reports their
 * GPU handles; the Vita main forwards them to osk_gfx_set_sky_textures (osk-sim has no renderer).
 * T-SKY (sky.osk): every enabled layer of the blended weather state, in Skyrim's draw order, with its texture. */
static void sky_textures_frame(OskAppFrame *F) {
    const int sky = A.env_ok && (F->view.sky_mode == OSK_SKY_INDOORS || (!F->interior && F->view.sky_mode != OSK_SKY_NONE));
    for (u32 k = 0; k < 2; k++) {
        u64 key = (sky && !A.sky_payload && k < A.env_state.cloud_count) ? A.env_state.clouds[k].texture_key : 0;
        if (key != A.sky_key[k]) {
            if (A.sky_res[k]) osk_res_release(A.sky_res[k]);
            A.sky_res[k] = key ? osk_res_texture_acquire(key, 1e6f) : 0;
            A.sky_key[k] = key;
        }
        F->sky_tex[k] = A.sky_res[k] ? osk_res_texture_gpu(A.sky_res[k]) : 0;
        if (A.sky_res[k]) osk_res_touch(A.sky_res[k], 1e6f);
    }
    F->sky_cloud_count = 0;
    if (A.sky_payload && sky) {
        const u32 layers = ((const OskSkyHeader *)A.sky_payload)->layer_count;
        /* A.env_state.clouds[] is sorted descending by alpha: keep up to 6 visible cloud layers (alpha >= 0.03)
         * in Skyrim's layer order to eliminate 10-12 redundant near-invisible full-screen alpha-blended domes. */
        OskEnvState top = A.env_state;
        u32 keep = 0;
        for (u32 i = 0; i < top.cloud_count && keep < 4u; i++) {
            const f32 a = top.clouds[i].alpha * (1.f - F->view.mist);
            if (top.clouds[i].layer >= layers || !top.clouds[i].texture_key || a < 0.03f) continue;
            if (keep != i) top.clouds[keep] = top.clouds[i];
            keep++;
        }
        top.cloud_count = keep;
        u8 order[OSK_ENV_MAX_CLOUDS];
        const u32 n = osk_env_cloud_draw_order(&top, order);
        for (u32 i = 0; i < n && F->sky_cloud_count < OSK_APP_SKY_CLOUDS; i++) {
            const OskEnvCloudState *c = &top.clouds[order[i]];
            OskSkyCloudDraw *d = &F->sky_clouds[F->sky_cloud_count++];
            d->layer = c->layer;
            d->texture = sky_layer_texture(c->texture_key);
            for (int k = 0; k < 3; k++) d->color[k] = c->color[k];
            d->alpha = c->alpha * (1.f - F->view.mist);
            d->scroll[0] = c->scroll[0];
            d->scroll[1] = c->scroll[1];
        }
    }
    sky_night_frame(&F->sky_night, sky);
    sky_statics_frame(F, sky);
    for (u32 i = 0; i < SKY_TEX_SLOTS; i++) /* weather left: drop textures unused for 600 frames */
        if (A.sky_cache[i].key && A.frame_index - A.sky_cache[i].last_frame > 600) {
            if (A.sky_cache[i].res) osk_res_release(A.sky_cache[i].res);
            memset(&A.sky_cache[i], 0, sizeof A.sky_cache[i]);
        }
}

/* ------------------------------------------------------------------ audio */
static f32 app_audio_occlusion(void *u, const f32 lpos[3], const f32 epos[3]) {
    (void)u;
    if (!A.col) return 0.f;
    f32 d[3] = {epos[0] - lpos[0], epos[1] - lpos[1], epos[2] - lpos[2]};
    const f32 dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist < 48.f || dist > 3000.f) return 0.f;
    d[0] /= dist; d[1] /= dist; d[2] /= dist;
    OskRayHit hit;
    return osk_collision_raycast(A.col, lpos, d, dist - 24.f, &hit) ? 0.65f : 0.f;
}

static int app_soundscape_ref_enabled(void *u, u32 ref, int initially_disabled) {
    (void)u;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !ref) return !initially_disabled;
    const int d = osk_quest_ref_disabled(qs, ref);
    if (d > 0) return 0;
    if (d == 0) return !initially_disabled;
    return 1;
}

static void audio_init(void) {
    if (osk_audio_init(NULL) != OSK_OK) { OSK_LOGW("app: audio init failed"); return; }
    osk_audio_set_occlusion_fn(app_audio_occlusion, NULL);
    osk_soundscape_set_ref_enabled_fn(app_soundscape_ref_enabled, NULL);
    /* voices_quests.osk / voices_generic.osk: the whole game's voice lines that voices.osk lacks, in two so that each stays
     * below 2 GB; soundscape.osk is mounted by the soundscape (6/8) */
    static const char *packs[] = {"sounds.osk", "music.osk", "voices.osk", "voices_quests.osk", "voices_generic.osk"};
    int mounted = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(packs); i++) {
        char path[512];
        snprintf(path, sizeof path, "%s%s", A.cfg.data_root, packs[i]);
        mounted += osk_audio_mount(path) == OSK_OK;
    }
    A.audio_ok = 1;
    osk_soundscape_preload(A.cfg.data_root); /* T-P4: not a sync read in the first frame */
    OSK_LOGI("app: audio ok, %d/%d packs", mounted, (int)OSK_ARRAY_COUNT(packs));
}

static u8 cb_armor_foot_weight(void);
static int cb_fighting_dragon(void);

static u32 s_ground_crc; /* what the player stands on (Havok material, 0: not known) */
/* Listener + soundscape (engine/audio/soundscape.h). */
static void audio_frame(const OskFrameView *v, f32 hour, int fighting) {
    if (!A.audio_ok) return;
    OskAudioListener l;
    f32 right[3];
    memcpy(l.pos, v->cam_pos, sizeof l.pos);
    osk_camera_basis(&A.camera, l.forward, right, l.up);
    osk_audio_update(&l);
    OskSoundscapeInput si = {.data_root = A.cfg.data_root, .dt = A.frame.dt, .listener = &l,
                             .world_form_id = DR.interior ? 0u : DR.cur_world,
                             .interior_cell = DR.interior ? DR.interior_cell : 0u,
                             .env = A.env_ok ? &A.env_state : NULL,
                             .hour = hour, .player_active = A.camera.mode != OSK_CAMERA_FREE,
                             .grounded = A.player.grounded, .sneaking = A.player.sneaking,
                             .sprinting = A.player.sprinting, .in_combat = (u8)(fighting != 0), .ground_material = s_ground_crc,
                             .armor_weight = cb_armor_foot_weight(),
                             .landed = A.player.landed, .land_vz = A.player.last_land_vz,
                             .in_menu = osk_ui_active() || app_magic_menu_open(),
                             .in_dialogue = osk_dialogue_active(),
                             .underwater = A.player.underwater != 0};
    if (fighting) {
        si.combat_music_kind = cb_fighting_dragon() ? OSK_COMBAT_MUS_DRAGON : OSK_COMBAT_MUS_NORMAL;
    }
    memcpy(si.player_pos, A.player.pos, sizeof si.player_pos);
    memcpy(si.player_vel, A.player.vel, sizeof si.player_vel);
    osk_soundscape_update(&si); /* music, region/weather ambience, emitters, footsteps */
}

/* ------------------------------------------------------------------ actors (F3, engine/actor) */
/* F == NULL: init (load time). Otherwise update + append skinned draw items to F->draws. */
/* ---- what moves and has no shade worked out: rays towards the sun from a few points, one point a frame in turn. */
static struct {
    struct {
        u32 key, seen; /* key 0 = free */
        f32 p[3], vis, to;
        u8 known;
    } e[96];
    u32 frame, at;
} SP;
static u8 sun_probe_at(u32 key, const f32 p[3]) {
    if (!s_legacy_sunshade) return 0; /* Real-time EVSM shadows handle moved props & dropped items cleanly */
    u32 k = 0, old = 0;
    if (!key) return 0;
    while (k < OSK_ARRAY_COUNT(SP.e) && SP.e[k].key != key) {
        if (!SP.e[k].key || SP.e[k].seen < SP.e[old].seen) old = k;
        k++;
    }
    if (k == OSK_ARRAY_COUNT(SP.e)) {
        k = old;
        memset(&SP.e[k], 0, sizeof SP.e[k]);
        SP.e[k].key = key;
    }
    SP.e[k].seen = SP.frame;
    memcpy(SP.e[k].p, p, sizeof SP.e[k].p);
    return SP.e[k].known ? (u8)((u32)((1.f - SP.e[k].vis) * 15.f + 0.5f) * 17u) : 0;
}
static void sun_probe_frame(const OskFrameView *v, f32 dt) {
    if (!s_legacy_sunshade) return;
    const u32 n = OSK_ARRAY_COUNT(SP.e);
    SP.frame++;
    u32 cast = 0;
    for (u32 pass = 0; pass < 2 && !cast; pass++) /* a new one first */
        for (u32 i = 0; i < n && !cast; i++) {
            const u32 k = (SP.at + i) % n;
            if (!SP.e[k].key || SP.frame - SP.e[k].seen > 30u || (!pass && SP.e[k].known)) continue;
            OskRayHit hit;
            SP.e[k].to = v->interior || v->sun_dir[2] <= 0.02f || !A.col || !osk_collision_raycast(A.col, SP.e[k].p, v->sun_dir, 4096.f, &hit) ? 1.f : 0.f;
            if (!SP.e[k].known) SP.e[k].vis = SP.e[k].to;
            SP.e[k].known = 1;
            SP.at = k + 1;
            cast = 1;
        }
    for (u32 k = 0; k < n; k++) {
        const f32 d = SP.e[k].to - SP.e[k].vis, s = dt * 3.f;
        SP.e[k].vis += d > s ? s : d < -s ? -s : d;
    }
}

static f32 s_kill_at = 1e9f;
static void actors_frame(OskAppFrame *F, f32 dt) {
    if (!F) {
        char kv[16];
        s_kill_at = app_toggle_str("kill.txt", "OSK_KILL", kv, sizeof kv) ? (f32)atof(kv) : 1e9f;
        OskActorConfig ac;
        osk_actors_default_config(&ac);
        ac.data_root = A.cfg.data_root;
        ac.world_form_id = A.cfg.world_form_id;
        if (A.quality.actor_spawn_radius > 0.f) {
            ac.spawn_radius = A.quality.actor_spawn_radius;
            ac.despawn_radius = ac.spawn_radius + 1000.f;
        }
        ac.eager_sets = getenv("OSK_ACTOR_EAGER_SETS") != NULL; /* T-CHARS4 HOST: load + log every creature set at init */
        osk_actors_init(&ac);
        osk_actors_set_room_test(osk_world_room_visible_sphere);
        osk_particles_set_room_test(osk_world_room_visible_sphere);
        { /* Legacy per-actor binary sun probe: OFF by default (real-time shadow map + dynamic macro sunmap handle actors);
           * opt in via sunshade.txt=1 or OSK_ACTOR_SUN_ON=1. */
            char path[512];
            FILE *f;
            int on = s_legacy_sunshade;
            const char *ev = getenv("OSK_ACTOR_SUN_ON");
            if (ev && atoi(ev) != 0) on = 1;
            const char *eoff = getenv("OSK_ACTOR_SUN_OFF");
            if (eoff && atoi(eoff) != 0) on = 0;
            osk_actors_set_sun_probe(on);
            OSK_LOGI("app: legacy actor sun probe %s", on ? "on" : "OFF (dynamic shadows)");
            /* T-ACTLOD A/B: far-actor detail threshold in px (0 = off): ux0:data/opensk/actor_detail_px.txt, host OSK_ACTOR_DETAIL_PX */
            f32 dpx = 64.f;
            snprintf(path, sizeof path, "%sactor_detail_px.txt", osk_data_root());
            if ((f = fopen(path, "rb")) != NULL) { float x; if (fscanf(f, "%f", &x) == 1) dpx = x; fclose(f); }
            const char *dv = getenv("OSK_ACTOR_DETAIL_PX");
            if (dv && *dv) dpx = (f32)atof(dv);
            osk_actors_set_detail_px(dpx);
            OSK_LOGI("app: T-ACTLOD far-actor detail threshold %.0f px", (double)dpx);
        }
        return;
    }
    OSK_ZONE_BEGIN("actors");
    sun_probe_frame(&F->view, dt);
    if (A.env_ok) {
        osk_actors_set_game_time(A.env_state.hour, A.env_state.day); /* F4: day of week for schedules */
        osk_actors_set_game_hours((f32)A.env_state.day * 24.0f + A.env_state.hour); /* respawn timers (240h / 720h) */
    }
    if (app_skills()) osk_actors_set_player_level((u32)app_skills()->level);
    osk_actors_set_solid(scol_pending_cells() || SC.waiting || SC.inflight ? NULL : A.camera.mode == OSK_CAMERA_FREE ? A.camera.pos : A.player.pos);
    osk_actors_update(&F->view, A.camera.mode == OSK_CAMERA_FREE ? NULL : A.player.pos, A.col, dt);
    { /* capture aid: kill.txt / OSK_KILL = seconds into the game at which everyone about falls dead */
        static f32 t;
        const f32 was = t;
        t += dt;
        if (was < s_kill_at && t >= s_kill_at) {
            OskActorState as[64];
            const u32 n = osk_actors_list(as, 64);
            for (u32 i = 0; i < n; i++)
                if (!as[i].dead) osk_actors_command(as[i].ref_id, OSK_ACTOR_CMD_DIE), quest_on_kill(as[i].ref_id, 0x14u);
            OSK_LOGI("app: everyone about (%u) dies", (unsigned)n);
        }
    }
    osk_actors_build_draws(&F->view, &F->draws);
    if (F->draws.shadow_casters) osk_actors_build_shadow_casters(&F->view, F->view.shadow_radius, &F->draws);
    OSK_ZONE_END();
}

/* ------------------------------------------------------------------ player body, combat, HUD (Agent G1)
 * combat_init(): GMSTs + player gear/race from records.osk, body (player_body.c), NPC attack callback, HUD.
 * combat_filter_input(): masks sprint/movement for the player controller. combat_frame(): body pose + draws, player
 * combat state, NPC combatants (stats from NPC_/RACE/ATTA/WEAP on first sight), swing hit detection (blade sweep from
 * the 3rd-person WEAPON bone, swing-arc fallback), hostile chase/attack-back, HUD list. Optional autoplay
 * (<data_root>autocombat.txt, emulator captures): walks to the nearest actor and fights it. */
#define CB_FORM_IRON_SWORD 0x00012EB7u
#define CB_FORM_NORD_RACE 0x00013746u
static const u32 kPlayerArmor[] = {0x00012E49u /* iron cuirass */, 0x00012E46u /* gauntlets */, 0x00012E4Bu /* boots */,
                                   0x00012E4Du /* helmet */, 0x00012EB6u /* iron shield */};

static struct {
    int ok, autoplay;
    OskCombatGmst gmst;
    OskPlayerCombat pc;
    OskRecLookup npc, race, weap, armo, gmst_tab, strp, ammo, proj, atkd;
    u32 weapon_anim;     /* WEAP animation type of what is in hand */
    u32 ammo_form;       /* the arrows that go with it (0 none) */
    f32 ammo_damage;
    u64 arrow_mesh;      /* ... in flight */
    char ammo_name[44];
    u32 arrow_seed;
    OskHud hud;
    OskHudList list;
    OskHudMarker markers[OSK_HUD_MAX_MARKERS];
    char prompt[96], objective[96], enemy[48];
    u32 enemy_ref;
    f32 enemy_t, enemy_hp; /* seconds since the bar's target last lost health; its health then */
    f32 con_regen_base[7], con_regen_mod[7]; /* console setav / modav on the player's regen AVs (con_actor_value); base < -1e8 unset */
    OskCombatCapsule caps[64];
    u32 cap_ref[64], cap_n;
    OskCombatant *cap_cbt[64];
    u32 weapon_form, shield_form, offhand_form; /* what the player has in hand */
    u32 offhand_anim;
    s8 offhand_skill_av;
    f32 applied_vital_bonus[3]; /* tracked racial + blessing max H/M/S delta applied to CB.pc.av.base */
    f32 guard_cd;               /* cooldown between guard arrest prompts */
    u32 crime_seed;             /* deterministic PRNG for disease/jail/proc rolls */
    u8 was_drawn;               /* previous frame weapon_drawn state for yield detection */
    u32 snd_action; f32 snd_t; /* the player's move whose sounds have been made, and up to where */
    u32 ground_wait; u16 ground_mat;  /* what the player stands on */
    f32 clock;           /* seconds: what people say (cb_voices) */
    u8 by_arrow;         /* the blow being dealt is an arrow's */
    u32 hit_ammo;        /* .. of these (AMMO) */
    u32 bar_ref; /* whose health bar shows */
    f32 last_blow; /* what the player's last hit took */
    f32 weapon_stagger, offhand_stagger; /* WEAP stagger of what the player has in hand */
    u8 cap_dragon[64];   /* T-CHARS4: capsule i is a dragon (wider engage range) */
    u32 breath_hits;
    u8 swing_hit[64];
    u32 swing_ref[64], swing_n;
    f32 hilt_prev[3], tip_prev[3];
    int blade_prev, window_open, swing_power;
    u32 staff_ench;      /* T-QUEST8: enchantment of the staff in hand (ENCH, 0 = no staff) */
    u32 arc_tests;
    u32 kills, npc_hits;
    OskInput in;
    int have_in;
    f32 auto_t, auto_atk_t, auto_best, auto_stuck;
    u32 auto_ref, auto_skip[8], auto_skip_n;
    u32 frame;
    f32 detection;       /* sneak eye level (smoothed) */
    char location[48];   /* HUD: name of the player's current LCTN (top-right banner on change, as SetLocationName) */
    /* T-HUD2 providers */
    u8 weapon_ench;      /* equipped weapon has an EITM enchantment: right-hand charge meter (no charge model: full) */
    u8 stamina_flash;    /* sprint pressed with no stamina this frame (HUDMenu StartStaminaBlinking) */
    int hud_demo;        /* hud_demo.txt in the pak folder: scripted HUD element cycle over a black screen */
    f32 demo_t;
    u32 demo_cycle, cost_draws, cost_quads;
    f32 cost_fill;
    u32 cost_us, cost_us_max;
    /* T-SKILLS: skills the equipment trains (actor value indices, -1 none), skills revision applied to pc */
    s8 weapon_skill_av, armor_skill_av;
    f32 raw_armor_rating; /* unscaled ARMO sum before Heavy/Light Armor skill & Juggernaut/Agile Defender perks */
    f32 base_regen[3];    /* player race base regen rates before Recovery / Wind Walker perks */
    u8 full_light;        /* full light armour on (Wind Walker) */
    u32 skills_rev;
    f32 sneak_xp_t;      /* seconds sneaking unseen near an observer since the last Sneak use */
    f32 hud_fade; /* settings: 1 - HUD opacity */
    int no_crosshair, no_floats;
    int no_hud;          /* riding in the cart: messages only */
} CB;

/* Actors made at run time (summons, PlaceAtMe, quest-made aliases): engine/actor shows only a base with an 'NPCA' look
 * row and otherwise keeps the actor invisible. A base the converter never looked at (an NPC_ no ACHR places, which is
 * most of what levelled lists and conjuration give) borrows a look: first the nearest NPC_ up its TPLT chain that has
 * one (a template is what the converter resolves for every placed actor of that kind), else a baked NPC_ of the same
 * race and sex (the race's skeleton, skin and default outfit), else the base as it is ("no look, not shown", as before).
 * Resolved once per base (small cache), the race scan once per race and sex: nothing per frame. */
static u32 app_dynamic_look_base(u32 base) {
    enum { NCACHE = 64, NRACE = 32 };
    static struct { u32 base, look; } s_dyn[NCACHE];
    static struct { u32 race, sex, look; } s_race[NRACE];
    static u32 s_ndyn, s_nrace;
    if (!base || osk_actors_npc_look(base)) return base;
    for (u32 i = 0; i < s_ndyn && i < NCACHE; i++)
        if (s_dyn[i].base == base) return s_dyn[i].look;
    u32 look = 0, race = 0, sex = 0, id = base;
    OskRecNpc n;
    for (int depth = 0; depth < 8 && !look && CB.npc.ok && osk_rec_lookup_row(&CB.npc, id, &n, sizeof n); depth++) {
        if (!race) race = n.race, sex = n.acbs_flags & 1u;
        if (!n.template_form || n.template_form == id) break;
        id = n.template_form;
        if (osk_actors_npc_look(id)) look = id;
    }
    if (!look && race) {
        u32 k = 0;
        while (k < s_nrace && (s_race[k].race != race || s_race[k].sex != sex)) k++;
        if (k == s_nrace) {
            u32 pick = 0, any_sex = 0;
            for (u32 i = 0; CB.npc.ok && i < CB.npc.hdr.count && !pick; i++) {
                OskRecNpc r;
                if (!osk_rec_lookup_row_at(&CB.npc, i, &r, sizeof r) || r.race != race) continue;
                const u32 rid = CB.npc.keys[i];
                if (!osk_actors_npc_look(rid)) continue;
                const OskRecNpcLook *L = osk_actors_npc_look(rid);
                if (L->race != race) continue; /* its look came from a template of another race */
                if ((r.acbs_flags & 1u) == sex) pick = rid;
                else if (!any_sex) any_sex = rid;
            }
            if (!pick) pick = any_sex;
            if (s_nrace < NRACE) s_race[s_nrace].race = race, s_race[s_nrace].sex = sex, s_race[s_nrace++].look = pick;
            look = pick;
        } else look = s_race[k].look;
    }
    if (!look) look = base;
    const u32 slot = s_ndyn++ % NCACHE;
    s_dyn[slot].base = base, s_dyn[slot].look = look;
    if (look != base) OSK_LOGI("app: made actor base %08x has no look; shown as %08x (race %08x)", (unsigned)base, (unsigned)look, (unsigned)race);
    return look;
}
static void app_add_dynamic(u32 ref, u32 base) { osk_actors_add_dynamic(ref, app_dynamic_look_base(base)); }

static void cb_npc_hit_player(void *user, u32 ref);
static void cb_combat_event(void *user, u32 ref, u32 ev, u32 form, const f32 pos[3]);
static void cb_actor_event(void *user, u32 ref, const char *e, const f32 pos[3]);
static void cb_dragon(void *user, u32 ref, u32 ev, const f32 pos[3], const f32 dir[3]); /* T-CHARS4 */
static void cb_skill_notify(const char *text, const OskSkillEvent *e); /* T-SKILLS: HUD skill increase */
static int live_av_get(u32 actor, int av, int base, f32 *out);
static int live_av_set(u32 actor, int av, int op, f32 amount);
static void cb_apply_skills(void);
static const char *items_prompt(void);                              /* I1 (items section) */
static int activation_off(void);                                    /* scripts have turned it off (doors excepted) */
static int items_prompt_item(f32 *weight, s32 *value);              /* T-HUD2: the prompt names a world item */
static void hud_demo_apply(OskHudInput *hi, f32 dt);                /* T-HUD2 hud_demo.txt */
static void cb_magic_hit(u32 ref, u32 npc_id, const OskMagicHitEvent *e); /* M1 */
static void quest_hit(u32 victim, u32 by, u32 source, u32 projectile, u32 flags); /* OnHit on an actor, or the player */
static void quest_knocked(u32 actor, int state, f32 seconds);
static u32 s_script_caster;
static void script_spell_hit(u32 ref, u32 npc, const OskMagicHitEvent *e);
static void quest_on_cast(u32 spell);                                /* T-QUEST5: OnSpellCast on the player */
static void quest_on_effect(u32 ref, u32 spell, u32 mgef);          /* T-QUEST5: OnMagicEffectApply */
static void quest_on_equip_shout(u32 shout);                         /* T-QUEST5: OnObjectEquipped (voice) */
static int quest_shout_words(const u32 words[3]);                    /* T-QUEST5: unlocked words of a shout */
static int quest_shout_learned(const u32 words[3]);                  /* a word of it was taught, unlocked or not */
static u32 app_on_shout(u32 shout, u32 level, u32 spell, const f32 dir[3], u32 *reached, u32 cap); /* T-QUEST6 */
static void app_on_blast(const f32 pos[3], int area);
static int app_unlock_shout(u32 shout_form, const u32 words[3]);
static void app_magic_special(u32 target_ref, const OskMagicSpecialEvent *e);
static void app_on_ability_changed(u32 spell, int added);
static OskBlessings s_bless;
static OskCrimeSys s_crime;
static OskMountState s_mount;
static int s_mount_prev_cam;
static OskSitState s_sit;
static OskGrabState s_grab;
static OskDetectionTable s_detect_tbl;
static OskBrawl s_brawl;
static OskKillmoveCfg s_km_cfg;
static OskKillcam s_killcam;
static OskPerkOwner s_player_perks;
static OskPerkActive s_player_perk_act[450];
static u32 s_player_perk_ids[375];
static OskAvPool s_av_pool;
static OskAvNode s_av_nodes[256];
static OskAvStack s_player_av_stack;
static int s_perk_engine_ready;
static int s_god_mode;
static int s_no_clip;
static int s_ai_disabled;
static int s_combat_ai_disabled;
/* console switches and what scripts set for good (script_state_reset) */
static int s_immortal, s_undetected, s_menus_hidden, s_grass_hidden;
static int s_water_hidden, s_lod_hidden, s_trees_hidden, s_sky_hidden, s_borders; /* tws, tll, tt, ts, tb */
static struct { int what, slot; } s_sys_req; /* qqq, load: what only the program around the game can do */
static int s_no_report, s_no_fast_travel; /* Game.SetPlayerReportCrime(false), Game.EnableFastTravel(false) */
static f32 s_time_mult = 1.f;                    /* sgtm */
static int s_difficulty = -1;                    /* the setting's, -1 = none yet */
static struct { u32 stack; s32 value; int points; } s_gift; /* Actor.ShowGiftMenu that waits for the menu */
static struct { u32 cell, mask; f32 near, far, power, color[6]; } s_cell_fog; /* Cell.SetFog*: mask = 1 << OSK_QFOG_* */
static void quest_on_word_unlocked(u32 shout);
static void quest_on_effect_ex(u32 ref, u32 spell, u32 mgef, u32 caster, f32 duration, f32 magnitude);
static int app_magic_aim_ref(u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out);
static u32 app_magic_guide_path(const f32 from[3], f32 (*out)[3], u32 cap);
static u32 app_magic_actor_flags(u32 ref);
static f32 app_game_days_now(void) {
    return A.env_ok ? ((f32)A.env.day + (f32)A.env.hour / 24.f) : 0.f;
}
static int cb_fighting_dragon(void) {
    for (u32 i = 0; i < CB.cap_n; i++) {
        if (CB.cap_dragon[i]) {
            const OskCombatant *dc = osk_combatant_get(CB.cap_ref[i]);
            if (dc && !(dc->flags & OSK_CBT_F_DEAD) && (dc->flags & OSK_CBT_F_IN_COMBAT)) return 1;
        }
    }
    return 0;
}
/* What the player (or an NPC) conjured. Each is a dynamic actor of its own that its caster commands
 * (osk_quest_set_commander); the player's follows the player; it goes when its time is up, it dies, it is dispelled, a newer
 * one takes its place, or the NPC that conjured it dies. */
#define SUMMON_REF_BASE 0xFF800000u
#define SUMMON_FADE_OUT_S 1.5f /* fSummonedCreatureFadeOutSeconds */
#define SUMMON_FADE_IN_S 0.5f  /* [ASSUMED] */
#define SUMMON_MAX 8           /* those on their way out included */
typedef struct AppSummon {
    u32 ref, npc, spell, world, cell, serial;
    u32 owner;           /* who conjured it: 0x14 the player, else an NPC */
    f32 pos[3], heading; /* where it was put / last seen */
    f32 left, fade_out_t; /* seconds it stays; seconds of going */
    u8 place, fading, gone;
} AppSummon;
static struct {
    AppSummon e[SUMMON_MAX]; /* ref 0 = free */
    u32 gen, serial;         /* gen: the last ref handed out (never starts over in a session) */
    u8 dirty;
} s_summon;
static AppSummon *summon_find(u32 ref) {
    for (u32 i = 0; ref && i < SUMMON_MAX; i++)
        if (s_summon.e[i].ref == ref) return &s_summon.e[i];
    return NULL;
}
static void summon_reset(void);
static int s_world_sys_inited;
static void world_sys_ensure(void) {
    if (s_world_sys_inited) return;
    osk_blessings_init(&s_bless);
    osk_crime_init(&s_crime);
    osk_mount_init(&s_mount);
    osk_sit_init(&s_sit);
    osk_grab_init(&s_grab);
    osk_stealth_state_init(&s_detect_tbl);
    memset(&s_brawl, 0, sizeof s_brawl);
    memset(&s_killcam, 0, sizeof s_killcam);
    osk_combat_killmove_defaults(&s_km_cfg);
    osk_avpool_init(&s_av_pool, s_av_nodes, OSK_ARRAY_COUNT(s_av_nodes));
    osk_avs_init(&s_player_av_stack, 0x14u);
    s_world_sys_inited = 1;
}
static int read_book(u32 form);
static void quest_on_equip_item(u32 form);                           /* T-QUEST8 */
static void app_shout_tick(f32 dt);                                  /* T-QUEST6: Clear Skies timer */
static void quest_on_combat(u32 actor, int state);                   /* T-QUEST: NPC vs player combat state */
static u32 quest_markers(OskHudMarker *out, u32 cap);               /* Q3 */
static u32 quest_floats(const OskFrameView *v, OskHudFloat *out, u32 cap);
static int talk_prompt(char *out, u32 cap);

/* Capture spawn: "<data_root>autocombat.txt" may hold "X Y [heading_degrees [view]]" (Tamriel; ground snapped) so
 * emulator runs start next to a fight (e.g. "21300 -33600" = the wolf on the road north of Riverwood); view 3 = third
 * person from the start. Empty file = default spawn. Read before the player is created (osk_app_init). */
static u32 s_auto_weapon;
static int s_auto_view; /* survives combat_init's reset */
static void combat_spawn_load(OskAppConfig *cfg) {
    char path[512], buf[64];
    OskFile f;
    snprintf(path, sizeof path, "%sautocombat.txt", cfg->data_root ? cfg->data_root : "");
    if (osk_file_open(&f, path) != OSK_OK) return;
    s64 n = osk_file_read_at(&f, 0, buf, sizeof buf - 1);
    osk_file_close(&f);
    if (n <= 0) return;
    buf[n] = 0;
    float x, y, h = 0.f;
    int view = 1;
    unsigned arm = 0;
    int k = sscanf(buf, "%f %f %f %d %x", &x, &y, &h, &view, &arm); /* (the last: what to fight with, a WEAP form) */
    s_auto_weapon = arm;
    if (k < 2) return;
    s_auto_view = view;
    cfg->world_form_id = 0x3C;
    cfg->spawn[0] = x, cfg->spawn[1] = y, cfg->spawn[2] = -2e9f;
    if (k >= 3) cfg->spawn_heading = h * 3.14159265f / 180.f;
    cfg->free_camera = 0;
    OSK_LOGI("combat: autocombat spawn %.0f %.0f", (double)x, (double)y);
}

static int cb_dragon_landing(void *user, u32 ref, f32 out[3]);
static void combat_init(void) {
    memset(&CB, 0, sizeof CB);
    for (int k = 0; k < 7; k++) CB.con_regen_base[k] = -1e9f;
    osk_combat_gmst_defaults(&CB.gmst);
    osk_combat_killmove_defaults(&s_km_cfg);
    osk_combatants_reset();
    osk_pcombat_init(&CB.pc);
    {
        const OskArrowRecovery ar = {-1, -1, 0};
        osk_arrows_set_recovery(&ar);
        osk_arrows_seed((u32)(osk_time_us() ^ 0x517CC1B7u));
    }
    CB.weapon_form = CB_FORM_IRON_SWORD, CB.ground_mat = OSK_CSND_NONE;
    osk_strike_sounds_init();
    osk_actors_set_event_callback(cb_actor_event, NULL);
    osk_hud_init(&CB.hud);
    world_sys_ensure();
    /* records (records.osk + actor_records.osk are mounted by actors init) */
    if (osk_rec_lookup_open(&CB.gmst_tab, OSK_FOURCC('G', 'M', 'S', 'T'))) {
        for (u32 i = 0; i < osk_combat_gmst_count(); i++) {
            OskRecGmst g;
            const char *nm = osk_combat_gmst_name(i);
            if (osk_rec_lookup_row(&CB.gmst_tab, osk_rec_edid_hash(nm), &g, sizeof g))
                osk_combat_gmst_set(&CB.gmst, nm, g.type == 'f' ? g.v.f : (f32)g.v.i);
        }
        /* Load Crime, Pickpocket & GameSettings GMST overrides from Skyrim.esm (zero per-frame cost). */
        static const char *const kCrimeGmst[] = {
            "iCrimeGoldAttack", "iCrimeGoldEscape", "iCrimeGoldMinValue", "iCrimeGoldMurder",
            "iCrimeGoldPickpocket", "iCrimeGoldStealHorse", "iCrimeGoldTrespass", "iCrimeGoldWerewolf",
            "fCrimeGoldSteal", "fCrimeGoldSkillPenaltyMult", "fBribeBase", "fBribeMult",
            "fBribeScale", "fBribeCostCurve", "fBribeSpeechcraftMult",
            "fPickPocketMinChance", "fPickPocketMaxChance",
            "fPickPocketActorSkillBase", "fPickPocketActorSkillMult",
            "fPickPocketTargetSkillBase", "fPickPocketTargetSkillMult",
            "fPickPocketAmountBase", "fPickPocketAmountMult",
            "fPickPocketWeightBase", "fPickPocketWeightMult", "fPickPocketDetected"
        };
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kCrimeGmst); i++) {
            OskRecGmst g;
            if (osk_rec_lookup_row(&CB.gmst_tab, osk_rec_edid_hash(kCrimeGmst[i]), &g, sizeof g))
                osk_crime_gmst_set(&s_crime, kCrimeGmst[i], g.type == 'f' ? g.v.f : (f32)g.v.i);
        }
        for (u32 i = 0; ; i++) {
            const char *nm = osk_game_settings_gmst_name(i);
            if (!nm) break;
            OskRecGmst g;
            if (osk_rec_lookup_row(&CB.gmst_tab, osk_rec_edid_hash(nm), &g, sizeof g))
                osk_game_settings_set_gmst(&A.settings, nm, g.type == 'f' ? g.v.f : (f32)g.v.i);
        }
        static const char *const kStealthGmst[] = {
            "fSneakBaseValue", "fSneakSkillMult", "fSneakLightMult", "fSneakLightMoveMult",
            "fSneakSoundLosMult", "fSneakRunningMult", "fSneakSizeBase", "fSneakMaxDistance",
            "fSneakActionMult", "fSneakEquippedWeightBase", "fSneakEquippedWeightMult",
            "fSneakExteriorDistanceMult", "fSneakDistanceAttenuationExponent",
            "fDetectionViewCone", "fDetectionSneakLightMod", "fDetectionNightEyeBonus",
            /* not fSneakAlertMod / fSneakSleepMod: Skyrim.esm zeroes them, this score is tuned on the exe's 0.2 / -0.2 */
            "fSneakSoundsMult", "fSneakLightExteriorMult", "fSneakLightRunMult",
            "fDetectionActionTimer"
        };
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kStealthGmst); i++) {
            OskRecGmst g;
            if (osk_rec_lookup_row(&CB.gmst_tab, osk_rec_edid_hash(kStealthGmst[i]), &g, sizeof g))
                osk_stealth_gmst_set(&s_detect_tbl.gmst, kStealthGmst[i], g.type == 'f' ? g.v.f : (f32)g.v.i);
        }
        osk_rec_lookup_close(&CB.gmst_tab);
        if (s_difficulty >= 0) osk_combat_set_difficulty(s_difficulty, &CB.gmst);
    }
    /* Load FACT CRVA crime hold overrides from FACX table if present in records.osk. */
    for (int h = 0; h < OSK_HOLD_COUNT; h++) {
        const u32 ff = osk_crime_hold_faction((OskHold)h);
        const OskRecFacx *fx = ff ? osk_rec_facx(ff) : NULL;
        if (fx && fx->crva_size) {
            OskCrimeFactCrva crva;
            const OskCrimeFactCrva *def = osk_crime_hold_crva(&s_crime, (OskHold)h);
            if (def) crva = *def;
            else memset(&crva, 0, sizeof crva);
            crva.faction_form = ff;
            crva.arrest = fx->arrest;
            crva.attack_on_sight = fx->attack_on_sight;
            crva.murder = fx->murder;
            crva.assault = fx->assault;
            crva.trespass = fx->trespass;
            crva.pickpocket = fx->pickpocket;
            crva.steal_mult = fx->steal_mult > 0.f ? fx->steal_mult : crva.steal_mult;
            crva.escape = fx->escape;
            crva.werewolf = fx->werewolf;
            if (fx->jail_marker) crva.jail_door_ref = fx->jail_marker;
            if (fx->stolen_chest) crva.evidence_chest_ref = fx->stolen_chest;
            if (fx->player_chest) crva.belongings_chest_ref = fx->player_chest;
            osk_crime_register_faction_crva(&s_crime, (OskHold)h, &crva);
        }
    }
    osk_rec_lookup_open(&CB.npc, OSK_FOURCC('N', 'P', 'C', '_'));
    osk_rec_lookup_open(&CB.race, OSK_FOURCC('R', 'A', 'C', 'E'));
    osk_rec_lookup_open(&CB.weap, OSK_FOURCC('W', 'E', 'A', 'P'));
    osk_rec_lookup_open(&CB.armo, OSK_FOURCC('A', 'R', 'M', 'O'));
    osk_rec_lookup_open(&CB.strp, OSK_FOURCC('S', 'T', 'R', 'P'));
    osk_rec_lookup_open(&CB.ammo, OSK_FOURCC('A', 'M', 'M', 'O'));
    osk_rec_lookup_open(&CB.proj, OSK_FOURCC('P', 'R', 'O', 'J'));
    osk_rec_lookup_open(&CB.atkd, OSK_FOURCC('A', 'T', 'K', 'D'));
    OskPlayerCombat *pc = &CB.pc;
    OskRecWeap w;
    if (osk_rec_lookup_row(&CB.weap, CB_FORM_IRON_SWORD, &w, sizeof w)) {
        pc->weapon.weapon_damage = (f32)w.damage;
        pc->weapon_weight = w.item.weight;
        pc->weapon_reach = w.reach > 0.f ? w.reach : 1.f;
    }
    pc->equip_weight = pc->weapon_weight;
    pc->def.armor_rating = 0.f;
    pc->def.armor_pieces = 0;
    for (u32 i = 0; i < sizeof kPlayerArmor / sizeof kPlayerArmor[0]; i++) {
        OskRecArmo a;
        if (!osk_rec_lookup_row(&CB.armo, kPlayerArmor[i], &a, sizeof a)) continue;
        pc->def.armor_rating += a.armor_rating;
        pc->def.armor_pieces++;
        pc->equip_weight += a.item.weight;
    }
    if (!pc->def.armor_pieces) pc->def.armor_rating = 25.f + 10.f + 10.f + 15.f + 20.f, pc->def.armor_pieces = 5; /* iron set, UESP */
    CB.raw_armor_rating = pc->def.armor_rating;
    OskRecRace r;
    const OskCgLook *init_look = osk_app_player_look();
    const u32 init_race = init_look && init_look->race ? init_look->race : CB_FORM_NORD_RACE;
    if (osk_rec_lookup_row(&CB.race, init_race, &r, sizeof r) || osk_rec_lookup_row(&CB.race, CB_FORM_NORD_RACE, &r, sizeof r)) {
        if (r.regen_health > 0.f) pc->av.rate[0] = r.regen_health;
        if (r.regen_magicka > 0.f) pc->av.rate[1] = r.regen_magicka;
        if (r.regen_stamina > 0.f) pc->av.rate[2] = r.regen_stamina;
    }
    memcpy(CB.base_regen, pc->av.rate, sizeof CB.base_regen);
    { /* T-SKILLS: the player's skills (engine/game/skills.h): 15 + the race's RACE skill boosts, progression, saves */
        app_skills_init(CB_FORM_NORD_RACE, cb_skill_notify);
        if (init_look && init_look->race) app_skills_set_race(init_look->race);
        app_skills_live_av((AppLiveAvFns){live_av_get, live_av_set});
        app_skills_quest_hook(osk_quest_app_sys());
        CB.weapon_skill_av = OSK_AV_ONE_HANDED;
        CB.armor_skill_av = OSK_AV_HEAVY_ARMOR; /* the iron set */
        cb_apply_skills();
    }
    OskBodyConfig bc;
    osk_body_default_config(&bc);
    bc.data_root = A.cfg.data_root;
    osk_body_init(&bc);
    osk_actors_set_attack_callback(cb_npc_hit_player, NULL);
    osk_actors_set_door_callback(cb_hunt_door, NULL);
    osk_actors_set_combat_event_callback(cb_combat_event, NULL);
    osk_actors_set_dragon_callback(cb_dragon, NULL);
    osk_actors_set_dragon_landing_fn(cb_dragon_landing, NULL);
    char path[512], buf[64];
    OskFile f;
    snprintf(path, sizeof path, "%sautocombat.txt", A.cfg.data_root);
    if (osk_file_open(&f, path) == OSK_OK) {
        s64 n = osk_file_read_at(&f, 0, buf, sizeof buf - 1);
        osk_file_close(&f);
        CB.autoplay = n >= 0 ? 1 : 0;
    }
#if defined(OSK_HOST)
    if (getenv("OSK_AUTOCOMBAT")) CB.autoplay = 1;
#endif
    {   /* M1 magic (engine/app/app_magic.c): spells + shout; automagic.txt implies combat autoplay */
        const OskCgLook *mlook = osk_app_player_look();
        world_sys_ensure();
        AppMagicInit mi = {A.cfg.data_root, A.cfg.gpu, &CB.pc.av, mlook && mlook->race ? mlook->race : CB_FORM_NORD_RACE,
                           A.audio_ok, cb_magic_hit, quest_on_cast, quest_on_effect, quest_on_equip_shout,
                           quest_shout_words, app_on_shout, osk_app_has_perk, app_unlock_shout, app_magic_special,
                           app_on_ability_changed, osk_ui_notice, app_magic_aim_ref, app_magic_guide_path, app_magic_actor_flags, app_on_blast, quest_shout_learned,
                           quest_on_word_unlocked, quest_on_effect_ex};
        app_magic_init(&mi);
        osk_ui_set_book_hook(read_book);
        osk_ui_set_equip_hook(quest_on_equip_item); /* T-QUEST8 */
        if (app_magic_autoplay()) CB.autoplay = 1;
    }
    if (CB.autoplay) OSK_LOGI("combat: autoplay on");
    snprintf(path, sizeof path, "%shud_demo.txt", A.cfg.data_root); /* T-HUD2 capture aid */
    if (osk_file_open(&f, path) == OSK_OK) {
        osk_file_close(&f);
        CB.hud_demo = 1;
        CB.demo_t = -1e-3f; /* the first frame crosses t = 0: cycle 0 gets its start events */
        OSK_LOGI("hud_demo: on (HUD element cycle over a black screen)");
    }
    /* Vita combat mapping (main_vita.c header): L/R are block/attack, so sprint moves to CIRCLE (hold) and the 1st/3rd
     * person toggle to d-pad LEFT (SELECT stays free camera). CIRCLE also leaves dialogue (Q2); player input is masked
     * while talking (combat_filter_input). */
    A.settings.btn_sprint = OSK_BTN_CIRCLE;
    A.settings.btn_view = OSK_BTN_LEFT | OSK_BTN_EXT_R3;
    CB.ok = 1;
    OSK_LOGI("combat: %u GMSTs from records, sword dmg %.0f w %.1f reach %.2f, armour %.0f (%u pcs, %.0f%% reduction), "
             "one-handed %.0f block %.0f, regen %.1f/%.1f/%.1f %%/s, power attack %.0f stamina, sprint %.1f/s",
             CB.gmst.loaded, (double)pc->weapon.weapon_damage, (double)pc->weapon_weight, (double)pc->weapon_reach,
             (double)pc->def.armor_rating, pc->def.armor_pieces,
             (double)(100.f * osk_combat_armor_reduction(pc->def.armor_rating, pc->def.armor_pieces, &CB.gmst)),
             (double)pc->weapon.skill, (double)pc->def.block_skill, (double)pc->av.rate[0], (double)pc->av.rate[1],
             (double)pc->av.rate[2], (double)osk_combat_power_attack_cost(pc->weapon_weight, &CB.gmst),
             (double)osk_combat_sprint_drain(pc->equip_weight, &CB.gmst));
}

/* T-SKILLS: a skill increase -> the HUD skill notification (title, level meter from start to end, LEVEL UP at 1) */
static void cb_skill_notify(const char *text, const OskSkillEvent *e) {
    osk_stat_add("Skill Increases", 1);
    osk_hud_skill_update(&CB.hud, text, e->char_level, e->meter_start, e->meter_end);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && e) osk_quest_story_skill_up(qs, e->skill + 6);
}

/* T-SKILLS: combat reads the player's skills (weapon skill of the equipped weapon, Block). Called when the skills
 * revision or the equipment changes (no per-frame work beyond one compare). */
static int cb_has_perk(void *u, u32 perk) {
    (void)u;
    return osk_app_has_perk(perk);
}
static int app_unlock_shout(u32 shout_form, const u32 words[3]) {
    (void)shout_form;
    OskQuestSys *qs = osk_quest_app_sys();
    OskPlayerSkills *sk = app_skills();
    if (!qs || !sk || sk->dragon_souls == 0) return 0;
    for (int i = 0; i < 3; i++) {
        if (!words[i]) break;
        const u32 st = osk_quest_word_state(qs, words[i]);
        if ((st & OSK_QWORD_LEARNED) && !(st & OSK_QWORD_UNLOCKED)) {
            osk_quest_set_word_state(qs, words[i], OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED);
            sk->dragon_souls--;
            osk_hud_message(&CB.hud, "Word of Power Unlocked");
            return 1;
        }
    }
    return 0;
}

static void app_decal_push(const f32 pos[3], const f32 normal[3], f32 size, const f32 color[4], f32 life) {
    if (A.frame.decal_add_count >= 8) return;
    OskAppDecal *d = &A.frame.decal_adds[A.frame.decal_add_count++];
    memcpy(d->pos, pos, 12);
    memcpy(d->normal, normal, 12);
    d->size = size;
    d->angle = (f32)(A.frame_index & 255u) * 0.02454f;
    memcpy(d->color, color, 16);
    d->life = life;
}

static int q3_ground(void *user, f32 x, f32 y, f32 z_hint, u32 world, u32 cell, f32 *z);
/* The console's tws, tll, tt, ts, tb: what is left out of the world's draws (nothing of actors or the player is in them yet),
 * and for what the renderer draws by itself OskAppFrame.hidden. */
static void scene_switches(OskAppFrame *F) {
    F->hidden = (s_water_hidden ? OSK_APP_HIDE_WATER : 0u) | (s_lod_hidden ? OSK_APP_HIDE_LOD | OSK_APP_HIDE_TREE_LOD : 0u) |
                (s_trees_hidden ? OSK_APP_HIDE_TREE_LOD : 0u) | (s_sky_hidden ? OSK_APP_HIDE_SKY : 0u);
    if (s_sky_hidden) F->sky_cloud_count = 0, F->sky_static_count = 0, memset(&F->sky_night, 0, sizeof F->sky_night);
    if (s_water_hidden || s_lod_hidden || s_trees_hidden) {
        const OskWorldCell *cells[64];
        const u32 nc = s_trees_hidden ? osk_world_ready_cells(cells, 64) : 0;
        u32 n = 0;
        for (u32 i = 0; i < F->draws.count; i++) {
            const OskDrawItem *it = &F->draws.items[i];
            int out = (s_water_hidden && it->pass == OSK_PASS_WATER) || (s_lod_hidden && it->lod);
            for (u32 k = 0; !out && it->world && k < nc; k++) { /* a placed thing's draw points at its own matrix */
                const u8 *w = (const u8 *)it->world, *r = (const u8 *)cells[k]->refs;
                if (w < r || w >= r + (size_t)cells[k]->ref_count * sizeof(OskCellRef)) continue;
                out = (cells[k]->refs[(size_t)(w - r) / sizeof(OskCellRef)].flags & OSK_REFF_FLORA) != 0;
                break;
            }
            if (!out) { if (n != i) F->draws.items[n] = *it; n++; }
        }
        F->draws.count = n;
    }
    if (s_borders && !DR.interior) { /* the edges of the cell the player is in, a few posts of them each frame */
        static u32 at;
        static const f32 up[3] = {0.f, 0.f, 1.f}, col[4] = {1.f, 0.9f, 0.1f, 1.f};
        const f32 x0 = floorf(A.player.pos[0] / OSK_CELL_SIZE) * OSK_CELL_SIZE, y0 = floorf(A.player.pos[1] / OSK_CELL_SIZE) * OSK_CELL_SIZE;
        for (u32 k = 0; k < 4; k++, at = (at + 1u) % 64u) {
            const f32 along = (f32)(at & 15u) * (OSK_CELL_SIZE / 16.f), far_ = at & 16u ? OSK_CELL_SIZE : 0.f;
            f32 p[3] = {x0 + (at & 32u ? far_ : along), y0 + (at & 32u ? along : far_), 0.f}, nrm[3];
            if (osk_collision_terrain_height(A.col, p[0], p[1], &p[2], nrm)) app_decal_push(p, up, 24.f, col, 1.f);
        }
    }
}
static f32 qcb_perk_entry(void *user, u32 actor, int entry, u32 target, f32 value);
/* How actors look by what they are: a ghost's or a conjured creature's abilities make it see-through and put a film of light
 * over it. Looked up once per actor, when it is first there; what scripts do to it later comes with OSK_QDO_ALPHA. */
static struct { u32 ref[128]; u32 n, at; f32 player; } s_looks = {.player = 1.f};
static void looks_forget(u32 ref) {
    for (u32 i = 0; i < s_looks.n; i++) if (s_looks.ref[i] == ref) s_looks.ref[i] = 0;
}
static void looks_reset(void) {
    memset(&s_looks, 0, sizeof s_looks);
    s_looks.player = 1.f;
    osk_actors_clear_looks();
}
static void looks_tick(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || (A.frame_index % 5u) != 0) return;
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    for (u32 i = 0, done = 0; i < n && done < 4; i++) {
        u32 k = 0;
        while (k < s_looks.n && s_looks.ref[k] != as[i].ref_id) k++;
        if (k < s_looks.n) continue;
        done++;
        if (s_looks.n < OSK_ARRAY_COUNT(s_looks.ref)) s_looks.ref[s_looks.n++] = as[i].ref_id;
        else s_looks.ref[s_looks.at++ % OSK_ARRAY_COUNT(s_looks.ref)] = as[i].ref_id;
        if ((as[i].ref_id & 0xFFFF0000u) != SUMMON_REF_BASE) { /* (those numbers are used again by another session) */
            const f32 al = osk_quest_actor_alpha(qs, as[i].ref_id);
            if (al < 1.f) osk_actors_set_alpha(as[i].ref_id, al, 0.f);
        }
        const u32 sh = osk_quest_actor_visual_abilities(qs, as[i].ref_id, as[i].npc_id);
        const OskRecEfsh *e = sh ? osk_rec_efsh(sh) : NULL;
        if (!e) continue;
        const u8 *ec = e->d.edge_color, *fc = e->d.fill_color;
        u8 glow[3];
        for (int c = 0; c < 3; c++) glow[c] = ec[c] > fc[c] ? ec[c] : fc[c];
        osk_actors_set_glow(as[i].ref_id, glow);
        OSK_LOGI("app: %08x (npc %08x) wears shader %08x (%u %u %u)", (unsigned)as[i].ref_id, (unsigned)as[i].npc_id, (unsigned)sh, glow[0], glow[1], glow[2]);
    }
}
static void summon_drop(AppSummon *m) { /* out of the world. The actor goes some frames later: until then it is still the player's */
    osk_actors_follower_cmd(m->ref, OSK_FOLLOW_CMD_DISMISS);
    m->fading = m->gone = 1;
    s_summon.dirty = 1;
}
int osk_app_player_summon(u32 i, u32 *spell, f32 *left) {
    for (u32 k = 0; k < SUMMON_MAX; k++) {
        const AppSummon *m = &s_summon.e[k];
        if (!m->ref || m->fading || m->owner != 0x14u || i--) continue;
        *spell = m->spell, *left = m->left;
        return 1;
    }
    return 0;
}
static void summon_free(AppSummon *m) {
    looks_forget(m->ref);
    osk_actors_set_presence(m->ref, 1.f, 0.f);
    osk_actors_set_glow(m->ref, NULL);
    osk_actors_set_alpha(m->ref, 1.f, 0.f);
    memset(m, 0, sizeof *m);
}
static void summon_fade(AppSummon *m) {
    if (!m->ref || m->fading) return;
    m->fading = 1;
    m->fade_out_t = SUMMON_FADE_OUT_S;
    osk_actors_set_presence(m->ref, 0.f, SUMMON_FADE_OUT_S);
}
static void summon_reset(void) { /* a new game, a loaded save */
    for (u32 i = 0; i < SUMMON_MAX; i++)
        if (s_summon.e[i].ref) summon_drop(&s_summon.e[i]), summon_free(&s_summon.e[i]);
    if (osk_quest_app_sys()) osk_quest_release_commanded(osk_quest_app_sys(), 0x14u);
    looks_reset();
}
static void summon_tick(f32 dt) {
    if (dt <= 0.f) return;
    for (u32 i = 0; i < SUMMON_MAX; i++) {
        AppSummon *m = &s_summon.e[i];
        if (!m->ref) continue;
        OskActorState as;
        const int here = osk_actors_get_loaded(m->ref, &as);
        if (m->gone) {
            if (here) continue;
            if (osk_quest_app_sys()) osk_quest_set_commander(osk_quest_app_sys(), m->ref, 0);
            summon_free(m);
            continue;
        }
        if (DR.phase == OSK_APP_TRANSITION_NONE && here) { /* it comes back where it was last, not where it was conjured */
            memcpy(m->pos, as.pos, sizeof m->pos);
            m->heading = as.heading;
            m->world = DR.interior ? 0 : DR.cur_world;
            m->cell = DR.interior ? DR.interior_cell : 0;
        }
        OskCombatant *c = osk_combatant_get(m->ref);
        if (!m->fading && ((m->left -= dt) <= 0.f || (c && (c->flags & OSK_CBT_F_DEAD)))) summon_fade(m);
        if (m->owner != 0x14u && !m->fading) { /* an NPC's: it fights whom its caster fights, and goes when the caster dies */
            const OskCombatant *o = osk_combatant_get(m->owner);
            if (!o || (o->flags & OSK_CBT_F_DEAD)) summon_fade(m);
            else if (c) {
                c->flags |= o->flags & (u32)(OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT);
                if (o->foe && !c->foe) c->foe = o->foe;
            }
        }
        if (m->fading && (m->fade_out_t -= dt) <= 0.f) summon_drop(m);
    }
}
/* How many the player may have at once: one, more with perks (Twin Souls: Modify Commanded Actor Limit). */
static u32 summon_limit(u32 spell) {
    const f32 n = qcb_perk_entry(NULL, 0x14u, OSK_EP_MODIFY_COMMANDED_ACTOR_LIMIT, spell, 1.f);
    return n < 1.f ? 1u : n > (f32)(SUMMON_MAX - 2) ? (u32)(SUMMON_MAX - 2) : (u32)(n + 0.5f);
}
static void summon_conjure(const OskMagicSpecialEvent *e) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!e->assoc) { OSK_LOGW("app: spell %08x conjures nobody (its effect names no actor)", (unsigned)e->spell); return; }
    const u32 owner = e->caster ? e->caster : 0x14u;
    f32 opos[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2]}, ohead = A.player.heading;
    if (owner != 0x14u && !osk_actors_position(owner, opos, &ohead)) return;
    const u32 limit = owner == 0x14u ? summon_limit(e->spell) : 1u; /* an NPC: one (no Twin Souls) */
    for (;;) { /* the oldest makes room */
        AppSummon *old = NULL;
        u32 n = 0;
        for (u32 i = 0; i < SUMMON_MAX; i++) {
            AppSummon *m = &s_summon.e[i];
            if (!m->ref || m->fading || m->owner != owner) continue;
            n++;
            if (!old || (s32)(m->serial - old->serial) < 0) old = m;
        }
        if (n < limit) break;
        summon_fade(old);
    }
    AppSummon *m = NULL;
    for (u32 i = 0; i < SUMMON_MAX && !m; i++)
        if (!s_summon.e[i].ref) m = &s_summon.e[i];
    for (u32 i = 0; i < SUMMON_MAX && !m; i++)
        if (s_summon.e[i].fading) { m = &s_summon.e[i]; summon_drop(m), summon_free(m); } /* (it stays the player's until the next load) */
    for (u32 i = 0; i < SUMMON_MAX && !m && owner == 0x14u; i++) /* the player's before an NPC's */
        if (s_summon.e[i].owner != 0x14u) { m = &s_summon.e[i]; summon_drop(m), summon_free(m); }
    if (!m) return;
    u32 ref;
    do ref = SUMMON_REF_BASE | (++s_summon.gen & 0xFFFFu); /* not one that a loaded save has dead */
    while (osk_actors_is_dead(ref) || (qs && osk_quest_ref_dead(qs, ref)));
    memset(m, 0, sizeof *m);
    m->ref = ref;
    m->owner = owner;
    m->npc = e->assoc;
    m->spell = e->spell;
    m->serial = ++s_summon.serial;
    m->left = e->duration > 0.f ? e->duration : 60.f;
    m->place = 1;
    if (fabsf(e->pos[0]) + fabsf(e->pos[1]) + fabsf(e->pos[2]) > 1.f) memcpy(m->pos, e->pos, 12);
    else {
        m->pos[0] = opos[0] + sinf(ohead) * 140.f;
        m->pos[1] = opos[1] + cosf(ohead) * 140.f;
        m->pos[2] = opos[2];
    }
    m->world = DR.interior ? 0 : DR.cur_world;
    m->cell = DR.interior ? DR.interior_cell : 0;
    f32 gz = m->pos[2];
    if (!DR.interior && q3_ground(NULL, m->pos[0], m->pos[1], m->pos[2] + 32.f, m->world, 0, &gz)) m->pos[2] = gz;
    m->heading = ohead;
    if (qs) osk_quest_set_commander(qs, ref, owner);
    osk_actors_set_presence(ref, 0.f, 0.f); /* it takes shape */
    osk_actors_set_presence(ref, 1.f, SUMMON_FADE_IN_S);
    osk_actors_add_dynamic(ref, m->npc);
    if (owner == 0x14u) osk_actors_follower_cmd(ref, OSK_FOLLOW_CMD_FOLLOW);
    s_summon.dirty = 1;
    OSK_LOGI("app: %08x conjures %08x (npc %08x, %.0f s) at %.0f %.0f %.0f", (unsigned)owner, (unsigned)ref, (unsigned)m->npc, (double)m->left,
             (double)m->pos[0], (double)m->pos[1], (double)m->pos[2]);
}
/* Calm from now on: nothing it was fighting is remembered. */
static void cb_calm(u32 ref) {
    OskCombatant *c = osk_combatant_get(ref);
    if (!c) return;
    c->flags &= ~(u32)(OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT);
    c->foe = 0;
}
static void app_magic_special(u32 target_ref, const OskMagicSpecialEvent *e) {
    if (!e) return;
    OskQuestSys *qs = osk_quest_app_sys();
    if (e->kind == OSK_MSPEC_PARALYZE && e->active && target_ref) {
        OskCombatant *pc = osk_combatant_get(target_ref);
        if (pc) pc->paralyze_t = fmaxf(pc->paralyze_t, e->duration > 0.f ? e->duration : 3.f);
        osk_actors_command(target_ref, OSK_ACTOR_CMD_STAGGER);
    } else if (e->kind == OSK_MSPEC_CURE && e->active && target_ref == 0 && e->archetype == OSK_MGEF_ARCH_CURE_DISEASE) {
        world_sys_ensure();
        if (osk_blessings_cure_diseases(&s_bless) > 0) {
            if (qs) osk_quest_story_cure(qs, 0);
            osk_ui_notice("All diseases cured.");
            if (CB.ok) cb_apply_skills();
        }
    } else if (e->kind == OSK_MSPEC_DISARM && e->active && target_ref) {
        osk_actors_command(target_ref, OSK_ACTOR_CMD_STAGGER);
        osk_ui_notice("Target disarmed!");
    } else if (e->kind == OSK_MSPEC_COMMAND && target_ref && !e->caster) { /* obeys the player while it lasts */
        if (qs) osk_quest_set_commander(qs, target_ref, e->active ? 0x14u : 0u);
        osk_actors_follower_cmd(target_ref, e->active ? OSK_FOLLOW_CMD_FOLLOW : OSK_FOLLOW_CMD_DISMISS);
        cb_calm(target_ref);
    } else if (e->kind == OSK_MSPEC_BANISH && e->active && summon_find(target_ref)) {
        summon_fade(summon_find(target_ref));
    } else if ((e->kind == OSK_MSPEC_LOCK || e->kind == OSK_MSPEC_OPEN) && e->active && target_ref) {
        lock_set(target_ref, e->kind == OSK_MSPEC_LOCK ? 1 : -1);
        if (e->kind == OSK_MSPEC_OPEN) osk_ui_notice("Unlocked.");
    } else if (e->kind == OSK_MSPEC_TELEKINESIS) {
        world_sys_ensure();
        if (e->active && target_ref) {
            osk_grab_start_telekinesis(&s_grab, target_ref, e->pos, 10.f, e->area > 20.f ? e->area : 120.f);
        } else {
            f32 vel[3] = {0, 0, 0};
            osk_grab_release(&s_grab, e->speed, vel);
        }
    } else if (e->kind == OSK_MSPEC_GRAB_ACTOR && target_ref) {
        f32 gpos[3] = {0, 0, 0};
        if (e->active) {
            if (app_magic_state() && osk_magic_grip(app_magic_state(), gpos) == target_ref)
                osk_actors_command(target_ref, OSK_ACTOR_CMD_STAGGER);
        } else {
            const f32 imp[3] = {e->dir[0] * e->speed, e->dir[1] * e->speed, e->dir[2] * e->speed + 80.f};
            if (osk_actors_knockdown(target_ref, imp, 2.0f)) quest_knocked(target_ref, OSK_QKNOCK_EXPLODE, 2.f);
            OskCombatant *tc = osk_combatant_get(target_ref);
            if (tc && !(tc->flags & OSK_CBT_F_DEAD) && e->damage > 0.f) {
                tc->av.cur[0] = fmaxf((tc->flags & OSK_CBT_F_ESSENTIAL) ? 1.f : 0.f, tc->av.cur[0] - e->damage);
            }
        }
    } else if (e->kind == OSK_MSPEC_WEREWOLF_FEED && e->active) {
        world_sys_ensure();
        f32 heal = 0.f;
        if (osk_blessings_beast_feed_corpse(&s_bless, 1, 0, &heal)) {
            if (heal > 0.f) CB.pc.av.cur[0] = fminf(CB.pc.av.base[0], CB.pc.av.cur[0] + heal);
            osk_ui_notice("You feed on the corpse.");
        }
    } else if (e->kind == OSK_MSPEC_WEREWOLF) {
        world_sys_ensure();
        if (e->active) {
            osk_blessings_beast_form_start(&s_bless);
            app_chargen_set_creature_form(OSK_CG_FORM_WEREWOLF);
        } else {
            osk_blessings_beast_form_end(&s_bless);
            app_chargen_set_creature_form(s_bless.vampire_stage ? OSK_CG_FORM_VAMPIRE : OSK_CG_FORM_NORMAL);
        }
        app_magic_sync_afflictions(&s_bless);
        if (CB.ok) cb_apply_skills();
    } else if (e->kind == OSK_MSPEC_VAMPIRE_LORD) {
        world_sys_ensure();
        if (e->active) {
            osk_blessings_lord_start(&s_bless);
            app_chargen_set_creature_form(OSK_CG_FORM_VAMPIRE);
        } else {
            osk_blessings_lord_end(&s_bless);
            app_chargen_set_creature_form(s_bless.vampire_stage ? OSK_CG_FORM_VAMPIRE : OSK_CG_FORM_NORMAL);
        }
        app_magic_sync_afflictions(&s_bless);
        if (CB.ok) cb_apply_skills();
    } else if (e->kind == OSK_MSPEC_DISINTEGRATE && e->active && target_ref) {
        if (qs) osk_quest_set_actor_state(qs, target_ref, OSK_QAS_ASH_PILE, 1);
    } else if (e->kind == OSK_MSPEC_SPAWN_REF && e->active && e->assoc) {
        if (qs) osk_quest_spawn(qs, e->assoc, e->pos, A.player.heading, e->caster ? e->caster : 0x14u);
    } else if (e->kind == OSK_MSPEC_HAZARD && e->active) {
        const f32 up[3] = {0.f, 0.f, 1.f}, col[4] = {0.9f, 0.45f, 0.1f, 0.7f};
        app_decal_push(e->pos, up, e->area > 20.f ? fminf(e->area * 0.4f, 64.f) : 28.f, col, e->duration > 1.f ? e->duration : 12.f);
    } else if (e->kind == OSK_MSPEC_SUMMON) {
        const u32 owner = e->caster ? e->caster : 0x14u;
        if (e->active) summon_conjure(e);
        else
            for (u32 i = 0; i < SUMMON_MAX; i++) /* the effect ended (time, dispel): what that spell brought */
                if (s_summon.e[i].ref && s_summon.e[i].spell == e->spell && s_summon.e[i].owner == owner) summon_fade(&s_summon.e[i]);
    }
}

static void app_on_ability_changed(u32 spell, int added) {
    world_sys_ensure();
    if (added) {
        const OskStandingStone st = osk_blessings_stone_from_form(spell);
        if (st != OSK_STONE_NONE) osk_blessings_activate_stone(&s_bless, st);
        const OskShrineDivine sh = osk_blessings_shrine_from_form(spell);
        if (sh != OSK_SHRINE_NONE) osk_blessings_activate_shrine(&s_bless, sh);
        if (spell == OSK_LYCAN_POWER_BEAST) osk_blessings_set_werewolf(&s_bless, 1);
        if (osk_blessings_disease_def(spell))
            osk_blessings_contract_form(&s_bless, spell, 0.f, 0.f);
    }
    if (app_skills()) osk_blessings_sync_skills(&s_bless, app_skills());
    if (CB.ok) cb_apply_skills();
}

static u32 app_prng_next(void) {
    CB.crime_seed = CB.crime_seed ? CB.crime_seed * 1664525u + 1013904223u : (u32)(A.frame_index * 2654435761u + 0x9E3779B9u);
    return CB.crime_seed;
}

/* Derives a non-zero armor set tag (1..255) from the armor material/set name prefix so Matching Set works. */
static u8 cb_armor_set_tag(const OskItemInfo *it, u32 base_form) {
    if (it && it->name[0]) {
        const char *s = it->name;
        while (*s == ' ') s++;
        /* Normalize common 2-word set prefixes like "Steel Plate", "Ancient Nord", "Thieves Guild", "Dark Brotherhood". */
        u32 h = 2166136261u;
        int spaces = 0;
        for (const char *p = s; *p && *p != '('; p++) {
            char c = *p;
            if (c == ' ') {
                /* Stop at first word unless second word is part of a compound set name (Plate/Nord/Guild/Elven/Scale). */
                const char *nx = p + 1;
                if (spaces == 0 && (!strncmp(nx, "Plate", 5) || !strncmp(nx, "Nord", 4) || !strncmp(nx, "Guild", 5) ||
                                    !strncmp(nx, "Brotherhood", 11) || !strncmp(nx, "Guard", 5) || !strncmp(nx, "Mage", 4))) {
                    spaces++;
                } else {
                    break;
                }
            }
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            h = (h ^ (u8)c) * 16777619u;
        }
        return (u8)((h % 255u) + 1u);
    }
    return base_form ? (u8)((base_form % 255u) + 1u) : 0u;
}

static OskHold app_hold_from_name(const char *loc) {
    if (!loc || !loc[0]) return OSK_HOLD_COUNT;
    if (strstr(loc, "Solitude") || strstr(loc, "Haafingar")) return OSK_HOLD_HAAFINGAR;
    if (strstr(loc, "Windhelm") || strstr(loc, "Eastmarch")) return OSK_HOLD_EASTMARCH;
    if (strstr(loc, "Markarth") || strstr(loc, "Reach")) return OSK_HOLD_REACH;
    if (strstr(loc, "Riften") || strstr(loc, "Rift")) return OSK_HOLD_RIFT;
    if (strstr(loc, "Winterhold")) return OSK_HOLD_WINTERHOLD;
    if (strstr(loc, "Dawnstar") || strstr(loc, "Pale")) return OSK_HOLD_PALE;
    if (strstr(loc, "Morthal") || strstr(loc, "Hjaalmarch")) return OSK_HOLD_HJAALMARCH;
    if (strstr(loc, "Falkreath") || strstr(loc, "Helgen")) return OSK_HOLD_FALKREATH;
    if (strstr(loc, "Whiterun") || strstr(loc, "Riverwood") || strstr(loc, "Rorikstead")) return OSK_HOLD_WHITERUN;
    return OSK_HOLD_COUNT;
}
static OskHold app_current_hold(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        const void *lctn = osk_quest_tables(qs)->lctn;
        u32 loc = osk_quest_player_location(qs);
        for (int depth = 0; loc && lctn && depth < 8; depth++) {
            const char *lnm = osk_quest_location_name(qs, loc);
            const OskHold h = app_hold_from_name(lnm);
            if (h < OSK_HOLD_COUNT) return h;
            const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(lctn, loc);
            if (!l || l->parent == loc) break;
            loc = l->parent;
        }
    }
    const OskHold h = app_hold_from_name(CB.location);
    return h < OSK_HOLD_COUNT ? h : OSK_HOLD_WHITERUN;
}

static int app_stealth_los(void *u, const f32 from[3], const f32 to[3]);
static void cb_angers(OskCombatant *c);

/* Finds up to `cap` nearby living non-hostile witnesses (plus `victim_ref` if alive). */
static u32 app_crime_find_witnesses(u32 victim_ref, u32 *out, u32 cap) {
    u32 count = 0;
    for (u32 i = 0; i < CB.cap_n && count < cap; i++) {
        const u32 wref = CB.cap_ref[i];
        OskCombatant *wc = osk_combatant_get(wref);
        if (!wc || (wc->flags & OSK_CBT_F_DEAD)) continue;
        if (wref != victim_ref && (wc->flags & OSK_CBT_F_HOSTILE)) continue;
        const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1];
        if (dx * dx + dy * dy > 1500.f * 1500.f) continue;
        f32 eye[3] = {CB.caps[i].feet[0], CB.caps[i].feet[1], CB.caps[i].feet[2] + CB.caps[i].height * 0.85f};
        f32 peye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 96.f};
        if (wref == victim_ref || app_stealth_los(NULL, eye, peye)) out[count++] = wref;
    }
    return count;
}

static int app_crime_report_witnessed(OskHold hold, OskCrimeKind kind, u32 amount, u32 primary_ref) {
    if (s_no_report) return -1;
    u32 wits[OSK_CRIME_MAX_WITNESSES];
    u32 wn = 0;
    if (primary_ref) wits[wn++] = primary_ref;
    u32 extra[OSK_CRIME_MAX_WITNESSES];
    const u32 en = app_crime_find_witnesses(primary_ref, extra, OSK_CRIME_MAX_WITNESSES);
    for (u32 i = 0; i < en && wn < OSK_CRIME_MAX_WITNESSES; i++) {
        int dup = 0;
        for (u32 j = 0; j < wn; j++) if (wits[j] == extra[i]) { dup = 1; break; }
        if (!dup) wits[wn++] = extra[i];
    }
    if (!wn) return -1;
    const u32 prev_b = s_crime.holds[hold].bounty;
    const int inc = osk_crime_report(&s_crime, hold, kind, amount, wits[0]);
    if (inc >= 0) {
        for (u32 i = 1; i < wn; i++) osk_crime_add_witness(&s_crime, inc, wits[i]);
        const u32 added = s_crime.holds[hold].bounty - prev_b;
        if (added > 0) {
            char msg[96];
            snprintf(msg, sizeof msg, "%u bounty added to %s", (unsigned)added, osk_crime_hold_name(hold));
            osk_ui_notice(msg);
        }
    }
    return inc;
}

static void app_crime_calm_guards(void);
/* The hold's chest for what is taken from a prisoner: FACT STOL (stolen goods) or PLCN (the rest). NULL: no such chest in
 * the data (tools, unit tests); the crime module's own lists hold the things then. */
static OskInventory *app_crime_chest(OskHold hold, int stolen, u32 *ref) {
    const OskCrimeFactCrva *v = osk_crime_hold_crva(&s_crime, hold);
    OskQuestSys *qs = osk_quest_app_sys();
    *ref = !v ? 0 : stolen ? v->evidence_chest_ref : v->belongings_chest_ref;
    const u32 base = *ref && qs ? osk_quest_ref_base(qs, *ref) : 0;
    return base && osk_items_is_container(base) ? osk_loot_open(*ref, base, OSK_CONT_KIND_CONTAINER) : NULL;
}
/* Everything stolen (all = 0) or everything but one lockpick into the hold's chests, as it is: tempering, charge, names. */
static void app_crime_take(OskHold hold, int all) {
    OskInventory *inv = osk_inv_player();
    int pick = all;
    for (u32 i = inv->n; i-- > 0;) {
        if (i >= inv->n) continue;
        const int stolen = (inv->s[i].flags & OSK_INVF_STOLEN) != 0;
        const u32 form = inv->s[i].form;
        s32 n = inv->s[i].count;
        if (!stolen && !all) continue;
        if (!stolen && pick && form == OSK_LOCKPICK_FORM_ID) {
            pick = 0;
            if (!--n) continue;
        }
        u32 ref = 0;
        OskInventory *to = app_crime_chest(hold, stolen, &ref);
        if (to) {
            if (osk_inv_transfer(inv, i, n, to, 0) < n) OSK_LOGW("crime: %08x does not fit into chest %08x; the player keeps it", (unsigned)form, (unsigned)ref);
            osk_loot_touch(ref);
        } else {
            OskConfiscatedItem it = {form, (u32)n, 0, (u8)stolen, {0, 0, 0}};
            if (osk_crime_confiscate(&s_crime, hold, &it)) osk_inv_remove_at(inv, i, n);
        }
    }
}
/* What the crime module's own lists hold (saves from before the things went into the real chests) into the chests. */
static void app_crime_chests_fill(void) {
    for (int h = 0; h < OSK_HOLD_COUNT; h++)
        for (int stolen = 0; stolen < 2; stolen++) {
            OskConfiscatedItem it;
            u32 ref = 0;
            OskInventory *to = osk_crime_chest_count(&s_crime, (OskHold)h, stolen) ? app_crime_chest((OskHold)h, stolen, &ref) : NULL;
            while (to && osk_crime_loot_chest(&s_crime, (OskHold)h, stolen, &it, 1))
                osk_inv_add(to, it.form_id, (s32)(it.count ? it.count : 1u), stolen ? OSK_INVF_STOLEN : 0);
            if (to) osk_loot_touch(ref);
        }
}

static void app_crime_calm_guards(void) {
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) {
        OskCombatant *c = osk_combatant_at(i);
        if (!c || (c->flags & OSK_CBT_F_DEAD)) continue;
        c->flags &= ~(u32)(OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT);
    }
    CB.pc.hostiles_engaged = 0;
    CB.pc.in_combat = 0;
    CB.pc.combat_t = 100.f;
}

/* ---- in jail: the player is put at the hold's jail marker and either sleeps the sentence off in the cell's bed or gets
 * out (the door's lock, a way round): then it is an escape, with its own bounty and story event. */
static void qg_player_moved(void *user, const f32 pos[3], f32 rot_z, u32 world, u32 cell);
static int fast_travel_hours(const f32 pos[3]);
static struct { u32 world, cell; f32 pos[3]; u32 out_world, out_cell; f32 out_pos[3]; u8 there, has_out; } s_jail; /* cell + release marker */
static int app_in_jail(void) { return osk_crime_jail_phase(&s_crime, NULL) == OSK_JAIL_IN_CELL; }
static int app_jail_find(OskHold hold) { /* s_jail: where the hold's cell is (follow FACT.JAIL XTEL into the cell!) */
    OskQuestSys *qs = osk_quest_app_sys();
    const OskRecFacx *fx = osk_rec_facx(osk_crime_hold_faction(hold));
    memset(&s_jail, 0, sizeof s_jail);
    if (!qs || !fx || !fx->jail_marker) return 0;
    const void *dt = osk_quest_tables(qs)->door;
    const OskRecDoor *jd = dt ? (const OskRecDoor *)osk_rec_find(dt, fx->jail_marker) : NULL;
    if (jd && (jd->dest_cell || jd->dest_world)) {
        memcpy(s_jail.pos, jd->dest_pos, sizeof s_jail.pos);
        s_jail.world = jd->dest_world, s_jail.cell = jd->dest_cell;
        memcpy(s_jail.out_pos, jd->pos, sizeof s_jail.out_pos);
        s_jail.out_world = jd->world, s_jail.out_cell = jd->cell, s_jail.has_out = 1;
    } else if (!osk_quest_ref_position(qs, fx->jail_marker, s_jail.pos, &s_jail.world, &s_jail.cell)) {
        return 0;
    }
    Travel d;
    memset(&d, 0, sizeof d);
    d.world = s_jail.world ? s_jail.world : DR.cur_world;
    d.interior_cell = s_jail.cell;
    return door_dest_exists(&d);
}
static int app_jail_go(OskHold hold) {
    if (!app_jail_find(hold)) return 0;
    qg_player_moved(NULL, s_jail.pos, 0.f, s_jail.world, s_jail.cell);
    osk_ui_notice("Sleep in the cell's bed to serve your sentence.");
    return 1;
}
static void app_jail_serve(void) {
    OskHold hold = OSK_HOLD_WHITERUN;
    OskQuestSys *qs = osk_quest_app_sys();
    if (osk_crime_jail_phase(&s_crime, &hold) != OSK_JAIL_IN_CELL) return;
    const u32 cfact = osk_crime_hold_faction(hold), bounty = s_crime.holds[hold].bounty;
    u32 days = 0, ret_n = 0;
    f32 xp_lost = 0.f;
    OskConfiscatedItem ret[OSK_CRIME_CHEST_CAP];
    if (!osk_crime_sleep_in_jail_bed(&s_crime, &days, &xp_lost, ret, OSK_CRIME_CHEST_CAP, &ret_n)) return;
    OskInventory *inv = osk_inv_player();
    for (u32 i = 0; inv && i < ret_n; i++)
        osk_inv_add(inv, ret[i].form_id, (s32)(ret[i].count ? ret[i].count : 1u), 0);
    u32 ref = 0;
    OskInventory *own = inv ? app_crime_chest(hold, 0, &ref) : NULL;
    for (u32 i = own ? own->n : 0; i-- > 0;) osk_inv_transfer(own, i, own->s[i].count, inv, 0);
    if (own) osk_loot_touch(ref);
    osk_crime_apply_jail_xp_loss(app_skills(), days);
    osk_blessings_advance_game_hours(&s_bless, (f32)(days * 24u));
    if (A.env_ok && days > 0) osk_env_set_time(&A.env, A.env.hour, A.env.day + days);
    if (qs && cfact) {
        osk_quest_set_crime_gold(qs, cfact, 0, 0);
        osk_quest_set_crime_gold(qs, cfact, 1, 0);
        osk_quest_story_served_time(qs, osk_quest_player_location(qs), cfact, (s32)bounty, (s32)days);
    }
    app_crime_calm_guards();
    if (s_jail.has_out) {
        Travel od;
        memset(&od, 0, sizeof od);
        od.world = s_jail.out_world ? s_jail.out_world : DR.cur_world;
        od.interior_cell = s_jail.out_cell;
        if (door_dest_exists(&od)) qg_player_moved(NULL, s_jail.out_pos, 0.f, s_jail.out_world, s_jail.out_cell);
    }
    char msg[96];
    snprintf(msg, sizeof msg, "Served %u day%s in %s jail.", (unsigned)days, days == 1 ? "" : "s", osk_crime_hold_name(hold));
    osk_ui_notice(msg);
}
static void app_jail_escaped(int round_about) {
    OskHold hold = OSK_HOLD_WHITERUN;
    OskQuestSys *qs = osk_quest_app_sys();
    osk_crime_jail_phase(&s_crime, &hold);
    if (!osk_crime_escape_jail(&s_crime, round_about, 0)) return;
    if (qs) osk_quest_story_escape_jail(qs, osk_quest_player_location(qs), osk_crime_hold_faction(hold));
    osk_ui_notice(s_crime.last_message);
}
static void app_jail_bed_choice(void *user, int btn) {
    (void)user;
    if (btn == 0) app_jail_serve();
}
static void app_jail_frame(void) {
    if (!app_in_jail() || DR.phase != OSK_APP_TRANSITION_NONE) return;
    const u32 cell = DR.interior ? DR.interior_cell : 0;
    const f32 dx = A.player.pos[0] - s_jail.pos[0], dy = A.player.pos[1] - s_jail.pos[1], dz = A.player.pos[2] - s_jail.pos[2];
    const int near = cell == s_jail.cell && dx * dx + dy * dy + dz * dz < 900.f * 900.f;
    if (near) s_jail.there = 1;
    else if (s_jail.there) app_jail_escaped(1);
}

/* ---- trespassing: somebody else's place behind a lock the player picked. Whoever sees it tells them to go; who still
 * is there after a while is reported. */
#define TRESPASS_WARN_S 20.f
static int is_owned(u32 ref, u32 cell);
static struct { u32 cell; f32 t; } s_trespass; /* the place broken into; seconds since the warning, 0 = none yet */
static void app_crime_trespass(u32 victim) {
    OskQuestSys *qs = osk_quest_app_sys();
    world_sys_ensure();
    app_crime_report_witnessed(app_current_hold(), OSK_CRIME_TRESPASS, 0, victim);
    if (qs) osk_quest_story_trespass(qs, victim, 0x14u, osk_quest_player_location(qs), 3);
}
static void app_trespass_broke_in(u32 door) { /* a lock was picked: a door's leads somewhere */
    const OskQuestSys *qs = osk_quest_app_sys();
    const void *t = qs ? osk_quest_tables(qs)->door : NULL;
    const OskRecDoor *d = t ? (const OskRecDoor *)osk_rec_find(t, door) : NULL;
    if (d && d->dest_cell && is_owned(0, d->dest_cell)) s_trespass.cell = d->dest_cell, s_trespass.t = 0.f;
}
static void app_trespass_frame(f32 dt) {
    u32 seen_by = 0;
    if (!s_trespass.cell || DR.phase != OSK_APP_TRANSITION_NONE) return;
    if (!DR.interior || DR.interior_cell != s_trespass.cell) { s_trespass.t = 0.f; return; }
    if (s_trespass.t > 0.f) s_trespass.t += dt;
    if ((CB.frame % 30u) != 0 || (s_trespass.t > 0.f && s_trespass.t < TRESPASS_WARN_S)) return;
    if ((A.player.sneaking && CB.detection < 0.8f) || s_undetected || !app_crime_find_witnesses(0, &seen_by, 1)) return;
    if (s_trespass.t <= 0.f) {
        osk_ui_notice("You're not supposed to be in here.");
        if (osk_quest_app_sys()) osk_quest_trespass_warned(osk_quest_app_sys(), seen_by, 0x14u);
        s_trespass.t = 0.001f;
        return;
    }
    app_crime_trespass(seen_by);
    s_trespass.cell = 0;
}

/* ---- the law: who is a guard, what the arrest offers and what each way out does.
 * Guards are known by their factions (the IsGuard condition: IsGuardFaction, as the quests' own evaluator answers it) and the
 * hold whose law they keep by their crime faction (NPC_ CRIF); never by their names. The arrest is DialogueCrimeGuards'
 * conversation: the guard is alarmed and speaks first (its blocking branch DGCrimeForcegreet, "Wait... I know you."), and
 * the lines' fragments call Faction.PlayerPayCrimeGold / SendPlayerToJail / SetCrimeGold, Actor.SetPlayerResistingArrest /
 * StopCombatAlarm (bribe, persuasion, the Thieves Guild and the thane's word end there too), which the app binds over the
 * quest module's (app_law_bind) so that the bounty, the evidence chest and the jail are the game's own. The message box with
 * Pay fine / Go to jail / Resist arrest is left only for data without those topics. */
static struct {
    u32 guard;          /* the guard of the arrest conversation (0: none) */
    u32 alarm_frame;    /* CB.frame its alarm was raised last */
    OskHold hold;
    u8 jail;            /* SendPlayerToJail came: done outside of the VM, with the conversation over */
    u8 jail_hold;
} s_arrest;
static struct { u32 quiet[OSK_HOLD_COUNT], violent[OSK_HOLD_COUNT]; u8 valid; } s_law_mirror; /* the bounties the quests know */

static int app_law_cond(u32 subject, u16 func, f32 value) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskRecCond c;
    memset(&c, 0, sizeof c);
    c.op = OSK_COND_EQ, c.func = func, c.value.f = value, c.run_on = OSK_COND_RUN_SUBJECT;
    const OskCondCtx ctx = {0, subject, 0x14u, NULL, 0, 1, 0, NULL};
    return qs && osk_quest_cond_eval_list(qs, &c, 1, &ctx);
}
/* Actor.GetCrimeFaction of the quest module, called as the scripts call it (app_law_bind). */
static struct { OskScriptNativeFn fn; void *user; } s_law_cf;
static u32 app_actor_crime_faction(u32 ref) { /* the "use factions" template's CRIF, as GetCrimeFaction answers it */
    OskScriptCall c;
    memset(&c, 0, sizeof c);
    c.vm = osk_quest_app_vm(), c.self = osk_script_obj(ref, 0), c.ret = osk_script_none();
    if (ref && c.vm && s_law_cf.fn && s_law_cf.fn(&c, s_law_cf.user) == OSK_SCRIPT_DONE && c.ret.type == OSK_SCR_T_OBJECT) return c.ret.v.u;
    const u32 npc = osk_actors_traits_npc(ref);
    OskRecNpc n;
    return npc && CB.npc.ok && osk_rec_lookup_row(&CB.npc, npc, &n, sizeof n) ? n.crime_faction : 0u;
}
/* A guard of `hold` (OSK_HOLD_COUNT: of any) who may arrest: not one the player has bribed or talked round. */
static int app_is_guard(u32 ref, u32 npc_id, OskHold hold) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!ref) return 0;
    if (!qs || !osk_quest_tables(qs)->fact || !osk_quest_tables(qs)->npc) { /* (data without factions: tools, unit tests) */
        char nm[48] = {0};
        osk_items_npc_name(npc_id, nm, sizeof nm);
        return strstr(nm, "Guard") != NULL;
    }
    if (!osk_quest_is_guard(qs, ref) || app_law_cond(ref, OSK_CF_IS_BRIBED_BY_PLAYER, 1.f)) return 0;
    const u32 cf = hold < OSK_HOLD_COUNT ? app_actor_crime_faction(ref) : 0u;
    return !cf || cf == osk_crime_hold_faction(hold);
}
static s32 app_law_crime_gold(void *user, u32 speaker) {
    (void)user;
    const int h = osk_crime_hold_from_faction(app_actor_crime_faction(speaker));
    return (s32)s_crime.holds[h >= 0 ? (OskHold)h : app_current_hold()].bounty;
}
/* The quests' crime gold follows the app's bounties (GetCrimeGold, CanPayCrimeGold of the dialogue). Nine compares a frame. */
static void app_law_mirror(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    for (u32 h = 0; h < OSK_HOLD_COUNT; h++) {
        const u32 f = osk_crime_hold_faction((OskHold)h), v = s_crime.holds[h].violent_bounty;
        const u32 q = s_crime.holds[h].bounty > v ? s_crime.holds[h].bounty - v : 0u;
        if (!f) continue;
        if (!s_law_mirror.valid || q != s_law_mirror.quiet[h]) osk_quest_set_crime_gold(qs, f, 0, (s32)q), s_law_mirror.quiet[h] = q;
        if (!s_law_mirror.valid || v != s_law_mirror.violent[h]) osk_quest_set_crime_gold(qs, f, 1, (s32)v), s_law_mirror.violent[h] = v;
    }
    s_law_mirror.valid = 1;
}

/* "Pay fine": the whole bounty, what was stolen goes to the evidence chest (remove_stolen), the guards calm down. */
static int app_crime_pay(OskHold hold, int remove_stolen) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 cfact = osk_crime_hold_faction(hold);
    OskInventory *inv = osk_inv_player();
    const s32 gold = osk_inv_count(inv, OSK_FORM_GOLD);
    u32 paid = 0;
    int confiscate = 0;
    if (!osk_crime_pay_fine(&s_crime, hold, (u32)(gold > 0 ? gold : 0), &paid, &confiscate)) return 0;
    if (paid > 0) osk_inv_remove(inv, OSK_FORM_GOLD, (s32)paid);
    if (confiscate && remove_stolen) app_crime_take(hold, 0);
    app_law_mirror();
    if (qs && cfact) osk_quest_story_pay_fine(qs, 0x14u, s_arrest.guard, cfact, (s32)paid);
    app_crime_calm_guards();
    char msg[96];
    snprintf(msg, sizeof msg, "Paid %u gold bounty in %s.", (unsigned)paid, osk_crime_hold_name(hold));
    osk_ui_notice(msg);
    return 1;
}
/* "Go to jail": the belongings into the chests, the player into the hold's cell (FACT JAIL, through its XTEL). */
static void app_crime_jail(OskHold hold) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 cfact = osk_crime_hold_faction(hold);
    OskJailInfo jinfo;
    const u32 prev_bounty = s_crime.holds[hold].bounty;
    if (!osk_crime_enter_jail(&s_crime, hold, NULL, 0, &jinfo)) return;
    app_crime_take(hold, 1);
    if (qs && cfact) osk_quest_story_jail(qs, s_arrest.guard, cfact, osk_quest_player_location(qs), (s32)prev_bounty);
    app_crime_calm_guards();
    if (!app_jail_go(hold)) app_jail_serve(); /* no cell to be put in: the days just go by */
}
/* "Resist arrest": the hold's guards attack. */
static void app_crime_resist(OskHold hold) {
    osk_crime_resist_arrest(&s_crime, hold);
    for (u32 i = 0; i < CB.cap_n; i++) {
        OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        if (c && !(c->flags & OSK_CBT_F_DEAD) && app_is_guard(CB.cap_ref[i], CB.caps[i].id, hold)) cb_angers(c);
    }
    osk_ui_notice("Resisting arrest!");
}
static void app_crime_arrest_choice(void *user, int btn) {
    const OskHold hold = (OskHold)(uintptr_t)user;
    if (btn == 0) {
        if (!app_crime_pay(hold, 1)) osk_ui_notice("Not enough gold to pay your bounty.");
    } else if (btn == 1) {
        app_crime_jail(hold);
    } else {
        app_crime_resist(hold);
    }
}

/* The story manager's numbers for crimes (1 steal .. 7 werewolf): the gravest one open in the hold. */
static s32 app_crime_story_code(OskHold hold) {
    static const u8 code[OSK_CRIME_KIND_COUNT] = {1, 2, 3, 4, 1, 5, 6, 7};
    s32 best = 0;
    u32 gold = 0;
    for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
        const OskCrimeIncident *ci = &s_crime.incidents[i];
        if (!ci->active || ci->hold != (u8)hold || ci->kind >= OSK_CRIME_KIND_COUNT || (best && ci->bounty_added <= gold)) continue;
        best = code[ci->kind];
        gold = ci->bounty_added;
    }
    return best;
}
/* A guard stops the player (guard 0: the player yielded; the nearest guard of the hold about comes). */
static void app_crime_show_arrest(OskHold hold, u32 guard) {
    const u32 b = (hold < OSK_HOLD_COUNT) ? s_crime.holds[hold].bounty : 0u;
    if (!b) return;
    if (!guard) {
        f32 best = 1500.f * 1500.f;
        for (u32 i = 0; i < CB.cap_n; i++) {
            const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
            const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = dx * dx + dy * dy;
            if (c && !(c->flags & OSK_CBT_F_DEAD) && d < best && app_is_guard(CB.cap_ref[i], CB.caps[i].id, hold)) best = d, guard = CB.cap_ref[i];
        }
    }
    OskQuestSys *qs = osk_quest_app_sys();
    /* A yield with no guard about: nobody arrests yet. The guard who comes up stops the player (the guard check, which a
     * yield leaves at OSK_GUARD_ARREST); the box is for data that has no guards to speak (no factions: tools, unit tests). */
    if (!guard && qs && osk_quest_tables(qs)->fact && osk_quest_tables(qs)->npc) return;
    CB.guard_cd = 15.f;
    if (qs) osk_quest_story_arrest(qs, guard, 0x14u, osk_quest_player_location(qs), app_crime_story_code(hold));
    if (qs && guard) {
        app_law_mirror();
        osk_quest_set_alarmed(qs, guard, 0x14u);
        if (osk_dialogue_force_greet(guard)) {
            s_arrest.guard = guard, s_arrest.hold = hold, s_arrest.alarm_frame = CB.frame;
            return;
        }
    }
    char text[160];
    snprintf(text, sizeof text, "Wait... I know you.\nBounty in %s: %u gold.", osk_crime_hold_name(hold), (unsigned)b);
    static const char *const btns[3] = {"Pay fine", "Go to jail", "Resist arrest"};
    osk_ui_box(text, btns, 3, app_crime_arrest_choice, (void *)(uintptr_t)hold);
}
/* Once a frame: the quests' crime gold, the arresting guard stays alarmed while it talks (the lines ask GetAlarmed), and
 * what a line's fragment decided that cannot be done inside the VM. */
static void app_law_frame(void) {
    app_law_mirror();
    if (s_arrest.jail) {
        const OskHold hold = (OskHold)s_arrest.jail_hold;
        s_arrest.jail = 0;
        if (osk_dialogue_active()) osk_dialogue_end();
        app_crime_jail(hold);
        s_arrest.guard = 0;
    }
    if (!s_arrest.guard) return;
    const OskDialogueView *v = osk_dialogue_active() ? osk_dialogue_view() : NULL;
    if (!v || v->speaker != s_arrest.guard) { s_arrest.guard = 0; return; }
    if (CB.frame - s_arrest.alarm_frame >= 120u && osk_quest_app_sys()) {
        osk_quest_set_alarmed(osk_quest_app_sys(), s_arrest.guard, 0x14u);
        s_arrest.alarm_frame = CB.frame;
    }
}

/* The natives of the law, over the quest module's (which know only their own crime gold). */
enum { LAW_PAY, LAW_JAIL, LAW_SET_GOLD, LAW_SET_VIOLENT, LAW_MOD_GOLD, LAW_RESIST, LAW_STOP_ALARM, LAW_FNS };
static const struct { const char *cls, *fn; } kLawFns[LAW_FNS] = {
    {"Faction", "PlayerPayCrimeGold"}, {"Faction", "SendPlayerToJail"}, {"Faction", "SetCrimeGold"}, {"Faction", "SetCrimeGoldViolent"},
    {"Faction", "ModCrimeGold"}, {"Actor", "SetPlayerResistingArrest"}, {"Actor", "StopCombatAlarm"}};
static struct { OskScriptNativeFn fn; void *user; } s_law_fns[LAW_FNS];
static int law_arg_b(const OskScriptCall *c, u32 i, int def) { return i < c->argc && c->args[i].type != OSK_SCR_T_NONE ? c->args[i].v.i != 0 : def; }
static s32 law_arg_i(const OskScriptCall *c, u32 i) { return i < c->argc && c->args[i].type == OSK_SCR_T_INT ? c->args[i].v.i : 0; }
static u32 law_self(const OskScriptCall *c) { return c->self.type == OSK_SCR_T_OBJECT && !c->self.aux ? c->self.v.u : 0u; }
static int law_chain(u32 k, OskScriptCall *c) { return s_law_fns[k].fn ? s_law_fns[k].fn(c, s_law_fns[k].user) : OSK_SCRIPT_DONE; }
static void law_set_bounty(OskHold hold, int violent, s32 gold) { /* what a script set: the app's bounty follows */
    OskHoldCrime *h = &s_crime.holds[hold];
    const u32 g = gold > 0 ? (u32)gold : 0u, v = h->violent_bounty, q = h->bounty > v ? h->bounty - v : 0u;
    h->violent_bounty = violent ? g : v;
    h->bounty = (violent ? q : g) + h->violent_bounty;
    if (!h->bounty) h->resisted_arrest = 0, h->has_active_murder = 0;
    s_crime.rev++;
    s_law_mirror.quiet[hold] = h->bounty - h->violent_bounty, s_law_mirror.violent[hold] = h->violent_bounty;
}
static int law_native(OskScriptCall *c, void *user) {
    const u32 k = (u32)(uintptr_t)user, self = law_self(c);
    if (k >= LAW_FNS) return OSK_SCRIPT_DONE;
    const int hold = k <= LAW_MOD_GOLD ? osk_crime_hold_from_faction(self) : -1;
    switch (k) {
    case LAW_PAY: /* (abRemoveStolenItems = true, abGoToJail = true): who cannot pay goes to jail */
        if (hold < 0) return law_chain(k, c);
        if (!app_crime_pay((OskHold)hold, law_arg_b(c, 0, 1)) && law_arg_b(c, 1, 1) && s_crime.holds[hold].bounty)
            s_arrest.jail = 1, s_arrest.jail_hold = (u8)hold;
        return OSK_SCRIPT_DONE;
    case LAW_JAIL:
        if (hold < 0) return law_chain(k, c);
        if (s_crime.holds[hold].bounty) s_arrest.jail = 1, s_arrest.jail_hold = (u8)hold;
        return OSK_SCRIPT_DONE;
    case LAW_SET_GOLD: case LAW_SET_VIOLENT: case LAW_MOD_GOLD: {
        const int r = law_chain(k, c);
        if (hold < 0) return r;
        const int violent = k == LAW_SET_VIOLENT || (k == LAW_MOD_GOLD && law_arg_b(c, 1, 0));
        const OskHoldCrime *h = &s_crime.holds[hold];
        const s32 was = (s32)(violent ? h->violent_bounty : h->bounty - h->violent_bounty);
        law_set_bounty((OskHold)hold, violent, k == LAW_MOD_GOLD ? was + law_arg_i(c, 0) : law_arg_i(c, 0));
        if (!s_crime.holds[hold].bounty) app_crime_calm_guards();
        return r;
    }
    case LAW_RESIST: {
        const int r = law_chain(k, c);
        const int h = osk_crime_hold_from_faction(app_actor_crime_faction(self));
        app_crime_resist(h >= 0 ? (OskHold)h : app_current_hold());
        return r;
    }
    case LAW_STOP_ALARM: { /* on the player (a bribe, a persuasion, the thane's word): nobody fights the player any more */
        const int r = law_chain(k, c);
        if (self == 0x14u) app_crime_calm_guards();
        return r;
    }
    default: return law_chain(k, c);
    }
}
static void app_law_bind(OskQuestSys *qs) {
    OskScriptVM *vm = qs ? osk_quest_vm(qs) : NULL;
    memset(s_law_fns, 0, sizeof s_law_fns);
    memset(&s_arrest, 0, sizeof s_arrest);
    s_law_mirror.valid = 0;
    s_law_cf.fn = vm ? osk_script_native_fn(vm, "Actor", "GetCrimeFaction", &s_law_cf.user) : NULL;
    for (u32 k = 0; vm && k < LAW_FNS; k++) {
        s_law_fns[k].fn = osk_script_native_fn(vm, kLawFns[k].cls, kLawFns[k].fn, &s_law_fns[k].user);
        osk_script_bind_native(vm, kLawFns[k].cls, kLawFns[k].fn, law_native, (void *)(uintptr_t)k);
    }
}

static OskStatKillKind app_classify_kill(u32 ref, u32 npc_id, int is_dragon) {
    if (is_dragon) return OSK_STAT_KILL_CREATURE;
    char nm[64] = {0};
    app_person_name(ref, npc_id, nm, sizeof nm);
    if (strstr(nm, "Rabbit") || strstr(nm, "Bunny")) return OSK_STAT_KILL_BUNNY;
    if (strstr(nm, "Draugr") || strstr(nm, "Skeleton") || strstr(nm, "Vampire") || strstr(nm, "Dragon Priest") || strstr(nm, "Ghost"))
        return OSK_STAT_KILL_UNDEAD;
    if (strstr(nm, "Dremora") || strstr(nm, "Atronach") || strstr(nm, "Daedra")) return OSK_STAT_KILL_DAEDRA;
    if (strstr(nm, "Dwarven") || strstr(nm, "Centurion") || strstr(nm, "Sphere") || strstr(nm, "Spider Worker"))
        return OSK_STAT_KILL_AUTOMATON;
    if (strstr(nm, "Wolf") || strstr(nm, "Bear") || strstr(nm, "Skeever") || strstr(nm, "Mudcrab") || strstr(nm, "Sabre") ||
        strstr(nm, "Deer") || strstr(nm, "Elk") || strstr(nm, "Fox") || strstr(nm, "Goat") || strstr(nm, "Horse") ||
        strstr(nm, "Slaughterfish") || strstr(nm, "Horker") || strstr(nm, "Mammoth") || strstr(nm, "Chicken") || strstr(nm, "Cow"))
        return OSK_STAT_KILL_ANIMAL;
    if (strstr(nm, "Spider") || strstr(nm, "Troll") || strstr(nm, "Giant") || strstr(nm, "Falmer") || strstr(nm, "Chaurus") ||
        strstr(nm, "Spriggan") || strstr(nm, "Hagraven") || strstr(nm, "Wisp") || strstr(nm, "Ice Wraith"))
        return OSK_STAT_KILL_CREATURE;
    OskRecNpc n;
    const u32 looks = app_person_traits(ref);
    if (CB.npc.ok && osk_rec_lookup_row(&CB.npc, looks ? looks : npc_id, &n, sizeof n)) {
        OskCgRaceStats rs;
        if (osk_chargen_race_stats(n.race, &rs)) return OSK_STAT_KILL_PERSON;
        /* Non-playable humanoid NPC races (Elder, Vampire, Child races) are still people for crime & kill stats. */
        switch (n.race) {
        case 0x00067CD8u: case 0x000A82BAu: /* ElderRace, ElderRaceVampire */
        case 0x0002C659u: case 0x0002C65Au: case 0x0002C65Bu: case 0x0002C65Cu: /* Child races */
        case 0x0008883Au: case 0x0008883Cu: case 0x0008883Du: case 0x00088840u:
        case 0x00088844u: case 0x00088845u: case 0x00088794u: case 0x000A82B9u:
        case 0x00088846u: case 0x00088884u: /* Playable Vampire races */
            return OSK_STAT_KILL_PERSON;
        default: break;
        }
        return OSK_STAT_KILL_CREATURE;
    }
    return OSK_STAT_KILL_PERSON;
}

static u8 cb_armor_foot_weight(void) {
    return (u8)(CB.armor_skill_av == OSK_AV_HEAVY_ARMOR ? OSK_FOOT_HEAVY :
                CB.armor_skill_av == OSK_AV_LIGHT_ARMOR ? OSK_FOOT_LIGHT : OSK_FOOT_BARE);
}

/* Regen (TESV.exe): per second = max * Rate% * RateMult%. Rate = the race's (RACE DATA) + abilities / effects on
 * HealRate.. (AV 27-29); RateMult = 100 + enchantments, potions, abilities (AV 155-157), stones and blessings, the
 * Recovery perks (+25 % a rank) and Wind Walker (+50 % stamina in full light armour), all added. In combat health also
 * goes by CombatHealthRegenMult: the player's PCHealRateCombat (0.7) and e.g. the Argonians' Histskin. Called with the
 * skills and every few frames (potions start and run out). */
static void cb_player_regen(const OskInvEnchBonuses *eb, const OskBlessingBonuses *bb) {
    const f32 base3[3] = {CB.base_regen[0] > 0.f ? CB.base_regen[0] : 0.7f, CB.base_regen[1] > 0.f ? CB.base_regen[1] : 3.f,
                          CB.base_regen[2] > 0.f ? CB.base_regen[2] : 5.f};
    const f32 bless3[3] = {bb->health_regen_pct, bb->magicka_regen_pct, bb->stamina_regen_pct};
    const f32 *cb = CB.con_regen_base, *cm = CB.con_regen_mod; /* the console's base values and modifiers */
    for (int k = 0; k < 3; k++) {
        const f32 rb = cb[k] > -1e8f ? cb[k] : base3[k], mb = cb[3 + k] > -1e8f ? cb[3 + k] - 100.f : 0.f;
        CB.pc.av.rate[k] = fmaxf(0.f, rb + cm[k] + app_magic_player_regen_av(27 + k));
        CB.pc.av.rate_mult_add[k] = mb + cm[3 + k] + eb->regen_mult_pct[k] + bless3[k] + app_magic_player_regen_av(155 + k);
    }
    CB.pc.av.rate_mult_add[1] += 100.f * (osk_perk_magicka_regen_mult(cb_has_perk, NULL) - 1.f);
    if (CB.full_light && osk_app_has_perk(OSK_PERK_WIND_WALKER)) CB.pc.av.rate_mult_add[2] += 50.f;
    /* CombatHealthRegenMult: 0 at base; the player's ability PCHealRateCombat raises it to 0.7 */
    f32 chrm = app_magic_player_regen_av(134);
    if (chrm <= 0.f && !app_magic_has_ability(0x001031D3u)) chrm = 0.7f; /* (an old save without the ability) */
    if (cb[6] > -1e8f) chrm = cb[6] + app_magic_player_regen_av(134);
    osk_av_set_combat_health_regen(&CB.pc.av, fmaxf(0.f, chrm + cm[6]));
}

static void cb_apply_skills(void) {
    const OskPlayerSkills *sk = app_skills();
    if (!sk) return;
    CB.skills_rev = sk->rev;
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    const OskCgLook *look = osk_app_player_look();
    const u32 race_form = look && look->race ? look->race : CB_FORM_NORD_RACE;
    OskCgRaceStats rs;
    const int have_rs = osk_chargen_race_stats(race_form, &rs);
    const int is_unarmed = CB.weapon_skill_av < 0 || CB.weapon_anim == 0;
    CB.pc.weapon.unarmed = (u8)is_unarmed;
    CB.pc.weapon.skill = is_unarmed ? 0.f : app_skill_value(CB.weapon_skill_av);
    if (CB.pc.dual_wield && CB.offhand_skill_av >= 0) {
        CB.pc.offhand_weapon.unarmed = 0;
        CB.pc.offhand_weapon.skill = app_skill_value(CB.offhand_skill_av);
    }
    world_sys_ensure();
    OskBlessingBonuses bbon;
    const int in_sun = !DR.interior && A.env_ok && A.env_state.hour >= 5.f && A.env_state.hour <= 19.f;
    osk_blessings_compute(&s_bless, in_sun, &bbon);
    /* Raw Block skill + Shield Wall perk multiplier + Fortify Block blessings/shrines (no pre-clamp to 100). */
    CB.pc.def.block_skill = app_skill_value(OSK_AV_BLOCK);
    CB.pc.def.shield_wall_mult = osk_perk_block_mult(cb_has_perk, NULL) * (1.f + bbon.block_pct * 0.01f);
    CB.pc.def.deflect_arrows = (u8)osk_app_has_perk(OSK_PERK_DEFLECT_ARROWS);
    CB.pc.def.elem_protection = (u8)osk_app_has_perk(OSK_PERK_ELEM_PROTECT);
    CB.pc.def.shield_base_ar = 0.f;
    if (es.shield) {
        OskItemInfo sit;
        if (osk_items_get(es.shield, &sit) && sit.armor_rating > 0.f) CB.pc.def.shield_base_ar = sit.armor_rating;
        else if (CB.armo.ok) {
            OskRecArmo sa;
            if (osk_rec_lookup_row(&CB.armo, osk_item_base(es.shield), &sa, sizeof sa)) CB.pc.def.shield_base_ar = sa.armor_rating;
        }
    }
    CB.pc.def.weapon_base_dmg = es.weapon ? es.weapon_damage : 0.f;
    CB.pc.def.stagger_ar = es.shield ? CB.pc.def.shield_base_ar : osk_combat_stagger_weapon_ar(es.weapon ? es.weapon_anim : 0u, &CB.gmst);
    /* Per-piece Heavy/Light armor scaling via osk_combat_calc_armor() using TEMPERED item AR + equipped shield + set_tag. */
    OskArmorPiece pcs[OSK_INV_WORN_MAX + 1];
    u32 pn = 0;
    f32 worn_weight = 0.f;
    for (u32 i = 0; i < es.worn_count && i < OSK_INV_WORN_MAX; i++) {
        OskItemInfo it;
        const int have_it = osk_items_get(es.worn[i], &it);
        OskRecArmo a;
        const int have_a = CB.armo.ok && osk_rec_lookup_row(&CB.armo, osk_item_base(es.worn[i]), &a, sizeof a);
        const f32 ar = (have_it && it.armor_rating > 0.f) ? it.armor_rating : (have_a ? a.armor_rating : 0.f);
        if (ar <= 0.f) continue;
        pcs[pn].base_ar = ar;
        pcs[pn].is_heavy = (u8)(have_a ? (a.armor_type == 1) : (have_it && it.armor_type == 1));
        pcs[pn].is_shield = (u8)((have_a ? a.biped_flags : (have_it ? it.biped : 0u)) & (1u << 9) ? 1 : 0);
        pcs[pn].is_gauntlet = (u8)((have_a ? a.biped_flags : (have_it ? it.biped : 0u)) & (1u << 3) ? 1 : 0);
        pcs[pn].set_tag = cb_armor_set_tag(have_it ? &it : NULL, osk_item_base(es.worn[i]));
        pn++;
        worn_weight += have_it ? it.weight : (have_a ? a.item.weight : 0.f);
    }
    /* es.worn[] excludes shields (inventory.c:477): include equipped shield in pcs[] so it scales into armor_rating! */
    if (es.shield && CB.pc.def.shield_base_ar > 0.f && pn < OSK_INV_WORN_MAX + 1) {
        OskItemInfo sit;
        const int have_it = osk_items_get(es.shield, &sit);
        OskRecArmo sa;
        const int have_a = CB.armo.ok && osk_rec_lookup_row(&CB.armo, osk_item_base(es.shield), &sa, sizeof sa);
        pcs[pn].base_ar = CB.pc.def.shield_base_ar;
        pcs[pn].is_heavy = (u8)(have_a ? (sa.armor_type == 1) : (have_it && sit.armor_type == 1));
        pcs[pn].is_shield = 1;
        pcs[pn].is_gauntlet = 0;
        pcs[pn].set_tag = cb_armor_set_tag(have_it ? &sit : NULL, osk_item_base(es.shield));
        pn++;
        worn_weight += have_it ? sit.weight : (have_a ? sa.item.weight : 0.f);
    }
    OskArmorCalcIn aci;
    memset(&aci, 0, sizeof aci);
    aci.gmst = &CB.gmst;
    aci.heavy_skill = app_skill_value(OSK_AV_HEAVY_ARMOR);
    aci.light_skill = app_skill_value(OSK_AV_LIGHT_ARMOR);
    aci.juggernaut_mult = osk_perk_armor_mult(cb_has_perk, NULL, OSK_AV_HEAVY_ARMOR);
    aci.agile_def_mult = osk_perk_armor_mult(cb_has_perk, NULL, OSK_AV_LIGHT_ARMOR);
    aci.well_fitted = (u8)osk_app_has_perk(OSK_PERK_WELL_FITTED);
    aci.custom_fit = (u8)osk_app_has_perk(OSK_PERK_CUSTOM_FIT);
    aci.match_heavy = (u8)osk_app_has_perk(OSK_PERK_MATCH_HEAVY);
    aci.match_light = (u8)osk_app_has_perk(OSK_PERK_MATCH_LIGHT);
    aci.tower_of_strength = (u8)osk_app_has_perk(OSK_PERK_TOWER_STRENGTH);
    aci.reflect_blows = (u8)osk_app_has_perk(OSK_PERK_REFLECT_BLOWS);
    aci.deft_movement = (u8)osk_app_has_perk(OSK_PERK_DEFT_MOVEMENT);
    OskArmorCalcOut aco;
    osk_combat_calc_armor(pcs, pn, &aci, &aco);
    CB.pc.def.armor_rating = (pn ? aco.total_ar : CB.raw_armor_rating) + eb.av_mod[39] + app_magic_av_bonus_own(39) + bbon.armor_rating_bonus;
    CB.pc.def.stagger_resist = aco.stagger_resist;
    CB.pc.def.reflect_chance = aco.reflect_chance;
    CB.pc.def.dodge_chance = aco.dodge_chance;
    /* Resistances from enchantments + potions + Flesh/Resist spells + racial abilities + Blessings/Stones + Magic Resistance perk.
     * Skyrim AV indices: 41=FireResist, 42=ElectricResist, 43=FrostResist, 44=MagicResist (40 is PoisonResist!).
     * Use app_magic_av_bonus_own() so standing stones / shrines / afflictions aren't double-counted with bbon. */
    CB.pc.def.magic_resist = eb.av_mod[44] + app_magic_av_bonus_own(44) + bbon.magic_resist_pct + osk_perk_magic_resist_bonus(cb_has_perk, NULL);
    CB.pc.def.fire_resist = eb.av_mod[41] + app_magic_av_bonus_own(41) + bbon.fire_resist_pct;
    CB.pc.def.shock_resist = eb.av_mod[42] + app_magic_av_bonus_own(42) + bbon.shock_resist_pct;
    CB.pc.def.frost_resist = eb.av_mod[43] + app_magic_av_bonus_own(43) + bbon.frost_resist_pct;
    CB.pc.def.reflect_damage = eb.av_mod[OSK_AV_REFLECT_DAMAGE] + app_magic_av_bonus_own(OSK_AV_REFLECT_DAMAGE);
    CB.pc.left_speed_mult = eb.av_mod[OSK_AV_LEFT_WEAPON_SPEED_MULT] + app_magic_av_bonus_own(OSK_AV_LEFT_WEAPON_SPEED_MULT);
    CB.pc.bow_speed_bonus = eb.av_mod[OSK_AV_BOW_SPEED_BONUS] + app_magic_av_bonus_own(OSK_AV_BOW_SPEED_BONUS);
    CB.pc.crossbow = (u8)(CB.weapon_anim == 9 || CB.weapon_anim == 12);
    CB.pc.bow_zoom_fov = s_perk_engine_ready ? osk_cperk_bow_zoom(&s_player_perks, osk_item_base(CB.weapon_form)) : 0.f;
    CB.pc.perk_avoid_death = (u8)osk_app_has_perk(OSK_PERK_AVOID_DEATH);
    CB.pc.game_days = app_game_days_now();
    {
        const f32 rec_p = s_perk_engine_ready ? osk_cperk_arrow_recovery(&s_player_perks) : 0.f;
        const int rec_pct = rec_p > 0.f ? (int)(rec_p * 100.f + 0.5f) : -1;
        const OskArrowRecovery ar = {rec_pct, -1, osk_app_has_perk(0x00051B12u)}; /* Hunter's Discipline */
        osk_arrows_set_recovery(&ar);
    }
    /* Blessing & racial vital max bonuses (Health / Magicka / Stamina) applied via tracked delta. */
    const f32 want_vital[3] = {
        bbon.health_bonus + eb.av_mod[24],
        bbon.magicka_bonus + eb.av_mod[25] + (have_rs ? rs.magicka_bonus : 0.f),
        bbon.stamina_bonus + eb.av_mod[26],
    };
    for (int k = 0; k < 3; k++) {
        const f32 dv = want_vital[k] - CB.applied_vital_bonus[k];
        if (fabsf(dv) > 1e-3f) {
            CB.pc.av.base[k] = fmaxf(1.f, CB.pc.av.base[k] + dv);
            if (dv > 0.f) CB.pc.av.cur[k] = fminf(CB.pc.av.base[k], CB.pc.av.cur[k] + dv);
            else if (CB.pc.av.cur[k] > CB.pc.av.base[k]) CB.pc.av.cur[k] = CB.pc.av.base[k];
            CB.applied_vital_bonus[k] = want_vital[k];
        }
    }
    /* Unarmed: exact Skyrim.esm racial base (Khajiit 22, Argonian 10, others 4) + Fists of Steel + Fortify Unarmed. */
    if (is_unarmed) {
        const f32 base_unarmed = osk_combat_race_unarmed_base(race_form);
        CB.pc.weapon.weapon_damage = osk_combat_unarmed_damage(base_unarmed, aco.heavy_gauntlet_base_ar,
                                                               osk_app_has_perk(OSK_PERK_FISTS_OF_STEEL), eb.av_mod[35]);
    }
    /* Bow/Bash/Fall/Movement/Stance/Dual-wield perks. */
    CB.pc.perk_eagle_eye = (u8)osk_app_has_perk(OSK_PERK_EAGLE_EYE);
    CB.pc.perk_steady_hand = (u8)(osk_app_has_perk(OSK_PERK_STEADY_HAND_2) ? 2 : osk_app_has_perk(OSK_PERK_STEADY_HAND_1) ? 1 : 0);
    CB.pc.perk_quick_shot = (u8)osk_app_has_perk(OSK_PERK_QUICK_SHOT);
    CB.pc.perk_ranger = (u8)osk_app_has_perk(OSK_PERK_RANGER);
    CB.pc.perk_power_shot = (u8)osk_app_has_perk(OSK_PERK_POWER_SHOT);
    CB.pc.perk_bullseye = (u8)osk_app_has_perk(OSK_PERK_BULLSEYE);
    CB.pc.perk_power_bash = (u8)osk_app_has_perk(OSK_PERK_POWER_BASH);
    CB.pc.perk_deadly_bash = (u8)osk_app_has_perk(OSK_PERK_DEADLY_BASH);
    CB.pc.perk_disarming_bash = (u8)osk_app_has_perk(OSK_PERK_DISARM_BASH);
    CB.pc.perk_shield_charge = (u8)osk_app_has_perk(OSK_PERK_SHIELD_CHARGE);
    CB.pc.perk_cushioned = (u8)osk_app_has_perk(OSK_PERK_CUSHIONED);
    CB.pc.perk_power_stance = (u8)((CB.weapon_skill_av == OSK_AV_ONE_HANDED && osk_app_has_perk(OSK_PERK_FIGHTING_STANCE)) ||
                                   (CB.weapon_skill_av == OSK_AV_TWO_HANDED && osk_app_has_perk(OSK_PERK_CHAMP_STANCE)));
    CB.pc.perk_dual_flurry = (u8)(osk_app_has_perk(OSK_PERK_DUAL_FLURRY_2) ? 2 : osk_app_has_perk(OSK_PERK_DUAL_FLURRY_1) ? 1 : 0);
    CB.pc.perk_dual_savagery = (u8)osk_app_has_perk(OSK_PERK_DUAL_SAVAGERY);
    CB.pc.wearing_heavy_armor = aco.full_heavy;
    A.player.perk_block_runner = (u8)osk_app_has_perk(OSK_PERK_BLOCK_RUNNER);
    A.player.perk_conditioning = (u8)(osk_app_has_perk(OSK_PERK_CONDITIONING) || osk_app_has_perk(OSK_PERK_UNHINDERED) || bbon.weightless_equipped_armor);
    A.player.armor_weight = worn_weight;
    /* AV 57 = WaterBreathing (was wrongly 62 = JumpingBonus); also honor Argonian passive waterbreathing. */
    A.player.waterbreathing = (u8)(eb.waterbreathing || app_magic_av_bonus(0, 57) > 0.f || (have_rs && rs.water_breathing));
    CB.full_light = (u8)aco.full_light;
    cb_player_regen(&eb, &bbon);
    /* Forward blessing penalties/bonuses to Lockpicking, Barter, Pickpocket, and Inventory UI. */
    osk_ui_lock_set_penalty(bbon.lockpick_penalty_pct);
    osk_ui_set_blessing_mods(bbon.barter_bonus_pct, bbon.pickpocket_penalty_pct, bbon.carry_weight_bonus, bbon.weightless_equipped_armor);
    osk_loot_set_level(sk->level);
}

static void combat_shutdown(void) {
    if (!CB.ok) return;
    app_magic_shutdown(); /* M1 */
    app_skills_shutdown(); /* T-SKILLS */
    osk_body_shutdown();
    osk_rec_lookup_close(&CB.npc); osk_rec_lookup_close(&CB.race); osk_rec_lookup_close(&CB.weap);
    osk_rec_lookup_close(&CB.armo); osk_rec_lookup_close(&CB.strp);
    osk_rec_lookup_close(&CB.ammo); osk_rec_lookup_close(&CB.proj); osk_rec_lookup_close(&CB.atkd);
    osk_arrows_clear();
    CB.ok = 0;
}

/* T-QUEST7: essential now: the record, ActorBase.SetEssential / SetInvulnerable by scripts, an essential quest alias */
static void cb_essential(OskCombatant *c) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    const u32 p = osk_quest_actor_protection(qs, c->ref_id);
    int ess = (p & (OSK_QACT_ESSENTIAL | OSK_QACT_INVULNERABLE | OSK_QACT_GHOST)) != 0;
    c->flags = ess ? c->flags | OSK_CBT_F_ESSENTIAL : c->flags & ~(u32)OSK_CBT_F_ESSENTIAL;
    c->flags = (p & OSK_QACT_PROTECTED) ? c->flags | OSK_CBT_F_PROTECTED : c->flags & ~(u32)OSK_CBT_F_PROTECTED;
}
/* What its race's and its own abilities do to its regen (TESV.exe reads the AVs: HealRate.., CombatHealthRegenMult,
 * HealRateMult..): once, when its spell list is known (it may stream in a few frames after first sight). */
static void cb_npc_regen(OskCombatant *c) {
    f32 d[APP_MAGIC_REGEN_AVS];
    if (c->regen_done || !app_magic_npc_regen(c->ref_id, d)) return;
    c->regen_done = 1;
    for (int k = 0; k < 3; k++) c->av.rate[k] = fmaxf(0.f, c->av.rate[k] + d[k]), c->av.rate_mult_add[k] = d[4 + k];
    osk_av_set_combat_health_regen(&c->av, d[3]); /* the AV's default is 0 */
}
/* An NPC on first sight: health and skills at its level (osk_quest_actor_stats), and what it fights with (ATTA): weapon,
 * shield and ammunition, else the race's unarmed damage; hostility comes from osk_quest_actor_hostile (below). */
static void cb_out_of_health(OskCombatant *c);
static void app_bleedout(OskQuestSys *qs, u32 ref);
static void cb_held(OskCombatant *c, u32 npc_id, const u8 *skill) {
    u32 k = 0;
    f32 shield = 0.f;
    const f32 light = osk_combat_armor_skill_factor(skill ? (f32)skill[OSK_AV_LIGHT_ARMOR - OSK_AV_FIRST_SKILL] : 0.f, 1, &CB.gmst);
    const f32 heavy = osk_combat_armor_skill_factor(skill ? (f32)skill[OSK_AV_HEAVY_ARMOR - OSK_AV_FIRST_SKILL] : 0.f, 1, &CB.gmst);
    osk_actors_armor_skilled(c->ref_id, light, heavy, &c->def.armor_rating, &c->def.armor_pieces, &shield); /* A1: worn outfit (NPCA ARMA -> ARMO) */
    if (shield > 0.f) c->def.shield = 1, c->def.shield_base_ar = shield;
    const u32 *e = osk_actors_held(c->ref_id, npc_id, &k);
    if (!e) return;
    int armed = 0;
    for (u32 i = 0; i < k; i++) {
        const u32 f = e[i * 4 + 3];
        OskRecWeap w;
        OskRecArmo s;
        OskRecAmmo am;
        if (!f) continue;
        if (!armed && osk_rec_lookup_row(&CB.weap, f, &w, sizeof w) && w.damage) {
            armed = 1;
            c->ranged = w.anim_type == 7 || w.anim_type == 9;
            c->attack.unarmed = 0;
            c->attack.weapon_damage = c->def.weapon_base_dmg = (f32)w.damage;
            if (skill) c->attack.skill = (f32)skill[c->ranged ? 2 : w.anim_type == 5 || w.anim_type == 6 ? 1 : 0];
            c->reach = (w.reach > 0.f ? w.reach : 1.f) * CB.gmst.combat_distance;
            c->def.stagger_ar = osk_combat_stagger_weapon_ar(w.anim_type, &CB.gmst);
        } else if (armed && osk_rec_lookup_row(&CB.armo, f, &s, sizeof s)) {
            c->def.shield = 1, c->def.shield_base_ar = c->def.stagger_ar = s.armor_rating;
            c->def.armor_rating += s.armor_rating * (s.armor_type == 1 ? heavy : light), c->def.armor_pieces++;
        } else if (armed && c->ranged && osk_rec_lookup_row(&CB.ammo, f, &am, sizeof am)) {
            c->ammo = f;
            c->attack.weapon_damage += am.damage;
        }
    }
}
/* RACE ATKD, with what the NPC_ itself says of an attack in its place: what its blows, power attacks and bashes do. */
static void cb_attack_data(OskCombatant *c, u32 npc, u32 race) {
    f32 w[3] = {0.f, 0.f, 0.f};
    OskRecAttack own[16], a;
    char ev[64], ov[64];
    memset(c->atk, 0, sizeof c->atk);
    OskRecAtkd r;
    u32 n_own = 0;
    if (osk_rec_lookup_row(&CB.atkd, npc, &r, sizeof r)) {
        n_own = osk_rec_lookup_list(&CB.atkd, r.attacks, sizeof(OskRecAttack) / 4u, (u32 *)own, OSK_ARRAY_COUNT(own));
        if (r.attack_race) race = r.attack_race;
    }
    const int armed = !c->attack.unarmed, have = osk_rec_lookup_row(&CB.atkd, race, &r, sizeof r);
    for (u32 i = 0; have && i < r.attacks.count; i++) {
        const OskRecList one = {r.attacks.first + i, 1u};
        if (!osk_rec_lookup_list(&CB.atkd, one, sizeof(OskRecAttack) / 4u, (u32 *)&a, 1) || !osk_rec_lookup_str(&CB.strp, a.event, ev, sizeof ev)) continue;
        for (u32 k = 0; k < n_own; k++)
            if (osk_rec_lookup_str(&CB.strp, own[k].event, ov, sizeof ov) && !strcasecmp(ev, ov)) a = own[k];
        osk_combat_attack_add(c->atk, w, ev, a.flags, a.chance, a.damage_mult, a.stagger, armed);
    }
    osk_combat_attack_end(c->atk, w);
}
static OskCombatant *cb_register(u32 ref, u32 npc_id) {
    OskCombatant *c = osk_combatant_get(ref);
    if (c) {
        osk_combatant_touch(c);
        return c;
    }
    c = osk_combatant_add(ref);
    if (!c) return NULL;
    OskRecNpc n;
    OskRecRace r;
    OskQuestActorStats st;
    const int have_s = osk_quest_app_sys() && osk_quest_actor_stats(osk_quest_app_sys(), ref, npc_id, &st);
    const int have_n = osk_rec_lookup_row(&CB.npc, have_s ? st.npc : npc_id, &n, sizeof n);
    const int have_r = have_n && osk_rec_lookup_row(&CB.race, n.race, &r, sizeof r);
    if (!have_s) { /* without the quest system: as the record has it */
        memset(&st, 0, sizeof st);
        st.health = have_n && n.health ? (f32)n.health : 50.f, st.magicka = have_n ? (f32)n.magicka : 50.f, st.stamina = have_n ? (f32)n.stamina : 50.f;
        if (have_n) memcpy(st.skill, n.skill_values, sizeof st.skill);
    }
    f32 h = fmaxf(1.f, st.health); /* (Helgen's prisoners and the like have one) */
    { /* T-CHARS4 HOST tests: OSK_NPC_HEALTH_MUL=0.1 shortens fights (a 565-health dragon vs a 7-damage sword) */
        const char *e = getenv("OSK_NPC_HEALTH_MUL");
        if (e && atof(e) > 0.0) h *= (f32)atof(e);
    }
    osk_av_init(&c->av, h, st.magicka, st.stamina);
    if (have_r) { /* RACE DATA regen rates (percent of the maximum a second): creatures differ from the playable races */
        c->av.rate[0] = fmaxf(0.f, r.regen_health), c->av.rate[1] = fmaxf(0.f, r.regen_magicka), c->av.rate[2] = fmaxf(0.f, r.regen_stamina);
    }
    cb_npc_regen(c);
    c->attack.npc_attacker = 1;
    c->attack.unarmed = 1;
    c->attack.weapon_damage = have_r && r.unarmed_damage > 0.f ? r.unarmed_damage : 4.f;
    c->attack.skill = (f32)st.skill[0];
    /* RACE DATA unarmed reach is in game units (WolfRace 64), not a fCombatDistance multiplier like WEAP reach
     * (T-CHARS4: creatures have no ATTA weapon, so 64 * 141 = 9024 units made wolves "attack" from 500 units away) */
    c->reach = have_r && r.unarmed_reach > 4.f ? r.unarmed_reach
               : (have_r && r.unarmed_reach > 0.f ? r.unarmed_reach : 1.f) * CB.gmst.combat_distance;
    c->other_damage = c->attack.weapon_damage, c->other_reach = c->reach;
    c->def.block_skill = (f32)st.skill[3];
    cb_held(c, npc_id, st.skill);
    c->def.mass = have_r && r.mass > 0.f ? r.mass : 1.f;
    c->def.health_mult = 0.f; /* set with each blow: the difficulty can change */
    cb_attack_data(c, have_s ? st.npc : npc_id, have_n ? n.race : 0u);
    /* Hostility toward the player: Skyrim's rule (osk_quest_actor_hostile, checked every 15 frames in the combat loop:
     * Aggressive = attacks ENEMIES only (an enemy faction reaction with a faction the player is in), Very Aggressive =
     * enemies and neutrals, plus script StartCombat and faction changes). It used to be "AIDT aggression >= 1" here,
     * which made every Aggressive townsperson, guard and soldier (Alvor, Gerdur, Hadvar, Ralof...) attack the player.
     * Without the quest system only Very Aggressive / Frenzied (bandits) start hostile. */
    if (have_n && n.ai[0] >= 2 && !osk_quest_app_sys()) c->flags |= OSK_CBT_F_HOSTILE;
    if (have_n && (n.acbs_flags & 0x2)) c->flags |= OSK_CBT_F_ESSENTIAL;
    cb_essential(c);
    for (int k = 0; k < 3; k++) { /* what scripts did to it before it was here */
        f32 hurt = 0.f;
        osk_quest_actor_value_take(osk_quest_app_sys(), ref, OSK_AV_IDX_HEALTH + k, &c->av.base[k], &hurt);
        c->av.base[k] = fmaxf(1.f, c->av.base[k]);
        c->av.cur[k] = fmaxf(0.f, c->av.base[k] - fmaxf(0.f, hurt));
    }
    cb_out_of_health(c);
    return c;
}

/* ---- Health, Magicka and Stamina by script (app_skills.h) */
static void cb_out_of_health(OskCombatant *c) { /* not by a blow: a script, a trap */
    if (c->av.cur[0] > 0.f || (c->flags & OSK_CBT_F_DEAD) || osk_actors_is_dead(c->ref_id)) return;
    OskQuestSys *qs = osk_quest_app_sys();
    cb_essential(c);
    if (qs && (c->flags & OSK_CBT_F_ESSENTIAL)) {
        c->av.cur[0] = c->av.base[0] * 0.35f;
        app_bleedout(qs, c->ref_id);
        return;
    }
    c->flags |= OSK_CBT_F_DEAD;
    osk_actors_command(c->ref_id, OSK_ACTOR_CMD_DIE);
    quest_on_kill(c->ref_id, 0);
}
static int live_av_get(u32 actor, int av, int base, f32 *out) {
    const OskActorValues *a = NULL;
    if (!CB.ok) return 0;
    if (actor == 0x14u) a = &CB.pc.av;
    else {
        const OskCombatant *c = osk_combatant_get(actor);
        if (c) a = &c->av;
    }
    if (a) *out = base ? a->base[av - OSK_AV_IDX_HEALTH] : a->cur[av - OSK_AV_IDX_HEALTH];
    return a != NULL;
}
static int live_av_set(u32 actor, int av, int op, f32 amount) {
    if (!CB.ok || !actor) return 0;
    const int k = av - OSK_AV_IDX_HEALTH;
    OskCombatant *c = NULL;
    if (actor != 0x14u) {
        OskActorState as;
        c = osk_combatant_get(actor);
        if (!c && osk_actors_get_loaded(actor, &as) && !as.dead) c = cb_register(actor, as.npc_id);
        if (!c) return 0;
    }
    OskActorValues *a = c ? &c->av : &CB.pc.av;
    if (op != OSK_QAV_MOD) { /* the maximum moves, and what is left of it along with it */
        const f32 full = fmaxf(1.f, op == OSK_QAV_SET ? amount : a->base[k] + amount);
        amount = full - a->base[k];
        a->base[k] = full;
    }
    if (c ? (c->flags & OSK_CBT_F_DEAD) != 0 : CB.pc.dead) return 1; /* no script heals the dead */
    if (!c && s_god_mode && amount < 0.f) return 1;
    a->cur[k] = fmaxf(0.f, fminf(a->base[k], a->cur[k] + amount));
    if (c) cb_out_of_health(c);
    else if (k == 0 && a->cur[0] <= 0.f && !s_immortal) CB.pc.dead = 1;
    return 1;
}

/* The name over an enemy's health bar; a form id never shows there (issue #16): a nameless NPC_ gets a bar without one. */
static void cb_name(u32 ref, u32 npc_id, char *out, u32 cap) {
    if (!app_person_name(ref, npc_id, out, cap)) out[0] = 0;
}

static int cb_cap(u32 ref) {
    for (u32 i = 0; ref && i < CB.cap_n; i++) if (CB.cap_ref[i] == ref) return (int)i;
    return -1;
}
/* Nothing solid between the chests of two bodies. */
static int cb_sees(const f32 a[3], const f32 b[3]) {
    f32 o[3] = {a[0], a[1], a[2] + 100.f}, d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2] - 10.f};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    OskRayHit hit;
    if (l < 1.f || !A.col) return 1;
    d[0] /= l, d[1] /= l, d[2] /= l;
    return !osk_collision_raycast(A.col, o, d, l, &hit);
}
#define CB_BOW_RANGE 1600.f
#define CB_ARROW_MESH osk_path_key("meshes/weapons/iron/ironarrowflight.nif")
static u64 cb_place(void) { return DR.interior ? DR.interior_cell : (u64)DR.cur_world << 32; }
static void quest_npc_combat(u32 actor, u32 target, int state);
static void quest_on_kill(u32 victim, u32 killer);
static void cb_foe_end(OskCombatant *c) {
    c->foe = 0;
    quest_npc_combat(c->ref_id, 0, 0);
}
/* An archer looses an arrow at someone; it strikes what is in its way (cb_arrow_hit). */
static f32 cb_rand(void) { /* 0..1 */
    CB.arrow_seed = CB.arrow_seed * 1664525u + 1013904223u;
    return (f32)(CB.arrow_seed >> 8) / 16777216.f;
}
/* ---- what fights sound like (strike_sounds.h) */
static void cb_shout(u32 ref, u32 what);
/* A blow that lands: the striker's weapon (or teeth) on the struck one's hide, or on the shield or weapon in the way. */
static void cb_blow_sound(u32 striker, u32 struck, int blocked, const f32 feet[3], f32 height) {
    const f32 at[3] = {feet[0], feet[1], feet[2] + height * 0.6f};
    OskActorHeard o;
    u16 set = OSK_CSND_NONE, mat = OSK_CSND_NONE;
    if (CB.by_arrow) set = osk_strike_arrow_set();
    else if (striker == 0x14u) {
        const OskCsndWeapon *w = osk_strike_weapon(osk_item_base(CB.weapon_form));
        if (w) set = w->set;
    } else if (osk_actors_heard(striker, &o)) {
        const OskCsndWeapon *w = o.armed && o.weapon ? osk_strike_weapon(o.weapon) : NULL;
        const OskCsndRace *r = osk_strike_race(o.race);
        set = w ? w->set : r ? r->set : set;
    }
    if (struck == 0x14u) {
        if (blocked) {
            mat = CB.shield_form ? osk_strike_armor_mat(osk_item_base(CB.shield_form)) : (u16)OSK_CSND_NONE;
            if (mat == OSK_CSND_NONE) { /* (the sound of one weapon on another is the stopped one's) */
                const OskCsndWeapon *w = osk_strike_weapon(osk_item_base(CB.weapon_form));
                if (w) mat = w->block_mat;
            }
        }
        if (mat == OSK_CSND_NONE) {
            const OskCsndRace *r = osk_strike_race(osk_app_player_look() && osk_app_player_look()->race ? osk_app_player_look()->race : CB_FORM_NORD_RACE);
            if (r) mat = r->mat;
        }
    } else if (osk_actors_heard(struck, &o)) {
        const OskCsndRace *r = osk_strike_race(o.race);
        if (r) mat = r->mat;
    }
    osk_strike_hit(set, mat, struck == 0x14u ? NULL : at, 1.f);
}
static void cb_named_sound(const char *name, const f32 *at) {
    const OskSoundDesc *d = osk_audio_find_desc_by_name(name);
    if (!d) { /* (some clips have the names without it) */
        char sd[64];
        snprintf(sd, sizeof sd, "%sSD", name);
        d = osk_audio_find_desc_by_name(sd);
    }
    const OskVoice v = d ? osk_audio_play_desc(d, at, 1.f) : 0;
#ifdef OSK_HOST
    if (getenv("OSK_SOUND_TRACE")) OSK_LOGI("sounds: %s%s", name, !d ? " (none)" : v ? "" : " (not played)");
#endif
    (void)v;
}
static const char *event_sound(const char *e) { /* the SNDR a clip's event asks for */
    if (!strncmp(e, "SoundPlay.", 10)) return e + 10;
    return NULL;
}
/* issue #4: a dragon's bite (NPCDragonAttackBite: its jaws, at the head end of the body). At most one a second: the
 * tower clip's 'Open' and the attack callback can both ask for the same bite. */
static void cb_dragon_bite(u32 ref, const f32 pos[3]) {
    static u32 last_ref;
    static f32 last_t = -10.f;
    const f32 now = A.env_state.time_seconds;
    if (ref == last_ref && now - last_t < 1.f && now >= last_t) return;
    last_ref = ref, last_t = now;
    const f32 at[3] = {pos[0], pos[1], pos[2] + 300.f};
    cb_named_sound("NPCDragonAttackBite", at);
}
#define FXM_BREATH "meshes/magic/magdragonfire01.nif"
#define FXM_BREATH_FROST "meshes/magic/magdragonfrost01.nif" /* frost dragons (AbDragonFrost): DragonFrostBreath PROJ model */
#define FXM_BREATH_HIT "meshes/effects/impacteffects/fxdragonfireimpact.nif"
#define FXM_BREATH_HAZARD "meshes/effects/fxfire01new.nif"
#define FXM_BLOOD "meshes/effects/impacteffects/bloodsprayimpact01.nif"
#define FXM_BLOOD_ALDUIN "meshes/effects/impacteffects/bloodsprayalduinimpact.nif"
#define FXM_BLOOD_DECAP "meshes/effects/bloodspraydecap01.nif"
#define FXM_BLOOD_LARGE "meshes/effects/impacteffects/bloodspraylargeimpact01.nif"
#define FX_HAZARD_LIFE 7.f  /* FireDragonHazard DATA lifetime */
#define FX_HAZARD_MAX 6
static OskArtId fxe_once(const char *model, const f32 p[3], const f32 axis[3], int col, f32 dur);
/* Something in the clip an actor plays makes a sound (or an effect). */
static void cb_actor_event(void *user, u32 ref, const char *e, const f32 pos[3]) {
    (void)user;
#ifdef OSK_HOST
    if (getenv("OSK_EVENT_TRACE")) OSK_LOGI("event: %08x %s", (unsigned)ref, e);
#endif
    if (!strcmp(e, "BloodDecap")) { /* issue #4: the neck of a beheaded actor (pos = the neck); once a session, not again
                                     * when the body is loaded again */
        static u32 s_done[16], s_n;
        for (u32 i = 0; i < s_n && i < 16; i++)
            if (s_done[i] == ref) return;
        s_done[s_n++ % 16] = ref;
        const f32 up[3] = {0.f, 0.f, 1.f};
        OSK_LOGI("fx: %08x beheaded: blood spray %s", (unsigned)ref, fxe_once(FXM_BLOOD_DECAP, pos, up, 2, 1.2f) ? "started" : "had no room");
        /* issue #4: the blade that did it (Helgen's headsman: his axe's BloodFx) */
        const u32 by = osk_actors_weapon_blood_near(pos, 220.f, ref);
        if (by) OSK_LOGI("fx: %08x's weapon is bloody", (unsigned)by);
        return;
    }
    const char *snd = event_sound(e);
    if (snd) {
        const f32 at[3] = {pos[0], pos[1], pos[2] + 90.f};
        cb_named_sound(snd, at);
        return;
    }
    { /* issue #4: a dragon's shout (its words, from the dialogue's VoicePowers lines) and the bite in its tower clip */
        const int k = cb_cap(ref);
        if (k >= 0 && CB.cap_dragon[k]) {
            if (!strcmp(e, "BeginCastVoice")) {
                OskQuestAiDirective d;
                OskQuestSys *qs = osk_quest_app_sys();
                const u32 shout = qs && osk_quest_ai_directive(qs, ref, &d) && d.act == OSK_QAI_ACT_SHOUT ? d.act_form : 0u;
                osk_dialogue_shout_begin(ref, shout);
                return;
            }
            if (!strncmp(e, "Voice_Spell", 11) && (e[11] == 'F' || e[11] == 'f') && !strcmp(e + 12, "ire_Event")) {
                osk_dialogue_shout_release(ref);
                osk_camera_shake_at(&A.camera, pos, 4000.f, 0.4f, 0.8f);
                return;
            }
            if (!strcmp(e, "Open")) {
                cb_dragon_bite(ref, pos);
                OskQuestAiDirective d;
                OskQuestSys *qs = osk_quest_app_sys();
                if (qs && osk_quest_ai_directive(qs, ref, &d) && d.perch == OSK_QAI_PERCH_HOLE && d.target) {
                    osk_quest_activate(qs, d.target, ref);
                    osk_camera_shake_at(&A.camera, pos, 4000.f, 0.9f, 1.f); /* the wall comes in */
                }
                return;
            }
            if (!strcmp(e, "End_Tower_Smash")) {
                OskQuestSys *qs = osk_quest_app_sys();
                if (qs) osk_quest_anim_event(qs, ref, "End_Tower_Smash");
                return;
            }
        }
    }
    OskActorHeard o;
    if (!osk_actors_heard(ref, &o)) return;
    const f32 at[3] = {pos[0], pos[1], pos[2] + 90.f};
    if (!strcmp(e, "weaponSwing") || !strcmp(e, "weaponLeftSwing")) {
        const OskCsndWeapon *w = o.armed && o.weapon ? osk_strike_weapon(o.weapon) : NULL;
        if (w) osk_strike_play(w->swing, at, 1.f);
        cb_shout(ref, OSK_FOURCC('A', 'T', 'C', 'K'));
    } else if (!strcmp(e, "weaponDraw") || !strcmp(e, "weaponSheathe")) {
        const OskCsndWeapon *w = o.weapon ? osk_strike_weapon(o.weapon) : NULL;
        if (w) osk_strike_play(e[6] == 'D' ? w->draw : w->sheathe, at, 1.f);
    } else if ((e[0] == 'F' || e[0] == 'f') && o.dist < 1200.f) {
        osk_strike_step(osk_strike_feet(osk_strike_race(o.race), o.shod), o.running, e, osk_strike_ground(A.col, pos), pos, 1.f);
    }
}
static void cb_player_event(void *user, const OskAnimEvent *ev, const char *e) {
    (void)user, (void)ev;
    const char *snd = e ? event_sound(e) : NULL;
    if (snd) cb_named_sound(snd, NULL);
    else if (e && (!strcmp(e, "weaponSwing") || !strcmp(e, "weaponLeftSwing"))) {
        const OskCsndWeapon *w = CB.weapon_form ? osk_strike_weapon(osk_item_base(CB.weapon_form)) : NULL;
        if (w) osk_strike_play(w->swing, NULL, 1.f);
    }
}
/* The player's own: the weapon coming out, the swing, the bowstring. */
static void cb_player_sounds(void) {
    const u32 a = CB.pc.action;
    const f32 t = CB.pc.action_t * (CB.pc.rate > 0.f ? CB.pc.rate : 1.f);
    const int begun = a != CB.snd_action || t < CB.snd_t;
    const OskCsndWeapon *w = osk_strike_weapon(osk_item_base(CB.weapon_form));
    if (begun && w) {
        if (a == OSK_BODY_ACT_EQUIP) osk_strike_play(w->draw, NULL, 1.f);
        else if (a == OSK_BODY_ACT_UNEQUIP) osk_strike_play(w->sheathe, NULL, 1.f);
    }
    osk_body_action_events(a, begun ? 0.f : CB.snd_t, t, cb_player_event, NULL);
    CB.snd_action = a, CB.snd_t = t;
    if (CB.ground_wait) CB.ground_wait--;
    else CB.ground_wait = 6, CB.ground_mat = osk_strike_ground(A.col, A.player.pos), s_ground_crc = osk_strike_ground_crc(CB.ground_mat);
}
/* ---- what people say (osk_dialogue_bark) */
#define CB_SAYS(a, b, c, d) OSK_FOURCC(a, b, c, d)
/* In a fight: a shout as it strikes (fCombatDialogueAttackMinElapsedTime), a cry as it is struck. */
static void cb_shout(u32 ref, u32 what) {
    OskCombatant *c = osk_combatant_get(ref);
    if (!c || CB.clock < c->shout_at) return;
    if (osk_dialogue_bark(ref, what, 1)) c->shout_at = CB.clock + 1.f + 2.f * cb_rand();
}
/* Each of those about in turn: greets the player who comes close (fAIGreetingTimer, fAIMinGreetingDistance), talks to
 * itself (fIdleChatterCommentTimer), and in a fight says that it begins, taunts (fCombatDialogueTaunt...) and that it is over. */
static void cb_voices(f32 dt, int quiet) {
    CB.clock += dt;
    if (!CB.cap_n || osk_dialogue_active()) return;
    const u32 i = CB.frame % CB.cap_n, ref = CB.cap_ref[i];
    OskCombatant *c = osk_combatant_get(ref);
    if (!c || (c->flags & OSK_CBT_F_DEAD)) return;
    if (c->chat_at <= 0.f) c->chat_at = CB.clock + 5.f + 25.f * cb_rand();
    const int fights = (c->flags & OSK_CBT_F_IN_COMBAT) || c->foe;
    if (fights) c->fight_at = CB.clock;
    if (fights != c->fought && (fights || CB.clock > c->fight_at + 4.f)) {
        c->fought = (u8)fights;
        osk_dialogue_bark(ref, fights ? CB_SAYS('N', 'O', 'T', 'C') : CB_SAYS('C', 'O', 'T', 'N'), fights);
        c->chat_at = CB.clock + (fights ? 3.f + 7.f * cb_rand() : 5.f + 25.f * cb_rand());
        return;
    }
    const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], dz = CB.caps[i].feet[2] - A.player.pos[2];
    const f32 d = sqrtf(dx * dx + dy * dy);
    if (fights) {
        if (CB.clock >= c->chat_at) {
            osk_dialogue_bark(ref, CB_SAYS('T', 'A', 'U', 'T'), 0);
            c->chat_at = CB.clock + 3.f + 7.f * cb_rand();
        }
        return;
    }
    if (quiet || CB.pc.dead || (osk_quest_app_sys() && osk_quest_actor_in_scene(osk_quest_app_sys(), ref))) return;
    OskActorState as;
    if (osk_actors_get(ref, &as) && as.rests == 2) return; /* asleep */
    f32 near = 150.f + CB.caps[i].radius;
#ifdef OSK_HOST
    if (getenv("OSK_HELLO_TEST")) near = 3000.f;
#endif
    if (d < near && fabsf(dz) < 100.f && CB.clock >= c->hello_at && !(c->flags & OSK_CBT_F_HOSTILE)) {
        if (osk_dialogue_bark(ref, CB_SAYS('H', 'E', 'L', 'O'), 0)) c->hello_at = CB.clock + 20.f, c->chat_at = fmaxf(c->chat_at, CB.clock + 10.f);
    } else if (d < 900.f && CB.clock >= c->chat_at) {
        osk_dialogue_bark(ref, CB_SAYS('I', 'D', 'L', 'E'), 0);
        c->chat_at = CB.clock + 5.f + 25.f * cb_rand();
    }
}
/* What flies for an AMMO (its PROJ's model); *a is its row, zeroed where it has none. */
static u64 cb_arrow_mesh(u32 ammo, OskRecAmmo *a) {
    OskRecProj p;
    memset(a, 0, sizeof *a);
    return ammo && osk_rec_lookup_row(&CB.ammo, ammo, a, sizeof *a) && osk_rec_lookup_row(&CB.proj, a->projectile, &p, sizeof p) && p.model_key &&
                   osk_assets_find(p.model_key, NULL) ? p.model_key : CB_ARROW_MESH;
}
static void cb_npc_looses(const OskCombatant *c, u32 i, const f32 to[3], f32 up) {
    const f32 *p = CB.caps[i].feet;
    const f32 at[3] = {to[0], to[1], to[2] + up};
    f32 from[3] = {p[0], p[1], p[2] + CB.caps[i].height * 0.78f}, d[3];
    osk_arrow_aim(from, at, OSK_ARROW_SPEED, d);
    /* fBowNPCSpreadAngle: up to 4 degrees off, mostly less */
    u32 r = CB.arrow_seed = (CB.arrow_seed + c->ref_id) * 1664525u + 1013904223u;
    const f32 a = (f32)(r >> 22) * (6.2831853f / 1024.f), off = (f32)((r >> 8) & 1023u) / 1023.f * 0.0698f;
    const f32 side = cosf(a) * off, rise = sinf(a) * off, h = sqrtf(d[0] * d[0] + d[1] * d[1]);
    if (h > 1e-3f) {
        const f32 dx = d[0], dy = d[1];
        d[0] += dy / h * side, d[1] -= dx / h * side, d[2] += rise;
        const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        d[0] /= l, d[1] /= l, d[2] /= l;
    }
    for (int k = 0; k < 3; k++) from[k] += d[k] * 40.f;
    OskArrowFire af;
    OskRecAmmo am;
    memset(&af, 0, sizeof af);
    af.shooter = c->ref_id, af.mesh = cb_arrow_mesh(c->ammo, &am);
    if (c->ammo && !(am.flags & 0x2u)) af.ammo = c->ammo; /* (non-playable: nobody picks it up) */
    memcpy(af.from, from, sizeof af.from), memcpy(af.dir, d, sizeof af.dir);
    af.speed = OSK_ARROW_SPEED, af.gravity = OSK_ARROW_FALL; /* what osk_arrow_aim reckons with */
    af.damage = c->attack.weapon_damage, af.shooter_skill = c->attack.skill;
    af.place = cb_place();
    osk_arrows_fire_ex(&af);
    if (getenv("OSK_FIGHT_TRACE")) OSK_LOGI("combat: %08x shoots %08x for %.0f", (unsigned)c->ref_id, (unsigned)c->ammo, (double)af.damage);
}
/* ---- issue #4: the game's own effect models at gameplay events (fx/particles.h osk_particles_fx_*): Alduin's fire breath
 * (PROJ DragonFireProjectile02 -> magic/magdragonfire01.nif, IPCT MAGDragonFireImpact01, HAZD FireDragonHazard), blood
 * (IPCT BloodSprayImpactRed, ARTO BloodSprayDecap01). osk-particles converts them (convert_all.py --mesh list). */
typedef struct FxBreath {
    u32 ref;
    u8 frost;
    OskArtId fx; /* the stream: its particles and its glow cone (MAGdragonFireGlowLong), app/fx_art.h */
    f32 last, hit_t, haz_t;
} FxBreath;
/* Dragon breath cone material animation (AutoPlay 2.333s, clamp):
 * Fire (magdragonfire01.nif): Color/Alpha ramp [0, 0.067], hold 1.0 in [0.067, 2.0], fade [2.0, 2.333]; VOff scrolls
 * 0->5 over 2.3333s -> looping [0.067, 1.9336667) spans 1.8666667s = exact 4.000 UV cycles with zero seam!
 * Frost (magdragonfrost01.nif): Alpha ramp [0, 0.167], hold 1.0 in [0.167, 2.0], fade [2.0, 2.333]; VOff scrolls
 * 0->9 over 2.3333s -> looping [0.167, 1.9818148) spans 1.8148148s = exact 7.000 UV cycles with zero seam! */
static const OskArtTime kFxeBreathFireTime = {1.9336667f, 2.0f, 0.333f, 0.067f};
static const OskArtTime kFxeBreathFrostTime = {1.9818148f, 2.0f, 0.333f, 0.167f};
static struct {
    f32 clock;
    FxBreath breath[4];
    OskArtId hazard[FX_HAZARD_MAX];
    f32 hazard_pos[FX_HAZARD_MAX][3];
    u32 hazard_next;
} FXE;

#define fxe_frame osk_art_frame_at
static OskArtId fxe_once(const char *model, const f32 p[3], const f32 axis[3], int col, f32 dur) {
    f32 m[12];
    fxe_frame(m, p, axis, col);
    return osk_art_start(osk_path_key(model), m, dur, NULL);
}
/* The blood a race sprays when struck (the game's IPCT per race material): Alduin his own, dragons the large spray,
 * skeletons none; everyone else red. NULL = none. */
static const char *fxe_blood_model(u32 ref) {
    OskActorHeard o;
    const u32 race = ref == 0x14u ? 0u : osk_actors_heard(ref, &o) ? o.race : 0u;
    switch (race) {
    case 0x000E7713u: return FXM_BLOOD_ALDUIN;                    /* AlduinRace */
    case 0x00012E82u: case 0x001052A3u: return FXM_BLOOD_LARGE;   /* DragonRace, UndeadDragonRace */
    case 0x000B7998u: case 0x000B9FD7u: case 0x000EB872u: case 0x000EBE18u: return NULL; /* skeletons */
    default: return FXM_BLOOD;
    }
}
/* An arrow's blow: the blood comes where it went in (cb_arrow_hit), not on the capsule's side. */
static const f32 *s_fx_hit_at, *s_fx_hit_dir;
/* Blood where a blow lands: on the struck capsule's side that faces the striker, at chest height. */
static void fxe_blood(const f32 feet[3], f32 height, f32 radius, const f32 from[3], u32 victim) {
    const char *model = fxe_blood_model(victim);
    if (!model) return;
    if (s_fx_hit_at && s_fx_hit_dir) {
        const f32 n[3] = {-s_fx_hit_dir[0], -s_fx_hit_dir[1], -s_fx_hit_dir[2]};
        fxe_once(model, s_fx_hit_at, n, 2, 0.35f);
        return;
    }
    f32 d[3] = {from[0] - feet[0], from[1] - feet[1], 0.f};
    f32 l = sqrtf(d[0] * d[0] + d[1] * d[1]);
    if (l < 1.f) d[0] = 0.f, d[1] = 1.f, l = 1.f;
    d[0] /= l, d[1] /= l;
    const f32 p[3] = {feet[0] + d[0] * radius * 0.8f, feet[1] + d[1] * radius * 0.8f, feet[2] + height * 0.7f};
    const f32 n[3] = {d[0] * 0.8f, d[1] * 0.8f, 0.6f};
    fxe_once(model, p, n, 2, 0.35f);
}
/* One fire-breath tick of a dragon: the flame stream follows the mouth; where it meets the ground, impact flames and,
 * every so often, a burning patch that lasts the hazard's lifetime. */
static void fxe_breath_tick(u32 ref, const f32 o[3], const f32 dir[3]) {
    FxBreath *b = NULL, *free_b = NULL;
    for (int i = 0; i < 4; i++) {
        if (FXE.breath[i].ref == ref) { b = &FXE.breath[i]; break; }
        if (!FXE.breath[i].fx && !free_b) free_b = &FXE.breath[i];
    }
    if (!b) {
        if (!free_b) return;
        b = free_b;
        memset(b, 0, sizeof *b);
        b->ref = ref;
        OskQuestSys *qs = osk_quest_app_sys();
        b->frost = (u8)(qs && osk_quest_npc_has_spell(qs, ref, 0x000F77F9u) && osk_art_has(osk_path_key(FXM_BREATH_FROST)));
    }
    f32 m[12];
    fxe_frame(m, o, dir, 1); /* projectile models point along +Y */
    if (b->fx && osk_art_alive(b->fx) && FXE.clock - b->last < 0.3f) osk_art_move(b->fx, m);
    else {
        b->fx = osk_art_start(osk_path_key(b->frost ? FXM_BREATH_FROST : FXM_BREATH), m, 0.f,
                              b->frost ? &kFxeBreathFrostTime : &kFxeBreathFireTime);
        OSK_LOGI("fx: dragon %08x %s breath %s at %.0f %.0f %.0f towards %.2f %.2f %.2f", (unsigned)ref, b->frost ? "frost" : "fire",
                 b->fx ? "started" : "had no room", (double)o[0], (double)o[1], (double)o[2], (double)dir[0], (double)dir[1], (double)dir[2]);
    }
    b->last = FXE.clock;
    if (FXE.clock - b->hit_t < 0.2f) return;
    b->hit_t = FXE.clock;
    OskRayHit h;
    if (!A.col || !osk_collision_raycast(A.col, o, dir, 2600.f, &h)) return;
    if (b->frost) return; /* frost: no fire on the ground */
    fxe_once(FXM_BREATH_HIT, h.point, h.normal, 2, 0.667f);
    if (h.normal[2] < 0.6f || FXE.clock - b->haz_t < 0.6f) return;
    for (u32 i = 0; i < FX_HAZARD_MAX; i++) { /* one patch per spot */
        const f32 *q = FXE.hazard_pos[i];
        if (FXE.hazard[i] && osk_art_alive(FXE.hazard[i]) &&
            (q[0] - h.point[0]) * (q[0] - h.point[0]) + (q[1] - h.point[1]) * (q[1] - h.point[1]) < 150.f * 150.f)
            return;
    }
    b->haz_t = FXE.clock;
    const u32 k = FXE.hazard_next++ % FX_HAZARD_MAX;
    if (FXE.hazard[k]) osk_art_stop(FXE.hazard[k]);
    FXE.hazard[k] = fxe_once(FXM_BREATH_HAZARD, h.point, h.normal, 2, FX_HAZARD_LIFE);
    memcpy(FXE.hazard_pos[k], h.point, sizeof h.point);
}
static int fxe_breath_ready(void) { return osk_art_has(osk_path_key(FXM_BREATH)); }
/* Dev check (issue #4): ux0:data/opensk/fxtest.txt "MODEL DIST PERIOD DURATION MODE" plays an effect model before the
 * camera every PERIOD s (with capture.txt for a pinned view): MODE 0 = a stream crossing the view from the left (local +Y,
 * like a dragon's breath), 1 = on the ground point DIST ahead, +Z up (impacts, blood, burning ground), 2 = a dragon's
 * exhale for DURATION s from above the view down onto the ground DIST ahead (the whole breath path: stream, cone, impacts,
 * burning ground; MODEL unused). */
static struct { int read, on, mode; char model[160]; f32 dist, period, dur, t, left; } FXT;
static void fxe_test(f32 dt, const OskFrameView *v) {
    if (!FXT.read) {
        FXT.read = 1;
        char path[256];
        snprintf(path, sizeof path, "%sfxtest.txt", osk_data_root());
        FILE *f = fopen(path, "rb");
        if (f) {
            FXT.on = fscanf(f, "%159s %f %f %f %d", FXT.model, &FXT.dist, &FXT.period, &FXT.dur, &FXT.mode) == 5;
            fclose(f);
            OSK_LOGI("fxtest: %s %s every %.1f s (%s)", FXT.on ? "playing" : "bad line in fxtest.txt", FXT.model, (double)FXT.period,
                     osk_particles_fx_has(osk_path_key(FXT.model)) ? "has particles" : "NO particles for it");
        }
    }
    if (!FXT.on || !v) return;
    const f32 *r = v->view, fw[3] = {-r[8], -r[9], -r[10]};
    f32 p[3], d[3];
    if (FXT.mode == 2 && FXT.left > 0.f) { /* the mouth up and to the left, breathing down onto the ground ahead */
        FXT.left -= dt;
        f32 g[3];
        for (int k = 0; k < 3; k++) g[k] = v->cam_pos[k] + fw[k] * FXT.dist;
        f32 gz, n[3];
        if (A.col && osk_collision_terrain_height(A.col, g[0], g[1], &gz, n)) g[2] = gz;
        for (int k = 0; k < 3; k++) p[k] = v->cam_pos[k] + fw[k] * FXT.dist * 0.45f - r[k] * FXT.dist * 0.45f + r[4 + k] * 450.f;
        for (int k = 0; k < 3; k++) d[k] = g[k] - p[k];
        const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int k = 0; k < 3; k++) d[k] /= l;
        fxe_breath_tick(0xFF000001u, p, d);
    }
    if ((FXT.t -= dt) > 0.f) return;
    FXT.t = FXT.period;
    if (FXT.mode == 2) {
        FXT.left = FXT.dur;
    } else if (FXT.mode == 0) {
        for (int k = 0; k < 3; k++) p[k] = v->cam_pos[k] + fw[k] * FXT.dist - r[k] * FXT.dist * 0.6f + r[4 + k] * 150.f;
        for (int k = 0; k < 3; k++) d[k] = r[k] * 0.85f + fw[k] * 0.35f - r[4 + k] * 0.25f;
        f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int k = 0; k < 3; k++) d[k] /= l;
        f32 m[12];
        fxe_frame(m, p, d, 1);
        osk_art_start(osk_path_key(FXT.model), m, FXT.dur, NULL);
    } else {
        for (int k = 0; k < 3; k++) p[k] = v->cam_pos[k] + fw[k] * FXT.dist;
        f32 gz, n[3];
        if (A.col && osk_collision_terrain_height(A.col, p[0], p[1], &gz, n)) p[2] = gz;
        const f32 up[3] = {0.f, 0.f, 1.f};
        fxe_once(FXT.model, p, up, 2, FXT.dur);
    }
}
static void fxe_frame_update(f32 dt, const OskFrameView *v) {
    fxe_test(dt, v);
    FXE.clock += dt;
    for (int i = 0; i < 4; i++) {
        FxBreath *b = &FXE.breath[i];
        if (b->fx && FXE.clock - b->last > 0.3f) { /* the exhale ended: no more flames, the last ones fly on, the cone fades */
            osk_art_stop(b->fx);
            b->fx = 0;
        }
    }
    osk_art_frame(dt);
}

static void cb_npc_strikes(OskCombatant *c, OskCombatant *t);
/* Who shoots with a part of its body strikes with another when its target is near (a dwarven sphere). */
static void cb_near(OskCombatant *c, const f32 *to, const f32 *at, f32 radius) {
    const f32 dx = to[0] - at[0], dy = to[1] - at[1], r = ((c->close ? c->reach : c->other_reach) + radius) * (c->close ? 2.f : 1.2f);
    const int near = osk_actors_by_hand(c->ref_id, dx * dx + dy * dy < r * r);
    if (near == c->close) return;
    const f32 damage = c->attack.weapon_damage, reach = c->reach;
    c->attack.weapon_damage = c->other_damage, c->reach = c->other_reach;
    c->other_damage = damage, c->other_reach = reach;
    c->close = (u8)near;
    if (getenv("OSK_FIGHT_TRACE")) OSK_LOGI("combat: %08x %s, %.0f damage", (unsigned)c->ref_id, near ? "strikes now" : "shoots again", (double)c->attack.weapon_damage);
}
/* One character's blow lands on another. */
static void cb_npc_hit_npc(OskCombatant *c, u32 i) {
    const int j = cb_cap(c->foe);
    OskCombatant *t = j >= 0 ? osk_combatant_get(c->foe) : NULL;
    if (!t || (t->flags & OSK_CBT_F_DEAD)) return;
    const f32 *p = CB.caps[i].feet, *q = CB.caps[j].feet;
    const f32 dx = q[0] - p[0], dy = q[1] - p[1], d2 = dx * dx + dy * dy;
    if (c->ranged && osk_actors_has_bow(c->ref_id)) { cb_npc_looses(c, i, q, CB.caps[j].height * 0.6f); return; }
    const f32 rr = c->reach + CB.caps[i].radius + CB.caps[j].radius;
    if (d2 > rr * rr || fabsf(q[2] - p[2]) > 160.f) return;
    cb_npc_strikes(c, t);
}
/* issue #4: actors the quest has in bleedout go down (osk_actors_set_bleedout) and get up when it ends. Work only while
 * someone is down: a check every 15 frames over at most BLEED_MAX refs. */
#define BLEED_MAX 16
static struct { u32 ref[BLEED_MAX]; u32 n; } BL;
static void app_bleedout(OskQuestSys *qs, u32 ref) {
    osk_quest_actor_bleedout(qs, ref);
    if (!osk_quest_actor_bleeding(qs, ref)) return;
    osk_actors_set_bleedout(ref, 1);
    OskCombatant *bc = osk_combatant_get(ref);
    if (bc) bc->av.essential_down = 1;
    for (u32 i = 0; i < BL.n; i++) if (BL.ref[i] == ref) return;
    if (BL.n < BLEED_MAX) BL.ref[BL.n++] = ref;
}
static void bleed_tick(OskQuestSys *qs) {
    for (u32 i = 0; i < BL.n;) {
        const int down = qs && osk_quest_actor_bleeding(qs, BL.ref[i]);
        osk_actors_set_bleedout(BL.ref[i], down); /* again after a respawn */
        OskCombatant *bc = osk_combatant_get(BL.ref[i]);
        if (bc) bc->av.essential_down = (u8)(down != 0);
        if (down) { i++; continue; }
        BL.ref[i] = BL.ref[--BL.n];
    }
}
/* The blow's push on the body (the ragdoll takes it if it dies of it): an arrow where it went in, a blade at the chest.
 * Tuned to native Skyrim Havok human body masses (2..7 kg per limb, ~80 kg total) so kills collapse with weight. */
static void cb_blow(u32 ref, const f32 feet[3], f32 height, const f32 from[3], int power) {
    f32 at[3], d[3] = {feet[0] - from[0], feet[1] - from[1], 0.f}, j = power ? 1200.f : 600.f;
    if (s_fx_hit_at && s_fx_hit_dir) {
        memcpy(at, s_fx_hit_at, sizeof at), memcpy(d, s_fx_hit_dir, sizeof d);
        j = 450.f;
    } else at[0] = feet[0], at[1] = feet[1], at[2] = feet[2] + height * 0.65f;
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l < 1e-3f) return;
    const f32 J[3] = {d[0] / l * j, d[1] / l * j, d[2] / l * j};
    osk_actors_blow(ref, at, J);
}
static u32 cb_projectile(u32 ammo) {
    OskRecAmmo a;
    return ammo && osk_rec_lookup_row(&CB.ammo, osk_item_base(ammo), &a, sizeof a) ? a.projectile : 0;
}
static u32 cb_weapon_of(u32 actor) {
    OskActorHeard o;
    return osk_actors_heard(actor, &o) && o.armed ? o.weapon : 0;
}
static f32 cb_mass(u32 actor) { /* RACE base mass: what a blow has to move */
    OskActorHeard o;
    OskRecRace r;
    return osk_actors_heard(actor, &o) && o.race && osk_rec_lookup_row(&CB.race, o.race, &r, sizeof r) && r.mass > 0.f ? r.mass : 1.f;
}
/* One of them hits: the blow as it is dealt now, by its race's attack data. TESV.exe FUN_007987b0: a bash is not the
 * weapon's damage but a share of it (or of the shield's rating); a bigger one's blows count by its scale. */
static OskHit cb_npc_blow(const OskCombatant *c, f32 mass, int at_player) {
    OskHit h = c->attack;
    OskActorCombatInfo ci;
    OskRecWeap w;
    h.stagger = 0.f, h.power = 0;
    const f32 scale = osk_actors_ref_scale(c->ref_id);
    h.weapon_damage *= scale;
    if (CB.by_arrow || c->atk[OSK_ATTACK_LIGHT].damage <= 0.f) return h;
    const int tactic = osk_actors_combat_info(c->ref_id, &ci) ? ci.tactic : OSK_TACTIC_NONE;
    const int kind = tactic == OSK_TACTIC_BASH ? OSK_ATTACK_BASH : tactic == OSK_TACTIC_POWER_ATTACK ? OSK_ATTACK_POWER : OSK_ATTACK_LIGHT;
    const OskAttackData *a = &c->atk[kind];
    if (kind == OSK_ATTACK_BASH) {
        const int shield = c->def.shield && c->def.shield_base_ar > 0.f;
        OskBashStagger b;
        memset(&b, 0, sizeof b);
        b.block_skill = c->def.block_skill, b.attack_stagger_mult = a->stagger, b.target_mass = at_player ? CB.gmst.stagger_player_mass : mass;
        b.item = shield ? 1 : c->ranged || (!h.unarmed && c->def.stagger_ar >= CB.gmst.stagger_ar_2h) ? 2 : 0;
        h.kind = OSK_HIT_BASH;
        h.weapon_damage = osk_combat_bash_damage(shield, shield ? c->def.shield_base_ar : h.unarmed ? 0.f : c->def.weapon_base_dmg, c->def.block_skill, 1, &CB.gmst) * a->damage * scale;
        h.stagger = osk_combat_bash_stagger(&b, &CB.gmst);
        return h;
    }
    const u32 form = cb_weapon_of(c->ref_id);
    const f32 ws = form && osk_rec_lookup_row(&CB.weap, form, &w, sizeof w) ? w.stagger : 1.f; /* (FUN_00599fd0: 1 without a weapon) */
    h.stagger = osk_combat_stagger(ws, a->stagger, mass, at_player, 0.f, &CB.gmst);
    h.weapon_damage *= a->damage; /* (the attack's own multiplier is in it: power_mult 1) */
    h.power = kind == OSK_ATTACK_POWER, h.power_mult = 1.f;
    return h;
}
static void cb_dies_of_reflection(OskCombatant *c) { /* actor value ReflectDamage, Reflect Blows */
    if (c->av.cur[0] > 0.f || c->flags & OSK_CBT_F_DEAD) return;
    if (c->flags & OSK_CBT_F_ESSENTIAL) { c->av.cur[0] = 1.f; return; }
    c->flags |= OSK_CBT_F_DEAD;
    osk_actors_command(c->ref_id, OSK_ACTOR_CMD_DIE);
}
static f32 cb_reflects(u32 actor) {
    f32 v = 0.f;
    OskQuestSys *qs = osk_quest_app_sys();
    return qs && osk_quest_actor_value(qs, actor, OSK_AV_REFLECT_DAMAGE, 0, &v) ? v : 0.f;
}
static void cb_npc_strikes(OskCombatant *c, OskCombatant *t) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && osk_quest_actor_bleeding(qs, t->ref_id)) return; /* issue #4: down in bleedout: left alone, as in Skyrim */
    cb_essential(t);
    const OskHit h = cb_npc_blow(c, cb_mass(t->ref_id), 0);
    OskDefense d = t->def;
    d.blocking = (u8)osk_actors_is_blocking(t->ref_id);
    d.reflect_damage = cb_reflects(t->ref_id);
    d.health_mult = osk_difficulty_dealt; /* TESV.exe FUN_0059b150: whoever deals it, only who loses the health counts */
    const OskHitResult r = osk_combat_resolve(&h, &d, &t->av, &CB.gmst);
    if (r.reflected && r.reflect_damage > 0.f) {
        c->av.cur[0] = fmaxf(0.f, c->av.cur[0] - r.reflect_damage);
        cb_dies_of_reflection(c);
        if (c->flags & OSK_CBT_F_DEAD) quest_on_kill(c->ref_id, t->ref_id);
    }
    int killed = r.killed;
    t->last_hit_t = 0.f;
    const int at = cb_cap(t->ref_id);
    if (at >= 0) cb_blow_sound(c->ref_id, t->ref_id, 0, CB.caps[at].feet, CB.caps[at].height);
    const int ac = cb_cap(c->ref_id);
    if (at >= 0 && ac >= 0 && r.damage > 0.f) fxe_blood(CB.caps[at].feet, CB.caps[at].height, CB.caps[at].radius, CB.caps[ac].feet, t->ref_id);
    if (at >= 0 && ac >= 0 && r.damage > 0.f) cb_blow(t->ref_id, CB.caps[at].feet, CB.caps[at].height, CB.caps[ac].feet, 0);
    if (r.damage > 0.f && !CB.by_arrow && fxe_blood_model(t->ref_id)) osk_actors_weapon_blood(c->ref_id); /* issue #4 */
    if (t->av.cur[0] <= 1.f && qs && (t->flags & OSK_CBT_F_ESSENTIAL || osk_quest_actor_protection(qs, t->ref_id) & OSK_QACT_PROTECTED)) {
        killed = 0;
        t->av.cur[0] = t->av.base[0] * 0.35f;
        app_bleedout(qs, t->ref_id);
    }
    quest_hit(t->ref_id, c->ref_id, cb_weapon_of(c->ref_id), CB.by_arrow ? cb_projectile(CB.hit_ammo) : 0,
              (h.power ? OSK_QHIT_POWER : 0u) | (r.block_hit ? OSK_QHIT_BLOCKED : 0u) | (r.critical ? OSK_QHIT_CRITICAL : 0u));
    if (getenv("OSK_FIGHT_TRACE"))
        OSK_LOGI("combat: %08x hits %08x: %.1f -> %.0f/%.0f%s", (unsigned)c->ref_id, (unsigned)t->ref_id, (double)r.damage,
                 (double)t->av.cur[0], (double)t->av.base[0], killed ? " KILLED" : "");
    if (killed) {
        t->flags |= OSK_CBT_F_DEAD;
        osk_dialogue_bark(t->ref_id, OSK_FOURCC('D', 'E', 'T', 'H'), 1);
        osk_actors_command(t->ref_id, OSK_ACTOR_CMD_DIE);
        quest_on_kill(t->ref_id, c->ref_id);
        cb_foe_end(c);
    } else {
        cb_shout(t->ref_id, OSK_FOURCC('H', 'I', 'T', '_'));
        if (r.stagger) osk_actors_command(t->ref_id, OSK_ACTOR_CMD_STAGGER);
        if (!t->foe) t->foe = c->ref_id, quest_npc_combat(t->ref_id, c->ref_id, 1); /* struck: it strikes back */
    }
}
/* Looks for someone to fight, as the quest system has who attacks whom; a few pairs of actors each frame. */
static void cb_find_foe(u32 i) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
    if (!qs || !c || (c->flags & OSK_CBT_F_DEAD) || CB.cap_dragon[i]) return;
    if (s_combat_ai_disabled) { if (c->foe) cb_foe_end(c); return; }
    const f32 *p = CB.caps[i].feet;
    { /* a dragon a script has it fight, or a package has it shoot at */
        OskQuestAiDirective d;
        u32 w = osk_quest_combat_target(qs, c->ref_id);
        if (!w && osk_quest_ai_directive(qs, c->ref_id, &d)) w = d.fires_at;
        const int k = cb_cap(w);
        c->watch = w != 0x14u && k >= 0 && CB.cap_dragon[k] ? w : 0;
    }
    if (osk_quest_actor_bleeding(qs, c->ref_id)) { if (c->foe) cb_foe_end(c); return; }
    if (c->foe) {
        const int k = cb_cap(c->foe);
        const OskCombatant *t = k >= 0 ? osk_combatant_get(c->foe) : NULL;
        const f32 dx = k >= 0 ? CB.caps[k].feet[0] - p[0] : 0.f, dy = k >= 0 ? CB.caps[k].feet[1] - p[1] : 0.f;
        if (!t || (t->flags & OSK_CBT_F_DEAD) || dx * dx + dy * dy > 3000.f * 3000.f || osk_quest_actor_bleeding(qs, c->foe)) cb_foe_end(c);
        else return;
    }
    f32 best = 1400.f * 1400.f;
    u32 foe = 0, tried = 0;
    for (u32 k = 0; k < CB.cap_n && tried < 8; k++) {
        const u32 j = (CB.frame + k) % CB.cap_n;
        if (j == i || CB.cap_dragon[j]) continue;
        const f32 *q = CB.caps[j].feet;
        const f32 dx = q[0] - p[0], dy = q[1] - p[1], d2 = dx * dx + dy * dy;
        const OskCombatant *t = osk_combatant_get(CB.cap_ref[j]);
        if (!t || (t->flags & OSK_CBT_F_DEAD) || d2 >= best || fabsf(q[2] - p[2]) > 300.f) continue;
        tried++;
        if (!osk_quest_actors_hostile(qs, c->ref_id, CB.caps[i].id, t->ref_id, CB.caps[j].id) || osk_quest_actor_bleeding(qs, t->ref_id) ||
            !cb_sees(p, q)) continue;
        best = d2, foe = t->ref_id;
    }
    if (!foe) return;
    c->foe = foe;
    OSK_LOGI("combat: %08x fights %08x", (unsigned)c->ref_id, (unsigned)foe);
    quest_npc_combat(c->ref_id, foe, 1);
}
/* The combat AI's events: a spell, a staff's charge or a healing spell leaves an NPC's hand at the cast clip's SpellFire. */
static void cb_combat_event(void *user, u32 ref, u32 ev, u32 form, const f32 pos[3]) {
    (void)user;
    if ((ev == OSK_ACTOR_CEV_CAST || ev == OSK_ACTOR_CEV_HEAL || ev == OSK_ACTOR_CEV_STAFF) && form) app_magic_npc_cast(ref, ev, form, pos);
}
static void cb_npc_strikes_player(OskCombatant *c, const f32 from[3]);
static void cb_npc_hit_player(void *user, u32 ref) {
    (void)user;
    OskCombatant *c = osk_combatant_get(ref);
    if (!c || (c->flags & OSK_CBT_F_DEAD)) return;
    { /* issue #4: a dragon's bite is heard whomever it is at */
        const int k = cb_cap(ref);
        if (k >= 0 && CB.cap_dragon[k]) cb_dragon_bite(ref, CB.caps[k].feet);
    }
    if (c->target == 2) {
        const int k = cb_cap(ref);
        if (k >= 0) cb_npc_hit_npc(c, (u32)k);
        return;
    }
    if (c->target == 3) { /* at the dragon overhead */
        const int k = cb_cap(ref), w = cb_cap(c->watch);
        if (k >= 0 && w >= 0 && osk_actors_has_bow(ref)) cb_npc_looses(c, (u32)k, CB.caps[w].feet, CB.caps[w].height * 0.5f);
        return;
    }
    if (CB.pc.dead) return;
    for (u32 i = 0; i < CB.cap_n; i++) {
        if (CB.cap_ref[i] != ref) continue;
        const f32 *p = CB.caps[i].feet;
        f32 dx = A.player.pos[0] - p[0], dy = A.player.pos[1] - p[1];
        f32 rr = c->reach + CB.caps[i].radius + 60.f; /* T-CHARS4: from the body surface (a dragon's root is mid-body) */
        if (c->ranged && osk_actors_has_bow(ref)) { cb_npc_looses(c, i, A.player.pos, 80.f); return; }
        if (dx * dx + dy * dy > rr * rr || fabsf(A.player.pos[2] - p[2]) > 160.f) return;
        cb_npc_strikes_player(c, p);
        return;
    }
}
static void cb_npc_strikes_player(OskCombatant *c, const f32 p[3]) {
    const OskHit h = cb_npc_blow(c, 1.f, 1);
    OskHitResult r = osk_pcombat_take_hit(&CB.pc, &h, p, &A.player, &CB.gmst);
    if (r.reflected && r.reflect_damage > 0.f && !(c->flags & OSK_CBT_F_DEAD)) {
        c->av.cur[0] = fmaxf(0.f, c->av.cur[0] - r.reflect_damage);
        cb_dies_of_reflection(c);
        if (c->flags & OSK_CBT_F_DEAD) quest_on_kill(c->ref_id, 0x14u);
    }
    { /* OnHit on the player and what quests hold them as */
        OskActorCombatInfo bi;
        const int bash = !CB.by_arrow && osk_actors_combat_info(c->ref_id, &bi) && bi.tactic == OSK_TACTIC_BASH;
        quest_hit(0x14u, c->ref_id, cb_weapon_of(c->ref_id), CB.by_arrow ? cb_projectile(CB.hit_ammo) : 0,
                  (h.power ? OSK_QHIT_POWER : 0u) | (bash ? OSK_QHIT_BASH : 0u) | (r.block_hit ? OSK_QHIT_BLOCKED : 0u) |
                      (r.critical ? OSK_QHIT_CRITICAL : 0u));
    }
    if (r.damage > 0.f || r.blocked > 0.f) { /* felt: the more of his health it took, a power attack or bash always */
        OskActorCombatInfo ci;
        const int big = !CB.by_arrow && osk_actors_combat_info(c->ref_id, &ci) && (ci.tactic == OSK_TACTIC_POWER_ATTACK || ci.tactic == OSK_TACTIC_BASH);
        const f32 k = osk_camera_hit_strength(r.damage / fmaxf(1.f, CB.pc.av.base[0]), big, r.stagger || r.guard_break, r.blocked > 0.f);
        osk_camera_shake_add(&A.camera, k, 0.2f + 0.35f * k);
    }
    cb_blow_sound(c->ref_id, 0x14u, r.blocked > 0.f, A.player.pos, 128.f);
    if (r.damage > 0.f && A.camera.mode != OSK_CAMERA_FIRST) fxe_blood(A.player.pos, 128.f, 24.f, p, 0x14u); /* seen from behind */
    if (r.damage > 0.f && !CB.by_arrow) osk_actors_weapon_blood(c->ref_id); /* issue #4: the blade that cut the player */
    /* Disease contraction on melee hit from creatures/vampires (Skyrim LE creature chance gated by AV 45 DiseaseResist). */
    if (r.damage > 0.f && !CB.by_arrow && !CB.pc.dead) {
        const int cap_i = cb_cap(c->ref_id);
        if (cap_i >= 0) {
            char nm[64] = {0};
            app_person_name(CB.cap_ref[cap_i], CB.caps[cap_i].id, nm, sizeof nm);
            const OskDisease dis = osk_blessings_disease_of_creature(nm);
            const f32 chance = dis != OSK_DISEASE_COUNT ? osk_blessings_disease_chance(dis) : 0.f;
            if (dis != OSK_DISEASE_COUNT && ((f32)(app_prng_next() % 1000u) * 0.001f) < chance) {
                OskInvEnchBonuses eb;
                osk_inv_total_bonuses(&eb);
                OskBlessingBonuses bbon;
                osk_blessings_compute(&s_bless, 0, &bbon);
                const f32 dres = eb.av_mod[OSK_AV_DISEASE_RESIST] + app_magic_av_bonus_own(OSK_AV_DISEASE_RESIST) + bbon.disease_resist_pct;
                const f32 roll01 = (f32)(app_prng_next() % 1000u) * 0.001f;
                if (osk_blessings_contract_disease(&s_bless, dis, dres, roll01)) {
                    const OskDiseaseInfo *di = osk_blessings_disease_info(dis);
                    OskQuestSys *qs = osk_quest_app_sys();
                    if (qs && di) osk_quest_story_infection(qs, c->ref_id, di->spell_form);
                    char msg[96];
                    snprintf(msg, sizeof msg, "You have contracted %s!", di ? di->name : "a disease");
                    osk_ui_notice(msg);
                    cb_apply_skills();
                }
            }
        }
    }
    /* T-SKILLS: Block trains on the damage blocked, the worn armour's skill on the damage that came through
     * ([ASSUMED] bases; UESP lists "hit while blocking" / "hit while wearing") */
    if (r.blocked > 0.f) app_skills_use(OSK_AV_BLOCK, r.blocked);
    if (r.damage > 0.f && CB.armor_skill_av >= 0 && CB.pc.def.armor_pieces) app_skills_use(CB.armor_skill_av, r.damage);
    OSK_LOGI("combat: %08x hits player: %.1f raw, %.1f taken, %.1f blocked -> health %.0f%s", (unsigned)c->ref_id, (double)r.raw,
             (double)r.damage, (double)r.blocked, (double)CB.pc.av.cur[0], r.killed ? " (killed)" : "");
}

static void cb_dragon_shake(u32 ev, const f32 pos[3]) { /* a dragon's weight and voice, from how far off [ASSUMED] */
    static const struct { f32 radius, strength, seconds; } k[] = {
        [OSK_DRAGON_EV_TAKEOFF] = {1800.f, 0.35f, 0.5f}, [OSK_DRAGON_EV_LAND] = {3500.f, 0.7f, 0.8f},
        [OSK_DRAGON_EV_BREATH] = {2500.f, 0.3f, 0.6f},   [OSK_DRAGON_EV_CRASH] = {5000.f, 1.f, 1.1f},
        [OSK_DRAGON_EV_WING] = {1200.f, 0.35f, 0.4f},    [OSK_DRAGON_EV_TAIL] = {1200.f, 0.45f, 0.4f},
        [OSK_DRAGON_EV_CRASH_LAND] = {5000.f, 1.f, 1.1f}, [OSK_DRAGON_EV_PERCH] = {6000.f, 0.8f, 0.9f},
    };
    if (pos && ev < OSK_ARRAY_COUNT(k)) osk_camera_shake_at(&A.camera, pos, k[ev].radius, k[ev].strength, k[ev].seconds);
}
/* T-CHARS4: dragon fight events. Fire breath: every 0.25 s tick hits the player inside a 17-degree cone within 2000
 * units of the mouth for 3 raw damage [ASSUMED: Skyrim's dragon FireBreath spells scale with the dragon; ~12/s here,
 * reduced by armour]. Land / takeoff / crash reach the dragon's scripts as their animation events (DragonActorScript
 * registers DragonLandEffect, DragonTakeoffEffect, flightCrashLandStart). */
static int cb_dragon_landing(void *user, u32 ref, f32 out[3]) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 m = qs ? osk_quest_landing_marker(qs, ref) : 0;
    u32 w = 0, c = 0;
    if (!m || !osk_quest_ref_position(qs, m, out, &w, &c) || c || DR.interior || w != DR.cur_world) return 0;
    return 1;
}
static void cb_dragon(void *user, u32 ref, u32 ev, const f32 pos[3], const f32 dir[3]) {
    (void)user;
    cb_dragon_shake(ev, pos);
    OskQuestSys *qs = osk_quest_app_sys();
    const char *anim = NULL;
    switch (ev) {
    case OSK_DRAGON_EV_BREATH_TICK: {
        /* Always emit blazing fire & billowing dark smoke from Alduin/dragon jaws (including scripted Helgen attacks!). */
        if (fxe_breath_ready()) fxe_breath_tick(ref, pos, dir); /* issue #4: the game's fire breath model */
        else osk_magic_fx_dragon_breath(pos, dir, 1.0f);
        static f32 s_last_breath_dmg_t = -10.f;
        if (A.env_state.time_seconds - s_last_breath_dmg_t < 0.24f) return;
        const OskCombatant *c = osk_combatant_get(ref);
        if (!c || (c->flags & OSK_CBT_F_DEAD) || CB.pc.dead) return;
        f32 to[3] = {A.player.pos[0] - pos[0], A.player.pos[1] - pos[1], A.player.pos[2] + 90.f - pos[2]};
        f32 d = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        if (d > 2000.f || d < 1.f || (to[0] * dir[0] + to[1] * dir[1] + to[2] * dir[2]) < d * 0.956f) return; /* cos 17 deg */
        s_last_breath_dmg_t = A.env_state.time_seconds;
        OskHit h;
        memset(&h, 0, sizeof h);
        h.weapon_damage = 3.f;
        h.npc_attacker = 1;
        h.kind = OSK_HIT_FIRE;
        int wb = 0;
        f32 mp_rest = 0.f;
        h.weapon_damage = app_magic_ward_absorb_dir(h.weapon_damage, dir, &wb, &mp_rest);
        if (wb) {
            CB.pc.action = OSK_BODY_ACT_STAGGER;
            CB.pc.action_t = 0.f;
            CB.pc.action_len = 0.7f;
            CB.pc.attack_queued = 0;
            h.stagger = 1.2f;
        }
        if (mp_rest > 0.f) CB.pc.av.cur[1] = fminf(CB.pc.av.base[1], CB.pc.av.cur[1] + mp_rest);
        OskHitResult r = osk_pcombat_take_hit(&CB.pc, &h, pos, &A.player, &CB.gmst);
        if ((CB.breath_hits++ % 4u) == 0)
            OSK_LOGI("combat: dragon %08x fire breath hits player: %.1f taken -> health %.0f%s", (unsigned)ref, (double)r.damage,
                     (double)CB.pc.av.cur[0], r.killed ? " (killed)" : "");
        return;
    }
    case OSK_DRAGON_EV_BREATH: OSK_LOGI("combat: dragon %08x breathes fire", (unsigned)ref); return;
    case OSK_DRAGON_EV_TAKEOFF: anim = "DragonTakeoffEffect"; if (qs) osk_quest_dragon_grounded(qs, ref, 0); break;
    case OSK_DRAGON_EV_LAND: anim = "DragonLandEffect"; if (qs) osk_quest_dragon_grounded(qs, ref, 1); break;
    case OSK_DRAGON_EV_CRASH: anim = "flightCrashLandStart"; if (qs) osk_quest_dragon_grounded(qs, ref, 1); break;
    case OSK_DRAGON_EV_SOUL:
        /* MQKillDragonScript's NoDragonAbsorb: the faction MQNoDragonAbsorb, Alduin and Labyrinthian's skeletal dragon */
        if (qs && osk_quest_in_faction(qs, ref, 0x7A0DFu)) { OSK_LOGI("combat: dragon %08x gives no soul", (unsigned)ref); return; }
        if (app_skills()) app_skills()->dragon_souls++;
        OSK_LOGI("combat: dragon %08x soul absorbed (%u unspent)", (unsigned)ref, (unsigned)osk_app_dragon_souls());
        osk_hud_message(&CB.hud, "Dragon soul absorbed");
        /* MQKillDragonScript.DeathSequence ends with "if !MQ104.GetStageDone(90) && MQ104.IsRunning(): SetStage(90)";
         * the dragon's DragonActorScript (base NPC_ VMAD) is not bound to the placed ref here, so the absorb step that
         * Dragon Rising waits for is applied on the engine's soul event (idempotent if the script ran). */
        if (qs && osk_quest_is_running(qs, 0x2610Cu) && !osk_quest_stage_done(qs, 0x2610Cu, 90)) {
            int ok = osk_quest_set_stage(qs, 0x2610Cu, 90);
            OSK_LOGI("combat: MQ104 stage 90 (dragon soul absorbed): %s", ok ? "set" : "refused");
        }
        return;
    default: return;
    }
    u32 n = qs ? osk_quest_anim_event(qs, ref, anim) : 0;
    OSK_LOGI("combat: dragon %08x %s at %.0f %.0f %.0f (%u script receivers)", (unsigned)ref, anim, (double)pos[0], (double)pos[1],
             (double)pos[2], n);
}

/* Capsules of loaded actors from their model-space bone origins (height = highest bone, radius = widest). */
static void cb_gather(void) { /* A1: capsules come from engine/actor (osk_actors_list) */
    OskActorState as[64];
    u32 n = osk_actors_list(as, 64);
    CB.cap_n = 0;
    for (u32 i = 0; i < n; i++) {
        if (as[i].cap_radius <= 0.f) continue; /* no pose yet */
        OskCombatCapsule *c = &CB.caps[CB.cap_n];
        memcpy(c->feet, as[i].pos, sizeof c->feet);
        c->radius = as[i].cap_radius;
        c->height = as[i].cap_height;
        c->id = as[i].npc_id;
        CB.cap_dragon[CB.cap_n] = as[i].dragon != 0;
        OskCombatant *cb = cb_register(as[i].ref_id, as[i].npc_id);
        if (cb && as[i].dead) cb->flags |= OSK_CBT_F_DEAD; /* respawned dead */
        CB.cap_cbt[CB.cap_n] = cb;
        CB.cap_ref[CB.cap_n++] = as[i].ref_id;
    }
}

/* A friend the player struck by mistake lets it go: a few times (iFriendHitCombatAllowed) while there are enemies about,
 * or always when its scripts say so. */
static int cb_forgives(const OskCombatant *c) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (c->flags & OSK_CBT_F_HOSTILE || !qs) return 0;
    const int f = osk_quest_actor_friend(qs, c->ref_id);
    if (f == 2) return 1;
    if (!f) return 0;
    int fight = 0;
    for (u32 i = 0; i < CB.cap_n && !fight; i++) {
        const OskCombatant *o = osk_combatant_get(CB.cap_ref[i]);
        fight = o && o != c && (o->flags & OSK_CBT_F_HOSTILE) && !(o->flags & OSK_CBT_F_DEAD);
    }
    /* Skyrim's friendly-hit allowances: an ally (iAllyHitCombatAllowed 100, iAllyHitNonCombatAllowed 3: the Greybeards
     * take the Unrelenting Force they asked to hear, MQ105 stage 30); a friend only in a fight (iFriendHitCombatAllowed
     * 3, iFriendHitNonCombatAllowed 0) */
    if (f == 3) return c->hits_taken <= (fight ? 100u : 3u);
    return fight && c->hits_taken <= 4u;
}
static void quest_on_combat(u32 actor, int state);
static void cb_angers(OskCombatant *c) {
    const int was = c->flags & OSK_CBT_F_IN_COMBAT;
    c->flags |= OSK_CBT_F_IN_COMBAT | OSK_CBT_F_HOSTILE;
    if (!was) quest_on_combat(c->ref_id, 1);
}
/* A sneak attack does more, by what it is done with (fCombatSneak*Mult) + Sneak perks (Backstab, Deadly Aim, Assassin's Blade). */
static f32 cb_sneak_mult(void) {
    return osk_stealth_sneak_attack_mult(CB.weapon_anim, CB.by_arrow, osk_app_has_perk(OSK_PERK_BACKSTAB),
                                         osk_app_has_perk(OSK_PERK_DEADLY_AIM), osk_app_has_perk(OSK_PERK_ASSASSIN_BLADE));
}
/* A blow of the player's (or an arrow) lands on the one of that capsule. Returns 1 if it did. */
#define CB_PERK_PARALYZING_STRIKE 0x0003AF84u
#define CB_PERK_WARMASTER         0x0003AFA7u
static int cb_player_strikes(u32 i, OskHit h, int power) {
    OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
    if (!c || (c->flags & OSK_CBT_F_DEAD)) return 0;
    const int was_hostile = (c->flags & OSK_CBT_F_HOSTILE) != 0;
    h.power = (u8)power;
    const f32 base_xp_dmg = h.weapon_damage; /* pre-difficulty / pre-perk base damage for Skyrim LE XP */
    const int offhand = !CB.by_arrow && CB.pc.offhand_swing && CB.offhand_form;
    const int w_skill_av = offhand ? CB.offhand_skill_av : CB.weapon_skill_av;
    /* Unarmed must NEVER fall back to OSK_AV_ONE_HANDED (prevents Armsman perks from multiplying unarmed). */
    const int wav = CB.by_arrow ? OSK_AV_MARKSMAN : (h.unarmed ? -1 : w_skill_av);
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    OskBlessingBonuses bbon;
    osk_blessings_compute(&s_bless, 0, &bbon);
    const f32 ench_dmg_pct = wav == OSK_AV_ONE_HANDED ? eb.weapon_dmg_pct[0] :
                             wav == OSK_AV_TWO_HANDED ? eb.weapon_dmg_pct[1] :
                             wav == OSK_AV_MARKSMAN ? eb.weapon_dmg_pct[2] : 0.f;
    if (!h.unarmed) h.weapon_damage *= (1.f + ench_dmg_pct * 0.01f);
    if (!CB.by_arrow && bbon.melee_damage_pct != 0.f) h.weapon_damage *= fmaxf(0.1f, 1.f + bbon.melee_damage_pct * 0.01f);
    const f32 perk_mult = wav >= 0 ? osk_perk_weapon_damage_mult(cb_has_perk, NULL, wav) : 1.f;
    h.weapon_damage *= perk_mult;
    OskStrikePerks sp;
    memset(&sp, 0, sizeof sp);
    const f32 sp_roll = (f32)((app_prng_next() % 1000u) + 1u) * 0.001f;
    osk_pcombat_strike_perks(power && !CB.by_arrow ? osk_pcombat_power_mode(&CB.pc) : OSK_PATK_NONE,
                             wav, cb_has_perk, NULL, sp_roll, &h, &sp);
    /* Skyrim LE: hitting while sneaking & [HIDDEN] (detection < 0.4) is a sneak attack even if target has IN_COMBAT */
    const int sneak_attack = osk_stealth_can_sneak_attack(A.player.sneaking, CB.detection);
    if (sneak_attack) h.weapon_damage *= cb_sneak_mult();
    osk_inv_break_invisibility();
    app_magic_break_invisibility(0);
    OskDefense d = c->def;
    osk_actors_incoming_attack(c->ref_id, 0x14u, A.player.pos);
    d.blocking = (u8)osk_actors_is_blocking(c->ref_id);
    d.reflect_damage = cb_reflects(c->ref_id);
    /* how hard it staggers: the weapon, the attack (only power attacks do by themselves) and what the target weighs */
    const f32 mass = cb_mass(c->ref_id);
    d.mass = mass;
    d.health_mult = osk_difficulty_dealt;
    if (h.kind == OSK_HIT_BASH) {
        OskActorState as;
        OskBashStagger b;
        memset(&b, 0, sizeof b);
        b.block_skill = CB.pc.def.block_skill;
        b.attack_stagger_mult = h.stagger;
        b.target_mass = mass;
        b.item = CB.pc.def.shield && !CB.pc.ranged ? 1 : CB.weapon_anim >= 5 && CB.weapon_anim != 8 ? 2 : 0;
        b.running = osk_actors_get_loaded(c->ref_id, &as) && as.moving && as.combat;
        h.stagger = osk_combat_bash_stagger(&b, &CB.gmst);
    } else if (CB.by_arrow) {
        const f32 bonus = eb.av_mod[OSK_AV_BOW_STAGGER_BONUS] + app_magic_av_bonus_own(OSK_AV_BOW_STAGGER_BONUS);
        h.stagger = fmaxf(h.stagger, osk_combat_stagger(0.f, 0.f, mass, 0, bonus, &CB.gmst)); /* (h: a bolt's own) */
    } else /* only power attacks move anybody (ATKD: 1.0, with bare hands 0.5) */
        h.stagger = osk_combat_stagger(h.unarmed ? 1.f : offhand ? CB.offhand_stagger : CB.weapon_stagger, !power ? 0.f : h.unarmed ? 0.5f : 1.f, mass, 0, 0.f, &CB.gmst);
    if (!osk_combat_brawl_with(&s_brawl, c->ref_id) && !osk_killcam_active(&s_killcam) &&
        osk_combat_would_kill(&h, &d, &c->av, &CB.gmst, NULL)) {
        OskKillmoveIn kmi;
        OskKillmoveOut kmo;
        memset(&kmi, 0, sizeof kmi);
        kmi.kind = CB.by_arrow ? OSK_KILL_RANGED
                 : CB.pc.dual_wield ? OSK_KILL_MELEE_DUAL
                 : h.unarmed ? OSK_KILL_UNARMED
                 : (CB.weapon_anim == 5 || CB.weapon_anim == 6) ? OSK_KILL_MELEE_2H
                 : OSK_KILL_MELEE_1H;
        kmi.lethal = 1;
        kmi.other_hostiles = (u8)(CB.pc.hostiles_engaged > 1 ? CB.pc.hostiles_engaged - 1 : 0);
        kmi.essential = (u8)((c->flags & OSK_CBT_F_ESSENTIAL) != 0);
        kmi.decap_perk = sp.decap_perk;
        kmi.bladed = (u8)(CB.weapon_anim >= 1 && CB.weapon_anim <= 6);
        memcpy(kmi.attacker, A.player.pos, 12);
        kmi.heading = A.player.heading;
        memcpy(kmi.target, CB.caps[i].feet, 12);
        if (osk_combat_killmove_eval(&s_km_cfg, &kmi, &kmo)) {
            const OskCamPath *cp = osk_combat_cam_path((OskCamPathId)kmo.path);
            if (cp) osk_killcam_start(&s_killcam, cp, c->ref_id, A.camera.pos, CB.caps[i].feet);
        }
    }
    OskHitResult r = osk_combat_resolve(&h, &d, &c->av, &CB.gmst);
    if (osk_combat_brawl_with(&s_brawl, c->ref_id)) {
        const int how = CB.by_arrow ? OSK_BRAWL_HIT_PROJECTILE : (h.unarmed ? OSK_BRAWL_HIT_FISTS : OSK_BRAWL_HIT_WEAPON);
        const OskBrawlState bst = osk_combat_brawl_check(&s_brawl, 0x14u, c->ref_id, how, &c->av, &r);
        if (bst != OSK_BRAWL_ACTIVE) {
            const OskBrawlResult br = osk_combat_brawl_end(&s_brawl, &CB.pc.av, &c->av);
            if (br.player_won) { osk_stat_add("Brawls Won", 1); osk_ui_notice("Brawl won!"); }
        }
    }
    if (r.reflected && r.reflect_damage > 0.f && !CB.pc.dead) {
        CB.pc.av.cur[0] = fmaxf(0.f, CB.pc.av.cur[0] - r.reflect_damage);
        if (CB.pc.av.cur[0] <= 0.f) osk_pcombat_kill(&CB.pc);
    }
    if (r.crit_spell && !r.dodged) { /* the spell of a weapon's critical hit */
        s_script_caster = 0x14u;
        app_magic_script_cast(0x14u, r.crit_spell, c->ref_id, script_spell_hit);
        if (c->flags & OSK_CBT_F_DEAD) return 1; /* it died of that, and all was told */
    }
    if (s_perk_engine_ready && !r.dodged && !r.reflected) {
        u32 pspell = 0;
        if (h.kind == OSK_HIT_BASH) {
            pspell = osk_cperk_bash_spell(&s_player_perks, c->ref_id);
        } else {
            OskBlow pb;
            memset(&pb, 0, sizeof pb);
            pb.attacker = &s_player_perks;
            pb.attacker_ref = 0x14u;
            pb.target_ref = c->ref_id;
            pb.weapon = osk_item_base(offhand ? CB.offhand_form : CB.weapon_form);
            pb.anim_type = CB.weapon_anim;
            pb.sneak_attack = (u8)(sneak_attack != 0);
            pspell = osk_cperk_hit_spell(&pb);
        }
        if (pspell) {
            s_script_caster = 0x14u;
            app_magic_script_cast(0x14u, pspell, c->ref_id, script_spell_hit);
            if (c->flags & OSK_CBT_F_DEAD) return 1;
        }
    }
    if (r.disarmed) {
        osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
        osk_ui_notice("Target disarmed!");
    }
    if (!r.dodged && !r.reflected && h.bleed_dps > 0.f && r.damage > 0.f)
        osk_combatant_apply_bleed(c, h.bleed_dps, 6.f);
    if (!r.dodged && !r.reflected && sp.paralyze_s > 0.f) {
        c->paralyze_t = fmaxf(c->paralyze_t, sp.paralyze_s);
        osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
    }
    if (!r.dodged && !r.reflected && sp.stagger > 0.f) {
        r.stagger = 1;
        osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
    }
    /* Weapon enchantment & active poison trigger ONLY when hit actually connected (not dodged or reflected),
     * respecting target elemental/magic resistances and player difficulty dealt multiplier. */
    const u32 active_wform = offhand ? CB.offhand_form : CB.weapon_form;
    if (active_wform && !r.dodged && !r.reflected && (r.damage > 0.f || r.raw > 0.f)) {
        OskWeaponStrikeResult sr;
        if (osk_inv_weapon_strike_hand(active_wform, offhand ? 1 : 0, &sr)) {
            const f32 m_mult = 1.f - fminf(85.f, c->def.magic_resist) * 0.01f;
            const f32 f_mult = (1.f - fminf(85.f, c->def.fire_resist) * 0.01f) * m_mult;
            const f32 fr_mult = (1.f - fminf(85.f, c->def.frost_resist) * 0.01f) * m_mult;
            const f32 s_mult = (1.f - fminf(85.f, c->def.shock_resist) * 0.01f) * m_mult;
            /* (the difficulty is for health alone) */
            const f32 extra = (sr.health_dmg * m_mult + sr.fire_dmg * f_mult + sr.frost_dmg * fr_mult + sr.shock_dmg * s_mult) * osk_difficulty_dealt;
            if (extra > 0.f) {
                c->av.cur[0] -= extra;
                r.damage += extra;
                if (c->av.cur[0] <= 0.f) { c->av.cur[0] = 0.f; r.killed = 1; }
            }
            if (sr.magicka_dmg > 0.f) c->av.cur[1] = fmaxf(0.f, c->av.cur[1] - sr.magicka_dmg * m_mult);
            if (sr.stamina_dmg > 0.f) c->av.cur[2] = fmaxf(0.f, c->av.cur[2] - sr.stamina_dmg * fr_mult);
            if (sr.absorb_health > 0.f) CB.pc.av.cur[0] = fminf(CB.pc.av.base[0], CB.pc.av.cur[0] + sr.absorb_health);
            if (sr.absorb_magicka > 0.f) CB.pc.av.cur[1] = fminf(CB.pc.av.base[1], CB.pc.av.cur[1] + sr.absorb_magicka);
            if (sr.absorb_stamina > 0.f) CB.pc.av.cur[2] = fminf(CB.pc.av.base[2], CB.pc.av.cur[2] + sr.absorb_stamina);
            if (sr.soul_trap_s > 0.f) app_magic_mark_soul_trap(c->ref_id, sr.soul_trap_s);
            if (sr.paralyze_s > 0.f) {
                c->paralyze_t = fmaxf(c->paralyze_t, sr.paralyze_s);
                osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
            }
            if (sr.fear_level > 0.f || sr.turn_undead_level > 0.f) {
                c->flags &= ~(u32)OSK_CBT_F_IN_COMBAT;
                osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
            }
        }
    }
    if ((c->flags & OSK_CBT_F_ESSENTIAL) && c->av.cur[0] <= 0.f) c->av.cur[0] = 1.f, r.killed = 0; /* essential: no death */
    osk_combatant_apply_hit_stagger(c, &r);
    osk_stat_record_hit(r.critical, sneak_attack, sneak_attack && !CB.by_arrow, r.disarmed);
    cb_blow_sound(0x14u, c->ref_id, 0, CB.caps[i].feet, CB.caps[i].height);
    if (r.damage > 0.f) {
        fxe_blood(CB.caps[i].feet, CB.caps[i].height, CB.caps[i].radius, A.player.pos, c->ref_id);
        const f32 up[3] = {0.f, 0.f, 1.f}, bcol[4] = {0.42f, 0.03f, 0.03f, 0.75f};
        app_decal_push(CB.caps[i].feet, up, 18.f, bcol, 30.f);
    }
    if (r.damage > 0.f) cb_blow(c->ref_id, CB.caps[i].feet, CB.caps[i].height, A.player.pos, power);
    /* issue #4: a melee weapon (WEAP animation types 1-6) that cut flesh comes away bloody */
    if (r.damage > 0.f && !CB.by_arrow && CB.weapon_anim >= 1 && CB.weapon_anim <= 6 && fxe_blood_model(c->ref_id)) osk_body_weapon_blood();
    c->hits_taken++;
    const int forgives = cb_forgives(c);
    if (!forgives) cb_angers(c); /* attacked: fights back */
    /* Crime reporting: assaulting or murdering a non-hostile person in view of witnesses (skip during brawls). */
    if (!was_hostile && !forgives && !osk_combat_brawl_with(&s_brawl, c->ref_id) &&
        app_classify_kill(CB.cap_ref[i], CB.caps[i].id, CB.cap_dragon[i]) == OSK_STAT_KILL_PERSON) {
        const OskHold hold = app_current_hold();
        const OskCrimeKind ct = r.killed ? OSK_CRIME_MURDER : OSK_CRIME_ASSAULT;
        app_crime_report_witnessed(hold, ct, 0, r.killed ? 0u : c->ref_id);
        OskQuestSys *qs = osk_quest_app_sys();
        if (qs && ct == OSK_CRIME_ASSAULT) osk_quest_story_assault(qs, c->ref_id, 0x14u, 1);
    }
    c->last_hit_t = 0.f;
    { /* T-QUEST: OnHit on the ref and its alias scripts */
        const int bash = h.kind == OSK_HIT_BASH;
        const u32 with = bash && CB.shield_form ? CB.shield_form : offhand && !bash ? CB.offhand_form : CB.weapon_form;
        quest_hit(c->ref_id, 0x14u, osk_item_base(with), CB.by_arrow ? cb_projectile(CB.hit_ammo) : 0,
                  (power ? OSK_QHIT_POWER : 0u) | (sneak_attack ? OSK_QHIT_SNEAK : 0u) | (bash ? OSK_QHIT_BASH : 0u) |
                      (r.block_hit ? OSK_QHIT_BLOCKED : 0u) | (r.critical ? OSK_QHIT_CRITICAL : 0u));
    }
    if (wav >= 0) app_skills_use(wav, base_xp_dmg); /* T-SKILLS: pre-difficulty base damage */
    if (sneak_attack) {
        app_skills_action(CB.by_arrow ? OSK_SKA_SNEAK_ATTACK_RANGED : OSK_SKA_SNEAK_ATTACK, 0.f);
        char m[64];
        snprintf(m, sizeof m, "Sneak attack for %.1fx damage!", (double)cb_sneak_mult());
        osk_hud_message(&CB.hud, m);
        OSK_LOGI("combat: sneak attack on %08x", (unsigned)c->ref_id);
    }
    CB.npc_hits++;
    if (r.killed) {
        c->flags |= OSK_CBT_F_DEAD;
        osk_dialogue_bark(c->ref_id, OSK_FOURCC('D', 'E', 'T', 'H'), 1);
        osk_actors_command(c->ref_id, OSK_ACTOR_CMD_DIE);
        CB.kills++;
        osk_stat_record_kill(app_classify_kill(CB.cap_ref[i], CB.caps[i].id, CB.cap_dragon[i]));
        app_magic_try_capture_soul(c->ref_id, CB.caps[i].id);
        if (active_wform) {
            OskRecNpc nr;
            const u32 tlv = osk_rec_lookup_row(&CB.npc, CB.caps[i].id, &nr, sizeof nr) && nr.level > 0 ? (u32)nr.level : 1u;
            (void)osk_inv_weapon_soul_siphon(active_wform, offhand ? 1 : 0, c->ref_id, tlv);
        }
        {   /* Recover stuck arrows into the corpse's inventory on death. */
            u32 rec_ammo[8], rec_cnt[8];
            const u32 rn = osk_arrows_recover_actor(c->ref_id, rec_ammo, rec_cnt, 8);
            if (rn > 0) {
                OskInventory *cinv = osk_loot_open(c->ref_id, CB.caps[i].id, OSK_CONT_KIND_CORPSE);
                for (u32 k = 0; cinv && k < rn; k++) osk_inv_add(cinv, rec_ammo[k], (s32)rec_cnt[k], 0);
                if (cinv) osk_loot_touch(c->ref_id);
            }
        }
        {
            char wmsg[96];
            if (osk_crime_witness_killed(&s_crime, c->ref_id, wmsg, sizeof wmsg) > 0 && wmsg[0]) osk_ui_notice(wmsg);
        }
        quest_on_kill(c->ref_id, 0x14u); /* Q3: dead flag, OnDeath, story manager KILL event */
    } else {
        cb_shout(c->ref_id, OSK_FOURCC('H', 'I', 'T', '_'));
        if (r.stagger) osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
    }
    if (power && !CB.by_arrow) osk_camera_shake_add(&A.camera, 0.35f, 0.3f); /* his own arm's jolt */
    CB.enemy_ref = c->ref_id;
    CB.enemy_t = 0.f, CB.enemy_hp = c->av.cur[OSK_AV_HEALTH];
    cb_name(CB.cap_ref[i], CB.caps[i].id, CB.enemy, sizeof CB.enemy);
    CB.last_blow = r.damage;
    OSK_LOGI("combat: player hits %08x (%s)%s: %.1f damage -> %.0f/%.0f%s", (unsigned)c->ref_id, CB.enemy,
             power ? " power" : "", (double)r.damage, (double)c->av.cur[0], (double)c->av.base[0], r.killed ? " KILLED" : "");
    return 1;
}
static int cb_object_hit(const OskRayHit *h, u32 by, u32 source, u32 projectile, u32 flags);
/* A swing lands on one only, the one aimed at; with the Sweep perk a two-handed power attack lands on all it reaches. */
#define CB_PERK_SWEEP 0x0003AF9Eu
static u32 cb_aimed_at(const u8 *hit) {
    f32 best = 1e9f;
    u32 at = CB.cap_n;
    for (u32 i = 0; i < CB.cap_n; i++) {
        const OskCombatant *c = hit[i] ? osk_combatant_get(CB.cap_ref[i]) : NULL;
        if (!c || (c->flags & OSK_CBT_F_DEAD)) continue;
        const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1];
        const f32 off = fabsf(remainderf(atan2f(dx, dy) - A.player.heading, 6.28318531f));
        const f32 score = sqrtf(dx * dx + dy * dy) - CB.caps[i].radius + 150.f * off;
        if (score < best) best = score, at = i;
    }
    return at;
}
/* Something that breaks stands between the player and who is aimed at (the web somebody hangs in, a barricade): it takes the
 * blow. */
static int cb_blow_stops(const OskCombatCapsule *t, u32 source, u32 flags) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const f32 from[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 80.f};
    if (!qs || !A.col || !osk_quest_tables(qs)->dest) return 0;
    /* at three heights: a web is full of holes, and from one spot before Arvel's every blow went through the same one, into
     * him, and never cut it (MS13 8) */
    static const f32 UP[3] = {0.6f, 0.3f, 0.85f};
    for (int i = 0; i < 3; i++) {
        f32 d[3] = {t->feet[0] - from[0], t->feet[1] - from[1], t->feet[2] + t->height * UP[i] - from[2]};
        const f32 len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        OskRayHit h;
        u32 base = 0;
        if (len < 1.f) continue;
        for (int k = 0; k < 3; k++) d[k] /= len;
        if (osk_collision_raycast(A.col, from, d, len, &h) && hit_ref(&h, &base) && osk_rec_find(osk_quest_tables(qs)->dest, base))
            return cb_object_hit(&h, 0x14u, source, 0, flags);
    }
    return 0;
}
static void cb_apply_hits(const u8 *hit, int power) {
    u32 n = 0;
    const int sweeps = (power && CB.pc.power_dir == OSK_PATK_SIDEWAYS && (CB.weapon_anim == 5 || CB.weapon_anim == 6) && osk_app_has_perk(CB_PERK_SWEEP)) ||
                       (s_perk_engine_ready && power && osk_cperk_sweeps(&s_player_perks, osk_item_base(CB.weapon_form)));
    const u32 one = cb_aimed_at(hit);
    for (u32 i = 0; i < CB.cap_n; i++) {
        if (!hit[i] || (!sweeps && (i != one || CB.swing_n))) continue;
        const u32 ref = CB.cap_ref[i];
        const OskCombatant *c = osk_combatant_get(ref);
        if (!c || (c->flags & OSK_CBT_F_DEAD)) continue;
        int dup = 0;
        for (u32 k = 0; k < CB.swing_n; k++) dup |= CB.swing_ref[k] == ref;
        if (dup) continue;
        if (CB.swing_n < 64) CB.swing_ref[CB.swing_n++] = ref;
        if (cb_blow_stops(&CB.caps[i], osk_item_base(CB.weapon_form), power ? OSK_QHIT_POWER : 0u)) continue;
        if (CB.pc.dual_power && CB.pc.dual_wield && CB.offhand_form) {
            /* Dual-wield power attack strikes with both main-hand and offhand weapons. */
            const u8 prev_off = CB.pc.offhand_swing;
            CB.pc.offhand_swing = 0;
            n += (u32)cb_player_strikes(i, CB.pc.weapon, power);
            if (!(c->flags & OSK_CBT_F_DEAD)) {
                CB.pc.offhand_swing = 1;
                n += (u32)cb_player_strikes(i, CB.pc.offhand_weapon, power);
            }
            CB.pc.offhand_swing = prev_off;
        } else {
            const OskHit strike_hit = (CB.pc.offhand_swing && CB.pc.dual_wield && CB.offhand_form) ? CB.pc.offhand_weapon : CB.pc.weapon;
            n += (u32)cb_player_strikes(i, strike_hit, power);
        }
    }
    if (n) osk_pcombat_swing_done(&CB.pc, n);
}

/* ---- arrows (arrows.h) */
static void cb_arrow_look(u32 ammo) { /* the arrows in use: what flies, what they are called */
    CB.ammo_form = ammo;
    OskRecAmmo a;
    CB.arrow_mesh = cb_arrow_mesh(ammo ? osk_item_base(ammo) : 0, &a);
    CB.ammo_name[0] = 0;
    if (!ammo) return;
    OskItemInfo it;
    if (osk_items_get(ammo, &it)) snprintf(CB.ammo_name, sizeof CB.ammo_name, "%s", it.name);
}
/* A weapon, an arrow or a spell meets something that is nobody: its scripts (OnHit), its destruction stages. */
static int cb_object_hit(const OskRayHit *h, u32 by, u32 source, u32 projectile, u32 flags) {
    u32 base = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 ref = qs ? hit_ref(h, &base) : 0;
    return ref && osk_quest_object_hit(qs, ref, base, by, source, projectile, flags);
}
/* The player's blow hit nobody: what the crosshair is on within reach, else what stands in front of the player. */
static int cb_strikes_object(const OskFrameView *v, f32 reach, u32 source, u32 flags) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskRayHit h;
    f32 fwd[3], eye[3];
    if (!qs) return 0;
    aim_ray(v, fwd, eye);
    if (A.col && osk_collision_raycast(A.col, eye, fwd, reach, &h) && cb_object_hit(&h, 0x14u, source, 0, flags)) return 1;
    const f32 d[2] = {sinf(A.player.heading), cosf(A.player.heading)};
    const u32 ref = osk_quest_swing_pick(qs, A.player.pos, d, reach);
    return ref && osk_quest_object_hit(qs, ref, 0, 0x14u, source, 0, flags);
}
static struct { u32 ref, weap, ench, used; } s_trap_arms[16]; /* what things that shoot shot last (script_fire_weapon) */
static u32 s_trap_arms_n;
/* A dart of a trap goes in: the blow, then what its weapon is enchanted with. */
static int cb_trap_shot_lands(const OskArrowHit *h, u32 weap, u32 ench) {
    const u32 who = h->victim == OSK_ARROW_PLAYER ? 0x14u : h->victim;
    OskCombatant *t = who == 0x14u ? NULL : osk_combatant_get(who);
    if (who == 0x14u ? CB.pc.dead : !t || (t->flags & OSK_CBT_F_DEAD)) return 0;
    if (who == 0x14u && h->damage > 0.f) {
        const f32 from[3] = {h->pos[0] - h->dir[0] * 200.f, h->pos[1] - h->dir[1] * 200.f, h->pos[2]};
        OskHit ah;
        memset(&ah, 0, sizeof ah);
        ah.kind = OSK_HIT_ARROW, ah.weapon_damage = h->damage, ah.npc_attacker = 1;
        osk_pcombat_take_hit(&CB.pc, &ah, from, &A.player, &CB.gmst);
    } else if (h->damage > 0.f) live_av_set(who, OSK_AV_IDX_HEALTH, OSK_QAV_MOD, -h->damage * osk_difficulty_dealt); /* (as any blow: who loses the health counts) */
    if (ench) s_script_caster = h->shooter, app_magic_enchant_strike(h->shooter, ench, who, script_spell_hit);
    quest_hit(who, h->shooter, weap, cb_projectile(h->ammo), 0);
    return 1;
}
static int cb_arrow_lands(const OskArrowHit *h) {
    if (h->shooter == OSK_ARROW_PLAYER) {
        OskHit hit;
        memset(&hit, 0, sizeof hit);
        hit.kind = OSK_HIT_ARROW;
        hit.weapon_damage = h->damage;
        hit.skill = h->shooter_skill > 0.f ? h->shooter_skill : app_skill_value(OSK_AV_MARKSMAN);
        osk_combat_apply_hitzone(&hit, NULL, h->zone);
        if (h->bolt) osk_pcombat_bolt_hit(&CB.pc, (f32)((app_prng_next() % 1000u) + 1u) * 0.001f, &hit);
        CB.by_arrow = 1;
        const int ok = h->cap < CB.cap_n && cb_player_strikes(h->cap, hit, 0);
        CB.by_arrow = 0;
        return ok;
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_trap_arms); i++)
        if (s_trap_arms[i].ref == h->shooter) return cb_trap_shot_lands(h, s_trap_arms[i].weap, s_trap_arms[i].ench);
    OskCombatant *c = osk_combatant_get(h->shooter);
    if (h->victim == OSK_ARROW_PLAYER) {
        if (CB.pc.dead) return 0;
        const f32 from[3] = {h->pos[0] - h->dir[0] * 200.f, h->pos[1] - h->dir[1] * 200.f, h->pos[2]};
        if (c && (c->flags & OSK_CBT_F_HOSTILE)) {
            const OskHit now = c->attack; /* (what it was shot with, not what it has by now) */
            c->attack.weapon_damage = h->damage, c->attack.kind = OSK_HIT_ARROW;
            cb_npc_strikes_player(c, from);
            c->attack = now;
        } else if (!c && h->damage > 0.f) {
            /* Fired arrow still deals its snapshotted damage even if the archer died or evicted mid-flight. */
            OskHit ah;
            memset(&ah, 0, sizeof ah);
            ah.kind = OSK_HIT_ARROW;
            ah.weapon_damage = h->damage;
            ah.skill = h->shooter_skill;
            ah.npc_attacker = 1;
            osk_pcombat_take_hit(&CB.pc, &ah, from, &A.player, &CB.gmst);
            quest_hit(0x14u, h->shooter, 0, cb_projectile(h->ammo), 0);
        }
        return 1;
    }
    OskCombatant *t = osk_combatant_get(h->victim);
    if (!t || (t->flags & OSK_CBT_F_DEAD)) return 0;
    if (c && c->foe == t->ref_id) {
        const OskHit now = c->attack;
        c->attack.weapon_damage = h->damage, c->attack.kind = OSK_HIT_ARROW;
        cb_npc_strikes(c, t);
        c->attack = now;
    }
    return 1;
}
/* What has no collision but scripts (or damage stages) that hear of a blow: a lever's handle, a target, a web. */
static int cb_arrow_thing(const f32 from[3], const f32 dir[3], f32 len, OskRayHit *out) {
    const OskQuestSys *qs = osk_quest_app_sys();
    OskWorldPickHit h;
    if (!qs) return 0;
    if (!osk_world_pick_ref(from, dir, len, OSK_PICK_ANY, &h)) {
        /* and from the other end: the pick passes over a cell whose middle lies behind the ray's start within it */
        const f32 to[3] = {from[0] + dir[0] * len, from[1] + dir[1] * len, from[2] + dir[2] * len}, back[3] = {-dir[0], -dir[1], -dir[2]};
        if (!osk_world_pick_ref(to, back, len, OSK_PICK_ANY, &h)) return 0;
        h.dist = len - h.dist;
        for (int k = 0; k < 3; k++) h.normal[k] = back[k];
    }
    if (h.exact || !osk_quest_hears_hit(qs, h.ref_id, h.base_form_id)) return 0;
    memset(out, 0, sizeof *out);
    out->distance = h.dist;
    memcpy(out->point, h.pos, sizeof out->point), memcpy(out->normal, h.normal, sizeof out->normal);
    out->owner = (h.cell_id << 16) | h.ref_index;
    out->tri = OSK_COL_TRI_NONE;
    return 1;
}
static int script_explode(u32 expl, const f32 pos[3], u32 by);
static void hazard_made(u32 ref, u32 hazd, const f32 pos[3]);
static int cb_arrow_strikes(const OskArrowHit *h);
static int cb_arrow_hit(void *user, const OskArrowHit *h) {
    (void)user;
    OskRecAmmo am;
    OskRecProj pr;
    CB.hit_ammo = h->ammo;
    const int r = cb_arrow_strikes(h);
    if (r && h->ammo && osk_rec_lookup_row(&CB.ammo, h->ammo, &am, sizeof am) && osk_rec_lookup_row(&CB.proj, am.projectile, &pr, sizeof pr) && pr.flags & 2u && pr.explosion)
        script_explode(pr.explosion, h->pos, h->shooter == OSK_ARROW_PLAYER ? 0x14u : h->shooter); /* a ballista's bolt goes off */
    return r;
}
static int cb_arrow_strikes(const OskArrowHit *h) {
    if (h->wall) {
        u16 m = osk_strike_mat_of(A.col, h->wall);
        osk_strike_hit(osk_strike_arrow_set(), m != OSK_CSND_NONE ? m : osk_strike_plain(h->wall->terrain), h->pos, 1.f);
        const f32 v[3] = {h->dir[0] * OSK_ARROW_SPEED, h->dir[1] * OSK_ARROW_SPEED, h->dir[2] * OSK_ARROW_SPEED};
        app_phys_hit(h->pos, v, 20.f); /* the cup on the table it struck beside */
        OskActorHeard o;
        const int pc = h->shooter == OSK_ARROW_PLAYER;
        const u32 bow = pc ? osk_item_base(CB.weapon_form) : osk_actors_heard(h->shooter, &o) ? o.weapon : 0;
        cb_object_hit(h->wall, pc ? 0x14u : h->shooter, bow, cb_projectile(h->ammo), 0);
        return 1;
    }
    CB.by_arrow = 1;
    s_fx_hit_at = h->pos, s_fx_hit_dir = h->dir;
    const int r = cb_arrow_lands(h);
    s_fx_hit_at = s_fx_hit_dir = NULL;
    CB.by_arrow = 0;
    return r;
}
/* Where the player's arrow is meant to go: at whoever the crosshair is on or all but on (fAutoAimMaxDegrees, within
 * fAutoAimMaxDistance), else at what is behind the crosshair, a little upwards (f1PArrowTiltUpAngle). */
static void cb_player_aim(const f32 eye[3], const f32 fwd[3], const f32 from[3], f32 speed, int first, f32 out[3]) {
    const f32 cone = (first ? 1.f : 2.f) * 0.0174533f;
    f32 best = 10.f, at[3] = {0, 0, 0};
    for (u32 i = 0; i < CB.cap_n; i++) {
        const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        if (!c || (c->flags & OSK_CBT_F_DEAD)) continue;
        const OskCombatCapsule *k = &CB.caps[i];
        /* the height of the body the crosshair is at */
        const f32 dx = k->feet[0] - eye[0], dy = k->feet[1] - eye[1], h = sqrtf(dx * dx + dy * dy), fh = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1]);
        if (h < 1.f || h > 1800.f || fh < 1e-3f) continue;
        f32 z = eye[2] + fwd[2] / fh * h;
        const f32 lo = k->feet[2] + k->height * 0.35f, hi = k->feet[2] + k->height * 0.9f;
        z = z < lo ? lo : z > hi ? hi : z;
        const f32 d[3] = {dx, dy, z - eye[2]}, l = sqrtf(h * h + d[2] * d[2]);
        const f32 ca = (d[0] * fwd[0] + d[1] * fwd[1] + d[2] * fwd[2]) / l;
        const f32 ang = acosf(ca > 1.f ? 1.f : ca < -1.f ? -1.f : ca) - atan2f(k->radius * 0.8f, l);
        if (ang > cone || ang + l * 1e-5f >= best || !cb_sees(A.player.pos, k->feet)) continue;
        best = ang + l * 1e-5f;
        at[0] = k->feet[0], at[1] = k->feet[1], at[2] = z;
    }
    if (best < 10.f) { osk_arrow_aim(from, at, speed, out); return; }
    OskRayHit rh;
    f32 d = 6000.f;
    const f32 skip = first ? 0.f : 200.f;
    const f32 o[3] = {eye[0] + fwd[0] * skip, eye[1] + fwd[1] * skip, eye[2] + fwd[2] * skip};
    if (A.col && osk_collision_raycast(A.col, o, fwd, d, &rh)) d = rh.distance;
    f32 v[3];
    for (int k = 0; k < 3; k++) v[k] = o[k] + fwd[k] * d - from[k];
    f32 l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l < 1.f) { memcpy(v, fwd, sizeof v); l = 1.f; }
    for (int k = 0; k < 3; k++) v[k] /= l;
    if (d > 300.f) v[2] += (first ? 0.0349f : 0.0436f);
    l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int k = 0; k < 3; k++) out[k] = v[k] / l;
}
static int sun_gazing(void);
static void items_next_ammo(void);
static void cb_arrows_frame(OskAppFrame *F, f32 dt) {
    OskPlayerCombat *pc = &CB.pc;
    OskInventory *inv = osk_inv_player();
    pc->has_ammo = CB.ammo_form && osk_inv_count(inv, CB.ammo_form) > 0;
    if (pc->no_ammo) {
        pc->no_ammo = 0;
        osk_hud_message(&CB.hud, "You have no arrows.");
    }
    if (pc->shot) {
        pc->shot = 0;
        const int first = A.camera.mode == OSK_CAMERA_FIRST;
        f32 fwd[3], right[3], up[3], from[3], d[3];
        osk_camera_basis(&A.camera, fwd, right, up);
        if (first)
            for (int k = 0; k < 3; k++) from[k] = F->view.cam_pos[k] + fwd[k] * 30.f + right[k] * 3.f - up[k] * 5.f;
        else from[0] = A.player.pos[0] + sinf(A.player.heading) * 30.f, from[1] = A.player.pos[1] + cosf(A.player.heading) * 30.f, from[2] = A.player.pos[2] + 100.f;
        f32 proj_sp = 0.f, proj_grav = 0.f;
        osk_arrow_proj_params(CB.ammo_form, &proj_sp, &proj_grav);
        const f32 speed = proj_sp * fmaxf(pc->shot_power, 0.7f); /* fArrowMinBowVelocity */
        cb_player_aim(F->view.cam_pos, fwd, from, speed, first, d);
        OskArrowFire af;
        memset(&af, 0, sizeof af);
        af.shooter = OSK_ARROW_PLAYER;
        af.ammo = CB.ammo_form;
        af.mesh = CB.arrow_mesh;
        memcpy(af.from, from, 12);
        memcpy(af.dir, d, 12);
        af.speed = speed;
        af.gravity = proj_grav;
        af.damage = (pc->weapon.weapon_damage + CB.ammo_damage) * pc->shot_power;
        af.shooter_skill = app_skill_value(OSK_AV_MARKSMAN);
        af.place = cb_place();
        af.bolt = pc->shot_bolt;
        osk_arrows_fire_ex(&af);
        if (osk_quest_app_sys())
            osk_quest_player_bow_shot(osk_quest_app_sys(), osk_item_base(CB.weapon_form), osk_item_base(CB.ammo_form), pc->shot_power, sun_gazing());
        OSK_LOGI("combat: the player looses an arrow (%.2f drawn) from %.0f %.0f %.0f along %.2f %.2f %.2f", (double)pc->shot_power,
                 (double)from[0], (double)from[1], (double)from[2], (double)d[0], (double)d[1], (double)d[2]);
        osk_inv_remove(inv, CB.ammo_form, 1);
        if (osk_inv_count(inv, CB.ammo_form) <= 0) items_next_ammo();
    }
    const OskCombatCapsule me = {{A.player.pos[0], A.player.pos[1], A.player.pos[2]}, 22.f, 128.f * (A.player.height_scale > 0.f ? A.player.height_scale : 1.f), 0x14u};
    const OskArrowWorld w = {A.col, CB.caps, CB.cap_ref, CB.cap_n, A.camera.mode == OSK_CAMERA_FREE ? NULL : &me, cb_place(),
                             app_phys_through, cb_arrow_thing};
    osk_arrows_update(&w, dt, cb_arrow_hit, NULL);
    osk_arrows_draw(&F->view, &F->draws);
}

/* An NPC's spell reached the player (engine/magic applied it): OnHit, and the jolt of it. */
static void cb_player_spell_hit(const OskMagicHitEvent *e) {
    if (e->first) quest_hit(0x14u, e->caster, e->spell, 0, 0);
    if (e->hostile) CB.pc.combat_t = 0.f;
    if (e->damage > 0.f && e->first) {
        const f32 k = osk_camera_hit_strength(e->damage / fmaxf(1.f, CB.pc.av.base[0]), 0, e->archetype == OSK_MGEF_ARCH_STAGGER, 0);
        osk_camera_shake_add(&A.camera, k, 0.2f + 0.35f * k);
    }
    if (e->first && (e->damage > 0.f || e->killed))
        OSK_LOGI("combat: %08x's spell %08x hits player: %.1f -> health %.0f%s", (unsigned)e->caster, (unsigned)e->spell, (double)e->damage,
                 (double)CB.pc.av.cur[0], e->killed ? " (killed)" : "");
}
/* An NPC's spell reached another NPC: as a blow of one at the other (cb_npc_strikes): OnHit, a kill theirs, and who was
 * meant strikes back; a stray one (an ally in the way) is forgiven. */
static void cb_npc_spell_hit(OskCombatant *c, const OskMagicHitEvent *e) {
    OskCombatant *by = osk_combatant_get(e->caster);
    OskQuestSys *qs = osk_quest_app_sys();
    if (e->first) c->hits_taken++, quest_hit(c->ref_id, e->caster, e->spell, 0, 0);
    if (e->hostile) c->last_hit_t = 0.f;
    if (!e->killed && c->av.cur[0] <= 1.f && qs && (c->flags & OSK_CBT_F_ESSENTIAL || osk_quest_actor_protection(qs, c->ref_id) & OSK_QACT_PROTECTED)) {
        c->av.cur[0] = c->av.base[0] * 0.35f;
        app_bleedout(qs, c->ref_id);
        return;
    }
    if (e->killed) {
        c->flags |= OSK_CBT_F_DEAD;
        osk_dialogue_bark(c->ref_id, OSK_FOURCC('D', 'E', 'T', 'H'), 1);
        osk_actors_command(c->ref_id, OSK_ACTOR_CMD_DIE);
        quest_on_kill(c->ref_id, e->caster);
        if (by && by->foe == c->ref_id) cb_foe_end(by);
        return;
    }
    if (e->archetype == OSK_MGEF_ARCH_STAGGER) osk_actors_command(c->ref_id, OSK_ACTOR_CMD_STAGGER);
    if (e->hostile && by && by->foe == c->ref_id && !c->foe) c->foe = e->caster, quest_npc_combat(c->ref_id, e->caster, 1);
}
/* M1: an NPC hit by a player spell (damage already applied by engine/magic): same bookkeeping as a sword hit */
static void cb_magic_hit(u32 ref, u32 npc_id, const OskMagicHitEvent *e) {
    if (!ref) { cb_player_spell_hit(e); return; }
    OskCombatant *c = osk_combatant_get(ref);
    if (!c || ((c->flags & OSK_CBT_F_DEAD) && !e->killed)) return;
    if (e->caster && e->caster != 0x14u) { cb_npc_spell_hit(c, e); return; }
    if (e->first) c->hits_taken++;
    if (e->hostile && osk_combat_brawl_with(&s_brawl, ref)) {
        osk_combat_brawl_check(&s_brawl, 0x14u, ref, OSK_BRAWL_HIT_SPELL, &c->av, NULL);
        osk_combat_brawl_end(&s_brawl, &CB.pc.av, &c->av);
    }
    if (e->hostile && !cb_forgives(c)) cb_angers(c), c->last_hit_t = 0.f;
    if (e->first) CB.npc_hits++, quest_hit(ref, 0x14u, e->spell, 0, 0);
    if (e->push[0] != 0.f || e->push[1] != 0.f) quest_knocked(ref, OSK_QKNOCK_EXPLODE, 0.f);
    if (e->killed) {
        c->flags |= OSK_CBT_F_DEAD;
        osk_actors_command(ref, OSK_ACTOR_CMD_DIE);
        CB.kills++;
        quest_on_kill(ref, 0x14u);
    } else if (e->archetype == OSK_MGEF_ARCH_STAGGER) {
        osk_actors_command(ref, OSK_ACTOR_CMD_STAGGER);
    }
    if (e->hostile) {
        CB.enemy_ref = ref;
        CB.enemy_t = 0.f, CB.enemy_hp = c->av.cur[OSK_AV_HEALTH];
        cb_name(ref, npc_id, CB.enemy, sizeof CB.enemy);
    }
}

/* The enemy health bar (TESV.exe FUN_008620f0): gone the moment its target dies (its health reads 0) or is not in a
 * loaded cell; kept while
 * the target fights the player or keeps losing health; otherwise hidden iEnemyHealthDisplayTime:Interface (2000 ms)
 * after the last loss, or sooner once the target is more than iEnemyHealthDisplayAngle:Interface (90 deg) off the
 * player's heading. The target stays chosen, so the bar comes back when it is hurt again. */
enum { ENEMY_BAR_TIME_MS = 2000, ENEMY_BAR_ANGLE_DEG = 90 };
static OskCombatant *enemy_bar_target(void) {
    OskCombatant *en = CB.enemy_ref ? osk_combatant_get(CB.enemy_ref) : NULL;
    if (!en) return NULL;
    const f32 hp = en->av.cur[OSK_AV_HEALTH];
    if ((en->flags & OSK_CBT_F_DEAD) || hp <= 0.f) {
        CB.enemy_ref = 0;
        return NULL;
    }
    if (hp < CB.enemy_hp) CB.enemy_t = 0.f;
    CB.enemy_hp = hp;
    f32 p[3];
    OskActorState as;
    if (!osk_actors_get_loaded(CB.enemy_ref, &as) || as.dead || !osk_actors_position(CB.enemy_ref, p, NULL)) return NULL; /* not here any more */
    if (en->flags & OSK_CBT_F_IN_COMBAT) return en;
    if (CB.enemy_t * 1000.f > (f32)ENEMY_BAR_TIME_MS) return NULL;
    {
        f32 d = atan2f(p[0] - A.player.pos[0], p[1] - A.player.pos[1]) - A.player.heading;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        if (fabsf(d) * 57.29578f > (f32)ENEMY_BAR_ANGLE_DEG) return NULL;
    }
    return en;
}

/* autoplay (emulator captures without a controller): 3rd person, walk to the nearest live actor, fight */
static int bot_spares(u32 ref); /* foes the test player leaves alone */
static int bot_enemy(const OskCombatant *c, u32 ref);
static void cb_autoplay(OskInput *in, f32 dt) {
    CB.auto_t += dt;
    in->buttons = in->pressed = 0;
    in->lx = in->ly = in->rx = in->ry = 0.f;
    if (DR.phase != OSK_APP_TRANSITION_NONE) return;
    if (app_magic_autoplay() == 2) { /* automagic showcase: raise hands right away, stay in 1st (showcase3: 3rd) person facing forward */
        A.camera.mode = app_magic_showcase_third() ? OSK_CAMERA_THIRD : OSK_CAMERA_FIRST;
        A.camera.pitch = -0.04f;
        if (!CB.pc.weapon_drawn && CB.pc.action == OSK_BODY_ACT_NONE) in->buttons = in->pressed = A.settings.btn_ready;
        return;
    }
    if (CB.auto_t < 4.f) return;
    if (A.camera.mode == OSK_CAMERA_FIRST && (CB.auto_t > 20.f || s_auto_view == 3) && !(app_magic_autoplay() && s_auto_view == 1))
        A.camera.mode = CB.pc.ranged && (CB.auto_t > 60.f || s_auto_view == 1) ? OSK_CAMERA_FIRST : OSK_CAMERA_THIRD; /* 1st person first (autocombat.txt view 3: third person throughout) */
    int best = -1;
    f32 bd = 1e12f;
    for (u32 i = 0; i < CB.cap_n; i++) {
        OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        if (!c || (c->flags & OSK_CBT_F_DEAD) || (!CB.autoplay && !bot_enemy(c, CB.cap_ref[i]))) continue;
        int skip = s_bot && bot_spares(CB.cap_ref[i]);
        for (u32 k = 0; k < 8; k++) skip |= CB.auto_skip[k] == CB.cap_ref[i];
        if (skip) continue;
        f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = dx * dx + dy * dy;
        if (d < bd && d < 4000.f * 4000.f) bd = d, best = (int)i;
    }
    if (!CB.pc.weapon_drawn && CB.pc.action == OSK_BODY_ACT_NONE) { in->buttons = in->pressed = A.settings.btn_ready; return; }
    if (s_auto_view == 2 && !CB.pc.ranged) { /* (view 2: it strikes the air, every third time hard) */
        static u32 k;
        CB.auto_atk_t += dt;
        if (CB.auto_atk_t > 3.f) CB.auto_atk_t = 0.f, k++;
        in->buttons = CB.auto_atk_t < (k % 3u == 2u ? 1.f : 0.1f) ? A.settings.btn_attack : 0;
        in->pressed = CB.auto_atk_t <= dt * 1.5f ? A.settings.btn_attack : 0;
        return;
    }
    if (CB.pc.ranged && s_auto_view == 2) { /* (... or shoots straight ahead) */
        CB.auto_atk_t += dt;
        if (CB.auto_atk_t > 7.f) CB.auto_atk_t = 0.f;
        in->buttons = CB.auto_atk_t < 5.f ? A.settings.btn_attack : 0;
        in->pressed = CB.auto_atk_t <= dt * 1.5f ? A.settings.btn_attack : 0;
        return;
    }
    if (best < 0) return;
    f32 dx = CB.caps[best].feet[0] - A.player.pos[0], dy = CB.caps[best].feet[1] - A.player.pos[1];
    f32 want = atan2f(dx, dy), dh = want - A.camera.yaw;
    while (dh > 3.14159265f) dh -= 6.28318531f;
    while (dh < -3.14159265f) dh += 6.28318531f;
    A.camera.yaw += dh * (dt * 4.f > 1.f ? 1.f : dt * 4.f);
    A.camera.pitch = -0.1f;
    f32 d = sqrtf(bd);
    if (CB.pc.ranged) { /* from where it is seen: the string drawn and held a while, then let go */
        A.camera.pitch = atan2f(CB.caps[best].feet[2] + 60.f - A.player.pos[2] - 110.f, d);
        if (d > 1400.f || !cb_sees(A.player.pos, CB.caps[best].feet)) { in->ly = 1.f; return; }
        CB.auto_atk_t += dt;
        if (CB.auto_atk_t > 4.f) CB.auto_atk_t = 0.f;
        if (CB.auto_atk_t < 2.4f) {
            in->buttons = A.settings.btn_attack;
            if (CB.auto_atk_t <= dt * 1.5f) in->pressed = A.settings.btn_attack;
        }
        return;
    }
    if (CB.cap_ref[best] != CB.auto_ref || d < CB.auto_best - 20.f) CB.auto_ref = CB.cap_ref[best], CB.auto_best = d, CB.auto_stuck = 0.f;
    else if ((CB.auto_stuck += dt) > 4.f && d > osk_pcombat_reach(&CB.pc, &CB.gmst) + 60.f + CB.caps[best].radius &&
             !CB.cap_dragon[best]) { /* unreachable: next one (T-CHARS4: a circling dragon comes back down) */
        CB.auto_skip[CB.auto_skip_n++ % 8] = CB.auto_ref;
        CB.auto_ref = 0;
        return;
    }
    if ((CB.frame % 150) == 0)
        OSK_LOGI("combat: autoplay target %08x at %.0f u (player %.0f %.0f %.0f)", (unsigned)CB.cap_ref[best], (double)d,
                 (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2]);
    if (d > osk_pcombat_reach(&CB.pc, &CB.gmst) * 0.8f + CB.caps[best].radius) { in->ly = d > 600.f ? 1.f : 0.6f; return; }
    if (s_bot) { /* the test player does not swing through a friend standing in front (MQ203 70: Esbern stepped between him
                  * and a skeever, took the blows, and fought him for 150 s): a step aside first */
        const f32 reach = osk_pcombat_reach(&CB.pc, &CB.gmst) + 40.f;
        for (u32 j = 0; j < CB.cap_n; j++) {
            const OskCombatant *o = osk_combatant_get(CB.cap_ref[j]);
            if ((int)j == best || !o || (o->flags & (OSK_CBT_F_DEAD | OSK_CBT_F_HOSTILE))) continue;
            const f32 ox = CB.caps[j].feet[0] - A.player.pos[0], oy = CB.caps[j].feet[1] - A.player.pos[1], od = sqrtf(ox * ox + oy * oy);
            f32 oh = atan2f(ox, oy) - A.camera.yaw;
            while (oh > 3.14159265f) oh -= 6.28318531f;
            while (oh < -3.14159265f) oh += 6.28318531f;
            /* (the swing's arc is wide: Esbern a little to one side took four blows in the Ratway, MQ203 10, and fought him) */
            if (od < reach + CB.caps[j].radius + 60.f && od <= d + 60.f && fabsf(oh) < 1.2f && fabsf(CB.caps[j].feet[2] - A.player.pos[2]) < 150.f) {
                in->lx = oh > 0.f ? -1.f : 1.f;
                return;
            }
        }
    }
    CB.auto_atk_t += dt;
    if (CB.auto_atk_t > 1.1f) { /* every 3rd swing is a power attack (hold) */
        static u32 k;
        CB.auto_atk_t = (++k % 3) == 0 ? -0.5f : 0.f;
        in->buttons = in->pressed = A.settings.btn_attack;
    } else if (CB.auto_atk_t < 0.f) {
        in->buttons = A.settings.btn_attack; /* holding: power attack */
    }
}

static f32 mq_shout_hold(void); /* main-quest run (bot_frame) */
static void mq_shout_aim(f32 *yaw, f32 *pitch);
/* MQ301 "Trap Odahviing" (stage 150 until 180): grounded and kept from flying (DragonAttackStage 4) he goes for the player,
 * and the yoke closes when he walks into trigger 48BB4 (MQ301StartDragonAttackTrigScript, DragonAttackStage 5). The test
 * player stands past the yoke on the porch-door side (the trigger's forward axis, rot z 3.92) and does not fight him. */
static int mq_lure_odahviing(f32 at[3]) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!s_bot || !qs || DR.interior || DR.cur_world != 0x00046033u || !osk_quest_stage_done(qs, 0x00044C56u, 150) ||
        osk_quest_stage_done(qs, 0x00044C56u, 180))
        return 0;
    const OskCombatant *c = osk_combatant_get(0x00045921u);
    if (c && (c->flags & OSK_CBT_F_DEAD)) return 0;
    if (at) at[0] = 30589.4f - 0.7055f * 420.f, at[1] = 4134.8f - 0.7087f * 420.f, at[2] = -208.f;
    return 1;
}
/* Foes the test player leaves alone: Alduin at Helgen, Odahviing while he is lured into the trap. */
static int bot_spares(u32 ref) {
    const OskQuestSys *qs = osk_quest_app_sys();
    return ref == 0x00032db7u || (ref == 0x00045921u && mq_lure_odahviing(NULL)) ||
           (ref == 0x00039655u && qs && osk_quest_get_stage(qs, 0x00039645u) < 35); /* Arvel in the web: the web is what he cuts */
}
/* Arvel on the run with the Golden Claw (MS13 35, no claw yet). */
static int bot_wants_claw(void) {
    const OskQuestSys *qs = osk_quest_app_sys();
    return s_bot && qs && DR.interior && DR.interior_cell == 0x000371deu && osk_quest_get_stage(qs, 0x00039645u) >= 35 &&
           osk_quest_get_stage(qs, 0x00039645u) < 40 && osk_inv_count(osk_inv_player(), 0x00039647u) == 0;
}
static int bot_enemy(const OskCombatant *c, u32 ref) { return (c->flags & OSK_CBT_F_HOSTILE) || (ref == 0x00039655u && bot_wants_claw()); }
/* The test player has someone to fight. */
static u32 bot_foe(void) { /* the first hostile one near him, 0 if none */
    for (u32 i = 0; i < CB.cap_n; i++) {
        const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1];
        if (c && !(c->flags & OSK_CBT_F_DEAD) && bot_enemy(c, CB.cap_ref[i]) && dx * dx + dy * dy < 900.f * 900.f && fabsf(CB.caps[i].feet[2] - A.player.pos[2]) < 150.f) {
            int skip = bot_spares(CB.cap_ref[i]);
            for (u32 k = 0; k < 8; k++) skip |= CB.auto_skip[k] == CB.cap_ref[i];
            if (!skip) return CB.cap_ref[i];
        }
    }
    return 0;
}
/* What bars the test player's way and breaks (Bleak Falls' webs: he was set down past them, Arvel stayed hanging with the
 * Golden Claw and the claw door stayed shut): he strikes it until it is gone, as a player does. */
static struct { f32 t, swing, at[3]; } s_bot_break;
static int bot_breakable(const OskRayHit *h) {
    const OskQuestSys *qs = osk_quest_app_sys();
    u32 base = 0;
    return qs && osk_quest_tables(qs)->dest && hit_ref(h, &base) && osk_rec_find(osk_quest_tables(qs)->dest, base) != NULL;
}
static void bot_break(OskInput *in, f32 dt) {
    const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
    f32 d[3] = {s_bot_break.at[0] - eye[0], s_bot_break.at[1] - eye[1], s_bot_break.at[2] - eye[2]};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    OskRayHit h;
    in->buttons = in->pressed = 0;
    in->lx = in->ly = 0.f;
    s_bot_break.t -= dt;
    if (l < 1.f) { s_bot_break.t = 0.f; return; }
    for (int k = 0; k < 3; k++) d[k] /= l;
    if (!osk_collision_raycast(A.col, eye, d, l + 60.f, &h) || !bot_breakable(&h)) { s_bot_break.t = 0.f; return; }
    A.camera.yaw = atan2f(d[0], d[1]), A.camera.pitch = asinf(d[2]);
    if (!CB.pc.weapon_drawn) {
        if (CB.pc.action == OSK_BODY_ACT_NONE) in->buttons = in->pressed = A.settings.btn_ready;
        return;
    }
    if ((s_bot_break.swing += dt) > 1.2f) s_bot_break.swing = 0.f, in->pressed = A.settings.btn_attack;
    if (s_bot_break.swing < 0.1f) in->buttons = A.settings.btn_attack;
}
static const OskInput *combat_filter_input(const OskInput *in, OskInput *tmp) {
    if (!CB.ok) { /* A1: the player is frozen during dialogue even without the combat module */
        if (!osk_dialogue_active()) return in;
        *tmp = in ? *in : (OskInput){0};
        tmp->buttons = tmp->pressed = 0;
        tmp->lx = tmp->ly = 0.f;
        return tmp;
    }
    *tmp = in ? *in : (OskInput){0};
    if (osk_dialogue_active()) { /* Q2 conversation owns CROSS/CIRCLE/D-pad: the player stands still */
        tmp->buttons = tmp->pressed = 0;
        tmp->lx = tmp->ly = 0.f;
    } else if (CB.autoplay && A.frame.dt > 0.f) { /* not while paused (U1: dt 0) */
        cb_autoplay(tmp, A.frame.dt);
    } else if (s_bot && A.frame.dt > 0.f && bot_foe()) {
        cb_autoplay(tmp, A.frame.dt);
    } else if (s_bot && A.frame.dt > 0.f && s_bot_break.t > 0.f) {
        bot_break(tmp, A.frame.dt);
    }
    const f32 mq_hold = mq_shout_hold();
    if (mq_hold > 0.f && !osk_dialogue_active() && A.settings.btn_shout) { /* main-quest run: a shout held */
        /* standing, facing what it is for, until it goes: walking on, he turned with the path and the cone of Clear
         * Skies went past MQ204's fog (it took the pushback trigger beside him) */
        tmp->lx = tmp->ly = 0.f;
        mq_shout_aim(&A.camera.yaw, &A.camera.pitch);
        tmp->buttons |= A.settings.btn_shout;
        if (mq_hold > 1.75f) tmp->pressed |= A.settings.btn_shout;
    }
    if (!osk_dialogue_active()) app_magic_filter_input(tmp, &A.settings, A.frame.dt, CB.pc.weapon_drawn, CB.autoplay || s_bot); /* M1 */
    if ((tmp->pressed & A.settings.btn_sprint) && CB.pc.av.cur[OSK_AV_STAMINA] < 1.f && !CB.pc.dead)
        CB.stamina_flash = 1; /* T-HUD2: the sprint is refused (osk_pcombat_filter_input), the stamina bar blinks */
    osk_pcombat_filter_input(&CB.pc, &A.settings, tmp);
    CB.in = *tmp; /* combat_frame sees the same (autoplay / masked) input */
    CB.have_in = 1;
    return tmp;
}

/* ---- HUD quest updates (HUDMenu QuestNotification): the journal is diffed twice a second. A named quest whose first
 * objective is displayed shows "Started: <name>" (GMST sHUDStarted) with its displayed objectives; a newly displayed
 * objective of a known quest shows the objective alone; a quest that completes shows "Completed: <name>"
 * (sHUDCompleted) if it ever had an objective displayed. The first poll after init / load only records the state. */
#define QN_QUESTS 128
#define QN_OBJ 32
static struct {
    int init;
    u32 n;
    struct { u32 form; u8 done, nobj; u16 obj[QN_OBJ]; } q[QN_QUESTS];
} QN;

static void qn_push(const char *name, const char *status, const char *const *objs, u32 n) {
    OSK_LOGI("hud: quest update \"%s%s%s\" + %u objective(s)%s%s", status ? status : "", status ? ": " : "", name ? name : "",
             (unsigned)n, n ? ": " : "", n ? objs[0] : "");
    osk_hud_quest_update(&CB.hud, name, status, objs, n);
    /* the sounds the original plays with them (ShowNotification aSoundID / ShowObjectives "UIObjectiveNew") */
    const char *snd = !status ? "UIObjectiveNew" : !strcmp(status, "Completed") ? "UIQuestComplete" : "UIQuestNew";
    const OskSoundDesc *d = osk_audio_find_desc_by_name(snd);
    if (d) osk_audio_play_desc(d, NULL, 1.f);
    else OSK_LOGW("hud: sound %s not in the sound bank", snd);
}

static void quest_notes_poll(OskQuestSys *qs) {
    const void *qt = osk_quest_tables(qs)->qust;
    if (!qt) return;
    static u32 last_gen;
    u32 gen = osk_quest_journal_gen(qs) + 1;
    if (QN.init && gen == last_gen) return;
    last_gen = gen;
    static u32 forms[2048];
    u32 nt = osk_quest_list_touched(qs, forms, 2048);
    for (u32 i = 0; i < nt; i++) {
        const OskRecQust *q = (const OskRecQust *)osk_rec_find(qt, forms[i]);
        if (!q || !q->name) continue; /* unnamed quests never show in the journal */
        int done = osk_quest_is_completed(qs, forms[i]);
        const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_rec_list(qt, q->objectives, 8);
        u16 shown[QN_OBJ];
        u32 ns = 0;
        for (u32 k = 0; k < q->objectives.count && ns < QN_OBJ; k++) {
            int st = osk_quest_objective_state(qs, forms[i], o[k].index);
            if (st > 0 && (st & OSK_QOBJ_DISPLAYED)) shown[ns++] = (u16)o[k].index;
        }
        u32 e = 0;
        while (e < QN.n && QN.q[e].form != forms[i]) e++;
        if (e == QN.n) {
            if (!ns && !done) continue; /* not in the journal yet */
            if (QN.n == QN_QUESTS) continue;
            QN.n++;
            memset(&QN.q[e], 0, sizeof QN.q[e]);
            QN.q[e].form = forms[i];
            /* T-GLITCH2: a quest seen for the first time already done is recorded silently. Only a quest that was in
             * the journal (an objective displayed) announces its completion: scene / radiant helper quests with a FULL
             * name but no objectives ("Riften Scripted Scene North Gate") showed "Completed: ..." while walking around.
             * New, with objectives and already done: announced below once its objectives are recorded. */
            QN.q[e].done = (u8)(done && !ns);
        }
        char txt[OSK_HUD_NOTE_OBJ][OSK_HUD_TEXT_LEN * 2];
        const char *objs[OSK_HUD_NOTE_OBJ];
        u32 nn = 0;
        int started = QN.init && QN.q[e].nobj == 0 && ns > 0 && !done;
        for (u32 k = 0; k < ns; k++) {
            u32 m = 0;
            while (m < QN.q[e].nobj && QN.q[e].obj[m] != shown[k]) m++;
            if (m < QN.q[e].nobj) continue;
            if (QN.q[e].nobj < QN_OBJ) QN.q[e].obj[QN.q[e].nobj++] = shown[k];
            int st = osk_quest_objective_state(qs, forms[i], shown[k]);
            if (!QN.init || done || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) || nn == OSK_HUD_NOTE_OBJ) continue;
            if (osk_quest_objective_text(qs, forms[i], shown[k], txt[nn], sizeof txt[nn]) && txt[nn][0]) {
                objs[nn] = txt[nn];
                nn++;
            }
        }
        if (started) qn_push(osk_quest_name(qs, forms[i]), "Started", objs, nn);
        else if (nn) qn_push(NULL, NULL, objs, nn);
        if (QN.init && done && !QN.q[e].done && QN.q[e].nobj) qn_push(osk_quest_name(qs, forms[i]), "Completed", NULL, 0);
        QN.q[e].done = (u8)done;
    }
    QN.init = 1;
}

/* test aid: osk_app_watch. from: 1 the player's eyes, 2 a free camera at off from the actor */
static struct { u32 ref, frames, taken, from, fly, act_n; f32 every, t, off[3]; int due; } WATCH;
static int watch_free(void);
static int app_stealth_los(void *u, const f32 from[3], const f32 to[3]) {
    (void)u;
    if (!A.col) return 1;
    f32 d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const f32 dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist < 32.f) return 1;
    d[0] /= dist; d[1] /= dist; d[2] /= dist;
    OskRayHit hit;
    return !osk_collision_raycast(A.col, from, d, dist - 20.f, &hit);
}

static int cb_quiet(void);
/* tgm: nothing is ever missing; tim: health does not go below one point. */
static void cb_console_modes(void) {
    if (!s_god_mode && !s_immortal) return;
    if (CB.pc.dead) osk_pcombat_revive(&CB.pc), CB.pc.av.cur[0] = 1.f; /* (on its feet: it lay there as dead, struck and unable to strike) */
    if (s_god_mode) memcpy(CB.pc.av.cur, CB.pc.av.base, sizeof CB.pc.av.cur);
    else if (CB.pc.av.cur[0] < 1.f) CB.pc.av.cur[0] = 1.f;
}
static void combat_frame(OskAppFrame *F, const OskInput *in, f32 dt) {
    if (!CB.ok) return;
    OSK_ZONE_BEGIN("combat");
    CB.frame++;
    cb_console_modes();
    if (BL.n && (CB.frame % 15u) == 0) bleed_tick(osk_quest_app_sys()); /* issue #4 */
    if (CB.have_in) in = &CB.in; /* filtered this frame by combat_filter_input */
    CB.have_in = 0;
    int free_cam = A.camera.mode == OSK_CAMERA_FREE, frozen = DR.phase != OSK_APP_TRANSITION_NONE;
    { /* T-SKILLS: skills changed (use, script, load): refresh the combat copies */
        const OskPlayerSkills *sk = app_skills();
        if (sk && sk->rev != CB.skills_rev) cb_apply_skills();
    }
    /* (the player's last landing and breath are not taken again while the player does not move) */
    osk_pcombat_update(&CB.pc, frozen || free_cam ? NULL : in, &A.settings, frozen || free_cam ? NULL : &A.player, frozen ? 0.f : dt, &CB.gmst);
    osk_pcombat_sync_player(&CB.pc, &A.player);
    A.camera.fov_mult = CB.pc.zoom_fov_mult > 0.f ? CB.pc.zoom_fov_mult : 1.f;
    if (CB.pc.bash_event) {
        int landed = 0;
        u8 bhit[64] = {0};
        f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 95.f};
        if (osk_combat_arc_hits_3d(eye, A.camera.yaw, A.camera.pitch, 130.f, 0.70f, 0.55f, CB.caps, CB.cap_n, bhit)) {
            OskHit bh = osk_pcombat_make_bash_hit(&CB.pc, CB.pc.bash_event >= 2, &CB.gmst);
            for (u32 bi = 0; bi < CB.cap_n; bi++)
                if (bhit[bi]) {
                    if ((landed = cb_player_strikes(bi, bh, CB.pc.bash_event >= 2)) != 0) osk_camera_shake_add(&A.camera, CB.pc.bash_event >= 2 ? 0.45f : 0.3f, 0.3f);
                    break;
                }
        }
        if (!landed)
            cb_strikes_object(&F->view, 190.f, osk_item_base(CB.shield_form ? CB.shield_form : CB.weapon_form),
                              OSK_QHIT_BASH | (CB.pc.bash_event >= 2 ? OSK_QHIT_POWER : 0u));
        CB.pc.bash_event = 0;
    }
    if (!frozen && !free_cam) cb_player_sounds();
    osk_combatants_update(dt, &CB.gmst);
    cb_gather();
    if (!frozen && !free_cam) cb_voices(dt, cb_quiet());
    /* body */
    OskBodyFrame bf;
    /* M1 magic pre-body pass: advance cast state machine & update osk_body_set_magic_state BEFORE osk_body_update so
     * spell hands respond on frame 0 with zero 1-frame lag! */
    world_sys_ensure();
    OskBlessingBonuses frame_bbon;
    {
        const int in_sun = !DR.interior && A.env_ok && A.env_state.hour >= 5.f && A.env_state.hour <= 19.f;
        osk_blessings_compute(&s_bless, in_sun, &frame_bbon);
    }
    AppMagicFrame mf;
    {
        f32 up[3];
        OskInvEnchBonuses eb;
        osk_inv_total_bonuses(&eb);
        u32 cd = 0, cp = 0;
        osk_inv_consume_cures(&cd, &cp);
        if (cd > 0 && osk_blessings_cure_diseases(&s_bless) > 0) {
            osk_ui_notice("All diseases cured.");
            cb_apply_skills();
            osk_blessings_compute(&s_bless, !DR.interior && A.env_ok && A.env_state.hour >= 5.f && A.env_state.hour <= 19.f, &frame_bbon);
        }
        if ((CB.frame % 10u) == 3) cb_player_regen(&eb, &frame_bbon);
        app_magic_set_frame_mods(CB.pc.in_combat, frame_bbon.shout_cooldown_mult, frame_bbon.restoration_mag_pct, frame_bbon.illusion_mag_pct);
        memset(&mf, 0, sizeof mf);
        mf.dt = frozen ? 0.f : dt;
        mf.controllable = !frozen && !free_cam && !osk_dialogue_active() && osk_mount_can_cast_magic(&s_mount);
        mf.ready = CB.pc.weapon_drawn;
        mf.dead = CB.pc.dead;
        mf.swimming = A.player.swimming;
        mf.unarmored = CB.pc.def.armor_pieces == 0;
        mf.interior = DR.interior;
        mf.absorb_chance = eb.av_mod[OSK_AV_ABSORB_CHANCE] + frame_bbon.spell_absorb_pct + (osk_app_has_perk(OSK_PERK_ATRONACH) ? 30.f : 0.f);
        memcpy(mf.school_cost_pct, eb.school_cost_pct, sizeof mf.school_cost_pct);
        mf.fade = DR.fade;
        memcpy(mf.feet, A.player.pos, sizeof mf.feet);
        mf.heading = A.player.heading;
        mf.eye_height = 120.f * (A.player.height_scale > 0.f ? A.player.height_scale : 1.f);
        memcpy(mf.eye, F->view.cam_pos, sizeof mf.eye);
        osk_camera_basis(&A.camera, mf.fwd, mf.right, up);
        mf.col = A.col;
        mf.caps = CB.caps, mf.cap_ref = CB.cap_ref, mf.cap_n = CB.cap_n;
        app_magic_pre_body(&mf);
    }
    memset(&bf, 0, sizeof bf);
    osk_player_render_pos(&A.player, bf.pos);
    bf.heading = A.player.heading;
    bf.speed = sqrtf(A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1]);
    bf.grounded = A.player.grounded || A.player.wedged;
    bf.jumped = A.player.jumped;
    bf.sprinting = A.player.sprinting;
    bf.sneaking = A.player.sneaking; /* issue #4: the crouched clips in the third person */
    bf.first_person = A.camera.mode == OSK_CAMERA_FIRST;
    bf.hidden = (s_hide_fp_geometry || watch_free()) && A.camera.mode == OSK_CAMERA_FIRST;
    bf.weapon_drawn = CB.pc.weapon_drawn;
    memcpy(bf.eye, F->view.cam_pos, sizeof bf.eye);
    bf.yaw = A.camera.yaw;
    bf.pitch = A.camera.pitch;
    bf.action = CB.pc.action;
    bf.action_t = CB.pc.action_t * (CB.pc.rate > 0.f ? CB.pc.rate : 1.f);
    bf.actor_fade_out = 1.0f - A.camera.actor_fade;
    osk_body_set_actor_fade(A.camera.actor_fade * s_looks.player);
    osk_body_update(&bf, dt);
    F->fp_first = 0;
    F->fp_count = 0;
    {
        const u32 n0 = F->draws.count;
        if (!((s_hide_fp_geometry || watch_free()) && A.camera.mode == OSK_CAMERA_FIRST)) osk_body_build_draws(&F->view, &F->draws);
        if (A.camera.mode == OSK_CAMERA_FIRST && F->draws.count > n0) {
            F->fp_first = n0;
            F->fp_count = F->draws.count - n0;
        }
        const f32 p[3] = {bf.pos[0], bf.pos[1], bf.pos[2] + 100.f};
        const u8 shade = (F->view.interior || !s_legacy_sunshade) ? 0 : sun_probe_at(0x14u, p);
        for (u32 k = n0; k < F->draws.count; k++) {
            F->draws.items[k].sun_shade = shade;
            if (F->draws.shadow_casters && A.camera.mode == OSK_CAMERA_THIRD &&
                F->draws.shadow_caster_count < F->draws.shadow_caster_capacity &&
                (F->draws.items[k].pass == OSK_PASS_OPAQUE || F->draws.items[k].pass == OSK_PASS_ALPHA_TEST))
                F->draws.shadow_casters[F->draws.shadow_caster_count++] = F->draws.items[k];
        }
        osk_mover_shadows_build(&F->view, bf.pos, shade < 128u, &F->draws);
    }
    cb_arrows_frame(F, frozen ? 0.f : dt);
    /* M1 magic post-body pass: anchor FX, streams, beams & lights to the fresh frame-0 hand bone positions */
    app_magic_post_body(&mf, &F->view, &F->draws);
    app_shout_tick(mf.dt); /* T-QUEST6: Clear Skies duration */
    /* Elemental Fury weapon speed multiplier + active Brawl / Killcam updates (zero cost when inactive). */
    if (!frozen && CB.pc.speed > 0.f) {
        const f32 efm = app_magic_weapon_speed_mult(0, CB.pc.ranged, CB.weapon_ench != 0);
        if (efm > 1.001f && !(CB.pc.offhand_swing && CB.pc.left_speed_mult > 0.f)) CB.pc.rate = (CB.pc.rate > 0.f ? CB.pc.rate : 1.f) * efm;
    }
    if (osk_combat_brawl_active(&s_brawl) && !frozen) {
        const int bcap = cb_cap(s_brawl.opponent);
        f32 bdist = 0.f;
        if (bcap >= 0) {
            const f32 bdx = CB.caps[bcap].feet[0] - A.player.pos[0], bdy = CB.caps[bcap].feet[1] - A.player.pos[1];
            bdist = sqrtf(bdx * bdx + bdy * bdy);
        }
        if (osk_combat_brawl_update(&s_brawl, dt, bdist) != OSK_BRAWL_ACTIVE) {
            OskCombatant *bc = osk_combatant_get(s_brawl.opponent);
            osk_combat_brawl_end(&s_brawl, &CB.pc.av, bc ? &bc->av : NULL);
        }
    }
    if (osk_killcam_active(&s_killcam)) {
        OskKillcamIn kci;
        memset(&kci, 0, sizeof kci);
        kci.dt = dt;
        memcpy(kci.attacker, A.player.pos, 12);
        kci.attacker[2] += 90.f;
        const int kcap = cb_cap(s_killcam.target_ref);
        if (kcap >= 0) {
            memcpy(kci.target, CB.caps[kcap].feet, 12);
            kci.target[2] += CB.caps[kcap].height * 0.6f;
        } else {
            memcpy(kci.target, s_killcam.look, 12);
        }
        kci.hit = 1;
        osk_killcam_update(&s_killcam, &kci);
    }
    /* swing: blade sweep while the window is open, swing-arc test when it closes without a blade hit */
    int power = 0, open = osk_pcombat_swing_window(&CB.pc, &power);
    f32 hilt[3] = {0, 0, 0}, tip[3] = {0, 0, 0};
    int blade = osk_body_blade(hilt, tip) && !bf.first_person;
    if (open) {
        if (!CB.window_open) {
            CB.swing_n = 0, CB.swing_power = power;
            if (bf.first_person) {
                /* Immediate 3D pitch-aware 1st-person hit registration (eliminates +120 ms window-close latency). */
                u8 hit[64] = {0};
                if (osk_combat_arc_hits_3d(F->view.cam_pos, A.camera.yaw, A.camera.pitch, osk_pcombat_reach(&CB.pc, &CB.gmst),
                                           0.70f, 0.45f, CB.caps, CB.cap_n, hit))
                    cb_apply_hits(hit, power);
            }
        }
        u8 hit[64] = {0};
        if (blade && CB.blade_prev && osk_combat_sweep_blade(CB.hilt_prev, CB.tip_prev, hilt, tip, 8.f, CB.caps, CB.cap_n, 4, hit))
            cb_apply_hits(hit, power);
    } else if (CB.window_open && CB.swing_n == 0) {
        u8 hit[64] = {0};
        f32 o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 80.f};
        {
            const f32 qd[2] = {sinf(A.player.heading), cosf(A.player.heading)};
            /* what lies loose there is knocked along the swing */
            const f32 reach = osk_pcombat_reach(&CB.pc, &CB.gmst) * 0.75f;
            const f32 at[3] = {A.player.pos[0] + qd[0] * reach, A.player.pos[1] + qd[1] * reach, A.player.pos[2] + 70.f};
            const f32 sv = CB.swing_power ? 420.f : 260.f, v[3] = {qd[0] * sv + qd[1] * sv * 0.5f, qd[1] * sv - qd[0] * sv * 0.5f, 60.f};
            app_phys_hit(at, v, reach * 0.6f);
        }
        osk_combat_arc_hits(o, A.player.heading, osk_pcombat_reach(&CB.pc, &CB.gmst), 0.87f, CB.caps, CB.cap_n, hit);
        cb_apply_hits(hit, CB.swing_power);
        if (!CB.swing_n) /* it hit nobody: what is there hears it (OnHit), and may break */
            cb_strikes_object(&F->view, osk_pcombat_reach(&CB.pc, &CB.gmst) + 60.f, osk_item_base(CB.weapon_form), CB.swing_power ? OSK_QHIT_POWER : 0u);
        osk_pcombat_swing_done(&CB.pc, 0);
        CB.arc_tests++;
    }
    CB.window_open = open;
    memcpy(CB.hilt_prev, hilt, sizeof hilt);
    memcpy(CB.tip_prev, tip, sizeof tip);
    CB.blade_prev = blade;
    if (CB.cap_n && !free_cam && (CB.frame % 3u) == 0) cb_find_foe((CB.frame / 3u) % CB.cap_n);
    for (u32 k = CB.frame % 16u; k < OSK_COMBATANTS_MAX; k += 16u) { /* left behind, through a door or out of the loaded cells: no longer in a fight */
        OskCombatant *c = osk_combatant_at(k);
        OskActorState as;
        if (!c || !(c->flags & OSK_CBT_F_IN_COMBAT) || cb_cap(c->ref_id) >= 0 || (osk_actors_get_loaded(c->ref_id, &as) && as.loaded)) continue;
        c->flags &= ~(u32)OSK_CBT_F_IN_COMBAT;
        c->searches = 0, c->lost_t = c->far_t = 0.f;
        if (!(c->flags & OSK_CBT_F_DEAD)) quest_on_combat(c->ref_id, 0);
    }
    if ((CB.frame % 61u) == 0 && osk_quest_app_sys()) { /* the same for those far off, not loaded (below): the fight broke off */
        OskQuestSys *qs = osk_quest_app_sys();
        for (u32 k = 0; k < OSK_COMBATANTS_MAX; k++) {
            OskCombatant *c = osk_combatant_at(k);
            if (!c || (c->flags & (OSK_CBT_F_DEAD | OSK_CBT_F_HOSTILE)) != OSK_CBT_F_HOSTILE || c->last_hit_t <= 60.f || c->last_hit_t >= 1e8f ||
                cb_cap(c->ref_id) >= 0) continue;
            if (osk_quest_actor_hostile_by_nature(qs, c->ref_id, 0)) continue;
            OSK_LOGI("combat: %08x (away) lets it go, %.0f s since the last blow", (unsigned)c->ref_id, (double)c->last_hit_t);
            cb_calm(c->ref_id);
            if (osk_quest_combat_target(qs, c->ref_id) == 0x14u) quest_on_combat(c->ref_id, 0);
        }
    }
    /* hostile NPCs: chase + attack back while the player is alive and near */
    u32 nm = 0;
    u32 engaged_count = 0;
    for (u32 i = 0; i < CB.cap_n; i++) {
        OskCombatant *c = CB.cap_cbt[i];
        if (!c || c->ref_id != CB.cap_ref[i]) c = osk_combatant_get(CB.cap_ref[i]);
        if (!c) continue;
        f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy);
        int alive = !(c->flags & OSK_CBT_F_DEAD);
        if (!alive && c->av.cur[0] <= 0.f && !osk_actors_is_dead(c->ref_id) && osk_actors_command(c->ref_id, OSK_ACTOR_CMD_DIE)) {
            /* bled out (Hack and Slash / Limbsplitter, osk_combatants_update): it falls now, as from the blow itself */
            osk_dialogue_bark(c->ref_id, OSK_FOURCC('D', 'E', 'T', 'H'), 1);
            CB.kills++;
            osk_stat_record_kill(app_classify_kill(CB.cap_ref[i], CB.caps[i].id, CB.cap_dragon[i]));
            app_magic_try_capture_soul(c->ref_id, CB.caps[i].id);
            quest_on_kill(c->ref_id, 0x14u);
        }
        if (alive && osk_combatant_paralyzed(c)) {
            if (c->target) { osk_actors_set_combat_target(c->ref_id, NULL, 0.f); c->target = 0; }
            if (c->flags & OSK_CBT_F_IN_COMBAT) engaged_count++;
            continue;
        }
        const u32 against = CB.cap_dragon[i] ? osk_quest_combat_target(osk_quest_app_sys(), c->ref_id) : 0; /* (Alduin, set on others) */
        const int ignore_cbt = osk_quest_combat_stopped(osk_quest_app_sys(), c->ref_id) || osk_quest_ignores_combat(osk_quest_app_sys(), c->ref_id) ||
                               (against && against != 0x14u);
        if (alive && (c->flags & OSK_CBT_F_HOSTILE) && ignore_cbt)
            c->flags &= ~(u32)(OSK_CBT_F_IN_COMBAT | OSK_CBT_F_HOSTILE); /* StopCombat, or something better to do: until it has a reason again */
        if (alive && (c->flags & OSK_CBT_F_HOSTILE) && osk_quest_app_sys() && osk_quest_commander(osk_quest_app_sys(), c->ref_id) == 0x14u)
            cb_calm(c->ref_id); /* on the player's side now */
        /* T-CHARS4: dragons spot the player from the air; ground enemies respect stealth detection before aggroing. */
        const f32 sight = CB.cap_dragon[i] ? 6000.f : 1024.f, keep = CB.cap_dragon[i] ? 9000.f : 3000.f;
        if (alive && !ignore_cbt && !(c->flags & OSK_CBT_F_IN_COMBAT) && ((CB.frame + i) % 15u) == 0) { /* T-QUEST: StartCombat(player) */
            OskQuestSys *qs = osk_quest_app_sys();
            const f32 range = qs ? osk_quest_actor_aggro_range(qs, c->ref_id, CB.caps[i].id, sight) : 0.f;
            if (range > 0.f) c->flags |= OSK_CBT_F_HOSTILE;
            c->aggro = (u16)range;
        }
        /* one only the player's blows made hostile (no faction or script of its own says so) lets it go: when the player
         * yields (the weapon put away, no blow for 10 s) or the fight broke off (out of reach, no blow for a minute).
         * Esbern, struck by mistake while he walked behind the main-quest run, stayed the player's foe for good, across
         * saves, and the run would not travel to him ("a foe comes to us") */
        if (alive && (c->flags & OSK_CBT_F_HOSTILE) && !c->aggro && !CB.cap_dragon[i] && ((CB.frame + i) % 15u) == 0 &&
            c->last_hit_t < 1e8f && ((!CB.pc.weapon_drawn && c->last_hit_t > 10.f) || (c->last_hit_t > 60.f && d > keep)) &&
            !osk_quest_actor_hostile_by_nature(osk_quest_app_sys(), c->ref_id, CB.caps[i].id)) {
            const int was = (c->flags & OSK_CBT_F_IN_COMBAT) != 0 || osk_quest_combat_target(osk_quest_app_sys(), c->ref_id) == 0x14u;
            cb_calm(c->ref_id);
            if (was) quest_on_combat(c->ref_id, 0);
            OSK_LOGI("combat: %08x lets it go (%.0f s since the last blow, %.0f away)", (unsigned)c->ref_id, (double)c->last_hit_t, (double)d);
        }
        if (alive && !c->regen_done && ((CB.frame + i) % 15u) == 7) cb_npc_regen(c);
        if (alive && (c->flags & OSK_CBT_F_IN_COMBAT) && ((CB.frame + i) % 15u) == 0) { /* T-QUEST7: beaten: bleedout */
            OskQuestSys *qs = osk_quest_app_sys();
            cb_essential(c);
            if (qs && (c->flags & OSK_CBT_F_ESSENTIAL) && c->av.cur[0] <= 1.f && !osk_quest_actor_bleeding(qs, c->ref_id)) {
                c->av.cur[0] = c->av.base[0] * 0.35f; /* up again with this, as when another actor beat it (cb_npc_strikes) */
                app_bleedout(qs, c->ref_id);
            }
        }
        const f32 eng = c->aggro ? (f32)c->aggro : sight;
        const int fights = (c->flags & OSK_CBT_F_IN_COMBAT) != 0, dragon = CB.cap_dragon[i];
        if (alive && (c->flags & OSK_CBT_F_HOSTILE) && ((CB.frame + i) % 10u) == 0) c->spots = (u8)(dragon || cb_sees(CB.caps[i].feet, A.player.pos));
        /* through a wall it hears the player's steps, a third as far as in the open (fSneakSoundLosMult 0.3); struck, it knows */
        const f32 pv2 = A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1];
        const int notices = !s_undetected && (c->last_hit_t < 1.f || c->spots || (pv2 > 100.f && d < sight * 0.3f)) &&
                            (!A.player.sneaking || c->last_hit_t < 1.f || CB.detection >= (fights ? 0.4f : 0.8f));
        const int able = alive && (c->flags & OSK_CBT_F_HOSTILE) && !CB.pc.dead && !free_cam && !s_combat_ai_disabled;
        int engage = able && !fights && !s_undetected && d < eng &&
                     (notices || (c->aggro && osk_quest_combat_target(osk_quest_app_sys(), c->ref_id) == 0x14u)); /* (a script sent it) */
        if (engage) c->lost_t = c->far_t = 0.f, memcpy(c->last_seen, A.player.pos, sizeof c->last_seen);
        if (able && fights) { /* it fights on while it knows where the player is; then it searches, and at last lets it be */
            const int now = dragon ? (d < keep ? OSK_LOST_FIGHTS : OSK_LOST_SEARCHES) : osk_combat_lost(c, notices, d, A.player.pos, dt);
            engage = now == OSK_LOST_FIGHTS;
            if (now == OSK_LOST_SEARCHES) engaged_count++;
            if (!dragon && c->searches != (now == OSK_LOST_SEARCHES)) {
                c->searches = now == OSK_LOST_SEARCHES;
                osk_actors_set_search(c->ref_id, c->searches ? c->last_seen : NULL, c->searches ? OSK_LOST_SEARCH_S : 0.f);
                if (now != OSK_LOST_GIVES_UP) quest_on_combat(c->ref_id, c->searches ? 2 : 1); /* OnCombatStateChanged: 2 searching */
            }
            if (now == OSK_LOST_GIVES_UP) {
                OSK_LOGI("combat: %08x has lost the player (%.0f away)", (unsigned)c->ref_id, (double)d);
                c->flags &= ~(u32)OSK_CBT_F_IN_COMBAT;
                quest_on_combat(c->ref_id, 0);
            }
        }
        if (engage) {
            engaged_count++;
            if (!(c->flags & OSK_CBT_F_IN_COMBAT)) {
                quest_on_combat(c->ref_id, 1); /* OnCombatStateChanged(player, 1) */
                OSK_LOGI("combat: %08x reach %.0f radius %.0f dist %.0f dmg %.1f hp %.0f", (unsigned)c->ref_id, (double)c->reach,
                         (double)CB.caps[i].radius, (double)d, (double)c->attack.weapon_damage, (double)c->av.cur[0]);
            }
            c->flags |= OSK_CBT_F_IN_COMBAT;
            CB.pc.combat_t = 0.f;
        }
        if (CB.cap_dragon[i]) { /* a dragon goes for those who fight it: the player only when they hurt it, or when there is no one else */
            f32 near = 5000.f * 5000.f;
            c->foe = 0;
            for (u32 k = 0; engage && !c->hits_taken && k < CB.cap_n; k++) {
                const OskCombatant *o = k == i ? NULL : osk_combatant_get(CB.cap_ref[k]);
                const f32 ox = CB.caps[k].feet[0] - CB.caps[i].feet[0], oy = CB.caps[k].feet[1] - CB.caps[i].feet[1], o2 = ox * ox + oy * oy;
                if (o && o->watch == c->ref_id && !(o->flags & OSK_CBT_F_DEAD) && o2 < near) near = o2, c->foe = o->ref_id;
            }
        }
        const int fk = alive ? cb_cap(c->foe) : -1, wk = alive ? cb_cap(c->watch) : -1;
        const f32 *to = engage ? A.player.pos : NULL;
        u8 tg = engage ? 1 : 0;
        if (fk >= 0) {
            const f32 fx = CB.caps[fk].feet[0] - CB.caps[i].feet[0], fy = CB.caps[fk].feet[1] - CB.caps[i].feet[1];
            if (!engage || CB.cap_dragon[i] || sqrtf(fx * fx + fy * fy) < d * 1.2f) to = CB.caps[fk].feet, tg = 2;
        }
        if (!tg && wk >= 0) to = CB.caps[wk].feet, tg = 3;
        if (tg) {
            f32 reach = c->reach * 0.8f + CB.caps[i].radius;
            if (c->ranged) cb_near(c, to, CB.caps[i].feet, CB.caps[i].radius);
            if (tg == 3) reach = 1e5f;
            else if (c->ranged && osk_actors_has_bow(c->ref_id)) {
                if (((CB.frame + i) % 20u) == 0) c->sees = (u8)cb_sees(CB.caps[i].feet, to);
                if (c->sees) reach = CB_BOW_RANGE;
            }
            osk_actors_set_combat_target(c->ref_id, to, reach);
            if (tg == 3) osk_actors_combat_soft(c->ref_id);
            else if (!CB.cap_dragon[i]) { /* its spells, style, vitals; a caster stands off where it sees the target */
                f32 near = 0.f;
                const f32 keep = app_magic_npc_combat(c->ref_id, CB.caps[i].id, &c->av, &near);
                if (keep > 0.f && !(c->ranged && osk_actors_has_bow(c->ref_id)) && ((CB.frame + i) % 20u) == 0) c->sees = (u8)cb_sees(CB.caps[i].feet, to);
                osk_actors_set_combat_keep(c->ref_id, near, keep > reach && c->sees ? keep : 0.f);
            }
        } else if (c->target) osk_actors_set_combat_target(c->ref_id, NULL, 0.f);
        c->target = tg;
        if (engage) {
        } else if (c->flags & OSK_CBT_F_IN_COMBAT) {
            if (!alive || CB.pc.dead) {
                c->flags &= ~OSK_CBT_F_IN_COMBAT;
                if (alive) quest_on_combat(c->ref_id, 0);
            }
        }
        if (alive && (c->flags & OSK_CBT_F_IN_COMBAT) && nm < OSK_HUD_MAX_MARKERS && d > 1.f)
            CB.markers[nm].bearing = atan2f(dx, dy), CB.markers[nm++].kind = OSK_HUD_MARK_ENEMY;
    }
    CB.pc.hostiles_engaged = engaged_count;
    /* Crime: weapon-sheathe yield and periodic nearby guard arrest check. */
    if (CB.guard_cd > 0.f) CB.guard_cd = fmaxf(0.f, CB.guard_cd - dt);
    if (!frozen && !free_cam && !CB.pc.dead && !osk_dialogue_active() && !osk_ui_active()) {
        const OskHold hold = app_current_hold();
        const u32 bounty = s_crime.holds[hold].bounty;
        if (CB.was_drawn && !CB.pc.weapon_drawn && bounty > 0) {
            if (osk_crime_yield(&s_crime, hold)) {
                app_crime_calm_guards();
                app_crime_show_arrest(hold, 0);
            } else {
                osk_ui_notice("The guards refuse your yield!");
            }
        } else if (bounty > 0 && CB.guard_cd <= 0.f && (CB.frame % 30u) == 0u && !app_in_jail()) {
            for (u32 i = 0; i < CB.cap_n; i++) {
                OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
                if (!c || (c->flags & OSK_CBT_F_DEAD)) continue;
                const f32 gdx = CB.caps[i].feet[0] - A.player.pos[0], gdy = CB.caps[i].feet[1] - A.player.pos[1];
                if (gdx * gdx + gdy * gdy > 380.f * 380.f) continue;
                if (!app_is_guard(CB.cap_ref[i], CB.caps[i].id, hold)) continue;
                const OskGuardReaction ga = osk_crime_guard_check(&s_crime, hold);
                if (ga == OSK_GUARD_WARN || ga == OSK_GUARD_ARREST) { app_crime_show_arrest(hold, c->ref_id); break; }
                if (ga == OSK_GUARD_ATTACK) { cb_angers(c); CB.guard_cd = 10.f; break; }
            }
        }
    }
    CB.was_drawn = CB.pc.weapon_drawn;
    app_law_frame();
    cb_console_modes();
    if (!frozen && !free_cam) app_jail_frame(), app_trespass_frame(dt);
    nm += quest_markers(CB.markers + nm, OSK_HUD_MAX_MARKERS - nm); /* Q3: quest objective targets */
    const f32 *mark = osk_ui_map_mark();
    if (mark && !DR.interior && nm < OSK_HUD_MAX_MARKERS)
        CB.markers[nm].bearing = atan2f(mark[0] - A.player.pos[0], mark[1] - A.player.pos[1]), CB.markers[nm++].kind = OSK_HUD_MARK_PLAYERSET;
    /* HUD */
    CB.enemy_t += dt;
    if ((CB.frame % 30) == 1) {
        OskQuestSys *qs = osk_quest_app_sys();
        if (!qs || !osk_quest_active_objective(qs, CB.objective, sizeof CB.objective, NULL)) CB.objective[0] = 0;
    }
    if (DR.target && F->transition == OSK_APP_TRANSITION_NONE) door_prompt(CB.prompt, sizeof CB.prompt);
    else if (activation_off()) CB.prompt[0] = 0;
    else if (!items_prompt()[0] && talk_prompt(CB.prompt, sizeof CB.prompt)) {}
    else snprintf(CB.prompt, sizeof CB.prompt, "%s", items_prompt()); /* I1: take / open / search, or a pickup notice */
    OskCombatant *en = enemy_bar_target();
    {
        OskQuestSys *qs = osk_quest_app_sys();
        if (qs && (CB.frame % 15u) == 0) quest_notes_poll(qs);
    }
    OskHudInput hi;
    memset(&hi, 0, sizeof hi);
    hi.dt = dt;
    hi.view_yaw = A.camera.yaw;
    for (int k = 0; k < 3; k++) hi.av[k] = osk_av_fraction(&CB.pc.av, k);
    /* T-HUD2: the original shows the crosshair in both camera modes (the rect HUD keeps first person only) */
    hi.crosshair = CB.no_crosshair ? 0 : osk_hud_art() ? 1 : A.camera.mode == OSK_CAMERA_FIRST;
    hi.in_combat = CB.pc.in_combat;
    hi.hidden = free_cam || watch_free() || DR.phase == OSK_APP_TRANSITION_LOADING || app_magic_menu_open();
    hi.dead = CB.pc.dead;
    hi.prompt = CB.prompt[0] ? CB.prompt : NULL;
    hi.objective = CB.objective[0] ? CB.objective : NULL;
    hi.location = CB.location[0] ? CB.location : NULL;
    hi.help = qg_help_text(&hi.help_alpha);
    hi.enemy_name = en ? CB.enemy : NULL;
    hi.enemy_ref = CB.bar_ref = en ? CB.enemy_ref : 0;
    hi.enemy_health = en ? osk_av_fraction(&en->av, OSK_AV_HEALTH) : 0.f;
    hi.markers = CB.markers;
    hi.marker_count = nm;
    if (A.player.sneaking) { /* sneak eye: detection by the loaded actors (engine/game/stealth.h) */
        OskActorState as[64];
        OskStealthObserver ob[64];
        u32 na = osk_actors_list(as, 64), no = 0;
        for (u32 i = 0; i < na; i++) {
            if (as[i].dead || !as[i].loaded) continue;
            memcpy(ob[no].pos, as[i].pos, sizeof ob[no].pos);
            ob[no++].heading = as[i].heading;
        }
        OskStealthIn si;
        memset(&si, 0, sizeof si);
        memcpy(si.player, A.player.pos, sizeof si.player);
        si.speed = sqrtf(A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1]);
        OskInvEnchBonuses seb;
        osk_inv_total_bonuses(&seb);
        si.muffle = fminf(1.f, (osk_app_has_perk(OSK_PERK_MUFFLED_MOVE) ? 0.5f : 0.f) + seb.muffle);
        si.silence_perk = (u8)osk_app_has_perk(OSK_PERK_SILENCE);
        si.quiet_casting = (u8)osk_app_has_perk(OSK_PERK_QUIET_CASTING);
        si.armor_weight = A.player.armor_weight;
        si.invisible = (u8)(seb.invisibility || app_magic_has_status(0, OSK_MGEF_ARCH_INVISIBILITY));
        si.los_fn = app_stealth_los;
        si.sprinting = A.player.sprinting;
        si.exterior = !DR.interior;
        si.in_combat = CB.pc.in_combat;
        f32 hr = A.env_ok ? (f32)A.env.hour : 12.f; /* daylight: ramps 5-7 h and 18-20 h */
        si.daylight = hr < 5.f || hr > 20.f ? 0.f : hr < 7.f ? (hr - 5.f) * 0.5f : hr > 18.f ? (20.f - hr) * 0.5f : 1.f;
        /* Sample real scene light level (O(active_lights) <= 4 lights) + Darkness magic modifier. */
        OskStealthLight sl[4];
        u32 nsl = 0;
        for (u32 li = 0; li < F->view.point_light_count && li < 4u; li++) {
            sl[nsl].pos[0] = F->view.point_lights[li][0];
            sl[nsl].pos[1] = F->view.point_lights[li][1];
            sl[nsl].pos[2] = F->view.point_lights[li][2];
            sl[nsl].radius = F->view.point_lights[li][3];
            sl[nsl].intensity = fmaxf(F->view.point_lights[li][4], fmaxf(F->view.point_lights[li][5], F->view.point_lights[li][6]));
            nsl++;
        }
        si.light_level = osk_stealth_sample_light(A.player.pos, !DR.interior, si.daylight, 1.f, 0.55f, sl, nsl) * app_magic_light_mult(0);
        si.has_light_level = 1;
        si.sneak_skill = app_skill_value(OSK_AV_SNEAK) + frame_bbon.sneak_bonus_pct; /* T-SKILLS + Blessings */
        OskStealthObserverEx obex[64];
        u32 noex = 0;
        for (u32 i = 0; i < na && noex < 64u; i++) {
            if (as[i].dead || !as[i].loaded) continue;
            memset(&obex[noex], 0, sizeof obex[noex]);
            obex[noex].ref_id = as[i].ref_id;
            memcpy(obex[noex].pos, as[i].pos, 12);
            obex[noex].heading = as[i].heading;
            obex[noex].perception_skill = 15.f;
            obex[noex].sleeping = (u8)(as[i].rests == 2 || as[i].rests == 4);
            obex[noex].alert = (u8)(as[i].combat != 0);
            obex[noex].blindness = app_magic_av_bonus(as[i].ref_id, 84);
            noex++;
        }
        u32 disg_fac = 0;
        const f32 disg_mult = app_magic_disguise(0, &disg_fac) ? 0.5f : 1.f;
        f32 target = osk_stealth_state_update(&s_detect_tbl, &si, obex, noex, dt) * osk_perk_stealth_detect_mult(cb_has_perk, NULL) * disg_mult;
        if (s_undetected) target = 0.f;
        { /* T-SKILLS: sneaking unseen (detection < 0.5) with an observer within 2048 units trains Sneak at
           * fSkillUsageSneakPerSecond (0.625 base XP per second), reported once per accumulated second */
            int near = 0;
            for (u32 i = 0; i < no && !near; i++) {
                f32 dx = ob[i].pos[0] - A.player.pos[0], dy = ob[i].pos[1] - A.player.pos[1];
                near = dx * dx + dy * dy < 2048.f * 2048.f;
            }
            if (near && target < 0.5f && !free_cam) CB.sneak_xp_t += dt;
            if (CB.sneak_xp_t >= 1.f) {
                app_skills_action(OSK_SKA_SNEAK_UNSEEN, CB.sneak_xp_t);
                CB.sneak_xp_t = 0.f;
            }
        }
        /* the eye opens quickly and closes slowly, as detection builds and decays */
        if (target > CB.detection) CB.detection = fminf(target, CB.detection + 1.5f * dt);
        else CB.detection = fmaxf(target, CB.detection - 0.5f * dt);
    } else {
        CB.detection = 0.f;
    }
    hi.sneaking = A.player.sneaking && !free_cam;
    hi.detection = CB.detection;
    hi.sneak_label = osk_stealth_label(CB.detection);
    { /* T-HUD2 providers (baked HUD only; the rect HUD ignores them) */
        AppMagicHudState ms;
        app_magic_hud_state(&ms);
        hi.has_shout = ms.has_shout;
        hi.shout = ms.shout;
        hi.flash_magicka = ms.flash_magicka;
        hi.shout_flash = ms.shout_flash;
        hi.flash_stamina = CB.stamina_flash;
        CB.stamina_flash = 0;
        /* Real weapon enchantment charge & poison badge on HUD + underwater breath bar. */
        f32 w_cur = 0.f, w_max = 0.f;
        u32 p_charges = 0;
        hi.charge_shown[1] = CB.pc.weapon_drawn && CB.weapon_form && osk_inv_weapon_charge(CB.weapon_form, &w_cur, &w_max, NULL);
        hi.charge[1] = hi.charge_shown[1] && w_max > 0.f ? w_cur / w_max : 1.f;
        hi.poisoned[1] = (u8)(CB.weapon_form && osk_inv_weapon_poison_for(CB.weapon_form, NULL, &p_charges, NULL, 0) > 0 && p_charges > 0);
        const f32 bmax = A.settings.breath_max > 0.f ? A.settings.breath_max : 20.f;
        hi.breath = A.player.breath / bmax;
        hi.breath_shown = (u8)(A.player.underwater && !A.player.waterbreathing);
        hi.prompt_steal = (u8)(CB.prompt[0] && (!strncmp(CB.prompt, "Steal", 5) || !strncmp(CB.prompt, "Pickpocket", 10)));
        if (CB.pc.ranged && CB.pc.weapon_drawn && CB.ammo_form) {
            hi.ammo_shown = 1;
            hi.ammo_name = CB.ammo_name;
            hi.ammo_count = osk_inv_count(osk_inv_player(), CB.ammo_form);
        }
        hi.item_info = hi.prompt && !F->door_target && items_prompt_item(&hi.item_weight, &hi.item_value);
    }
    OskHudFloat floats[8];
    if (!free_cam && !CB.pc.dead && !CB.no_floats) {
        hi.float_count = quest_floats(&F->view, floats, OSK_ARRAY_COUNT(floats));
        hi.floats = floats;
    }
    if (osk_dialogue_active()) { /* a conversation leaves the compass */
        hi.float_count = 0;
        hi.crosshair = hi.in_combat = hi.item_info = 0;
        hi.sneaking = 0;
        hi.av[0] = hi.av[1] = hi.av[2] = 1.f;
        hi.prompt = hi.objective = hi.location = hi.enemy_name = NULL;
    }
    if (CB.no_hud) hi.hidden = 1;
    if (CB.hud_demo) hud_demo_apply(&hi, dt);
    u64 hud_t0 = osk_time_us();
    osk_hud_build(&CB.hud, &hi, &CB.list);
    if (CB.no_hud && osk_hud_art()) osk_hud_messages(&CB.hud, dt, &CB.list);
    if (CB.hud_fade > 0.001f)
        for (u32 i = 0; i < CB.list.quad_count; i++) {
            u32 c = CB.list.quads[i].rgba;
            CB.list.quads[i].rgba = (c & 0xffffffu) | (u32)((f32)(c >> 24) * (1.f - CB.hud_fade) + 0.5f) << 24;
        }
    CB.cost_us = (u32)(osk_time_us() - hud_t0);
    if (CB.cost_us > CB.cost_us_max) CB.cost_us_max = CB.cost_us;
    osk_hud_list_cost(&CB.list, &CB.cost_draws, &CB.cost_quads, &CB.cost_fill);
    if ((CB.frame % g_osk_stats_period) == 150 || (CB.hud_demo && (CB.frame % 24) == 0))
        OSK_LOGI("hud: %u quads %u rects %u texts -> %u draws, fill %.0f px (%.1f%% of 960x544), build %u us (max %u)",
                 CB.cost_quads, CB.list.rect_count, CB.list.text_count, CB.cost_draws, (double)CB.cost_fill,
                 (double)(CB.cost_fill * 100.f / (OSK_HUD_W * OSK_HUD_H)), CB.cost_us, CB.cost_us_max);
    if (!free_cam && DR.phase != OSK_APP_TRANSITION_LOADING && !osk_dialogue_active() && !CB.no_hud) app_magic_hud(&CB.list); /* M1 */
    if ((CB.frame % g_osk_stats_period) == 1) {
        const OskBodyStats *bs = osk_body_stats();
        u32 nhost = 0;
        for (u32 k = 0; k < OSK_COMBATANTS_MAX; k++) {
            const OskCombatant *ck = osk_combatant_at(k);
            if (ck && (ck->flags & OSK_CBT_F_HOSTILE) && !(ck->flags & OSK_CBT_F_DEAD)) nhost++;
        }
        OSK_LOGI("combat: hp %.0f mp %.0f sp %.0f %s action %u drawn %u | npcs %u hostile %u hits %u kills %u | body %u/%u meshes "
                 "ready, %u draws, update %u us", (double)CB.pc.av.cur[0], (double)CB.pc.av.cur[1], (double)CB.pc.av.cur[2],
                 CB.pc.dead ? "DEAD" : "", CB.pc.action, CB.pc.weapon_drawn, CB.cap_n, nhost, CB.npc_hits, CB.kills,
                 bs->meshes_ready, bs->meshes, bs->draws, bs->update_us);
        u32 sc, st, su;
        osk_mover_shadows_stats(&sc, &st, &su);
        OSK_LOGI("app: body shadows: %u capsules, %u triangles, %u us", (unsigned)sc, (unsigned)st, (unsigned)su);
    }
    OSK_ZONE_END();
}

void osk_app_hud_messages(f32 dt, OskHudList *o) {
    if (CB.ok) osk_hud_messages(&CB.hud, dt, o);
}
const OskHudList *osk_app_hud(void) { return CB.ok ? &CB.list : NULL; }

/* ---- T-HUD2 hud_demo.txt: every baked HUD element in a 24 s cycle, over a black screen (the transition fade), so
 * emulator window shots can be measured against the hud.gfx layout. Persistent: bars, compass with every marker kind,
 * crosshair + prompt + item info, enemy bar, sneak eye (detection ramps), charge meters, arrow count, shout meter
 * (recharging 4..10 s). Events (logged): location banner + 3 messages at 0 s, quest update at 1 s, flashes at 5 / 6 /
 * 7 s, skill increase at 11 s, subtitle 14..20 s, player level-up (meter overflows) at 17 s. */
static void hud_demo_apply(OskHudInput *hi, f32 dt) {
    static OskHudMarker mk[8];
    f32 t0 = CB.demo_t, t = (CB.demo_t += dt);
    if (t >= 24.f) {
        CB.demo_t = t = 0.f;
        t0 = -1.f;
        CB.demo_cycle++;
    }
#define AT(s) (t0 < (s) && t >= (s))
    if (AT(0.f)) {
        OSK_LOGI("hud_demo: cycle %u start", CB.demo_cycle);
        osk_hud_message(&CB.hud, "Iron Sword Added");
        osk_hud_message(&CB.hud, "Gold (25) Added");
        osk_hud_message(&CB.hud, "Iron Arrow (12) Added");
    }
    if (AT(1.f)) {
        const char *objs[1] = {"Talk to Hadvar in Riverwood"};
        osk_hud_quest_update(&CB.hud, "Before the Storm", "Started", objs, 1);
        OSK_LOGI("hud_demo: quest update");
    }
    if (AT(11.f)) {
        osk_hud_skill_update(&CB.hud, "One-Handed", 16, 0.2f, 0.8f);
        OSK_LOGI("hud_demo: skill increase");
    }
    if (AT(17.f)) {
        osk_hud_skill_update(&CB.hud, "Archery", 18, 0.7f, 1.3f);
        OSK_LOGI("hud_demo: level up");
    }
    hi->hidden = 0;
    hi->dead = 0;
    hi->location = t < 23.f ? "Riverwood" : NULL; /* a new name once per cycle */
    hi->av[0] = 0.8f - 0.5f * t / 24.f;                       /* shrinks from both ends */
    hi->av[1] = t < 3.f ? 1.f : 0.5f;                         /* drop: the bar fades in and eases down */
    hi->av[2] = t < 12.f ? 0.35f : 1.f;                       /* full again: fades out (FadeOutStamina) */
    hi->in_combat = 0;
    hi->flash_magicka = AT(5.f);
    hi->flash_stamina = AT(6.f);
    hi->shout_flash = AT(7.f);
    hi->has_shout = 1;
    hi->shout = t < 4.f ? 1.f : t < 10.f ? (t - 4.f) / 6.f : 1.f;
    hi->crosshair = 1;
    hi->prompt = "~ Take Iron Sword";
    hi->item_info = 1;
    hi->item_weight = 9.f;
    hi->item_value = 25;
    hi->enemy_name = "Bandit Outlaw";
    hi->enemy_health = 0.9f - 0.6f * t / 24.f;
    hi->sneaking = 1;
    hi->detection = t / 20.f > 1.f ? 1.f : t / 20.f;
    hi->sneak_label = osk_stealth_label(hi->detection);
    hi->charge_shown[0] = hi->charge_shown[1] = 1;
    hi->charge[0] = 0.5f;
    hi->charge[1] = 1.f;
    hi->ammo_shown = t >= 2.f && t < 20.f;
    hi->ammo_name = "Iron Arrow";
    hi->ammo_count = 12;
    hi->subtitle = t >= 14.f && t < 20.f ? "Hey, you. You're finally awake. You were trying to cross the border, right? "
                                           "Walked right into that Imperial ambush, same as us, and that thief over there."
                                         : NULL;
    hi->objective = NULL;
    const f32 y = hi->view_yaw;
    u32 n = 0;
    mk[n++] = (OskHudMarker){y + 0.30f, OSK_HUD_MARK_QUEST, 0, 0, 0};
    mk[n++] = (OskHudMarker){y + 3.14159f, OSK_HUD_MARK_QUEST, 0, 0, 0}; /* behind: pinned to the edge */
    mk[n++] = (OskHudMarker){y - 0.55f, OSK_HUD_MARK_DOOR, 0, 0, 0};
    mk[n++] = (OskHudMarker){y + 0.10f, OSK_HUD_MARK_ENEMY, 0, 0, 0};
    mk[n++] = (OskHudMarker){y - 0.25f, OSK_HUD_MARK_PLAYERSET, 0, 0, 0};
    mk[n++] = (OskHudMarker){y + 0.75f, OSK_HUD_MARK_LOCATION, 1, 0, 0};
    mk[n++] = (OskHudMarker){y - 0.90f, OSK_HUD_MARK_LOCATION, 1, 1, 0};
    hi->markers = mk;
    hi->marker_count = n;
#undef AT
}
int osk_app_level_up(int attribute) {
    OskPlayerSkills *s = app_skills();
    if (!s || !CB.ok || !osk_skills_level_up(s, attribute)) return 0;
    CB.pc.av.base[attribute] += 10.f;
    memcpy(CB.pc.av.cur, CB.pc.av.base, sizeof CB.pc.av.cur);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_story_level_up(qs, (s32)s->level);
    OSK_LOGI("skills: level %u (attribute %d), %u perk points", (unsigned)s->level, attribute, (unsigned)s->perk_points);
    return 1;
}
int osk_app_has_perk(u32 perk) {
    if (!perk) return 0;
    return osk_skills_has_perk(app_skills(), perk) || osk_quest_player_perk(osk_quest_app_sys(), perk, 0);
}
static void items_notice(const char *what, s32 n, const char *verb);
void osk_app_crafted(int skill_av, f32 xp, u32 form, s32 count) {
    app_skills_use(skill_av, xp);
    if (!form) return;
    OskItemInfo it;
    osk_items_get(form, &it);
    items_notice(it.name, count, "Added");
    osk_app_item_acquired(form, count, 0, 0);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_story_craft(qs, 0, form);
}
void osk_app_lock_picked(u32 ref) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 lv = ref_lock(ref);
    app_skills_lockpick(1, lv ? lv : 1u);
    if (qs) {
        lock_set(ref, -1);
        osk_quest_story_pick_lock(qs, 0x14u, ref);
    }
    s_open_now = ref;
    if (app_in_jail() && s_jail.there) app_jail_escaped(0); /* the cell's door */
    else app_trespass_broke_in(ref);
}
void osk_app_ui_sound(const char *name) {
    const OskSoundDesc *d = osk_audio_find_desc_by_name(name);
    if (!d) { /* the name of a SOUN: its descriptor's is the same and "SD" */
        char sd[64];
        snprintf(sd, sizeof sd, "%sSD", name);
        d = osk_audio_find_desc_by_name(sd);
    }
    if (d) osk_audio_play_desc(d, NULL, 1.f);
    else OSK_LOGW("menu: no sound %s", name);
}
void osk_app_map_audio(int open, f32 fade_s) {
    static OskVoice s_map_voice;
    static int s_map_on;
    const f32 fade = fade_s > 0.f ? fade_s : 1.f;
    if (open && !s_map_on) {
        s_map_on = 1;
        const OskSoundDesc *d = osk_audio_find_desc_by_name("UIMapMenuLoop");
        if (!d) d = osk_audio_find_desc_by_name("AMBMapLoop");
        if (d) s_map_voice = osk_audio_play_desc_ex(d, NULL, 1.f, fade);
    } else if (!open && s_map_on) {
        s_map_on = 0;
        if (s_map_voice) {
            osk_audio_stop(s_map_voice, fade);
            s_map_voice = 0;
        }
    }
}
/* an item is taken (or put on), or let go */
void osk_app_item_sound(u32 form, int up) {
    OskRecUsnd u;
    ui_row("USND", form, &u, sizeof u);
    const OskSoundDesc *d = osk_audio_find_desc(up ? u.up : u.down);
    if (d) osk_audio_play_desc(d, NULL, 1.f);
    else osk_app_ui_sound(up ? "UIItemGenericUpSD" : "UIItemGenericDownSD");
}
void osk_app_pick_broke(void) { app_skills_lockpick(0, 0); }
int osk_app_train(int skill) { return app_skills() && osk_skills_train(app_skills(), skill); }
int osk_app_take_perk(u32 perk) {
    OskPlayerSkills *s = app_skills();
    if (!s || !s->perk_points || !perk || osk_app_has_perk(perk)) return 0;
    /* Enforce Skyrim perk gating (skill level, prerequisite perks, NNAM rank order) at the backend as well as UI. */
    if (ui_perk_check(perk, s, osk_app_has_perk, NULL, NULL) == 0) return 0;
    if (!osk_skills_add_perk(s, perk)) return 0;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_player_perk(qs, perk, 1);
    if (s_perk_engine_ready) osk_perks_add(&s_player_perks, perk, 0);
    s->perk_points--;
    s->rev++;
    cb_apply_skills();
    OSK_LOGI("skills: perk %08x, %u points left", (unsigned)perk, (unsigned)s->perk_points);
    return 1;
}
void osk_app_magic_menu(void) { app_magic_menu_toggle(); } /* M1 */
int osk_app_magic_menu_open(void) { return app_magic_menu_open(); }

void osk_app_message(const char *text) { osk_hud_message(&CB.hud, text); }
int osk_app_player_dead(void) { return CB.ok && CB.pc.dead; }
int osk_app_death_over(void) { return CB.ok && CB.pc.dead && CB.pc.reload_requested; }
const OskAppCombatInfo *osk_app_combat_info(void) {
    static OskAppCombatInfo ci;
    memset(&ci, 0, sizeof ci);
    for (int k = 0; k < 3; k++) ci.av[k] = CB.pc.av.cur[k], ci.av_max[k] = CB.pc.av.base[k];
    ci.action = CB.pc.action;
    ci.weapon_drawn = CB.pc.weapon_drawn;
    ci.dead = CB.pc.dead;
    ci.in_combat = (u32)CB.pc.in_combat;
    ci.npc_hits = CB.npc_hits;
    ci.kills = CB.kills;
    ci.hits_taken = CB.pc.hits_taken;
    ci.combatants = CB.cap_n;
    ci.autoplay = CB.autoplay;
    ci.enemy_bar = CB.bar_ref;
    ci.last_blow = CB.last_blow;
    return &ci;
}

/* ------------------------------------------------------------------ door autoscript (R1, debug)
 * Opt-in, for emulator/device runs without a controller: if <data_root>autodoor.txt exists it holds
 * "riverwood|whiterun [enter_after_s] [exit_after_s]". The player spawns on that door's exterior marker facing
 * the door (Sleeping Giant Inn 0x133C6 / Breezehome 0x165A8), activates it after enter_after_s seconds of
 * free play, turns around inside after exit_after_s and activates the exit door. Read once at init. */
static struct {
    int on, stage;
    f32 t, enter_s, exit_s, sweep;
    u32 done_seen;
} AS;

static void autoscript_load(OskAppConfig *cfg) {
    char path[512], buf[128];
    OskFile f;
    memset(&AS, 0, sizeof AS);
    snprintf(path, sizeof path, "%sautodoor.txt", cfg->data_root);
    if (osk_file_open(&f, path) != OSK_OK) return;
    s64 n = osk_file_read_at(&f, 0, buf, sizeof buf - 1);
    osk_file_close(&f);
    if (n <= 0) return;
    buf[n] = 0;
    char which[32] = "riverwood";
    float a = 3.f, b = 6.f;
    sscanf(buf, "%31s %f %f", which, &a, &b);
    AS.enter_s = a;
    AS.exit_s = b;
    AS.on = 1;
    if (!strcmp(which, "whiterun")) { /* Breezehome door 0x1A6F9, exterior marker */
        cfg->world_form_id = 0x1A26F;
        cfg->spawn[0] = 21895.f, cfg->spawn[1] = -7884.f, cfg->spawn[2] = -3511.f;
        cfg->spawn_heading = -0.30f + 3.14159265f;
    } else { /* Riverwood: Sleeping Giant Inn door 0x13424, exterior marker */
        cfg->world_form_id = 0x3C;
        cfg->spawn[0] = 23260.f, cfg->spawn[1] = -44476.f, cfg->spawn[2] = -8.f;
        cfg->spawn_heading = -0.84f + 3.14159265f;
    }
    cfg->free_camera = 0;
    OSK_LOGI("autodoor: %s, enter after %.1f s, exit after %.1f s", which, (double)a, (double)b);
}

static void autoscript_frame(f32 dt) {
    if (!AS.on || DR.phase != OSK_APP_TRANSITION_NONE) return;
    AS.t += dt;
    switch (AS.stage) {
    case 0: /* outside, facing the door */
        if (AS.t >= AS.enter_s && osk_app_activate()) {
            OSK_LOGI("autodoor: entering");
            AS.done_seen = DR.done;
            AS.stage = 1;
        }
        break;
    case 1: /* inside: wait, then turn around and look for the exit door */
        if (DR.done == AS.done_seen) break;
        if (AS.t < AS.exit_s) break;
        A.camera.yaw += 3.14159265f;
        A.player.heading = A.camera.yaw;
        AS.stage = 2;
        AS.sweep = 0;
        break;
    case 2:
        if (DR.target && DR.interior) {
            OSK_LOGI("autodoor: leaving through %08x", (unsigned)DR.target_ref);
            osk_app_activate();
            AS.stage = 3;
        } else if ((AS.sweep += dt) > 0.25f) {
            AS.sweep = 0;
            A.camera.yaw += 0.2f;
        }
        break;
    default: break;
    }
    if (AS.stage == 1 && DR.done == AS.done_seen) AS.t = 0; /* count exit time from arrival */
}

/* ------------------------------------------------------------------ quests (Q1) + dialogue (Q2) */
/* The single integration point of engine/quest + engine/dialogue: init (records.osk + scripts.osk, start-game quests,
 * dialogue tables) when dt < 0, otherwise one frame of scripts under the 1.5 ms budget, then dialogue: CROSS with no
 * door targeted talks to the actor in front of the camera (within 200 units, 25 degrees); while talking the D-pad
 * picks a topic, CROSS confirms / skips a line, CIRCLE leaves. Missing paks only disable quests/dialogue. */
static int dialogue_actor_pos(void *user, u32 ref, f32 pos[3]) {
    (void)user;
    return osk_actors_position(ref, pos, NULL); /* A1: loaded or scheduled */
}
static int app_ref_state(void *user, u32 form) { /* W2 + Q3: script enable state (-1 default, 0 enabled, 1 disabled) */
    (void)user;
    if (osk_witems_is_gone(form)) return 1; /* I1: picked-up items stay gone (a picked plant stands) */
    const OskQuestSys *qs = osk_quest_app_sys();
    if (qs && osk_rec_plcm_ready() && osk_quest_ref_elsewhere(qs, form)) return 1; /* a script took it to another place */
    return qs ? osk_quest_ref_enable_state(qs, form) : -1;
}
static int app_thing_gone(u32 ref) {
    const OskQuestSys *qs = osk_quest_app_sys();
    return osk_witems_is_gone(ref) || (qs && osk_quest_ref_disabled(qs, ref));
}
static int app_ref_parent_state(void *user, u32 form) { /* T-GLITCH2: an enable parent outside the loaded cells */
    (void)user;
    const OskQuestSys *qs = osk_quest_app_sys();
    return qs ? osk_quest_ref_resolved_state(qs, form) : -1;
}
static u32 app_ref_gen(void *user) { /* T-NEON2: enable-state generation (quest + world items) */
    (void)user;
    const OskQuestSys *qs = osk_quest_app_sys();
    u32 g = (qs ? osk_quest_enable_gen(qs) : 0u) ^ (osk_witems_revision() * 2654435761u);
    return g ? g : 1u;
}
/* ---- Q3: quest <-> world (positions, actor ref state, player location + CLOC, clock, kills, compass markers) */
static struct {
    OskQuestTarget targets[OSK_HUD_MAX_MARKERS];
    u32 ntargets, frame;
    u32 location;      /* player LCTN last sent to the story manager */
    int location_set;
} Q3;
static int q3_ref_position(void *user, u32 ref, f32 pos[3], u32 *world, u32 *cell) { /* loaded actors */
    { static u32 watch = 1, wn; /* OSK_AI_WATCH=<ref hex>: what this answers for one actor (logs) */
      if (watch == 1) { const char *e = getenv("OSK_AI_WATCH"); watch = e ? (u32)strtoul(e, NULL, 16) : 0; }
      const OskQuestSys *qs = osk_quest_app_sys();
      if (watch && ref == watch && qs && wn++ % 400 == 0) {
          OskActorState a1, a2;
          f32 mp[3] = {0};
          u32 mw = 0, mc = 0;
          const int mv = osk_quest_ref_moved(qs, ref, mp, NULL, &mw, &mc), ld = osk_actors_get_loaded(ref, &a1), sm = osk_actors_get(ref, &a2);
          OSK_LOGI("app: watch %08x pkg %08x moved %d (%.0f %.0f %.0f) %08x/%08x loaded %d sim %d (%.0f %.0f %.0f) %08x/%08x", (unsigned)ref,
                   (unsigned)osk_quest_ai_current_package(qs, ref), mv, (double)mp[0], (double)mp[1], (double)mp[2], (unsigned)mw,
                   (unsigned)mc, ld, sm, (double)a2.pos[0], (double)a2.pos[1], (double)a2.pos[2], (unsigned)a2.world, (unsigned)a2.cell);
      } }
    { /* an actor a quest package runs is the quest's: it moves it (logical position); the actor module follows (T-QUEST) */
        const OskQuestSys *qs = osk_quest_app_sys();
        OskActorState ds; /* (but a dragon in its fight flies and walks by the actor module: MQ301's trap volume sees Odahviing) */
        /* (one it has not moved yet is where the editor put it, but not when its day has it in another space by now: Marise's
         * body at her stall in Riften's market got the cell of her house, and nobody found her or bought from her again) */
        const OskRecRefLoc *home = qs ? (const OskRecRefLoc *)osk_rec_find(osk_quest_tables(qs)->refl, ref) : NULL;
        const int loaded = osk_actors_get_loaded(ref, &ds);
        const int away = loaded && home && !osk_quest_ref_moved(qs, ref, NULL, NULL, NULL, NULL) &&
                         (DR.interior ? home->cell != DR.interior_cell : home->cell != 0);
        if (qs && !away && osk_quest_ai_current_package(qs, ref) && !(loaded && ds.dragon && ds.dragon != 255)) return 0;
    }
    OskActorState as;
    (void)user;
    if (osk_actors_get_loaded(ref, &as)) {
        memcpy(pos, as.pos, sizeof as.pos);
        *world = DR.interior ? 0 : DR.cur_world;
        *cell = DR.interior ? DR.interior_cell : 0;
        return 1;
    }
    /* simulated off-screen: where the simulation has it (it used to be put "here", so a quest marker for
     * someone in another town pointed at a spot in the player's own cell) */
    if (!osk_actors_get(ref, &as) || !(as.world || as.cell)) return 0;
    /* ... but where a script has put him in another place since, the quest's record has him, as the cell loader does (MQ301
     * 25: Arngeir, put in the courtyard by MQ206's end, was "at" his schedule's spot in High Hrothgar, but the hall came up
     * without him; the run went in and out of the door between them for 300 s) */
    {
        const OskQuestSys *qs = osk_quest_app_sys();
        f32 mp[3];
        u32 mw = 0, mc = 0;
        if (qs && osk_quest_ref_moved(qs, ref, mp, NULL, &mw, &mc) && (mc ? mc != as.cell : (as.cell || mw != as.world))) return 0;
    }
    memcpy(pos, as.pos, sizeof as.pos);
    *world = as.cell ? 0 : as.world;
    *cell = as.cell;
    return 1;
}
/* Quest actors on a long way outside: from cell to cell. */
static u32 q3_path(void *user, u32 ref, const f32 from[3], const f32 to[3], u32 world, u32 cell, f32 (*pts)[3], u32 max) {
    (void)user, (void)ref, (void)cell;
    const f32 dx = to[0] - from[0], dy = to[1] - from[1];
    if (!world || DR.interior || world != DR.cur_world || dx * dx + dy * dy < 5000.f * 5000.f) return 0;
    return osk_nav_route(from, to, pts, max);
}
/* Quest actors the actor module walks itself: loaded, on their feet, here. */
static int q3_walker(void *user, u32 ref, f32 pos[3]) {
    (void)user;
    const OskQuestSys *qs = osk_quest_app_sys();
    OskActorState as;
    f32 p[3], h[3];
    u64 clip;
    if (DR.phase != OSK_APP_TRANSITION_NONE || !osk_actors_get_loaded(ref, &as) || as.dead || as.dragon) return 0;
    if (osk_quest_ref_pose(qs, ref, p, h, &clip, NULL, NULL) || osk_quest_rider_seat(qs, ref, p, &h[0])) return 0;
    /* gone through a door, his body still here for a moment: not his any more (its spot indoors became his spot outside:
     * Arngeir, going out to the courtyard, came 65,000 units across Skyrim on foot, his quest marker with him, MQ105 100) */
    u32 w = 0, c = 0;
    if (osk_quest_ref_moved(qs, ref, p, NULL, &w, &c) && (DR.interior ? c != DR.interior_cell : c || w != DR.cur_world)) return 0;
    memcpy(pos, as.pos, sizeof as.pos);
    return as.talking || as.combat || as.visible ? 2 : 1;
}
/* T-CHARS3: Papyrus SetLookAt / ClearLookAt / SetHeadTracking -> actor head tracking (non-actor targets: their
 * placed / moved position). */
static void q3_look_at(void *user, u32 actor, u32 target, int mode) {
    (void)user;
    if (mode >= 2) { osk_actors_set_head_tracking(actor, mode == 3); return; }
    f32 p[3];
    u32 w = 0, c = 0;
    const OskQuestSys *qs = osk_quest_app_sys();
    int have = target && target != 0x14u && qs && osk_quest_ref_position(qs, target, p, &w, &c);
    osk_actors_set_look_at(actor, mode == 1 ? target : 0, have ? p : NULL);
}
static int q3_actor_dead(u32 ref) { return osk_quest_ref_dead(osk_quest_app_sys(), ref); }
static void q3_actor_ref_state(void *user, u32 ref, OskActorRefState *out) {
    (void)user;
    if ((ref & 0xFFFF0000u) == SUMMON_REF_BASE) {
        const AppSummon *m = summon_find(ref);
        out->enable = m && !m->gone ? 0 : 1;
        if (out->enable) return;
        out->moved = 1;
        out->place = m->place;
        memcpy(out->pos, m->pos, 12);
        out->heading = m->heading;
        out->world = m->world;
        out->cell = m->cell;
        return;
    }
    const OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    out->enable = (s8)osk_quest_ref_enable_state(qs, ref);
    f32 rot[3];
    if (osk_quest_ref_moved(qs, ref, out->pos, rot, &out->world, &out->cell)) {
        out->moved = 1;
        out->place = (u8)osk_quest_ref_place_count(qs, ref);
        out->heading = rot[2];
    }
}
/* Player LCTN: XLCN of the cell under the player (OSKX side table, else the soundscape cell table). Returns 0 when the
 * cell is not ready yet (unknown). */
static int q3_player_location(u32 *loc) {
    const OskWorldCell *cells[64];
    u32 n = osk_world_ready_cells(cells, 64);
    s32 gx = (s32)floorf(A.player.pos[0] / OSK_CELL_SIZE), gy = (s32)floorf(A.player.pos[1] / OSK_CELL_SIZE);
    for (u32 i = 0; i < n; i++) {
        const OskWorldCell *c = cells[i];
        int here = DR.interior ? (c->interior && c->form_id == DR.interior_cell) : (!c->interior && c->grid_x == gx && c->grid_y == gy);
        if (!here) continue;
        *loc = c->ext && c->ext->location ? c->ext->location
                                          : osk_soundscape_cell_location(DR.cur_world, gx, gy, DR.interior ? DR.interior_cell : 0);
        /* T-QUEST7: exteriors beyond the soundscape slice (Kynesgrove for MQ106): records.osk 'XLOC' */
        if (!*loc && !DR.interior) *loc = osk_quest_exterior_location(osk_quest_app_sys(), DR.cur_world, gx, gy);
        return 1;
    }
    if (!DR.interior && (*loc = osk_quest_exterior_location(osk_quest_app_sys(), DR.cur_world, gx, gy)) != 0) return 1;
    return 0;
}
/* T-QUEST2: LCTN at an NPC's position (the soundscape cell table: XLCN of exterior and interior cells), so location
 * conditions follow actors that walked (GetInCurrentLoc on MQ102A's friend in Riverwood). */
static u32 q3_location(void *user, const f32 pos[3], u32 world, u32 cell) {
    (void)user;
    return osk_soundscape_cell_location(world, (s32)floorf(pos[0] / OSK_CELL_SIZE), (s32)floorf(pos[1] / OSK_CELL_SIZE), cell);
}
/* T-INTROVIS: ground under a cart wheel (quest vehicles): the highest walkable collision surface below z_hint + 48 (road
 * planks, bridges; steep hits such as rails are skipped), else the terrain. Only the loaded exterior space. */
static int q3_ground(void *user, f32 x, f32 y, f32 z_hint, u32 world, u32 cell, f32 *z) {
    (void)user;
    if (!A.col || cell || DR.interior || world != DR.cur_world) return 0;
    OskRayHit hit;
    f32 o[3] = {x, y, z_hint + 48.f}, d[3] = {0, 0, -1}, len = 48.f + 320.f;
    for (int k = 0; k < 3 && osk_collision_raycast(A.col, o, d, len, &hit); k++) {
        if (hit.normal[2] > 0.5f) { *z = hit.point[2]; return 1; }
        len -= o[2] - (hit.point[2] - 1.f);
        o[2] = hit.point[2] - 1.f;
        if (len <= 0.f) break;
    }
    f32 n[3];
    return osk_collision_terrain_height(A.col, x, y, z, n);
}
static void quest_on_kill(u32 victim, u32 killer) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_actor_killed(qs, victim, killer);
}
static void quest_hit(u32 victim, u32 by, u32 source, u32 projectile, u32 flags) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_actor_hit_ex(qs, victim, by, source, projectile, flags);
}
static void quest_knocked(u32 actor, int state, f32 seconds) { /* GetKnockState, OnRagdoll's condition */
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && actor) osk_quest_actor_knocked(qs, actor, state, seconds);
}
static void quest_npc_combat(u32 actor, u32 target, int state) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || osk_quest_combat_target(qs, actor) == 0x14u) return; /* it is the player's enemy by a script: it stays that */
    osk_quest_actor_combat_state(qs, actor, target, state);
}
static OskFrameView s_aim_view; /* this frame's camera (quest_step) */
static void quest_on_cast(u32 spell) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    osk_quest_spell_cast(qs, 0x14u, spell);
    osk_quest_story_cast(qs, 0x14u, 0, spell);
    /* T-QUEST8: objects that react to magic (the College's entrance test): the one the player aims at (shouts:
     * app_on_shout) */
    f32 fwd[3], eye[3];
    OskRayHit h;
    u32 base = 0;
    aim_ray(&s_aim_view, fwd, eye);
    if (A.col && osk_collision_raycast(A.col, eye, fwd, 4096.f, &h)) { /* the very thing the crosshair is on, whatever its kind */
        const u32 ref = hit_ref(&h, &base);
        if (ref && osk_quest_hears_hit(qs, ref, base)) {
            if (!osk_actors_pick(eye, fwd, h.distance, 0, NULL)) osk_quest_spell_object(qs, 0x14u, spell, ref, base);
            return;
        }
    }
    const f32 d[2] = {sinf(A.player.heading), cosf(A.player.heading)};
    osk_quest_spell_objects(qs, 0x14u, spell, A.player.pos, d, 3072.f);
}
static void quest_on_effect(u32 ref, u32 spell, u32 mgef) {
    (void)spell;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_magic_effect_applied(qs, ref, 0x14u, mgef);
}
static void quest_on_effect_ex(u32 ref, u32 spell, u32 mgef, u32 caster, f32 duration, f32 magnitude) {
    (void)spell;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_magic_effect_applied_ex(qs, ref, caster, mgef, duration, magnitude);
}
static void quest_on_word_unlocked(u32 shout) { /* story event New Voice Power */
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_story_voice_power(qs, 0x14u, shout);
}
/* T-QUEST6: a book is read: OnRead / OnEquipped on its reference (MQ206: the Elder Scroll); ref 0 = a carried one. The first
 * time a skill book raises its skill. 1 = the player reads on, 0 = it was a spell tome: learnt, and the book is gone. */
static struct { u32 n, form[256]; } s_books; /* skill books read */
static int book_read(u32 form, u32 ref) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskRecBook b;
    if (ui_row("BOOK", form, &b, sizeof b) && b.flags & 4 && b.teaches && !ref) {
        if (app_magic_learn(b.teaches)) {
            osk_inv_remove(osk_inv_player(), form, 1);
            osk_app_message("New Spell Learned");
            osk_stat_add("Spells Learned", 1);
        } else osk_app_message("You already know that spell.");
        return 0;
    }
    osk_stat_add("Books Read", 1);
    if (b.flags & 1 && app_skills() && s_books.n < OSK_ARRAY_COUNT(s_books.form)) {
        u32 i = 0;
        while (i < s_books.n && s_books.form[i] != form) i++;
        if (i == s_books.n) {
            s_books.form[s_books.n++] = form;
            osk_stat_add("Skill Books Read", 1);
            osk_skills_increment(app_skills(), (int)b.teaches - OSK_AV_FIRST_SKILL, 1);
        }
    }
    if (qs) ref = osk_quest_item_equipped(qs, 0x14u, form, ref);
    OSK_LOGI("items: read %08x (quest ref %08x)", (unsigned)form, (unsigned)ref);
    return 1;
}
static int read_book(u32 form) { return book_read(form, 0); }
/* T-QUEST8: equipped from the inventory: OnObjectEquipped / OnEquipped */
static void quest_on_equip_item(u32 form) {
    if (osk_items_kind(form) == OSK_ITEM_WEAPON) app_magic_weapon_taken();
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_item_equipped(qs, 0x14u, form, 0);
}
static void quest_on_equip_shout(u32 shout) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_object_equipped(qs, 0x14u, shout, 0, 1);
}
/* words of a shout the player may use: the unlocked ones from the first, 0 before a quest, a word wall or a dragon soul
 * gave the first */
static int quest_shout_words(const u32 words[3]) {
#if defined(OSK_HOST)
    { /* osk-sim captures (OSK_AUTOMAGIC=force): the player knows the first N words of every shout */
        const char *e = getenv("OSK_SHOUT_WORDS");
        if (e && *e) return atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e);
    }
#endif
    if (app_magic_autoplay()) return 3; /* the capture script (automagic.txt: force) shouts without a quest line */
    OskQuestSys *qs = osk_quest_app_sys();
    int n = 0;
    while (qs && n < 3 && words[n] && (osk_quest_word_state(qs, words[n]) & OSK_QWORD_UNLOCKED)) n++;
    return n;
}
static int quest_shout_learned(const u32 words[3]) {
    OskQuestSys *qs = osk_quest_app_sys();
    for (int i = 0; qs && i < 3; i++)
        if (osk_quest_word_state(qs, words[i])) return 1;
    return 0;
}
/* T-QUEST6: a shout's own effect in the app (the magic module already delivers its spell to capsule targets).
 *   Whirlwind Sprint: a dash along the aim; Dragonrend: airborne dragons in the cone are forced to land and stay down;
 *   Clear Skies: the most likely clear weather of the region, released after the shout's duration.
 * Every shout also reaches quest-only conjured actors in front (MQ105's Greybeard phantoms) and Dragonrend reaches
 * dragons out of capsule range (T-QUEST7: Fire Breath too, close by: Paarthurnax on his word wall, MQ204): their refs
 * are returned for on_effect (OnMagicEffectApply). */
#define SHOUT_WHIRLWIND_SPRINT 0x0002F7BAu
#define SHOUT_DRAGONREND 0x00044250u
#define SHOUT_CLEAR_SKIES 0x0003CD34u
#define SHOUT_FIRE_BREATH 0x0003F9EAu
#define SHOUT_UNRELENTING_FORCE 0x00013E07u
static struct { f32 sky_t; u32 sky_weather; } SH;
static void app_on_blast(const f32 pos[3], int area) { /* a spell goes off */
    osk_camera_shake_at(&A.camera, pos, area ? 1600.f : 700.f, area ? 0.5f : 0.25f, area ? 0.45f : 0.25f);
}
static u32 app_on_shout(u32 shout, u32 level, u32 spell, const f32 dir[3], u32 *reached, u32 cap) {
    static const f32 sprint_s[3] = {0.30f, 0.50f, 0.75f};  /* ~7 / 12 / 18 m at 2400 u/s [ASSUMED distances] */
    static const f32 rend_s[3] = {15.f, 18.f, 22.f};       /* Dragonrend 1..3 MGEF durations */
    static const f32 sky_s[3] = {25.f, 40.f, 60.f};        /* Clear Skies 1..3 MGEF durations */
    u32 li = level - 1u, n = 0;
    osk_camera_shake_add(&A.camera, (shout == SHOUT_UNRELENTING_FORCE ? 0.15f : 0.07f) * (f32)(level + 1u), 0.3f + 0.1f * (f32)level);
    f32 hl = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]), d[2] = {0.f, 1.f};
    if (hl > 1e-4f) d[0] = dir[0] / hl, d[1] = dir[1] / hl;
    else d[0] = sinf(A.player.heading), d[1] = cosf(A.player.heading);
    if (shout == SHOUT_WHIRLWIND_SPRINT) {
        osk_player_dash(&A.player, atan2f(d[0], d[1]), 2400.f, sprint_s[li]);
        OSK_LOGI("shout: Whirlwind Sprint %u: dash %.2f s", (unsigned)level, (double)sprint_s[li]);
    } else if (shout == SHOUT_DRAGONREND || shout == SHOUT_FIRE_BREATH) {
        OskActorState st[96];
        int rend = shout == SHOUT_DRAGONREND;
        u32 na = osk_actors_list(st, 96), hit = 0;
        for (u32 i = 0; i < na; i++) {
            if (!st[i].dragon || st[i].dead) continue;
            f32 v[3] = {st[i].pos[0] - A.player.pos[0], st[i].pos[1] - A.player.pos[1], st[i].pos[2] - A.player.pos[2]};
            f32 hd = sqrtf(v[0] * v[0] + v[1] * v[1]), dist = sqrtf(hd * hd + v[2] * v[2]);
            if (dist > (rend ? 4096.f : 1500.f)) continue; /* Dragonrend reaches far (aimed projectile) */
            if (hd > 200.f && (v[0] * d[0] + v[1] * d[1]) < 0.5f * hd) continue; /* ~60 degree cone */
            if (rend && osk_actors_dragon_rend(st[i].ref_id, rend_s[li])) hit++;
            if (n < cap) reached[n++] = st[i].ref_id;
        }
        if (rend) OSK_LOGI("shout: Dragonrend %u: %u dragon(s) forced down", (unsigned)level, (unsigned)hit);
    } else if (shout == SHOUT_CLEAR_SKIES && A.env_ok) {
        u32 w = osk_env_clear_weather(&A.env);
        if (w) {
            osk_app_force_weather(w);
            SH.sky_t = sky_s[li], SH.sky_weather = w;
            OSK_LOGI("shout: Clear Skies %u: weather %08x for %.0f s", (unsigned)level, (unsigned)w, (double)sky_s[li]);
        }
    }
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_shout_objects(qs, 0x14u, spell, A.player.pos, d, 2048.f); /* T-QUEST7: the fog of MQ204 / MQ305 */
    if (qs && n < cap) {
        f32 front[3] = {A.player.pos[0] + d[0] * 600.f, A.player.pos[1] + d[1] * 600.f, A.player.pos[2]};
        n += osk_quest_dynamic_actors_near(qs, front, DR.interior ? 0u : DR.cur_world, DR.interior ? DR.interior_cell : 0u,
                                           900.f, reached + n, cap - n);
    }
    return n;
}
/* Clear Skies runs out: the region's weather takes over again (unless something else forced another one since) */
static void app_shout_tick(f32 dt) {
    if (SH.sky_t <= 0.f) return;
    SH.sky_t -= dt;
    if (SH.sky_t > 0.f) return;
    if (A.env_ok && A.env.forced && A.env_state.weather_form_id == SH.sky_weather) osk_app_force_weather(0);
    SH.sky_weather = 0;
}
static void quest_on_combat(u32 actor, int state) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (state) OSK_LOGI("combat: %08x engages the player", (unsigned)actor);
    if (qs) osk_quest_actor_combat_state(qs, actor, state ? 0x14u : 0u, state);
}
static u32 quest_markers(OskHudMarker *out, u32 cap) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return 0;
    if ((Q3.frame++ % 30u) == 0) Q3.ntargets = osk_quest_active_targets(qs, Q3.targets, OSK_HUD_MAX_MARKERS);
    u32 n = 0;
    for (u32 i = 0; i < Q3.ntargets && n < cap; i++) {
        const OskQuestTarget *t = &Q3.targets[i];
        if (!t->in_player_space) continue;
        f32 dx = t->pos[0] - A.player.pos[0], dy = t->pos[1] - A.player.pos[1];
        if (dx * dx + dy * dy < 1.f) continue;
        out[n].bearing = atan2f(dx, dy);
        out[n++].kind = OSK_HUD_MARK_QUEST;
    }
    return n;
}
/* The markers over the targets (the game's fFloatQuestMarker settings: 20 units above, whole to 1000 units, gone at
 * 2000), on screen only. */
static u32 quest_floats(const OskFrameView *v, OskHudFloat *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < Q3.ntargets && n < cap; i++) {
        const OskQuestTarget *t = &Q3.targets[i];
        if (!t->in_player_space) continue;
        f32 p[3] = {t->pos[0], t->pos[1], t->pos[2]}, h;
        u32 ref = t->container ? t->container : t->alias_ref;
        if (t->door) p[2] += 128.f;                                  /* a door's frame */
        else if (osk_actors_position(ref, p, &h)) p[2] += 128.f;     /* a person's head */
        p[2] += 20.f;
        f32 dx = p[0] - A.player.pos[0], dy = p[1] - A.player.pos[1], dz = t->pos[2] - A.player.pos[2];
        f32 a = (2000.f - sqrtf(dx * dx + dy * dy + dz * dz)) / 1000.f;
        if (a <= 0.f) continue;
        const f32 *m = v->view_proj;
        f32 x = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3], y = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
        f32 w = m[12] * p[0] + m[13] * p[1] + m[14] * p[2] + m[15];
        if (w < 1.f || fabsf(x) > w || fabsf(y) > w) continue;
        out[n].x = (x / w * 0.5f + 0.5f) * OSK_HUD_W;
        out[n].y = (0.5f - y / w * 0.5f) * OSK_HUD_H;
        out[n++].alpha = a > 1.f ? 1.f : a;
    }
    return n;
}
static void quest_world_frame(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    u32 world = DR.interior ? 0 : DR.cur_world, cell = DR.interior ? DR.interior_cell : 0;
    osk_quest_set_player_space(world, cell);
    osk_dialogue_set_listener(A.player.pos, world, cell);
    if (A.env_ok) { /* GameHour/GameDay/GameDaysPassed follow the env clock; scripts setting them move the clock */
        double d = (double)A.env.day + A.env.hour / 24.0;
        if (osk_quest_sys_sync_clock(qs, &d)) {
            u32 day = (u32)floor(d);
            osk_env_set_time(&A.env, (f32)((d - (double)day) * 24.0), day);
        }
        osk_sched_set_date((int)osk_quest_global(qs, 0x00000036u), (int)osk_quest_global(qs, 0x00000037u));
    }
    u32 loc = 0;
    if (DR.phase == OSK_APP_TRANSITION_NONE && (A.frame_index % 10u) == 0 && q3_player_location(&loc) &&
        (!Q3.location_set || loc != Q3.location)) {
        u32 old = Q3.location_set ? Q3.location : 0;
        Q3.location = loc;
        Q3.location_set = 1;
        osk_quest_player_changed_location(qs, old, loc); /* sets the player location + story manager CLOC */
        snprintf(CB.location, sizeof CB.location, "%s", osk_quest_location_name(qs, loc));
        OSK_LOGI("location: %08x \"%s\"", (unsigned)loc, CB.location);
    }
    if ((A.frame_index % 1800u) == 900u) { /* Q3 status (correctness evidence in emulator/hardware logs) */
        OskQuestQ3Stats q3;
        OskDialogueStats ds;
        osk_quest_q3_stats(qs, &q3);
        osk_dialogue_stats(&ds);
        u32 near = 0;
        for (u32 i = 0; i < Q3.ntargets; i++) near += Q3.targets[i].in_player_space;
        OSK_LOGI("quest: Q3 location %08x (%u changes, %u quests started) | targets %u (%u in player space) | scene lines "
                 "heard %u silent %u | kills %u | clock days %.3f (%u script writes)", (unsigned)Q3.location,
                 (unsigned)q3.loc_changes, (unsigned)q3.loc_quests_started, (unsigned)Q3.ntargets, (unsigned)near,
                 (unsigned)ds.scene_heard, (unsigned)ds.scene_unheard, (unsigned)q3.kills, osk_quest_game_days(qs),
                 (unsigned)q3.clock_script_writes);
    }
}
static u32 dialogue_traits_npc(void *user, u32 ref) { (void)user; return app_person_traits(ref); } /* H3 voice type */
static u32 quest_actor_base(void *user, u32 ref) { (void)user; return osk_actors_base(ref); }

/* The factions whose members trade, and the hours they do. */
static struct { u32 n; struct { u32 faction; f32 from, to; } e[160]; } VENDORS;
static void vendors_read(void) {
    const OskRecLookup *t = ui_tab("VEND");
    OskRecVend v;
    VENDORS.n = 0;
    for (u32 i = 0; t && i < t->hdr.count && VENDORS.n < OSK_ARRAY_COUNT(VENDORS.e); i++)
        if (osk_rec_lookup_row_at(t, i, &v, sizeof v) && v.base) {
            VENDORS.e[VENDORS.n].faction = t->keys[i];
            VENDORS.e[VENDORS.n].from = (f32)v.from, VENDORS.e[VENDORS.n++].to = (f32)v.to;
        }
}
static int vendor_open(u32 ref) {
    const f32 h = A.env_ok ? (f32)A.env.hour : 12.f;
    for (u32 i = 0; i < VENDORS.n; i++) {
        const f32 a = VENDORS.e[i].from, b = VENDORS.e[i].to;
        if ((a < b ? h >= a && h < b : a > b ? h >= a || h < b : 0) && osk_quest_in_faction(osk_quest_app_sys(), ref, VENDORS.e[i].faction)) return 1;
    }
    return 0;
}
/* Conditions about how things stand (OskQuestWorldFns.condition). */
static int q3_condition(void *user, u32 func, u32 ref, u32 p1, u32 p2, f32 *v) {
    (void)user, (void)p2;
    const int pc = ref == 0x14u;
    switch (func) {
    case OSK_CF_IS_SNEAKING: {
        OskActorState as;
        if (pc) { *v = (f32)(A.player.sneaking != 0); return 1; }
        if (!osk_actors_get_loaded(ref, &as)) return 0; /* (elsewhere: what its package says) */
        *v = (f32)as.sneaking;
        return 1;
    }
    case OSK_CF_GET_OFFERS_SERVICES_NOW: *v = (f32)(ref && !pc && vendor_open(ref)); return 1;
    case OSK_CF_IS_RAINING: *v = (f32)(A.env_ok && A.env_state.rain > 0.1f); return 1;
    case OSK_CF_IS_SNOWING: *v = (f32)(A.env_ok && A.env_state.snow > 0.1f); return 1;
    case OSK_CF_IS_PLEASANT: *v = (f32)(A.env_ok && (A.env_state.weather_flags & OSK_WEATHERF_PLEASANT)); return 1;
    case OSK_CF_GET_IS_CURRENT_WEATHER: *v = (f32)(A.env_ok && A.env_state.weather_form_id == p1); return 1;
    case OSK_CF_IS_WEAPON_OUT: case OSK_CF_IS_WEAPON_MAGIC_OUT: {
        OskActorHeard h;
        *v = pc ? (f32)(CB.pc.weapon_drawn != 0) : (f32)(osk_actors_heard(ref, &h) && h.armed);
        return 1;
    }
    case OSK_CF_GET_HEALTH_PERCENTAGE: case OSK_CF_GET_ACTOR_VALUE_PERCENT: {
        const int av = func == OSK_CF_GET_HEALTH_PERCENTAGE ? OSK_AV_IDX_HEALTH : (int)p1;
        if (av < OSK_AV_IDX_HEALTH || av > OSK_AV_IDX_STAMINA) return 0;
        const OskCombatant *c = pc ? NULL : osk_combatant_get(ref);
        const OskActorValues *a = pc ? &CB.pc.av : c ? &c->av : NULL;
        *v = a && a->base[av - OSK_AV_IDX_HEALTH] > 0.f ? a->cur[av - OSK_AV_IDX_HEALTH] / a->base[av - OSK_AV_IDX_HEALTH] : 1.f;
        return 1;
    }
    case OSK_CF_HAS_LOADED_3D: case OSK_CF_GET_SITTING: case OSK_CF_GET_SLEEPING: case OSK_CF_IS_MOVING: case OSK_CF_GET_IS_FLYING:
    case OSK_CF_GET_FLYING_STATE: {
        if (pc) {
            if (func == OSK_CF_HAS_LOADED_3D) *v = 1.f;
            else if (func == OSK_CF_IS_MOVING) *v = (f32)(A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1] > 100.f);
            else *v = 0.f;
            return 1;
        }
        OskActorState s;
        const int have = osk_actors_get_loaded(ref, &s);
        if (func == OSK_CF_HAS_LOADED_3D) {
            if (!have) return 0; /* (a thing, or someone elsewhere: not known) */
            *v = 1.f;
        } else if (func == OSK_CF_GET_SITTING) *v = have ? (s.rests == 1 ? 3.f : s.rests == 3 ? 4.f : 0.f) : 0.f;
        else if (func == OSK_CF_GET_SLEEPING) *v = have ? (s.rests == 2 ? 3.f : s.rests == 4 ? 4.f : 0.f) : 0.f;
        else if (func == OSK_CF_IS_MOVING) *v = (f32)(have && s.moving);
        /* (a dragon: patrolling .. landing) */
        else if (func == OSK_CF_GET_IS_FLYING) *v = (f32)(have && s.dragon >= 1 && s.dragon <= 6);
        else *v = have && s.dragon >= 1 && s.dragon <= 6 ? 2.f : 0.f;
        return 1;
    }
    case OSK_CF_GET_DETECTED: /* does it know of p1? Asked about the player */
        if (p1 != 0x14u || !ref) return 0;
        *v = (f32)(!A.player.sneaking || CB.detection >= 0.5f);
        return 1;
    case OSK_CF_IS_TALKING: *v = (f32)(ref && osk_dialogue_speaking(ref)); return 1;
    case 185: *v = (f32)(pc && A.player.swimming); return 1;                                    /* IsSwimming */
    case 287: *v = (f32)(pc && !A.player.sneaking && (A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1] > 10000.f)); return 1; /* IsRunning */
    case 491: { /* GetMapMarkerVisible: 0 hidden, 1 seen, 2 discovered (fast travel). Run on the marker itself (an alias,
                 * MQ105's objective 10) or given it as the parameter. A discovered marker counts as 2: MQ105 points at
                 * High Hrothgar once Ivarstead's marker reads 2, and never did while it read 1. */
        const OskUiMarker *ms = NULL;
        const u32 nm = osk_ui_map_markers(&ms), mk = p1 ? p1 : ref;
        int vis = 0;
        for (u32 k = 0; mk && k < nm; k++) {
            if (ms[k].at.ref == mk) { vis = ms[k].discovered ? 2 : 0; break; }
        }
        *v = (f32)vis;
        return 1;
    }
    case 568: *v = (f32)(pc && A.player.sprinting); return 1;                                   /* IsSprinting */
    case 569: *v = pc ? (f32)(CB.pc.def.blocking != 0) : (f32)osk_actors_is_blocking(ref); return 1;/* IsBlocking */
    case 574: *v = pc ? (f32)(CB.pc.action == OSK_BODY_ACT_ATTACK_R || CB.pc.action == OSK_BODY_ACT_ATTACK_L || CB.pc.action == OSK_BODY_ACT_POWER ? 2.f : 0.f) : 0.f; return 1; /* GetAttackState */
    case 711: {                                                                                 /* GetLightLevel */
        const f32 hr = A.env_ok ? (f32)A.env.hour : 12.f;
        const f32 dl = hr < 5.f || hr > 20.f ? 0.f : hr < 7.f ? (hr - 5.f) * 0.5f : hr > 18.f ? (20.f - hr) * 0.5f : 1.f;
        *v = osk_stealth_sample_light(A.player.pos, !DR.interior, dl, 1.f, 0.15f, NULL, 0) * 100.f;
        return 1;
    }
    default: return 0;
    }
}
static void quest_step(f32 dt, const OskInput *in);
/* ---- T-QUEST / T-NEWGAME: script hooks (player MoveTo, controls, race menu, messages, fades) + package directives */
#define QG_DIRECTED 96
static const struct { u32 form; const char *name; } kRaces[] = {
    {0x13746, "Nord"}, {0x13748, "Redguard"}, {0x13741, "Breton"}, {0x13744, "Imperial"}, {0x13740, "Argonian"},
    {0x13743, "Khajiit"}, {0x13742, "Dark Elf"}, {0x13745, "High Elf"}, {0x13749, "Wood Elf"}, {0x13747, "Orc"},
};
static struct {
    u32 controls;          /* OSK_QCTL_* disabled by scripts */
    int ai_driven;
    int race_wait;              /* Game.ShowRaceMenu waiting for the T-CHARGEN menu: 1 requested, 2 open */
    OskAppRaceMenu race;
    u32 race_sel;
    u32 directed[QG_DIRECTED], ndirected; /* actors given a directive last frame */
    u32 moves;             /* player MoveTo hooks */
    /* T-INTROVIS: the player sits in the MQ101 cart (Actor.SetVehicle + PlayIdle IdleCartPrisonerCIdle) */
    int riding;            /* 1 while placed on the vehicle this frame (player physics skipped) */
    f32 ride_yaw;          /* vehicle yaw last frame (the view turns with the cart) */
    u64 ride_clip;         /* idle clip whose seat below was measured */
    f32 ride_head[3], ride_face; /* clip head position (vehicle frame) and facing (rad, relative to the vehicle) */
    f32 ride_fwd[2];       /* clip seated forward (feet - pelvis, vehicle frame) */
    int ride_have, ride_faced, on_block;
    f32 pose_from[3], pose_look[3], pose_t, rise_t, rise_yaw; /* the view as an animation of his takes it over */
    u64 pose_clip;
    int ride_fp;           /* his view on the cart is the game's own (fpcam.osk) */
    f32 ride_look[2], ride_set[2]; /* ... he looks this much round from it (yaw, pitch); the camera's as it was left */
    f32 ride_t;            /* how long that clip has gone on */
    f32 exit_face;         /* getting off: the way his head faced last frame */
    int leave;             /* something had him: he is to be put on the ground at .. */
    f32 leave_at[3];
    int walk;              /* the game walks him: this way */
    f32 walk_yaw, walk_stuck, walk_from[2], look_t;
    f32 veil[2], veil_full[2], veil_left[2]; /* mist hung before the camera by scripts: how thick, at its most, for how long (< 0 until stopped) */
    f32 sit_turn;          /* Game.SetSittingRotation: looks this much to the side of it */
    u32 props[16], nprops; /* quest-moved props (tethered carts, MoveTo'd refs) drawn by the world module */
    /* what scripts do to the picture */
    int cart_hud;                               /* Game.SetHudCartMode: no compass, prompts, crosshair */
    struct {                                    /* Message.ShowAsHelpMessage */
        char text[256], event[32];
        f32 duration, interval, t;
        int max_times, shown, on;
    } help;
    f32 fade, fade_to, fade_wait, fade_speed;   /* Game.FadeOutGame: 0 the world .. 1 black */
    f32 fade_dark_t;                            /* black for this long */
} QG;
static int cb_quiet(void) { return QG.riding || (QG.controls & (OSK_QCTL_ACTIVATE | OSK_QCTL_MOVEMENT)) != 0; } /* a scene has the player: nobody greets */
static int activation_off(void) { return (QG.controls & OSK_QCTL_ACTIVATE) != 0; }
static void qg_hold_black(void) { QG.fade = QG.fade_to = 1.f; QG.fade_wait = 0.f; QG.fade_dark_t = 0.f; }
static void qg_player_moved(void *user, const f32 pos[3], f32 rot_z, u32 world, u32 cell) {
    (void)user;
    if (s_route_active) return; /* never let background quest MoveTo hijack an active benchmark route */
    QG.moves++;
    u32 here_world = DR.interior ? 0 : DR.cur_world, here_cell = DR.interior ? DR.interior_cell : 0;
    if (!cell && !world) world = DR.cur_world;
    if (s_ng_load == 1) { /* the new game's load: loading screen from black, the quest waits (quest_step) */
        s_ng_load = 2;
        qg_hold_black();
        if (cell == here_cell && (cell || world == here_world)) {
            osk_app_teleport(pos, rot_z);
            DR.phase = OSK_APP_TRANSITION_LOADING;
            DR.t = 0;
            DR.fade = 1;
            DR.load_start_us = osk_time_us();
        } else if (osk_app_travel(cell ? 0 : world, cell, pos, rot_z) == OSK_OK) {
            DR.t = DR.fade_out_s + DR.fade_wait_s; /* already black: no fade out */
        } else s_ng_load = 0;
        osk_trace("ui", "new game load (%s)", s_ng_load ? "loading screen" : "no such location");
        if (s_ng_load) return;
    }
    /* Game.FastTravel (the carriages): the hours of the road pass, and it saves on arrival: nothing can be saved in the
     * middle of the script that calls it */
    const int fast = osk_quest_fast_travelling(osk_quest_app_sys());
    if (fast) for (int i = fast_travel_hours(pos); i > 0; i--) osk_app_hour_passes(0, 0, 0);
    if (cell == here_cell && (cell || world == here_world)) { /* same space: place the player there */
        osk_app_teleport(pos, rot_z);
        if (fast) osk_save_request_autosave(OSK_AUTOSAVE_TRAVEL);
        OSK_LOGI("quest: player MoveTo (%.0f %.0f %.0f) here", (double)pos[0], (double)pos[1], (double)pos[2]);
        return;
    }
    OskResult r = osk_app_travel(cell ? 0 : world, cell, pos, rot_z);
    if (r == OSK_OK && fast) DR.save_on_arrival = OSK_AUTOSAVE_TRAVEL;
    OSK_LOGI("quest: player MoveTo (%.0f %.0f %.0f) world %08x cell %08x: %s", (double)pos[0], (double)pos[1],
             (double)pos[2], (unsigned)world, (unsigned)cell, r == OSK_OK ? "travel" : "no such location");
}
static void qg_player_controls(void *user, u32 disabled, int ai_driven, int camera) {
    (void)user;
    QG.controls = disabled;
    QG.ai_driven = ai_driven;
    if (camera == 1 && A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
    else if (camera == 2 && A.camera.mode == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_THIRD;
}
static void qg_race_menu(void *user) {
    (void)user;
    if (osk_app_chargen_available()) { /* T-CHARGEN race menu (engine/ui/racemenu, opened by the platform app) */
        QG.race_wait = 1;
        osk_app_request_race_menu(1);
        OSK_LOGI("quest: Game.ShowRaceMenu -> race menu requested");
        return;
    }
    QG.race.open = 1; /* no chargen data: placeholder (D-pad race, CROSS) */
    QG.race.count = (u32)(sizeof kRaces / sizeof kRaces[0]);
    QG.race.index = QG.race_sel;
    QG.race.race = kRaces[QG.race_sel].form;
    QG.race.race_name = kRaces[QG.race_sel].name;
    OSK_LOGI("quest: race menu opened (placeholder character creation)");
}
const OskAppRaceMenu *osk_app_race_menu(void) { return &QG.race; }
void osk_app_race_menu_accept(void) {
    if (!QG.race.open) return;
    QG.race.open = 0;
    OSK_LOGI("quest: race menu closed: %s (%08x)", QG.race.race_name, (unsigned)QG.race.race);
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_race_menu_done(qs);
}
/* "Press [Activate] to ...": the Vita's buttons for the game's controls */
static void control_names(char *out, u32 cap, const char *t) {
    static const char *const k[][2] = {
        {"Look", "the right stick"}, {"Move", "the left stick"}, {"Activate", "X"}, {"Jump", "Triangle"}, {"Sprint", "Circle"},
        {"Ready Weapon", "Square"}, {"Shout", "Square"}, {"Left Attack/Block", "L"}, {"Right Attack/Block", "R"},
        {"Sneak", "Down"}, {"Toggle POV", "Left"}, {"Favorites", "Up"}, {"Tween Menu", "Select"}, {"Journal", "Start"},
        {"Pause", "Start"}, {"Wait", "Select + Triangle"}, {"Accept", "X"}, {"Cancel", "Circle"}, {"RotatePick", "the left stick"},
        {"RotateLock", "the right stick"}, {"LeftEquip", "L"}, {"RightEquip", "R"}, {"ChargeItem", "Triangle"},
        {"XButton", "Square"}, {"NextPage", "R"}, {"PrevPage", "L"}, {"Rotate", "the right stick"},
    };
    u32 o = 0;
    while (*t && o + 1 < cap) {
        const char *e = *t == '[' ? strchr(t, ']') : NULL;
        if (!e) {
            out[o++] = *t++;
            continue;
        }
        const u32 n = (u32)(e - t - 1);
        const char *name = NULL;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k) && !name; i++)
            if (strlen(k[i][0]) == n && !strncmp(k[i][0], t + 1, n)) name = k[i][1];
        o += (u32)snprintf(out + o, cap - o, "%.*s", name ? (int)strlen(name) : (int)n, name ? name : t + 1);
        if (o >= cap) o = cap - 1;
        t = e + 1;
    }
    out[o] = 0;
}
static void qg_message(void *user, u32 form, const char *text, int kind) {
    (void)user;
    char raw[512], help[512];
    OskRecMesg m;
    if (kind == 1 && ui_row("MESG", form, &m, sizeof m)) {
        ui_stru(m.text, raw, sizeof raw);
        control_names(help, sizeof help, raw);
        if (help[0]) osk_hud_message(&CB.hud, help);
        text = help;
    }
    if (!text || !*text) return;
    if (kind == 0) osk_hud_message(&CB.hud, text);
    else if (kind == 2) osk_ui_box(text, NULL, 0, NULL, NULL);
    OSK_LOGI("quest: %s: %s", kind == 1 ? "help" : kind == 2 ? "message box" : "notification", text);
}
static void qg_help(void *user, u32 form, const char *event, f32 duration, f32 interval, int max_times) {
    (void)user;
    if (max_times < 0) { /* ResetHelpMessage */
        if (!event[0] || !strcmp(event, QG.help.event)) QG.help.on = 0;
        return;
    }
    char raw[512];
    OskRecMesg m;
    if (!ui_row("MESG", form, &m, sizeof m)) return;
    ui_stru(m.text, raw, sizeof raw);
    control_names(QG.help.text, sizeof QG.help.text, raw);
    snprintf(QG.help.event, sizeof QG.help.event, "%s", event);
    QG.help.duration = duration > 0.f ? duration : 3.f;
    QG.help.interval = interval;
    QG.help.max_times = max_times;
    QG.help.shown = 0;
    QG.help.t = 0.f;
    QG.help.on = QG.help.text[0] != 0;
    OSK_LOGI("quest: help (%s, %.0f s every %.0f s, %d times): %s", event, (double)duration, (double)interval, max_times,
             QG.help.text);
}
static const char *qg_help_text(f32 *alpha) {
    if (!QG.help.on || QG.help.t >= QG.help.duration) return NULL;
    *alpha = fminf(1.f, fminf(QG.help.t, QG.help.duration - QG.help.t) / 0.3f); /* 0.3 s fades at both ends */
    return QG.help.text;
}
/* The help message's event done by the player (input after the scripts' control locks), or its showings used up. */
static void qg_help_tick(f32 dt, const OskInput *in) {
    if (!QG.help.on) return;
    const char *e = QG.help.event;
    int did = 0;
    if (in) {
        if (!strcmp(e, "Move") || !strcmp(e, "Forward")) did = in->lx * in->lx + in->ly * in->ly > 0.09f;
        else if (!strcmp(e, "Look")) did = in->rx * in->rx + in->ry * in->ry > 0.09f;
        else if (!strcmp(e, "Jump")) did = (in->pressed & OSK_BTN_TRIANGLE) != 0;
        else if (!strcmp(e, "Activate")) did = (in->pressed & OSK_BTN_CROSS) != 0;
        else if (!strcmp(e, "Sneak")) did = A.player.sneaking;
    }
    if (did) { QG.help.on = 0; osk_trace("ui", "help %s done", e); return; }
    QG.help.t += dt;
    if (QG.help.t < QG.help.duration + QG.help.interval) return;
    if (++QG.help.shown >= QG.help.max_times && QG.help.max_times > 0) QG.help.on = 0;
    else if (QG.help.interval <= 0.f) QG.help.on = 0; /* no interval: shown once */
    QG.help.t = 0.f;
}
/* A message's text with the script's numbers in it ("You have %.0f of %.0f ...") */
static void message_text(char *out, u32 cap, const char *t, const f32 *args, u32 n) {
    u32 o = 0, a = 0;
    while (*t && o + 1 < cap) {
        if (*t == '%' && (t[1] == '.' || t[1] == 'f' || t[1] == 'd' || t[1] == 'i' || t[1] == 'g' || t[1] == 'u')) {
            const char *e = t + 1;
            int prec = 0;
            if (*e == '.') {
                for (e++; *e >= '0' && *e <= '9'; e++) prec = prec * 10 + *e - '0';
            } else if (*e == 'f')
                prec = 2;
            o += (u32)snprintf(out + o, cap - o, "%.*f", prec > 4 ? 4 : prec, (double)(a < n ? args[a] : 0.f));
            if (o >= cap) o = cap - 1;
            a++;
            t = *e ? e + 1 : e;
        } else if (*t == '%' && t[1] == '%') {
            out[o++] = '%';
            t += 2;
        } else
            out[o++] = *t++;
    }
    out[o] = 0;
}
static void message_answer(void *user, int button) {
    if (osk_quest_app_sys()) osk_quest_message_done(osk_quest_app_sys(), (u32)(uintptr_t)user, button);
}
static int qg_message_show(void *user, u32 form, const f32 *args, u32 nargs, u32 stack) {
    (void)user;
    OskRecMesg m;
    char raw[1024], text[1024], label[10][64];
    const char *b[10];
    if (!ui_row("MESG", form, &m, sizeof m)) return 0;
    ui_stru(m.text, raw, sizeof raw);
    message_text(text, sizeof text, raw, args, nargs);
    OSK_LOGI("quest: message %08x: %s", (unsigned)form, text);
    if (!(m.flags & 1)) {
        if (text[0]) osk_hud_message(&CB.hud, text);
        return 0;
    }
    u32 n = 0;
    u32 str[10];
    const u32 nb = osk_rec_lookup_list(ui_tab("MESG"), m.buttons, 1, str, 10);
    for (; n < nb; n++) ui_stru(str[n], label[n], sizeof label[n]), b[n] = label[n];
    return osk_ui_box(text, b, n, message_answer, (void *)(uintptr_t)stack);
}
static void qg_fade(void *user, int fade_out, f32 wait, f32 seconds) {
    (void)user;
    QG.fade_to = fade_out ? 1.f : 0.f;
    if (!fade_out) QG.fade = 1.f;
    QG.fade_wait = wait;
    QG.fade_speed = 1.f / (seconds > 0.05f ? seconds : 0.05f);
    QG.fade_dark_t = 0.f;
    OSK_LOGI("quest: fade %s (after %.1f s, for %.1f s)", fade_out ? "out" : "in", (double)wait, (double)seconds);
}
static void qg_fade_tick(f32 dt) {
    if (QG.fade_wait > 0.f) QG.fade_wait -= dt;
    else if (QG.fade < QG.fade_to) QG.fade = fminf(QG.fade_to, QG.fade + dt * QG.fade_speed);
    else QG.fade = fmaxf(QG.fade_to, QG.fade - dt * QG.fade_speed);
    QG.fade_dark_t = QG.fade >= 1.f && QG.fade_to >= 1.f ? QG.fade_dark_t + dt : 0.f;
    if (QG.fade_dark_t > 20.f) QG.fade_to = 0.f, QG.fade_speed = 1.f; /* never left in the dark by a script that stopped */
}
static void qg_shake(void *user, f32 strength, f32 seconds) {
    (void)user;
    osk_camera_shake_add(&A.camera, strength, seconds > 0.f ? seconds : 1.f);
}
/* VisualEffect.Play of the game's camera effects (RFCT, drawn there as a hundred big soft sprites before the camera; the
 * opening's FXChargenFXScript plays the fog for 80 s, the needles for 115 s and the wisps for 60 s): here the fog near
 * the camera, as thick as those sprites add up to. The falling needles and dust are not drawn. */
static void qg_visual(void *user, u32 form, u32 ref, f32 seconds) {
    (void)user;
    const int wisps = form == 0x000B9700u;
    const f32 full = form == 0x000B94CDu ? 0.16f : wisps ? 0.08f : form == 0x000B96C1u ? 0.05f : 0.f;
    if (ref && ref != 0x14u) return;
    if (full <= 0.f) {
        char nm[48];
        snprintf(nm, sizeof nm, "visual.camera_fx_undrawn %08X", (unsigned)form);
        osk_fid_note("approx", nm);
        return;
    }
    OSK_APPROX("visual.camera_fx_as_veil");
    OSK_LOGI("quest: mist %08x for %.0f s", (unsigned)form, (double)seconds);
    QG.veil_full[wisps] = full;
    QG.veil_left[wisps] = seconds;
}
static void qg_weather(void *user, u32 form, int mode) {
    (void)user;
    OSK_LOGI("quest: weather %08x, %s", (unsigned)form, mode == 1 ? "at once" : mode ? "coming" : "let go");
    if (!mode) osk_app_force_weather(0);
    else if (mode == 1) osk_app_force_weather_now(form);
    else osk_app_force_weather(form);
}
static void qg_music(void *user, u32 form, int add) {
    (void)user;
    if (form) osk_soundscape_music(form, add);
}
static int q3_ref_position(void *user, u32 ref, f32 pos[3], u32 *world, u32 *cell);
static struct { s32 handle; OskVoice voice; } s_script_sounds[32];
static s32 s_script_sound_next = 1;
static void qg_script_sounds_stop_all(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_script_sounds); i++) {
        if (s_script_sounds[i].handle && s_script_sounds[i].voice) osk_audio_stop(s_script_sounds[i].voice, 0.f);
        s_script_sounds[i].handle = 0;
        s_script_sounds[i].voice = 0;
    }
}
static s32 q3_sound_play(void *user, u32 form, u32 ref) {
    (void)user;
    const OskSoundDesc *d = osk_audio_find_desc(form);
    if (!d) return 0;
    f32 at[3];
    int there = 0;
    if (ref && ref != 0x14u) {
        there = osk_actors_position(ref, at, NULL);
        if (!there && osk_quest_app_sys()) there = osk_quest_ref_position(osk_quest_app_sys(), ref, at, NULL, NULL);
    }
    const OskVoice v = osk_audio_play_desc(d, there ? at : NULL, 1.f);
    if (!v) return 0;
    u32 slot = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_script_sounds); i++) {
        if (!s_script_sounds[i].handle || osk_audio_voice_state(s_script_sounds[i].voice) == OSK_VOICE_DONE) {
            slot = i;
            break;
        }
        slot = i;
    }
    const s32 h = s_script_sound_next++;
    if (s_script_sound_next <= 0) s_script_sound_next = 1;
    s_script_sounds[slot].handle = h;
    s_script_sounds[slot].voice = v;
    return h;
}
static void q3_sound_stop(void *user, s32 instance) {
    (void)user;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_script_sounds); i++) {
        if (s_script_sounds[i].handle == instance) {
            if (s_script_sounds[i].voice) osk_audio_stop(s_script_sounds[i].voice, 0.05f);
            s_script_sounds[i].handle = 0;
            s_script_sounds[i].voice = 0;
            return;
        }
    }
}
static void q3_set_motion_type(void *user, u32 ref, s32 mode) {
    (void)user;
    app_phys_set_motion_type(ref, mode);
}
static void q3_push_actor_away(void *user, u32 src, u32 actor, f32 force) {
    (void)user;
    if (!actor || fabsf(force) < 1e-4f || (src && actor == src)) return;
    f32 sp[3] = {0}, ap[3] = {0};
    int have_s = 0, have_a = 0;
    if (src == 0x14u) { memcpy(sp, A.player.pos, 12); have_s = 1; }
    else if (src) {
        have_s = osk_actors_position(src, sp, NULL);
        if (!have_s && osk_quest_app_sys()) have_s = osk_quest_ref_position(osk_quest_app_sys(), src, sp, NULL, NULL);
    }
    if (actor == 0x14u) { memcpy(ap, A.player.pos, 12); have_a = 1; }
    else have_a = osk_actors_position(actor, ap, NULL);
    f32 dx = 0.f, dy = 1.f;
    if (have_s && have_a) {
        dx = ap[0] - sp[0], dy = ap[1] - sp[1];
        const f32 l = sqrtf(dx * dx + dy * dy);
        if (l > 1e-3f) dx /= l, dy /= l;
        else dx = 0.f, dy = 1.f;
    }
    const f32 mag = fminf(1200.f, fabsf(force) * 80.f) * (force < 0.f ? -1.f : 1.f);
    const f32 dur = fminf(1.5f, fmaxf(0.25f, fabsf(force) * 0.08f));
    const f32 vel[2] = {dx * mag, dy * mag};
    if (actor == 0x14u) {
        A.player.vel[0] += vel[0];
        A.player.vel[1] += vel[1];
        if (fabsf(force) >= 5.f) A.player.vel[2] += 180.f;
    } else {
        osk_actors_knockback(actor, vel, dur);
        quest_knocked(actor, OSK_QKNOCK_EXPLODE, dur);
        if (fabsf(force) >= 2.f) osk_actors_command(actor, OSK_ACTOR_CMD_STAGGER);
    }
}
static void qg_sound(void *user, u32 form, u32 ref) { (void)q3_sound_play(user, form, ref); }
/* Sound.PlayAndWait: the script waits until the voice ends (30 s at most; at once when nothing could play) */
static struct { OskVoice voice; u32 stack; f32 t; } s_sound_wait[8];
static int qg_sound_wait(void *user, u32 form, u32 ref, u32 stack) {
    (void)user;
    const OskSoundDesc *d = osk_audio_find_desc(form);
    f32 at[3];
    const int there = ref && ref != 0x14u && osk_actors_position(ref, at, NULL);
    const OskVoice v = d ? osk_audio_play_desc(d, there ? at : NULL, 1.f) : 0;
    for (u32 i = 0; v && i < OSK_ARRAY_COUNT(s_sound_wait); i++)
        if (!s_sound_wait[i].stack) {
            s_sound_wait[i].voice = v, s_sound_wait[i].stack = stack, s_sound_wait[i].t = 0.f;
            return 1;
        }
    return 0;
}
static void qg_sound_wait_tick(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_sound_wait); i++) {
        if (!s_sound_wait[i].stack) continue;
        s_sound_wait[i].t += dt;
        if (osk_audio_voice_state(s_sound_wait[i].voice) != OSK_VOICE_DONE && s_sound_wait[i].t < 30.f) continue;
        const u32 st = s_sound_wait[i].stack;
        s_sound_wait[i].stack = 0;
        if (qs) osk_quest_sound_done(qs, st);
    }
}
static void qg_map_marker(void *user, u32 ref) { (void)user; osk_ui_map_discover(ref); }
static void qg_show(void *user, int what, f32 value, const char *name) {
    (void)user;
    if (what == OSK_QSHOW_TITLES) osk_ui_titles(value != 0.f);
    else if (what == OSK_QSHOW_TITLE) osk_ui_title(name);
    else if (what == OSK_QSHOW_CART) QG.cart_hud = value != 0.f;
    else if (what == OSK_QSHOW_FP_GEOMETRY) s_hide_fp_geometry = value == 0.f;
    else if (what == OSK_QSHOW_SIT_TURN) {
        if (QG.riding && !QG.ride_fp) A.camera.yaw += value * 0.0174533f - QG.sit_turn;
        QG.sit_turn = value * 0.0174533f;
    }
}
/* another game begins: nothing of the last one's stays on the screen or in the ears */
static void script_state_reset(void);
static void qg_presentation_reset(void) {
    QG.cart_hud = 0;
    s_hide_fp_geometry = 0;
    osk_imod_reset();
    QG.fade = QG.fade_to = QG.fade_wait = 0.f;
    osk_camera_shake_stop(&A.camera);
    osk_ui_titles(0);
    qg_script_sounds_stop_all();
    osk_soundscape_music(0, 0);
    osk_app_force_weather(0);
    script_state_reset();
}
static void qg_player_spell(void *user, u32 spell, int add) {
    (void)user;
    if (add) app_magic_learn(spell);
    else app_magic_unlearn(spell);
}
static struct { int menu; u32 ref; } s_actor_menu;
static void qg_actor_menu(void *user, int menu, u32 actor) {
    (void)user;
    s_actor_menu.menu = menu;
    s_actor_menu.ref = actor;
}
int osk_app_take_actor_menu(u32 *ref, u32 *npc, char name[48]) {
    const int m = s_actor_menu.menu;
    OskActorState as;
    s_actor_menu.menu = 0;
    if (!m) return 0;
    *ref = s_actor_menu.ref;
    *npc = osk_actors_get(*ref, &as) ? as.npc_id : 0;
    OskQuestSys *qs = osk_quest_app_sys();
    snprintf(name, 48, "%s", qs ? osk_quest_ref_name(qs, *ref) : "");
    return m;
}
static void qg_imagespace(void *user, int op, u32 form, u32 other, f32 value) {
    (void)user;
    osk_imod_op(op, form, other, value);
}
static void qg_install_hooks(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    osk_imod_init(osk_quest_app_table(OSK_FOURCC('I', 'M', 'A', 'D')));
    OskQuestHooks hk;
    osk_quest_sys_get_hooks(qs, &hk);
    hk.player_moved = qg_player_moved;
    hk.player_controls = qg_player_controls;
    hk.race_menu = qg_race_menu;
    hk.actor_menu = qg_actor_menu;
    hk.message = qg_message;
    hk.message_show = qg_message_show;
    hk.fade = qg_fade;
    hk.imagespace = qg_imagespace;
    hk.camera_shake = qg_shake;
    hk.weather = qg_weather;
    hk.visual = qg_visual;
    hk.music = qg_music;
    hk.sound = qg_sound;
    hk.show = qg_show;
    hk.map_marker = qg_map_marker;
    hk.help = qg_help;
    hk.sound_wait = qg_sound_wait;
    memset(s_sound_wait, 0, sizeof s_sound_wait);
    hk.player_spell = qg_player_spell;
    osk_quest_sys_set_hooks(qs, &hk);
}
static const OskInput *quest_filter_input(const OskInput *in, OskInput *tmp, f32 *dt) {
    if (QG.race.open) { /* menu mode: the world waits; D-pad picks, CROSS accepts */
        u32 pr = in ? in->pressed : 0;
        if (pr & (OSK_BTN_LEFT | OSK_BTN_RIGHT)) {
            QG.race_sel = (QG.race_sel + (pr & OSK_BTN_RIGHT ? 1u : QG.race.count - 1u)) % QG.race.count;
            QG.race.index = QG.race_sel;
            QG.race.race = kRaces[QG.race_sel].form;
            QG.race.race_name = kRaces[QG.race_sel].name;
        }
        if (pr & OSK_BTN_CROSS) osk_app_race_menu_accept();
        *dt = 0.f;
        memset(tmp, 0, sizeof *tmp);
        return tmp;
    }
    if (!in || (!QG.controls && !QG.ai_driven && !QG.riding && !QG.on_block)) return in;
    *tmp = *in;
    if ((QG.controls & OSK_QCTL_MOVEMENT) || QG.ai_driven || QG.riding || QG.on_block) {
        tmp->lx = tmp->ly = 0.f;
        tmp->buttons &= ~(u32)(OSK_BTN_TRIANGLE | OSK_BTN_CIRCLE | OSK_BTN_DOWN |
                               A.settings.btn_jump | A.settings.btn_sprint | A.settings.btn_sneak | A.settings.btn_walk |
                               OSK_BTN_EXT_L2 | OSK_BTN_EXT_L3);
        A.player.sneaking = 0;
    }
    if ((QG.controls & OSK_QCTL_FIGHTING) || QG.ai_driven || QG.riding || QG.on_block)
        tmp->buttons &= ~(u32)(OSK_BTN_R | OSK_BTN_L | OSK_BTN_SQUARE |
                               A.settings.btn_attack | A.settings.btn_block | A.settings.btn_ready | A.settings.btn_shout |
                               OSK_BTN_EXT_R2);
    if ((QG.controls & OSK_QCTL_ACTIVATE) && !osk_dialogue_active() && (!DR.target || (QG.controls & OSK_QCTL_MOVEMENT)))
        tmp->buttons &= ~(u32)OSK_BTN_CROSS; /* (a door opens for whoever can walk up to it: Helgen Keep, hands bound) */
    if (QG.controls & OSK_QCTL_LOOKING) tmp->rx = tmp->ry = 0.f;
    if ((QG.controls & OSK_QCTL_CAMSWITCH) || QG.riding || QG.on_block)
        tmp->buttons &= ~(u32)(OSK_BTN_LEFT | A.settings.btn_view | OSK_BTN_EXT_R3), osk_camera_view_cancel(&A.camera);
    if (QG.controls & OSK_QCTL_MENU) tmp->buttons &= ~(u32)(OSK_BTN_START | OSK_BTN_SELECT);
    tmp->pressed &= tmp->buttons;
    return tmp;
}
/* T-INTROVIS: refs a script moved that are not actors (tethered carts, MoveTo props) -> world draw transforms. The
 * candidate list is refreshed every 30 frames (reference table walk), positions every frame. */
static void moved_props_frame(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskWorldMovedRef mr[16];
    u32 n = 0;
    if (qs && !DR.interior && DR.phase != OSK_APP_TRANSITION_LOADING) {
        if ((A.frame_index % 30u) == 0) QG.nprops = osk_quest_moved_props(qs, QG.props, 16);
        for (u32 i = 0; i < QG.nprops && n < 16; i++) {
            u32 w = 0, c = 0;
            if (!osk_quest_ref_moved(qs, QG.props[i], mr[n].pos, mr[n].rot, &w, &c) || c || w != DR.cur_world) continue;
            if (app_ref_state(NULL, QG.props[i]) == 1) continue; /* disabled by a script */
            mr[n++].form_id = QG.props[i];
        }
    }
    osk_world_set_moved_refs(mr, n);
    u32 ids[16];
    for (u32 i = 0; i < n; i++) ids[i] = mr[i].form_id;
    app_phys_scripted(ids, n); /* the script carries them (Skyrim keyframes the body): no physics of their own */
}

/* T-INTROVIS: the player riding a quest vehicle (MQ101 prisoner cart). Skyrim plays IdleCartPrisonerCIdle on the player:
 * the cart idles are authored with the root at the cart's origin, so the seat, eye height and facing come from that clip
 * (head bone, feet in front of the pelvis) placed at the cart's position and yaw. The player is placed before the camera
 * update and its physics are skipped (before: placed after the camera, then pushed by gravity and collision every frame,
 * with the body turned to the direction of the last push). Looking around stays free (MQ101 leaves looking enabled);
 * the view turns with the cart. Without the clip (no IDLC table / anims): the logical seat, standing eye height. */
static f32 wrapf_pi(f32 a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}
#define RIDE_LOOK_LEFT 0.36f /* his head is turned so far to the left of how he sits (from pictures of the game) */
#define RIDE_LOOK_DOWN (-0.1f) /* ... and so far down */
static int q3_ground(void *user, f32 x, f32 y, f32 z_hint, u32 world, u32 cell, f32 *z);
/* A bone of a clip that plays at `anchor`, in the world; the way it faces too. */
static int clip_place(u64 clip, const char *bone, f32 t, const f32 anchor[3], const f32 r[9], f32 p[3], f32 *face, f32 *len) {
    f32 m[12];
    if (!osk_actors_idle_bone_at(clip, bone, t, m, len)) return 0;
    for (int k = 0; k < 3; k++) p[k] = anchor[k] + r[k * 3] * m[3] + r[k * 3 + 1] * m[7] + r[k * 3 + 2] * m[11];
    if (face) *face = atan2f(r[0] * m[1] + r[1] * m[5] + r[2] * m[9], r[3] * m[1] + r[4] * m[5] + r[5] * m[9]);
    return 1;
}
/* Whatever had him let go: his feet belong on the ground there. */
static void ride_leave(void) {
    f32 p[3], z;
    memcpy(p, QG.leave_at, sizeof p);
    QG.leave = 0;
    if (q3_ground(NULL, p[0], p[1], p[2], DR.cur_world, 0, &z)) p[2] = z + 2.f;
    osk_player_place(&A.player, p, A.camera.yaw);
    A.player.view_yaw = A.camera.yaw;
    OSK_LOGI("quest: the player is let go at (%.0f %.0f %.0f)", (double)p[0], (double)p[1], (double)p[2]);
}
/* What the player sees in an animation of his own (fpcam.osk): eye p and its right, ahead and up, in the clip's place. */
static struct { const OskFpcamHeader *h; int tried; } FP;
static void fpcam_load(void) {
    OskPak *pak;
    const OskPakEntry *e = FP.tried ? NULL : osk_assets_find(osk_path_key(OSK_FPCAM_KEY_PATH), &pak);
    FP.tried = 1;
    void *b = e && e->size >= sizeof(OskFpcamHeader) ? malloc(e->size) : NULL;
    if (!b) return;
    const OskFpcamHeader *h = (const OskFpcamHeader *)b;
    if (osk_pak_read_sync(pak, e, 0, b, e->size) == (s64)e->size && h->magic == OSK_FPCAM_MAGIC && h->version == OSK_FPCAM_VERSION &&
        sizeof *h + (u64)h->track_count * sizeof(OskFpcamTrack) + (u64)h->key_count * 28u <= e->size) {
        FP.h = h;
        osk_mem_track(OSK_MEM_WORLD, (ptrdiff_t)e->size);
    } else {
        OSK_LOGW("app: first-person camera tracks invalid");
        free(b);
    }
}
static int fpcam_at(u64 clip, f32 t, f32 p[3], f32 m[9]) {
    fpcam_load();
    if (!FP.h) return 0;
    const OskFpcamTrack *tr = (const OskFpcamTrack *)(FP.h + 1), *end = tr + FP.h->track_count;
    const f32 *key = (const f32 *)(const void *)end;
    while (tr < end && tr->clip != clip) tr++;
    if (tr == end || !tr->key_count || tr->key_first + tr->key_count > FP.h->key_count) return 0;
    f32 x = t * tr->hz, last = (f32)(tr->key_count - 1);
    x = x < 0.f ? 0.f : x > last ? last : x;
    const u32 i = (u32)x, j = i + 1 < tr->key_count ? i + 1 : i;
    const f32 w = x - (f32)i, *a = key + (tr->key_first + i) * 7, *b = key + (tr->key_first + j) * 7;
    f32 q[4], d = 0.f, l = 0.f;
    for (int k = 0; k < 4; k++) d += a[3 + k] * b[3 + k];
    for (int k = 0; k < 4; k++) q[k] = a[3 + k] + ((d < 0.f ? -b[3 + k] : b[3 + k]) - a[3 + k]) * w, l += q[k] * q[k];
    l = l > 1e-8f ? 1.f / sqrtf(l) : 1.f;
    const f32 qx = q[0] * l, qy = q[1] * l, qz = q[2] * l, qw = q[3] * l;
    for (int k = 0; k < 3; k++) p[k] = a[k] + (b[k] - a[k]) * w;
    m[0] = 1.f - 2.f * (qy * qy + qz * qz), m[1] = 2.f * (qx * qy - qz * qw), m[2] = 2.f * (qx * qz + qy * qw);
    m[3] = 2.f * (qx * qy + qz * qw), m[4] = 1.f - 2.f * (qx * qx + qz * qz), m[5] = 2.f * (qy * qz - qx * qw);
    m[6] = 2.f * (qx * qz - qy * qw), m[7] = 2.f * (qy * qz + qx * qw), m[8] = 1.f - 2.f * (qx * qx + qy * qy);
    return 1;
}
static f32 fpcam_length(u64 clip) {
    fpcam_load();
    if (!FP.h) return 0.f;
    const OskFpcamTrack *tr = (const OskFpcamTrack *)(FP.h + 1);
    for (u32 i = 0; i < FP.h->track_count; i++)
        if (tr[i].clip == clip && tr[i].hz > 0.f) return (f32)(tr[i].key_count - 1) / tr[i].hz;
    return 0.f;
}
/* the camera turned so that this is its right and this ahead */
static void camera_face(const f32 right[3], const f32 ahead[3]) {
    f32 r0[3], u0[3];
    A.camera.roll = 0.f;
    A.camera.yaw = atan2f(ahead[0], ahead[1]), A.camera.pitch = atan2f(ahead[2], sqrtf(ahead[0] * ahead[0] + ahead[1] * ahead[1]));
    osk_camera_basis(&A.camera, NULL, r0, u0);
    A.camera.roll = atan2f(-(right[0] * u0[0] + right[1] * u0[1] + right[2] * u0[2]), right[0] * r0[0] + right[1] * r0[1] + right[2] * r0[2]);
}
/* On the prisoners' cart: the eye is where the game's first-person animation has it, and rocks with the cart; he looks
 * about from there. Returns 0 without that animation; feet = where it puts the player. */
static int ride_view(u64 clip, const f32 anchor[3], const f32 r[9], int off, f32 dt, f32 feet[3]) {
    f32 eye[3], m[9], a[3], x[3], right[3], ahead[3];
    const f32 len = fpcam_length(clip);
    const f32 sample_t = off ? QG.ride_t : fmodf(QG.ride_t, len > 0.f ? len : 1.f);
    if (len <= 0.f || !fpcam_at(clip, sample_t, eye, m)) return 0;
    /* In Skyrim, _1stperson/animations/cartprisonercexit.hkx is 11.43 s (ends sitting on the tailgate), while the
     * full 3rd-person cartprisonercexit.hkx continues to 15.67 s (jumps down to the ground and steps back). Seamlessly
     * continue the eye along 3rd-person NPC Head [Head] past `len` so the jump-down animates smoothly with zero freeze
     * and zero teleport when ExitCartEnd fires. */
    if (off && sample_t > len) {
        f32 h0[12], h1[12], h_end[12], p_end[12], full_len = 0.f;
        if (osk_actors_idle_bone_at(clip, "NPC Head [Head]", len, h0, &full_len) &&
            osk_actors_idle_bone_at(clip, "NPC Head [Head]", sample_t, h1, NULL)) {
            const f32 span = full_len > len + 0.1f ? full_len - len : 4.2f;
            f32 u = (sample_t - len) / span;
            u = u < 0.f ? 0.f : u > 1.f ? 1.f : u;
            const f32 su = u * u * (3.f - 2.f * u);
            const f32 eye0[3] = {eye[0], eye[1], eye[2]};
            eye[0] = eye0[0] + (h1[3] - h0[3]);
            eye[1] = eye0[1] + (h1[7] - h0[7]);
            eye[2] = eye0[2] + (h1[11] - h0[11]);
            if (osk_actors_idle_bone_at(clip, "NPC Head [Head]", 60.f, h_end, NULL) &&
                osk_actors_idle_bone_at(clip, "NPC Pelvis [Pelv]", 60.f, p_end, NULL)) {
                const f32 end_x = eye0[0] + (h_end[3] - h0[3]);
                const f32 end_y = eye0[1] + (h_end[7] - h0[7]);
                eye[0] += (p_end[3] - end_x) * su;
                eye[1] += (p_end[7] - end_y) * su;
            }
            /* Smoothly level pitch from the tailgate downward gaze toward straight ahead as he stands up. */
            f32 ax = m[1], ay = m[4], az = m[7] * (1.f - su);
            f32 al = sqrtf(ax * ax + ay * ay + az * az);
            if (al > 1e-4f) {
                ax /= al; ay /= al; az /= al;
                f32 rx = ay, ry = -ax, rl = sqrtf(rx * rx + ry * ry);
                if (rl > 1e-4f) {
                    rx /= rl; ry /= rl;
                    m[0] = rx; m[3] = ry; m[6] = 0.f;
                    m[1] = ax; m[4] = ay; m[7] = az;
                    m[2] = ry * az; m[5] = -rx * az; m[8] = rx * ay - ry * ax;
                }
            }
        }
    }
    QG.ride_t += dt;
    if (QG.ride_fp) {
        QG.ride_look[0] = wrapf_pi(QG.ride_look[0] + wrapf_pi(A.camera.yaw - QG.ride_set[0]));
        QG.ride_look[1] += A.camera.pitch - QG.ride_set[1];
    } else QG.ride_look[0] = QG.ride_look[1] = 0.f;
    if (QG.ride_look[1] > 1.2f) QG.ride_look[1] = 1.2f;
    if (QG.ride_look[1] < -1.2f) QG.ride_look[1] = -1.2f;
    if (off) { /* (getting off he looks where he goes) */
        const f32 k = 1.f - (dt < 1.f ? dt : 1.f);
        QG.sit_turn *= k, QG.ride_look[0] *= k, QG.ride_look[1] *= k;
    }
    const f32 yaw = QG.sit_turn + QG.ride_look[0], c = cosf(yaw), s = sinf(yaw), cp = cosf(QG.ride_look[1]), sp = sinf(QG.ride_look[1]);
    for (int k = 0; k < 3; k++) x[k] = m[k * 3], a[k] = m[k * 3 + 1] * cp + m[k * 3 + 2] * sp; /* up and down, then round */
    const f32 xr[3] = {c * x[0] + s * x[1], -s * x[0] + c * x[1], x[2]}, ar[3] = {c * a[0] + s * a[1], -s * a[0] + c * a[1], a[2]};
    for (int k = 0; k < 3; k++) {
        feet[k] = anchor[k] + r[k * 3] * eye[0] + r[k * 3 + 1] * eye[1] + r[k * 3 + 2] * eye[2];
        right[k] = r[k * 3] * xr[0] + r[k * 3 + 1] * xr[1] + r[k * 3 + 2] * xr[2];
        ahead[k] = r[k * 3] * ar[0] + r[k * 3 + 1] * ar[1] + r[k * 3 + 2] * ar[2];
    }
    feet[2] -= osk_player_eye_height(&A.player);
    A.camera.mode = OSK_CAMERA_FIRST;
    camera_face(right, ahead);
    QG.ride_set[0] = A.camera.yaw, QG.ride_set[1] = A.camera.pitch;
    QG.ride_fp = 1;
    return 1;
}
/* His animation has the player: the eye goes with it. */
static void pose_view(u64 clip, const f32 anchor[3], const f32 rot[3], const f32 eye[3], const f32 m[9], f32 dt) {
    f32 r[9], p[3], right[3], ahead[3], r0[3], u0[3];
    osk_refr_rot3(rot, r);
    for (int k = 0; k < 3; k++) {
        p[k] = anchor[k] + r[k * 3] * eye[0] + r[k * 3 + 1] * eye[1] + r[k * 3 + 2] * eye[2];
        right[k] = r[k * 3] * m[0] + r[k * 3 + 1] * m[3] + r[k * 3 + 2] * m[6];
        ahead[k] = r[k * 3] * m[1] + r[k * 3 + 1] * m[4] + r[k * 3 + 2] * m[7];
    }
    if (!QG.on_block || QG.pose_clip != clip) { /* from where he was and looked */
        for (int k = 0; k < 3; k++) QG.pose_from[k] = A.camera.pos[k] - p[k];
        QG.pose_look[0] = A.camera.yaw, QG.pose_look[1] = A.camera.pitch, QG.pose_look[2] = QG.on_block ? A.camera.roll : 0.f;
        QG.pose_t = 0.f;
        QG.pose_clip = clip;
    }
    QG.pose_t += dt;
    f32 w = QG.pose_t < 1.f ? QG.pose_t : 1.f;
    w = w * w * (3.f - 2.f * w);
    const f32 len = sqrtf(ahead[0] * ahead[0] + ahead[1] * ahead[1]), yaw = atan2f(ahead[0], ahead[1]), pitch = atan2f(ahead[2], len);
    A.camera.mode = OSK_CAMERA_FIRST;
    A.camera.roll = 0.f;
    A.camera.yaw = yaw, A.camera.pitch = pitch;
    osk_camera_basis(&A.camera, NULL, r0, u0);
    A.camera.roll = atan2f(-(right[0] * u0[0] + right[1] * u0[1] + right[2] * u0[2]), right[0] * r0[0] + right[1] * r0[1] + right[2] * r0[2]);
    A.camera.roll = QG.pose_look[2] + wrapf_pi(A.camera.roll - QG.pose_look[2]) * w;
    A.camera.yaw = QG.pose_look[0] + wrapf_pi(yaw - QG.pose_look[0]) * w;
    A.camera.pitch = QG.pose_look[1] + (pitch - QG.pose_look[1]) * w;
    for (int k = 0; k < 3; k++) p[k] += QG.pose_from[k] * (1.f - w);
    memcpy(QG.leave_at, p, sizeof p);
    QG.leave_at[2] = anchor[2] + 24.f;
    QG.leave = 1;
    p[2] -= osk_player_eye_height(&A.player);
    osk_player_place(&A.player, p, A.camera.yaw);
    A.player.view_yaw = A.camera.yaw;
    QG.on_block = 1;
    QG.rise_t = 1.2f, QG.rise_yaw = atan2f(r[1], r[4]);
}
/* Map a seated cart idle/sway clip to its matching exit clip so all 5 cart-exit clips stream into RAM during the ride
 * before Helgen gate (eliminating late-start desync and prisoner-to-prisoner clipping when getting off). */
static u64 cart_exit_for(u64 clip) {
    static u64 idle_k[11], exit_k[11];
    if (!idle_k[0]) {
        static const char *const pairs[11][2] = {
            {"cartprisoneraidle", "cartprisoneraexit"}, {"cartprisonerasway", "cartprisoneraexit"},
            {"cartprisonerbidle", "cartprisonerbexit"}, {"cartprisonerbsway", "cartprisonerbexit"},
            {"cartprisonercidle", "cartprisonercexit"}, {"cartprisonercsway", "cartprisonercexit"},
            {"cartprisonerdidle", "cartprisonerdexit"}, {"cartprisonerdsway", "cartprisonerdexit"},
            {"cartdriveridle", "cartdriverexit"},       {"cartdriveridlesway", "cartdriverexit"},
            {"cartdriveridlestill", "cartdriverexit"},
        };
        for (int i = 0; i < 11; i++) {
            char a[96], b[96];
            snprintf(a, sizeof a, "meshes/actors/character/animations/%s.hkx", pairs[i][0]);
            snprintf(b, sizeof b, "meshes/actors/character/animations/%s.hkx", pairs[i][1]);
            idle_k[i] = osk_path_key(a);
            exit_k[i] = osk_path_key(b);
        }
    }
    for (int i = 0; i < 11; i++) if (clip == idle_k[i]) return exit_k[i];
    return 0;
}
/* Issue #4: the loaded NPCs near the player are solid to him (Skyrim's character controllers). Not the dead (one
 * walks over bodies), dragons (their own fight code) or while a script walks him (MQ101's line to the block). */
static u32 player_blockers(OskBlocker *out, u32 cap) {
    OskActorState as[64];
    const u32 na = osk_actors_list(as, 64);
    u32 n = 0;
    for (u32 i = 0; i < na && n < cap; i++) {
        const OskActorState *a = &as[i];
        if (!a->loaded || a->dead || a->dragon || a->cap_radius <= 0.f) continue;
        if (DR.interior ? a->cell != DR.interior_cell : a->world != DR.cur_world) continue;
        const f32 dx = a->pos[0] - A.player.pos[0], dy = a->pos[1] - A.player.pos[1], half = a->body_half_len > 0.f ? a->body_half_len : 0.f;
        if (dx * dx + dy * dy > (400.f + half) * (400.f + half)) continue;
        f32 r = a->body_radius > 0.f ? a->body_radius : a->cap_radius * 0.75f; /* (the pose-fitted picking capsule holds the arms) */
        r = r < 14.f ? 14.f : r > 120.f ? 120.f : r;
        const u32 k = half > 1.f ? 1u + (u32)ceilf(2.f * half / (1.2f * r)) : 1u; /* a horse is longer than wide: one behind the other */
        for (u32 j = 0; j < k && n < cap; j++, n++) {
            const f32 at = k > 1u ? half * (2.f * (f32)j / (f32)(k - 1u) - 1.f) : 0.f;
            out[n].pos[0] = a->pos[0] + sinf(a->heading) * at, out[n].pos[1] = a->pos[1] + cosf(a->heading) * at, out[n].pos[2] = a->pos[2];
            out[n].radius = r;
            out[n].height = a->body_height > 0.f ? a->body_height : a->cap_height;
        }
    }
    return n;
}

static int ride_player(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    f32 seat[3], anchor[3], rot[3] = {0.f, 0.f, 0.f};
    u64 pose;
    f32 pose_t;
    int goes_round;
    if (qs && DR.phase == OSK_APP_TRANSITION_NONE && osk_quest_ref_pose(qs, 0x14u, anchor, rot, &pose, &pose_t, &goes_round)) {
        /* his head on Helgen's block */
        f32 eye[3], m[9];
        if (!fpcam_at(pose, goes_round ? fmodf(pose_t, 9.133f) : pose_t, eye, m)) { /* no track: the head of the clip, turned to the headsman */
            static const f32 level[9] = {0.f, -1.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f};
            if (!osk_actors_idle_bone(pose, "NPC Head [Head]", eye)) return 1; /* loading */
            memcpy(m, level, sizeof m);
        }
        pose_view(pose, anchor, rot, eye, m, dt);
        return 1;
    }
    if (A.camera.roll != 0.f) { /* he holds his head up again */
        const f32 k = 4.f * dt;
        A.camera.roll -= A.camera.roll * (k < 1.f ? k : 1.f);
        if (fabsf(A.camera.roll) < 0.005f) A.camera.roll = 0.f;
    }
    QG.on_block = 0;
    if (QG.rise_t > 0.f) { /* on his feet again, looking ahead */
        const f32 k = 4.f * dt < 1.f ? 4.f * dt : 1.f;
        QG.rise_t -= dt;
        A.camera.yaw += wrapf_pi(QG.rise_yaw - A.camera.yaw) * k;
        A.camera.pitch -= A.camera.pitch * k;
        A.player.view_yaw = A.camera.yaw;
    }
    if (!qs || DR.phase != OSK_APP_TRANSITION_NONE || !osk_quest_player_vehicle(qs, seat)) {
        if (QG.riding) QG.sit_turn = 0.f;
        QG.riding = QG.ride_faced = QG.ride_fp = 0;
        QG.ride_clip = 0;
        if (QG.leave && DR.phase == OSK_APP_TRANSITION_NONE && !DR.interior) ride_leave();
        QG.leave = 0;
        return 0;
    }
    int veh = osk_quest_rider_vehicle(qs, 0x14u, anchor, rot, NULL);
    f32 yaw = rot[2];
    if (veh) { /* the cart's heading in the camera convention (forward = (sin, cos)) from its rotation matrix: REFR z
                * rotation runs the other way, so yaw + clip facing looked out over the side rail (T-GLITCH2) */
        f32 r[9];
        osk_refr_rot3(rot, r);
        yaw = atan2f(r[1], r[4]); /* world image of local +Y */
    }
    u64 clip = osk_quest_actor_idle_clip(qs, 0x14u);
    if (clip != QG.ride_clip) { QG.ride_clip = clip; QG.ride_have = 0; QG.ride_t = 0.f; }
    {
        /* Preload the player's 3rd-person cart-exit clip while seated so it is resident before Helgen courtyard. */
        u64 next_exit = cart_exit_for(clip);
        if (next_exit) { f32 dummy[3]; (void)osk_actors_idle_bone(next_exit, "NPC Pelvis [Pelv]", dummy); }
    }
    if (clip && !QG.ride_have) {
        f32 pel[3], lf[3], rf[3];
        if (osk_actors_idle_bone(clip, "NPC Head [Head]", QG.ride_head) && osk_actors_idle_bone(clip, "NPC Pelvis [Pelv]", pel) &&
            osk_actors_idle_bone(clip, "NPC L Foot [Lft ]", lf) && osk_actors_idle_bone(clip, "NPC R Foot [Rft ]", rf)) {
            QG.ride_fwd[0] = (lf[0] + rf[0]) * 0.5f - pel[0]; /* seated: the feet are in front of the pelvis */
            QG.ride_fwd[1] = (lf[1] + rf[1]) * 0.5f - pel[1];
            QG.ride_face = atan2f(QG.ride_fwd[0], QG.ride_fwd[1]);
            QG.ride_have = 1;
        }
    }
    f32 p[3], face;
    if (veh && QG.ride_have) {
        f32 r[9]; /* vehicle frame -> world: the cart's yaw, pitch and roll (the head rides with the bench) */
        osk_refr_rot3(rot, r);
        for (int k = 0; k < 3; k++)
            p[k] = anchor[k] + r[k * 3] * QG.ride_head[0] + r[k * 3 + 1] * QG.ride_head[1] + r[k * 3 + 2] * QG.ride_head[2];
        p[2] -= osk_player_eye_height(&A.player);
        f32 wx = r[0] * QG.ride_fwd[0] + r[1] * QG.ride_fwd[1], wy = r[3] * QG.ride_fwd[0] + r[4] * QG.ride_fwd[1];
        face = atan2f(wx, wy); /* the clip's seated facing, rotated with the cart */
    } else {
        memcpy(p, seat, sizeof p);
        face = veh ? yaw : A.player.heading;
        if (veh) { /* T-GLITCH3: no clip (quest_ai.osk without IDLC, or the clip not in the anims pak): the prisoners'
                    * benches run along the cart, so face across it, towards the centre line (before: forward) */
            f32 r[9];
            osk_refr_rot3(rot, r);
            f32 lx = r[0] * (seat[0] - anchor[0]) + r[3] * (seat[1] - anchor[1]); /* seat offset along local +X */
            face = lx < 0.f ? atan2f(r[0], r[3]) : atan2f(-r[0], -r[3]);
        }
    }
    int faced = veh && QG.ride_have;
    if (faced) { /* where he would stand if it ended now */
        memcpy(QG.leave_at, p, sizeof p);
        QG.leave_at[2] = anchor[2] + 24.f;
        QG.leave = 1;
    }
    int fp = 0;
    if (faced) {
        const int off = osk_actors_cart_exit(clip);
        if (off) {
            f32 el = osk_quest_actor_idle_elapsed(qs, 0x14u);
            if (el >= 0.f) QG.ride_t = el;
        }
        f32 r[9], body[3];
        osk_refr_rot3(rot, r);
        fp = ride_view(clip, anchor, r, off, dt, p);
        if (fp && off && clip_place(clip, "NPC Pelvis [Pelv]", 60.f, anchor, r, body, NULL, NULL)) memcpy(QG.leave_at, body, sizeof body);
    }
    if (!fp) QG.ride_fp = 0;
    if (!fp && faced && osk_actors_cart_exit(clip)) { /* getting off: the eye goes with his head, the view with the way it turns */
        f32 r[9], hd[3], f, body[3];
        osk_refr_rot3(rot, r);
        if (clip_place(clip, "NPC Head [Head]", QG.ride_t, anchor, r, hd, &f, NULL)) {
            if (QG.ride_t == 0.f) QG.exit_face = f;
            A.camera.yaw += wrapf_pi(f - QG.exit_face);
            A.camera.pitch -= A.camera.pitch * (dt < 0.5f ? dt : 0.5f);
            QG.exit_face = f;
            QG.ride_t += dt;
            f32 root[3], ahead, len, k = 1.5f * dt;
            QG.look_t -= dt;
            if (clip_place(clip, "NPC Root [Root]", QG.ride_t, anchor, r, root, &ahead, &len) && QG.ride_t > len - 3.f && QG.look_t <= 0.f)
                A.camera.yaw += wrapf_pi(ahead - A.camera.yaw) * (k < 1.f ? k : 1.f); /* and then straight ahead */
            memcpy(p, hd, sizeof p);
            p[2] -= osk_player_eye_height(&A.player);
            QG.riding = QG.ride_faced = 1; /* (the view is his already) */
            QG.ride_yaw = yaw;
            if (clip_place(clip, "NPC Pelvis [Pelv]", 60.f, anchor, r, body, NULL, NULL)) memcpy(QG.leave_at, body, sizeof body);
        }
    }
    if (fp) ;
    else if (!QG.riding || (faced && !QG.ride_faced)) { A.camera.yaw = face - RIDE_LOOK_LEFT + QG.sit_turn; A.camera.pitch = RIDE_LOOK_DOWN; } /* sat down */
    else if (veh) A.camera.yaw += wrapf_pi(yaw - QG.ride_yaw);
    if (getenv("OSK_QG_TRACE") && (A.frame_index % 150u) == 0)
        OSK_LOGI("QG ride: vehicle %d anchor (%.0f %.0f %.0f) yaw %.2f clip %016llx have %d head (%.0f %.0f %.0f) face %.2f -> "
                 "feet (%.0f %.0f %.0f) eye %.0f cam yaw %.2f", veh, (double)anchor[0], (double)anchor[1], (double)anchor[2],
                 (double)yaw, (unsigned long long)clip, QG.ride_have, (double)QG.ride_head[0], (double)QG.ride_head[1],
                 (double)QG.ride_head[2], (double)QG.ride_face, (double)p[0], (double)p[1], (double)p[2],
                 (double)osk_player_eye_height(&A.player), (double)A.camera.yaw);
    if (getenv("OSK_QG_TRACE") && (A.frame_index % 600u) == 0) { /* the four prisoner seats as authored (cart frame) */
        static const char *k_seat_clip[] = {"a", "b", "c", "d"};
        for (int s = 0; s < 4; s++) {
            char path[96];
            f32 hd[3], pl[3], lf[3], rf[3];
            snprintf(path, sizeof path, "meshes/actors/character/animations/cartprisoner%sidle.hkx", k_seat_clip[s]);
            u64 k = osk_path_key(path);
            if (osk_actors_idle_bone(k, "NPC Head [Head]", hd) && osk_actors_idle_bone(k, "NPC Pelvis [Pelv]", pl) &&
                osk_actors_idle_bone(k, "NPC L Foot [Lft ]", lf) && osk_actors_idle_bone(k, "NPC R Foot [Rft ]", rf))
                OSK_LOGI("QG seat %s: head (%.0f %.0f %.0f) pelvis (%.0f %.0f %.0f) feet (%.0f %.0f)", k_seat_clip[s], (double)hd[0],
                         (double)hd[1], (double)hd[2], (double)pl[0], (double)pl[1], (double)pl[2], (double)((lf[0] + rf[0]) * .5f),
                         (double)((lf[1] + rf[1]) * .5f));
        }
    }
    if (getenv("OSK_QG_TRACE") && (A.frame_index % 150u) == 0 && veh) { /* + = looking into the cart */
        f32 tx = anchor[0] - p[0], ty = anchor[1] - p[1];
        OSK_LOGI("QG ride: clip head (%.0f %.0f %.0f) fwd (%.2f %.2f) clip %016llx", (double)QG.ride_head[0], (double)QG.ride_head[1],
                 (double)QG.ride_head[2], (double)QG.ride_fwd[0], (double)QG.ride_fwd[1], (unsigned long long)QG.ride_clip);
        OSK_LOGI("QG ride: facing into cart %.2f (cart yaw %.2f, rot z %.2f)", (double)((sinf(face) * tx + cosf(face) * ty) /
                 (sqrtf(tx * tx + ty * ty) + 1e-3f)), (double)yaw, (double)rot[2]);
    }
    QG.ride_yaw = yaw;
    QG.ride_faced = faced;
    QG.riding = 1;
    osk_player_place(&A.player, p, face);
    A.player.view_yaw = A.camera.yaw;
    return 1;
}

/* ---- People whose own package has them in furniture with an idle of its own ----
 * The quest AI does this for the actors it tracks (osk_quest_actor_furniture_idle); who is in no alias runs by the schedule,
 * which knows chairs and beds only: the wounded of every army camp stood about, so did who hangs in a spider's web. The seat is
 * the linked furniture their package goes to. They leave it when the package's conditions or hours end, when one above it in
 * their list may run, when a quest takes them, and for a fight. */
static struct Seated { u32 ref, npc, pack; const OskPropAmbush *amb; u64 clip, out; f32 pos[3], rot[3], t, look_t, to[3], turn, scale, floor, end[3], slip[3]; u8 leaves, there, out_at; } s_seated[48];
static u32 s_seated_n, s_seated_slot;
static u32 seated_link(const OskQuestTables *t, u32 ref) {
    const OskRecRefLoc *l = t->refl ? (const OskRecRefLoc *)osk_rec_find(t->refl, ref) : NULL;
    const OskRecAiRef *a = t->aref ? (const OskRecAiRef *)osk_rec_find(t->aref, ref) : NULL;
    const u32 *e = l && l->linked.count ? osk_rec_list(t->refl, l->linked, 2) : NULL;
    for (u32 i = 0; e && i < l->linked.count; i++) if (!e[2 * i]) return e[2 * i + 1];
    e = a && a->linked.count ? osk_rec_list(t->aref, a->linked, 2) : NULL;
    for (u32 i = 0; e && i < a->linked.count; i++) if (!e[2 * i]) return e[2 * i + 1];
    return 0;
}
static int seated_place(const OskQuestTables *t, u32 furn, u32 *base, f32 pos[3], f32 rot[3]) {
    const OskRecRefLoc *l = t->refl ? (const OskRecRefLoc *)osk_rec_find(t->refl, furn) : NULL;
    const OskRecAiRef *a = t->aref ? (const OskRecAiRef *)osk_rec_find(t->aref, furn) : NULL;
    if (!l && !a) return 0;
    *base = l ? l->base : a->base;
    memcpy(pos, l ? l->pos : a->pos, 12);
    if (l) memcpy(rot, l->rot, 12);
    else rot[0] = rot[1] = 0.f, rot[2] = a->rot_z;
    return 1;
}
static int seated_runs(OskQuestSys *qs, u32 pack, u32 ref) { /* its conditions, and its hours */
    const OskRecPkai *p = osk_quest_tables(qs)->pkai ? (const OskRecPkai *)osk_rec_find(osk_quest_tables(qs)->pkai, pack) : NULL;
    if (!p || osk_quest_package_conditions(qs, pack, ref) != 1) return 0;
    if (p->hour < 0) return 1;
    const f32 since = fmodf(A.env.hour - (f32)p->hour - (p->minute > 0 ? (f32)p->minute / 60.f : 0.f) + 48.f, 24.f);
    return since * 60.f < (p->duration > 0 ? (f32)p->duration : 60.f);
}
/* what their own list has them do now: the first that may run (check placed ACHR base first: leveled templates like
 * LvlDraugrAmbush1H carry their own ambush package list in NPKG instead of their LVLN pick's) */
static u32 seated_pack(OskQuestSys *qs, u32 npc, u32 ref) {
    const OskQuestTables *t = osk_quest_tables(qs);
    const void *npkg = t->npkg;
    if (!npkg) return 0;
    const OskRecRefLoc *rl = t->refl ? (const OskRecRefLoc *)osk_rec_find(t->refl, ref) : NULL;
    const OskRecAiRef *ar = !rl && t->aref ? (const OskRecAiRef *)osk_rec_find(t->aref, ref) : NULL;
    const u32 ids[2] = {rl ? rl->base : ar ? ar->base : 0, npc};
    for (int k = 0; k < 2; k++) {
        if (!ids[k] || (k == 1 && ids[1] == ids[0])) continue;
        const OskRecList *l = (const OskRecList *)osk_rec_find(npkg, ids[k]);
        const u32 *e = l ? osk_rec_list(npkg, *l, 1) : NULL;
        for (u32 i = 0; e && i < l->count; i++) if (seated_runs(qs, e[i], ref)) return e[i];
    }
    return 0;
}
static void seated_look(OskQuestSys *qs, const u32 *now, u32 nnow) { /* one of the loaded actors */
    OskActorInfo a;
    const OskQuestTables *t = osk_quest_tables(qs);
    if (s_seated_n >= OSK_ARRAY_COUNT(s_seated)) return;
    s_seated_slot = (s_seated_slot + 1u) % 128u;
    if (!osk_actors_debug_info(s_seated_slot, &a) || a.dead || a.combat || a.furn_state || !a.skeleton) return;
    int walks = 0; /* the quest's packages have it */
    for (u32 i = 0; i < nnow; i++) walks |= now[i] == a.ref_id;
    for (u32 i = 0; i < s_seated_n; i++) if (s_seated[i].ref == a.ref_id) return;
    const u32 furn = seated_link(t, a.ref_id);
    struct Seated s;
    u32 base, w, c;
    f32 to[3];
    memset(&s, 0, sizeof s);
    if (!furn || !seated_place(t, furn, &base, s.pos, s.rot)) return;
    s.amb = osk_prop_ambush_find(a.skeleton, base, a.scale);
    if (s.amb) {
        s.clip = osk_prop_ambush_clip(s.amb, s.amb->in), s.out = osk_prop_ambush_clip(s.amb, s.amb->out);
        if (s.clip && !osk_assets_find(s.clip, NULL)) s.clip = 0;
        if (!osk_assets_find(s.out, NULL)) s.out = 0;
        if (!s.clip && !s.out) return;
    } else if (!strstr(a.skeleton, "actors/character/") || !(s.clip = osk_quest_furniture_floor_clip(qs, furn))) return; /* (those idles are people's) */
    s.scale = a.scale;
    s.ref = a.ref_id, s.npc = a.npc_id, s.pack = seated_pack(qs, a.npc_id, a.ref_id);
    if (walks && !(s.amb && s.pack && osk_quest_ai_current_package(qs, s.ref) == s.pack)) return;
    const OskRecPkai *p = s.pack ? (const OskRecPkai *)osk_rec_find(t->pkai, s.pack) : NULL;
    if (!p || p->proc == OSK_AIPROC_SANDBOX || p->proc == OSK_AIPROC_WANDER) return;
    if (!osk_quest_package_target(qs, s.pack, a.ref_id, &w, &c, to)) return;
    if (fabsf(to[0] - s.pos[0]) + fabsf(to[1] - s.pos[1]) + fabsf(to[2] - s.pos[2]) > 8.f) return;
    OskActorState as;
    s.there = s.amb || !osk_actors_get_loaded(s.ref, &as) || !as.visible; /* not seen yet: has been there all along */
    s_seated[s_seated_n++] = s;
    if (getenv("OSK_QG_TRACE")) OSK_LOGI("QG %08x is in furniture %08x by package %08x", (unsigned)s.ref, (unsigned)furn, (unsigned)s.pack);
}
/* Who hangs or lies in its ambush by the very package the quest has it follow stays there: that is what the package has it
 * do (Arvel, tracked for his scenes, was let out of his web, came through it to greet the player and was cut down in place
 * of it, MS13 8). */
static int seated_keeps(u32 ref, u32 pack) {
    for (u32 i = 0; i < s_seated_n; i++) if (s_seated[i].ref == ref) return s_seated[i].amb && pack == s_seated[i].pack;
    return 0;
}
/* Where its way out has it now; a fall ends on the floor. */
static void seated_way(struct Seated *s, f32 at[3], f32 *heading) {
    f32 w[4];
    osk_prop_ambush_at(s->amb, s->out ? s->t : 1e9f, s->scale, w);
    f32 u = s->amb->out_s > 0.f ? (s->t / s->amb->out_s - 0.5f) * 2.f : 1.f; /* over its second half it comes to `end` */
    u = u < 0.f ? 0.f : u > 1.f ? 1.f : u * u * (3.f - 2.f * u);
    const f32 sh = sinf(s->rot[2]), ch = cosf(s->rot[2]);
    at[0] = s->pos[0] + w[0] * ch + w[1] * sh, at[1] = s->pos[1] - w[0] * sh + w[1] * ch, at[2] = s->pos[2] + w[2];
    *heading = s->rot[2] - w[3];
    if (at[2] < s->floor) at[2] = s->floor;
    for (int k = 0; k < 3; k++) at[k] += s->slip[k] * u;
}
/* Room for somebody to stand at p and go any way from there: nothing solid round the knees. */
static int seated_room(const f32 p[3], f32 scale) {
    const f32 o[3] = {p[0], p[1], p[2] + 32.f * scale};
    OskRayHit h;
    for (u32 k = 0; A.col && k < 8u; k++) {
        const f32 a = 0.78539816f * (f32)k, d[3] = {sinf(a), cosf(a), 0.f};
        if (osk_collision_raycast(A.col, o, d, 28.f * scale, &h)) return 0;
    }
    return 1;
}
/* It goes on from here: the first place before it where one can walk and is clear of what it lay in, else the first
 * where one can walk. */
static void seated_out(const struct Seated *s, f32 to[3]) {
    f32 z, at[3] = {0.f, 0.f, 0.f};
    int found = 0;
    const f32 sh = sinf(s->rot[2]), ch = cosf(s->rot[2]);
    for (u32 k = 0; k < 10u; k++) {
        const f32 p[3] = {to[0] + sh * 24.f * (f32)k, to[1] + ch * 24.f * (f32)k, to[2] + 8.f};
        if (!osk_nav_locate(p, &z) || z > s->pos[2] + 128.f) continue;
        const f32 q[3] = {p[0], p[1], z};
        const int room = seated_room(q, s->scale > 0.f ? s->scale : 1.f);
        if (room || !found) memcpy(at, q, sizeof at), found = 1;
        if (room) break;
    }
    if (found) memcpy(to, at, sizeof at);
}
static void seated_frame(OskQuestSys *qs, f32 dt, u32 *now, u32 *nnow) {
    for (u32 i = 0; i < s_seated_n; i++) {
        struct Seated *s = &s_seated[i];
        OskActorState as;
        int gone = !osk_actors_get_loaded(s->ref, &as) || as.dead || (as.combat && !s->amb) || *nnow >= QG_DIRECTED || s->out_at > 1u;
        for (u32 k = 0; k < *nnow && !gone; k++) gone = now[k] == s->ref;
        const int fights = as.combat && !(s->amb && s->amb->furniture == 0x00045D99u); /* (a web holds who hangs in it, struck or not) */
        if (!gone && !s->leaves && ((s->look_t -= dt) <= 0.f || fights)) {
            s->look_t = 0.25f;
            if (fights || seated_pack(qs, s->npc, s->ref) != s->pack) {
                OskRayHit h;
                const f32 from[3] = {s->pos[0] + sinf(s->rot[2]) * 48.f, s->pos[1] + cosf(s->rot[2]) * 48.f, s->pos[2] + 32.f};
                s->leaves = 1, s->t = 0.f;
                s->floor = A.col && osk_collision_raycast(A.col, from, (const f32[3]){0.f, 0.f, -1.f}, 1600.f, &h) ? h.point[2] : -1e9f;
                if (s->amb) { /* where the clip leaves it, and where it can go on from */
                    s->t = 1e9f;
                    memset(s->slip, 0, sizeof s->slip);
                    seated_way(s, s->to, &s->turn);
                    memcpy(s->end, s->to, sizeof s->end);
                    /* Ceiling-drop ambushes (e.g. FrostSpiderAmbush01): the exit clip begins the fall and Havok gravity
                     * finishes it to the floor below; carry the landing all the way down to s->floor before nav snap. */
                    if (s->floor > -1e8f && s->to[2] < s->pos[2] - 64.f && s->end[2] > s->floor + 32.f) s->end[2] = s->floor;
                    seated_out(s, s->end);
                    for (int k = 0; k < 3; k++) s->slip[k] = s->end[k] - s->to[k];
                    s->t = 0.f;
                }
            }
        }
        if (s->leaves && !gone) {
            if (!s->amb) gone = 1;
            else {
                seated_way(s, s->to, &s->turn);
                if ((s->t += dt) >= (s->out ? s->amb->out_s : 0.f) && s->out_at++ == 0 && getenv("OSK_QG_TRACE")) /* then he is his own man */
                    OSK_LOGI("QG %08x is out at (%.0f %.0f %.0f) from (%.0f %.0f %.0f) heading %.2f", (unsigned)s->ref, (double)s->end[0], (double)s->end[1], (double)s->end[2], (double)s->pos[0], (double)s->pos[1], (double)s->pos[2], (double)s->rot[2]);
            }
        }
        if (gone) {
            if (getenv("OSK_QG_TRACE")) OSK_LOGI("QG %08x leaves its furniture (combat %d dead %d)", (unsigned)s->ref, as.combat, as.dead);
            *s = s_seated[--s_seated_n]; i--;
            continue;
        }
        OskActorDirective ad;
        memset(&ad, 0, sizeof ad);
        const f32 dx = s->pos[0] - as.pos[0], dy = s->pos[1] - as.pos[1];
        if (dx * dx + dy * dy < 64.f * 64.f) s->there = 1;
        const int moves = s->amb && s->leaves;
        memcpy(ad.goal, moves ? s->to : s->pos, 12);
        memcpy(ad.anchor, ad.goal, 12);
        memcpy(ad.anchor_rot, s->rot, 12);
        ad.heading = ad.anchor_rot[2] = moves ? s->turn : s->rot[2];
        ad.unarmed = !s->amb || !s->leaves;
        if (s->there) {
            ad.kind = 2;
            ad.idle_clip = s->out && (s->leaves || !s->clip) ? s->out : s->clip;
            ad.afoot = 1, ad.once = s->leaves || ad.idle_clip == s->out, ad.t = s->leaves ? s->t : 0.f; /* (once: its fight waits till it is out) */
        } else ad.kind = 1, ad.exact = ad.faces = ad.still = 1;
        osk_actors_set_directive(s->ref, &ad);
        now[(*nnow)++] = s->ref;
    }
    for (u32 i = 0; i < 4u; i++) seated_look(qs, now, *nnow);
}

/* Quest packages of loaded actors -> engine/actor directives (walk there on the navmesh, stay); the AI-driven player
 * (MQ101 cart ride, "follow me" walks) is moved along its package at package speed. */
static void qg_directives(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    { /* T-INTROVIS debug (HOST and Vita): OSK_TRACE_REF=<hex ref> logs where that actor is every 15 frames */
        static const char *tr;
        static int tr_init;
        if (!tr_init) tr = getenv("OSK_TRACE_REF"), tr_init = 1;
        if (tr && (A.frame_index % 15u) == 0) {
            u32 ref = (u32)strtoul(tr, NULL, 16);
            f32 ap[3] = {0, 0, 0}, ah = 0.f, qp[3] = {0, 0, 0}, qr[3];
            int live = osk_actors_position(ref, ap, &ah), q = osk_quest_ref_moved(qs, ref, qp, qr, NULL, NULL);
            f32 gz = 0.f;
            int g = q3_ground(NULL, A.player.pos[0], A.player.pos[1], A.player.pos[2] + 64.f, DR.cur_world, 0, &gz);
            OSK_LOGI("trace %08x: actor %d (%.0f %.0f %.0f) | quest moved %d (%.0f %.0f %.0f) disabled %d | player (%.0f %.0f %.0f)"
                     " ground %d %.0f eye %.0f riding %d package %08x",
                     (unsigned)ref, live, (double)ap[0], (double)ap[1], (double)ap[2], q, (double)qp[0], (double)qp[1],
                     (double)qp[2], osk_quest_ref_disabled(qs, ref), (double)A.player.pos[0], (double)A.player.pos[1],
                     (double)A.player.pos[2], g, (double)gz, (double)A.camera.pos[2], QG.riding, (unsigned)osk_quest_ai_current_package(qs, ref));
        }
    }
    for (u32 i = 0; i < 2; i++) { /* the mist goes as its last wisps do */
        const f32 to = QG.veil_left[i] != 0.f ? QG.veil_full[i] : 0.f;
        if (QG.veil_left[i] > 0.f && (QG.veil_left[i] -= dt) < 0.f) QG.veil_left[i] = 0.f;
        QG.veil[i] += (to - QG.veil[i]) * (dt < 2.f ? dt * 0.5f : 1.f);
    }
    if (QG.race_wait == 2 && !osk_app_race_menu_open()) { /* closed: Game.ShowRaceMenu returns */
        QG.race_wait = 0;
        osk_quest_race_menu_done(qs);
        OSK_LOGI("quest: race menu closed, MQ101 continues");
    }
    OskQuestAiDirective d[QG_DIRECTED];
    u32 here_world = DR.interior ? 0 : DR.cur_world, here_cell = DR.interior ? DR.interior_cell : 0;
    u32 n = osk_quest_ai_directives_space(qs, here_world, here_cell, d, QG_DIRECTED);
    u32 now[QG_DIRECTED], nnow = 0;
    static int qg_trace = -1;
    if (qg_trace < 0) qg_trace = getenv("OSK_QG_TRACE") != NULL;
    /* (the player riding a vehicle is placed by ride_player before the camera update, T-INTROVIS) */
    if (qg_trace && (A.frame_index % 150u) == 0) {
        OskQuestAiStats st;
        osk_quest_ai_stats(qs, &st);
        f32 vs[3];
        int veh = osk_quest_player_vehicle(qs, vs);
        OSK_LOGI("QG vehicle %d seat (%.0f %.0f %.0f) phase %d", veh, (double)vs[0], (double)vs[1], (double)vs[2], (int)DR.phase);
        OSK_LOGI("QG %u directives, ai tracked %u, ai_driven %d ctl %x, player (%.0f %.0f %.0f) w %08x c %08x", (unsigned)n,
                 (unsigned)st.tracked, QG.ai_driven, (unsigned)QG.controls, (double)A.player.pos[0], (double)A.player.pos[1],
                 (double)A.player.pos[2], (unsigned)here_world, (unsigned)here_cell);
    }
    for (u32 i = 0; i < n; i++) {
        int here = d[i].cell ? d[i].cell == here_cell : (!here_cell && d[i].world == here_world);
        if (d[i].ref == 0x14u) {
            if (qg_trace && (A.frame_index % 150u) == 0)
                OSK_LOGI("QG player pkg %08x proc %u done %d ai %d here %d goal (%.0f %.0f %.0f) w %08x c %08x at (%.0f %.0f %.0f) ctl %x",
                         (unsigned)d[i].package, d[i].proc, d[i].done, QG.ai_driven, here, (double)d[i].goal[0],
                         (double)d[i].goal[1], (double)d[i].goal[2], (unsigned)d[i].world, (unsigned)d[i].cell,
                         (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (unsigned)QG.controls);
            if (!QG.ai_driven || !here || DR.phase != OSK_APP_TRANSITION_NONE) continue;
            f32 dx = d[i].goal[0] - A.player.pos[0], dy = d[i].goal[1] - A.player.pos[1], dist = sqrtf(dx * dx + dy * dy);
            f32 r = d[i].exact ? 20.f : d[i].radius > 32.f ? d[i].radius : 32.f;
            const int there = dist <= r;
            f32 want = there ? d[i].heading : atan2f(dx, dy);
            if (!there && !QG.riding && !QG.on_block) {
                f32 mx = A.player.pos[0] - QG.walk_from[0], my = A.player.pos[1] - QG.walk_from[1];
                QG.walk_stuck = mx * mx + my * my > 16.f * 16.f ? 0.f : QG.walk_stuck + dt;
                if (QG.walk_stuck == 0.f) QG.walk_from[0] = A.player.pos[0], QG.walk_from[1] = A.player.pos[1];
                if (QG.walk_stuck > 2.f) { /* something is in the way: past it */
                    f32 step = 90.f * dt, z, p[3] = {A.player.pos[0] + dx / dist * step, A.player.pos[1] + dy / dist * step, A.player.pos[2]};
                    if (q3_ground(NULL, p[0], p[1], p[2], DR.cur_world, 0, &z)) p[2] = z + 2.f;
                    osk_player_place(&A.player, p, want);
                    QG.walk_stuck = 2.1f;
                } else {
                    QG.walk = d[i].speed == 1 || d[i].speed == 2 ? 2 : 1;
                    QG.walk_yaw = want;
                }
            }
            QG.look_t -= dt;
            if ((!there || d[i].faces) && QG.look_t <= 0.f && !QG.riding && !QG.on_block) { /* the view turns the way he walks, unless it is being turned */
                f32 k = 2.5f * dt;
                A.camera.yaw += wrapf_pi(want - A.camera.yaw) * (k < 1.f ? k : 1.f);
                A.camera.pitch -= A.camera.pitch * (k < 1.f ? k : 1.f);
            }
            continue;
        }
        if (!here || nnow >= QG_DIRECTED || seated_keeps(d[i].ref, d[i].package)) continue;
        f32 ap[3] = {0};
        OskActorState as;
        int known = osk_actors_get_loaded(d[i].ref, &as); /* loaded actors walk; the rest are the quest's */
        if (known) memcpy(ap, as.pos, sizeof ap);
        if (qg_trace && (A.frame_index % 150u) == 0) {
            f32 ddx = d[i].goal[0] - A.player.pos[0], ddy = d[i].goal[1] - A.player.pos[1];
            if (ddx * ddx + ddy * ddy < 8000.f * 8000.f)
                OSK_LOGI("QG  %08x pkg %08x proc %u done %d goal (%.0f %.0f) actor %d at (%.0f %.0f)", (unsigned)d[i].ref,
                         (unsigned)d[i].package, d[i].proc, d[i].done, (double)d[i].goal[0], (double)d[i].goal[1], known,
                         known ? (double)ap[0] : 0.0, known ? (double)ap[1] : 0.0);
        }
        if (!known) continue;
        OskActorDirective ad;
        memset(&ad, 0, sizeof ad);
        ad.kind = 1;
        ad.still = d[i].proc != 6 && d[i].proc != 7 && d[i].proc != 9 && d[i].proc != 10; /* wander, sandbox, sleep, eat */
        ad.speed = d[i].speed;
        ad.unarmed = d[i].unarmed != 0 || d[i].tied;
        ad.drawn = d[i].drawn && !ad.unarmed;
        ad.sneaks = d[i].sneaks != 0;
        ad.tied = d[i].tied != 0;
        { /* walk to where the quest has it (its logical position follows the package), else the package goal */
            f32 lp[3], lr[3];
            u32 lw = 0, lc = 0;
            int goes_round;
            if (osk_quest_ref_pose(qs, d[i].ref, ad.anchor, ad.anchor_rot, &ad.idle_clip, &ad.t, &goes_round)) { /* at Helgen's block */
                ad.loop = (u8)goes_round;
                ad.idle_next = osk_quest_ref_pose_next(qs, d[i].ref);
                ad.beheaded = (u8)osk_quest_ref_beheaded(qs, d[i].ref);
                memcpy(ad.goal, ad.anchor, sizeof ad.goal);
                ad.heading = ad.anchor_rot[2];
                ad.kind = 2;
                ad.once = 1;
            } else if (osk_quest_actor_furniture_idle(qs, d[i].ref, ad.anchor, ad.anchor_rot, &ad.idle_clip)) {
                /* issue #4: on the floor marker (Helgen's wounded, the one kneeling by them): its loop once he is
                 * there, walked to the mark before */
                const f32 fx = ad.anchor[0] - ap[0], fy = ad.anchor[1] - ap[1];
                memcpy(ad.goal, ad.anchor, sizeof ad.goal);
                ad.heading = ad.anchor_rot[2];
                if (fx * fx + fy * fy < 64.f * 64.f) ad.kind = 2, ad.afoot = 1;
                else ad.idle_clip = 0, ad.exact = 1, ad.faces = 1;
            } else if (osk_quest_rider_seat(qs, d[i].ref, ad.goal, &ad.heading)) {
                /* T-QUEST2: a cart rider sits in its seat (before: it walked after the moving cart on the ground,
                 * re-planned every 128 units and snapped when it fell behind) */
                ad.kind = 2;
                ad.radius = 0.f;
                /* T-INTROVIS: the cart idle the script played (IdleCartPrisonerAIdle ...) seats it from the cart origin */
                ad.idle_clip = osk_quest_actor_idle_clip(qs, d[i].ref);
                if (ad.idle_clip && !osk_quest_rider_vehicle(qs, d[i].ref, ad.anchor, ad.anchor_rot, NULL)) ad.idle_clip = 0;
                if (ad.idle_clip) {
                    ad.idle_next = cart_exit_for(ad.idle_clip);
                    if (osk_actors_cart_exit(ad.idle_clip)) {
                        f32 el = osk_quest_actor_idle_elapsed(qs, d[i].ref);
                        if (el >= 0.f) ad.t = el;
                    }
                }
            } else if (osk_quest_tethered_horse(qs, d[i].ref, ad.goal, &ad.heading, ad.anchor, ad.anchor_rot, &goes_round)) {
                /* Tethered cart horse: exact logical XY + heading, plus cart transform for harness straps. */
                ad.kind = 3;
                ad.still = !goes_round;
            } else if (d[i].exact && !d[i].rides && !d[i].fly) { /* to the mark (never override flying dragon spline!) */
                memcpy(ad.goal, d[i].goal, sizeof ad.goal);
                ad.exact = 1;
                ad.faces = d[i].faces != 0;
                ad.heading = d[i].heading;
            } else if (!d[i].walking && osk_quest_ref_moved(qs, d[i].ref, lp, lr, &lw, &lc) && (lc ? lc == here_cell : (!here_cell && lw == here_world))) {
                memcpy(ad.goal, lp, sizeof ad.goal);
                ad.radius = 48.f;
            } else {
                memcpy(ad.goal, d[i].goal, sizeof ad.goal);
                ad.radius = d[i].radius;
            }
        }
        ad.act = (u8)d[i].act;
        ad.act_n = (u8)d[i].act_n;
        ad.act_fire = (u8)(d[i].act != OSK_QAI_ACT_SHOUT || !d[i].act_form || app_magic_shout_is_fire(d[i].act_form));
        ad.act_aim = (u8)(d[i].act == OSK_QAI_ACT_SHOUT && d[i].act_at != 0);
        memcpy(ad.act_at, d[i].act_pos, sizeof ad.act_at);
        ad.fly = (u8)d[i].fly;
        ad.fly_t = d[i].fly_t;
        ad.fights = (u8)(d[i].fights != 0);
        ad.stays_down = (u8)(d[i].stays_down != 0);
        if (d[i].perch && ad.kind == 1) {
            ad.perch = (u8)d[i].perch;
            memcpy(ad.anchor, d[i].perch_pos, sizeof ad.anchor);
            ad.heading = d[i].heading;
        }
        osk_actors_set_directive(d[i].ref, &ad);
        now[nnow++] = d[i].ref;
    }
    /* T-GLITCH3: riders without a package (MQ101 Lokir: SetVehicle + PlayIdle, no AI package) sit in their seat too;
     * before, only package-directed actors were seated and spawned, so the player's cart carried three prisoners */
    u32 riders[16], nr = osk_quest_riders(qs, riders, 16);
    for (u32 r = 0; r < nr && nnow < QG_DIRECTED; r++) {
        int dup = 0;
        for (u32 k = 0; k < nnow && !dup; k++) dup = now[k] == riders[r];
        if (dup) continue;
        f32 lp[3], lr[3];
        u32 lw = 0, lc = 0;
        if (!osk_quest_ref_moved(qs, riders[r], lp, lr, &lw, &lc) || (lc ? lc != here_cell : (here_cell || lw != here_world)))
            continue;
        OskActorState as;
        if (!osk_actors_get_loaded(riders[r], &as)) continue;
        OskActorDirective ad;
        memset(&ad, 0, sizeof ad);
        if (!osk_quest_rider_seat(qs, riders[r], ad.goal, &ad.heading)) continue;
        ad.kind = 2;
        ad.unarmed = 1;
        ad.idle_clip = osk_quest_actor_idle_clip(qs, riders[r]);
        if (ad.idle_clip && !osk_quest_rider_vehicle(qs, riders[r], ad.anchor, ad.anchor_rot, NULL)) ad.idle_clip = 0;
        if (ad.idle_clip) {
            ad.idle_next = cart_exit_for(ad.idle_clip);
            if (osk_actors_cart_exit(ad.idle_clip)) {
                f32 el = osk_quest_actor_idle_elapsed(qs, riders[r]);
                if (el >= 0.f) ad.t = el;
            }
        }
        osk_actors_set_directive(riders[r], &ad);
        now[nnow++] = riders[r];
    }
    /* Keep tethered cart horses pinned to their exact harnessed spot even after their Patrol5 package finishes
     * (so they never drift or wander into/past the frozen cart shafts during Helgen execution). */
    u32 horses[8], nh = osk_quest_tethered_horses(qs, horses, 8);
    for (u32 h = 0; h < nh && nnow < QG_DIRECTED; h++) {
        int dup = 0;
        for (u32 k = 0; k < nnow && !dup; k++) dup = now[k] == horses[h];
        if (dup) continue;
        OskActorState as;
        if (!osk_actors_get_loaded(horses[h], &as)) continue;
        OskActorDirective ad;
        memset(&ad, 0, sizeof ad);
        int hmov = 0;
        if (!osk_quest_tethered_horse(qs, horses[h], ad.goal, &ad.heading, ad.anchor, ad.anchor_rot, &hmov)) continue;
        ad.kind = 3;
        ad.still = !hmov;
        osk_actors_set_directive(horses[h], &ad);
        now[nnow++] = horses[h];
    }
    /* Keep the player's ridden mount actor synced to OskMountState while riding. */
    if (s_mount.active && s_mount.horse_ref && nnow < QG_DIRECTED) {
        int dup = 0;
        for (u32 k = 0; k < nnow && !dup; k++) dup = now[k] == s_mount.horse_ref;
        if (!dup) {
            OskActorDirective ad;
            memset(&ad, 0, sizeof ad);
            ad.kind = 3;
            memcpy(ad.goal, s_mount.pos, 12);
            ad.heading = s_mount.heading;
            ad.still = (u8)(s_mount.gait == OSK_HORSE_GAIT_IDLE);
            osk_actors_set_directive(s_mount.horse_ref, &ad);
            now[nnow++] = s_mount.horse_ref;
        }
    }
    seated_frame(qs, dt, now, &nnow);
    if ((A.frame_index % 30u) == 0 || s_summon.dirty) { /* quest-moved actors & player summon here may spawn */
        s_summon.dirty = 0;
        u32 vis[64], nv = 0;
        for (u32 i = 0; i < SUMMON_MAX; i++) {
            const AppSummon *m = &s_summon.e[i];
            if (!m->ref || m->gone || (m->cell ? m->cell != here_cell : (here_cell || m->world != here_world))) continue;
            app_add_dynamic(m->ref, m->npc);
            vis[nv++] = m->ref;
        }
        u32 made[32], nm = osk_quest_dynamic_actors_near(qs, A.player.pos, here_world, here_cell, 8000.f, made, OSK_ARRAY_COUNT(made));
        for (u32 i = 0; i < nm; i++) app_add_dynamic(made[i], osk_quest_dynamic_base(qs, made[i]));
        for (u32 i = 0; i < nm + n + nr && nv < 64; i++) {
            u32 ref = i < nm ? made[i] : i < nm + n ? d[i - nm].ref : riders[i - nm - n];
            f32 p[3], rot[3];
            u32 w = 0, c = 0;
            if (ref == 0x14u || !osk_quest_ref_moved(qs, ref, p, rot, &w, &c)) continue;
            if (c ? c != here_cell : (here_cell || w != here_world)) continue;
            int dup = 0;
            for (u32 k = 0; k < nv && !dup; k++) dup = vis[k] == ref;
            if (!dup) vis[nv++] = ref;
        }
        { /* and those a script put here without a package (Arngeir in High Hrothgar's courtyard after MQ206) */
            u32 mv[32];
            const u32 nmv = osk_quest_moved_actors_in(qs, here_world, here_cell, A.player.pos, 8000.f, mv, OSK_ARRAY_COUNT(mv));
            for (u32 i = 0; i < nmv && nv < 64; i++) {
                int dup = 0;
                for (u32 k = 0; k < nv && !dup; k++) dup = vis[k] == mv[i];
                if (!dup) vis[nv++] = mv[i];
            }
        }
        osk_actors_set_visitors(vis, nv);
    }
    for (u32 i = 0; i < QG.ndirected; i++) { /* no package any more: back to the schedule */
        int still = 0;
        for (u32 k = 0; k < nnow && !still; k++) still = now[k] == QG.directed[i];
        if (!still) osk_actors_set_directive(QG.directed[i], NULL);
    }
    memcpy(QG.directed, now, nnow * sizeof(u32));
    QG.ndirected = nnow;
}
static u8 s_save_hurry; /* a save waits for the quests still starting (osk_app_save_settled) */
static int s_quest_pristine; /* 1 after fresh quest_step(-1) until first play/start -> avoids 441 ms first-New-Game freeze */
static void items_quest_hook(OskQuestSys *qs);
void osk_app_new_game(int intro) {
    world_sys_ensure();
    osk_blessings_init(&s_bless);
    osk_crime_reset(&s_crime);
    s_law_mirror.valid = 0, memset(&s_arrest, 0, sizeof s_arrest);
    osk_mount_init(&s_mount);
    osk_sit_init(&s_sit);
    osk_grab_init(&s_grab);
    summon_reset();
    s_world_sys_inited = 1;
    for (u32 i = 0; i < QG.ndirected; i++) osk_actors_set_directive(QG.directed[i], NULL);
    memset(&QG, 0, sizeof QG);
    s_seated_n = 0;
    qg_presentation_reset();
    if (!osk_quest_app_sys() || !s_quest_pristine) {
        if (osk_quest_app_sys()) {
            osk_dialogue_shutdown();
            osk_quest_shutdown();
        }
        quest_step(-1.f, NULL); /* fresh quest state: start-game quests queued again */
    }
    s_quest_pristine = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        const OskCgLook *lk = osk_app_player_look();
        osk_quest_set_player_race(qs, lk ? lk->race : 0x00013746u, lk ? lk->female : 0);
    }
    items_quest_hook(qs); /* (items_init ran at startup) */
    app_skills_quest_hook(qs); /* T-SKILLS: actor value hooks on the new quest system */
    app_skills_new_game();     /* T-SKILLS: skills 15 + race boosts, level 1, clears owned perks */
    if (CB.ok) {               /* Reset level-up Health/Magicka/Stamina gains so prior playthrough never leaks into New Game */
        for (int k = 0; k < 3; k++) CB.pc.av.base[k] = CB.pc.av.cur[k] = 100.f, CB.pc.av.delay[k] = 0.f;
        osk_pcombat_revive(&CB.pc);
        cb_apply_skills();
    }
    {
        const OskCgLook *lk = osk_app_player_look();
        app_magic_new_game(lk && lk->race ? lk->race : 0x00013746u);
    }
    if (intro && qs) {
        s_ng_load = 1; /* MQ101's stage-0 MoveTo is the new game's load */
        osk_quest_start(qs, 0x0003372Bu); /* MQ101 "Unbound": stage 0 fragments move the player onto the cart */
        OSK_LOGI("app: new game: MQ101 started (stage %d)", osk_quest_get_stage(qs, 0x0003372Bu));
    } else {
        OSK_LOGI("app: new game: %s", qs ? "Riverwood debug start (no intro)" : "quests unavailable");
    }
}
static int is_mountable_horse(u32 ref, u32 npc_id);
/* The race's "allow PC dialogue" flag, or what a script said since (Actor.AllowPCDialogue): nobody talks to a troll, a cow
 * or a draugr, and there is no "Talk" over them. */
static int may_talk(u32 ref, u32 npc_id) {
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 st = qs ? osk_quest_actor_state(qs, ref) : 0;
    OskRecNpc n;
    OskRecRace r;
    if (st & OSK_QAS_PC_DIALOGUE_OFF) return 0;
    if ((st & OSK_QAS_PC_DIALOGUE_ON) || !CB.npc.ok || !osk_rec_lookup_row(&CB.npc, npc_id, &n, sizeof n) ||
        !osk_rec_lookup_row(&CB.race, n.race, &r, sizeof r)) return 1;
    return (r.flags & 0x00200000u) != 0;
}
/* Whom the player could talk to: somebody near the middle of the view, not behind a wall or a shut door. */
static u32 talk_pick(const f32 eye[3], const f32 fwd[3], OskActorPick *out) {
    OskActorPick pk;
    const u32 ref = osk_actors_pick(eye, fwd, 200.f, OSK_ACTOR_PICK_CONE, &pk);
    OskActorState as;
    if (out) *out = pk;
    if (!ref || !osk_actors_get(ref, &as)) return ref;
    if (as.dragon && (as.dragon != 255 || as.combat || ref == 0x00032db7u)) return 0; /* a dragon in a fight, Alduin at Helgen */
    if (!as.dead && !as.dragon && !may_talk(ref, as.npc_id) && !is_mountable_horse(ref, as.npc_id)) return 0;
    f32 d[3] = {as.pos[0] - eye[0], as.pos[1] - eye[1], as.pos[2] + (as.cap_height > 0.f ? 0.8f * as.cap_height : 100.f) - eye[2]};
    const f32 l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l < 60.f) return ref;
    for (int i = 0; i < 3; i++) d[i] /= l;
    OskRayHit hit;
    return osk_collision_raycast(A.col, eye, d, l - 30.f, &hit) ? 0 : ref;
}

/* Real line-of-sight check (FOV cone + static collision raycast) for Actor.HasLOS / RegisterForLOS. */
static int q3_has_los(void *user, u32 from_ref, u32 to_ref) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !A.col || !from_ref || !to_ref) return -1;
    if (osk_quest_ref_disabled(qs, to_ref)) return 0;
    const u32 cur_w = DR.interior ? 0 : DR.cur_world, cur_c = DR.interior ? DR.interior_cell : 0;
    f32 eye[3], fwd[3], tp[3];
    u32 tw = 0, tc = 0;
    if (from_ref == 0x14u) {
        memcpy(eye, A.camera.pos, sizeof eye);
        const f32 cp = cosf(A.camera.pitch);
        fwd[0] = sinf(A.camera.yaw) * cp;
        fwd[1] = cosf(A.camera.yaw) * cp;
        fwd[2] = sinf(A.camera.pitch);
    } else {
        OskActorState fa;
        if (!osk_actors_get_loaded(from_ref, &fa)) return -1;
        eye[0] = fa.pos[0];
        eye[1] = fa.pos[1];
        eye[2] = fa.pos[2] + (fa.cap_height > 0.f ? 0.85f * fa.cap_height : 104.f);
        fwd[0] = sinf(fa.heading);
        fwd[1] = cosf(fa.heading);
        fwd[2] = 0.f;
    }
    if (to_ref == 0x14u) {
        memcpy(tp, A.camera.pos, sizeof tp);
        tw = cur_w;
        tc = cur_c;
    } else {
        OskActorState ta;
        if (osk_actors_get_loaded(to_ref, &ta)) {
            tp[0] = ta.pos[0];
            tp[1] = ta.pos[1];
            tp[2] = ta.pos[2] + (ta.cap_height > 0.f ? 0.7f * ta.cap_height : 84.f);
            tw = cur_w;
            tc = cur_c;
        } else if (osk_quest_ref_position(qs, to_ref, tp, &tw, &tc)) {
            tp[2] += 64.f;
        } else return 0;
    }
    if (tw != cur_w || tc != cur_c) return 0;
    f32 d[3] = {tp[0] - eye[0], tp[1] - eye[1], tp[2] - eye[2]};
    const f32 dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist > 4096.f) return 0;
    if (dist < 48.f) return 1;
    d[0] /= dist; d[1] /= dist; d[2] /= dist;
    if (d[0] * fwd[0] + d[1] * fwd[1] + d[2] * fwd[2] < 0.15f) return 0; /* outside ~81 deg FOV half-cone */
    OskRayHit hit;
    if (!osk_collision_raycast(A.col, eye, d, dist - 28.f, &hit)) return 1;
    /* what the ray meets is the thing itself: seen (Jurgen Windcaller's tomb, 100 units thick: its own side hid it, so
     * MQ105 never heard OnGainLOS and "Retrieve the Horn" had no way on) */
    const OskWorldCell *c = hit.owner != OSK_COL_OWNER_NONE ? osk_world_cell(hit.owner >> 16) : NULL;
    return c && (hit.owner & 0xFFFFu) < c->ref_count && c->refs[hit.owner & 0xFFFFu].form_id == to_ref;
}
/* Issue #10: nearby loaded actors for non-alias ForceGreet enrollment (Whiterun gate guard & ~70 others). */
static u32 q3_near_actors(void *user, OskQuestNearActor *out, u32 cap) {
    (void)user;
    OskActorState as[64];
    const u32 na = osk_actors_list(as, 64);
    u32 n = 0;
    for (u32 i = 0; i < na && n < cap; i++) {
        if (!as[i].loaded || as[i].dead) continue;
        out[n].ref = as[i].ref_id;
        out[n].base = as[i].npc_id;
        memcpy(out[n].pos, as[i].pos, 12);
        n++;
    }
    return n;
}

/* Issue #9: non-persistent loaded activators (13 Standing Stones, Divines Shrines) for prompt + OnActivate on existing paks. */
#define WACTI_CELL_SLOTS 64u
#define WACTI_CELL_CAP 256u
typedef struct WactiCellCache {
    u32 cell_id, ref_count, alias_gen;
    const OskCellRef *refs;
    const OskQuestSys *qs;
    u16 nstatic, ntotal;
    u8 overflow;
    u16 idx[WACTI_CELL_CAP];
} WactiCellCache;
static WactiCellCache s_wacti_cache[WACTI_CELL_SLOTS];
static u32 s_wacti_rr;

static WactiCellCache *wacti_cell_get(const OskWorldCell *c, const OskQuestSys *qs, u32 agen) {
    WactiCellCache *e = NULL;
    for (u32 i = 0; i < WACTI_CELL_SLOTS; i++) {
        if (s_wacti_cache[i].refs == c->refs && s_wacti_cache[i].cell_id == c->id &&
            s_wacti_cache[i].ref_count == c->ref_count && s_wacti_cache[i].qs == qs) {
            e = &s_wacti_cache[i];
            break;
        }
    }
    if (!e) {
        for (u32 i = 0; i < WACTI_CELL_SLOTS; i++) {
            if (!s_wacti_cache[i].refs) { e = &s_wacti_cache[i]; break; }
        }
        if (!e) e = &s_wacti_cache[s_wacti_rr++ % WACTI_CELL_SLOTS];
        e->cell_id = c->id;
        e->ref_count = c->ref_count;
        e->refs = c->refs;
        e->qs = qs;
        e->nstatic = 0;
        e->ntotal = 0;
        e->overflow = (c->ref_count > 65535u) ? 1u : 0u;
        e->alias_gen = agen ^ 1u;
        if (!e->overflow) {
            for (u32 ri = 0; ri < c->ref_count; ri++) {
                const OskCellRef *rf = &c->refs[ri];
                if (rf->flags & (OSK_REFF_MARKER | OSK_REFF_DOOR | OSK_REFF_FLORA)) continue;
                if (!(rf->flags & OSK_REFF_ACTIVATOR) && !osk_quest_hears_hit_static(qs, rf->form_id, rf->base_form_id)) continue;
                if (e->nstatic >= WACTI_CELL_CAP) { e->overflow = 1u; break; }
                e->idx[e->nstatic++] = (u16)ri;
            }
        }
    }
    if (!e->overflow && e->alias_gen != agen) {
        u16 nt = e->nstatic;
        for (u32 ri = 0; ri < c->ref_count; ri++) {
            const OskCellRef *rf = &c->refs[ri];
            if (rf->flags & (OSK_REFF_MARKER | OSK_REFF_DOOR | OSK_REFF_FLORA | OSK_REFF_ACTIVATOR)) continue;
            if (!osk_quest_in_running_alias(qs, rf->form_id)) continue;
            int dup = 0;
            for (u32 k = 0; k < e->nstatic; k++) {
                if (e->idx[k] == (u16)ri) { dup = 1; break; }
            }
            if (dup) continue;
            if (nt >= WACTI_CELL_CAP) { e->overflow = 1u; break; }
            e->idx[nt++] = (u16)ri;
        }
        e->ntotal = nt;
        e->alias_gen = agen;
    }
    return e;
}

static u32 spl_activators(const f32 pos[3], f32 radius, OskQuestWorldActi *out, u32 n, u32 cap); /* app_script_placed.inc.h */
static u32 q3_world_acti(void *user, u32 world, u32 cell, const f32 pos[3], f32 radius, OskQuestWorldActi *out, u32 cap) {
    (void)user;
    (void)world;
    (void)cell;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    const f32 r2 = radius * radius;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 agen = osk_quest_alias_gen(qs);
    u32 n = 0;
    for (u32 ci = 0; ci < nc; ci++) {
        const OskWorldCell *c = cells[ci];
        if (!c->interior) {
            const f32 cx0 = (f32)c->grid_x * 4096.f - 256.f, cy0 = (f32)c->grid_y * 4096.f - 256.f;
            if (pos[0] + radius < cx0 || pos[0] - radius > cx0 + 4608.f ||
                pos[1] + radius < cy0 || pos[1] - radius > cy0 + 4608.f)
                continue;
        }
    const WactiCellCache *ce = wacti_cell_get(c, qs, agen);
    const u32 lim = ce->overflow ? c->ref_count : (u32)ce->ntotal;
    for (u32 it = 0; it < lim; it++) {
        const u32 ri = ce->overflow ? it : (u32)ce->idx[it];
        const OskCellRef *rf = &c->refs[ri];
        const f32 dx = rf->pos[0] - pos[0], dy = rf->pos[1] - pos[1], dz = rf->pos[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > r2) continue;
        if (ce->overflow) {
                if (rf->flags & (OSK_REFF_MARKER | OSK_REFF_DOOR | OSK_REFF_FLORA)) continue;
                /* what is no activator (a movable static, a static) only when a script or destruction data hangs on it */
                if (!(rf->flags & OSK_REFF_ACTIVATOR) && !osk_quest_hears_hit(qs, rf->form_id, rf->base_form_id)) continue;
            }
            if (!osk_world_ref_enabled(c->id, ri)) continue;
            u32 at = n;
            if (n == cap) { /* full: the furthest one goes, when this one is nearer */
                f32 far2 = d2;
                for (u32 k = 0; k < n; k++) {
                    const f32 x = out[k].pos[0] - pos[0], y = out[k].pos[1] - pos[1], z = out[k].pos[2] - pos[2];
                    if (x * x + y * y + z * z > far2) far2 = x * x + y * y + z * z, at = k;
                }
                if (at == n) continue;
            } else n++;
            out[at].ref = rf->form_id;
            out[at].base = rf->base_form_id;
            memcpy(out[at].pos, rf->pos, 12);
            memcpy(out[at].rot, rf->rot, 12);
            out[at].scale = rf->scale > 0.f ? rf->scale : 1.f;
            memcpy(out[at].sphere, rf->sphere, 16);
            if (rf->flags & OSK_REFF_SPHERE_ESTIMATED) out[at].sphere[3] = 0.f;
        }
    }
    return spl_activators(pos, radius, out, n, cap);
}

/* Friendly/owned horse check for riding activation (HorseRace 0x000131FD, non-tethered, non-hostile). */
static int is_mountable_horse(u32 ref, u32 npc_id) {
    if (!ref || ref == 0x14u) return 0;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) {
        if (osk_quest_tethered_horse(qs, ref, NULL, NULL, NULL, NULL, NULL)) return 0;
        if (osk_quest_actor_hostile(qs, ref)) return 0;
    }
    const void *npc_tab = osk_quest_app_table(OSK_FOURCC('N', 'P', 'C', '_'));
    const u32 tn = app_person_traits(ref);
    const OskRecNpc *n = npc_tab ? (const OskRecNpc *)osk_rec_find(npc_tab, tn ? tn : npc_id) : NULL;
    if (n && n->race == 0x000131FDu) return 1;
    for (u32 i = 0; i < 64; i++) {
        OskActorInfo ai;
        if (osk_actors_debug_info(i, &ai) && ai.ref_id == ref && ai.skeleton && strstr(ai.skeleton, "horse"))
            return 1;
    }
    return 0;
}

/* ---- Cross-module parity glue: magic aim/guide/flags, perk engine, quest callbacks ---- */
static int app_magic_aim_ref(u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if ((kinds & OSK_MREF_DOOR) && DR.target) {
        out->ref = DR.target_ref;
        out->kind = OSK_MREF_DOOR;
        out->lock_level = (s32)(DR.swing ? ref_lock(DR.target_ref) : door_lock(DR.target));
        out->dist = 128.f;
        memcpy(out->pos, A.player.pos, 12);
        return 1;
    }
    if ((kinds & OSK_MREF_CORPSE)) {
        f32 best = range;
        u32 bref = 0;
        f32 bpos[3] = {0, 0, 0};
        for (u32 i = 0; i < CB.cap_n; i++) {
            const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
            if (!c || !(c->flags & OSK_CBT_F_DEAD)) continue;
            const f32 dx = CB.caps[i].feet[0] - from[0], dy = CB.caps[i].feet[1] - from[1], dz = CB.caps[i].feet[2] - from[2];
            const f32 d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d < best && d > 1.f && (dx * dir[0] + dy * dir[1] + dz * dir[2]) > d * 0.85f) {
                best = d;
                bref = CB.cap_ref[i];
                memcpy(bpos, CB.caps[i].feet, 12);
            }
        }
        if (bref) {
            out->ref = bref;
            out->kind = OSK_MREF_CORPSE;
            out->dist = best;
            memcpy(out->pos, bpos, 12);
            return 1;
        }
    }
    return 0;
}
static u32 app_magic_guide_path(const f32 from[3], f32 (*out)[3], u32 cap) {
    if (!out || !cap) return 0;
    OskQuestSys *qs = osk_quest_app_sys();
    OskQuestTarget qm[4];
    const u32 nq = qs ? osk_quest_active_targets(qs, qm, 4) : 0;
    for (u32 i = 0; i < nq; i++) {
        if (!qm[i].in_player_space) continue;
        const u32 pts = osk_nav_find_path(from, qm[i].pos, out, cap);
        if (pts > 0) return pts;
    }
    return 0;
}
static u32 app_magic_actor_flags(u32 ref) {
    return osk_quest_app_sys() && osk_quest_commander(osk_quest_app_sys(), ref) ? OSK_MTGT_SUMMONED : 0u; /* the player's or not */
}
static int app_perk_cond_cb(void *user, const OskRecCond *c, u32 subject) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !c) return 1;
    const OskPlayerSkills *sk = app_skills();
    OskCondEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.skill = (sk && sk->using_skill) ? (s32)sk->using_skill - 1 : -1;
    OskCondCtx ctx = {0, subject ? subject : 0x14u, 0, NULL, 0, 0, 0, &entry};
    return osk_quest_cond_eval_list(qs, c, 1, &ctx);
}
static f32 app_perk_av_cb(void *user, u32 owner, int av) {
    (void)user;
    if (owner == 0 || owner == 0x14u) {
        if (av >= 6 && av < 24) return app_skill_value(av);
        if (av >= 24 && av <= 26 && CB.ok) return CB.pc.av.cur[av - 24];
        if (av == 32 && CB.ok) return 300.f + fmaxf(0.f, CB.pc.av.base[2] - 100.f) * 0.5f;
        if (av == 39 && CB.ok) return CB.pc.def.armor_rating;
        if (av == 41 && CB.ok) return CB.pc.def.fire_resist;
        if (av == 42 && CB.ok) return CB.pc.def.shock_resist;
        if (av == 43 && CB.ok) return CB.pc.def.frost_resist;
        if (av == 44 && CB.ok) return CB.pc.def.magic_resist;
    }
    return 0.f;
}
static f32 app_perk_rand_cb(void *user, f32 lo, f32 hi) {
    (void)user;
    return lo + (hi - lo) * ((f32)(app_prng_next() & 0xFFFFu) / 65535.f);
}
static void app_perk_add_spell_cb(void *user, u32 owner, u32 spell) {
    (void)user;
    if ((owner == 0 || owner == 0x14u) && spell) app_magic_learn(spell);
}
static void app_perk_rem_spell_cb(void *user, u32 owner, u32 spell) {
    (void)user;
    if ((owner == 0 || owner == 0x14u) && spell) app_magic_unlearn(spell);
}
static void app_perk_qstage_cb(void *user, u32 quest, u32 stage) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && quest) osk_quest_set_stage(qs, quest, stage);
}
static const OskPerkFns kAppPerkFns = {
    app_perk_cond_cb, app_perk_av_cb, app_perk_rand_cb,
    app_perk_add_spell_cb, app_perk_rem_spell_cb, app_perk_qstage_cb, NULL
};
static void app_perk_engine_sync(void) {
    if (!s_perk_engine_ready) {
        osk_perks_init(&s_player_perks, 0x14u, osk_perk_table(), &kAppPerkFns,
                       s_player_perk_act, OSK_ARRAY_COUNT(s_player_perk_act),
                       s_player_perk_ids, OSK_ARRAY_COUNT(s_player_perk_ids));
        app_magic_set_perks(&s_player_perks);
        osk_inv_set_perks(&s_player_perks);
        s_perk_engine_ready = 1;
    }
    OskPlayerSkills *sk = app_skills();
    if (!sk) return;
    osk_skills_set_perks(sk, &s_player_perks);
    for (u32 i = 0; i < sk->perk_count; i++) {
        if (!osk_perks_has(&s_player_perks, sk->perks[i]))
            osk_perks_add(&s_player_perks, sk->perks[i], 1);
    }
}
/* ---- what scripts ask for (OSK_QDO_*), by system ---- */
/* Actors a script moves or holds, on top of their packages (the directives are given anew every frame). */
enum { SMOVE_NONE = 0, SMOVE_PATH, SMOVE_HOLD, SMOVE_OFFSET };
typedef struct ScriptMove {
    u8 kind, speed;       /* speed: OskActorDirective.speed */
    u32 ref, target, stack;
    f32 at[3];            /* HOLD: the place; OFFSET: from the target, in its own axes */
    f32 best, t;          /* PATH: the nearest it came, and how long ago */
} ScriptMove;
static ScriptMove s_moves[24];
static u32 s_sun_imad;                       /* Game.SetSunGazeImageSpaceModifier */
static int s_sun_on;                         /* it is in effect */
static struct { u32 snct; f32 vol; u8 mute; } s_snct[16]; /* SoundCategory volumes of scripts */

static int space_is_here(u32 world, u32 cell) {
    return DR.interior ? cell == DR.interior_cell : !cell && (!world || world == DR.cur_world);
}
/* Where a reference is: its body, else where the quests have it. 1 when known. */
static int script_ref_place(u32 ref, f32 pos[3], u32 *world, u32 *cell) {
    if (ref == 0x14u) {
        memcpy(pos, A.player.pos, 12);
        *world = DR.interior ? 0 : DR.cur_world;
        *cell = DR.interior ? DR.interior_cell : 0;
        return 1;
    }
    if (q3_ref_position(NULL, ref, pos, world, cell)) return 1;
    return osk_quest_app_sys() && osk_quest_ref_position(osk_quest_app_sys(), ref, pos, world, cell);
}
static ScriptMove *script_move_of(u32 ref, int add) {
    ScriptMove *slot = NULL;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_moves); i++) {
        if (s_moves[i].kind && s_moves[i].ref == ref) return &s_moves[i];
        if (!s_moves[i].kind && !slot) slot = &s_moves[i];
    }
    return add ? slot : NULL;
}
static void script_move_end(ScriptMove *m, int arrived) {
    const ScriptMove was = *m;
    m->kind = SMOVE_NONE;
    osk_actors_set_directive(was.ref, NULL); /* (its package's comes again next frame) */
    if (was.kind == SMOVE_PATH && osk_quest_app_sys()) osk_quest_path_done(osk_quest_app_sys(), was.stack, arrived);
}
static ScriptMove *script_move_begin(u32 ref, int kind) {
    ScriptMove *m = script_move_of(ref, 1);
    if (!m) return NULL;
    if (m->kind) script_move_end(m, 0);
    memset(m, 0, sizeof *m);
    m->kind = (u8)kind;
    m->ref = ref;
    return m;
}
static int qcb_path_to(void *user, u32 actor, u32 target, f32 walk_run, u32 stack) {
    (void)user;
    OskActorState as;
    f32 to[3];
    u32 world = 0, cell = 0;
    if (actor == 0x14u || !osk_actors_get_loaded(actor, &as) || as.dead) return 0;
    if (!script_ref_place(target, to, &world, &cell) || !space_is_here(world, cell)) return 0;
    ScriptMove *m = script_move_begin(actor, SMOVE_PATH);
    if (!m) return 0;
    m->target = target;
    m->stack = stack;
    m->speed = walk_run <= 0.5f ? 0 : walk_run < 0.85f ? 1 : 2;
    m->best = 1e9f;
    return 1;
}
/* 1 = it goes on */
static int script_move_frame(ScriptMove *m, f32 dt) {
    OskActorState as;
    OskActorDirective d;
    if (!osk_actors_get_loaded(m->ref, &as) || as.dead) {
        if (m->kind != SMOVE_PATH && !osk_actors_is_dead(m->ref)) return 1; /* back when it is */
        script_move_end(m, 0);
        return 0;
    }
    memset(&d, 0, sizeof d);
    d.kind = 1;
    if (m->kind == SMOVE_HOLD) {
        memcpy(d.goal, m->at, 12);
        d.radius = 64.f;
        d.still = 1;
        osk_actors_set_directive(m->ref, &d);
        return 1;
    }
    f32 to[3];
    u32 world = 0, cell = 0;
    if (!script_ref_place(m->target, to, &world, &cell) || !space_is_here(world, cell)) {
        if (m->kind == SMOVE_OFFSET) return 1;
        script_move_end(m, 0);
        return 0;
    }
    if (m->kind == SMOVE_OFFSET) {
        f32 h = A.player.heading, p[3];
        if (m->target != 0x14u && !osk_actors_position(m->target, p, &h)) h = 0.f;
        const f32 s = sinf(h), c = cosf(h);
        to[0] += c * m->at[0] + s * m->at[1];
        to[1] += -s * m->at[0] + c * m->at[1];
        to[2] += m->at[2];
    }
    const f32 dx = to[0] - as.pos[0], dy = to[1] - as.pos[1], dist = sqrtf(dx * dx + dy * dy);
    if (m->kind == SMOVE_PATH) {
        OskActorState ts;
        const int body = m->target == 0x14u || osk_actors_get_loaded(m->target, &ts);
        if (dist < (body ? 110.f : 56.f) && fabsf(to[2] - as.pos[2]) < 160.f) { script_move_end(m, 1); return 0; }
        if (dist < m->best - 8.f) m->best = dist, m->t = 0.f;
        else if (!as.combat && (m->t += dt) > 12.f) { script_move_end(m, 0); return 0; } /* there is no way there */
    }
    memcpy(d.goal, to, 12);
    d.radius = 48.f;
    d.exact = m->kind == SMOVE_PATH;
    d.still = 1;
    d.speed = m->kind == SMOVE_PATH ? m->speed : dist > 300.f ? 2 : dist > 120.f ? 1 : 0;
    osk_actors_set_directive(m->ref, &d);
    return 1;
}
static int sun_gazing(void) { /* the player looks into the sun, and sees it */
    if (DR.interior || !A.env_ok || A.env_state.sun_dir[2] <= 0.f) return 0;
    f32 fwd[3];
    OskRayHit hit;
    osk_camera_basis(&A.camera, fwd, NULL, NULL);
    const f32 *s = A.env_state.sun_dir;
    if (fwd[0] * s[0] + fwd[1] * s[1] + fwd[2] * s[2] < 0.985f) return 0;
    return !A.col || !osk_collision_raycast(A.col, A.camera.pos, s, 8192.f, &hit);
}
static void script_moves_frame(f32 dt) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_moves); i++)
        if (s_moves[i].kind) script_move_frame(&s_moves[i], dt);
    if (s_sun_imad && (A.frame_index % 10u) == 0) {
        const int on = sun_gazing();
        if (on != s_sun_on) osk_imod_op(on ? OSK_IMOD_APPLY : OSK_IMOD_REMOVE, s_sun_imad, 0, 1.f);
        s_sun_on = on;
    }
}
/* ---- animations of props (levers, pillars, gates, chains, traps): what ObjectReference.PlayAnimation / PlayAnimationAndWait /
 * PlayGamebryoAnimation start on a placed thing. The app keeps what plays, for how long, and tells the scripts when it is
 * over (osk_quest_prop_anim_end: real OnAnimationEvents, the waiting script goes on). What is seen to move is the
 * renderer's: OskAppPropAnimFns, which are engine/world's unless somebody installs others (app_props.inc.h). Doors that
 * people open, and what doors.osk has for a save that says no more than "open", move by swing_frame. */
#define PROP_ANIMS 32
#define PROP_ANIM_EVENTS 4
#define PROP_ANIM_S 1.f /* [ASSUMED] nobody knows how long it takes */
typedef struct PropAnim {
    u32 ref, base;      /* ref 0 = free */
    char anim[48];
    f32 t, seconds;
    u8 hooked, done, nev;
    struct { char name[48]; u8 due; } ev[PROP_ANIM_EVENTS]; /* due: of an animation another one cut short */
} PropAnim;
static PropAnim s_prop[PROP_ANIMS];
static OskAppPropAnimFns s_prop_fns;
#include "app/app_props.inc.h"
static const OskAppPropAnimFns kAppWorldPropFns = {NULL, app_prop_world_play, NULL, NULL};
const struct OskPerkOwner *osk_app_player_perks(void) {
    return s_perk_engine_ready ? &s_player_perks : NULL;
}
void osk_app_set_prop_anim_fns(const OskAppPropAnimFns *fns) {
    if (fns) s_prop_fns = *fns;
    else memset(&s_prop_fns, 0, sizeof s_prop_fns);
}
static PropAnim *prop_find(u32 ref) {
    for (u32 i = 0; ref && i < PROP_ANIMS; i++) if (s_prop[i].ref == ref) return &s_prop[i];
    return NULL;
}
static void prop_stop(PropAnim *p, int finished) {
    if (p->hooked && s_prop_fns.stop) s_prop_fns.stop(s_prop_fns.user, p->ref, finished);
    p->hooked = 0;
}
static void prop_event(PropAnim *p, const char *ev, u32 n) {
    char name[48];
    snprintf(name, sizeof name, "%.*s", (int)(n < sizeof name ? n : sizeof name - 1), ev);
    for (u32 i = 0; i < p->nev; i++)
        if (!strcasecmp(p->ev[i].name, name)) { p->ev[i].due = 0; return; }
    if (p->nev == PROP_ANIM_EVENTS) memmove(p->ev, p->ev + 1, sizeof p->ev[0] * --p->nev);
    snprintf(p->ev[p->nev].name, sizeof p->ev[0].name, "%s", name);
    p->ev[p->nev++].due = 0;
}
/* OSK_QDO_ANIM / _WAIT. s: "animation" or "animation\nevent". Returns milliseconds, 0 = nothing plays. */
static int prop_anim_play(u32 ref, f32 known, const char *s) {
    if (!ref || ref == 0x14u || !s || osk_actors_position(ref, (f32[3]){0}, NULL)) return 0;
    const char *nl = strchr(s, '\n');
    const u32 an = nl ? (u32)(nl - s) : (u32)strlen(s);
    PropAnim *p = prop_find(ref);
    if (!an) { /* WaitForAnimationEvent: on what plays already */
        if (!p || p->done || !nl) return 0;
        prop_event(p, nl + 1, (u32)strlen(nl + 1));
        return (int)(fmaxf(0.f, p->seconds - p->t) * 1000.f) + 1;
    }
    u32 base = 0, cell = 0, idx = 0;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    for (u32 ci = 0; ci < nc && !cell; ci++)
        for (u32 i = 0; i < cells[ci]->ref_count; i++)
            if (cells[ci]->refs[i].form_id == ref) { cell = cells[ci]->id, idx = i, base = cells[ci]->refs[i].base_form_id; break; }
    if (p) { /* what it did before is cut short: who waits for that goes on */
        prop_stop(p, 0);
        for (u32 i = 0; i < p->nev; i++) p->ev[i].due = 1;
    } else {
        f32 left = 1e9f;
        for (u32 i = 0; i < PROP_ANIMS && left >= 0.f; i++) {
            const f32 l = s_prop[i].ref ? s_prop[i].seconds - s_prop[i].t : -1.f;
            if (l < left) left = l, p = &s_prop[i];
        }
        if (p->ref) { /* full: the one that is all but over ends now */
            const PropAnim old = *p;
            prop_stop(p, 1);
            p->ref = 0;
            for (u32 i = 0; i < old.nev; i++) osk_quest_anim_event(osk_quest_app_sys(), old.ref, old.ev[i].name);
        }
        memset(p, 0, sizeof *p);
    }
    p->ref = ref;
    p->base = base;
    p->t = 0.f;
    p->done = 0;
    snprintf(p->anim, sizeof p->anim, "%.*s", (int)(an < sizeof p->anim ? an : sizeof p->anim - 1), s);
    OskRecDoorAnim da;
    f32 sec = 0.f;
    if (cell && s_prop_fns.play && (s_prop_fns.play == app_prop_world_play || !(base && ui_row("DRAN", base, &da, sizeof da))))
        sec = s_prop_fns.play(s_prop_fns.user, ref, base, cell, idx, p->anim), p->hooked = sec > 0.f;
    p->seconds = sec > 0.f ? sec : known > 0.f ? known : PROP_ANIM_S;
    if (nl && nl[1]) prop_event(p, nl + 1, (u32)strlen(nl + 1));
    return (int)(p->seconds * 1000.f) + 1;
}
/* ---- what the scripts' conditions ask about people as they are now (GetStaggered, IsAttacking.., IsBumped..) */
#define BUMP_AGAIN_S 1.f
static struct { u32 ref, motion; } s_motion[64];
static struct { u32 ref; f32 t; } s_bumped[8];
static void motion_tell(OskQuestSys *qs, u32 ref, u32 motion) {
    u32 at = OSK_ARRAY_COUNT(s_motion);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_motion); i++) {
        if (s_motion[i].ref == ref) { at = i; break; }
        if (!s_motion[i].ref && at == OSK_ARRAY_COUNT(s_motion)) at = i;
    }
    if (at == OSK_ARRAY_COUNT(s_motion) || (s_motion[at].ref == ref ? s_motion[at].motion == motion : !motion)) return;
    s_motion[at].ref = motion ? ref : 0;
    s_motion[at].motion = motion;
    osk_quest_actor_motion(qs, ref, motion);
}
static void people_frame(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !CB.ok || dt <= 0.f || DR.phase != OSK_APP_TRANSITION_NONE) return;
    u32 m = 0;
    switch (CB.pc.action) {
    case OSK_BODY_ACT_ATTACK_R: case OSK_BODY_ACT_ATTACK_L: case OSK_BODY_ACT_BOW_DRAW: case OSK_BODY_ACT_BOW_HOLD: case OSK_BODY_ACT_BOW_LOOSE: m = OSK_QMOT_ATTACK; break;
    case OSK_BODY_ACT_POWER: m = OSK_QMOT_ATTACK | OSK_QMOT_POWER_ATTACK; break;
    case OSK_BODY_ACT_STAGGER: m = OSK_QMOT_STAGGERED; break;
    case OSK_BODY_ACT_BLOCK_HIT: m = OSK_QMOT_RECOILING; break;
    default: break;
    }
    const int casts = app_magic_casting();
    motion_tell(qs, 0x14u, m | (casts ? OSK_QMOT_CASTING : 0u) | (casts > 1 ? OSK_QMOT_DUAL_CASTING : 0u));
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_motion); i++) /* gone with their cell */
        if (s_motion[i].ref && s_motion[i].ref != 0x14u && cb_cap(s_motion[i].ref) < 0) motion_tell(qs, s_motion[i].ref, 0);
    const f32 pv = sqrtf(A.player.vel[0] * A.player.vel[0] + A.player.vel[1] * A.player.vel[1]);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_bumped); i++) if (s_bumped[i].t > 0.f) s_bumped[i].t -= dt;
    for (u32 i = 0; i < CB.cap_n; i++) {
        const u32 ref = CB.cap_ref[i];
        const OskCombatant *c = osk_combatant_get(ref);
        OskActorCombatInfo ci;
        const int dead = c && (c->flags & OSK_CBT_F_DEAD);
        m = 0;
        if (!dead && osk_actors_combat_info(ref, &ci)) {
            if (ci.tactic == OSK_TACTIC_POWER_ATTACK) m |= OSK_QMOT_ATTACK | OSK_QMOT_POWER_ATTACK;
            if (ci.tactic == OSK_TACTIC_BASH) m |= OSK_QMOT_ATTACK;
            if (ci.tactic == OSK_TACTIC_CAST || ci.tactic == OSK_TACTIC_HEAL) m |= OSK_QMOT_CASTING;
        }
        if (!dead && osk_combatant_staggered(c)) m |= OSK_QMOT_STAGGERED;
        motion_tell(qs, ref, m);
        const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy);
        if (dead || pv < 40.f || d > CB.caps[i].radius + 26.f || fabsf(CB.caps[i].feet[2] - A.player.pos[2]) > 100.f) continue;
        if (A.player.vel[0] * dx + A.player.vel[1] * dy <= 0.3f * pv * d) continue; /* not into them */
        u32 k = 0, old = 0;
        while (k < OSK_ARRAY_COUNT(s_bumped) && !(s_bumped[k].ref == ref && s_bumped[k].t > 0.f)) {
            if (s_bumped[k].t < s_bumped[old].t) old = k;
            k++;
        }
        if (k < OSK_ARRAY_COUNT(s_bumped)) { s_bumped[k].t = BUMP_AGAIN_S; continue; } /* still leaning on them */
        s_bumped[old].ref = ref, s_bumped[old].t = BUMP_AGAIN_S;
        OskActorState as;
        const f32 facing = osk_actors_get_loaded(ref, &as) ? as.heading : 0.f;
        osk_quest_actor_bumped(qs, ref, 0x14u, pv < 250.f, remainderf(atan2f(-dx, -dy) - facing, 6.28318531f) * 57.29578f);
    }
}
static void prop_anims_frame(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    for (u32 i = 0; qs && dt > 0.f && i < PROP_ANIMS; i++) {
        PropAnim *p = &s_prop[i];
        if (!p->ref) continue;
        const u32 ref = p->ref;
        for (u32 k = 0; k < p->nev;) {
            if (!p->ev[k].due) { k++; continue; }
            char name[48];
            memcpy(name, p->ev[k].name, sizeof name);
            memmove(&p->ev[k], &p->ev[k + 1], sizeof p->ev[0] * (size_t)(p->nev - k - 1u));
            p->nev--;
            osk_quest_anim_event(qs, ref, name);
        }
        p->t = fminf(p->t + dt, p->seconds);
        if (p->hooked && s_prop_fns.advance) s_prop_fns.advance(s_prop_fns.user, ref, p->t, p->seconds);
        if (p->t < p->seconds) continue;
        const PropAnim was = *p; /* (a script may start the next one from the event) */
        prop_stop(p, 1);
        memset(p, 0, sizeof *p);
        if (!was.nev) osk_quest_prop_anim_end(qs, ref, NULL);
        for (u32 k = 0; k < was.nev; k++) osk_quest_prop_anim_end(qs, ref, was.ev[k].name);
    }
}
u32 osk_app_prop_anim_event(u32 ref, const char *event) {
    PropAnim *p = prop_find(ref);
    for (u32 i = 0; p && event && i < p->nev; i++)
        if (!strcasecmp(p->ev[i].name, event)) {
            memmove(&p->ev[i], &p->ev[i + 1], sizeof p->ev[0] * (size_t)(p->nev - i - 1u));
            p->nev--;
            break;
        }
    return event && osk_quest_app_sys() ? osk_quest_anim_event(osk_quest_app_sys(), ref, event) : 0;
}
int osk_app_prop_anim(u32 ref, OskAppPropAnim *out) {
    const PropAnim *p = prop_find(ref);
    if (!p) return 0;
    if (out) out->anim = p->anim, out->t = p->t, out->seconds = p->seconds, out->hooked = p->hooked;
    return 1;
}
/* ---- traps: what a moving part touches (the renderer says so), until it does not any more */
static struct { u32 trap, base, actor, on; } s_touch[16]; /* on: 2 = touched since the last frame */
void osk_app_prop_touches(u32 ref, u32 base, u32 actor, const f32 vel[3], const f32 pos[3]) {
    u32 at = OSK_ARRAY_COUNT(s_touch);
    if (!ref || !actor || app_paused()) return;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_touch); i++) {
        if (s_touch[i].on && s_touch[i].trap == ref && s_touch[i].actor == actor) {
            if (s_touch[i].on < 2) osk_quest_trap_hit(osk_quest_app_sys(), ref, base, actor, OSK_QTRAP_STAY, vel, pos, 0);
            s_touch[i].on = 2;
            return;
        }
        if (!s_touch[i].on) at = i;
    }
    if (at == OSK_ARRAY_COUNT(s_touch) || !osk_quest_trap_hit(osk_quest_app_sys(), ref, base, actor, OSK_QTRAP_START, vel, pos, 0)) return;
    s_touch[at].trap = ref, s_touch[at].base = base, s_touch[at].actor = actor, s_touch[at].on = 2;
}
static void touches_frame(f32 dt) {
    for (u32 i = 0; dt > 0.f && i < OSK_ARRAY_COUNT(s_touch); i++)
        if (s_touch[i].on && !--s_touch[i].on) osk_quest_trap_hit(osk_quest_app_sys(), s_touch[i].trap, s_touch[i].base, s_touch[i].actor, OSK_QTRAP_STOP, NULL, NULL, 0);
}

/* ---- hazards that were placed in the world ('PLCD' PHZD: standing fires, most of them): they burn while the player is near */
#define HAZARDS_PLACED 512
#define HAZARD_NEAR 2048.f
#define HAZARD_LIVE 12 /* of the magic module's pool */
static struct { u32 ref, hazd, cell, world, parent; f32 pos[3]; u8 off, opposite; } s_hz[HAZARDS_PLACED];
static u32 s_hz_n;
static f32 s_hz_t;
static void hazards_read(void) { /* at the start: no file is read in a frame */
    OskRecLookup t;
    s_hz_n = 0;
    if (!osk_rec_lookup_open(&t, OSK_FOURCC('P', 'L', 'C', 'D'))) return;
    for (u32 i = 0; i < t.hdr.count && s_hz_n < HAZARDS_PLACED; i++) {
        OskRecPlcd r;
        if (t.hdr.row_size > sizeof r || !osk_rec_lookup_row_at(&t, i, &r, sizeof r) || r.type != OSK_FOURCC('P', 'H', 'Z', 'D') || !app_magic_hazard_known(r.base)) continue;
        s_hz[s_hz_n].ref = t.keys[i], s_hz[s_hz_n].hazd = r.base, s_hz[s_hz_n].cell = r.world ? 0 : r.cell, s_hz[s_hz_n].world = r.world;
        s_hz[s_hz_n].parent = r.enable_parent, s_hz[s_hz_n].off = (r.flags & OSK_PLCD_DISABLED) != 0, s_hz[s_hz_n].opposite = (r.flags & OSK_PLCD_EP_OPPOSITE) != 0;
        memcpy(s_hz[s_hz_n++].pos, r.pos, 12);
    }
    osk_rec_lookup_close(&t);
    if (s_hz_n) OSK_LOGI("app: %u hazards stand in the world", s_hz_n);
}
/* Those that scripts place (PlaceAtMe: the fire of a plate) and explosions leave: until the script takes it away again, or its
 * time is over. */
static struct { u32 ref, hazd, cell, world; f32 pos[3], left; } s_hz_made[16]; /* left: < 0 = no end */
static u32 s_hz_made_at;
static void hazard_made(u32 ref, u32 hazd, const f32 pos[3]) {
    const f32 life = app_magic_hazard_known(hazd) ? app_magic_hazard_life(hazd) : 0.f;
    if (!app_magic_hazard_known(hazd)) return;
    u32 at = s_hz_made_at;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_hz_made); i++) if (!s_hz_made[i].hazd) { at = i; break; }
    s_hz_made_at = (at + 1u) % OSK_ARRAY_COUNT(s_hz_made);
    s_hz_made[at].ref = ref, s_hz_made[at].hazd = hazd, s_hz_made[at].left = life > 0.f ? life : ref ? -1.f : 10.f;
    s_hz_made[at].world = DR.interior ? 0 : DR.cur_world, s_hz_made[at].cell = DR.interior ? DR.interior_cell : 0;
    memcpy(s_hz_made[at].pos, pos, 12);
    s_hz_t = 0.f;
}
static void hazards_made_stand(const OskQuestSys *qs, u32 world, u32 cell) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_hz_made); i++) {
        if (!s_hz_made[i].hazd) continue;
        if (s_hz_made[i].cell != cell || s_hz_made[i].world != world || (s_hz_made[i].ref && osk_quest_ref_disabled(qs, s_hz_made[i].ref))) { s_hz_made[i].hazd = 0; continue; }
        app_magic_hazard_stands(s_hz_made[i].hazd, s_hz_made[i].pos);
        if (s_hz_made[i].left >= 0.f && (s_hz_made[i].left -= 0.5f) <= 0.f) s_hz_made[i].hazd = 0;
    }
}
static void hazards_frame(f32 dt) {
    const OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || dt <= 0.f || DR.phase != OSK_APP_TRANSITION_NONE || (s_hz_t -= dt) > 0.f) return;
    s_hz_t = 0.5f;
    const u32 world = DR.interior ? 0 : DR.cur_world, cell = DR.interior ? DR.interior_cell : 0;
    u32 at[HAZARD_LIVE], n = 0;
    f32 far_[HAZARD_LIVE];
    hazards_made_stand(qs, world, cell);
    for (u32 i = 0; i < s_hz_n; i++) {
        if (s_hz[i].cell != cell || s_hz[i].world != world) continue;
        const f32 dx = s_hz[i].pos[0] - A.player.pos[0], dy = s_hz[i].pos[1] - A.player.pos[1], dz = s_hz[i].pos[2] - A.player.pos[2];
        const f32 d = dx * dx + dy * dy + dz * dz;
        if (d > HAZARD_NEAR * HAZARD_NEAR || (n == HAZARD_LIVE && d >= far_[n - 1u])) continue;
        const int off = s_hz[i].parent ? osk_quest_ref_disabled(qs, s_hz[i].parent) != s_hz[i].opposite : s_hz[i].off;
        if (off || osk_quest_ref_disabled(qs, s_hz[i].ref)) continue;
        u32 k = n < HAZARD_LIVE ? n++ : n - 1u; /* the nearest ones, in order */
        for (; k && far_[k - 1u] > d; k--) far_[k] = far_[k - 1u], at[k] = at[k - 1u];
        far_[k] = d, at[k] = i;
    }
    for (u32 k = 0; k < n; k++) app_magic_hazard_stands(s_hz[at[k]].hazd, s_hz[at[k]].pos);
}

static void prop_anims_reset(void) {
    memset(s_hz_made, 0, sizeof s_hz_made);
    for (u32 i = 0; i < PROP_ANIMS; i++) if (s_prop[i].ref) prop_stop(&s_prop[i], 0);
    memset(s_prop, 0, sizeof s_prop);
    memset(s_touch, 0, sizeof s_touch);
}

static void spl_reset(void);
static void script_state_reset(void) { /* a new game or a loaded one: nothing waits for an answer any more */
    prop_anims_reset();
    wprops_reset();
    spl_reset();
    memset(s_motion, 0, sizeof s_motion);
    memset(s_bumped, 0, sizeof s_bumped);
    memset(s_moves, 0, sizeof s_moves);
    memset(&s_gift, 0, sizeof s_gift);
    memset(&s_trespass, 0, sizeof s_trespass);
    memset(&s_cell_fog, 0, sizeof s_cell_fog);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_snct); i++)
        if (s_snct[i].snct) osk_audio_set_snct_duck(s_snct[i].snct, 1.f);
    memset(s_snct, 0, sizeof s_snct);
    s_sun_imad = 0;
    s_sun_on = s_no_report = s_no_fast_travel = 0;
    s_crime.jail_phase = OSK_JAIL_NONE;
}

static void script_gift_given(void *user, u32 target, u32 item, s32 count, s32 value) {
    (void)user;
    osk_inv_left(item, count, target);
    s_gift.value += value;
}
static int script_gift_menu(u32 ref, u32 filter, u32 bits, const f32 *f, u32 nf) {
    OskActorState as;
    OskQuestSys *qs = osk_quest_app_sys();
    u32 stack = 0;
    if (!(bits & 1u) || !f || !nf || !qs || s_gift.stack || osk_ui_active()) return 0; /* (only giving: there is no menu to take) */
    memcpy(&stack, f, sizeof stack);
    OskUiGift g;
    memset(&g, 0, sizeof g);
    g.target_ref = ref;
    g.target_base = osk_actors_get(ref, &as) ? as.npc_id : 0;
    g.filter_list = filter;
    g.name = osk_quest_ref_name(qs, ref);
    g.disposition = 50;
    g.on_gift = script_gift_given;
    g.stolen = (bits & 2u) != 0;
    if (!osk_ui_open_gift(&g)) return 0;
    s_gift.stack = stack;
    s_gift.value = 0;
    s_gift.points = (bits & 4u) != 0;
    osk_app_pause(1);
    return 1;
}
static void script_gift_frame(void) { /* closed: the script goes on with what was given */
    if (!s_gift.stack || osk_ui_active()) return;
    const u32 stack = s_gift.stack;
    s_gift.stack = 0;
    osk_quest_gift_menu_done(osk_quest_app_sys(), stack, s_gift.points ? s_gift.value : 0);
}

static void script_unequip(u32 slot_bits) { /* ~0: all there is, weapons too */
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    for (u32 i = 0; i < es.worn_count; i++) {
        OskItemInfo it;
        if (slot_bits == ~0u || (osk_items_get(es.worn[i], &it) && (it.biped & slot_bits))) osk_inv_equip(es.worn[i], 0);
    }
    if (es.shield && (slot_bits & (1u << 9))) osk_inv_equip(es.shield, 0);
    if (slot_bits != ~0u) return;
    const u32 rest[] = {es.weapon, es.offhand_weapon, es.ammo, es.torch, es.scroll};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(rest); i++) if (rest[i]) osk_inv_equip(rest[i], 0);
    for (int h = OSK_APP_HAND_LEFT; h <= OSK_APP_HAND_VOICE; h++) app_magic_hold(0, h, 0);
}
static u32 s_script_caster;
static void script_spell_hit(u32 ref, u32 npc, const OskMagicHitEvent *e) {
    if (s_script_caster == 0x14u) { cb_magic_hit(ref, npc, e); return; }
    OskCombatant *c = osk_combatant_get(ref);
    if (!e->killed || !c || (c->flags & OSK_CBT_F_DEAD)) return;
    c->flags |= OSK_CBT_F_DEAD;
    osk_actors_command(ref, OSK_ACTOR_CMD_DIE);
    quest_on_kill(ref, s_script_caster);
}
static void script_crime_alarm(OskCrimeKind kind, u32 victim, u32 amount) {
    world_sys_ensure();
    app_crime_report_witnessed(app_current_hold(), kind, amount, victim);
}
/* 0 or 1 = the answer, -1 = not an actor's matter */
static int script_do_actor(int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s) {
    const int pc = ref == 0 || ref == 0x14u;
    OskQuestSys *qs = osk_quest_app_sys();
    OskActorState as;
    switch (what) {
    case OSK_QDO_UNEQUIP_ALL: if (pc) script_unequip(~0u); return pc;
    case OSK_QDO_UNEQUIP_SLOT: if (pc && a >= 30u && a < 62u) script_unequip(1u << (a - 30u)); return pc;
    case OSK_QDO_UNEQUIP_SHOUT: return pc ? app_magic_hold(a, OSK_APP_HAND_VOICE, 0) : 0;
    case OSK_QDO_EQUIP_SPELL: return pc ? app_magic_hold(a, (int)b, 1) : 0;
    case OSK_QDO_UNEQUIP_SPELL: return pc ? app_magic_hold(a, (int)b, 0) : 0;
    case OSK_QDO_VOICE_RECOVERY: if (pc && nf) app_magic_set_voice_recovery(f[0]); return pc;
    case OSK_QDO_INTERRUPT_CAST: if (pc) app_magic_interrupt(); return pc;
    case OSK_QDO_DISPEL_SPELL: return a ? app_magic_dispel(ref, a) != 0 : 0;
    case OSK_QDO_DISPEL_ALL: return app_magic_dispel(ref, 0) != 0;
    case OSK_QDO_COMBAT_SPELL:
    case OSK_QDO_REMOTE_CAST: { /* what it does to the body; the quest side tells the scripts (so: 0) */
        u32 who = ref;
        if (what == OSK_QDO_REMOTE_CAST && nf) memcpy(&who, f, sizeof who);
        s_script_caster = who ? who : ref;
        app_magic_script_cast(s_script_caster, a, b, script_spell_hit);
        return 0;
    }
    case OSK_QDO_LEARN_EFFECT: if (b < 4u) osk_ingr_learn(a, 1u << b); return b < 4u;
    case OSK_QDO_TRAP_SOUL:
        if (!pc || !a) return 0;
        app_magic_mark_soul_trap(a, 1.f);
        return app_magic_try_capture_soul(a, osk_actors_get(a, &as) ? as.npc_id : 0);
    case OSK_QDO_SET_RACE: {
        OskCgRaceStats rs;
        const OskCgLook *now = osk_app_player_look();
        if (!pc || !now || !osk_chargen_race_stats(a, &rs)) return 0; /* (not a race a character can be: the beast forms have their own call) */
        OskCgLook look = *now;
        look.race = a;
        osk_app_set_player_look(&look);
        return 1;
    }
    case OSK_QDO_GIFT_MENU: return script_gift_menu(ref, a, b, f, nf);
    case OSK_QDO_CLEAR_ARROWS: {
        u32 ammo[16], n[16];
        osk_arrows_take_actor(ref, 0, ammo, n, 16);
        return 1;
    }
    case OSK_QDO_ALLOW_FLYING: return pc ? 0 : osk_actors_dragon_allow_flying(ref, (int)a);
    case OSK_QDO_DONT_MOVE:
    case OSK_QDO_UNCONSCIOUS: {
        if (pc) return 0;
        ScriptMove *m = script_move_of(ref, 0);
        if (!a) { if (m && m->kind == SMOVE_HOLD) script_move_end(m, 0); return 1; }
        if (!osk_actors_get_loaded(ref, &as) || as.dead || !(m = script_move_begin(ref, SMOVE_HOLD))) return 0;
        memcpy(m->at, as.pos, 12);
        return 1;
    }
    case OSK_QDO_KEEP_OFFSET: {
        ScriptMove *m = pc || !a || nf < 3 ? NULL : script_move_begin(ref, SMOVE_OFFSET);
        if (!m) return 0;
        m->target = a;
        memcpy(m->at, f, 12);
        return 1;
    }
    case OSK_QDO_CLEAR_OFFSET: {
        ScriptMove *m = script_move_of(ref, 0);
        if (m && m->kind == SMOVE_OFFSET) script_move_end(m, 0);
        return 1;
    }
    case OSK_QDO_SUBGRAPH_VARIABLE: if (s && nf) osk_actors_set_anim_var_float(ref, s, f[0]); return s && nf;
    case OSK_QDO_SUBGRAPH_ANIM: if (s) osk_actors_dispatch_anim_event(ref, s); return s != NULL;
    case OSK_QDO_SYNCED_ANIM: { /* "event\nthe other's" */
        char ev[96];
        const char *nl = s ? strchr(s, '\n') : NULL;
        if (!nl) return 0;
        snprintf(ev, sizeof ev, "%.*s", (int)(nl - s), s);
        osk_actors_dispatch_anim_event(ref, ev);
        if (a) osk_actors_dispatch_anim_event(a, nl + 1);
        return 1;
    }
    case OSK_QDO_RAGDOLL: {
        const f32 none[3] = {0.f, 0.f, 0.f};
        const int down = !pc && a && osk_actors_knockdown(ref, none, 2.f);
        if (down) quest_knocked(ref, OSK_QKNOCK_DOWN, 2.f);
        return down;
    }
    case OSK_QDO_TRESPASS_ALARM: /* ref: whose place it is, a: who is in it */
        if (a && a != 0x14u) return 0;
        app_crime_trespass(pc ? 0 : ref);
        return 1;
    case OSK_QDO_ASSAULT_ALARM: /* ref: the victim, or the faction */
        script_crime_alarm(OSK_CRIME_ASSAULT, osk_actors_get(ref, &as) ? ref : 0, 0);
        return 1;
    case OSK_QDO_STEAL_ALARM: { /* ref: the thing */
        OskItemInfo it;
        u32 base = 0;
        if (a != 0x14u || !qs) return 0;
        base = osk_quest_dynamic_base(qs, ref);
        script_crime_alarm(OSK_CRIME_THEFT, 0, base && osk_items_get(base, &it) && it.value > 0 ? (u32)it.value : 1u);
        return 1;
    }
    default: return -1;
    }
}
static int script_sound_category(u32 snct, u32 op, f32 v) {
    u32 i = 0;
    while (i < OSK_ARRAY_COUNT(s_snct) && s_snct[i].snct && s_snct[i].snct != snct) i++;
    if (!snct || i == OSK_ARRAY_COUNT(s_snct)) return 0;
    if (!s_snct[i].snct) s_snct[i].snct = snct, s_snct[i].vol = 1.f;
    switch (op) {
    case OSK_QSND_MUTE: s_snct[i].mute = 1; break;
    case OSK_QSND_UNMUTE: s_snct[i].mute = 0; break;
    case OSK_QSND_VOLUME: s_snct[i].vol = fmaxf(0.f, fminf(1.f, v)); break;
    default: return 0; /* the mixer has no pause or pitch of one category */
    }
    osk_audio_set_snct_duck(snct, s_snct[i].mute ? 0.f : s_snct[i].vol);
    return 1;
}
static int script_ini(const char *s, u32 kind, u32 b, const f32 *f) { /* "name:Section", as in Skyrim.ini */
    char name[96], text[256];
    const char *colon = s ? strchr(s, ':') : NULL;
    if (!colon) return 0;
    snprintf(name, sizeof name, "%.*s", (int)(colon - s), s);
    const int sec = (int)strcspn(colon + 1, "\n");
    int n;
    if (kind == OSK_QINI_STRING) {
        const char *nl = strchr(s, '\n');
        n = snprintf(text, sizeof text, "[%.*s]\n%s=%s\n", sec, colon + 1, name, nl ? nl + 1 : "");
    } else if (kind == OSK_QINI_FLOAT) n = snprintf(text, sizeof text, "[%.*s]\n%s=%f\n", sec, colon + 1, name, f ? (double)f[0] : 0.0);
    else n = snprintf(text, sizeof text, "[%.*s]\n%s=%d\n", sec, colon + 1, name, (int)b);
    return n > 0 && n < (int)sizeof text && osk_settings_parse_ini_buffer(&A.settings, NULL, text, (size_t)n) > 0;
}
static int script_knock_area(const f32 c[3], f32 magnitude, f32 radius, u32 except) {
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    const f32 v = fminf(1200.f, magnitude * 40.f);
    if (radius <= 0.f) return 0;
    for (u32 i = 0; i < n; i++) {
        const f32 dx = as[i].pos[0] - c[0], dy = as[i].pos[1] - c[1], d = sqrtf(dx * dx + dy * dy);
        if (as[i].ref_id == except || as[i].dead || d > radius || fabsf(as[i].pos[2] - c[2]) > radius) continue;
        const f32 k = v * (1.f - 0.5f * d / radius) / fmaxf(d, 1.f), vel[2] = {dx * k, dy * k};
        osk_actors_knockback(as[i].ref_id, vel, 0.5f);
        quest_knocked(as[i].ref_id, OSK_QKNOCK_EXPLODE, 0.5f);
        osk_actors_command(as[i].ref_id, OSK_ACTOR_CMD_STAGGER);
    }
    app_phys_blast(c, radius, NULL, v, v * 0.25f);
    return 1;
}
/* Weapon.Fire(source, ammo): what a dart port or a ballista shoots goes where its front (+Y) points, from outside of itself. */
static int script_fire_weapon(u32 ref, u32 weap, u32 ammo) {
    OskRecWeap w;
    OskRecAmmo a;
    OskRecProj p;
    OskArrowFire f;
    f32 m[12];
    if (!CB.ok || !ref || !osk_world_ref_matrix(ref, m) || !osk_rec_lookup_row(&CB.weap, weap, &w, sizeof w)) return 0;
    const f32 l = sqrtf(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
    if (l < 1e-6f) return 0;
    memset(&f, 0, sizeof f);
    for (int k = 0; k < 3; k++) f.dir[k] = m[k * 4 + 1] / l, f.from[k] = m[k * 4 + 3] + f.dir[k] * 4.f;
    for (u32 i = 0; i < 8u; i++) {
        OskRayHit h;
        if (!A.col || !osk_collision_raycast(A.col, f.from, f.dir, 256.f, &h) || hit_ref(&h, NULL) != ref) break;
        for (int k = 0; k < 3; k++) f.from[k] = h.point[k] + f.dir[k] * 2.f;
    }
    f.shooter = ref, f.ammo = ammo, f.damage = (f32)w.damage, f.place = cb_place();
    if (osk_rec_lookup_row(&CB.ammo, ammo, &a, sizeof a)) {
        f.damage += a.damage;
        if (osk_rec_lookup_row(&CB.proj, a.projectile, &p, sizeof p) && p.model_key && osk_assets_find(p.model_key, NULL)) f.mesh = p.model_key;
    }
    u32 at = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_trap_arms); i++) {
        if (s_trap_arms[i].ref == ref) { at = i; break; }
        if (s_trap_arms[i].used < s_trap_arms[at].used) at = i;
    }
    s_trap_arms[at].ref = ref, s_trap_arms[at].weap = weap, s_trap_arms[at].ench = w.enchantment, s_trap_arms[at].used = ++s_trap_arms_n;
    osk_arrows_fire_ex(&f);
    return 1;
}
/* An explosion that a script places or a trap's bolt ends in: what is seen and heard of it, whom it reaches (by's own body
 * aside: a wall between shields), what its enchantment does to them, and what it leaves (the oil burns on). */
static int script_explode(u32 expl, const f32 pos[3], u32 by) {
    OskRecExpl e;
    if (!CB.ok || !app_magic_explosion(expl, &e)) return 0;
    f32 m[12];
    osk_art_frame_at(m, pos, (const f32[3]){0.f, 0.f, 1.f}, 2);
    if (e.model_key && osk_assets_find(e.model_key, NULL)) osk_art_start(e.model_key, m, 4.f, NULL);
    for (u32 i = 0; i < 2; i++) {
        const u32 snd = i ? e.sound2 : e.sound1;
        const OskSoundDesc *d = snd ? osk_audio_find_desc(snd) : NULL;
        if (d) osk_audio_play_desc(d, pos, 1.f);
    }
    const f32 from[3] = {pos[0], pos[1], pos[2] + 16.f};
    u32 hit[32], n = 0;
    for (u32 i = 0; i <= CB.cap_n && n < OSK_ARRAY_COUNT(hit); i++) { /* (first who, then the blows: those change the list) */
        const int me = i == CB.cap_n;
        const u32 who = me ? 0x14u : CB.cap_ref[i];
        if (by && who == by) continue;
        const OskCombatant *c = me ? NULL : osk_combatant_get(who);
        if (me ? CB.pc.dead : !c || c->flags & OSK_CBT_F_DEAD) continue;
        const f32 *feet = me ? A.player.pos : CB.caps[i].feet, tall = me ? 128.f : CB.caps[i].height;
        const f32 z = from[2] < feet[2] ? feet[2] : from[2] > feet[2] + tall ? feet[2] + tall : from[2];
        const f32 d[3] = {feet[0] - from[0], feet[1] - from[1], z - from[2]}, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (l > e.radius + (me ? 22.f : CB.caps[i].radius)) continue;
        OskRayHit h;
        const f32 way = l - 30.f, dir[3] = {d[0] / fmaxf(l, 1.f), d[1] / fmaxf(l, 1.f), d[2] / fmaxf(l, 1.f)};
        if (way > 1.f && A.col && osk_collision_raycast(A.col, from, dir, way, &h) && hit_ref(&h, NULL) != by) continue;
        hit[n++] = who;
    }
    for (u32 i = 0; i < n; i++) {
        if (hit[i] == 0x14u && e.damage > 0.f) {
            OskHit ah;
            memset(&ah, 0, sizeof ah);
            ah.kind = OSK_HIT_ARROW, ah.weapon_damage = e.damage, ah.npc_attacker = 1;
            osk_pcombat_take_hit(&CB.pc, &ah, pos, &A.player, &CB.gmst);
        } else if (e.damage > 0.f) live_av_set(hit[i], OSK_AV_IDX_HEALTH, OSK_QAV_MOD, -e.damage);
        if (e.enchantment) s_script_caster = by, app_magic_enchant_strike(by, e.enchantment, hit[i], script_spell_hit);
    }
    if (e.force > 0.f) app_phys_blast(pos, e.radius, NULL, fminf(1200.f, e.force * 20.f), fminf(300.f, e.force * 5.f));
    if (e.placed_object) hazard_made(0, e.placed_object, pos);
    return 1;
}
static int app_cell_travel(const char *name);
static int script_do_world(int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s) {
    f32 at[3];
    u32 world = 0, cell = 0;
    switch (what) {
    case OSK_QDO_HAVOK_IMPULSE: {
        if (nf < 4 || !script_ref_place(ref, at, &world, &cell) || !space_is_here(world, cell)) return 0;
        if (app_prop_fall(ref)) return 1;
        const f32 l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]), k = l > 1e-4f ? fminf(1500.f, fabsf(f[3]) * 8.f) / l : 0.f;
        const f32 v[3] = {f[0] * k, f[1] * k, f[2] * k};
        return osk_actors_position(ref, at, NULL) ? osk_actors_knockback(ref, v, 0.5f) : app_phys_hit(at, v, 64.f);
    }
    case OSK_QDO_KNOCK_AREA:
        return nf >= 2 && script_ref_place(ref, at, &world, &cell) && space_is_here(world, cell) && script_knock_area(at, f[0], f[1], ref);
    case OSK_QDO_FIRE_WEAPON: return script_fire_weapon(ref, a, b);
    case OSK_QDO_FOG:
        if (s_cell_fog.cell != ref) memset(&s_cell_fog, 0, sizeof s_cell_fog), s_cell_fog.cell = ref;
        if (a == OSK_QFOG_PLANES && nf >= 2) s_cell_fog.near = f[0], s_cell_fog.far = f[1];
        else if (a == OSK_QFOG_POWER && nf >= 1) s_cell_fog.power = f[0];
        else if (a == OSK_QFOG_COLOR && nf >= 6) memcpy(s_cell_fog.color, f, sizeof s_cell_fog.color);
        else return 0;
        s_cell_fog.mask |= 1u << a;
        return 1;
    case OSK_QDO_SOUND_VOLUME:
        for (u32 i = 0; nf && a && i < OSK_ARRAY_COUNT(s_script_sounds); i++)
            if (s_script_sounds[i].handle == (s32)a && s_script_sounds[i].voice) {
                osk_audio_set_volume(s_script_sounds[i].voice, fmaxf(0.f, fminf(1.f, f[0])));
                return 1;
            }
        return 0;
    case OSK_QDO_SOUND_CATEGORY: return script_sound_category(ref, a, nf ? f[0] : 1.f);
    case OSK_QDO_INI: return script_ini(s, a, b, nf ? f : NULL);
    case OSK_QDO_SUN_GAZE:
        if (s_sun_on) osk_imod_op(OSK_IMOD_REMOVE, s_sun_imad, 0, 0.f);
        s_sun_on = 0;
        s_sun_imad = a;
        return 1;
    case OSK_QDO_CLEAR_TEMP_EFFECTS: A.frame.decal_clear = 1; return 1;
    case OSK_QDO_FAST_TRAVEL_ENABLE: if (!ref) s_no_fast_travel = !a; return !ref;
    case OSK_QDO_REPORT_CRIME: s_no_report = !a; return 1;
    case OSK_QDO_LIMITED_RACE_MENU:
        if (!osk_app_chargen_available()) return 0;
        osk_app_request_race_menu(0);
        return 1;
    case OSK_QDO_MAIN_MENU: osk_ui_open(OSK_UI_TITLE); osk_app_pause(1); return 1;
    case OSK_QDO_TOGGLE_MENUS: s_menus_hidden = !s_menus_hidden; return 1;
    case OSK_QDO_FOOT_IK: osk_actors_set_foot_ik(a != 0); return 1;
    case OSK_QDO_CENTER_ON_CELL: return s && app_cell_travel(s);
    default: return 0;
    }
}
static int qcb_action(void *user, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s) {
    (void)user;
    const int pc = (ref == 0 || ref == 0x14u);
    switch (what) {
    case OSK_QDO_DRAW_WEAPON: if (pc && CB.ok) CB.pc.weapon_drawn = 1; return 1;
    case OSK_QDO_SHEATHE_WEAPON: if (pc && CB.ok) CB.pc.weapon_drawn = 0; return 1;
    case OSK_QDO_DISMOUNT:
        if (pc && s_mount.active) {
            f32 dp[3];
            osk_mount_exit(&s_mount, dp);
            osk_player_place(&A.player, dp, s_mount.heading);
            return 1;
        }
        return 0;
    case OSK_QDO_START_SNEAKING: if (pc) A.player.sneaking = 1; return 1; /* (an NPC: OskQuestAiDirective.sneaks) */
    case OSK_QDO_EXPRESSION:
        if (ref && !pc) {
            if ((s32)a < 0) osk_actors_set_emotion(ref, OSK_EMO_NEUTRAL, 0.f, 0.f);
            else osk_actors_set_emotion(ref, (OskFacialEmotion)(a < 8u ? a : 0u), (f32)b * 0.01f, 5.f);
            return 1;
        }
        return 0;
    case OSK_QDO_VAMPIRE_FEED:
        if (pc) {
            world_sys_ensure();
            osk_blessings_vampire_feed(&s_bless);
            app_magic_sync_afflictions(&s_bless);
            if (CB.ok) cb_apply_skills();
            return 1;
        }
        return 0;
    case OSK_QDO_PERK_POINTS: {
        OskPlayerSkills *sk = app_skills();
        if (sk && (s32)a > 0) { sk->perk_points += a; sk->rev++; return 1; }
        return 0;
    }
    case OSK_QDO_WEREWOLF:
    case OSK_QDO_BEAST_FORM:
        world_sys_ensure();
        if (what == OSK_QDO_WEREWOLF || a) {
            osk_blessings_beast_form_start(&s_bless);
            app_chargen_set_creature_form(OSK_CG_FORM_WEREWOLF);
        } else {
            osk_blessings_beast_form_end(&s_bless);
            app_chargen_set_creature_form(s_bless.vampire_stage ? OSK_CG_FORM_VAMPIRE : OSK_CG_FORM_NORMAL);
        }
        app_magic_sync_afflictions(&s_bless);
        if (CB.ok) cb_apply_skills();
        return 1;
    case OSK_QDO_ALPHA: /* Actor.SetAlpha(f[0], a = fade) */
        if (pc) s_looks.player = nf ? f[0] : 1.f;
        else osk_actors_set_alpha(ref, nf ? f[0] : 1.f, a ? 1.f : 0.f);
        return 1;
    case OSK_QDO_GOD_MODE: s_god_mode = (a != 0); return 1;
    case OSK_QDO_TOGGLE_AI: s_ai_disabled = !s_ai_disabled; return 1;
    case OSK_QDO_TOGGLE_COLLISIONS: s_no_clip = !s_no_clip; return 1;
    case OSK_QDO_STOP_COMBAT:
        if (ref && !pc) {
            OskCombatant *tc = osk_combatant_get(ref);
            if (tc) tc->flags &= ~(u32)(OSK_CBT_F_IN_COMBAT | OSK_CBT_F_HOSTILE);
            return 1;
        }
        return 0;
    case OSK_QDO_ANIM: case OSK_QDO_ANIM_WAIT: return prop_anim_play(ref, nf ? f[0] : 0.f, s);
    case OSK_QDO_TRANSLATE:
        if (s_glide[GLIDE_TO].fn) return 1; /* handled with full rotation timing & WSTA save state by glide_native */
        if (a == 0) return osk_world_ref_stop_translation(ref);
        if (a == 1 && f && nf >= 8) {
            const f32 rad[3] = {f[3] * 0.0174532925f, f[4] * 0.0174532925f, f[5] * 0.0174532925f};
            return osk_world_ref_translate_to(ref, f, rad, f[6], f[7] * 0.0174532925f);
        }
        return 0;
    case OSK_QDO_SERVE_TIME: app_jail_serve(); app_crime_calm_guards(); return 1;
    case OSK_QDO_CLEAR_PRISON:
        if (app_in_jail()) s_crime.jail_phase = OSK_JAIL_NONE;
        app_crime_calm_guards();
        return 1;
    default: break;
    }
    const int r = script_do_actor(what, ref, a, b, f, nf, s);
    if (r >= 0) return r;
    return script_do_world(what, ref, a, b, f, nf, s);
}
static u32 app_item_target_ref(void); /* what the player could take or open */
static int ask_form(f32 *v, u32 form) { memcpy(v, &form, sizeof form); return 1; }
/* OSK_QASK_* the switch in qcb_query has no case for. */
static int script_ask(int what, u32 ref, u32 a, f32 *v) {
    switch (what) {
    case OSK_QASK_SUN_X: case OSK_QASK_SUN_Y: case OSK_QASK_SUN_Z: /* the sun's place in the sky, as far off as the game has it */
        if (!A.env_ok) return 0;
        *v = A.env_state.sun_dir[what - OSK_QASK_SUN_X] * fmaxf(A.env.hdr->sun_x_extreme, 1.f);
        return 1;
    case OSK_QASK_SUN_GAZING: *v = (f32)sun_gazing(); return 1;
    case OSK_QASK_FIRST_PERSON: *v = (A.camera.mode == OSK_CAMERA_FIRST) ? 1.f : 0.f; return 1;
    case OSK_QASK_WEATHER_OUT: return A.env_ok && ask_form(v, A.env.transition < 1.f ? A.env_state.previous_weather_form_id : 0);
    case OSK_QASK_REAL_HOURS: *v = (f32)((double)osk_app_playtime_ms() / 3.6e6); return 1;
    case OSK_QASK_FRAME_RATE: {
        OskFrameStats st;
        osk_prof_get_stats(&st);
        if (!st.frames) return 0;
        const f32 ms = a == 1 ? st.max_ms : st.min_ms;
        *v = a == 0 ? st.avg_fps : ms > 0.f ? 1000.f / ms : 0.f;
        return 1;
    }
    case OSK_QASK_KEY: {
        OskRecLock l;
        return ask_form(v, ui_row("ULCK", ref, &l, sizeof l) ? l.key : 0);
    }
    case OSK_QASK_CRIME_GROUP: {
        const OskRecFacx *fx = osk_rec_facx(ref);
        u32 n = 0;
        const u32 *l = fx && fx->crime_group ? osk_rec_flst(fx->crime_group, &n) : NULL;
        *v = 0.f;
        for (u32 i = 0; l && i < n; i++) if (l[i] == a) *v = 1.f;
        return fx != NULL;
    }
    case OSK_QASK_CROSSHAIR_REF: {
        u32 r = DR.target_ref;
        if (!r && A.camera.mode != OSK_CAMERA_FREE) {
            f32 fwd[3], eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
            osk_camera_basis(&A.camera, fwd, NULL, NULL);
            r = talk_pick(eye, fwd, NULL);
        }
        return ask_form(v, r ? r : s_use.ref ? s_use.ref : app_item_target_ref());
    }
    default: return 0;
    }
}
static int qcb_query(void *user, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v) {
    (void)user;
    const int pc = (ref == 0 || ref == 0x14u);
    if (what == OSK_QASK_FRAME_RATE) a = b; /* average, lowest, highest come in b */
    switch (what) {
    case OSK_QASK_WORN_IN_SLOT: {
        if (!pc) return 0;
        OskInvEquipStats es;
        osk_inv_equip_stats(&es);
        const u32 bit = (a >= 30u && a < 62u) ? (1u << (a - 30u)) : 0u;
        u32 found = 0;
        if (bit == (1u << 9) && es.shield) found = osk_item_base(es.shield);
        else {
            for (u32 i = 0; bit && i < es.worn_count; i++) {
                OskItemInfo it;
                if (osk_items_get(es.worn[i], &it) && (it.biped & bit)) { found = osk_item_base(es.worn[i]); break; }
            }
        }
        memcpy(v, &found, sizeof found);
        return 1;
    }
    case OSK_QASK_SHIELD: {
        if (!pc) return 0;
        OskInvEquipStats es;
        osk_inv_equip_stats(&es);
        const u32 sh = es.shield ? osk_item_base(es.shield) : 0u;
        memcpy(v, &sh, sizeof sh);
        return 1;
    }
    case OSK_QASK_IN_KILL_MOVE: *v = (f32)(osk_killcam_active(&s_killcam) != 0); return 1;
    case OSK_QASK_WEATHER: {
        const u32 wf = A.env_ok ? A.env_state.weather_form_id : 0u;
        memcpy(v, &wf, sizeof wf);
        return A.env_ok != 0;
    }
    case OSK_QASK_WEATHER_TRANSITION: *v = A.env_ok ? A.env.transition : 1.f; return A.env_ok != 0;
    case OSK_QASK_GRABBED_REF: {
        const u32 gr = s_grab.active ? s_grab.ref_id : 0u;
        memcpy(v, &gr, sizeof gr);
        return 1;
    }
    case OSK_QASK_GRAPH_VARIABLE:
        if (!s || !ref) return 0;
        if (a == 0) *v = osk_actors_get_anim_var_float(ref, s);
        else if (a == 1) *v = (f32)osk_actors_get_anim_var_int(ref, s);
        else *v = (f32)osk_actors_get_anim_var_bool(ref, s);
        return 1;
    case OSK_QASK_ENCOUNTER_LEVEL: {
        const OskPlayerSkills *sk = app_skills();
        const u32 plvl = (sk && sk->level > 0) ? (u32)sk->level : 1u;
        const f32 mult = a == 0 ? 0.33f : a == 1 ? 0.67f : a == 2 ? 1.0f : 1.25f;
        const u32 elvl = (u32)(plvl * mult + 0.5f);
        *v = (f32)(elvl > 0 ? elvl : 1u);
        return 1;
    }
    default: return script_ask(what, ref, a, v);
    }
}
static int qcb_active_effect(void *user, u32 ref, u32 mgef, u32 keyword) {
    (void)user;
    const u32 target = (ref == 0x14u) ? 0u : ref;
    if (mgef) return app_magic_actor_has_effect(target, mgef);
    if (keyword) return app_magic_actor_has_keyword(target, keyword);
    return -1;
}
static s32 weather_class(u32 flags) {
    return flags & OSK_WEATHERF_SNOW ? 3 : flags & OSK_WEATHERF_RAINY ? 2 : flags & OSK_WEATHERF_CLOUDY ? 1 : 0;
}
static s32 qcb_weather_class(void *user, u32 weather) {
    (void)user;
    if (!A.env_ok) return -1;
    const OskEnvWeather *w = weather && weather != A.env_state.weather_form_id ? osk_env_find_weather(&A.env, weather) : NULL;
    return weather_class(w ? w->flags : weather == 0 || weather == A.env_state.weather_form_id ? A.env_state.weather_flags : 0u);
}
/* Weather.FindWeather: one of that kind, the climate's likeliest first, then any the data has. */
static u32 qcb_find_weather(void *user, s32 kind) {
    (void)user;
    if (!A.env_ok || kind < 0 || kind > 3) return 0;
    const OskEnvWeather *w = (const OskEnvWeather *)(const void *)(A.env.base + A.env.hdr->weathers.offset);
    const OskEnvChance *ch = (const OskEnvChance *)(const void *)(A.env.base + A.env.hdr->chances.offset);
    const OskEnvClimate *cl = osk_env_current_climate(&A.env);
    u32 best = 0;
    s32 chance = 0;
    for (u32 i = 0; cl && i < cl->chance_count; i++) {
        const OskEnvChance *c = &ch[cl->chance_first + i];
        if (c->chance > chance && weather_class(w[c->weather].flags) == kind) chance = c->chance, best = w[c->weather].form_id;
    }
    const u32 bit = kind == 3 ? OSK_WEATHERF_SNOW : kind == 2 ? OSK_WEATHERF_RAINY : kind == 1 ? OSK_WEATHERF_CLOUDY : OSK_WEATHERF_PLEASANT;
    for (u32 i = 0; !best && i < A.env.hdr->weathers.count; i++)
        if ((w[i].flags & bit) && weather_class(w[i].flags) == kind) best = w[i].form_id;
    return best;
}
static s32 qcb_equipped_type(void *user, u32 actor, int hand) {
    (void)user;
    if (actor == 0 || actor == 0x14u) {
        if (hand == 1) return (s32)CB.weapon_anim;
        if (hand == 0) return CB.pc.dual_wield ? 1 : (CB.pc.def.shield_base_ar > 0.f ? 10 : 0);
        return 0;
    }
    OskActorHeard h;
    if (osk_actors_heard(actor, &h)) return h.armed ? 1 : 0;
    return -1;
}
static u32 s_default_act;
static void qcb_default_activate(void *user, u32 ref, u32 actor) {
    (void)user;
    if (actor == 0x14u) s_default_act = ref; /* quest_step takes it: no travel from inside the script VM */
}
static int qcb_save_request(void *user, int autosave) {
    (void)user;
    osk_save_request_autosave(autosave ? OSK_AUTOSAVE_SCRIPT : OSK_AUTOSAVE_REQUEST_SAVE);
    return 1;
}
static int qcb_relationship(void *user, u32 npc_a, u32 npc_b, u32 i, OskQuestRelation *out) {
    (void)user;
    if (!out || !npc_a) return 0;
    if (npc_b) {
        if (i > 0) return 0;
        const OskRecRelxEntry *e = osk_rec_relationship(npc_a, npc_b);
        if (!e) return 0;
        const OskRecRela *r = osk_rec_rela(e->rela);
        const OskRecAstp *ap = (r && r->association) ? osk_rec_astp(r->association) : NULL;
        out->rank = (s32)e->rank;
        out->assoc = r ? r->association : 0u;
        out->parent = (u8)(r && r->parent == npc_a);
        out->family = (u8)(ap && (ap->flags & 1u));
        return 1;
    }
    u32 cnt = 0;
    const OskRecRelxEntry *list = osk_rec_relationships(npc_a, &cnt);
    if (!list || i >= cnt) return 0;
    const OskRecRela *r = osk_rec_rela(list[i].rela);
    const OskRecAstp *ap = (r && r->association) ? osk_rec_astp(r->association) : NULL;
    out->rank = (s32)list[i].rank;
    out->assoc = r ? r->association : 0u;
    out->parent = (u8)(r && r->parent == npc_a);
    out->family = (u8)(ap && (ap->flags & 1u));
    return 1;
}
static f32 qcb_perk_entry(void *user, u32 actor, int entry, u32 target, f32 value) {
    (void)user;
    if (actor != 0 && actor != 0x14u) return value;
    app_perk_engine_sync();
    if (!s_perk_engine_ready || !s_player_perks.table) return value;
    return target ? osk_perk_value2(&s_player_perks, entry, target, value)
                  : osk_perk_value1(&s_player_perks, entry, value);
}
static void qcb_service(void *user, int service, u32 actor, s32 amount) {
    (void)user;
    if (service == OSK_QSVC_BRAWL && actor) {
        osk_combat_brawl_start(&s_brawl, actor);
        osk_ui_notice("Brawl started! Fists only.");
    } else if (service == OSK_QSVC_INVEST && actor) {
        OskMerchantInfo mi;
        const OskRecLookup *t = osk_rec_shared(OSK_FOURCC('V', 'E', 'N', 'D'));
        OskQuestSys *qs = osk_quest_app_sys();
        for (u32 i = 0; t && qs && i < t->hdr.count; i++) {
            if (osk_quest_in_faction(qs, actor, t->keys[i]) && osk_merchant_info(t->keys[i], &mi)) {
                osk_merchant_invest(mi.chest);
                break;
            }
        }
    } else if (service == OSK_QSVC_MASTER_TRADER) {
        osk_merchant_set_master_trader(1);
    } else if (service == OSK_QSVC_FAVOR && actor) {
        osk_actors_follower_set_doing_favor(actor, amount != 0);
    }
}

static void items_request_pickpocket(u32 ref, u32 npc_id, const char *name);
static void mount_seated(u32 horse) {
    if (osk_quest_app_sys()) osk_quest_set_last_horse(osk_quest_app_sys(), horse);
    s_mount_prev_cam = A.camera.mode;
    if (A.camera.mode == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_THIRD;
}
/* A save made on horseback: up again once the horse is here. */
static void mount_resume_frame(void) {
    const u32 horse = DR.phase == OSK_APP_TRANSITION_NONE && s_world_sys_inited ? osk_mount_pending(&s_mount) : 0;
    OskActorState as;
    if (!horse || !osk_actors_get_loaded(horse, &as) || as.dead) return;
    const f32 dx = as.pos[0] - A.player.pos[0], dy = as.pos[1] - A.player.pos[1], dz = as.pos[2] - A.player.pos[2];
    if (dx * dx + dy * dy + dz * dz > 256.f * 256.f || !osk_mount_resume(&s_mount, A.player.pos)) return;
    mount_seated(horse);
    OSK_LOGI("app: on horse %08x again", (unsigned)horse);
}
static const char *q3_form_name(void *user, u32 form) {
    (void)user;
    static char ring[4][64];
    static u32 slot;
    if (!form) return NULL;
    char *buf = ring[slot++ & 3u];
    form_name(form, buf, 64);
    if (!buf[0]) {
        OskItemInfo it;
        if (osk_items_get(form, &it) && it.name[0]) snprintf(buf, 64, "%s", it.name);
    }
    return buf[0] ? buf : NULL;
}
static u32 q3_edid_form(void *user, const char *edid) {
    (void)user;
    u32 f = 0;
    return (edid && edid[0] && ui_row("EDHX", osk_rec_edid_hash(edid), &f, sizeof f)) ? f : 0u;
}
static u32 q3_exterior_cell(void *user, u32 world, const f32 pos[3]) {
    (void)user;
    if (osk_world_mode() != 1 || osk_world_current_form() != world) return 0;
    const s32 gx = (s32)floorf(pos[0] / 4096.f), gy = (s32)floorf(pos[1] / 4096.f);
    const OskWorldCell *cs[128];
    const u32 n = osk_world_ready_cells(cs, 128);
    for (u32 i = 0; i < n; i++)
        if (!cs[i]->interior && cs[i]->grid_x == gx && cs[i]->grid_y == gy) return cs[i]->form_id;
    return 0;
}
static void quest_step(f32 dt, const OskInput *in) {
    if (dt < 0.f) {
        OskQuestAppConfig qc;
        osk_quest_app_default_config(&qc);
        qc.data_root = A.cfg.data_root;
        qc.world_form_id = A.cfg.world_form_id;
        qc.detail_radius = A.cfg.detail_radius;
        qc.timescale = A.cfg.timescale;
        if (osk_quest_init(&qc) != OSK_OK) { OSK_LOGW("app: quests disabled"); return; }
        osk_world_set_ref_state_fn(app_ref_state, NULL);
        osk_world_set_ref_parent_fn(app_ref_parent_state, NULL);
        osk_world_set_ref_gen_fn(app_ref_gen, NULL);
        OskQuestWorldFns wf = {0}; /* Q3 */
        wf.ref_position = q3_ref_position;
        wf.exterior_cell = q3_exterior_cell;
        wf.actor_traits_npc = dialogue_traits_npc;
        wf.actor_base = quest_actor_base;
        wf.location = q3_location;
        wf.ground = q3_ground;
        wf.look_at = q3_look_at;
        wf.walker = q3_walker;
        wf.condition = q3_condition;
        wf.has_los = q3_has_los;
        wf.path = q3_path;
        wf.set_motion_type = q3_set_motion_type;
        wf.sound_play = q3_sound_play;
        wf.sound_stop = q3_sound_stop;
        wf.push_actor_away = q3_push_actor_away;
        wf.form_name = q3_form_name;
        wf.edid_form = q3_edid_form;
        vendors_read();
        OskQuestSys *qs = osk_quest_app_sys();
        osk_quest_sys_set_world_fns(qs, &wf);
        app_people_init();
        {
            OskQuestCallbacks qcb;
            memset(&qcb, 0, sizeof qcb);
            qcb.action = qcb_action;
            qcb.query = qcb_query;
            qcb.active_effect = qcb_active_effect;
            qcb.weather_class = qcb_weather_class;
            qcb.equipped_type = qcb_equipped_type;
            qcb.save_request = qcb_save_request;
            qcb.default_activate = qcb_default_activate;
            qcb.relationship = qcb_relationship;
            qcb.perk_entry = qcb_perk_entry;
            qcb.service = qcb_service;
            qcb.path_to = qcb_path_to;
            qcb.find_weather = qcb_find_weather;
            osk_quest_sys_set_callbacks(qs, &qcb);
        }
        prop_scripts_bind(qs); /* TranslateTo, Resurrect: what is seen of them */
        app_law_bind(qs);       /* PlayerPayCrimeGold, SendPlayerToJail ..: the app's bounties and jail */
        osk_actors_set_cond_fn(osk_quest_package_conditions, qs);
        osk_actors_set_pack_target_fn(osk_quest_package_target, qs);
        osk_quest_set_near_actors_fn(qs, q3_near_actors, NULL);
        osk_quest_set_world_acti_fn(qs, q3_world_acti, NULL);
        osk_actors_set_ref_state_fn(q3_actor_ref_state, NULL);
        osk_actors_set_dead_fn(q3_actor_dead);
        osk_actors_set_killer_fn(osk_quest_ref_killer);
        memset(&Q3, 0, sizeof Q3);
        qg_install_hooks(); /* T-QUEST: before dialogue, which keeps them and adds its own */
        OskDialogueConfig dc;
        osk_dialogue_default_config(&dc);
        dc.actor_position = dialogue_actor_pos;
        dc.actor_traits_npc = dialogue_traits_npc;
        dc.crime_gold = app_law_crime_gold;
        if (osk_dialogue_init(osk_quest_app_sys(), &dc) != OSK_OK) OSK_LOGW("app: dialogue disabled");
        else osk_quest_set_save_extra(osk_quest_app_sys(), osk_dialogue_save, osk_dialogue_load, NULL);
        s_quest_pristine = 1;
        return;
    }
    if (dt > 0.f) s_quest_pristine = 0;
    OSK_ZONE_BEGIN("quest");
    quest_world_frame(); /* Q3 */
    /* starting quests of their own (a new place: dozens of searches through the whole game's references) is let have a
     * good part of a loading screen's frames and little of the game's */
    if (s_save_hurry && (!osk_quest_app_sys() || !osk_quest_starts_pending(osk_quest_app_sys()))) s_save_hurry = 0;
    if (osk_quest_app_sys())
        osk_quest_sys_set_start_slice(osk_quest_app_sys(), DR.phase != OSK_APP_TRANSITION_NONE || s_save_hurry ? 4000u : 200u);
    osk_quest_update(dt, A.player.pos, DR.phase != OSK_APP_TRANSITION_NONE ? 1500u : 800u);
    if (s_door_held_t > 0.f) s_door_held_t -= dt;
    if (s_default_act && s_door_held_t > 0.f && s_default_act == s_door_held.ref_form_id && DR.phase == OSK_APP_TRANSITION_NONE) {
        const OskDoorLink l = s_door_held; /* the door's scripts let the player through: Activate(player, true) */
        s_door_held_t = 0.f;
        s_door_default = 1;
        door_go(&l);
        s_door_default = 0;
    }
    OskActorState person;
    if (s_default_act && !osk_dialogue_active() && DR.phase == OSK_APP_TRANSITION_NONE &&
        (osk_actors_get(s_default_act, &person) ? !person.dead && !person.combat && may_talk(s_default_act, person.npc_id) /* (dungeons wake their draugr this way) */
                                                : osk_quest_is_talking_activator(osk_quest_app_sys(), s_default_act)) &&
        osk_dialogue_begin(s_default_act))
        OSK_LOGI("app: a script has the player talk to %08x", (unsigned)s_default_act);
    s_default_act = 0;
    prop_anims_frame(dt);
    touches_frame(dt);
    hazards_frame(dt);
    people_frame(dt);
    mount_resume_frame();
    qg_directives(dt); /* T-QUEST */
    script_moves_frame(dt);
    script_gift_frame();
    OSK_ZONE_END();
    OskDialogueInput di;
    memset(&di, 0, sizeof di);
    u32 pr = in ? in->pressed : 0;
    di.up = (pr & OSK_BTN_UP) != 0;
    di.down = (pr & OSK_BTN_DOWN) != 0;
    di.confirm = (pr & OSK_BTN_CROSS) != 0;
    di.cancel = (pr & OSK_BTN_CIRCLE) != 0;
    if (!s_mount.active && !osk_dialogue_active() && (pr & OSK_BTN_CROSS) && !DR.target && DR.phase == OSK_APP_TRANSITION_NONE) {
        f32 fwd[3], eye[3];
        osk_camera_basis(&A.camera, fwd, NULL, NULL);
        memcpy(eye, A.player.pos, sizeof eye);
        eye[2] += osk_player_eye_height(&A.player);
        /* A1: actor capsule ray from the player's eye, or within 25 degrees (horizontal), 200 units */
        u32 best = talk_pick(eye, fwd, NULL);
        OskActorState as;
        if (best && osk_actors_get(best, &as) && !as.dead && !as.combat && is_mountable_horse(best, as.npc_id)) {
            world_sys_ensure();
            if (osk_mount_enter(&s_mount, best, as.pos, as.heading)) {
                osk_mount_set_owned_horse(&s_mount, best, as.pos, as.heading);
                mount_seated(best);
                OSK_LOGI("app: mounted horse %08x", (unsigned)best);
            }
            best = 0;
        }
        /* Sneaking + activating a living non-hostile NPC opens live Pickpocket container mode. */
        if (best && A.player.sneaking && osk_actors_get(best, &as) && !as.dead && !as.combat) {
            int tskill = 15;
            OskRecNpc nr;
            OskQuestActorStats st;
            if (osk_quest_app_sys() && osk_quest_actor_stats(osk_quest_app_sys(), best, as.npc_id, &st)) tskill = st.skill[OSK_AV_PICKPOCKET - 6];
            else if (CB.npc.ok && osk_rec_lookup_row(&CB.npc, as.npc_id, &nr, sizeof nr))
                tskill = (int)nr.skill_values[OSK_AV_PICKPOCKET - 6];
            osk_ui_set_pickpocket(1, best, tskill, 0, CB.detection >= 0.8f);
            const char *pnm = osk_quest_app_sys() ? osk_quest_ref_name(osk_quest_app_sys(), best) : "";
            if (!pnm || !pnm[0]) {
                static char pp_nbuf[48];
                if (app_person_name(best, as.npc_id, pp_nbuf, sizeof pp_nbuf)) pnm = pp_nbuf;
                else pnm = "Target";
            }
            items_request_pickpocket(best, as.npc_id, pnm);
            best = 0;
        }
        OskQuestAiDirective qd;
        if (best && osk_quest_ai_directive(osk_quest_app_sys(), best, &qd) && qd.walking && osk_quest_actor_in_scene(osk_quest_app_sys(), best))
            best = 0; /* on its way somewhere in a scene: it does not stop for a chat */
        if (best && osk_dialogue_begin(best)) OSK_LOGI("app: talking to %08x", (unsigned)best);
        di.confirm = 0;
    }
    osk_dialogue_update(dt, &di);
    { /* A1: the speaker stops its package and faces the player (head + body) until the conversation ends */
        static u32 s_talk_seen;
        const OskDialogueView *dv = osk_dialogue_active() ? osk_dialogue_view() : NULL;
        OskActorState as;
        if (dv && dv->speaker) {
            if (osk_actors_get(dv->speaker, &as)) {
                s_talk_seen = dv->speaker;
            } else if (s_talk_seen == dv->speaker) {
                /* Issue #33: speaker was explicitly disabled or script-moved out of cell -> end dialogue cleanly */
                osk_dialogue_end();
                dv = NULL;
                s_talk_seen = 0;
            }
        } else {
            s_talk_seen = 0;
        }
        osk_actors_set_talking(dv ? dv->speaker : 0, A.player.pos);
        if (dv && A.camera.mode == OSK_CAMERA_FIRST && !QG.riding && osk_actors_get(dv->speaker, &as) && as.loaded) { /* the view turns to the speaker's face and stays there */
            const f32 dx = as.pos[0] - A.player.pos[0], dy = as.pos[1] - A.player.pos[1],
                      dz = as.pos[2] + as.cap_height * 0.92f - A.player.pos[2] - osk_player_eye_height(&A.player), l = sqrtf(dx * dx + dy * dy);
            const f32 k = dt * 6.f < 1.f ? dt * 6.f : 1.f;
            if (l > 16.f) {
                A.camera.yaw += wrapf_pi(atan2f(dx, dy) - A.camera.yaw) * k;
                A.camera.pitch += (atan2f(dz, l) - A.camera.pitch) * k;
                A.player.view_yaw = A.camera.yaw;
            }
        }
    }
    { /* issue 4: lip sync - who speaks opens the jaw with the voice's level */
        u32 sp[9], vo[9];
        f32 lv[9];
        const u32 n = osk_dialogue_voices(sp, vo, 9);
        for (u32 i = 0; i < n; i++) lv[i] = osk_audio_voice_level((OskVoice)vo[i]);
        osk_actors_set_speech(sp, lv, n, dt);
    }
    { /* T-CHARS3: scene lines -> head tracking (the speaker addresses its partner, bystanders look at it) */
        u32 sp[8];
        f32 sec[8];
        u32 n = osk_dialogue_drain_scene_lines(sp, sec, 8);
        for (u32 i = 0; i < n; i++) osk_actors_note_speech(sp[i], sec[i], A.player.pos);
    }
    if (osk_quest_app_sys()) { /* scene headtracking (SCAX): who each scene actor looks at in the current phase */
        OskSceneLook lk[128];
        u32 ac[128], tg[128];
        u8 fc[128];
        u32 n = osk_quest_scene_looks(osk_quest_app_sys(), lk, 128);
        for (u32 i = 0; i < n; i++) { ac[i] = lk[i].actor; tg[i] = lk[i].target; fc[i] = lk[i].face; }
        osk_actors_set_scene_looks(ac, tg, fc, n);
        static double next_look_trace;
        if (n && osk_fid_time() >= next_look_trace) {
            next_look_trace = osk_fid_time() + 10.0;
            osk_trace("looks", "%u scene headtracks, %u actors looking by scene", n, osk_actors_stats()->scene_looks);
        }
    }
}

/* "Talk" over somebody the player could talk to (what CROSS does: the pick above). */
static int talk_prompt(char *out, u32 cap) {
    if (s_mount.active || osk_dialogue_active() || DR.target || A.camera.mode == OSK_CAMERA_FREE) return 0;
    f32 fwd[3], eye[3];
    osk_camera_basis(&A.camera, fwd, NULL, NULL);
    memcpy(eye, A.player.pos, sizeof eye);
    eye[2] += osk_player_eye_height(&A.player);
    OskActorPick pk;
    OskActorState as;
    const u32 ref = talk_pick(eye, fwd, &pk);
    if (!ref || !osk_actors_get(ref, &as) || as.dead || as.combat) return 0;
    OskQuestSys *qs = osk_quest_app_sys();
    const char *name = qs ? osk_quest_ref_name(qs, ref) : "";
    if (is_mountable_horse(ref, as.npc_id)) {
        snprintf(out, cap, "~ Ride\n%s", name[0] ? name : "Horse");
        return 1;
    }
    if (!name[0]) return 0;
    if (A.player.sneaking) snprintf(out, cap, "~! Pickpocket\n%s", name);
    else snprintf(out, cap, "~ Talk\n%s", name);
    return 1;
}

/* ------------------------------------------------------------------ items (I1, engine/inventory)
 * items_init(): item tables, the starting inventory (G1's iron set, equipped), world hooks (pickable refs are
 * ref-state candidates; taken refs report disabled through app_ref_state), quest item hooks (AddItem / RemoveItem /
 * GetItemCount / GetItemCount+GetGold conditions on the player). items_frame() (before combat_frame, which shows the
 * prompt): equipment -> combat stats + body meshes, consumable effects -> actor values, the activation target (loose
 * item / container along the view ray within fActivatePickLength and not behind static collision, or a corpse from
 * the actor pick; doors win, living actors are left to the talk pick), CROSS takes an item / requests the transfer
 * screen for a container or corpse (osk_app_take_loot_request), dropped piles are drawn. Optional capture script
 * (<data_root>autoloot.txt, emulator captures): see items_autoloot(). */
#define ITEMS_NOTICE_S 2.5f
#define ITEMS_HEAD_MESH "meshes/actors/character/facegendata/facegeom/skyrim.esm/0001bcd8.nif"
#define ITEMS_CA "meshes/actors/character/character assets/"
static struct {
    int ok;
    OskWorldItemTarget target;
    u32 corpse_ref, corpse_npc;
    char prompt[96], notice[64];
    u32 use_req;
    u8 last_bed_owned, unlist;
    f32 notice_t;
    u32 equip_rev, witems_rev;
    OskAppLootRequest req;
    int have_req;
    OskInput in;
    OskResMesh drop_res[OSK_WITEMS_DROPPED_MAX];
    u64 drop_key[OSK_WITEMS_DROPPED_MAX];
    u32 drop_serial[OSK_WITEMS_DROPPED_MAX], drop_body[OSK_WITEMS_DROPPED_MAX];
    f32 drop_m[OSK_WITEMS_DROPPED_MAX][12];
    u8 drop_has_m[OSK_WITEMS_DROPPED_MAX];
    u32 frame, activations;
    OskAppItemInfo info;
    f32 unarmed_damage, unarmed_reach;
    /* autoloot capture script */
    int autoloot;
    f32 auto_t, auto_next;
    u32 auto_step, auto_ref;
} IT;

static void items_request_pickpocket(u32 ref, u32 npc_id, const char *name) {
    memset(&IT.req, 0, sizeof IT.req);
    IT.req.ref = ref;
    IT.req.base = npc_id;
    IT.req.kind = OSK_CONT_KIND_CORPSE;
    IT.req.owned = 1;
    snprintf(IT.req.name, sizeof IT.req.name, "%s", name && name[0] ? name : "Target");
    IT.have_req = 1;
}

static void items_sanitize(char *s) { /* debug font: no ',' / '\'' glyphs (as engine/ui) */
    for (; *s; s++) {
        if (*s == ',') *s = '.';
        else if (*s == '\'') *s = '`';
        else if ((unsigned char)*s < 32 || (unsigned char)*s > 126) *s = ' ';
    }
}

static void items_notice(const char *what, s32 n, const char *verb) {
    if (!strcmp(verb, "Added") && !strcmp(what, "Gold")) osk_stat_add("Gold Found", n > 0 ? n : 1);
    if (osk_hud_art() && CB.ok) { /* T-HUD2: the original shows "<item> added" in the top-left message list */
        char m[96];
        if (n > 1) snprintf(m, sizeof m, "%s (%d) %s", what, (int)n, verb);
        else snprintf(m, sizeof m, "%s %s", what, verb);
        osk_hud_message(&CB.hud, m);
        return;
    }
    if (n > 1) snprintf(IT.notice, sizeof IT.notice, "%s (%d) %s", what, (int)n, verb);
    else snprintf(IT.notice, sizeof IT.notice, "%s %s", what, verb);
    items_sanitize(IT.notice);
    IT.notice_t = ITEMS_NOTICE_S;
}

static s32 items_q_count(void *u, u32 container, u32 item) {
    (void)u;
    return container == OSK_FORM_PLAYER ? osk_inv_count(osk_inv_player(), item) : -1;
}
/* What a script gives may be a list: a form list is everything in it, a levelled list one roll (Lucan's reward and most
 * others are LvlQuestReward lists). The things themselves go to `out`. */
static void items_unlist(u32 form, s32 n, u32 *seed, OskInventory *out, int depth) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const OskQuestTables *t = qs ? osk_quest_tables(qs) : NULL;
    const OskRecFlst *l = t && t->flst ? (const OskRecFlst *)osk_rec_find(t->flst, form) : NULL;
    const u32 *e = l ? osk_rec_list(t->flst, l->forms, 1) : NULL;
    if (!l) osk_loot_add_entry(form, n, seed, osk_loot_level(), out);
    for (u32 i = 0; e && depth < 4 && i < l->forms.count; i++) items_unlist(e[i], n, seed, out, depth + 1);
}
static s32 items_q_add(void *u, u32 container, u32 item, s32 n) {
    if (container != OSK_FORM_PLAYER) return -1;
    const OskQuestSys *qs = osk_quest_app_sys();
    const OskQuestTables *t = qs ? osk_quest_tables(qs) : NULL;
    if (item && osk_items_kind(item) == OSK_ITEM_NONE && (n > 0 || (t && t->flst && osk_rec_find(t->flst, item)))) {
        static u32 times;
        OskInvStack st[64];
        OskInventory got;
        u32 seed = osk_loot_seed(item) ^ (A.frame_index * 2654435761u) ^ ++times;
        s32 done = 0;
        osk_inv_init(&got, st, OSK_ARRAY_COUNT(st));
        items_unlist(item, n > 0 ? n : -n, &seed, &got, 0);
        for (u32 i = 0; i < got.n; i++)
            if (osk_items_kind(got.s[i].form) != OSK_ITEM_NONE && items_q_add(u, container, got.s[i].form, n > 0 ? got.s[i].count : -got.s[i].count) > 0) done++;
        if (done) return done;
    }
    OskItemInfo it;
    osk_items_get(item, &it);
    s32 done = n > 0 ? osk_inv_add(osk_inv_player(), item, n, 0) : osk_inv_remove(osk_inv_player(), item, -n);
    if (done > 0) items_notice(it.name, done, n > 0 ? "Added" : "Removed");
    OSK_LOGI("items: script %s %d x %08x (%s) -> player", n > 0 ? "AddItem" : "RemoveItem", (int)(n > 0 ? n : -n),
             (unsigned)item, it.name);
    return done;
}
/* issue #29: what a levelled list gives `count` times at the player's level; -1 = it is none */
static int items_q_roll(void *u, u32 list, s32 count, u32 *form, s32 *n, u32 cap) {
    (void)u;
    if (!osk_items_is_list(list)) return -1;
    static u32 rolled;
    u32 seed = osk_loot_seed(list ^ (u32)(app_game_days_now() * 86400.f) ^ ++rolled * 2654435761u), k = 0;
    OskInvStack st[32];
    OskInventory got;
    osk_inv_init(&got, st, OSK_ARRAY_COUNT(st));
    osk_loot_resolve_lvli(list, count, &seed, osk_loot_level(), &got);
    for (; k < got.n && k < cap; k++) form[k] = st[k].form, n[k] = st[k].count;
    OSK_LOGI("items: levelled list %08x x%d at level %u gives %u: %08x x%d", (unsigned)list, (int)count, (unsigned)osk_loot_level(), k,
             k ? (unsigned)form[0] : 0u, k ? (int)n[0] : 0);
    return (int)k;
}
/* T-INTROVIS: Actor.EquipItem / UnequipItem and RemoveAllItems on the player (MQ101: prisoner rags) */
static u32 app_item_target_ref(void) { return IT.target.ref; }
static int items_q_equip(void *u, u32 actor, u32 item, int on) {
    (void)u;
    if (actor != OSK_FORM_PLAYER) return 0;
    if (on && osk_inv_count(osk_inv_player(), item) <= 0) osk_inv_add(osk_inv_player(), item, 1, 0);
    OskResult r = osk_inv_equip(item, on);
    OSK_LOGI("items: script %s %08x -> player (%d)", on ? "EquipItem" : "UnequipItem", (unsigned)item, (int)r);
    return 1;
}
static int items_q_equipped(void *u, u32 actor, u32 item) {
    (void)u;
    return actor == OSK_FORM_PLAYER ? osk_inv_is_equipped(item) : -1;
}
/* GetEquippedItemType codes: 0 fists, 1 sword, 2 dagger, 3 war axe, 4 mace, 5 greatsword, 6 battleaxe / warhammer,
 * 7 bow, 8 staff, 9 spell, 10 shield, 11 torch, 12 crossbow (WEAP DNAM animation type 9 = crossbow -> 12) */
static int items_q_equipped_type(void *u, u32 actor, int hand) {
    (void)u;
    if (actor != OSK_FORM_PLAYER) return -1;
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    if (hand == 0) return es.shield ? 10 : 0; /* left hand: the shield (spells / torches in the left hand: not kept) */
    if (!es.weapon || !CB.weap.ok) return 0;
    OskRecWeap w;
    if (!osk_rec_lookup_row(&CB.weap, osk_item_base(es.weapon), &w, sizeof w)) return 0;
    return w.anim_type == 9 ? 12 : w.anim_type <= 8 ? (int)w.anim_type : 0;
}
static int items_q_remove_all(void *u, u32 container, u32 transfer_to, int remove_quest) {
    (void)u;
    if (container != OSK_FORM_PLAYER) return 0;
    OskInventory *inv = osk_inv_player();
    /* akTransferTo a container: the things go into it, as in the game (MQ201: the player's gear waits in
     * MQ201PlayerGearContainer while they are at Elenwen's party; it used to be thrown away, all 395 of them) */
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 tb = transfer_to && qs ? osk_quest_ref_base(qs, transfer_to) : 0;
    OskInventory *to = tb && osk_items_is_container(tb) ? osk_loot_open(transfer_to, tb, OSK_CONT_KIND_CONTAINER) : NULL;
    u32 removed = 0, kept = 0;
    for (int i = (int)inv->n - 1; i >= 0; i--) {
        if (!remove_quest && osk_inv_quest_item(&inv->s[i])) continue;
        const s32 n = inv->s[i].count;
        const s32 moved = to ? osk_inv_transfer(inv, (u32)i, n, to, 0) : 0;
        kept += (u32)(moved > 0 ? moved : 0);
        removed += (u32)(moved > 0 ? moved : 0);
        if (!to && (u32)i < inv->n) removed += (u32)osk_inv_remove_at(inv, (u32)i, n);
        else if (to && moved < n) OSK_LOGW("items: %08x does not fit into %08x; the player keeps it", (unsigned)inv->s[i].form, (unsigned)transfer_to);
    }
    if (to) osk_loot_touch(transfer_to);
    OSK_LOGI("items: script RemoveAllItems player -> %08x: %u items, %u of them into it", (unsigned)transfer_to, (unsigned)removed,
             (unsigned)kept);
    return 1;
}
static int items_candidate(void *u, const OskCellRef *r) { (void)u; return osk_witems_ref_candidate(r); }
/* the quest system's item hooks (I1). T-INTROVIS: also after New Game re-creates the quest system -- without this the
 * intro's AddItem / RemoveAllItems / EquipItem on the player never reached the inventory. */
static u32 items_q_equipped_weapon(void *u, u32 actor, int left_hand) {
    (void)u;
    if (actor != OSK_FORM_PLAYER) return 0;
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    return left_hand ? es.offhand_weapon : es.weapon;
}
static void items_quest_hook(OskQuestSys *qs) {
    if (!qs) return;
    OskQuestItemFns f = {items_q_count, items_q_add, NULL, items_q_equip, items_q_remove_all, items_q_equipped, items_q_equipped_type, items_q_equipped_weapon, items_q_roll};
    osk_quest_sys_set_item_fns(qs, &f);
}

static u64 items_iron_fallback(u32 form) { /* G1 meshes when the ARMA rows are unavailable */
    switch (form) {
    case 0x00012E49u: return osk_path_key("meshes/armor/iron/male/cuirasslight_1.nif");
    case 0x00012E46u: return osk_path_key("meshes/armor/iron/male/gauntlets_1.nif");
    case 0x00012E4Bu: return osk_path_key("meshes/armor/iron/male/boots_1.nif");
    case 0x00012E4Du: return osk_path_key("meshes/armor/iron/male/helmet.nif");
    default: return 0;
    }
}

static int items_mesh_exists(u64 k) { return k && osk_assets_find(k, NULL) != NULL; }

/* The mesh of a worn thing on one of that race and sex: a woman's, else the man's. 0 = there is none. */
static u64 items_worn_mesh(u32 form, u32 race, int female, int first) {
    char path[220];
    for (int sx = female ? 1 : 0; sx >= 0; sx--)
        if (osk_items_armor_path(form, race, sx, first, path, sizeof path) && items_mesh_exists(osk_path_key(path)))
            return app_chargen_worn(path, osk_path_key(path));
    return 0;
}
static u64 items_bare_mesh(const char *a, const char *b, const char *c) { /* the first there is */
    const char *const p[3] = {a, b, c};
    for (u32 i = 0; i < 3; i++)
        if (p[i] && items_mesh_exists(osk_path_key(p[i]))) return app_chargen_worn(p[i], osk_path_key(p[i]));
    return 0;
}

/* Body meshes for the worn set: armour models that exist in the mounted paks, naked body parts for uncovered
 * body/hands/feet slots, the FaceGen head; 1st person: the cuirass's 1stperson model (else bare arms) + gauntlets. */
static void items_body_equipment(const OskInvEquipStats *es) {
    OskBodyEquip be;
    memset(&be, 0, sizeof be);
    u32 covered = 0, cuirass = 0, gauntlets = 0;
    const OskCgLook *look = osk_app_player_look();
    const u32 race = look ? look->race : 0x00013746u;
    const int female = look && look->female;
    app_chargen_worn_begin();
    for (u32 i = 0; i < es->worn_count && be.count_3rd < 6; i++) {
        OskItemInfo it;
        osk_items_get(es->worn[i], &it);
        /* T-CHARGEN: the race menu shows the bare head (helmets/hoods/circlets come back when it closes) */
        if (osk_app_race_menu_open() && (it.biped & 0x1003u)) continue;
        u64 k = items_worn_mesh(es->worn[i], race, female, 0);
        if (!k && items_mesh_exists(items_iron_fallback(es->worn[i]))) k = items_iron_fallback(es->worn[i]);
        if (!k) {
            OSK_LOGW("items: no body mesh for %s (%08x): slot shows the body", it.name, (unsigned)es->worn[i]);
            continue;
        }
        be.meshes_3rd[be.count_3rd++] = k;
        u32 b = it.biped ? it.biped : (es->worn[i] == 0x00012E49u ? 4u : es->worn[i] == 0x00012E46u ? 8u : es->worn[i] == 0x00012E4Bu ? 0x80u : 1u);
        covered |= b;
        if (b & 4u) cuirass = es->worn[i];
        if (b & 8u) gauntlets = es->worn[i];
    }
    /* T-CHARGEN: the player's look (race skin + morphed head parts) when one is set, else the default Nord */
    if (!app_chargen_body(be.meshes_3rd, &be.count_3rd, 16, covered)) {
        if (!(covered & 4u)) be.meshes_3rd[be.count_3rd++] = osk_path_key(ITEMS_CA "malebody_1.nif");
        if (!(covered & 8u) && be.count_3rd < 7) be.meshes_3rd[be.count_3rd++] = osk_path_key(ITEMS_CA "malehands_1.nif");
        if (!(covered & 0x80u) && be.count_3rd < 7) be.meshes_3rd[be.count_3rd++] = osk_path_key(ITEMS_CA "malefeet_1.nif");
        be.meshes_3rd[be.count_3rd++] = osk_path_key(ITEMS_HEAD_MESH);
    }
    const int beast = race == 0x00013740u || race == 0x00013745u;
    if (beast) { /* issue 4: the tail's bones (the clips stay the human rig's) */
        u32 ns = 0;
        if (female) be.skeletons_3rd[ns++] = osk_path_key("meshes/actors/character/character assets female/skeletonbeast_female.hkx");
        be.skeletons_3rd[ns] = osk_path_key("meshes/actors/character/character assets/skeletonbeast.hkx");
    }
    u64 k1 =cuirass ? items_worn_mesh(cuirass, race, female, 1) : 0;
    if (!k1 && cuirass == 0x00012E49u) k1 = osk_path_key("meshes/armor/iron/male/1stpersoncuirasslight_1.nif");
    if (!k1) k1 = items_bare_mesh(female ? ITEMS_CA "1stpersonfemalebody_1.nif" : NULL, ITEMS_CA "1stpersonmalebody_1.nif", NULL);
    be.meshes_1st[be.count_1st++] = k1;
    u64 kh = gauntlets ? items_worn_mesh(gauntlets, race, female, 0) : 0;
    if (!kh && gauntlets) kh = items_iron_fallback(gauntlets);
    if (!kh) kh = items_bare_mesh(beast ? (female ? ITEMS_CA "1stpersonfemalehandsargonian_1.nif" : ITEMS_CA "1stpersonmalehandsargonian_1.nif") : NULL,
                                  female ? ITEMS_CA "1stpersonfemalehands_1.nif" : NULL, ITEMS_CA "1stpersonmalehands_1.nif");
    be.meshes_1st[be.count_1st++] = kh;
    OskItemInfo w, sh;
    if (es->weapon && osk_items_get(es->weapon, &w) && items_mesh_exists(w.model_key)) be.weapon_key = w.model_key;
    else if (es->weapon == 0x00012EB7u) be.weapon_key = osk_path_key("meshes/weapons/iron/longsword.nif");
    be.weapon_anim = es->weapon ? es->weapon_anim : 0;
    if (es->weapon_anim == 7 && es->ammo) {
        OskItemInfo am;
        if (osk_items_get(es->ammo, &am) && items_mesh_exists(am.model_key)) be.quiver_key = am.model_key;
        be.arrow_key = CB.arrow_mesh;
    }
    if (es->shield && osk_items_get(es->shield, &sh) && items_mesh_exists(sh.model_key)) be.shield_key = sh.model_key;
    else if (es->shield == 0x00012EB6u) be.shield_key = osk_path_key("meshes/armor/iron/shield.nif");
    osk_body_set_equipment(&be);
    app_chargen_worn_end();
}

/* T-CHARGEN: re-applies the worn set to the body (the player's look changed). */
void osk_app_refresh_body(void) {
    f32 h = app_chargen_height();
    const OskCgLook *lk = osk_app_player_look();
    if (lk && lk->race && fabsf(h - 1.f) < 1e-4f) {
        OskCgRaceStats rs;
        if (osk_chargen_race_stats(lk->race, &rs)) h = rs.height[lk->female ? 1 : 0];
    }
    osk_player_set_height_scale(&A.player, h);
    if (CB.ok) cb_apply_skills();
    if (!IT.ok) return;
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    items_body_equipment(&es);
}

/* With a bow in hand and no arrows chosen, the best there are. */
static void items_pick_ammo(OskInvEquipStats *es) {
    if (es->weapon_anim != 7 || !es->weapon || es->ammo) return;
    const OskInventory *inv = osk_inv_player();
    u32 best = 0;
    f32 dmg = 0.f;
    for (u32 i = 0; i < inv->n; i++) {
        if (inv->s[i].kind != OSK_ITEM_AMMO || inv->s[i].count <= 0) continue;
        OskItemInfo it;
        osk_items_get(inv->s[i].form, &it);
        if (!(it.flags & 2u) && it.name[0] && (!best || it.damage > dmg)) best = inv->s[i].form, dmg = it.damage;
    }
    if (!best || osk_inv_equip(best, 1) != OSK_OK) return;
    osk_inv_equip_stats(es);
}
static void items_apply_equipment(void);
static void items_next_ammo(void) { items_apply_equipment(); }

/* What came off since the last look: OnObjectUnequipped / OnUnequipped. `quiet`: a game was loaded, nothing came off. */
static void items_taken_off(const OskInvEquipStats *es, int quiet) {
    static u32 on[OSK_INV_WORN_MAX + 3], non;
    u32 now[OSK_INV_WORN_MAX + 3], n = 0;
    if (es->weapon) now[n++] = es->weapon;
    if (es->offhand_weapon && es->offhand_weapon != es->weapon) now[n++] = es->offhand_weapon;
    if (es->shield) now[n++] = es->shield;
    for (u32 i = 0; i < es->worn_count && i < OSK_INV_WORN_MAX; i++) now[n++] = es->worn[i];
    OskQuestSys *qs = osk_quest_app_sys();
    for (u32 i = 0; i < non && qs && !quiet; i++) {
        u32 k = 0;
        while (k < n && now[k] != on[i]) k++;
        if (k == n) osk_quest_object_unequipped(qs, 0x14u, osk_item_base(on[i]), 0);
    }
    memcpy(on, now, n * sizeof *now), non = n;
}
static void items_apply_equipment(void) {
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    items_taken_off(&es, !IT.equip_rev);
    items_pick_ammo(&es);
    IT.equip_rev = es.revision;
    if (!CB.ok) return;
    OskPlayerCombat *pc = &CB.pc;
    CB.weapon_ench = 0;
    CB.staff_ench = 0;
    CB.weapon_stagger = CB.offhand_stagger = es.weapon ? 0.f : 1.f;
    pc->weapon.crit_damage = 0.f, pc->weapon.crit_exact = 0;
    CB.weapon_skill_av = es.weapon ? OSK_AV_ONE_HANDED : -1; /* T-SKILLS: unarmed trains nothing (LE) */
    if (es.weapon && CB.weap.ok) { /* T-HUD2: right-hand charge meter for an enchanted weapon (WEAP EITM) */
        OskRecWeap w;
        if (osk_rec_lookup_row(&CB.weap, osk_item_base(es.weapon), &w, sizeof w)) {
            CB.weapon_stagger = w.stagger;
            pc->weapon.crit_damage = (f32)w.crit_damage, pc->weapon.crit_exact = 1; /* CRDT; how often is the perks' to say */
            if (w.enchantment) CB.weapon_ench = 1;
            if (w.anim_type == 8) CB.staff_ench = w.enchantment;
            if (osk_av_is_skill(w.skill)) CB.weapon_skill_av = (s8)w.skill; /* T-SKILLS: DNAM skill (6 / 7 / 8) */
        }
    }
    { /* T-SKILLS: worn armour trains Heavy or Light Armor (the type most worn pieces have; clothing trains nothing) */
        u32 heavy = 0, light = 0;
        for (u32 i = 0; i < es.worn_count && i < 8 && CB.armo.ok; i++) {
            OskRecArmo a;
            if (!osk_rec_lookup_row(&CB.armo, osk_item_base(es.worn[i]), &a, sizeof a) || a.armor_rating <= 0.f) continue;
            heavy += a.armor_type == 1;
            light += a.armor_type == 0;
        }
        CB.armor_skill_av = heavy || light ? (s8)(heavy >= light ? OSK_AV_HEAVY_ARMOR : OSK_AV_LIGHT_ARMOR) : -1;
    }
    if (es.weapon) {
        pc->weapon.weapon_damage = es.weapon_damage;
        pc->weapon_weight = es.weapon_weight;
        pc->weapon_reach = es.weapon_reach;
    } else { /* unarmed: race unarmed damage / reach */
        pc->weapon.weapon_damage = IT.unarmed_damage;
        pc->weapon_weight = 0.f;
        pc->weapon_reach = IT.unarmed_reach;
    }
    CB.weapon_anim = es.weapon ? es.weapon_anim : 0;
    CB.weapon_form = es.weapon, CB.shield_form = es.shield;
    { /* a staff casts its enchantment from its charge (OnSpellCast as it does: the Staff of Magnus on the Eye, MG08) */
        u32 left = 0;
        OskRecWeap ow;
        if (es.offhand_weapon && CB.weap.ok && osk_rec_lookup_row(&CB.weap, osk_item_base(es.offhand_weapon), &ow, sizeof ow) && ow.anim_type == 8)
            left = ow.enchantment;
        app_magic_set_staff(1, CB.staff_ench ? es.weapon : 0u, CB.staff_ench);
        app_magic_set_staff(0, left ? es.offhand_weapon : 0u, left);
    }
    /* Wire dual-wielding offhand weapon state into OskPlayerCombat. */
    CB.offhand_form = es.dual_wield ? es.offhand_weapon : 0u;
    CB.offhand_anim = es.dual_wield ? es.offhand_anim : 0u;
    CB.offhand_skill_av = es.dual_wield ? OSK_AV_ONE_HANDED : -1;
    pc->dual_wield = (u8)(es.dual_wield && es.offhand_weapon != 0);
    if (pc->dual_wield) {
        f32 offhand_crit = -1.f;
        if (CB.weap.ok) {
            OskRecWeap ow;
            const int have = osk_rec_lookup_row(&CB.weap, osk_item_base(es.offhand_weapon), &ow, sizeof ow);
            if (have && osk_av_is_skill(ow.skill)) CB.offhand_skill_av = (s8)ow.skill;
            CB.offhand_stagger = have ? ow.stagger : 0.f;
            offhand_crit = have ? (f32)ow.crit_damage : -1.f;
        }
        memset(&pc->offhand_weapon, 0, sizeof pc->offhand_weapon);
        if (offhand_crit >= 0.f) pc->offhand_weapon.crit_damage = offhand_crit, pc->offhand_weapon.crit_exact = 1;
        pc->offhand_weapon.weapon_damage = es.offhand_damage > 0.f ? es.offhand_damage : es.weapon_damage;
        pc->offhand_weight = es.offhand_weight;
        pc->offhand_reach = es.offhand_reach > 0.f ? es.offhand_reach : 1.f;
        pc->offhand_speed = es.offhand_speed > 0.f ? es.offhand_speed : 1.f;
    } else {
        memset(&pc->offhand_weapon, 0, sizeof pc->offhand_weapon);
        pc->offhand_weight = 0.f;
        pc->offhand_reach = 0.f;
        pc->offhand_speed = 1.f;
    }
    pc->ranged = CB.weapon_anim == 7;
    pc->speed = !es.weapon || es.weapon_speed <= 0.f ? 1.f : es.weapon_speed * (CB.weapon_anim == 5 || CB.weapon_anim == 6 ? 1.5f : 1.f); /* fWeaponTwoHandedAnimationSpeedMult */
    if (!pc->ranged && osk_pcombat_drawing(pc)) pc->action = OSK_BODY_ACT_NONE;
    cb_arrow_look(pc->ranged ? es.ammo : 0);
    CB.ammo_damage = es.ammo_damage;
    CB.raw_armor_rating = es.armor_rating;
    pc->def.armor_rating = es.armor_rating;
    pc->def.armor_pieces = es.armor_pieces;
    pc->def.shield = es.shield != 0;
    pc->equip_weight = es.equip_weight;
    cb_apply_skills(); /* T-SKILLS: weapon skill, armor skill scaling, and combat/armor/regen perks */
    items_body_equipment(&es);
    OSK_LOGI("items: equipment weapon %08x dmg %.0f reach %.2f | armour %.0f (%u pcs, %.0f%% reduction) shield %08x | "
             "equip weight %.1f", (unsigned)es.weapon, (double)pc->weapon.weapon_damage, (double)pc->weapon_reach,
             (double)es.armor_rating, es.armor_pieces,
             (double)(100.f * osk_combat_armor_reduction(es.armor_rating, es.armor_pieces, &CB.gmst)), (unsigned)es.shield,
             (double)es.equip_weight);
}

static void items_autoloot_load(void) {
    char path[512];
    OskFile f;
    snprintf(path, sizeof path, "%sautoloot.txt", A.cfg.data_root);
    if (osk_file_open(&f, path) != OSK_OK) return;
    char buf[32] = {0};
    s64 n = osk_file_read_at(&f, 0, buf, sizeof buf - 1);
    osk_file_close(&f);
    IT.autoloot = 1;
    IT.auto_next = 6.f;
    if (n > 0 && strstr(buf, "corpse")) IT.auto_step = 6; /* "corpse": only the corpse step (with autocombat) */
    OSK_LOGI("items: autoloot capture script on%s", IT.auto_step ? " (corpse only)" : "");
}

void osk_app_items_autoloot(int on) {
    IT.autoloot = on;
    IT.auto_t = 0.f, IT.auto_next = 6.f, IT.auto_step = 0;
    OSK_LOGI("items: autoloot capture script %s", on ? "on" : "off");
}

static u8 use_kind(u32 base) {
    if (!base) return 0;
    OskRecFurn f;
    OskRecHarvest h;
    const OskRecLookup *th = ui_tab("UHRV");
    if (th && osk_rec_lookup_row(th, base, &h, sizeof h)) {
        /* paks from before the flag: a levelled list (gold) is what the coin purses give and no plant does */
        const int old = th->hdr.row_size < sizeof h;
        return h.flags & OSK_HARVESTF_GONE || (old && osk_items_kind(h.item) == OSK_ITEM_NONE) ? OSK_WUSE_PICKUP : OSK_WUSE_PLANT;
    }
    const OskRecLookup *tf = ui_tab("UFRN");
    if (!tf || !osk_rec_lookup_row(tf, base, &f, sizeof f)) return 0;
    return f.sleep ? OSK_WUSE_BED : OSK_WUSE_BENCH;
}
static int use_harvest(const OskWorldItemTarget *t) {
    return t->type == OSK_WTARGET_USE && (t->kind == OSK_WUSE_PLANT || t->kind == OSK_WUSE_PICKUP);
}
/* Somebody else's: its own owner, or the owner of the cell it is in. */
static int is_owned(u32 ref, u32 cell) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskRecOwn o = {0};
    if (!osk_quest_owner(qs, ref, &o.owner) && !ui_row("UOWN", ref, &o, sizeof o) && !osk_quest_owner(qs, cell, &o.owner) &&
        !ui_row("UOWN", cell, &o, sizeof o))
        return 0;
    if (!o.owner || o.owner == 7u) return 0; /* nobody, the player */
    return !(qs && osk_quest_in_faction(qs, 0x14u, o.owner));
}

/* what quests gave the actor (its aliases' items), and what scripts put in */
static void loot_extra(u32 ref, OskInventory *inv, u32 *seed) {
    OskQuestSys *qs = osk_quest_app_sys();
    const OskRecLookup *t = ui_tab("UALI");
    if (!qs || !ref || ref == 0x14u) return;
    OskRecAliasItem a;
    for (u32 i = 0; t && t->ok && i < t->hdr.count; i++)
        if (osk_rec_lookup_row_at(t, i, &a, sizeof a) && osk_quest_alias_ref(qs, a.quest, a.alias) == ref)
            items_unlist(a.item, (s32)a.count, seed, inv, 0);
    u32 item[32];
    s32 count[32];
    const u32 n = osk_quest_held_items(qs, ref, item, count, 32);
    for (u32 i = 0; i < n; i++) {
        if (count[i] > 0) items_unlist(item[i], count[i], seed, inv, 0);
        else osk_inv_remove(inv, item[i], -count[i]);
    }
}
static f32 app_loot_global(u32 glob) {
    OskQuestSys *qs = osk_quest_app_sys();
    return qs ? osk_quest_global(qs, glob) : 0.f;
}

static void app_on_trade(s32 gold_value, int is_buy) {
    (void)is_buy;
    app_skills_action(OSK_SKA_BARTER, (f32)(gold_value > 0 ? gold_value : 1));
    osk_stat_add("Barters", 1);
}

static void app_on_pickpocket(u32 target_ref, int success, u32 item_form, s32 count, s32 item_value) {
    (void)item_form;
    if (success) {
        const f32 base_val = (f32)(item_value > 0 ? item_value : 10);
        app_skills_use(OSK_AV_PICKPOCKET, base_val);
        osk_stat_add("Items Pickpocketed", count > 0 ? count : 1);
        return;
    }
    const OskHold hold = app_current_hold();
    app_crime_report_witnessed(hold, OSK_CRIME_PICKPOCKET, 0, target_ref);
    OskCombatant *tc = target_ref ? osk_combatant_get(target_ref) : NULL;
    if (tc && !(tc->flags & OSK_CBT_F_DEAD)) cb_angers(tc);
}

/* sold, given or dropped (to 0): the quests hear of it */
static void app_item_left(u32 form, s32 count, u32 to) {
    osk_quest_item_left(osk_quest_app_sys(), osk_item_base(form), count, to);
    OSK_LOGI("items: %08x x%d left the player, to %08x", (unsigned)form, (int)count, (unsigned)to);
}
static int app_quest_item(u32 base) { return osk_quest_item_is_quest_object(osk_quest_app_sys(), OSK_FORM_PLAYER, base); }

static void items_init(void) {
    memset(&IT, 0, sizeof IT);
    osk_loot_set_extra(loot_extra);
    osk_loot_set_global_fn(app_loot_global);
    osk_inv_set_perk_fn(osk_app_has_perk);
    osk_inv_set_quest_item_fn(app_quest_item);
    osk_inv_set_left_fn(app_item_left);
    osk_inv_set_skill_fn(app_skill_value);
    osk_inv_set_charge_fn(osk_quest_app_enchant_amount);
    app_magic_set_soul_capture_fn(osk_inv_soul_trap_capture);
    osk_ui_set_trade_cb(app_on_trade);
    osk_ui_set_pickpocket_cb(app_on_pickpocket);
    const char *const warm[] = {"UFRN", "UHRV", "UOWN", "ULCK", "UNAM", "UALI", "DAUT", "STRU"}; /* read now, not in a frame */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(warm); i++) ui_tab(warm[i]);
    osk_witems_set_use_fn(use_kind);
    osk_items_set_npc_look_fn(osk_actors_npc_look);
    osk_items_set_npc_carries_fn(osk_actors_npc_carries);
    osk_items_init();
    osk_witems_reset();
    osk_inv_player_reset();
    IT.unarmed_damage = 4.f;
    IT.unarmed_reach = 0.7f;
    if (CB.ok) {
        OskRecRace r;
        if (osk_rec_lookup_row(&CB.race, CB_FORM_NORD_RACE, &r, sizeof r)) {
            if (r.unarmed_damage > 0.f) IT.unarmed_damage = r.unarmed_damage;
            if (r.unarmed_reach > 0.f) IT.unarmed_reach = r.unarmed_reach;
        }
    }
    osk_world_set_ref_state_fn(app_ref_state, NULL); /* also without quests: taken refs must disappear */
    osk_world_set_ref_gen_fn(app_ref_gen, NULL);
    osk_world_set_ref_candidate_fn(items_candidate, NULL);
    osk_world_set_sun_probe(sun_probe_at);
    { /* Legacy ShadowForge capsule stencil shadows: OFF by default (replaced by real-time directional shadow map);
       * opt in with body_shadows.txt / OSK_BODY_SHADOWS = 1. */
        char sw[16];
        const int on = app_toggle_str("body_shadows.txt", "OSK_BODY_SHADOWS", sw, sizeof sw) && sw[0] == '1';
        osk_mover_shadows_set(on);
    }
    OskQuestSys *qs = osk_quest_app_sys();
    items_quest_hook(qs);
    IT.ok = 1;
    hazards_read();
    if (s_auto_weapon) {
        osk_inv_add(osk_inv_player(), s_auto_weapon, 1, 0);
        osk_inv_add(osk_inv_player(), 0x0001397Du, 60, 0); /* iron arrows */
        osk_inv_equip(s_auto_weapon, 1);
    }
    items_apply_equipment();
    items_autoloot_load();
    OskItemDbStats ds;
    osk_items_stats(&ds);
    OSK_LOGI("items: %u stacks carried (%.1f weight), %u record tables, static storage %u KB", (unsigned)osk_inv_player()->n,
             (double)osk_inv_weight(osk_inv_player()), ds.tables, osk_inventory_static_bytes() >> 10);
}

static void items_shutdown(void) {
    if (!IT.ok) return;
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++)
        if (IT.drop_res[i]) osk_res_release(IT.drop_res[i]);
    if (osk_quest_app_sys()) osk_quest_sys_set_item_fns(osk_quest_app_sys(), NULL);
    osk_world_set_ref_candidate_fn(NULL, NULL);
    osk_items_shutdown();
    memset(&IT, 0, sizeof IT);
}

/* Activation target for this frame (none while a door is targeted, in transitions, free camera, dialogue, dead). */
static void spl_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 wall, OskWorldItemTarget *out);
static void items_target(const OskFrameView *v) {
    memset(&IT.target, 0, sizeof IT.target);
    IT.corpse_ref = IT.corpse_npc = 0;
    if (DR.target || DR.phase != OSK_APP_TRANSITION_NONE || A.camera.mode == OSK_CAMERA_FREE || osk_dialogue_active() ||
        (CB.ok && CB.pc.dead))
        return;
    f32 fwd[3], eye[3];
    aim_ray(v, fwd, eye);
    f32 reach = A.settings.activate_length;
    OskRayHit hit;
    f32 occluder = osk_collision_raycast(A.col, eye, fwd, reach + 64.f, &hit) ? hit.distance : 1e9f;
    osk_witems_pick(eye, fwd, reach, occluder, &IT.target);
    spl_pick(eye, fwd, reach, occluder, &IT.target);
    if (IT.target.ref && parent_only(IT.target.ref)) memset(&IT.target, 0, sizeof IT.target);
    if (IT.target.type == OSK_WTARGET_ITEM || IT.target.type == OSK_WTARGET_CONTAINER || (IT.target.type == OSK_WTARGET_USE && IT.target.kind != OSK_WUSE_BENCH))
        IT.target.owned = (u8)is_owned(IT.target.ref, IT.target.cell);
    OskActorPick pk;
    u32 ref = osk_actors_pick(eye, fwd, reach, OSK_ACTOR_PICK_DEAD, &pk);
    if (ref && osk_actors_is_dead(ref) && pk.dist <= occluder + 16.f &&
        (IT.target.type == OSK_WTARGET_NONE || pk.dist < IT.target.dist)) {
        memset(&IT.target, 0, sizeof IT.target);
        IT.target.type = OSK_WTARGET_CORPSE;
        IT.target.ref = ref;
        IT.target.base = pk.npc_id;
        IT.target.dist = pk.dist;
        memcpy(IT.target.pos, pk.pos, sizeof IT.target.pos);
    }
}

static void items_target_name(const OskWorldItemTarget *t, char *out, u32 cap) {
    out[0] = 0;
    if (t->type == OSK_WTARGET_CONTAINER) osk_items_container_info(t->base, out, cap, NULL);
    else if (t->type == OSK_WTARGET_USE) form_name(t->base, out, cap);
    else if (t->type == OSK_WTARGET_CORPSE) {
        if (!app_person_name(t->ref, t->base, out, cap)) snprintf(out, cap, "Body");
    } else {
        OskItemInfo it;
        osk_items_get(t->base, &it);
        snprintf(out, cap, "%s", it.name);
    }
    if (!out[0]) snprintf(out, cap, t->type == OSK_WTARGET_CONTAINER ? "Container" : t->type == OSK_WTARGET_USE ? "Bed" : "Item");
    items_sanitize(out);
}

static OskWorldItemTarget s_book; /* the book in the world that is being read */
static int s_read;
static int readable(const OskWorldItemTarget *t) {
    return s_lock_ui && t->type == OSK_WTARGET_ITEM && osk_items_kind(t->base) == OSK_ITEM_BOOK;
}
static int take_item(const OskWorldItemTarget *t, const char *name) {
    u64 t0 = osk_time_us();
    s32 n = osk_witems_take(t);
    u32 us = (u32)(osk_time_us() - t0);
    if (n <= 0) { items_notice("Inventory full:", 0, name); return 0; }
    items_notice(name, n, "Added");
    osk_app_item_sound(t->base, 1);
    u32 started = 0;
    if (t->type == OSK_WTARGET_ITEM && t->owned) {
        OskItemInfo it;
        osk_items_get(t->base, &it);
        osk_stat_add("Items Stolen", n);
        if (CB.ok && (!A.player.sneaking || CB.detection >= 0.5f)) {
            const u32 val = (u32)((it.value > 0 ? it.value : 1) * (n > 0 ? n : 1));
            app_crime_report_witnessed(app_current_hold(), OSK_CRIME_THEFT, val, 0u);
        }
    }
    if (osk_quest_app_sys()) /* (a dropped pile too: ref 0) */
        started = osk_quest_item_taken(osk_quest_app_sys(), t->type == OSK_WTARGET_ITEM ? t->ref : 0, t->base, n, 0, t->owned ? 1 : 4); /* T-QUEST2: + OnContainerChanged / OnItemAdded */
    OSK_LOGI("items: took %s x%d (ref %08x base %08x) in %u us, %u quests started; carrying %u stacks %.1f weight",
             name, (int)n, (unsigned)t->ref, (unsigned)t->base, us, started, (unsigned)osk_inv_player()->n,
             (double)osk_inv_weight(osk_inv_player()));
    return 1;
}
int osk_app_take_book_request(u32 *form, u32 *ref, int *take, int *steal) {
    OskRecBook b;
    if (!s_read) return 0;
    s_read = 0;
    *form = s_book.base, *ref = s_book.ref, *steal = s_book.owned;
    *take = !(ui_row("BOOK", s_book.base, &b, sizeof b) && b.flags & 2);
    if (!book_read(s_book.base, s_book.ref)) return 0;
    return 1;
}
void osk_app_take_book(u32 ref) {
    char name[48];
    if (s_book.ref != ref || !ref) return;
    items_target_name(&s_book, name, sizeof name);
    take_item(&s_book, name);
    s_book.ref = 0;
}

static void items_activate(void) {
    const OskWorldItemTarget *t = &IT.target;
    char name[48];
    items_target_name(t, name, sizeof name);
    IT.activations++;
    if (t->type == OSK_WTARGET_ITEM || t->type == OSK_WTARGET_DROPPED) {
        /* T-QUEST8: taking it activates it (OnActivate on the item: DA16's soul gem); a script may have blocked that */
        if (t->type == OSK_WTARGET_ITEM && osk_quest_app_sys() && !osk_quest_activate(osk_quest_app_sys(), t->ref, 0x14u)) return;
        if (readable(t)) s_book = *t, s_read = 1;
        else take_item(t, name);
        return;
    }
    if (t->type == OSK_WTARGET_CONTAINER) {
        const u32 lv = ref_lock(t->ref);
        if (lv && !unlock(t->ref, lv)) return;
    }
    /* T-QUEST6: OnActivate / OnOpen on the container's scripts; T-QUEST8: a body's too (DA05, DA11), and a block holds */
    if (osk_quest_app_sys() && !osk_quest_activate(osk_quest_app_sys(), t->ref, 0x14u)) return;
    if (t->type == OSK_WTARGET_USE) {
        if (use_harvest(t)) {
            OskRecHarvest h;
            OskInvStack st[8];
            OskInventory got;
            u32 seed = osk_loot_seed(t->ref);
            osk_inv_init(&got, st, 8);
            if (!ui_row("UHRV", t->base, &h, sizeof h)) return;
            osk_loot_add_entry(h.item, 1, &seed, osk_loot_level(), &got);
            osk_witems_set_taken(t->ref, 1);
            for (u32 i = 0; i < got.n; i++) {
                OskItemInfo it;
                osk_items_get(got.s[i].form, &it);
                osk_inv_add(osk_inv_player(), got.s[i].form, got.s[i].count, t->owned ? OSK_INVF_STOLEN : 0);
                osk_app_item_acquired(got.s[i].form, got.s[i].count, 0, t->owned);
                items_notice(it.name, got.s[i].count, "Added");
                osk_app_item_sound(got.s[i].form, 1);
            }
            osk_stat_add("Ingredients Harvested", 1);
        } else if (app_in_jail() && ui_row("UFRN", t->base, &(OskRecFurn){0}, sizeof(OskRecFurn))) {
            static const char *const btns[2] = {"Yes", "No"};
            osk_ui_box("Sleep in this bed and serve your sentence?", btns, 2, app_jail_bed_choice, NULL);
            osk_app_pause(1);
        } else if (t->owned) {
            OskRecFurn fu;
            if (ui_row("UFRN", t->base, &fu, sizeof fu) && fu.sleep) osk_app_message("You cannot sleep in an owned bed.");
            else {
                IT.last_bed_owned = (u8)(DR.interior != 0);
                IT.use_req = t->base;
            }
        } else {
            IT.last_bed_owned = (u8)(DR.interior != 0);
            IT.use_req = t->base;
        }
        return;
    }
    osk_ui_set_pickpocket(0, 0, 0, 0, 0);
    memset(&IT.req, 0, sizeof IT.req);
    IT.req.ref = t->ref;
    IT.req.base = t->base;
    IT.req.kind = t->type == OSK_WTARGET_CORPSE ? OSK_CONT_KIND_CORPSE : OSK_CONT_KIND_CONTAINER;
    IT.req.owned = t->owned;
    snprintf(IT.req.name, sizeof IT.req.name, "%s", name);
    IT.req.auto_close_s = IT.autoloot ? 4.f : s_bot ? 1.f : 0.f;
    IT.have_req = 1;
    OSK_LOGI("items: %s %s (ref %08x base %08x)", t->type == OSK_WTARGET_CORPSE ? "search" : "open", name,
             (unsigned)t->ref, (unsigned)t->base);
}

int osk_app_take_use_request(u32 *base) {
    *base = IT.use_req;
    IT.use_req = 0;
    return *base != 0;
}
void osk_app_hour_passes(int sleeping, int first, int last) {
    OskQuestSys *qs = osk_quest_app_sys();
    const double now = (double)A.env.day + A.env.hour / 24.0;
    if (sleeping && first && qs) osk_quest_sleep_event(qs, 1, (f32)now, (f32)(now + 1.0 / 24.0));
    if (A.env_ok) osk_env_set_time(&A.env, (f32)fmod(A.env.hour + 1.0, 24.0), A.env.day + (A.env.hour + 1.0 >= 24.0));
    f32 d[3] = {0.f, 0.f, 0.f};
    osk_inv_effects_tick(3600.f / 20.f, d); /* what lasts minutes is over (the timescale is 20) */
    if (CB.ok && !CB.pc.dead) memcpy(CB.pc.av.cur, CB.pc.av.base, sizeof CB.pc.av.cur);
    world_sys_ensure();
    osk_blessings_advance_game_hours(&s_bless, 1.f);
    if (sleeping && last) {
        osk_blessings_on_sleep(&s_bless, IT.last_bed_owned, 0);
        if (app_skills()) osk_blessings_sync_skills(&s_bless, app_skills());
        if (CB.ok) cb_apply_skills();
    }
    if (sleeping && last && qs) osk_quest_sleep_event(qs, 0, 0.f, 0.f);
}

int osk_app_take_loot_request(OskAppLootRequest *out) {
    if (!IT.have_req) return 0;
    *out = IT.req;
    IT.have_req = 0;
    return 1;
}

void osk_app_item_stored(u32 form, s32 count, u32 container_ref) {
    if (osk_quest_app_sys()) osk_quest_item_stored(osk_quest_app_sys(), osk_item_base(form), count, container_ref);
    OSK_LOGI("items: %08x x%d put into %08x", (unsigned)form, (int)count, (unsigned)container_ref);
}
void osk_app_item_acquired(u32 form, s32 count, u32 container_ref, int stolen) {
    OskItemInfo it;
    osk_items_get(form, &it);
    if (stolen) {
        osk_stat_add("Items Stolen", count);
        if (CB.ok && (!A.player.sneaking || CB.detection >= 0.5f)) {
            const OskHold hold = app_current_hold();
            const u32 val = (u32)((it.value > 0 ? it.value : 1) * (count > 0 ? count : 1));
            app_crime_report_witnessed(hold, OSK_CRIME_THEFT, val, 0u);
        }
    }
    if (it.kind == OSK_ITEM_GOLD) osk_stat_add("Gold Found", count);
    u32 started = 0;
    if (osk_quest_app_sys()) started = osk_quest_item_taken(osk_quest_app_sys(), 0, osk_item_base(form), count, container_ref, stolen ? 1 : 0);
    OSK_LOGI("items: transfer %s x%d from %08x%s, %u quests started; carrying %u stacks %.1f weight", it.name, (int)count,
             (unsigned)container_ref, stolen ? " (stolen)" : "", started, (unsigned)osk_inv_player()->n,
             (double)osk_inv_weight(osk_inv_player()));
}

const OskAppItemInfo *osk_app_item_info(void) { return &IT.info; }

static int items_emit(OskDrawList *out, OskGpuMesh g, const OskResSubmeshInfo *sub, const f32 *w) {
    if (out->count >= out->capacity) return 0;
    OskDrawItem *it = &out->items[out->count++];
    memset(it->tint, 0, sizeof it->tint);
    memset(it->actor_tint, 0, sizeof it->actor_tint);
    it->sun_shade = 0; /* T-CHARS3 */
    it->lod_cell_mask = 0;
    it->snow = 0;
    u32 pass = sub->pass;
    u32 shader = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->shader;
    u32 mat = pass == OSK_PASS_TRANSLUCENT ? 0 : sub->material_sort;
    it->sort_key = ((u64)(pass & 0xFu) << OSK_SORT_PASS_SHIFT) | ((u64)(shader & 0x3Fu) << OSK_SORT_SHADER_SHIFT) |
                   ((u64)(mat & 0x3FFFFFFFu) << OSK_SORT_MATERIAL_SHIFT) | (pass == OSK_PASS_TRANSLUCENT ? 0xFFFFFFu : 0u);
    it->mesh = g;
    it->submesh = sub->submesh;
    it->pass = (u8)pass;
    it->lod = 0;
    it->world = w;
    it->bones = NULL;
    return 1;
}

#include "app/app_script_placed.inc.h"
/* Dropped piles: the item's world model at the pile position (meshes from the mounted paks, residency managed). */
static void items_draws(OskAppFrame *F, u32 world, u32 cell) {
    for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++) {
        const OskDroppedItem *d = osk_witems_dropped(i);
        u64 key = 0;
        if (d && d->world == world && d->cell == cell) {
            OskItemInfo it;
            osk_items_get(d->form, &it);
            key = items_mesh_exists(it.model_key) ? it.model_key : 0;
        }
        if (key != IT.drop_key[i]) {
            if (IT.drop_res[i]) osk_res_release(IT.drop_res[i]);
            IT.drop_res[i] = key ? osk_res_mesh_acquire(key, 1e5f) : 0;
            IT.drop_key[i] = key;
            if (IT.drop_body[i]) osk_phys_remove(IT.drop_body[i]);
            IT.drop_body[i] = 0, IT.drop_has_m[i] = 0;
        }
        /* just dropped: it leaves the hands at chest height and falls, tumbling (Skyrim's dropped items are Havok
         * bodies too) */
        const u32 ser = osk_witems_drop_serial(i);
        if (d && key && ser != IT.drop_serial[i]) {
            const OskPhysBody *def = osk_phys_def(key);
            if (def) {
                const f32 h = A.player.heading, c = cosf(h), sn = sinf(h);
                const f32 m0[12] = {c, sn, 0, d->pos[0], -sn, c, 0, d->pos[1], 0, 0, 1, d->pos[2] + 70.f};
                if (IT.drop_body[i]) osk_phys_remove(IT.drop_body[i]);
                IT.drop_body[i] = osk_phys_add(def, m0, (1ull << 40) | i, 1);
                const f32 v[3] = {sn * 70.f, c * 70.f, 30.f}, at[3] = {d->pos[0], d->pos[1], d->pos[2] + 75.f};
                if (IT.drop_body[i]) osk_phys_push(IT.drop_body[i], at, v);
            }
        }
        if (d) IT.drop_serial[i] = ser;
        if (IT.drop_body[i]) {
            if (osk_phys_user(IT.drop_body[i]) != ((1ull << 40) | i)) IT.drop_body[i] = 0; /* its slot went to another */
            else if (osk_phys_matrix(IT.drop_body[i], IT.drop_m[i])) {
                IT.drop_has_m[i] = 1;
                if (!osk_phys_awake(IT.drop_body[i])) { /* at rest: the pile is where it lies */
                    f32 c[3];
                    f32 r;
                    if (osk_phys_sphere(IT.drop_body[i], c, &r)) {
                        c[2] -= r * 0.5f;
                        osk_witems_set_dropped_pos(i, c);
                    }
                }
            }
        }
        if (!IT.drop_res[i] || !F->draws.items) continue;
        const OskResSubmeshInfo *subs = NULL;
        u32 n = 0;
        OskGpuMesh g = osk_res_mesh_draw_info(IT.drop_res[i], &subs, &n, NULL);
        osk_res_touch(IT.drop_res[i], 1e5f);
        if (!g) continue;
        f32 *w = (f32 *)osk_frame_alloc(12 * sizeof(f32), 16);
        if (!w) continue;
        const f32 m[12] = {1, 0, 0, d->pos[0], 0, 1, 0, d->pos[1], 0, 0, 1, d->pos[2]};
        memcpy(w, IT.drop_has_m[i] ? IT.drop_m[i] : m, sizeof m);
        const f32 p[3] = {d->pos[0], d->pos[1], d->pos[2] + 20.f};
        const u8 shade = world ? sun_probe_at(0xD0000000u + i, p) : 0;
        for (u32 k = 0; k < n; k++)
            if (items_emit(&F->draws, g, &subs[k], w)) F->draws.items[F->draws.count - 1].sun_shade = shade;
    }
}

/* autoloot.txt (emulator captures, opt-in): from t=6 s take the nearest loose item within 1500 units (teleported
 * next to it), then open the nearest container (the glue shows the transfer screen, which takes everything and
 * closes after OskAppLootRequest.auto_close_s), then search the nearest corpse within 4000 units (autocombat kills
 * one first). Each target: approach, aim 1 s later (prompt visible), CROSS 3 s later. Logs "autoloot: <step>". */
static void items_autoloot(OskInput *in, f32 dt) {
    if (!IT.autoloot || IT.auto_step >= 9 || DR.phase != OSK_APP_TRANSITION_NONE) return;
    IT.auto_t += dt;
    if (IT.auto_t < IT.auto_next) return;
    OskWitemsStats ws;
    osk_witems_stats(&ws);
    f32 best = 1e12f, pos[3] = {0, 0, 0};
    /* 3 phases per target: approach (teleport), aim (the prompt shows), CROSS */
    const u32 phase = IT.auto_step % 3u;
    u32 want = IT.auto_step < 3 ? OSK_WTARGET_ITEM : IT.auto_step < 6 ? OSK_WTARGET_CONTAINER : OSK_WTARGET_CORPSE;
    int found = 0;
    if (want == OSK_WTARGET_CORPSE) {
        OskActorState as[64];
        u32 na = osk_actors_list(as, 64);
        for (u32 i = 0; i < na; i++) {
            if (!as[i].dead) continue;
            f32 dx = as[i].pos[0] - A.player.pos[0], dy = as[i].pos[1] - A.player.pos[1], d2 = dx * dx + dy * dy;
            if (d2 < best && d2 < 4000.f * 4000.f) best = d2, memcpy(pos, as[i].pos, sizeof pos), found = 1;
        }
    } else {
        const OskWorldCell *cells[64];
        u32 nc = osk_world_ready_cells(cells, 64);
        for (u32 c = 0; c < nc; c++)
            for (u32 r = 0; r < cells[c]->ref_count; r++) {
                const OskCellRef *ref = &cells[c]->refs[r];
                int is_cont = osk_items_is_container(ref->base_form_id) != 0;
                int is_item = !is_cont && osk_items_kind(ref->base_form_id) != OSK_ITEM_NONE;
                if ((want == OSK_WTARGET_ITEM ? !is_item : !is_cont) || (ref->flags & OSK_REFF_MARKER)) continue;
                if (osk_witems_is_taken(ref->form_id) || !osk_world_ref_enabled(cells[c]->id, r)) continue;
                f32 dx = ref->pos[0] - A.player.pos[0], dy = ref->pos[1] - A.player.pos[1], d2 = dx * dx + dy * dy;
                if (d2 < best && d2 < 1500.f * 1500.f && fabsf(ref->pos[2] - A.player.pos[2]) < 200.f)
                    best = d2, memcpy(pos, ref->sphere, sizeof pos), found = 1;
            }
    }
    if (!found) { /* retry later (cells / the fight may not be ready yet) */
        IT.auto_next = IT.auto_t + 2.f;
        if (phase == 0 && IT.auto_t > 90.f) IT.auto_step += 3;
        return;
    }
    if (phase == 0) { /* stand 90 units away, facing it */
        f32 dx = pos[0] - A.player.pos[0], dy = pos[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy);
        if (d > 110.f) {
            f32 p[3] = {pos[0] - dx / d * 90.f, pos[1] - dy / d * 90.f, -2e9f};
            osk_app_teleport(p, atan2f(dx, dy));
        }
        A.camera.yaw = atan2f(dx, dy);
        if (A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST; /* the aim below is from the eye */
        IT.auto_next = IT.auto_t + 1.f;
        OSK_LOGI("autoloot: approach %s at %.0f %.0f %.0f", want == OSK_WTARGET_ITEM ? "item" : want == OSK_WTARGET_CONTAINER ? "container" : "corpse",
                 (double)pos[0], (double)pos[1], (double)pos[2]);
    } else { /* aim (pitch at the target from where the player stands); phase 2 also presses CROSS */
        f32 eye_z = A.player.pos[2] + osk_player_eye_height(&A.player);
        f32 dx = pos[0] - A.player.pos[0], dy = pos[1] - A.player.pos[1];
        if (A.camera.mode == OSK_CAMERA_THIRD) A.camera.mode = OSK_CAMERA_FIRST;
        A.camera.yaw = atan2f(dx, dy);
        A.camera.pitch = atan2f(pos[2] + (want == OSK_WTARGET_CORPSE ? 20.f : 0.f) - eye_z, sqrtf(dx * dx + dy * dy));
        if (phase == 2) {
            in->pressed |= OSK_BTN_CROSS;
            IT.auto_next = IT.auto_t + (want == OSK_WTARGET_ITEM ? 6.f : 10.f);
        } else {
            IT.auto_next = IT.auto_t + 3.f;
        }
        OSK_LOGI("autoloot: %s the %s (%s)", phase == 2 ? "CROSS at" : "aim at",
                 want == OSK_WTARGET_ITEM ? "item" : want == OSK_WTARGET_CONTAINER ? "container" : "corpse",
                 IT.prompt[0] ? IT.prompt : "no prompt yet");
    }
    IT.auto_step++;
}

/* T-QUEST8: levers, pillars, chains, altars, scripted furniture, talking activators: what the crosshair is on when no door,
 * and no item, body or person in front of it, is; CROSS uses it (OnActivate, its activate children). */
static void use_frame(const OskFrameView *v) {
    OskQuestSys *qs = osk_quest_app_sys();
    OskQuestUseRay r;
    OskRayHit hit;
    memset(&s_use, 0, sizeof s_use);
    if (!qs || DR.target || DR.phase != OSK_APP_TRANSITION_NONE || A.camera.mode == OSK_CAMERA_FREE || app_paused() ||
        osk_dialogue_active() || (CB.ok && CB.pc.dead))
        return;
    memset(&r, 0, sizeof r);
    aim_ray(v, r.fwd, r.eye);
    r.reach = fmaxf(A.settings.activate_length, 170.f);
    if (osk_collision_raycast(A.col, r.eye, r.fwd, r.reach + 64.f, &hit)) r.hit_ref = hit_ref(&hit, NULL), r.hit_dist = fmaxf(hit.distance, 0.01f);
    OskQuestUse u;
    if (!osk_quest_use_pick(qs, &r, &u)) return;
    if (IT.target.type != OSK_WTARGET_NONE) { /* a pot beside the lever the ray is on does not take it */
        if (r.hit_ref != u.ref || IT.target.dist <= u.dist) return;
        memset(&IT.target, 0, sizeof IT.target);
    }
    OskActorPick pk;
    if (osk_actors_pick(r.eye, r.fwd, 200.f, OSK_ACTOR_PICK_CONE, &pk) && pk.dist < u.dist + 16.f) return; /* somebody in front */
    s_use = u;
    if (!(IT.in.pressed & OSK_BTN_CROSS)) return;
    OSK_LOGI("app: uses %08x (%s)", (unsigned)u.ref, u.prompt);
    prop_used(u.ref);
    if (!osk_quest_is_talking_activator(qs, u.ref) || !osk_dialogue_begin(u.ref)) {
        if (osk_quest_activate(qs, u.ref, 0x14u)) {
            OskRecFurn fu;
            if (u.base && ui_row("UFRN", u.base, &fu, sizeof fu)) {
                if (app_in_jail() && fu.sleep) {
                    static const char *const btns[2] = {"Yes", "No"};
                    osk_ui_box("Sleep in this bed and serve your sentence?", btns, 2, app_jail_bed_choice, NULL);
                    osk_app_pause(1);
                } else if (fu.sleep && is_owned(u.ref, DR.interior ? DR.interior_cell : 0)) {
                    osk_app_message("You cannot sleep in an owned bed.");
                } else {
                    IT.last_bed_owned = (u8)(DR.interior != 0);
                    IT.use_req = u.base;
                }
            }
        }
    }
    IT.in.pressed &= ~(u32)OSK_BTN_CROSS;
}

static const OskInput *items_frame(OskAppFrame *F, const OskInput *in, f32 dt) {
    if (!IT.ok) return in;
    u64 t0 = osk_time_us();
    OSK_ZONE_BEGIN("items");
    s_aim_view = F->view;
    IT.frame++;
    if (IT.unlist && !--IT.unlist) {
        const u32 n = osk_loot_unlist();
        if (n) OSK_LOGI("items: %u levelled lists in the saved bags became what they give (level %u)", (unsigned)n, (unsigned)osk_loot_level());
    }
    if (app_chargen_worn_pump()) IT.equip_rev = 0;
    if (osk_inv_equip_revision() != IT.equip_rev) items_apply_equipment();
    f32 d[3] = {0.f, 0.f, 0.f};
    osk_inv_effects_tick(dt, d);
    if (CB.ok && (d[0] > 0.f || d[1] > 0.f || d[2] > 0.f) && !CB.pc.dead)
        for (int k = 0; k < 3; k++) {
            CB.pc.av.cur[k] += d[k];
            if (CB.pc.av.cur[k] > CB.pc.av.base[k]) CB.pc.av.cur[k] = CB.pc.av.base[k];
        }
    if (osk_witems_revision() != IT.witems_rev) {
        IT.witems_rev = osk_witems_revision();
        osk_world_ref_state_changed(); /* taken refs vanish on the next world update */
    }
    u32 world = DR.interior ? 0 : DR.cur_world, cell = DR.interior ? DR.interior_cell : 0;
    osk_witems_set_player(A.player.pos, A.player.heading, world, cell);
    IT.notice_t -= dt;
    IT.in = in ? *in : (OskInput){0};
    if (!app_paused()) items_autoloot(&IT.in, dt);
    if (s_bot_press) s_bot_press = 0, IT.in.pressed |= OSK_BTN_CROSS;
    u64 tp = osk_time_us();
    items_target(&F->view);
    u32 pick_us = (u32)(osk_time_us() - tp);
    const OskWorldItemTarget *t = &IT.target;
    use_frame(&F->view);
    if (t->type != OSK_WTARGET_NONE) {
        char name[48];
        items_target_name(t, name, sizeof name);
        char lock[24] = "";
        const u32 lv = t->type == OSK_WTARGET_CONTAINER ? ref_lock(t->ref) : 0;
        const char *verb = lv ? "Unlock" : t->type == OSK_WTARGET_CONTAINER ? (t->owned ? "Steal from" : "Search") : t->type == OSK_WTARGET_CORPSE ? "Search"
                           : t->type == OSK_WTARGET_USE ? (t->kind == OSK_WUSE_BED ? "Sleep" : "Use") : readable(t) ? "Read" : t->owned ? "Steal" : "Take";
        OskRecHarvest h;
        char pick[24] = "Harvest";
        const int plant = use_harvest(t);
        if (plant) {
            if (t->owned) snprintf(pick, sizeof pick, "Steal");
            else if (ui_row("UHRV", t->base, &h, sizeof h) && h.verb) ui_stru(h.verb, pick, sizeof pick);
            verb = pick;
        }
        const char *crime = t->owned && !readable(t) && (plant || t->type != OSK_WTARGET_USE) ? "!" : "";
        if (lv) lock_line(lv, lock, sizeof lock);
        else if (t->type == OSK_WTARGET_USE && !plant) snprintf(lock, sizeof lock, "%s", t->owned ? " (Owned)" : "");
        else if (osk_loot_emptied(t->ref)) snprintf(lock, sizeof lock, " (Empty)");
        if (t->count > 1) snprintf(IT.prompt, sizeof IT.prompt, "~%s %s\n%.40s (%d)", crime, verb, name, (int)t->count);
        else snprintf(IT.prompt, sizeof IT.prompt, "~%s %s\n%.47s%s", crime, verb, name, lock);
    } else if (IT.notice_t > 0.f) {
        snprintf(IT.prompt, sizeof IT.prompt, "%s", IT.notice);
    } else if (s_use.ref) {
        snprintf(IT.prompt, sizeof IT.prompt, "~ %.60s", s_use.prompt);
    } else {
        IT.prompt[0] = 0;
    }
    u64 ta = osk_time_us();
    u32 act_us = 0;
    const int opens = s_open_now && t->ref == s_open_now;
    if ((opens || IT.in.pressed & OSK_BTN_CROSS) && t->type != OSK_WTARGET_NONE && !app_paused()) {
        if (opens) s_open_now = 0;
        items_activate();
        IT.in.pressed &= ~(u32)OSK_BTN_CROSS; /* not also a talk */
        act_us = (u32)(osk_time_us() - ta);
    }
    items_draws(F, world, cell);
    spl_frame(F, world, cell);
    OSK_ZONE_END();
    IT.info.frame_us = (u32)(osk_time_us() - t0);
    if (IT.info.frame_us > IT.info.max_frame_us) IT.info.max_frame_us = IT.info.frame_us;
    IT.info.pick_us = pick_us;
    if (act_us) IT.info.last_activate_us = act_us;
    IT.info.target_type = t->type;
    IT.info.target_ref = t->ref;
    IT.info.target_base = t->base;
    IT.info.activations = IT.activations;
    snprintf(IT.info.prompt, sizeof IT.info.prompt, "%s", IT.prompt);
    if ((IT.frame % 1800u) == 900u) {
        OskWitemsStats ws;
        OskItemDbStats ds;
        osk_witems_stats(&ws);
        osk_items_stats(&ds);
        OSK_LOGI("items: index %u (%u items, %u containers, %u overflow) | taken %u dropped %u stored %u | carrying %u "
                 "stacks %.1f weight %d gold | cache %u hits %u misses %u row reads | frame %u us (max %u)",
                 ws.indexed, ws.indexed_items, ws.indexed_containers, ws.index_overflow, ws.taken, ws.dropped,
                 ws.containers_stored, (unsigned)osk_inv_player()->n, (double)osk_inv_weight(osk_inv_player()),
                 (int)osk_inv_count(osk_inv_player(), OSK_FORM_GOLD), ds.cache_hits, ds.cache_misses, ds.row_reads,
                 IT.info.frame_us, IT.info.max_frame_us);
    }
    return in ? &IT.in : NULL;
}

static const char *items_prompt(void) { return IT.ok ? IT.prompt : ""; }

static int items_prompt_item(f32 *weight, s32 *value) {
    const OskWorldItemTarget *t = &IT.target;
    if (!IT.ok || (t->type != OSK_WTARGET_ITEM && t->type != OSK_WTARGET_DROPPED)) return 0;
    OskItemInfo it;
    osk_items_get(t->base, &it);
    *weight = it.weight;
    *value = it.value;
    return 1;
}

static void items_save(OskSaveWriter *w) {
    if (!IT.ok) return;
    static const u32 ids[] = {OSK_SAVE_CHUNK_INVENTORY, OSK_SAVE_CHUNK_WORLD_ITEMS, OSK_SAVE_CHUNK_LOOT, OSK_SAVE_CHUNK_MADE};
    static u32 (*const save[])(void *, u32) = {osk_inv_save, osk_witems_save, osk_loot_save, osk_made_save};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(ids); i++) {
        u32 room = 0;
        u8 *dst = osk_save_begin(w, ids[i], 1, &room);
        u32 n = dst ? save[i](dst, room) : 0;
        osk_save_end(w, n);
        if (!n) w->overflow = 1;
    }
    osk_save_put(w, OSK_SAVE_CHUNK_BOOKS, 1, s_books.form, s_books.n * 4);
    const u32 *f;
    osk_save_put(w, OSK_SAVE_CHUNK_FAVORITES, 1, (osk_favorites(&f), f), osk_favorites(&f) * 4);
}

static void items_load(const OskSaveImage *img) {
    if (!IT.ok) return;
    u32 sz = 0;
    const void *fav = osk_save_find(img, OSK_SAVE_CHUNK_FAVORITES, &sz, NULL);
    osk_favorites_load(fav, sz);
    const void *read = osk_save_find(img, OSK_SAVE_CHUNK_BOOKS, &sz, NULL);
    s_books.n = !read ? 0 : sz / 4u < OSK_ARRAY_COUNT(s_books.form) ? sz / 4u : (u32)OSK_ARRAY_COUNT(s_books.form);
    if (s_books.n) memcpy(s_books.form, read, s_books.n * 4);
    osk_witems_reset(); /* taken set, dropped piles, container store */
    app_phys_reset();   /* everything loose back where it was placed */
    app_phys_load(img); /* ... and to where the save has it */
    memset(IT.drop_serial, 0, sizeof IT.drop_serial), memset(IT.drop_body, 0, sizeof IT.drop_body), memset(IT.drop_has_m, 0, sizeof IT.drop_has_m);
    const void *p = osk_save_find(img, OSK_SAVE_CHUNK_MADE, &sz, NULL);
    osk_made_reset();
    if (p && osk_made_load(p, sz) != OSK_OK) OSK_LOGW("items: MADE chunk invalid (ignored)");
    p = osk_save_find(img, OSK_SAVE_CHUNK_WORLD_ITEMS, &sz, NULL);
    if (p && osk_witems_load(p, sz) != OSK_OK) OSK_LOGW("items: WITM chunk invalid (ignored)");
    p = osk_save_find(img, OSK_SAVE_CHUNK_LOOT, &sz, NULL);
    if (p && osk_loot_load(p, sz) != OSK_OK) OSK_LOGW("items: LOOT chunk invalid (ignored)");
    p = osk_save_find(img, OSK_SAVE_CHUNK_INVENTORY, &sz, NULL);
    if (!p || osk_inv_load(p, sz) != OSK_OK) {
        if (p) OSK_LOGW("items: INVT chunk invalid: starting inventory");
        osk_inv_player_reset(); /* saves made before I1: the G1 starting set */
    }
    IT.equip_rev = 0; /* re-applied on the next frame */
    IT.unlist = 3;    /* frames: the level of the loaded game is known by then */
    IT.have_req = 0;
    IT.notice_t = 0.f;
}

/* T-NEON2: read an optional toggle (<data_root>/<file> or ux0:data/opensk/<file>, overridden by env).
 * Returns 1 if present (file or env), writing trimmed text to buf. Default OFF when absent or "0". */
static int app_toggle_str(const char *file, const char *env, char *buf, size_t cap) {
    int found = 0;
    if (buf && cap) buf[0] = 0;
    if (file && *file) {
        char path[512];
        snprintf(path, sizeof path, "%s%s", A.cfg.data_root ? A.cfg.data_root : "", file);
        OskFile f;
        OskResult r = osk_file_open(&f, path);
#if defined(__vita__)
        if (r != OSK_OK) {
            snprintf(path, sizeof path, "ux0:data/opensk/%s", file);
            r = osk_file_open(&f, path);
        }
#endif
        if (r == OSK_OK) {
            found = 1;
            if (buf && cap > 1) {
                s64 n = osk_file_read_at(&f, 0, buf, cap - 1);
                buf[n > 0 ? (size_t)n : 0] = 0;
            }
            osk_file_close(&f);
        }
    }
    const char *ev = env ? getenv(env) : NULL;
    if (ev && *ev) {
        found = 1;
        if (buf && cap) snprintf(buf, cap, "%s", ev);
    }
    return found;
}

static int app_toggle_bool(const char *file, const char *env) {
    char buf[64];
    if (!app_toggle_str(file, env, buf, sizeof buf)) return 0;
    const char *s = buf;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    if (!*s) return 0;
    return strtoul(s, NULL, 10) != 0 ? 1 : 0;
}

/* ------------------------------------------------------------------ init */
OskResult osk_app_init(const OskAppConfig *cfg) {
    memset(&A, 0, sizeof A);
    save_reset(); /* U1 */
    A.cfg = *cfg;
    if (cfg->quality) A.quality = *cfg->quality; /* T-M3 */
    else osk_quality_preset(&A.quality, OSK_QUALITY_M1);
    A.cfg.quality = &A.quality;
    autoscript_load(&A.cfg);
    combat_spawn_load(&A.cfg); /* G1: optional capture spawn (autocombat.txt) */
    cfg = &A.cfg;
    { /* T-NEON2: CPU micro-optimizations, default ON since the HARDWARE A/B (hw9: city CPU 13.25 -> 12.45 ms, frames over
       * 17.5 ms 206 -> 115 of 1441): cpu_opt.txt / OSK_CPU_OPT "0" = off */
        char cbuf[16];
        int cpu_opt = app_toggle_str("cpu_opt.txt", "OSK_CPU_OPT", cbuf, sizeof cbuf) ? atoi(cbuf) != 0 : 1;
        osk_anim_set_neon_opt(cpu_opt);
        osk_cull_set_single_transfer(cpu_opt);
        osk_quest_set_refl_cache_opt(cpu_opt);
        osk_world_enable_set_gen_gate(cpu_opt);
        if (cpu_opt) OSK_LOGI("T-NEON2: cpu_opt ON (anim_neon, cull_1xfer, refl_256, we_gen_gate)");
    }
    { /* T-NEON2 (default from quality/drawdist): actor_far_cull.txt / OSK_ACTOR_FAR_CULL = px, "0" = off */
        char abuf[32];
        f32 afc = A.quality.actor_far_cull_px > 0.f ? A.quality.actor_far_cull_px : 25.0f;
        if (app_toggle_str("actor_far_cull.txt", "OSK_ACTOR_FAR_CULL", abuf, sizeof abuf)) {
            f32 v = (f32)atof(abuf);
            afc = v <= 0.0f ? 0.0f : v == 1.0f ? 25.0f : v;
        }
        osk_actors_set_far_cull_px(afc);
        if (afc > 0.0f) OSK_LOGI("T-NEON2: actor_far_cull ON (%.2f px height)", (double)afc);
    }

    osk_mem_set_budget(OSK_MEM_TEMP, 4u << 20);
    size_t frame_bytes = 2u << 20;
    A.frame_mem = malloc(frame_bytes * 2);
    size_t prof_bytes = 270u * 4096u;
    A.prof_mem = malloc(prof_bytes);
    if (!A.frame_mem || !A.prof_mem) { OSK_LOGE("app: heap exhausted at init"); return OSK_ERR_NOMEM; }
    osk_frame_init(A.frame_mem, frame_bytes * 2);
    osk_prof_init(A.prof_mem, prof_bytes);

    mount("world_tamriel.osk");
    { /* O1: optional static-batch overlay (osk-batch --overlay, osk/world.h v1.4): batched cells + batch meshes, mounted
       * after the world pak so its cells win. Absent = unbatched rendering. */
        char path[512];
        snprintf(path, sizeof path, "%sworld_tamriel_batched.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) { /* probe first: absence is normal, keep the log clean */
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (static batches)", path);
        }
    }
    { /* WhiterunWorld (city worldspace) of the slice; the whole-game data set (T-WORLD, scripts/build_data_full.sh) has
       * every exterior worldspace except Tamriel in worlds.osk instead. Either may be absent. */
        char path[512];
        static const char *const kWorldPaks[] = {"world_whiterun.osk", "worlds.osk"};
        for (u32 k = 0; k < 2; k++) {
            snprintf(path, sizeof path, "%s%s", A.cfg.data_root, kWorldPaks[k]);
            OskFile probe;
            if (osk_file_open(&probe, path) != OSK_OK) continue;
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s", path);
        }
    }
    mount("interiors.osk");      /* interior OSKC + OSKX */
    mount("meshes.osk");
    app_chargen_init(A.cfg.data_root); /* T-CHARGEN: optional chargen.osk + chargen_tex.osk */
    { /* T-D1: optional overlay of the distant LOD blocks (.btr/.bto) with v1.5 per-mesh LOD levels (osk-mesh --lod-blocks,
       * scripts/build_lodblk.sh), mounted after meshes.osk so its entries win. Absent = LOD blocks at full detail.
       * Runtime A/B with the overlay present: ux0:data/opensk/gfx_lodblk_off / host OSK_LODBLK_OFF=1. */
        char path[512];
        snprintf(path, sizeof path, "%smeshes_lodblk.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (LOD block levels)", path);
        }
    }
    { /* T-INTROVIS: optional overlay of re-converted meshes (scripts/build_meshes_fix.sh: destructible statics' first
       * damage stage, placeholder texture slots dropped), mounted last of the mesh paks so its entries win */
        char path[512];
        snprintf(path, sizeof path, "%smeshes_fix.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (mesh fixes)", path);
        }
    }
    { /* Optional overlay (scripts/build_variants.sh, osk-world --variant-overlay): cells whose refs use texture swaps on
       * skinned meshes (banners) or water shapes, rebuilt with those mesh variants; mounted after the world paks */
        char path[512];
        snprintf(path, sizeof path, "%svariants.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (mesh variants)", path);
        }
    }
    mount("textures.osk");
    { /* T-S1: texture mip-tail sidecar (osk-textail, osk/textail.h): optional, loaded by osk_res_init */
        char path[512];
        snprintf(path, sizeof path, "%stextures_tail.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (texture tails)", path);
        }
    }
    { /* optional: land quadrants the game hides under the walled cities (osk-world --land-hide), read by osk_world_init */
        char path[512];
        snprintf(path, sizeof path, "%slandhide.osk", A.cfg.data_root);
        char lh[8];
        const int lh_off = app_toggle_str("land_hide.txt", "OSK_LAND_HIDE", lh, sizeof lh) && lh[0] == '0';
        OskFile probe;
        if (!lh_off && osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) {
                OSK_LOGI("app: mounted %s (hidden land)", path);
                app_landhide_load();
            }
        }
    }
    { /* optional: water of the cells drawn as terrain alone (osk-world --cell-water), read by osk_world_init */
        char path[512];
        snprintf(path, sizeof path, "%scellwater.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (cell water)", path);
        }
    }
    { /* optional: light radius and brightness for older cell paks (osk-world --lights), read by osk_world_init */
        char path[512];
        snprintf(path, sizeof path, "%slights.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (light values)", path);
        }
    }
    /* optional: what the menus read from the plugins (osk-uirec): effect texts, perks, recipes, loading screens; and the
     * models only they show, with their textures */
    static const char *const k_menu_paks[] = {"ui_records.osk", "menu_meshes.osk", "menu_textures.osk", "menu_particles.osk", "menu_lock.osk", "menu_lock_tex.osk",
                                              "menu_books.osk", "menu_books_tex.osk", "menu_notes.osk", "menu_notes_tex.osk"};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_menu_paks); i++) {
        char path[512];
        snprintf(path, sizeof path, "%s%s", A.cfg.data_root, k_menu_paks[i]);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (menus)", path);
        }
    }
    if (A.cfg.occlusion_on) { /* T-O1: occluder table (osk-occluders, osk/occluder.h): opt-in, loaded by osk_world_init */
        char path[512];
        snprintf(path, sizeof path, "%soccluders.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (occluders)", path);
        }
    }
    { /* T-NEON2 (Plan #8, default OFF): occ_neon.txt / OSK_OCC_NEON mounts occmesh.osk + enables NEON software occlusion */
        int occ_neon = app_toggle_bool("occ_neon.txt", "OSK_OCC_NEON");
        osk_world_set_occ_neon(occ_neon);
        osk_actors_set_occ_test(occ_neon ? osk_world_occ_neon_test_aabb : NULL);
        if (occ_neon) {
            char path[512];
            snprintf(path, sizeof path, "%soccmesh.osk", A.cfg.data_root);
            OskFile probe;
            if (osk_file_open(&probe, path) == OSK_OK) {
                osk_file_close(&probe);
                if (osk_pak_mount(path)) OSK_LOGI("T-NEON2: mounted %s (occ_neon ON)", path);
            } else {
                OSK_LOGW("T-NEON2: occ_neon ON but %s not found", path);
            }
        }
    }
    { /* T-CORE3: the occlusion test on the Vita's 4th core, when the user's plugin opens it (found out here, every start).
       * core3.txt / OSK_CORE3: "0" = leave the core alone, "2" = the same test on ordinary core 2 (A/B; "2" on host too).
       * No file = automatic. Without the core, or without occmesh.osk, nothing changes. */
        char sw[8], why[96];
        const int have = app_toggle_str("core3.txt", "OSK_CORE3", sw, sizeof sw);
        u32 cores = 0;
        if (have && sw[0] == '0') OSK_LOGI("T-CORE3: 4th core not used (core3.txt 0)");
        else if (have && sw[0] == '2') {
            cores = OSK_CORE_2;
            OSK_LOGI("T-CORE3: occlusion test on core 2 (core3.txt 2)");
        } else {
            const int open = osk_core3_probe(why, sizeof why);
            OSK_LOGI("T-CORE3: 4th core %s: %s", open ? "available" : "not available", why);
            if (open) cores = OSK_CORE_3;
        }
        if (cores) {
            char path[512];
            snprintf(path, sizeof path, "%soccmesh.osk", A.cfg.data_root);
            OskFile probe;
            if (osk_file_open(&probe, path) == OSK_OK) {
                osk_file_close(&probe);
                if (osk_pak_mount(path)) {
                    osk_world_set_occ_async(cores);
                    osk_actors_set_occ_test(osk_world_occ_neon_test_aabb);
                }
            } else OSK_LOGI("T-CORE3: no occmesh.osk, nothing to run there");
        }
    }
    { /* T-PVS: precomputed visibility of the walled cities (osk-pvs, osk/pvs.h): optional, read by osk_world_open */
        char path[512], on[8];
        snprintf(path, sizeof path, "%spvs.osk", A.cfg.data_root);
        OskFile probe;
        if (!(app_toggle_str("pvs.txt", "OSK_PVS", on, sizeof on) && on[0] == '0') && osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (precomputed visibility)", path);
        }
    }
    mount("env.osk");
    mount("fpcam.osk"); /* optional: what the player sees in animations of his (osk-anim fpcam) */
    fpcam_load();       /* eager load behind boot splash -> zero first-frame intro hitch */
    mount("roomenv.osk"); /* optional: lighting of single rooms (osk-env --rooms) */
    { /* T-SKY: optional cloud-layer geometry (osk-sky, osk/sky.h); absent = planar cloud fallback */
        char path[512];
        snprintf(path, sizeof path, "%ssky.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (sky cloud layers)", path);
        }
    }
    { /* optional stars and moons (osk-sky --stars): the star dome, then the star and moon textures */
        /* + C6: skyfx.osk, the weathers' sky models (auroras, Sovngarde's sky) and the rain / snow textures */
        static const char *const k_paks[3] = {"stars.osk", "stars_tex.osk", "skyfx.osk"};
        for (u32 i = 0; i < 3; i++) {
            char path[512];
            snprintf(path, sizeof path, "%s%s", A.cfg.data_root, k_paks[i]);
            OskFile probe;
            if (osk_file_open(&probe, path) != OSK_OK) continue;
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (%s)", path, i < 2 ? "stars and moons" : "weather sky models");
        }
    }
    { /* optional external-emittance table (osk/emittance.h, osk-emittance); HOST: OSK_EMITTANCE=path overrides */
        char path[512];
        snprintf(path, sizeof path, "%semittance.osk", A.cfg.data_root);
#if !defined(__vita__)
        if (getenv("OSK_EMITTANCE")) snprintf(path, sizeof path, "%s", getenv("OSK_EMITTANCE"));
#endif
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (external emittance)", path);
        }
    }
    { /* T-SNOW: optional projected-snow table (osk/snow.h, osk-snow): pak folder, then (Vita) ux0:data/opensk/; HOST:
       * OSK_SNOW_PAK=path overrides */
        char path[512];
        snprintf(path, sizeof path, "%ssnow.osk", A.cfg.data_root);
#if !defined(__vita__)
        if (getenv("OSK_SNOW_PAK")) snprintf(path, sizeof path, "%s", getenv("OSK_SNOW_PAK"));
#endif
        OskFile probe;
        OskResult pr = osk_file_open(&probe, path);
#if defined(__vita__)
        if (pr != OSK_OK) pr = osk_file_open(&probe, strcpy(path, "ux0:data/opensk/snow.osk"));
#endif
        if (pr == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (projected snow)", path);
        }
        static const char *const k_more[] = {"snow_tex.osk" /* its noise */, "combatsnd.osk" /* strike_sounds.h */};
        for (u32 i = 0; i < 2; i++) {
            snprintf(path, sizeof path, "%s%s", A.cfg.data_root, k_more[i]);
            if (osk_file_open(&probe, path) != OSK_OK) continue;
            osk_file_close(&probe);
            osk_pak_mount(path);
        }
    }
    { /* Legacy offline precomputed sun shade archives: only mounted when explicitly opted in via sunshade.txt / sunverts.txt = 1 */
        char sw[16];
        const int mount_sh = app_toggle_str("sunshade.txt", "OSK_SUNSHADE", sw, sizeof sw) && sw[0] == '1';
        const int mount_sv = app_toggle_str("sunverts.txt", "OSK_SUNVERTS", sw, sizeof sw) && sw[0] == '1';
        if (mount_sh || mount_sv) {
            char path[512];
            static const char *const k_sun[3] = {"sunshade.osk", "meshes_sun.osk", "sunverts.osk"};
            for (u32 k = 0; k < 3; k++) {
                if (k < 2 && !mount_sh) continue;
                if (k == 2 && !mount_sv) continue;
                snprintf(path, sizeof path, "%s%s", A.cfg.data_root, k_sun[k]);
                OskFile probe;
                if (osk_file_open(&probe, path) != OSK_OK) continue;
                osk_file_close(&probe);
                if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (legacy shade)", path);
            }
        }
    }
    { /* optional: the map screen's clouds and land textures (osk/worldmap.h) */
        char path[512];
        snprintf(path, sizeof path, "%sworldmap.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (map screen)", path);
        }
    }
    { /* T-EFFECT2: optional fitted effect palettes (osk/effpal.h, osk-effpal): pak folder */
        char path[512];
        snprintf(path, sizeof path, "%seffpal.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (effect palettes)", path);
        }
    }
    { /* T-PARTICLES: optional particle-system table + its textures (osk-particles, osk/particles.h). HOST:
       * OSK_PARTICLES_PAK=dir/particles.osk overrides (particles_tex.osk is taken from the same directory) */
        char path[512], dir[512];
        snprintf(dir, sizeof dir, "%s", A.cfg.data_root ? A.cfg.data_root : "");
#if !defined(__vita__)
        if (getenv("OSK_PARTICLES_PAK")) {
            snprintf(dir, sizeof dir, "%s", getenv("OSK_PARTICLES_PAK"));
            char *sl = strrchr(dir, '/');
            if (sl) sl[1] = 0;
            else dir[0] = 0;
        }
#endif
        /* + issue #4: the mesh parts of the game's effect models (spell art, dragon breath cones) and their textures */
        static const char *const kPtc[] = {"particles.osk", "particles_tex.osk", "magicfx.osk", "magicfx_tex.osk"};
        for (u32 k = 0; k < 4; k++) {
            snprintf(path, sizeof path, "%s%s", dir, kPtc[k]);
            OskFile probe;
            if (osk_file_open(&probe, path) != OSK_OK) continue;
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (NIF particle systems)", path);
        }
    }
    { /* T-ALPHA: optional "alpha test never discards" material table (osk-view --atsolid-scan, osk/atsolid.h); used only
       * as the OSK_MAT_AT_SOLID hint; the renderer's switch is osk_gfx_set_at_solid (ux0:data/opensk/gfx_at_solid.txt) */
        char path[512];
        snprintf(path, sizeof path, "%satsolid.osk", A.cfg.data_root);
        OskFile probe;
        if (osk_file_open(&probe, path) == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (alpha-test never-discards table)", path);
        }
    }
    { /* T-LODSNOW: optional distant-object normals + snow table (osk/lodsnow.h, osk-lodsnow): pak folder, then (Vita)
       * ux0:data/opensk/; HOST: OSK_LOD_SNOW_PAK=path overrides */
        char path[512];
        snprintf(path, sizeof path, "%slodsnow.osk", A.cfg.data_root);
#if !defined(__vita__)
        if (getenv("OSK_LOD_SNOW_PAK")) snprintf(path, sizeof path, "%s", getenv("OSK_LOD_SNOW_PAK"));
#endif
        OskFile probe;
        OskResult pr = osk_file_open(&probe, path);
#if defined(__vita__)
        if (pr != OSK_OK) pr = osk_file_open(&probe, strcpy(path, "ux0:data/opensk/lodsnow.osk"));
#endif
        if (pr == OSK_OK) {
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (distant-object normals + snow)", path);
        }
    }
    OskPak *actor_lod_pak = NULL;
    { /* T-ACTORLOD (1.5 px): "actor_lod.txt" (data root, then ux0:data/opensk) / OSK_ACTOR_LOD = on-screen error in px
       * below which skinned meshes use the reduced-detail levels of actorlod.osk (osk-actorlod, osk/actorlod.h). 0 or
       * no file: nothing is mounted, no mesh allocation grows. HOST: OSK_ACTOR_LOD_PAK=path overrides */
        char v[32];
        A.actor_lod_px = app_toggle_str("actor_lod.txt", "OSK_ACTOR_LOD", v, sizeof v) ? (f32)atof(v) : 2.0f;
        if (!(A.actor_lod_px > 0.f)) A.actor_lod_px = 0.f;
        if (A.actor_lod_px > 0.f) {
            char path[512];
            snprintf(path, sizeof path, "%sactorlod.osk", A.cfg.data_root);
#if !defined(__vita__)
            if (getenv("OSK_ACTOR_LOD_PAK")) snprintf(path, sizeof path, "%s", getenv("OSK_ACTOR_LOD_PAK"));
#endif
            OskFile probe;
            OskResult pr = osk_file_open(&probe, path);
#if defined(__vita__)
            if (pr != OSK_OK) pr = osk_file_open(&probe, strcpy(path, "ux0:data/opensk/actorlod.osk"));
#endif
            if (pr == OSK_OK) {
                osk_file_close(&probe);
                actor_lod_pak = osk_pak_mount(path);
            }
            if (actor_lod_pak) OSK_LOGI("app: T-ACTORLOD on: %s, skinned meshes' levels below %.1f px of error", path, (double)A.actor_lod_px);
            else OSK_LOGW("app: T-ACTORLOD: no actorlod.osk, actors stay at full detail");
        }
    }
    mount("collision.osk");      /* OSKH static collision (B4) */
    { /* optional DMDL broken-object model/texture/collision overlay for existing installs without a full meshes.osk rebuild */
        static const char *const k_dmdl[3] = {"dmdl.osk", "dmdl_tex.osk", "dmdl_col.osk"};
        for (u32 i = 0; i < 3; i++) {
            char path[512];
            snprintf(path, sizeof path, "%s%s", A.cfg.data_root, k_dmdl[i]);
            OskFile probe;
            if (osk_file_open(&probe, path) != OSK_OK) continue;
            osk_file_close(&probe);
            if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s (destruction models)", path);
        }
    }
    { /* rigid bodies of the loose things (osk-physics); optional */
        char path[512];
        snprintf(path, sizeof path, "%sphysics.osk", A.cfg.data_root);
        if (osk_pak_mount(path)) OSK_LOGI("app: mounted %s", path);
    }

    OskStreamConfig sc;
    osk_stream_default_config(&sc);
    OskResult r;
    if ((r = osk_stream_init(&sc)) != OSK_OK) { OSK_LOGE("app: stream init failed (%d)", (int)r); return r; }

    OskResConfig rc;
    osk_res_default_config(&rc);
    rc.gpu = cfg->gpu;
    rc.budget[OSK_RES_MESH] = cfg->budget_mesh_mb << 20;
    rc.budget[OSK_RES_TEXTURE] = cfg->budget_texture_mb << 20;
    rc.budget[OSK_RES_TERRAIN] = cfg->budget_terrain_mb << 20;
    /* Early, smooth progressive texture mip streaming: reserve flash I/O for cells & structural meshes
     * (max_upgrades_in_flight=4 prevents cosmetic full-mip upgrades from adding 48ms io_queue latency),
     * while upgrading quickly whenever geometry streaming is idle (max_upgrades_idle=16). */
    rc.max_in_flight = 28;
    rc.max_issue_per_update = 20;
    rc.tail_upgrade_priority = 0.50f;
    rc.tex_dim_per_priority = 24.0f;
    rc.tex_upgrade_priority = 3.5f;
    rc.max_upgrades_in_flight = 4;
    rc.max_upgrades_idle = 16;
    if ((r = osk_res_init(&rc)) != OSK_OK) { OSK_LOGE("app: residency init failed (%d)", (int)r); return r; }
    osk_res_set_actor_lod_pak(actor_lod_pak);
    { /* T-LODSNOW: ux0:data/opensk/lod_snow.txt (host env OSK_LOD_SNOW wins): 0 = off, 1 = the distant rocks' own normals
       * only, 2 = and their snow (per vertex), 3 = snow per pixel. No file = 3 when lodsnow.osk is mounted */
        char v[32];
        osk_res_load_lodsnow(app_toggle_str("lod_snow.txt", "OSK_LOD_SNOW", v, sizeof v) ? (u32)strtoul(v, NULL, 10) : 3u);
    }

    OskWorldConfig wc;
    osk_world_default_config(&wc);
    wc.detail_radius = cfg->detail_radius;
    wc.lod_align_terrain = 0; /* L4 terrain LOD cuts covered cells cleanly (lodmsn_cut) -> lean 3x3 terrain! */
    wc.lod_object_delay = 1.2f; /* match Skyrim LE fFadeInTime = 1.2s BTO overlap window (zero LOD pop!) */
    wc.terrain_radius = cfg->terrain_radius;
    wc.gpu = cfg->gpu; /* W2: tree LOD billboards + water planes (synthetic meshes) */
    wc.update_every = 2;
    wc.max_cell_requests = 6;
    /* Predictive streaming: separate RAM+mesh preload ring (360-deg halo + 2.5-cell velocity lead, zero extra draws)
     * ahead of the active draw ring -> eliminates late cells and rapid-pan missing geometry! */
    wc.prefetch_seconds = 1.6f;
    wc.prefetch_max_cells = 1.5f;
    wc.look_prefetch_cells = 1.15f;
    wc.preload_halo = cfg->detail_radius <= 1 ? 1 : 0;
    wc.preload_seconds = 3.2f;
    wc.preload_max_cells = 2.5f;
    wc.tree_lod_cells = A.quality.tree_lod_cells; /* T-M3 profile (m1 = the world defaults 16 cells, 1 px) */
    wc.tree_far_cells = A.quality.tree_far_cells;
    if (A.quality.tree_far_density > 0.0f) wc.tree_far_density = A.quality.tree_far_density;
    if (A.quality.fade_range_mult > 0.0f) wc.fade_range_mult = A.quality.fade_range_mult;
    if (A.quality.fade_items_rel > 0.0f) wc.fade_range_mult_items = 5.0f * A.quality.fade_items_rel; /* world: relative to 5 */
    wc.min_screen_px = A.quality.min_screen_px;
    for (int k = 0; k < 3; k++)
        if (cfg->lod_switch_cells[k] > 0.0f) wc.lod_switch_cells[k] = cfg->lod_switch_cells[k];
    if (cfg->lod_radius_cells > 0.0f) wc.lod_radius_cells = cfg->lod_radius_cells;
    if (A.quality.lod_obj_radius_cells > 0.0f) wc.lod_obj_radius_cells = A.quality.lod_obj_radius_cells;
    { /* T-NEON2 (Plan #4, default OFF): lodblk_opt.txt / OSK_LODBLK_OPT = "1" (12 px + tighter m3 switch cells
       * {1.0, 2.5, 6.0}) or "px [s0 s1 s2 [rad]]". Explicit lod_switch_cells.txt / OSK_LOD_SWITCH still wins over
       * the implicit m3 tightening. */
        char lbuf[64];
        if (app_toggle_str("lodblk_opt.txt", "OSK_LODBLK_OPT", lbuf, sizeof lbuf)) {
            f32 a[5] = {0, 0, 0, 0, 0};
            int np = sscanf(lbuf, "%f %f %f %f %f", &a[0], &a[1], &a[2], &a[3], &a[4]);
            if (np >= 1 && a[0] > 0.0f) {
                if (np >= 4 && a[1] > 0.0f && a[2] > 0.0f && a[3] > 0.0f) {
                    wc.lod_switch_cells[0] = a[1];
                    wc.lod_switch_cells[1] = a[2];
                    wc.lod_switch_cells[2] = a[3];
                    if (np >= 5 && a[4] > 0.0f) wc.lod_radius_cells = a[4];
                } else if (A.quality.id == OSK_QUALITY_M3 &&
                           fabsf(wc.lod_switch_cells[0] - 2.0f) < 0.01f &&
                           fabsf(wc.lod_switch_cells[1] - 4.0f) < 0.01f &&
                           fabsf(wc.lod_switch_cells[2] - 12.0f) < 0.01f) {
                    wc.lod_switch_cells[0] = 1.0f;
                    wc.lod_switch_cells[1] = 2.5f;
                    wc.lod_switch_cells[2] = 6.0f;
                }
                OSK_LOGI("T-NEON2: lodblk_opt ON (switch cells %.1f %.1f %.1f, radius %.1f)",
                         (double)wc.lod_switch_cells[0], (double)wc.lod_switch_cells[1],
                         (double)wc.lod_switch_cells[2], (double)wc.lod_radius_cells);
            }
        }
    }
    wc.occlusion_enabled = cfg->occlusion_on ? 1u : 0u;
    wc.occlusion_measure = cfg->occlusion_measure ? 1u : 0u;
    if (cfg->occlusion_lod_px >= 0.0f) wc.occlusion_lod_px = cfg->occlusion_lod_px;
    OSK_LOGI("app: object LOD switch cells %.1f %.1f %.1f, radius %.1f", (double)wc.lod_switch_cells[0],
             (double)wc.lod_switch_cells[1], (double)wc.lod_switch_cells[2], (double)wc.lod_radius_cells);
    if ((r = osk_world_init(&wc)) != OSK_OK) { OSK_LOGE("app: world init failed (%d)", (int)r); return r; }
    { /* A/B toggle for interior room/portal culling (portal_cull.txt=0 or OSK_PORTAL_CULL=0 disables). */
        char pc[8];
        if (app_toggle_str("portal_cull.txt", "OSK_PORTAL_CULL", pc, sizeof pc) && pc[0] == '0') {
            osk_world_set_portal_culling(0);
            OSK_LOGI("app: interior portal culling OFF (portal_cull.txt=0)");
        }
    }
    if ((r = osk_world_open(osk_synth_key(OSK_ASSET_WORLD, cfg->world_form_id, 0, 0))) != OSK_OK) {
        OSK_LOGE("app: world %08x open failed (%d)", (unsigned)cfg->world_form_id, (int)r);
        return r;
    }

    OskGrassConfig grc; /* W2: procedural grass (OSKG) */
    osk_grass_default_config(&grc);
    grc.gpu = cfg->gpu;
    grc.radius = A.quality.grass_radius; /* T-M3 profile (m1 = the grass defaults 1280, x1, 12000) */
    if (A.quality.grass_far_density > 0.f) grc.far_density = A.quality.grass_far_density;
    grc.density_scale *= A.quality.grass_density;
    grc.max_tris_drawn = A.quality.grass_max_tris;
    if (osk_grass_init(&grc) != OSK_OK) OSK_LOGW("app: grass disabled (no memory)");

    env_init_from_pak();
    sky_init_from_pak(); /* T-SKY */
    emit_init_from_pak();
    snow_init_from_pak(); /* T-SNOW */
    shade_init_from_pak();
    effpal_init_from_pak(); /* T-EFFECT2 */
    {
        char v[32];
        f32 k = app_toggle_str("sun.txt", "OSK_SUN", v, sizeof v) ? (f32)atof(v) * 0.01f : 1.f;
        s_sun_scale = s_sun_scale_run = k > 0.f && k <= 2.f ? k : 1.f;
        if (s_sun_scale != 1.f) OSK_LOGI("app: exterior sunlight at %.0f %%", (double)(s_sun_scale * 100.f));
    }
    particles_init_from_pak(); /* T-PARTICLES */
    menu_particles_init();
    if (!cfg->no_audio) audio_init();

    OskCollisionConfig cc = {.max_cells = COL_SLOTS, .max_instances = 8192, .max_bucket_nodes = 32768};
    size_t col_bytes = osk_collision_world_size(&cc);
    A.col_mem = malloc(col_bytes);
    A.col = A.col_mem ? osk_collision_world_init(A.col_mem, col_bytes, &cc) : NULL;
    if (!A.col) { OSK_LOGE("app: collision world alloc failed (%u bytes)", (unsigned)col_bytes); return OSK_ERR_NOMEM; }
    { /* physics.txt "0": loose things stay put (A/B runs) */
        char v[8];
        if (app_toggle_str("physics.txt", "OSK_PHYSICS", v, sizeof v) && v[0] == '0') OSK_LOGI("physics: off (physics.txt)");
        else app_phys_init(); /* physics.osk (mounted above) */
    }
    osk_collision_set_exterior(A.col, 1);
    osk_collision_set_hole_fn(A.col, osk_world_land_hole, NULL);
    osk_mem_track(OSK_MEM_PHYSICS, (ptrdiff_t)col_bytes);
    osk_sunmap_init();
    osk_sunmap_set_height_fn(app_sunmap_height, NULL);
    for (u32 i = 0; i < COL_SLOTS; i++) A.col_slots[i].io_buf = -1;
    for (u32 i = 0; i < COL_IO_BUFS; i++) A.col_io_bufs[i] = (u8 *)malloc(COL_PAYLOAD_MAX);
    osk_mem_track(OSK_MEM_PHYSICS, (ptrdiff_t)(COL_IO_BUFS * COL_PAYLOAD_MAX));
    if ((r = scol_init(cfg->budget_collision_mb)) != OSK_OK) { OSK_LOGE("app: static collision heap alloc failed"); return r; }
    app_props_init();
    if (!s_prop_fns.play) s_prop_fns = kAppWorldPropFns;
    memset(&DR, 0, sizeof DR);
    DR.cur_world = cfg->world_form_id;

    osk_game_settings_defaults(&A.settings);
    if (A.quality.z_far > 0.f) A.settings.z_far = A.quality.z_far;
    A.settings.stick_y_down_positive = 0; /* platform input: +y = up */
    {   /* Optional Skyrim.ini / SkyrimPrefs.ini overrides (zero cost when absent). */
        char ini_path[512];
        snprintf(ini_path, sizeof ini_path, "%sSkyrim.ini", A.cfg.data_root ? A.cfg.data_root : "");
        osk_settings_load_ini(&A.settings, NULL, ini_path);
        snprintf(ini_path, sizeof ini_path, "%sSkyrimPrefs.ini", A.cfg.data_root ? A.cfg.data_root : "");
        osk_settings_load_ini(&A.settings, NULL, ini_path);
        const OskIniOverrides *ini = osk_settings_ini();
        if (ini) {
            osk_audio_set_reverb_transition_time(ini->reverb_transition_time);
            osk_audio_set_speech_atten(ini->non_highlight_speech_atten, ini->highlight_speech_overlap);
            osk_ui_set_quantity_threshold(ini->inventory_ask_quantity_at);
            OskAutosaveConfig ac = {
                !ini->disable_auto_save, ini->save_on_rest, ini->save_on_wait,
                ini->save_on_travel, ini->save_on_pause, ini->autosave_every_x_mins, ini->player_health_save_on_pause_limit
            };
            osk_save_autosave_configure(&ac);
        }
    }

    f32 spawn[3] = {cfg->spawn[0], cfg->spawn[1], cfg->spawn[2]};
    col_update(spawn, 1); /* load time: synchronous reads allowed */
    if (spawn[2] <= -1e9f && !snap_to_ground(spawn)) spawn[2] = 0.f;
    osk_player_init(&A.player, &A.settings, spawn, cfg->spawn_heading);
    osk_camera_init(&A.camera, &A.settings, cfg->spawn_heading);
    A.camera.depth_zero_to_one = 1; /* D3D-style clip z in [0,w]: shader fog depends on it (E), gfx viewport maps it (A) */
    if (cfg->free_camera) {
        A.camera.mode = OSK_CAMERA_FREE;
        A.camera.pos[0] = spawn[0];
        A.camera.pos[1] = spawn[1];
        A.camera.pos[2] = spawn[2] + 600.f;
    }
    OSK_LOGI("app: spawn %.0f %.0f %.0f", spawn[0], spawn[1], spawn[2]);
    actors_frame(NULL, 0.f); /* F3: actors init */
    osk_rec_shared_preload(); /* Pre-open records.osk parity tables (DOBJ/RELA/FACX/PRKE/etc.) at boot */
    osk_nav_set_ref_state_fn(osk_world_ref_form_state, NULL);
    quest_step(-1.f, NULL);  /* Q1: quests init (+ Q2 dialogue) */
    combat_init();           /* G1: player body, combat, HUD */
    items_init();            /* I1: item tables, starting inventory, world item hooks */
    app_perk_engine_sync();
    osk_app_install_console_callbacks();
    if (getenv("OSK_CONSOLE_RUN")) { /* tests: console commands at the start, "player.setlevel 30;..." */
        char b[256];
        snprintf(b, sizeof b, "%s", getenv("OSK_CONSOLE_RUN"));
        for (char *c = strtok(b, ";"); c; c = strtok(NULL, ";")) OSK_LOGI("app: console: %s: %s", c, osk_console_exec(c) ? "done" : "failed");
    }
    { /* Pre-open gameplay UI/record lookup tables at boot so cell loads and targeting never do sync card reads. */
        static const char k_prewarm[][5] = {"DWAL", "DRAN", "DPCE", "ULCK", "UNAM", "UHRV", "UFRN", "UOWN", "UALI",
                                            "MESG", "USND", "VEND", "STRU", "STRP", "BOOK"};
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k_prewarm); i++) (void)ui_tab(k_prewarm[i]);
        prop_clips_open();
    }
    if (!cfg->free_camera) { /* hold the player until the spawn cell's static collision is in place */
        DR.phase = OSK_APP_TRANSITION_LOADING;
        DR.load_start_us = osk_time_us();
    }
    return OSK_OK;
}

/* Taken elsewhere on horseback (a script's MoveTo, jail, a map marker): off the horse first, it stays where it is. */
static void mount_left(void) {
    if (!s_mount.active) return;
    const u32 href = s_mount.horse_ref;
    osk_mount_exit(&s_mount, NULL);
    if (s_mount_prev_cam == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_FIRST;
    if (href) osk_actors_set_directive(href, NULL);
}
void osk_app_teleport(const f32 pos[3], f32 heading) {
    mount_left();
    f32 p[3] = {pos[0], pos[1], pos[2]};
    A.snap_pending = p[2] <= -1e9f;
    if (A.snap_pending) p[2] = 0.f;
    osk_player_place(&A.player, p, heading);
    A.camera.yaw = heading;
}

void osk_app_eye_settle(void) { osk_env_adapt_reset(&A.env); }

int osk_app_ground_pending(void) { return A.snap_pending; }

void osk_app_set_free_camera(int on) {
    if (on && A.camera.mode != OSK_CAMERA_FREE) {
        A.camera.mode = OSK_CAMERA_FREE;
    } else if (!on && A.camera.mode == OSK_CAMERA_FREE) {
        A.camera.mode = OSK_CAMERA_FIRST;
    }
}

/* T-CHARGEN race menu: free camera pinned in front of the player's face (looking back at it, race height); off
 * restores the previous camera mode. */
static int s_rm_cam; /* race menu camera on: the player still simulates (lands, idles) under the free camera */

void osk_app_race_menu_camera(int on) {
    static u32 saved_mode;
    static int active;
    static f32 yaw, pitch; /* where the player was looking */
    s_rm_cam = on;
    if (on) {
        /* Never carry idle vanity orbit into character creation (e.g. after the 5-minute MQ101 cart ride!). */
        osk_camera_vanity_reset(&A.camera, 1);
        if (!active) saved_mode = (u32)A.camera.mode, yaw = A.camera.yaw, pitch = A.camera.pitch, active = 1;
        if (QG.leave && DR.phase == OSK_APP_TRANSITION_NONE && !DR.interior) ride_leave();
        A.player.sneaking = 0;
        A.player.view_yaw = A.player.heading;
        f32 p[3];
        osk_player_render_pos(&A.player, p);
        f32 h = A.player.heading, fx = sinf(h), fy = cosf(h);
        f32 eye[3] = {p[0] + fx * 70.f, p[1] + fy * 70.f, p[2] + 117.f * app_chargen_height()};
        osk_app_set_camera(eye, h + 3.14159265f, -0.06f);
    } else if (active) {
        osk_camera_vanity_reset(&A.camera, 0);
        A.player.sneaking = 0;
        osk_player_set_height_scale(&A.player, app_chargen_height());
        A.camera.has_smooth = 0; /* snap cleanly to standing eye height on the first post-chargen frame */
        A.camera.mode = ((QG.controls & OSK_QCTL_CAMSWITCH) || QG.ai_driven) ? OSK_CAMERA_FIRST : (OskCameraMode)saved_mode;
        A.camera.yaw = yaw, A.camera.pitch = pitch;
        active = 0;
    }
}

/* W2 capture mode: fixed free camera (eye position, radians as osk-view: yaw 0 = north, clockwise). */
void osk_app_set_camera(const f32 pos[3], f32 yaw, f32 pitch) {
    osk_camera_vanity_reset(&A.camera, 0);
    A.camera.mode = OSK_CAMERA_FREE;
    memcpy(A.camera.pos, pos, sizeof A.camera.pos);
    A.camera.yaw = yaw;
    A.camera.pitch = pitch;
}

/* Placeholder clear-day lighting until engine/env (Agent W) provides weather/time of day. */
static void fill_lighting(OskFrameView *v) {
    const f32 sun[3] = {0.35f, 0.25f, 0.90f};
    f32 l = sqrtf(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
    for (int i = 0; i < 3; i++) v->sun_dir[i] = sun[i] / l;
    v->sun_color[0] = 1.00f; v->sun_color[1] = 0.94f; v->sun_color[2] = 0.82f;
    v->ambient_color[0] = 0.40f; v->ambient_color[1] = 0.43f; v->ambient_color[2] = 0.50f;
    v->fog_color[0] = 0.62f; v->fog_color[1] = 0.70f; v->fog_color[2] = 0.80f;
    v->fog_near = 4000.f;
    v->fog_far = OSK_CELL_SIZE * (f32)(A.cfg.terrain_radius + 1) * 1.5f;
    v->time_of_day = 12.f;
}

static void map_place(OskAppFrame *F) {
    static u32 found; /* this interior's way out */
    if (!DR.interior) {
        found = 0;
        memcpy(F->map_pos, A.player.pos, sizeof F->map_pos);
        F->map_heading = A.camera.yaw;
        F->map_world = DR.cur_world;
        return;
    }
    const OskWorldCell *c;
    if (found == DR.interior_cell || !osk_world_ready_cells(&c, 1)) return;
    found = DR.interior_cell;
    for (u32 k = 0; k < c->door_count; k++)
        if (c->doors[k].dest_world_form_id) {
            memcpy(F->map_pos, c->doors[k].dest_pos, sizeof F->map_pos);
            F->map_heading = c->doors[k].dest_rot[2];
            F->map_world = c->doors[k].dest_world_form_id;
            return;
        }
}

/* ------------------------------------------------------------------ the map screen */
#define MAP_WEATHER 0xA6858u /* WorldMapWeather */
const OskAppFrame *osk_app_map_frame(u32 world, const f32 eye[3], f32 yaw, f32 pitch) {
    static OskAppFrame M;
    osk_frame_next();
    osk_stream_pump(1500);
    OskGameSettings set = A.settings;
    set.z_near = 4000.f;
    set.z_far = 400000.f;
    OskCamera cam;
    osk_camera_init(&cam, &set, yaw);
    cam.mode = OSK_CAMERA_FREE;
    cam.pitch = pitch;
    cam.depth_zero_to_one = 1;
    memcpy(cam.pos, eye, sizeof cam.pos);
    memset(&M, 0, sizeof M);
    osk_camera_frame_view(&cam, &M.view);
    if (A.env_ok) {
        OskEnv env = A.env;
        OskEnvState st;
        osk_env_set_exterior(&env, world);
        osk_env_force_weather(&env, MAP_WEATHER, 1);
        osk_env_evaluate(&env, &st);
        osk_env_apply_frame_view(&st, &M.view);
        /* fitted to pictures of the real map */
        M.view.grade[1][3] += 0.025f;
        M.view.grade[2][3] += 0.035f;
        for (int i = 0; i < 3; i++) M.view.water_mult[i] = 1.2f;
    } else {
        fill_lighting(&M.view);
    }
    M.view.interior = 0;
    M.view.time_seconds = A.frame.view.time_seconds;
    M.draws.items = (OskDrawItem *)osk_frame_alloc(sizeof(OskDrawItem) * 512, 16);
    M.draws.capacity = M.draws.items ? 512 : 0;
    const int ready = osk_world_map_draw(world, &M.view, &M.draws);
    audio_frame(&A.frame.view, A.frame.hour, 0);
    osk_res_update();
    return ready ? &M : NULL;
}

const OskAppFrame *osk_app_local_map_frame(const f32 centre[2], f32 width) {
    static OskAppFrame M;
    const f32 height = width * 9.f / 16.f, up = 8000.f, z0 = -30000.f, z1 = 40000.f; /* seen: from z0 to z1 below the eye */
    osk_frame_next();
    osk_stream_pump(1500);
    memset(&M, 0, sizeof M);
    OskFrameView *v = &M.view;
    v->cam_pos[0] = centre[0];
    v->cam_pos[1] = centre[1];
    v->cam_pos[2] = A.player.pos[2] + up;
    const f32 sx = 2.f / width, sy = 2.f / height, sz = 1.f / (z1 - z0), lit = DR.interior ? 0.5f : 1.f;
    for (int i = 0; i < 3; i++) {
        v->view[i * 5] = 1.f;
        v->view[i * 4 + 3] = -v->cam_pos[i];
        v->grade[i][i] = 1.f;
        v->ambient_matrix[i][2] = 0.3f * lit;
        v->ambient_matrix[i][3] = v->ambient_color[i] = 0.8f * lit;
        v->sun_color[i] = 1.2f * lit;
    }
    v->view[15] = v->proj[15] = 1.f;
    v->proj[0] = sx;
    v->proj[5] = sy;
    v->proj[10] = -sz;
    v->proj[11] = -z0 * sz;
    for (int c = 0; c < 4; c++) {
        v->view_proj[c] = sx * v->view[c];
        v->view_proj[4 + c] = sy * v->view[4 + c];
        v->view_proj[8 + c] = -sz * v->view[8 + c];
        v->view_proj[12 + c] = v->view[12 + c];
    }
    v->view_proj[11] -= z0 * sz;
    v->fov_y = 2.f * atanf(height * 0.5f / up);
    v->z_near = 10.f;
    v->z_far = z1;
    v->fog_far = 1.f;
    v->sun_dir[0] = -0.4f, v->sun_dir[1] = 0.4f, v->sun_dir[2] = 0.825f;
    v->env_valid = v->interior = v->local_map = 1;
    M.draws.items = (OskDrawItem *)osk_frame_alloc(sizeof(OskDrawItem) * A.cfg.max_draws, 16);
    M.draws.capacity = M.draws.items ? A.cfg.max_draws : 0;
    osk_world_build_draws(v, &M.draws);
    audio_frame(&A.frame.view, A.frame.hour, 0);
    osk_res_update();
    return &M;
}

const OskUiLocalMap *osk_app_local_map(void) {
    static OskUiLocalMap L;
    const OskWorldCell *c[64];
    const u32 n = osk_world_ready_cells(c, OSK_ARRAY_COUNT(c));
    memset(&L, 0, sizeof L);
    L.area[0] = L.area[1] = 1e9f;
    L.area[2] = L.area[3] = -1e9f;
    for (u32 i = 0; i < n; i++) {
        for (u32 k = 0; k < 2; k++) {
            f32 lo = (f32)(k ? c[i]->grid_y : c[i]->grid_x) * OSK_CELL_SIZE, hi = lo + OSK_CELL_SIZE;
            if (c[i]->interior) {
                lo = 1e9f, hi = -1e9f;
                for (u32 r = 0; r < c[i]->ref_count; r++) {
                    const f32 at = c[i]->refs[r].world[k * 4 + 3];
                    if (at < lo) lo = at;
                    if (at > hi) hi = at;
                }
            }
            if (lo < L.area[k]) L.area[k] = lo;
            if (hi > L.area[k + 2]) L.area[k + 2] = hi;
        }
        for (u32 k = 0; k < c[i]->door_count && L.door_count < OSK_ARRAY_COUNT(L.doors); k++) {
            const OskDoorLink *d = &c[i]->doors[k];
            if (d->ref_index >= c[i]->ref_count) continue;
            const f32 *w = c[i]->refs[d->ref_index].world;
            for (u32 a = 0; a < 3; a++) L.doors[L.door_count].pos[a] = w[a * 4 + 3];
            char *name = L.doors[L.door_count++].name;
            form_name(d->dest_cell_form_id, name, sizeof L.doors[0].name);
            if (!name[0]) form_name(d->dest_world_form_id, name, sizeof L.doors[0].name);
        }
    }
    if (DR.interior) form_name(DR.interior_cell, L.name, sizeof L.name);
    else if (CB.location[0]) snprintf(L.name, sizeof L.name, "%s", CB.location);
    else form_name(DR.cur_world, L.name, sizeof L.name);
    return &L;
}

/* The hours a fast travel to pos takes: a run of 370 units a second at the game's timescale of 20 */
static int fast_travel_hours(const f32 pos[3]) {
    const f32 dx = pos[0] - A.frame.map_pos[0], dy = pos[1] - A.frame.map_pos[1];
    return (int)(sqrtf(dx * dx + dy * dy) / 370.f * 20.f / 3600.f + 0.5f);
}
static int (*s_save_now)(int reason);
void osk_app_set_save_now(int (*fn)(int reason)) { s_save_now = fn; }

/* TESV.exe asks in this order. */
static int player_in_air(void) { return !A.player.grounded && !A.player.swimming && !s_mount.active; }
static int player_alarm(void) { return s_arrest.guard != 0; }
const char *osk_app_no_travel(void) {
    if (CB.pc.in_combat) return ui_text("sNoFastTravelHostileActorsNear", "You cannot fast travel when enemies are nearby.");
    if (player_alarm()) return ui_text("sNoFastTravelAlarm", "You cannot fast travel while guards are pursuing you.");
    if (osk_app_overencumbered()) return ui_text("sNoFastTravelOverencumbered", "You cannot fast travel while overencumbered.");
    if (app_magic_player_hurting()) return ui_text("sFastTravelNoTravelHealthDamage", "You can't fast travel while taking health damage.");
    if (s_no_fast_travel) return ui_text("sNoFastTravelScriptBlock", "Fast travel is currently unavailable from this location.");
    if (player_in_air()) return ui_text("sNoFastTravelInAir", "You cannot fast travel while jumping or falling.");
    if (DR.interior || (osk_world_flags() & 2u)) /* WRLD DATA "Can't Fast Travel": Sovngarde, Blackreach, Skuldafn */
        return ui_text("sNoFastTravelCell", "You cannot fast travel from this location.");
    return NULL;
}
const char *osk_app_no_rest(int sleep) {
#define REST(what, text) return sleep ? ui_text("sNoSleep" what, "You cannot sleep " text) : ui_text("sNoWait" what, "You cannot wait " text)
    int no_wait = 0;
    if (osk_quest_app_sys()) (void)osk_quest_in_chargen(osk_quest_app_sys(), NULL, &no_wait, NULL);
    if (no_wait) REST("InCell", "in this location.");
    if (s_trespass.cell && DR.interior && DR.interior_cell == s_trespass.cell) {
        if (s_trespass.t > 0.f) REST("WarnToLeave", "while being asked to leave.");
        REST("Trespass", "while trespassing.");
    }
    if (player_in_air()) REST("InAir", "in the air.");
    if (player_alarm()) REST("WhileAlarm", "while guards are pursuing you.");
    if (CB.pc.in_combat) REST("HostileActorsNear", "when enemies are nearby.");
    if (app_magic_player_hurting()) REST("TakingHealthDamage", "while taking health damage.");
#undef REST
    return NULL;
}
OskResult osk_app_fast_travel(u32 world, const f32 pos[3], f32 heading) {
    const int hours = fast_travel_hours(pos);
    Travel d;
    memset(&d, 0, sizeof d);
    d.world = world ? world : DR.cur_world;
    memcpy(d.pos, pos, sizeof d.pos);
    d.heading = heading;
    if (!door_dest_exists(&d)) return OSK_ERR_NOT_FOUND;
    if (s_no_fast_travel) {
        osk_app_message(osk_app_no_travel());
        return OSK_ERR_NOT_FOUND;
    }
    const int saved = s_save_now && s_save_now(OSK_AUTOSAVE_TRAVEL);
    mount_left();
    osk_mount_fast_travel_transfer(&s_mount, pos, heading);
    travel_begin_ex(&d, FAST_TRAVEL_FADE_S, 0.f, FAST_TRAVEL_FADE_S);
    DR.save_on_arrival = saved ? 0 : OSK_AUTOSAVE_TRAVEL;
    for (int i = 0; i < hours; i++) osk_app_hour_passes(0, 0, 0);
    return OSK_OK;
}

/* A cave's mouth: walked into, it is gone through (a DOOR's "Automatic"). One the player arrives at waits until he has
 * been away from it. Its marker's inner ring is 256 across the radius. */
static void door_auto(void) {
    static u32 inside;
    const OskWorldCell *cells[64];
    const OskDoorLink *in = NULL;
    u32 one;
    if (!(A.frame_index % 4u) && !A.snap_pending) {
        const u32 n = osk_world_ready_cells(cells, 64);
        for (u32 i = 0; i < n && !in; i++)
            for (u32 k = 0; k < cells[i]->door_count; k++) {
                const OskDoorLink *l = &cells[i]->doors[k];
                if (l->ref_index >= cells[i]->ref_count || l->flags & OSK_DOORLINK_DEST_UNRESOLVED) continue;
                const OskCellRef *r = &cells[i]->refs[l->ref_index];
                /* AutoLoadMarker01's box, 1200 x 1200 x 256 with the door's turn and scale: Skyrim puts who comes out right
                 * outside of it, and its navmesh ends there (at 256 units, as this was, a wall came first in some caves) */
                const f32 dx = r->pos[0] - A.player.pos[0], dy = r->pos[1] - A.player.pos[1], c = cosf(r->rot[2]), s = sinf(r->rot[2]), half = 600.f * r->scale;
                f32 dz = A.player.pos[2] - r->pos[2], front[3], top = 256.f * r->scale;
                if (fabsf(c * dx - s * dy) > half || fabsf(s * dx + c * dy) > half || !ui_row("DAUT", r->base_form_id, &one, sizeof one)) continue;
                /* the floor well under its origin, or over it: from the spot its own travellers come out at (Haemar's Cavern
                 * 355 lower). Solitude's DoorToMarket lies 610 units below its spot on the market, by the windmill: there
                 * only right at the way down to the docks */
                if ((dz < -128.f || dz > top) && osk_quest_door_front(osk_quest_app_sys(), l->ref_form_id, front)) {
                    const f32 up = fabsf(front[2] - r->pos[2]), out = hypotf(front[0] - r->pos[0], front[1] - r->pos[1]);
                    if (up < 420.f ? out < 1.5f * half : out < 256.f && dx * dx + dy * dy < 256.f * 256.f) dz = A.player.pos[2] - front[2];
                }
                if (dz < -128.f || dz > top || !osk_world_ref_enabled(cells[i]->id, l->ref_index)) continue;
                in = l;
                break;
            }
        /* let out by a door inside an auto door's reach (from the docks onto Solitude's market, the spot DoorToMarket's
         * own travellers come out at), he is not sent straight back: that door waits until he has left its box
         * or walked 24 nearer to it. So does one a save is loaded beside. Put down there any other way
         * (the run's travel), it takes him as Skyrim's trigger would. */
        static u32 arr_space;
        static f32 arr[3], arr_d, was[3];
        static int armed = 1;
        const u32 space = DR.interior ? DR.interior_cell : DR.cur_world;
        if (DR.phase == OSK_APP_TRANSITION_NONE) {
            if (s_door_arrival || space != arr_space || hypotf(A.player.pos[0] - was[0], A.player.pos[1] - was[1]) > 300.f) /* (put down elsewhere) */
                {
                arr_space = space, memcpy(arr, A.player.pos, 12), arr_d = -1.f;
                armed = !(s_door_arrival && hypotf(A.player.pos[0] - s_door_out[0], A.player.pos[1] - s_door_out[1]) < 300.f);
                s_door_arrival = 0;
            }
            memcpy(was, A.player.pos, 12);
        }
        if (!armed && in) {
            const OskCellRef *r = NULL;
            for (u32 i = 0; i < n && !r; i++)
                if (in >= cells[i]->doors && in < cells[i]->doors + cells[i]->door_count) r = &cells[i]->refs[in->ref_index];
            const f32 d = r ? hypotf(r->pos[0] - A.player.pos[0], r->pos[1] - A.player.pos[1]) : 0.f;
            if (arr_d < 0.f) arr_d = d;
            else if (d < arr_d - 24.f) armed = 1, inside = 0;
        } else if (!armed && n) armed = 1; /* came in clear of every auto door: nothing to hold */
        if (!in) inside = 0;
        else if (!armed) inside = in->ref_form_id;
        else if (s_mount.active) {
            if (inside != in->ref_form_id) {
                inside = in->ref_form_id;
                osk_app_message("You cannot use auto doors while on a horse."); /* sNotAllowedToUseAutoDoorsWhileonHorse */
            }
        } else if (inside != in->ref_form_id && A.camera.mode != OSK_CAMERA_FREE && !(CB.ok && CB.pc.dead) && !QG.ai_driven && !QG.riding && !osk_dialogue_active()) {
            inside = in->ref_form_id;
            door_go_ex(in, 1);
        } else inside = in->ref_form_id;
    }
}

/* Test player (OSK_BOT on the host, osk_app_set_bot elsewhere): walks to what the journal's marker points at, through
 * doors, so a quest can be seen to play without anyone at the stick. */
static struct { int on; f32 pts[OSK_NAV_MAX_PATH][3]; u32 n; f32 plan_t, act_t, log_t, stuck_t, out_t, out_yaw, there, last[3], goal[3]; OskQuestTarget t; int have; } BOT;
void osk_app_set_bot(int on) { BOT.on = s_bot = on; }
#define WATCH_FRAMES 45u
void osk_app_watch(u32 ref, f32 every) { memset(&WATCH, 0, sizeof WATCH), WATCH.ref = ref, WATCH.every = every; }
static int mq_shot_due(void);
int osk_app_watch_due(void) { return WATCH.due || mq_shot_due(); }
/* A place in the open from which nothing stands in front of `to`: before him and to his side first, then all round. */
static int watch_place(const f32 to[3], f32 heading, f32 off[3]) {
    static const f32 far[3] = {1500.f, 1050.f, 2100.f}, up[4] = {0.12f, 0.45f, -0.2f, 0.9f};
    for (u32 r = 0; r < 3; r++)
        for (u32 u = 0; u < 4; u++)
            for (u32 k = 0; k < 12; k++) {
                const f32 w = heading + 0.7f + 0.5235988f * (f32)((k & 1u) ? -(s32)((k + 1u) / 2u) : (s32)(k / 2u));
                const f32 o[3] = {sinf(w) * cosf(up[u]) * far[r], cosf(w) * cosf(up[u]) * far[r], sinf(up[u]) * far[r]};
                const f32 at[3] = {to[0] + o[0], to[1] + o[1], to[2] + o[2]}, down[3] = {0.f, 0.f, -1.f};
                OskRayHit hit;
                if (!app_stealth_los(NULL, at, to) || !app_stealth_los(NULL, to, at)) continue;
                if (A.col && (!osk_collision_raycast(A.col, at, down, 8000.f, &hit) || hit.distance < 80.f)) continue; /* under the ground, or in it */
                memcpy(off, o, 12);
                return 1;
            }
    return 0;
}
static void watch_view(OskFrameView *v, f32 dt) {
    OskActorState as;
    OskQuestSys *qs = osk_quest_app_sys();
    OskQuestAiDirective q;
    WATCH.due = 0;
    if (!WATCH.ref || !osk_actors_get_loaded(WATCH.ref, &as)) { WATCH.frames = 0, WATCH.from = 0; return; }
    memset(&q, 0, sizeof q);
    if (qs) osk_quest_ai_directive(qs, WATCH.ref, &q);
    WATCH.t += dt;
    if (!WATCH.frames && ((q.fly == OSK_QAI_FLY_SITS && WATCH.fly != q.fly) || q.act_n > WATCH.act_n) && WATCH.t < WATCH.every - 0.8f)
        WATCH.t = WATCH.every - 0.8f; /* he is down, or shouts: the flame is out by the time of the picture */
    WATCH.fly = q.fly, WATCH.act_n = q.act_n;
    if (WATCH.t < WATCH.every) return;
    OskCamera c = A.camera;
    const int hole = q.fly == OSK_QAI_FLY_SITS && q.perch == OSK_QAI_PERCH_HOLE; /* his head is in the tower, the rest of him outside */
    const f32 sh = sinf(as.heading), ch = cosf(as.heading), up = (hole ? 370.f : 120.f) * as.scale;
    const f32 head[3] = {as.pos[0] + (hole ? sh * 300.f : 0.f), as.pos[1] + (hole ? ch * 300.f : 0.f), as.pos[2] + up};
    const f32 body[3] = {as.pos[0] - (hole ? sh * 500.f : 0.f), as.pos[1] - (hole ? ch * 500.f : 0.f), as.pos[2] + up};
    if (!WATCH.frames || (WATCH.from == 2 && !app_stealth_los(NULL, (const f32[3]){body[0] + WATCH.off[0], body[1] + WATCH.off[1], body[2] + WATCH.off[2]}, body))) {
        const f32 e[3] = {head[0] - c.pos[0], head[1] - c.pos[1], head[2] - c.pos[2]};
        const int sees = e[0] * e[0] + e[1] * e[1] + e[2] * e[2] < 5000.f * 5000.f && app_stealth_los(NULL, c.pos, head);
        /* every other one with the player's own eyes, when he has him in sight */
        WATCH.from = sees && (WATCH.taken & 1u) ? 1 : watch_place(body, hole ? as.heading + 3.1415927f : as.heading, WATCH.off) ? 2 : 1;
    }
    const f32 *to = WATCH.from == 2 ? body : head;
    if (WATCH.from == 2) for (int k = 0; k < 3; k++) c.pos[k] = to[k] + WATCH.off[k];
    const f32 d[3] = {to[0] - c.pos[0], to[1] - c.pos[1], to[2] - c.pos[2]}, flat = sqrtf(d[0] * d[0] + d[1] * d[1]);
    c.yaw = atan2f(d[0], d[1]);
    c.pitch = atan2f(d[2], flat + 1.f);
    c.roll = 0.f;
    osk_camera_frame_view(&c, v);
    if (++WATCH.frames < WATCH_FRAMES) return;
    WATCH.due = 1, WATCH.t = 0.f, WATCH.frames = 0;
    OSK_LOGI("watch: picture %u of %08x (%s) at %.0f %.0f %.0f, %.0f away, seen %u, package %08x proc %u fly %u perch %u act %u, stages %d / %d", (unsigned)++WATCH.taken,
             (unsigned)WATCH.ref, WATCH.from == 2 ? "free" : "player", (double)as.pos[0], (double)as.pos[1], (double)as.pos[2], (double)sqrtf(flat * flat + d[2] * d[2]), as.visible,
             (unsigned)q.package, q.proc, (unsigned)q.fly, (unsigned)q.perch, (unsigned)q.act_n, qs ? osk_quest_get_stage(qs, 0x0003372Bu) : 0,
             qs ? osk_quest_get_stage(qs, 0x000D0593u) : 0);
}
static int watch_free(void) { return WATCH.from == 2 && (WATCH.frames || WATCH.due); }

/* ------------------------------------------------------------------ main-quest run (bot "mq": bot.txt / OSK_BOT=mq)
 * The test player plays the whole main quest: he follows the main quest's markers (bot_frame), talks (picks the topics
 * he has not heard yet), fights (immortal: a fight never ends the run), is carried to targets far away (as fast travel
 * would), and pictures are taken at every stage. A main quest that does not move on for MQ_STUCK_S seconds is logged
 * "mq: STUCK" with what he saw and pushed on to its next stage ("mq: FORCED"): every such line is a bug to fix. */
#define MQ_STUCK_S 300.f
#define MQ_SPRINT_MARK 0x0003FB00u /* where the Whirlwind Sprint is shown from (MQ105SprintTriggerREF) */
static int con_go(const f32 pos[3], f32 heading, u32 world, u32 cell);
static const OskRecQust *con_quest(const char *id, u32 *form);
static int con_kill(void *u, u32 ref);
static int con_complete_quest(void *u, const char *id);
/* the main quest in order (Skyrim.esm editor ids): MQ101 .. MQ105, MQ105Ustengrav (The Horn of Jurgen Windcaller), MQ106 ..
 * MQ206, MQ301 .. MQ305 (Dragonslayer; MQ306 is the epilogue that runs after it) */
static u32 k_mq[32] = {0x0003372Bu, 0x0004E50Du, 0x000D0800u, 0x0002610Cu, 0x000242BAu, 0x000713DCu, 0x00032926u,
                           0x00035D5Fu, 0x00036191u, 0x00036192u, 0x0002D515u, 0x0002D516u, 0x00036193u, 0x00044C56u,
                           0x00045923u, 0x00046EF0u, 0x00046EF1u, 0x00046EF2u};
static u32 k_mq_n = 18;
static int s_mq_line; /* OSK_BOT=mq:C00,C01,...: another quest line instead, by editor or form ids, each started when the one before is done */
static struct {
    int on, done, shot, shot_next;
    f32 t, since, dlg_t, travel_t, fight_t, shot_t, log_t, best, best_t, shout_t, shout_hold, shout_yaw, shout_pitch;
    u32 sig, forced, travels, assists, shots, said[16], nsaid, said_to, nearly;
    int last[OSK_ARRAY_COUNT(k_mq)];
} MQ;
static struct { u32 ref; f32 until; } s_mq_out[8]; /* people he has nothing new to say to (an optional "Talk to Arngeir"
                                                   * kept him from MQ301's real objectives for an hour) */
static f32 s_mq_clock;
static int mq_talked_out(u32 ref) {
    for (u32 i = 0; ref && i < 8; i++)
        if (s_mq_out[i].ref == ref && s_mq_out[i].until > s_mq_clock) return 1;
    return 0;
}
/* someone with a line of the quest (*(u32 *)user) not heard yet, alive, not talked out (osk_quest_alias_targets) */
static int mq_talked_out(u32 ref);
/* Seconds the bot has stood within 600 units of its person without coming 40 units nearer (0 when not). */
static f32 mq_held_near(f32 dx, f32 dy, f32 dt) {
    static u32 ref;
    static f32 t, best;
    const f32 d = sqrtf(dx * dx + dy * dy);
    if (ref != BOT.t.alias_ref || d > 600.f || d < best - 40.f) ref = BOT.t.alias_ref, t = 0.f, best = d;
    else t += dt;
    return t;
}
static int mq_has_new_line(void *user, u32 ref) {
    OskActorState as;
    if (mq_talked_out(ref) || (osk_actors_get_loaded(ref, &as) && (as.dead || as.combat))) return 0;
    return osk_dialogue_quest_topic(ref, *(const u32 *)user) != 0;
}
static void mq_talked_out_add(u32 ref) {
    u32 k = 0;
    for (u32 i = 0; i < 8; i++)
        if (s_mq_out[i].ref == ref || s_mq_out[i].until < s_mq_out[k].until) k = i;
    s_mq_out[k].ref = ref, s_mq_out[k].until = s_mq_clock + 240.f;
}
int osk_app_mq_state(void) { return MQ.on ? 1 + MQ.done : 0; }
u32 osk_app_mq_nearly_stuck(void) { return MQ.nearly; } /* counts up 30 s before each STUCK (a save there repeats it) */
static int mq_quest(const OskQuestSys *qs, u32 q) {
    if (s_mq_line) {
        for (u32 i = 0; i < k_mq_n; i++) if (k_mq[i] == q) return 1;
        return 0;
    }
    const char *e = qs ? osk_quest_edid(qs, q) : NULL;
    return e && e[0] == 'M' && e[1] == 'Q' && e[2] >= '0' && e[2] <= '9';
}
/* the main quest the player is on: the first that runs and is not done */
static u32 mq_current(const OskQuestSys *qs) {
    for (u32 i = 0; i < k_mq_n; i++)
        if (osk_quest_is_running(qs, k_mq[i]) && !osk_quest_is_completed(qs, k_mq[i])) return k_mq[i];
    return 0;
}
int osk_app_mq_stage(void) { /* of that quest */
    const OskQuestSys *qs = osk_quest_app_sys();
    const u32 q = qs && MQ.on ? mq_current(qs) : 0;
    return q ? osk_quest_get_stage(qs, q) : -1;
}
const char *osk_app_mq_quest(void) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const u32 q = qs && MQ.on ? mq_current(qs) : 0;
    return q ? osk_quest_edid(qs, q) : "-";
}
/* con_go, onto the floor under (or just over) the place when it is in this space: a trigger's centre or a marker can be
 * below the floor, and he fell through High Hrothgar for good */
static f32 s_mq_entry[3]; /* where he came into this space (a door's marker, a teleport with a floor) */
static u32 s_mq_entry_w, s_mq_entry_c, s_mq_entry_ok;
static int mq_floor(f32 p[3], f32 z) { /* the nearest floor under (p.x, p.y) from a little above z, then higher */
    static const f32 down[3] = {0.f, 0.f, -1.f};
    OskRayHit hit;
    for (int k = 0; k < 4; k++) {
        const f32 o[3] = {p[0], p[1], z + 120.f + 200.f * (f32)k};
        if (osk_collision_raycast(A.col, o, down, 3000.f, &hit) && hit.normal[2] > 0.5f) { p[2] = o[2] - hit.distance + 12.f; return 1; }
    }
    return 0;
}
/* A place a person can stand: on the navmesh, with a floor at its height and room overhead. A floor alone will not do:
 * between the shells of a cave's rock there are floors too, under the real one, and he fell out of the world off them
 * (Helgen's cave, 000F5BC5 and 000BA02E: 148 times in one run). */
static int mq_stands(void *user, f32 p[3]) {
    (void)user;
    static const f32 down[3] = {0.f, 0.f, -1.f}, up[3] = {0.f, 0.f, 1.f};
    f32 z;
    OskRayHit hit;
    if (!A.col || !osk_nav_over(p, &z)) return 0;
    const f32 o[3] = {p[0], p[1], z + 60.f};
    if (!osk_collision_raycast(A.col, o, down, 120.f, &hit) || hit.normal[2] < 0.7f) return 0;
    const f32 f[3] = {p[0], p[1], o[2] - hit.distance + 8.f};
    if (osk_collision_raycast(A.col, f, up, 128.f, &hit)) return 0;
    p[2] = f[2];
    return 1;
}
static int mq_go(const f32 pos[3], f32 heading, u32 world, u32 cell) {
    f32 p[3] = {pos[0], pos[1], pos[2]};
    const f32 dx = pos[0] - A.player.pos[0], dy = pos[1] - A.player.pos[1];
    if (space_is_here(world, cell) && A.col && (cell || dx * dx + dy * dy < 6000.f * 6000.f)) { /* (far outdoors: not loaded yet) */
        int ok = mq_floor(p, pos[2]);
        for (int r = 1; !ok && r <= 6; r++) /* no floor right there (a trigger box over a drop): the nearest one around it */
            for (int a = 0; !ok && a < 8; a++) {
                p[0] = pos[0] + 96.f * (f32)r * cosf((f32)a * 0.785398f), p[1] = pos[1] + 96.f * (f32)r * sinf((f32)a * 0.785398f);
                ok = mq_floor(p, pos[2]);
            }
        if (!ok) {
            OSK_LOGW("mq: no floor near (%.0f %.0f %.0f): not going there", (double)pos[0], (double)pos[1], (double)pos[2]);
            return 0;
        }
        memcpy(s_mq_entry, p, 12), s_mq_entry_w = world, s_mq_entry_c = cell, s_mq_entry_ok = 1;
    }
    return con_go(p, heading, world, cell);
}
static void mq_force(OskQuestSys *qs, u32 q) {
    u32 f = 0;
    char id[16];
    snprintf(id, sizeof id, "%X", (unsigned)q);
    const OskRecQust *r = con_quest(id, &f);
    const u32 *rows = r ? (const u32 *)osk_rec_list(osk_quest_tables(qs)->qust, r->stages, 4) : NULL;
    if (q == 0x0002D516u && osk_quest_get_stage(qs, q) == 80) { /* MQ205 80: Alftand and Blackreach skipped, the Elder
        * Scroll taken as at the Tower of Mzark (its activator gives it; MQ206 reads it at the Time-Wound) */
        OSK_LOGW("mq: FORCED MQ205 80: the Elder Scroll taken from its activator 00088268");
        if (osk_quest_activate(qs, 0x00088268u, 0x14u) && osk_quest_get_stage(qs, q) != 80) { MQ.forced++; return; }
    }
    const int now = osk_quest_get_stage(qs, q);
    for (u32 i = 0; rows && i < r->stages.count; i++) {
        const int st = (int)rows[i * 4u];
        if (st <= now || osk_quest_stage_done(qs, q, (u32)st)) continue;
        MQ.forced++;
        OSK_LOGW("mq: FORCED %s %d -> %d (forced %u so far)", osk_quest_edid(qs, q), now, st, (unsigned)MQ.forced);
        osk_quest_set_stage(qs, q, (u32)st);
        return;
    }
    OSK_LOGW("mq: FORCED %s %d: no later stage, completing it", osk_quest_edid(qs, q), now);
    MQ.forced++;
    con_complete_quest(NULL, id);
}
static int mq_superseded(OskQuestSys *qs, const OskQuestTarget *t, u32 n, u32 i);
/* The quests' targets for the main-quest run. When the main quest shows none here indoors, those it hides (the Dragonstone's
 * is off inside Bleak Falls Barrow till the boss is up: he went for the exit's markers instead and back, MQ103 100). */
static u32 mq_targets(OskQuestSys *qs, OskQuestTarget *t, u32 cap) {
    u32 n = osk_quest_active_targets(qs, t, cap);
    if (!MQ.on || !DR.interior || !cap) return n;
    for (u32 i = 0; i < n; i++)
        if (mq_quest(qs, t[i].quest)) return n;
    const u32 q = mq_current(qs);
    for (u32 o = 0; q && o < 400u; o++) {
        const int st = osk_quest_objective_state(qs, q, o);
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        OskQuestTarget h[4];
        const u32 k = osk_quest_objective_targets_hidden(qs, q, o, h, 4);
        for (u32 i = 0; i < k; i++) {
            if (h[i].cell != DR.interior_cell || h[i].door) continue;
            /* Bleak Falls Barrow: he who has the Dragonstone sleeps till the word is learned, within 300 units of the wall's
             * marker 000709D4 (WordWallTriggerScript then enables 000493B7, which wakes him) */
            if (q == 0x000D0800u && h[i].cell == 0x000371DDu && osk_quest_ref_disabled(qs, 0x000493B7u) > 0) {
                h[i].pos[0] = -7725.f, h[i].pos[1] = 0.f, h[i].pos[2] = 640.f;
                h[i].alias_ref = 0;
            }
            if (n == cap) n--;
            memmove(t + 1, t, n * sizeof *t);
            t[0] = h[i];
            return n + 1;
        }
    }
    return n;
}
static struct { u32 ref[16], n; } s_mq_beaten; /* foes the fight's help beat down to 10% health (once each) */
static struct { u32 form, n; } s_mq_trig_carry; /* the stage trigger the run was last carried to, and how often */
/* A scene of the main quest waiting for him to come near someone (only those: Alftand's own scene of J'darr and Umana
 * carried the run back up from Blackreach to the Animonculory, MQ205 80) */
static u32 mq_scene_player_goal(OskQuestSys *qs, f32 *within) {
    for (u32 i = 0; i < k_mq_n; i++) {
        const u32 who = osk_quest_scene_player_goal(qs, k_mq[i], within);
        if (who) return who;
    }
    return 0;
}
static int s_mq_puzzling; /* a puzzle in the way is being worked (the plan's puzzle block): no travel meanwhile */
static f32 s_mq_nearer_t; /* since the run last came 300 units nearer the target, talked, or saw a scene of whom it talked to */
static u32 s_mq_talked, s_mq_talked_sp; /* the last one it talked to, and where */
static void mq_frame(f32 dt) {
    OskQuestSys *qs = osk_quest_app_sys();
    MQ.shot = 0;
    if (!MQ.on || !qs || MQ.done || dt <= 0.f) return;
    static int line_read;
    if (!line_read) {
        const char *b = getenv("OSK_BOT"), *e = b ? strchr(b, ':') : NULL;
        line_read = 1;
        while (e && *e) {
            char id[64];
            u32 f = 0, l = (u32)strcspn(++e, ",");
            snprintf(id, sizeof id, "%.*s", (int)l, e);
            if (!s_mq_line) s_mq_line = 1, k_mq_n = 0;
            if (con_quest(id, &f) && k_mq_n < OSK_ARRAY_COUNT(k_mq)) k_mq[k_mq_n++] = f, OSK_LOGI("mq: line: %s %08x", id, (unsigned)f);
            else OSK_LOGW("mq: line: no quest %s", id);
            e += l;
        }
    }
    if (s_mq_line) { /* nothing of the line runs: the next of it */
        static f32 none_t;
        none_t = mq_current(qs) ? 0.f : none_t + dt;
        for (u32 i = 0; i < k_mq_n && none_t > 45.f; i++) {
            if (osk_quest_is_completed(qs, k_mq[i])) continue;
            OSK_LOGW("mq: STARTS %s: it had not begun by itself", osk_quest_edid(qs, k_mq[i]));
            osk_quest_start(qs, k_mq[i]);
            none_t = 0.f;
        }
    }
    s_mq_clock += dt;
    s_immortal = 1;
    if (MQ.since < MQ_STUCK_S - 30.f && MQ.since + dt >= MQ_STUCK_S - 30.f) MQ.nearly++;
    MQ.t += dt, MQ.since += dt, MQ.travel_t -= dt, MQ.log_t -= dt, s_mq_nearer_t += dt;
    { /* (Urag fetching the books, MQ205 50); not once he is left behind: Urag's scene in the Arcanaeum held the stall
       * timer at nothing while the run stood on a bridge in the Tower of Mzark for 16 minutes, MQ205 80) */
        const u32 sp = DR.interior ? DR.interior_cell : DR.cur_world;
        if (s_mq_talked && s_mq_talked_sp == sp && osk_quest_actor_in_scene(qs, s_mq_talked)) s_mq_nearer_t = 0.f;
    }
    { /* a fight is on the way too, five minutes of it at most (MQ203 10: thugs at the Ratway's last door held the run
       * 87 s, MQ205 80: Alftand's Sphere Guardian 120 s; the stall timer called both stuck) */
        static f32 fight_t;
        static u32 met[16], nmet;
        const u32 foe = bot_foe();
        int fresh = foe != 0; /* five minutes for each foe: a dungeon is one fight after another (Alftand's spiders, then
                               * its Centurion, MQ205 80: the run's whole stage had used the five up) */
        for (u32 k = 0; k < 16 && fresh; k++) fresh = met[k] != foe;
        if (fresh) met[nmet++ % 16u] = foe, fight_t = 0.f;
        fight_t = foe ? fight_t + dt : fight_t > 0.25f * dt ? fight_t - 0.25f * dt : 0.f;
        if (foe && fight_t < 300.f) s_mq_nearer_t = 0.f;
    }
    { /* on his way through a dungeon: 800 units further on than half a minute ago is going somewhere, though the way
       * winds off from the target and the path to it was not seen to shrink (Alftand's first hall, MQ205 80) */
        static f32 went_at[3], went_t;
        static u32 went_sp;
        const u32 sp = DR.interior ? DR.interior_cell : DR.cur_world;
        if (sp != went_sp) went_sp = sp, went_t = 0.f, memcpy(went_at, A.player.pos, 12);
        if ((went_t += dt) > 30.f) {
            const f32 gx = A.player.pos[0] - went_at[0], gy = A.player.pos[1] - went_at[1], gz = A.player.pos[2] - went_at[2];
            if (gx * gx + gy * gy + gz * gz > 800.f * 800.f) s_mq_nearer_t = 0.f;
            went_t = 0.f, memcpy(went_at, A.player.pos, 12);
        }
    }
    { /* travelled past Riften's gate guard: he would have opened the north gate. Locked, the only way out was by the jail's drain. */
        static u32 was;
        const u32 w = DR.interior ? 0 : DR.cur_world;
        if (w == 0x00016BB4u && was != w) osk_quest_ref_set_locked(qs, 0x00042284u, 0);
        was = w;
    }
    { /* a scene of the main quest waits on someone walking to it from far off: the run waits, as a player would, 20
       * minutes at most (Esbern from Riverwood to Karthspire's seal, MQ203 140) */
        static f32 waited, last_since;
        if (MQ.since + 0.5f < last_since) waited = 0.f; /* (a new stage) */
        if (osk_quest_scene_walker_coming(qs, k_mq, k_mq_n) && waited < 1200.f) waited += dt, MQ.since -= dt, s_mq_nearer_t = 0.f;
        last_since = MQ.since;
    }
    /* progress */
    u32 sig = 0;
    for (u32 i = 0; i < k_mq_n; i++) {
        const int st = osk_quest_get_stage(qs, k_mq[i]) + (osk_quest_is_completed(qs, k_mq[i]) ? 100000 : 0);
        sig = sig * 31u + (u32)st;
        if (st != MQ.last[i]) {
            OSK_LOGI("mq: %.0f s %s stage %d%s (cell %08x world %08x at %.0f %.0f %.0f, forced %u travels %u assists %u)", (double)MQ.t,
                     osk_quest_edid(qs, k_mq[i]), st % 100000, st >= 100000 ? " completed" : "", (unsigned)(DR.interior ? DR.interior_cell : 0),
                     (unsigned)DR.cur_world, (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (unsigned)MQ.forced,
                     (unsigned)MQ.travels, (unsigned)MQ.assists);
            MQ.last[i] = st;
        }
    }
    if (sig != MQ.sig) MQ.sig = sig, MQ.since = 0.f, MQ.best = 1e30f, MQ.shot_next = 1, MQ.shot_t = 0.f;
    int over = k_mq_n > 0;
    for (u32 i = 0; i < k_mq_n && s_mq_line; i++) over &= osk_quest_is_completed(qs, k_mq[i]) != 0;
    if (s_mq_line ? over : osk_quest_is_completed(qs, 0x00046EF2u)) { /* Dragonslayer */
        MQ.done = 1;
        OSK_LOGI("mq: MAIN QUEST COMPLETE after %.0f s: forced %u, travels %u, fight assists %u, pictures %u", (double)MQ.t,
                 (unsigned)MQ.forced, (unsigned)MQ.travels, (unsigned)MQ.assists, (unsigned)MQ.shots);
        return;
    }
    /* pictures: 3 s after every stage, and every 90 s */
    MQ.shot_t += dt;
    if ((MQ.shot_next && MQ.shot_t > 3.f) || MQ.shot_t > 90.f) {
        MQ.shot = 1, MQ.shot_next = 0, MQ.shot_t = 0.f, MQ.shots++;
        OSK_LOGI("mq: picture %u at %.0f s, %s stage %d", (unsigned)MQ.shots, (double)MQ.t, osk_app_mq_quest(), MQ.on && mq_current(qs) ? osk_quest_get_stage(qs, mq_current(qs)) : 0);
    }
    /* conversation: a topic not heard yet (a speech check only when it works), else goodbye */
    if (osk_dialogue_active()) {
        const OskDialogueView *v = osk_dialogue_view();
        MQ.dlg_t += dt;
        if (v->speaker != MQ.said_to) MQ.said_to = v->speaker, MQ.nsaid = 0;
        if (v->speaking) {
            if (MQ.dlg_t > 2.f) osk_dialogue_skip(), MQ.dlg_t = 0.f;
        } else if (MQ.dlg_t > 0.7f) {
            MQ.dlg_t = 0.f;
            int pick = -1;
            /* first a line with a script behind it: that is the one that moves the quest on (Balgruuf's "Are you ready to
             * spring the trap?": "I'm ready." sets MQ301 120, "Not quite yet." is listed first and does nothing) */
            /* and before all others those of the main quest that is on (Iddra's "Where's this dragon?", MQ106 65, has no script of
             * its own: asked about magic, wares and a room instead, she went in, and Delphine had left without the player) */
            const u32 now = mq_current(qs);
            for (int pass = 0; pass < 4 && pick < 0; pass++)
                for (u32 i = 0; i < v->nchoices && pick < 0; i++) {
                    u32 n = 0;
                    for (u32 k = 0; k < MQ.nsaid && k < 16; k++) n += MQ.said[k] == v->choice_topic[i];
                    /* not a follower's orders: "Wait here." to Esbern on the way to Riverwood left him in the Ratway
                     * (MQ203 10 forced) */
                    if (osk_dialogue_topic_quest(v->choice_topic[i]) == 0x000750BAu) continue; /* DialogueFollower */
                    if (pass < 2 && (!now || osk_dialogue_topic_quest(v->choice_topic[i]) != now)) continue;
                    if ((pass & 1 || v->choice_script[i]) && v->choice_new[i] && n < 2 && (!v->choice_check[i].kind || v->choice_check[i].passes)) pick = (int)i;
                }
            if (pick < 0) {
                if (v->nchoices) OSK_LOGI("mq: nothing new to say to %08x (%u topics): goodbye", (unsigned)v->speaker, (unsigned)v->nchoices);
                mq_talked_out_add(v->speaker);
                osk_dialogue_leave();
            } else {
                MQ.said[MQ.nsaid++ % 16] = v->choice_topic[pick];
                s_mq_nearer_t = 0.f, s_mq_talked = v->speaker, s_mq_talked_sp = DR.interior ? DR.interior_cell : DR.cur_world; /* a conversation is the way on (stall timer) */
                OSK_LOGI("mq: to %08x (%s): \"%s\" (topic %08x)", (unsigned)v->speaker, v->speaker_name ? v->speaker_name : "?",
                         v->choices[pick] ? v->choices[pick] : "", (unsigned)v->choice_topic[pick]);
                osk_dialogue_choose((u32)pick);
            }
        }
        return;
    }
    MQ.dlg_t = 0.f;
    { /* fell out of the world (under every floor): back to the last place he stood */
        static f32 ok_pos[3], fall_t;
        static u32 ok_w, ok_c;
        const u32 w = DR.interior ? 0 : DR.cur_world, c = DR.interior ? DR.interior_cell : 0;
        if (DR.phase == OSK_APP_TRANSITION_NONE && !(s_mq_entry_ok && s_mq_entry_w == w && s_mq_entry_c == c) &&
            (A.player.grounded || A.player.swimming)) /* came in through a door: its marker */
            memcpy(s_mq_entry, A.player.pos, 12), s_mq_entry_w = w, s_mq_entry_c = c, s_mq_entry_ok = 1;
        /* (on Helgen's block, or moved by a scene, he stands on nothing and falls nowhere) */
        f32 z_land = 0.f;
        if ((A.player.grounded || A.player.swimming) || QG.riding || QG.on_block || QG.ai_driven || DR.phase != OSK_APP_TRANSITION_NONE ||
            osk_collision_is_blocked_unloaded(A.col, A.player.pos[0], A.player.pos[1])) { /* (held till the land is there) */
            fall_t = 0.f;
            /* on the navmesh when the place has one: a ledge inside the rock is where he falls from, not where he stood */
            f32 z;
            const int on_mesh = osk_nav_locate(A.player.pos, &z) && fabsf(z - A.player.pos[2]) < 64.f;
            if ((A.player.grounded || A.player.swimming) && (on_mesh || !(w == ok_w && c == ok_c))) memcpy(ok_pos, A.player.pos, 12), ok_w = w, ok_c = c;
        } else if (w && !c && fall_t < 1.5f && fall_t + dt >= 1.5f && q3_ground(NULL, A.player.pos[0], A.player.pos[1], A.player.pos[2] + 30000.f, w, 0, &z_land)) {
            /* taken to somebody on the way elsewhere, whose place out of sight is in the air or in the rock: onto the land there */
            fall_t = 0.f;
            osk_app_teleport((const f32[3]){A.player.pos[0], A.player.pos[1], z_land + 20.f}, A.player.heading);
            OSK_LOGI("mq: onto the land at (%.0f %.0f %.0f)", (double)A.player.pos[0], (double)A.player.pos[1], (double)z_land);
        } else if ((fall_t += dt) > 8.f && !(ok_w + ok_c && w == ok_w && c == ok_c) && s_mq_entry_ok && s_mq_entry_w == w && s_mq_entry_c == c) {
            OSK_LOGW("mq: FELL out of the world at (%.0f %.0f %.0f) cell %08x before standing anywhere here: back to where he came in (%.0f %.0f %.0f)",
                     (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (unsigned)c, (double)s_mq_entry[0],
                     (double)s_mq_entry[1], (double)s_mq_entry[2]);
            osk_app_teleport((const f32[3]){s_mq_entry[0], s_mq_entry[1], s_mq_entry[2] + 20.f}, A.player.heading);
            fall_t = 0.f;
        } else if (fall_t > 8.f && ok_w + ok_c && w == ok_w && c == ok_c) {
            OSK_LOGW("mq: FELL out of the world at (%.0f %.0f %.0f) cell %08x: back to (%.0f %.0f %.0f)", (double)A.player.pos[0], (double)A.player.pos[1],
                     (double)A.player.pos[2], (unsigned)c, (double)ok_pos[0], (double)ok_pos[1], (double)ok_pos[2]);
            osk_app_teleport((const f32[3]){ok_pos[0], ok_pos[1], ok_pos[2] + 20.f}, A.player.heading);
            fall_t = 0.f;
        }
    }
    { /* a dragon that keeps to the air before he has Dragonrend (Mirmulnir, Sahloknir): he fights with a sword only,
       * so after a while it dies (its own death scripts run: the soul, the stage) */
        static f32 air_t;
        u32 air = 0;
        for (u32 i = 0; i < CB.cap_n && !air; i++) {
            const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
            const f32 ax = CB.caps[i].feet[0] - A.player.pos[0], ay = CB.caps[i].feet[1] - A.player.pos[1];
            OskActorState as;
            if (c && !(c->flags & OSK_CBT_F_DEAD) && (c->flags & OSK_CBT_F_HOSTILE) && ax * ax + ay * ay < 5000.f * 5000.f &&
                !bot_spares(CB.cap_ref[i]) && osk_actors_get_loaded(CB.cap_ref[i], &as) && as.dragon)
                air = CB.cap_ref[i];
        }
        air_t = air ? air_t + dt : 0.f;
        if (air_t > 180.f) {
            MQ.assists++;
            OSK_LOGW("mq: ASSIST: dragon %08x fought for 180 s, killed (assists %u)", (unsigned)air, (unsigned)MQ.assists);
            if (con_kill(NULL, air)) quest_on_kill(air, 0x14u);
            air_t = 0.f;
        }
    }
    /* a fight that goes on and on (a dragon in the air, a foe he cannot reach) */
    /* (a foe that steps in and out of reach, a skeever in the Ratway below his ledge, still counts: the clock stops
     * only after 20 s without one) */
    static f32 no_foe_t;
    if (bot_foe()) MQ.fight_t += dt, no_foe_t = 0.f;
    else if ((no_foe_t += dt) > 20.f) MQ.fight_t = 0.f;
    { /* a foe that holds him and that he has not struck for 25 s is out of his reach (a Falmer on a ledge above,
       * a Dwemer sphere behind its grate): past it, as a player would get past (MQ205 80: Alftand and Blackreach took
       * 40 minutes, most of it standing under such foes) */
        static u32 h_ref, h_hits;
        static f32 h_t;
        const u32 holds = bot_foe();
        OskCombatant *hc = holds ? osk_combatant_get(holds) : NULL;
        if (!hc || holds != h_ref) h_ref = holds, h_hits = hc ? hc->hits_taken : 0u, h_t = 0.f;
        else if (hc->hits_taken != h_hits) h_hits = hc->hits_taken, h_t = 0.f;
        else if ((h_t += dt) > 25.f) { /* (40 s: Alftand's two halls held 13 such, 900 s of the stage's 2400) */
            const u32 prot = qs ? osk_quest_actor_protection(qs, holds) : 0;
            MQ.assists++, h_t = 0.f;
            int was_beaten = 0;
            for (u32 k = 0; k < OSK_ARRAY_COUNT(s_mq_beaten.ref); k++) was_beaten |= s_mq_beaten.ref[k] == holds;
            if ((prot & (OSK_QACT_ESSENTIAL | OSK_QACT_PROTECTED)) && !was_beaten) { /* beaten down below (Tsun's trial,
                                                                                        * MQ304 140: left alone, the run
                                                                                        * stood before him 300 s) */
                MQ.fight_t = 151.f;
                OSK_LOGW("mq: ASSIST: essential %08x not struck for 25 s: the fight's help now", (unsigned)holds);
            } else if (prot & (OSK_QACT_ESSENTIAL | OSK_QACT_PROTECTED)) {
                CB.auto_skip[CB.auto_skip_n++ % 8] = holds;
                OSK_LOGW("mq: ASSIST: %08x out of his reach 25 s, essential: left alone (assists %u)", (unsigned)holds, (unsigned)MQ.assists);
            } else {
                OskActorState hs;
                const int hl = osk_actors_get_loaded(holds, &hs);
                OskRayHit hh;
                f32 hd[3] = {0.f, 0.f, 0.f}, hr = 1.f;
                const f32 he[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
                if (hl) for (int k = 0; k < 3; k++) hd[k] = hs.pos[k] + (k == 2 ? 64.f : 0.f) - he[k];
                hr = fmaxf(sqrtf(hd[0] * hd[0] + hd[1] * hd[1] + hd[2] * hd[2]), 1.f);
                for (int k = 0; k < 3; k++) hd[k] /= hr;
                const int wall = hl && osk_collision_raycast(A.col, he, hd, hr, &hh);
                u32 hb = 0;
                OSK_LOGW("mq: ASSIST: %08x out of his reach 25 s, killed (assists %u): %.0f away, %.0f up, combat %d, aims %d, behind %08x", (unsigned)holds, (unsigned)MQ.assists,
                         (double)hr, hl ? (double)(hs.pos[2] - A.player.pos[2]) : 0., hl ? hs.combat : -1, (int)hc->target, wall ? (unsigned)hit_ref(&hh, &hb) : 0u);
                if (con_kill(NULL, holds)) quest_on_kill(holds, 0x14u);
            }
        }
    }
    /* a bystander who cannot die and has been down once (Tonilia and Vex in the Ragged Flagon, caught by a blow meant for
     * a Thalmor soldier, MQ203 10: they got up again and again for 600 s and the run stood there): left alone soon. Not
     * the one the quest is about (Tsun, Alduin). */
    f32 fight_max = 150.f;
    {
        const u32 foe = bot_foe();
        const OskCombatant *fc = foe ? osk_combatant_get(foe) : NULL;
        if (fc && qs && foe != BOT.t.alias_ref && foe != 0x00045921u && (osk_quest_actor_protection(qs, foe) & OSK_QACT_ESSENTIAL)) {
            int down = 0, dragon = 0;
            for (u32 k = 0; k < CB.cap_n; k++) dragon |= CB.cap_ref[k] == foe && CB.cap_dragon[k];
            for (u32 k = 0; k < OSK_ARRAY_COUNT(s_mq_beaten.ref); k++) down |= s_mq_beaten.ref[k] == foe;
            if (dragon) down = 0;
            else if (!down && fc->av.essential_down) s_mq_beaten.ref[s_mq_beaten.n++ % OSK_ARRAY_COUNT(s_mq_beaten.ref)] = foe, down = 1;
            if (down) fight_max = 25.f;
        }
    }
    if (MQ.fight_t > fight_max) {
        /* the one that holds him first: another a room off took the help, and a Falmer he could not reach held him in
         * Alftand for 25 minutes (MQ205 80) */
        const u32 holds = bot_foe();
        u32 pick = CB.cap_n;
        for (u32 pass = holds ? 0u : 1u; pass < 2u && pick == CB.cap_n; pass++)
            for (u32 i = 0; i < CB.cap_n && pick == CB.cap_n; i++) {
                if (pass == 0 && CB.cap_ref[i] != holds) continue;
                const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
                if (!c || (c->flags & OSK_CBT_F_DEAD) || !(c->flags & OSK_CBT_F_HOSTILE) || bot_spares(CB.cap_ref[i])) continue;
                const f32 dx = CB.caps[i].feet[0] - A.player.pos[0], dy = CB.caps[i].feet[1] - A.player.pos[1];
                if (dx * dx + dy * dy > 1500.f * 1500.f) continue;
                pick = i;
            }
        if (pick < CB.cap_n) {
            const u32 i = pick;
            MQ.assists++;
            OskCombatant *wc = osk_combatant_get(CB.cap_ref[i]);
            const u32 prot = qs ? osk_quest_actor_protection(qs, CB.cap_ref[i]) : 0;
            int was_beaten = 0;
            for (u32 k = 0; k < OSK_ARRAY_COUNT(s_mq_beaten.ref); k++) was_beaten |= s_mq_beaten.ref[k] == CB.cap_ref[i];
            if (wc && !was_beaten) {
                /* beaten down first, once: a foe a quest wants beaten, not dead, yields by its own script (MQ304 Tsun
                 * sets stage 150 under half health; an essential one goes down) */
                s_mq_beaten.ref[s_mq_beaten.n++ % OSK_ARRAY_COUNT(s_mq_beaten.ref)] = CB.cap_ref[i];
                wc->av.cur[0] = wc->av.base[0] * 0.1f;
                OSK_LOGW("mq: ASSIST: fight with %08x over 150 s, beaten down to 10%% health (assists %u)", (unsigned)CB.cap_ref[i], (unsigned)MQ.assists);
                if (prot & (OSK_QACT_ESSENTIAL | OSK_QACT_PROTECTED)) osk_quest_actor_bleedout(qs, CB.cap_ref[i]);
            } else if (prot & (OSK_QACT_ESSENTIAL | OSK_QACT_PROTECTED)) { /* (cannot die: he leaves it be) */
                CB.auto_skip[CB.auto_skip_n++ % 8] = CB.cap_ref[i];
                OSK_LOGW("mq: ASSIST: fight with essential %08x over 150 s again, left alone (assists %u)", (unsigned)CB.cap_ref[i], (unsigned)MQ.assists);
            } else {
                OSK_LOGW("mq: ASSIST: fight with %08x over 150 s, killed (assists %u)", (unsigned)CB.cap_ref[i], (unsigned)MQ.assists);
                if (con_kill(NULL, CB.cap_ref[i])) quest_on_kill(CB.cap_ref[i], 0x14u);
            }
        }
        MQ.fight_t = 0.f;
    }
    /* a shout the quest asks for ("Demonstrate your "Unrelenting Force" Shout", Whirlwind Sprint through the gate, Clear
     * Skies on the mountain), or Dragonrend at a dragon in the air: aimed at the target, held for every word */
    MQ.shout_t -= dt;
    if (MQ.shout_hold > 0.f) MQ.shout_hold -= dt;
    else if (MQ.shout_t <= 0.f) {
        static const struct { const char *say; u32 form; } k_sh[] = {{"Unrelenting Force", 0x00013E07u}, {"Whirlwind Sprint", 0x0002F7BAu},
                                                                    {"Clear Skies", 0x0003CD34u}, {"Dragonrend", 0x00044250u},
                                                                    {"Call Odahviing", 0x00046B8Cu}, /* MQ301 120, on the Great Porch */
                                                                    {"Fire Breath", 0x0003F9EAu}}; /* MQ204 135: at Paarthurnax */
        OskQuestTarget st[8];
        const u32 sn = mq_targets(qs, st, 8);
        u32 form = 0;
        f32 at[3] = {0};
        for (u32 i = 0; i < sn && !form; i++) {
            char say[96] = "";
            /* at the one it is for, where he is: Paarthurnax circles the summit, and his marker in the air went through
             * High Hrothgar's door */
            OskActorState la;
            if (st[i].alias_ref && osk_actors_get_loaded(st[i].alias_ref, &la)) {
                memcpy(st[i].pos, la.pos, 12);
                st[i].door = 0, st[i].in_player_space = 1;
            }
            osk_quest_objective_text(qs, st[i].quest, st[i].objective, say, sizeof say);
            /* (High Hrothgar's courtyard: first he stands on the mark till the gate opens, MQ105 120: off it with a sprint the
             * lesson began anew each time) */
            const int early = st[i].alias_ref == MQ_SPRINT_MARK && osk_quest_get_stage(qs, 0x000242BAu) < 125;
            for (u32 k = 0; k < OSK_ARRAY_COUNT(k_sh) && !form; k++)
                if (!early && strstr(say, k_sh[k].say) && st[i].in_player_space && (!st[i].door || k_sh[k].form != 0x00046B8Cu) &&
                    hypotf(st[i].pos[0] - A.player.pos[0], st[i].pos[1] - A.player.pos[1]) < 4000.f &&
                    /* Clear Skies at the fog itself, within the shout's reach of it (osk_quest_shout_objects: 2048): shouted at
                     * High Hrothgar's door and from 6,700 units off, it was spent before he got there (MQ204 86) */
                    (k_sh[k].form != 0x0003CD34u || (!st[i].door && hypotf(st[i].pos[0] - A.player.pos[0], st[i].pos[1] - A.player.pos[1]) < 1500.f)))
                    form = k_sh[k].form, memcpy(at, st[i].pos, 12);
            if (!form && strstr(say, "Clear the fog")) form = 0x0003CD34u, memcpy(at, st[i].pos, 12);
        }
        /* Sovngarde: "Help the heroes of Sovngarde dispel Alduin's mist" has no target; the heroes call for Clear Skies */
        if (!form && osk_quest_get_stage(qs, 0x00046EF2u) >= 30 && osk_quest_get_stage(qs, 0x00046EF2u) < 120) {
            form = 0x0003CD34u;
            at[0] = A.player.pos[0] + sinf(A.camera.yaw) * 2000.f, at[1] = A.player.pos[1] + cosf(A.camera.yaw) * 2000.f;
            at[2] = A.player.pos[2] + 800.f;
        }
        /* MQ301 "Call Odahviing to Dragonsreach": on the Great Porch (its own world) the marker is gone; Call Dragon there */
        if (!form && !DR.interior && DR.cur_world == 0x00046033u) {
            const int st = osk_quest_objective_state(qs, 0x00044C56u, 50);
            if (st > 0 && (st & OSK_QOBJ_DISPLAYED) && !(st & OSK_QOBJ_COMPLETED)) {
                form = 0x00046B8Cu;
                at[0] = A.player.pos[0] + sinf(A.camera.yaw) * 2000.f, at[1] = A.player.pos[1] + cosf(A.camera.yaw) * 2000.f;
                at[2] = A.player.pos[2] + 600.f;
            }
        }
        /* a foe in the air (Alduin, dragons that keep to the air: bot_foe counts only those on his level): Dragonrend.
         * Odahviing over the porch only from the spot past the yoke: he lands toward the one who brought him down, and
         * shouted at on the way there the run had him land beside the trap, not before it (MQ301 150) */
        f32 lure[3];
        const int luring = mq_lure_odahviing(lure), lure_far = luring && hypotf(lure[0] - A.player.pos[0], lure[1] - A.player.pos[1]) > 120.f;
        for (u32 i = 0; i < CB.cap_n && !form; i++) {
            if (luring && CB.cap_ref[i] == 0x00045921u) { /* and only while he is beyond the yoke (the trigger's forward axis
                                                           * from the spot): brought down from the south-east he landed on the
                                                           * player's side and fought there, never through the trap */
                const f32 ox = CB.caps[i].feet[0] - lure[0], oy = CB.caps[i].feet[1] - lure[1], ol = sqrtf(ox * ox + oy * oy);
                if (lure_far || ol < 1.f || (ox * 0.7055f + oy * 0.7087f) / ol < 0.6f) continue;
            }
            const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
            const f32 ax = CB.caps[i].feet[0] - A.player.pos[0], ay = CB.caps[i].feet[1] - A.player.pos[1];
            if (c && !(c->flags & OSK_CBT_F_DEAD) && (c->flags & OSK_CBT_F_HOSTILE) && CB.caps[i].feet[2] > A.player.pos[2] + 300.f &&
                ax * ax + ay * ay < 4000.f * 4000.f && CB.cap_ref[i] != 0x00032db7u)
                form = 0x00044250u, memcpy(at, CB.caps[i].feet, 12);
        }
        if (form == 0x0003CD34u) { /* at the fog itself, the nearest cloud with a script (MQ204's wall is an invisible
                                     * plane: past it, he shouted at the plane with the clouds behind him) */
            f32 fog[3];
            if (osk_quest_shout_object_near(qs, A.player.pos, 1800.f, fog)) memcpy(at, fog, 12);
        }
        if (form && app_magic_equip_shout(form)) {
            const f32 sx = at[0] - A.player.pos[0], sy = at[1] - A.player.pos[1];
            A.camera.yaw = atan2f(sx, sy);
            A.camera.pitch = atan2f(at[2] - A.player.pos[2] - osk_player_eye_height(&A.player), sqrtf(sx * sx + sy * sy) + 1.f);
            MQ.shout_hold = 1.8f, MQ.shout_t = 12.f, MQ.shout_yaw = A.camera.yaw, MQ.shout_pitch = A.camera.pitch;
            OSK_LOGI("mq: shouts %08x at (%.0f %.0f %.0f)", (unsigned)form, (double)at[0], (double)at[1], (double)at[2]);
        } else if (form) MQ.shout_t = 12.f;
    }
    /* no progress for a minute: a stage trigger the quest waits for him to walk into (the foot of the 7,000 steps), or a
     * scene that waits for him to come near somebody. Carried there, as a player walking the quest's way would be. */
    static f32 hint_t;
    /* (not while he still gets nearer to where he goes: Ustengrav's second level was skipped, 9,500 units of it) */
    const int under_way = BOT.have && BOT.t.in_player_space && BOT.n && s_mq_nearer_t < 45.f;
    if (MQ.since > 60.f && !under_way && (hint_t -= dt) <= 0.f && !QG.ai_driven && DR.phase == OSK_APP_TRANSITION_NONE) {
        hint_t = 30.f;
        const u32 w = DR.interior ? 0 : DR.cur_world, c = DR.interior ? DR.interior_cell : 0;
        f32 tp[3], within = 0.f;
        u32 who = 0, gw = 0, gc = 0;
        const u32 trig = osk_quest_pending_stage_trigger(qs, k_mq, k_mq_n, w, c, A.player.pos, 40000.f, tp);
        if (trig) {
            if (trig == s_mq_trig_carry.form) s_mq_trig_carry.n++;
            else s_mq_trig_carry.form = trig, s_mq_trig_carry.n = 1;
            MQ.travels++;
            OSK_LOGW("mq: TRIGGER %08x the main quest waits for, at (%.0f %.0f %.0f), %.0f away (travels %u)", (unsigned)trig, (double)tp[0], (double)tp[1],
                     (double)tp[2], (double)hypotf(tp[0] - A.player.pos[0], tp[1] - A.player.pos[1]), (unsigned)MQ.travels);
            f32 sp[3];
            if (osk_quest_trigger_spot(qs, trig, A.player.pos, mq_stands, NULL, sp)) con_go(sp, A.player.heading, w, c);
            else mq_go(tp, A.player.heading, w, c);
            BOT.n = 0;
        } else if ((who = osk_quest_greet_player_goal(qs, k_mq, k_mq_n, tp, &gw, &gc, &within)) != 0 &&
                   hypotf(tp[0] - A.player.pos[0], tp[1] - A.player.pos[1]) > within * 0.8f) {
            MQ.travels++;
            OSK_LOGW("mq: GREET %08x waits for him within %.0f of (%.0f %.0f %.0f): carried there (travels %u)", (unsigned)who,
                     (double)within, (double)tp[0], (double)tp[1], (double)tp[2], (unsigned)MQ.travels);
            mq_go(tp, A.player.heading, gw, gc);
            BOT.n = 0;
        } else if ((who = mq_scene_player_goal(qs, &within)) != 0) {
            f32 ap[3];
            u32 aw = 0, ac = 0;
            if (script_ref_place(who, ap, &aw, &ac) && hypotf(ap[0] - A.player.pos[0], ap[1] - A.player.pos[1]) > within * 0.8f) {
                MQ.travels++;
                OSK_LOGW("mq: SCENE waits for him near %08x (within %.0f): carried there (travels %u)", (unsigned)who, (double)within, (unsigned)MQ.travels);
                const f32 at[3] = {ap[0] + 100.f, ap[1], ap[2] + 40.f};
                mq_go(at, A.player.heading, aw, ac);
                BOT.n = 0;
            }
        }
    }
    if (MQ.since < 1.f) hint_t = 0.f;
    /* stuck: five minutes on a stage, and not a step nearer the target for the last minute and a half (the way to Vekel
     * through the Ratway, a fight in every room, took longer: MQ202 20 was forced as he came in sight of him); ten
     * minutes whatever */
    static u32 spaces[12], nspaces;
    static f32 spaces_since;
    { /* on the way, 20 minutes; five more for each place he came into on this stage (Alftand's two halls, Blackreach and
       * the Tower of Mzark, MQ205 80: he was in Blackreach at 20 minutes) */
        const u32 sp = DR.interior ? DR.interior_cell : DR.cur_world;
        if (MQ.since + 0.5f < spaces_since) nspaces = 0; /* (a new stage) */
        spaces_since = MQ.since;
        u32 k = 0;
        while (k < nspaces && spaces[k] != sp) k++;
        if (k == nspaces && nspaces < OSK_ARRAY_COUNT(spaces)) spaces[nspaces++] = sp;
    }
    /* ... and half as long again while he is still getting nearer (down the Animonculory, a step nearer every minute, at
     * the cap with the last hall in sight: MQ205 80) */
    const f32 hard_cap = (4.f + (f32)(nspaces > 1 ? nspaces - 1 : 0)) * MQ_STUCK_S * (s_mq_nearer_t < 60.f ? 1.5f : 1.f);
    if (MQ.since > MQ_STUCK_S && (s_mq_nearer_t > 90.f || MQ.since > hard_cap)) {
        const u32 q = mq_current(qs);
        OskQuestTarget t[8];
        const u32 n = mq_targets(qs, t, 8);
        OSK_LOGW("mq: STUCK %.0f s on %s stage %d at (%.0f %.0f %.0f) cell %08x world %08x, %u targets:", (double)MQ.since,
                 q ? osk_quest_edid(qs, q) : "-", q ? osk_quest_get_stage(qs, q) : 0, (double)A.player.pos[0], (double)A.player.pos[1],
                 (double)A.player.pos[2], (unsigned)(DR.interior ? DR.interior_cell : 0), (unsigned)DR.cur_world, (unsigned)n);
        for (u32 i = 0; i < n; i++) {
            char say[96] = "";
            osk_quest_objective_text(qs, t[i].quest, t[i].objective, say, sizeof say);
            OSK_LOGW("mq:   %s obj %u \"%s\" ref %08x at (%.0f %.0f %.0f) world %08x cell %08x door %08x here %u", osk_quest_edid(qs, t[i].quest),
                     (unsigned)t[i].objective, say, (unsigned)t[i].alias_ref, (double)t[i].pos[0], (double)t[i].pos[1], (double)t[i].pos[2],
                     (unsigned)t[i].world, (unsigned)t[i].cell, (unsigned)t[i].door, (unsigned)t[i].in_player_space);
        }
        if (q && !n) { /* no marker: which of its aliases are empty */
            char line[256];
            int k = snprintf(line, sizeof line, "mq:   %s aliases:", osk_quest_edid(qs, q));
            for (u32 a = 0; a < 16 && k < (int)sizeof line - 12; a++) k += snprintf(line + k, sizeof line - (u32)k, " %u=%x", (unsigned)a, (unsigned)osk_quest_alias_ref(qs, q, a));
            OSK_LOGW("%s", line);
        }
        OSK_LOGW("mq:   scene-driven %d controls %x riding %d fight %x (%.0f s) dialogue %d, travels %u", QG.ai_driven, (unsigned)QG.controls, QG.riding,
                 (unsigned)bot_foe(), (double)MQ.fight_t, osk_dialogue_active(), (unsigned)MQ.travels);
        for (u32 i = 0; i < k_mq_n; i++)
            if (!osk_quest_is_completed(qs, k_mq[i])) {
                OSK_LOGW("mq:   next main quest %s: running %d stage %d", osk_quest_edid(qs, k_mq[i]), osk_quest_is_running(qs, k_mq[i]), osk_quest_get_stage(qs, k_mq[i]));
                break;
            }
        if (q) mq_force(qs, q);
        MQ.since = 0.f;
        return;
    }
    /* far away, in another world, or no nearer for a long time: carried there (fast travel) */
    if (MQ.travel_t > 0.f || QG.ai_driven || (QG.controls & OSK_QCTL_MOVEMENT) || QG.riding || DR.phase != OSK_APP_TRANSITION_NONE) return;
    OskQuestTarget t[16];
    const u32 n = mq_targets(qs, t, 16);
    const OskQuestTarget *go = NULL;
    for (int pass = 0; pass < 2 && !go; pass++) /* (someone he has said everything to: the others first) */
        for (u32 i = 0; i < n && !go; i++) {
            char say[96] = "";
            osk_quest_objective_text(qs, t[i].quest, t[i].objective, say, sizeof say);
            if (mq_quest(qs, t[i].quest) && !strstr(say, "(Optional)") && !mq_superseded(qs, t, n, i) && (pass || !mq_talked_out(t[i].alias_ref))) go = &t[i];
        }
    for (u32 i = 0; i < n && !go; i++) /* nothing but optional ones: the way on (MQ205's Esbern or Arngeir) */
        if (mq_quest(qs, t[i].quest) && !mq_superseded(qs, t, n, i) && !mq_talked_out(t[i].alias_ref)) go = &t[i];
    static f32 why_t; /* OSK_MQ_TRAVEL_TRACE: why it does not carry him (every 20 s) */
    const int why = getenv("OSK_MQ_TRAVEL_TRACE") && (why_t += dt) > 20.f;
    if (why) why_t = 0.f;
#define MQ_HOLD(cond, what) do { if (cond) { if (why) OSK_LOGI("mq: no travel: %s", what); return; } } while (0)
    MQ_HOLD(!go, "no main-quest target");
    MQ_HOLD(!osk_quest_is_completed(qs, 0x0003372Bu), "Helgen");
    MQ_HOLD(MQ.since < 15.f, "a new stage");
    MQ_HOLD(s_mq_puzzling, "a puzzle in the way"); /* a new stage sets its scene up first (Odahviing is enabled 12000 out, then flies in) */
    if (go && go->in_player_space && !DR.interior) { /* a stage trigger of the target's quest on the way, nearer than the target:
                                                       * through that first (MQ304 10: carried 19,000 units to Alduin on his
                                                       * rock, past the mist path's stage-20 wall, the run stood under him
                                                       * 1200 s; the trigger hint below takes him there, three times at most) */
        f32 tp[3];
        const f32 gd = hypotf(go->pos[0] - A.player.pos[0], go->pos[1] - A.player.pos[1]);
        const u32 tg = osk_quest_pending_stage_trigger(qs, &go->quest, 1, DR.cur_world, 0, A.player.pos, gd, tp);
        MQ_HOLD(tg && !(tg == s_mq_trig_carry.form && s_mq_trig_carry.n >= 3), "a stage trigger of the quest on the way");
    }
    { /* the target is a foe in the fight (Odahviing over the Great Porch, MQ301 150): he comes to us; carried "to" him the
       * run was put down in Whiterun 4000 units below the porch, where the trap's triggers never saw him land */
        const OskCombatant *fc = go->alias_ref ? osk_combatant_get(go->alias_ref) : NULL;
        MQ_HOLD(fc && !(fc->flags & OSK_CBT_F_DEAD) && (fc->flags & (OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT)) && !DR.interior, "the target is a foe");
        /* a foe on the wing not loaded yet (Odahviing as he is called, 1800 units over the porch, 12000 out): the same */
        const f32 fx = go->pos[0] - A.player.pos[0], fy = go->pos[1] - A.player.pos[1];
        OskQuestAiDirective fd;
        if (go->alias_ref && !DR.interior && fx * fx + fy * fy < 20000.f * 20000.f && osk_quest_ai_directive(qs, go->alias_ref, &fd) &&
            fd.fly != OSK_QAI_FLY_NONE && fd.fly != OSK_QAI_FLY_SITS) /* (one sitting on his rock does not: Paarthurnax on the
                                                                          * summit, MQ205 10, the run stood under it 300 s) */
            MQ_HOLD(1, "the target flies");
        /* not there yet (Odahviing until called); a thing made at run time in a chest counts as disabled too (MQ201's
         * Thalmor dossier in Elenwen's solar: the run stood in the embassy courtyard for nine stages) */
        MQ_HOLD(go->alias_ref && osk_quest_ref_is_actor(qs, go->alias_ref) && osk_quest_ref_disabled(qs, go->alias_ref) > 0, "the target is disabled");
    }
    f32 p[3];
    u32 w = 0, c = 0;
    /* on the way (a door in this space): to that; no way at all: to the target itself */
    static u32 tried_door;
    static f32 tried_at[3];
    /* the way's door could not be used (carried to it once already and still here 150 s later): to the target itself */
    const int barred = go->door && s_door_barred.ref == go->door && s_door_barred.n > 60u; /* (one that opens from the other side only:
                                                                                           * the Ratway's upper one, 900 s) */
    const int door_failed = barred || (tried_door && go->door == tried_door && hypotf(tried_at[0] - A.player.pos[0], tried_at[1] - A.player.pos[1]) < 600.f);
    const int routed = go->in_player_space && !door_failed;
    if (routed) memcpy(p, go->pos, 12), w = DR.interior ? 0 : DR.cur_world, c = DR.interior ? DR.interior_cell : 0;
    else if (!(go->alias_ref && script_ref_place(go->alias_ref, p, &w, &c))) memcpy(p, go->pos, 12), w = go->world, c = go->cell;
    const f32 dx = p[0] - A.player.pos[0], dy = p[1] - A.player.pos[1], d = sqrtf(dx * dx + dy * dy);
    static f32 seen[3];
    const f32 mx = p[0] - seen[0], my = p[1] - seen[1];
    static f32 no_gain_t; /* the same, but fights do not count: one fight after another in the Ratway held it off for good */
    const int gain = mx * mx + my * my > 200.f * 200.f || d < MQ.best - 300.f;
    if (d < MQ.best - 300.f) s_mq_nearer_t = 0.f;
    if (gain || bot_foe()) MQ.best = d, MQ.best_t = 0.f, memcpy(seen, p, 12); /* nearer, it moves, or a fight */
    else MQ.best_t += dt;
    no_gain_t = gain ? 0.f : no_gain_t + dt;
    if (no_gain_t > 240.f && !bot_foe()) MQ.best_t = 151.f, no_gain_t = 0.f;
    const int far = !routed || (d > 9000.f && !DR.interior);
    s_bot_lost_t = s_bot_lost && routed ? s_bot_lost_t + dt : 0.f;
    /* not there yet: far across, or a floor above or below (under the Ratway porthole in Riften's jail tunnel he stood
     * 130 units across and 265 below it for good) */
    const f32 dz = p[2] - A.player.pos[2];
    if (why) OSK_LOGI("mq: travel check %08x obj %u: d %.0f dz %.0f best_t %.0f lost_t %.0f far %d routed %d", (unsigned)go->alias_ref,
                      (unsigned)go->objective, (double)d, (double)dz, (double)MQ.best_t, (double)s_bot_lost_t, far, routed);
    if (!far && !(MQ.best_t > 150.f && (d > 400.f || fabsf(dz) > 150.f)) && s_bot_lost_t < 30.f) return;
#undef MQ_HOLD
    s_bot_lost_t = 0.f;
    const int slow = MQ.best_t > 150.f;
    f32 at[3] = {p[0] - (d > 1.f && routed ? dx / d * 150.f : 150.f), p[1] - (d > 1.f && routed ? dy / d * 150.f : 0.f), p[2] + 40.f};
    /* a load door: where people come out of it. 150 units on his side of it was inside the mound over Ustengrav's sunken
     * door: he stood in the rock, was carried on "to the target itself", and the whole barrow was skipped */
    f32 front[3];
    const int at_front = routed && go->door && osk_quest_door_front(qs, go->door, front) && hypotf(front[0] - p[0], front[1] - p[1]) < 600.f;
    if (at_front) at[0] = front[0], at[1] = front[1], at[2] = front[2] + 10.f;
    s_door_barred.n = 0;
    if (routed) tried_door = go->door, memcpy(tried_at, at, 12);
    else if (door_failed) OSK_LOGW("mq: DOOR %08x on the way to %s could not be used: to the target itself", (unsigned)go->door, osk_quest_edid(qs, go->quest)), tried_door = 0;
    MQ.travels++, MQ.travel_t = 20.f, MQ.best_t = 0.f, MQ.best = 1e30f, s_mq_nearer_t = 0.f; /* (carried on: a fresh start, MQ205 80
                                                                                              * was called stuck at Alftand's door) */
    OSK_LOGW("mq: TRAVEL to %s obj %u ref %08x (%.0f %.0f %.0f) world %08x cell %08x, %.0f away%s%s (travels %u)", osk_quest_edid(qs, go->quest),
             (unsigned)go->objective, (unsigned)go->alias_ref, (double)at[0], (double)at[1], (double)at[2], (unsigned)w, (unsigned)c, (double)d,
             routed ? ", the way's next door" : ", no way there", far ? "" : slow ? ", no nearer for 150 s" : ", no path for 30 s", (unsigned)MQ.travels);
    const u32 via = go->door ? go->door : go->alias_ref; /* (the target may be the door itself: alftand01to02New) */
    if (routed && via) { /* the way's next door: through it, not put down beside it (Alftand's lift door, MQ205 80: set
                          * 150 units off it he fell through the floor there, again and again) */
        const f32 o[3] = {p[0], p[1], p[2] + 200.f}, down[3] = {0.f, 0.f, -1.f};
        const OskDoorLink *l = osk_world_pick_door(o, down, 500.f, NULL, NULL, NULL);
        if (l && l->ref_form_id == via && door_go(l)) {
            OSK_LOGW("mq: TRAVEL through door %08x", (unsigned)via);
            tried_door = 0; /* it did open (a scene sent him back in by it, MQ103 80: he then took it for barred and was put past the
                             * whole barrow) */
            BOT.n = 0;
            return;
        }
    }
    if (!mq_go(at, at_front ? atan2f(p[0] - at[0], p[1] - at[1]) : atan2f(dx, dy), w, c)) OSK_LOGW("mq: travel refused");
    BOT.n = 0;
}

static u32 mq_shown_at(u32 quest, u32 obj) { /* when he first saw it on the list (counts up) */
    static struct { u32 quest, obj, at; } k[96];
    static u32 n, clock;
    for (u32 i = 0; i < n && i < OSK_ARRAY_COUNT(k); i++)
        if (k[i].quest == quest && k[i].obj == obj) return k[i].at;
    const u32 at = (u32)(MQ.t * 2.f) + 1u, w = n++ % OSK_ARRAY_COUNT(k); /* (one stage shows several: half a second is one time) */
    clock = at > clock ? at : clock;
    k[w].quest = quest, k[w].obj = obj, k[w].at = clock;
    return clock;
}
/* A main-quest objective left on the list long after the quest moved on: MQ301 shows "Talk to Arngeir" / "Talk to
 * Esbern" (11, 12) from stage 10 to the end, beside "Call Odahviing to Dragonsreach" (50); the run went between the
 * three for 300 s and left the Great Porch. One of the same quest 20 or more further on is the one to go to (side by
 * side ones, 10 / 11 / 12, stay choices). */
static int mq_superseded(OskQuestSys *qs, const OskQuestTarget *t, u32 n, u32 i) {
    (void)n;
    if (!MQ.on || !mq_quest(qs, t[i].quest)) return 0;
    /* by what the quest shows, marker or not: on the Great Porch "Call Odahviing" has none (its marker is the porch door)
     * and "Talk to Arngeir" took him back inside */
    /* from the next ten on: "Talk to the Jarl of Whiterun" (20) is the way on past "Talk to Arngeir" / "Talk to Esbern"
     * (11, 12), which have only greetings till he agrees (MQ301 25: the run went to High Hrothgar and Sky Haven) */
    /* and shown since it was: Helgen's "Escape" (100) stands from the start and "Find some equipment" (60) comes after it;
     * he left the chest, the keep's scenes waited on it, and MQ101 went on by forced stages from there */
    int gone = 0;
    const u32 since = mq_shown_at(t[i].quest, t[i].objective);
    for (u32 o = (t[i].objective / 10u + 1u) * 10u; o < t[i].objective + 400u; o++) {
        const int st = osk_quest_objective_state(qs, t[i].quest, o);
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        /* an optional one does not: MQ205's "(Optional) Talk to Arngeir" hid "Learn the location of the Elder Scroll" */
        char say[96] = "";
        osk_quest_objective_text(qs, t[i].quest, o, say, sizeof say);
        if (!strstr(say, "(Optional)") && mq_shown_at(t[i].quest, o) >= since)
            gone = 1; /* (goes on through them: each gets its time) */
    }
    return gone;
}
/* The placed reference of a load door in the cells that are ready. */
static const OskCellRef *bot_door_ref(u32 form) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 i = 0; i < n; i++)
        for (u32 k = 0; k < cells[i]->door_count; k++)
            if (cells[i]->doors[k].ref_form_id == form && cells[i]->doors[k].ref_index < cells[i]->ref_count) return &cells[i]->refs[cells[i]->doors[k].ref_index];
    return NULL;
}
/* The mesh stops short of the door he goes to, and the way over it ends no nearer than he is: he goes straight on. (Bleak
 * Falls Barrow's way out has its last triangle 330 units from the door: each second he turned back to it, MQ103 180.) */
static int bot_turns_back(const f32 end[3], f32 away) {
    if (!BOT.t.door || fabsf(BOT.t.pos[2] - A.player.pos[2]) >= 150.f || hypotf(end[0] - BOT.t.pos[0], end[1] - BOT.t.pos[1]) + 30.f <= away) return 0;
    BOT.n = 0;
    return 1;
}
static f32 s_bot_detour_t;
static void bot_frame(f32 dt) {
    static int init;
    if (!init) {
        const char *b = getenv("OSK_BOT");
        init = 1, BOT.on |= b != NULL, s_bot = BOT.on;
        if (b && b[0] == 'm' && b[1] == 'q') MQ.on = 1, memset(MQ.last, 0xff, sizeof MQ.last), OSK_LOGI("mq: main-quest run on");
    }
    mq_frame(dt);
    if (MQ.on && osk_dialogue_active()) return;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!BOT.on || !qs || QG.ai_driven || (QG.controls & OSK_QCTL_MOVEMENT) || QG.riding || QG.on_block || DR.phase != OSK_APP_TRANSITION_NONE) return;
    BOT.plan_t -= dt, BOT.act_t -= dt, BOT.log_t -= dt;
    { /* OSK_BOT_HOLD="x y range [seconds]": he stops there, that long or for good */
        static f32 h[4] = {-1.f};
        const char *e = h[0] == -1.f ? getenv("OSK_BOT_HOLD") : NULL;
        if (h[0] == -1.f && (!e || sscanf(e, "%f %f %f %f", &h[0], &h[1], &h[2], &h[3]) < 3)) h[0] = h[2] = 0.f;
        if (h[2] > 0.f && hypotf(h[0] - A.player.pos[0], h[1] - A.player.pos[1]) < h[2] && (h[3] <= 0.f || (h[3] -= dt) > 0.f || (h[2] = 0.f))) return;
    }
    const OskInventory *inv = osk_inv_player();
    static u32 wore;
    static f32 arm_t;
    int unarmed = 0;
    if (inv && (arm_t -= dt) <= 0.f) { /* a script or a quest took the weapon out of his hand (UnequipAll, a scene): back in it */
        OskInvEquipStats es0;
        osk_inv_equip_stats(&es0);
        arm_t = 5.f, unarmed = !es0.weapon;
    }
    if (inv && (inv->n != wore || unarmed)) { /* puts on what he has found */
        wore = inv->n;
        /* weapons: the one that hurts most in melee. Each found went into the hand, the last one stayed: a Staff of
         * Frostbite off a Thieves Guild mage, and he struck a skeever with it for nothing for ever after */
        OskInvEquipStats es;
        osk_inv_equip_stats(&es);
        OskItemInfo it;
        u32 best = 0, arm[128], narm = 0;
        f32 top = es.weapon && osk_items_get(es.weapon, &it) && it.anim_type >= 1 && it.anim_type <= 6 ? es.weapon_damage : -1.f;
        /* the notes and books he picks up he reads once, as a player does: quests wait on OnRead (the Thalmor dossier on
         * Esbern, MQ201 210 "Search for information about the dragons returning"; the run stood at 200 for 600 s) */
        static u32 read[512], nread;
        for (u32 i = 0; i < inv->n && nread < OSK_ARRAY_COUNT(read); i++) {
            if (inv->s[i].kind != OSK_ITEM_BOOK) continue;
            u32 k = 0;
            while (k < nread && read[k] != inv->s[i].form) k++;
            if (k < nread) continue;
            read[nread++] = inv->s[i].form;
            book_read(inv->s[i].form, 0); /* a spell tome is learnt and gone: the list moved */
            i = (u32)-1;
        }
        for (u32 i = 0; i < inv->n; i++) {
            const u32 form = inv->s[i].form;
            if (inv->s[i].kind == OSK_ITEM_WEAPON) {
                if (osk_items_get(form, &it) && it.anim_type >= 1 && it.anim_type <= 6 && it.damage > top) best = form, top = it.damage;
                continue;
            }
            if (inv->s[i].kind == OSK_ITEM_ARMOR && osk_quest_get_stage(qs, 0x00035D5Fu) >= 90 && osk_quest_get_stage(qs, 0x00035D5Fu) < 150 &&
                osk_inv_count(inv, 0x000E40DFu) > 0)
                continue; /* dressed for the party (below) */
            if (inv->s[i].kind == OSK_ITEM_ARMOR) { if (narm < OSK_ARRAY_COUNT(arm)) arm[narm++] = form; continue; }
            /* arrows only: a torch or a scroll goes into a hand, and a torch put his two-handed warhammer away (the
             * fists from a courier's letter on, 3.6 a blow against Tsun, MQ304 140) */
            if (inv->s[i].kind == OSK_ITEM_AMMO && !osk_inv_is_equipped(form)) osk_inv_equip(form, 1);
        }
        /* armour weakest first: on each slot the best stays on (the gear back from Delphine's chest, Imperial armour
         * and all: he wore the roughspun tunic and footwraps that came last) */
        for (u32 a = 1; a < narm; a++)
            for (u32 b = a; b > 0 && (osk_items_get(arm[b - 1], &it) ? it.armor_rating : 0.f) > (osk_items_get(arm[b], &it) ? it.armor_rating : 0.f); b--) {
                const u32 x = arm[b]; arm[b] = arm[b - 1], arm[b - 1] = x;
            }
        /* no shield beside a two-handed weapon: the shield had put the greatsword away and the sword the shield, each
         * time he looted, and half his fights were fought with his fists (Alftand's spiders at 3 a blow, MQ205 80) */
        const u32 wield = best ? best : es.weapon;
        const int two = wield && osk_items_get(wield, &it) && (it.anim_type == 5 || it.anim_type == 6);
        for (u32 a = 0; a < narm; a++)
            if (!osk_inv_is_equipped(arm[a]) && !(two && osk_items_get(arm[a], &it) && (it.biped & (1u << 9)))) osk_inv_equip(arm[a], 1);
        if (wield && !osk_inv_is_equipped(wield)) osk_inv_equip(wield, 1);
    }
    { /* Diplomatic Immunity: dressed for Elenwen's party from the stables to the escape, as the game asks (Delphine's
       * carriage line wants the Party Clothes and Boots worn and no light or heavy armour: the run stood at stage 90) */
        static f32 dress_t;
        const int st = osk_quest_get_stage(qs, 0x00035D5Fu);
        if (MQ.on && inv && st >= 90 && st < 150 && osk_inv_count(inv, 0x000E40DFu) > 0 && (dress_t -= dt) <= 0.f) {
            dress_t = 1.f;
            OskItemInfo it;
            for (u32 i = 0; i < inv->n; i++)
                if ((inv->s[i].flags & OSK_INVF_EQUIPPED) && inv->s[i].kind == OSK_ITEM_ARMOR && osk_items_get(inv->s[i].form, &it) && it.armor_type <= 1)
                    osk_inv_equip(inv->s[i].form, 0);
            if (!osk_inv_is_equipped(0x000E40DFu)) osk_inv_equip(0x000E40DFu, 1), OSK_LOGI("mq: dressed for the party");
            if (osk_inv_count(inv, 0x000E40DEu) > 0 && !osk_inv_is_equipped(0x000E40DEu)) osk_inv_equip(0x000E40DEu, 1);
        }
    }
    if (BOT.plan_t <= 0.f) {
        OskQuestTarget t[16];
        u32 n = mq_targets(qs, t, 16);
        BOT.plan_t = 1.f;
        BOT.have = 0;
        for (u32 i = 0; MQ.on && !DR.interior && i < n; i++) { /* one standing in sight outside: to him, not round by the doors
                                                                * (MQ204 135: Paarthurnax down on the summit, 1700 units off;
                                                                * the way went down to High Hrothgar's door and in) */
            OskActorState la;
            if (!t[i].alias_ref || !t[i].door || !osk_actors_get_loaded(t[i].alias_ref, &la) || la.dead) continue;
            if (hypotf(la.pos[0] - A.player.pos[0], la.pos[1] - A.player.pos[1]) > 3000.f || fabsf(la.pos[2] - A.player.pos[2]) > 600.f) continue;
            memcpy(t[i].pos, la.pos, 12);
            t[i].door = 0, t[i].in_player_space = 1, t[i].world = DR.cur_world, t[i].cell = 0;
        }
        const char *pick = getenv("OSK_BOT");
        int only_mq = 0;
        for (u32 i = 0; MQ.on && i < n; i++) only_mq |= t[i].in_player_space && mq_quest(qs, t[i].quest);
        int fresh = 0; /* someone not talked out yet */
        for (u32 i = 0; MQ.on && i < n; i++)
            fresh |= t[i].in_player_space && (!only_mq || mq_quest(qs, t[i].quest)) && !mq_talked_out(t[i].alias_ref) && !mq_superseded(qs, t, n, i);
        for (u32 i = 0; MQ.on && i < n; i++) { /* his own things first when they are right here (MQ201RecoverGearMISC: the gear
                                                 * Delphine kept, in the Sleeping Giant; he went on to the Ratway in party
                                                 * clothes and with his fists) */
            if (t[i].quest != 0x000A7921u || !t[i].in_player_space) continue;
            /* in this room (the chest itself), or the inn's door close by */
            if (DR.interior ? t[i].door != 0 : hypotf(t[i].pos[0] - A.player.pos[0], t[i].pos[1] - A.player.pos[1]) > 6000.f) continue;
            BOT.t = t[i], BOT.have = 1;
            break;
        }
        for (u32 i = 0; i < n; i++) { /* optional ones are left; OSK_BOT=2: the last there is (Ralof, not Hadvar) */
            char say[96] = "";
            if (only_mq && !mq_quest(qs, t[i].quest)) continue;
            if (fresh && mq_talked_out(t[i].alias_ref)) continue;
            if (mq_superseded(qs, t, n, i)) continue;
            if (!t[i].in_player_space || (BOT.have && !(pick && pick[0] == '2' && t[i].quest == BOT.t.quest && t[i].objective == BOT.t.objective))) continue;
            osk_quest_objective_text(qs, t[i].quest, t[i].objective, say, sizeof say);
            if (strstr(say, "(Optional)")) continue;
            BOT.t = t[i], BOT.have = 1;
        }
        /* the main quest shows nothing but optional ones: they are the way on (MQ205: Esbern or Arngeir tell where the
         * Elder Scroll is; the run stood on the summit for good) */
        for (u32 i = 0; only_mq && !BOT.have && i < n; i++)
            if (t[i].in_player_space && mq_quest(qs, t[i].quest) && !mq_talked_out(t[i].alias_ref) && !mq_superseded(qs, t, n, i)) BOT.t = t[i], BOT.have = 1;
        static u32 ask_ref, ask_sig; /* the one he went to ask: kept till the stage moves (the walk to the Ragged Flagon
                                      * outlasted Brynjolf's talked-out time, and back he went) */
        if (ask_ref && ask_sig != MQ.sig) ask_ref = 0;
        if (MQ.on && MQ.since > 60.f && (!BOT.have || ask_ref || (BOT.t.alias_ref && mq_talked_out(BOT.t.alias_ref)))) {
            /* the one the quest points at has nothing new to say: someone here with a line of this quest not heard yet, as a
             * player asks round (MQ202 10: Brynjolf's own topic waits for his job to be done; Keerava, behind the bar of the
             * same inn, tells where the old man went: forced in every run) */
            const u32 q = mq_current(qs);
            u32 best = 0;
            f32 best_d = 2500.f, bp[3] = {0};
            for (u32 i = 0; q && i < 64; i++) {
                OskActorInfo ai;
                if (!osk_actors_debug_info(i, &ai) || ai.dead || ai.combat || ai.ref_id == 0x14u || mq_talked_out(ai.ref_id)) continue;
                const f32 d = ai.ref_id == ask_ref ? 0.f : hypotf(ai.pos[0] - A.player.pos[0], ai.pos[1] - A.player.pos[1]);
                if (d >= best_d || fabsf(ai.pos[2] - A.player.pos[2]) > 400.f || !osk_dialogue_quest_topic(ai.ref_id, q)) continue;
                best = ai.ref_id, best_d = d, memcpy(bp, ai.pos, 12);
            }
            static u32 told;
            if (best) {
                if (told != best) told = best, OSK_LOGI("mq: %08x has a line of %s not heard yet (%.0f away): to them", (unsigned)best, osk_quest_edid(qs, q), (double)best_d);
                ask_ref = best, ask_sig = MQ.sig;
                memset(&BOT.t, 0, sizeof BOT.t);
                BOT.t.quest = q, BOT.t.alias_ref = best, BOT.t.in_player_space = 1, BOT.have = 1;
                BOT.t.world = DR.interior ? 0 : DR.cur_world, BOT.t.cell = DR.interior ? DR.interior_cell : 0;
                memcpy(BOT.t.pos, bp, sizeof bp);
            } else if (q) {
                /* no one here: one of the quest's own people elsewhere (MQ202 10: Brynjolf kept in his market scene by the
                 * job he gave; Vekel in the Ragged Flagon knows where the old man is) */
                OskQuestTarget at[8];
                u32 qq = q;
                const u32 na = osk_quest_alias_targets(qs, q, mq_has_new_line, &qq, at, OSK_ARRAY_COUNT(at));
                u32 k = 0;
                for (u32 i = 1; i < na; i++)
                    if ((at[i].in_player_space && !at[k].in_player_space) || (at[i].alias_ref == ask_ref && at[i].in_player_space)) k = i;
                if (na && at[k].in_player_space) {
                    if (told != at[k].alias_ref) told = at[k].alias_ref, OSK_LOGI("mq: %08x of %s has a line not heard yet: on the way to them", (unsigned)at[k].alias_ref, osk_quest_edid(qs, q));
                    BOT.t = at[k], BOT.have = 1;
                    ask_ref = at[k].alias_ref, ask_sig = MQ.sig;
                } else ask_ref = 0;
            }
        }
        if (MQ.on) { /* one of the main quest will come and greet him by a place (a force greet): there, and wait (MQ204 95:
                      * Paarthurnax circling the summit lands by his word wall for one within 1200; the run stood 2400 off
                      * on its way to an old objective down the mountain, 300 s) */
            f32 gp[3], within = 0.f;
            u32 gw = 0, gc = 0;
            const u32 who = osk_quest_greet_player_goal(qs, k_mq, k_mq_n, gp, &gw, &gc, &within);
            const int here = DR.interior ? gc == DR.interior_cell : !gc && gw == DR.cur_world;
            static f32 nopath_t;
            nopath_t = who && here && !BOT.n ? nopath_t + 1.f : 0.f;
            if (who && here && hypotf(gp[0] - A.player.pos[0], gp[1] - A.player.pos[1]) > within * 0.6f && nopath_t > 10.f) {
                /* no way there (from the summit's stage trigger the run stood still: the scene's walker "coming" held
                 * the stall clock 1200 s): carried, as the minute hint does */
                MQ.travels++, nopath_t = 0.f;
                OSK_LOGW("mq: GREET %08x waits within %.0f of (%.0f %.0f %.0f), no way there: carried (travels %u)", (unsigned)who,
                         (double)within, (double)gp[0], (double)gp[1], (double)gp[2], (unsigned)MQ.travels);
                mq_go(gp, A.player.heading, gw, gc);
                BOT.n = 0;
            } else if (who && here && hypotf(gp[0] - A.player.pos[0], gp[1] - A.player.pos[1]) > within * 0.6f) {
                memset(&BOT.t, 0, sizeof BOT.t);
                BOT.t.quest = 0x0003372Bu, BOT.t.alias_ref = who, BOT.t.world = gw, BOT.t.cell = gc, BOT.t.in_player_space = 1, BOT.have = 1;
                memcpy(BOT.t.pos, gp, sizeof gp);
            }
        }
        f32 lure[3];
        if (MQ.on && mq_lure_odahviing(lure)) { /* to the spot past the yoke, and wait there */
            memset(&BOT.t, 0, sizeof BOT.t);
            BOT.t.quest = 0x00044C56u, BOT.t.objective = 60, BOT.t.world = 0x00046033u, BOT.t.in_player_space = 1, BOT.have = 1;
            memcpy(BOT.t.pos, lure, sizeof lure);
        }
        if (bot_wants_claw()) { /* he runs after Arvel, who has the claw of the door at the end */
            OskActorState av;
            if (osk_actors_get(0x00039655u, &av)) {
                memset(&BOT.t, 0, sizeof BOT.t);
                BOT.t.quest = 0x00039645u, BOT.t.cell = DR.interior_cell, BOT.t.in_player_space = 1, BOT.have = 1;
                memcpy(BOT.t.pos, av.pos, sizeof av.pos);
            }
        }
        { /* the way on leaves this room by a door, but a main-quest stage trigger waits in it: through that first, the way
           * the quest leads (MQ201 140: Malborn's kitchen, whose trigger sets stage 160 and the Thalmor against the player;
           * out by the front door and round the courtyard to the solar, the torture chamber guard and the escape guards
           * stayed friendly, nobody dropped a key, and the run stood at the trapdoor) */
            static u32 tried;
            static f32 tried_t;
            f32 tp[3];
            const u32 trig = MQ.on && BOT.have && DR.interior && BOT.t.door
                                 ? osk_quest_pending_stage_trigger(qs, k_mq, k_mq_n, 0, DR.interior_cell, A.player.pos, 2500.f, tp)
                                 : 0;
            if (trig && trig != tried) tried = trig, tried_t = 0.f, OSK_LOGI("mq: through trigger %08x on the way (%.0f away)", (unsigned)trig,
                                                                         (double)hypotf(tp[0] - A.player.pos[0], tp[1] - A.player.pos[1]));
            if (trig && (tried_t += 1.f) < 45.f) { /* (a minute at most: one out of reach does not hold him) */
                memset(&BOT.t, 0, sizeof BOT.t);
                BOT.t.quest = 0x0003372Bu, BOT.t.cell = DR.interior_cell, BOT.t.in_player_space = 1, BOT.have = 1;
                memcpy(BOT.t.pos, tp, sizeof tp);
            }
        }
        { /* he stands at bars that something far off opens: he goes there and uses it, as a player must (Blackreach's tower
           * before the lift to the Elder Scroll: the lever stands 600 units up on its other side, MQ205 80) */
            static u32 lever, last;
            static f32 lp[3], lever_t, again_t;
            static f32 lpts[OSK_NAV_MAX_PATH][3];
            again_t -= 1.f;
            if (MQ.on && BOT.have && !lever && BOT.stuck_t >= 2.f) {
                const OskWorldCell *cells[64];
                const u32 nc = osk_world_ready_cells(cells, 64);
                for (u32 c = 0; c < nc && !lever; c++)
                    for (u32 i = 0; i < cells[c]->ref_count && !lever; i++) {
                        const OskCellRef *r = &cells[c]->refs[i];
                        if (!(r->flags & OSK_REFF_ACTIVATOR) || hypotf(r->pos[0] - A.player.pos[0], r->pos[1] - A.player.pos[1]) > 90.f || fabsf(r->pos[2] - A.player.pos[2]) > 200.f) continue;
                        const u32 o = osk_quest_opener_of(qs, r->form_id, A.player.pos, 4000.f, lp);
                        if (!o || (o == last && again_t > 0.f) || !osk_nav_find_path(A.player.pos, lp, lpts, OSK_NAV_MAX_PATH)) continue;
                        lever = o, lever_t = 0.f, BOT.n = 0;
                        OSK_LOGI("mq: gate %08x: to %08x, which opens it (%.0f away)", (unsigned)r->form_id, (unsigned)o, (double)hypotf(lp[0] - A.player.pos[0], lp[1] - A.player.pos[1]));
                    }
            }
            if (lever && BOT.have) {
                s_mq_nearer_t = 0.f, s_bot_detour_t = 25.f; /* (there and back is not lost) */
                if (hypotf(lp[0] - A.player.pos[0], lp[1] - A.player.pos[1]) < 130.f && fabsf(lp[2] - A.player.pos[2]) < 150.f) {
                    OSK_LOGI("mq: uses %08x", (unsigned)lever);
                    osk_quest_activate(qs, lever, 0x14u);
                    last = lever, again_t = 120.f, lever = 0, BOT.n = 0;
                } else if ((lever_t += 1.f) > 180.f) last = lever, again_t = 120.f, lever = 0;
                else {
                    memset(&BOT.t, 0, sizeof BOT.t);
                    BOT.t.quest = 0x0003372Bu, BOT.t.cell = DR.interior ? DR.interior_cell : 0, BOT.t.world = DR.interior ? 0 : DR.cur_world, BOT.t.in_player_space = 1;
                    memcpy(BOT.t.pos, lp, sizeof lp);
                }
            }
        }
        { /* no nearer for a while inside: a puzzle in the way is solved as a player solves it, a part at a time (Skuldafn's
           * three pillars and the lever before its portcullis, MQ303 160: the run stood at the bars 300 s; a claw door's
           * rings). A minute at most on one part (Skuldafn has two puzzles and the rings one after another). */
            static u32 puz;
            static f32 puz_t, use_t;
            f32 pp[3];
            const u32 next = MQ.on && BOT.have && DR.interior && (puz || s_mq_nearer_t > 20.f) ? osk_quest_puzzle_next(qs, A.player.pos, 3000.f, pp) : 0;
            static f32 nopath_t, stall_t, best_pl;
            if (!next || next != puz) puz_t = 0.f, nopath_t = 0.f, stall_t = 0.f, best_pl = 1e30f;
            if (!next) puz = 0;
            /* a minute given up on one part, another minute for the rest of the way, then at it again (the Tower's
             * forward lever, given up on for good after one press, MQ205 80 was called stuck 1859 s in) */
            if (next && next == puz && puz_t >= 120.f) { /* (puz_t counts on below) */
                puz_t = 0.f, nopath_t = 0.f, stall_t = 0.f, best_pl = 1e30f;
                OSK_LOGI("mq: puzzle: at %08x again", (unsigned)next);
            }
            s_mq_puzzling = next && puz_t < 60.f;
            if (next && (puz_t += 1.f) < 60.f) {
                if (next != puz) OSK_LOGI("mq: puzzle: to %08x (%.0f away)", (unsigned)next,
                                          (double)sqrtf((pp[0] - A.player.pos[0]) * (pp[0] - A.player.pos[0]) + (pp[1] - A.player.pos[1]) * (pp[1] - A.player.pos[1])));
                puz = next;
                s_mq_nearer_t = 0.f; /* (working at a puzzle is getting on: walking between its parts too) */
                const f32 px = pp[0] - A.player.pos[0], py = pp[1] - A.player.pos[1], pl = sqrtf(px * px + py * py);
                if (pl < 320.f && fabsf(pp[2] - A.player.pos[2]) < 250.f) { /* (arm's reach of a pillar's face, not its middle) */
                    /* (a turn plays its animation first: a part is busy till then, and a press meanwhile counts after
                     * it: the Tower's armillary went past 5, MQ205 80) */
                    if (osk_quest_puzzle_hold(qs, next)) {
                        use_t = fmaxf(use_t, 1.f);
                        static f32 why_t;
                        if (s_mq_clock > why_t) {
                            char why[160];
                            osk_quest_puzzle_why(qs, why, sizeof why);
                            why_t = s_mq_clock + 10.f, OSK_LOGI("mq: puzzle: %08x waits (%s)", (unsigned)next, why);
                        }
                    } else if ((use_t -= 1.f) <= 0.f) {
                        use_t = 3.f;
                        char why[160];
                        osk_quest_puzzle_why(qs, why, sizeof why);
                        OSK_LOGI("mq: puzzle: uses %08x%s%s%s", (unsigned)next, why[0] ? " (" : "", why, why[0] ? ")" : "");
                        osk_quest_activate(qs, next, 0x14u);
                        s_mq_nearer_t = 0.f; /* a puzzle worked at is the way on (the claw door at the end of the barrow, MQ103 100) */
                    }
                } else {
                    memset(&BOT.t, 0, sizeof BOT.t);
                    BOT.t.quest = 0x0003372Bu, BOT.t.cell = DR.interior_cell, BOT.t.in_player_space = 1, BOT.have = 1;
                    /* to a spot before it on his side: walked to its middle he stood wedged in a pillar, the next 380
                     * units off out of reach (MQ303 160) */
                    BOT.t.pos[0] = pp[0] - (pl > 1.f ? px / pl : 0.f) * 200.f, BOT.t.pos[1] = pp[1] - (pl > 1.f ? py / pl : 0.f) * 200.f;
                    BOT.t.pos[2] = pp[2];
                    /* no way there (the Tower of Mzark's buttons from the ledge the marker put him on, 700 units above
                     * them, MQ205 80): carried before it, as the minute hint does */
                    nopath_t = !BOT.n ? nopath_t + 1.f : 0.f;
                    /* or a way that does not bring him nearer (round the Tower's balcony to the Elder Scroll, 900 units
                     * off: 150 s and the stage was called stuck) */
                    if (pl < best_pl - 40.f) best_pl = pl, stall_t = 0.f;
                    else stall_t += 1.f;
                    if (nopath_t > 8.f || stall_t > 15.f) {
                        nopath_t = 0.f, stall_t = 0.f, best_pl = 1e30f, MQ.travels++;
                        /* a floor at its height round it: his side first, then the others (the Tower of Mzark's buttons face
                         * away from the ledge, their far side the armillary's pit, 350 units down) */
                        f32 at[3] = {pp[0] - (pl > 1.f ? px / pl : 0.f) * 120.f, pp[1] - (pl > 1.f ? py / pl : 0.f) * 120.f, pp[2] + 40.f};
                        for (int k = 0; k < 8 && A.col; k++) {
                            const f32 a = atan2f(-px, -py) + (f32)k * 0.7853982f;
                            const f32 o[3] = {pp[0] + sinf(a) * 110.f, pp[1] + cosf(a) * 110.f, pp[2] + 60.f}, down[3] = {0.f, 0.f, -1.f};
                            OskRayHit h;
                            if (osk_collision_raycast(A.col, o, down, 220.f, &h) && h.distance > 40.f && h.normal[2] > 0.7f) { /* floor 0..160 below its middle */
                                at[0] = o[0], at[1] = o[1], at[2] = h.point[2] + 10.f;
                                break;
                            }
                        }
                        OSK_LOGW("mq: puzzle: no way to %08x: carried (travels %u)", (unsigned)next, (unsigned)MQ.travels);
                        mq_go(at, atan2f(px, py), 0, DR.interior_cell);
                        BOT.n = 0;
                    }
                }
            }
        }
        if (MQ.on && BOT.have) { /* a book a quest waits to have read lies near: read it, as a player would (MQ205 50: Urag
                                  * brings Ruminations on the Elder Scrolls; read, DA04 sets 1 and Urag tells of Septimus;
                                  * the run stood at his desk for good) */
            static u32 done[16], ndone, cur;
            static f32 cur_t;
            f32 bp[3];
            const u32 book = osk_quest_alias_book_near(qs, A.player.pos, 1500.f, done, ndone, bp);
            if (book != cur) cur = book, cur_t = 0.f;
            if (book && (cur_t += 1.f) < 45.f) {
                const f32 bx = bp[0] - A.player.pos[0], by = bp[1] - A.player.pos[1];
                if (bx * bx + by * by < 160.f * 160.f) {
                    const u32 base = osk_quest_ref_base(qs, book);
                    OSK_LOGI("mq: reading book %08x (base %08x)", (unsigned)book, (unsigned)base);
                    if (base) book_read(base, book);
                    if (ndone < OSK_ARRAY_COUNT(done)) done[ndone++] = book;
                    /* what he has read gives the people here something new to hear (Urag, talked out before Ruminations:
                     * "This book is incomprehensible" sets MQ205 60; the run went off after the optional Arngeir for
                     * nine minutes) */
                    memset(s_mq_out, 0, sizeof s_mq_out);
                } else {
                    if (cur_t == 1.f) OSK_LOGI("mq: to book %08x (%.0f away)", (unsigned)book, (double)sqrtf(bx * bx + by * by));
                    memset(&BOT.t, 0, sizeof BOT.t);
                    BOT.t.quest = 0x0003372Bu, BOT.t.cell = DR.interior ? DR.interior_cell : 0, BOT.t.in_player_space = 1, BOT.have = 1;
                    memcpy(BOT.t.pos, bp, sizeof bp);
                }
            } else if (book && ndone < OSK_ARRAY_COUNT(done)) done[ndone++] = book; /* out of reach: not again */
        }
        if (MQ.on && BOT.have && BOT.t.quest) { /* "Read the Elder Scroll at the Time-Wound": there, the book he carries of that
                                                * name is read (its OnEquipped sees him in the trigger, MQ206 20; he read it
                                                * once on picking it up, far from there, and the run stood in the wound) */
            static f32 read_t;
            char say[96] = "", want[48] = "";
            osk_quest_objective_text(qs, BOT.t.quest, BOT.t.objective, say, sizeof say);
            const f32 rx = BOT.t.pos[0] - A.player.pos[0], ry = BOT.t.pos[1] - A.player.pos[1];
            if ((read_t -= 1.f) <= 0.f && !strncmp(say, "Read ", 5) && rx * rx + ry * ry < 250.f * 250.f && fabsf(BOT.t.pos[2] - A.player.pos[2]) < 300.f) {
                const char *w = say + 5, *at = strstr(say, " at ");
                if (!strncmp(w, "the ", 4)) w += 4;
                const size_t len = at && at > w ? (size_t)(at - w) : strlen(w);
                memcpy(want, w, len < sizeof want - 1 ? len : sizeof want - 1);
                const OskInventory *inv = osk_inv_player();
                OskItemInfo it;
                for (u32 i = 0; inv && want[0] && i < inv->n; i++)
                    if (inv->s[i].kind == OSK_ITEM_BOOK && osk_items_get(inv->s[i].form, &it) && strstr(it.name, want)) {
                        OSK_LOGI("mq: reading %08x (%s) here, for \"%s\"", (unsigned)inv->s[i].form, it.name, say);
                        read_t = 20.f;
                        book_read(inv->s[i].form, 0);
                        break;
                    }
            }
        }
        /* the leap from Helgen's tower into the inn fell short (one run in six): no way up from the street, back up the
         * tower's stairs for another go, as a player does */
        if (BOT.have && BOT.t.alias_ref == 0x000e24c3u && A.player.pos[2] < 8600.f)
            BOT.t.pos[0] = 14934.f, BOT.t.pos[1] = -83355.f, BOT.t.pos[2] = 9032.f;
        const int mq = osk_quest_get_stage(qs, 0x0003372Bu);
        const f32 away = BOT.have ? hypotf(BOT.t.pos[0] - A.player.pos[0], BOT.t.pos[1] - A.player.pos[1]) : 0.f;
        if ((mq >= 900 && !DR.interior && away > 6000.f) || (mq >= 250 && mq < 255 && DR.interior) || (!BOT.have && mq >= 75 && mq < 250)) { /* he wants to cut the binds (250..255); no marker: after him */
            const u32 who[2] = {0x0002bfa2u, 0x0002bf9eu};
            f32 near = 1e9f;
            for (u32 i = 0; i < 2; i++) {
                f32 ap[3] = {0};
                if (!osk_actors_position(who[i], ap, NULL)) continue;
                const f32 ex = ap[0] - A.player.pos[0], ey = ap[1] - A.player.pos[1], e2 = ex * ex + ey * ey;
                OskActorState as;
                if (e2 < near && osk_actors_get(who[i], &as) && as.loaded) near = e2, BOT.have = 1, BOT.t.alias_ref = who[i], BOT.t.door = 0, memcpy(BOT.t.pos, ap, 12);
            }
        }
        static f32 pts[OSK_NAV_MAX_PATH][3];
        const f32 gx = BOT.t.pos[0] - BOT.goal[0], gy = BOT.t.pos[1] - BOT.goal[1];
        static u32 nth;
        const int again = !BOT.n || BOT.stuck_t > 3.f || !(++nth % 20) || gx * gx + gy * gy > 150.f * 150.f;
        memcpy(BOT.goal, again ? BOT.t.pos : BOT.goal, 12);
        u32 np = BOT.have && again ? osk_nav_find_path(A.player.pos, BOT.t.pos, pts, OSK_NAV_MAX_PATH) : 0;
        if (np && bot_turns_back(pts[np - 1], away)) np = 0;
        /* a door off the mesh: where its other side's travellers come out, on the floor before it (the porthole over the
         * Riften jail tunnel, 275 units up: a spot 150 units off it lay past a wall, out of reach for good, MQ202 10) */
        /* (not once he is as near the door as that spot: Bleak Falls Barrow's way out has it 700 units short of the door,
         * and he turned back to it for 300 s, MQ103 180) */
        f32 front[3];
        if (BOT.have && again && !np && BOT.t.door && osk_quest_door_front(qs, BOT.t.door, front) &&
            hypotf(front[0] - BOT.t.pos[0], front[1] - BOT.t.pos[1]) + 60.f < away)
            np = osk_nav_find_path(A.player.pos, front, pts, OSK_NAV_MAX_PATH);
        if (np && bot_turns_back(pts[np - 1], away)) np = 0;
        /* a door stands off the mesh: near it; its origin may be half its height up. A person can stop off it too, on
         * a stair below the floor he was sent to (Balgruuf in his quarters, MQ301): the floor above him */
        /* (a marker is where it stands: Helgen's, on the inn's upper floor, is jumped to from the tower; the floor below
         * it took him round the inn on the ground, and he stood under the marker for 300 s a stage, MQ101 160-195) */
        OskActorState gs;
        const int kn = BOT.have && again && !np && (BOT.t.door || osk_actors_get_loaded(BOT.t.alias_ref, &gs)) ? 51 : 17;
        for (int k = 0; k < kn && BOT.have && again && !np; k++) {
            const f32 w = 0.7853982f * (f32)(k % 17), r = k % 17 == 16 ? 0.f : (k % 17) < 8 ? 150.f : 350.f;
            const f32 g[3] = {BOT.t.pos[0] + sinf(w) * r, BOT.t.pos[1] + cosf(w) * r, BOT.t.pos[2] + (k < 17 ? 0.f : k < 34 ? -180.f : 180.f)};
            /* (nor a way that ends no nearer than he is: a few steps out of Bleak Falls Barrow he went back in for 300 s) */
            if (hypotf(g[0] - BOT.t.pos[0], g[1] - BOT.t.pos[1]) + 30.f > away && fabsf(BOT.t.pos[2] - A.player.pos[2]) < 150.f) continue;
            np = osk_nav_find_path(A.player.pos, g, pts, OSK_NAV_MAX_PATH);
            if (np && bot_turns_back(pts[np - 1], away)) np = 0;
        }
        if (np) memcpy(BOT.pts, pts, np * sizeof pts[0]), BOT.n = np; /* off the mesh: what was left of the last one */
        if (np && MQ.on) { /* the way over the mesh grew shorter: on the way, though not nearer as the crow flies (Alftand's
                            * halls wind away from the Elder Scroll and back; the stall timer called it stuck, MQ205 80) */
            static u32 len_ref, len_cell;
            static f32 len_best, len_goal[3];
            f32 len = 0.f, at[3];
            memcpy(at, A.player.pos, 12);
            for (u32 k = 0; k < np; k++) len += hypotf(pts[k][0] - at[0], pts[k][1] - at[1]), memcpy(at, pts[k], 12);
            const u32 cell = DR.interior ? DR.interior_cell : 0;
            if (BOT.t.alias_ref != len_ref || cell != len_cell || hypotf(BOT.t.pos[0] - len_goal[0], BOT.t.pos[1] - len_goal[1]) > 200.f)
                len_ref = BOT.t.alias_ref, len_cell = cell, len_best = len, memcpy(len_goal, BOT.t.pos, 12); /* (per goal: the next room's door) */
            else if (len < len_best - 300.f) len_best = len, s_mq_nearer_t = 0.f;
        }
        if (again) { /* no way to the target over the mesh (Ustengrav's gates shut behind him): the run carries him sooner */
            const f32 lx = BOT.t.pos[0] - A.player.pos[0], ly = BOT.t.pos[1] - A.player.pos[1];
            s_bot_lost = BOT.have && !np && (lx * lx + ly * ly > 400.f * 400.f || fabsf(BOT.t.pos[2] - A.player.pos[2]) > 250.f); /* (or
                * under it: in the ice below Alftand's door, 340 units down, MQ205 80) */
        }
        if (BOT.log_t <= 0.f) for (u32 i = 0; i < BOT.n; i++) OSK_LOGI("bot:   %u (%.0f %.0f %.0f)", (unsigned)i, (double)BOT.pts[i][0], (double)BOT.pts[i][1], (double)BOT.pts[i][2]);
        f32 mx = A.player.pos[0] - BOT.last[0], my = A.player.pos[1] - BOT.last[1];
        BOT.stuck_t = mx * mx + my * my < 60.f * 60.f ? BOT.stuck_t + 1.f : 0.f; /* since he was last there */
        if (!BOT.stuck_t) memcpy(BOT.last, A.player.pos, 12);
    }
    if (BOT.log_t <= 0.f) {
        BOT.log_t = 5.f;
        OSK_LOGI("bot: at (%.0f %.0f %.0f) cell %08x, target %d quest %08x obj %u ref %08x (%.0f %.0f %.0f) door %08x path %u still %.0f s",
                 (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (unsigned)(DR.interior ? DR.interior_cell : 0),
                 BOT.have, (unsigned)BOT.t.quest, (unsigned)BOT.t.objective, (unsigned)BOT.t.alias_ref, (double)BOT.t.pos[0],
                 (double)BOT.t.pos[1], (double)BOT.t.pos[2], (unsigned)BOT.t.door, (unsigned)BOT.n, (double)BOT.stuck_t);
    }
    if (!BOT.have) return;
    int aim = 0;
    f32 dx = BOT.t.pos[0] - A.player.pos[0], dy = BOT.t.pos[1] - A.player.pos[1];
    { /* a quest's door that something beside it opens (Sky Haven Temple's dragon head, by the blood ring 480 units off:
       * MQ203 140 "Gain entrance to Sky Haven Temple" stood for 300 s): after a while there, he tries the quest's things
       * beside it, each once */
        static u32 tried[16], ntried;
        static f32 near_t, try_t;
        const int at_door = MQ.on && !BOT.t.door && BOT.t.alias_ref && dx * dx + dy * dy < 600.f * 600.f &&
                            osk_quest_ref_kind(qs, BOT.t.alias_ref) == OSK_FOURCC('D', 'O', 'O', 'R');
        near_t = at_door ? near_t + dt : 0.f;
        if (near_t > 20.f && (try_t -= dt) <= 0.f) {
            try_t = 5.f;
            for (u32 al = 0; al < 256; al++) {
                const u32 r = osk_quest_alias_ref(qs, BOT.t.quest, al);
                if (!r || r == BOT.t.alias_ref || osk_quest_ref_kind(qs, r) != OSK_FOURCC('A', 'C', 'T', 'I')) continue;
                u32 k = 0;
                while (k < ntried && tried[k] != r) k++;
                f32 p[3];
                u32 w = 0, c = 0;
                if (k < ntried || !osk_quest_ref_position(qs, r, p, &w, &c) || hypotf(p[0] - BOT.t.pos[0], p[1] - BOT.t.pos[1]) > 900.f) continue;
                if (ntried < OSK_ARRAY_COUNT(tried)) tried[ntried++] = r;
                osk_quest_activate(qs, r, 0x14u);
                OSK_LOGI("mq: door %08x: tries %08x beside it", (unsigned)BOT.t.alias_ref, (unsigned)r);
                break;
            }
        }
    }
    if (!BOT.t.door && (BOT.t.alias_ref == 0x0002bfa2u || BOT.t.alias_ref == 0x0002bf9eu) && !DR.interior &&
        osk_quest_get_stage(qs, 0x0003372Bu) >= 900 && dx * dx + dy * dy < 300.f * 300.f) return; /* behind his guide */
    /* a big door (Dragonsreach's) is used from where the bot is held off it by its frame, looking at it level: its
     * origin can be half its height off the floor */
    /* ... or from where he has been going to and fro beside it for a few seconds (Sky Haven's door from Karthspire: held
     * 133..194 units off by its frame, never still long enough to count as stuck, for 900 s) */
    static f32 by_door_t;
    static u32 by_door;
    const int by = BOT.t.door && dx * dx + dy * dy < 300.f * 300.f && fabsf(BOT.t.pos[2] - A.player.pos[2]) < 300.f;
    if (!by || by_door != BOT.t.door) by_door_t = 0.f, by_door = BOT.t.door;
    else by_door_t += dt;
    /* (an automatic door is walked into, not used: Bleak Falls' way out, stood before and pressed at from 270 units off for
     * 300 s, MQ103 180) */
    const OskCellRef *leads = by && by_door_t < 20.f ? bot_door_ref(BOT.t.door) : NULL;
    u32 autom = 0;
    const int walk_in = leads && ui_row("DAUT", leads->base_form_id, &autom, sizeof autom);
    const int at_door = by && !walk_in && (BOT.stuck_t >= 2.f || by_door_t > 4.f);
    if (dx * dx + dy * dy < 130.f * 130.f || at_door) { /* there: a door opens */
        /* (a door overhead, the Ratway porthole over the Riften jail tunnel: at it, not 60 units past it into the ceiling) */
        const int overhead = BOT.t.door && BOT.t.pos[2] > A.player.pos[2] + osk_player_eye_height(&A.player) + 40.f;
        /* (a tall door whose origin lies below its floor or ramp, the cave exit archway 00091608: each second there looks higher) */
        const f32 lift = BOT.t.door && BOT.there >= 2.f ? 68.f : BOT.t.door && BOT.there >= 1.f ? 12.f : 0.f;
        f32 az = overhead ? BOT.t.pos[2] + 8.f : BOT.t.door ? fmaxf(BOT.t.pos[2], A.player.pos[2]) + 60.f + lift : BOT.t.pos[2] + 20.f;
        /* a hatch in the floor (the porthole of Riften's jail tunnel, its ring at his feet: he looked over it for 300 s):
         * every fourth second at the middle of what is drawn */
        const OskCellRef *leaf = BOT.t.door && !overhead && fmodf(by_door_t, 4.f) >= 3.f ? bot_door_ref(BOT.t.door) : NULL;
        if (leaf) az = leaf->sphere[2];
        /* a thing lying flat at eye height (the Mysterious Note on Ustengrav's altar): a ray 20 units over it misses it
         * (the Vita never took it in 300 s); each press looks a little lower */
        static u32 sweep_ref, sweep_k;
        if (sweep_ref != BOT.t.alias_ref) sweep_ref = BOT.t.alias_ref, sweep_k = 0;
        const f32 dip = BOT.t.door ? 0.f : 0.09f * (f32)(sweep_k % 7);
        if (MQ.shout_hold <= 0.f) { /* (a shout held keeps its own aim) */
            A.camera.yaw = atan2f(dx, dy);
            A.camera.pitch = atan2f(az - A.player.pos[2] - osk_player_eye_height(&A.player), sqrtf(dx * dx + dy * dy) + 1.f) - dip;
        }
        aim = 1;
        if (BOT.t.alias_ref == MQ_SPRINT_MARK && dx * dx + dy * dy < 50.f * 50.f) return; /* on the mark: the lesson starts there */
        /* in the seat the quest asked for (MQ302 "Take your seat"): pressing again would get up */
        if (!BOT.t.door && BOT.t.alias_ref && osk_quest_player_seat(qs) == BOT.t.alias_ref) return;
        /* a puzzle part already done (the lexicon in its stand, MQ205 80): pressing it again would undo it */
        if (!BOT.t.door && BOT.t.alias_ref && osk_quest_puzzle_hold(qs, BOT.t.alias_ref)) BOT.act_t = 1.f, s_bot_press = 0;
        if (BOT.act_t <= 0.f) {
            OskActorState as;
            BOT.act_t = 1.f;
            sweep_k++;
            /* the main-quest run talks to the person itself: the crosshair over his shoulder found Alvor's forge
             * (the smithing menu stayed open for 13 minutes on the Vita) */
            const int loaded = MQ.on && !BOT.t.door && osk_actors_get_loaded(BOT.t.alias_ref, &as);
            /* a minute of presses on one person and the stage still where it was: as talked out (Brynjolf held in TG00's
             * market scenes by the job he gave said no, then let each talk be cut short, MQ202 10: others know the way on) */
            static u32 no_ref, no_sig;
            static f32 no_t;
            if (loaded && !as.dead) {
                if (no_ref != BOT.t.alias_ref || no_sig != MQ.sig) no_ref = BOT.t.alias_ref, no_sig = MQ.sig, no_t = 0.f;
                if ((no_t += 1.f) > 60.f) {
                    no_t = 0.f, mq_talked_out_add(BOT.t.alias_ref);
                    OSK_LOGI("mq: %08x: a minute of talk and the stage where it was: talked out", (unsigned)BOT.t.alias_ref);
                }
            }
            /* as the player's own press does: in a scene, only one walking somewhere does not stop for a chat (Brynjolf
             * selling his elixir in Riften's market stood in TG00's scene for good) */
            OskQuestAiDirective qd;
            const int scene = loaded && osk_quest_actor_in_scene(qs, BOT.t.alias_ref) && osk_quest_ai_directive(qs, BOT.t.alias_ref, &qd) && qd.walking;
            if (loaded && !as.dead && !as.combat && !scene && osk_dialogue_begin(BOT.t.alias_ref))
                s_bot_press = 0;
            else {
                static f32 why_t;
                s_bot_press = !osk_app_activate() && !activation_off();
                if (MQ.on && DR.phase == OSK_APP_TRANSITION_NONE && s_mq_clock > why_t) { /* why a door was not gone through, a thing not used, a person not talked to */
                    OskRayHit h;
                    f32 to[3] = {dx, dy, az - A.player.pos[2] - osk_player_eye_height(&A.player)};
                    const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
                    const int hit = osk_collision_raycast(A.col, eye, to, 400.f, &h);
                    const OskWorldCell *hc = hit && h.owner != OSK_COL_OWNER_NONE ? osk_world_cell(h.owner >> 16) : NULL;
                    why_t = s_mq_clock + 20.f;
                    OSK_LOGI("mq: %s %08x not used from %.0f away: person %d (dead %d combat %d scene %d), aim at %08x, lock %u, ray hits %08x at %.0f", BOT.t.door ? "door" : "target",
                             (unsigned)(BOT.t.door ? BOT.t.door : BOT.t.alias_ref), (double)sqrtf(dx * dx + dy * dy), loaded, loaded && as.dead, loaded && as.combat, scene,
                             (unsigned)DR.target_ref, (unsigned)ref_lock(BOT.t.door), (unsigned)(hc && (h.owner & 0xFFFFu) < hc->ref_count ? hc->refs[h.owner & 0xFFFFu].form_id : 0u), hit ? (double)h.distance : -1.0);
                }
            }
        }
        if (dx * dx + dy * dy < 60.f * 60.f && BOT.out_t <= 0.f && (BOT.there += dt) < 4.f) return;
        if (BOT.there >= 4.f) BOT.there = 0.f, BOT.out_t = 4.f, BOT.out_yaw = fmodf(BOT.out_yaw + 2.4f, 6.2831853f); /* nothing here: look round */
    } else if (MQ.on && !BOT.t.door && (BOT.stuck_t >= 5.f || (!BOT.n && BOT.stuck_t >= 1.f) || mq_held_near(dx, dy, dt) > 8.f) &&
               dx * dx + dy * dy < (mq_held_near(dx, dy, 0.f) > 8.f ? 600.f * 600.f : 450.f * 450.f) && /* (Balgruuf on his throne
                                                     * 510 units from the dais stair the run's path ended on, MQ301 25) (no way up: his casting about to find one kept the stuck clock under 5 s,
                                                     * MQ301 25; to and fro 200 units off the yoked Odahviing for 1800 s, 200) */
               fabsf(BOT.t.pos[2] - A.player.pos[2]) < 300.f && BOT.act_t <= 0.f) {
        /* the main-quest run, held off a person it can see (Balgruuf on his throne, 400 units away, past the dais it
         * cannot climb round): talk from here */
        OskActorState as;
        BOT.act_t = 2.f;
        /* the target an automatic door, held off its middle (Karthspire's way to Sky Haven Temple, 300 units off past
         * the rocks of its cave mouth, MQ203 100): its marker reaches 600 units each way; he walks in */
        if (osk_quest_ref_kind(qs, BOT.t.alias_ref) == OSK_FOURCC('D', 'O', 'O', 'R')) {
            const OskWorldCell *cells[64];
            const u32 n = osk_world_ready_cells(cells, 64);
            u32 one;
            for (u32 i = 0; i < n; i++)
                for (u32 k = 0; k < cells[i]->door_count; k++) {
                    const OskDoorLink *l = &cells[i]->doors[k];
                    if (l->ref_form_id != BOT.t.alias_ref || l->ref_index >= cells[i]->ref_count || l->flags & OSK_DOORLINK_DEST_UNRESOLVED ||
                        !ui_row("DAUT", cells[i]->refs[l->ref_index].base_form_id, &one, sizeof one))
                        continue;
                    OSK_LOGI("mq: into auto door %08x from %.0f away", (unsigned)l->ref_form_id, (double)sqrtf(dx * dx + dy * dy));
                    door_go_ex(l, 1);
                    return;
                }
            return;
        }
        const int seen = osk_actors_get_loaded(BOT.t.alias_ref, &as) && !as.dead && !as.combat;
        const int in_scene = seen && osk_quest_actor_in_scene(qs, BOT.t.alias_ref);
        OskQuestAiDirective qd; /* (in a scene but standing: as the press up close, the yoked Odahviing, MQ301 200) */
        const int walking = in_scene && osk_quest_ai_directive(qs, BOT.t.alias_ref, &qd) && qd.walking;
        if (seen && !walking && osk_dialogue_begin(BOT.t.alias_ref))
            OSK_LOGI("mq: talking to %08x from %.0f away", (unsigned)BOT.t.alias_ref, (double)sqrtf(dx * dx + dy * dy));
        /* one whose scene waits for him to come and talk (a force greet: Paarthurnax on his perch, MQ204 140, the bot
         * held off the rock below): the greeting he has for him */
        else if (in_scene && osk_dialogue_force_greet(BOT.t.alias_ref))
            OSK_LOGI("mq: greeted by %08x from %.0f away", (unsigned)BOT.t.alias_ref, (double)sqrtf(dx * dx + dy * dy));
        else {
            static f32 why_t;
            if (s_mq_clock > why_t) why_t = s_mq_clock + 20.f, OSK_LOGI("mq: no talk with %08x from %.0f away: loaded %d scene %d walking %d",
                                                                      (unsigned)BOT.t.alias_ref, (double)sqrtf(dx * dx + dy * dy), seen, in_scene, walking);
        }
    }
    if (BOT.t.alias_ref == 0x000e24c3u && !BOT.n && A.player.pos[2] > 8800.f && hypotf(A.player.pos[0] - 14900.f, A.player.pos[1] + 83400.f) < 330.f) {
        /* Helgen's tower: the way to the inn is through the hole, not through the wall beside it */
        const f32 hx = 15160.f - A.player.pos[0], hy = -83340.f - A.player.pos[1];
        if (hx * hx + hy * hy > 60.f * 60.f) dx = hx, dy = hy;
    }
    for (u32 i = 0; i < SW.n; i++) { /* doors on the way */
        const OskCellRef *r = SW.d[i].open ? NULL : swing_ref(&SW.d[i]);
        if (!r || !osk_world_ref_enabled(SW.d[i].cell, SW.d[i].idx)) continue;
        const f32 rx = r->sphere[0] - A.player.pos[0], ry = r->sphere[1] - A.player.pos[1];
        OskRecDoorAnim da;
        if (!ui_row("DRAN", SW.d[i].base, &da, sizeof da) || da.flags & OSK_DOORF_HIDDEN) continue;
        const u32 lv = rx * rx + ry * ry < 130.f * 130.f && fabsf(r->pos[2] - A.player.pos[2]) < 130.f ? ref_lock(SW.d[i].form) : 999;
        static f32 again;
        if (lv > 100 && lv < 999 && (again -= dt) > 0.f) continue;
        if (lv > 100 && lv < 999) again = 2.f;
        if (!lv || (lv < 999 && unlock(SW.d[i].form, lv))) osk_quest_door_use(qs, SW.d[i].form, SW.d[i].base, 0x14u);
        else if (lv > 100 && lv < 999) osk_quest_door_use(qs, SW.d[i].form, SW.d[i].base, 0x14u); /* shut for him, but tried */
    }
    for (u32 i = 0; i < BOT.n; i++) {
        f32 ax = BOT.pts[i][0] - A.player.pos[0], ay = BOT.pts[i][1] - A.player.pos[1];
        if (ax * ax + ay * ay > 16.f * 16.f) { dx = ax, dy = ay; break; }
        memmove(BOT.pts[0], BOT.pts[1], (size_t)(--BOT.n) * 12), i--;
    }
    if (bot_foe()) { BOT.stuck_t = 0.f; return; }
    static u32 searched[32], nsearched; /* the dead are searched */
    for (u32 i = 0; i < CB.cap_n; i++) {
        const OskCombatant *c = osk_combatant_get(CB.cap_ref[i]);
        const f32 rx = CB.caps[i].feet[0] - A.player.pos[0], ry = CB.caps[i].feet[1] - A.player.pos[1], r2 = rx * rx + ry * ry;
        u32 k = 0;
        while (k < 32 && searched[k] != CB.cap_ref[i]) k++;
        if (!c || !(c->flags & OSK_CBT_F_DEAD) || k < 32 || r2 > 500.f * 500.f || fabsf(CB.caps[i].feet[2] - A.player.pos[2]) > 100.f) continue;
        if (r2 > 130.f * 130.f && BOT.stuck_t < 3.f) { dx = rx, dy = ry; break; }
        searched[nsearched++ % 32] = CB.cap_ref[i];
        OskInventory *c_inv = osk_loot_open(CB.cap_ref[i], CB.caps[i].id, OSK_CONT_KIND_CORPSE);
        u32 got = 0;
        while (c_inv && c_inv->n) {
            const OskInvStack st = c_inv->s[c_inv->n - 1];
            const s32 m = osk_inv_transfer(c_inv, c_inv->n - 1, st.count, osk_inv_player(), 0);
            if (m <= 0) break;
            osk_app_item_acquired(st.form, m, CB.cap_ref[i], 0), got++;
            OSK_LOGI("bot: takes %08x x%d from %08x", (unsigned)st.form, (int)m, (unsigned)CB.cap_ref[i]);
        }
        if (got) osk_loot_touch(CB.cap_ref[i]);
    }
    static int told;
    if (BOT.stuck_t < 2.f) told = 0;
    else if (!told) {
        told = 1;
        for (int k = 0; k < 8; k++) {
            OskRayHit hit;
            const f32 l = sqrtf(dx * dx + dy * dy), d[3] = {dx / l, dy / l, 0.f}, o[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + 10.f + 16.f * (f32)k};
            if (!osk_collision_raycast(A.col, o, d, 200.f, &hit)) continue;
            const OskWorldCell *c = osk_world_cell(hit.owner >> 16);
            u32 hb = 0;
            f32 op[3];
            const u32 gate = k && k < 6 && hit.distance < 90.f ? hit_ref(&hit, &hb) : 0, by = gate ? osk_quest_opener_of(qs, gate, A.player.pos, 450.f, op) : 0;
            static u32 last_gate;
            static f32 gate_t;
            if (by && (gate != last_gate || s_mq_clock > gate_t)) { /* a gate, and what opens it hangs beside it in sight */
                const f32 eye[3] = {A.player.pos[0], A.player.pos[1], A.player.pos[2] + osk_player_eye_height(&A.player)};
                f32 e[3] = {op[0] - eye[0], op[1] - eye[1], op[2] - eye[2]};
                const f32 el = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
                for (int j = 0; j < 3; j++) e[j] /= fmaxf(el, 1.f);
                OskRayHit eh;
                u32 eb = 0;
                const int seen = !osk_collision_raycast(A.col, eye, e, el - 20.f, &eh) || hit_ref(&eh, &eb) == by || (eh.distance > el - 80.f && hit_ref(&eh, &eb) != gate);
                if (!seen) OSK_LOGI("mq: gate %08x: %08x (%.0f away) behind %08x at %.0f", (unsigned)gate, (unsigned)by, (double)el, (unsigned)hit_ref(&eh, &eb), (double)eh.distance);
                if (seen) {
                    last_gate = gate, gate_t = s_mq_clock + 30.f;
                    OSK_LOGI("mq: gate %08x: uses %08x (%.0f away)", (unsigned)gate, (unsigned)by, (double)el);
                    osk_quest_activate(qs, by, 0x14u);
                }
            }
            if (k == 4 && hit.distance < 90.f && bot_breakable(&hit)) s_bot_break.t = 20.f, memcpy(s_bot_break.at, hit.point, 12);
            OSK_LOGI("bot: stuck, +%.0f: %.0f to ref %08x normal (%.2f %.2f %.2f)", (double)(o[2] - A.player.pos[2]), (double)hit.distance,
                     (unsigned)(hit.owner != OSK_COL_OWNER_NONE && c && (hit.owner & 0xFFFFu) < c->ref_count ? c->refs[hit.owner & 0xFFFFu].form_id : 0),
                     (double)hit.normal[0], (double)hit.normal[1], (double)hit.normal[2]);
        }
    }
    if (s_bot_break.t > 0.f) { BOT.stuck_t = 0.f; return; } /* (he stands and strikes: bot_break) */
    QG.walk = 2;
    QG.walk_yaw = atan2f(dx, dy) + (BOT.stuck_t > 3.f ? sinf(BOT.stuck_t * 2.f) : 0.f);
    static f32 wedge[2], longer;
    if (BOT.stuck_t > 6.f) {
        const f32 wx = wedge[0] - A.player.pos[0], wy = wedge[1] - A.player.pos[1];
        longer = wx * wx + wy * wy < 400.f * 400.f ? fminf(longer + 1.5f, 12.f) : 0.f;
        wedge[0] = A.player.pos[0], wedge[1] = A.player.pos[1];
    }
    static f32 was[2], was_t, way[3];
    static int have_way; /* where the way went on, the last time there was one: wedged, he drops his way to try another,
                          * and the check below found none, time after time (a Dwemer stair's side in Blackreach, MQ205 80) */
    static u32 way_sp;
    const u32 sp_now = DR.interior ? DR.interior_cell : DR.cur_world;
    if (sp_now != way_sp) have_way = 0, way_sp = sp_now; /* (another place: its own way) */
    if (BOT.n) memcpy(way, BOT.pts[BOT.n > 3 ? 3 : BOT.n - 1], 12), have_way = 1;
    if (s_bot_detour_t > 0.f) s_bot_detour_t -= dt, was_t = 0.f, was[0] = A.player.pos[0], was[1] = A.player.pos[1];
    if ((was_t += dt) > 25.f) { /* no further than 25 s ago: set down where the way goes on */
        const f32 wx = was[0] - A.player.pos[0], wy = was[1] - A.player.pos[1];
        const f32 gx = BOT.t.pos[0] - A.player.pos[0], gy = BOT.t.pos[1] - A.player.pos[1];
        const f32 ux = way[0] - A.player.pos[0], uy = way[1] - A.player.pos[1];
        if (wx * wx + wy * wy < 350.f * 350.f && gx * gx + gy * gy > 600.f * 600.f && have_way && ux * ux + uy * uy < 3000.f * 3000.f) {
            const f32 *to = way, at[3] = {to[0], to[1], to[2] + 20.f};
            OSK_LOGI("bot: lost at (%.0f %.0f %.0f), put at (%.0f %.0f %.0f)", (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (double)to[0], (double)to[1], (double)to[2]);
            osk_player_place(&A.player, at, A.player.heading);
            BOT.n = 0, have_way = 0;
        }
        was[0] = A.player.pos[0], was[1] = A.player.pos[1], was_t = 0.f;
    }
    if (BOT.stuck_t > 6.f) BOT.out_t = 2.5f + longer, BOT.out_yaw = fmodf(BOT.out_yaw + 2.4f, 6.2831853f), BOT.stuck_t = 0.f; /* wedged: another way */
    if (BOT.out_t > 0.f && (BOT.out_t -= dt, QG.walk_yaw = BOT.out_yaw, BOT.out_t <= 0.f)) BOT.n = 0;
    if (aim) return;
    A.camera.yaw += wrapf_pi(QG.walk_yaw - A.camera.yaw) * (dt * 3.f < 1.f ? dt * 3.f : 1.f);
    A.camera.pitch = 0.f;
}
static int mq_shot_due(void) { return MQ.shot; }
static f32 mq_shout_hold(void) { return MQ.on ? MQ.shout_hold : 0.f; }
static void mq_shout_aim(f32 *yaw, f32 *pitch) { *yaw = MQ.shout_yaw, *pitch = MQ.shout_pitch; }
/* ------------------------------------------------------------------ frame */
static int s_pending_load_ev;

#include "gfx/gfx_shadow_math.h" /* shadow_view: the map's lead (osk_shadow_lead, osk_shadow_lead_frames) */
/* Where the sun's shadow map goes and how far it reaches (draw.h). Farther for a camera that looks out over lower ground:
 * what lies below three points ahead of it, one looked at a frame. Where nothing is known (no collision there yet, a hole)
 * the answer stays what it was, and a new one has to hold for a while: the tops of trees and houses pass below a flight.
 * The lead ahead of the camera is held while the view spins round (gfx_shadow_math.h): a camera turned round on the cart
 * rebuilt the whole map every ~36 degrees. */
static void shadow_view(OskFrameView *v) {
    static struct { int high; u32 turn, held; f32 up[3], last[3], vel[3], far; OskShadowLead lead; } H = {.far = OSK_SHADOW_RADIUS - OSK_SHADOW_MARGIN};
    f32 d[3];
    for (int a = 0; a < 3; a++) d[a] = v->cam_pos[a] - H.last[a];
    memcpy(H.last, v->cam_pos, sizeof H.last);
    const int cut = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 1000.0f * 1000.0f;
    for (int a = 0; a < 3; a++) H.vel[a] = cut ? 0.0f : H.vel[a] + (d[a] - H.vel[a]) * 0.1f;

    const f32 fx = -v->view[8], fy = -v->view[9], l = sqrtf(fx * fx + fy * fy);
    if (A.col && !v->interior && l > 1e-4f) {
        H.turn = (H.turn + 1u) % 3u;
        for (u32 i = 0; i < 3; i++) {
            if (cut) H.up[i] = -1.0f; /* unknown */
            if (!cut && i != H.turn) continue;
            const f32 k = 700.0f * (f32)(i + 1u) / l;
            const f32 at[3] = {v->cam_pos[0] + fx * k, v->cam_pos[1] + fy * k, v->cam_pos[2]}, down[3] = {0.f, 0.f, -1.f};
            OskRayHit rh;
            H.up[i] = osk_collision_raycast(A.col, at, down, 6000.0f, &rh) ? v->cam_pos[2] - rh.point[2] : -1.0f;
        }
        /* the middle one of three known heights: one roof or tree top does not count */
        const f32 *u = H.up;
        if (u[0] >= 0.0f && u[1] >= 0.0f && u[2] >= 0.0f) {
            const f32 mid = fmaxf(fminf(u[0], u[1]), fminf(fmaxf(u[0], u[1]), u[2]));
            const int high = H.high ? mid > 300.0f : mid > 500.0f;
            H.held = high != H.high ? H.held + 1u : 0u;
            if (cut || H.held > (high ? 30u : 180u)) H.high = high, H.held = 0;
        }
    }
    const f32 goal = (H.high ? OSK_SHADOW_RADIUS_HIGH : OSK_SHADOW_RADIUS) - OSK_SHADOW_MARGIN;
    H.far = cut ? goal : H.far < goal ? fminf(H.far + 25.0f, goal) : fmaxf(H.far - 25.0f, goal);
    /* the wide map stays until the shadows have drawn back into the narrow one */
    v->shadow_radius = H.far > OSK_SHADOW_RADIUS - OSK_SHADOW_MARGIN + 1.0f ? OSK_SHADOW_RADIUS_HIGH : OSK_SHADOW_RADIUS;
    v->shadow_far = H.far;
    /* a map takes some 25 frames to make and serves about as long: it is laid where the camera will be then */
    f32 ahead[2];
    osk_shadow_lead(&H.lead, fx, fy, v->shadow_radius, cut, ahead);
    const f32 sp = sqrtf(H.vel[0] * H.vel[0] + H.vel[1] * H.vel[1] + H.vel[2] * H.vel[2]);
    const f32 lead = osk_shadow_lead_frames(sp, v->shadow_radius);
    v->shadow_center[0] = v->cam_pos[0] + ahead[0] + H.vel[0] * lead;
    v->shadow_center[1] = v->cam_pos[1] + ahead[1] + H.vel[1] * lead;
    v->shadow_center[2] = v->cam_pos[2] + H.vel[2] * lead;
}

/* Cell.SetFogPlanes / SetFogPower / SetFogColor of the cell the player is in */
static void cell_fog_apply(void) {
    if (!s_cell_fog.mask || !DR.interior || s_cell_fog.cell != DR.interior_cell) return;
    OskEnvState *e = &A.env_state;
    if (s_cell_fog.mask & (1u << OSK_QFOG_PLANES)) e->fog_near = s_cell_fog.near, e->fog_far = s_cell_fog.far;
    if (s_cell_fog.mask & (1u << OSK_QFOG_POWER)) e->fog_power = s_cell_fog.power;
    if (s_cell_fog.mask & (1u << OSK_QFOG_COLOR)) {
        memcpy(e->fog_near_color, s_cell_fog.color, sizeof e->fog_near_color);
        memcpy(e->fog_far_color, s_cell_fog.color + 3, sizeof e->fog_far_color);
    }
    const f32 range = fmaxf(1.f, e->fog_far - e->fog_near);
    e->fog_params[0] = e->fog_near / range;
    e->fog_params[1] = 1.f / range;
    e->fog_params[2] = e->fog_power;
}
/* tcl: the player goes where he looks, through everything (R2 / sprint: faster). */
/* The player's step, with what moves about them. A moving part (a blade, a ram, a gate) pushes whoever it is in, and in a
 * narrow passage the only way out of it can lead through the wall: then they stay where they were, between the two, and
 * the part goes past them. The middle of the capsule never goes through anything that stands still. */
static void player_step(const OskInput *mv, f32 dt) {
    f32 from[3], d[3];
    memcpy(from, A.player.pos, sizeof from);
    osk_player_update(&A.player, mv, dt, A.col);
    if (!A.col) return;
    f32 len = 0.f;
    for (int a = 0; a < 3; a++) d[a] = A.player.pos[a] - from[a], len += d[a] * d[a];
    len = sqrtf(len);
    if (len < 0.01f) return;
    /* lifted onto the land from under it: where fast travel to Raldbthar and Cradle Stone Tower puts one (their markers lie
     * 579 and 16,400 units below the ground; put back each step, he stayed there for good) */
    f32 land;
    if (d[2] > 0.f && osk_collision_terrain_height(A.col, from[0], from[1], &land, NULL) && from[2] < land - 2.f) return;
    f32 o[3] = {from[0], from[1], from[2] + 0.5f * osk_player_capsule(&A.player).height};
    for (int k = 0; k < 4 && len > 0.01f; k++) {
        OskRayHit h;
        if (!osk_collision_raycast(A.col, o, d, len, &h)) return;
        OskWorldPropState st;
        const u32 ref = hit_ref(&h, NULL);
        if (!ref || !osk_world_prop_state(ref, &st) || !st.owns_collision) { /* it stands still */
            memcpy(A.player.pos, from, sizeof from);
            A.player.vel[0] = A.player.vel[1] = 0.f;
            return;
        }
        const f32 past = h.distance + 0.05f;
        f32 dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int a = 0; a < 3; a++) o[a] += d[a] / dl * past;
        len -= past;
    }
}

static void player_no_clip(const OskInput *in, f32 dt) {
    f32 fwd[3], right[3], p[3];
    if (!in || (in->lx == 0.f && in->ly == 0.f)) { memset(A.player.vel, 0, sizeof A.player.vel); return; }
    osk_camera_basis(&A.camera, fwd, right, NULL);
    const f32 step = ((in->buttons & A.settings.btn_sprint) ? 1800.f : 600.f) * dt;
    for (int i = 0; i < 3; i++) p[i] = A.player.pos[i] + (fwd[i] * in->ly + right[i] * in->lx) * step;
    osk_player_place(&A.player, p, A.camera.yaw);
}

static int s_undrawn; /* nobody sees this frame (the Vita's ffwd.txt): what only serves its picture is left out */
void osk_app_undrawn(int on) { s_undrawn = on; }
const OskAppFrame *osk_app_frame(const OskInput *in, f32 dt) {
    if (dt > 0.1f) dt = 0.1f;
    if (dt < 0.f) dt = 0.f;
    in = pause_filter(in, &dt); /* U1: paused = no input, simulation dt 0 (rendering continues) */
    { /* tests: OSK_CONSOLE_LATE="FRAMES:cmd;cmd": console commands once FRAMES frames have run in the world (after a
       * --load, which OSK_CONSOLE_RUN comes before) */
        static int s_late = -1;
        if (s_late < 0) s_late = getenv("OSK_CONSOLE_LATE") ? atoi(getenv("OSK_CONSOLE_LATE")) : 0;
        if (s_late > 0 && DR.phase == OSK_APP_TRANSITION_NONE && --s_late == 0) {
            const char *e = strchr(getenv("OSK_CONSOLE_LATE"), ':');
            char b[256];
            snprintf(b, sizeof b, "%s", e ? e + 1 : "");
            for (char *c = strtok(b, ";"); c; c = strtok(NULL, ";")) OSK_LOGI("app: console: %s: %s", c, osk_console_exec(c) ? "done" : "failed");
        }
    }
    if (!app_paused() && DR.phase == OSK_APP_TRANSITION_NONE && s_pending_load_ev && osk_quest_app_sys()) {
        s_pending_load_ev = 0;
        osk_quest_player_load_game(osk_quest_app_sys());
    }
    OskInput qin;
    in = quest_filter_input(in, &qin, &dt); /* T-QUEST: controls disabled by scripts, race menu */
    if (dt > 0.f && CB.ok) {
        world_sys_ensure();
        const OskPlayerSkills *bsk = app_skills();
        osk_blessings_set_player(&s_bless, bsk ? bsk->level : 1u, CB.pc.in_combat, 0);
        osk_blessings_update_real_time(&s_bless, dt);
        const f32 env_ts = A.env_ok && A.env.timescale > 0.f ? A.env.timescale : 20.f;
        osk_blessings_advance_game_hours(&s_bless, dt * env_ts / 3600.f);
        const u32 bev = osk_blessings_take_events(&s_bless);
        if (bev) {
            app_skills_form_perks(&s_bless, bev);
            app_magic_sync_afflictions(&s_bless);
            cb_apply_skills();
        }
        const f32 ts = (CB.pc.time_scale > 0.f ? CB.pc.time_scale : 1.f) * app_magic_time_scale();
        if (ts > 0.05f && ts < 0.999f) dt *= ts;
    }
    if (s_time_mult != 1.f) dt = fminf(dt * s_time_mult, 0.1f); /* sgtm (no longer steps than a slow frame's) */
    qg_help_tick(dt, in);
    qg_sound_wait_tick(dt);
    summon_tick(dt);
    looks_tick();
    OskAppFrame *F = &A.frame;
    F->dt = dt;
    F->decal_clear = 0;
    F->decal_add_count = 0;
    {   /* simulation clock for the fidelity ledger / event trace (menus and pause stop it) */
        static double sim_t;
        sim_t += dt;
        osk_fid_set_time(sim_t);
        if (A.frame_index && (A.frame_index % (g_osk_stats_period * 5u)) == 0) osk_fid_report();
    }
    osk_world_map_close();
    osk_frame_next();
    {   /* things that did not fit in the frame's memory are missing from the picture */
        static u32 refused;
        if ((A.frame_index % 300u) == 0 && osk_frame_failures() != refused) {
            OSK_LOGW("app: %u allocations did not fit in the frame memory (%u KB, peak %u KB)",
                     (unsigned)(osk_frame_failures() - refused), (unsigned)(osk_frame_capacity() >> 10),
                     (unsigned)(osk_frame_peak() >> 10));
            refused = osk_frame_failures();
        }
    }

    const int rt = g_osk_render_sync != NULL; /* T-RT: streaming and residency run last, after the render thread is done */
    if (!rt) {
        OSK_ZONE_BEGIN("stream");
        osk_stream_pump(DR.phase == OSK_APP_TRANSITION_NONE ? 250u : 4000u);
        OSK_ZONE_END();
    } else if (DR.phase != OSK_APP_TRANSITION_NONE) {
        osk_render_sync();
        osk_world_render_idle();
    } else {
        osk_res_set_defer_gpu(1); /* defer cell-unload GPU frees past osk_render_sync() so game thread never stalls on RT */
    }

    OSK_ZONE_BEGIN("game");
    int frozen = door_update(in, dt);
    qg_fade_tick(dt);
    CB.no_hud = QG.cart_hud || s_menus_hidden;
    {
        f32 sway[3]; /* concussion */
        app_magic_camera_shake(sway);
        osk_camera_shake_update(&A.camera, dt, sway);
    }
    osk_camera_look(&A.camera, frozen ? NULL : in, dt);
    bot_frame(dt);
    if (A.camera.mode != OSK_CAMERA_FREE) {
        if (!DR.interior) col_update(A.player.pos, 0);
        scol_update(A.player.pos);
        col_landless();
        if (A.snap_pending && snap_to_ground(A.player.pos)) {
            osk_player_place(&A.player, A.player.pos, A.player.heading);
            A.snap_pending = 0;
        }
        A.player.view_yaw = A.camera.yaw;
        A.player.view_pitch = A.camera.pitch;
        A.player.overencumbered = (u8)osk_app_overencumbered();
        if (frozen || QG.riding || QG.on_block || QG.ai_driven || QG.controls || osk_dialogue_active() || s_rm_cam ||
            CB.pc.in_combat) /* (it turned the view off the body, and the test player, whose hands are no pad, struck beside every foe) */
            osk_camera_vanity_reset(&A.camera, 1);
        else
            osk_camera_vanity_tick(&A.camera, in, dt);
        A.player.lock_heading = A.camera.vanity_active;
        OskInput pin;
        if (!frozen && !ride_player(dt)) { /* T-INTROVIS: seated in a quest vehicle: placed, no physics */
            f32 seat[3];
            if (s_sit.active) { /* in a chair: there, until he moves or gets up */
                const int up = in && (in->pressed & (OSK_BTN_CROSS | OSK_BTN_TRIANGLE)) != 0;
                osk_sit_update(&s_sit, 0.f, 0.f, in ? sqrtf(in->lx * in->lx + in->ly * in->ly) : 0.f, up, dt, seat);
                osk_player_place(&A.player, seat, s_sit.active ? s_sit.seat_yaw : A.player.heading);
            } else if (s_mount.active) {
                /* Horse riding (OskMountState): interact or jump dismounts cleanly; otherwise tick horse locomotion. */
                if (in && (in->pressed & (OSK_BTN_CROSS | OSK_BTN_TRIANGLE))) {
                    f32 dpos[3];
                    const u32 href = s_mount.horse_ref;
                    osk_mount_exit(&s_mount, dpos);
                    osk_player_place(&A.player, dpos, s_mount.heading);
                    if (href) osk_actors_set_directive(href, NULL);
                    if (s_mount_prev_cam == OSK_CAMERA_FIRST) A.camera.mode = OSK_CAMERA_FIRST;
                } else {
                    OskMountInput mi;
                    memset(&mi, 0, sizeof mi);
                    if (in) {
                        mi.throttle = in->ly;
                        mi.steer = in->lx;
                        mi.sprint_held = (u8)((in->buttons & A.settings.btn_sprint) != 0);
                        mi.attack_pressed = (u8)((in->pressed & OSK_BTN_R) != 0);
                        mi.attack_held = (u8)((in->buttons & OSK_BTN_R) != 0);
                    }
                    mi.aim_yaw = A.camera.yaw;
                    mi.aim_pitch = A.camera.pitch;
                    osk_mount_update(&s_mount, &mi, dt, A.col);
                    f32 rpos[3];
                    osk_mount_rider_pos(&s_mount, rpos);
                    A.player.pos[0] = rpos[0];
                    A.player.pos[1] = rpos[1];
                    A.player.pos[2] = s_mount.pos[2] + 32.f;
                    A.player.heading = s_mount.heading;
                    memcpy(A.player.vel, s_mount.vel, sizeof A.player.vel);
                    A.player.grounded = s_mount.grounded;
                }
            } else {
                const OskInput *mv = combat_filter_input(in, &pin); /* G1: stamina/death mask */
                OskInput auto_in;
                if (QG.walk) { /* a script walks him: his own legs, so the ground, steps and walls are the same as ever */
                    memset(&auto_in, 0, sizeof auto_in);
                    auto_in.ly = QG.walk > 1 ? 1.f : 0.4f;
                    A.player.view_yaw = QG.walk_yaw;
                    mv = &auto_in;
                }
                static OskBlocker blk[32]; /* issue #4 */
                osk_player_set_blockers(&A.player, blk, QG.walk ? 0u : player_blockers(blk, 32));
                A.player.health_max = CB.pc.av.base[0];
                if (s_no_clip) player_no_clip(mv, dt);
                else player_step(mv, dt);
                osk_player_set_blockers(&A.player, NULL, 0);
                A.player.view_yaw = A.camera.yaw;
                if (in && (fabsf(in->rx) > 0.15f || fabsf(in->ry) > 0.15f)) QG.look_t = 2.f;
            }
        }
        QG.walk = 0;
        {
            f32 vs[3];
            A.camera.sitting = (u8)(s_mount.active || s_sit.active || (osk_quest_app_sys() && osk_quest_player_vehicle(osk_quest_app_sys(), vs)));
        }
        osk_camera_update(&A.camera, &A.player, A.col, dt);
    } else if (s_rm_cam) {
        /* T-CHARGEN: no input reaches the player, but it keeps falling to the ground and idling (a never-grounded
         * player poses in the fall clip, arms out); the race menu sets the camera itself */
        if (!DR.interior) col_update(A.player.pos, 0);
        scol_update(A.player.pos);
        col_landless();
        if (A.snap_pending && snap_to_ground(A.player.pos)) {
            osk_player_place(&A.player, A.player.pos, A.player.heading);
            A.snap_pending = 0;
        }
        OskInput none;
        memset(&none, 0, sizeof none);
        A.player.view_yaw = A.player.heading;
        A.player.health_max = CB.pc.av.base[0];
        if (!frozen) osk_player_update(&A.player, &none, dt, A.col);
    } else {
        scol_update(A.camera.pos);
        if (A.snap_pending && !DR.interior) { /* a teleport under the free camera (capture tours): the player lands too */
            col_update(A.player.pos, 0);
            if (snap_to_ground(A.player.pos)) {
                osk_player_place(&A.player, A.player.pos, A.player.heading);
                A.snap_pending = 0;
            }
        }
        osk_camera_free_move(&A.camera, in, dt);
    }
    osk_camera_frame_view(&A.camera, &F->view);
    watch_view(&F->view, dt);
    door_loading_check();
    if (DR.phase == OSK_APP_TRANSITION_NONE) door_find_target(&F->view);
    else DR.target = NULL, DR.target_ref = DR.target_dest = DR.swing = 0;
    autoscript_frame(dt);
    { /* imagespace modifiers (scripts' ImageSpaceModifier): into the env grade / sun / sky, and the screen overlay */
        const u32 live = osk_imod_update(app_paused() ? 0.f : dt, &s_imod, F->overlay);
#ifndef __vita__
        /* no overlay pass off the Vita (tools render the view only): the fade colour goes into the grade */
        memcpy(s_imod.fade, F->overlay, sizeof s_imod.fade);
#endif
        (void)live;
    }
    if (DR.interior && !DR.env_interior) {
        fill_interior_lighting(&F->view);
        F->view.time_seconds += dt;
        F->env_active = 0;
        F->hour = A.env_ok ? A.env_state.hour : 12.f;
        if (A.env_ok) osk_env_update(&A.env, dt, &A.env_state); /* keep the clock running */
    } else if (A.env_ok) {
        OSK_ZONE_BEGIN("env");
        osk_env_set_position(&A.env, F->view.cam_pos[0], F->view.cam_pos[1]);
        /* Eye adaptation keeps measuring through a script fade: the renderer turns each picture back with the grade and the
         * fades it was drawn with (gfx/gfx_luma.h), so nothing jumps when the fade ends. */
        const f32 fade_now = fmaxf(DR.fade, QG.fade);
        /* Skyrim adapts through the fade in after a load too (the fade is in the tonemap pass, after the adapt pass), and the
         * place is new: it stays taken as adapted until the fade is over */
        const int adapting = DR.phase == OSK_APP_TRANSITION_NONE || DR.phase == OSK_APP_TRANSITION_FADE_IN;
        static u32 s_menu; /* the pictures of a menu are not the scene's: wait until they are gone */
        s_menu = app_paused() ? 4u : s_menu ? s_menu - 1u : 0u;
        if (DR.phase == OSK_APP_TRANSITION_FADE_IN) osk_env_adapt_reset(&A.env);
        if (adapting && dt > 0.f && fade_now < 0.9f && !s_menu) {
            f32 shown = -1.f, scene = -1.f;
#ifdef __vita__
            scene = osk_gfx_scene_luma(&shown);
#endif
            s_exp_probe[1] = shown;
            s_exp_probe[2] = (f32)F->view.light_set_count;
            if (scene >= 0.f) {
                osk_env_measured(&A.env, &A.env_state, scene, dt);
            } else {
                const f32 fx = -F->view.view[8], fy = -F->view.view[9], fz = -F->view.view[10];
                const f32 sun_dot = fx * A.env_state.light_dir[0] + fy * A.env_state.light_dir[1] + fz * A.env_state.light_dir[2];
                osk_env_adapt_view(&A.env, &A.env_state, A.camera.pitch, sun_dot, F->view.light_set_count, dt);
            }
            if ((A.frame_index % 900u) == 0)
                OSK_LOGI("env: auto-exposure luma %.2f adapt %.2f exp x%.2f pivot %.2f", (double)shown,
                         (double)A.env.adapt_luma, (double)(A.env.exposure_scale > 0.f ? A.env.exposure_scale : 1.f),
                         (double)A.env_state.grade_avg_luma);
        }
        if (DR.interior) osk_env_set_room(&A.env, osk_world_room_at(F->view.cam_pos));
        osk_env_set_imod(&A.env, &s_imod);
        osk_env_update(&A.env, dt, &A.env_state);
        cell_fog_apply();
        osk_env_apply_frame_view(&A.env_state, &F->view);
        if (!F->view.interior) /* sun.txt: stand-in for the shadows Skyrim's sun casts (there are none here) */
            for (int i = 0; i < 3; i++) F->view.sun_color[i] *= s_sun_scale;
        F->view.mist = 1.f - (1.f - QG.veil[0]) * (1.f - QG.veil[1]);
        /* Cool neutral silver-slate atmospheric haze matching Skyrim.app (avoids green-gray over-bleach). */
        static const f32 k_mist[3] = {0.16f, 0.18f, 0.20f};
        for (int i = 0; i < 3; i++) {
            F->view.fog_color[i] *= 1.f + k_mist[i] * F->view.mist;
            F->view.fog_near_color[i] *= 1.f + k_mist[i] * F->view.mist;
        }
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 3; i++) F->view.sky_color[r][i] += (F->view.fog_color[i] - F->view.sky_color[r][i]) * F->view.mist;
        OSK_ZONE_END();
        F->env_active = 1;
        F->weather_form_id = A.env_state.weather_form_id;
        F->hour = A.env_state.hour;
    } else {
        fill_lighting(&F->view);
        F->view.time_seconds += dt;
        F->hour = 12.f;
    }
    F->day = A.env_ok ? A.env.day : 0;
    if (DR.interior) F->view.interior = 1;
    else if (!A.env_ok) F->view.interior = 0;
    /* Skyrim draws the sky in a show-sky interior (CELL DATA 0x80: its XCCM region's weather) and none in a no-sky
     * worldspace (WRLD DATA 0x20: Blackreach, whose far cavern shows the fog colour) */
    F->view.sky_mode = DR.interior ? ((A.env_ok && A.env_state.sky_visible) ? OSK_SKY_INDOORS : OSK_SKY_DEFAULT)
                                   : ((osk_world_flags() & OSK_WRLD_NO_SKY) ? OSK_SKY_NONE : OSK_SKY_DEFAULT);
    { /* Forward weather wind + precipitation + eased upward-ray roof occlusion to renderer (osk_gfx_set_weather). */
        static f32 s_cover;
        f32 target_cover = DR.interior ? 1.f : 0.f;
        if (!DR.interior && A.col && (A.env_state.rain > 0.01f || A.env_state.snow > 0.01f || A.env_state.precip > 0.01f)) {
            const f32 up[3] = {0.f, 0.f, 1.f};
            OskRayHit ch;
            if (osk_collision_raycast(A.col, F->view.cam_pos, up, 900.f, &ch) && !ch.terrain) target_cover = 1.f;
        }
        const f32 step = dt > 0.f ? fminf(1.f, dt * 4.f) : 1.f;
        s_cover += (target_cover - s_cover) * step;
        F->weather_wind_dir[0] = A.env_ok ? A.env_state.wind_dir[0] : 1.f;
        F->weather_wind_dir[1] = A.env_ok ? A.env_state.wind_dir[1] : 0.f;
        F->weather_wind_speed = A.env_ok ? A.env_state.wind_speed : 0.2f;
        F->weather_rain = (A.env_ok && !DR.interior) ? A.env_state.rain : 0.f;
        F->weather_snow = (A.env_ok && !DR.interior) ? A.env_state.snow : 0.f;
        F->weather_cover = s_cover;
        { /* the weather's own particles (SPGD): Blackreach's floating spores, Sovngarde's stardust, light snow */
            const u32 pf = (A.env_ok && !DR.interior) ? A.env_state.precipitation_form_id : 0;
            const void *tab = pf ? osk_quest_app_table(OSK_FOURCC('S', 'P', 'G', 'D')) : NULL; /* kept once read */
            const OskRecSpgd *g = tab ? (const OskRecSpgd *)osk_rec_find(tab, pf) : NULL;
            F->weather_precip = g ? A.env_state.precip : 0.f;
            F->weather_spgd_type = g ? (s32)g->type : -1;
            F->weather_spgd[0] = g ? g->gravity_velocity : 0.f;
            F->weather_spgd[1] = g ? g->particle_size_x : 0.f;
            F->weather_spgd[2] = g ? g->particle_size_y : 0.f;
            F->weather_spgd[3] = g ? (f32)g->box_size : 0.f;
            F->weather_spgd[4] = g ? g->density : 0.f;
            F->weather_spgd[5] = g ? (f32)g->subtex_x : 0.f;
            F->weather_spgd[6] = g ? (f32)g->subtex_y : 0.f;
            F->weather_spgd[7] = g ? g->rotation_velocity : 0.f;
            F->weather_spgd[8] = g ? g->initial_rotation : 0.f;
            /* C6: its texture (skyfx.osk), loaded only while it falls; 0 until resident (the plain shapes meanwhile) */
            F->weather_spgd_tex = (g && g->type != 0 && g->texture_key && F->weather_precip > 0.f) ? sky_layer_texture(g->texture_key) : 0;
        }
    }
    emit_frame();
    OSK_ZONE_END();

    if (!rt) {
        OSK_ZONE_BEGIN("residency");
        sky_textures_frame(F);
        osk_res_update();
        OSK_ZONE_END();
    }

    OSK_ZONE_BEGIN("world");
    f32 vel[3] = {0, 0, 0};
    const f32 *load_at = watch_free() ? A.camera.pos : F->view.cam_pos; /* the world stays loaded round the player */
    if (A.have_last_cam && dt > 0.f)
        for (int i = 0; i < 3; i++) vel[i] = (load_at[i] - A.last_cam[i]) / dt;
    memcpy(A.last_cam, load_at, sizeof A.last_cam);
    A.have_last_cam = 1;
    osk_world_set_frame_dt(dt);
    osk_world_update(load_at, vel);
    app_props_frame(dt);
    F->draws.items = (OskDrawItem *)osk_frame_alloc(sizeof(OskDrawItem) * A.cfg.max_draws, 16);
    F->draws.capacity = F->draws.items ? A.cfg.max_draws : 0;
    F->draws.count = 0;
    F->draws.shadow = NULL;
    F->draws.shadow_casters = NULL;
    F->draws.shadow_caster_count = 0;
    F->draws.shadow_caster_capacity = 0;
    F->draws.shadow_static_count = 0;
    F->draws.shadow_dynamic_near = (u8)(QG.riding != 0);
    F->draws.shadow_has_static = 0;
    shadow_view(&F->view);
    u32 wsh = 0u;
    if (!F->view.interior && !F->view.world_map && F->view.sun_dir[2] > 0.05f) {
#ifdef __vita__
        const int sw = osk_gfx_shadow_wants_casters();
        if (sw & OSK_SH_WANT_MOVERS) wsh |= OSK_WORLD_SH_MOVERS;
        if (sw & OSK_SH_WANT_STATIC) wsh |= OSK_WORLD_SH_STATIC;
#else
        wsh = OSK_WORLD_SH_MOVERS | OSK_WORLD_SH_STATIC;
#endif
    }
    osk_actors_set_shadow_want((wsh & OSK_WORLD_SH_MOVERS) != 0);
    if (wsh) {
        const u32 sh_cap = (wsh & OSK_WORLD_SH_STATIC) ? 3072u : 512u;
        F->draws.shadow_casters = (OskDrawItem *)osk_frame_alloc(sizeof(OskDrawItem) * sh_cap, 16);
        F->draws.shadow_caster_capacity = F->draws.shadow_casters ? sh_cap : 0;
        F->draws.shadow_has_static = (u8)((wsh & OSK_WORLD_SH_STATIC) != 0);
    }
    swing_frame(dt);
    moved_props_frame(); /* T-INTROVIS: quest-moved carts / props drawn where they are */
    phys_frame(dt);      /* loose things: shoved, thrown, fallen */
    osk_sunmap_update(F->view.cam_pos, F->view.sun_dir, F->view.interior); /* update BEFORE build_draws so draws read current sunmap */
    if (!s_undrawn) osk_world_build_draws(&F->view, &F->draws);
    if (F->draws.shadow_casters && !s_undrawn) osk_world_build_shadow_casters_ex(&F->view, F->view.shadow_radius, &F->draws, wsh);
    fill_point_lights(&F->view, dt); /* after build_draws so interior rooms_update() runs once per frame */
#ifndef __vita__
    apply_fade(&F->view, fmaxf(DR.fade, QG.fade)); /* tools: no overlay pass. The Vita draws F->fade as a black overlay */
#endif
    OSK_ZONE_END();
    OSK_ZONE_BEGIN("grass");
    scene_switches(F);
    if (!s_grass_hidden && !s_undrawn) osk_grass_frame(&F->view, &F->draws, osk_world_mode() == 1 ? osk_world_current_form() : 0);
    OSK_ZONE_END();
    actors_frame(F, s_ai_disabled ? 0.f : dt); /* F3: living NPCs (update + skinned draws) */
    in = items_frame(F, in, dt); /* I1: equipment/effects, item + container + corpse activation (consumes CROSS) */
    combat_frame(F, in, dt); /* G1: player body + combat + HUD */

    OSK_ZONE_BEGIN("particles"); /* T-PARTICLES: after actors & combat so spell hand art and breath track this frame's bones */
    if (!app_paused()) fxe_frame_update(dt, &F->view);
    osk_art_draw(&F->view, &F->draws); /* issue #4: the meshes of the game's effect models (breath cones, spells) */
#ifdef __vita__
    if (s_ptc_budget.cap > s_ptc_budget.floor) { /* the host has no display: the budget stays at ptc_px */
        const OskGfxExtraStats *gx = osk_gfx_extra_stats();
        osk_particles_set_fill_budget(osk_ptc_budget_update(&s_ptc_budget, gx ? gx->flip_late_us : -1));
    }
#endif
    if (!s_undrawn) osk_particles_frame(app_paused() ? 0.f : dt, &F->view, &F->draws);
    OSK_ZONE_END();

    OSK_ZONE_BEGIN("audio");
    audio_frame(&F->view, F->hour, CB.pc.in_combat);
    OSK_ZONE_END();
    const int creating = osk_app_race_menu_open();
    if (creating && QG.race_wait == 1) QG.race_wait = 2; /* the platform took the request */
    /* nothing goes on while the player makes a character, nor during the new game's load (menu mode) */
    if (!app_paused() && !creating && s_ng_load != 2) quest_step(dt, in);

    if (rt) {
        OSK_ZONE_BEGIN("rt_wait");
        osk_render_sync();
        OSK_ZONE_END();
        osk_res_set_defer_gpu(0);
        osk_world_render_idle();
        OSK_ZONE_BEGIN("rt_idle"); /* T-RTIDLE */
        osk_world_idle_update();
        osk_grass_idle();
        osk_particles_idle();
        OSK_ZONE_END();
        OSK_ZONE_BEGIN("stream");
        osk_stream_pump(DR.phase == OSK_APP_TRANSITION_NONE ? 250u : 4000u);
        OSK_ZONE_END();
        OSK_ZONE_BEGIN("residency");
        sky_textures_frame(F);
        osk_res_update();
        OSK_ZONE_END();
    }

    memcpy(F->player_pos, A.player.pos, sizeof F->player_pos);
    map_place(F);
    u32 cc = 0;
    for (u32 i = 0; i < COL_SLOTS; i++) cc += A.col_slots[i].state == 2;
    F->collision_cells = cc;
    F->interior = (u32)DR.interior;
    F->location_form = DR.interior ? DR.interior_cell : DR.cur_world;
    F->door_target = DR.target_ref;
    F->door_dest_cell = DR.target_dest;
    F->transition = (u32)DR.phase;
    F->fade = fmaxf(DR.fade, QG.fade);
    if (CB.hud_demo) F->fade = 1.f; /* T-HUD2 hud_demo: black under the HUD */
    F->transitions_done = DR.done;
    F->last_load_ms = DR.last_load_ms;
    F->static_instances = SC.instances;
    F->static_cells_pending = scol_pending_cells();
    A.frame_index++;
    return F;
}

const char *osk_app_hud_text(void) {
    const OskWorldStats *w = osk_world_stats();
    OskFrameStats fs;
    osk_prof_get_stats(&fs);
    const OskResStats *r = w->res;
    char door_hud[64];
    if (DR.phase == OSK_APP_TRANSITION_LOADING) snprintf(door_hud, sizeof door_hud, "LOADING...");
    else if (DR.target_ref) snprintf(door_hud, sizeof door_hud, "X: open door -> %08x", (unsigned)DR.target_dest);
    else door_hud[0] = 0;
    snprintf(A.hud, sizeof A.hud,
             "pos %.0f %.0f %.0f  cell %d,%d  %s\n"
             "frame avg %.2f ms  p99 %.2f ms  1%%low %.1f fps\n"
             "cells %u/%u ready  refs vis %u/%u  draws %u (terr %u lod %u)\n"
             "res mesh %u KB  tex %u KB  terr %u KB (cells %u/%u)  pending %u inflight %u\n"
             "world upd %u us  build %u us  colcells %u\n"
             "trees %u blk %u inst (-%u cells)  water %u  ep-hidden %u  grass %u inst %u tris %u chunks (%u far, -%u) build max %u us\n"
             "time %05.2f  weather %08x%s\n"
             "%s %08x  static col %u inst (%u pend)  plights %u  rooms %u/%u (-%u refs)  %s\n%s",
             A.frame.view.cam_pos[0], A.frame.view.cam_pos[1], A.frame.view.cam_pos[2],
             (int)floorf(A.frame.view.cam_pos[0] / OSK_CELL_SIZE), (int)floorf(A.frame.view.cam_pos[1] / OSK_CELL_SIZE),
             A.camera.mode == OSK_CAMERA_FREE ? "free" : (A.camera.mode == OSK_CAMERA_THIRD ? "3rd" : "1st"),
             (double)fs.avg_ms, (double)fs.p99_ms, (double)fs.low1_fps, w->cells_detail_ready, w->cells_active,
             w->refs_visible, w->refs_tested, w->draws, w->draws_terrain, w->draws_lod,
             r ? (unsigned)(r->type[OSK_RES_MESH].resident_bytes >> 10) : 0u,
             r ? (unsigned)(r->type[OSK_RES_TEXTURE].resident_bytes >> 10) : 0u,
             r ? (unsigned)(r->type[OSK_RES_TERRAIN].resident_bytes >> 10) : 0u, w->cells_terrain_resident, w->cells_terrain,
             r ? r->pending : 0u,
             r ? r->in_flight : 0u, w->update_us, w->build_us, A.frame.collision_cells,
             w->tree_blocks - w->tree_blocks_culled, w->tree_instances, w->tree_cells_hidden, w->water_draws,
             w->refs_hidden_enable, osk_grass_stats()->instances_drawn, osk_grass_stats()->tris_drawn,
             osk_grass_stats()->chunks_drawn, osk_grass_stats()->chunks_far, osk_grass_stats()->chunks_over_budget, osk_grass_stats()->max_build_us,
             (double)A.frame.hour, (unsigned)A.frame.weather_form_id, A.env_ok ? "" : " (no env)",
             DR.interior ? "interior" : "world", (unsigned)A.frame.location_form, (unsigned)A.frame.static_instances,
             (unsigned)A.frame.static_cells_pending, (unsigned)A.frame.view.point_light_count, w->rooms_visible,
             w->rooms_total, w->refs_culled_room, door_hud, osk_quest_hud_text());
    return A.hud;
}

void osk_app_shutdown(void) {
    osk_fid_report();
    for (u32 k = 0; k < 2; k++)
        if (A.sky_res[k]) osk_res_release(A.sky_res[k]), A.sky_res[k] = 0;
    for (u32 i = 0; i < SKY_TEX_SLOTS; i++) /* T-SKY cloud, star and moon textures */
        if (A.sky_cache[i].res) osk_res_release(A.sky_cache[i].res), A.sky_cache[i].res = 0;
    items_shutdown();
    app_phys_shutdown();
    combat_shutdown();
    app_chargen_shutdown(); /* after the body: the morphed meshes' last references */
    osk_actors_shutdown();
    if (A.audio_ok) osk_audio_shutdown();
    osk_dialogue_shutdown();
    osk_quest_shutdown();
    osk_grass_shutdown();
    osk_sunmap_shutdown();
    osk_rec_shared_reset();
    ui_data_reset();
    osk_particles_menu_shutdown();
    osk_particles_shutdown(); /* T-PARTICLES: material meshes released before the residency manager */
    free(s_ptc_payload);
    s_ptc_payload = NULL;
    osk_world_shutdown(); /* fires UNLOADING for every cell: static collision released */
    app_props_shutdown();
    for (u32 spin = 0; SC.inflight && spin < 20000; spin++) { /* drain collision reads into the heap */
        osk_stream_pump(1000);
        if (SC.inflight) osk_thread_sleep_us(100);
    }
    scol_shutdown();
    osk_ui_model_shutdown();
    osk_res_shutdown();
    osk_stream_shutdown();
    osk_pak_unmount_all();
    for (u32 i = 0; i < COL_IO_BUFS; i++) { free(A.col_io_bufs[i]); A.col_io_bufs[i] = NULL; A.col_io_used[i] = 0; }
    free(A.col_mem);
    free(A.prof_mem);
    free(A.env_payload);
    free(A.sky_payload); /* the renderer copied it (osk_gfx_set_sky_cloud_mesh) */
    A.sky_payload = NULL;
    free(A.stars_payload);
    A.stars_payload = NULL;
    free(A.skyfx_table);
    A.skyfx_table = NULL;
    memset(A.skyfx_cache, 0, sizeof A.skyfx_cache); /* the handles went with osk_res_shutdown */
    osk_world_emit_set(NULL, 0);
    free(s_emit_payload);
    s_emit_payload = NULL;
    app_landhide_free();
    osk_frame_shutdown();
    free(A.frame_mem);
}

/* ------------------------------------------------------------------ pause / save / load (U1)
 * Pause: osk_app_frame keeps streaming, visibility and rendering inputs alive but feeds no input and a zero
 * simulation dt (player, camera, env clock, weather, actors, door fades) and skips the quest/script step.
 * Save: PLYR + LOCN + ENVT + QUST chunks (engine/save format) plus caller chunks (UI map discoveries).
 * Load: validates the whole image first, applies quest state, then travels to the saved location through the
 * normal loading state (fade, stream, place); env clock/weather selection and camera pitch are restored right
 * after the location switch (env_enter re-rolls the weather). A1: ACTR (osk_actors_save: killed refs, moved actors)
 * and CMBT (player combat values / drawn weapon / gear forms + the NPC combatant registry) chunks. */
typedef struct SavePlayer {
    f32 pos[3];
    f32 heading;
    f32 cam_yaw, cam_pitch, cam_zoom;
    u32 cam_mode;           /* OskCameraMode */
    f32 free_pos[3];        /* free camera position (cam_mode == FREE) */
    u32 sneaking;
} SavePlayer;

typedef struct SaveLocation {
    u32 world;              /* current/last exterior world */
    u32 interior_cell;      /* 0 = exterior */
} SaveLocation;

typedef struct SaveEnv {
    double hour;
    u32 day;
    f32 timescale;
    u64 seed;
    s64 slot;
    u32 weather, prev_weather; /* form ids (0 = none) */
    f32 transition;
    u32 forced;
    f32 cloud_speed_scale;
    f32 scroll[32][2];
} SaveEnv;

/* CMBT: SaveCombat, then combatant_count records of combatant_size bytes. v2: cbt_io's fields, 4 bytes each, in its
 * order (add new ones at its end; a reader takes what it knows). v1: raw OskCombatants, read when the size is this build's.
 * Gear forms are informational until equipment can change (fixed iron set). */
typedef struct SaveCombat {
    f32 cur[3], base[3];    /* health, magicka, stamina */
    u32 weapon_form;
    u32 armor_forms[5];
    u32 weapon_drawn, dead;
    u32 hits_dealt, hits_taken, kills;
    u32 combatant_count, combatant_size;
} SaveCombat;

#define CMBT_VERSION 2u
/* One combatant to (load 0) or from (1) `bytes` of a record. Returns the size of a whole one. */
static u32 cbt_io(u8 *p, u32 bytes, OskCombatant *c, int load) {
    const u32 have = bytes / 4u;
    u32 k = 0, u;
    f32 f;
#define CBT_F(x) do { if (k < have) { if (load) { memcpy(&f, p + k * 4u, 4); (x) = isfinite(f) ? f : 0.f; } else { f = (x); memcpy(p + k * 4u, &f, 4); } } k++; } while (0)
#define CBT_U(x, T) do { if (k < have) { if (load) { memcpy(&u, p + k * 4u, 4); (x) = (T)u; } else { u = (u32)(x); memcpy(p + k * 4u, &u, 4); } } k++; } while (0)
    CBT_U(c->ref_id, u32); CBT_U(c->flags, u32);
    OskActorValues *v = &c->av;
    for (u32 i = 0; i < 3; i++) { CBT_F(v->cur[i]); CBT_F(v->base[i]); CBT_F(v->rate[i]); CBT_F(v->delay[i]); }
    CBT_F(v->combat_health_regen_mult); CBT_U(v->combat_health_regen_set, u8);
    OskDefense *d = &c->def;
    CBT_F(d->armor_rating); CBT_U(d->armor_pieces, u32); CBT_F(d->block_skill);
    CBT_U(d->blocking, u8); CBT_U(d->shield, u8); CBT_U(d->deflect_arrows, u8); CBT_U(d->elem_protection, u8);
    CBT_F(d->shield_base_ar); CBT_F(d->weapon_base_dmg); CBT_F(d->shield_bonus); CBT_F(d->shield_wall_mult);
    CBT_F(d->magic_resist); CBT_F(d->fire_resist); CBT_F(d->frost_resist); CBT_F(d->shock_resist);
    CBT_F(d->ward_power); CBT_F(d->stagger_resist); CBT_F(d->reflect_chance); CBT_F(d->dodge_chance); CBT_F(d->reflect_damage);
    OskHit *h = &c->attack;
    CBT_F(h->weapon_damage); CBT_F(h->skill); CBT_U(h->power, u8); CBT_U(h->npc_attacker, u8);
    CBT_U(h->kind, u8); CBT_U(h->power_dir, u8); CBT_U(h->unarmed, u8); CBT_U(h->disarm, u8);
    CBT_F(h->stagger); CBT_F(h->crit_damage); CBT_F(h->crit_chance); CBT_F(h->crit_mult); CBT_F(h->armor_pen);
    CBT_F(h->bleed_dps); CBT_F(h->rng_roll); CBT_F(h->power_mult); CBT_F(h->hitzone_mult);
    CBT_U(h->hitzone, u8); CBT_U(h->crit_on_death, u8); CBT_U(h->crit_exact, u8); CBT_U(h->crit_spell, u32);
    CBT_F(c->reach); CBT_F(c->stagger_t); CBT_F(c->last_hit_t); CBT_U(c->hits_taken, u32); CBT_U(c->foe, u32); CBT_U(c->watch, u32);
    CBT_U(c->ranged, u8); CBT_U(c->sees, u8); CBT_U(c->target, u8);
    CBT_F(c->hello_at); CBT_F(c->chat_at); CBT_F(c->shout_at); CBT_F(c->fight_at); CBT_U(c->fought, u8);
    CBT_F(c->bleed_dps); CBT_F(c->bleed_t); CBT_F(c->paralyze_t);
#undef CBT_F
#undef CBT_U
    return k * 4u;
}
static void cbt_clock(OskCombatant *c, f32 by) { /* its times count from now in a save: the clock starts anew with the program */
    if (c->hello_at != 0.f) c->hello_at += by;
    if (c->chat_at != 0.f) c->chat_at += by;
    if (c->shout_at != 0.f) c->shout_at += by;
    if (c->fight_at != 0.f) c->fight_at += by;
}
static void combat_save(OskSaveWriter *w) {
    u32 room = 0;
    u8 *dst = osk_save_begin(w, OSK_SAVE_CHUNK_ACTORS, 1, &room);
    u32 n = dst ? osk_actors_save(dst, room) : 0;
    osk_save_end(w, n);
    if (dst && !n) w->overflow = 1;
    if (!CB.ok) return;
    SaveCombat c;
    memset(&c, 0, sizeof c);
    memcpy(c.cur, CB.pc.av.cur, sizeof c.cur);
    memcpy(c.base, CB.pc.av.base, sizeof c.base);
    c.weapon_form = CB_FORM_IRON_SWORD;
    memcpy(c.armor_forms, kPlayerArmor, sizeof c.armor_forms);
    c.weapon_drawn = CB.pc.weapon_drawn;
    c.dead = CB.pc.dead;
    c.hits_dealt = CB.pc.hits_dealt;
    c.hits_taken = CB.pc.hits_taken;
    c.kills = CB.kills;
    OskCombatant t;
    memset(&t, 0, sizeof t);
    c.combatant_size = cbt_io(NULL, 0, &t, 0);
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) c.combatant_count += osk_combatant_at(i) != NULL;
    dst = osk_save_begin(w, OSK_SAVE_CHUNK_COMBAT, CMBT_VERSION, &room);
    u32 need = (u32)sizeof c + c.combatant_count * c.combatant_size;
    if (!dst || room < need) { osk_save_end(w, 0); w->overflow = 1; return; }
    memcpy(dst, &c, sizeof c);
    u32 off = (u32)sizeof c;
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) {
        const OskCombatant *cb = osk_combatant_at(i);
        if (!cb) continue;
        t = *cb;
        cbt_clock(&t, -CB.clock);
        off += cbt_io(dst + off, c.combatant_size, &t, 0);
    }
    osk_save_end(w, off);
}

static void combat_load(const OskSaveImage *img) {
    u32 sz = 0;
    const void *ap = osk_save_find(img, OSK_SAVE_CHUNK_ACTORS, &sz, NULL);
    if (ap && osk_actors_load(ap, sz) != OSK_OK) OSK_LOGW("app: actor state in the save is invalid (ignored)");
    if (!ap) osk_actors_revive_all(); /* save without an ACTR chunk: nobody is dead */
    u32 ver = 0;
    const u8 *cp = (const u8 *)osk_save_find(img, OSK_SAVE_CHUNK_COMBAT, &sz, &ver);
    if (!CB.ok) return;
    osk_combatants_reset();
    osk_pcombat_revive(&CB.pc); /* whatever the save has of the player, it is alive */
    if (!cp || sz < sizeof(SaveCombat)) return;
    SaveCombat c;
    memcpy(&c, cp, sizeof c);
    for (int k = 0; k < 3; k++) {
        if (c.base[k] > 0.f) CB.pc.av.base[k] = c.base[k];
        CB.pc.av.cur[k] = c.cur[k] > 0.f ? (c.cur[k] < CB.pc.av.base[k] ? c.cur[k] : CB.pc.av.base[k]) : (k ? 0.f : CB.pc.av.base[k]);
        CB.pc.av.delay[k] = 0.f;
    }
    CB.pc.weapon_drawn = (u8)(c.weapon_drawn != 0);
    CB.pc.action = OSK_BODY_ACT_NONE;
    CB.pc.hits_dealt = c.hits_dealt;
    CB.pc.hits_taken = c.hits_taken;
    CB.kills = c.kills;
    if (sz < sizeof c + (u64)c.combatant_count * c.combatant_size || (ver < 2u ? c.combatant_size != sizeof(OskCombatant) : c.combatant_size < 8u)) return;
    for (u32 i = 0; i < c.combatant_count; i++) {
        OskCombatant t;
        const u8 *rec = cp + sizeof c + (size_t)i * c.combatant_size;
        memset(&t, 0, sizeof t);
        if (ver < 2u) memcpy(&t, rec, sizeof t);
        else {
            cbt_io((u8 *)(uintptr_t)rec, c.combatant_size, &t, 1); /* (read only) */
            cbt_clock(&t, CB.clock);
        }
        OskCombatant *d = t.ref_id ? osk_combatant_add(t.ref_id) : NULL;
        if (!d) continue;
        t.seen = d->seen;
        *d = t;
        d->flags &= ~(u32)OSK_CBT_F_IN_COMBAT; /* fights do not resume across a load */
    }
}

static struct {
    int paused;
    u64 play_us;
    int pending_env, pending_cam;
    SaveEnv env;
    f32 cam_pitch;
} SV;

static void save_reset(void) { memset(&SV, 0, sizeof SV); }
static int app_paused(void) { return SV.paused; }

static const OskInput *pause_filter(const OskInput *in, f32 *dt) {
    static const OskInput none = {0, 0, 0.f, 0.f, 0.f, 0.f};
    if (!SV.paused) {
        SV.play_us += (u64)(*dt * 1e6f);
        return in;
    }
    *dt = 0.f;
    return &none;
}

void osk_app_pause(int paused) { SV.paused = paused != 0; }
void osk_app_menu_tick(f32 real_dt) {
    if (real_dt > 0.f && osk_quest_app_sys()) osk_quest_sys_menu_update(osk_quest_app_sys(), real_dt, 500u);
}
int osk_app_is_paused(void) { return SV.paused; }
u64 osk_app_playtime_ms(void) { return SV.play_us / 1000u; }

u32 osk_app_dragon_souls(void) { return app_skills() ? app_skills()->dragon_souls : 0u; }
int osk_app_overencumbered(void) {
    if (!IT.ok) return 0;
    const OskPlayerSkills *sk = app_skills();
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    world_sys_ensure();
    OskBlessingBonuses bbon;
    osk_blessings_compute(&s_bless, 0, &bbon);
    const f32 cap = 300.f + 5.f * (f32)(sk ? sk->attribute_ups[2] : 0) +
                    (osk_app_has_perk(OSK_PERK_EXTRA_POCKETS) ? 100.f : 0.f) + eb.av_mod[32] + bbon.carry_weight_bonus;
    const int wl_heavy = osk_app_has_perk(OSK_PERK_CONDITIONING) || bbon.weightless_equipped_armor;
    const int wl_light = osk_app_has_perk(OSK_PERK_UNHINDERED) || bbon.weightless_equipped_armor;
    return osk_inv_carry_weight(osk_inv_player(), wl_heavy, wl_light) > cap;
}
u32 osk_app_player_race(void) {
    const OskCgLook *look = osk_app_player_look();
    return look && look->race ? look->race : CB_FORM_NORD_RACE;
}
int osk_app_player_in_faction(u32 faction) {
    OskQuestSys *qs = osk_quest_app_sys();
    return qs ? osk_quest_in_faction(qs, 0x14u, faction) : 0;
}
f32 osk_app_player_get_av(int av) {
    if (osk_av_is_skill(av)) return app_skill_value(av);
    if (CB.ok && av == 24) return CB.pc.av.cur[0];
    if (CB.ok && av == 25) return CB.pc.av.cur[1];
    if (CB.ok && av == 26) return CB.pc.av.cur[2];
    return 0.f;
}

void osk_app_apply_options(const OskAppOptions *o) {
    OskAutosaveConfig ac;
    osk_save_autosave_get_config(&ac);
    ac.on_rest = o->autosave_rest, ac.on_wait = o->autosave_wait, ac.on_travel = o->autosave_travel, ac.on_menu = o->autosave_character;
    if (o->autosave_minutes > 0) ac.every_x_mins = (f32)o->autosave_minutes;
    osk_save_autosave_configure(&ac);
    if (A.env_ok && o->timescale >= 0.f) osk_env_set_timescale(&A.env, o->timescale);
    A.settings.invert_y = o->invert_y ? 1 : 0;
    A.settings.look_speed_x = 180.f * (3.14159265f / 180.f) * (0.25f + 1.5f * o->look);
    A.settings.look_speed_y = 120.f * (3.14159265f / 180.f) * (0.25f + 1.5f * o->look);
    const int d = o->difficulty < 0 ? 0 : o->difficulty > 5 ? 5 : o->difficulty;
    s_difficulty = d;
    if (CB.ok) osk_combat_set_difficulty(d, &CB.gmst); /* fDiffMultHPByPC*, fDiffMultHPToPC* (else combat_init) */
    CB.hud_fade = 1.f - o->hud_opacity;
    CB.no_crosshair = !o->crosshair;
    CB.no_floats = !o->floating_markers;
    osk_hud_set_scale(o->hud_scale > 0.f ? o->hud_scale : 1.f, o->subtitle_scale > 0.f ? o->subtitle_scale : 1.f); /* issue #4 */
    if (A.audio_ok) {
        static const struct { u8 cat, vol; } k[] = {{OSK_SCAT_MUSIC, 0}, {OSK_SCAT_SFX, 1}, {OSK_SCAT_AMBIENT, 1}, {OSK_SCAT_UI, 1}, {OSK_SCAT_VOICE, 2}};
        const f32 vol[3] = {o->music_volume, o->effects_volume, o->voice_volume};
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) osk_audio_set_category_volume(k[i].cat, vol[k[i].vol] < 0.f ? 0.f : vol[k[i].vol]);
        osk_audio_set_master_volume(o->master_volume < 0.f ? 0.f : o->master_volume);
    }
}

static u32 env_weather_form(u32 index) {
    if (!A.env_ok || index >= A.env.hdr->weathers.count) return 0;
    return ((const OskEnvWeather *)(A.env.base + A.env.hdr->weathers.offset))[index].form_id;
}

static int env_weather_index(u32 form, u32 *out) {
    const OskEnvWeather *w = form ? osk_env_find_weather(&A.env, form) : NULL;
    if (!w) return 0;
    *out = (u32)(w - (const OskEnvWeather *)(A.env.base + A.env.hdr->weathers.offset));
    return 1;
}

int osk_app_save_settled(void) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const int settled = !qs || !osk_quest_starts_pending(qs);
    s_save_hurry = (u8)!settled;
    return settled;
}

u32 osk_app_save_state(void *buf, u32 cap, const OskSaveMeta *meta_in, OskAppSaveExtraFn extra, void *user) {
    u64 t0 = osk_time_us(), tp = t0;
    u32 us[10] = {0}; /* where the time goes: base, quest, combat, items, magic, chargen, skills, stats+world, wsta, extra */
#define SAVE_LAP(i) do { const u64 tn = osk_time_us(); us[i] = (u32)(tn - tp); tp = tn; } while (0)
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, cap);
    /* mid-door: save the destination (the switch has not happened yet) or the arrival */
    int to_dest = DR.phase == OSK_APP_TRANSITION_FADE_OUT;
    SavePlayer p;
    memset(&p, 0, sizeof p);
    memcpy(p.pos, to_dest ? DR.dest.pos : A.player.pos, sizeof p.pos);
    p.heading = to_dest ? DR.dest.heading : A.player.heading;
    p.cam_yaw = to_dest ? DR.dest.heading : A.camera.yaw;
    p.cam_pitch = to_dest ? 0.f : A.camera.pitch;
    p.cam_zoom = A.camera.zoom;
    p.cam_mode = (u32)A.camera.mode;
    memcpy(p.free_pos, A.camera.pos, sizeof p.free_pos);
    p.sneaking = A.player.sneaking;
    osk_save_put(&w, OSK_SAVE_CHUNK_PLAYER, 1, &p, sizeof p);
    SaveLocation l;
    memset(&l, 0, sizeof l);
    l.world = to_dest ? DR.dest.world : DR.cur_world;
    l.interior_cell = to_dest ? DR.dest.interior_cell : (DR.interior ? DR.interior_cell : 0);
    osk_save_put(&w, OSK_SAVE_CHUNK_LOCATION, 1, &l, sizeof l);
    if (A.env_ok) {
        SaveEnv e;
        memset(&e, 0, sizeof e);
        e.hour = A.env.hour;
        e.day = A.env.day;
        e.timescale = A.env.timescale;
        e.seed = A.env.seed;
        e.slot = A.env.slot;
        e.weather = env_weather_form(A.env.current);
        e.prev_weather = env_weather_form(A.env.previous);
        e.transition = A.env.transition;
        e.forced = (u32)A.env.forced;
        e.cloud_speed_scale = A.env.cloud_speed_scale;
        memcpy(e.scroll, A.env.scroll, sizeof e.scroll);
        osk_save_put(&w, OSK_SAVE_CHUNK_ENV, 1, &e, sizeof e);
    }
    SAVE_LAP(0);
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 starting = qs ? osk_quest_starts_pending(qs) : 0; /* osk_quest_save finishes them first */
    u32 qcrc = 0;
    if (qs) {
        u32 room = 0;
        u8 *dst = osk_save_begin(&w, OSK_SAVE_CHUNK_QUEST, 1, &room);
        u32 n = dst ? osk_quest_save(qs, dst, room) : 0;
        if (!n) OSK_LOGE("app: quest state does not fit the save buffer (%u bytes left)", (unsigned)room);
        const u64 tc = osk_time_us();
        osk_save_end(&w, n); /* (the chunk's CRC) */
        qcrc = (u32)(osk_time_us() - tc);
        if (!n) w.overflow = 1;
    }
    SAVE_LAP(1);
    combat_save(&w); /* A1: ACTR + CMBT */
    SAVE_LAP(2);
    items_save(&w);  /* I1: INVT + WITM + LOOT */
    SAVE_LAP(3);
    app_magic_save(&w); /* M1: MAGC */
    SAVE_LAP(4);
    app_chargen_save(&w); /* T-CHARGEN: CHGN (the player's look) */
    SAVE_LAP(5);
    app_skills_save(&w); /* T-SKILLS: SKIL (skills, skill XP, level) */
    SAVE_LAP(6);
    {
        u32 n;
        const s32 *st = osk_stats_data(&n);
        osk_save_put(&w, OSK_STATS_CHUNK, 1, st, n);
    }
    {
        world_sys_ensure();
        OskBlessingsSave bs;
        osk_blessings_save_fill(&s_bless, &bs);
        osk_save_put(&w, OSK_SAVE_CHUNK_BLESS, OSK_BLESSINGS_SAVE_VERSION, &bs, (u32)sizeof bs);
        OskCrimeSave cs;
        osk_crime_save_fill(&s_crime, &cs);
        osk_save_put(&w, OSK_SAVE_CHUNK_CRIME, OSK_CRIME_SAVE_VERSION, &cs, (u32)sizeof cs);
        OskMountSave ms;
        osk_mount_save_fill(&s_mount, &ms);
        osk_save_put(&w, OSK_SAVE_CHUNK_MOUNT, OSK_MOUNT_SAVE_VERSION, &ms, (u32)sizeof ms);
    }
    SAVE_LAP(7);
    wsta_save(&w); /* WSTA: gates, pillars, what glides; the summoned creature; the seat */
    app_phys_save(&w); /* PHYS: loose things that lie elsewhere now */
    SAVE_LAP(8);
    if (extra) extra(user, &w);
    SAVE_LAP(9);
#undef SAVE_LAP
    OskSaveMeta m;
    memset(&m, 0, sizeof m);
    if (meta_in) m = *meta_in;
    m.playtime_ms = osk_app_playtime_ms();
    m.world_form = l.world;
    m.interior_cell = l.interior_cell;
    memcpy(m.pos, p.pos, sizeof m.pos);
    m.game_hour = A.env_ok ? (f32)A.env.hour : A.frame.hour;
    m.game_day = A.env_ok ? A.env.day : 0;
    u32 size = osk_save_finish(&w, &m);
    OSK_LOGI("app: save state %u bytes (%u chunks) in %u us%s (base %u quest %u [%u starting, crc %u] combat %u items %u magic %u "
             "chargen %u skills %u world %u wsta %u extra %u)", (unsigned)size, (unsigned)w.chunks, (unsigned)(osk_time_us() - t0),
             size ? "" : " - BUFFER TOO SMALL", us[0], us[1], (unsigned)starting, (unsigned)qcrc, us[2], us[3], us[4], us[5], us[6], us[7], us[8], us[9]);
    return size;
}

/* Load check (Vita loadsave.txt, osk-sim "load"): a loaded save is serialised again and its chunks compared with the
 * file's. What the load applies at once (quests and the script VM, inventory, world items, containers, magic, look,
 * skills, stats) is compared right after osk_app_load_state; where the player is (LOCN, PLYR position) and the actors
 * (ACTR, CMBT) once the travel has switched there. "load check: ... ok" / "DIFFERS" lines in the log. */
typedef struct LoadSig { u32 fourcc, size, crc; } LoadSig; /* ACTR, CMBT: only the part a load keeps */
static struct {
    u8 on, at_switch;
    u32 n;
    LoadSig c[48];
    SaveLocation loc;
    f32 pos[3];
} LCK;
void osk_app_load_check(int on) { LCK.on = (u8)(on != 0); }
static u32 load_sigs(const void *data, u32 size, LoadSig *out, u32 cap) {
    OskSaveImage img;
    if (osk_save_parse(data, size, &img) != OSK_OK) return 0;
    u32 off = sizeof(OskSaveHeader), n = 0;
    for (u32 i = 0; i < img.hdr->chunk_count && n < cap; i++) {
        OskSaveChunk c;
        memcpy(&c, img.base + off, sizeof c);
        out[n].fourcc = c.fourcc, out[n].size = c.size, out[n].crc = c.crc;
        const u8 *pl = img.base + off + sizeof c;
        u32 keep = 0;
        if (c.fourcc == OSK_SAVE_CHUNK_ACTORS && c.size >= 16u) { /* who is dead (positions: the actors move on) */
            u32 nd;
            memcpy(&nd, pl + 8, 4);
            keep = 16u + nd * 4u <= c.size ? 8u + nd * 4u : 0u, pl += 8;
        } else if (c.fourcc == OSK_SAVE_CHUNK_COMBAT && c.size >= sizeof(SaveCombat)) {
            keep = (u32)offsetof(SaveCombat, combatant_count); /* the player's; NPC fights do not resume across a load */
        }
        if (keep) out[n].size = keep, out[n].crc = osk_crc32(0, pl, keep);
        n++;
        off += (u32)sizeof c + ((c.size + (OSK_SAVE_ALIGN - 1)) & ~(u32)(OSK_SAVE_ALIGN - 1));
    }
    return n;
}
static const char *load_cc(u32 fourcc, char out[5]) {
    memcpy(out, &fourcc, 4);
    out[4] = 0;
    return out;
}
/* Serialises the state now and compares the chunks `only` with the loaded file's. */
static u32 load_check_size;
/* Where two chunks first differ (-1: the same over the shorter one). */
static s32 load_first_diff(const void *a, u32 asz, const void *b, u32 bsz, u32 fourcc) {
    OskSaveImage ia, ib;
    if (osk_save_parse(a, asz, &ia) != OSK_OK || osk_save_parse(b, bsz, &ib) != OSK_OK) return -1;
    u32 na = 0, nb = 0;
    const u8 *pa = (const u8 *)osk_save_find(&ia, fourcc, &na, NULL), *pb = (const u8 *)osk_save_find(&ib, fourcc, &nb, NULL);
    if (!pa || !pb) return -1;
    for (u32 i = 0; i < na && i < nb; i++)
        if (pa[i] != pb[i]) return (s32)i;
    return -1;
}
static const void *s_load_file; /* the loaded image, while osk_app_load_state runs */
static void load_check_compare(const char *when, const u32 *only, u32 nonly) {
    const u32 cap = load_check_size * 2u + (256u << 10);
    u8 *buf = (u8 *)malloc(cap);
    if (!buf) return;
    const u32 n = osk_app_save_state(buf, cap, NULL, NULL, NULL);
    LoadSig now[48];
    const u32 nn = n ? load_sigs(buf, n, now, OSK_ARRAY_COUNT(now)) : 0;
    u32 same = 0, diff = 0;
    char cc[5], list[160] = "";
    for (u32 k = 0; k < nonly; k++) {
        const LoadSig *a = NULL, *b = NULL;
        for (u32 i = 0; i < LCK.n; i++) if (LCK.c[i].fourcc == only[k]) a = &LCK.c[i];
        for (u32 i = 0; i < nn; i++) if (now[i].fourcc == only[k]) b = &now[i];
        if (!a && !b) continue;
        const int ok = a && b && a->size == b->size && a->crc == b->crc;
        same += (u32)ok, diff += (u32)!ok;
        const size_t l = strlen(list);
        snprintf(list + l, sizeof list - l, " %s %s", load_cc(only[k], cc), ok ? "=" : "DIFFERS");
        if (!ok) OSK_LOGW("load check: %s chunk %s: file %u bytes crc %08x, now %u bytes crc %08x, first difference at byte %d", when,
                          cc, a ? a->size : 0u, a ? a->crc : 0u, b ? b->size : 0u, b ? b->crc : 0u,
                          s_load_file && n ? (int)load_first_diff(s_load_file, load_check_size, buf, n, only[k]) : -1);
    }
    free(buf);
    OSK_LOGI("load check: %s: %u chunks as saved, %u differ:%s -> %s", when, same, diff, list, diff ? "DIFFERS" : "ok");
}
static void load_check_switch(void) {
    if (!LCK.at_switch) return;
    LCK.at_switch = 0;
    const SaveLocation l = {DR.cur_world, DR.interior ? DR.interior_cell : 0};
    const f32 dx = A.player.pos[0] - LCK.pos[0], dy = A.player.pos[1] - LCK.pos[1], dz = A.player.pos[2] - LCK.pos[2];
    const f32 d = sqrtf(dx * dx + dy * dy + dz * dz);
    const int ok = l.world == LCK.loc.world && l.interior_cell == LCK.loc.interior_cell && d < 1.f;
    OSK_LOGI("load check: arrival: world %08x interior %08x (saved %08x %08x), player %.1f %.1f %.1f, %.2f units from the saved "
             "place -> %s", (unsigned)l.world, (unsigned)l.interior_cell, (unsigned)LCK.loc.world, (unsigned)LCK.loc.interior_cell,
             (double)A.player.pos[0], (double)A.player.pos[1], (double)A.player.pos[2], (double)d, ok ? "ok" : "DIFFERS");
    static const u32 kArrive[] = {OSK_SAVE_CHUNK_ACTORS, OSK_SAVE_CHUNK_COMBAT}; /* the actors come back with the cell */
    load_check_compare("arrival", kArrive, OSK_ARRAY_COUNT(kArrive));
}

OskResult osk_app_load_state(const void *data, u32 size) {
    u64 t0 = osk_time_us();
    OskSaveImage img;
    OskResult r = osk_save_parse(data, size, &img);
    if (r != OSK_OK) { OSK_LOGW("app: save rejected (%d)", (int)r); return r; }
    u32 psz = 0, lsz = 0, esz = 0, qsz = 0;
    const SavePlayer *pp = (const SavePlayer *)osk_save_find(&img, OSK_SAVE_CHUNK_PLAYER, &psz, NULL);
    const SaveLocation *lp = (const SaveLocation *)osk_save_find(&img, OSK_SAVE_CHUNK_LOCATION, &lsz, NULL);
    const SaveEnv *ep = (const SaveEnv *)osk_save_find(&img, OSK_SAVE_CHUNK_ENV, &esz, NULL);
    const void *qp = osk_save_find(&img, OSK_SAVE_CHUNK_QUEST, &qsz, NULL);
    if (!pp || psz < sizeof(SavePlayer) || !lp || lsz < sizeof(SaveLocation)) return OSK_ERR_FORMAT;
    SavePlayer p;
    SaveLocation l;
    memcpy(&p, pp, sizeof p); /* chunk payloads are only 4-byte aligned */
    memcpy(&l, lp, sizeof l);
    Travel d;
    memset(&d, 0, sizeof d);
    d.world = l.world ? l.world : A.cfg.world_form_id;
    d.interior_cell = l.interior_cell;
    memcpy(d.pos, p.pos, sizeof d.pos);
    d.heading = p.heading;
    if (!door_dest_exists(&d)) {
        OSK_LOGW("app: saved location %08x/%08x is not in the mounted paks", (unsigned)l.world, (unsigned)l.interior_cell);
        return OSK_ERR_NOT_FOUND;
    }
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs && qp && (r = osk_quest_save_check(qp, qsz)) != OSK_OK) { /* nothing has been touched yet: the running game goes on */
        OSK_LOGW("app: quest state in the save is invalid (%d): save rejected", (int)r);
        return r;
    }
    osk_dialogue_end();
    if (qs && qp && osk_quest_load(qs, qp, qsz) != OSK_OK) {
        OSK_LOGW("app: quest state in the save is invalid; quests keep their current state");
        r = OSK_ERR_FORMAT;
    } else if (qs) {
        s_pending_load_ev = 1;
    }
    qg_presentation_reset();
    memset(&QN, 0, sizeof QN); /* HUD quest updates: the loaded journal is not news */
    combat_load(&img); /* A1: actors despawn now; the travel below respawns them with the saved state */
    items_load(&img);  /* I1: inventory, taken refs, opened containers (re-applies equipment) */
    app_chargen_load(&img); /* T-CHARGEN: CHGN (absent = the default body); before magic so race powers/spells match */
    app_magic_load(&img); /* M1: MAGC (absent = starting loadout) */
    {
        u32 n = 0;
        const void *st = osk_save_find(&img, OSK_STATS_CHUNK, &n, NULL);
        osk_stats_load(st, st ? n : 0);
        world_sys_ensure();
        osk_blessings_init(&s_bless);
        osk_crime_reset(&s_crime);
        osk_mount_init(&s_mount);
        osk_sit_init(&s_sit);
        osk_grab_init(&s_grab);
        summon_reset();
        s_world_sys_inited = 1;
        const void *bp = osk_save_find(&img, OSK_SAVE_CHUNK_BLESS, &n, NULL);
        if (bp) osk_blessings_save_apply(&s_bless, bp, n);
        app_magic_sync_afflictions(&s_bless);
        const void *cp = osk_save_find(&img, OSK_SAVE_CHUNK_CRIME, &n, NULL);
        if (cp && osk_crime_save_apply(&s_crime, cp, n)) app_crime_chests_fill();
        s_law_mirror.valid = 0, memset(&s_arrest, 0, sizeof s_arrest); /* the quests hear the loaded bounties */
        OskHold hold = OSK_HOLD_WHITERUN;
        if (osk_crime_jail_pending(&s_crime, &hold) && app_jail_find(hold)) osk_crime_jail_resume(&s_crime); /* in the cell still */
        const void *mp = osk_save_find(&img, OSK_SAVE_CHUNK_MOUNT, &n, NULL);
        if (mp) osk_mount_save_apply(&s_mount, mp, n);
        wsta_load(&img);
    }
    app_skills_load(&img); /* T-SKILLS: SKIL + PERK (absent = starting skills of the loaded look's race) */
    if (app_skills()) osk_blessings_sync_skills(&s_bless, app_skills());
    {
        OskPlayerSkills *sk = app_skills();
        if (sk && qs) {
            for (u32 i = 0; i < sk->perk_count; i++) osk_quest_player_perk(qs, sk->perks[i], 1);
        }
        if (CB.ok && sk && !osk_save_find(&img, OSK_SAVE_CHUNK_COMBAT, NULL, NULL)) {
            for (int k = 0; k < 3; k++) CB.pc.av.base[k] = CB.pc.av.cur[k] = 100.f + 10.f * (f32)sk->attribute_ups[k];
        }
        if (CB.ok) cb_apply_skills();
    }
    SV.pending_env = 0;
    if (A.env_ok && ep && esz >= sizeof(SaveEnv)) {
        memcpy(&SV.env, ep, sizeof SV.env);
        SV.pending_env = 1;
    }
    SV.pending_cam = 1;
    SV.cam_pitch = p.cam_pitch;
    SV.play_us = img.hdr->playtime_ms * 1000u;
    A.camera.zoom = p.cam_zoom;
    A.player.sneaking = (u8)(p.sneaking != 0);
    if (p.cam_mode == OSK_CAMERA_FREE) {
        A.camera.mode = OSK_CAMERA_FREE;
        memcpy(A.camera.pos, p.free_pos, sizeof A.camera.pos);
    } else {
        A.camera.mode = p.cam_mode == OSK_CAMERA_THIRD ? OSK_CAMERA_THIRD : OSK_CAMERA_FIRST;
    }
    if (d.interior_cell) DR.cur_world = d.world; /* exterior world to return to (travel_switch keeps it for interiors) */
    if (LCK.on) { /* everything but where the player is has been applied: compare it now */
        static const u32 kNow[] = {OSK_SAVE_CHUNK_QUEST, OSK_SAVE_CHUNK_INVENTORY, OSK_SAVE_CHUNK_WORLD_ITEMS, OSK_SAVE_CHUNK_LOOT,
                                   OSK_SAVE_CHUNK_MAGIC, OSK_CG_SAVE_CHUNK, OSK_SKILLS_SAVE_CHUNK, OSK_SKILLS_PERK_CHUNK,
                                   OSK_STATS_CHUNK};
        LCK.n = load_sigs(data, size, LCK.c, OSK_ARRAY_COUNT(LCK.c));
        load_check_size = size;
        LCK.loc = l;
        memcpy(LCK.pos, p.pos, sizeof LCK.pos);
        s_load_file = data;
        load_check_compare("applied", kNow, OSK_ARRAY_COUNT(kNow));
        s_load_file = NULL;
        LCK.at_switch = 1;
    }
    travel_begin_ex(&d, LOAD_GAME_FADE_S, 0.f, MIN_LOAD_FADE_IN_S);
    osk_app_arrival_hold(d.pos);
    DR.t = DR.fade_out_s + DR.fade_wait_s; /* the menu already covered the screen: switch on the next frame */
    OSK_LOGI("app: loading save (%u bytes) -> %s %08x at %.0f %.0f %.0f, parse+apply %u us", (unsigned)size,
             d.interior_cell ? "interior" : "world", (unsigned)(d.interior_cell ? d.interior_cell : d.world),
             (double)d.pos[0], (double)d.pos[1], (double)d.pos[2], (unsigned)(osk_time_us() - t0));
    return r == OSK_ERR_FORMAT ? OSK_ERR_FORMAT : OSK_OK;
}

static void save_after_switch(void) {
    if (SV.pending_env && A.env_ok) {
        const SaveEnv *e = &SV.env;
        u32 cur = 0, prev = 0;
        A.env.hour = e->hour >= 0.0 && e->hour < 24.0 ? e->hour : 12.0;
        A.env.day = e->day;
        A.env.timescale = e->timescale;
        A.env.seed = e->seed;
        if (env_weather_index(e->weather, &cur)) {
            if (!env_weather_index(e->prev_weather, &prev)) prev = cur;
            A.env.current = cur;
            A.env.previous = prev;
            A.env.transition = e->transition;
            A.env.slot = e->slot;
            A.env.forced = (int)e->forced;
        } /* else: weather not in this env.osk -> keep the fresh roll for the saved hour */
        A.env.cloud_speed_scale = e->cloud_speed_scale;
        memcpy(A.env.scroll, e->scroll, sizeof A.env.scroll);
        osk_env_evaluate(&A.env, &A.env_state);
    }
    if (SV.pending_cam) A.camera.pitch = SV.cam_pitch;
    SV.pending_env = SV.pending_cam = 0;
}

f32 osk_app_game_days(void) { return app_game_days_now(); }

/* ---- Developer Console callbacks (engine/ui/ui_console.h) ---- */
static int con_is_player(u32 ref) { return ref == 0 || ref == 0x14u; }
static void con_out(char *out, u32 cap, const char *fmt, ...) { /* adds to it */
    const u32 n = (u32)strlen(out);
    va_list ap;
    if (n + 1 >= cap) return;
    va_start(ap, fmt);
    vsnprintf(out + n, cap - n, fmt, ap);
    va_end(ap);
}
static int con_toggle_flag(void *u, const char *flag, int *out) {
    (void)u;
    static const struct { const char *name; int *v; } k[] = {
        {"tgm", &s_god_mode}, {"tim", &s_immortal}, {"tcl", &s_no_clip}, {"tai", &s_ai_disabled}, {"tcai", &s_combat_ai_disabled},
        {"tdetect", &s_undetected}, {"tm", &s_menus_hidden}, {"tg", &s_grass_hidden}, {"tws", &s_water_hidden},
        {"tll", &s_lod_hidden}, {"tt", &s_trees_hidden}, {"ts", &s_sky_hidden}, {"tb", &s_borders},
    };
    if (!strcmp(flag, "tfc")) {
        const int on = A.camera.mode != OSK_CAMERA_FREE;
        osk_app_set_free_camera(on);
        if (out) *out = on;
        return 1;
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (!strcmp(flag, k[i].name)) {
            *k[i].v = !*k[i].v;
            if (out) *out = *k[i].v;
            return 1;
        }
    return 0; /* twf: the GPU programs have no line mode */
}
static int con_add_item(void *u, u32 ref, u32 form, s32 count) {
    (void)u;
    if (!con_is_player(ref)) return 0;
    if (count > 0) osk_inv_add(osk_inv_player(), form, count, 0);
    else if (count < 0) osk_inv_remove(osk_inv_player(), form, -count);
    return 1;
}
static int con_add_spell(void *u, u32 ref, u32 form) { (void)u; return con_is_player(ref) ? app_magic_learn(form) : 0; }
static void con_perks_changed(OskPlayerSkills *sk) {
    sk->rev++;
    if (CB.ok) cb_apply_skills();
}
static int con_add_perk(void *u, u32 ref, u32 form) {
    (void)u;
    OskPlayerSkills *sk = app_skills();
    if (!con_is_player(ref) || !sk || !osk_skills_add_perk(sk, form)) return 0;
    if (osk_quest_app_sys()) osk_quest_player_perk(osk_quest_app_sys(), form, 1);
    if (s_perk_engine_ready) osk_perks_add(&s_player_perks, form, 0);
    con_perks_changed(sk);
    return 1;
}
static int con_remove_perk(u32 form) {
    OskPlayerSkills *sk = app_skills();
    if (!sk || !osk_skills_remove_perk(sk, form)) return 0;
    if (s_perk_engine_ready) osk_perks_remove(&s_player_perks, form);
    con_perks_changed(sk);
    return 1;
}
static int con_set_level(void *u, u32 ref, s32 lv) {
    (void)u;
    OskPlayerSkills *sk = app_skills();
    if (!con_is_player(ref) || lv < 1 || !sk) return 0;
    sk->level = (u32)lv;
    con_perks_changed(sk);
    return 1;
}
/* The skill by its name in the game's data (Marksman, Speechcraft ..) or on screen (Archery, Speech). -1: none. */
static int con_skill(const char *name) {
    for (int k = 0; k < OSK_SKILL_COUNT; k++)
        if (!strcasecmp(name, osk_av_names[OSK_AV_FIRST_SKILL + k]) || !strcasecmp(name, app_skills_name(k))) return k;
    return -1;
}
static int con_adv_skill(void *u, const char *name, f32 amount) {
    (void)u;
    const int k = name ? con_skill(name) : -1;
    if (k < 0 || amount <= 0.f) return 0;
    app_skills_use(OSK_AV_FIRST_SKILL + k, amount);
    return 1;
}
static int con_actor_value(void *u, u32 ref, int op, const char *name, f32 val, f32 *out) {
    (void)u;
    static const char *const attr[3] = {"health", "magicka", "stamina"};
    if (!CB.ok || !name) return 0;
    const int pc = con_is_player(ref), k = pc ? con_skill(name) : -1;
    if (k >= 0) {
        OskPlayerSkills *sk = app_skills();
        if (!sk) return 0;
        if (op == 1 || op == 3) sk->base[k] = fmaxf(0.f, val);
        else if (op == 2) sk->mod[k] += val;
        if (op) con_perks_changed(sk);
        if (out) *out = osk_skills_value(sk, k);
        return 1;
    }
    if (pc && !strcasecmp(name, "dragonsouls")) {
        OskPlayerSkills *sk = app_skills();
        if (!sk) return 0;
        if (op == 1 || op == 3) sk->dragon_souls = val > 0.f ? (u32)(val + 0.5f) : 0u;
        else if (op == 2) {
            const f32 nv = (f32)sk->dragon_souls + val;
            sk->dragon_souls = nv > 0.f ? (u32)(nv + 0.5f) : 0u;
        }
        if (out) *out = (f32)sk->dragon_souls;
        return 1;
    }
    OskCombatant *c = pc ? NULL : osk_combatant_get(ref);
    OskActorValues *av = pc ? &CB.pc.av : c ? &c->av : NULL;
    for (int i = 0; av && i < 3; i++) {
        if (strcasecmp(name, attr[i])) continue;
        if (op == 1 || op == 3) av->base[i] = av->cur[i] = fmaxf(1.f, val);
        else if (op == 2) av->base[i] = fmaxf(1.f, av->base[i] + val), av->cur[i] = fmaxf(0.f, av->cur[i] + val);
        else if (op == 4) osk_av_damage(av, i, val, &CB.gmst); /* DamageActorValue: the maximum stays, regen waits as for a blow */
        else if (op == 5) av->cur[i] = fminf(av->base[i], av->cur[i] + fmaxf(0.f, val));
        if (op == 4 && i == 0 && av->cur[0] <= 0.f) {
            if (pc) osk_pcombat_kill(&CB.pc);
            else if (c) cb_out_of_health(c);
        }
        if (out) *out = av->cur[i];
        return 1;
    }
    /* the regeneration AVs, as Skyrim's console has them (setav healrate 0 ...) */
    static const char *const regen[7] = {"healrate", "magickarate", "staminarate", "healratemult", "magickaratemult", "staminaratemult",
                                         "combathealthregenmult"};
    for (int i = 0; av && i < 7; i++) {
        if (strcasecmp(name, regen[i])) continue;
        const int k = i % 3;
        if (op >= 4) return 0; /* (no damage to a rate) */
        if (pc) {
            if (op == 1 || op == 3) CB.con_regen_base[i] = val, CB.con_regen_mod[i] = 0.f;
            else if (op == 2) CB.con_regen_mod[i] += val;
            /* (cb_player_regen takes it within 10 frames) */
        } else if (op) { /* an NPC keeps what it is given (its abilities were added once, cb_npc_regen) */
            f32 *f = i < 3 ? &av->rate[k] : i < 6 ? &av->rate_mult_add[k] : &av->combat_health_regen_mult;
            const f32 cur = i < 3 ? av->rate[k] : i < 6 ? 100.f + av->rate_mult_add[k] : av->combat_health_regen_mult;
            const f32 nv = op == 2 ? cur + val : val;
            *f = i < 3 ? fmaxf(0.f, nv) : i < 6 ? nv - 100.f : fmaxf(0.f, nv);
            if (i == 6) osk_av_set_combat_health_regen(av, av->combat_health_regen_mult);
        }
        if (out) *out = i < 3 ? av->rate[k] : i < 6 ? 100.f + av->rate_mult_add[k] : av->combat_health_regen_mult;
        return 1;
    }
    return 0;
}
static const OskRecQust *con_quest(const char *id, u32 *form) { /* by editor id or form id */
    OskQuestSys *qs = osk_quest_app_sys();
    const void *t = qs ? osk_quest_tables(qs)->qust : NULL;
    u32 f = 0;
    char *end = NULL;
    if (!t || !id || !id[0]) return NULL;
    if (!ui_row("EDHX", osk_rec_edid_hash(id), &f, sizeof f) || !osk_rec_find(t, f)) {
        f = (u32)strtoul(id, &end, 16);
        if (*end) return NULL;
    }
    *form = f;
    return (const OskRecQust *)osk_rec_find(t, f);
}
static int con_set_stage(void *u, const char *id, s32 stage) {
    (void)u;
    u32 f = 0;
    return stage >= 0 && con_quest(id, &f) ? osk_quest_set_stage(osk_quest_app_sys(), f, (u32)stage) : 0;
}
static int con_get_stage(void *u, const char *id, s32 *out) {
    (void)u;
    u32 f = 0;
    if (!con_quest(id, &f)) return 0;
    *out = (s32)osk_quest_get_stage(osk_quest_app_sys(), f);
    return 1;
}
static int con_complete_quest(void *u, const char *id) { /* the first stage that ends it well */
    (void)u;
    u32 f = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    const OskRecQust *q = con_quest(id, &f);
    if (!q) return 0;
    const u32 *logs = (const u32 *)osk_rec_list(osk_quest_tables(qs)->qust, q->logs, 4);
    for (u32 i = 0; logs && i < q->logs.count; i++) {
        OskRecQuestLog l;
        memcpy(&l, logs + i * 4u, sizeof l);
        if (l.flags & OSK_QLOG_F_COMPLETE_QUEST) return osk_quest_set_stage(qs, f, l.stage) && osk_quest_is_completed(qs, f);
    }
    return 0;
}
static int con_sqt(void *u, char *out, u32 cap) {
    (void)u;
    OskQuestTarget t[8];
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 n = qs ? osk_quest_active_targets(qs, t, 8) : 0;
    out[0] = 0;
    for (u32 i = 0; i < n; i++)
        con_out(out, cap, "%s%s objective %u: %08X (%.0f %.0f %.0f)", i ? "\n" : "", osk_quest_edid(qs, t[i].quest), (unsigned)t[i].objective,
                (unsigned)t[i].alias_ref, (double)t[i].pos[0], (double)t[i].pos[1], (double)t[i].pos[2]);
    return n != 0;
}
static int con_race_menu(void *u) {
    (void)u;
    if (!osk_app_chargen_available()) return 0;
    osk_app_request_race_menu(0);
    return 1;
}
static int con_go(const f32 pos[3], f32 heading, u32 world, u32 cell) {
    /* far across the same land its ground, floors and rocks are not loaded yet: through the loading state, as by a door
     * (put down at once at Ustengrav's sunken door he fell 580 units, past the floor that came in a moment later) */
    const int far = !cell && hypotf(pos[0] - A.player.pos[0], pos[1] - A.player.pos[1]) > 6000.f;
    if (space_is_here(world, cell) && !far) { osk_app_teleport(pos, heading); return 1; }
    return osk_app_travel(cell ? 0 : world, cell, pos, heading) == OSK_OK;
}
static int con_move_to(void *u, u32 mover, u32 dest) {
    (void)u;
    f32 p[3];
    u32 world = 0, cell = 0;
    return con_is_player(mover) && script_ref_place(dest, p, &world, &cell) && con_go(p, A.player.heading, world, cell);
}
/* A cell's name without its spaces, in small letters. */
static void con_plain(const char *s, char *out, u32 cap) {
    u32 n = 0;
    for (; *s && n + 1 < cap; s++)
        if ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9')) out[n++] = *s;
        else if (*s >= 'A' && *s <= 'Z') out[n++] = (char)(*s + 32);
    out[n] = 0;
}
/* The cell of a door's arrival point: an interior by its form id, its name on screen, or an editor id that ends with
 * that name ("WhiterunBreezehome"): the paks do not carry the cells' editor ids. */
static int app_cell_travel(const char *name) {
    const OskQuestSys *qs = osk_quest_app_sys();
    const void *t = qs ? osk_quest_tables(qs)->door : NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)t;
    char *end = NULL, want[96];
    const u32 id = (u32)strtoul(name, &end, 16), by_id = end != name && !*end ? id : 0;
    const OskRecDoor *best = NULL;
    u32 best_len = 0, seen = 0;
    con_plain(name, want, sizeof want);
    const OskRecDoor *rows = h ? (const OskRecDoor *)((const u8 *)t + h->rows_offset) : NULL;
    for (u32 i = 0; h && i < h->count; i++) {
        const OskRecDoor *d = &rows[i];
        if (!d->dest_cell || d->dest_cell == seen) continue;
        if (d->dest_cell == by_id) { best = d; break; }
        OskRecUnam nm;
        char text[96], plain[96];
        seen = d->dest_cell;
        if (!ui_row("UNAM", d->dest_cell, &nm, sizeof nm)) continue;
        ui_stru(nm.name, text, sizeof text);
        con_plain(text, plain, sizeof plain);
        const u32 n = (u32)strlen(plain), w = (u32)strlen(want);
        if (n > 3 && n > best_len && n <= w && !strcmp(want + w - n, plain)) best = d, best_len = n;
    }
    return best && con_go(best->dest_pos, best->dest_rot_z, 0, best->dest_cell);
}
static int con_coc(void *u, const char *cell) { (void)u; return app_cell_travel(cell); }
static int con_kill(void *u, u32 ref) {
    (void)u;
    if (con_is_player(ref)) { osk_pcombat_kill(&CB.pc); return 1; }
    OskCombatant *c = osk_combatant_get(ref);
    if (!c) return 0;
    c->av.cur[0] = 0.f;
    c->flags |= OSK_CBT_F_DEAD;
    osk_actors_command(ref, OSK_ACTOR_CMD_DIE);
    return 1;
}
/* A dead actor gets up, whole (the quest system has it alive again). 0 = it was not lying here. */
static int app_stand_up(u32 ref) {
    OskActorState as[64];
    if (!osk_actors_is_dead(ref)) return 0;
    /* the actors get up together or not at all: the other bodies here lie down again at once, and who lies elsewhere the
     * quest system remembers (osk_actors_set_dead_fn) */
    const u32 n = osk_actors_list(as, 64);
    osk_actors_revive_all();
    for (u32 i = 0; i < n; i++) if (as[i].dead && as[i].ref_id != ref) osk_actors_command(as[i].ref_id, OSK_ACTOR_CMD_DIE);
    OskCombatant *c = osk_combatant_get(ref);
    if (c) {
        c->flags &= ~(u32)(OSK_CBT_F_DEAD | OSK_CBT_F_IN_COMBAT);
        memcpy(c->av.cur, c->av.base, sizeof c->av.cur);
        c->stagger_t = c->bleed_t = c->bleed_dps = c->paralyze_t = 0.f;
    }
    return 1;
}
static int con_resurrect(void *u, u32 ref) {
    (void)u;
    if (!con_is_player(ref)) {
        OskQuestSys *qs = osk_quest_app_sys();
        if (!qs || !osk_actors_is_dead(ref) || !osk_quest_ref_resurrect(qs, ref)) return 0;
        app_stand_up(ref);
        return 1;
    }
    memcpy(CB.pc.av.cur, CB.pc.av.base, sizeof CB.pc.av.cur);
    CB.pc.dead = 0;
    return 1;
}
static int con_set_scale(void *u, u32 ref, f32 scale) {
    (void)u;
    if (!osk_quest_app_sys() || !ref) return 0;
    osk_quest_ref_set_scale(osk_quest_app_sys(), ref, scale);
    return 1;
}
static int con_set_enabled(void *u, u32 ref, int on) {
    (void)u;
    if (!osk_quest_app_sys() || con_is_player(ref)) return 0;
    osk_quest_ref_set_disabled(osk_quest_app_sys(), ref, !on);
    return 1;
}
static int con_quit(void *u) { (void)u; s_sys_req.what = OSK_APP_SYS_QUIT; return 1; }
/* A slot by its name ("quicksave", "autosave2", "slot12" / "save12"), else the newest save. */
static int con_load(void *u, const char *name) {
    (void)u;
    int slot = -1;
    const char *d = name;
    while (*d && (*d < '0' || *d > '9')) d++;
    const int n = *d ? atoi(d) : 0;
    if (!strncasecmp(name, "quick", 5)) slot = OSK_SAVE_SLOT_QUICK;
    else if (!strncasecmp(name, "auto", 4) && n >= 1 && n <= OSK_SAVE_AUTO_SLOTS) slot = OSK_SAVE_SLOT_AUTO_BASE + n - 1;
    else if (*d && osk_save_slot_is_manual(n)) slot = n;
    else slot = osk_save_io_latest();
    const OskSaveSlotInfo *si = slot >= 0 ? osk_save_io_slot(slot) : NULL;
    if (!si || !si->valid) return 0;
    s_sys_req.what = OSK_APP_SYS_LOAD, s_sys_req.slot = slot;
    return 1;
}
int osk_app_take_system_request(int *slot) {
    const int what = s_sys_req.what;
    if (slot) *slot = s_sys_req.slot;
    s_sys_req.what = 0;
    return what;
}
static int con_get_scale(void *u, u32 ref, f32 *out) {
    (void)u;
    if (!osk_quest_app_sys()) return 0;
    *out = osk_quest_ref_scale(osk_quest_app_sys(), ref);
    return 1;
}
static int con_set_lock(void *u, u32 ref, int locked, s32 level) {
    (void)u;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs || !ref) return 0;
    if (locked) osk_quest_ref_set_lock_level(qs, ref, level > 0 ? level : 1);
    lock_set(ref, locked != 0);
    return 1;
}
static int con_set_fov(void *u, f32 wfov, f32 fp_fov) {
    (void)u;
    if (wfov < 30.f || wfov > 120.f) return 0;
    A.settings.fov_4_3 = wfov * (3.14159265f / 180.f);
    if (fp_fov >= 30.f && fp_fov <= 120.f) A.settings.fov_1st_4_3 = fp_fov * (3.14159265f / 180.f);
    return 1;
}
static int con_set_global(void *u, const char *name, f32 val) {
    (void)u;
    OskQuestSys *qs = osk_quest_app_sys();
    u32 f = 0;
    if (!name) return 0;
    if (!strcasecmp(name, "timescale") && A.env_ok) { A.env.timescale = val; return 1; }
    if (!strcasecmp(name, "gamehour") && A.env_ok) { osk_app_set_time(val); return 1; }
    if (!qs || !osk_quest_tables(qs)->glob || !ui_row("EDHX", osk_rec_edid_hash(name), &f, sizeof f) ||
        !osk_rec_find(osk_quest_tables(qs)->glob, f)) return 0;
    osk_quest_set_global(qs, f, val);
    return 1;
}
static int con_save(void *u, const char *name) { (void)u; (void)name; return osk_save_request_autosave(OSK_AUTOSAVE_REQUEST_SAVE); }

static int con_killall(char *out, u32 cap) {
    OskActorState as[64];
    const u32 n = osk_actors_list(as, 64);
    u32 k = 0;
    for (u32 i = 0; i < n; i++) if (!as[i].dead && con_kill(NULL, as[i].ref_id)) quest_on_kill(as[i].ref_id, 0x14u), k++;
    con_out(out, cap, "%u actors killed", (unsigned)k);
    return 1;
}
static int con_spellbook(char *out, u32 cap) {
    const OskRecLookup *t = osk_rec_shared(OSK_FOURCC('S', 'P', 'E', 'L'));
    u32 n = 0;
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecSpel sp;
        if (osk_rec_lookup_row_at(t, i, &sp, sizeof sp) && sp.type == OSK_SPEL_SPELL && sp.name) n += (u32)(app_magic_learn(t->keys[i]) != 0);
    }
    con_out(out, cap, "%u spells learnt", (unsigned)n);
    return t != NULL;
}
static int con_inventory(u32 ref, char *out, u32 cap) {
    const OskInventory *inv = con_is_player(ref) ? osk_inv_player() : NULL;
    if (!inv) return 0;
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (strlen(out) + 100 > cap) { con_out(out, cap, "\n.. and %u more", (unsigned)(inv->n - i)); break; }
        osk_items_get(inv->s[i].form, &it);
        con_out(out, cap, "%s%d %s (%08X)", i ? "\n" : "", (int)inv->s[i].count, it.name, (unsigned)inv->s[i].form);
    }
    if (!inv->n) con_out(out, cap, "Nothing");
    return 1;
}
static int con_quest_state(const char *id, int stages, char *out, u32 cap) {
    u32 f = 0;
    OskQuestSys *qs = osk_quest_app_sys();
    const OskRecQust *q = con_quest(id, &f);
    if (!q) return 0;
    con_out(out, cap, "%s (%08X) \"%s\": %s, stage %d", osk_quest_edid(qs, f), (unsigned)f, osk_quest_name(qs, f),
            osk_quest_is_completed(qs, f) ? "completed" : osk_quest_is_running(qs, f) ? "running" : "stopped", osk_quest_get_stage(qs, f));
    const u32 *rows = stages ? (const u32 *)osk_rec_list(osk_quest_tables(qs)->qust, q->stages, 4) : NULL;
    for (u32 i = 0; rows && i < q->stages.count; i++)
        con_out(out, cap, "\n  %u: %s", (unsigned)rows[i * 4u], osk_quest_stage_done(qs, f, rows[i * 4u]) ? "done" : "-");
    const u32 *ob = stages ? NULL : (const u32 *)osk_rec_list(osk_quest_tables(qs)->qust, q->objectives, 8);
    for (u32 i = 0; ob && i < q->objectives.count; i++) {
        char text[128] = "";
        osk_quest_objective_text(qs, f, ob[i * 8u], text, sizeof text);
        const int st = osk_quest_objective_state(qs, f, ob[i * 8u]);
        if (st > 0) con_out(out, cap, "\n  objective %u (state %d): %s", (unsigned)ob[i * 8u], st, text);
    }
    return 1;
}
static int con_to_quest_target(const char *id) {
    OskQuestTarget t[8];
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 n = qs ? osk_quest_active_targets(qs, t, 8) : 0;
    u32 f = 0;
    if (id && !con_quest(id, &f)) return 0;
    for (u32 i = 0; i < n; i++)
        if (!f || t[i].quest == f) return con_go(t[i].pos, A.player.heading, t[i].world, t[i].cell);
    return 0;
}
static int con_exterior(const char *xs, const char *ys) {
    char *ex, *ey;
    const long x = strtol(xs, &ex, 10), y = strtol(ys, &ey, 10);
    if (*ex || *ey || x < -128 || x > 128 || y < -128 || y > 128 || DR.interior) return 0; /* (from inside: no ground to stand on yet) */
    const f32 p[3] = {((f32)x + 0.5f) * OSK_CELL_SIZE, ((f32)y + 0.5f) * OSK_CELL_SIZE, -2e9f};
    osk_app_teleport(p, A.player.heading);
    return 1;
}
static int con_command(void *u, const char *cmd, u32 ref, int argc, const char *const argv[], char *out, u32 cap) {
    (void)u;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 form = argc ? (u32)strtoul(argv[0], NULL, 16) : 0;
    u32 q = 0;
    if (!strcmp(cmd, "killall")) return con_killall(out, cap);
    if (!strcmp(cmd, "resetai")) {
        if (!qs || con_is_player(ref)) return 0;
        osk_actors_set_directive(ref, NULL);
        osk_quest_ai_evaluate(qs, ref);
        return 1;
    }
    if (!strcmp(cmd, "sexchange")) {
        const OskCgLook *now = osk_app_player_look();
        if (!con_is_player(ref) || !now) return 0;
        OskCgLook look = *now;
        look.female = !look.female;
        osk_app_set_player_look(&look);
        if (qs) osk_quest_set_player_race(qs, look.race, look.female);
        return 1;
    }
    if (!strcmp(cmd, "placeatme")) { /* actors (NPC_), side by side 200 units in front of where the player looks */
        const long n = argc > 1 ? strtol(argv[1], NULL, 10) : 1;
        if (!qs || !con_is_player(ref) || !form || n < 1 || n > 16) return 0;
        const f32 fx = sinf(A.camera.yaw), fy = cosf(A.camera.yaw);
        for (long i = 0; i < n; i++) {
            const f32 side = ((f32)i - (f32)(n - 1) * 0.5f) * 120.f;
            const f32 p[3] = {A.player.pos[0] + fx * 200.f + fy * side, A.player.pos[1] + fy * 200.f - fx * side, A.player.pos[2] + 20.f};
            const u32 made = osk_quest_spawn(qs, form, p, A.camera.yaw + 3.14159265f, 0);
            if (!made) return 0;
            con_out(out, cap, "%s%08X", i ? " " : "", (unsigned)made);
        }
        return 1;
    }
    if (!strcmp(cmd, "removespell")) return con_is_player(ref) && app_magic_unlearn(form);
    if (!strcmp(cmd, "removeperk")) return con_is_player(ref) && con_remove_perk(form);
    if (!strcmp(cmd, "addshout")) {
        if (!qs || !con_is_player(ref) || !ui_row("SHOU", form, &(OskRecShou){0}, sizeof(OskRecShou))) return 0;
        osk_quest_add_spell(qs, 0x14u, form, 1);
        return 1;
    }
    if (!strcmp(cmd, "psb")) return con_spellbook(out, cap);
    if (!strcmp(cmd, "inv")) return con_inventory(ref, out, cap);
    if (!strcmp(cmd, "startquest")) return con_quest(argv[0], &q) ? osk_quest_start(qs, q) : 0;
    if (!strcmp(cmd, "stopquest")) { if (!con_quest(argv[0], &q)) return 0; osk_quest_stop(qs, q); return 1; }
    if (!strcmp(cmd, "sqv")) return con_quest_state(argv[0], 0, out, cap);
    if (!strcmp(cmd, "sqs")) return con_quest_state(argv[0], 1, out, cap);
    if (!strcmp(cmd, "movetoqt")) return con_to_quest_target(argc ? argv[0] : NULL);
    if (!strcmp(cmd, "coe")) return con_exterior(argv[0], argv[1]);
    if (!strcmp(cmd, "fw") || !strcmp(cmd, "sw")) return A.env_ok && osk_env_force_weather(&A.env, form, cmd[0] == 'f') == OSK_OK;
    if (!strcmp(cmd, "rw")) { osk_app_force_weather(0); return A.env_ok; }
    if (!strcmp(cmd, "sgtm") || !strcmp(cmd, "sucsm")) {
        const f32 v = strtof(argv[0], NULL);
        if (!(v > 0.f) || v > 100.f) return 0;
        if (cmd[1] == 'g') s_time_mult = v;
        else {
            static f32 normal;
            if (normal <= 0.f) normal = A.settings.free_speed;
            A.settings.free_speed = normal * v;
        }
        return 1;
    }
    return -1;
}
void osk_app_install_console_callbacks(void) {
    osk_console_init();
    OskConsoleCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.set_scale = con_set_scale;
    cb.set_enabled = con_set_enabled;
    cb.load_game = con_load;
    cb.quit_game = con_quit;
    cb.coc = con_coc;
    cb.toggle_flag = con_toggle_flag;
    cb.add_item = con_add_item;
    cb.add_spell = con_add_spell;
    cb.add_perk = con_add_perk;
    cb.set_level = con_set_level;
    cb.adv_skill = con_adv_skill;
    cb.actor_value = con_actor_value;
    cb.set_stage = con_set_stage;
    cb.get_stage = con_get_stage;
    cb.sqt = con_sqt;
    cb.complete_quest = con_complete_quest;
    cb.show_race_menu = con_race_menu;
    cb.move_to = con_move_to;
    cb.kill = con_kill;
    cb.resurrect = con_resurrect;
    cb.get_scale = con_get_scale;
    cb.set_lock = con_set_lock;
    cb.set_fov = con_set_fov;
    cb.set_global = con_set_global;
    cb.save_game = con_save;
    cb.command = con_command;
    osk_console_set_callbacks(&cb);
}
