// Journeys by ship and boat: paying, arriving, and standing there on one's feet.
#include "ingame_harness.h"

extern "C" {
#include "game/collision.h"
}
#include <fstream>

namespace {
constexpr u32 WH_GJALUND = 0x040182AFu, RR_GJALUND = 0x0402582Cu, SOLSTHEIM = 0x04000800u;
constexpr IgV3 BY_SHIP = {141310.f, 33950.f, -13960.f}, WINDHELM_PIER = {141333.f, 33718.f, -13991.f};
constexpr IgV3 RR_DECK = {28933.f, 33531.f, 311.f}, RIDE_END = {29013.f, 33583.f, 312.f};

IgV3 eye() { const f32 *c = ig_frame()->view.cam_pos; return {c[0], c[1], c[2]}; }
bool planks_under(IgV3 at, f32 deep) { // something solid
    const f32 o[3] = {at.x, at.y, at.z + 40.f}, d[3] = {0.f, 0.f, -1.f};
    OskRayHit h;
    return osk_collision_raycast(osk_app_collision(), o, d, 40.f + deep, &h);
}
f32 ship_off(IgV3 want) { // how far from there the ship is drawn (a model of this length, anywhere near)
    const OskDrawList &d = ig_frame()->draws;
    f32 best = 1e9f;
    for (u32 i = 0; i < d.count; i++)
        if (const f32 *m = d.items[i].world; m && !d.items[i].lod) best = std::min(best, ig_dist({m[3], m[7], m[11]}, want));
    return best;
}
// Talks to him until the choice with one of `ways` in it is taken and the last of them has been.
bool ask(u32 who, std::initializer_list<const char *> ways) {
    for (int k = 0; k < 10 && (osk_dialogue_active() || ig_talk_to(who)) && ig_talk_choices(); k++) {
        const OskDialogueView *v = osk_dialogue_view();
        const char *take = nullptr;
        size_t at = 0;
        for (const char *w : ways) {
            at++;
            for (u32 i = 0; i < v->nchoices && !take; i++) if (std::strstr(v->choices[i], w)) take = w;
            if (take) break;
        }
        for (u32 i = 0; i < v->nchoices; i++) ig_note("  %s", v->choices[i]);
        if (!take) return false;
        if (!ig_talk_pick(take)) return false;
        if (at == 1) return true; // the first of them pays
    }
    return false;
}
std::vector<u8> s_middle[2]; // the game as it was when he had just set off, and out at sea
std::vector<u8> saved() {
    std::vector<u8> b(8u << 20);
    b.resize(osk_app_save_state(b.data(), (u32)b.size(), nullptr, nullptr, nullptr));
    return b;
}
struct Journey { bool left = false; int still = 0, nowhere = 0, eye_frames = 0; f32 eye_way = 0.f, ship_off = 0.f; };
// From the fare to the end of it: what he sees and where he hangs meanwhile.
Journey sail(u32 world, bool there = false, bool keep = false) {
    Journey j;
    j.left = there;
    IgV3 was = eye();
    const u32 loads = ig_frame()->transitions_done;
    int still = 0, nowhere = 0;
    for (int i = 0; i < 2700; i++) {
        ig_idle(1);
        const OskAppFrame *F = ig_frame();
        j.left |= F->location_form == world && F->transitions_done != loads;
        const u32 held = osk_quest_player_controls(ig_qs());
        if (j.left && !held) break;
        const IgV3 e = eye();
        const bool seen = j.left && ig_arrived() && F->fade < 0.5f && F->overlay[3] < 0.5f; // (the script's own black is an imagespace's)
        still = seen && held && ig_dist(e, was) < 0.5f ? still + 1 : 0;
        nowhere = seen && ship_off(e) > 2000.f ? nowhere + 1 : 0;
        j.still = std::max(j.still, still), j.nowhere = std::max(j.nowhere, nowhere);
        if (keep && j.eye_frames == 30) s_middle[0] = saved();
        if (keep && j.eye_frames == 450) s_middle[1] = saved();
        if (seen && ig_dist(e, was) > 0.5f) j.eye_frames++, j.eye_way += std::min(ig_dist(e, was), 100.f);
        was = e;
    }
    return j;
}
void on_his_feet(const char *what, IgV3 by, f32 near) {
    ig_idle(90);
    ig_until(3000, [] { return planks_under(ig_player(), 12.f); }); // (on a busy machine the ship is read later than these few frames; he is held meanwhile)
    const IgV3 p = ig_player();
    const bool deck = planks_under(p, 12.f);
    const u32 held = osk_quest_player_controls(ig_qs());
    IG_CHECK(ig_arrived() && ig_dist(p, by) < near && deck && !held, "%s: he stands at %.0f %.0f %.0f, planks under him %d, controls %X", what, (double)p.x, (double)p.y, (double)p.z, deck, (unsigned)held);
}
void walks(const char *what) {
    f32 best = 0.f;
    for (int k = 0; k < 4 && best < 60.f; k++) {
        const IgV3 from = ig_player();
        ig_hold(0, 20, k == 1 ? 1.f : k == 3 ? -1.f : 0.f, k == 0 ? 1.f : k == 2 ? -1.f : 0.f);
        best = std::max(best, ig_dist(from, ig_player()));
    }
    IG_CHECK(best > 60.f, "%s: he can walk (%.0f)", what, (double)best);
}
s32 gold() { return osk_inv_count(osk_inv_player(), OSK_FORM_GOLD); }
void greeted() { // Adril Arano asks what brings him here
    const bool up = ig_until(1800, [] { return osk_dialogue_active() != 0; });
    if (up && ig_talk_choices()) ig_talk_pick(osk_dialogue_view()->choices[0]);
    for (int i = 0; i < 40 && osk_dialogue_active(); i++) ig_press(OSK_BTN_CIRCLE, 30); // leaves it there
    const bool over = ig_until(600, [] { return !osk_dialogue_active(); });
    IG_CHECK(up && over && !osk_quest_player_controls(ig_qs()), "he is spoken to on the pier (%d) and the talk ends (%d), controls %X", up, over, (unsigned)osk_quest_player_controls(ig_qs()));
}
bool first_crossing(const char *what, std::initializer_list<const char *> ways, s32 fare) {
    const s32 had = gold();
    const bool asked = ask(WH_GJALUND, ways);
    const Journey j = sail(SOLSTHEIM, false, true);
    IG_CHECK(asked && j.left && had - gold() == fare, "%s: asked %d, left %d, paid %d", what, asked, j.left, (int)(had - gold()));
    // Standing still over the water, unable to move, for the whole of it is what players saw.
    IG_CHECK(j.eye_frames > 600 && j.eye_way > 10000.f && j.still < 90, "%s: the ship sails in: the view moves for %d frames over %.0f units, still for %d at the most", what, j.eye_frames, (double)j.eye_way, j.still);
    IG_CHECK(j.nowhere < 10, "%s: there is a ship under him (without one for %d frames)", what, j.nowhere);
    on_his_feet(what, RIDE_END, 60.f);
    const IgV3 e = eye(), p = ig_player();
    IG_CHECK(ig_dist(e, p) < 200.f, "%s: the view is his own again (%.0f from him)", what, (double)ig_dist(e, p));
    walks(what);
    return j.left;
}
}

