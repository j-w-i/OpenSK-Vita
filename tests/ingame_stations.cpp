// Scenario 68: at a crafting station the world goes on. Its menu is the one menu of Skyrim's own that does not stop the game: he works
// on behind it, people move, time passes, and who attacks him does not wait. The buttons are the menu's, and it goes with his work.
#include "ingame_harness.h"
#include <cmath>

namespace {
struct Station { u32 ref, cell; const char *name; };
const Station STATIONS[] = {
    {0x1048BA, 0x104871, "forge"}, {0x1048BB, 0x104871, "workbench"}, {0x1048BE, 0x104871, "grindstone"}, {0x1048BF, 0x104871, "smelter"},
    {0x1048C0, 0x104871, "tanning rack"}, {0x1048B6, 0x104871, "alchemy lab"}, {0x1048B7, 0x104871, "small alchemy lab"}, {0x1048B8, 0x104871, "enchanter"},
    {0x1048B9, 0x104871, "small enchanter"}, {0x1048C1, 0x104871, "large cooking pot"}, {0x1048C2, 0x104871, "small cooking pot"}, {0x1048C3, 0x104871, "cooking spit"},
};
bool goes_to(const Station &s) { // up to it, and CROSS: its menu comes as soon as he is at work
    const bool on = ig_approach(s.ref);
    IG_CHECK(on, "the %s is offered (\"%s\")", s.name, ig_prompt().c_str());
    if (!on) return false;
    for (int k = 0; k < 3; k++) { // (somebody works there: gets up for him, and it is his with the next press)
        if (k) ig_idle(300), ig_approach(s.ref);
        ig_press(OSK_BTN_CROSS, 2);
        if (ig_until(600, [] { return osk_ui_screen() == OSK_UI_CRAFT; })) break;
    }
    return ig_menu_up(OSK_UI_CRAFT);
}
f32 hours() { return ig_frame()->hour; }
void works(const Station &s) {
    if (!goes_to(s)) { IG_CHECK(false, "the %s's menu opens", s.name); return; }
    const f32 h = hours();
    const IgV3 at = ig_player();
    f32 into = 0.f, last = -1.f;
    int still = 0, away = 0;
    for (int i = 0; i < 300; i++) { // ten seconds, the sticks and buttons at work in the menu
        OskInput in{};
        in.lx = .9f, in.rx = .5f;
        if (i % 40 == 20) in.buttons = in.pressed = OSK_BTN_DOWN;
        ig_step(in);
        away += osk_app_player_works(&into) != s.ref;
        still += into == last, last = into;
    }
    f32 on = hours() - h;
    if (on < 0.f) on += 24.f;
    IG_CHECK(!away && still < 3, "he works at the %s behind its menu (%d of 300 frames not at it, %d without a move)", s.name, away, still);
    IG_CHECK(!osk_app_is_paused() && on > .04f, "and time passes meanwhile (%.3f h)", (double)on);
    IG_CHECK(osk_ui_screen() == OSK_UI_CRAFT && ig_dist(at, ig_player()) < 60.f, "the menu is still open, and he where he was (%.0f)", (double)ig_dist(at, ig_player()));
    ig_press(OSK_BTN_CIRCLE, 2);
    ig_until(60, [] { return osk_ui_screen() == OSK_UI_NONE; });
    IG_CHECK(osk_ui_screen() == OSK_UI_NONE && ig_until(300, [] { return !osk_app_player_works(nullptr) && !osk_quest_player_seat(ig_qs()); }), "he leaves the %s with its menu", s.name);
    ig_idle(60);
}
// Who attacks him does not wait for the menu to close. Struck at his work he gets up, and the menu goes when he stands (the original's: a
// wolf's bite is enough); killed at it, menu and work are over at once.
void attacked() {
    const Station &forge = STATIONS[0];
    ig_console("player.setav health 400"), ig_console("player.restoreav health 999");
    if (!goes_to(forge)) { IG_CHECK(false, "the forge's menu opens"); return; }
    ig_idle(60);
    const IgV3 p = ig_player();
    const f32 at[3] = {p.x + 250.f, p.y - 250.f, p.z + 10.f}, full = osk_app_combat_info()->av[0];
    const u32 wolf = osk_quest_spawn(ig_qs(), 0x23ABEu, at, 5.5f, 0);
    const bool bitten = ig_until(900, [&] { return osk_app_combat_info()->av[0] < full - 1.f; });
    IG_CHECK(bitten, "a wolf %08X bites him behind the menu (health %.0f of %.0f)", (unsigned)wolf, (double)osk_app_combat_info()->av[0], (double)full);
    IG_CHECK(osk_ui_screen() == OSK_UI_CRAFT, "the menu is still up as he is bitten");
    IG_CHECK(ig_until(240, [] { return osk_ui_screen() == OSK_UI_NONE && !osk_app_player_works(nullptr) && !osk_quest_player_seat(ig_qs()); }), "he leaves off by himself and can fight, and the menu is gone");
    char line[40];
    std::snprintf(line, sizeof line, "%08x.kill", (unsigned)wolf), ig_console(line), ig_idle(300);
    if (!goes_to(forge)) { IG_CHECK(false, "with the wolf dead the forge's menu opens again"); return; }
    ig_console("player.kill");
    IG_CHECK(ig_until(60, [] { return osk_app_player_dead() && osk_ui_screen() == OSK_UI_NONE; }) && !osk_app_player_works(nullptr), "killed at the forge he falls, and the menu is gone");
}
// Who wants to speak with him does so when he has closed it.
void spoken_to() {
    if (!ig_travel(0, 0x165A3, {1284, 1700, -60}, 0.f)) { IG_CHECK(false, "in Dragonsreach"); return; }
    ig_idle(120);
    const Station table = {0xC6E44, 0x165A3, "court wizard's enchanter"};
    if (!goes_to(table)) { IG_CHECK(false, "the enchanter's menu opens"); return; }
    OskScriptValue a[2] = {osk_script_obj(IG_PLAYER, 0), osk_script_bool(1)}; // as a scene has him spoken to: Farengar.Activate(player, true)
    void *user = nullptr;
    const OskScriptNativeFn f = osk_script_native_fn(osk_quest_app_vm(), "ObjectReference", "Activate", &user);
    OskScriptCall c{};
    c.vm = osk_quest_app_vm(), c.self = osk_script_obj(0x1A67E, 0), c.args = a, c.argc = 2;
    IG_CHECK(f != nullptr, "the script's Activate");
    if (f) f(&c, user);
    ig_idle(90);
    IG_CHECK(osk_ui_screen() == OSK_UI_CRAFT && !osk_dialogue_active(), "nobody speaks to him while he is in the enchanter's menu");
    ig_press(OSK_BTN_CIRCLE, 2);
    IG_CHECK(ig_until(300, [] { return osk_dialogue_active() != 0; }), "Farengar does when it is closed");
}
} // namespace

void ig_stations(const std::string &data) {
    const char *only = std::getenv("IG_ONLY");
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_hurry(true);
    IG_CHECK(ig_travel(0, 0x104871, {1000, 1200, 6600}, 0.f), "in the crafting hall");
    OskItemInfo map;
    if (osk_items_get(0x0401CAF2, &map) && (!only || std::strstr("staff", only))) { // Dragonborn's
        IG_CHECK(ig_travel(0, 0x4017787, {459, -60, 40}, 0.f), "in Tel Mithryn"), works({0x40177D9, 0x4017787, "staff enchanter"});
        IG_CHECK(ig_travel(0, 0x104871, {1000, 1200, 6600}, 0.f), "back in the crafting hall");
    }
    for (const Station &s : STATIONS) if (!only || std::strstr(s.name, only)) works(s);
    if (!only || std::strstr("spoken", only)) spoken_to();
    if (!only || std::strstr("attacked", only)) {
        IG_CHECK(ig_travel(0, 0x104871, {1000, 1200, 6600}, 0.f), "in the crafting hall again");
        attacked(); // (the last: he dies)
    }
    ig_shutdown();
}
