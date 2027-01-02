// Scenario 9: the menus over the running game. When it saves by itself, as TESV.exe does; that no menu, box or
// conversation, in any order, leaves the player stuck.
#include "ingame_harness.h"

#include <unistd.h>

static const u32 INN = 0x133C6, INN_EXIT = 0x13419, ORGNAR = 0x13486;

// ---------------------------------------------------------------- saving
static bool wrote(size_t before, int auto_, const char *what, int frames = 900) { // one more file of that kind
    const bool more = ig_until(frames, [&] { return ig_written().size() > before; });
    ig_idle(5);
    const int slot = more ? ig_written().back().slot : -1;
    const bool ok = more && ig_written().size() == before + 1 && ig_written().back().result == OSK_OK && (auto_ ? osk_save_slot_is_auto(slot) : slot == OSK_SAVE_SLOT_QUICK);
    IG_CHECK(ok, "%s: saved once, slot %d (%zu files)", what, slot, ig_written().size() - before);
    return ok;
}
static f32 saved_hour(int slot) { // the time of day in a file
    char path[300];
    osk_save_slot_path(slot, path, sizeof path);
    OskSaveHeader h{};
    return osk_save_read_header(path, &h) == OSK_OK ? h.game_hour : -1.f;
}
static bool in_file(int slot) { // indoors
    char path[300];
    osk_save_slot_path(slot, path, sizeof path);
    OskSaveHeader h{};
    return osk_save_read_header(path, &h) == OSK_OK && h.interior_cell != 0;
}
static void in_chargen(bool on) { // Game.SetInChargen(on, on, false), as a script calls it
    void *user = nullptr;
    const OskScriptNativeFn fn = osk_script_native_fn(osk_quest_app_vm(), "Game", "SetInChargen", &user);
    OskScriptCall c{};
    OskScriptValue a[3] = {};
    for (OskScriptValue &v : a) v.type = OSK_SCR_T_BOOL;
    a[0].v.i = a[1].v.i = on;
    c.vm = osk_quest_app_vm(), c.args = a, c.argc = 3;
    if (fn) fn(&c, user);
}
static bool open_menu(OskUiScreen s) {
    osk_ui_open(s), osk_app_pause(1);
    return ig_menu_up(s);
}