void ig_sailing(const std::string &data) { // 77
    ig_quality("m3");
    if (!ig_boot(data, IG_TAMRIEL, BY_SHIP, 0.f, 13.f)) { IG_CHECK(false, "the game starts at Windhelm's docks"); return; }
    ig_console("tgm"), ig_console("player.additem F 5000");
    ig_read_boxes(true);
    ig_idle(200);
    ig_until(2000, [] { return ig_arrived(); });
    walks("at Windhelm's docks");
    ig_stand(BY_SHIP, 0.f), ig_idle(30);
    OskActorState s;
    if (!osk_actors_get(WH_GJALUND, &s)) { ig_note("no Dragonborn in this data"); return; }
    const std::vector<u8> before = saved();
    if (!first_crossing("the first time", {"Yes. (", "Why sail there", "How much will it"}, 250)) return;
    greeted();
    for (int trip = 0; trip < 3; trip++) { // back, there, back
        const bool home = trip != 1;
        const char *what = trip == 1 ? "another time to Solstheim" : trip ? "home again" : "back to Windhelm";
        ig_menus_close();
        const s32 had = gold();
        if (home) ig_stand({28960.f, 33330.f, 312.f}, 3.f);
        else ig_stand(BY_SHIP, 0.f);
        ig_idle(60);
        const bool asked = ask(home ? RR_GJALUND : WH_GJALUND, {"Here you go. (", "book passage", "Skyrim", "Windhelm"});
        const Journey j = sail(home ? IG_TAMRIEL : SOLSTHEIM);
        IG_CHECK(asked && j.left && had - gold() == 250 && j.still < 90, "%s: asked %d, left %d, paid %d, held still for %d frames", what, asked, j.left, (int)(had - gold()), j.still);
        on_his_feet(what, home ? WINDHELM_PIER : RR_DECK, 60.f);
        walks(what);
    }
    for (int k = 0; k < 2; k++) { // and from the saves made on the way (the game writes one itself as he sets off)
        const char *what = k ? "loaded, out at sea" : "loaded, just on board";
        ig_menus_close();
        const u32 done = ig_frame()->transitions_done;
        const bool loaded = !s_middle[k].empty() && osk_app_load_state(s_middle[k].data(), (u32)s_middle[k].size()) == OSK_OK && ig_settle(done);
        const Journey j = sail(SOLSTHEIM, true);
        // (how much of the journey is left depends on how long the loading took. The ship's model is looked up in one cell a frame)
        IG_CHECK(loaded && j.nowhere < 30 && j.still < 90, "%s: loaded %d, the view moves for %d frames, no ship for %d, still for %d", what, loaded, j.eye_frames, j.nowhere, j.still);
        on_his_feet(what, RIDE_END, 60.f);
        walks(what);
    }
    // Dragonborn's own way there: who has read the cultists' orders has to talk him into it.
    ig_menus_close();
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(!before.empty() && osk_app_load_state(before.data(), (u32)before.size()) == OSK_OK && ig_settle(done), "the game from before all this loads");
    ig_console("setstage 04017F8E 10"), ig_idle(200);
    if (first_crossing("Dragonborn", {"double your usual", "taking me to Solstheim", "sailed here, right", "cultists who came", "captain of the Northern", "What happened"}, 500)) {
        ig_idle(60);
        const int stage = osk_quest_get_stage(ig_qs(), 0x04017F8Eu);
        IG_CHECK(stage >= 20, "the quest knows that he has arrived (stage %d)", stage);
        greeted();
    }
    ig_budget("sailing");
}

