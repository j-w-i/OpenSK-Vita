// See ingame_harness.h.
#include "ingame_harness.h"

#include <unistd.h>

extern "C" {
#include "app/quality.h"
#include "core/jobs.h"
#include "hud/hud.h"
#include "ui/ui_model.h"
#include "ui/ui_swf_int.h"
}

// ---------------------------------------------------------------- results
IgTally g_ig;
static const char *base_name(const char *p) { const char *s = std::strrchr(p, '/'); return s ? s + 1 : p; }
void ig_result(bool ok, const char *file, int line, const char *fmt, ...) {
    char t[700];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    (ok ? g_ig.pass : g_ig.fail)++;
    if (ok) std::printf("  ok    %s\n", t);
    else std::printf("  FAIL  %s  [%s:%d]\n", t, base_name(file), line);
    std::fflush(stdout);
}
bool ig_gap(bool ok, const char *id, const char *file, int line, const char *fmt, ...) {
    char t[1000];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    const auto was = g_ig.seen.find(id); // the same gap met at several places is one, and open if any of them shows it
    if (was != g_ig.seen.end() && (ok || !was->second)) return ok;
    if (was != g_ig.seen.end()) g_ig.closed--;
    g_ig.seen[id] = ok;
    (ok ? g_ig.closed : g_ig.gaps)++;
    std::printf("  %s %s: %s  [%s:%d]\n", ok ? "GAP_CLOSED" : "KNOWN_GAP", id, t, base_name(file), line);
    std::fflush(stdout);
    return ok;
}
void ig_note(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::printf("        ");
    std::vprintf(fmt, a);
    std::printf("\n");
    va_end(a);
    std::fflush(stdout);
}

// ---------------------------------------------------------------- a renderer that keeps nothing
static std::vector<void *> s_live(1, nullptr);
static std::vector<u32> s_free;
static u32 gpu_take(void *c) {
    if (!s_free.empty()) {
        const u32 h = s_free.back();
        s_free.pop_back();
        s_live[h] = c;
        return h;
    }
    s_live.push_back(c);
    return (u32)s_live.size() - 1;
}
static void *gpu_alloc(void *, u32 size, void **cookie) { return *cookie = std::malloc(size ? size : 16); }
static void gpu_cancel(void *, void *c) { std::free(c); }
static void gpu_destroy(void *, u32 h) {
    if (!h || h >= s_live.size() || !s_live[h]) return;
    std::free(s_live[h]);
    s_live[h] = nullptr;
    s_free.push_back(h);
}
static OskGpuMesh gpu_mesh(void *, void *c, const OskMaterialTextures *) { return gpu_take(c); }
static OskGpuTexture gpu_tex(void *, void *c, u32) { return gpu_take(c); }
static OskGpuMesh gpu_terrain(void *, void *c, const OskGpuTexture[4][5]) { return gpu_take(c); }
static void gpu_mset(void *, OskGpuMesh, const OskMaterialTextures *) {}
static void gpu_tset(void *, OskGpuMesh, const OskGpuTexture[4][5]) {}
static int s_refuse, s_after; // pictures the GPU has no room for, and how many it takes before
static int ui_image(const SwfImage *) {
    static int n;
    if (s_after) return s_after--, ++n;
    return s_refuse ? s_refuse--, -1 : ++n;
}
static void ui_image_free(int) {}
static std::vector<SwfQuad> s_quads;
static void ui_poly(int, const SwfQuad *q) { s_quads.push_back(*q); }
void ig_ui_refuse(int pictures, int after) { s_refuse = pictures, s_after = after; }

// ---------------------------------------------------------------- the game around osk_app_frame (as main_vita.c)
static const OskAppFrame *F;
static OskUiContext s_ctx;
static OskMenuInput s_menu_in;
static std::vector<std::string> s_notices;
static bool s_up;

