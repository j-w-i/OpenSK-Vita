// Scenario 2: a day in Riverwood and what comes of it. People, the inn and the trader through their doors, talk, trade,
// the crafts, bed and waiting, sneaking, stealing, the guard and the jail, the console.
//   Sleeping Giant Inn 000133C6, Riverwood Trader 000133C9, Alvor's forge outside
#include "ingame_harness.h"
extern "C" {
#include "game/collision.h"
}
#include <algorithm>
#include <cmath>

static const u32 INN = 0x133C6, TRADER = 0x133C9, INN_DOOR = 0x13424, INN_EXIT = 0x13419, TRADER_DOOR = 0x1341F, TRADER_EXIT = 0x133E9;
static const u32 LUCAN = 0x13487, CAMILLA = 0x13488, ORGNAR = 0x13486;
static const u32 GOLD = 0xF, IRON = 0x5ACE4, STRIPS = 0x800E4, LEATHER = 0xDB5D2, DAGGER = 0x1397E; // (0xA: lockpick)
static const u32 SPEECH = 17; // actor value

static s32 have(u32 form) { return osk_inv_count(osk_inv_player(), form); }
struct Goods { u32 plain, stolen, fine; }; // pieces that are his, that are stolen, that are tempered to 1.3
static Goods goods(const OskInventory *inv) {
    Goods g{};
    for (u32 i = 0; inv && i < inv->n; i++) {
        OskItemExtra x;
        (inv->s[i].flags & OSK_INVF_STOLEN ? g.stolen : g.plain) += (u32)inv->s[i].count;
        g.fine += (osk_inv_stack_extra(&inv->s[i], &x) & OSK_XD_HEALTH) && x.health > 1.29f && x.health < 1.31f;
    }
    return g;
}
static void need(u32 form, s32 n) { if (have(form) < n) osk_inv_add(osk_inv_player(), form, n - have(form), 0); }

// nobody inside of anybody else
static void apart(const char *where, f32 least) {
    const std::vector<OskActorState> a = ig_actors();
    f32 closest = 1e9f;
    u32 p = 0, q = 0;
    int loaded = 0;
    for (size_t i = 0; i < a.size(); i++) {
        if (!a[i].loaded || a[i].dead) continue;
        loaded++;
        for (size_t k = i + 1; k < a.size(); k++) {
            if (!a[k].loaded || a[k].dead) continue;
            const f32 d = ig_dist({a[i].pos[0], a[i].pos[1], a[i].pos[2]}, {a[k].pos[0], a[k].pos[1], a[k].pos[2]});
            if (d < closest) closest = d, p = a[i].ref_id, q = a[k].ref_id;
        }
    }
    IG_CHECK(loaded >= 2 && closest > least, "%s: %d people, nobody stands in another (closest %.0f units: %08X %s, %08X %s)", where, loaded, (double)closest, p,
             osk_quest_ref_name(ig_qs(), p), q, osk_quest_ref_name(ig_qs(), q));
}

// nobody stands in the air: a floor within the width of his body, no more than a high step under him
static bool floor_near(const f32 *p, f32 below) {
    for (int k = 0; k < 9; k++) {
        const f32 o[3] = {p[0] + (k ? 18.f * std::cos(k * 0.785f) : 0.f), p[1] + (k ? 18.f * std::sin(k * 0.785f) : 0.f), p[2] + 40.f}, d[3] = {0.f, 0.f, -1.f};
        OskRayHit h;
        if (osk_collision_raycast(osk_app_collision(), o, d, 40.f + below, &h)) return true;
    }
    return false;
}
static void on_floors(const char *where, f32 round) {
    int people = 0, up = 0;
    u32 who = 0;
    for (const OskActorState &a : ig_actors()) {
        if (a.dead || a.rests || a.dragon || ig_dist(ig_player(), {a.pos[0], a.pos[1], a.pos[2]}) > round) continue;
        people++;
        if (!floor_near(a.pos, 48.f)) up++, who = a.ref_id;
    }
    IG_CHECK(people && !up, "%s: %d people, %d in the air (%08X %s)", where, people, up, who, osk_quest_ref_name(ig_qs(), who));
}
static bool through(u32 door, const char *name) { // the crosshair on it, CROSS, the loading state
    const bool on = ig_approach(door);
    IG_CHECK(on, "the crosshair offers %s %08X (\"%s\")", name, door, ig_prompt().c_str());
    const u32 done = ig_frame()->transitions_done;
    if (on) ig_press(OSK_BTN_CROSS, 0);
    const bool went = on && ig_until(120, [&] { return ig_frame()->transition != OSK_APP_TRANSITION_NONE || ig_frame()->transitions_done > done; }) && ig_settle(done);
    ig_idle(30);
    return went;
}
static f32 wet() {
    OskAudioReverb r{};
    osk_audio_get_reverb(&r);
    return r.wet;
}

