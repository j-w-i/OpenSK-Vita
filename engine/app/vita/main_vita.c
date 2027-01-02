/* OpenSK Vita entry point (owner: lead; menu/save glue: U1). Riverwood vertical slice:
 * platform -> gfx (SceGxm) -> app (world streaming, player, camera) -> draw list -> gfx submit.
 * Controls (G1 combat mapping; app.c combat_init sets sprint/view, the rest are OskGameSettings defaults):
 *   left stick       move                       right stick   look
 *   R                attack: tap = light swing (alternating right/left), hold 0.35 s = power attack (stamina);
 *                    with a spell in the right hand: cast it (M1: hold = charge / concentrate, release = fire)
 *   L                block (weapon drawn; blocks hits from the front +-60 degrees); left-hand spell: cast it
 *   SQUARE           tap: draw / sheathe weapon or raise / lower spell hands (attacking while sheathed draws it);
 *                    hold >= 0.25 s: shout (M1, Unrelenting Force: release early = Fus, ~0.7 s = Fus Ro, a full
 *                    hold fires Fus Ro Dah by itself; cooldown per SHOU recovery 15/20/45 s)
 *   TRIANGLE         jump                       CIRCLE (hold) sprint (drains stamina); leaves dialogue
 *   CROSS            activate: open door / talk (dialogue: confirm; D-pad up/down picks a topic)
 *   D-pad down       sneak                      D-pad left    1st / 3rd person
 *   D-pad up         Favorites                  D-pad left held + right stick up/down: 3rd-person zoom in/out
 *   START            pause menu (D-pad + CROSS/CIRCLE); SELECT+START debug text, L+START quick save,
 *                    R+START quick load (U1)
 *   SELECT (tap)     tween menu: D-pad Skills / Magic / Items / Map, CROSS opens; SELECT+L free camera
 *   SELECT (hold)    inventory (I1; also in the pause menu). CROSS on a container / corpse opens the transfer screen
 *   SELECT + SQUARE  magic menu (M1; press SQUARE within 0.35 s of SELECT): D-pad up/down pick, L / R put the spell
 *                    in that hand, CROSS = right hand / pick the shout / "Sword and shield" restores melee; CIRCLE,
 *                    START or SELECT closes it (the world keeps running)
 * Game HUD (engine/hud, drawn with osk_gfx_rect + osk_gfx_debug_text when no menu is open): compass with enemy
 * markers, health/magicka/stamina bars that fade when full, enemy health bar, crosshair (1st person), activation
 * prompt, active quest objective.
 * Boot: title screen (Continue / New Game / Load / Settings) over the paused Riverwood spawn, skipped (straight
 * into the game) when ux0:data/opensk/route.txt, autostart.txt, dialogue_demo.txt, autocombat.txt, autoloot.txt or
 * automagic.txt exists (benchmarks, Vita3K checks, demos, G1 combat / I1 loot / M1 magic captures; automagic.txt also
 * needs autocombat.txt for the spawn).
 * Paks are read from ux0:data/opensk/ (world_tamriel.osk, meshes.osk, textures.osk); saves go to
 * ux0:data/opensk/saves/ (engine/save: worker thread, temp + rename, CRC per chunk).
 * Benchmark: if ux0:data/opensk/route.txt exists its routes auto-run first (route.h, PERFORMANCE_BASELINE.md).
 * Capture mode (W2): if ux0:data/opensk/capture.txt exists ("x y z yaw_deg pitch_deg hour [weather_hex]", the same
 * eye position/angles as osk-view --x --y --z --yaw --pitch), the title is skipped, the free camera is pinned there,
 * time of day held, weather forced, HUD / prompts / dialogue text and input off; the log says "capture: settled" once
 * streaming is idle (window captures, compare with osk-view via img-diff). T-PARTICLES: optional trailing tokens
 * cell=CELL (interior, x y z cell-local) or world=WRLD (another exterior worldspace) travel there first, as the GPU
 * matrix poses do; "settled" then also waits for the arrival. */
#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include "app/app.h"
#include "asset/pak.h"
#include "asset/resource.h"
#include "app/app_script.h"
#include "app/data_check.h"
#include "app/app_saves.h"
#include "app/route.h"
#include "app/quality.h"
#include "app/quality_gfx.h"
#include "app/vita/boot_film.h"
#include "app/vita/gpu_matrix.h"
#include "app/vita/usblink.h"
#include "audio/audio.h"
#include "osk_build_id.h"
#include "core/jobs.h"
#include "core/log.h"
#include "core/mem.h"
#include <malloc.h>
#include "core/profile.h"
#include "dialogue/dialogue.h"
#include "chargen/chargen.h"
#include "app/app_skills.h"
#include "game/settings.h"
#include "game/skills.h"
#include "game/stats.h"
#include "gfx/gfx.h"
#include "gfx/gfx_bench.h"
#include "hud/fps.h"
#include "hud/hud.h"
#include <osk/hud.h>
#include "platform/file.h"
#include "platform/file_list.h"
#include "platform/input.h"
#include "platform/platform.h"
#include "platform/thread.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "save/save.h"
#include "ui/racemenu.h"
#include "ui/menu_art.h"
#include "ui/menu_input.h"
#include "ui/ui_swf_int.h"
#include "swipe_route.h"
#include "ui/ui.h"
#include "ui/ui_data.h"
#include "ui/ui_loading.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"
#include "ui/ui_console.h"
#include "world/world.h"
#include "world/world_sunmap.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* newlib heap for engine CPU-side allocations (pools, metadata, collision, audio, env). GPU memory is
 * separate (gfx pools). Extended memory mode (ATTRIBUTE2=12) leaves room; see HARDWARE_CONSTRAINTS.md. */
int _newlib_heap_size_user = 200 * 1024 * 1024;

#define SAVE_DIR "ux0:data/opensk/saves/"
#define SAVE_DIR_TEST "ux0:data/opensk/saves_test/" /* unattended runs: their autosaves took the place of the player's */
#define IMG_CAP (4u << 20) /* largest save image (Riverwood after the opening: ~0.25 MB) */

static void gfx_log(const char *msg) { OSK_LOGI("%s", msg); }

static int s_hud_img[4];
/* A quad of an OskHudList; `img`: the GPU's images of its file, the first of them number `first` (a letter brings its own). */
static void hud_quad(const OskHudQuad *q, const int *img, u32 first, u32 n) {
    const int id = q->image & OSK_HUD_LETTERS ? (int)(q->image & ~OSK_HUD_LETTERS) : q->image >= first && q->image - first < n ? img[q->image - first] : 0;
    if (id > 0) osk_gfx_ui_quad(id, q->x, q->y, q->w, q->h, q->u0, q->v0, q->u1, q->v1, q->rgba);
}
static OskHudList s_text_list; /* T-HUD scratch for menu / dialogue text in the original font */

static void flush_text_list(void) {
    for (u32 i = 0; i < s_text_list.quad_count; i++) hud_quad(&s_text_list.quads[i], s_hud_img, 0, 4);
    s_text_list.quad_count = 0;
}

/* One line of menu text: the original $EverywhereMediumFont when hud.osk is loaded (debug font otherwise). The UI
 * lays out on a 12x16 debug-glyph grid; the Skyrim font is narrower, so lines start at the same x. */
static void sky_text(int x, int y, u32 rgba, const char *s) {
    s_text_list.quad_count = 0;
    if (osk_hud_text(&s_text_list, "$EverywhereMediumFont", 16.5f, (f32)x - 1.5f, (f32)y - 3.f, 950.f - (f32)x, 0, rgba, s) == 0)
        flush_text_list();
    else
        osk_gfx_debug_text(x, y, rgba, "%s", s);
}

static void draw_ui_text(void *user, int x, int y, u32 rgba, const char *s) {
    (void)user;
    sky_text(x, y, rgba, s);
}

/* Settings > Performance > FPS Counter: small, in the corner nothing else uses, with an outline for snow and sky. */
static void draw_fps(void) {
    static const s8 at[5][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {0, 0}};
    static OskFps f;
    if (!osk_ui_settings()->fps_counter) {
        f.since = 0;
        return;
    }
    const int fps = osk_fps_frame(&f, osk_time_us());
    if (fps < 0) return;
    char t[16];
    const int n = snprintf(t, sizeof t, "%d FPS", fps);
    s_text_list.quad_count = 0;
    for (u32 i = 0; i < 5; i++)
        if (osk_hud_text(&s_text_list, "$EverywhereMediumFont", 16.5f, 830.f + (f32)at[i][0], 6.f + (f32)at[i][1], 120.f, 1, i < 4 ? 0xB0000000u : osk_fps_colour(fps), t)) {
            osk_gfx_debug_text(950 - 12 * n, 8, osk_fps_colour(fps), "%s", t);
            return;
        }
    flush_text_list();
}

/* ------------------------------------------------------------------ race menu (T-CHARGEN)
 * engine/ui/racemenu over the live world, camera pinned on the player's face (osk_app_race_menu_camera). Opened by
 * New Game, Settings > Character, or any osk_app_request_race_menu (T-QUEST's Game.ShowRaceMenu hook). Art:
 * ux0:data/opensk/racemenu.osk (`osk-hud bake-racemenu`; its two images go to CDRAM once at boot); data: chargen.osk +
 * chargen_tex.osk in the pak folder. Name entry: the menu's on-screen keyboard (D-pad + CROSS, TRIANGLE delete,
 * START done). Opt-in emulator / hardware tour: ux0:data/opensk/autoracemenu.txt (skips the title, scripted presses,
 * screenshots rm_shot_*.bmp, timing log lines "racemenu: ..."). */
static int s_rm_img[2];
static OskRaceMenu *s_rm;
static OskHudList s_rm_list;
static struct {
    int open, art, tour, tour_done;
    f32 t, dt_sum, dt_max;
    u32 frames, step, shots, drain_buttons;
    f32 next;
    u32 wait;    /* frames the look's files have been awaited */
    int changed; /* the look on screen is behind the menu's */
} RM;

/* 1 = the files of the look are in memory (or a second has gone by): building it does not hold the frame up. */
static int rm_look_ready(const OskCgLook *look) {
    if (!osk_cg_prefetch(look) && ++RM.wait < 60u) return 0;
    RM.wait = 0;
    return 1;
}

static void rm_art_load(const char *root) { /* the pak folder (data_root.txt) first, as hud.osk / menus.osk */
    OskFile f;
    char path[300];
    snprintf(path, sizeof path, "%sracemenu.osk", root ? root : "ux0:data/opensk/");
    if (osk_file_open(&f, path) != OSK_OK && osk_file_open(&f, "ux0:data/opensk/racemenu.osk") != OSK_OK) {
        OSK_LOGI("racemenu: no racemenu.osk (menu without art)");
        return;
    }
    u32 n = (u32)osk_file_size(&f);
    u8 *buf = n ? (u8 *)malloc(n) : NULL; /* kept for the process lifetime (sprite / glyph tables) */
    int ok = buf && osk_file_read_at(&f, 0, buf, n) == (s64)n;
    osk_file_close(&f);
    s_rm = s_rm ? s_rm : osk_racemenu_create();
    if (!ok || !s_rm || osk_racemenu_set_art(s_rm, buf, n, 4) != 0) {
        OSK_LOGW("racemenu: racemenu.osk invalid (%u bytes)", (unsigned)n);
        free(buf);
        return;
    }
    const OskHudFile *h = (const OskHudFile *)buf;
    const OskHudImage *im = (const OskHudImage *)(buf + h->images_off);
    for (u32 i = 0; i < h->image_count && i < 2; i++) {
        s_rm_img[i] = osk_gfx_ui_image(buf + im[i].data_off, im[i].width, im[i].height, im[i].format == OSK_HUD_IMG_A8,
                                       im[i].filter);
        if (s_rm_img[i] <= 0) OSK_LOGW("racemenu: image %u upload failed", (unsigned)i);
    }
    RM.art = 1;
    OSK_LOGI("racemenu: art %u bytes, %u sprites, %u fonts, images %ux%u + %ux%u", (unsigned)n, (unsigned)h->sprite_count,
             (unsigned)h->font_count, im[0].width, im[0].height, h->image_count > 1 ? im[1].width : 0,
             h->image_count > 1 ? im[1].height : 0);
}

/* Scripted tour (autoracemenu.txt): {seconds after the previous step, buttons, screenshot}. */
typedef struct RmStep { f32 wait; u32 press; u8 shot; const char *label; } RmStep;
static const RmStep k_rm_tour[] = {
    {4.f, 0, 1, "race list (Nord)"},
    {1.5f, OSK_RM_BTN_UP, 0, "race up"},     {1.5f, OSK_RM_BTN_UP, 0, "race up"},
    {1.5f, OSK_RM_BTN_UP, 1, "race up"},     {1.5f, OSK_RM_BTN_UP, 0, "race up"},
    {1.5f, OSK_RM_BTN_UP, 0, "race up"},     {1.5f, OSK_RM_BTN_UP, 1, "race Argonian"},
    {1.5f, OSK_RM_BTN_DOWN, 0, ""},          {1.5f, OSK_RM_BTN_DOWN, 0, ""},
    {1.5f, OSK_RM_BTN_DOWN, 0, ""},          {1.5f, OSK_RM_BTN_DOWN, 0, ""},
    {1.5f, OSK_RM_BTN_DOWN, 0, ""},          {1.5f, OSK_RM_BTN_DOWN, 1, "race Khajiit"},
    {1.5f, OSK_RM_BTN_DOWN, 0, "race Nord"},
    {1.5f, OSK_RM_BTN_RT, 1, "body"},
    {1.f, OSK_RM_BTN_RIGHT, 1, "female"},    {1.5f, OSK_RM_BTN_LEFT, 0, "male"},
    {1.f, OSK_RM_BTN_DOWN, 0, ""},           {1.f, OSK_RM_BTN_RIGHT, 0, "preset 2"},
    {1.f, OSK_RM_BTN_DOWN, 0, ""},           {0.5f, OSK_RM_BTN_RIGHT, 0, ""}, {0.5f, OSK_RM_BTN_RIGHT, 1, "skin tone"},
    {1.f, OSK_RM_BTN_DOWN, 0, ""},           {0.5f, OSK_RM_BTN_LEFT, 0, ""}, {0.5f, OSK_RM_BTN_LEFT, 0, "weight"},
    {1.f, OSK_RM_BTN_RT, 0, "head"},         {1.f, OSK_RM_BTN_RIGHT, 0, ""}, {1.f, OSK_RM_BTN_RIGHT, 1, "hair"},
    {1.f, OSK_RM_BTN_RT, 0, "face"},         {0.5f, OSK_RM_BTN_RIGHT, 0, ""}, {0.5f, OSK_RM_BTN_RIGHT, 0, "nose type"},
    {0.5f, OSK_RM_BTN_DOWN, 0, ""},          {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},         {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 1, "nose height"},
    {0.5f, OSK_RM_BTN_DOWN, 0, ""},          {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},         {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 1, "nose length"},
    {1.f, OSK_RM_BTN_RT, 1, "eyes"},         {1.f, OSK_RM_BTN_START, 1, "confirm"},
    {1.f, OSK_RM_BTN_CROSS, 1, "name entry"},
    {0.5f, OSK_RM_BTN_DOWN, 0, ""},          {0.3f, OSK_RM_BTN_RIGHT, 0, ""}, {0.3f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.3f, OSK_RM_BTN_RIGHT, 0, ""},         {0.3f, OSK_RM_BTN_RIGHT, 0, ""}, {0.3f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.3f, OSK_RM_BTN_RIGHT, 0, ""},         {0.3f, OSK_RM_BTN_CROSS, 0, "T"},
    {0.3f, OSK_RM_BTN_UP, 0, ""},            {0.3f, OSK_RM_BTN_LEFT, 0, ""}, {0.3f, OSK_RM_BTN_LEFT, 0, ""},
    {0.3f, OSK_RM_BTN_CROSS, 1, "TE"},       {1.f, OSK_RM_BTN_START, 1, "done"},
};

/* autoracemenu.txt "khajiit" (issue 4): a Khajiit, the skin tone up, the hair to its last entry (bald), then played */
static const RmStep k_rm_tour_beast[] = {
    {4.f, 0, 1, "race list (Nord)"},       {1.5f, OSK_RM_BTN_UP, 1, "race Khajiit"},
    {1.5f, OSK_RM_BTN_RT, 0, "body"},      {1.f, OSK_RM_BTN_DOWN, 0, ""},    {1.f, OSK_RM_BTN_DOWN, 1, "skin tone row"},
    {2.f, OSK_RM_BTN_RIGHT, 0, ""},        {0.5f, OSK_RM_BTN_RIGHT, 0, ""}, {0.5f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.5f, OSK_RM_BTN_RIGHT, 1, "skin tone 4"},
    {3.f, OSK_RM_BTN_RT, 0, "head"},       {1.f, OSK_RM_BTN_RIGHT, 1, "hair 1"},
    {2.f, OSK_RM_BTN_RIGHT, 0, ""},        {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},       {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},       {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},       {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 0, ""},
    {0.4f, OSK_RM_BTN_RIGHT, 0, ""},       {0.4f, OSK_RM_BTN_RIGHT, 0, ""}, {0.4f, OSK_RM_BTN_RIGHT, 1, "hair last"},
    {4.f, OSK_RM_BTN_START, 1, "confirm"}, {1.f, OSK_RM_BTN_CROSS, 1, "name entry"},
    {0.5f, OSK_RM_BTN_CROSS, 0, "A"},      {1.f, OSK_RM_BTN_START, 1, "done"},
};
static const RmStep *s_rm_tour = k_rm_tour;
static u32 s_rm_tour_n = OSK_ARRAY_COUNT(k_rm_tour);

static u32 rm_buttons(u32 b) {
    u32 o = 0;
    if (b & OSK_BTN_UP) o |= OSK_RM_BTN_UP;
    if (b & OSK_BTN_DOWN) o |= OSK_RM_BTN_DOWN;
    if (b & OSK_BTN_LEFT) o |= OSK_RM_BTN_LEFT;
    if (b & OSK_BTN_RIGHT) o |= OSK_RM_BTN_RIGHT;
    if (b & OSK_BTN_CROSS) o |= OSK_RM_BTN_CROSS;
    if (b & OSK_BTN_CIRCLE) o |= OSK_RM_BTN_CIRCLE;
    if (b & OSK_BTN_SQUARE) o |= OSK_RM_BTN_SQUARE;
    if (b & OSK_BTN_TRIANGLE) o |= OSK_RM_BTN_TRIANGLE;
    if (b & OSK_BTN_L) o |= OSK_RM_BTN_LT;
    if (b & OSK_BTN_R) o |= OSK_RM_BTN_RT;
    if (b & OSK_BTN_START) o |= OSK_RM_BTN_START;
    return o;
}

static u32 s_ffwd; /* ffwd.txt N, with bot.txt: N steps of 1/30 s of game for every picture (a main-quest run in a fraction of its time) */
static int s_mq_run; /* bot.txt "mq": the run ends with the main quest (or intro_s), not with MQ101/MQ102 */
static int s_intro_test; /* ux0:data/opensk/intro.txt: boot into New Game, race menu accepted after 5 s */

/* Per-frame intro profiler (allocated ONLY when intro.txt is present; 0 bytes / 0 overhead in normal play).
 * Exports ux0:data/opensk/bench_intro_frames.csv at AUTO.intro_done for exact per-section hardware analysis. */
#define INTRO_PROF_MAX 48000u /* 13.3 min @ 60 fps (~8.4 MB) */
typedef struct IntroFrameRow {
    u32 frame, t_ms, raw_us, prof_us, cpu_us;
    u32 cell;
    s16 mq101, mq101da, mq102;
    u8 in_play, transition, d_flips, gpu_busy;
    s32 flip_late_us;
    s32 px, py, pz;
    u32 sim_us, gfx_us;
    u16 z10_game, z10_world, z10_grass, z10_actors, z10_combat, z10_items;
    u16 z10_particles, z10_audio, z10_quest, z10_physics, z10_magic, z10_env;
    u16 z10_rt_wait, z10_rt_idle, z10_stream, z10_res;
    u32 rt_busy_us, rt_wait_us;
    u32 submit_us, prep_us, sort_us, draw_us;
    u32 shadow_us, wait_begin_us, wait_end_us, stall_us, max_chunk_us;
    u16 draws, shadow_draws, skin_draws, inst_draws, pl_draws, plv_draws, ptc_draws, ptc_drawn;
    u32 tris, shadow_tris;
    u16 gov_culled, gov_cull_x10, gov_budget_x10, d_progs, d_sync_reads;
    u32 d_sync_us;
} IntroFrameRow;
static IntroFrameRow *s_ip_rows;
static u32 s_ip_count;
static u64 s_ip_t0_us;
static u32 s_ip_prev_flips, s_ip_prev_progs, s_ip_prev_io_reads;
static u64 s_ip_prev_io_us;

static u16 ip_ms_to_10us(f32 ms) {
    if (ms <= 0.f) return 0;
    u32 v = (u32)(ms * 100.f + 0.5f);
    return v > 65535u ? 65535u : (u16)v;
}

