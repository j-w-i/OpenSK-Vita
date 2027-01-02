// tests/ingame_numbers.cpp: what blows take, what people have and how long things last, against what was measured in the original game.
// OSK_NUMBERS=file plays a list of one's own instead: the words below, one a line, and what comes of them on a line each.
#include "ingame_harness.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
extern "C" {
#include "actor/actor.h"
#include "combat/combat.h"
#include "inventory/inventory.h"
#include "app/app_magic.h"
}

static const IgV3 AT = {4000.f, -20000.f, -5215.f};
static std::map<std::string, u32> s_who;
static u32 who(const std::string &n) {
    if (n == "player") return IG_PLAYER;
    const auto i = s_who.find(n);
    return i == s_who.end() ? 0u : i->second;
}
static u32 spawn(u32 base, int i) {
    const f32 p[3] = {AT.x - 250.f - 60.f * (f32)(i / 8), AT.y - 250.f + 70.f * (f32)(i % 8), AT.z + 60.f};
    return osk_quest_spawn(ig_qs(), base, p, 1.57f, 0);
}
static f32 av(u32 ref, int id) {
    f32 v = 0.f;
    osk_quest_actor_value(ig_qs(), ref, id, 0, &v);
    return v;
}
static f32 s_clock, s_had = -1.f;
static int s_down, s_up, s_guard; /* the attack button: that many frames down, that many up, on and on */
static std::map<u32, f32> s_health;
struct Watched { std::string name; std::vector<int> ids; std::string last; };
static std::vector<Watched> s_watch;
static u32 s_track; /* how far off it is, four times a second */
static bool ig_ref_or_actor(u32 ref, IgV3 *at) {
    OskActorState s{};
    if (!osk_actors_get_loaded(ref, &s)) return false;
    *at = {s.pos[0], s.pos[1], s.pos[2]};
    return true;
}
/* The player casts a spell at somebody: held till it is charged, then let go. */
static void cast_at(u32 at, u32 spell) {
    OskActorState as{};
    osk_actors_get_loaded(at, &as);
    const f32 to[3] = {as.pos[0], as.pos[1], as.pos[2] + 60.f};
    app_magic_learn(spell), app_magic_equip_spell(1, spell), osk_app_test_aim(to);
    int down = 0, drawn = 0;
    osk_app_test_stance(&down, &drawn);
    if (!drawn) ig_press(OSK_BTN_R, 60);
    for (int i = 0; i < 75; i++) {
        OskInput in{};
        in.buttons = i < 72 ? OSK_BTN_R : 0u, in.pressed = i ? 0u : (u32)OSK_BTN_R;
        osk_app_test_aim(to), ig_step(in), s_clock += IG_DT;
    }
}
/* Time passes; what the player and the others lose meanwhile is told of. */
static void pass(int frames) {
    static int n;
    for (int i = 0; i < frames; i++) {
        OskInput in{};
        if (s_down) {
            const int k = n++ % (s_down + s_up);
            if (k < s_down) in.buttons = OSK_BTN_R, in.pressed = k ? 0u : (u32)OSK_BTN_R;
        }
        if (s_guard) in.buttons |= OSK_BTN_L, in.pressed |= s_guard++ == 1 ? (u32)OSK_BTN_L : 0u;
        ig_step(in), s_clock += IG_DT;
        const f32 h = av(IG_PLAYER, 0x18);
        if (s_had - h > 0.3f) std::printf("TAKES %.2f %.3f\n", (double)s_clock, (double)(s_had - h));
        s_had = h;
        for (const auto &w : s_who) {
            const f32 now = ig_health(w.second);
            const auto had = s_health.find(w.second);
            if (had != s_health.end() && had->second - now > 0.3f) std::printf("LOSES %.2f %s %.3f\n", (double)s_clock, w.first.c_str(), (double)(had->second - now));
            s_health[w.second] = now;
        }
        static int beat;
        IgV3 at;
        if (s_track && ++beat % 8 == 0 && ig_ref_or_actor(s_track, &at)) {
            const IgV3 me = ig_player();
            std::printf("DIST %.0f off %.0f\n", (double)std::hypot(at.x - me.x, at.y - me.y), std::remainder(std::atan2(at.x - me.x, at.y - me.y) * 57.29578, 360.));
        }
        for (Watched &w : s_watch) {
            std::string now;
            char t[40];
            for (const int id : w.ids) std::snprintf(t, sizeof t, " %x=%.4f", (unsigned)id, (double)av(who(w.name), id)), now += t;
            if (now != w.last) std::printf("WATCH %.3f %s%s\n", (double)s_clock, w.name.c_str(), now.c_str());
            w.last = now;
        }
    }
}
static void play(const char *path) {
    std::ifstream f(path);
    std::string l, w, a, b, c;
    int spawned = 0;
    u32 placed = 0;
    while (std::getline(f, l)) {
        std::istringstream s(l);
        w = a = b = c = "";
        s >> w;
        if (w == "quit") break;
        if (w == "con" && l.find("equipitem") != std::string::npos && l.find(" left") != std::string::npos) s >> a >> b, osk_inv_equip_hand((u32)std::stoul(b, nullptr, 16), 1, 1), ig_step(OskInput{});
        else if (w == "con" && l.find("player.unequipall") != std::string::npos) {
            OskInventory *bag = osk_inv_player();
            for (int again = 0; again < 3; again++) /* (what a two-handed one had put away comes back) */
            for (u32 i = 0; i < bag->n; i++)
                if (osk_inv_is_equipped(bag->s[i].form)) osk_inv_equip(bag->s[i].form, 0);
            ig_step(OskInput{});
        } else if (w == "con" && l.find("placeatme") != std::string::npos) {
            s >> a >> b >> c >> c;
            const IgV3 me = ig_player();
            const f32 p[3] = {me.x, me.y + std::stof(c), me.z + 20.f}; /* (he looks north) */
            placed = osk_quest_spawn(ig_qs(), (u32)std::stoul(b, nullptr, 16), p, 3.14f, 0), ig_idle(2);
        } else if (w == "find") s >> a, s_who[a] = placed;
        else if (w == "press") s >> s_down >> s_up;
        else if (w == "sneak") { /* (1: down, 0: up) */
            int n = 0, down = 0, drawn = 0;
            s >> n, osk_app_test_stance(&down, &drawn);
            if (down != n) ig_press(OSK_BTN_DOWN, 1);
            pass(20);
        } else if (w == "guard") s >> s_guard, ig_press(OSK_BTN_R, 60); /* 1: drawn, and the block button is held from now on */
        else if (w == "con" && l.find("player.setangle z") != std::string::npos) {
            const IgV3 me = ig_player();
            const float z = std::stof(l.substr(l.find(" z ") + 3)) / 57.29578f;
            const f32 to[3] = {me.x + 1000.f * std::sin(z), me.y + 1000.f * std::cos(z), me.z + 120.f};
            osk_app_test_aim(to);
        } else if (w == "con" && l.find("player.cast") != std::string::npos) { /* con player.cast SPELL @NAME */
            s >> a >> b >> c;
            cast_at(who(c.substr(1)), (u32)std::stoul(b, nullptr, 16));
        } else if (w == "con") std::getline(s >> std::ws, a), ig_console(a.c_str(), &b), ig_step(OskInput{});
        else if (w == "ref") {
            s >> a, std::getline(s >> std::ws, b);
            if (!b.compare(0, 6, "moveto") || !b.compare(0, 8, "setangle")) continue; // (the original's placeatme puts it 256 units farther off, and behind: brought back there)
            char pre[32];
            std::snprintf(pre, sizeof pre, "%08x.", (unsigned)who(a));
            ig_console((pre + b).c_str()), ig_step(OskInput{});
        } else if (w == "spawn") s >> a >> b, s_who[a] = spawn((u32)std::stoul(b, nullptr, 16), spawned++), ig_idle(2);
        else if (w == "wait") s >> a, pass((int)(std::stof(a) * 30.f) + 1);
        else if (w == "log") std::printf("== %.2f %s\n", (double)s_clock, l.c_str());
        else if (w == "av") {
            s >> a;
            std::printf("AV %s", a.c_str());
            while (s >> b) std::printf(" %s=%.4f", b.c_str(), (double)av(who(a), (int)std::stoul(b, nullptr, 16)));
            std::printf("\n");
        } else if (w == "watch") {
            Watched x;
            s >> x.name;
            while (s >> b) x.ids.push_back((int)std::stoul(b, nullptr, 16));
            s_watch.push_back(x);
        } else if (w == "track") s >> a, s_track = who(a);
        else if (w == "unwatch") s_watch.clear();
        else if (w == "lev") {
            s >> a;
            OskQuestActorStats st{};
            const u32 r = who(a);
            const OskCombatant *k = osk_combatant_get(r);
            OskActorState as{};
            osk_actors_get_loaded(r, &as);
            osk_quest_actor_stats(ig_qs(), r, as.npc_id, &st);
            std::printf("LEV %s level %d base %08x right %08x shield %.0f ar %.4f hidden %.4f", a.c_str(), (int)st.level, (unsigned)st.npc, (unsigned)osk_app_test_weapon(r),
                        k ? (double)k->def.shield_base_ar : -1., k ? (double)k->def.armor_rating : (double)av(r, 0x27), k ? 0.03 * k->def.armor_pieces : -1.);
            if (k) std::printf(" held %d pace %.2f dmg %.4f skill %.0f reach %.1f health %.1f/%.1f mag %.1f sta %.1f", k->held, (double)k->atk_pace, (double)k->attack.weapon_damage, (double)k->attack.skill, (double)k->reach, (double)k->av.cur[0], (double)k->av.base[0], (double)k->av.base[1], (double)k->av.base[2]);
            std::printf("\n");
        } else if (w == "atks") {
            s >> a;
            if (const OskCombatant *k = osk_combatant_get(who(a)))
                for (u32 i = 0; i < k->atk.n; i++) std::printf("ATK %s %08x kind %d dmg %.2f stagger %.2f stamina %.2f chance %.2f spell %x\n", a.c_str(), (unsigned)k->atk.a[i].event, k->atk.a[i].kind, (double)k->atk.a[i].damage, (double)k->atk.a[i].stagger, (double)k->atk.a[i].stamina, (double)k->atk.a[i].chance, (unsigned)k->atk.a[i].spell);
        } else if (w == "hit" || w == "hitl") {
            int n = 1;
            std::string e, tag;
            s >> a >> b >> e >> n >> tag;
            for (int i = 0; i < n; i++) std::printf("HIT %s %s %s %s: %.4f\n", tag.c_str(), a.c_str(), b.c_str(), e.c_str(), (double)osk_app_test_blow(who(a), who(b), e.c_str(), w == "hitl"));
        }
    }
    std::fflush(stdout);
}


