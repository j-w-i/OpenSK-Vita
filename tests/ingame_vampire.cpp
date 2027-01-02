// Scenario 27: vampirism, as the game's scripts run it (VampireDiseaseEffectScript, PlayerVampireQuestScript).
//   - Sanguinare Vampiris is caught: 25 health less, the message
//   - sunset and sunrise tell of it, three days later the player turns: race, eyes, powers, abilities
//   - in the sun it hurts, a day without blood is a stage more, up to the fourth, which everybody hates
//   - blood brings back the first stage, Falion's cure the living race
//   - Cure Disease before the third day ends it
//   - a save made on the way goes on
#include "ingame_harness.h"

extern "C" {
#include "game/blessings.h"
}

#define VAMPIRE_QUEST 0x000EAFD5u
static const IgV3 PLAIN = {4000.f, -20000.f, -5000.f};
#define SANGUINARE 0x000B8780u
#define NORD_VAMPIRE 0x00088794u

static f32 av(int i) { return osk_app_combat_info()->av[i]; }
static void hours(int n) { // as the wait menu passes them, a frame or two between
    for (int i = 0; i < n; i++) {
        osk_app_hour_passes(0, i == 0, i == n - 1);
        ig_idle(4);
    }
}
static u32 race() { return osk_quest_player_race(ig_qs()); }
static bool has(u32 spell) { return osk_quest_has_spell(ig_qs(), 0x14u, spell) != 0; }
static bool call(const char *fn, bool with_player) {
    OskScriptVM *vm = osk_quest_vm(ig_qs());
    const OskScriptInst si = osk_script_instance_find(vm, VAMPIRE_QUEST, 0, osk_script_name(vm, "playervampirequestscript"));
    const OskScriptValue who = osk_script_obj(0x14u, 0);
    return si && osk_script_call(vm, si, osk_script_name(vm, fn), &who, with_player ? 1 : 0);
}
// From somebody he has charmed, by what the game offers with them (VampireFeed, entry point 14); 1 = he has drunk
static bool feed() {
    constexpr u32 FARMER = 0x001034E4, CHARM = 0x000C4DE2;
    const IgV3 p = ig_player();
    const f32 at[3] = {p.x, p.y + 110.f, p.z + 20.f};
    ig_console("tcai");
    const u32 ref = osk_quest_spawn(ig_qs(), FARMER, at, (f32)M_PI, 0);
    OskActorState a{};
    ig_until(600, [&] { return osk_actors_get(ref, &a) && osk_combatant_get(ref); });
    const auto asked = [&] {
        osk_actors_get(ref, &a);
        ig_stand({a.pos[0], a.pos[1] - 90.f, a.pos[2] + 10.f}, 0.f), ig_aim({a.pos[0], a.pos[1], a.pos[2] + 90.f}, 20);
        ig_press(OSK_BTN_CROSS, 3);
        return osk_ui_box_active() != 0;
    };
    IG_CHECK(!asked(), "no blood from who is awake and not charmed");
    if (osk_dialogue_active()) osk_dialogue_end();
    app_magic_hold(CHARM, OSK_APP_HAND_VOICE, 1), ig_idle(20);
    osk_actors_get(ref, &a);
    ig_stand({a.pos[0], a.pos[1] - 200.f, a.pos[2] + 10.f}, 0.f), ig_aim({a.pos[0], a.pos[1], a.pos[2] + 90.f}, 20);
    ig_hold(OSK_BTN_EXT_R2, 6), ig_idle(60);
    IG_CHECK(app_magic_actor_has_effect(ref, 0x0200BF72) != 0, "the charm has him");
    ig_read_boxes(false);
    IG_CHECK(asked(), "the charmed one: he is asked");
    const bool said = ig_box_answer(1) != 0;
    ig_read_boxes(true);
    return said;
}
static f32 o_clock() { return ig_frame()->hour; }

