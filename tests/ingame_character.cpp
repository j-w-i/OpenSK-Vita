// Scenario 6: the player's perks, abilities, items' worth and crafting on the real records.
//   - an ability of a perk acts while its conditions hold: the ranks of Magic Resistance take each other's place
//   - a perk that goes away (Legendary, removeperk) acts no longer
//   - enchantments and potions on a skill raise it
//   - what an enchanted thing is worth; the slider of the enchanting table
#include "ingame_harness.h"

extern "C" {
#include "game/perk_engine.h"
#include "game/play_perks.h"
}

static f32 av(const char *name) {
    std::string said;
    float v = -9999.f;
    ig_console((std::string("player.getav ") + name).c_str(), &said);
    const size_t at = said.find(">>");
    if (at != std::string::npos) std::sscanf(said.c_str() + at + 2, "%f", &v);
    return v;
}
static bool near(f32 a, f32 b, f32 e = 0.02f) { return std::fabs(a - b) <= e; }
static void perk(u32 form, bool on) {
    char line[64];
    std::snprintf(line, sizeof line, "player.%s %08X", on ? "addperk" : "removeperk", (unsigned)form);
    IG_CHECK(ig_console(line), "%s", line);
    ig_idle(45); // conditions are looked at once a second
}
static s32 have(u32 f) { return osk_inv_count(osk_inv_player(), f); }
static void need(u32 f, s32 n) { if (have(f) < n) osk_inv_add(osk_inv_player(), f, n - have(f), 0); }

static void perks() {
    const f32 mr = av("MagicResist");
    IG_CHECK(mr > -9000.f, "getav knows MagicResist (%.1f)", (double)mr);
    const u32 rank[3] = {0x53128, 0x53129, 0x5312A};
    for (int i = 0; i < 3; i++) {
        perk(rank[i], true);
        IG_CHECK(near(av("MagicResist") - mr, 10.f * (f32)(i + 1)), "Magic Resistance rank %d: %.1f more (%d)", i + 1, (double)(av("MagicResist") - mr), 10 * (i + 1));
    }
    for (int i = 2; i >= 0; i--) perk(rank[i], false);
    IG_CHECK(near(av("MagicResist"), mr), "without the perks it is as before (%.1f, %.1f)", (double)av("MagicResist"), (double)mr);

    const f32 carry = osk_app_carry_max();
    IG_CHECK(near(carry, 300.f, 0.5f), "a new character carries 300 (%.1f)", (double)carry);
    perk(0x96590, true); // ExtraPockets
    IG_CHECK(near(osk_app_carry_max() - carry, 100.f), "Extra Pockets: %.1f more (100)", (double)(osk_app_carry_max() - carry));
    perk(0x96590, false);
    IG_CHECK(near(osk_app_carry_max(), carry), "gone with the perk (%.1f)", (double)osk_app_carry_max());

    // the potions' perks: each rank in place of the one before
    const OskPerkOwner *o = osk_app_player_perks();
    const f32 p0 = osk_pperk_alchemy_power(o, 15.f, 0x3EB15, 0);
    IG_CHECK(osk_perks_has(o, 0xCF788) && osk_perks_has(o, 0xA725C), "the player has PerkSkillBoosts and AlchemySkillBoosts from the start");
    perk(0xBE127, true);
    const f32 p1 = osk_pperk_alchemy_power(o, 15.f, 0x3EB15, 0);
    perk(0xC07CA, true);
    const f32 p2 = osk_pperk_alchemy_power(o, 15.f, 0x3EB15, 0);
    IG_CHECK(near(p1 / p0, 1.2f) && near(p2 / p0, 1.4f), "Alchemist: %.2f, %.2f (1.2, 1.4)", (double)(p1 / p0), (double)(p2 / p0));
    perk(0xC07CA, false), perk(0xBE127, false);
}

static void skills_by_things() {
    static const struct { u32 potion; const char *skill; } k[] = {{0x398F4, "HeavyArmor"}, {0x39D02, "Enchanting"}};
    for (const auto &p : k) {
        OskItemInfo it{};
        const f32 was = av(p.skill);
        need(p.potion, 1);
        osk_items_get(p.potion, &it);
        IG_CHECK(osk_inv_use(p.potion) == OSK_OK, "\"%s\" is drunk", it.name);
        ig_idle(20);
        IG_CHECK(it.effect_count && near(av(p.skill) - was, it.effects[0].magnitude), "%s is %.1f higher (%.1f)", p.skill, (double)(av(p.skill) - was), (double)it.effects[0].magnitude);
    }
}

static void worth() { // 0x475450: the plain thing, and what its enchantment costs (a weapon's charge too)
    const auto value = [](u32 f) { OskItemInfo it{}; osk_items_get(f, &it); return it.value; };
    const auto added = [](u32 f) { OskItemInfo it{}; osk_items_get(f, &it); return it.value - it.base_value; };
    IG_CHECK(value(0x1397E) == 10, "an iron dagger is worth 10 (%d)", (int)value(0x1397E));
    IG_CHECK(added(0xFCEFD) > 0 && added(0xFCF02) > added(0xFCEFD), "rings of health are worth more than plain ones (%d, %d gold)", (int)value(0xFCEFD), (int)value(0xFCF02));
}

static f32 fire_of(u32 base) { // the fire damage of the dagger the player made
    for (u32 i = 0; i < osk_inv_player()->n; i++) {
        const OskMadeItem *m = osk_item_made(osk_inv_player()->s[i].form);
        if (osk_item_base(osk_inv_player()->s[i].form) == base && m && m->n) return m->fx[0].magnitude;
    }
    return -1.f;
}
static void table(int left, u32 dagger, f32 *made) {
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
    ig_press(OSK_BTN_CROSS, 15); // the slider is accepted
    IG_CHECK(choose("Grand Soul Gem"), "a soul gem is chosen (\"%s\")", ig_sel().c_str());
    ig_press(OSK_BTN_SQUARE, 8);
    if (osk_ui_box_active()) ig_box_answer(0);
    ig_idle(10);
    ig_menus_close();
    *made = fire_of(dagger);
}
static void enchanting() {
    ig_console("player.setav enchanting 100");
    const u32 embers = 0x896AE; // Iron Dagger of Embers
    need(embers, 1);
    osk_ui_open_craft(0xBAD0D), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_CRAFT), "the enchanting table's menu opens");
    IG_CHECK(ig_pick_all("Embers"), "the dagger of Embers is listed (\"%s\")", ig_sel().c_str());
    ig_press(OSK_BTN_CROSS, 8);
    ig_box_answer(0);
    ig_idle(10);
    ig_menus_close();
    IG_CHECK(have(embers) == 0, "it is taken apart");
    f32 most = 0.f, less = 0.f;
    table(0, 0x1397E, &most);
    table(5, 0x13986, &less);
    IG_CHECK(most > 10.f, "as strong as the player can (%.0f fire damage)", (double)most);
    IG_CHECK(less > 0.f && less < most, "less with the slider to the left (%.0f)", (double)less);
}

void ig_character(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the engine starts"); return; }
    ig_read_boxes(true);
    ig_idle(90);
    perks();
    skills_by_things();
    worth();
    enchanting();
    ig_shutdown();
}
