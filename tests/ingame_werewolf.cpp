// Scenario 20: the player as a werewolf, on the plain south of Whiterun.
//   - Beast Form: the change takes its time, the player's race becomes the werewolf's, a wolf stands in for the hero's body,
//     health and stamina rise, the gear is off
//   - it runs and sprints as fast as its records say; the stick's side changes nothing of that
//   - R and L strike with the claws, held: a blow with more behind it, which costs stamina; a bandit dies of them
//   - the shout button howls, and what is ahead fears it
//   - CROSS at the body ("Feed"): health comes back, and a body is eaten once
//   - nobody to talk to
//   - a save made in the form is loaded in the form
//   - the time runs out: the person is back
//   - Hircine's Ring, given by a script: worn it gives its power, to a werewolf alone; taken off the power goes (issue #208)
#include "ingame_harness.h"

#include <osk/actors.h>

extern "C" {
#include "game/settings.h"
}

static const IgV3 PLAIN = {4000.f, -20000.f, -5000.f};
#define WOLF_RACE 0x000CDD84u
#define HOWL_FEAR 0x000CF796u // MGEF of the Howl of Terror's first word

static bool state(u32 ref, OskActorState *s) {
    OskActorState any;
    return osk_actors_get_loaded(ref, s ? s : &any) != 0;
}
static bool wolf() { return osk_quest_player_race(ig_qs()) == WOLF_RACE; }
static f32 av(int i) { return osk_app_combat_info()->av[i]; }
static u32 stand_in() { // the actor the hero's body has become
    for (u32 r = 0xFF810000u; r < 0xFF810010u; r++)
        if (state(r, nullptr)) return r;
    return 0;
}
static u32 put(u32 base, f32 ahead) {
    const IgV3 p = ig_player();
    const f32 h = std::atan2(-ig_frame()->view.view[8], -ig_frame()->view.view[9]);
    const f32 at[3] = {p.x + ahead * std::sin(h), p.y + ahead * std::cos(h), p.z + 20.f};
    const u32 ref = osk_quest_spawn(ig_qs(), base, at, h + (f32)M_PI, 0);
    ig_until(600, [&] { return state(ref, nullptr) && osk_combatant_get(ref); });
    return ref;
}
static f32 pace(f32 x, f32 y, u32 buttons) {
    OskInput in{};
    in.lx = x, in.ly = y, in.buttons = in.pressed = buttons;
    for (int i = 0; i < 40; i++) ig_step(in), in.pressed = 0;
    f32 way = 0.f;
    for (int i = 0; i < 30; i++) {
        const IgV3 a = ig_player();
        ig_step(in);
        const IgV3 b = ig_player();
        way += ig_dist(a, b); // (along the slope: that is what a speed is)
    }
    return way / (30.f * IG_DT);
}
static void face(u32 ref, f32 dist) {
    OskActorState s;
    if (!state(ref, &s)) return;
    const IgV3 p = ig_player();
    const f32 a = std::atan2(p.x - s.pos[0], p.y - s.pos[1]);
    ig_stand({s.pos[0] + std::sin(a) * dist, s.pos[1] + std::cos(a) * dist, s.pos[2] + 10.f}, a + (f32)M_PI);
    ig_aim({s.pos[0], s.pos[1], s.pos[2] + (osk_actors_is_dead(ref) ? 30.f : 90.f)}, 30);
}

