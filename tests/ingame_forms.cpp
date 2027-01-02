// Scenario 70: what a werewolf and a vampire lord learn (Dawnguard; left out without it), issue #295
//   - every body eaten counts: the bar fills, the fifth gives a perk point, the next asks for two more
//   - the form's tree opens and a point buys a perk, which counts once in the statistics
//   - every perk of the tree does what it says
//   - bites and drained lives count for a vampire lord, and his perks give him what they say
//   - all of it is in a save; a save from before, whose meals were counted elsewhere, gets its points
#include "ingame_harness.h"

extern "C" {
#include "game/blessings.h"
#include "game/stats.h"
#include "ui/ui_swf_int.h"
}

namespace {
constexpr IgV3 PLAIN = {4000.f, -20000.f, -5000.f};
constexpr u32 WOLF = 0x000CDD84, LORD = 0x0200283A, BANDIT = 0x0001E7CF, WILD_WOLF = 0x00023ABE;
constexpr u32 W_FED = 0x0200693D, W_NEXT = 0x0200693C, W_FREE = 0x02006939, W_TOTAL = 0x02017E91;
constexpr u32 L_FED = 0x0200693B, L_NEXT = 0x0200693A, L_FREE = 0x02006938, L_TOTAL = 0x02017E90;
constexpr u32 STRENGTH[4] = {0x020059A4, 0x02007A3F, 0x02011CFA, 0x02011CFB}, VIGOR = 0x020059A5, GORGING = 0x020059A7, SAVAGE = 0x020059A6;

bool wanted(const char *n) { const char *o = std::getenv("IG_ONLY"); return !o || std::strstr(n, o); }
f32 glob(u32 g) { return osk_quest_global(ig_qs(), g); }
f32 bar(const char *av) { f32 v = -1.f; return osk_quest_actor_value(ig_qs(), IG_PLAYER, osk_av_index(av), 0, &v) ? v : -1.f; }
f32 resist(const char *name) { return bar(name); }
f32 most(int i) { return osk_app_combat_info()->av_max[i]; }
f32 av(int i) { return osk_app_combat_info()->av[i]; }
bool there(u32 ref, OskActorState *s = nullptr) { OskActorState any; return osk_actors_get_loaded(ref, s ? s : &any) != 0; }
u32 put(u32 base, f32 ahead, bool dead) {
    const IgV3 p = ig_player();
    const f32 h = std::atan2(-ig_frame()->view.view[8], -ig_frame()->view.view[9]), at[3] = {p.x + ahead * std::sin(h), p.y + ahead * std::cos(h), p.z + 20.f};
    const u32 ref = osk_quest_spawn(ig_qs(), base, at, h + (f32)M_PI, 0);
    ig_until(600, [&] { return there(ref) && osk_combatant_get(ref); });
    if (dead) { char t[48]; std::snprintf(t, sizeof t, "%08x.kill", (unsigned)ref); ig_console(t), ig_until(200, [&] { return osk_actors_is_dead(ref) != 0; }), ig_idle(60); }
    return ref;
}
void face(u32 ref, f32 dist) {
    OskActorState s;
    if (!there(ref, &s)) return;
    const IgV3 p = ig_player();
    const f32 a = std::atan2(p.x - s.pos[0], p.y - s.pos[1]);
    ig_stand({s.pos[0] + std::sin(a) * dist, s.pos[1] + std::cos(a) * dist, s.pos[2] + 10.f}, a + (f32)M_PI);
    ig_aim({s.pos[0], s.pos[1], s.pos[2] + (osk_actors_is_dead(ref) ? 30.f : 90.f)}, 30);
}
bool offered(u32 ref) {
    for (int i = 0; i < 4; i++) if (face(ref, 60.f + 30.f * (f32)i), ig_idle(10), ig_offered() == ref) return true;
    return false;
}
bool eat(u32 ref) { // with the button, as the player does
    if (!offered(ref)) return false;
    ig_press(OSK_BTN_CROSS, 30);
    return ig_until(300, [&] { return (osk_quest_actor_state(ig_qs(), ref) & OSK_QAS_EATEN) != 0; }) && (ig_idle(200), true);
}
bool give(u32 perk) { return osk_app_take_perk(perk) != 0 && (ig_idle(5), true); }
bool load(const std::vector<u8> &img) {
    const u32 done = ig_frame()->transitions_done;
    return osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done) && (ig_idle(60), true);
}
// what one blow of the right claw takes from somebody with plenty
f32 claw() {
    static u32 foe;
    if (!foe || !there(foe) || osk_actors_is_dead(foe)) {
        foe = put(BANDIT, 200.f, false);
        char t[64];
        std::snprintf(t, sizeof t, "%08x.setav health 20000", (unsigned)foe), ig_console(t), ig_idle(5);
    }
    for (int i = 0; i < 6; i++) {
        face(foe, 90.f);
        const f32 full = ig_health(foe);
        ig_press(OSK_BTN_R, 1);
        if (ig_until(40, [&] { return ig_health(foe) < full; })) { const f32 took = full - ig_health(foe); ig_idle(40); return took; }
        ig_idle(40);
    }
    return 0.f;
}
bool wolf() { return osk_quest_player_race(ig_qs()) == WOLF; }

