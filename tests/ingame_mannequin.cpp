// Scenario 66: mannequins stand. In every house of the game and its add-ons, for as long as the player is there, after waiting,
// after a save is loaded and after coming back; with what they were given on.
#include "ingame_harness.h"
#include <map>
extern "C" {
#include "ui/ui_swf_int.h"
}
extern "C" int osk_q_is_equipped(OskQuestSys *qs, u32 actor, u32 item);

namespace {
struct House { const char *name; u32 cell; IgV3 at; std::vector<u32> bought, who; }; // bought: what the house's owner gets enabled
const std::vector<House> HOUSES = {
    {"Honeyside", 0x16BDD, {-215, 35, -180}, {0xC7F1C}, {0x102BE2, 0x102BDF}},
    {"Vlindrel Hall", 0x16DFA, {-2440, 1230, 160}, {0xE2D56}, {0x102D4C}},
    {"Hjerim", 0x16778, {2180, -1700, 200}, {0xDF493}, {0x1028FD, 0x102902, 0x102906}},
    {"Proudspire Manor", 0x16A06, {-580, -1000, -270}, {0xE25D2}, {0x102AE9, 0x102AEC}},
    {"the sanctuary at Dawnstar", 0x193EE, {-2050, 3630, 5590}, {}, {0x107EDE}},
    {"Fort Dawnguard", 0x2001DBA, {-2560, 330, 520}, {0x2014679}, {0x201467C}},
    {"Severin Manor", 0x4017EBE, {-1920, 0, -375}, {}, {0x4039694, 0x4039688, 0x403967C, 0x4039670}},
    {"Lakeview Manor", 0x3002FEC, {740, 0, 80}, {}, {0x300C595, 0x300C590, 0x300C57C, 0x300C578, 0x300C575}},
};
struct Stand { IgV3 at; f32 heading; };
std::map<u32, Stand> s_stand;
bool placed(u32 ref, Stand *s) {
    OskActorState a;
    if (!osk_actors_get_loaded(ref, &a)) return false;
    *s = {{a.pos[0], a.pos[1], a.pos[2]}, a.heading};
    return true;
}
f32 turned(f32 a, f32 b) { return std::fabs(std::remainder(a - b, 2.f * (f32)M_PI)); }
// the farthest anybody gets from his stand in that time
void watch(const House &h, int seconds, const char *when) {
    std::map<u32, f32> far, turn;
    std::map<u32, int> went;
    for (int i = 0; i < seconds * 30; i++) {
        ig_idle(1);
        for (u32 r : h.who) {
            Stand s;
            OskActorState a;
            if (!placed(r, &s)) continue;
            if (!s_stand.count(r)) s_stand[r] = s;
            far[r] = std::max(far[r], ig_dist(s.at, s_stand[r].at)), turn[r] = std::max(turn[r], turned(s.heading, s_stand[r].heading));
            if (osk_actors_get_loaded(r, &a) && a.moving) went[r]++;
        }
    }
    for (u32 r : h.who)
        IG_CHECK(far.count(r) && far[r] < 8.f && turn[r] < 0.1f && !went[r], "%s, %s: %x stands (%.0f off, turned %.2f, walked %d of %d frames%s)", h.name, when, (unsigned)r,
                 (double)far[r], (double)turn[r], went[r], seconds * 30, far.count(r) ? "" : ", not there");
}
void call(const char *fn, u32 self, std::vector<OskScriptValue> a) {
    void *user = nullptr;
    const OskScriptNativeFn f = osk_script_native_fn(osk_quest_app_vm(), "Actor", fn, &user);
    OskScriptCall c{};
    c.vm = osk_quest_app_vm(), c.self = osk_script_obj(self, 0), c.args = a.data(), c.argc = (u32)a.size();
    if (f) f(&c, user);
}
void enable(u32 ref) {
    char t[40];
    std::snprintf(t, sizeof t, "prid %08x", (unsigned)ref), ig_console(t), ig_console("enable"), ig_console("prid");
}
bool in(const House &h) { return ig_travel(0, h.cell, h.at, 0.f); }
void waits() {
    OskInput b{};
    b.buttons = OSK_BTN_SELECT, b.pressed = OSK_BTN_SELECT, ig_step(b);
    b.buttons = OSK_BTN_SELECT | OSK_BTN_TRIANGLE, b.pressed = OSK_BTN_TRIANGLE, ig_step(b);
    if (!ig_menu_up(OSK_UI_WAIT)) { const IgV3 p = ig_player(); IG_CHECK(false, "the wait menu (%s; he is at %.0f %.0f %.0f)", ig_notices().c_str(), (double)p.x, (double)p.y, (double)p.z); return; }
    ig_press(OSK_BTN_R, 6), ig_press(OSK_BTN_CROSS, 2), ig_until(900, [] { return !osk_ui_active(); }), ig_menus_close();
}
constexpr u32 STEEL[] = {0x12E4B, 0x12E49, 0x12E4D, 0x12E46}; // iron boots, armour, helmet, gauntlets
int wears(u32 ref) { int n = 0; for (u32 f : STEEL) n += osk_q_is_equipped(ig_qs(), ref, f) != 0; return n; }
// What a player does there: CROSS, the clothes across, CIRCLE.
void dress(u32 ref, u32 trigger, bool on) {
    std::map<u32, s32> had;
    for (u32 f : STEEL) had[f] = osk_inv_count(osk_inv_player(), f);
    for (u32 f : STEEL) if (on) osk_inv_add(osk_inv_player(), f, 1, 0);
    IG_CHECK(ig_approach(trigger) || ig_approach_actor(ref), "%x is offered (\"%s\")", (unsigned)ref, ig_prompt().c_str());
    if (std::getenv("IG_TRACE")) {
        IgV3 q;
        ig_note("trigger placed: %d", ig_ref(trigger, &q));
        for (int k = 0; k < 8; k++) for (f32 d : {60.f, 90.f, 120.f}) {
            const f32 a = (f32)k * (f32)M_PI / 4.f;
            ig_stand({q.x + d * std::sin(a), q.y + d * std::cos(a), q.z - 50.f}, a + (f32)M_PI), ig_idle(30);
            const IgV3 me = ig_player();
            for (f32 z : {-30.f, 0.f, 30.f}) {
                const u32 is = ig_aim({q.x, q.y, q.z + z}, 25);
                ig_note("  from %d at %.0f (%.0f %.0f %.0f) up %.0f: %08x \"%s\"", k * 45, (double)d, (double)me.x, (double)me.y, (double)me.z, (double)z, (unsigned)is, ig_prompt().c_str());
            }
        }
    }
    ig_press(OSK_BTN_CROSS, 6);
    const bool up = ig_menu_up(OSK_UI_CONTAINER);
    IG_CHECK(up, "its clothes come up (screen %d, box %d)", (int)osk_ui_screen(), osk_ui_box_active());
    for (u32 form : STEEL) {
        const OskInventory *v = on ? osk_inv_player() : up ? ui_inv_container(nullptr) : nullptr;
        s32 moved = 0;
        for (u32 i = 0; up && v && i < v->n && !moved; i++) if (osk_item_base(v->s[i].form) == form) moved = ui_inv_move(!on, i, 1);
        if (!moved) ig_note("%08x did not go", (unsigned)form);
    }
    for (int k = 0; k < 20 && osk_ui_active(); k++) ig_press(OSK_BTN_CIRCLE, 12);
    ig_idle(90);
    int right = 0;
    for (u32 f : STEEL) right += osk_inv_count(osk_inv_player(), f) == had[f] + !on && osk_quest_item_count(ig_qs(), ref, f) == on;
    IG_CHECK(right == 4, "each piece changed hands once (%d of 4)", right);
    IG_CHECK(wears(ref) == (on ? 4 : 0), "%x wears %d of the four pieces it was %s", (unsigned)ref, wears(ref), on ? "given" : "relieved of");
}
}