static void ip_init(void) {
    s_ip_rows = (IntroFrameRow *)malloc((size_t)INTRO_PROF_MAX * sizeof(IntroFrameRow));
    s_ip_count = 0;
    s_ip_t0_us = osk_time_us();
    const OskGfxExtraStats *ex = osk_gfx_extra_stats();
    const OskFileSyncStats *fs = osk_file_game_thread_stats();
    s_ip_prev_flips = ex ? ex->flips_missed : 0u;
    s_ip_prev_progs = ex ? ex->programs_created : 0u;
    s_ip_prev_io_reads = fs ? (fs->reads + fs->opens) : 0u;
    s_ip_prev_io_us = fs ? fs->us : 0u;
    OSK_LOGI("intro_prof: %s (%u rows, %u KB)", s_ip_rows ? "allocated" : "OOM",
             (unsigned)INTRO_PROF_MAX, (unsigned)((INTRO_PROF_MAX * sizeof(IntroFrameRow)) >> 10));
}

static void ip_record(u32 frame, u32 raw_us, const OskAppFrame *F, int in_play, int mq101, int mq101da, int mq102) {
    if (!s_ip_rows || s_ip_count >= INTRO_PROF_MAX) return;
    IntroFrameRow *r = &s_ip_rows[s_ip_count++];
    const OskRenderStats *rs = osk_gfx_stats();
    const OskGfxExtraStats *ex = osk_gfx_extra_stats();
    const OskFileSyncStats *fs = osk_file_game_thread_stats();
    u32 rt_busy = 0, rt_wait = 0;
    osk_gfx_rt_times(&rt_busy, &rt_wait);
    r->frame = frame;
    r->t_ms = (u32)((osk_time_us() - s_ip_t0_us) / 1000u);
    r->raw_us = raw_us;
    f32 pms = osk_prof_last_frame_ms();
    f32 cms = osk_prof_last_cpu_ms();
    r->prof_us = pms > 0.f ? (u32)(pms * 1000.f + 0.5f) : 0u;
    r->cpu_us = cms > 0.f ? (u32)(cms * 1000.f + 0.5f) : 0u;
    r->cell = (F && F->interior) ? F->location_form : 0u;
    r->mq101 = (s16)mq101;
    r->mq101da = (s16)mq101da;
    r->mq102 = (s16)mq102;
    r->in_play = (u8)(in_play != 0);
    r->transition = (u8)(F ? F->transition : 0u);
    u32 fl = ex ? ex->flips_missed : s_ip_prev_flips;
    u32 dfl = fl - s_ip_prev_flips;
    s_ip_prev_flips = fl;
    r->d_flips = dfl > 255u ? 255u : (u8)dfl;
    r->gpu_busy = (u8)(ex && ex->gpu_busy_at_submit ? 1u : 0u);
    r->flip_late_us = ex ? ex->flip_late_us : -1;
    r->px = F ? (s32)F->player_pos[0] : 0;
    r->py = F ? (s32)F->player_pos[1] : 0;
    r->pz = F ? (s32)F->player_pos[2] : 0;
    r->sim_us = (u32)(osk_prof_zone_last_ms("frame_sim") * 1000.f + 0.5f);
    r->gfx_us = (u32)(osk_prof_zone_last_ms("gfx") * 1000.f + 0.5f);
    r->z10_game = ip_ms_to_10us(osk_prof_zone_last_ms("game"));
    r->z10_world = ip_ms_to_10us(osk_prof_zone_last_ms("world"));
    r->z10_grass = ip_ms_to_10us(osk_prof_zone_last_ms("grass"));
    r->z10_actors = ip_ms_to_10us(osk_prof_zone_last_ms("actors"));
    r->z10_combat = ip_ms_to_10us(osk_prof_zone_last_ms("combat"));
    r->z10_items = ip_ms_to_10us(osk_prof_zone_last_ms("items"));
    r->z10_particles = ip_ms_to_10us(osk_prof_zone_last_ms("particles"));
    r->z10_audio = ip_ms_to_10us(osk_prof_zone_last_ms("audio"));
    r->z10_quest = ip_ms_to_10us(osk_prof_zone_last_ms("quest"));
    r->z10_physics = ip_ms_to_10us(osk_prof_zone_last_ms("physics"));
    r->z10_magic = ip_ms_to_10us(osk_prof_zone_last_ms("magic"));
    r->z10_env = ip_ms_to_10us(osk_prof_zone_last_ms("env"));
    r->z10_rt_wait = ip_ms_to_10us(osk_prof_zone_last_ms("rt_wait"));
    r->z10_rt_idle = ip_ms_to_10us(osk_prof_zone_last_ms("rt_idle"));
    r->z10_stream = ip_ms_to_10us(osk_prof_zone_last_ms("stream"));
    r->z10_res = ip_ms_to_10us(osk_prof_zone_last_ms("residency"));
    r->rt_busy_us = rt_busy;
    r->rt_wait_us = rt_wait;
    r->submit_us = rs && rs->cpu_submit_ms > 0.f ? (u32)(rs->cpu_submit_ms * 1000.f + 0.5f) : 0u;
    r->prep_us = ex ? ex->prep_us : 0u;
    r->sort_us = ex ? ex->sort_us : 0u;
    r->draw_us = ex ? ex->draw_us : 0u;
    r->shadow_us = ex ? ex->shadow_us : 0u;
    r->wait_begin_us = ex ? ex->wait_begin_us : 0u;
    r->wait_end_us = ex ? ex->wait_end_us : 0u;
    r->stall_us = ex ? ex->stall_us : 0u;
    r->max_chunk_us = ex ? ex->max_chunk_us : 0u;
    r->draws = rs ? (rs->draw_calls > 65535u ? 65535u : (u16)rs->draw_calls) : 0u;
    r->shadow_draws = ex ? (ex->shadow_draws > 65535u ? 65535u : (u16)ex->shadow_draws) : 0u;
    r->skin_draws = ex ? (ex->skinned_draws > 65535u ? 65535u : (u16)ex->skinned_draws) : 0u;
    r->inst_draws = ex ? (ex->inst_draws > 65535u ? 65535u : (u16)ex->inst_draws) : 0u;
    r->pl_draws = ex ? (ex->pl_draws > 65535u ? 65535u : (u16)ex->pl_draws) : 0u;
    r->plv_draws = ex ? (ex->plv_draws > 65535u ? 65535u : (u16)ex->plv_draws) : 0u;
    r->ptc_draws = ex ? (ex->particle_draws > 65535u ? 65535u : (u16)ex->particle_draws) : 0u;
    r->ptc_drawn = ex ? (ex->particles_drawn > 65535u ? 65535u : (u16)ex->particles_drawn) : 0u;
    r->tris = rs ? rs->triangles : 0u;
    r->shadow_tris = ex ? ex->shadow_tris : 0u;
    r->gov_culled = ex ? (ex->gov.culled_draws > 65535u ? 65535u : (u16)ex->gov.culled_draws) : 0u;
    r->gov_cull_x10 = ex ? (u16)(ex->gov.cull_px * 10.f + 0.5f) : 0u;
    r->gov_budget_x10 = ex ? (u16)(ex->gov_budget_ms * 10.f + 0.5f) : 0u;
    u32 pr = ex ? ex->programs_created : s_ip_prev_progs;
    u32 dpr = pr - s_ip_prev_progs;
    s_ip_prev_progs = pr;
    r->d_progs = dpr > 65535u ? 65535u : (u16)dpr;
    u32 ior = fs ? (fs->reads + fs->opens) : s_ip_prev_io_reads;
    u64 iou = fs ? fs->us : s_ip_prev_io_us;
    u32 dior = ior - s_ip_prev_io_reads;
    u64 diou = iou - s_ip_prev_io_us;
    s_ip_prev_io_reads = ior;
    s_ip_prev_io_us = iou;
    r->d_sync_reads = dior > 65535u ? 65535u : (u16)dior;
    r->d_sync_us = diou > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)diou;
}

static void ip_export_csv(void) {
    if (!s_ip_rows || !s_ip_count) return;
    FILE *fp = fopen("ux0:data/opensk/bench_intro_frames.csv", "wb");
    if (!fp) { OSK_LOGW("intro_prof: failed to open bench_intro_frames.csv"); return; }
    static char io_buf[65536];
    setvbuf(fp, io_buf, _IOFBF, sizeof io_buf);
    fprintf(fp,
            "frame,t_ms,raw_us,prof_us,cpu_us,mq101,mq101da,mq102,cell,px,py,pz,in_play,trans,d_flips,flip_late_us,gpu_busy,"
            "sim_us,gfx_us,z_game,z_world,z_grass,z_actors,z_combat,z_items,z_particles,z_audio,z_quest,z_physics,z_magic,z_env,"
            "z_rt_wait,z_rt_idle,z_stream,z_res,rt_busy_us,rt_wait_us,submit_us,prep_us,sort_us,draw_us,"
            "shadow_us,shadow_draws,shadow_tris,wait_begin_us,wait_end_us,stall_us,max_chunk_us,"
            "draws,tris,skin_draws,inst_draws,pl_draws,plv_draws,ptc_draws,ptc_drawn,"
            "gov_culled,gov_cull_x10,gov_budget_x10,d_progs,d_sync_reads,d_sync_us\n");
    for (u32 i = 0; i < s_ip_count; i++) {
        const IntroFrameRow *r = &s_ip_rows[i];
        fprintf(fp,
                "%u,%u,%u,%u,%u,%d,%d,%d,%x,%d,%d,%d,%u,%u,%u,%d,%u,"
                "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
                "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
                "%u,%u,%u,%u,%u,%u,%u,"
                "%u,%u,%u,%u,%u,%u,%u,%u,"
                "%u,%u,%u,%u,%u,%u\n",
                (unsigned)r->frame, (unsigned)r->t_ms, (unsigned)r->raw_us, (unsigned)r->prof_us, (unsigned)r->cpu_us,
                (int)r->mq101, (int)r->mq101da, (int)r->mq102, (unsigned)r->cell, (int)r->px, (int)r->py, (int)r->pz,
                (unsigned)r->in_play, (unsigned)r->transition, (unsigned)r->d_flips, (int)r->flip_late_us, (unsigned)r->gpu_busy,
                (unsigned)r->sim_us, (unsigned)r->gfx_us,
                (unsigned)r->z10_game * 10u, (unsigned)r->z10_world * 10u, (unsigned)r->z10_grass * 10u,
                (unsigned)r->z10_actors * 10u, (unsigned)r->z10_combat * 10u, (unsigned)r->z10_items * 10u,
                (unsigned)r->z10_particles * 10u, (unsigned)r->z10_audio * 10u, (unsigned)r->z10_quest * 10u,
                (unsigned)r->z10_physics * 10u, (unsigned)r->z10_magic * 10u, (unsigned)r->z10_env * 10u,
                (unsigned)r->z10_rt_wait * 10u, (unsigned)r->z10_rt_idle * 10u, (unsigned)r->z10_stream * 10u,
                (unsigned)r->z10_res * 10u,
                (unsigned)r->rt_busy_us, (unsigned)r->rt_wait_us,
                (unsigned)r->submit_us, (unsigned)r->prep_us, (unsigned)r->sort_us, (unsigned)r->draw_us,
                (unsigned)r->shadow_us, (unsigned)r->shadow_draws, (unsigned)r->shadow_tris,
                (unsigned)r->wait_begin_us, (unsigned)r->wait_end_us, (unsigned)r->stall_us, (unsigned)r->max_chunk_us,
                (unsigned)r->draws, (unsigned)r->tris, (unsigned)r->skin_draws, (unsigned)r->inst_draws,
                (unsigned)r->pl_draws, (unsigned)r->plv_draws, (unsigned)r->ptc_draws, (unsigned)r->ptc_drawn,
                (unsigned)r->gov_culled, (unsigned)r->gov_cull_x10, (unsigned)r->gov_budget_x10,
                (unsigned)r->d_progs, (unsigned)r->d_sync_reads, (unsigned)r->d_sync_us);
    }
    fclose(fp);
    OSK_LOGI("intro_prof: exported %u rows -> bench_intro_frames.csv", (unsigned)s_ip_count);
}

/* Zero-allocation per-frame wall-clock frametime histogram for live MQ101 intro benchmarks:
 * records both the cart cutscene (stage < 75) and post-cutscene gameplay (stage >= 75: Alduin attack,
 * Helgen escape, Helgen Keep, cave exit, walk to Riverwood). */
typedef struct IntroStats {
    u32 hist[1001]; /* 0.1 ms buckets 0.0..100.0 ms */
    u32 frames;
    u32 hitches25;
    u32 hitches33;
    double sum_ms;
    f32 max_ms;
} IntroStats;
static IntroStats s_ib_cut, s_ib_post;

static void ib_add(IntroStats *s, f32 ms) {
    if (ms <= 0.f || ms > 5000.f) return;
    u32 b = (u32)(ms * 10.f + 0.5f);
    if (b > 1000u) b = 1000u;
    s->hist[b]++;
    s->frames++;
    s->sum_ms += (double)ms;
    if (ms > s->max_ms) s->max_ms = ms;
    if (ms > 25.0f) s->hitches25++;
    if (ms > 33.33f) s->hitches33++;
}

static f32 ib_pct(const IntroStats *s, f32 q) {
    if (!s->frames) return 0.f;
    u32 target = (u32)((f32)s->frames * q);
    if (target >= s->frames) target = s->frames - 1u;
    u32 acc = 0;
    for (u32 i = 0; i <= 1000u; i++) {
        acc += s->hist[i];
        if (acc > target) return (f32)i * 0.1f;
    }
    return 100.f;
}

static void ib_dump(const char *tag, const IntroStats *s) {
    if (!s->frames) return;
    f32 avg = (f32)(s->sum_ms / (double)s->frames);
    u32 over17 = 0, over20 = 0; /* missed a 60 Hz vblank (a frame of more than 16.7 ms is shown for two) */
    for (u32 i = 171u; i <= 1000u; i++) over17 += s->hist[i], over20 += i > 200u ? s->hist[i] : 0u;
    OSK_LOGI("intro_bench %s: frames=%u avg=%.2f ms (%.1f fps) p50=%.1f p95=%.1f p99=%.1f max=%.1f hitches25=%u hitches33=%u over17=%u over20=%u",
             tag, (unsigned)s->frames, (double)avg, avg > 0.f ? (double)(1000.f / avg) : 0.0,
             (double)ib_pct(s, 0.50f), (double)ib_pct(s, 0.95f), (double)ib_pct(s, 0.99f),
             (double)s->max_ms, (unsigned)s->hitches25, (unsigned)s->hitches33, (unsigned)over17, (unsigned)over20);
}
/* main-quest run (bot.txt "mq"): frame times per main quest, and over each 10 s */
static IntroStats s_ib_mq, s_ib_win;
static char s_ib_mq_name[24];

static void ib_write_json_to(const char *path, int mq101, int mq102, f32 elapsed_s) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    f32 c_avg = s_ib_cut.frames ? (f32)(s_ib_cut.sum_ms / (double)s_ib_cut.frames) : 0.f;
    f32 p_avg = s_ib_post.frames ? (f32)(s_ib_post.sum_ms / (double)s_ib_post.frames) : 0.f;
    fprintf(fp,
            "{\n"
            "  \"mq101_stage\": %d,\n"
            "  \"mq102_stage\": %d,\n"
            "  \"elapsed_s\": %.1f,\n"
            "  \"csv_rows\": %u,\n"
            "  \"cutscene\": {\"frames\": %u, \"avg_ms\": %.2f, \"fps\": %.1f, \"p50_ms\": %.1f, \"p95_ms\": %.1f, \"p99_ms\": %.1f, \"max_ms\": %.1f, \"hitches25\": %u, \"hitches33\": %u},\n"
            "  \"post_cutscene\": {\"frames\": %u, \"avg_ms\": %.2f, \"fps\": %.1f, \"p50_ms\": %.1f, \"p95_ms\": %.1f, \"p99_ms\": %.1f, \"max_ms\": %.1f, \"hitches25\": %u, \"hitches33\": %u}\n"
            "}\n",
            mq101, mq102, (double)elapsed_s, (unsigned)s_ip_count,
            (unsigned)s_ib_cut.frames, (double)c_avg, c_avg > 0.f ? (double)(1000.f / c_avg) : 0.0,
            (double)ib_pct(&s_ib_cut, 0.50f), (double)ib_pct(&s_ib_cut, 0.95f), (double)ib_pct(&s_ib_cut, 0.99f),
            (double)s_ib_cut.max_ms, (unsigned)s_ib_cut.hitches25, (unsigned)s_ib_cut.hitches33,
            (unsigned)s_ib_post.frames, (double)p_avg, p_avg > 0.f ? (double)(1000.f / p_avg) : 0.0,
            (double)ib_pct(&s_ib_post, 0.50f), (double)ib_pct(&s_ib_post, 0.95f), (double)ib_pct(&s_ib_post, 0.99f),
            (double)s_ib_post.max_ms, (unsigned)s_ib_post.hitches25, (unsigned)s_ib_post.hitches33);
    fclose(fp);
}

static void ib_write_json(int mq101, int mq102, f32 elapsed_s) {
    ib_write_json_to("ux0:data/opensk/intro_bench_summary.json", mq101, mq102, elapsed_s);
    ib_write_json_to("ux0:data/opensk/bench_intro_summary.json", mq101, mq102, elapsed_s);
}

/* Returns 1 while the race menu owns the pad (and the screen). */
static int rm_frame(const OskInput *in, f32 dt) {
    if (!RM.open) {
        int new_game = 0;
        if (!osk_app_race_menu_requested()) return 0;
        OskCgLook first;
        osk_racemenu_first_look((const OskCgLook *)osk_app_player_look(), &first);
        if (!rm_look_ready(&first) || !osk_app_take_race_menu_request(&new_game)) return 0;
        if (!s_rm) s_rm = osk_racemenu_create();
        if (!s_rm) return 0;
        osk_racemenu_open(s_rm, (const OskCgLook *)osk_app_player_look(), new_game);
        osk_racemenu_use_osk(s_rm); /* no system IME dialog yet: the menu's own keyboard */
        osk_ui_open(OSK_UI_NONE);
        osk_app_pause(0);
        RM.open = 1;
        RM.t = RM.dt_sum = RM.dt_max = 0.f;
        RM.frames = 0;
        RM.next = RM.tour ? s_rm_tour[0].wait : 0.f;
        RM.step = 0;
        OSK_LOGI("racemenu: open (%s)", new_game ? "new game" : "settings");
    }
    OskRaceMenuInput ri;
    memset(&ri, 0, sizeof ri);
    { /* the left stick works as the d-pad (up is up) */
        static u32 was;
        u32 st = 0;
        if (in->ly > 0.5f) st |= OSK_RM_BTN_UP;
        else if (in->ly < -0.5f) st |= OSK_RM_BTN_DOWN;
        else if (in->lx > 0.5f) st |= OSK_RM_BTN_RIGHT;
        else if (in->lx < -0.5f) st |= OSK_RM_BTN_LEFT;
        ri.pressed = rm_buttons(in->pressed) | (st & ~was);
        ri.held = rm_buttons(in->buttons) | st;
        was = st;
    }
    ri.lx = in->lx;
    RM.t += dt;
    if (RM.tour && RM.step < s_rm_tour_n && RM.t >= RM.next) {
        const RmStep *st = &s_rm_tour[RM.step++];
        ri.pressed |= st->press;
        if (st->label[0]) OSK_LOGI("racemenu: tour %s (t=%.1f s)", st->label, (double)RM.t);
        if (st->shot) RM.shots |= 1u; /* taken after this frame is drawn */
        RM.next = RM.t + (RM.step < s_rm_tour_n ? s_rm_tour[RM.step].wait : 0.f);
    }
    osk_racemenu_update(s_rm, &ri, dt > 0.1f ? 0.1f : dt);
    if (osk_racemenu_take_ime_request(s_rm)) osk_racemenu_use_osk(s_rm);
    if (osk_racemenu_take_dirty(s_rm)) RM.changed = 1;
    if (RM.changed && rm_look_ready(osk_racemenu_look(s_rm))) {
        RM.changed = 0;
        osk_app_set_player_look((const struct OskCgLook *)osk_racemenu_look(s_rm));
    }
    RM.frames++;
    RM.dt_sum += dt;
    if (dt > RM.dt_max) RM.dt_max = dt;
    if (RM.frames % 60 == 0) {
        const OskRaceMenuStats *ms = osk_racemenu_stats(s_rm);
        OSK_LOGI("racemenu: frames %u avg %.2f ms max %.2f ms, layout %u us %u quads %u rects", (unsigned)RM.frames,
                 (double)(RM.dt_sum / (f32)RM.frames * 1000.f), (double)(RM.dt_max * 1000.f), ms->build_us, ms->quads, ms->rects);
        RM.dt_max = 0.f;
    }
    if (osk_racemenu_state(s_rm) == OSK_RM_DONE || (s_intro_test && !RM.tour && RM.t > 5.f)) { /* intro.txt: accept after 5 s */
        osk_app_set_player_look((const struct OskCgLook *)osk_racemenu_look(s_rm));
        RM.changed = 0;
        osk_cg_prefetch_end();
        osk_racemenu_close(s_rm);
        osk_app_race_menu_camera(0);
        osk_app_race_menu_closed();
        RM.open = 0;
        RM.drain_buttons = in ? in->buttons : 0u; /* swallow closing press/hold until physically released */
        if (RM.tour) RM.tour = 0, RM.tour_done = 1; /* counts as a finished benchmark (run_done.txt, autoexit) */
        return 1; /* keep input zeroed on the close frame so START/CROSS/SQUARE never leak into gameplay */
    }
    osk_app_race_menu_camera(1);
    return 1;
}