static void saves() {
    char dir[] = "/tmp/osk_ig_XXXXXX";
    if (!mkdtemp(dir)) return;
    ig_saves(std::string(dir) + "/");
    ig_idle(60);
    IG_CHECK(ig_written().empty(), "nothing is saved for no reason");

    ig_until(1200, [] { return !osk_dialogue_active(); }); // (somebody may have come up to him: no saving then)
    size_t n = ig_written().size();
    ig_notices_clear();
    OskInput in{};
    in.buttons = OSK_BTN_L | OSK_BTN_START, in.pressed = OSK_BTN_START;
    ig_step(in);
    wrote(n, 0, "L + START, the quick save");

    n = ig_written().size();
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(ig_approach(INN_EXIT), "the inn's door is offered");
    ig_press(OSK_BTN_CROSS, 0);
    ig_until(120, [&] { return ig_frame()->transition != OSK_APP_TRANSITION_NONE; });
    ig_settle(done);
    if (wrote(n, 1, "through a load door")) IG_CHECK(!in_file(ig_written().back().slot), "on the far side of it");

    n = ig_written().size(); // waiting: TESV.exe saves before the first hour
    const f32 hour = ig_frame()->hour;
    osk_ui_open_wait(0), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_WAIT), "the wait menu");
    ig_press(OSK_BTN_RIGHT, 6), ig_press(OSK_BTN_RIGHT, 6);
    ig_press(OSK_BTN_CROSS, 4);
    if (wrote(n, 1, "waiting", 400)) {
        const f32 at = saved_hour(ig_written().back().slot);
        IG_CHECK(std::fabs(at - hour) < 0.5f, "before the hours go by (%.2f, it was %.2f)", (double)at, (double)hour);
    }
    ig_until(600, [] { return !osk_ui_active(); });
    ig_idle(30);
    IG_CHECK(ig_written().size() == n + 1, "and not again after them");
    IG_CHECK(!osk_ui_active() && !osk_app_is_paused(), "the game goes on after the wait");

    OskAutosaveConfig cfg; // the settings
    osk_save_autosave_get_config(&cfg);
    OskAutosaveConfig off = cfg;
    off.on_wait = 0;
    osk_save_autosave_configure(&off);
    n = ig_written().size();
    osk_ui_open_wait(0), osk_app_pause(1);
    ig_menu_up(OSK_UI_WAIT);
    ig_press(OSK_BTN_CROSS, 4);
    ig_until(600, [] { return !osk_ui_active(); });
    ig_idle(60);
    IG_CHECK(ig_written().size() == n, "\"Save on Wait\" off: it waits and saves nothing");
    osk_save_autosave_configure(&cfg);

    // "Save on Pause": 15 minutes after the last save, whatever was going on meanwhile
    n = ig_written().size();
    IG_CHECK(open_menu(OSK_UI_TWEEN), "the character menu");
    ig_idle(60);
    IG_CHECK(ig_written().size() == n, "a save not long ago: opening it saves nothing");
    ig_menus_close();
    osk_save_autosave_tick(15.f * 60.f, 0);
    open_menu(OSK_UI_TWEEN);
    wrote(n, 1, "the character menu after a quarter of an hour", 300);
    ig_menus_close();

    // the map's fast travel: the file is from where one left
    n = ig_written().size();
    ig_until(900, [] { return !osk_app_no_travel(); }); // (a wolf may be about)
    const char *no = osk_app_no_travel();
    IG_CHECK(!no, "outside, nobody near: it is possible (%s)", no ? no : "");
    const f32 to[3] = {21000.f, -9000.f, 0.f};
    const u32 came = ig_frame()->transitions_done;
    const IgV3 from = ig_player();
    IG_CHECK(osk_app_fast_travel(IG_TAMRIEL, to, 0.f) == OSK_OK, "off to Whiterun's stables");
    ig_settle(came);
    if (wrote(n, 1, "fast travel")) {
        char path[300];
        osk_save_slot_path(ig_written().back().slot, path, sizeof path);
        OskSaveHeader h{};
        osk_save_read_header(path, &h);
        const f32 d = std::hypot(h.pos[0] - from.x, h.pos[1] - from.y);
        IG_CHECK(d < 500.f, "from before it (%.0f units from there)", (double)d);
    }

    // Game.SetInChargen: neither saving nor waiting
    in_chargen(true);
    n = ig_written().size();
    ig_notices_clear();
    IG_CHECK(!osk_app_saves_allowed() && osk_app_no_rest(0) != nullptr, "a script forbids saving and waiting (\"%s\")", osk_app_no_rest(0) ? osk_app_no_rest(0) : "");
    ig_step(in);
    ig_idle(60);
    IG_CHECK(ig_written().size() == n, "no quick save then");
    in_chargen(false);
    ig_saves("");
    const std::string rm = std::string("rm -r ") + dir;
    if (std::system(rm.c_str())) ig_note("%s is left", dir);
}

