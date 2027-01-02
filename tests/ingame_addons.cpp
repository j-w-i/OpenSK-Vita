// Scenarios 60 and 61: a home of Hearthfire's, and the stations and menus of all three add-ons. They need data with the add-ons
// (scripts/convert_all.py with the plugins beside Skyrim.esm) and are left out without them.
#include "ingame_harness.h"
extern "C" {
#include "game/stats.h"
#include "ui/ui_swf_int.h"
}

namespace {
constexpr u32 MANOR = 0x03002FEC, LIBRARY = 0x03008839, GREENHOUSE = 0x0300C936, ARMORY = 0x0300C591;
bool wanted(const char *n) { const char *o = std::getenv("IG_ONLY"); return !o || std::strstr(n, o); }
s32 have(u32 f) { return osk_inv_count(osk_inv_player(), f); }
void say(const char *f, u32 a, u32 b = 0) { char t[96]; std::snprintf(t, sizeof t, f, (unsigned)a, (unsigned)b); ig_console(t); ig_idle(4); }
bool there(u32 item) { OskItemInfo it; return osk_items_get(item, &it) != 0; }
bool left_out(u32 item) {
    if (there(item)) return false;
    std::printf("SKIP: this data is without the add-ons\n");
    IG_CHECK(true, "left out: this data is without the add-ons");
    return true;
}
bool at(u32 ref) {
    for (f32 up : {0.f, 40.f, -40.f, 80.f})
        if (ig_approach(ref, up) && (ig_idle(10), ig_offered() == ref)) return true;
    return false;
}

// ---- a home
// A shelf is a container its script opens for the player (activated, the shelf itself does nothing).
void shelf() {
    constexpr u32 SHELF = 0x03008830;
    if (!at(SHELF)) { IG_CHECK(false, "the bookshelf is offered (\"%s\")", ig_prompt().c_str()); return; }
    ig_press(OSK_BTN_CROSS, 6);
    if (ig_until(60, [] { return osk_ui_box_active() != 0; })) ig_note("the first time it says what a shelf is for"), ig_idle(30), ig_box_answer(0);
    const bool up = ig_menu_up(OSK_UI_CONTAINER, 300);
    IG_CHECK(up, "a bookshelf opens as a container, also after the box of its first use (screen %d, box %d)", (int)osk_ui_screen(), osk_ui_box_active());
    ig_menus_close(), ig_idle(30);
}
// A plaque takes the weapon in hand, holds it, and gives the same one back.
void rack() {
    constexpr u32 RACK = 0x0300C5B0, SWORD = 0x00012EB7;
    say("set WRackGlobal to %u", 1), say("player.additem %08x 1", SWORD);
    const s32 had = have(SWORD);
    ig_arm(IG_SWORD, SWORD), ig_lower(), ig_idle(60);
    if (!at(RACK)) { IG_CHECK(false, "the plaque is offered (\"%s\")", ig_prompt().c_str()); return; }
    ig_press(OSK_BTN_CROSS, 6);
    IG_CHECK(ig_until(300, [=] { return have(SWORD) == had - 1; }), "the sword goes to the plaque (%d of %d left)", (int)have(SWORD), (int)had);
    ig_idle(300);
    IgV3 rack{}, hangs{};
    ig_ref(RACK, &rack);
    for (u32 ref = 0xFF000001u; ref < 0xFF000400u && hangs.z == 0.f; ref++) { // the thing the script has put there
        f32 p[3];
        u32 w = 0, c = 0;
        if (osk_quest_ref_position(ig_qs(), ref, p, &w, &c) && std::hypot(p[0] - rack.x, p[1] - rack.y) < 80.f && std::fabs(p[2] - rack.z) < 200.f) hangs = {p[0], p[1], p[2]};
    }
    std::string says;
    for (int k = 0; k < 9 && says.find("Iron Sword") == std::string::npos; k++) ig_aim({hangs.x, hangs.y, hangs.z + (f32)(k - 4) * 8.f}, 30), says = ig_prompt();
    IG_CHECK(says.find("Iron Sword") != std::string::npos, "it hangs there (\"%s\", %.0f %.0f %.0f)", says.c_str(), (double)hangs.x, (double)hangs.y, (double)hangs.z);
    ig_press(OSK_BTN_CROSS, 6);
    IG_CHECK(ig_until(300, [=] { return have(SWORD) == had; }), "and is taken down again (%d of %d)", (int)have(SWORD), (int)had);
}
// A planter takes what is given to it; the plant stands there, and gives its harvest once.
void garden() {
    constexpr u32 PLANTER = 0x0300C929, GOURD = 0x0010D666;
    say("player.additem %08x 2", GOURD);
    if (!at(PLANTER)) { IG_CHECK(false, "the planter is offered (\"%s\")", ig_prompt().c_str()); return; }
    ig_press(OSK_BTN_CROSS, 6);
    if (ig_until(60, [] { return osk_ui_box_active() != 0; })) ig_note("it says something first"), ig_idle(30), ig_box_answer(0);
    IG_CHECK(ig_menu_up(OSK_UI_GIFT, 300), "it asks what to plant (screen %d)", (int)osk_ui_screen());
    const bool found = ig_pick("Gourd");
    ig_press(OSK_BTN_CROSS, 30);
    if (osk_ui_active()) ig_menus_close();
    IG_CHECK(found && ig_until(120, [] { return have(0x0010D666) == 1; }), "a gourd is planted (%d left)", (int)have(GOURD));
    if (ig_until(120, [] { return osk_ui_box_active() != 0; })) ig_idle(30), ig_box_answer(0); // how long it takes
    ig_idle(120);
    IG_CHECK(ig_travel(0, 0x03004849, {400.f, -1700.f, 20.f}, 3.14f), "away for a while"), ig_console("set gamedayspassed to 40"), ig_idle(60);
    IG_CHECK(ig_travel(0, MANOR, {-500.f, 330.f, 20.f}, 0.f), "and back"), ig_idle(120);
    const s32 had = have(GOURD);
    IgV3 p{};
    ig_ref(PLANTER, &p);
    const auto harvest = [&] {
        for (f32 up : {30.f, 10.f, 50.f, 0.f}) if (at(PLANTER) || ig_offered()) { if (ig_aim({p.x, p.y, p.z + up}, 30), ig_prompt().find("Gourd") != std::string::npos) return true; }
        return false;
    };
    IG_CHECK(harvest(), "it has grown (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 60);
    IG_CHECK(have(GOURD) > had, "it is harvested (%d, then %d)", (int)had, (int)have(GOURD));
    const s32 got = have(GOURD);
    if (harvest()) ig_press(OSK_BTN_CROSS, 60);
    IG_CHECK(have(GOURD) == got, "once (%d, then %d; \"%s\")", (int)got, (int)have(GOURD), ig_prompt().c_str());
}
// A bed that is a script's (the vampires' coffin) says what it is for.
void coffin() {
    constexpr u32 COFFIN = 0x03000802;
    IG_CHECK(ig_travel(0, 0x03004849, {400.f, -1700.f, 20.f}, 3.14f), "in the cellar"), say("%08x.enable", COFFIN), ig_idle(30);
    IG_CHECK(at(COFFIN) && ig_prompt().find("Sleep") != std::string::npos, "the coffin says \"%s\"", ig_prompt().c_str());
}

// ---- stations and menus
u32 rows() { const double n = ig_movie("Menu.ItemList.entryList.length"); return n > 0. ? (u32)n : 0; }
// Each station lists what the original's does (recipes by their keyword and conditions; shown without the materials).
void stations() {
    constexpr u32 STAFFS = 0x04017736;
    static const struct { u32 bench; const char *what; u32 least; } k[] = {{0x0402B074, "the Skaal's forge", 180}, {0x0200F812, "the Dawnguard's forge", 180}, {0x0300283F, "the oven", 12}};
    for (const char *perk : {"cb40d", "cb40e", "cb40f", "cb410", "cb412", "cb413", "cb414", "cb411"}) { char t[48]; std::snprintf(t, sizeof t, "player.addperk 000%s", perk); ig_console(t); }
    const auto listed = [](u32 bench) {
        osk_ui_open_craft(bench), osk_app_pause(1);
        const u32 n = ig_menu_up(OSK_UI_CRAFT) ? rows() : 0;
        ig_menus_close(), ig_idle(10);
        return n;
    };
    for (const auto &s : k) {
        const u32 n = listed(s.bench);
        IG_CHECK(n >= s.least, "%s lists %u things", s.what, (unsigned)n);
    }
    const u32 before = listed(STAFFS); // a staff for each spell he knows
    for (const u32 spell : {0x00012FCDu, 0x0002B96Bu, 0x0002DD2Au}) say("player.addspell %08x", spell);
    const u32 after = listed(STAFFS);
    IG_CHECK(after > before, "the staff enchanter lists more once he knows more spells (%u, then %u)", (unsigned)before, (unsigned)after);
}
// Dragonborn's spiders come out of a chest and a lever, all by script (lists of lists, "any soul gem").
void spiders() {
    constexpr u32 CHEST = 0x0401C9C1, LEVER = 0x0401C9C2;
    static const struct { u32 a, b, out; s32 n; const char *what; } k[] = {{0x00063B42, 0x0401771F, 0x04019534, 3, "a ruby and a damaged pod"},
                                                                          {0x0002E4E2, 0x04017719, 0x04016E1C, 1, "a petty soul gem and a pod"}};
    IG_CHECK(ig_travel(0, 0x0403C7F5, {12561.f, -4732.f, 140.f}, 0.f), "at the imbuing chamber"), ig_console("killall"), ig_idle(60);
    for (const auto &r : k) {
        const s32 had = have(r.out);
        say("%08x.additem %08x 1", CHEST, r.a), say("%08x.additem %08x 1", CHEST, r.b);
        if (!at(LEVER)) { IG_CHECK(false, "the lever is offered (\"%s\")", ig_prompt().c_str()); return; }
        ig_press(OSK_BTN_CROSS, 6);
        IG_CHECK(ig_until(600, [&] { return have(r.out) - had >= r.n; }), "%s make %d of them (%d)", r.what, (int)r.n, (int)(have(r.out) - had));
        ig_idle(120), ig_menus_close();
    }
}
// Books without a text are books too: a map whose picture is on the sheet itself.
void blank() {
    for (const u32 f : {0x0401CAF2u, 0x000E1640u}) {
        IG_CHECK(osk_ui_open_book(f, 0, 0, 0) != 0, "%x opens", (unsigned)f), osk_app_pause(1);
        IG_CHECK(ig_menu_up(OSK_UI_BOOK), "%x: its pages are there", (unsigned)f), ig_menus_close(), ig_idle(20);
    }
}
// Wedged between two giant mushrooms under Neloth's tower: no ground beneath him, and he has trod nowhere here yet (a save made in there).
void wedged() {
    const IgV3 hole{75995.f, 23137.f, 2323.f};
    IG_CHECK(ig_travel(0x04000800, 0, hole, 0.f), "at Tel Mithryn"), ig_idle(60);
    ig_stand(hole, 0.f), ig_idle(30);
    IG_CHECK(ig_dist(ig_player(), hole) < 100.f, "in the hole, %.0f from its middle", (double)ig_dist(ig_player(), hole));
    static const f32 way[4][2] = {{0.f, 1.f}, {1.f, 0.f}, {0.f, -1.f}, {-1.f, 0.f}};
    int turns = 0;
    for (; turns < 20 && ig_dist(ig_player(), hole) < 200.f; turns++) {
        OskInput in{};
        in.lx = way[turns % 4][0], in.ly = way[turns % 4][1];
        ig_until(60, [] { return false; }, in), ig_press(OSK_BTN_TRIANGLE, 2);
    }
    IG_CHECK(turns >= 4 && ig_dist(ig_player(), hole) < 1000.f && ig_dist(ig_player(), hole) >= 200.f, "pushing and leaping he comes out of it, on the path beside it (%d turns, %.0f away)", turns,
             (double)ig_dist(ig_player(), hole));
}
// An open mountainside too steep to climb is no hole: however long he pushes and leaps at it, nothing puts him elsewhere (he can walk away).
void steep_face() {
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-173428.f, 7228.f, -3340.f}, 0.f), "at a steep face by Markarth"), ig_until(600, ig_arrived), ig_idle(60);
    IgV3 last = ig_player();
    f32 most = 0.f;
    for (int turns = 0; turns < 30; turns++) {
        OskInput in{};
        in.ly = 1.f;
        ig_until(60, [&] { most = std::fmax(most, ig_dist(ig_player(), last)), last = ig_player(); return false; }, in), ig_press(OSK_BTN_TRIANGLE, 2);
    }
    IG_CHECK(most < 300.f, "pushing and leaping at it he is not carried off (%.0f at most in a frame)", (double)most);
}
// The player as a vampire lord: what its ability is worth (Waterwalking says 0 and counts 1), the lake under it, and what the script puts on.
void lord() {
    const auto swims = [] { f32 depth = 0.f; return osk_app_test_swim(&depth) & 1u; };
    const auto worn = [](int *female) {
        u32 on[8], n = 0;
        for (u32 gen = 1; gen < 16 && !n; gen++) n = osk_app_beast_worn(0xFF810000u | gen, on, 8, female);
        for (u32 i = 0; i < n; i++) if (on[i] == 0x02011A84u || on[i] == 0x02011A85u) return on[i];
        return 0u;
    };
    const auto rises = [] { return osk_quest_global(osk_quest_app_sys(), 0x02015FC8u); }; // DLC1VampireLevitateStateGlobal
    ig_console("player.setrace NordRace"), ig_idle(10), ig_console("player.sexchange");
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-13900.f, -57500.f, 700.f}, 0.35f), "over Lake Ilinalta");
    IG_CHECK(ig_until(300, [&] { return swims() != 0u; }) >= 0, "a woman swims there");
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {17400.f, -17845.f, -4450.f}, 1.57f), "by Whiterun's farms"), ig_idle(60);
    osk_app_test_cast(IG_PLAYER, 0x0200283Bu);
    IG_CHECK(ig_until(1200, [] { return osk_app_vampire_lord() != 0; }) >= 0, "she is a vampire lord"), ig_idle(300);
    int female = 0;
    IG_CHECK(rises() < 1.5f, "on her feet (%.0f)", (double)rises());
    const u32 armour = worn(&female);
    IG_CHECK(armour == 0x02011A84u && female, "in the lord's plain armour (%08x), cut for a woman (%d)", (unsigned)armour, female);
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-13900.f, -57500.f, 700.f}, 0.35f), "over the lake again"), ig_idle(240);
    IG_CHECK(!swims() && ig_player().z > 590.f, "the water carries her, at %.0f", (double)ig_player().z);
    IG_CHECK(rises() > 1.5f, "and she has risen over it (%.0f)", (double)rises());
}
std::string line_of(int category, const char *name) {
    for (int i = 0; i < 40; i++) {
        const std::string e = "QuestJournalFader.Menu_mc.StatsFader.Page_mc.CategoryList.entryList." + std::to_string(category) + ".stats." + std::to_string(i);
        if (ig_movie_text(e + ".text") == std::string("$") + name) return ig_movie_text(e + ".value");
    }
    return "-";
}
// The statistics: the add-ons' quests and the forms are listed once there is something to count.
void statistics() {
    const auto open = [] { osk_ui_open(OSK_UI_PAUSE), osk_app_pause(1), ig_menu_up(OSK_UI_PAUSE), ig_press(OSK_BTN_R, 30); };
    osk_stats_reset(), open();
    IG_CHECK(line_of(1, "Quests Completed") != "-" && line_of(1, "Dragonborn Quests Completed") == "-", "no line for Dragonborn's quests yet (%s, %s)",
             line_of(1, "Quests Completed").c_str(), line_of(1, "Dragonborn Quests Completed").c_str());
    IG_CHECK(line_of(0, "Necks Bitten") == "-" && line_of(5, "Whiterun Bounty") == "-", "nor for a vampire's doings or a bounty he has not");
    IG_CHECK(line_of(2, "Favorite Weapon") == "None", "no favorite weapon: \"%s\"", line_of(2, "Favorite Weapon").c_str());
    ig_menus_close(), ig_idle(10);
    osk_stat_add("Necks Bitten", 2), osk_stat_used(OSK_STAT_FAV_WEAPON, 0x12EB7), osk_stat_used(OSK_STAT_FAV_SCHOOL, 20);
    ig_console("completequest DLC2MQ02"), ig_idle(30), ig_menus_close(), open();
    IG_CHECK(line_of(1, "Dragonborn Quests Completed") == "1", "one of Dragonborn's quests is done: \"%s\"", line_of(1, "Dragonborn Quests Completed").c_str());
    IG_CHECK(line_of(0, "Necks Bitten") == "2", "necks bitten: \"%s\"", line_of(0, "Necks Bitten").c_str());
    IG_CHECK(line_of(2, "Favorite Weapon") == "Iron Sword" && line_of(3, "Favorite School") == "Destruction", "favorites: \"%s\", \"%s\"",
             line_of(2, "Favorite Weapon").c_str(), line_of(3, "Favorite School").c_str());
    ig_menus_close(), ig_idle(10);
}
// What the carpenter's workbench made stays with him as long as he stands at it, and goes when he leaves (BYOHHouseCraftingTrigger).
void bench() {
    static const u32 MADE[2] = {0x03005A1C, 0x03005A1D}; // a round and a square table with chairs
    for (int i = 0; i < 90; i++) { // (the hall has no floor yet)
        ig_stand({-142.f, 566.f, 80.f}, 0.f), ig_idle(1);
        if (i == 45) for (const u32 f : MADE) osk_inv_add(osk_inv_player(), f, 1, 0);
    }
    for (const u32 f : MADE) IG_CHECK(osk_inv_count(osk_inv_player(), f) == 1, "%08X is there at the bench", (unsigned)f);
    ig_stand({285.f, 560.f, 320.f}, 0.f), ig_idle(240);
    for (const u32 f : MADE) IG_CHECK(!osk_inv_count(osk_inv_player(), f), "%08X is out of the bag (%d)", (unsigned)f, (int)osk_inv_count(osk_inv_player(), f));
}
}

void ig_home(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_hurry(true);
    if (left_out(0x0300306C)) { ig_shutdown(); return; }
    ig_console("tgm");
    IG_CHECK(ig_travel(0, MANOR, {285.f, 560.f, 320.f}, 0.f), "in Lakeview Manor");
    for (const u32 ref : {LIBRARY, GREENHOUSE, ARMORY, 0x03008830u, 0x0300C5B0u, 0x0300C5B1u}) say("%08x.enable", ref);
    ig_idle(60);
    if (wanted("bench")) bench();
    if (wanted("shelf")) shelf();
    if (wanted("rack")) rack();
    if (wanted("garden")) garden();
    if (wanted("coffin")) coffin();
    ig_shutdown();
}
void ig_addons(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_hurry(true);
    if (left_out(0x0401CAF2)) { ig_shutdown(); return; }
    ig_console("tgm");
    if (wanted("stations")) stations();
    if (wanted("blank")) blank();
    if (wanted("statistics")) statistics();
    if (wanted("spiders")) spiders();
    if (wanted("wedged")) wedged();
    if (wanted("steep_face")) steep_face();
    if (wanted("lord")) lord();
    ig_shutdown();
}