// ---- where a fare takes him: the carriages' towns, the ferries' piers, the ship's two harbours
namespace {
struct Landing { u32 ref, world, cell; int fast; IgV3 at; f32 heading; std::string what; };
void take_there(u32 marker) { // Game.FastTravel, as the systems' scripts call it
    OskScriptVM *vm = osk_quest_app_vm();
    const OskScriptValue to = osk_script_obj(marker, 0);
    void *user = nullptr;
    const OskScriptNativeFn go = osk_script_native_fn(vm, "Game", "FastTravel", &user);
    OskScriptCall c = {};
    c.vm = vm, c.args = &to, c.argc = 1;
    if (go) go(&c, user);
}
// He comes there, stays where he was put, and can go somewhere from there.
void land(const Landing &l) {
    ig_menus_close();
    const u32 done = ig_frame()->transitions_done;
    bool there;
    if (l.fast) {
        take_there(l.ref);
        there = ig_until(300, [&] { return !ig_arrived() || ig_frame()->transitions_done != done; }) && ig_settle(done);
    } else there = ig_travel(l.world, l.cell, l.at, l.heading);
    const IgV3 first = ig_player();
    ig_idle(60);
    const IgV3 then = ig_player();
    f32 best = 0.f;
    for (int k = 0; k < 4 && best < 80.f; k++) {
        const IgV3 from = ig_player();
        ig_hold(0, 30, k == 1 ? 1.f : k == 3 ? -1.f : 0.f, k == 0 ? 1.f : k == 2 ? -1.f : 0.f);
        best = std::max(best, ig_dist(from, ig_player()));
    }
    const u32 controls = osk_quest_player_controls(ig_qs());
    IG_CHECK(there && std::fabs(then.z - first.z) < 64.f && best > 80.f && !controls, "%s %08X: he stands at %.0f %.0f %.0f (put down at %.0f %.0f %.0f, %.0f from the marker), walks %.0f, controls %X", l.what.c_str(),
             (unsigned)l.ref, (double)then.x, (double)then.y, (double)then.z, (double)first.x, (double)first.y, (double)first.z, (double)ig_dist(first, l.at), (double)best, (unsigned)controls);
}
}