// ---------------------------------------------------------------- never stuck
static std::string where() {
    char b[160];
    const OskDialogueView *v = osk_dialogue_view();
    std::snprintf(b, sizeof b, "screen %d, box %d, paused %d, talking %d (speaking %d, %u choices)", (int)osk_ui_screen(), osk_ui_box_active(), osk_app_is_paused(), osk_dialogue_active(),
                  v->speaking, (unsigned)v->nchoices);
    return b;
}
static bool free_again(int presses = 25) { // CIRCLE, or CROSS on a box, is all a player has: back in the game
    for (int i = 0; i < presses; i++) {
        if (!osk_ui_active() && !osk_dialogue_active() && !osk_app_is_paused()) return true;
        if (ig_frame()->transition != OSK_APP_TRANSITION_NONE) ig_idle(40);
        else ig_press(osk_ui_box_active() ? OSK_BTN_CROSS : OSK_BTN_CIRCLE, 20);
    }
    return !osk_ui_active() && !osk_dialogue_active() && !osk_app_is_paused();
}
static bool walks() { // the stick moves the player: the game has the pad
    const IgV3 at = ig_player();
    f32 went[4];
    int k = 0;
    for (const auto &d : {std::pair<f32, f32>{0.f, 1.f}, {0.f, -1.f}, {1.f, 0.f}, {-1.f, 0.f}}) {
        ig_hold(0, 25, d.first, d.second);
        if ((went[k++] = ig_dist(at, ig_player())) > 15.f) {
            if (k > 2) ig_note("only sideways: something before and behind the player at (%.0f %.0f %.0f)", (double)at.x, (double)at.y, (double)at.z);
            return true;
        }
    }
    ig_note("stuck at (%.0f %.0f %.0f): %.0f %.0f %.0f %.0f units", (double)at.x, (double)at.y, (double)at.z, (double)went[0], (double)went[1], (double)went[2], (double)went[3]);
    for (const OskActorState &a : ig_actors())
        if (a.loaded && std::hypot(a.pos[0] - at.x, a.pos[1] - at.y) < 120.f) ig_note("  %08X at (%.0f %.0f %.0f)%s", (unsigned)a.ref_id, (double)a.pos[0], (double)a.pos[1], (double)a.pos[2], a.dead ? ", dead" : "");
    return false;
}

static bool takes_choice() { // CROSS, again if the list was still sliding in
    const u32 turn = osk_dialogue_view()->turn;
    for (int k = 0; k < 4; k++) {
        ig_press(OSK_BTN_CROSS, 6);
        if (ig_until(25, [&] { return osk_dialogue_view()->turn != turn || !osk_dialogue_active(); })) return true;
    }
    return false;
}
static void talk_and_menus() {
    if (!ig_talk_to(ORGNAR)) { IG_CHECK(false, "talking to Orgnar"); return; }
    // the character menu, the journal and Favorites are the walking player's: not now
    for (u32 b : {(u32)OSK_BTN_SELECT, (u32)OSK_BTN_START}) {
        ig_hold(b, 2, 0.f, 0.f), ig_idle(20);
        IG_CHECK(osk_ui_screen() == OSK_UI_NONE && osk_dialogue_active(), "%s opens nothing while talking (%s)", b == OSK_BTN_SELECT ? "SELECT" : "START", where().c_str());
    }
    // a line's script opens a menu in the middle of it (OpenInventory, ShowBarterMenu, ShowGiftMenu): Alvor's "take what
    // you need", a follower's "I need to trade some things with you"
    for (int speaking : {1, 0}) {
        if (!osk_dialogue_active() && !ig_talk_to(ORGNAR)) { IG_CHECK(false, "talking to Orgnar"); return; }
        if (!speaking) ig_talk_choices();
        osk_ui_open_container(ORGNAR, 0x13486, OSK_CONT_KIND_CORPSE, 0, "Orgnar", 0.f);
        osk_app_pause(1);
        IG_CHECK(ig_menu_up(OSK_UI_CONTAINER), "his things open over the %s", speaking ? "line he is saying" : "choices");
        ig_press(OSK_BTN_CIRCLE, 30);
        IG_CHECK(!osk_ui_active() && !osk_app_is_paused(), "CIRCLE closes them (%s)", where().c_str());
        IG_CHECK(osk_dialogue_active() && ig_talk_choices(), "the talk goes on (%s)", where().c_str());
        IG_CHECK(takes_choice(), "and its choices are heard (%s)", where().c_str());
    }
    IG_CHECK(free_again(), "CIRCLE ends the talk (%s)", where().c_str());

    // the next conversation begins while the last one's words still fade
    for (int gap : {1, 8, 20, 29}) {
        if (!ig_talk_to(ORGNAR) || !ig_talk_choices()) { IG_CHECK(false, "talking to Orgnar"); return; }
        ig_press(OSK_BTN_CIRCLE, gap);
        ig_until(60, [] { return !osk_dialogue_active(); });
        const bool on = osk_dialogue_begin(ORGNAR) != 0;
        const bool choices = on && ig_talk_choices();
        const bool up = choices && ig_until(60, [] { return ig_movie("DialogueMenu_mc.eMenuState") == 1.; });
        IG_CHECK(up, "he is spoken to again %d frames later: his choices are up (state %.0f, %s)", gap, ig_movie("DialogueMenu_mc.eMenuState"), where().c_str());
        IG_CHECK(takes_choice(), "and can be taken (%s)", where().c_str());
        IG_CHECK(free_again(), "and left (%s)", where().c_str());
        // (what he was asked for he says to its end, and it is done: his goods are shown)
        ig_until(150, [] { return osk_ui_screen() != OSK_UI_NONE; }), ig_menus_close(), ig_idle(20);
    }
}