void ig_vampire(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, PLAIN, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_travel(IG_TAMRIEL, 0, PLAIN, 0.f);
    ig_console("killall");
    ig_console("tgm");
    ig_idle(90);
    const f32 health = av(OSK_AV_HEALTH);

    // caught, and cured in time
    ig_notices_clear();
    ig_console("player.addspell B8780");
    ig_idle(30);
    ig_note("caught: health %.0f, says \"%s\"", (double)av(OSK_AV_HEALTH), ig_notices().c_str());
    IG_CHECK(has(SANGUINARE) && std::fabs(av(OSK_AV_HEALTH) - (health - 25.f)) < 1.5f, "the disease takes 25 health (%.0f -> %.0f)", (double)health, (double)av(OSK_AV_HEALTH));
    const f32 here[3] = {ig_player().x, ig_player().y, ig_player().z};
    app_magic_cast_now(0x000ED0AAu, here); // CureDisease
    ig_idle(30);
    IG_CHECK(!has(SANGUINARE), "Cure Disease ends it");
    hours(80);
    IG_CHECK(race() == 0x13746u && !app_magic_has_ability(SANGUINARE), "and nothing comes of it (%08X)", (unsigned)race());
    ig_console("killall");

    // three days
    ig_console("player.addspell B8780");
    ig_notices_clear();
    const f32 from = o_clock();
    int dusk = 0;
    for (int i = 0; i < 24; i++) {
        hours(1);
        if (ig_notice("strange thirst")) dusk = (int)o_clock();
        ig_idle(10);
    }
    IG_CHECK(dusk >= 19 && dusk <= 20, "it stirs as the sun sets (at %d, from %.0f; \"%s\")", dusk, (double)from, ig_notices().c_str());
    std::vector<u8> img = ig_save();
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK, "a save on the way loads");
    ig_until(600, [] { return ig_arrived(); });
    ig_idle(60);
    IG_CHECK(has(SANGUINARE) && race() == 0x13746u, "still ill");
    hours(46);
    ig_idle(400);
    IG_CHECK(race() == 0x13746u, "two days and more: not yet");
    hours(4);
    IG_CHECK(ig_until(1200, [] { return race() == NORD_VAMPIRE && has(0x0002E1C3u); }), "after the third the player turns (%08X)", (unsigned)race());
    ig_idle(60);
    IG_CHECK(!has(SANGUINARE), "the disease is over");
    IG_CHECK(has(0x0008D5BFu) && has(0x000ED0A4u) && app_magic_has_ability(0x000C1E8Bu), "drain, servant, the sun's weakness");
    IG_CHECK(app_magic_race() == NORD_VAMPIRE && app_magic_has_ability(0x000ED0A8u), "the race's abilities");
    IG_CHECK(osk_cg_get_creature_form() == OSK_CG_FORM_VAMPIRE, "a vampire's eyes");
    IG_CHECK(osk_quest_global(ig_qs(), 0x000ED06Du) == 1.f, "PlayerIsVampire");

    // the sun
    while (o_clock() < 21.f && o_clock() > 4.f) hours(1);
    ig_idle(30);
    const f32 night = av(OSK_AV_HEALTH);
    ig_notices_clear();
    while (o_clock() < 9.f || o_clock() > 20.f) hours(1);
    ig_idle(60);
    ig_note("day: \"%s\"", ig_notices().c_str());
    IG_CHECK(av(OSK_AV_HEALTH) < night - 10.f && ig_notice("boils"), "the sun hurts (%.0f by night, %.0f by day)", (double)night, (double)av(OSK_AV_HEALTH));

    // hunger
    static const u32 kResist[4] = {0x2E1C3u, 0xED099u, 0xED09Du, 0xED09Eu};
    for (int s = 2; s <= 4; s++) {
        int waited = 0;
        while (!has(kResist[s - 1]) && waited < 60) hours(6), ig_idle(150), waited += 6;
        ig_idle(120);
        IG_CHECK(has(kResist[s - 1]) && !has(kResist[s - 2]), "stage %d after %d hours", s, waited);
        ig_console("killall");
    }
    IG_CHECK(has(0x000C4DE2u) && has(0x00088821u), "seduction and embrace");
    img = ig_save();
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK, "a vampire's save loads");
    ig_until(600, [] { return ig_arrived(); });
    ig_idle(60);
    IG_CHECK(race() == NORD_VAMPIRE && osk_cg_get_creature_form() == OSK_CG_FORM_VAMPIRE && has(kResist[3]), "still one");

    // blood
    ig_notices_clear();
    OskItemInfo bow;
    if (osk_items_get(0x02000800, &bow)) { // (who is charmed is asked for blood with Dawnguard only)
        IG_CHECK(feed(), "blood");
        IG_CHECK(ig_until(600, [] { return has(0x2E1C3u) && !has(0xED09Eu); }), "the first stage again");
    } else ig_note("no Dawnguard in this data: no blood from the charmed");
    ig_idle(60);
    ig_note("\"%s\"", ig_notices().c_str());

    // the cure
    IG_CHECK(call("vampirecure", true), "Falion's cure");
    IG_CHECK(ig_until(600, [] { return race() == 0x13746u && !has(0x2E1C3u); }), "alive");
    ig_idle(60);
    IG_CHECK(osk_cg_get_creature_form() == OSK_CG_FORM_NORMAL && app_magic_race() == 0x13746u && !app_magic_has_ability(0x000ED0A8u) && !app_magic_has_ability(0x000C1E8Bu),
             "the living race's eyes and abilities");
    IG_CHECK(std::fabs(av(OSK_AV_HEALTH) - health) < 1.5f, "health %.0f, as before %.0f", (double)av(OSK_AV_HEALTH), (double)health);
    ig_budget("after the cure");
}