static void rm_draw(void) {
    osk_racemenu_build(s_rm, &s_rm_list);
    for (u32 i = 0; i < s_rm_list.rect_count; i++) {
        const OskHudRect *r = &s_rm_list.rects[i];
        osk_gfx_rect(r->x, r->y, r->w, r->h, r->rgba);
    }
    for (u32 i = 0; i < s_rm_list.quad_count; i++) hud_quad(&s_rm_list.quads[i], s_rm_img, 4, 2);
}

/* ------------------------------------------------------------------ session (U1) */
static struct {
    u32 settings_failed;  /* writes of the settings that failed in a row: three tries */
    u8 *newgame;          /* state right after init = "New Game" */
    u32 newgame_size;
    int played;           /* unpaused frames since boot / last new game */
    int settings_dirty;
    int pending_slot;     /* slot of an in-flight READ (-1 none) */
    OskSaveReload death;  /* the player died: which saves were tried */
    OskMenuInput menu_input;
    u32 menu_held;       /* buttons that went down in a menu (osk_menu_let_go) */
} S;

static void map_extra(void *user, OskSaveWriter *w) {
    (void)user;
    osk_ui_map_write_chunk(w);
}

static int file_present(const char *path);

static const char *race_name(u32 form) {
    int i = osk_cg_ready() ? osk_cg_race_find(form) : -1;
    const OskCgRace *r = i >= 0 ? osk_cg_race((u32)i) : NULL;
    return r ? osk_cg_str(r->name) : "";
}

static void talk_choose(u32 i) { osk_dialogue_choose(i); }
static const OskUiTalk *ui_talk(void) {
    static OskUiTalk t;
    const OskDialogueView *v = osk_dialogue_view();
    t = (OskUiTalk){osk_dialogue_active(), v->speaking, v->speaker_name, v->line, v->turn, v->nchoices, v->choices, v->choice_new,
                    talk_choose, osk_dialogue_skip, osk_dialogue_leave, NULL};
    return &t;
}

static void ui_context(OskUiContext *c, const OskAppFrame *F) {
    memset(c, 0, sizeof *c);
    memcpy(c->player_pos, F->player_pos, sizeof c->player_pos);
    /* camera forward in world space = -row 2 of the view matrix (right-handed view looking down -Z) */
    f32 fx = -F->view.view[8], fy = -F->view.view[9]; /* row 2 */
    c->player_heading = atan2f(fx, fy);
    c->world_form = F->interior ? 0x3C : F->location_form;
    c->interior_cell = F->interior ? F->location_form : 0;
    memcpy(c->map_pos, F->map_pos, sizeof c->map_pos);
    c->map_heading = F->map_heading;
    c->map_world = F->map_world;
    c->no_travel = osk_app_no_travel();
    c->place = osk_app_place();
    c->hour = F->hour;
    c->day = F->day;
    c->race_name = race_name;
    c->playtime_ms = osk_app_playtime_ms();
    c->version = osk_app_version();
    c->quests = osk_quest_app_sys();
    c->skills = osk_app_player_skills(); /* T-SKILLS */
    c->level_up = osk_app_level_up;
    c->take_perk = osk_app_take_perk;
    c->has_perk = osk_app_has_perk;
    c->train = osk_app_train;
    c->crafted = osk_app_crafted;
    c->picked = osk_app_lock_picked;
    c->pick_broke = osk_app_pick_broke;
    c->take_book = osk_app_take_book;
    c->magic = osk_app_ui_magic();
    c->talk = ui_talk();
    const OskCgLook *look = osk_app_player_look();
    c->player_name = look ? look->name : NULL;
    const OskAppCombatInfo *ci = osk_app_combat_info();
    memcpy(c->av, ci->av, sizeof c->av);
    memcpy(c->av_max, ci->av_max, sizeof c->av_max);
    c->io_busy = osk_save_io_busy() || S.pending_slot >= 0 || osk_app_saves_busy();
    c->dragon_souls = osk_app_dragon_souls();
    c->player_race = osk_app_player_race();
    c->in_faction = osk_app_player_in_faction;
    c->get_av = osk_app_player_get_av;
    c->perks = osk_app_player_perks();
    osk_app_form_menus(c);
}

static OskQuality Q; /* what this console draws */
static int s_q_own;  /* quality.txt or drawdist.txt chose it: the settings do not */

static void apply_settings(void) {
    const OskUiSettings *st = osk_ui_settings();
    OskAppOptions o = {.timescale = st->timescale, .invert_y = st->invert_y, .music_volume = st->music_volume, .effects_volume = st->effects_volume,
                       .voice_volume = st->voice_volume, .master_volume = file_present("ux0:data/opensk/mute.txt") ? 0.f : st->master_volume, .look = st->look, .hud_opacity = st->hud_opacity,
                       .difficulty = st->difficulty, .crosshair = st->crosshair, .floating_markers = st->floating_markers,
                       .hud_scale = st->hud_scale, .subtitle_scale = st->subtitle_scale,
                       .autosave_rest = st->autosave_rest, .autosave_wait = st->autosave_wait,
                       .autosave_travel = st->autosave_travel, .autosave_character = st->autosave_character,
                       .autosave_minutes = st->autosave_minutes,
                       .fade_actor = st->fade_actor, .fade_item = st->fade_item, .fade_object = st->fade_object, .fov = st->fov};
    osk_app_apply_options(&o);
    OskQuality q;
    osk_quality_preset(&q, osk_quality_mode(st->mode));
    osk_quality_mountains(&q, st->fine_mountains);
    if (!s_q_own && memcmp(&q, &Q, sizeof q)) {
        Q = q;
        OskGfxConfig gc = {0};
        osk_quality_gfx(&Q, &gc);
        osk_gfx_set_detail(&gc);
        osk_app_set_quality(&Q);
        osk_quality_log(&Q, "settings");
    }
    osk_gfx_set_shadows(!st->no_shadows, Q.shadows_live != 0);
    osk_gfx_set_gamma(osk_ui_gamma());
    g_osk_world_clouds = st->mountain_clouds != 0;
}

/* A save's picture: under a menu that of the world behind it, else the one asked for a moment ago. */
static int s_backdrop; /* 0 no menu, 1 bare world frame drawn, 2 the copy is up, -1 no copy possible */
static u32 s_since_menu = 1000; /* frames since it closed: the journal is gone when the save it was told to make is made */
static const void *save_picture(u16 *w, u16 *h) {
    u32 age;
    const u16 *p = osk_gfx_save_picture(&age);
    if (!p || (!s_backdrop && s_since_menu > 4 && age > 8)) return NULL;
    *w = OSK_SAVE_PICTURE_W, *h = OSK_SAVE_PICTURE_H;
    return p;
}
static int save_now(int reason) { return osk_app_saves_now((OskAutosaveReason)reason); }

static void start_load(int slot) {
    if (osk_save_io_read(slot) == OSK_OK) {
        S.pending_slot = slot;
        if (slot == OSK_SAVE_SLOT_QUICK) osk_app_message(ui_text("sQuickLoading", "Quickloading..."));
    } else osk_app_message(ui_text("sSaveGameDeviceError", "The save/load operation failed."));
}

/* The running game is as it was: the box says why the save was refused. */
static void load_failed(OskResult r) {
    static const char *const ok[] = {"Ok"};
    osk_ui_box(r == OSK_ERR_UNSUPPORTED ? "This save is from a newer version of OpenSK-Vita and cannot be loaded."
               : r == OSK_ERR_FORMAT    ? ui_text("sSaveGameCorruptMenuMessage", "The save game is corrupt and cannot be loaded.")
                                        : ui_text("sSaveGameDeviceError", "The save/load operation failed."), ok, 1, NULL, NULL);
}

static struct { f32 every, t, back; u32 left, n, shot; int asked, dead, loaded; } DIE;
static int apply_image(const void *data, u32 size, const char *what) {
    OskResult r = osk_app_load_state(data, size);
    if (r != OSK_OK) {
        OSK_LOGW("save: %s: %s", what, r == OSK_ERR_FORMAT ? "corrupt" : r == OSK_ERR_UNSUPPORTED ? "from a newer version" : "its location is not in the data");
        load_failed(r);
        return 0;
    }
    OskSaveImage img;
    if (osk_save_parse(data, size, &img) == OSK_OK) osk_ui_map_read_chunk(&img);
    osk_ui_open(OSK_UI_NONE);
    osk_app_pause(0);
    S.played = 1;
    DIE.loaded = 1;
    OSK_LOGI("save: loaded %s", what);
    osk_save_autosave_drop();
    return 1;
}

/* die.txt "N K", with intro.txt and bot.txt: the test player plays N seconds from a save, dies, the last save loads by itself as for
 * a player, a picture 4 s after the arrival, and he plays on; K times. */
static void die_init(void) {
    FILE *f = fopen("ux0:data/opensk/die.txt", "r");
    if (!f) return;
    float n = 0.f;
    unsigned k = 1;
    if (fscanf(f, "%f %u", &n, &k) >= 1 && n > 0.f) DIE.every = n, DIE.left = k ? k : 1u;
    fclose(f);
    OSK_LOGI("die.txt: %u times, each after %.0f s", (unsigned)DIE.left, (double)DIE.every);
}
static void die_say(const char *what, const OskAppFrame *F) {
    const OskAppCombatInfo *ci = osk_app_combat_info();
    OskQuestTarget qt[16];
    const u32 nt = osk_quest_app_sys() ? osk_quest_active_targets(osk_quest_app_sys(), qt, 16) : 0;
    OSK_LOGI("die: %s %u: %s %08x at %.0f %.0f %.0f, health %.0f/%.0f magicka %.0f/%.0f stamina %.0f/%.0f, %u markers", what, (unsigned)DIE.n, osk_app_place(),
             F ? (unsigned)F->location_form : 0u, F ? (double)F->player_pos[0] : 0.0, F ? (double)F->player_pos[1] : 0.0, F ? (double)F->player_pos[2] : 0.0,
             (double)ci->av[0], (double)ci->av_max[0], (double)ci->av[1], (double)ci->av_max[1], (double)ci->av[2], (double)ci->av_max[2], (unsigned)nt);
    for (u32 i = 0; i < nt; i++)
        OSK_LOGI("die:   marker %08x objective %u stage %d ref %08x", (unsigned)qt[i].quest, (unsigned)qt[i].objective, osk_quest_get_stage(osk_quest_app_sys(), qt[i].quest), (unsigned)qt[i].alias_ref);
}
static void die_frame(const OskAppFrame *F, f32 dt) {
    if (!DIE.left || !F || F->transition != OSK_APP_TRANSITION_NONE || S.pending_slot >= 0) return;
    if (DIE.dead) {
        if (osk_app_player_dead()) return;
        if ((DIE.back += dt) < 4.f) return;
        die_say(DIE.loaded ? "loaded after death" : "FAULT: up again WITHOUT a load, death", F);
        DIE.loaded = 0;
        DIE.shot = DIE.n, DIE.dead = 0, DIE.t = DIE.back = 0.f, DIE.left--;
        osk_app_set_bot(1);
        return;
    }
    if (!DIE.asked) { /* the first save of the run: as after a night's rest */
        osk_save_request_autosave(OSK_AUTOSAVE_REST);
        DIE.asked = 1;
        die_say("start", F);
    }
    if ((DIE.t += dt) < DIE.every || osk_dialogue_active()) return;
    DIE.n++, DIE.dead = 1;
    die_say("dies", F);
    DIE.loaded = 0;
    osk_app_test_die();
}

/* The player died: after the death camera the last save loads by itself, an older one if that fails, and without any the
 * title screen comes (New Game starts over). */
static void death_frame(int route_owns_input) {
    int slot = -1;
    if (S.pending_slot >= 0 && !S.death.reading) return; /* the player picked a save meanwhile */
    const OskReloadStep st = osk_save_reload_tick(&S.death, osk_app_death_over() && !route_owns_input, &slot);
    if (st == OSK_RELOAD_READING) {
        OSK_LOGI("death: loading slot %d", slot);
        S.pending_slot = slot;
    } else if (st == OSK_RELOAD_NONE_LEFT) {
        OSK_LOGI("death: no save to load: title screen");
        osk_ui_open(OSK_UI_TITLE);
        osk_app_pause(1);
    }
}

static void handle_io(void) {
    OskSaveIoResult r;
    if (!osk_save_io_poll(&r)) return;
    if (r.op == OSK_SAVE_OP_WRITE && r.slot == OSK_SAVE_SLOT_SETTINGS) {
        if (r.result == OSK_OK) S.settings_failed = 0;
        else if (++S.settings_failed < 3u) S.settings_dirty = 1;
        else OSK_LOGW("save: the settings could not be written (%d)", (int)r.result);
    } else if (r.op == OSK_SAVE_OP_WRITE) {
        osk_app_saves_written(&r);
    } else if (r.op == OSK_SAVE_OP_READ && r.slot != OSK_SAVE_SLOT_SETTINGS) {
        OSK_LOGI("save: read slot %d %u bytes in %u us (worker) -> %d", r.slot, r.size, r.io_us, (int)r.result);
        S.pending_slot = -1;
        int ok = 0;
        if (r.result == OSK_OK) {
            u64 t0 = osk_time_us();
            ok = apply_image(r.data, r.size, r.slot == OSK_SAVE_SLOT_QUICK ? "QUICK SAVE" : "GAME");
            OSK_LOGI("save: apply %u us (game thread)", (unsigned)(osk_time_us() - t0));
        } else {
            load_failed(r.result);
        }
        if (!ok) osk_save_reload_failed(&S.death);
    }
    if (r.op != OSK_SAVE_OP_READ) osk_app_saves_index(osk_save_io_max_index()); /* scans happen after writes/deletes too */
}

/* I1: container transfers -> quest story event + log (engine/ui cannot call the app) */
static void ui_item_acquired(void *u, u32 form, s32 count, u32 ref, int stolen) {
    (void)u;
    osk_app_item_acquired(form, count, ref, stolen);
}
static void ui_item_stored(void *u, u32 form, s32 count, u32 ref) {
    (void)u;
    osk_app_item_stored(form, count, ref);
}

static int open_train(u32 ref, u32 npc) {
    OskRecNpc n;
    OskRecClas k;
    if (!ui_row("NPC_", npc, &n, sizeof n) || !ui_row("CLAS", n.klass, &k, sizeof k) || k.teaches < 0 || k.teaches >= OSK_SKILL_COUNT || !k.max_training) return 0;
    osk_ui_open_train_npc(k.teaches, k.max_training, app_skills_name(k.teaches), ref, npc);
    return 1;
}

/* A menu with somebody: 1 = opened. */
static int actor_menu(int menu, u32 ref, u32 npc, const char *name) {
    if (menu == OSK_QMENU_CARRY) return osk_ui_open_trade(ref, npc, name);
    if (menu == OSK_QMENU_TRAIN) return open_train(ref, npc);
    if (menu != OSK_QMENU_BARTER) return 0;
    OskMerchantInfo mi;
    OskRecNpc nr;
    const OskCgLook *look = osk_app_player_look();
    const int p_fem = look ? (look->female != 0) : 0;
    const int m_fem = ui_row("NPC_", npc, &nr, sizeof nr) ? ((nr.acbs_flags & 1u) != 0) : 0;
    if (osk_app_merchant(ref, &mi)) {
        (void)osk_merchant_open(&mi, osk_app_game_days());
        const OskUiBarter b = {mi.chest, mi.base, mi.list, mi.not_list, mi.buys_stolen, name, (u8)(p_fem != m_fem), 0, mi.own, 0, ref};
        return osk_ui_open_barter(&b);
    }
    OSK_LOGW("menu: %08x has nothing to sell", (unsigned)ref);
    return 0;
}

static void open_rest(int sleep) {
    const char *no = osk_app_no_rest(sleep);
    if (no) osk_app_message(no);
    else osk_ui_open_wait(sleep), osk_app_pause(1);
}
static void use_furniture(u32 base) {
    OskRecFurn f;
    if (!ui_row("UFRN", base, &f, sizeof f)) return;
    if (!f.sleep) {
        if (osk_app_combat_info()->in_combat) osk_app_message("You cannot use this while in combat.");
        else (void)osk_ui_open_craft(base); /* (the game goes on) */
        return;
    }
    open_rest(1);
}

