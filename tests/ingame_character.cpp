// Scenario 6: what enchanted and improved things are worth, and the enchanting table with the game's own menu, on the real records.
#include "ingame_harness.h"
#include "ui/ui_model.h"
#include "ui/ui_swf.h"

static s32 have(u32 f) { return osk_inv_count(osk_inv_player(), f); }
static void need(u32 f, s32 n) { if (have(f) < n) osk_inv_add(osk_inv_player(), f, n - have(f), 0); }

static OskItemInfo info(u32 f) { OskItemInfo it{}; osk_items_get(f, &it); return it; }
static void worth() { // 0x475450: the plain thing, and what its enchantment costs (a weapon's charge too)
    const u32 DAGGER = 0x1397E;
    // what the records make of it: value + 0.12 x charge + 8 x cost for a weapon, value + cost for what is worn
    static const struct { u32 form; s32 value; } k[] = {{0x1397E, 10}, {0x896AE, 112}, {0x49BB8, 127}, {0xFCEFD, 302}, {0xFCF02, 903}};
    for (const auto &t : k) IG_CHECK(info(t.form).value == t.value, "\"%s\" is worth %d (%d)", info(t.form).name, (int)info(t.form).value, (int)t.value);
    // improved: a sixth of its value more with every step up to legendary
    OskMadeItem m{};
    m.base = DAGGER, m.quality = 6;
    const u32 best = osk_items_make(&m);
    IG_CHECK(info(best).value == 20, "a legendary iron dagger is worth twice a plain one (%d)", (int)info(best).value);
    // older saves have the value written down: it stays, and both come back from a save
    m.quality = 3, m.value = 77;
    const u32 old = osk_items_make(&m);
    IG_CHECK(info(old).value == 77, "a thing from an older save keeps its value (%d)", (int)info(old).value);
    std::vector<u8> b(1u << 20);
    const u32 n = osk_made_save(b.data(), (u32)b.size());
    osk_made_reset();
    IG_CHECK(n && osk_made_load(b.data(), n) == OSK_OK && info(old).value == 77 && info(best).value == 20, "saved and loaded: %d, %d", (int)info(old).value, (int)info(best).value);
    osk_made_reset();
}

// What he improved or enchanted is seen in the menus like the plain thing (its own form is in no table: nothing was shown).
static void seen() {
    static const struct { u32 base; } k[] = {{0x1359D}, {0x13987}, {0x1CB64}, {0x13952}, {0x3B562}, {0x12EB6}}; // greatswords, a battle axe, armor, a bow, a shield
    u32 forms[OSK_ARRAY_COUNT(k)];
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) {
        OskMadeItem m{};
        m.base = k[i].base, m.quality = 3;
        osk_inv_add(osk_inv_player(), forms[i] = osk_items_make(&m), 1, 0);
    }
    osk_ui_open_inventory(), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_INVENTORY), "the inventory opens");
    for (const auto &t : k) {
        const std::string want = info(t.base).name;
        const bool on = ig_pick_all(want.c_str(), 6, [] { return osk_item_made(osk_ui_swf_item()) != nullptr; });
        const OskFrameView *v;
        OskDrawList *l;
        const bool there = on && ig_until(300, [&] { osk_ui_model_tick(nullptr, &ig_frame()->view, 1.f / 30.f); return osk_ui_model_draws(&v, &l) != 0; });
        IG_CHECK(there && osk_item_made(osk_ui_swf_item()), "an improved \"%s\" is seen in the inventory (\"%s\")", want.c_str(), ig_sel().c_str());
    }
    ig_menus_close();
    for (const u32 f : forms) osk_inv_remove(osk_inv_player(), f, 1);
}

