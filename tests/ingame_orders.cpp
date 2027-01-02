// Scenario 20: a follower is told what to do (engine/app/app_orders.inc.h).
//   - CROSS pressed and let go on her talks to her; held, she waits to be told
//   - she goes to the ground pointed at and stays there, takes a thing, empties nothing locked, attacks an enemy, leaves friends alone
//   - through a door with him she stands beside him, not in the wall or the rock next to it (issue #202)
//   - "Back", or forty seconds without an order, ends it and she follows again
#include "ingame_harness.h"

#include <osk/records_ai.h>

extern "C" {
#include "actor/nav.h"
#include "game/collision.h"
#include "game/rec_lookup.h"
}

namespace {
constexpr u32 LYDIA = 0xA2C94u, FOLLOWERS = 0x750BAu, BANDIT = 0x1BCD8u, DRIVER = 0x13698u, HELMET = 0x12E4Du;
constexpr IgV3 AT = {17150.f, -12700.f, -4740.f};

IgV3 whereabouts(u32 ref) {
    OskActorState s;
    return osk_actors_get(ref, &s) ? IgV3{s.pos[0], s.pos[1], s.pos[2]} : IgV3{0, 0, 0};
}
IgV3 chest(u32 ref) { const IgV3 p = whereabouts(ref); return {p.x, p.y, p.z + 80.f}; }
f32 flat(IgV3 a, IgV3 b) { return std::hypot(a.x - b.x, a.y - b.y); }
IgV3 from_him(f32 heading, f32 dist) { const IgV3 p = ig_player(); return {p.x + dist * std::sin(heading), p.y + dist * std::cos(heading), p.z}; }
bool told() { return osk_quest_actor_state(ig_qs(), LYDIA) & OSK_QAS_DOING_FAVOR; }
bool hold_on_her() {
    ig_approach_actor(LYDIA);
    ig_aim(chest(LYDIA), 30);
    OskInput in{};
    in.buttons = in.pressed = OSK_BTN_CROSS;
    ig_step(in);
    ig_hold(OSK_BTN_CROSS, 12);
    ig_idle(20);
    return told();
}
// Points at it and presses; what was offered there.
std::string tell(IgV3 at) {
    ig_aim(at, 60);
    const std::string p = ig_prompt();
    ig_press(OSK_BTN_CROSS, 2);
    return p;
}
s32 has(u32 form) {
    OskActorState s;
    OskInventory *bag = osk_actors_get(LYDIA, &s) ? osk_loot_open(LYDIA, s.npc_id, OSK_CONT_KIND_CORPSE) : nullptr;
    return bag ? osk_inv_count(bag, form) : 0;
}
bool clear(IgV3 a, IgV3 b) { // nothing solid between, at the hip and at the chest
    for (f32 up : {60.f, 100.f}) {
        const f32 o[3] = {a.x, a.y, a.z + up}, l = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
        const f32 u[3] = {(b.x - a.x) / l, (b.y - a.y) / l, (b.z - a.z) / l};
        OskRayHit h;
        if (l > 1.f && osk_collision_raycast(osk_app_collision(), o, u, l, &h)) return false;
    }
    return true;
}
// Out of houses and dungeons and in again: is she in the open beside him? IG_DOORS=n: that many of the game's doors.
void doors() {
    struct Out { u32 world, cell; IgV3 at; f32 heading; };
    std::vector<Out> outs = {{0x3C, 0x15235, {-145264.f, 116979.f, -13682.f}, (f32)M_PI}}; // Northwatch Keep, where it was seen
    const OskRecLookup *t = ui_tab("DOOR");
    std::vector<Out> all;
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecDoor d;
        if (!osk_rec_lookup_row_at(t, i, &d, sizeof d) || !d.cell || d.dest_cell || d.dest_world != 0x3C) continue;
        all.push_back({d.dest_world, d.cell, {d.dest_pos[0], d.dest_pos[1], d.dest_pos[2]}, d.dest_rot_z});
    }
    const char *e = std::getenv("IG_DOORS");
    const u32 want = e ? (u32)std::atoi(e) : 5u;
    for (u32 i = 0; i < want && i < all.size(); i++) outs.push_back(all[(size_t)i * all.size() / want]);
    int seen = 0, bad = 0, before = 0;
    for (const Out &o : outs) {
        ig_until(400, [] { const IgV3 l = whereabouts(LYDIA); return flat(l, ig_player()) < 600.f; });
        if (!ig_travel(o.world, 0, o.at, o.heading)) continue;
        const bool here = ig_until(300, [] { OskActorState s; return osk_actors_get_loaded(LYDIA, &s) != 0; });
        ig_idle(10);
        const IgV3 him = ig_player(), her = whereabouts(LYDIA);
        seen++;
        OskActorState s;
        const bool fights = here && osk_actors_get(LYDIA, &s) && s.combat; // (an enemy at that door)
        bool fought = false; // (somebody she has just struck down at that door: she comes back from there)
        for (const OskActorState &a : ig_actors()) fought |= a.dead && ig_dist({a.pos[0], a.pos[1], a.pos[2]}, her) < 600.f;
        const bool open = fights || (here && fought) || (here && flat(him, her) < 400.f && flat(him, her) > 40.f && std::fabs(him.z - her.z) < 150.f && clear(him, her));
        const bool was = clear(him, {him.x - 96.f, him.y - 96.f, him.z}); // where all of them stood up to 1.3.0
        bad += !open, before += !was;
        if (!open) ig_note("cell %08X -> %.0f %.0f %.0f: she is at %.0f %.0f %.0f%s", (unsigned)o.cell, (double)him.x, (double)him.y, (double)him.z, (double)her.x, (double)her.y, (double)her.z, here ? "" : ", not loaded");
        ig_travel(IG_TAMRIEL, 0x165A8, {-900.f, 300.f, 64.f}, 0.f); // (Breezehome: another cell between)
    }
    IG_CHECK(seen && !bad, "she stands in the open beside him after %d doors (%d not; %d of the old places are walled off)", seen, bad, before);
}
}