void ig_mannequins(const std::string &data) {
    const char *only = std::getenv("IG_ONLY"), *sec = std::getenv("IG_SECONDS"); // (IG_EARLY, IG_ROUGH: other ways to unsettle them, by hand)
    const int s = sec ? std::atoi(sec) : 12;
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_hurry(true);
    for (const House &h : HOUSES) {
        if ((only && !std::strstr(h.name, only)) || (h.cell >> 24 && !osk_quest_ref_base(ig_qs(), h.who[0]))) continue;
        for (u32 b : h.bought) enable(b);
        for (u32 r : h.who) if (h.cell >> 24 == 3) enable(r);
        if (std::getenv("IG_EARLY")) { // saved as he comes in for the first time: what their script was about to do is still done after loading
            ig_idle(30);
            const std::vector<u8> before = ig_save();
            const auto load = [](const std::vector<u8> &save) {
                const u32 done = ig_frame()->transitions_done;
                return osk_app_load_state(save.data(), (u32)save.size()) == OSK_OK && ig_settle(done);
            };
            for (int n : {0, 2, 5, 8, 12, 16, 20, 30, 45}) {
                load(before), in(h), ig_idle(n);
                const bool was = osk_quest_actor_restrained(ig_qs(), h.who[0]);
                const std::vector<u8> save = ig_save();
                load(save), ig_idle(150);
                int off = 0;
                for (u32 r : h.who) off += osk_quest_actor_restrained(ig_qs(), r) != 0;
                IG_CHECK(off == (int)h.who.size(), "%s, saved %d frames after coming in (AI %s then): %d of %d have their AI off", h.name, n, was ? "off" : "on", off, (int)h.who.size());
            }
            ig_shutdown();
            return;
        }
        if (!in(h)) { IG_CHECK(false, "%s", h.name); continue; }
        ig_idle(90);
        watch(h, s, "for a while");
        if (std::getenv("IG_ROUGH")) {
            ig_arm(IG_SWORD, 0x12EB7);
            const IgV3 at = s_stand[h.who[0]].at;
            ig_stand({at.x + 90.f * std::sin(s_stand[h.who[0]].heading), at.y + 90.f * std::cos(s_stand[h.who[0]].heading), at.z + 4.f}, s_stand[h.who[0]].heading + (f32)M_PI);
            for (int i = 0; i < 8; i++) ig_aim({at.x, at.y, at.z + 90.f}, 10), ig_press(OSK_BTN_R, 40);
            watch(h, s, "struck");
            ig_lower(), watch(h, s, "and left alone");
            ig_console("set timescale to 1500"), watch(h, s * 3, "over days"), ig_console("set timescale to 20");
            continue;
        }
        for (u32 r : h.who) call("EnableAI", r, {osk_script_bool(1)}); // (as their script has it for a moment; data of before 1.5: nothing else keeps them there)
        watch(h, s, "with their AI on");
        for (u32 r : h.who) call("EnableAI", r, {osk_script_bool(0)});
        int still = 0;
        for (u32 r : h.who) { OskQuestAiDirective d; still += osk_quest_ai_directive(ig_qs(), r, &d) && d.frozen; }
        IG_CHECK(still == (int)h.who.size(), "%s: with it off they do not breathe or look round either (%d of %d)", h.name, still, (int)h.who.size());
        const bool honey = h.cell == 0x16BDD;
        const auto kept = [&](const char *when) { if (honey) IG_CHECK(wears(h.who[0]) == 4, "%s: it has its clothes on (%d of 4)", when, wears(h.who[0])); };
        if (honey) dress(h.who[0], 0x102BE3, true), ig_stand(h.at, 0.f), watch(h, s, "dressed"), kept("dressed");
        for (u32 r : h.who) { // he runs into them from two sides
            for (f32 side : {0.f, 1.5f}) {
                const f32 a = s_stand[r].heading + side;
                ig_stand({s_stand[r].at.x + 110.f * std::sin(a), s_stand[r].at.y + 110.f * std::cos(a), s_stand[r].at.z + 4.f}, a + (f32)M_PI), ig_idle(10);
                for (int i = 0; i < 90; i++) { OskInput in{}; in.ly = -1.f; ig_step_at({s_stand[r].at.x, s_stand[r].at.y, s_stand[r].at.z + 90.f}, in); }
            }
        }
        ig_stand(h.at, 0.f), watch(h, s, "run into");
        if (h.cell >> 24 != 3) waits(); // (the armoury of the manor has no floor until it is built)
        watch(h, s, "after hours of waiting"), kept("after hours");
        const std::vector<u8> save = ig_save();
        const u32 done = ig_frame()->transitions_done;
        IG_CHECK(osk_app_load_state(save.data(), (u32)save.size()) == OSK_OK && ig_settle(done), "%s: the save loads", h.name), ig_idle(60);
        watch(h, s, "after loading"), kept("after loading");
        ig_travel(IG_TAMRIEL, 0, {19700.f, -44700.f, 0.f}, 0.f), ig_idle(60);
        in(h), watch(h, s, "come back"), kept("come back");
        if (honey) dress(h.who[0], 0x102BE3, false), watch(h, s, "undressed");
    }
    ig_shutdown();
}
