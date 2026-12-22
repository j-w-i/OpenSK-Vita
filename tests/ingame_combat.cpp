// Scenario 6: combat as the player feels it. By Riverwood, against bandits:
//   - what a blow takes from them on every difficulty
//   - an armoured one's armour counts its armour skill
//   - health, magicka and stamina come back at the race's rate, slower in a fight, at full rate when it is over
//   - the bar of whom the player fights is there while they fight, and gone when he dies or is left behind
//   - somebody who has lost the player searches, then lets the player be
//   - the magic menu shows only the categories the player has something in
extern "C" {
#include "game/player_body.h"
}
#include "ingame_harness.h"

static const u32 BANDIT = 0x0001BCD8u; // EncBandit01Melee1HNordM

static u32 spawn(u32 base, IgV3 at, f32 heading) {
    const f32 p[3] = {at.x, at.y, at.z};
    const u32 ref = osk_quest_spawn(ig_qs(), base, p, heading, 0);
    ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    return ref;
}
static bool fighting(u32 ref) { const OskCombatant *c = osk_combatant_get(ref); return c && (c->flags & OSK_CBT_F_IN_COMBAT); }
static const OskAppCombatInfo *me() { return osk_app_combat_info(); }
static bool near_to(f32 a, f32 b, f32 rel) { return std::fabs(a - b) <= rel * std::fmax(std::fabs(b), 0.05f); }

static void play(int frames) { // of the game's own time: not while a message box holds it
    for (int f = 0, all = 0; f < frames && all < frames * 4; all++) {
        ig_idle(1);
        f += !osk_app_is_paused();
    }
}
// what comes back in `seconds` of value `av` (0..2), from 30% of it
static f32 comes_back(int av, f32 seconds) {
    static const char *const name[3] = {"health", "magicka", "stamina"};
    char line[96];
    const f32 max = me()->av_max[av];
    std::snprintf(line, sizeof line, "player.restoreav %s 9999", name[av]);
    ig_console(line);
    std::snprintf(line, sizeof line, "player.damageav %s %d", name[av], (int)(max * 0.7f));
    ig_console(line);
    play(30 * 6); // (the pause a loss starts is over)
    const f32 a = me()->av[av];
    play((int)(seconds * 30.f));
    return me()->av[av] - a;
}
static bool bar_of(u32 ref) { return me()->enemy_bar == ref; }

static void categories(const char *when, const std::set<std::string> &want) {
    osk_ui_open(OSK_UI_MAGIC);
    IG_CHECK(ig_menu_up(OSK_UI_MAGIC), "%s: the magic menu opens", when);
    ig_idle(10);
    static const char *const cat[] = {"FAVORITES", "ALL", "ALTERATION", "ILLUSION", "DESTRUCTION", "CONJURATION", "RESTORATION", "SHOUTS", "POWERS", "ACTIVE EFFECTS"};
    std::string shown, expect;
    for (int i = 0; i < 10; i++) {
        const double f = ig_movie("Menu_mc.InventoryLists_mc.CategoriesListHolder.List_mc.entryList." + std::to_string(i) + ".filterFlag");
        if (f > 0.) shown += std::string(cat[i]) + " ";
        if (want.count(cat[i])) expect += std::string(cat[i]) + " ";
    }
    IG_CHECK(shown == expect, "%s: categories %sshown (expected %s)", when, shown.c_str(), expect.c_str());
    ig_menus_close();
}