static void street_and_doors() {
    ig_idle(240);
    IG_CHECK(ig_frame()->location_form == IG_TAMRIEL && !ig_frame()->interior, "Riverwood, outside");
    IG_CHECK(ig_actors().size() >= 5, "its people are up and about at noon (%zu)", ig_actors().size());
    apart("Riverwood street", 18.f);
    on_floors("Riverwood street", 3400.f);
    OskSoundscapeStats ss{};
    osk_soundscape_get_stats(&ss);
    IG_CHECK(ss.enabled && ss.region_count > 0, "the region's sounds play (%u regions, %u beds, music %s)", (unsigned)ss.region_count, (unsigned)ss.beds_active, ss.music_type ? ss.music_type : "");
    const f32 out = wet();

    if (through(INN_DOOR, "the inn's door")) {
        IG_CHECK(ig_frame()->interior && ig_frame()->location_form == INN, "in the Sleeping Giant Inn (%08X)", (unsigned)ig_frame()->location_form);
        IG_CHECK(ig_dist(ig_player(), {-255.8f, -422.5f, 0.f}) < 260.f, "the player stands at its door (%.0f %.0f %.0f)", (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
        ig_idle(150);
        osk_soundscape_get_stats(&ss);
        IG_CHECK(wet() > out + 0.02f, "a room's echo inside: wet %.2f, outside %.2f (fade %.2f)", (double)wet(), (double)out, (double)ss.reverb_fade);
        IG_CHECK(ss.region_count == 0, "the region's sounds are gone inside (%u)", (unsigned)ss.region_count);
        apart("the inn", 18.f);
    }
}
static void back_out(u32 exit, IgV3 at, const char *name) {
    if (!through(exit, name)) { IG_CHECK(false, "%s leads out", name); return; }
    IG_CHECK(!ig_frame()->interior && ig_frame()->location_form == IG_TAMRIEL, "outside again");
    IG_CHECK(ig_dist(ig_player(), at) < 400.f, "in front of the door one came in by (%.0f units off)", (double)ig_dist(ig_player(), at));
    ig_idle(300);
    IG_CHECK(wet() < 0.02f, "no echo outside (wet %.2f)", (double)wet());
}

// ---------------------------------------------------------------- talk
static void rows_fit(const char *when) { // the rows on the screen: none cut off, none over another (menus_test.cpp has the panel's place)
    struct Box { double y0, y1; };
    std::vector<Box> box;
    bool in = true;
    for (int i = 0; i < 8; i++) {
        const std::string e = "DialogueMenu_mc.TopicListHolder.List_mc.Entry" + std::to_string(i), t = e + ".textField.";
        if (!(ig_movie(e + "._visible") > 0.) || !(ig_movie(t + "text.length") > 1.)) continue;
        const double top = (309.7 - 220 + .8 * (270 + ig_movie(e + "._y") + ig_movie(t + "_y"))) * .75;
        const double left = (599.5 + 148.1 + .8 * (50 + ig_movie(t + "_x"))) * .75;
        box.push_back({top, top + ig_movie(t + "textHeight") * .6});
        in = in && top >= 0 && box.back().y1 <= 500 && left >= 0 && left + ig_movie(t + "_width") * .6 <= 960;
    }
    bool over = false;
    for (size_t i = 0; i < box.size(); i++)
        for (size_t k = i + 1; k < box.size(); k++) over = over || (box[i].y0 < box[k].y1 - .5 && box[k].y0 < box[i].y1 - .5);
    IG_CHECK(box.size() >= 1 && in && !over, "%s: %zu rows, all on the screen, none over another", when, box.size());
}
static void talk() {
    const bool on = ig_talk_to(ORGNAR);
    IG_CHECK(on, "talking to Orgnar %08X (\"%s\")", ORGNAR, ig_prompt().c_str());
    if (!on) return;
    OskDialogueView v = *osk_dialogue_view();
    IG_CHECK(v.speaker_name && std::strstr(v.speaker_name, "Orgnar"), "the speaker's name is up (%s)", v.speaker_name ? v.speaker_name : "");
    IG_CHECK(v.line && v.line[0], "he greets: \"%s\" (%.1f s, %s)", v.line ? v.line : "", (double)v.line_seconds, v.line_timed_by_clip ? "as long as his voice" : "by the text's length");
    IG_CHECK(v.voice_key != 0, "there is a voice file for it");
    const bool choices = ig_talk_choices();
    v = *osk_dialogue_view();
    IG_CHECK(choices && v.nchoices >= 2, "there is something to ask (%u)", (unsigned)v.nchoices);
    for (u32 i = 0; i < v.nchoices; i++) ig_note("choice %u: %s", (unsigned)i, v.choices[i]);
    rows_fit("the choices at the usual size");
    const std::string first = v.nchoices ? v.choices[0] : "";
    const u32 turn = v.turn;
    bool said = false;
    for (int k = 0; k < 3 && !said; k++) { // (a movie still coming from the card does not hear it)
        ig_press(OSK_BTN_CROSS, 4);
        said = ig_until(60, [&] { return osk_dialogue_view()->turn != turn; });
    }
    IG_CHECK(said, "CROSS takes the choice \"%s\": \"%s\"", first.c_str(), osk_dialogue_view()->line ? osk_dialogue_view()->line : "");
    const double name = ig_movie("DialogueMenu_mc.SpeakerName.textHeight");
    ig_press(OSK_BTN_CIRCLE, 5);
    const bool over = ig_until(600, [] { return !osk_dialogue_active(); });
    IG_CHECK(over, "CIRCLE ends the talk");
    ig_menus_close();

    const f32 was = osk_ui_dialogue_font_scale(); // and once more in larger letters
    osk_ui_set_dialogue_font_scale(1.3f);
    if (ig_talk_to(ORGNAR) && ig_talk_choices()) {
        const double big = ig_movie("DialogueMenu_mc.SpeakerName.textHeight");
        IG_CHECK(name > 0 && std::fabs(big / name - 1.3 / (double)was) < 0.06, "at 1.3 the letters are %.2f times as large (%.2f before)", big / name, (double)was);
        rows_fit("the choices at 1.3");
        ig_press(OSK_BTN_DOWN, 10);
        rows_fit("the next one");
        ig_press(OSK_BTN_CROSS, 10);
        if (osk_dialogue_active() && osk_dialogue_view()->speaking) {
            const double top = (309.7 + ig_movie("DialogueMenu_mc.SubtitleText._y")) * .75, bottom = top + ig_movie("DialogueMenu_mc.SubtitleText.textHeight") * .75;
            IG_CHECK(top > 0 && bottom <= 544, "the line said fits (%.0f..%.0f): \"%s\"", top, bottom, osk_dialogue_view()->line);
        }
    } else IG_CHECK(false, "talking to Orgnar once more");
    osk_ui_set_dialogue_font_scale(was);
    ig_menus_close();
}

// ---------------------------------------------------------------- trade
static void trade() {
    osk_inv_add(osk_inv_player(), GOLD, 1000, 0);
    need(DAGGER, 1);
    // Lucan and his sister are quarrelling as one comes in (FreeformRiverwood01's scene): he talks when it is over
    ig_idle(300);
    bool on = false;
    for (int k = 0; k < 6 && !on; k++) {
        on = ig_talk_to(LUCAN);
        if (!on) ig_idle(300);
    }
    IG_CHECK(on, "talking to Lucan Valerius %08X", LUCAN);
    if (!on) return;
    ig_talk_choices();
    const OskDialogueView v = *osk_dialogue_view();
    for (u32 i = 0; i < v.nchoices; i++) ig_note("choice %u: %s", (unsigned)i, v.choices[i]);
    const bool asked = ig_talk_pick("for sale");
    IG_CHECK(asked, "he can be asked what he has for sale");
    if (!asked) { ig_menus_close(); return; }
    for (int i = 0; i < 40 && osk_ui_screen() != OSK_UI_BARTER; i++) ig_idle(10); // "Take a look." first
    const bool up = ig_menu_up(OSK_UI_BARTER);
    IG_CHECK(up, "the barter menu opens");
    if (!up) { ig_menus_close(); return; }
    OskMerchantInfo mi{};
    u32 chest = 0;
    const OskRecLookup *t = ui_tab("VEND");
    for (u32 i = 0; t && i < t->hdr.count; i++)
        if (osk_quest_in_faction(ig_qs(), LUCAN, t->keys[i]) && osk_merchant_info(t->keys[i], &mi)) { chest = mi.chest; break; }
    OskInventory *shop = osk_loot_open(chest, mi.base, OSK_CONT_KIND_CONTAINER);
    IG_CHECK(shop && shop->n > 5, "he has things to sell (%u kinds, %d gold)", shop ? (unsigned)shop->n : 0u, (int)osk_merchant_gold(chest));
    f32 buy = 0.f, sell = 0.f;
    osk_merchant_prices(osk_app_player_get_av((int)SPEECH), osk_app_player_perks(), LUCAN, &buy, &sell);
    IG_CHECK(buy > 1.f && sell < 1.f, "prices: x%.2f to buy, x%.2f to sell", (double)buy, (double)sell);
    if (ig_sel().empty()) ig_press(OSK_BTN_RIGHT, 15);
    // what he has one of, no book or spell: CROSS on the highlighted line
    auto priced = [&](const char *verb, OskInventory *from, bool buying) {
        for (int k = 0; k < 40; k++) {
            const std::string name = ig_sel();
            OskItemInfo it{};
            s32 n = 0;
            for (u32 i = 0; i < from->n; i++) {
                OskItemInfo x;
                osk_items_get(from->s[i].form, &x);
                if (name == x.name) it = x, n = from->s[i].count;
            }
            if (it.form && it.value > 1 && it.kind != OSK_ITEM_GOLD && n < osk_ui_quantity_threshold()) {
                const s32 g = have(GOLD), had = have(it.form), his = osk_merchant_gold(chest);
                ig_press(OSK_BTN_CROSS, 12);
                for (int b = 0; b < 2 && osk_ui_box_active(); b++) ig_box_answer(0);
                const s32 want = (s32)std::lround((double)it.value * (double)(buying ? buy : sell)), paid = buying ? g - have(GOLD) : have(GOLD) - g;
                IG_CHECK(have(it.form) == had + (buying ? 1 : -1), "%s \"%s\" (%u of %d)", verb, name.c_str(), 1u, (int)n);
                IG_CHECK(std::abs(paid - want) <= 1, "its price is osk_merchant_prices' (value %d, x%.2f: %d, paid %d)", (int)it.value, (double)(buying ? buy : sell), (int)want, (int)paid);
                IG_CHECK((buying ? osk_merchant_gold(chest) - his : his - osk_merchant_gold(chest)) == paid, "the gold changes hands (%d -> %d)", (int)his, (int)osk_merchant_gold(chest));
                return true;
            }
            ig_press(OSK_BTN_DOWN, 5);
        }
        IG_CHECK(false, "%s: something in the list (\"%s\")", verb, ig_sel().c_str());
        return false;
    };
    priced("buying", shop, true);
    // his things, a divider, the player's: to the categories with LEFT and on down
    const bool mine = ig_pick_all("Iron Dagger", 24, [] { return ig_movie("Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.selectedEntry.filterFlag") >= 1024.; });
    IG_CHECK(mine, "LEFT, DOWN and RIGHT lead to what the player can sell (\"%s\")", ig_sel().c_str());
    if (mine) priced("selling", osk_inv_player(), false);
    ig_press(OSK_BTN_CIRCLE, 20);
    if (osk_ui_active()) ig_press(OSK_BTN_CIRCLE, 20);
    IG_CHECK(!osk_ui_active(), "CIRCLE closes it");
    ig_menus_close();
}

// ---------------------------------------------------------------- the crafts
// a thing to work at that belongs to somebody is for everybody; beds are not
static bool bench(u32 ref, u32 base, const char *name, bool owned = false) {
    const bool on = ig_approach(ref);
    IG_CHECK(on, "the crosshair offers the %s %08X (\"%s\")", name, ref, ig_prompt().c_str());
    if (!on) return false;
    ig_press(OSK_BTN_CROSS, 2);
    bool up = ig_until(60, [] { return osk_ui_screen() == OSK_UI_CRAFT; });
    if (owned) {
        IG_GAP("owned-workbench", up, "the %s %08X, which belongs to somebody, can be used all the same. Seen: CROSS does nothing but say \"You cannot sleep in an owned bed.\": app.c items_activate asks t->owned of every OSK_WTARGET_USE, not of beds alone: Alvor's forge, Farengar's enchanting table, every bench in a house that is owned", name, ref);
        if (!up) osk_ui_open_craft(base), osk_app_pause(1); // go on with what the menu does
    } else IG_CHECK(up, "the %s's menu opens", name);
    up = ig_menu_up(OSK_UI_CRAFT);
    return up;
}
static f32 skill(int av) { return osk_skills_progress(osk_app_player_skills(), av - OSK_AV_FIRST_SKILL) + osk_skills_base(osk_app_player_skills(), av - OSK_AV_FIRST_SKILL); }

static void smith() {
    need(IRON, 5), need(STRIPS, 5), need(LEATHER, 5);
    if (bench(0xD6987, 0xCAE0B, "forge", true)) {
        const s32 iron = have(IRON), strips = have(STRIPS), d = have(DAGGER);
        const f32 sk = skill(OSK_AV_SMITHING);
        IG_CHECK(ig_pick_all("Iron Dagger"), "an iron dagger can be made (\"%s\")", ig_sel().c_str());
        ig_press(OSK_BTN_CROSS, 6);
        IG_CHECK(ig_box_answer(0) == 1, "it asks before it makes it");
        ig_idle(10);
        IG_CHECK(have(DAGGER) == d + 1 && have(IRON) == iron - 1 && have(STRIPS) == strips - 1, "a dagger for an ingot and a leather strip (daggers %d -> %d, ingots %d -> %d, strips %d -> %d)", (int)d,
                 (int)have(DAGGER), (int)iron, (int)have(IRON), (int)strips, (int)have(STRIPS));
        IG_CHECK(skill(OSK_AV_SMITHING) > sk, "Smithing grows (%.2f -> %.2f)", (double)sk, (double)skill(OSK_AV_SMITHING));
    }
    ig_menus_close();
    need(IRON, 2), need(DAGGER, 1);
    if (bench(0x1C785, 0, "grindstone")) {
        const s32 iron = have(IRON), plain = have(DAGGER);
        OskItemInfo was;
        osk_items_get(DAGGER, &was);
        IG_CHECK(ig_pick_all("Iron Dagger"), "the dagger can be improved (\"%s\")", ig_sel().c_str());
        ig_press(OSK_BTN_CROSS, 8);
        ig_press(OSK_BTN_SQUARE, 8);
        IG_CHECK(ig_box_answer(0) == 1, "it asks before it improves it");
        ig_idle(10);
        OskItemInfo now{};
        for (u32 i = 0; i < osk_inv_player()->n; i++)
            if (osk_item_base(osk_inv_player()->s[i].form) == DAGGER && osk_inv_player()->s[i].form != DAGGER) osk_items_get(osk_inv_player()->s[i].form, &now);
        IG_CHECK(have(DAGGER) == plain && now.form && have(IRON) == iron - 1, "\"%s\" for an ingot (daggers %d -> %d, ingots %d -> %d)", now.form ? now.name : "nothing", (int)plain, (int)have(DAGGER), (int)iron, (int)have(IRON));
        IG_CHECK(now.damage > was.damage, "it is sharper (%.1f -> %.1f)", (double)was.damage, (double)now.damage);
    }
    ig_menus_close();
}
static void alchemy() {
    need(0x4B0BA, 2);             // Wheat and
    need(0x77E1C, 2);             // Blue Mountain Flower: restore health
    if (!bench(0x26D7B, 0, "alchemy lab")) { ig_menus_close(); return; }
    const f32 sk = skill(OSK_AV_ALCHEMY);
    IG_CHECK(ig_pick("Wheat"), "Wheat is listed (\"%s\")", ig_sel().c_str());
    ig_press(OSK_BTN_CROSS, 10);
    IG_CHECK(ig_pick("Blue Mountain Flower"), "Blue Mountain Flower is listed (\"%s\")", ig_sel().c_str());
    ig_press(OSK_BTN_CROSS, 10);
    ig_press(OSK_BTN_SQUARE, 10);
    IG_CHECK(have(0x4B0BA) == 1 && have(0x77E1C) == 1, "one of each is used (%d, %d left)", (int)have(0x4B0BA), (int)have(0x77E1C));
    std::string made;
    for (u32 i = 0; i < osk_inv_player()->n; i++) {
        OskItemInfo it;
        osk_items_get(osk_inv_player()->s[i].form, &it);
        if (it.kind == OSK_ITEM_POTION && osk_item_base(it.form) != it.form) made = it.name;
    }
    IG_CHECK(!made.empty(), "a potion: \"%s\"", made.c_str());
    IG_CHECK(skill(OSK_AV_ALCHEMY) > sk, "Alchemy grows (%.2f -> %.2f)", (double)sk, (double)skill(OSK_AV_ALCHEMY));
    if (osk_ui_box_active()) ig_box_answer(0);
    ig_menus_close();
}
static void enchant() { // Farengar's table in Dragonsreach; an iron dagger of embers is taken apart for its enchantment
    IG_CHECK(ig_travel(0, 0x165A3, {1230.f, 1750.f, -70.f}, 1.5f), "Dragonsreach (000165A3) loads");
    const u32 EMBERS = 0x896AE, GEM = 0x2E4F3; // Iron Dagger of Embers, a common soul gem
    u32 magic = 0;
    OskItemInfo it{};
    for (u32 f : {EMBERS, 0x49BB8u, 0x896BDu}) {
        osk_items_get(f, &it);
        if (it.kind == OSK_ITEM_WEAPON && it.enchantment) { magic = f; break; }
    }
    need(GEM, 1), need(DAGGER, 1);
    if (magic) osk_inv_add(osk_inv_player(), magic, 1, 0);
    IG_CHECK(magic, "an enchanted weapon to learn from (\"%s\")", it.name);
    if (!magic || !bench(0xC6E44, 0xBAD0D, "enchanting table", true)) { ig_menus_close(); return; }
    const std::string magic_name = it.name;
    IG_CHECK(ig_pick_all(magic_name.c_str()), "\"%s\" is listed (\"%s\")", magic_name.c_str(), ig_sel().c_str());
    ig_press(OSK_BTN_CROSS, 8);
    IG_CHECK(ig_box_answer(0) == 1, "it asks before it destroys it");
    ig_idle(10);
    IG_CHECK(have(magic) == 0, "it is gone; \"%s\"", ig_notices().c_str());
    ig_menus_close();
    if (!bench(0xC6E44, 0xBAD0D, "enchanting table", true)) { ig_menus_close(); return; }
    // categories: disenchant | item, enchantment, soul gem
    const f32 sk = skill(OSK_AV_ENCHANTING);
    auto choose = [](const char *what) { const bool on = ig_pick_all(what, 5); if (on) ig_press(OSK_BTN_CROSS, 10); return on; };
    const bool item = choose("Iron Dagger"), ench = choose("Fire Damage");
    if (item && ench) ig_press(OSK_BTN_CROSS, 10); // (how strong: the slider, taken as it comes up)
    const bool gem = choose("Common Soul Gem");
    IG_CHECK(item && ench && gem, "item, enchantment and soul gem can be chosen (%d %d %d, \"%s\")", item, ench, gem, ig_sel().c_str());
    ig_press(OSK_BTN_SQUARE, 8);
    IG_CHECK(ig_box_answer(0) == 1, "it asks before it enchants");
    ig_idle(10);
    OskItemInfo now{};
    for (u32 i = 0; i < osk_inv_player()->n; i++)
        if (osk_item_base(osk_inv_player()->s[i].form) == DAGGER) {
            const OskMadeItem *m = osk_item_made(osk_inv_player()->s[i].form);
            if (m && m->ench) osk_items_get(osk_inv_player()->s[i].form, &now);
        }
    IG_CHECK(now.form && have(GEM) == 0, "\"%s\", and the soul gem is used up", now.form ? now.name : "nothing");
    IG_CHECK(skill(OSK_AV_ENCHANTING) > sk, "Enchanting grows (%.2f -> %.2f)", (double)sk, (double)skill(OSK_AV_ENCHANTING));
    ig_menus_close();
}

// ---------------------------------------------------------------- time
static f32 ig_fall(f32 up) { // dropped from that high; what it cost
    const IgV3 p = ig_player();
    const f32 at[3] = {p.x, p.y, p.z + up};
    ig_console("tcl");
    osk_app_teleport(at, 0.f);
    ig_idle(4);
    ig_console("tcl");
    const f32 hp = osk_app_combat_info()->av[0];
    ig_idle(150);
    return hp - osk_app_combat_info()->av[0];
}
static f32 hours() { return osk_app_game_days() * 24.f; }
static void wait_and_sleep() {
    f32 was = hours();
    OskInput in{};
    in.buttons = OSK_BTN_SELECT, in.pressed = OSK_BTN_SELECT;
    ig_step(in);
    in.buttons = OSK_BTN_SELECT | OSK_BTN_TRIANGLE, in.pressed = OSK_BTN_TRIANGLE;
    ig_step(in);
    const bool up = ig_menu_up(OSK_UI_WAIT);
    IG_CHECK(up, "SELECT + TRIANGLE: the wait menu");
    if (up) {
        ig_press(OSK_BTN_RIGHT, 6), ig_press(OSK_BTN_RIGHT, 6); // 3 hours
        ig_press(OSK_BTN_CROSS, 2);
        const bool done = ig_until(900, [] { return !osk_ui_active(); });
        IG_CHECK(done && std::fabs(hours() - was - 3.f) < 0.3f, "three hours are waited (%.2f)", (double)(hours() - was));
    }
    ig_menus_close();
    // a bed of the inn is let: without a room it is refused; the player rents none here, so a bed nobody owns: the camp's
    const OskAppCombatInfo *ci = osk_app_combat_info();
    const bool on = ig_approach(0x539DB);
    IG_CHECK(on, "the crosshair offers the inn's bed (\"%s\")", ig_prompt().c_str());
    ig_notices_clear();
    ig_press(OSK_BTN_CROSS, 30);
    IG_CHECK(osk_ui_screen() != OSK_UI_WAIT, "the inn's bed is not the player's to sleep in (%s)", ig_notices().c_str());
    ig_menus_close();
    IG_CHECK(ig_travel(0, 0x371DE, {-3624.f, 1000.f, 590.f}, 0.f), "the bandits' bedrolls in Bleak Falls Temple");
    for (const OskActorState &s : ig_actors()) // (the bandits about: with their blows the fall killed the player, and the dead sleep nowhere and are not arrested)
        if (s.loaded && !s.dead) {
            char line[40];
            std::snprintf(line, sizeof line, "prid %08x", (unsigned)s.ref_id);
            ig_console(line), ig_console("kill");
        }
    ig_console("prid");
    ig_idle(60);
    ig_console("player.restoreav health 99999");
    if (ig_approach(0x3759C) || ig_approach(0x3759D)) {
        ig_fall(800.f);
        IG_CHECK(!osk_app_player_dead() && ci->av[0] < ci->av_max[0], "a fall of 800 units hurts and does not kill (health %.0f of %.0f)", (double)ci->av[0], (double)ci->av_max[0]);
        ig_approach(0x3759C) || ig_approach(0x3759D);
        was = hours();
        const f32 hp = ci->av[0];
        ig_press(OSK_BTN_CROSS, 2);
        if (ig_menu_up(OSK_UI_WAIT)) {
            ig_press(OSK_BTN_R, 6); // 5 hours
            ig_press(OSK_BTN_CROSS, 2);
            const bool done = ig_until(1200, [] { return !osk_ui_active(); });
            IG_CHECK(done && std::fabs(hours() - was - 5.f) < 0.3f, "five hours are slept (%.2f)", (double)(hours() - was));
            IG_CHECK(ci->av[0] >= hp && ci->av[0] >= ci->av_max[0] - 0.5f, "rested: health %.0f -> %.0f of %.0f", (double)hp, (double)ci->av[0], (double)ci->av_max[0]);
            ig_idle(60);
        } else IG_CHECK(false, "the sleep menu opens at the bedroll (%s)", ig_notices().c_str());
    } else IG_CHECK(false, "the crosshair offers a bedroll (\"%s\")", ig_prompt().c_str());
    ig_menus_close();
}

// ---------------------------------------------------------------- sneaking, stealing, the law
static u32 bounty() { return ig_crime().holds[OSK_HOLD_WHITERUN].bounty; }
static bool detected(u32 by) { // GetDetected(player), as the game's conditions ask it
    OskRecCond c{};
    c.op = OSK_COND_EQ, c.func = OSK_CF_GET_DETECTED, c.param1 = IG_PLAYER, c.value.f = 1.f, c.param3 = -1;
    OskCondCtx x{};
    x.subject = by;
    return osk_quest_cond_eval_list(ig_qs(), &c, 1, &x) != 0;
}
static bool steal(u32 ref, u32 *form) { // the thing itself, with the crosshair
    if (!ig_approach(ref)) { ig_note("cannot take %08X (\"%s\")", ref, ig_prompt().c_str()); return false; }
    if (form) *form = osk_app_item_info()->target_base;
    if (ig_prompt().find("Steal") == std::string::npos) ig_note("the prompt is \"%s\"", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 20);
    return true;
}
static void sneak_and_steal() {
    IG_CHECK(ig_frame()->location_form == TRADER, "still at the trader's");
    ig_approach_actor(CAMILLA); // right before her eyes, nothing between
    IG_CHECK(detected(CAMILLA), "Camilla sees the player standing before her");
    ig_press(OSK_BTN_DOWN, 120);
    OskActorState c{};
    osk_actors_get_loaded(CAMILLA, &c);
    const IgV3 me = ig_player();
    const bool clear = ig_ray_clear({c.pos[0], c.pos[1], c.pos[2] + 110.f}, {me.x, me.y, me.z + 80.f});
    const f32 off = std::atan2(me.x - c.pos[0], me.y - c.pos[1]) - c.heading;
    if (clear && std::cos(off) > 0.5f)
        IG_GAP("sneak-in-plain-sight", detected(CAMILLA), "crouching %.0f units before somebody's eyes indoors, with Sneak 15, one is seen at once. Seen: never, however long one sits there: stealth.c score_observer_gmst multiplies by the light (0.15 in a room without one of the 4 nearest lights) and by the stillness; the score stays under the 50 that count as detected, so crouching still makes thefts and sneak attacks free", (double)ig_dist(me, {c.pos[0], c.pos[1], c.pos[2]}));
    else ig_note("(something is between, or she looks away: %d %.2f)", clear, (double)std::cos(off));
    ig_stand({80.f, -200.f, 248.f}, 0.f); // upstairs
    const f32 sk = skill(OSK_AV_SNEAK);
    ig_idle(240);
    IG_CHECK(!detected(LUCAN), "upstairs, crouched, Lucan does not");
    IG_CHECK(skill(OSK_AV_SNEAK) > sk, "Sneak grows unseen (%.3f -> %.3f)", (double)sk, (double)skill(OSK_AV_SNEAK));
    ig_press(OSK_BTN_DOWN, 20); // up again
    IG_CHECK(bounty() == 0, "no bounty so far (%u)", (unsigned)bounty());
    u32 form = 0;
    const u32 thing = 0x38BD7; // a wheel of cheese on the shelf beside the counter
    const bool took = steal(thing, &form);
    IG_CHECK(took && have(form ? form : 0x64B33) >= 1, "the cheese %08X is taken before his eyes", thing);
    bool marked = false;
    for (u32 i = 0; i < osk_inv_player()->n; i++) marked = marked || (osk_inv_player()->s[i].form == 0x64B33 && (osk_inv_player()->s[i].flags & OSK_INVF_STOLEN));
    IG_CHECK(marked, "it is marked stolen");
    ig_idle(60);
    IG_GAP("loose-theft", bounty() > 0, "a loose thing with an owner taken before witnesses is theft: half its value as a bounty (fCrimeGoldSteal..), people say so. Seen: \"Steal\" on the crosshair and the item marked stolen, but no crime: app.c take_item tells the quests only; osk_app_item_acquired with the report is called for containers and plants alone");
    const u32 b0 = bounty();
    int took_n = 0;
    for (u32 box : {0x38BEBu, 0x38BCBu, 0x38BCCu, 0x38BD3u, 0x38BD1u}) { // dresser, cupboard, chest, barrels: what of it has something in it
        if (took_n || !ig_approach(box)) continue;
        IG_CHECK(osk_app_item_info()->target_type == OSK_WTARGET_CONTAINER, "the crosshair offers %08X (\"%s\")", box, ig_prompt().c_str());
        ig_press(OSK_BTN_CROSS, 2);
        if (!ig_menu_up(OSK_UI_CONTAINER)) { ig_menus_close(); continue; }
        for (int k = 0; k < 3 && osk_ui_screen() == OSK_UI_CONTAINER && !ig_sel().empty(); k++) {
            const u32 rev = osk_inv_player()->revision;
            ig_press(OSK_BTN_CROSS, 12);
            if (osk_ui_box_active()) ig_box_answer(0);
            took_n += osk_inv_player()->revision != rev;
        }
        ig_menus_close();
        ig_idle(30);
        if (took_n) IG_CHECK(bounty() > b0, "taking out of %08X before them is a crime: bounty %u -> %u", box, (unsigned)b0, (unsigned)bounty());
    }
    IG_CHECK(took_n, "something to take out of one of their cupboards");

    // a pocket: crouched, CROSS at somebody
    ig_press(OSK_BTN_DOWN, 20);
    const bool near = ig_approach_actor(CAMILLA);
    IG_CHECK(near, "crouched, the crosshair is on Camilla %08X", CAMILLA);
    ig_press(OSK_BTN_CROSS, 2);
    const bool up = ig_menu_up(OSK_UI_CONTAINER);
    IG_CHECK(up && osk_ui_is_pickpocket(), "her pockets open");
    if (up) {
        const std::string what = ig_sel();
        ig_note("first in it: \"%s\", chance %.0f%%", what.c_str(), ig_movie("Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.selectedEntry.pickpocketChance"));
        const u32 before = bounty();
        bool caught = false;
        int got = 0;
        for (int k = 0; k < 8 && osk_ui_screen() == OSK_UI_CONTAINER && !caught; k++) {
            ig_notices_clear();
            const u32 rev = osk_inv_player()->revision;
            ig_press(OSK_BTN_CROSS, 12);
            if (osk_ui_box_active()) ig_box_answer(0);
            caught = ig_notice("caught");
            got += osk_inv_player()->revision != rev;
        }
        ig_idle(40);
        IG_CHECK(got > 0 || caught, "CROSS picks it: %d taken, %s", got, caught ? "then caught" : "never caught");
        if (caught) IG_CHECK(bounty() > before, "caught: %u bounty more", (unsigned)(bounty() - before));
    }
    ig_menus_close();
    if (bounty() && osk_ui_box_active()) ig_box_answer(0);
    // up again
    ig_press(OSK_BTN_DOWN, 20);
}

static bool is_playable(u32 npc) {
    OskRecNpc n;
    OskCgRaceStats rs;
    return ui_row("NPC_", npc, &n, sizeof n) && osk_chargen_race_stats(n.race, &rs);
}
static u32 guard_near() { // a living guard of the town
    for (const OskActorState &a : ig_actors()) {
        const char *n = osk_quest_ref_name(ig_qs(), a.ref_id);
        if (a.loaded && !a.dead && n && std::strstr(n, "Guard")) return a.ref_id;
    }
    return 0;
}
static bool arrested(u32 guard) { // goes to him and waits for what he says
    OskActorState s;
    for (int k = 0; k < 6 && !osk_ui_box_active() && !osk_dialogue_active(); k++) {
        if (!osk_actors_get_loaded(guard, &s)) return false;
        ig_stand({s.pos[0] + 150.f * std::sin(s.heading), s.pos[1] + 150.f * std::cos(s.heading), s.pos[2] + 8.f}, s.heading + (f32)M_PI);
        ig_until(120, [] { return osk_ui_box_active() || osk_dialogue_active(); });
    }
    return osk_ui_box_active() || osk_dialogue_active();
}
// What the player tells the arresting guard: the line of DialogueCrimeGuards' conversation (DGCrimePayFine "You caught me.
// I'll pay off my bounty. (<CrimeGold> gold)", DGCrimeGoToJail "I submit. Take me to jail.", DGCrimeResistArrest), seen
// in the list as the player sees it; the bounty in the pay line is the real one.
enum Answer { PAY, JAIL, RESIST };
static bool arrest_talk() { // a guard's arrest is what is being said (its choices: pay, jail, resist)
    if (!osk_dialogue_active() || !ig_talk_choices()) return false;
    const OskDialogueView *v = osk_dialogue_view();
    for (u32 i = 0; i < v->nchoices; i++)
        if (v->choices[i] && std::strstr(v->choices[i], "pay off my bounty")) return true;
    return false;
}
static bool answer(u32 guard, Answer a) {
    static const char *const part[3] = {"pay off my bounty", "jail", "rather die"};
    if (!osk_dialogue_active() || osk_dialogue_view()->speaker != guard || !ig_talk_choices()) return false;
    const OskDialogueView *v = osk_dialogue_view();
    std::string all;
    for (u32 i = 0; i < v->nchoices; i++) all += std::string(i ? " / " : "") + v->choices[i];
    ig_note("the guard %08X: \"%s\"; the player may say: %s", guard, v->line ? v->line : "", all.c_str());
    if (a == PAY) {
        char owed[48];
        std::snprintf(owed, sizeof owed, "(%u gold)", (unsigned)bounty());
        IG_CHECK(all.find(owed) != std::string::npos, "the line to pay names the bounty %s", owed);
    }
    const bool said = ig_talk_pick(part[a]);
    IG_CHECK(said, "the player says the line with \"%s\" in it", part[a]);
    return said;
}
static void law() {
    IG_CHECK(ig_travel(0x1A26F, 0, {20800.f, -8064.f, -3560.f}, 0.f), "Whiterun (0001A26F) loads");
    ig_idle(120);
    const u32 g = guard_near();
    IG_CHECK(g, "a guard is about (%08X %s)", g, g ? osk_quest_ref_name(ig_qs(), g) : "");
    if (!g) return;
    need(GOLD, 2000);
    if (!bounty()) osk_app_item_acquired(DAGGER, 40, 0, 1), ig_idle(10);
    u32 owed = bounty();
    if (owed && owed < 40) {
        IG_GAP("small-bounty", arrested(g), "a guard stops whoever owes anything (DialogueCrimeGuards, topic 000267DE, asks GetCrimeGold > 0). Seen: with a bounty of %u, under the 40 of an assault, guards do nothing: osk_crime_guard_check says OSK_GUARD_WARN and app.c acts on ARREST and ATTACK only", (unsigned)owed);
        if (!osk_ui_box_active() && !osk_dialogue_active()) osk_app_item_acquired(DAGGER, 12, 0, 1), ig_idle(10), owed = bounty(); // some more taken from a chest in the street
    }
    if (arrested(g)) {
        IG_CHECK(true, "the guard stops the player (bounty %u)", (unsigned)owed);
        IG_GAP("guard-arrest-talk", osk_dialogue_active() && !osk_ui_box_active(), "a guard walks up and talks (DGCrimeGuards' force greet: \"Wait... I know you.\") with lines to pay, go to jail, resist, persuade / bribe / name the Thieves Guild or the thane. Seen: a message box with Pay fine / Go to jail / Resist arrest (app.c app_crime_show_arrest); bribing, persuading and the thane's way out are missing, and any name with \"Guard\" or \"Soldier\" in it will do for a guard");
        const s32 gold = have(GOLD);
        if (osk_ui_box_active()) ig_box_answer(0);
        else answer(g, PAY);
        ig_until(600, [] { return bounty() == 0; }); // (the line's fragment pays as the guard has said it)
        ig_menus_close();
        ig_idle(30);
        IG_CHECK(bounty() == 0 && gold - have(GOLD) == (s32)owed, "\"Pay fine\": %d gold, bounty %u", (int)(gold - have(GOLD)), (unsigned)bounty());
        bool stolen = false;
        for (u32 i = 0; i < osk_inv_player()->n; i++) stolen = stolen || (osk_inv_player()->s[i].flags & OSK_INVF_STOLEN);
        IG_CHECK(!stolen, "what was stolen is taken away");
    } else IG_CHECK(false, "the guard stops the player (bounty %u)", (unsigned)owed);

    // blows before a guard's eyes: 40 for an assault; then the jail
    ig_menus_close();
    ig_idle(480); // he looks away for 15 s
    std::vector<std::pair<f32, u32>> near; // the people about, nearest first (one at a forge or behind a stall may be out of reach)
    for (const OskActorState &a : ig_actors()) {
        const char *n = osk_quest_ref_name(ig_qs(), a.ref_id);
        const f32 d = ig_dist({a.pos[0], a.pos[1], a.pos[2]}, ig_player());
        const OskCombatant *c = osk_combatant_get(a.ref_id);
        if (a.loaded && !a.dead && a.ref_id != g && n && !std::strstr(n, "Guard") && c && is_playable(a.npc_id)) near.push_back({d, a.ref_id});
    }
    std::sort(near.begin(), near.end());
    near.push_back({1e9f, g}); // fallback to the guard if bystanders are behind stalls/forges
    ig_console("player.setav health 2000");
    ig_console("player.modav health 2000");
    ig_arm(IG_SWORD);
    const u32 OLAVA = 0x1A699; // an old woman: ElderRace, which nobody can play
    OskActorState o{};
    if (osk_actors_get_loaded(OLAVA, &o) && !o.dead) {
        const IgFight e = ig_fight(OLAVA, IG_SWORD, 85.f, 5, true);
        ig_idle(20);
        if (e.hit) IG_GAP("crime-by-race", bounty() >= 40, "striking Olava the Feeble %08X in the street is an assault like any other. Seen: no bounty (%u), she only fights back: app.c app_classify_kill takes people of races that cannot be played (ElderRace 00067CD8 ..) for creatures, and goes by words in the name before that; crimes against them do not count and kills are booked wrongly", OLAVA, (unsigned)bounty());
        if (bounty() >= 40) {
            if (!osk_ui_box_active() && !arrest_talk()) arrested(g);
            if (osk_ui_box_active()) ig_box_answer(0);
            else if (arrest_talk()) answer(osk_dialogue_view()->speaker, PAY);
            ig_until(600, [] { return bounty() == 0; }); // let the line's end fragment pay & clear bounty before closing
            ig_menus_close();
            ig_idle(480); // let guard arrest cooldown finish before next assault
        }
    }
    u32 victim = 0;
    IgFight f;
    for (size_t k = 0; k < near.size() && k < 8 && !f.hit; k++) victim = near[k].second, f = ig_fight(victim, IG_SWORD, 85.f, 6, true);
    ig_idle(30);
    IG_CHECK(f.hit && bounty() >= 40, "a blow at %s %08X: assault, bounty %u (violent %u)", osk_quest_ref_name(ig_qs(), victim), victim, (unsigned)bounty(),
             (unsigned)ig_crime().holds[OSK_HOLD_WHITERUN].violent_bounty);
    IG_CHECK(osk_app_combat_info()->in_combat, "it comes to a fight");
    if (osk_ui_box_active()) ig_box_answer(2);
    else if (osk_dialogue_active() && osk_dialogue_view()->speaker == g) answer(g, RESIST);
    const auto stopped = [] { return osk_ui_box_active() || osk_dialogue_active(); };
    ig_until(600, [&] { return !stopped(); }); // (the refusal is said to its end: it is not the arrest that follows the yield)
    ig_press(OSK_BTN_SQUARE, 60); // the weapon put away: the yield
    if (!stopped()) arrested(g);
    if (stopped()) {
        IG_CHECK(true, "putting the sword away is a yield: the arrest (%s)", osk_ui_box_active() ? "a box" : "the guard talks");
        const u32 done = ig_frame()->transitions_done;
        // more kinds than the old lists of 48 held, a tempered blade and stolen goods among them
        for (u32 k = 0, n = 0; k < 0x40000 && n < 60; k++)
            if (osk_items_kind(k) == OSK_ITEM_BOOK && have(k) == 0) n += osk_inv_add(osk_inv_player(), k, 1, n % 3 == 0 ? OSK_INVF_STOLEN : 0) > 0;
        OskItemExtra fine{};
        fine.has = OSK_XD_HEALTH, fine.health = 1.3f;
        osk_inv_add_extra(osk_inv_player(), DAGGER, 1, 0, &fine);
        const Goods before = goods(osk_inv_player());
        const OskRecFacx *fx = osk_rec_facx(osk_crime_hold_faction(OSK_HOLD_WHITERUN));
        const size_t kinds = osk_inv_player()->n;
        if (osk_ui_box_active()) ig_box_answer(1);
        else answer(osk_dialogue_view()->speaker, JAIL);
        const bool in = ig_settle(done);
        ig_idle(60);
        OskCrimeSave cr = ig_crime();
        IG_CHECK(cr.jail_phase == 1, "\"Go to jail\" (phase %u)", (unsigned)cr.jail_phase);
        if (fx) {
            const OskInventory *kept = osk_loot_open(fx->player_chest, osk_quest_ref_base(ig_qs(), fx->player_chest), OSK_CONT_KIND_CONTAINER);
            const OskInventory *taken = osk_loot_open(fx->stolen_chest, osk_quest_ref_base(ig_qs(), fx->stolen_chest), OSK_CONT_KIND_CONTAINER);
            const Goods k = goods(kept), t = goods(taken);
            IG_CHECK(before.fine == 1 && k.fine == 1 && k.plain + (u32)have(0xA) >= before.plain && t.stolen >= before.stolen && before.stolen >= 20,
                     "all of it is in the jail's two chests: %u things of his own (%u there), %u stolen (%u there), the tempered dagger still is", before.plain, k.plain, before.stolen, t.stolen);
        }
        IG_GAP("jail-belongings", !have(0x12EB7), "a prisoner's things go into the chest (FACT PLCN / STOL) until the release; he wears the prison clothes (JOUT). Seen: %zu kinds before, %u after, the sword among them: app.c app_crime_arrest_choice copies them into the jail's chest and takes away what was stolen only", kinds, (unsigned)osk_inv_player()->n);
        const bool cell = IG_GAP("jail-cell", in && ig_frame()->location_form == 0x4A376, "\"Go to jail\" puts the player into a cell of the Dragonsreach Dungeon (0004A376). Seen: in %08X at %.0f %.0f %.0f, outside by its door: FACT JAIL names the prison marker outside (000267E5); the place inside is the marker its XTEL leads to (000267E4, 618 -334 -64). app.c app_jail_go takes the position of the first. There is no bed to serve the time in, walking off counts as an escape; the same for every hold", (unsigned)ig_frame()->location_form, (double)ig_player().x, (double)ig_player().y, (double)ig_player().z);
        if (cell) {
            u32 bed = 0;
            const OskWorldCell *cells[8];
            const u32 n = osk_world_ready_cells(cells, 8);
            f32 best = 1e9f;
            for (u32 c = 0; c < n; c++)
                for (u32 i = 0; i < cells[c]->ref_count; i++) {
                    OskRecFurn fu;
                    const OskCellRef &r = cells[c]->refs[i];
                    const f32 d = ig_dist({r.pos[0], r.pos[1], r.pos[2]}, ig_player());
                    if (d < best && ui_row("UFRN", r.base_form_id, &fu, sizeof fu) && fu.sleep) best = d, bed = r.form_id;
                }
            const f32 day = osk_app_game_days();
            const bool on = bed && ig_approach(bed);
            IG_CHECK(on, "the cell's bed %08X is offered (\"%s\", %.0f units away)", bed, ig_prompt().c_str(), (double)best);
            const u32 d2 = ig_frame()->transitions_done;
            if (on) ig_press(OSK_BTN_CROSS, 20);
            IG_CHECK(osk_ui_box_active(), "it asks whether to serve the time");
            ig_box_answer(0);
            ig_settle(d2);
            ig_idle(60);
            cr = ig_crime();
            IG_CHECK(cr.holds[OSK_HOLD_WHITERUN].bounty == 0 && cr.jail_phase != 1, "served: no bounty (%u), phase %u", (unsigned)cr.holds[OSK_HOLD_WHITERUN].bounty, (unsigned)cr.jail_phase);
            IG_CHECK(osk_app_game_days() > day + 0.5f, "days have gone by (%.1f)", (double)(osk_app_game_days() - day));
            const Goods after = goods(osk_inv_player());
            IG_CHECK(after.plain >= before.plain && after.fine == 1 && after.stolen == 0, "his own things are back (%u of %u, the tempered dagger %u), the stolen ones are not (%u)", after.plain, before.plain, after.fine, after.stolen);
            IG_CHECK(!ig_frame()->interior, "outside the jail (%08X)", (unsigned)ig_frame()->location_form);
        }
    } else IG_CHECK(false, "putting the sword away is a yield: the arrest (bounty %u)", (unsigned)bounty());
    ig_menus_close();
}
// Riftweald Manor, Mercer Frey's house in Riften: its doors are barred by a script when the place loads (TG07BarDoorScript).
static void barred_house() {
    static const u32 FRONT = 0x4227E;
    IG_CHECK(ig_travel(0x16BB4, 0, {174700.f, -95480.f, 11140.f}, 3.f), "Riften, before Mercer's house");
    ig_idle(180);
    IG_CHECK(ig_approach(FRONT), "his front door is offered (\"%s\")", ig_prompt().c_str());
    ig_notices_clear();
    ig_press(OSK_BTN_CROSS, 4);
    ig_idle(120);
    IG_CHECK(!ig_frame()->interior && ig_frame()->transition == OSK_APP_TRANSITION_NONE, "the first try does not open it either (\"%s\")", ig_notices().c_str());
}
// Esbern behind his door in the Ratway Warrens (MQ202): the player uses the door and he answers through it.
static void esbern() {
    static const u32 DOOR = 0x3B8B6, ESBERN = 0x19DFD;
    ig_console("setstage MQ202 70");
    IG_CHECK(ig_travel(0, 0x3B696, {1915.f, -2030.f, -345.f}, 3.14f), "the Ratway Warrens load");
    ig_idle(240);
    IG_CHECK(ig_approach(DOOR), "his door is offered (\"%s\")", ig_prompt().c_str());
    ig_press(OSK_BTN_CROSS, 4);
    ig_until(600, [] { return osk_dialogue_active() && osk_dialogue_view()->speaker == ESBERN; });
    IG_CHECK(osk_dialogue_active() && osk_dialogue_view()->speaker == ESBERN, "Esbern answers through it");
    ig_talk_choices();
    ig_until(60, [] { return !ig_sel().empty(); }); // (the list is on the screen)
    IG_CHECK(ig_talk_pick("Open the door"), "\"Esbern? Open the door. I'm a friend.\"");
    ig_menus_close();
}
static void elsewhere() { // whose law is it? A tavern in Riften is the Rift's
    ig_console("player.setav health 100");
    const OskCrimeSave was = ig_crime();
    if (!ig_travel(0, 0x16BD7, {0.f, 0.f, 0.f}, 0.f)) ig_note("The Bee and Barb (00016BD7) did not load");
    ig_idle(60);
    ig_note("in %08X, \"%s\"", (unsigned)ig_frame()->location_form, osk_app_hud_text());
    u32 rift = 0, wr = 0;
    const std::vector<OskActorState> guests = ig_actors();
    for (size_t k = 0; k < guests.size() && !rift && !wr; k++) { // under one guest's eyes after the other's
        ig_approach_actor(guests[k].ref_id);
        osk_app_item_acquired(0x64B33, 1, 0, 1); // (a theft from a container, as the container menu reports it)
        ig_idle(10);
        const OskCrimeSave now = ig_crime();
        rift = now.holds[OSK_HOLD_RIFT].bounty - was.holds[OSK_HOLD_RIFT].bounty, wr = now.holds[OSK_HOLD_WHITERUN].bounty - was.holds[OSK_HOLD_WHITERUN].bounty;
    }
    IG_CHECK(rift || wr, "somebody in the tavern sees the theft");
    if (!rift && !wr) return;
    IG_GAP("crime-hold-by-name", rift && !wr, "a theft in The Bee and Barb (Riften) is a crime in the Rift (the cell's location LCTN -> its crime faction). Seen: the bounty goes to %s: app.c app_current_hold looks for the hold's or town's English name in the cell's shown name and takes Whiterun when there is none: every shop, house and inn of the other towns", wr ? "Whiterun" : "the Rift");
}

// ---------------------------------------------------------------- the console
static void console() {
    std::string said;
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {23260.f, -44476.f, -8.f}, 2.3f), "back in Riverwood");
    ig_console("player.setav health 400");
    ig_idle(5);
    auto fall = [] { return ig_fall(1500.f); };
    const f32 hurt = fall();
    IG_CHECK(hurt > 1.f, "a long fall onto the inn's roof hurts (%.0f)", (double)hurt);
    IG_CHECK(ig_console("tgm", &said) && said.find("ON") != std::string::npos, "tgm: %s", said.c_str());
    const f32 god = fall();
    IG_CHECK(god <= 0.01f, "in god mode it does not (%.0f)", (double)god);
    IG_CHECK(ig_console("tgm", &said) && said.find("OFF") != std::string::npos, "tgm again: %s", said.c_str());
    IG_CHECK(ig_console("tcl", &said) && said.find("ON") != std::string::npos, "tcl: %s", said.c_str());
    const f32 up[3] = {23260.f, -44476.f, 700.f};
    osk_app_teleport(up, 0.f);
    ig_idle(60);
    IG_CHECK(ig_player().z > 600.f, "without collision one does not fall (z %.0f)", (double)ig_player().z);
    ig_console("tcl");
    ig_idle(90);
    IG_CHECK(ig_player().z < 500.f, "with it one does (z %.0f)", (double)ig_player().z);
    const s32 g = have(GOLD);
    IG_CHECK(ig_console("player.additem f 123", &said) && have(GOLD) == g + 123, "player.additem f 123: %s", said.c_str());
    IG_CHECK(ig_console("player.setav speechcraft 60", &said) && std::fabs(osk_app_player_get_av((int)SPEECH) - 60.f) < 0.01f, "setav speechcraft 60 (%.0f)", (double)osk_app_player_get_av((int)SPEECH));
    ig_console("player.getav speechcraft", &said);
    IG_CHECK(said.find("60") != std::string::npos, "getav: %s", said.c_str());
    ig_console("help tgm", &said);
    IG_CHECK(said.find("god mode") != std::string::npos, "help tgm: %s", said.c_str());
    ig_console("help \"iron sword\" 4", &said);
    IG_CHECK(said.find("00012EB7") != std::string::npos || said.find("12eb7") != std::string::npos || said.find("12EB7") != std::string::npos, "help \"iron sword\" 4: %s", said.c_str());
    // Riverwood's own quests
    ig_notices_clear();
    ig_console("setstage FreeformRiverwood01 10", &said);
    ig_idle(60);
    ig_console("getstage FreeformRiverwood01", &said);
    IG_CHECK(osk_quest_stage_done(ig_qs(), 0x74A83, 10) && said.find(">> " + std::to_string(osk_quest_get_stage(ig_qs(), 0x74A83))) != std::string::npos, "setstage 10 / getstage FreeformRiverwood01 (its scene has been at 105 already): %s (%d)", said.c_str(), (int)osk_quest_get_stage(ig_qs(), 0x74A83));
    ig_console("setstage MQ102 10", &said);
    ig_idle(120);
    IG_CHECK(osk_quest_is_running(ig_qs(), 0x4E50D) && osk_quest_get_stage(ig_qs(), 0x4E50D) >= 10, "MQ102 \"Before the Storm\" runs at stage %d", (int)osk_quest_get_stage(ig_qs(), 0x4E50D));
    char obj[160] = "";
    osk_quest_active_objective(ig_qs(), obj, sizeof obj, nullptr);
    IG_CHECK(obj[0], "with an objective: \"%s\"", obj);
}