static void on_said(const char *t) { s_notices.push_back(t); }
static void on_notice(const char *t) {
    osk_app_message(t);
}
static void talk_choose(u32 i) { osk_dialogue_choose(i); }
static const OskUiTalk *ui_talk() {
    static OskUiTalk t;
    const OskDialogueView *v = osk_dialogue_view();
    t = OskUiTalk{};
    t.active = osk_dialogue_active(), t.speaking = v->speaking, t.speaker = v->speaker_name, t.line = v->line, t.turn = v->turn;
    t.n = v->nchoices, t.choices = v->choices, t.fresh = v->choice_new;
    t.choose = talk_choose, t.skip = osk_dialogue_skip, t.leave = osk_dialogue_leave;
    return &t;
}
static const char *race_name(u32 form) {
    const int i = osk_cg_ready() ? osk_cg_race_find(form) : -1;
    const OskCgRace *r = i >= 0 ? osk_cg_race((u32)i) : nullptr;
    return r ? osk_cg_str(r->name) : "";
}
static void context() {
    OskUiContext *c = &s_ctx;
    std::memset(c, 0, sizeof *c);
    std::memcpy(c->player_pos, F->player_pos, sizeof c->player_pos);
    c->player_heading = std::atan2(-F->view.view[8], -F->view.view[9]);
    c->world_form = F->interior ? IG_TAMRIEL : F->location_form;
    c->interior_cell = F->interior ? F->location_form : 0;
    std::memcpy(c->map_pos, F->map_pos, sizeof c->map_pos);
    c->map_heading = F->map_heading, c->map_world = F->map_world;
    c->no_travel = osk_app_no_travel();
    c->hour = F->hour, c->day = F->day;
    c->race_name = race_name;
    c->playtime_ms = osk_app_playtime_ms();
    c->quests = osk_quest_app_sys();
    c->skills = osk_app_player_skills();
    c->level_up = osk_app_level_up, c->take_perk = osk_app_take_perk, c->has_perk = osk_app_has_perk, c->train = osk_app_train;
    c->crafted = osk_app_crafted, c->picked = osk_app_lock_picked, c->pick_broke = osk_app_pick_broke, c->take_book = osk_app_take_book;
    c->magic = osk_app_ui_magic();
    c->talk = ui_talk();
    const OskAppCombatInfo *ci = osk_app_combat_info();
    std::memcpy(c->av, ci->av, sizeof c->av);
    std::memcpy(c->av_max, ci->av_max, sizeof c->av_max);
    c->dragon_souls = osk_app_dragon_souls();
    c->player_race = osk_app_player_race();
    c->in_faction = osk_app_player_in_faction;
    c->get_av = osk_app_player_get_av;
    c->perks = osk_app_player_perks();
    osk_app_form_menus(c);
}
static bool actor_menu(int menu, u32 ref, u32 npc, const char *name) {
    if (menu == OSK_QMENU_CARRY) return osk_ui_open_trade(ref, npc, name) != 0;
    if (menu == OSK_QMENU_TRAIN) {
        OskRecNpc n;
        OskRecClas k;
        if (!ui_row("NPC_", npc, &n, sizeof n) || !ui_row("CLAS", n.klass, &k, sizeof k) || k.teaches < 0 || k.teaches >= OSK_SKILL_COUNT || !k.max_training) return false;
        osk_ui_open_train_npc(k.teaches, k.max_training, app_skills_name(k.teaches), ref, npc);
        return true;
    }
    if (menu != OSK_QMENU_BARTER) return false;
    OskMerchantInfo mi;
    if (!osk_app_merchant(ref, &mi)) return false;
    (void)osk_merchant_open(&mi, osk_app_game_days());
    OskUiBarter b{};
    b.chest = mi.chest, b.base = mi.base, b.list = mi.list, b.not_list = mi.not_list, b.only_stolen = mi.buys_stolen, b.name = name, b.merchant_ref = ref, b.own = mi.own;
    return osk_ui_open_barter(&b) != 0;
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
        if (!osk_app_combat_info()->in_combat) osk_ui_open_craft(base);
    } else open_rest(1);
}
// saving, as main_vita.c does it; off until a scenario asks for it (ig_saves)
static bool s_saves;
static std::vector<OskSaveIoResult> s_written;
static int save_now(int reason) { return osk_app_saves_now((OskAutosaveReason)reason); }
void ig_saves(const std::string &dir) {
    static std::vector<u8> img(64u << 10); // too small for any save: it grows on the first
    s_saves = !dir.empty();
    s_written.clear();
    if (!s_saves) { osk_app_set_save_now(nullptr); osk_save_io_shutdown(); return; }
    osk_save_io_init(dir.c_str(), 8u << 20);
    osk_app_saves_init(img.data(), (u32)img.size(), nullptr, nullptr);
    osk_app_set_save_now(save_now);
    osk_save_autosave_drop(); // (what was asked for while nothing could be written)
}
const std::vector<OskSaveIoResult> &ig_written() { return s_written; }
static void saves_step() {
    OskSaveIoResult r;
    if (osk_save_io_poll(&r) && r.op == OSK_SAVE_OP_WRITE) osk_app_saves_written(&r), s_written.push_back(r);
    osk_app_saves_index(osk_save_io_max_index());
    const OskAppSavesFrame f = {&s_ctx, IG_DT, F ? (int)F->transition : (int)OSK_APP_TRANSITION_NONE, 0, !F};
    osk_app_saves_frame(&f);
}
static void item_acquired(void *, u32 form, s32 count, u32 ref, int stolen) { osk_app_item_acquired(form, count, ref, stolen); }