namespace {
// As a player does it: talks to the driver, pays, climbs in, and is there.
struct Ride { const char *what; u32 driver; IgV3 near; u32 enable, seat; const char *to; IgV3 end; s32 fare; };
void ride(const Ride &r) {
    ig_menus_close();
    if (!ig_travel(IG_TAMRIEL, 0, r.near, 0.f)) { IG_CHECK(false, "%s: the place loads", r.what); return; }
    if (r.enable) { // (his steward has hired the driver)
        char line[48];
        std::snprintf(line, sizeof line, "prid %X", (unsigned)r.enable), ig_console(line), ig_console("enable");
    }
    ig_idle(240);
    IgV3 at = {};
    OskActorState s;
    if (!osk_actors_get(r.driver, &s)) { IG_CHECK(false, "%s: the driver is there", r.what); return; }
    const s32 had = gold();
    const bool asked = ask(r.driver, {r.to, "hire", "need a ride"});
    ig_until(900, [] { return !osk_dialogue_active(); });
    ig_idle(30);
    const u32 loads = ig_frame()->transitions_done;
    const bool seat = ig_ref(r.seat, &at) && ig_approach(r.seat, 30.f);
    ig_press(OSK_BTN_CROSS, 30);
    const bool left = ig_until(1500, [&] { return ig_frame()->transitions_done != loads; }) && ig_settle(loads);
    IG_CHECK(asked && seat && left && had - gold() == r.fare, "%s: asked %d, the seat is offered %d, left %d, paid %d", r.what, asked, seat, left, (int)(had - gold()));
    on_his_feet(r.what, r.end, 200.f);
    for (int i = 0; i < 40 && osk_dialogue_active(); i++) ig_press(OSK_BTN_CIRCLE, 30);
    walks(r.what);
}
void by_rowboat(const char *what, u32 boat, IgV3 near, IgV3 end) {
    ig_menus_close();
    const bool there = ig_travel(IG_TAMRIEL, 0, near, 0.f);
    const u32 loads = ig_frame()->transitions_done;
    const bool offered = ig_approach(boat, 20.f);
    ig_press(OSK_BTN_CROSS, 30);
    const bool left = ig_until(600, [&] { return ig_frame()->transitions_done != loads; }) && ig_settle(loads);
    IG_CHECK(there && offered && left, "%s: there %d, the boat is offered %d (\"%s\"), left %d", what, there, offered, ig_prompt().c_str(), left);
    on_his_feet(what, end, 200.f);
    walks(what);
}
// The scripts' own way from "sitting" to the end of the road, for each place they know.
struct Place { int number; const char *name; IgV3 end; };
void each_place(u32 system, std::initializer_list<Place> places) {
    OskScriptVM *vm = osk_quest_app_vm();
    const OskScriptInst in = osk_script_instance_find(vm, system, 0, osk_script_name(vm, system >> 24 ? "FerrySystemScript" : "CarriageSystemScript"));
    for (const Place &p : places) {
        ig_menus_close();
        const u32 loads = ig_frame()->transitions_done;
        osk_script_form_set_number(vm, system, "::currentDestination_var", (f32)p.number);
        osk_script_call(vm, in, osk_script_name(vm, "SkipToDestinationSimple"), nullptr, 0);
        const bool left = ig_until(600, [&] { return ig_frame()->transitions_done != loads; }) && ig_settle(loads);
        ig_idle(60);
        const IgV3 at = ig_player();
        IG_CHECK(left && ig_dist(at, p.end) < 260.f && planks_under(at, 12.f) && !osk_quest_player_controls(ig_qs()), "%s %d, %s: left %d, he stands at %.0f %.0f %.0f", system >> 24 ? "ferry" : "carriage", p.number, p.name, left,
                 (double)at.x, (double)at.y, (double)at.z);
    }
}
}