/* ---- what was measured in the original (its own functions and its fights, skills at 50 where nothing else is said) */
static bool near_to(f32 a, f32 b) { return std::fabs(a - b) <= 0.01f * std::fabs(b) + 0.02f; }
/* What a blow of the player's comes to before armour. */
static f32 bare_blow(u32 at, const char *event, int left = 0) {
    const OskCombatant *k = osk_combatant_get(at);
    if (!k) return -1.f;
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    return osk_app_test_blow(IG_PLAYER, at, event, left) / (1.f - osk_combat_armor_reduction(k->def.armor_rating, k->def.armor_pieces, &g));
}
static u32 foe(u32 base, f32 off) {
    const IgV3 me = ig_player();
    const f32 p[3] = {me.x, me.y + off, me.z + 20.f};
    const u32 r = osk_quest_spawn(ig_qs(), base, p, 3.14f, 0);
    ig_idle(2);
    return r;
}
static void bare_hands() {
    OskInventory *bag = osk_inv_player();
    for (int again = 0; again < 3; again++)
        for (u32 i = 0; i < bag->n; i++)
            if (osk_inv_is_equipped(bag->s[i].form)) osk_inv_equip(bag->s[i].form, 0);
    ig_idle(3);
}
static void blows() {
    enum { DAGGER = 0x1397e, SWORD = 0x12eb7, GREATSWORD = 0x1359d, BATTLEAXE = 0x13980, EBONY_AXE = 0x139ab };
    static const struct { const char *first; u32 weapon; f32 light, power; } k[] = {
        {"player.setav onehanded 15", SWORD, 7.525f, 15.05f}, {"player.setav onehanded 100", SWORD, 10.5f, 21.f}, {"player.setav onehanded 50", SWORD, 8.75f, 17.5f},
        {"", DAGGER, 5.f, 10.f}, {"player.setav twohanded 50", BATTLEAXE, 20.f, 40.f}, {"", 0, 4.f, 8.f},
        {"sneak", DAGGER, 15.f, 30.f}, {"", SWORD, 26.25f, 52.5f}, {"", GREATSWORD, 37.5f, 75.f}, {"", 0, 8.f, 16.f},
        {"player.addperk 00058210", DAGGER, 30.f, 60.f}, {"", SWORD, 52.5f, 105.f}, {"", GREATSWORD, 37.5f, 75.f}, /* Backstab */
        {"player.addperk 00058211", DAGGER, 75.f, 150.f}, {"", SWORD, 52.5f, 105.f}}; /* Assassin's Blade */
    for (const u32 w : {DAGGER, SWORD, GREATSWORD, BATTLEAXE}) osk_inv_add(osk_inv_player(), w, 1, 0);
    ig_console("tdetect"), ig_console("tai");
    const u32 b = foe(0x1bcd8, 120.f);
    ig_idle(60);
    for (const auto &c : k) {
        if (!std::strcmp(c.first, "sneak")) ig_press(OSK_BTN_DOWN, 20);
        else if (*c.first) ig_console(c.first);
        bare_hands();
        if (c.weapon) osk_inv_equip(c.weapon, 1);
        ig_idle(3);
        const f32 light = bare_blow(b, "attackStart"), power = bare_blow(b, "attackPowerStartForward");
        char say[160];
        std::snprintf(say, sizeof say, "a blow with %06x%s%s takes %.3f, a power attack %.3f (the original: %.3f, %.3f)", (unsigned)c.weapon, *c.first ? " after " : "", c.first, (double)light, (double)power, (double)c.light, (double)c.power);
        IG_CHECK(near_to(light, c.light) && near_to(power, c.power), "%s", say);
    }
    bare_hands(), osk_inv_add(osk_inv_player(), EBONY_AXE, 1, 0);
    osk_inv_equip_hand(SWORD, 0, 1), osk_inv_equip_hand(EBONY_AXE, 1, 1), ig_press(OSK_BTN_DOWN, 20), ig_idle(3);
    const f32 left = bare_blow(b, "attackStart", 1), both = bare_blow(b, "attackPowerStartDualWield", 1);
    char say[160];
    std::snprintf(say, sizeof say, "an ebony axe in the left hand takes %.3f, its blow of a power attack with both the iron sword's: %.3f (the original: 18.750, 13.125)", (double)left, (double)both);
    IG_CHECK((near_to(left, 18.75f) || near_to(left, 17.5f)) && near_to(both, 13.125f), "%s", say); // (the Special Edition took one off that axe: 14)
    ig_console("tdetect"), ig_console("tai"), ig_console("killall"), ig_idle(5);
}
static void ig_console_on(u32 ref, const char *cmd) {
    char l[120];
    std::snprintf(l, sizeof l, "%08x.%s", (unsigned)ref, cmd), ig_console(l);
}
/* Armour put on protects at once, with the same weapon in hand too. */
static void armour_of_others() {
    const u32 b = foe(0x1bcd8, 1200.f);
    ig_idle(60);
    const OskCombatant *c = osk_combatant_get(b);
    const f32 had = c ? c->def.armor_rating : 0.f;
    ig_console_on(b, "additem 0001396b 1"), ig_console_on(b, "equipitem 0001396b"), ig_idle(60);
    c = osk_combatant_get(b);
    IG_CHECK(c && c->def.armor_rating > had + 20.f, "a bandit who puts on a Daedric cuirass: armour %.0f, before %.0f", c ? (double)c->def.armor_rating : 0., (double)had);
    ig_console("killall"), ig_idle(5);
}
/* The damage at the bottom of the inventory, One-Handed, Two-Handed and Archery at 15. */
static void inventory_figures() {
    static const struct { const char *what; u32 right, left, ammo; f32 is; } k[] = {{"nothing", 0, 0, 0, 0.f}, {"an iron sword", 0x12eb7, 0, 0, 8.f}, {"an iron sword and an iron dagger", 0x12eb7, 0x1397e, 0, 12.f},
        {"an iron battleaxe", 0x13980, 0, 0, 17.f}, {"a hunting bow and iron arrows", 0x13985, 0, 0x1397d, 16.f}, {"a hunting bow and ebony arrows", 0x13985, 0, 0x139bf, 28.f}};
    for (const char *s : {"onehanded", "twohanded", "marksman"}) ig_console((std::string("player.setav ") + s + " 15").c_str());
    for (const auto &c : k) {
        bare_hands();
        for (const u32 f : {c.right, c.left, c.ammo}) if (f) osk_inv_add(osk_inv_player(), f, 1, 0);
        if (c.ammo) osk_inv_equip(c.ammo, 1);
        if (c.right) osk_inv_equip_hand(c.right, 0, 1);
        if (c.left) osk_inv_equip_hand(c.left, 1, 1);
        ig_idle(3);
        osk_ui_open(OSK_UI_INVENTORY), osk_app_pause(1);
        const bool up = ig_menu_up(OSK_UI_INVENTORY);
        const f32 is = osk_ui_worn_damage();
        ig_menus_close(), ig_idle(3);
        IG_CHECK(up && is == c.is, "with %s the inventory says damage %.0f (the original: %.0f)", c.what, (double)is, (double)c.is);
    }
    bare_hands();
}
/* A bear under the player's spells: all it loses until they have run out, health, magicka and stamina. */
static void spells() {
    static const struct { const char *name; u32 spell; f32 takes[3]; } k[] = {{"Firebolt", 0x12fd0, {27.44f, 0.f, 0.f}}, {"Ice Spike", 0x2b96c, {25.f, 0.f, 25.f}},
        {"Lightning Bolt", 0x2dd29, {25.f, 12.5f, 0.f}}, {"Thunderbolt", 0x10f7ee, {60.f, 30.f, 0.f}}, {"Fireball", 0x1c789, {47.9f, 0.f, 0.f}}};
    ig_console("tdetect"), ig_console("tai"), ig_console("player.setav destruction 15"), ig_console("player.setav magicka 100000");
    const u32 bear = foe(0x23a8a, 250.f);
    ig_idle(60);
    for (const char *c : {"setav health 100000", "setav magicka 100000", "setav stamina 100000", "setav healrate 0", "setav magickarate 0", "setav staminarate 0"}) ig_console_on(bear, c);
    for (const auto &c : k) {
        f32 was[3], is[3];
        for (int i = 0; i < 3; i++) was[i] = av(bear, 24 + i);
        cast_at(bear, c.spell), ig_idle(90);
        for (int i = 0; i < 3; i++) is[i] = was[i] - av(bear, 24 + i);
        IG_CHECK(near_to(is[0], c.takes[0]) && near_to(is[1], c.takes[1]) && near_to(is[2], c.takes[2]), "%s takes %.2f, %.2f and %.2f of a bear (the original: %.2f, %.2f, %.2f)", c.name, (double)is[0], (double)is[1],
                 (double)is[2], (double)c.takes[0], (double)c.takes[1], (double)c.takes[2]);
    }
    app_magic_equip_spell(1, 0), ig_console("tdetect"), ig_console("tai"), ig_console("killall"), ig_idle(5);
}
/* What mends while it fights, and what the robes do for a warlock. */
static void mending() {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    ig_console("tdetect"), ig_console("tcai"); /* (nobody casts a skin of oak on himself) */
    const u32 troll = foe(0x23aba, 600.f), mage = foe(0x45c69, -600.f), bandit = foe(0x1bcd8, 800.f);
    ig_idle(60);
    const OskCombatant *t = osk_combatant_get(troll), *m = osk_combatant_get(mage), *b = osk_combatant_get(bandit);
    IG_CHECK(t && m && b, "a troll, a warlock and a bandit");
    if (!t || !m || !b) return;
    const f32 heals = osk_av_regen_per_sec(&t->av, 0, 1, &g) / t->av.base[0];
    IG_CHECK(near_to(heals, 0.02f), "a troll in a fight mends %.4f of its health a second (the original: 0.0200)", (double)heals);
    const f32 back = osk_av_regen_per_sec(&m->av, 1, 0, &g) / m->av.base[1];
    IG_CHECK(near_to(back, 0.045f), "a warlock's magicka comes back at %.4f of it a second in his robes (the original: 0.0450)", (double)back);
    IG_CHECK(osk_av_regen_per_sec(&b->av, 0, 0, &g) == 0.f && near_to(osk_av_regen_per_sec(&b->av, 2, 1, &g) / b->av.base[2], 0.0175f), "a bandit stays hurt; stamina %.4f in a fight (the original: 0, 0.0175)",
             (double)(osk_av_regen_per_sec(&b->av, 2, 1, &g) / b->av.base[2]));
    /* out of a save they are as they were: what their abilities and clothes give counts once */
    const u32 bug = foe(0xa5600, 1000.f);
    ig_idle(60);
    const u32 who4[4] = {troll, mage, bandit, bug};
    f32 was[4][5], is[4][5];
    const auto look = [&](f32 v[4][5]) {
        for (int i = 0; i < 4; i++) {
            const OskCombatant *c = osk_combatant_get(who4[i]);
            v[i][0] = c ? c->def.armor_rating : -1.f, v[i][1] = c ? osk_av_regen_per_sec(&c->av, 1, 0, &g) : -1.f, v[i][2] = c ? c->av.base[0] : -1.f;
            v[i][3] = c ? c->speed_mult : -1.f, v[i][4] = c ? osk_av_regen_per_sec(&c->av, 0, 1, &g) : -1.f;
        }
    };
    look(was);
    std::vector<u8> img = ig_save();
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK, "the save loads");
    ig_until(600, ig_arrived), ig_idle(90);
    ig_until(300, [&] { /* (each is looked up again as it comes near) */
        for (const u32 r : who4) { const OskCombatant *c = osk_combatant_get(r); if (!c || !(c->speed_mult > 0.f)) return false; }
        return true;
    });
    look(is);
    for (int i = 0; i < 4; i++)
        IG_CHECK(near_to(is[i][0], was[i][0]) && near_to(is[i][1], was[i][1]) && near_to(is[i][2], was[i][2]) && near_to(is[i][3], was[i][3]) && near_to(is[i][4], was[i][4]),
                 "loaded, %s has armour %.1f, %.2f magicka a second, health %.0f, pace %.0f, mends %.2f (before: %.1f, %.2f, %.0f, %.0f, %.2f)", i == 0 ? "the troll" : i == 1 ? "the warlock" : i == 2 ? "the bandit" : "a chaurus",
                 (double)is[i][0], (double)is[i][1], (double)is[i][2], (double)is[i][3], (double)is[i][4], (double)was[i][0], (double)was[i][1], (double)was[i][2], (double)was[i][3], (double)was[i][4]);
    ig_console("tdetect"), ig_console("tcai");
    ig_console("killall"), ig_idle(5);
}
/* A bear's blows (35, a power attack 52.5) against a guard, what gets through before the armour. Block 15. */
static void guards() {
    static const struct { const char *name; u32 right, left; f32 light, power; } k[] = {{"an iron shield", 0x12eb7, 0x12eb6, 0.501f, 0.671f}, {"an iron sword", 0x12eb7, 0, 0.7f, 0.802f},
        {"an iron dagger", 0x1397e, 0, 0.7f, 0.802f}, {"an iron warhammer", 0x13981, 0, 0.7f, 0.802f}};
    ig_console("player.setav block 15"), ig_console("player.setav stamina 100000");
    for (const u32 w : {0x12eb6u, 0x13981u}) osk_inv_add(osk_inv_player(), w, 1, 0);
    ig_console("tdetect"), ig_console("tai");
    const u32 bear = foe(0x23a8a, 130.f);
    for (const auto &g : k) {
        bare_hands(), osk_inv_equip(g.right, 1);
        if (g.left) osk_inv_equip(g.left, 1);
        f32 open[2], held[2];
        for (int i = 0; i < 2; i++) {
            const char *e = i ? "attackStart_ForwardPower" : "attackStart_Attack1";
            ig_idle(60), open[i] = osk_app_test_blow(bear, IG_PLAYER, e, 0);
            ig_idle(60), ig_press(OSK_BTN_R, 60);
            OskInput in{};
            in.buttons = in.pressed = OSK_BTN_L;
            ig_step(in), in.pressed = 0;
            for (int f = 0; f < 30; f++) ig_step(in);
            held[i] = osk_app_test_blow(bear, IG_PLAYER, e, 0);
        }
        IG_CHECK(near_to(held[0] / open[0], g.light) && near_to(held[1] / open[1], g.power), "blocked with %s %.3f of a bear's blow gets through, %.3f of a power attack (the original: %.3f, %.3f)", g.name,
                 (double)(held[0] / open[0]), (double)(held[1] / open[1]), (double)g.light, (double)g.power);
    }
    ig_console("tdetect"), ig_console("tai"), ig_console("killall"), ig_idle(5);
}
/* What they strike with, and how fast: a two-handed weapon goes at one and a half times its speed (fWeaponTwoHandedAnimationSpeedMult). */
static void arms_of_others() {
    static const struct { const char *name; u32 base, held; f32 pace, damage; } k[] = {{"a bandit with a mace (speed 0.8)", 0x1bcd8, OSK_HELD_1H, 0.8f, 9.f}, {"the same with an iron battleaxe (0.7)", 0x1bcd8, OSK_HELD_2H, 1.05f, 16.f},
        {"the same with an iron greatsword (0.7)", 0x1bcd8, OSK_HELD_GREATSWORD, 1.05f, 15.f}};
    static const u32 weapon[] = {0x13982, 0x13980, 0x1359d};
    const u32 b = foe(0x1bcd8, 1200.f);
    ig_idle(30), ig_console_on(b, "removeallitems"); /* (by chance he has an axe he likes better) */
    for (int i = 0; i < 3; i++) {
        char cmd[80];
        if (i) std::snprintf(cmd, sizeof cmd, "removeitem %08x 1", (unsigned)weapon[i - 1]), ig_console_on(b, cmd);
        std::snprintf(cmd, sizeof cmd, "additem %08x 1", (unsigned)weapon[i]), ig_console_on(b, cmd);
        std::snprintf(cmd, sizeof cmd, "equipitem %08x", (unsigned)weapon[i]), ig_console_on(b, cmd); /* (while it may still be changing to the one before) */
        ig_idle(90);
        const OskCombatant *c = osk_combatant_get(b);
        char say[160];
        std::snprintf(say, sizeof say, "%s: held %d, pace %.2f, damage %.0f", k[i].name, c ? c->held : -1, c ? (double)c->atk_pace : 0., c ? (double)c->attack.weapon_damage : 0.);
        IG_CHECK(c && c->held == k[i].held && near_to(c->atk_pace, k[i].pace) && near_to(c->attack.weapon_damage, k[i].damage), "%s", say);
    }
    ig_console("killall"), ig_idle(5);
}
/* Fights of half a minute: when their blows land on him, from how far off, how far off they go. */
struct Fight { int n; f32 least, farthest_blow, farthest; };
static Fight fight(u32 base, f32 seconds) {
    Fight f{0, 1e9f, 0.f, 0.f};
    const u32 r = foe(base, 300.f);
    f32 had = av(IG_PLAYER, 0x18), last = -1.f;
    int there = 0;
    for (int i = 0; i < (int)(seconds * 30.f); i++) {
        ig_step(OskInput{});
        const f32 h = av(IG_PLAYER, 0x18), t = (f32)i * IG_DT;
        IgV3 at;
        if (!ig_ref_or_actor(r, &at)) continue;
        const IgV3 me = ig_player();
        const f32 d = std::hypot(at.x - me.x, at.y - me.y);
        if (had - h > 0.3f) {
            there = 1, f.n++, f.farthest_blow = std::fmax(f.farthest_blow, d);
            if (last >= 0.f) f.least = std::fmin(f.least, t - last);
            last = t;
        }
        if (there) f.farthest = std::fmax(f.farthest, d);
        had = h;
    }
    ig_console("killall"), ig_idle(5);
    return f;
}
static void fights() {
    char say[200];
    ig_console("player.setlevel 20"), ig_console("player.setav healrate 0"), ig_console("player.setav health 1000000"), ig_idle(5);
    const IgV3 me = ig_player();
    const f32 away[3] = {me.x, me.y - 1000.f, me.z + 120.f}; /* (they do not fall back from who does not look) */
    osk_app_test_aim(away);
    const Fight b = fight(0x1bcd8, 30.f);
    std::snprintf(say, sizeof say, "a bandit strikes %d times in 30 s, as soon as %.2f s after the last, from as far as %.0f units (the original: 22, 1.10 or later with few exceptions, 178)", b.n, (double)b.least, (double)b.farthest_blow);
    IG_CHECK(b.n >= 11 && b.least >= 0.9f && b.least < 1.35f && b.farthest_blow > 140.f && b.farthest_blow < 190.f, "%s", say);
    const Fight w = fight(0x23abe, 30.f);
    std::snprintf(say, sizeof say, "a wolf strikes %d times in 30 s, from as far as %.0f units, and runs on to %.0f units off before it comes again (the original: 15, 265, 470 to 600)", w.n, (double)w.farthest_blow, (double)w.farthest);
    IG_CHECK(w.n >= 8 && w.farthest_blow > 130.f && w.farthest > 400.f && w.farthest < 800.f, "%s", say);
}

void ig_numbers(const std::string &data) { // 87
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_read_boxes(true);
    if (const char *list = std::getenv("OSK_NUMBERS")) { play(list), IG_CHECK(true, "played"); return; }
    blows(), guards(), armour_of_others(), spells(), mending(), inventory_figures(), arms_of_others(), fights();
}