static double s_slowest;
double ig_slowest(bool reset) { const double v = s_slowest; if (reset) s_slowest = 0; return v; }
static int s_race_menus;
int ig_race_menus() { return s_race_menus; }
const OskAppFrame *ig_frame() { return F; }
static bool s_read_boxes, s_hurry;
static u32 s_steps;
void ig_hurry(bool on) { s_hurry = on; }
void ig_read_boxes(bool on) { s_read_boxes = on; }
const OskAppFrame *ig_step(OskInput in) {
    if (!s_up) return nullptr;
    static int box_for;
    static bool reading;
    box_for = osk_ui_box_active() ? box_for + 1 : 0;
    if (s_read_boxes && !reading && box_for > 20) {
        reading = true;
        ig_box_answer(0);
        reading = false;
    }
    const bool still = !F || F->transition == OSK_APP_TRANSITION_NONE;
    if (s_saves) saves_step();
    osk_ui_tick_status(IG_DT);
    static u32 held;
    const bool playing = !osk_ui_active() && !osk_dialogue_active(); // (as main_vita.c)
    osk_menu_let_go(&held, &in, playing && !(F && F->transition == OSK_APP_TRANSITION_LOADING));
    if (playing) osk_ui_controls_apply(&in);
    const OskMenuShortcut k = osk_menu_input(&s_menu_in, &in, IG_DT, !osk_ui_active() && still && !osk_dialogue_active());
    if (!osk_ui_active()) {
        if (k == OSK_MENU_SHORTCUT_MAGIC) osk_ui_open(OSK_UI_MAGIC), osk_app_pause(1);
        else if (k == OSK_MENU_SHORTCUT_WAIT) {
            open_rest(0);
        } else if (k == OSK_MENU_SHORTCUT_INVENTORY) osk_ui_open_inventory(), osk_app_pause(1);
        else if (k == OSK_MENU_SHORTCUT_TWEEN) osk_ui_open(OSK_UI_TWEEN), osk_app_pause(1);
        else if (k == OSK_MENU_SHORTCUT_MAP) osk_ui_open(OSK_UI_MAP), osk_app_pause(1);
        else if (k == OSK_MENU_SHORTCUT_SKILLS) osk_ui_open(OSK_UI_SKILLS), osk_app_pause(1);
        else if (k == OSK_MENU_SHORTCUT_KEY1 || k == OSK_MENU_SHORTCUT_KEY2) osk_ui_quick_key(&s_ctx, k == OSK_MENU_SHORTCUT_KEY2);
        if (k != OSK_MENU_SHORTCUT_NONE) in.pressed = 0, in.buttons = 0;
        if ((in.pressed & OSK_BTN_UP) && !osk_dialogue_active() && still) osk_ui_open(OSK_UI_FAVORITES), osk_app_pause(1);
        if ((in.pressed & OSK_BTN_START) && !osk_dialogue_active()) {
            if (s_saves && (in.buttons & OSK_BTN_L)) osk_app_saves_quick();
            else osk_ui_open(OSK_UI_PAUSE), osk_app_pause(1);
        }
        in.pressed &= ~(u32)OSK_BTN_START;
    } else {
        const OskUiEvent ev = osk_ui_update(&in, &s_ctx, IG_DT);
        if (ev.action == OSK_UI_ACT_RESUME) osk_app_pause(0);
        else if (ev.action == OSK_UI_ACT_WAIT_BEGIN) osk_save_request_autosave((ev.slot & OSK_UI_HOUR_ASLEEP) ? OSK_AUTOSAVE_REST : OSK_AUTOSAVE_WAIT);
        else if (ev.action == OSK_UI_ACT_SAVE && s_saves) osk_app_saves_make(ev.slot, &s_ctx);
        else if (ev.action == OSK_UI_ACT_FAST_TRAVEL) {
            const OskUiMarker *m;
            osk_app_pause(0);
            if ((u32)ev.slot < osk_ui_map_markers(&m)) osk_app_fast_travel(m[ev.slot].at.world, m[ev.slot].at.arrive, m[ev.slot].at.heading);
        } else if (ev.action == OSK_UI_ACT_WAIT_HOUR)
            osk_app_hour_passes(ev.slot & OSK_UI_HOUR_ASLEEP, ev.slot & OSK_UI_HOUR_FIRST, ev.slot & OSK_UI_HOUR_LAST);
        in.pressed = 0;
    }
    osk_app_lock_ui(1);
    osk_ui_box_enable(1);
    if (osk_ui_box_active() && !osk_app_is_paused()) osk_app_pause(1);
    if (!osk_ui_pauses() && osk_app_is_paused()) osk_app_pause(0);
    if (F && !osk_ui_loading_tick((int)F->transition, &in, &s_ctx, IG_DT)) osk_ui_swf_overlay(OSK_UI_TALK, osk_dialogue_active(), &in, &s_ctx, IG_DT);
    if (!playing) in.buttons &= in.pressed;
    if (in.buttons & OSK_BTN_SELECT) in.buttons &= ~(u32)(OSK_BTN_L | OSK_BTN_SQUARE), in.pressed &= ~(u32)(OSK_BTN_L | OSK_BTN_SQUARE);

    const u64 t0 = osk_time_us();
    F = osk_app_frame(&in, IG_DT);
    if (still && F->transition == OSK_APP_TRANSITION_NONE) s_slowest = std::fmax(s_slowest, (double)(osk_time_us() - t0) / 1000.);

    int fresh = 0;
    if (osk_app_take_race_menu_request(&fresh)) s_race_menus++, osk_app_race_menu_closed();
    const OskAppRaceMenu *rm = osk_app_race_menu();
    if (rm && rm->open) s_race_menus++, osk_app_race_menu_accept();
    OskAppLootRequest loot;
    if (!osk_ui_active() && osk_app_take_loot_request(&loot) &&
        osk_ui_open_container(loot.ref, loot.base, loot.kind, (int)loot.owned, loot.name, loot.auto_close_s))
        osk_app_pause(1);
    u32 a, b;
    char name[48];
    const int am = osk_ui_active() ? 0 : osk_app_take_actor_menu(&a, &b, name);
    if (am && actor_menu(am, a, b, name)) osk_app_pause(1);
    if (!osk_ui_active() && osk_app_take_lock_request(&a, &b)) osk_ui_open_lock(a, b), osk_app_pause(1);
    int take, steal;
    if (!osk_ui_active() && osk_app_take_book_request(&a, &b, &take, &steal) && osk_ui_open_book(a, b, take, steal)) osk_app_pause(1);
    if (!osk_ui_active() && osk_app_take_use_request(&a)) use_furniture(a);
    context();
    if (!osk_app_is_paused()) osk_ui_map_update(F->player_pos, F->location_form, (int)F->interior);
    else if (osk_ui_active()) osk_app_menu_tick(IG_DT);
    osk_ui_swf_tick();
    if (F->transition != OSK_APP_TRANSITION_NONE) usleep(1500); // the IO thread's turn
    else if (!s_hurry || ++s_steps % 16 == 0) usleep(300);
    return F;
}
const OskAppFrame *ig_idle(int frames) {
    for (int i = 0; i < frames; i++) ig_step(OskInput{});
    return F;
}
const OskAppFrame *ig_press(u32 button, int after) {
    OskInput in{};
    in.buttons = in.pressed = button;
    ig_step(in);
    return ig_idle(after);
}
const OskAppFrame *ig_hold(u32 buttons, int frames, f32 lx, f32 ly) {
    OskInput in{};
    in.buttons = in.pressed = buttons;
    in.lx = lx, in.ly = ly;
    for (int i = 0; i < frames; i++) ig_step(in), in.pressed = 0;
    return F;
}
bool ig_until(int frames, const std::function<bool()> &done, OskInput in) {
    for (int i = 0; i < frames; i++) {
        if (done()) return true;
        ig_step(in);
        in.pressed = 0;
    }
    return done();
}