void ig_werewolf(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, PLAIN, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_travel(IG_TAMRIEL, 0, PLAIN, 0.f); // (over the loading screen: the ground is there)
    ig_menus_close(); // (somebody on the road may have spoken to him already)
    ig_console("killall"); // (what lives there would eat him while he waits)
    ig_idle(90);
    const f32 health = av(OSK_AV_HEALTH), stamina = av(OSK_AV_STAMINA);
    const IgV3 p = ig_player();
    const f32 at[3] = {p.x, p.y, p.z};
    IG_CHECK(!osk_app_beast_form() && !stand_in(), "a person at first");
    IG_CHECK(app_magic_cast_now(0x00092C48u, at) > 0, "Beast Form is cast");
    ig_idle(60);
    IG_CHECK(!wolf(), "the change takes a while");
    IG_CHECK(ig_until(240, [] { return wolf(); }), "the race becomes the werewolf's");
    ig_idle(90);
    IG_CHECK(osk_app_beast_form() && stand_in(), "a werewolf stands there (%08X)", (unsigned)stand_in());
    f32 back[3] = {-1.f, -1.f, -1.f};
    for (int k = 0; k < 3; k++) osk_quest_actor_value(ig_qs(), IG_PLAYER, 27 + k, 0, &back[k]);
    IG_CHECK(back[0] == 0.f && back[1] == 5.f && back[2] == 20.f, "a werewolf's wounds stay open, magicka and stamina come back: %.1f, %.1f and %.1f percent a second (the original: 0, 5, 20)",
             (double)back[0], (double)back[1], (double)back[2]);
    IG_CHECK(std::fabs(av(OSK_AV_HEALTH) - health - 50.f) < 2.f && av(OSK_AV_STAMINA) > stamina + 90.f, "health %.0f -> %.0f, stamina %.0f -> %.0f", (double)health,
             (double)av(OSK_AV_HEALTH), (double)stamina, (double)av(OSK_AV_STAMINA));

    ig_note("stands at %.0f %.0f %.0f %s", (double)ig_player().x, (double)ig_player().y, (double)ig_player().z, ig_notices().c_str());
    const f32 run = pace(0.f, -1.f, 0), side = pace(1.f, 0.f, 0);
    ig_idle(30);
    const f32 sprint = pace(0.f, 1.f, OSK_BTN_CIRCLE);
    IG_CHECK(std::fabs(run - side) < 0.05f * run && run > 250.f, "it runs %.0f back, to the side %.0f", (double)run, (double)side);
    IG_CHECK(sprint > run * 1.15f, "it sprints %.0f", (double)sprint);
    ig_idle(60);

    // the claws
    const u32 foe = put(0x0001E7CFu, 160.f);
    const f32 full = ig_health(foe), before = av(OSK_AV_STAMINA);
    face(foe, 100.f);
    ig_press(OSK_BTN_R, 1);
    IG_CHECK(ig_until(40, [&] { return ig_health(foe) < full; }), "the right claw hits (%.0f -> %.0f)", (double)full, (double)ig_health(foe));
    ig_idle(25);
    const f32 half = ig_health(foe);
    face(foe, 100.f);
    ig_press(OSK_BTN_L, 1);
    IG_CHECK(ig_until(40, [&] { return ig_health(foe) < half; }), "the left claw hits (%.0f -> %.0f)", (double)half, (double)ig_health(foe));
    ig_idle(25);
    { // into the air: the press is a blow by itself, and one on a weak foe is the mauling instead
        OskActorState f;
        const IgV3 p = ig_player();
        if (osk_actors_get_loaded(foe, &f)) ig_stand(p, std::atan2(p.x - f.pos[0], p.y - f.pos[1]));
    }
    ig_hold(OSK_BTN_R, 30);
    ig_idle(45);
    IG_CHECK(av(OSK_AV_STAMINA) < before, "a blow with more behind it costs stamina (%.0f -> %.0f)", (double)before, (double)av(OSK_AV_STAMINA));
    for (int i = 0; i < 12 && !osk_actors_is_dead(foe); i++) { // (the last blow may be a mauling: whoever is put elsewhere drops it)
        if (osk_actors_in_killmove(foe)) { ig_until(480, [&] { return osk_actors_is_dead(foe) || !osk_actors_in_killmove(foe); }); continue; }
        face(foe, 100.f), ig_press(i & 1 ? OSK_BTN_L : OSK_BTN_R, 30);
    }
    IG_CHECK(osk_actors_is_dead(foe), "the bandit dies of the claws");
    ig_idle(120);

    // the meal
    ig_console("player.restoreav health 1000"); // (the one he fought may have been a mage)
    ig_console("player.damageav health 80");
    ig_idle(5);
    const f32 hungry = av(OSK_AV_HEALTH);
    bool offered = false;
    for (int i = 0; i < 4 && !offered; i++) face(foe, 60.f + 30.f * (f32)i), ig_idle(10), offered = ig_offered() == foe;
    IG_CHECK(offered && ig_prompt().find("Feed") != std::string::npos, "the body is offered as food (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 60);
    IG_CHECK((osk_quest_actor_state(ig_qs(), foe) & OSK_QAS_EATEN) != 0, "it feeds");
    IG_CHECK(std::fabs(av(OSK_AV_HEALTH) - hungry - 50.f) < 4.f, "health %.0f -> %.0f", (double)hungry, (double)av(OSK_AV_HEALTH));
    ig_idle(240);
    face(foe, 90.f);
    ig_idle(10);
    IG_CHECK(ig_offered() != foe, "a body is eaten once");

    // the howl (its record has no recovery time)
    AppMagicHudState h;
    app_magic_hud_state(&h);
    IG_CHECK(h.has_shout && h.shout >= 1.f, "a howl is at hand");
    const u32 prey = put(0x00023ABEu, 300.f);
    ig_hold(OSK_BTN_EXT_R2, 6);
    IG_CHECK(ig_until(60, [&] { return app_magic_actor_has_effect(prey, HOWL_FEAR) != 0; }), "a wolf ahead fears the howl");
    ig_idle(90);
    ig_console("killall");

    // a save
    std::vector<u8> img = ig_save();
    const u32 was = stand_in();
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK, "the save loads");
    ig_until(600, [] { return ig_arrived() && wolf(); });
    ig_idle(60);
    IG_CHECK(wolf() && osk_app_beast_form() && stand_in(), "still a werewolf (%08X, was %08X)", (unsigned)stand_in(), (unsigned)was);

    // its time runs out
    ig_hurry(true);
    IG_CHECK(ig_until(30 * 260, [] { static int n; if (!(++n % 600)) ig_console("killall"); return !wolf(); }), "the time runs out");
    ig_idle(240);
    ig_hurry(false);
    IG_CHECK(!osk_app_beast_form() && !stand_in(), "a person again");
    IG_CHECK(av(OSK_AV_HEALTH) >= 70.f && std::fabs(pace(0.f, -1.f, 0) - run) > 20.f, "health %.0f, and a person's pace", (double)av(OSK_AV_HEALTH));

    // the ring: put on as the inventory menu does, or the favorites and scripts (no word of theirs), 0 = nobody knows of it yet
    const u32 RING = 0x0002AC60u, POWER = 0x000F8306u;
    OskScriptVM *vm = osk_quest_app_vm();
    auto blood = [&](bool on) {
        const OskScriptInst c = osk_script_instance_find(vm, 0x0004B2D9u, 0, osk_script_name(vm, "companionshousekeepingscript"));
        return c && osk_script_instance_set_property(vm, c, osk_script_name(vm, "playerhasbeastblood"), osk_script_bool(on)) == OSK_OK;
    };
    ig_console("player.additem 2ac60 1");
    IG_CHECK(blood(false), "the Companions' quest knows about his blood");
    osk_inv_equip(RING, 1), ig_idle(40);
    IG_CHECK(osk_inv_is_equipped(RING) && !app_magic_knows(POWER), "the ring gives a person nothing");
    osk_inv_equip(RING, 0), ig_idle(40);
    blood(true);
    for (int k = 0; k < 2; k++) {
        osk_inv_equip(RING, 1), ig_idle(40);
        IG_CHECK(app_magic_knows(POWER), "a werewolf who wears it has its power");
        if (k) break;
        osk_inv_equip(RING, 0), ig_idle(40);
        IG_CHECK(!app_magic_knows(POWER), "taken off, the power is gone");
    }
    IG_CHECK(app_magic_cast_now(POWER, at) > 0 && ig_until(400, [] { return wolf(); }), "and it turns him into one");
    ig_budget("after the form");
}