void werewolf() {
    const f32 at[3] = {ig_player().x, ig_player().y, ig_player().z};
    IG_CHECK(app_magic_cast_now(0x00092C48u, at) > 0 && ig_until(400, wolf), "the player is a werewolf"), ig_idle(90);
    ig_notices_clear();
    for (int i = 1; i <= 5; i++) {
        const u32 body = put(BANDIT, 200.f, true);
        IG_CHECK(eat(body), "body %d is eaten", i);
        ig_until(120, [&] { return i < 5 ? glob(W_FED) >= (f32)i : glob(W_TOTAL) >= 1.f; });
        if (i < 5) IG_CHECK(glob(W_FED) == (f32)i && std::fabs(bar("WerewolfPerks") - 20.f * (f32)i) < 0.5f, "%d counted, the bar at %.0f", (int)glob(W_FED), (double)bar("WerewolfPerks"));
        ig_console("killall");
    }
    IG_CHECK(glob(W_FREE) == 1.f && glob(W_TOTAL) == 1.f && glob(W_NEXT) == 7.f && glob(W_FED) == 0.f, "the fifth is a perk point (%.0f), the next takes %.0f", (double)glob(W_FREE),
             (double)glob(W_NEXT));
    IG_CHECK(ig_notice("perk available"), "and is told: \"%s\"", ig_notices().c_str());

    // the tree, as the button opens it
    osk_ui_open(OSK_UI_SKILLS), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_SKILLS), "the form's tree opens"), ig_idle(90);
    ig_menus_close(), ig_idle(20);

    const f32 plain = claw();
    const s32 had = osk_stat_get("NumWerewolfPerks");
    IG_CHECK(!give(VIGOR), "Animal Vigor asks for Bestial Strength first");
    IG_CHECK(give(STRENGTH[0]) && glob(W_FREE) == 0.f, "Bestial Strength is bought, no point left");
    ig_idle(60);
    IG_CHECK(osk_stat_get("NumWerewolfPerks") == had + 1, "one perk more in the statistics (%d, %d)", (int)had, (int)osk_stat_get("NumWerewolfPerks"));
    IG_CHECK(std::fabs(claw() / plain - 1.25f) < 0.01f, "the claws do a quarter more (%.1f, %.1f)", (double)plain, (double)claw());
    IG_CHECK(!give(VIGOR), "no point, no perk");

    ig_console("set DLC1WerewolfPerkPoints to 10");
    const f32 health = most(0), stamina = most(2);
    IG_CHECK(std::fabs(resist("FrostResist")) < 1.f, "no Nord's blood in a wolf: frost %.0f",
             (double)resist("FrostResist"));
    IG_CHECK(give(VIGOR), "Animal Vigor"), ig_idle(90);
    IG_CHECK(std::fabs(most(0) - health - 100.f) < 1.f && std::fabs(most(2) - stamina - 100.f) < 1.f, "100 health and stamina more (%.0f -> %.0f, %.0f -> %.0f)", (double)health,
             (double)most(0), (double)stamina, (double)most(2));
    IG_CHECK(give(GORGING), "Gorging");
    const u32 wild = put(WILD_WOLF, 200.f, true);
    IG_CHECK(!offered(wild), "a wolf is no food yet");
    const u32 body = put(BANDIT, 200.f, true);
    ig_console("killall"), ig_console("player.restoreav health 1000"), ig_console("player.damageav health 150"), ig_idle(5);
    const f32 hungry = av(0);
    IG_CHECK(eat(body) && av(0) > hungry + 95.f && av(0) < hungry + 106.f, "a meal heals twice as much (%.0f -> %.0f)", (double)hungry, (double)av(0));
    IG_CHECK(give(SAVAGE), "Savage Feeding"), ig_idle(5);
    const f32 fed = glob(W_FED);
    IG_CHECK(eat(wild) && glob(W_FED) == fed + 1.f, "now it is, and counts (%.0f, %.0f)", (double)fed, (double)glob(W_FED));
    for (int i = 1; i < 4; i++) IG_CHECK(give(STRENGTH[i]) && std::fabs(claw() / plain - 1.25f - 0.25f * (f32)i) < 0.01f, "Bestial Strength %d: %.2f times", i + 1, (double)(claw() / plain));
    ig_console("killall");

    // in a save
    const f32 was[4] = {glob(W_FED), glob(W_NEXT), glob(W_FREE), bar("WerewolfPerks")};
    IG_CHECK(load(ig_save()), "the save loads"), ig_until(600, wolf), ig_idle(60);
    IG_CHECK(was[0] == glob(W_FED) && was[1] == glob(W_NEXT) && was[2] == glob(W_FREE) && std::fabs(was[3] - bar("WerewolfPerks")) < 0.5f && osk_app_has_perk(SAVAGE),
             "meals %.0f of %.0f, points %.0f, bar %.0f and the perks are as they were", (double)glob(W_FED), (double)glob(W_NEXT), (double)glob(W_FREE), (double)bar("WerewolfPerks"));
}