static void handle_event(OskUiEvent ev, const OskUiContext *c) {
    switch (ev.action) {
    case OSK_UI_ACT_RESUME: osk_app_pause(0); break;
    case OSK_UI_ACT_NEW_GAME:
        if (S.played) apply_image(S.newgame, S.newgame_size, "NEW GAME"); /* world / player / inventory as at boot */
        else { osk_ui_open(OSK_UI_NONE); osk_app_pause(0); }
        osk_ui_map_reset_discovered();
        /* T-NEWGAME: fresh quest state + the MQ101 intro (cart ride, race menu, Helgen); riverwood_start.txt = the old
         * Riverwood debug start (no intro) */
        {
            const int intro = !file_present("ux0:data/opensk/riverwood_start.txt");
            osk_app_new_game(intro);
            osk_stats_reset();
            S.played = 1;
            osk_app_set_player_look(NULL); /* T-CHARGEN: a new character */
            /* the intro opens the race menu itself (MQ101 Game.ShowRaceMenu in Helgen); the debug start opens it now */
            if (!intro) osk_app_request_race_menu(1);
        }
        break;
    case OSK_UI_ACT_MAGIC:
        osk_app_pause(0);
        osk_app_magic_menu();
        break;
    case OSK_UI_ACT_RACE_MENU: /* T-CHARGEN: Settings > Character */
        osk_ui_open(OSK_UI_NONE);
        osk_app_pause(0);
        osk_app_request_race_menu(0);
        break;
    case OSK_UI_ACT_CONTINUE:
    case OSK_UI_ACT_LOAD: start_load(ev.slot); break;
    case OSK_UI_ACT_SAVE:
        if (!osk_app_saves_make(ev.slot, c)) osk_app_message(ui_text("sCantSaveNow", "You cannot save right now."));
        if (!osk_ui_active()) osk_app_pause(0);
        break;
    case OSK_UI_ACT_FAST_TRAVEL: {
        const OskUiMarker *m;
        osk_app_pause(0);
        if ((u32)ev.slot < osk_ui_map_markers(&m)) {
            osk_app_fast_travel(m[ev.slot].at.world, m[ev.slot].at.arrive, m[ev.slot].at.heading); /* (saves first) */
        }
        break;
    }
    case OSK_UI_ACT_WAIT_BEGIN: osk_save_request_autosave((ev.slot & OSK_UI_HOUR_ASLEEP) ? OSK_AUTOSAVE_REST : OSK_AUTOSAVE_WAIT); break;
    case OSK_UI_ACT_WAIT_HOUR:
        osk_app_hour_passes(ev.slot & OSK_UI_HOUR_ASLEEP, ev.slot & OSK_UI_HOUR_FIRST, ev.slot & OSK_UI_HOUR_LAST);
        break;
    case OSK_UI_ACT_QUIT_TITLE: osk_app_pause(1); break;
    case OSK_UI_ACT_EXIT: sceKernelExitProcess(0); break;
    case OSK_UI_ACT_OPTIONS_CHANGED:
        apply_settings();
        S.settings_dirty = 1;
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ menu tour (opt-in, emulator captures)
 * If ux0:data/opensk/autoui.txt exists, a scripted controller walks through every menu with a pause of
 * <hold> seconds (first number in the file, default 5) on each screen, logging "autoui: <step>". */
typedef struct AutoStep { f32 wait; u32 press; f32 ly; const char *label; } AutoStep;
static const AutoStep k_tour[] = {
    {0.f, 0, 0, "title"},
    {1.f, OSK_BTN_CROSS, 0, "new game"},       /* default selection: New Game (no saves) */
    {0.f, 0, 1.f, "walk"},
    {1.f, 0, 0, "stop"},
    {0.f, OSK_BTN_START, 0, "pause menu"},
    {1.f, OSK_BTN_DOWN, 0, ""}, {0.1f, OSK_BTN_DOWN, 0, ""},
    {0.3f, OSK_BTN_CROSS, 0, "save screen"},
    {1.f, OSK_BTN_CROSS, 0, "saving slot 1"},
    {1.f, OSK_BTN_CIRCLE, 0, ""},
    {0.2f, OSK_BTN_DOWN, 0, ""}, {0.1f, OSK_BTN_DOWN, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "inventory"},     /* I1 */
    {1.f, OSK_BTN_CIRCLE, 0, ""},
    {0.2f, OSK_BTN_DOWN, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "journal"},
    {1.f, OSK_BTN_CIRCLE, 0, ""},
    {0.2f, OSK_BTN_DOWN, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "map"},
    {0.5f, OSK_BTN_TRIANGLE, 0, "map: show all"},
    {1.f, OSK_BTN_CIRCLE, 0, ""},
    {0.2f, OSK_BTN_DOWN, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "settings"},
    {1.f, OSK_BTN_CIRCLE, 0, ""},
    {0.2f, OSK_BTN_UP, 0, ""}, {0.1f, OSK_BTN_UP, 0, ""}, {0.1f, OSK_BTN_UP, 0, ""}, {0.1f, OSK_BTN_UP, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "load screen"},
    {0.5f, OSK_BTN_DOWN, 0, ""},
    {0.5f, OSK_BTN_CROSS, 0, "loading slot 1"},
    {1.f, 0, 0, "in game after load"},
    {0.f, OSK_BTN_START, 0, ""},
    {0.3f, OSK_BTN_UP, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "quit confirm"},
    {1.f, OSK_BTN_DOWN, 0, ""},
    {0.2f, OSK_BTN_CROSS, 0, "title with continue"},
    {1.f, 0, 0, "done"},
};

static struct { int on; f32 hold, t, next; u32 step; f32 ly; } AT;
static struct { int on, done; } MD; /* isolated menu capture; 32 s (one four-screen tour) */

/* An osk-sim save on the card (vita_usb.py --upload FILE:NAME). 1 = loaded */
static int load_test_save(const char *name) {
    char path[160];
    snprintf(path, sizeof path, "ux0:data/opensk/%s", name);
    FILE *f = fopen(path, "rb");
    long n = 0;
    void *buf = NULL;
    int ok = 0;
    if (f && fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 && (buf = malloc((size_t)n)) && fread(buf, 1, (size_t)n, f) == (size_t)n)
        OSK_LOGI("loadsave: %s (%ld bytes): %s", path, n, (ok = apply_image(buf, (u32)n, "TEST SAVE")) ? "loaded" : "FAILED");
    else OSK_LOGW("loadsave: %s could not be read", path);
    if (f) fclose(f);
    free(buf);
    return ok;
}
/* the steps of script.txt (app/app_script.h) that are the Vita's own */
static int script_other(const char *cmd, const char *arg, const OskAppFrame *F, f32 waited, f32 limit) {
    (void)F;
    if (!strcmp(cmd, "load")) return load_test_save(arg), 1;
    if (!strcmp(cmd, "mode")) { /* 0 Performance, 1 Visuals, 2 Battery: as from the settings menu */
        ((OskUiSettings *)(uintptr_t)osk_ui_settings())->mode = atoi(arg);
        apply_settings();
        return 1;
    }
    if (!strcmp(cmd, "brightness")) { /* 0..1, 0.5 = as it is: as from the settings menu */
        ((OskUiSettings *)(uintptr_t)osk_ui_settings())->brightness = strtof(arg, NULL);
        apply_settings();
        return 1;
    }
    if (!strcmp(cmd, "mem")) { /* what is held now, for long runs: engine memory, the C heap, the GPU pools */
        OskGfxAudit ga;
        osk_gfx_audit(&ga, 0);
        const struct mallinfo mi = mallinfo();
        const size_t heap = mi.uordblks;
        size_t lo = 0, hi = (size_t)_newlib_heap_size_user; /* the largest piece one could still ask for */
        while (hi - lo > 4096u) {
            const size_t mid = lo + (hi - lo) / 2u;
            void *volatile p = malloc(mid);
            if (p) free(p), lo = mid;
            else hi = mid;
        }
        OSK_LOGI("script: MEM heap has %u KB of %u KB from the system, %u KB of it free in pieces, largest piece one gets %u KB", (unsigned)(mi.arena >> 10),
                 (unsigned)(_newlib_heap_size_user >> 10), (unsigned)(mi.fordblks >> 10), (unsigned)(lo >> 10));
        OSK_LOGI("script: MEM engine %u KB, heap %u KB, cdram %u of %u KB (largest gap %u), main %u of %u KB (gap %u), %u textures %u meshes %u terrains, ui %u KB, ring peak %u failed %u",
               (unsigned)(osk_mem_total_used() >> 10), (unsigned)(heap >> 10), ga.pool_used_kb[0], ga.pool_kb[0], ga.pool_largest_free_kb[0], ga.pool_used_kb[1], ga.pool_kb[1],
               ga.pool_largest_free_kb[1], ga.textures, ga.meshes, ga.terrains, ga.ui_kb, ga.frame_ring_peak_kb, ga.frame_ring_fail);
        return 1;
    }
    if (strcmp(cmd, "reload")) return -1;
    if (!osk_app_death_over() && waited < limit) return 0;
    load_test_save(arg);
    return 1;
}

/* ------------------------------------------------------------------ capture mode (W2) */
static struct { int on; f32 pos[3], yaw, pitch, hour; unsigned weather; u32 settled, cell, world, travel; int play; } CAP;
/* Capture tour (C2): capture.txt with more than one line (or a shots= token) visits every line in turn in one run. Each
 * line is a stop "X Y Z YAW PITCH HOUR [WEATHER] [cell=HEX | world=HEX] [shots=A,B,...] [name=TEXT]" (Z "~N": N above the
 * ground); a Tamriel exterior
 * stop needs no world= (it travels there from an interior, or moves the player under the camera). The pictures of stop S
 * are taken A, B, ... frames after it settled (default 90) as shot_7SSKK.bmp (S from 0, K the picture), and the log says
 * "capture tour: stop S (NAME) shot K -> FILE". The run ends after the last stop. */
#define CAP_STOPS_MAX 96
#define CAP_SHOTS_MAX 6
typedef struct { f32 pos[3], yaw, pitch, hour; unsigned weather; u32 cell, world; u16 shots[CAP_SHOTS_MAX]; u8 nshots, zrel; char name[24]; } CapStop;
static struct { CapStop s[CAP_STOPS_MAX]; u32 n, at, start, done; } CAPT;

static int capture_parse_line(const char *line, CapStop *st, int *play) {
    memset(st, 0, sizeof *st);
    char buf[256];
    snprintf(buf, sizeof buf, "%s", line);
    int nf = 0;
    f32 v[6];
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t\r\n", &save); tok; tok = strtok_r(NULL, " \t\r\n", &save)) {
        if (nf < 6) {
            if (nf == 2 && tok[0] == '~') st->zrel = 1, tok++; /* Z "~N": N above the ground under the camera */
            v[nf++] = (f32)atof(tok);
            continue;
        }
        if (!strncmp(tok, "cell=", 5)) st->cell = (u32)strtoul(tok + 5, NULL, 16);
        else if (!strncmp(tok, "world=", 6)) st->world = (u32)strtoul(tok + 6, NULL, 16);
        else if (!strncmp(tok, "name=", 5)) snprintf(st->name, sizeof st->name, "%s", tok + 5);
        else if (!strncmp(tok, "shots=", 6)) {
            for (const char *q = tok + 6; *q && st->nshots < CAP_SHOTS_MAX;) {
                st->shots[st->nshots++] = (u16)strtoul(q, (char **)&q, 10);
                if (*q == ',') q++; else break;
            }
        } else if (!strcmp(tok, "play")) { if (play) *play = 1; }
        else if (strspn(tok, "0123456789abcdefABCDEFxX") == strlen(tok)) st->weather = (unsigned)strtoul(tok, NULL, 16);
    }
    if (nf < 6) return 0;
    st->pos[0] = v[0], st->pos[1] = v[1], st->pos[2] = v[2], st->yaw = v[3], st->pitch = v[4], st->hour = v[5];
    return 1;
}

/* makes stop CAPT.at the current capture view */
static void capture_tour_begin(u32 frame) {
    const CapStop *st = &CAPT.s[CAPT.at];
    memcpy(CAP.pos, st->pos, sizeof CAP.pos);
    CAP.yaw = st->yaw * (3.14159265f / 180.f);
    CAP.pitch = st->pitch * (3.14159265f / 180.f);
    CAP.hour = st->hour;
    CAP.weather = st->weather;
    CAP.cell = st->cell;
    CAP.world = st->cell ? 0 : (st->world ? st->world : 0x3Cu); /* Tamriel */
    CAP.travel = 0;
    CAP.settled = 0;
    CAPT.start = frame;
    if (CAP.weather) osk_app_force_weather_now(CAP.weather);
    OSK_LOGI("capture tour: stop %u/%u (%s) %.0f %.0f %.0f yaw %.1f pitch %.1f hour %.2f weather %08x cell %08x world %08x",
             (unsigned)CAPT.at, (unsigned)CAPT.n, st->name[0] ? st->name : "-", (double)st->pos[0], (double)st->pos[1],
             (double)st->pos[2], (double)st->yaw, (double)st->pitch, (double)st->hour, st->weather, (unsigned)CAP.cell,
             (unsigned)CAP.world);
}

static void capture_load(void) {
    char path[256];
    snprintf(path, sizeof path, "%scapture.txt", osk_data_root());
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[256];
    int tour = 0;
    CAPT.n = 0;
    while (fgets(line, sizeof line, f) && CAPT.n < CAP_STOPS_MAX) {
        if (line[0] == '#') continue;
        if (capture_parse_line(line, &CAPT.s[CAPT.n], &CAP.play)) {
            if (CAPT.s[CAPT.n].nshots) tour = 1;
            CAPT.n++;
        }
    }
    fclose(f);
    if (CAPT.n == 0) { OSK_LOGW("capture.txt: expected 'x y z yaw pitch hour [weather]'"); return; }
    CAP.on = 1;
    if (CAPT.n > 1 || tour) { /* capture tour */
        for (u32 i = 0; i < CAPT.n; i++)
            if (!CAPT.s[i].nshots) CAPT.s[i].shots[0] = 90, CAPT.s[i].nshots = 1;
        CAP.play = 0;
        OSK_LOGI("capture tour: %u stops", (unsigned)CAPT.n);
        capture_tour_begin(0);
        return;
    }
    CAPT.n = 0; /* one line: the classic capture (shots.txt frames) */
    const CapStop *st = &CAPT.s[0];
    memcpy(CAP.pos, st->pos, sizeof CAP.pos);
    CAP.yaw = st->yaw, CAP.pitch = st->pitch, CAP.hour = st->hour, CAP.weather = st->weather;
    CAP.cell = st->cell, CAP.world = st->world, CAP.travel = 0;
    OSK_LOGI("capture: %.0f %.0f %.0f yaw %.1f pitch %.1f hour %.2f weather %08x cell %08x world %08x", (double)CAP.pos[0],
             (double)CAP.pos[1], (double)CAP.pos[2], (double)CAP.yaw, (double)CAP.pitch, (double)CAP.hour, CAP.weather,
             (unsigned)CAP.cell, (unsigned)CAP.world);
    CAP.yaw *= 3.14159265f / 180.f;
    CAP.pitch *= 3.14159265f / 180.f;
    if (CAP.weather) osk_app_force_weather_now(CAP.weather); /* T-SKY: instant, shots show the forced weather only */
}

/* capture tour: a stop with Z "~N" keeps the camera N above the player, whom the travel put on the ground under it */
static void capture_tour_height(const OskAppFrame *F) {
    if (!CAPT.n || CAPT.done || !F || CAP.travel != 2 || !CAPT.s[CAPT.at].zrel || osk_app_ground_pending()) return;
    CAP.pos[2] = F->player_pos[2] + CAPT.s[CAPT.at].pos[2];
}

/* capture tour: the pictures of the current stop, then the next stop; CAPT.done after the last */
static void capture_tour_frame(u32 frame) {
    if (!CAPT.n || CAPT.done || !CAP.settled) return;
    const CapStop *st = &CAPT.s[CAPT.at];
    u32 last = 0;
    for (u32 k = 0; k < st->nshots; k++) {
        if (st->shots[k] > last) last = st->shots[k];
        if (frame == CAP.settled + st->shots[k]) {
            char shot[96];
            snprintf(shot, sizeof shot, "ux0:data/opensk/shot_%05u.bmp", 70000u + (unsigned)CAPT.at * 100u + (unsigned)k);
            osk_gfx_rt_sync();
            const int ok = gfx_bench_screenshot(shot) == 0;
            OSK_LOGI("capture tour: stop %u (%s) shot %u -> %s %s", (unsigned)CAPT.at, st->name[0] ? st->name : "-", (unsigned)k,
                     shot, ok ? "ok" : "failed");
        }
    }
    if (frame < CAP.settled + last + 1) return;
    if (++CAPT.at >= CAPT.n) {
        CAPT.done = 1;
        OSK_LOGI("capture tour: done");
        return;
    }
    capture_tour_begin(frame);
}

/* T-PARTICLES: capture.txt cell= / world=: travel once the app is idle, done (travel 2) when the app is there */
static void capture_travel(const OskAppFrame *F) {
    if (!(CAP.cell || CAP.world) || CAP.travel == 2 || !F || F->transition != OSK_APP_TRANSITION_NONE) return;
    const int there = CAP.cell ? (F->interior && F->location_form == CAP.cell)
                               : (!F->interior && F->location_form == CAP.world);
    if (there) {
        if (!CAP.cell) { /* exterior: player under the camera, snapped to the ground (gpu_matrix start_pose) */
            f32 feet[3] = {CAP.pos[0], CAP.pos[1], -1e10f};
            osk_app_teleport(feet, CAP.yaw);
        }
        if (CAP.weather) osk_app_force_weather_now(CAP.weather);
        CAP.travel = 2;
        OSK_LOGI("capture: arrived in %s %08x", CAP.cell ? "cell" : "world", (unsigned)(CAP.cell ? CAP.cell : CAP.world));
        return;
    }
    if (CAP.travel) return;
    const int zrel = CAPT.n && CAPT.s[CAPT.at].zrel;
    f32 pos[3] = {CAP.pos[0], CAP.pos[1], CAP.play ? CAP.pos[2] : CAP.world && !zrel ? CAP.pos[2] - 100.f : 0.f};
    OskResult r = osk_app_travel(CAP.cell ? 0 : CAP.world, CAP.cell, pos, CAP.yaw);
    CAP.travel = 1;
    OSK_LOGI("capture: travel to %s %08x (%s)", CAP.cell ? "cell" : "world", (unsigned)(CAP.cell ? CAP.cell : CAP.world),
             r == OSK_OK ? "started" : "failed");
}

static int boot_skip_title(void) {
    static const char *const files[] = {"ux0:data/opensk/route.txt", "ux0:data/opensk/autostart.txt",
                                        "ux0:data/opensk/dialogue_demo.txt", "ux0:data/opensk/capture.txt",
                                        "ux0:data/opensk/autocombat.txt", "ux0:data/opensk/gpu_matrix.txt",
                                        "ux0:data/opensk/autoloot.txt", "ux0:data/opensk/automagic.txt",
                                        "ux0:data/opensk/autoracemenu.txt", "ux0:data/opensk/intro.txt",
                                        "ux0:data/opensk/loadsave.txt"};
    for (u32 i = 0; i < sizeof files / sizeof files[0]; i++) {
        OskFile f;
        if (osk_file_open(&f, files[i]) == OSK_OK) {
            osk_file_close(&f);
            OSK_LOGI("boot: %s present, skipping the title screen", files[i]);
            return 1;
        }
    }
    return 0;
}

/* ---- unattended HARDWARE runs (scripts/vita_auto.sh) ----
 * mute.txt      master volume 0 (the Vita's own speaker stays silent during walk-away runs)
 * autoexit.txt  exit the app once every requested benchmark (routes, GPU matrix) has finished
 * run_done.txt  written at that point (build id, status, seconds) so the host can poll for completion */
static int file_present(const char *path) {
    OskFile f;
    if (osk_file_open(&f, path) != OSK_OK) return 0;
    osk_file_close(&f);
    return 1;
}

/* The film before the title (boot_film.h): not where the title is skipped or a file drives the game. */
static u32 boot_film(void) {
    static const char *const no[] = {"ux0:data/opensk/menus_demo.txt", "ux0:data/opensk/script.txt", "ux0:data/opensk/autoexit.txt"};
    char path[256];
    snprintf(path, sizeof path, "%sintro.mp4", osk_data_root());
    if (!file_present(path)) return 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(no); i++)
        if (file_present(no[i])) return 0;
    return boot_skip_title() ? 0 : osk_boot_film_start(path);
}

/* env.txt: one NAME=VALUE per line, the switches the host tests set as environment variables (OSK_FIGHT_TRACE=1 ...) */
static void env_load(void) {
    FILE *f = fopen("ux0:data/opensk/env.txt", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        OSK_LOGI("env.txt: %s=%s", line, eq + 1);
    }
    fclose(f);
}

/* loadsave.txt: "latest" (or a slot number), then optionally the seconds to wait after boot (default 20). The save loads
 * by itself with the load check on (osk_app_load_check: "load check:" lines say whether quests, inventory, location and the
 * rest came back as saved); with autoexit.txt the run ends 10 s after the arrival. Unattended runs keep their saves in
 * SAVE_DIR_TEST, so "latest" is the newest save an earlier unattended run made. */
static struct {
    int on, slot, started, done;
    f32 delay, t, after;
} LS;
static void loadsave_init(void) {
    FILE *f = fopen("ux0:data/opensk/loadsave.txt", "r");
    if (!f) return;
    char w[32] = "";
    float delay = 0.f;
    const int n = fscanf(f, "%31s %f", w, &delay);
    fclose(f);
    /* a save's file name ("mqF.sav") is the intro's load (below), not "the latest": that loaded Helgen's keep 35 s after
     * the MQ105 save and the main-quest run played the intro over again */
    if (n >= 1 && !(w[0] >= '0' && w[0] <= '9') && strcmp(w, "latest")) return;
    LS.on = 1;
    LS.slot = n >= 1 && w[0] >= '0' && w[0] <= '9' ? atoi(w) : -1;
    LS.delay = n >= 2 && delay > 0.f ? delay : 20.f;
    OSK_LOGI("loadsave: loadsave.txt -> %s %d after %.0f s", LS.slot < 0 ? "the latest save" : "slot", LS.slot, (double)LS.delay);
}
static void loadsave_frame(const OskAppFrame *F, f32 dt) {
    if (!LS.on || LS.done) return;
    LS.t += dt > 0.1f ? 0.1f : dt;
    const int still = F && F->transition == OSK_APP_TRANSITION_NONE;
    if (!LS.started) {
        if (LS.t < LS.delay || !still || osk_save_io_busy() || S.pending_slot >= 0) return;
        const int slot = LS.slot >= 0 ? LS.slot : osk_save_io_latest();
        const OskSaveSlotInfo *si = slot >= 0 ? osk_save_io_slot(slot) : NULL;
        if (!si || !si->valid) {
            OSK_LOGW("loadsave: no save to load in %s (slot %d)", osk_save_io_dir(), slot);
            LS.done = 1;
            return;
        }
        OSK_LOGI("loadsave: loading slot %d \"%.32s\" (index %u, %u bytes, world %08x interior %08x at %.0f %.0f %.0f)", slot,
                 si->hdr.label, (unsigned)si->hdr.save_index, (unsigned)si->hdr.file_size, (unsigned)si->hdr.world_form,
                 (unsigned)si->hdr.interior_cell, (double)si->hdr.pos[0], (double)si->hdr.pos[1], (double)si->hdr.pos[2]);
        osk_app_load_check(1);
        start_load(slot);
        LS.started = 1;
        return;
    }
    if (S.pending_slot >= 0 || !still) { LS.after = 0.f; return; }
    LS.after += dt > 0.1f ? 0.1f : dt;
    if (LS.after >= 10.f) {
        LS.done = 1;
        osk_app_load_check(0);
        OSK_LOGI("loadsave: done, %.0f s after the arrival", (double)LS.after);
    }
}

static struct {
    int had_route, routes_done, auto_exit, done;
    int intro, intro_done; /* intro.txt: finished after intro_s seconds (first number in the file, default 600) */
    int intro_stop_keep, intro_save_keep, intro_load_keep, intro_load_ready;
    int intro_to_road, intro_save_exit, intro_load_exit;
    f32 intro_s, intro_t, intro_keep_t, intro_exit_t;
} AUTO;

/* Unattended runs (autoexit.txt): a watchdog thread forces a core dump when the main loop stops advancing for
 * WD_SECONDS, so a hang (GPU wait, deadlock, IO wait, endless loop) leaves a psp2core with every thread's registers
 * (scripts/vita_core.py --all) instead of a silent "hang". High priority on any core (a spinning main thread cannot
 * starve it) and no file IO before the fault (the IO path may be what is stuck); g_wd_stuck_frame marks the cause in
 * the dump's data segment. */
#define WD_SECONDS 45u
static volatile u32 g_wd_frame;
volatile u32 g_wd_stuck_frame;
static int watchdog_fn(void *arg) {
    (void)arg;
    u32 last = g_wd_frame, still = 0;
    for (;;) {
        osk_thread_sleep_us(1000000);
        u32 f = g_wd_frame;
        if (f != last) {
            last = f;
            still = 0;
            continue;
        }
        if (++still < WD_SECONDS) continue;
        g_wd_stuck_frame = f + 1u;
        *(volatile u32 *)0 = 0xDEADu; /* deliberate data abort on this thread -> psp2core */
    }
    return 0;
}