static f32 fire_of(u32 base) { // the fire damage of the dagger the player made
    for (u32 i = 0; i < osk_inv_player()->n; i++) {
        const OskMadeItem *m = osk_item_made(osk_inv_player()->s[i].form);
        if (osk_item_base(osk_inv_player()->s[i].form) == base && m && m->n) return m->fx[0].magnitude;
    }
    return -1.f;
}
static std::string name_of(u32 base) { // the name the thing made of it has in the bag
    for (u32 i = 0; i < osk_inv_player()->n; i++) {
        const OskMadeItem *m = osk_item_made(osk_inv_player()->s[i].form);
        if (osk_item_base(osk_inv_player()->s[i].form) == base && m && m->n) return info(osk_inv_player()->s[i].form).name;
    }
    return {};
}
static void table(int left, u32 button, u32 dagger, f32 *made, bool rename = false) {
    need(0x2E4FFu, 1), need(dagger, 1); // a grand soul gem, filled
    osk_ui_open_craft(0xBAD0D), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_CRAFT), "the enchanting table's menu opens");
    const auto choose = [](const char *what) { const bool on = ig_pick_all(what, 6); if (on) ig_press(OSK_BTN_CROSS, 10); return on; };
    OskItemInfo it{};
    osk_items_get(dagger, &it);
    IG_CHECK(choose(it.name), "\"%s\" is chosen (\"%s\")", it.name, ig_sel().c_str());
    IG_CHECK(choose("Fire Damage"), "Fire Damage is chosen (\"%s\")", ig_sel().c_str());
    ig_idle(20);
    for (int i = 0; i < left; i++) ig_press(OSK_BTN_LEFT, 4);
    ig_press(button, 15); // the slider is accepted, or left as it was
    IG_CHECK(osk_ui_screen() == OSK_UI_CRAFT, "the menu is still there");
    IG_CHECK(choose("Grand Soul Gem"), "a soul gem is chosen (\"%s\")", ig_sel().c_str());
    if (rename) { // the screen's keyboard, on its first key
        ig_press(OSK_BTN_TRIANGLE, 8);
        ig_press(OSK_BTN_CROSS, 8), ig_press(OSK_BTN_START, 8);
        IG_CHECK(osk_ui_screen() == OSK_UI_CRAFT, "named, and the table is still there");
    }
    ig_press(OSK_BTN_SQUARE, 8);
    if (osk_ui_box_active()) ig_box_answer(0);
    ig_idle(10);
    ig_menus_close();
    *made = fire_of(dagger);
}
static void enchanting() {
    seen();
    ig_console("player.setav enchanting 100");
    const u32 embers = 0x896AE; // Iron Dagger of Embers
    need(embers, 1);
    need(0x29B82, 1); // a staff's spell is no enchantment to learn
    osk_ui_open_craft(0xBAD0D), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_CRAFT), "the enchanting table's menu opens");
    IG_CHECK(ig_pick_all("Embers"), "the dagger of Embers is listed (\"%s\")", ig_sel().c_str());
    IG_CHECK(!ig_pick_all("Staff of"), "and the staff of Fireballs is not (\"%s\")", ig_sel().c_str());
    ig_pick_all("Embers");
    ig_press(OSK_BTN_CROSS, 8);
    ig_box_answer(0);
    ig_idle(10);
    ig_menus_close();
    IG_CHECK(have(embers) == 0, "it is taken apart");
    f32 most = 0.f, less = 0.f, left = 0.f;
    table(0, OSK_BTN_CROSS, 0x1397E, &most);
    table(5, OSK_BTN_CROSS, 0x13986, &less);
    table(5, OSK_BTN_CIRCLE, 0x1399E, &left);
    IG_CHECK(most > 10.f, "as strong as the player can (%.0f fire damage)", (double)most);
    IG_CHECK(std::fabs(less - (most - 5.f)) < 0.01f, "less with the slider five to the left (%.0f)", (double)less);
    IG_CHECK(std::fabs(left - most) < 0.01f, "CIRCLE leaves it as it was (%.0f)", (double)left);
    table(0, OSK_BTN_CROSS, 0x12EB7, &left, true);
    IG_CHECK(name_of(0x12EB7) == std::string(info(0x12EB7).name) + "1", "it has the name typed for it (\"%s\")", name_of(0x12EB7).c_str());
}

void ig_character(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_read_boxes(true);
    ig_idle(90);
    worth();
    enchanting();
    ig_shutdown();
}
