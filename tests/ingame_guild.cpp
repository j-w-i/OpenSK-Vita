// Scenario 6: guild work, the parts of the Thieves Guild and the Dark Brotherhood that need more than talk.
//   - "A Chance Arrangement" (TG00): Madesi's ring taken out of his strongbox, then planted: crouched, the pocket's menu
//     opened, the player's own side of it, CROSS. The ring's own script (OnContainerChanged) moves the quest on.
//   - a quest's own item (an alias with the Quest Object flag) can't be dropped or stored while its quest runs
//   - the Dark Brotherhood's kidnapping: with the note delivered a night's sleep ends in the abandoned shack
#include "ingame_harness.h"

static const u32 TG00 = 0x21556, MADESI_BOX = 0x76F14, MADESI_RING = 0x76F12, BRANDSHEI = 0x19DDC;
static const u32 DB_ENTRANCE = 0x50F2E, SHACK = 0x50F1E;
static s32 stage(u32 q) { return osk_quest_get_stage(ig_qs(), q); }
static u32 count(u32 form) { return (u32)osk_inv_count(osk_inv_player(), form); }

// takes all of a chest, as the container menu's "Take All" does
static void empty_box(u32 ref) {
    OskInventory *c = osk_loot_open(ref, osk_quest_ref_base(ig_qs(), ref), OSK_CONT_KIND_CONTAINER);
    while (c && c->n) {
        const OskInvStack s = c->s[c->n - 1];
        const s32 n = osk_inv_transfer(c, (u32)(c->n - 1), s.count, osk_inv_player(), 0);
        if (n <= 0) break;
        osk_app_item_acquired(s.form, n, ref, 0);
    }
    osk_loot_touch(ref);
}

static void ring() {
    ig_console("setstage TG00 10");
    ig_idle(60);
    IG_CHECK(stage(TG00) == 10, "TG00 is at \"Steal Madesi's Ring\" (stage %d)", (int)stage(TG00));
    empty_box(MADESI_BOX);
    ig_idle(30);
    IG_CHECK(count(MADESI_RING) == 1 && stage(TG00) == 20, "out of the strongbox: ring %u, stage %d", (unsigned)count(MADESI_RING), (int)stage(TG00));
    ig_console("player.setav pickpocket 100");
    ig_idle(120);
    ig_menus_close(); // (Brynjolf has a word with him first)
    bool low = false;
    for (int go = 0; go < 6 && stage(TG00) == 20; go++) { // (9 of 10 at best: caught, he tries again)
        if (!ig_approach_actor(BRANDSHEI)) { ig_note("Brand-Shei is out of reach"); ig_idle(60); continue; }
        if (!low) ig_press(OSK_BTN_DOWN, 20); // crouched
        ig_press(OSK_BTN_CROSS, 2);
        low = ig_menu_up(OSK_UI_CONTAINER) && osk_ui_is_pickpocket();
        if (!low) { ig_menus_close(); ig_idle(30); continue; }
        ig_press(OSK_BTN_R, 15); // to the player's own side
        const bool on = ig_pick_all("Madesi");
        IG_CHECK(on, "Madesi's Ring is on the player's side of the pocket's menu (\"%s\")", ig_sel().c_str());
        if (on) ig_press(OSK_BTN_CROSS, 20);
        if (osk_ui_box_active()) ig_box_answer(0);
        ig_menus_close();
        ig_idle(30);
    }
    ig_until(300, [] { return stage(TG00) != 20; });
    IG_CHECK(count(MADESI_RING) == 0 && stage(TG00) == 30, "planted on Brand-Shei: ring %u, stage %d", (unsigned)count(MADESI_RING), (int)stage(TG00));
    ig_press(OSK_BTN_DOWN, 20);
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
    ring();
    shack();
}