/* Unattended runs: heartbeat.txt every 5 s (raw sceIo, own thread, so a stuck heartbeat cannot stop the watchdog):
 * uptime, main-loop frame and log writer counters. Tells "main loop alive, logging stuck" from "whole process frozen"
 * when log.txt stops growing (vita_auto keeps the last one). */
static int heartbeat_fn(void *arg) {
    (void)arg;
    for (;;) {
        osk_thread_sleep_us(5000000);
        osk_platform_keep_awake(); /* auto-standby suspends the whole app (loading has no frames) */
        const OskLogStats *ls = osk_log_stats();
        char msg[192];
        int n = snprintf(msg, sizeof msg, "build %s\nuptime_s %.1f\nframe %u\nlog_flushes %u\nlog_handoffs %u\n"
                         "log_blocking %u\n", OSK_BUILD_ID, (double)osk_time_us() * 1e-6, (unsigned)g_wd_frame,
                         (unsigned)ls->flushes, (unsigned)ls->handoffs, (unsigned)ls->blocking_flushes);
        SceUID fd = sceIoOpen("ux0:data/opensk/heartbeat.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (fd >= 0) {
            sceIoWrite(fd, msg, (SceSize)n);
            sceIoClose(fd);
        }
    }
    return 0;
}

/* Verification screenshots (front buffer, shot_NNNN.bmp) outside routes and the GPU matrix: at the frames in
 * ux0:data/opensk/shots.txt (up to 32 numbers, e.g. HUD checks with hud_demo.txt + intro.txt); in capture mode at 150 / 900 / 1800
 * without that file. Never by default: each stops the game for 0.4 s, and up to 1.5.1 every player had these three after each start.
 * scripts/vita_auto.sh downloads the images to a folder outside the repository. */
static u32 s_shot_frames[32] = {150, 900, 1800};
static u32 s_shot_count;
static void shots_load(void) {
    FILE *f = fopen("ux0:data/opensk/shots.txt", "r");
    if (!f) return;
    unsigned v;
    s_shot_count = 0;
    while (s_shot_count < 32 && fscanf(f, "%u", &v) == 1) s_shot_frames[s_shot_count++] = v;
    fclose(f);
    OSK_LOGI("shots.txt: %u screenshot frames", (unsigned)s_shot_count);
}
/* Route screenshot bursts: ux0:data/opensk/route_shots.txt = up to 64 recorded-frame indices of the running route (CSV
 * row numbers, osk_route_record_frame), saved as shot_<50000 + index>.bmp so vita_auto.sh downloads them with the other
 * shots. Fixed-step routes put the camera at the same place every run, so consecutive indices show frame-to-frame flicker
 * (the BMP write stalls the frame, which only gives streaming extra time). Meant for one-route runs (OSK_ROUTES_DIR). */
static u32 s_rshot_frames[64];
static u32 s_rshot_count;
static void route_shots_load(void) {
    FILE *f = fopen("ux0:data/opensk/route_shots.txt", "r");
    if (!f) return;
    unsigned v;
    while (s_rshot_count < 64 && fscanf(f, "%u", &v) == 1) s_rshot_frames[s_rshot_count++] = v;
    fclose(f);
    OSK_LOGI("route_shots.txt: %u route screenshot frames", (unsigned)s_rshot_count);
}
/* Route frame sequences: ux0:data/opensk/route_seq.txt = "DIV FIRST COUNT [ROUTE]": frames FIRST.. of the running route (or
 * only of the one named ROUTE's index, 0 = first), every one, at 1 / DIV size -> seq_<route>.raw (gfx/gfx_bench.h
 * gfx_seq_*). The game keeps its speed while they are taken; the file is written once the stretch is over. */
static struct { u32 div, first, count; int route, cur, prev_rf; u8 on; } s_seq;
static void route_seq_load(void) {
    FILE *f = fopen("ux0:data/opensk/route_seq.txt", "r");
    if (!f) return;
    s_seq.route = -1;
    if (fscanf(f, "%u %u %u %d", &s_seq.div, &s_seq.first, &s_seq.count, &s_seq.route) >= 3) {
        const int n = gfx_seq_init(s_seq.count, s_seq.div);
        if (n > 0) { s_seq.count = (u32)n; s_seq.on = 1; }
    }
    fclose(f);
    s_seq.cur = -1;
    s_seq.prev_rf = -1;
    OSK_LOGI("route_seq.txt: frames %u.. x %u at 1/%u%s", (unsigned)s_seq.first, (unsigned)s_seq.count, (unsigned)s_seq.div,
             s_seq.on ? "" : " (off)");
}
static void route_seq_frame(int rf) { /* rf = the recorded route frame just submitted, -1 none */
    if (!s_seq.on) return;
    if (rf >= 0 && s_seq.prev_rf < 0) s_seq.cur++; /* a route started */
    const int mine = s_seq.cur >= 0 && (s_seq.route < 0 || s_seq.route == s_seq.cur);
    if (mine && rf >= (int)s_seq.first && s_seq.prev_rf < (int)s_seq.first) gfx_seq_record(1);
    if (gfx_seq_count() && (rf < 0 || gfx_seq_count() >= s_seq.count)) {
        char path[96];
        snprintf(path, sizeof path, "ux0:data/opensk/seq_%d.raw", s_seq.cur);
        OSK_LOGI("route sequence %s: %d frames", path, gfx_seq_write(path));
    }
    s_seq.prev_rf = rf;
}
static int route_shot_due(int rf) {
    for (u32 i = 0; rf >= 0 && i < s_rshot_count; i++)
        if (s_rshot_frames[i] == (u32)rf) return 1;
    return 0;
}
static int shot_frame_due(u32 frame) {
    for (u32 i = 0; i < s_shot_count; i++) /* (none for players) */
        if (s_shot_frames[i] == frame) return 1;
    return 0;
}

/* An unattended run ends at the first failed read of the memory card: the Vita's system software gave up and restarted
 * twice on 2026-12-10 in runs that carried on after one. vita_auto.sh turns the status into a failed run. */
static void auto_storage_check(void) {
    if (!AUTO.auto_exit || !osk_file_read_errors()) return;
    FILE *f = fopen("ux0:data/opensk/run_done.txt", "wb");
    if (f) {
        fprintf(f, "build %s\nstatus storage_error\n", OSK_BUILD_ID);
        fclose(f);
    }
    OSK_LOGE("auto: the memory card could not be read (%u errors) -> run ended", (unsigned)osk_file_read_errors());
    osk_log_flush();
    sceKernelExitProcess(0);
}

static void auto_run_check(OskRouteState route, int gm) {
    auto_storage_check();
    const int tour = RM.tour || RM.tour_done; /* T-CHARGEN autoracemenu.txt */
    if (AUTO.done || !(AUTO.had_route || gm || tour || AUTO.intro || CAP.on || MD.on || app_script_state() || LS.on)) return;
    if (LS.on && !LS.done) return;
    if (MD.on && !MD.done) return;
    if (app_script_state() == 1) return;
    if (AUTO.intro && !AUTO.intro_done) return;
    /* capture mode is finished once streaming settled and the last screenshot frame has passed */
    if (CAP.on && (CAPT.n ? !CAPT.done : !(CAP.settled && g_wd_frame > s_shot_frames[s_shot_count ? s_shot_count - 1 : 0]))) return;
    if (route == OSK_ROUTE_FINISHED) AUTO.routes_done = 1;
    if (AUTO.had_route && !AUTO.routes_done) return;
    if (gm && !osk_gpu_matrix_done()) return;
    if (tour && !RM.tour_done) return;
    AUTO.done = 1;
    osk_prof_export_csv("ux0:data/opensk/frames.csv");
    osk_prof_export_json("ux0:data/opensk/frames.json");
    osk_mem_report();
    FILE *f = fopen("ux0:data/opensk/run_done.txt", "wb");
    if (f) {
        fprintf(f, "build %s\nstatus ok\nseconds %.1f\nroutes %d\nmatrix %d\nracemenu %d\nintro %d\ncapture %d\nmenus %d\nloadsave %d\n", OSK_BUILD_ID,
                (double)osk_time_us() * 1e-6, AUTO.had_route, gm, tour, AUTO.intro, CAP.on, MD.on, LS.on);
        fclose(f);
    }
    OSK_LOGI("auto: all benchmarks finished -> run_done.txt%s", AUTO.auto_exit ? ", exiting" : "");
    osk_log_flush();
    if (AUTO.auto_exit) sceKernelExitProcess(0);
}

/* T-HUD: the baked original HUD (hud.osk from `osk-hud bake`, optional). Kept in memory for the process lifetime;
 * its two images are copied to CDRAM once. Without the file (or with ux0:data/opensk/hud_rect.txt) the rect HUD
 * stays in use. T-HUD2: read from the pak folder (data_root.txt) first, then ux0:data/opensk/. */
static void hud_art_load(const char *pak_root) {
    FILE *t = fopen("ux0:data/opensk/hud_rect.txt", "r");
    if (t) {
        fclose(t);
        OSK_LOGI("hud: hud_rect.txt -> rect HUD");
        return;
    }
    OskFile f;
    char path[300];
    snprintf(path, sizeof path, "%shud.osk", pak_root ? pak_root : "ux0:data/opensk/");
    if (osk_file_open(&f, path) != OSK_OK) {
        snprintf(path, sizeof path, "ux0:data/opensk/hud.osk");
        if (osk_file_open(&f, path) != OSK_OK) {
            OSK_LOGI("hud: no hud.osk, rect HUD");
            return;
        }
    }
    u32 n = (u32)osk_file_size(&f);
    u8 *buf = n ? (u8 *)malloc(n) : NULL;
    const int read = buf && osk_file_read_at(&f, 0, buf, n) == (s64)n;
    if (read) osk_hud_mend_art(buf, n);
    if (!read || osk_hud_set_art(buf, n) != 0) {
        OSK_LOGW("hud: hud.osk invalid (%u bytes), rect HUD", (unsigned)n);
        osk_file_close(&f);
        free(buf);
        return;
    }
    osk_file_close(&f);
    const OskHudFile *h = (const OskHudFile *)buf;
    const OskHudImage *im = (const OskHudImage *)(buf + h->images_off);
    for (u32 i = 0; i < h->image_count && i < 4; i++) {
        /* issue #4: the glyph atlas bilinear too (a grown HUD's text, the subtitle shadow's half-pixel copies); a glyph
         * drawn at its size sits on whole pixels, where bilinear samples what point does */
        s_hud_img[i] = osk_gfx_ui_image(buf + im[i].data_off, im[i].width, im[i].height, im[i].format == OSK_HUD_IMG_A8,
                                        im[i].filter || im[i].format == OSK_HUD_IMG_A8);
        if (s_hud_img[i] <= 0) {
            OSK_LOGW("hud: image %u upload failed, rect HUD", (unsigned)i);
            osk_hud_set_art(NULL, 0);
            return;
        }
    }
    OSK_LOGI("hud: baked HUD %s %u bytes, %u sprites, %u fonts, %u kerning pairs", path, (unsigned)n,
             (unsigned)h->sprite_count, (unsigned)h->font_count, (unsigned)h->kern_count);
}

/* Optional menu atlas. Images upload once, independently of the HUD and race menu. */
static int s_menu_img[2];
static OskHudList s_menu_list;
static void menu_art_load(const char *root) {
    OskFile f;
    char path[300];
    snprintf(path, sizeof path, "%smenus.osk", root ? root : "ux0:data/opensk/");
    if (osk_file_open(&f, path) != OSK_OK) {
        snprintf(path, sizeof path, "ux0:data/opensk/menus.osk");
        if (osk_file_open(&f, path) != OSK_OK) { OSK_LOGI("menus: no menus.osk, rect fallback"); return; }
    }
    u64 size = osk_file_size(&f);
    u32 n = size <= 16u * 1024u * 1024u ? (u32)size : 0;
    u8 *buf = n ? malloc(n) : NULL;
    int ok = buf && osk_file_read_at(&f, 0, buf, n) == n;
    osk_file_close(&f);
    OskHudView view;
    if (!ok || osk_hud_view_init(&view, buf, n, 0) || view.hdr->image_count != 2) {
        OSK_LOGW("menus: invalid menus.osk, rect fallback"); free(buf); return;
    }
    for (u32 i = 0; i < 2; i++) {
        const OskHudImage *im = &view.images[i];
        s_menu_img[i] = osk_gfx_ui_image(buf + im->data_off, im->width, im->height,
                                       im->format == OSK_HUD_IMG_A8, im->filter);
        if (s_menu_img[i] <= 0) {
            OSK_LOGW("menus: image upload failed, rect fallback"); free(buf); return;
        }
    }
    osk_ui_set_art(buf, n); /* retain validated tables for the process lifetime */
    OSK_LOGI("menus: %s %u bytes, %u sprites, %u fonts, images uploaded once", path, n,
             view.hdr->sprite_count, view.hdr->font_count);
}
/* The original stops the world behind its menus: the first menu frame shows the world without any HUD, the next one takes a
 * copy of it and every later one draws only that copy (no world: the menu runs at 60 fps). */
static void backdrop_tick(int menu, const OskFrameView *v) {
    s_since_menu = menu ? 0 : s_since_menu < 1000 ? s_since_menu + 1 : s_since_menu;
    if (!menu) s_backdrop = 0, osk_gfx_backdrop_arm(0);
    else if (s_backdrop == 0) s_backdrop = 1, osk_gfx_backdrop_arm(1), osk_gfx_save_picture_want(); /* (grab ends that, once the frame is drawn) */
    else if (s_backdrop == 1) s_backdrop = osk_gfx_backdrop_grab(v->z_near, v->z_far) == 0 ? 2 : -1;
}
/* The quick menu, the journal with its system pages, Favorites and message boxes leave the world as it is; the others have it
 * softened and darker ('ISMTween', the game's default for menus). */
static int backdrop_soft(void) {
    switch (osk_ui_screen()) {
    case OSK_UI_NONE: case OSK_UI_PAUSE: case OSK_UI_SAVE: case OSK_UI_LOAD: case OSK_UI_JOURNAL: case OSK_UI_SETTINGS: case OSK_UI_CONFIRM_QUIT:
    case OSK_UI_TWEEN: case OSK_UI_FAVORITES: case OSK_UI_TUTORIAL: return 0;
    default: return 1;
    }
}
/* Skyrim's own interface movies (engine/ui/ui_swf.h) */
static void menu_room(void) { osk_res_drop_cached(); } /* the world's things nobody looks at: they come back from the card */
static int swf_image_up(const SwfImage *im) {
    osk_gfx_rt_sync(); /* a conversation starts over the running game */
    return im->fmt == 3 ? osk_gfx_ui_image_bc4(im->px, im->w, im->h) : im->fmt == 2 ? osk_gfx_ui_image_bc3(im->px, im->w, im->h) : osk_gfx_ui_image(im->px, im->w, im->h, im->fmt == 1, 1);
}
static void swf_quad(int image, const SwfQuad *q) { osk_gfx_ui_poly(image, q->x, q->y, q->u0, q->v0, q->u1, q->v1, q->rgba, q->add); }

static int s_under_local; /* UI image: the world map under the open local map */

static int menu_art_draw(const OskUiContext *ctx) {
    if (osk_ui_swf_draw()) return 1;
    if (!osk_ui_build_art(&s_menu_list, ctx)) return 0;
    for (u32 i = 0; i < s_menu_list.rect_count; i++) {
        const OskHudRect *r = &s_menu_list.rects[i];
        osk_gfx_rect(r->x, r->y, r->w, r->h, r->rgba);
    }
    for (u32 i = 0; i < s_menu_list.quad_count; i++) hud_quad(&s_menu_list.quads[i], s_menu_img, 0, 2);
    return 1;
}

static void autoui_load(void) {
    OskFile f;
    memset(&AT, 0, sizeof AT);
    AT.hold = 5.f;
    if (osk_file_open(&f, "ux0:data/opensk/autoui.txt") != OSK_OK) return;
    char buf[32] = {0};
    if (osk_file_read_at(&f, 0, buf, sizeof buf - 1) > 0) AT.hold = (f32)atof(buf) > 0 ? (f32)atof(buf) : 5.f;
    osk_file_close(&f);
    AT.on = 1;
    AT.next = 8.f; /* let the title settle */
    OSK_LOGI("autoui: menu tour, %.1f s per screen", (double)AT.hold);
}

static void autoui_frame(OskInput *in, f32 dt) {
    if (!AT.on || AT.step >= OSK_ARRAY_COUNT(k_tour)) return;
    AT.t += dt;
    in->ly = AT.ly;
    if (AT.t < AT.next) return;
    const AutoStep *s = &k_tour[AT.step++];
    in->pressed |= s->press;
    AT.ly = s->ly;
    if (s->label[0]) OSK_LOGI("autoui: %s (t=%.1f s)", s->label, (double)AT.t);
    const AutoStep *n = AT.step < OSK_ARRAY_COUNT(k_tour) ? &k_tour[AT.step] : NULL;
    AT.next = AT.t + (n ? n->wait * AT.hold : 0.f);
    if (n && n->wait < 1.f && n->wait > 0.f) AT.next = AT.t + n->wait; /* navigation taps: fixed delay */
}

static int s_rt_want = 1; /* T-RT */