// Whatever the pad does, a few presses of CIRCLE lead back to the game.
static void mash(u32 seed, int frames) {
    static const u32 k_b[] = {OSK_BTN_CROSS, OSK_BTN_CROSS, OSK_BTN_CIRCLE, OSK_BTN_SQUARE, OSK_BTN_TRIANGLE, OSK_BTN_UP, OSK_BTN_DOWN, OSK_BTN_LEFT, OSK_BTN_RIGHT, OSK_BTN_SELECT, OSK_BTN_SELECT, OSK_BTN_START, OSK_BTN_L, OSK_BTN_R};
    u32 r = seed;
    auto rnd = [&] { return r = r * 1664525u + 1013904223u, r >> 10; };
    std::set<int> seen;
    int talks = 0, boxes = 0;
    for (int i = 0; i < frames;) {
        if (!osk_ui_active() && !osk_dialogue_active() && rnd() % 6 == 0) (void)osk_dialogue_begin(ORGNAR);
        if (osk_ui_screen() == OSK_UI_TITLE) osk_ui_open(OSK_UI_NONE); // (quit to the title: the front end's)
        const u32 b = k_b[rnd() % OSK_ARRAY_COUNT(k_b)] | (rnd() % 8 == 0 ? k_b[rnd() % OSK_ARRAY_COUNT(k_b)] : 0u);
        const int n = 1 + (int)(rnd() % 12), after = (int)(rnd() % 14);
        ig_hold(b, n), ig_idle(after);
        i += n + after;
        seen.insert((int)osk_ui_screen()), talks += osk_dialogue_active(), boxes += osk_ui_box_active();
    }
    const std::string at = where();
    IG_CHECK(free_again(40), "mashed the pad for %d frames (seed %u: %zu screens, talk %d, boxes %d), ended at %s; CIRCLE leads back (%s)", frames, seed, seen.size(), talks, boxes, at.c_str(), where().c_str());
    ig_menus_close();
    IG_CHECK(walks(), "and the player walks (%s)", where().c_str());
}