static const char *s_quality;
void ig_quality(const char *name) { s_quality = name; }
bool ig_boot(const std::string &data, u32 world, IgV3 at, f32 heading, f32 hour) {
    static std::string root;
    root = data;
    osk_platform_init();
    osk_jobs_init(2);
    static OskGpuApi gpu;
    gpu = OskGpuApi{};
    gpu.mesh_alloc = gpu_alloc, gpu.mesh_alloc_cancel = gpu_cancel, gpu.mesh_create = gpu_mesh, gpu.mesh_destroy = gpu_destroy;
    gpu.texture_alloc = gpu_alloc, gpu.texture_alloc_cancel = gpu_cancel, gpu.texture_create = gpu_tex, gpu.texture_destroy = gpu_destroy;
    gpu.terrain_alloc = gpu_alloc, gpu.terrain_alloc_cancel = gpu_cancel, gpu.terrain_create = gpu_terrain, gpu.terrain_destroy = gpu_destroy;
    gpu.mesh_set_textures = gpu_mset, gpu.terrain_set_textures = gpu_tset;
    OskAppConfig cfg;
    osk_app_default_config(&cfg);
    cfg.gpu = &gpu;
    cfg.data_root = root.c_str();
    cfg.world_form_id = world;
    cfg.spawn[0] = at.x, cfg.spawn[1] = at.y, cfg.spawn[2] = at.z, cfg.spawn_heading = heading;
    cfg.start_hour = hour;
    static OskQuality q;
    osk_quality_parse(&q, s_quality);
    osk_app_apply_quality(&cfg, &q);
    if (osk_app_init(&cfg) != OSK_OK) return false; // the host's sound device is a null device: the mixer runs, nothing is heard
    s_up = true;
    F = nullptr;
    static const OskUiSwfHost host = {ui_image, ui_image_free, ui_poly, nullptr, nullptr};
    osk_ui_init();
    osk_ui_set_notice(on_notice);
    osk_hud_on_message(on_said);
    osk_ui_swf_init(root.c_str(), &host);
    osk_ui_map_load(root.c_str());
    static const OskUiItemListener il = {item_acquired, nullptr, [](void *, u32 form, s32 n, u32 to) { osk_app_item_stored(form, n, to); }};
    osk_ui_set_item_listener(&il);
    osk_console_init();
    osk_app_install_console_callbacks();
    std::memset(&s_menu_in, 0, sizeof s_menu_in);
    if (ig_qs()) osk_quest_set_global(ig_qs(), 0x050008DFu, 1.f); // Survival_PlayerHasBeenPrompted: its question would stop a fight in the middle
    return true;
}
const std::vector<SwfQuad> &ig_ui_drawn() {
    osk_ui_model_tick(nullptr, &F->view, IG_DT);
    s_quads.clear();
    osk_ui_swf_draw();
    return s_quads;
}
void ig_shutdown() {
    if (!s_up) return;
    osk_ui_open(OSK_UI_NONE);
    if (s_saves) ig_saves("");
    osk_app_shutdown();
    osk_jobs_shutdown();
    s_up = false, s_read_boxes = false;
    F = nullptr;
}

