// Scenario 40: what a follower is given, puts on, takes off and shows, through the trade menu with the pad.
#include "ingame_harness.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <thread>
extern "C" {
#include "ui/ui_swf_int.h"
}

extern "C" u32 osk_q_worn_item(OskQuestSys *qs, u32 actor, int left_hand, u32 type);
extern "C" int osk_q_is_equipped(OskQuestSys *qs, u32 actor, u32 item);

namespace {
constexpr u32 HOME = 0x165A8; // Breezehome
constexpr IgV3 AT = {-450.f, -200.f, 80.f};
constexpr u32 WEAP = OSK_FOURCC('W', 'E', 'A', 'P');
constexpr u32 LYDIA = 0xA2C94;
constexpr u32 DAEDRIC[] = {0x1396B, 0x1396A, 0x1396C, 0x1396D}, SWORD = 0x139B9, HAMMER = 0x139BA, BOW = 0x139B5;
bool state(u32 ref, OskActorState *s) { return osk_actors_get_loaded(ref, s) != 0; }
void say(const char *f, u32 a, u32 b = 0) { char t[80]; std::snprintf(t, sizeof t, f, (unsigned)a, (unsigned)b); ig_console(t); }
std::string name_of(u32 form) { OskItemInfo it; osk_items_get(form, &it); return it.name; }
u32 weapon(u32 ref) { return osk_q_worn_item(ig_qs(), ref, 0, WEAP); }
u32 in_hand(u32 ref) { // what is seen at its side or in its hand
    OskActorState s;
    u32 n = 0;
    const u32 *h = state(ref, &s) ? osk_actors_held(ref, s.npc_id, &n) : nullptr;
    for (u32 i = 0; h && i < n; i++) if (osk_items_kind(h[i * 4 + 3]) == OSK_ITEM_WEAPON) return h[i * 4 + 3];
    return 0;
}
u32 shown(u32 ref) { // what the body has at its side or in its hand
    OskActorHeard t;
    return osk_actors_heard(ref, &t) ? t.weapon : 0;
}
void tell(u32 ref, const char *when) {
    OskActorState s{};
    state(ref, &s);
    std::string has;
    const OskInventory *v = osk_loot_open(ref, s.npc_id, OSK_CONT_KIND_CORPSE);
    for (u32 i = 0; v && i < v->n; i++) { char t[80]; std::snprintf(t, sizeof t, " %s x%d(%x)", name_of(v->s[i].form).c_str(), (int)v->s[i].count, (unsigned)v->s[i].flags); has += t; }
    std::string on;
    for (const u32 f : DAEDRIC) on += osk_q_is_equipped(ig_qs(), ref, f) ? "1" : "0";
    const IgV3 me = ig_player();
    ig_note("   loaded %d dead %d at %.0f %.0f %.0f, he %.0f %.0f %.0f", state(ref, &s), s.dead, (double)s.pos[0], (double)s.pos[1], (double)s.pos[2], (double)me.x, (double)me.y, (double)me.z);
    ig_note("%s: weapon %s (seen: %s), daedric %s, robbed %d, has%s", when, name_of(weapon(ref)).c_str(), name_of(in_hand(ref)).c_str(), on.c_str(), osk_loot_robbed(ref), has.c_str());
}

// What the menu lists of somebody's: form -> how many. pick: their pockets, else the trade with a companion.
std::map<u32, int> offers(u32 ref, bool pick) {
    std::map<u32, int> out;
    int stacks = 0;
    OskActorState s{};
    if (!state(ref, &s)) return out;
    for (int tries = 0; tries < 3; tries++) { // (somebody with a word for the player closes it)
        if (pick) osk_ui_set_pickpocket(1, ref, 15, 0, 0), osk_ui_open_container(ref, s.npc_id, OSK_CONT_KIND_CORPSE, 1, "Pockets", 0.f);
        else osk_ui_open_trade(ref, s.npc_id, "Follower");
        osk_app_pause(1);
        ig_menu_up(OSK_UI_CONTAINER), ig_idle(5);
        if (osk_ui_screen() == OSK_UI_CONTAINER && ui_swf.p) break;
        ig_menus_close(), ig_idle(60);
    }
    IG_CHECK(osk_ui_screen() == OSK_UI_CONTAINER && ui_swf.p, "the menu comes up");
    if (!ui_swf.p) return out;
    const OskInventory *v = ui_inv_container(nullptr);
    for (u32 i = 0; v && i < v->n; i++) if (const s32 n = v->s[i].count - ui_inv_kept(&v->s[i], pick); n > 0 && osk_item_shown(v->s[i].form)) out[osk_item_base(v->s[i].form)] += n, stacks++;
    int listed = 0;
    const SwfVal rows = swf_path(ui_swf.p, "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc.entryList");
    for (int i = 0, n = (int)swf_tonum(ui_swf.p, swf_get(ui_swf.p, rows, "length")); i < n; i++) {
        char k[8];
        std::snprintf(k, sizeof k, "%d", i);
        listed += ((unsigned)swf_tonum(ui_swf.p, swf_get(ui_swf.p, swf_get(ui_swf.p, rows, k), "filterFlag")) & 1023u) != 0;
    }
    IG_CHECK(listed == stacks, "%d rows listed, %d to be had", listed, stacks);
    for (int k = 0; k < 20 && osk_ui_active(); k++) ig_press(OSK_BTN_CIRCLE, 12);
    osk_ui_set_pickpocket(0, 0, 0, 0, 0), osk_app_pause(0);
    return out;
}
std::vector<u32> outfit(u32 ref) { u32 f[32]; return std::vector<u32>(f, f + osk_loot_outfit(ref, f, 32)); }

struct Who { u32 ref; const char *name; };
constexpr Who ALL[] = {{0xA2C94, "Lydia"}, {0x1348C, "Faendal"}, {0x13491, "Sven"}, {0xE1BA9, "Jenassa"}, {0x1B084, "Roggi"}, {0x91918, "Uthgerd"}, {0x1C1A3, "J'zargo"},
    {0x1B08D, "Derkeethus"}, {0xB9988, "Belrand"}, {0xB9986, "Marcurio"}, {0x19E1F, "Lob"}, {0x1BB8E, "Eola"}, {0x198FA, "Cosnach"}, {0xCD92D, "Kharjo"}, {0xA2C96, "Calder"}, {0x4B22E, "Illia"}};
void trade(u32 ref, const std::vector<u32> &take, const std::vector<u32> &give) { // through the menu, all in one visit
    OskActorState s{};
    if (!state(ref, &s)) return;
    osk_ui_open_trade(ref, s.npc_id, "Follower"), osk_app_pause(1);
    if (!ig_menu_up(OSK_UI_CONTAINER)) { IG_CHECK(false, "the trade menu comes up"); return; }
    for (int way = 0; way < 2; way++)
        for (const u32 form : way ? give : take) {
            const OskInventory *v = way ? osk_inv_player() : ui_inv_container(nullptr);
            s32 moved = 0;
            for (u32 i = 0; v && i < v->n && !moved; i++) if (osk_item_base(v->s[i].form) == form) moved = ui_inv_move(!way, i, 1);
            if (!moved) ig_note("%s of %08X did not go", way ? "giving" : "taking", (unsigned)form);
        }
    for (int k = 0; k < 20 && osk_ui_active(); k++) ig_press(OSK_BTN_CIRCLE, 12);
    osk_app_pause(0);
}
void follower(const Who &w) {
    say("%08x.enable", w.ref), say("%08x.moveto player", w.ref);
    OskScriptVM *vm = osk_quest_app_vm();
    OskScriptValue who = osk_script_obj(w.ref, 0);
    const OskScriptInst q = osk_script_instance_find(vm, 0x750BAu, 0, osk_script_name(vm, "dialoguefollowerscript"));
    if (q) osk_script_call(vm, q, osk_script_name(vm, "setfollower"), &who, 1);
    // Hired at once, at the player's side. The files come in real time, the frames as fast as they can: whoever was waited for first had gone home through the door by then.
    for (int k = 0; k < 300 && !ig_until(3, [&] { OskActorState s; return state(w.ref, &s) && osk_combatant_get(w.ref); }); k++)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ig_idle(150);
    ig_until(300, [&] { OskActorState s; return state(w.ref, &s); }); // (on the way back in)
    OskActorState s{};
    IG_CHECK(state(w.ref, &s) && !s.dead && osk_quest_is_teammate(ig_qs(), w.ref), "%s comes along", w.name);
    const std::vector<u32> armour(DAEDRIC, DAEDRIC + 4);
    const auto has_on = [&](bool all) { int n = 0; for (const u32 f : DAEDRIC) n += osk_q_is_equipped(ig_qs(), w.ref, f); return n == (all ? 4 : 0); };
    const u32 own = weapon(w.ref);
    if (std::getenv("IG_TRACE")) tell(w.ref, "as they are");
    for (const u32 f : armour) osk_inv_add(osk_inv_player(), f, 1, 0);
    for (const u32 f : {SWORD, HAMMER, BOW}) osk_inv_add(osk_inv_player(), f, 1, 0);
    std::map<u32, int> has = offers(w.ref, false);
    const std::vector<u32> theirs = outfit(w.ref);
    IG_CHECK(!theirs.empty() && std::none_of(theirs.begin(), theirs.end(), [&](u32 f) { return has.count(f); }), "%s: the own %d pieces are not offered", w.name, (int)theirs.size());
    IG_CHECK(!own || has.count(own), "%s: the own weapon is", w.name);
    if (!theirs.empty()) { // another one of those goes over and comes back, the own one stays
        osk_inv_add(osk_inv_player(), theirs[0], 1, 0);
        trade(w.ref, {}, {theirs[0]});
        IG_CHECK(offers(w.ref, false)[theirs[0]] == 1, "%s: a second %s can be had back", w.name, name_of(theirs[0]).c_str());
        trade(w.ref, {theirs[0]}, {});
        IG_CHECK(!offers(w.ref, false).count(theirs[0]) && osk_loot_has(w.ref, theirs[0]), "%s: the own %s stays", w.name, name_of(theirs[0]).c_str());
    }
    has = offers(w.ref, true);
    for (const u32 f : theirs) IG_CHECK(!osk_q_is_equipped(ig_qs(), w.ref, f) || !has.count(f), "%s: %s cannot be picked off the body", w.name, name_of(f).c_str());
    IG_CHECK(!own || !has.count(own), "%s: nor the weapon", w.name);
    trade(w.ref, {}, armour);
    IG_CHECK(ig_until(240, [&] { return has_on(true); }), "%s puts on the better armour", w.name);
    trade(w.ref, own ? std::vector<u32>{own} : std::vector<u32>{}, {SWORD});
    IG_CHECK(ig_until(300, [&] { return weapon(w.ref) == SWORD && shown(w.ref) == SWORD; }), "%s: own weapon out, the better one in hand (%s, shown %s)", w.name, name_of(weapon(w.ref)).c_str(), name_of(shown(w.ref)).c_str());
    trade(w.ref, {SWORD}, {HAMMER});
    IG_CHECK(ig_until(300, [&] { return weapon(w.ref) == HAMMER && shown(w.ref) == HAMMER; }), "%s: that one for another (%s, shown %s)", w.name, name_of(weapon(w.ref)).c_str(), name_of(shown(w.ref)).c_str());
    if (w.ref == LYDIA) { // kept over a save, and through a door
        const std::vector<u8> img = ig_save();
        const u32 done = ig_frame()->transitions_done;
        const auto wears = [&] { return has_on(true) && weapon(w.ref) == HAMMER && shown(w.ref) == HAMMER; };
        IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done) && ig_until(300, wears), "%s has it all on after a load", w.name);
        ig_travel(IG_TAMRIEL, 0, {19700.f, -44700.f, 0.f}, 0.f), ig_idle(120), ig_travel(0, HOME, AT, 0.f);
        IG_CHECK(ig_until(600, wears), "%s has it all on after two doors", w.name);
    }
    trade(w.ref, {HAMMER}, {});
    ig_until(300, [&] { return shown(w.ref) != HAMMER; });
    IG_CHECK(shown(w.ref) != HAMMER && weapon(w.ref) != HAMMER, "%s: taken away it is gone (%s, shown %s)", w.name, name_of(weapon(w.ref)).c_str(), name_of(shown(w.ref)).c_str());
    if (!weapon(w.ref)) IG_CHECK(ig_until(300, [&] { const OskCombatant *c = osk_combatant_get(w.ref); return c && c->attack.unarmed; }), "%s: fists are left", w.name);
    trade(w.ref, armour, {});
    IG_CHECK(ig_until(240, [&] { return has_on(false); }), "%s takes the armour off when it is taken back", w.name);
    if (own) {
        trade(w.ref, {}, {own});
        IG_CHECK(ig_until(300, [&] { return weapon(w.ref) == own && shown(w.ref) == own; }), "%s has the own one back in hand (%s, shown %s)", w.name, name_of(weapon(w.ref)).c_str(), name_of(shown(w.ref)).c_str());
    }
    if (std::getenv("IG_TRACE")) tell(w.ref, "at the end");
    OskScriptValue no[2] = {osk_script_int(0), osk_script_int(0)};
    if (q) osk_script_call(vm, q, osk_script_name(vm, "dismissfollower"), no, 2);
    say("%08x.disable", w.ref), ig_idle(60);
}
}

void ig_gear(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_read_boxes(true), ig_hurry(true);
    ig_console("tgm");
    IG_CHECK(ig_travel(0, HOME, AT, 0.f), "in Breezehome");
    const char *only = std::getenv("IG_ONLY");
    for (const Who &w : ALL) if (!only || std::strstr(w.name, only)) follower(w);
    ig_shutdown();
}