void ig_town(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the game starts in Riverwood"); return; }
    if (const char *only = std::getenv("OSK_INGAME_ONLY")) // one part by itself, while working on it
        if (!std::strcmp(only, "law")) { law(); ig_shutdown(); return; }
        else if (!std::strcmp(only, "riften")) { barred_house(); esbern(); ig_shutdown(); return; }
    street_and_doors();
    if (ig_frame()->location_form == INN) {
        talk();
        alchemy();
        back_out(INN_EXIT, {23320.5f, -44530.2f, -8.3f}, "the inn's way out");
    }
    smith();
    ig_stand({21960.f, -45600.f, 10.f}, 3.1f);
    ig_idle(60);
    if (through(TRADER_DOOR, "the trader's door")) {
        IG_CHECK(ig_frame()->location_form == TRADER, "in the Riverwood Trader (%08X)", (unsigned)ig_frame()->location_form);
        apart("the trader's", 18.f);
        trade();
        sneak_and_steal();
        back_out(TRADER_EXIT, {22022.2f, -45713.1f, 50.f}, "the trader's way out");
    }
    ig_budget("Riverwood");
    IG_CHECK(ig_travel(0, INN, {-255.f, -380.f, 8.f}, 0.f), "back in the inn");
    wait_and_sleep();
    law();
    enchant();
    elsewhere();
    barred_house();
    console();
    ig_budget("after a day in Riverwood");
    ig_shutdown();
}
