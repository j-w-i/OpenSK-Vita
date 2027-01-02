// Scenario 71: what a werewolf and a vampire lord learn (Dawnguard; left out without it), issue #295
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
void face(u32 ref, f32 dist, f32 round = 0.f) {
    OskActorState s;
    if (!there(ref, &s)) return;
    const IgV3 p = ig_player();
    const f32 a = std::atan2(p.x - s.pos[0], p.y - s.pos[1]) + round;
    ig_stand({s.pos[0] + std::sin(a) * dist, s.pos[1] + std::cos(a) * dist, s.pos[2] + 10.f}, a + (f32)M_PI);
    ig_aim({s.pos[0], s.pos[1], s.pos[2] + (osk_actors_is_dead(ref) ? 30.f : 90.f)}, 30);
}
bool offered(u32 ref) { // (another body may lie before it, or it may still be falling: from every side)
    u32 got = 0;
    for (int i = 0; i < 16; i++) if (face(ref, 60.f + 30.f * (f32)(i % 4), i % 4 || !i ? 0.f : (f32)M_PI / 2.f), ig_idle(10), (got = ig_offered()) == ref) return true;
    std::printf("        %08x is not offered, last was %08x\n", (unsigned)ref, (unsigned)got);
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
    ig_console("player.restoreav health 1000");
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
    ig_console("killall"), ig_console("player.restoreav health 1000"); // (it may be a mage with a familiar, and the two would have him dead before the meal)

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

// The howls, without and with the perks that strengthen them (the first word; its record has no recovery time)
int pack(u32 base) {
    int n = 0;
    for (const OskActorState &a : ig_actors()) n += a.ref_id >> 24 == 0xFFu && osk_quest_ref_base(ig_qs(), a.ref_id) == base && !osk_actors_is_dead(a.ref_id);
    return n;
}
void howl(u32 shout, u32 word) { // as the script gives it to him at the change
    osk_quest_set_word_state(ig_qs(), word, OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED);
    osk_quest_object_equipped(ig_qs(), IG_PLAYER, shout, 0, 1), ig_idle(20);
    ig_hold(OSK_BTN_EXT_R2, 6), ig_idle(120);
}
void howls() {
    constexpr u32 FEAR = 0x000CF790, PACK = 0x000CF79B, SCENT = 0x000CE218, TERROR = 0x020059A8, PREDATOR = 0x020059A9, ICE = 0x020059AA, MOON = 0x020059AB;
    const f32 at[3] = {ig_player().x, ig_player().y, ig_player().z};
    if (!wolf()) app_magic_cast_now(0x00092C48u, at), ig_until(400, wolf), ig_idle(90);
    IG_CHECK(wolf(), "a werewolf");
    ig_console("killall"), ig_console("tgm"), ig_console("set DLC1WerewolfPerkPoints to 10");
    if (!osk_app_has_perk(STRENGTH[0])) IG_CHECK(give(STRENGTH[0]), "Bestial Strength");

    const u32 foe = put(0x00039D21, 250.f, false); // EncBandit06Melee1HNordM
    face(foe, 200.f);
    howl(FEAR, 0x000CF78E);
    IG_CHECK(!app_magic_actor_has_effect(foe, 0x000CF796) && !app_magic_actor_has_effect(foe, 0x02015FD2), "one of level 25 does not fear the howl");
    IG_CHECK(give(TERROR), "Totem of Terror");
    for (int i = 0; i < 6 && !app_magic_actor_has_effect(foe, 0x02015FD2); i++) face(foe, 200.f), howl(FEAR, 0x000CF78E); // (a heavy blow cuts a howl short)
    IG_CHECK(app_magic_actor_has_effect(foe, 0x02015FD2) != 0, "with the Totem of Terror he does");

    howl(SCENT, 0x000CE219);
    IG_CHECK(app_magic_actor_has_effect(foe, 0x000CF789) != 0, "the scent of blood");
    IG_CHECK(give(PREDATOR), "Totem of the Predator");
    ig_idle(1900);
    int calm = 0, fights = 0, seeks = 0;
    for (int i = 0; i < 6 && !(calm + fights + seeks); i++) { // (by then it may stand behind him, and a heavy blow cuts the howl short)
        face(foe, 200.f), howl(SCENT, 0x000CE219);
        calm = app_magic_actor_has_effect(foe, 0x0200BA51), fights = app_magic_actor_has_effect(foe, 0x02018C53), seeks = app_magic_actor_has_effect(foe, 0x02018C56);
    }
    IG_CHECK(!app_magic_actor_has_effect(foe, 0x000CF789) && calm + fights + seeks == 1, "with the Totem of the Predator it tells what he is at (calm %d, fights %d, searches %d)", calm, fights, seeks);
    ig_console("killall");

    static const struct { u32 perk, base; const char *what; } k[] = {{0, 0x000CF79E, "wolves"}, {ICE, 0x02008A6C, "ice wolves"}, {MOON, 0x02008A6D, "werewolves"}};
    for (const auto &r : k) {
        if (r.perk) IG_CHECK(give(r.perk), "the totem for %s", r.what), ig_idle(1900); // (this one waits 60 s)
        howl(PACK, 0x000CF78F);
        IG_CHECK(ig_until(300, [&] { return pack(r.base) == 2; }), "two %s come (%d)", r.what, pack(r.base));
        IG_CHECK(pack(0x000CF79E) + pack(0x02008A6C) + pack(0x02008A6D) == 2, "and no others"), ig_console("killall"), ig_idle(60);
    }
    ig_console("tgm");
}

// The vampire lord
constexpr u32 GRAVE = 0x02005998, HEALING = 0x02005994, WILL = 0x02005995, TALONS = 0x02005996, CLOAK = 0x02005997, GRIP = 0x0200599A, GARGOYLE = 0x02016908, CURSE = 0x02008A70,
              DETECT = 0x0200599B, MIST = 0x0200599C, REFLEXES = 0x0200599E;
constexpr u32 DOWN = 0x0040; // the d-pad: up into the air and down again
bool is_lord() { return osk_quest_player_race(ig_qs()) == LORD; }
bool in_air() { return osk_quest_global(ig_qs(), 0x02015FC8) > 1.5f; }
bool air(bool up) {
    for (int i = 0; i < 4 && in_air() != up; i++) ig_press(DOWN, 1), ig_until(300, [&] { return in_air() == up; });
    ig_idle(150);
    return in_air() == up;
}
void level_with(u32 ref, f32 dist) { // in front of it or wherever the ground beside it is level: those two must stand so for a bite
    for (int k = 0; k < 8; k++) {
        OskActorState s;
        if (!there(ref, &s)) return;
        const f32 a = s.heading + (f32)((k + 1) / 2) * (k & 1 ? 0.7f : -0.7f);
        ig_stand({s.pos[0] + std::sin(a) * dist, s.pos[1] + std::cos(a) * dist, s.pos[2] + 10.f}, a + (f32)M_PI), ig_idle(15);
        if (there(ref, &s) && std::fabs(s.pos[2] - ig_player().z) < 18.f) break;
    }
    OskActorState s;
    if (there(ref, &s)) ig_aim({s.pos[0], s.pos[1], s.pos[2] + 90.f}, 30);
}
bool bite() { // a power attack at one who would die of it
    const u32 who = put(BANDIT, 200.f, false);
    char t[64];
    std::snprintf(t, sizeof t, "%08x.setav health 5", (unsigned)who), ig_console(t);
    for (int i = 0; i < 6 && !osk_actors_is_dead(who); i++) { // (held still while he steps up to it: a mage backs away, and a blow from afar is no bite)
        ig_console("tai"), level_with(who, 80.f), ig_console("tai");
        ig_hold(OSK_BTN_R, 25), ig_until(150, [&] { return osk_actors_is_dead(who) != 0; });
    }
    ig_idle(150);
    return osk_actors_is_dead(who) != 0;
}
bool drain() { // from the air, until one dies of it
    const u32 who = put(BANDIT, 400.f, false);
    char t[64];
    std::snprintf(t, sizeof t, "%08x.setav health 15", (unsigned)who), ig_console(t);
    for (int i = 0; i < 8 && !osk_actors_is_dead(who); i++) face(who, 300.f), ig_hold(OSK_BTN_R, 40), ig_until(60, [&] { return osk_actors_is_dead(who) != 0; });
    ig_idle(120);
    return osk_actors_is_dead(who) != 0;
}
void grip() { // Vampiric Grip: seizes who is in the crosshair, draws him in; let go he is thrown away
    const u32 foe = put(0x00039D21, 500.f, false);
    const auto dist = [&] { f32 p[3], h; return osk_actors_position(foe, p, &h) ? std::hypot(p[0] - ig_player().x, p[1] - ig_player().y) : -1.f; };
    const auto life = [&] { const OskCombatant *c = osk_combatant_get(foe); return c ? c->av.cur[0] : -1.f; };
    const auto hold = [&](int frames) {
        OskInput in{};
        in.buttons = OSK_BTN_L;
        for (int i = 0; i < frames; i++) ig_step(in);
    };
    app_magic_hold(0x020038B7, OSK_APP_HAND_LEFT, 1), ig_console("tai"), ig_idle(20), face(foe, 500.f); // (he waits for it)
    const f32 far_off = dist(), had = life();
    OskInput in{};
    in.buttons = in.pressed = OSK_BTN_L, ig_step(in);
    hold(60), ig_console("tai"), hold(10);
    IG_CHECK(app_magic_actor_has_effect(IG_PLAYER, 0x02007EBD) != 0 && osk_actors_is_getting_up(foe), "the Grip has him");
    hold(300);
    IG_CHECK(std::fabs(dist() - 120.f) < 60.f && far_off > 400.f, "he is drawn in (%.0f -> %.0f)", (double)far_off, (double)dist());
    IG_CHECK(std::fabs(life() - had) < 1.f, "and not hurt by it (%.0f -> %.0f)", (double)had, (double)life());
    const f32 held = dist();
    ig_idle(90);
    IG_CHECK(!app_magic_actor_has_effect(IG_PLAYER, 0x02007EBD) && dist() > held + 150.f, "let go he flies away (%.0f -> %.0f)", (double)held, (double)dist());
    IG_CHECK(ig_until(900, [&] { return !osk_actors_is_getting_up(foe); }), "and gets up again");
    ig_console("killall"), ig_idle(60);
}
void lord() {
    const f32 person[3] = {most(0), most(1), most(2)};
    osk_app_test_cast(IG_PLAYER, 0x0200283B);
    IG_CHECK(ig_until(1200, is_lord), "the player is a vampire lord"), ig_idle(300);
    ig_console("tgm"), ig_notices_clear();
    ig_note("a person %.0f %.0f %.0f, a lord %.0f %.0f %.0f, in the air %d", (double)person[0], (double)person[1], (double)person[2], (double)most(0), (double)most(1), (double)most(2), in_air());
    IG_CHECK(air(false), "on the ground");
    for (int i = 1; i <= 2; i++) {
        IG_CHECK(bite(), "one dies of the bite");
        ig_until(60, [&] { return glob(L_FED) >= (f32)i; });
        IG_CHECK(glob(L_FED) == (f32)i && std::fabs(bar("VampirePerks") - 20.f * (f32)i) < 0.5f, "%d counted, the bar at %.0f", (int)glob(L_FED), (double)bar("VampirePerks"));
    }
    IG_CHECK(air(true), "in the air");
    for (int i = 3; i <= 5; i++) {
        IG_CHECK(drain(), "one dies of the drain");
        ig_until(60, [&] { return i < 5 ? glob(L_FED) >= (f32)i : glob(L_TOTAL) >= 1.f; });
        if (i < 5) IG_CHECK(glob(L_FED) == (f32)i && std::fabs(bar("VampirePerks") - 20.f * (f32)i) < 0.5f, "%d counted, the bar at %.0f", (int)glob(L_FED), (double)bar("VampirePerks"));
    }
    IG_CHECK(glob(L_FREE) == 1.f && glob(L_TOTAL) == 1.f && glob(L_NEXT) == 7.f && glob(L_FED) == 0.f, "the fifth is a perk point (%.0f), the next takes %.0f", (double)glob(L_FREE),
             (double)glob(L_NEXT));
    IG_CHECK(ig_notice("perk available"), "and is told: \"%s\"", ig_notices().c_str());
    ig_console("killall");

    osk_ui_open(OSK_UI_SKILLS), osk_app_pause(1);
    IG_CHECK(ig_menu_up(OSK_UI_SKILLS), "the form's tree opens"), ig_idle(90);
    ig_menus_close(), ig_idle(20);

    const f32 was[3] = {most(0), most(1), most(2)};
    IG_CHECK(!give(GRIP), "Vampiric Grip asks for Power of the Grave first");
    IG_CHECK(give(GRAVE) && glob(L_FREE) == 0.f, "Power of the Grave is bought, no point left"), ig_idle(90);
    for (int i = 0; i < 3; i++) IG_CHECK(std::fabs(most(i) - was[i] - 50.f) < 1.f, "50 more of each (%.0f -> %.0f)", (double)was[i], (double)most(i));
    ig_console("set DLC1VampirePerkPoints to 20");

    // what is learnt is there after the next flight
    static const struct { u32 perk, spell; const char *what; } k[] = {{DETECT, 0x020038B8, "Detect All Creatures"}, {MIST, 0x020038BA, "Mist Form"}, {REFLEXES, 0x020038BC, "Supernatural Reflexes"},
        {GRIP, 0x020038B7, "Vampiric Grip"}, {GARGOYLE, 0x02016909, "Summon Gargoyle"}, {CURSE, 0x02008A6F, "Corpse Curse"}};
    for (const auto &r : k) IG_CHECK(!app_magic_knows(r.spell) && give(r.perk), "%s", r.what);
    IG_CHECK(give(HEALING) && give(WILL) && give(TALONS) && give(CLOAK), "Blood Healing, Unearthly Will, Poison Talons, Night Cloak");
    IG_CHECK(air(false) && air(true), "down and up");
    for (const auto &r : k) IG_CHECK(app_magic_knows(r.spell), "%s is known", r.what);
    IG_CHECK(app_magic_has_ability(0x020126B8), "so is the Night Cloak");

    // the night powers and the blood magic, at two thirds of the price (magicka stays as it is between: it is measured at once)
    static const struct { u32 spell, effect; f32 cost; bool hand, at_foe; const char *what; } c[] = {{0x020038B8, 0x02010A80, 5.f, false, false, "Detect All Creatures"},
        {0x020038BC, 0x0201A30D, 75.f, false, false, "Supernatural Reflexes"}, {0x020038BA, 0x0201A321, 50.f, false, false, "Mist Form"},
        {0x02008A6F, 0x0200D3C0, 100.f, true, true, "Corpse Curse"}, {0x02016909, 0x02016906, 50.f, true, false, "Summon Gargoyle"}};
    ig_console("tgm");
    for (const auto &r : c) {
        const u32 near = r.at_foe ? put(BANDIT, 350.f, false) : 0;
        if (near) { char t[64]; std::snprintf(t, sizeof t, "%08x.setav health 500", (unsigned)near), ig_console(t); }
        ig_console("player.restoreav magicka 1000"), ig_console("player.restoreav health 1000"), ig_idle(60), app_magic_hold(r.spell, r.hand ? OSK_APP_HAND_LEFT : OSK_APP_HAND_VOICE, 1), ig_idle(20);
        if (near) ig_console("tai"), face(near, 300.f); // (he stands still for it)
        else if (r.spell == 0x02016909) ig_aim({ig_player().x + 200.f, ig_player().y, ig_player().z}, 30); // he is set on the ground
        f32 was_mp = av(1), paid = 0.f; // (it comes back in between)
        bool on = false;
        OskInput in{};
        in.buttons = r.hand ? OSK_BTN_L : OSK_BTN_EXT_R2;
        for (int i = 0; i < 60 && !on; i++) {
            in.pressed = i ? 0 : in.buttons;
            if (i >= 45 && r.cost > 0.f) in.buttons = 0;
            ig_step(in), paid = std::max(paid, was_mp - av(1)), was_mp = av(1);
            on = r.spell == 0x02016909 ? pack(0x02016907) == 1 : app_magic_actor_has_effect(r.at_foe ? near : IG_PLAYER, r.effect) != 0;
        }
        if (near) ig_console("tai");
        if (!on && r.spell == 0x02016909) on = ig_until(300, [] { return pack(0x02016907) == 1; });
        for (int side = 1; near && !on && side < 4; side++) { // (something stands in between, a rock or somebody of an encounter: from another side)
            OskActorState a{};
            if (!osk_actors_get(near, &a)) break;
            const f32 h = std::atan2(ig_player().x - a.pos[0], ig_player().y - a.pos[1]) + 1.57f;
            ig_console("tai"), ig_console("player.restoreav magicka 1000");
            ig_stand({a.pos[0] + 200.f * std::sin(h), a.pos[1] + 200.f * std::cos(h), a.pos[2] + 10.f}, h + (f32)M_PI), face(near, 200.f);
            for (int i = 0; i < 90 && !on; i++) in.pressed = i ? 0 : OSK_BTN_L, in.buttons = i < 45 ? OSK_BTN_L : 0, ig_step(in), on = app_magic_actor_has_effect(near, r.effect) != 0;
            ig_console("tai");
            ig_note("%s from side %d: %d", r.what, side, on);
        }
        IG_CHECK(on, "%s does its work", r.what);
        if (r.cost > 0.f) IG_CHECK(std::fabs(paid - r.cost * 0.67f) < 1.f, "%s costs a third less (%.1f of %.0f)", r.what, (double)paid, (double)r.cost);
        ig_idle(480), ig_console("killall"), ig_idle(60);
    }
    // and without the magicka for it nothing happens
    app_magic_hold(0x020038BA, OSK_APP_HAND_VOICE, 1), ig_console("player.restoreav magicka 1000"), ig_idle(5);
    char less[48];
    std::snprintf(less, sizeof less, "player.damageav magicka %.0f", (double)(av(1) - 10.f)), ig_console(less), ig_notices_clear();
    ig_hold(OSK_BTN_EXT_R2, 10), ig_idle(40);
    IG_CHECK(!app_magic_actor_has_effect(IG_PLAYER, 0x0201A321) && ig_notice("enough Magicka"), "no Mist Form with %.0f magicka, and he is told: \"%s\"", (double)av(1), ig_notices().c_str());
    ig_console("tgm");
    grip();

    // the claws and the bite
    IG_CHECK(air(false), "on the ground");
    const u32 foe = put(0x00039D21, 200.f, false);
    for (int i = 0; i < 6 && !app_magic_actor_has_effect(foe, 0x020059A2); i++) face(foe, 90.f), ig_hold(OSK_BTN_R, 25), ig_idle(30);
    IG_CHECK(app_magic_actor_has_effect(foe, 0x020059A2) != 0, "the talons poison");
    IG_CHECK(ig_until(300, [&] { return app_magic_actor_has_effect(IG_PLAYER, 0x020126B5) != 0; }), "the cloak of bats is about him in a fight");
    ig_console("killall"), ig_idle(60);
    ig_console("tgm"), ig_console("player.restoreav health 1000"), ig_console("player.damageav health 120"), ig_idle(5);
    const f32 hurt = av(0);
    IG_CHECK(hurt < most(0) - 80.f && bite() && av(0) > most(0) - 1.f, "a bite heals all (%.0f -> %.0f of %.0f)", (double)hurt, (double)av(0), (double)most(0));

    const f32 had[4] = {glob(L_FED), glob(L_NEXT), glob(L_FREE), bar("VampirePerks")};
    IG_CHECK(load(ig_save()), "the save loads"), ig_until(900, is_lord), ig_idle(60);
    IG_CHECK(had[0] == glob(L_FED) && had[1] == glob(L_NEXT) && had[2] == glob(L_FREE) && std::fabs(had[3] - bar("VampirePerks")) < 0.5f && osk_app_has_perk(CURSE),
             "lives %.0f of %.0f, points %.0f, bar %.0f and the perks are as they were", (double)glob(L_FED), (double)glob(L_NEXT), (double)glob(L_FREE), (double)bar("VampirePerks"));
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
    const std::vector<u8> person = ig_save();
    if (wanted("werewolf")) werewolf();
    if (wanted("howls")) howls();
    if (wanted("lord")) load(person), ig_until(900, [] { return !wolf(); }), ig_idle(60), lord();
    if (wanted("before")) before();
}
