// Scenario 6: guild work, the parts of the Thieves Guild and the Dark Brotherhood that need more than talk.
//   - a quest's own item (an alias with the Quest Object flag) can't be dropped while its quest runs; an ordinary one can
//   - moved by a script or a guard while on a horse
//   - the Dark Brotherhood's kidnapping: with the note delivered a night's sleep ends in the abandoned shack
#include "ingame_harness.h"

static const u32 SHACK = 0x50F1E;
static u32 count(u32 form) { return (u32)osk_inv_count(osk_inv_player(), form); }

// A quest's own item stays with the player: the menu refuses to drop it (an alias with
// the Quest Object flag holds it), an ordinary one goes.
static void quest_item() {
    static const u32 AMULET = 0x6B217, POTION = 0x3EADD; // (Motierre's amulet)
    ig_console("setstage DB04a 20");
    ig_idle(120);
    ig_console("player.additem 3EADD 1");
    ig_idle(20);
    IG_CHECK(count(AMULET) == 1 && osk_quest_item_is_quest_object(ig_qs(), 0x14, AMULET), "Motierre's amulet is a quest item (%u)", (unsigned)count(AMULET));
    for (u32 form : {AMULET, POTION}) {
        OskItemInfo it;
        osk_items_get(form, &it);
        const u32 had = count(form);
        osk_ui_open_inventory();
        osk_app_pause(1);
        if (!ig_menu_up(OSK_UI_INVENTORY) || !ig_pick_all(it.name)) { IG_CHECK(false, "\"%s\" is in the inventory menu", it.name); ig_menus_close(); continue; }
        ig_press(OSK_BTN_SQUARE, 20);
        if (osk_ui_box_active()) ig_box_answer(0);
        ig_menus_close();
        ig_idle(20);
        if (form == AMULET) IG_CHECK(count(form) == had, "\"%s\" can't be dropped (%u)", it.name, (unsigned)count(form));
        else IG_CHECK(count(form) == had - 1, "\"%s\" is dropped (%u of %u left)", it.name, (unsigned)count(form), (unsigned)had);
    }
}

// Taken elsewhere on horseback (a script, jail, a map marker): the player is there and on foot, not back in the saddle.
static bool mount(u32 *horse) {
    if (!*horse) {
        static const u32 HORSE = 0x109E3D; // (the one Whiterun's stables sell)
        const IgV3 p = ig_player();
        const f32 yaw = std::atan2(-ig_frame()->view.view[8], -ig_frame()->view.view[9]);
        const f32 at[3] = {p.x + 250.f * std::sin(yaw), p.y + 250.f * std::cos(yaw), p.z + 20.f};
        *horse = osk_quest_spawn(ig_qs(), HORSE, at, yaw, 0);
        ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(*horse, &s) != 0; });
        ig_idle(60);
    }
    OskActorState s;
    for (int go = 0; go < 6; go++) {
        if (!osk_actors_get_loaded(*horse, &s)) return false;
        const f32 side = s.heading + (f32)M_PI * 0.5f; // from its left or right, as one gets on
        const f32 a = go & 1 ? side + (f32)M_PI : side;
        ig_stand({s.pos[0] - std::sin(a) * 110.f, s.pos[1] - std::cos(a) * 110.f, s.pos[2] + 8.f}, a);
        ig_aim({s.pos[0], s.pos[1], s.pos[2] + 100.f}, 25);
        ig_press(OSK_BTN_CROSS, 60);
        const IgV3 p = ig_player();
        if (osk_actors_get_loaded(*horse, &s) && std::hypot(p.x - s.pos[0], p.y - s.pos[1]) < 40.f) return true; // in the saddle
    }
    return false;
}
static void ride() {
    u32 horse = 0;
    if (!ig_travel(0x3C, 0, {20549.f, -45100.f, -4000.f}, 0.f)) { IG_CHECK(false, "out to the plain"); return; }
    ig_idle(60);
    const IgV3 at = ig_player();
    const bool up = mount(&horse);
    IG_CHECK(up, "on the horse %08X", (unsigned)horse);
    if (!up) return;
    const f32 to[3] = {at.x + 1500.f, at.y, at.z + 50.f};
    osk_app_teleport(to, 0.f);
    ig_idle(60);
    f32 off = std::hypot(ig_player().x - to[0], ig_player().y - to[1]);
    IG_CHECK(off < 200.f, "moved by a script while riding, he is where he was sent (%.0f away)", (double)off);
    ig_stand(at, 0.f);
    const bool again = mount(&horse);
    IG_CHECK(again, "and can get on it again");
    if (!again) return;
    IG_CHECK(ig_travel(0, 0x16BD4, {-250.f, 57.f, 64.f}, 0.f), "taken indoors while riding (as jail does)");
    ig_idle(120);
    off = std::hypot(ig_player().x + 250.f, ig_player().y - 57.f);
    IG_CHECK(ig_frame()->interior && off < 200.f, "he is there, on foot (%.0f away)", (double)off);
}

static void shack() {
    ig_console("setstage DBEntranceQuest 20");
    ig_idle(60);
    osk_ui_open_wait(1); // (as an unowned bed does)
    osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_WAIT), "the sleep menu opens");
    const u32 done = ig_frame()->transitions_done;
    ig_press(OSK_BTN_CROSS, 10);
    ig_until(1200, [] { return ig_frame()->interior && ig_frame()->location_form == SHACK; });
    ig_settle(done);
    ig_until(1200, [] { return ig_frame()->interior && ig_frame()->transition == OSK_APP_TRANSITION_NONE; });
    IG_CHECK(ig_frame()->interior && ig_frame()->location_form == SHACK, "slept with the note in the pocket, woken in the abandoned shack (%08X)", (unsigned)ig_frame()->location_form);
}

void ig_guild(const std::string &data) {
    if (!ig_boot(data, 0x16BB4, {173111.f, -96790.f, 11112.f}, 0.f, 12.f)) { IG_CHECK(false, "the game starts in Riften's market"); return; }
    ig_read_boxes(true);
    ig_idle(120);
    quest_item();
    ride();
    shack();
}
