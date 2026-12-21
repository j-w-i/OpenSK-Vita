// Scenario 6: guild work, the parts of the Thieves Guild and the Dark Brotherhood that need more than talk.
//   - "A Chance Arrangement" (TG00): Madesi's ring taken out of his strongbox, then planted: crouched, the pocket's menu
//     opened, the player's own side of it, CROSS. The ring's own script (OnContainerChanged) moves the quest on.
//   - a quest's own item (an alias with the Quest Object flag) can't be dropped or stored while its quest runs
//   - a brawl ("Loose Ends", TG01): fists, onlookers, going down on either side, the debt
//   - moved by a script or a guard while on a horse
//   - the Dark Brotherhood's kidnapping: with the note delivered a night's sleep ends in the abandoned shack
#include "ingame_harness.h"

static const u32 TG00 = 0x21556, MADESI_BOX = 0x76F14, MADESI_RING = 0x76F12, BRANDSHEI = 0x19DDC;
static const u32 SHACK = 0x50F1E;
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
        const bool on = ig_pick_all("Madesi");
        IG_CHECK(on, "Madesi's Ring is on the player's side of the pocket's menu (\"%s\")", ig_sel().c_str());
        if (on) ig_press(OSK_BTN_SQUARE, 20); // "Store": CROSS would put it on his own finger
        if (osk_ui_box_active()) ig_box_answer(0);
        ig_menus_close();
        ig_idle(30);
    }
    ig_until(300, [] { return stage(TG00) != 20; });
    IG_CHECK(count(MADESI_RING) == 0 && stage(TG00) == 30, "planted on Brand-Shei: ring %u, stage %d", (unsigned)count(MADESI_RING), (int)stage(TG00));
    ig_press(OSK_BTN_DOWN, 20);
}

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

// Taken elsewhere on horseback (a script, jail): the player is there, not back in the saddle.
static void ride() {
    ig_console("player.placeatme 109E3D 1");
    ig_idle(60);
    u32 horse = 0;
    OskActorState s;
    OskActorInfo ai;
    for (u32 i = 0; i < 64 && !horse; i++) if (osk_actors_debug_info(i, &ai) && osk_actors_get(ai.ref_id, &s) && s.npc_id == 0x109E3D) horse = ai.ref_id;
    if (!horse || !ig_approach_actor(horse)) { ig_note("no horse to ride (%08X)", (unsigned)horse); return; }
    ig_press(OSK_BTN_CROSS, 60);
    const IgV3 at = ig_player();
    const f32 to[3] = {at.x + 1500.f, at.y, at.z + 50.f};
    osk_app_teleport(to, 0.f);
    ig_idle(60);
    IG_CHECK(std::hypot(ig_player().x - to[0], ig_player().y - to[1]) < 200.f, "moved while on a horse, he is where he was sent (%.0f away)",
             (double)std::hypot(ig_player().x - to[0], ig_player().y - to[1]));
}

// "Loose Ends" (TG01): Haelga won't pay, so it comes to blows. Bare fists on both, whoever is in the room only watches, she
// goes to her knees instead of dying, and pays. The other way round he goes down and has lost, alive.
static bool sword_in_hand() {
    const OskInventory *v = osk_inv_player();
    for (u32 i = 0; i < v->n; i++) if (v->s[i].form == 0x12EB7 && v->s[i].flags & (OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L)) return true;
    return false;
}
static s32 brawl_stage() { return stage(0x47AE6); }
static bool brawl_begins() {
    static const u32 HAELGA = 0x19DDA;
    for (int go = 0; go < 4; go++) {
        if (!ig_talk_to(HAELGA) || !ig_talk_pick("message from Brynjolf") || !ig_talk_pick("(Brawl)")) { ig_menus_close(); ig_idle(60); continue; }
        const auto on = [] { return osk_quest_is_running(ig_qs(), 0x47AE6) && brawl_stage() >= 10 && brawl_stage() < 100; };
        ig_until(900, on);
        ig_menus_close();
        if (on()) return true;
    }
    return false;
}
static void brawl() {
    static const u32 HAELGA = 0x19DDA;
    ig_console("setstage TG01 20");
    ig_console("player.setav health 100");
    if (!ig_travel(0, 0x16BD4, {-250.f, 57.f, 64.f}, 0.f)) { IG_CHECK(false, "into Haelga's Bunkhouse"); return; }
    ig_idle(120);
    ig_arm(IG_SWORD);
    ig_lower();
    const bool on = brawl_begins();
    IG_CHECK(on, "\"(Brawl)\" starts one with Haelga (stage %d)", (int)brawl_stage());
    if (!on) return;
    ig_idle(30);
    IG_CHECK(!sword_in_hand(), "his sword is put away for it");
    // he takes it standing: down, not dead
    ig_console("player.damageav health 85");
    ig_until(3600, [] { return brawl_stage() >= 180 || osk_app_player_dead(); });
    IG_CHECK(!osk_app_player_dead() && osk_quest_stage_done(ig_qs(), 0x47AE6, 180), "beaten, he goes down and lives (stage %d, dead %d)", (int)brawl_stage(), osk_app_player_dead());
    IG_CHECK(!osk_quest_stage_done(ig_qs(), 0x47AE6, 150), "nobody in the room has joined in");
    ig_until(1800, [] { return !osk_quest_is_running(ig_qs(), 0x47AE6); });
    ig_idle(300);
    ig_console("player.setav health 500");
    ig_console("player.restoreav health 500");
    if (!brawl_begins()) { IG_CHECK(false, "a second try with Haelga (stage %d)", (int)brawl_stage()); return; }
    for (int k = 0; k < 90 && !osk_quest_actor_bleeding(ig_qs(), HAELGA) && brawl_stage() < 100 && !osk_actors_is_dead(HAELGA); k++) ig_fight(HAELGA, IG_SWORD, 70.f, 1, false);
    IG_CHECK(!osk_actors_is_dead(HAELGA) && osk_quest_stage_done(ig_qs(), 0x47AE6, 15) && !osk_quest_stage_done(ig_qs(), 0x47AE6, 150), "she is on her knees, alive, no rule broken (stage %d)", (int)brawl_stage());
    ig_until(1800, [] { return stage(0x1F326) >= 45 || osk_dialogue_active(); });
    for (int k = 0; k < 4 && !osk_quest_stage_done(ig_qs(), 0x1F326, 45); k++) {
        if (!osk_dialogue_active()) ig_talk_to(HAELGA);
        if (ig_talk_choices()) ig_talk_pick("message from Brynjolf");
        ig_until(900, [] { return !osk_dialogue_active(); });
        ig_menus_close();
        ig_idle(60);
    }
    IG_CHECK(osk_quest_stage_done(ig_qs(), 0x1F326, 45), "and Haelga pays (TG01 stage %d)", (int)stage(0x1F326));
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
    quest_item();
    ride();
    brawl();
    shack();
}