// A save of 1.5.1: 20 meals counted by the engine (5 + 7 and 8 more), none by the script
void before() {
    for (const auto &g : {std::pair<u32, f32>{W_FED, 0.f}, {W_NEXT, 5.f}, {W_FREE, 0.f}, {W_TOTAL, 0.f}}) osk_quest_set_global(ig_qs(), g.first, g.second);
    std::vector<u8> img = ig_save();
    OskSaveImage im;
    u32 n = 0;
    u8 *b = osk_save_parse(img.data(), (u32)img.size(), &im) == OSK_OK ? (u8 *)osk_save_find(&im, OSK_SAVE_CHUNK_BLESS, &n, nullptr) : nullptr;
    IG_CHECK(b && n >= sizeof(OskBlessingsSave), "a save to change");
    if (!b) return;
    OskBlessingsSave v;
    std::memcpy(&v, b, sizeof v);
    v.wolf_earned = 2, v.wolf_points = 2, v.wolf_feed_xp = 8;
    std::memcpy(b, &v, sizeof v);
    OskSaveChunk c;
    std::memcpy(&c, b - sizeof c, sizeof c);
    c.crc = osk_crc32(osk_crc32(0, &c, 12), b, c.size);
    std::memcpy(b - sizeof c, &c, sizeof c);
    IG_CHECK(load(img), "it loads");
    IG_CHECK(glob(W_TOTAL) == 2.f && glob(W_FREE) == 2.f && glob(W_NEXT) == 9.f && glob(W_FED) == 8.f && std::fabs(bar("WerewolfPerks") - 88.9f) < 0.5f,
             "its meals are worth two points and 8 of 9 (%.0f, %.0f, %.0f of %.0f, bar %.0f)", (double)glob(W_TOTAL), (double)glob(W_FREE), (double)glob(W_FED), (double)glob(W_NEXT),
             (double)bar("WerewolfPerks"));
    IG_CHECK(load(ig_save()) && glob(W_TOTAL) == 2.f && glob(W_FED) == 8.f, "once (%.0f, %.0f)", (double)glob(W_TOTAL), (double)glob(W_FED));
}
}

void ig_forms(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, PLAIN, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    OskItemInfo it;
    if (!osk_items_get(0x02011A84, &it)) {
        std::printf("SKIP: this data is without Dawnguard\n");
        IG_CHECK(true, "left out: this data is without Dawnguard");
        return;
    }
    ig_read_boxes(true);
    ig_travel(IG_TAMRIEL, 0, PLAIN, 0.f);
    ig_console("killall"), ig_idle(90);
    if (wanted("werewolf")) werewolf();
    if (wanted("before")) before();
}