bool ig_settle(u32 done_before) {
    for (int i = 0; i < 6000; i++) {
        ig_step(OskInput{});
        if (F->transitions_done > done_before && F->transition == OSK_APP_TRANSITION_NONE) return true;
    }
    return false;
}
bool ig_travel(u32 world, u32 cell, IgV3 at, f32 heading, bool came_out) {
    const u32 done = ig_step(OskInput{})->transitions_done;
    const f32 p[3] = {at.x, at.y, at.z};
    if (osk_app_travel(world, cell, p, heading) != OSK_OK) return false;
    if (came_out) osk_app_arrival_hold(p);
    if (!ig_settle(done)) return false;
    ig_idle(30);
    return F->location_form == (cell ? cell : world);
}
void ig_stand(IgV3 at, f32 heading) {
    const f32 p[3] = {at.x, at.y, at.z};
    osk_app_teleport(p, heading);
    ig_idle(8);
}

// ---------------------------------------------------------------- the crosshair
f32 ig_dist(IgV3 a, IgV3 b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
IgV3 ig_player() { return F ? IgV3{F->player_pos[0], F->player_pos[1], F->player_pos[2]} : IgV3{0, 0, 0}; }
bool ig_ref(u32 ref, IgV3 *pos, const OskWorldCell **cell, u32 *index) {
    const OskWorldCell *cells[64];
    const u32 n = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < n; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++)
            if (cells[c]->refs[i].form_id == ref) {
                const OskCellRef &r = cells[c]->refs[i];
                if (pos) *pos = {r.pos[0], r.pos[1], r.pos[2]};
                if (cell) *cell = cells[c];
                if (index) *index = i;
                return true;
            }
    return false;
}
u32 ig_offered() {
    if (F->door_target) return F->door_target;
    if (osk_app_item_info()->target_ref) return osk_app_item_info()->target_ref;
    return osk_app_item_info()->use_ref;
}
std::string ig_prompt() { return osk_app_item_info()->prompt; }
static f32 wrap(f32 a) { while (a > (f32)M_PI) a -= 2.f * (f32)M_PI; while (a < -(f32)M_PI) a += 2.f * (f32)M_PI; return a; }
static bool aim_stick(IgV3 at, OskInput *in) { // 0: it looks there already
    const f32 *v = F->view.view, *c = F->view.cam_pos;
    const f32 dx = at.x - c[0], dy = at.y - c[1], dz = at.z - c[2];
    const f32 ey = wrap(std::atan2(dx, dy) - std::atan2(-v[8], -v[9]));
    const f32 ep = std::atan2(dz, std::sqrt(dx * dx + dy * dy)) - std::asin(std::fmax(-1.f, std::fmin(1.f, -v[10])));
    in->rx = std::fmax(-1.f, std::fmin(1.f, ey * 6.f));
    in->ry = std::fmax(-1.f, std::fmin(1.f, ep * 6.f));
    return std::fabs(ey) >= 0.01f || std::fabs(ep) >= 0.01f;
}
const OskAppFrame *ig_step_at(IgV3 at, OskInput in) {
    aim_stick(at, &in);
    return ig_step(in);
}
u32 ig_aim(IgV3 at, int frames) {
    for (int i = 0; i < frames; i++) {
        OskInput in{};
        if (!aim_stick(at, &in) && i) break;
        ig_step(in);
    }
    ig_idle(2);
    return ig_offered();
}
bool ig_approach(u32 ref, f32 up) {
    IgV3 placed;
    const OskWorldCell *cell;
    u32 index;
    if (!ig_ref(ref, &placed, &cell, &index)) return false;
    const OskCellRef &r = cell->refs[index];
    IgV3 at = placed, mid = {r.sphere[0], r.sphere[1], r.sphere[2]};
    const f32 e = 0.5f * r.sphere[3];
    const auto lies = [&] { // a loose thing he brushed against has slid on: where it lies now
        f32 q[3];
        u32 w, c;
        if (!osk_quest_ref_position(ig_qs(), ref, q, &w, &c)) return;
        at = {q[0], q[1], q[2]};
        mid = {r.sphere[0] + at.x - placed.x, r.sphere[1] + at.y - placed.y, r.sphere[2] + at.z - placed.z};
    };
    static const f32 far_[] = {95.f, 130.f, 160.f, 70.f};
    for (f32 d : far_)
        for (int k = 0; k < 8; k++) {
            const f32 h = (f32)k * (f32)M_PI / 4.f;
            lies();
            const IgV3 from = {mid.x - std::sin(h) * d, mid.y - std::cos(h) * d, at.z + 8.f + up};
            ig_stand(from, h);
            f32 z = 1e9f;
            for (int i = 0; i < 90 && std::fabs(ig_player().z - z) > 0.5f && at.z - ig_player().z < 190.f; i++) z = ig_player().z, ig_idle(2); // until he stands (in a wall he never does)
            const IgV3 p = ig_player();
            if (std::fabs(p.z - at.z) > 190.f || std::hypot(p.x - from.x, p.y - from.y) > 60.f) continue; // it fell, or was pushed off
            lies();
            for (const IgV3 &a : {mid, IgV3{at.x, at.y, at.z + 40.f}, IgV3{mid.x, mid.y, mid.z + 0.4f * r.sphere[3]}, // (its edges: half under something)
                                  IgV3{mid.x + e, mid.y, mid.z}, IgV3{mid.x - e, mid.y, mid.z}, IgV3{mid.x, mid.y + e, mid.z}, IgV3{mid.x, mid.y - e, mid.z}})
                if (ig_aim(a, 25) == ref) return true;
        }
    return false;
}
bool ig_approach_actor(u32 ref) {
    OskActorState s;
    for (int k = 0; k < 10; k++) {
        if (!osk_actors_get_loaded(ref, &s)) return false;
        const f32 h = s.heading + (f32)M_PI + (f32)((k + 1) / 2) * (k & 1 ? 0.7f : -0.7f); // face to face first
        ig_stand({s.pos[0] - std::sin(h) * 90.f, s.pos[1] - std::cos(h) * 90.f, s.pos[2] + 8.f}, h);
        for (int i = 0; i < 3; i++) {
            if (!osk_actors_get_loaded(ref, &s)) return false;
            const f32 head = s.pos[2] + 0.8f * (s.cap_height > 0.f ? s.cap_height : 110.f);
            ig_aim({s.pos[0], s.pos[1], head}, 25);
            if (!osk_actors_get_loaded(ref, &s)) return false;
            // the app keeps who the crosshair is on to itself (the HUD's letters): the same question, asked again
            const IgV3 p = ig_player();
            const f32 eye[3] = {p.x, p.y, p.z + 110.f}, fwd[3] = {-F->view.view[8], -F->view.view[9], -F->view.view[10]};
            const f32 *v = F->view.view;
            const IgV3 cam = {-(v[0] * v[3] + v[4] * v[7] + v[8] * v[11]), -(v[1] * v[3] + v[5] * v[7] + v[9] * v[11]), -(v[2] * v[3] + v[6] * v[7] + v[10] * v[11])};
            OskActorPick pk;
            if (!F->door_target && ig_prompt().empty() && osk_actors_pick(eye, fwd, 200.f, OSK_ACTOR_PICK_CONE, &pk) == ref &&
                ig_ray_clear({eye[0], eye[1], eye[2]}, {s.pos[0], s.pos[1], head}) &&
                ig_ray_clear(cam, {s.pos[0], s.pos[1], head})) // crouched he may be under the table she sits at
                return true;
        }
    }
    return false;
}
bool ig_walk_to(IgV3 at, f32 near, int frames) {
    for (int i = 0; i < frames; i++) {
        const IgV3 p = ig_player();
        const f32 dx = at.x - p.x, dy = at.y - p.y;
        if (std::hypot(dx, dy) < near) return true;
        const f32 ey = wrap(std::atan2(dx, dy) - std::atan2(-F->view.view[8], -F->view.view[9]));
        OskInput in{};
        in.rx = std::fmax(-1.f, std::fmin(1.f, ey * 6.f));
        in.ly = std::fabs(ey) < 0.6f ? 1.f : 0.f;
        ig_step(in);
    }
    return std::hypot(at.x - ig_player().x, at.y - ig_player().y) < near;
}
bool ig_ray_clear(IgV3 a, IgV3 b) {
    const f32 o[3] = {a.x, a.y, a.z}, d[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
    OskWorldPickHit h;
    return !osk_world_pick_ref(o, d, ig_dist(a, b), OSK_PICK_ANY, &h);
}

// ---------------------------------------------------------------- what there is to see
OskQuestSys *ig_qs() { return osk_quest_app_sys(); }
s32 ig_var(u32 ref, const char *name, s32 none) {
    OskScriptVM *vm = osk_quest_app_vm();
    OskScriptValue v{};
    for (const std::string &n : {std::string(name), "::" + std::string(name) + "_var"}) {
        const u32 id = osk_script_name(vm, n.c_str());
        if (id != OSK_SCR_NONE && osk_script_form_get_var(vm, ref, 0, id, &v) == OSK_OK) return v.v.i;
    }
    return none;
}
OskScriptStats ig_script_stats() {
    OskScriptStats s{};
    if (osk_quest_app_vm()) osk_script_stats(osk_quest_app_vm(), &s);
    return s;
}
void ig_notices_clear() { s_notices.clear(); }
bool ig_notice(const char *part) {
    for (const std::string &s : s_notices)
        if (s.find(part) != std::string::npos) return true;
    return false;
}
std::string ig_notices() {
    std::string all;
    for (const std::string &s : s_notices) all += (all.empty() ? "\"" : ", \"") + s + "\"";
    return all.empty() ? "none" : all;
}
f32 ig_health(u32 ref) {
    const OskCombatant *c = osk_combatant_get(ref);
    return c ? c->av.cur[0] : -1.f;
}
bool ig_console(const char *line, std::string *said) {
    osk_console_clear_log();
    const int ok = osk_console_exec(line);
    if (said) {
        said->clear();
        for (u32 i = osk_console_log_count(); i-- > 0;) *said += std::string(osk_console_log_line(i)) + "\n";
    }
    return ok != 0;
}
std::vector<u8> ig_save() {
    std::vector<u8> b(8u << 20);
    OskSaveMeta m{};
    m.label = "parity", m.name = "Prisoner", m.race = 0x13746u, m.level = 1;
    b.resize(osk_app_save_state(b.data(), (u32)b.size(), &m, nullptr, nullptr));
    return b;
}
OskCrimeSave ig_crime() {
    OskCrimeSave c{};
    const std::vector<u8> b = ig_save();
    OskSaveImage img;
    u32 size = 0, version = 0;
    if (!b.empty() && osk_save_parse(b.data(), (u32)b.size(), &img) == OSK_OK)
        if (const void *p = osk_save_find(&img, OSK_SAVE_CHUNK_CRIME, &size, &version)) std::memcpy(&c, p, size < sizeof c ? size : sizeof c);
    return c;
}
std::vector<OskActorState> ig_actors() {
    std::vector<OskActorState> a(256);
    a.resize(osk_actors_list(a.data(), 256));
    return a;
}
int ig_box_answer(int button, int frames) {
    if (!osk_ui_box_active()) return 0;
    ig_idle(30); // the movie comes up
    for (int i = 0; i < button; i++) ig_press(OSK_BTN_RIGHT, 6);
    ig_press(OSK_BTN_CROSS, 2);
    return ig_until(frames, [] { return !osk_ui_box_active(); });
}
bool ig_arrived() { return F && F->transition == OSK_APP_TRANSITION_NONE; }
void ig_menus_close() {
    for (int i = 0; i < 12 && (osk_ui_active() || osk_dialogue_active()); i++) ig_press(OSK_BTN_CIRCLE, 12);
    if (osk_dialogue_active()) osk_dialogue_end();
    osk_ui_open(OSK_UI_NONE);
    ig_idle(4);
}
double ig_movie(const std::string &path) { return ui_swf.p ? swf_tonum(ui_swf.p, swf_path(ui_swf.p, path.c_str())) : NAN; }
std::string ig_movie_text(const std::string &path) {
    const SwfVal v = ui_swf.p ? swf_path(ui_swf.p, path.c_str()) : SwfVal{};
    const char *t = v.t ? swf_tostr(ui_swf.p, v) : nullptr;
    return t ? t : "";
}
std::string ig_sel() {
    if (!ui_swf.p) return "";
    for (const char *list : {"Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc", "Menu.ItemList", "DialogueMenu_mc.TopicListHolder.List_mc"}) {
        const SwfVal l = swf_path(ui_swf.p, list);
        if (l.t != SWF_OBJ) continue;
        const SwfVal e = swf_get(ui_swf.p, l, "selectedEntry");
        if (e.t != SWF_OBJ) return "";
        const char *t = swf_tostr(ui_swf.p, swf_get(ui_swf.p, e, "text"));
        return t ? t : "";
    }
    return "";
}
bool ig_menu_up(OskUiScreen s, int frames) {
    const bool up = ig_until(frames, [&] { return osk_ui_screen() == s && ui_swf.p != nullptr; });
    ig_idle(25);
    return up;
}
bool ig_pick(const char *text, int lines) {
    if (ig_sel().empty()) ig_press(OSK_BTN_RIGHT, 15); // from the categories to what is in them
    std::string seen;
    for (u32 b : {(u32)OSK_BTN_DOWN, (u32)OSK_BTN_UP})
        for (int i = 0; i < lines; i++) {
            const std::string was = ig_sel();
            if (std::getenv("IG_TRACE") && was != seen) ig_note("pick \"%s\": on \"%s\"", text, (seen = was).c_str());
            if (was.find(text) != std::string::npos) return true;
            ig_press(b, 5);
        }
    return ig_sel().find(text) != std::string::npos;
}
bool ig_pick_all(const char *text, int categories, const std::function<bool()> &also) {
    for (int k = 0; k < 2 * categories; k++) { // down through them, then up
        if (ig_pick(text, 25) && (!also || also())) return true;
        ig_press(OSK_BTN_LEFT, 12);
        ig_press(k < categories ? OSK_BTN_DOWN : OSK_BTN_UP, 10);
        ig_press(OSK_BTN_RIGHT, 12);
    }
    return false;
}
bool ig_hud_says(const char *part) {
    const OskHudList *l = osk_app_hud();
    std::string all;
    for (u32 i = 0; l && i < l->text_count; i++) all += std::string(l->texts[i].text) + "\n";
    return all.find(part) != std::string::npos;
}
bool ig_talk_to(u32 ref) {
    for (int k = 0; k < 8; k++) {
        if (k > 1) ig_idle(150); // (busy in a scene with somebody else)
        ig_menus_close();
        if (!ig_approach_actor(ref)) continue;
        ig_press(OSK_BTN_CROSS, 2);
        if (osk_dialogue_active() && osk_dialogue_view()->speaker == ref) return true;
    }
    return false;
}
bool ig_talk_choices(int frames) {
    for (int i = 0; i < frames; i += 10) {
        if (!osk_dialogue_active()) return false;
        const OskDialogueView *v = osk_dialogue_view();
        if (!v->speaking && v->nchoices) return ig_idle(12), true;
        if (i % 40 == 30) ig_press(OSK_BTN_CROSS, 9); // (as a player in a hurry)
        else ig_idle(10);
    }
    return false;
}
bool ig_talk_pick(const char *part) {
    if (!ig_talk_choices()) return false;
    const u32 turn = osk_dialogue_view()->turn;
    if (!ig_pick(part, 40)) return false;
    ig_press(OSK_BTN_CROSS, 4);
    return ig_until(30, [&] { return osk_dialogue_view()->turn != turn || !osk_dialogue_active(); });
}
void ig_budget(const char *when) {
    const OskResStats r = *osk_res_stats();
    IG_CHECK(r.gpu_alloc_failures == 0, "%s: no GPU allocation refused (%u)", when, (unsigned)r.gpu_alloc_failures);
    IG_CHECK(osk_frame_failures() == 0, "%s: no frame allocation refused (%u)", when, (unsigned)osk_frame_failures());
    const OskScriptStats s = ig_script_stats();
    ig_note("%s: scripts: %u errors, %u events dropped, %u stacks live (peak %u), %.1f of %.1f MB", when, (unsigned)s.errors, (unsigned)s.events_dropped,
            (unsigned)s.stacks_live, (unsigned)s.stacks_peak, (double)s.heap_used / 1e6, (double)s.mem_total / 1e6);
    const char *what[16];
    u32 count[16];
    const u32 n = osk_quest_app_vm() ? osk_script_error_kinds(osk_quest_app_vm(), what, count, 16) : 0;
    for (u32 i = 0; i < n; i++) ig_note("  script error x%u: %s", (unsigned)count[i], what[i]);
}

// ---------------------------------------------------------------- fighting
static bool drawn() { return osk_app_combat_info()->weapon_drawn != 0; }
void ig_lower() {
    for (int i = 0; i < 3 && drawn(); i++) ig_press(OSK_BTN_SQUARE, 45);
}
void ig_arm(IgArm with, u32 form) {
    static const u32 SWORD = 0x12EB7, BOW = 0x13985, ARROW = 0x1397D;
    OskInventory *inv = osk_inv_player();
    if (osk_dialogue_active() || osk_ui_active()) ig_menus_close(); // (somebody has come up to talk: no hands then)
    ig_lower();
    const u32 w = with == IG_BOW ? BOW : with == IG_SWORD ? form ? form : SWORD : 0;
    if (w) {
        if (!osk_inv_count(inv, w)) osk_inv_add(inv, w, 1, 0);
        if (w == BOW && osk_inv_count(inv, ARROW) < 60) osk_inv_add(inv, ARROW, 100, 0);
        if (w == BOW) osk_inv_equip(ARROW, 1);
        osk_inv_equip(w, 1);
        app_magic_weapon_taken(); // (the inventory menu's hook: the spell leaves that hand)
    } else if (osk_app_ui_magic()) {
        OskUiSpell sp[128];
        const u32 n = osk_app_ui_magic()->list(sp, 128);
        bool on = false;
        for (u32 i = 0; i < n; i++) on = on || (sp[i].form == form && (sp[i].equip & (with == IG_SHOUT ? 1 : 2 | 1)));
        if (!on) osk_app_ui_magic()->select(form, 0);
    }
    ig_idle(10);
    if (with != IG_SHOUT)
        for (int i = 0; i < 3 && !drawn(); i++) ig_press(OSK_BTN_SQUARE, 45);
}
IgFight ig_fight(u32 ref, IgArm with, f32 dist, int blows, bool until_hit) {
    IgFight r;
    OskActorState s;
    for (int b = 0; b < blows; b++) {
        if (osk_actors_is_dead(ref) || !osk_actors_get_loaded(ref, &s)) break;
        if (osk_dialogue_active()) ig_menus_close(); // (a guard with a word for the player)
        if (b % 3 == 0 && !s.dead) { // near it, where the eye has it in view
            const IgV3 foe = {s.pos[0], s.pos[1], s.pos[2] + 0.6f * (s.cap_height > 0.f ? s.cap_height : 100.f)};
            for (int k = 0; k < 8; k++) {
                const f32 h = s.heading + (f32)M_PI + (f32)k * (f32)M_PI / 4.f;
                ig_stand({s.pos[0] - std::sin(h) * dist, s.pos[1] - std::cos(h) * dist, s.pos[2] + 10.f}, h);
                const IgV3 p = ig_player();
                if (std::fabs(p.z - s.pos[2]) < 90.f && ig_ray_clear({p.x, p.y, p.z + 110.f}, foe)) break;
            }
        }
        for (int i = 0; i < 2 && osk_actors_get_loaded(ref, &s); i++) ig_aim({s.pos[0], s.pos[1], s.pos[2] + 0.55f * (s.cap_height > 0.f ? s.cap_height : 100.f)}, 12);
        if (r.before < 0.f) r.before = ig_health(ref);
        const f32 was = ig_health(ref);
        r.blows++;
        if (with == IG_SWORD) ig_press(OSK_BTN_R, 24);
        else if (with == IG_BOW) ig_hold(OSK_BTN_R, 55), ig_idle(35);
        else if (with == IG_SPELL) ig_hold(OSK_BTN_R, 45), ig_idle(30);
        else ig_hold(OSK_BTN_SQUARE, 45), ig_idle(40);
        const f32 now = ig_health(ref);
        if (now >= 0.f && now < was - 0.01f) r.hit = true;
        const OskCombatant *c = osk_combatant_get(ref);
        if (c && (c->flags & OSK_CBT_F_HOSTILE)) r.hostile = true;
        if (until_hit && r.hit) break;
    }
    r.after = ig_health(ref);
    r.dead = osk_actors_is_dead(ref) != 0;
    return r;
}