// Every menu by itself, with the pad mashed in it: a few presses of CIRCLE close it, and it is a menu again the next time.
static void press_at_random(u32 *r, int frames) {
    static const u32 k_b[] = {OSK_BTN_CROSS, OSK_BTN_CROSS, OSK_BTN_SQUARE, OSK_BTN_TRIANGLE, OSK_BTN_UP, OSK_BTN_DOWN, OSK_BTN_LEFT, OSK_BTN_RIGHT, OSK_BTN_SELECT, OSK_BTN_L, OSK_BTN_R, OSK_BTN_CIRCLE};
    auto rnd = [&] { return *r = *r * 1664525u + 1013904223u, *r >> 10; };
    for (int i = 0; i < frames && osk_ui_active();) {
        const u32 b = k_b[rnd() % (OSK_ARRAY_COUNT(k_b) - (rnd() % 4 ? 1 : 0))] | (rnd() % 10 == 0 ? k_b[rnd() % OSK_ARRAY_COUNT(k_b)] : 0u);
        const int n = 1 + (int)(rnd() % 8), after = (int)(rnd() % 12);
        ig_hold(b, n), ig_idle(after);
        i += n + after;
    }
}
static u32 bench(int nth) { // the nth kind of workbench there is
    const OskRecLookup *t = ui_tab("UFRN");
    std::set<int> seen;
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecFurn f;
        if (!osk_rec_lookup_row_at(t, i, &f, sizeof f) || !f.bench || !seen.insert(f.bench).second) continue;
        if ((int)seen.size() == nth + 1) return t->keys[i];
    }
    return 0;
}
static const OskUiGift GIFT = [] { OskUiGift g{}; g.target_ref = ORGNAR, g.target_base = 0x13486, g.name = "Orgnar"; return g; }();
static void every_menu() {
    OskInventory *inv = osk_inv_player();
    for (const auto &[form, n] : std::map<u32, int>{{0x1397D, 60}, {0xF, 900}, {0xA, 20}, {0x5ACE4, 12}, {0x800E4, 12}, {0xDB5D2, 12}, {0x77E1C, 9}, {0x3EADD, 7}, {0x12EB7, 2}, {0x12E49, 1}})
        osk_inv_add(inv, form, n, 0);
    struct Case { std::string name; OskUiScreen up; std::function<bool()> open; };
    std::vector<Case> all;
    for (OskUiScreen s : {OSK_UI_INVENTORY, OSK_UI_MAGIC, OSK_UI_TWEEN, OSK_UI_SKILLS, OSK_UI_MAP, OSK_UI_PAUSE, OSK_UI_FAVORITES}) {
        static const std::map<int, const char *> k = {{OSK_UI_INVENTORY, "inventory"}, {OSK_UI_MAGIC, "magic"}, {OSK_UI_TWEEN, "character menu"}, {OSK_UI_SKILLS, "skills"}, {OSK_UI_MAP, "map"}, {OSK_UI_PAUSE, "journal"}, {OSK_UI_FAVORITES, "favorites"}};
        all.push_back({k.at(s), s, [s] { s == OSK_UI_INVENTORY ? osk_ui_open_inventory() : osk_ui_open(s); return true; }});
    }
    all.push_back({"container", OSK_UI_CONTAINER, [] { return osk_ui_open_container(ORGNAR, 0x13486, OSK_CONT_KIND_CORPSE, 0, "Orgnar", 0.f) != 0; }});
    all.push_back({"barter", OSK_UI_BARTER, [] { OskUiBarter b{}; b.chest = ORGNAR, b.base = 0x13486, b.name = "Orgnar"; return osk_ui_open_barter(&b) != 0; }});
    all.push_back({"gift", OSK_UI_GIFT, [] { return osk_ui_open_gift(&GIFT) != 0; }});
    all.push_back({"training", OSK_UI_TRAIN, [] { osk_ui_open_train(3, 50, "Smithing"); return true; }});
    all.push_back({"lock", OSK_UI_LOCK, [] { osk_ui_open_lock(0, 25); return true; }});
    all.push_back({"wait", OSK_UI_WAIT, [] { osk_ui_open_wait(0); return true; }});
    all.push_back({"book", OSK_UI_BOOK, [] { // any that can be read
        const OskRecLookup *t = ui_tab("BOOK");
        for (u32 i = 0; t && i < t->hdr.count; i++) if (osk_ui_open_book(t->keys[i], 0, 0, 0)) return true;
        return false;
    }});
    for (int i = 0; u32 f = bench(i); i++) all.push_back({"bench " + std::to_string(i), OSK_UI_CRAFT, [f] { return osk_ui_open_craft(f) != 0; }});
    u32 r = 99u + (std::getenv("IG_SEED") ? (u32)std::atoi(std::getenv("IG_SEED")) : 0u);
    const char *one = std::getenv("IG_MENU");
    for (const Case &c : all) {
        if (one && c.name.find(one) == std::string::npos) continue;
        for (int round = 0; round < 4; round++) {
            const u32 seed = r;
            if (!c.open()) { IG_CHECK(false, "%s opens", c.name.c_str()); break; }
            osk_app_pause(1);
            if (!ig_menu_up(c.up)) { IG_CHECK(false, "%s: its movie is up (round %d, %s)", c.name.c_str(), round, where().c_str()); osk_ui_open(OSK_UI_NONE); ig_idle(10); break; }
            press_at_random(&r, 400);
            const std::string at = where();
            const bool ok = free_again(40);
            if (!ok || round == 3) IG_CHECK(ok, "%s: mashed (seed %u), at %s, CIRCLE closes it (%s)", c.name.c_str(), seed, at.c_str(), where().c_str());
            if (!ok) { osk_ui_open(OSK_UI_NONE); ig_idle(10); }
        }
    }
    IG_CHECK(free_again() && walks(), "and the player walks");
}