void ig_combat(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the game starts by Riverwood"); return; }
    ig_read_boxes(true);
    ig_idle(90);
    const IgV3 at = ig_player();
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);

    // 1. the magic menu before there is anything of a kind in it, and with it
    OskUiSpell sp[128];
    const u32 n = osk_app_ui_magic()->list(sp, 128);
    for (u32 i = 0; i < n; i++) ig_note("has %08X kind %d", (unsigned)sp[i].form, sp[i].kind);
    // (Flames, Healing, Battle Cry; what the race resists is an effect that shows)
    categories("a new player", {"ALL", "DESTRUCTION", "RESTORATION", "POWERS", "ACTIVE EFFECTS"});

    // 2. what comes back, out of a fight
    f32 calm[3];
    for (int k = 0; k < 3; k++) calm[k] = comes_back(k, 2.f);
    const f32 want[3] = {0.007f, 0.03f, 0.05f}; // RACE NordRace: health, magicka, stamina a second, of the maximum
    for (int k = 0; k < 3; k++)
        IG_CHECK(near_to(calm[k], want[k] * 2.f * me()->av_max[k], 0.05f), "out of a fight %.2f of value %d come back in 2 s (%.2f)", (double)calm[k], k,
                 (double)(want[k] * 2.f * me()->av_max[k]));

    // 3. a bandit: the fight, the bar
    f32 hd = 2.3f;
    for (int k = 0; k < 16; k++) {
        const f32 h = 2.3f + (f32)k * 0.3927f;
        if (ig_ray_clear({at.x, at.y, at.z + 100.f}, {at.x + 700.f * std::sin(h), at.y + 700.f * std::cos(h), at.z + 100.f})) { hd = h; break; }
    }
    const u32 b = spawn(BANDIT, {at.x + 500.f * std::sin(hd), at.y + 500.f * std::cos(hd), at.z + 20.f}, hd + 3.14159f);
    OskCombatant *c = osk_combatant_get(b);
    IG_CHECK(c != nullptr, "a bandit %08X is there", (unsigned)b);
    if (!c) return;
    f32 raw = 0.f;
    osk_actors_armor(b, &raw, nullptr, nullptr);
    if (raw > 0.f) IG_CHECK(c->def.armor_rating > raw * 1.05f, "its armour counts its skill: %.1f of rating %.1f", (double)c->def.armor_rating, (double)raw);
    IG_CHECK(ig_until(30 * 10, [&] { return fighting(b); }), "it attacks the player");
    c->av.base[0] = c->av.cur[0] = 5000.f;

    ig_console("player.setav health 5000");
    for (int k = 0; k < 3; k++) { // in a fight: health x 0.7, magicka x 0.33, stamina x 0.35 (blows cost health: only what comes between)
        if (!k) continue;
        const f32 got = comes_back(k, 2.f), w = calm[k] * (k == 1 ? 0.33f : 0.35f);
        IG_CHECK(me()->in_combat && near_to(got, w, 0.08f), "in a fight %.2f of value %d come back in 2 s (%.2f)", (double)got, k, (double)w);
    }

    // 4. the same blow on every difficulty: the setting's share (blocked ones aside), Skyrim.esm / Update.esm
    static const f32 by_pc[OSK_DIFF_COUNT] = {2.f, 1.5f, 1.f, 0.75f, 0.5f, 0.25f};
    f32 blow[OSK_DIFF_COUNT] = {};
    for (int t = 0; t < OSK_DIFF_COUNT; t++) {
        osk_combat_set_difficulty(t, &g);
        for (int k = 0; k < 4; k++) {
            c->av.cur[0] = 5000.f;
            const IgFight f = ig_fight(b, IG_SWORD, 90.f, 3, true);
            blow[t] = std::fmax(blow[t], f.before - f.after); // (the most: not blocked)
        }
    }
    for (int t = 0; t < OSK_DIFF_COUNT; t++)
        IG_CHECK(blow[t] > 0.f && near_to(blow[t], blow[OSK_DIFF_ADEPT] * by_pc[t], 0.03f), "difficulty %d: a blow takes %.2f (%.2f)", t, (double)blow[t],
                 (double)(blow[OSK_DIFF_ADEPT] * by_pc[t]));
    osk_combat_set_difficulty(OSK_DIFF_ADEPT, &g);

    IG_CHECK(ig_until(60, [&] { return bar_of(b); }), "its health bar is on the screen");

    // 4b. immortal (console: tim): a deadly blow leaves one point, and the player on its feet
    ig_console("tim");
    ig_console("player.damageav health 99999");
    ig_idle(5);
    IG_CHECK(!me()->dead && me()->action != OSK_BODY_ACT_DEATH && me()->av[0] >= 1.f, "tim: up again (action %u, health %.1f)", (unsigned)me()->action,
             (double)me()->av[0]);
    ig_console("player.restoreav health 99999");
    ig_console("tim");

    // 5. it loses the player: it searches, then gives up, and the player mends at full rate again
    c->last_hit_t = 100.f;
    ig_lower();
    ig_stand({at.x - 3500.f * std::sin(hd), at.y - 3500.f * std::cos(hd), at.z}, hd);
    ig_console("tdetect"); // (nobody sees or hears the player from now on)
    int searching = -1, over = -1;
    for (int f = 0; f < 30 * 50 && over < 0; f++) {
        ig_idle(1);
        if (searching < 0 && c->searches) searching = f;
        if (!fighting(b)) over = f;
    }
    IG_CHECK(searching > 30 * 9 && searching < 30 * 12, "it searches 10 s after it lost the player (%.1f s)", (double)searching / 30.);
    IG_CHECK(over > 30 * 38 && over < 30 * 43, "and gives up 30 s later (%.1f s)", (double)over / 30.);
    ig_idle(30 * 3);
    IG_CHECK(!me()->in_combat, "the player is out of the fight");
    IG_CHECK(!bar_of(b), "its bar is gone");
    ig_console("tdetect");

    // 6. a new fight, left behind: no bar, no fight
    OskActorState bs{};
    osk_actors_get_loaded(b, &bs);
    ig_stand({bs.pos[0] + 250.f * std::sin(bs.heading), bs.pos[1] + 250.f * std::cos(bs.heading), bs.pos[2] + 10.f}, bs.heading + 3.14159f);
    IG_CHECK(ig_until(30 * 20, [&] { return fighting(b); }), "it sees the player again");
    ig_fight(b, IG_SWORD, 90.f, 4, true);
    IG_CHECK(ig_until(60, [&] { return bar_of(b); }), "the bar is there again");
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {13000.f, -9000.f, -3000.f}, 0.f), "the player goes far away");
    ig_idle(60);
    IG_CHECK(!bar_of(b) && !me()->in_combat, "left behind: no bar, no fight");

    // 7. killed: the bar goes with it
    const IgV3 p = ig_player();
    const u32 d = spawn(BANDIT, {p.x + 200.f, p.y, p.z + 20.f}, 0.f);
    OskCombatant *dc = osk_combatant_get(d);
    IG_CHECK(dc != nullptr, "another bandit %08X", (unsigned)d);
    if (dc) {
        ig_fight(d, IG_SWORD, 90.f, 6, true);
        IG_CHECK(bar_of(d), "his bar");
        dc->av.cur[0] = 1.f;
        const IgFight f = ig_fight(d, IG_SWORD, 90.f, 8);
        IG_CHECK(f.dead, "he dies of the next blow");
        ig_idle(2);
        IG_CHECK(!bar_of(d), "and his bar is gone at once");
    }
    ig_budget("the fights");
    ig_shutdown();
}