#include "package_menu.inc.h"
int main(void) {
    if (osk_platform_init() != OSK_OK) return 1;
    osk_log_set_file("ux0:data/opensk/log.txt");
    { /* T-P3: log file writes on a writer thread (a synchronous 16 KB flush cost 12-16 ms on HARDWARE run 2);
       * ux0:data/opensk/log_sync restores synchronous writes for A/B */
        FILE *ls = fopen("ux0:data/opensk/log_sync", "rb");
        if (ls) fclose(ls);
        else osk_log_set_async(1);
    }
    OSK_LOGI("OpenSK Vita starting");
    osk_file_list_begin("ux0:data/opensk/"); /* until the title is there */
    env_load();
    if (file_present("ux0:data/opensk/dragon_trace.txt")) setenv("OSK_DRAGON_TRACE", "1", 1); /* for scripts/dragon_trace.py */
    osk_usb_link_start();
    { /* clocks + device state logged so HARDWARE runs taken at different times are comparable */
        OskResult cr = osk_platform_set_clocks(444, 222, 222);
        OskClocks ck;
        osk_platform_get_clocks(&ck);
        OSK_LOGI("platform: clocks set %s: arm %d bus %d gpu %d xbar %d MHz; battery %d%% charging %d temp_raw %d",
                 cr == OSK_OK ? "ok" : "FAILED", ck.cpu_mhz, ck.bus_mhz, ck.gpu_mhz, ck.gpu_xbar_mhz, ck.batt_pct,
                 ck.charging, ck.batt_temp_raw);
    }
    if (!file_present("ux0:data/opensk/data_root.txt")) osk_app_read_ahead(osk_data_root());

    u32 film = boot_film(); /* plays from here on, while the game loads */

    /* T-M3 quality profile: ux0:data/opensk/quality.txt ("m1" | "m2" | "m3" [key=value ...]); absent = m3:
     * 60 fps is the shipped setting (m1, 30 fps, only when asked for) */
    {
        char qt[256] = {0};
        FILE *qf = fopen("ux0:data/opensk/quality.txt", "r");
        if (qf) {
            size_t n = fread(qt, 1, sizeof qt - 1, qf);
            qt[n] = 0;
            fclose(qf);
        }
        osk_quality_parse(&Q, qf ? qt : "m3");
        { /* Runtime A/B draw-distance multiplier: ux0:data/opensk/drawdist.txt, default 1, up to 10. */
            f32 dd = 1.f;
            FILE *df = fopen("ux0:data/opensk/drawdist.txt", "r");
            if (df) {
                char dt[32] = {0};
                size_t dn = fread(dt, 1, sizeof dt - 1, df);
                dt[dn] = 0;
                fclose(df);
                osk_quality_parse_drawdist(dt, &dd);
            }
            osk_quality_apply_drawdist(&Q, dd);
            s_q_own = qf || df;
        }
        osk_quality_log(&Q, qf ? "quality.txt" : "default");
    }
    { /* T-CPU60 job workers (INTERFACES.md "T-CPU60"): ux0:data/opensk/jobs.txt = "<workers> [nopin]", default "2".
       * Workers run on cores 1 / 2 (submit prep, actor animation); with workers the game thread is pinned to core 0 so
       * it never shares a core with one ("nopin" leaves its affinity alone). "0" = everything on the game thread. */
        u32 workers = 2;
        int pin = 1;
        char jt[32] = {0};
        FILE *jf = fopen("ux0:data/opensk/jobs.txt", "r");
        if (jf) {
            size_t n = fread(jt, 1, sizeof jt - 1, jf);
            jt[n] = 0;
            fclose(jf);
            if (jt[0] >= '0' && jt[0] <= '9') workers = (u32)strtoul(jt, NULL, 10);
            if (strstr(jt, "nopin")) pin = 0;
        }
        { /* T-RT: drawing on its own thread (core 1; render_thread.txt "0" = off); the job workers then float on cores 1 + 2 */
            FILE *rf = fopen("ux0:data/opensk/render_thread.txt", "r");
            if (rf) { s_rt_want = fgetc(rf) == '1'; fclose(rf); }
            if (s_rt_want) g_osk_jobs_cores = OSK_CORE_1 | OSK_CORE_2;
        }
        int core0 = osk_thread_current_core(), prev = -1;
        if (workers && pin) prev = osk_thread_set_current_cores(OSK_CORE_0);
        OskResult jr = workers ? osk_jobs_init(workers) : OSK_OK;
        OSK_LOGI("T-CPU60: %u job workers%s%s; game thread on core %d%s (affinity was 0x%x)", (unsigned)osk_jobs_worker_count(),
                 jr != OSK_OK ? " (init FAILED)" : "", jf ? " (jobs.txt)" : "", core0,
                 workers && pin ? (prev >= 0 ? ", pinned to core 0" : ", pin FAILED") : "", (unsigned)(prev < 0 ? 0 : prev));
    }
    OskGfxConfig gc = {0};
    osk_quality_gfx(&Q, &gc);
    gc.main_gpu_bytes = 96u << 20; /* some 130 MB of main memory are free (the Visuals mode uses the 64 more) */
    gc.clear_rgba = 0xFFCCB39Eu; /* sky-ish until the sky pass lands */
    gc.log_fn = gfx_log;
    gc.boot_cdram_bytes = film;
    if (osk_gfx_init(&gc) != OSK_OK) {
        OSK_LOGE("gfx init failed");
        osk_log_flush();
        return 1;
    }

    if (!boot_skip_title() && om_catalogue(NULL) && om_menu_present()) {
        if (film) {
            osk_boot_film_wait(0);
            osk_gfx_boot_over(osk_boot_film_free);
            film=0;
        }
        om_choose();
    }
    if (s_rt_want) OSK_LOGI("T-RT: render thread %s", osk_gfx_rt_start(OSK_CORE_1, -8) ? "started on core 1" : "FAILED");

    OskAppConfig ac;
    osk_app_default_config(&ac);
    ac.gpu = osk_gfx_gpu_api();
    ac.data_root = osk_data_root();
    {
        FILE *sf = fopen("ux0:data/opensk/stats_log.txt", "r");
        if (sf) { g_osk_stats_period = 300; fclose(sf); }
    }
    { /* T-WORLD: ux0:data/opensk/data_root.txt = another pak folder, e.g. "ux0:data/opensk_full/" for the whole-game
       * data set (scripts/build_data_full.sh), so the slice paks in ux0:data/opensk stay untouched. Routes, the GPU
       * matrix, logs and the main_vita triggers stay in ux0:data/opensk; app-level triggers (autodoor/autoloot/
       * autocombat.txt) are read from the pak folder. */
        static char root[256];
        FILE *rf = fopen("ux0:data/opensk/data_root.txt", "r");
        if (rf) {
            if (fgets(root, sizeof root - 1, rf)) {
                size_t n = strcspn(root, "\r\n \t");
                root[n] = 0;
                if (n && root[n - 1] != '/') { root[n] = '/'; root[n + 1] = 0; }
                if (n) ac.data_root = root;
            }
            fclose(rf);
            OSK_LOGI("app: pak folder %s (data_root.txt)", ac.data_root);
        }
    }
    { /* (a save or a log that will not go onto a full card is told apart by this) */
        uint64_t size = 0, left = 0;
        if (sceAppMgrGetDevInfo("ux0:", &size, &left) >= 0) OSK_LOGI("boot: the card has %u of %u MB free", (unsigned)(left >> 20), (unsigned)(size >> 20));
    }
    /* E5: residency budgets from the renderer's real GPU pools (the fixed 48 + 64 + 6 MB defaults exceeded them) */
    osk_gfx_suggest_budgets(&ac.budget_mesh_mb, &ac.budget_texture_mb, &ac.budget_terrain_mb);
    ac.budget_spare_mb = osk_gfx_spare_mb();
    { /* T-E6: LOD switch distances (cells) for hardware A/B, e.g. "5 8 32"; T-L1: optional 4th = LOD radius (cells) */
        FILE *lf = fopen("ux0:data/opensk/lod_switch_cells.txt", "r");
        if (lf) {
            if (fscanf(lf, "%f %f %f %f", &ac.lod_switch_cells[0], &ac.lod_switch_cells[1], &ac.lod_switch_cells[2],
                       &ac.lod_radius_cells) < 3)
                ac.lod_switch_cells[0] = ac.lod_switch_cells[1] = ac.lod_switch_cells[2] = ac.lod_radius_cells = 0.0f;
            fclose(lf);
        }
    }
    osk_app_apply_quality(&ac, &Q); /* T-M3: after lod_switch_cells.txt (the file wins) */
    osk_route_set_quality(Q.name, Q.frame_budget_ms, Q.frame_dt);
    { /* T-O1: occlusion culling is opt-in (needs occluders.osk from osk-occluders) */
        FILE *of = fopen("ux0:data/opensk/occlusion.txt", "r");
        if (of) ac.occlusion_on = 1, fclose(of);
    }
    osk_ui_letters_load(ac.data_root, swf_image_up);
    hud_art_load(ac.data_root);
    rm_art_load(ac.data_root); /* T-CHARGEN */
    if (osk_app_init(&ac) != OSK_OK) {
        OSK_LOGE("app init failed (are the paks in %s?)", ac.data_root);
        if (film) osk_boot_film_wait(1), osk_gfx_boot_over(osk_boot_film_free);
        for (int i = 0; i < 300; i++) {
            osk_gfx_begin_frame();
            osk_gfx_debug_text(16, 16, 0xff4040ffu, "OpenSK: app init failed - copy paks to %s", ac.data_root);
            osk_gfx_end_frame();
        }
        osk_pak_ahead_end();
        osk_log_flush();
        return 1;
    }
    osk_pak_ahead_end();
    osk_gfx_set_actor_lod(osk_app_actor_lod_px()); /* T-ACTORLOD */
    { /* T-SNOW: the ramps of the projected-snow table (0 = no snow.osk, or snow.txt 0) */
        u32 nr = 0;
        const f32 (*ramps)[4] = osk_world_snow_ramps(&nr);
        osk_gfx_set_snow(ramps, nr);
    }
    FILE *svf = fopen("ux0:data/opensk/sunverts.txt", "r"); /* legacy opt-in: 1 = on (default OFF) */
    const int sv_on = svf && fgetc(svf) == '1';
    if (svf) fclose(svf);
    if (sv_on) { /* legacy precomputed per-vertex shade (sunverts.osk) */
        static const OskWorldSunVertsGpu k_sun = {osk_gfx_sunverts_alloc, osk_gfx_sunverts_write, osk_gfx_sunverts_free};
        osk_gfx_sunverts_prewarm();
        osk_world_set_sunverts_gpu(&k_sun);
    }
    { /* T-EFFECT2 */
        u32 ne = 0;
        const struct OskEffPal *fits = osk_app_effect_palettes(&ne);
        osk_gfx_set_effect_palettes(fits, ne);
    }
    { /* T-SKY: Skyrim cloud layers on the clouds.nif shapes (sky.osk); absent = planar fallback */
        u32 sky_size = 0;
        const void *sky = osk_app_sky_cloud_mesh(&sky_size);
        if (sky) osk_gfx_set_sky_cloud_mesh(sky, sky_size);
        sky = osk_app_sky_star_mesh(&sky_size); /* stars and moons (stars.osk) */
        if (sky) osk_gfx_set_sky_star_mesh(sky, sky_size);
    }

    /* ---- session: saves, settings, menus, New Game snapshot ---- */
    memset(&S, 0, sizeof S);
    S.pending_slot = -1;
    S.newgame = (u8 *)malloc(IMG_CAP);
    osk_app_saves_init(NULL, IMG_CAP, map_extra, NULL);
    osk_app_set_save_now(save_now);
    osk_app_saves_picture(&(OskAppSavesPicture){osk_gfx_save_picture_want, save_picture});
    osk_ui_init();
    osk_ui_settings_from_ini(osk_settings_ini());
    osk_ui_set_notice(osk_app_message);
    menu_art_load(ac.data_root);
    static const OskUiSwfHost swf_host = {swf_image_up, osk_gfx_ui_image_free, swf_quad, osk_app_ui_sound, osk_app_item_sound, osk_app_ui_sound_loop, menu_room};
    osk_ui_swf_init(ac.data_root, &swf_host);
    osk_ui_map_load(ac.data_root);
    {
        const OskUiItemListener il = {ui_item_acquired, NULL, ui_item_stored};
        osk_ui_set_item_listener(&il);
    }
    if (osk_save_io_init(file_present("ux0:data/opensk/autoexit.txt") ? SAVE_DIR_TEST : SAVE_DIR, IMG_CAP) != OSK_OK) OSK_LOGE("save: worker init failed");
    {
        char path[256];
        snprintf(path, sizeof path, "%ssettings.oss", SAVE_DIR);
        u32 cap;
        u8 *img = osk_app_saves_image(&cap);
        s64 n = img ? osk_save_read_file(path, img, cap) : -1; /* load time: small sync read */
        if (n > 0 && osk_ui_settings_from_image(img, (u32)n)) OSK_LOGI("save: settings loaded");
        apply_settings();
    }
    {
        OskSaveMeta m;
        memset(&m, 0, sizeof m);
        m.label = "NEW GAME";
        m.flags = OSK_SAVEF_NEW_GAME;
        u64 t0 = osk_time_us();
        S.newgame_size = S.newgame ? osk_app_save_state(S.newgame, IMG_CAP, &m, NULL, NULL) : 0;
        OSK_LOGI("save: new-game snapshot %u bytes in %u us", (unsigned)S.newgame_size, (unsigned)(osk_time_us() - t0));
        u8 *fit = S.newgame_size ? (u8 *)realloc(S.newgame, S.newgame_size) : NULL; /* the rest of the 4 MB goes back */
        if (fit) S.newgame = fit;
    }
    osk_save_io_scan();
    if (!boot_skip_title()) {
        osk_ui_open(OSK_UI_TITLE);
        osk_app_pause(1);
    }
    const int menus_demo = file_present("ux0:data/opensk/menus_demo.txt");
    MD.on = menus_demo;
    if (!menus_demo) autoui_load();
    if (app_script_open("ux0:data/opensk/script.txt", script_other)) OSK_LOGI("script.txt: a scripted player");
    else osk_ui_help_enable(1);
    if (!menus_demo) capture_load();
    {
        char old[320];
        static const char *const ok[] = {"Ok"};
        if (!osk_data_check(osk_data_root(), old, sizeof old) && osk_ui_screen() == OSK_UI_TITLE) {
            osk_ui_box_enable(1); /* the frame loop allows boxes from its first frame on */
            osk_ui_box(old, ok, 1, NULL, NULL);
        }
    }
    if (!menus_demo && file_present("ux0:data/opensk/autoracemenu.txt")) { /* T-CHARGEN tour (emulator / hardware captures) */
        RM.tour = 1;
        FILE *tf = fopen("ux0:data/opensk/autoracemenu.txt", "r");
        char tw[16] = {0};
        if (tf && fscanf(tf, "%15s", tw) == 1 && !strcmp(tw, "khajiit")) s_rm_tour = k_rm_tour_beast, s_rm_tour_n = OSK_ARRAY_COUNT(k_rm_tour_beast);
        if (tf) fclose(tf);
        osk_app_request_race_menu(1);
        OSK_LOGI("racemenu: autoracemenu.txt -> scripted tour");
    }
    s_shot_count = CAP.on ? 3u : 0u;
    shots_load();
    route_shots_load();
    route_seq_load();
    const int gm = menus_demo ? 0 : osk_gpu_matrix_init(); /* E5 GPU attribution matrix (gpu_matrix.txt): runs after any routes */
    loadsave_init();
    const int intro_test = s_intro_test = !menus_demo && file_present("ux0:data/opensk/intro.txt");
    if (intro_test) { /* T-NEWGAME test hook: boot straight into New Game (MQ101 intro), race menu auto-accepted */
        osk_file_mark_game_thread();
        FILE *t = fopen("ux0:data/opensk/intro.txt", "r");
        float secs = 0.f;
        char opts[128] = "";
        if (t) {
            if (fgets(opts, sizeof opts, t)) {
                if (sscanf(opts, "%f", &secs) != 1) secs = 0.f;
                if (strstr(opts, "stop_keep")) AUTO.intro_stop_keep = 1;
                if (strstr(opts, "save_keep")) AUTO.intro_save_keep = 1;
                if (strstr(opts, "load_keep")) AUTO.intro_load_keep = 1;
                if (strstr(opts, "to_road")) AUTO.intro_to_road = 1;
                if (strstr(opts, "save_exit")) AUTO.intro_save_exit = 1;
                if (strstr(opts, "load_exit")) AUTO.intro_load_exit = 1;
            }
            fclose(t);
        }
        AUTO.intro = 1;
        AUTO.intro_s = secs >= 10.f ? secs : 600.f;
        AUTO.intro_load_ready = !AUTO.intro_load_keep && !AUTO.intro_load_exit;
        OSK_LOGI("intro: intro.txt -> New Game, finished after %.0f s (stop_keep=%d save_keep=%d load_keep=%d to_road=%d save_exit=%d load_exit=%d)",
                 (double)AUTO.intro_s, AUTO.intro_stop_keep, AUTO.intro_save_keep, AUTO.intro_load_keep,
                 AUTO.intro_to_road, AUTO.intro_save_exit, AUTO.intro_load_exit);
        osk_app_new_game(1);
        u32 cap;
        u8 *img = osk_app_saves_image(&cap);
        if ((AUTO.intro_load_keep || AUTO.intro_load_exit) && img) {
            const char *sfile = AUTO.intro_load_exit ? SAVE_DIR_TEST "intro_exit.oss" : SAVE_DIR_TEST "intro_keep.oss";
            s64 n = osk_save_read_file(sfile, img, cap);
            if (n > 0 && apply_image(img, (u32)n, AUTO.intro_load_exit ? "INTRO_EXIT" : "INTRO_KEEP"))
                OSK_LOGI("intro: loaded %s (%u bytes)", sfile, (unsigned)n);
            else {
                OSK_LOGW("intro: failed to load %s (n=%d)", sfile, (int)n);
                AUTO.intro_load_ready = 1;
            }
        }
        ip_init();
        if ((t = fopen("ux0:data/opensk/bot.txt", "r"))) { /* "1", or "2" with Ralof; then where he waits: "2 x y range seconds" */
            char say[96] = "";
            if (fgets(say, sizeof say, t)) {
                if (say[0] == '2') setenv("OSK_BOT", "2", 1);
                if (say[0] == 'm' && say[1] == 'q') setenv("OSK_BOT", "mq", 1), s_mq_run = 1; /* the whole main quest */
                if (strchr(say, ' ')) setenv("OSK_BOT_HOLD", strchr(say, ' ') + 1, 1);
            }
            fclose(t);
            osk_app_set_bot(1); /* the test player follows the quest */
            die_init();
            if ((t = fopen("ux0:data/opensk/ffwd.txt", "r"))) {
                unsigned n = 0;
                if (fscanf(t, "%u", &n) == 1 && n > 1u) s_ffwd = n < 32u ? n : 32u;
                fclose(t);
                OSK_LOGI("ffwd.txt: %u steps of game a picture (frame times mean nothing)", (unsigned)s_ffwd);
            }
        }
        if ((t = fopen("ux0:data/opensk/watch.txt", "r"))) { /* "32DB7 5": a picture of that actor every 5 seconds */
            unsigned ref = 0;
            float every = 5.f;
            if (fscanf(t, "%x %f", &ref, &every) >= 1) osk_app_watch(ref, every);
            fclose(t);
            OSK_LOGI("watch.txt: %08x every %.1f s", ref, (double)every);
        }
        S.played = 1;
        if ((t = fopen("ux0:data/opensk/loadsave.txt", "r"))) { /* "MQ105.sav": that osk-sim save (vita_usb --upload) instead */
            char name[96] = "";
            if (fscanf(t, "%95s", name) == 1) load_test_save(name);
            fclose(t);
        }
    }
    int menu_tour = 0, menu_tour_step = -1;
    if (menus_demo) {
        char mode[24] = {0};
        FILE *mf = fopen("ux0:data/opensk/menus_demo.txt", "r");
        if (mf) { (void)fscanf(mf, "%23s", mode); fclose(mf); }
        OskUiScreen screen = OSK_UI_TITLE;
        if (!strcmp(mode, "system") || !strcmp(mode, "tour")) screen = OSK_UI_PAUSE;
        else if (!strcmp(mode, "save")) screen = OSK_UI_SAVE;
        else if (!strcmp(mode, "load")) screen = OSK_UI_LOAD;
        else if (!strcmp(mode, "settings")) screen = OSK_UI_SETTINGS;
        else if (!strcmp(mode, "tween") || !strcmp(mode, "tween-tour")) screen = OSK_UI_TWEEN;
        else if (!strcmp(mode, "skills")) screen = OSK_UI_SKILLS;
        else if (!strcmp(mode, "map") || !strcmp(mode, "map-all")) screen = OSK_UI_MAP; /* T-GLITCH3 */
        menu_tour = !strcmp(mode, "tour") ? 1 : !strcmp(mode, "tween-tour") ? 2 : 0;
        osk_ui_open(OSK_UI_PAUSE); /* in-game back/START semantics for system captures */
        osk_ui_open(screen);
        if (!strcmp(mode, "map-all")) osk_ui_map_show_all(1);
        osk_app_pause(1);
        OSK_LOGI("menus demo: %s", mode);
    }
    f32 race_open_s = 0.f;
    AUTO.had_route = !menus_demo && file_present("ux0:data/opensk/route.txt");
    AUTO.auto_exit = file_present("ux0:data/opensk/autoexit.txt");
    osk_platform_keep_awake();
    if (AUTO.auto_exit && !osk_thread_create("osk_watchdog", watchdog_fn, NULL, OSK_PRIO_HIGH, OSK_CORE_ALL, 0))
        OSK_LOGW("auto: watchdog thread not started");
    if (AUTO.auto_exit && !osk_thread_create("osk_heartbeat", heartbeat_fn, NULL, OSK_PRIO_LOW, OSK_CORE_ALL, 0))
        OSK_LOGW("auto: heartbeat thread not started");
    u32 gfx_dbg = 0, app_hidden = 0;
    { /* gfx_dbg_flags.txt: OSK_GFX_DBG_* (hex) for the whole run, e.g. 8 = skinned meshes off (route A/B isolation) */
        FILE *df = fopen("ux0:data/opensk/gfx_dbg_flags.txt", "r");
        if (df) {
            char b[32] = {0};
            if (fgets(b, sizeof b, df)) {
                u32 fl = (u32)strtoul(b, NULL, 16);
                gfx_dbg = fl;
                osk_gfx_set_debug(fl);
                OSK_LOGI("auto: gfx_dbg_flags.txt %08x", (unsigned)fl);
            }
            fclose(df);
        }
    }
    if (file_present("ux0:data/opensk/mute.txt")) {
        osk_audio_set_master_volume(0.f);
        OSK_LOGI("auto: mute.txt present, master volume 0");
    }
    remove("ux0:data/opensk/run_done.txt");
    auto_storage_check();

    if (film) { /* loaded: the title comes when the film is over */
        OskInput held;
        osk_boot_film_wait(0);
        osk_gfx_boot_over(osk_boot_film_free);
        osk_input_poll(&held); /* the button that ended it is none for the menu */
    }
    int free_cam = 0;
    u64 last = osk_time_us();
    const u64 menu_tour_start = last;
    u32 frame = 0;
    const OskAppFrame *F = NULL;
    OskUiContext ctx;
    memset(&ctx, 0, sizeof ctx);
    unsigned dialogue_demo_ref = 0;
    {
        FILE *df = fopen("ux0:data/opensk/dialogue_demo.txt", "r");
        if (df) { if (fscanf(df, "%x", &dialogue_demo_ref) != 1) dialogue_demo_ref = 0; fclose(df); }
    }
    for (;;) {
        u64 now = osk_time_us();
        const u32 raw_us = (u32)(now - last);
        const f32 raw_ms = (f32)raw_us * 1e-3f;
        f32 dt = raw_ms * 1e-3f;
        last = now;
        { /* T-M3 40 fps pacing: flips alternate 33.3 / 16.7 ms, so the measured frame time alternates too (shifted by
           * the display queue depth); the 2-frame mean keeps the simulation's steps even (25 ms when on cadence) */
            static f32 prev_dt = 0.f;
            if (Q.pacing == OSK_QUALITY_PACING_40 && prev_dt > 0.f && dt < 0.1f) {
                const f32 raw = dt;
                dt = 0.5f * (dt + prev_dt);
                prev_dt = raw;
            } else {
                prev_dt = dt;
            }
            /* 60 fps: frames reach the panel at whole vblanks whatever the loop's jitter (a 22 ms frame followed by a
             * 12 ms one is shown as two 16.7 ms frames), so the world steps by whole vblanks too; the remainder carries
             * over, so game time never drifts from real time */
            static f32 carry = 0.f;
            if (Q.pacing != OSK_QUALITY_PACING_40 && dt < 0.1f) {
                const f32 vb = 1.f / 59.94f;
                f32 n = floorf((dt + carry) / vb + 0.5f);
                if (n < 1.f) n = 1.f;
                carry += dt - n * vb;
                if (carry < -vb) carry = -vb; /* panel faster than 60 Hz measured: cannot happen for long */
                dt = n * vb;
            } else {
                carry = 0.f;
            }
        }

        if (s_ffwd) dt = 1.f / 30.f;
        if (frame == 2) osk_file_list_end(); /* the first pictures ask for the last switches */

        /* T-RT: menus, loading and captures use gfx / the world outside osk_app_frame: serial frames
         * (RaceMenu only reads/writes CPU UI state in rm_frame and syncs via osk_gfx_rt_record before rm_draw). */
        if (osk_gfx_rt_on() && ((osk_ui_active() && !osk_ui_live()) || osk_app_magic_menu_open() || gm ||
                                CAP.on || S.pending_slot >= 0 || (F && F->transition != OSK_APP_TRANSITION_NONE)))
            osk_gfx_rt_sync();

        OskInput in;
        osk_input_poll(&in);
        int ip_in_play = 0, ip_mq101 = 0, ip_mq101da = 0, ip_mq102 = 0;
        if (intro_test) { /* placeholder race menu: accept after 5 s; record cutscene & post-cutscene frametimes */
            const OskAppRaceMenu *rm = osk_app_race_menu();
            race_open_s = rm && rm->open ? race_open_s + dt : 0.f;
            if (race_open_s > 5.f) osk_app_race_menu_accept();
            if (!AUTO.intro_load_ready && F && F->transition == OSK_APP_TRANSITION_NONE &&
                ((AUTO.intro_load_keep && F->interior && F->location_form == 0x0005DE24u) ||
                 (AUTO.intro_load_exit && !F->interior))) {
                AUTO.intro_load_ready = 1;
                s_ip_t0_us = osk_time_us();
                OSK_LOGI("intro: %s ready at frame %u", AUTO.intro_load_exit ? "load_exit" : "load_keep", (unsigned)frame);
            }
            if (AUTO.intro_load_ready) AUTO.intro_t += dt > 0.1f ? 0.1f : dt;
            if (osk_quest_app_sys()) {
                ip_mq101 = osk_quest_get_stage(osk_quest_app_sys(), 0x0003372Bu);
                ip_mq101da = osk_quest_get_stage(osk_quest_app_sys(), 0x000D0593u);
                ip_mq102 = osk_quest_get_stage(osk_quest_app_sys(), 0x0004E50Du);
                ip_in_play = AUTO.intro_load_ready && frame > 30u && !RM.open && (!rm || !rm->open) &&
                             (!F || F->transition == OSK_APP_TRANSITION_NONE);
                if (ip_in_play) ib_add(ip_mq101 >= 75 ? &s_ib_post : &s_ib_cut, raw_ms);
                const int mq = osk_app_mq_state();
                if (mq) {
                    const char *q = osk_app_mq_quest();
                    if (strcmp(q, s_ib_mq_name)) {
                        char tag[40];
                        snprintf(tag, sizeof tag, "mq %s", s_ib_mq_name[0] ? s_ib_mq_name : "start");
                        ib_dump(tag, &s_ib_mq);
                        memset(&s_ib_mq, 0, sizeof s_ib_mq);
                        snprintf(s_ib_mq_name, sizeof s_ib_mq_name, "%s", q);
                    }
                    if (ip_in_play) ib_add(&s_ib_mq, raw_ms), ib_add(&s_ib_win, raw_ms);
                    if (s_ib_win.frames >= 600u) {
                        char tag[40];
                        snprintf(tag, sizeof tag, "mqwin %s", q);
                        ib_dump(tag, &s_ib_win);
                        memset(&s_ib_win, 0, sizeof s_ib_win);
                    }
                }
                if (AUTO.intro_stop_keep && F && F->interior && F->location_form == 0x0005DE24u &&
                    F->transition == OSK_APP_TRANSITION_NONE)
                    AUTO.intro_keep_t += dt > 0.1f ? 0.1f : dt;
                if (AUTO.intro_to_road && F && !F->interior && F->transition == OSK_APP_TRANSITION_NONE && ip_mq102 >= 10)
                    AUTO.intro_exit_t += dt > 0.1f ? 0.1f : dt;
                const int road_reached = AUTO.intro_to_road && F && !F->interior && ip_mq102 >= 10 &&
                                         (F->player_pos[1] > -68000.f || ip_mq102 >= 20 || AUTO.intro_exit_t >= 90.f);
                /* the main-quest run (bot.txt "mq") ends with the main quest or intro_s, not with MQ101/MQ102 */
                const int mq_stop = mq == 2 || (!mq && !s_mq_run && (AUTO.intro_to_road ? road_reached : (ip_mq101 >= 1000 || ip_mq102 >= 10)));
                if (!AUTO.intro_done && AUTO.intro_load_ready &&
                    (AUTO.intro_t >= AUTO.intro_s || mq_stop ||
                     (AUTO.intro_stop_keep && AUTO.intro_keep_t >= 15.f))) {
                    if (mq) ib_dump("mq total-last", &s_ib_mq);
                    AUTO.intro_done = 1;
                    OSK_LOGI("intro: done after %.0f s, frame %u MQ101 stage %d MQ102 stage %d pos (%.0f %.0f %.0f)",
                             (double)AUTO.intro_t, (unsigned)frame, ip_mq101, ip_mq102,
                             F ? (double)F->player_pos[0] : 0.0, F ? (double)F->player_pos[1] : 0.0,
                             F ? (double)F->player_pos[2] : 0.0);
                    ib_dump("cutscene", &s_ib_cut);
                    ib_dump("post_cutscene", &s_ib_post);
                    ip_export_csv();
                    ib_write_json(ip_mq101, ip_mq102, AUTO.intro_t);
                    if (AUTO.intro_save_keep || AUTO.intro_save_exit) {
                        osk_gfx_rt_sync();
                        const char *sfile = AUTO.intro_save_exit ? SAVE_DIR_TEST "intro_exit.oss" : SAVE_DIR_TEST "intro_keep.oss";
                        OskSaveMeta sm;
                        memset(&sm, 0, sizeof sm);
                        sm.label = AUTO.intro_save_exit ? "INTRO_EXIT" : "INTRO_KEEP";
                        sm.name = "Prisoner";
                        sm.race = 0x13746u;
                        sm.level = 1;
                        u32 sn = osk_app_saves_put(&sm);
                        if (sn) {
                            FILE *sfp = fopen(sfile, "wb");
                            if (sfp) {
                                fwrite(osk_app_saves_image(NULL), 1, sn, sfp);
                                fclose(sfp);
                                OSK_LOGI("intro: saved %s (%u bytes)", sfile, (unsigned)sn);
                            }
                        }
                    }
                }
                if (frame % 600u == 0) {
                    OSK_LOGI("intro: frame %u MQ101 stage %d MQ101DA %d MQ102 stage %d cell %08x", (unsigned)frame,
                             ip_mq101, ip_mq101da, ip_mq102, (unsigned)(F && F->interior ? F->location_form : 0u));
                    ib_dump(ip_mq101 >= 75 ? "post_cutscene" : "cutscene", ip_mq101 >= 75 ? &s_ib_post : &s_ib_cut);
                }
            }
        }
        /* G1 combat captures (autocombat.txt) own the input: benchmark routes are skipped for that run */
        OskRouteState route = menus_demo || osk_app_combat_info()->autoplay ? OSK_ROUTE_OFF : osk_route_tick(F, &in, &dt);
        if (menus_demo && osk_time_us() - menu_tour_start >= 32000000u) MD.done = 1;
        if (menu_tour) {
            static const OskUiScreen system[] = {OSK_UI_PAUSE, OSK_UI_SAVE, OSK_UI_LOAD, OSK_UI_SETTINGS};
            static const OskUiScreen tween[] = {OSK_UI_TWEEN, OSK_UI_SKILLS, OSK_UI_TWEEN, OSK_UI_MAP};
            const OskUiScreen *screens = menu_tour == 2 ? tween : system;
            int step = (int)((osk_time_us() - menu_tour_start) / 8000000u) % OSK_ARRAY_COUNT(system);
            if (step != menu_tour_step) {
                osk_ui_open(screens[step]); menu_tour_step = step;
                if (menu_tour == 2 && step == 2) {
                    OskInput pick = {0}; pick.pressed = OSK_BTN_RIGHT;
                    (void)osk_ui_update(&pick, &ctx, 0.f);
                }
                OSK_LOGI("menus demo: screen %d", screens[step]);
            }
        }
        /* opt-in demos (autoui.txt / dialogue_demo.txt) never inject input into a benchmark route (T-P2) */
        int route_owns_input = route == OSK_ROUTE_RUNNING;
        if (!route_owns_input && !osk_app_combat_info()->autoplay) autoui_frame(&in, dt > 0.1f ? 0.1f : dt); /* M1: not in combat/magic captures */
        if (!route_owns_input) app_script_frame(F, dt > 0.1f ? 0.1f : dt), app_script_input(&in);
        if (gm && route != OSK_ROUTE_RUNNING) osk_gpu_matrix_pre(F, &in, &dt); /* E5: pose, frozen dt, no input */
        const int quiet = (CAP.on && !CAP.play) || osk_gpu_matrix_running();                  /* no HUD / prompts / subtitles */
        if (CAP.on) { /* pinned camera, no input, held time of day */
            capture_travel(F);
            capture_tour_height(F);
            memset(&in, 0, sizeof in);
            if (!CAP.play) osk_app_set_camera(CAP.pos, CAP.yaw, CAP.pitch);
            osk_app_set_time(CAP.hour);
        }
        handle_io();
        osk_ui_tick_status(dt > 0.1f ? 0.1f : dt);
        const OskAppSavesFrame sf = {&ctx, dt, F ? (int)F->transition : OSK_APP_TRANSITION_NONE, S.pending_slot >= 0,
                                     route_owns_input || quiet || CAP.on || !S.played || !F};
        osk_app_saves_frame(&sf);
        if (!route_owns_input && (in.buttons & OSK_BTN_L) && (in.buttons & OSK_BTN_R) && (in.pressed & OSK_BTN_SELECT)) {
            osk_console_toggle();
            osk_app_pause(osk_console_is_open());
            in.pressed &= ~(u32)OSK_BTN_SELECT;
        }
        if (osk_console_is_open()) {
            osk_console_update(&in, dt > 0.1f ? 0.1f : dt);
            memset(&in, 0, sizeof in);
            int slot = 0;
            const int sys = osk_app_take_system_request(&slot);
            if (sys == OSK_APP_SYS_QUIT) sceKernelExitProcess(0);
            if (sys == OSK_APP_SYS_LOAD) {
                osk_console_open(0);
                osk_app_pause(0);
                start_load(slot);
            }
        }
        death_frame(route_owns_input || CAP.on || osk_app_combat_info()->autoplay);
        die_frame(F, dt > 0.1f ? 0.1f : dt);
        if (S.settings_dirty && !osk_save_io_busy()) {
            u32 cap;
            u8 *img = osk_app_saves_image(&cap);
            u32 n = img ? osk_ui_settings_image(img, cap) : 0;
            if (n && osk_save_io_write(OSK_SAVE_SLOT_SETTINGS, img, n) == OSK_OK) S.settings_dirty = 0;
        }

        if (RM.drain_buttons) {
            RM.drain_buttons &= in.buttons;
            in.buttons &= ~RM.drain_buttons;
            in.pressed &= ~RM.drain_buttons;
        }
        /* the player's own buttons (settings, Controls), where the game listens and not a menu */
        const int playing = !route_owns_input && !osk_ui_active() && !osk_app_magic_menu_open() && !osk_app_race_menu_open() && !osk_dialogue_active();
        osk_menu_let_go(&S.menu_held, &in, playing && !(F && F->transition == OSK_APP_TRANSITION_LOADING));
        if (playing) osk_ui_controls_apply(&in);
        const u32 touch = osk_ui_controls_touch(playing);
        osk_input_touch(touch);
        const int legacy_magic = osk_app_magic_menu_open();
        const int swipe_blocked = !S.played || !F || F->transition != OSK_APP_TRANSITION_NONE ||
            S.pending_slot >= 0 || osk_dialogue_active() || osk_console_is_open() ||
            osk_app_race_menu_open() || RM.open || route_owns_input || quiet || CAP.on || intro_test ||
            free_cam || osk_app_player_dead() || osk_app_beast_form() || osk_app_combat_info()->autoplay ||
            osk_ui_quantity_active() || ui_box_wanted(&ctx) != OSK_UI_NONE;
        const int swipe_mode = swipe_context(osk_ui_screen(), swipe_blocked, osk_app_is_paused(), legacy_magic, (touch & (OSK_BTN_FRONT_LEFT | OSK_BTN_FRONT_RIGHT)) != 0);
        const u32 stroke = osk_vita_swipe(swipe_mode, &in);
        OskMenuShortcut shortcut = swipe_shortcut(&S.menu_input, &in, dt > .1f ? .1f : dt,
            !osk_ui_active() && !osk_app_magic_menu_open() && !osk_app_race_menu_open() && !osk_dialogue_active() && /* (Skyrim's
             * "Menu Mode" controls know neither the character menu nor the journal: a conversation is left with CIRCLE) */
            F && F->transition == OSK_APP_TRANSITION_NONE && !route_owns_input, swipe_mode, stroke);
        if (osk_app_player_dead()) { /* the dead open nothing but the system menu */
            shortcut = OSK_MENU_SHORTCUT_NONE;
            if (!osk_ui_active()) in.pressed &= ~(u32)OSK_BTN_UP;
        }
        if (osk_app_beast_form() && !osk_ui_active()) { /* a werewolf has no bag, spells or favorites: it waits, looks and pauses.
             * A vampire lord has favorites, his powers; and what opens the character menu opens the form's perks (Dawnguard) */
            if (ctx.form_tree && (shortcut == OSK_MENU_SHORTCUT_TWEEN || shortcut == OSK_MENU_SHORTCUT_SKILLS)) {
                osk_ui_open(OSK_UI_SKILLS);
                osk_app_pause(1);
                shortcut = OSK_MENU_SHORTCUT_NONE;
            }
            const int menu = shortcut == OSK_MENU_SHORTCUT_MAGIC || shortcut == OSK_MENU_SHORTCUT_INVENTORY ||
                             shortcut == OSK_MENU_SHORTCUT_TWEEN || shortcut == OSK_MENU_SHORTCUT_KEY1 || shortcut == OSK_MENU_SHORTCUT_KEY2 ||
                             shortcut == OSK_MENU_SHORTCUT_MAP || shortcut == OSK_MENU_SHORTCUT_SKILLS;
            const int favs = ctx.form_powers != NULL;
            if (menu || (!favs && in.pressed & OSK_BTN_UP)) osk_app_beast_refuses();
            if (menu) shortcut = OSK_MENU_SHORTCUT_NONE;
            if (!favs) in.pressed &= ~(u32)OSK_BTN_UP;
        }
        if (swipe_closes(swipe_mode, stroke)) {
            /* Leave via the normal screen teardown and end-of-frame pause check. */
            if (legacy_magic && osk_ui_screen() == OSK_UI_NONE) osk_app_magic_menu();
            else osk_ui_open(OSK_UI_NONE);
            memset(&in, 0, sizeof in);
        } else if (rm_frame(&in, dt)) {
            memset(&in, 0, sizeof in); /* T-CHARGEN: the race menu owns the pad; the world keeps running */
        } else if (!osk_ui_active() && osk_app_magic_menu_open()) {
            /* M1 magic menu: it owns the pad (app_magic.c closes it on CIRCLE / START); SELECT also closes it, and no
             * free camera / inventory / pause menu opens underneath */
            if (in.pressed & OSK_BTN_SELECT) osk_app_magic_menu();
            in.pressed &= ~(u32)OSK_BTN_SELECT;
        } else if (!osk_ui_active()) {
            /* SELECT shortcuts are arbitrated once so releases never leak from another screen. */
            if (shortcut == OSK_MENU_SHORTCUT_MAGIC) {
                osk_ui_open(OSK_UI_MAGIC);
                osk_app_pause(1);
                in.pressed &= ~(u32)OSK_BTN_SQUARE;
                in.buttons &= ~(u32)OSK_BTN_SQUARE;
            } else if (shortcut == OSK_MENU_SHORTCUT_WAIT) {
                open_rest(0);
                in.pressed &= ~(u32)OSK_BTN_TRIANGLE;
                in.buttons &= ~(u32)OSK_BTN_TRIANGLE;
            } else if (shortcut == OSK_MENU_SHORTCUT_CAMERA) {
                free_cam = !free_cam;
                osk_app_set_free_camera(free_cam);
                in.pressed &= ~(u32)OSK_BTN_L;
                in.buttons &= ~(u32)OSK_BTN_L;
            } else if (shortcut == OSK_MENU_SHORTCUT_KEY1 || shortcut == OSK_MENU_SHORTCUT_KEY2) {
                osk_ui_quick_key(&ctx, shortcut == OSK_MENU_SHORTCUT_KEY2);
                in.pressed &= ~(u32)(OSK_BTN_LEFT | OSK_BTN_RIGHT | OSK_BTN_EXT_R2);
            } else if (shortcut == OSK_MENU_SHORTCUT_INVENTORY) {
                osk_ui_open_inventory(); osk_app_pause(1);
            } else if (shortcut == OSK_MENU_SHORTCUT_TWEEN) {
                osk_ui_open(OSK_UI_TWEEN); osk_app_pause(1);
            } else if (shortcut == OSK_MENU_SHORTCUT_MAP || shortcut == OSK_MENU_SHORTCUT_SKILLS) {
                osk_ui_open(shortcut == OSK_MENU_SHORTCUT_MAP ? OSK_UI_MAP : OSK_UI_SKILLS);
                osk_app_pause(1);
            }
            if (in.pressed & OSK_BTN_UP && !osk_dialogue_active() && F && F->transition == OSK_APP_TRANSITION_NONE && !free_cam) {
                osk_ui_open(OSK_UI_FAVORITES);
                osk_app_pause(1);
            }
            if ((in.pressed & OSK_BTN_START) && osk_dialogue_active()) in.pressed &= ~(u32)OSK_BTN_START;
            if (in.pressed & OSK_BTN_START) {
                if (in.buttons & OSK_BTN_SELECT) {
                    osk_ui_settings()->hud = !osk_ui_settings()->hud;
                    S.settings_dirty = 1;
                } else if (in.buttons & OSK_BTN_L) {
                    if (F && F->transition == OSK_APP_TRANSITION_NONE) osk_app_saves_quick();
                } else if (in.buttons & OSK_BTN_R) {
                    const OskSaveSlotInfo *qi = osk_save_io_slot(OSK_SAVE_SLOT_QUICK);
                    if (qi && qi->valid) start_load(OSK_SAVE_SLOT_QUICK);
                    else osk_app_message(ui_text("sSaveNotAvailable", "No valid save game found."));
                } else {
                    osk_ui_open(OSK_UI_PAUSE);
                    osk_app_pause(1);
                }
                in.pressed &= ~(u32)OSK_BTN_START;
            }
        } else {
            static f32 s_mq_menu_t; /* the main-quest run: a menu it opened by mistake (a forge, a chest) is closed again */
            /* (one out of a conversation too: Alvor's barter stood open with the conversation under it) */
            s_mq_menu_t = osk_app_mq_state() == 1 && osk_ui_over_world() ? s_mq_menu_t + dt : 0.f;
            if (s_mq_menu_t > 5.f) OSK_LOGW("mq: closing a menu left open (screen %d)", (int)osk_ui_screen()), osk_ui_open(OSK_UI_NONE), s_mq_menu_t = 0.f;
            if (swipe_mode == OSK_SWIPE_COMPASS && osk_ui_screen() == OSK_UI_TWEEN)
                in.pressed |= stroke;
            OskUiEvent ev = osk_ui_update(&in, &ctx, dt > 0.1f ? 0.1f : dt);
            handle_event(ev, &ctx);
            in.pressed = 0; /* menu input never reaches the game */
        }
        osk_app_lock_ui(!route_owns_input && !quiet && !intro_test && !osk_app_combat_info()->autoplay);
        osk_ui_box_enable(!route_owns_input && !quiet && !intro_test && !osk_app_combat_info()->autoplay); /* nobody to answer */
        if (osk_ui_box_active() && !osk_app_is_paused()) osk_app_pause(1);
        if (!osk_ui_pauses() && osk_app_is_paused() && S.pending_slot < 0) osk_app_pause(0);
        if (F && !osk_ui_loading_tick(gm || CAP.on || route_owns_input ? OSK_UI_LOAD_NONE : (int)F->transition, &in, &ctx, dt > 0.1f ? 0.1f : dt)) osk_ui_swf_overlay(OSK_UI_TALK, osk_dialogue_active(), &in, &ctx, dt > 0.1f ? 0.1f : dt);
        if (!playing && !route_owns_input) in.buttons &= in.pressed; /* ... nor in the frame that closes it */
        if (in.buttons & OSK_BTN_SELECT) { /* a held shortcut cannot also block/descend or start a shout */
            in.buttons &= ~(u32)(OSK_BTN_L | OSK_BTN_SQUARE | OSK_BTN_LEFT | OSK_BTN_EXT_R2);
            in.pressed &= ~(u32)(OSK_BTN_L | OSK_BTN_SQUARE | OSK_BTN_LEFT | OSK_BTN_EXT_R2);
        }

        osk_prof_frame_begin();
        OSK_ZONE_BEGIN("frame_sim");
        if (frame == 600 && dialogue_demo_ref && !route_owns_input && !osk_app_combat_info()->autoplay) /* Q2 demo (opt-in) */
            OSK_LOGI("dialogue demo: talk to %08x -> %d", dialogue_demo_ref, osk_dialogue_begin(dialogue_demo_ref));
        if (frame > 600 && dialogue_demo_ref && !route_owns_input && !osk_app_combat_info()->autoplay && osk_dialogue_active() && frame % 240 == 0) { /* demo: confirm (next line / first topic) */
            in.pressed |= OSK_BTN_CROSS;
            const OskDialogueView *dv = osk_dialogue_view();
            if (!dv->speaking && dv->nchoices > 1 && (frame / 240) % 2) in.pressed |= OSK_BTN_DOWN;
        }
        OskUiMapView mv;
        const OskAppFrame *map = NULL; /* the map screen's world, instead of the game's */
        int local = 0; /* the local map's picture */
        if ((s_backdrop == 2 || s_backdrop < 0) && osk_ui_map_view(&mv)) {
            if (mv.local && s_under_local) {
                map = osk_app_local_map_frame(mv.centre, mv.width);
                local = osk_gfx_local_map(&map->view, (OskDrawList *)&map->draws, mv.fog);
            } else {
                map = osk_app_map_frame(mv.world, mv.eye, mv.yaw, mv.pitch);
                if (map && mv.local) s_under_local = osk_gfx_local_map_under(&map->view, (OskDrawList *)&map->draws);
            }
        } else {
            /* fast forward: the steps between two pictures, while nothing waits for the screens below */
            for (u32 k = 1; k < s_ffwd && F && F->transition == OSK_APP_TRANSITION_NONE && !osk_ui_active() && !osk_app_is_paused(); k++) {
                OskInput again = in;
                again.pressed = 0;
                osk_app_undrawn(1);
                F = osk_app_frame(&again, dt);
                osk_app_undrawn(0);
                if (intro_test && AUTO.intro_load_ready) AUTO.intro_t += dt;
            }
            F = osk_app_frame(&in, dt);
            if (F && F->hidden != app_hidden) { /* console: tws, tll, tt, ts */
                app_hidden = F->hidden;
                osk_gfx_set_debug(gfx_dbg | (app_hidden & OSK_APP_HIDE_WATER ? OSK_GFX_DBG_SKIP_WATER : 0u) |
                                  (app_hidden & OSK_APP_HIDE_LOD ? OSK_GFX_DBG_SKIP_LOD : 0u) |
                                  (app_hidden & OSK_APP_HIDE_TREE_LOD ? OSK_GFX_DBG_SKIP_TREELOD : 0u) |
                                  (app_hidden & OSK_APP_HIDE_SKY ? OSK_GFX_DBG_SKIP_SKY : 0u));
            }
            osk_gfx_set_snow_noise(osk_app_snow_noise());
            osk_gfx_set_snow_glow(osk_app_snow_glow());
        }
        if (!map || !mv.local) {
            s_under_local = 0;
            osk_gfx_local_map_close();
        }
        osk_ui_swf_picture(local);
        OSK_ZONE_END();
        OskAppLootRequest loot; /* I1: CROSS on a container / corpse -> transfer screen (pauses the game); a script's (the first use of a bookshelf) waits for the box that is up, as all below */
        if (!osk_ui_active() && osk_app_take_loot_request(&loot) &&
            osk_ui_open_container(loot.ref, loot.base, loot.kind, (int)loot.owned, loot.name, loot.auto_close_s))
            osk_app_pause(1);
        u32 furn, who, npc;
        char name[OSK_NAME_LEN];
        const int am = osk_ui_active() ? 0 : osk_app_take_actor_menu(&who, &npc, name); /* a script's: after the box that is up */
        if (am && osk_app_mq_state() == 1) OSK_LOGI("mq: no menu %d with %08x", am, (unsigned)who); /* the run neither buys nor trains */
        else if (am && actor_menu(am, who, npc, name)) osk_app_pause(1);
        u32 lock_ref, lock_level;
        if (!osk_ui_active() && osk_app_take_lock_request(&lock_ref, &lock_level)) {
            osk_ui_open_lock(lock_ref, lock_level);
            osk_app_pause(1);
        }
        u32 book, book_ref;
        int book_take, book_steal;
        if (!osk_ui_active() && osk_app_take_book_request(&book, &book_ref, &book_take, &book_steal) &&
            osk_ui_open_book(book, book_ref, book_take, book_steal))
            osk_app_pause(1);
        if (!osk_ui_active() && osk_app_take_use_request(&furn)) use_furniture(furn);
        ui_context(&ctx, F);
        ctx.map_shown = map != NULL;
        ctx.local = map ? osk_app_local_map() : NULL;
        if (!osk_app_is_paused()) {
            osk_ui_map_update(F->player_pos, F->location_form, (int)F->interior);
            S.played = 1;
        } else if (osk_ui_active()) {
            osk_app_menu_tick(dt);
        }

        OSK_ZONE_BEGIN("gfx");
        osk_ui_swf_tick();
        if (osk_ui_live()) osk_gfx_rt_sync(); /* (the item it shows is still being drawn) */
        osk_ui_model_tick(&in, &F->view, dt);
        backdrop_tick(osk_ui_over_world() && !osk_ui_live() && !gm && !CAP.on, &F->view);
        const int rt_frame = osk_gfx_rt_on() && !gm && !CAP.on && s_backdrop != 2 && !osk_ui_model_alone() && !map && osk_gfx_rt_record(); /* T-RT */
        OskSunMapView smv;
        osk_sunmap_get_view(&smv);
        if (!rt_frame) {
            osk_gfx_rt_sync();
            osk_gfx_set_sunmap(smv.pixels, smv.width, smv.height, smv.origin_x, smv.origin_y, smv.world_span, smv.strength, smv.generation);
            if (!map && s_backdrop != 2 && !osk_ui_model_alone() && !s_under_local)
                osk_gfx_shadow_prepare(&F->view, &F->draws);
            osk_gfx_begin_frame();
        } else {
            osk_gfx_set_sunmap(smv.pixels, smv.width, smv.height, smv.origin_x, smv.origin_y, smv.world_span, smv.strength, smv.generation);
        }
        const OskAppFrame *seen = map ? map : F;
        osk_gfx_set_sky_textures(seen->sky_tex[0], seen->sky_tex[1]); /* planar fallback cloud layers (0 = dome only) */
        osk_gfx_set_sky_clouds(seen->sky_clouds, seen->sky_cloud_count); /* T-SKY: clouds.nif layers (with sky.osk) */
        osk_gfx_set_sky_night(&seen->sky_night);                  /* stars, moons (with stars.osk) */
        osk_gfx_set_sky_statics(seen->sky_statics, seen->sky_static_count); /* C6: auroras, Sovngarde's sky (skyfx.osk) */
        osk_gfx_set_water_types(osk_world_water_table());       /* W2: OSKQ water types for water materials */
        {
            const OskGfxWeather gw = {{seen->weather_wind_dir[0], seen->weather_wind_dir[1]}, seen->weather_wind_speed,
                                      seen->weather_cover,
                                      map ? 0.f : seen->weather_precip, seen->weather_spgd_type,
                                      seen->weather_spgd[0], {seen->weather_spgd[1], seen->weather_spgd[2]},
                                      seen->weather_spgd[3], seen->weather_spgd[4], seen->weather_spgd_tex,
                                      {seen->weather_spgd[5], seen->weather_spgd[6]}, {seen->weather_spgd[7], seen->weather_spgd[8]}, seen->weather_spgd[9], seen->weather_roof};
            osk_gfx_set_weather(&gw);
        }
        if (!map) { /* under the map F is the last frame of the game, drawn already */
            if (F->decal_clear) osk_gfx_decal_clear();
            for (u32 di = 0; di < F->decal_add_count; di++) osk_gfx_decal_add(&F->decal_adds[di]);
        }
        osk_gfx_set_first_person(&F->draws, F->fp_first, map ? 0u : F->fp_count); /* (the map's own list lies at the same address) */
        osk_art_flush_anim_times(); /* RT-safe: flush deferred fx_art mesh anim times after osk_gfx_rt_record/sync */
        const OskFrameView *mvw;
        OskDrawList *ml;
        if (s_under_local) osk_gfx_ui_quad(s_under_local, 0.f, 0.f, 960.f, 544.f, 0.f, 0.f, 1.f, 1.f, 0xffffffffu);
        else if (map) osk_gfx_submit(&map->view, (OskDrawList *)&map->draws);
        else if (s_backdrop == 2) {
            osk_gfx_backdrop_draw(backdrop_soft());
            if (osk_ui_model_draws(&mvw, &ml)) osk_gfx_submit(mvw, ml); /* the item, under the movie */
        } else if (osk_ui_model_alone() && osk_ui_model_draws(&mvw, &ml)) {
            osk_gfx_black();
            osk_gfx_submit(mvw, ml);
        } else {
            const int over = osk_ui_live() && osk_ui_model_draws(&mvw, &ml); /* the item, with the world going on behind it */
            if (!rt_frame) osk_gfx_submit(&F->view, (OskDrawList *)&F->draws);
            if (over && rt_frame) osk_gfx_rt_over(mvw, ml);
            else if (over) osk_gfx_submit_over(mvw, ml);
        }
        /* door / loading transitions: black overlay under the HUD; menus dim the paused world */
        extern f32 osk_ui_wait_fade(void);
        extern f32 osk_ui_map_loop_fade_s(void);
        osk_app_map_audio(osk_ui_screen() == OSK_UI_MAP, osk_ui_map_loop_fade_s());
        f32 fade = F->fade;
        if (osk_ui_screen() == OSK_UI_WAIT) {
            const f32 wf = osk_ui_wait_fade();
            if (wf > fade) fade = wf;
        }
        if (osk_ui_screen() != OSK_UI_NONE && !osk_ui_live() && s_backdrop <= 0 && !map && fade < 0.45f) fade = 0.45f;
        if (osk_ui_screen() == OSK_UI_TITLE) fade = 1.f; /* the title stands on black */
        if (osk_ui_model_alone()) fade = 0.f;
        osk_gfx_fade(fade);
        const int world_only = (osk_ui_screen() == OSK_UI_NONE || osk_ui_live()) && !osk_ui_model_alone();
        osk_gfx_overlay(world_only ? F->overlay : NULL);
        osk_gfx_post(world_only ? &F->post : NULL);
        osk_gfx_blood(world_only ? &F->blood : NULL);
        OskUiDraw ud = {draw_ui_text, NULL};
        if (osk_console_is_open()) {
            osk_console_draw(&ud);
        } else if (RM.open) {
            rm_draw();
        } else if (s_backdrop == 1) {
            /* bare world frame for the backdrop */
        } else if (osk_ui_screen() != OSK_UI_NONE) {
            if (!menu_art_draw(&ctx)) osk_ui_draw(&ud, &ctx);
            else osk_ui_draw_status(&ud);
            s_text_list.quad_count = 0;
            osk_app_hud_messages(dt, &s_text_list);
            flush_text_list();
        } else if (osk_ui_box_active()) {
            /* only the box, below */
        } else {
            const OskHudList *gh = quiet ? NULL : osk_app_hud(); /* G1 game HUD (not in W2 visual captures); first,
                                                                    * so it always fits the text quad budget */
            if (gh) {
                for (u32 i = 0; i < gh->quad_count; i++) hud_quad(&gh->quads[i], s_hud_img, 0, 4); /* T-HUD baked art + Skyrim-font glyphs */
                for (u32 i = 0; i < gh->rect_count; i++) {
                    const OskHudRect *r = &gh->rects[i];
                    osk_gfx_rect(r->x, r->y, r->w, r->h, r->rgba);
                }
                for (u32 i = 0; i < gh->text_count; i++)
                    osk_gfx_debug_text(gh->texts[i].x, gh->texts[i].y, gh->texts[i].rgba, "%s", gh->texts[i].text);
            }
            if (!osk_app_is_paused()) osk_ui_titles_draw(dt);
            if (osk_ui_settings()->hud && !quiet) {
                /* gfx debug text: 12x16 px glyphs (6x8 cells at 2x), 18 px per line, <= 255 chars per call:
                 * draw the HUD one line per call so long HUDs are not truncated. Starts below the compass / enemy
                 * bar / objective when the game HUD is up. */
                const OskRenderStats *rs = osk_gfx_stats();
                const char *ht = osk_app_hud_text();
                int y = gh ? 128 : 8;
                while (*ht) {
                    const char *nl = ht;
                    while (*nl && *nl != '\n') nl++;
                    int n = (int)(nl - ht);
                    if (n > 78) n = 78; /* 960 px / 12 px */
                    osk_gfx_debug_text(8, y, 0xffffffffu, "%.*s", n, ht);
                    y += 18;
                    ht = *nl ? nl + 1 : nl;
                    if (osk_app_combat_info()->autoplay) break; /* G1 captures: first line only, game HUD stays clear */
                }
                osk_gfx_debug_text(8, y + 4, 0xff80ffffu, "gpu: draws %u tris %u prog %u tex %u", rs->draw_calls,
                                   rs->triangles, rs->program_changes, rs->texture_changes);
                osk_gfx_debug_text(8, y + 22, 0xff80ffffu, "submit %.2f ms  gpu %.2f ms  vram %u/%u KB",
                                   (double)rs->cpu_submit_ms, (double)rs->gpu_frame_ms, rs->gpu_mem_used_kb, rs->gpu_mem_total_kb);
            }
            if (!gh && F->door_target && F->transition == OSK_APP_TRANSITION_NONE && !quiet) /* game HUD has its own prompt */
                osk_gfx_debug_text(408, 420, 0xffffffffu, "X  Open door");
            if (!quiet) { /* Q2 (hidden in capture mode): conversation panel (speaker, line wrapped at 76 chars, topic list with D-pad selection) / scene subtitle */
                const OskDialogueView *dv = osk_dialogue_view();
                if (osk_ui_swf_draw() || (dv->active && osk_ui_swf_has(OSK_UI_TALK))) {
                    /* Skyrim's own conversation menu (from the frame after the conversation starts) */
                } else if (dv->active) {
                    int y = 330;
                    osk_gfx_debug_text(16, y, 0xff40e0ffu, "%s", dv->speaker_name);
                    const char *t = dv->line;
                    for (y += 20; *t && y < 520; y += 18) {
                        int n = 0, cut = 0;
                        while (t[n] && n < 76) { if (t[n] == ' ') cut = n; n++; }
                        if (t[n] && cut) n = cut;
                        osk_gfx_debug_text(16, y, 0xffffffffu, "%.*s", n, t);
                        t += n;
                        while (*t == ' ') t++;
                    }
                    for (u32 i = 0; !dv->speaking && i < dv->nchoices && y < 530; i++, y += 18)
                        osk_gfx_debug_text(16, y, (int)i == dv->selected ? 0xff40ffffu : 0xffc0c0c0u, "%s %s",
                                           (int)i == dv->selected ? ">" : " ", dv->choices[i]);
                } else if (dv->subtitle && osk_ui_settings()->subtitles_general) {
                    /* T-HUD: subtitles in the original font and box, the speaker's name before it (bShowSubtitleSpeakerName) */
                    s_text_list.quad_count = 0;
                    if (osk_hud_subtitle(&s_text_list, dv->subtitle_speaker, dv->subtitle) >= 0) /* T-HUD2: wrapped, bottom aligned */
                        flush_text_list();
                    else
                        osk_gfx_debug_text(16, 500, 0xffffffffu, "%s: %.70s", dv->subtitle_speaker, dv->subtitle);
                }
            }
            const OskAppRaceMenu *rm = osk_app_race_menu(); /* T-NEWGAME placeholder character creation */
            if (rm && rm->open) {
                osk_gfx_rect(300, 200, 360, 110, 0xc0000000u);
                osk_gfx_debug_text(324, 214, 0xff40e0ffu, "CHOOSE YOUR RACE");
                osk_gfx_debug_text(324, 244, 0xffffffffu, "<  %s  >   (%u/%u)", rm->race_name ? rm->race_name : "?",
                                   (unsigned)rm->index + 1u, (unsigned)rm->count);
                osk_gfx_debug_text(324, 274, 0xffc0c0c0u, "LEFT/RIGHT choose   X accept");
            }
            osk_ui_draw_status(&ud);
        }
        if (s_backdrop != 1) osk_ui_swf_draw_box();
        if (s_backdrop != 1 && !quiet) draw_fps();
        if (gm) osk_gpu_matrix_overlay();
        if (rt_frame) osk_gfx_rt_kick(&F->view, &F->draws);
        else osk_gfx_end_frame();
        if (gm) osk_gpu_matrix_post();
        OSK_ZONE_END();
        osk_prof_frame_end();
        if (intro_test && AUTO.intro_load_ready && !AUTO.intro_done)
            ip_record(frame, raw_us, F, ip_in_play, ip_mq101, ip_mq101da, ip_mq102);
        if (RM.shots) { /* T-CHARGEN tour screenshot of the frame just drawn */
            char shot[96];
            snprintf(shot, sizeof shot, "ux0:data/opensk/rm_shot_%02u.bmp", (unsigned)RM.step);
            OSK_LOGI("racemenu: screenshot %s: %s", shot, gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
            RM.shots = 0;
        }

        if (DIE.shot) {
            char shot[96];
            snprintf(shot, sizeof shot, "ux0:data/opensk/shot_80%02u.bmp", (unsigned)DIE.shot);
            osk_gfx_rt_sync();
            OSK_LOGI("die: screenshot %s: %s", shot, gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
            DIE.shot = 0;
        }
        const u32 script_shot = app_script_shot();
        if (script_shot) {
            char shot[96];
            snprintf(shot, sizeof shot, "ux0:data/opensk/shot_%04u.bmp", (unsigned)script_shot);
            osk_gfx_rt_sync();
            OSK_LOGI("script: %s: %s", shot, gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
        }

        if (CAP.on && !CAP.settled) {
            const OskWorldStats *ws = osk_world_stats();
            if (frame > 60 && (!CAPT.n || (frame > CAPT.start + 30 && (!osk_app_ground_pending() || frame > CAPT.start + 600))) && (!(CAP.cell || CAP.world) || CAP.travel == 2) && ws->res && !ws->res->pending && !ws->res->in_flight && !ws->pending_cell_requests &&
                !ws->cells_detail_queued) {
                CAP.settled = frame;
            } else if (CAPT.n && !CAPT.done && frame > CAPT.start + 1500) { /* one place that never comes to rest does not hold up the tour */
                CAP.settled = frame;
                OSK_LOGW("capture tour: stop %u not at rest after 25 s (travel %u, %u waiting, %u read, %u cells)", (unsigned)CAPT.at, (unsigned)CAP.travel,
                         ws->res ? (unsigned)ws->res->pending : 0u, ws->res ? (unsigned)ws->res->in_flight : 0u, (unsigned)ws->pending_cell_requests);
            }
            if (CAP.settled) {
                OSK_LOGI("capture: settled at frame %u", (unsigned)frame);
                OSK_LOGI("%s", osk_app_hud_text());
            }
        }
        capture_tour_frame(frame);
        osk_log_tick();
        g_wd_frame++;
        loadsave_frame(F, dt);
        auto_run_check(route, gm);
        if (++frame % 60 == 0) osk_platform_keep_awake(); /* was every 300: the first tick came after the standby */
        if (frame % g_osk_stats_period == 0) {
            OSK_LOGI("%s", osk_app_hud_text());
            osk_prof_report();
        }
        route_seq_frame(route == OSK_ROUTE_RUNNING ? osk_route_record_frame() : -1);
        if (route == OSK_ROUTE_RUNNING && s_rshot_count) { /* route screenshot bursts (route_shots.txt) */
            const int rf = osk_route_record_frame();
            if (route_shot_due(rf)) {
                char shot[96];
                snprintf(shot, sizeof shot, "ux0:data/opensk/shot_%05u.bmp", 50000u + (unsigned)rf);
                OSK_LOGI("route screenshot %s: %s", shot, gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
            }
        }
        if (route != OSK_ROUTE_RUNNING && !gm && ((!CAPT.n && shot_frame_due(frame)) || osk_app_watch_due())) { /* verification captures (front buffer) */
            char shot[96];
            snprintf(shot, sizeof shot, "ux0:data/opensk/shot_%04u.bmp", (unsigned)frame);
            OSK_LOGI("screenshot %s: %s", shot, gfx_bench_screenshot(shot) == 0 ? "ok" : "failed");
        }
        /* Export profile at benchmark end (auto_run_check), not synchronously at frame 1800 (caused a 448ms stutter). */
    }
    return 0;
}