// Survival Mode's own row in the gameplay settings (the movie has it, and drops it when nobody answers for it).
static void survival_row() {
    char says[900];
    osk_quest_set_global(ig_qs(), 0x050008DFu, 0.f); // (the harness keeps its question back)
    osk_app_survival_says(-1, says, sizeof says);
    const bool there = ig_until(900, [&] { if (osk_ui_box_active()) ig_box_answer(0); osk_app_survival_says(-1, says, sizeof says); return std::strstr(says, "allowed 1") != nullptr; }); // (its question at the start is answered)
    osk_app_survival_says(1, says, sizeof says);
    if (!there) { ig_note("this data has no Survival Mode"); return; }
    ig_menus_close(), ig_idle(20);
    ig_press(OSK_BTN_START, 30);
    for (int i = 0; i < 2; i++) ig_press(OSK_BTN_R, 30); // System
    for (int i = 0; i < 4; i++) ig_press(OSK_BTN_DOWN, 15); // Settings
    for (int i = 0; i < 2; i++) ig_press(OSK_BTN_CROSS, 30); // Gameplay
    for (int i = 0; i < 2; i++) ig_press(OSK_BTN_DOWN, 15);
    ig_press(OSK_BTN_CROSS, 15);
    osk_app_survival_says(-1, says, sizeof says);
    IG_CHECK(std::strncmp(says, "off", 3) == 0, "the settings switch Survival Mode off (%.40s)", says);
    ig_menus_close();
    osk_app_survival_says(0, says, sizeof says);
}

void ig_menus(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(false);
    survival_row(); // (out of doors: the plugin asks nobody under a roof)
    ig_console("tgm"); // (mashing the pad starts fights)
    IG_CHECK(ig_travel(0, INN, {0.f, -200.f, 10.f}, 0.f), "in the Sleeping Giant Inn");
    { // caught in the corner of the bar, against its barrel: he gets out by pushing the stick
        ig_stand({-1252.f, 131.f, 8.f}, 0.f);
        const IgV3 in = ig_player();
        ig_hold(0, 90, 0.f, 1.f);
        const IgV3 out = ig_player();
        IG_CHECK(ig_dist(in, out) > 8.f && ig_dist(in, out) < 400.f && walks(), "caught in the bar's corner the player gets free (%.0f units off)", (double)ig_dist(in, out));
        ig_travel(0, INN, {0.f, -200.f, 10.f}, 0.f);
    }
    ig_idle(120);
    const char *only = std::getenv("IG_ONLY"); // a part of it, by hand: talk, menus, mash, saves
    const auto part = [&](const char *name) { return !only || std::strstr(only, name); };
    if (part("talk")) talk_and_menus();
    if (part("menus")) every_menu();
    if (part("mash"))
        for (u32 s : {1u, 7u, 42u}) mash(std::getenv("IG_SEED") ? s + (u32)std::atoi(std::getenv("IG_SEED")) : s, 1500);
    if (ig_frame()->location_form != INN) ig_travel(0, INN, {0.f, -200.f, 10.f}, 0.f);
    if (part("saves")) saves();
}