void ig_landings(const std::string &data) { // 78
    ig_quality("m3");
    if (!ig_boot(data, IG_TAMRIEL, BY_SHIP, 0.f, 13.f)) { IG_CHECK(false, "the game starts at Windhelm's docks"); return; }
    ig_console("tgm"), ig_console("tcai"), ig_console("player.additem F 9000");
    ig_read_boxes(true);
    ig_idle(60);
    if (const char *list = std::getenv("OSK_LANDINGS")) { // lines "REF WORLD CELL FAST X Y Z HEADING NAME WHY"
        std::ifstream in(list);
        for (std::string line; std::getline(in, line);) {
            Landing l = {};
            char name[80] = "", why[80] = "";
            if (std::sscanf(line.c_str(), "%x %x %x %d %f %f %f %f %79s %79s", &l.ref, &l.world, &l.cell, &l.fast, &l.at.x, &l.at.y, &l.at.z, &l.heading, name, why) < 8) continue;
            l.what = std::string(name) + " " + why;
            land(l);
        }
        return;
    }
    each_place(0x17F01u, {{1, "Whiterun", {17412.f, -11382.f, -4735.f}}, {2, "Solitude", {-73697.f, 99753.f, -10848.f}}, {3, "Markarth", {-170421.f, 5680.f, -4068.f}}, {4, "Riften", {172723.f, -91018.f, 11099.f}}, {5, "Windhelm", {135066.f, 25283.f, -12634.f}}, {6, "Morthal", {-36801.f, 61762.f, -13731.f}}, {7, "Dawnstar", {26331.f, 101143.f, -13255.f}}, {8, "Falkreath", {-33978.f, -89424.f, -3043.f}}, {9, "Winterhold", {109884.f, 100639.f, -9028.f}}});
    if (osk_quest_ref_base(ig_qs(), 0x02016856u)) {
        each_place(0x17F01u, {{10, "DarkwaterCrossing", {120253.f, -33893.f, -9782.f}}, {11, "DragonBridge", {-100429.f, 85957.f, -11706.f}}, {12, "Ivarstead", {77653.f, -66066.f, 10856.f}}, {13, "Karthwasten", {-130486.f, 39461.f, -6467.f}}, {14, "Kynesgrove", {133573.f, 11951.f, -12515.f}}, {15, "OldHroldan", {-114588.f, -6866.f, -5321.f}}, {16, "Riverwood", {19345.f, -46707.f, -145.f}}, {17, "Rorikstead", {-83443.f, 6115.f, -4496.f}}, {18, "ShorsStone", {163114.f, -62752.f, 7478.f}}, {19, "Stonehills", {-8358.f, 64544.f, -11583.f}}}); // (Hearthfire's drivers go there)
        each_place(0x02016848u, {{1, "Windhelm", {140386.f, 34060.f, -13937.f}}, {2, "Solitude", {-65429.f, 96815.f, -13887.f}}, {3, "Dawnstar", {29606.f, 108377.f, -13986.f}}, {4, "CastleVolkihar", {-150218.f, 121676.f, -13940.f}}});
        ride({"the ferry from Windhelm", 0x02016856u, {140480.f, 33990.f, -13930.f}, 0, 0x02016858u, "Dawnstar", {29607.f, 108378.f, -13990.f}, 50});
        ride({"the ferry from Dawnstar", 0x02016853u, {29560.f, 108500.f, -13980.f}, 0, 0x0201685Cu, "Solitude", {-65429.f, 96815.f, -13887.f}, 50});
        ride({"the ferry from Solitude", 0x0200299Eu, {-63500.f, 94620.f, -13880.f}, 0, 0x02016860u, "Windhelm", {140386.f, 34060.f, -13934.f}, 50});
        by_rowboat("the rowboat to Castle Volkihar", 0x0201A523u, {-151118.f, 122294.f, -13915.f}, {-181139.f, 144302.f, -13951.f});
        by_rowboat("the rowboat back", 0x0201A522u, {-181139.f, 144302.f, -13951.f}, {-150975.f, 122150.f, -13965.f});
        ride({"the carriage of Lakeview Manor", 0x03003139u, {-9200.f, -71900.f, 2500.f}, 0x03003139u, 0x0300313Bu, "Whiterun", {17412.f, -11382.f, -4736.f}, 0});
        ride({"the carriage of Windstad Manor", 0x0300BE0Cu, {-25600.f, 98300.f, -13360.f}, 0x0300BE0Cu, 0x0300BE10u, "Solitude", {-73697.f, 99753.f, -10848.f}, 0});
        ride({"the carriage of Heljarchen Hall", 0x03010FB5u, {31250.f, 36400.f, -6960.f}, 0x03010FB5u, 0x03010FB4u, "Winterhold", {109884.f, 100639.f, -9028.f}, 0});
    }
    ig_budget("carriages and ferries");
}