void ig_orders(const std::string &data) { // 20
    if (!ig_boot(data, IG_TAMRIEL, AT, 4.2f, 13.f)) { IG_CHECK(false, "the game starts outside Whiterun"); return; }
    ig_console("tgm");
    ig_read_boxes(true);
    ig_until(900, ig_arrived), ig_idle(60);
    for (const char *line : {"prid a2c94", "enable", "moveto 14", "prid"}) {
        std::string said;
        ig_console(line, &said);
        ig_note("%s: %s", line, said.c_str());
    }
    IG_CHECK(ig_until(600, [] { OskActorState s; return osk_actors_get_loaded(LYDIA, &s) != 0; }), "Lydia comes");
    { // "Follow me. I need your help.": what that line does (DialogueFollowerScript.SetFollower)
        OskScriptVM *vm = osk_quest_app_vm();
        OskScriptValue who = osk_script_obj(LYDIA, 0);
        const OskScriptInst q = osk_script_instance_find(vm, FOLLOWERS, 0, osk_script_name(vm, "dialoguefollowerscript"));
        IG_CHECK(q && osk_script_call(vm, q, osk_script_name(vm, "setfollower"), &who, 1), "she is asked along");
    }
    ig_idle(60);
    IG_CHECK(osk_quest_takes_orders(ig_qs(), LYDIA), "Lydia is with him");

    { // "I've got your back", every twenty seconds: her package (PlayerFollowerPackage) allows no hellos, only idle chatter
        OskDialogueStats was, now;
        ig_until(600, [] { return flat(whereabouts(LYDIA), ig_player()) < 140.f; });
        osk_dialogue_stats(&was);
        float nearest = 1e9f;
        for (int i = 0; i < 60; i++) ig_approach_actor(LYDIA), ig_idle(45), nearest = std::min(nearest, flat(whereabouts(LYDIA), ig_player()));
        osk_dialogue_stats(&now);
        IG_CHECK(nearest < 170.f && now.hellos == was.hellos, "she does not greet whom she goes with (%u hellos, %u lines in all, %.0f away)", now.hellos - was.hellos, now.barks - was.barks, (double)nearest);
        IG_CHECK(osk_quest_package_quiet(ig_qs(), 0x5C84Bu, 0) && !osk_quest_package_quiet(ig_qs(), 0x5C84Bu, 7) && !osk_quest_package_quiet(ig_qs(), 0x3EAB9u, 0), "her package says so, others' do not");
    }

    // ---- let go at once: a talk
    ig_approach_actor(LYDIA);
    ig_press(OSK_BTN_CROSS, 20);
    IG_CHECK(osk_dialogue_active() && !told(), "CROSS pressed and let go talks to her");
    osk_dialogue_end(), ig_idle(20);

    // ---- go there
    IG_CHECK(hold_on_her(), "held: she waits to be told");
    { // "What do you need?" is said outside a conversation: it has a subtitle, with her name
        std::string said;
        ig_until(240, [&] { const OskDialogueView *v = osk_dialogue_view(); if (v->subtitle && !std::strcmp(v->subtitle_speaker, "Lydia")) said = v->subtitle; return !said.empty(); });
        IG_CHECK(!said.empty(), "what she says has a subtitle: \"%s\"", said.c_str());
    }
    const IgV3 her = whereabouts(LYDIA), him = ig_player();
    const f32 beside = std::atan2(her.x - him.x, her.y - him.y);
    f32 side = beside + 1.4f; // not through her, and where the ground he looks at can be walked on (there are rocks around)
    for (f32 turn : {1.4f, 1.6f, 1.2f, 1.8f, 1.f, -1.4f}) {
        const IgV3 to = from_him(beside + turn, 450.f);
        const f32 o[3] = {him.x, him.y, him.z + 120.f}, l = std::sqrt(450.f * 450.f + 120.f * 120.f), u[3] = {(to.x - o[0]) / l, (to.y - o[1]) / l, -120.f / l};
        OskRayHit h;
        f32 z;
        if (!osk_collision_raycast(osk_app_collision(), o, u, 2100.f, &h)) continue;
        bool all = true; // (and a bit around it: he does not look from exactly there)
        for (f32 x : {-40.f, 0.f, 40.f}) for (f32 y : {-40.f, 0.f, 40.f}) { const f32 p[3] = {h.point[0] + x, h.point[1] + y, h.point[2] + 8.f}; all &= osk_nav_locate(p, &z) != 0; }
        if (all) { side = beside + turn; break; }
    }
    const IgV3 spot = from_him(side, 450.f);
    const std::string go = tell(spot);
    IG_CHECK(go.find("Wait") != std::string::npos, "the ground is offered (\"%s\")", go.c_str());
    ig_until(600, [&] { return flat(whereabouts(LYDIA), spot) < 130.f; });
    ig_idle(60);
    IG_CHECK(flat(whereabouts(LYDIA), spot) < 180.f && told(), "she goes there (%.0f off it)", (double)flat(whereabouts(LYDIA), spot));
    const IgV3 there = whereabouts(LYDIA);
    ig_idle(300);
    IG_CHECK(flat(whereabouts(LYDIA), there) < 40.f, "and stays (%.0f)", (double)flat(whereabouts(LYDIA), there));

    // ---- take that
    OskInventory *inv = osk_inv_player();
    osk_inv_add(inv, HELMET, 1, 0), osk_witems_drop((u32)osk_inv_find(inv, HELMET), 1);
    IgV3 lies{};
    for (int still = 0, go = 0; still < 60 && go < 900; go++) { // (on this slope it rolls, as soon as its shape has loaded)
        ig_idle(1);
        for (u32 i = 0; i < OSK_WITEMS_DROPPED_MAX; i++)
            if (const OskDroppedItem *d = osk_witems_dropped(i); d && d->form == HELMET) {
                const IgV3 now = {d->pos[0], d->pos[1], d->pos[2] + 4.f};
                still = go > 120 && ig_dist(now, lies) < 0.05f ? still + 1 : 0, lies = now;
            }
    }
    ig_hold(0, 25, 0.f, -1.f);
    const s32 had = has(HELMET), mine = osk_inv_count(inv, HELMET);
    const std::string take = tell(lies);
    IG_CHECK(take.find("Take") != std::string::npos, "a helmet on the ground is offered (\"%s\")", take.c_str());
    ig_until(600, [&] { return has(HELMET) > had; });
    IG_CHECK(has(HELMET) == had + 1 && osk_inv_count(inv, HELMET) == mine, "she takes it (%d, she is %.0f off)", (int)has(HELMET), (double)flat(whereabouts(LYDIA), lies));

    // ---- attack that one
    const IgV3 e = from_him(side + 1.2f, 700.f);
    const f32 pos[3] = {e.x, e.y, e.z + 60.f};
    const u32 foe = osk_quest_spawn(ig_qs(), BANDIT, pos, 0.f, 0);
    ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(foe, &s) && osk_combatant_get(foe); });
    const f32 full = ig_health(foe);
    const std::string hit = tell(chest(foe));
    ig_note("offered on the bandit: \"%s\"", hit.c_str());
    ig_until(1200, [&] { return ig_health(foe) < full * 0.7f || osk_actors_is_dead(foe); });
    IG_CHECK(ig_health(foe) < full || osk_actors_is_dead(foe), "she fights him (%.0f of %.0f)", (double)ig_health(foe), (double)full);
    ig_until(3000, [&] { return osk_actors_is_dead(foe) != 0; });
    ig_idle(200);

    // ---- not him: her own morals would let her (Lydia's are "any crime"), a better person's would not
    if (!told()) hold_on_her();
    ig_stand({17724.f, -12552.f, -4743.f}, 0.f), ig_idle(30);
    ig_console("prid a2c94"), ig_console("setav morality 3"), ig_console("prid");
    const std::string friendly = tell({whereabouts(DRIVER).x, whereabouts(DRIVER).y, whereabouts(DRIVER).z + 50.f});
    ig_idle(200);
    OskActorState l{};
    IG_CHECK(friendly.find("Attack") != std::string::npos && osk_actors_get_loaded(LYDIA, &l) && !l.combat && !osk_quest_combat_target(ig_qs(), LYDIA), "she does not attack the carriage's driver (\"%s\")", friendly.c_str());

    // ---- that was all
    if (!told()) IG_CHECK(hold_on_her(), "she can be told again");
    ig_press(OSK_BTN_CIRCLE, 10);
    IG_CHECK(!told(), "Back lets her go");
    const IgV3 he = from_him(1.0f, 900.f);
    ig_walk_to(he, 60.f, 400);
    ig_idle(240);
    IG_CHECK(!told(), "and she is not asked again");
    IG_CHECK(hold_on_her(), "held once more");
    ig_idle(41 * 30);
    IG_CHECK(!told(), "forty seconds without an order end it");
    doors();
    ig_budget("orders");
}
