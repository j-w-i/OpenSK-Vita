// Scenario 46: who fights is heard (issue #237): the player of every race and sex has a line, with its voice file, for each
// occasion the original knows; and the occasions themselves, with the pad: a blow, a power attack, one out of breath, a sprint
// to its end, struck, struck behind the guard, hurt by a fall, up from under water, dead. A jump is silent. The bandit too.
#include "ingame_harness.h"

#include <cmath>
#include <set>
#include <string>

namespace {
constexpr u32 BANDIT = 0x1BCD8, SWORD = 0x12EB7;
constexpr IgV3 AT = {4000.f, -20000.f, -5215.f};
constexpr u32 cc(const char (&t)[5]) { return (u32)(u8)t[0] | (u32)(u8)t[1] << 8 | (u32)(u8)t[2] << 16 | (u32)(u8)t[3] << 24; }

std::set<u32> g_said[2]; // the player's, the other's: subtypes heard since heard_clear
u32 g_foe;
void listen() {
    const u32 who[2] = {IG_PLAYER, g_foe};
    for (int k = 0; k < 2; k++) {
        u32 sub = 0;
        if (who[k] && osk_dialogue_line(who[k], &sub)) g_said[k].insert(sub);
    }
}
void quiet() { // whatever is being said is over
    ig_until(300, [] { return !osk_dialogue_line(IG_PLAYER, nullptr); });
    g_said[0].clear(), g_said[1].clear();
}
void play(OskInput in, int frames) {
    for (int i = 0; i < frames; i++) ig_step(in), in.pressed = 0, listen();
}
void press(u32 button, int held, int after) {
    OskInput in{};
    in.buttons = in.pressed = button;
    play(in, held), play(OskInput{}, after);
}
bool said(const char (&t)[5], int who = 0) { return g_said[who].count(cc(t)) != 0; }
std::string all(int who = 0) {
    std::string r;
    for (u32 s : g_said[who]) r += std::string(r.empty() ? "" : " ") + std::string((const char *)&s, 4);
    return r.empty() ? "nothing" : r;
}

void races() {
    static const struct { u32 race; const char *name; } kRaces[] = {{0x13746, "Nord"}, {0x13744, "Imperial"}, {0x13741, "Breton"}, {0x13748, "Redguard"}, {0x13743, "High Elf"},
        {0x13749, "Wood Elf"}, {0x13742, "Dark Elf"}, {0x13747, "Orc"}, {0x13745, "Khajiit"}, {0x13740, "Argonian"}};
    static const u32 kSubs[] = {cc("ATCK"), cc("POAT"), cc("BASH"), cc("HIT_"), cc("BLOC"), cc("DETH"), cc("BREA"), cc("OUTB"), cc("ENBZ"), cc("EXBZ"), cc("LWBS")};
    const u32 was = osk_quest_player_race(ig_qs());
    for (const auto &r : kRaces)
        for (int woman = 0; woman < 2; woman++) {
            osk_quest_set_player_race(ig_qs(), r.race, woman);
            std::string none, mute;
            for (u32 s : kSubs) {
                bool line = false, file = false;
                for (int tries = 0; tries < 40 && !line; tries++) { // (some are said only now and then)
                    osk_dialogue_bark(IG_PLAYER, s, 1);
                    for (int k = 0; k < 8 && !line; k++) {
                        ig_step(OskInput{});
                        u32 sub = 0;
                        const u32 info = osk_dialogue_line(IG_PLAYER, &sub);
                        if (!info || sub != s) continue;
                        const u64 key = osk_dialogue_voice_key(info, 1, IG_PLAYER, nullptr, 0);
                        line = true, file = key && osk_audio_clip_exists(key);
                    }
                }
                const std::string name = std::string((const char *)&s, 4) + " ";
                if (!line) none += name;
                else if (!file) mute += name;
            }
            IG_CHECK(none.empty() && mute.empty(), "%s, %s: a voice for every occasion (no line: %s; no file: %s)", r.name, woman ? "a woman" : "a man", none.empty() ? "-" : none.c_str(), mute.empty() ? "-" : mute.c_str());
        }
    osk_quest_set_player_race(ig_qs(), was, 0);
}
void own() {
    ig_arm(IG_SWORD, SWORD), quiet();
    press(OSK_BTN_R, 1, 30);
    IG_CHECK(said("ATCK") && !said("POAT"), "a blow: %s", all().c_str());
    int cried = 0; // (its lines have a chance of one in two each: the data's)
    for (int i = 0; i < 6; i++) {
        ig_console("player.restoreav stamina 1000"), quiet();
        press(OSK_BTN_R, 20, 45);
        cried += said("POAT");
        if (said("ATCK")) cried = -100;
    }
    IG_CHECK(cried >= 3, "power attacks: %d of 6 with their own cry", cried);
    quiet(), ig_console("player.damageav stamina 1000"); // (in this order: it comes back while he is still panting)
    press(OSK_BTN_R, 1, 30);
    IG_CHECK(said("OUTB") && !said("ATCK"), "a blow without stamina: %s", all().c_str());

    ig_console("player.restoreav stamina 1000"), ig_lower(), quiet();
    press(OSK_BTN_TRIANGLE, 1, 40);
    IG_CHECK(g_said[0].empty(), "a jump: %s", all().c_str());
}
void runs() {
    ig_stand(AT, 0.f), ig_idle(30), quiet();
    OskInput in{};
    in.ly = 1.f, in.buttons = in.pressed = OSK_BTN_CIRCLE;
    play(in, 60);
    IG_CHECK(said("BREA") && !said("OUTB"), "sprinting: %s", all().c_str());
    ig_console("player.damageav stamina 1000");
    in.pressed = 0;
    play(in, 30);
    IG_CHECK(said("OUTB"), "until he can no more: %s", all().c_str());
}
void struck() {
    ig_console("player.setav health 5000"), ig_console("player.restoreav stamina 1000");
    ig_stand(AT, 0.f);
    const f32 p[3] = {AT.x, AT.y + 200.f, AT.z + 20.f};
    g_foe = osk_quest_spawn(ig_qs(), BANDIT, p, 3.14159f, 0);
    ig_until(300, [] { return osk_combatant_get(g_foe) != nullptr; });
    osk_quest_actor_combat_state(ig_qs(), g_foe, IG_PLAYER, 1);
    ig_arm(IG_SWORD, SWORD), quiet();
    OskActorState s;
    const auto at_him = [&](OskInput in, int frames) {
        for (int i = 0; i < frames; i++) {
            if (OskCombatant *c = osk_combatant_get(g_foe)) c->av.cur[0] = c->av.base[0], c->av.cur[2] = 500.f;
            if (osk_actors_get_loaded(g_foe, &s)) ig_step_at({s.pos[0], s.pos[1], s.pos[2] + 90.f}, in);
            else ig_step(in);
            listen(), in.pressed = 0;
        }
    };
    at_him(OskInput{}, 30 * 40);
    for (int i = 0; i < 8 && !said("POAT", 1); i++) at_him(OskInput{}, 30 * 20); // (power attacks are its style's chance)
    IG_CHECK(said("HIT_"), "struck: %s", all().c_str());
    IG_CHECK(said("ATCK", 1) && said("POAT", 1), "the bandit, as it strikes: %s", all(1).c_str());
    quiet();
    OskInput guard{};
    guard.buttons = guard.pressed = OSK_BTN_L;
    at_him(guard, 30 * 20);
    IG_CHECK(said("BLOC"), "behind the guard: %s", all().c_str());
    quiet();
    for (int i = 0; i < 12 && !osk_actors_is_dead(g_foe); i++) {
        ig_fight(g_foe, IG_SWORD, 90.f, 1), listen();
        if (OskCombatant *c = osk_combatant_get(g_foe)) c->av.cur[0] = std::fmax(c->av.cur[0], i < 6 ? c->av.base[0] : 1.f);
    }
    IG_CHECK(said("HIT_", 1) || said("BLOC", 1), "the bandit, struck: %s", all(1).c_str());
    if (!osk_actors_is_dead(g_foe)) {
        char t[64];
        snprintf(t, sizeof t, "%08x.damageav health 9999", g_foe), ig_console(t);
    }
    play(OskInput{}, 20);
    IG_CHECK(osk_actors_is_dead(g_foe) && said("DETH", 1), "and dead of it: %s", all(1).c_str());
    ig_console("killall"), ig_idle(60), g_foe = 0;
}
void falls_dives_dies() {
    int cried = 0; // (likely, not sure: the data's chance)
    for (int i = 0; i < 6; i++) {
        ig_stand({AT.x, AT.y, AT.z + 1300.f}, 0.f), quiet();
        ig_until(200, [] { listen(); return false; });
        cried += said("HIT_");
    }
    IG_CHECK(cried >= 2, "down from high up: %d cries of 6", cried);
    IG_CHECK(ig_travel(IG_TAMRIEL, 0, {-13900.f, -57500.f, 700.f}, 0.35f), "at Lake Ilinalta");
    ig_until(300, [] { return osk_app_test_swim(nullptr) == 1u; }), ig_idle(60), quiet();
    const OskInput up = [] { OskInput i{}; i.buttons = OSK_BTN_TRIANGLE; return i; }();
    const auto dive = [&](int frames) {
        ig_hold(OSK_BTN_DOWN, 60), play(OskInput{}, frames);
        ig_until(600, [] { listen(); return !(osk_app_test_swim(nullptr) & 2u); }, up);
        play(OskInput{}, 20);
    };
    dive(1);
    IG_CHECK(!said("LWBS"), "up from a short dive: %s", all().c_str());
    quiet(), dive(30 * 6);
    IG_CHECK(said("LWBS"), "up from a long one: %s", all().c_str());
    quiet();
    ig_console("player.damageav health 99999");
    play(OskInput{}, 15);
    IG_CHECK(osk_app_combat_info()->dead && said("DETH"), "dead: %s", all().c_str());
}
}

void ig_cries(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 13.f)) { IG_CHECK(false, "the game starts in the hills"); return; }
    ig_until(900, ig_arrived), ig_idle(60);
    ig_console("killall"), ig_read_boxes(true), ig_idle(30);
    races();
    own();
    runs();
    struck();
    falls_dives_dies();
    ig_shutdown();
}
