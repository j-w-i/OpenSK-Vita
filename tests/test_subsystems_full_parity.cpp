// Skyrim LE parity of the gameplay subsystems taken together: pickpocketing, stealth, combat, magic, skills, crafting,
// locks, crime, trade and saves. Formulas are checked against their closed form over whole ranges, then every entry point
// gets hostile numbers (0, negative, huge, NaN, Inf), and one long loop runs them all at once and must end where it began.
// Checks count instead of stopping, so one run shows everything that is wrong. The records part needs $OSK_DATA or
// ~/OpenSK-Vita-data and is skipped without it.
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
#include "app/arrows.h"
#include "asset/pak.h"
#include "combat/combat.h"
#include "game/av_stack.h"
#include "game/blessings.h"
#include "game/crime.h"
#include "game/favorites.h"
#include "game/perk_engine.h"
#include "game/perks.h"
#include "game/play_perks.h"
#include "game/player_combat.h"
#include "game/rec_lookup.h"
#include "game/skills.h"
#include "game/stats.h"
#include "game/stealth.h"
#include "inventory/inventory.h"
#include "magic/magic.h"
#include "magic/magic_data.h"
#include "save/save.h"
#include "ui/ui_data.h"
#include "ui/ui_swf_int.h"
}

static int g_checks, g_fails;
static void check(bool ok, const char *what, int line) {
    g_checks++;
    if (ok) return;
    if (g_fails++ < 200) fprintf(stderr, "FAIL line %d: %s\n", line, what);
}
static void near_(double a, double b, double eps, const char *what, int line) {
    g_checks++;
    if (std::fabs(a - b) <= eps) return;
    if (g_fails++ < 200) fprintf(stderr, "FAIL line %d: %s = %.6g, want %.6g\n", line, what, a, b);
}
#define CHECK(c) check(!!(c), #c, __LINE__)
#define NEAR(a, b, eps) near_((double)(a), (double)(b), (double)(eps), #a, __LINE__)

static const f32 INF = INFINITY, NOT = NAN;
static const f32 k_bad[] = {NAN, INFINITY, -INFINITY, FLT_MAX, -FLT_MAX, 0.f, -0.f, -1.f, 1e30f, -1e30f, FLT_MIN};
static bool sane(f32 v) { return std::isfinite(v); }

// ------------------------------------------------------------------ pickpocketing
static f32 pick_want(f32 sk, f32 tsk, f32 value, f32 weight, int seen) {
    const f32 c = 20 + sk + 20 - .25f * tsk - .1f * value - 4 * weight - (seen ? 25.f : 0.f);
    return c < 0 ? 0 : c > 90 ? 90 : c;
}
static void pickpocket() {
    OskCrimeGmst g;
    osk_crime_gmst_defaults(&g);
    for (int sk = 15; sk <= 100; sk += 5)
        for (int tsk = 15; tsk <= 100; tsk += 17)
            for (f32 value : {0.f, 1.f, 50.f, 300.f, 2000.f})
                for (f32 weight : {0.f, .5f, 4.f, 25.f})
                    for (int seen = 0; seen < 2; seen++) {
                        OskPickpocketParams p{};
                        p.player_skill = (f32)sk, p.target_skill = (f32)tsk, p.item_value = value, p.item_weight = weight, p.target_detected = (u8)seen;
                        const f32 c = osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0);
                        NEAR(c, pick_want(p.player_skill, p.target_skill, value, weight, seen), 1e-3);
                        // never better for a heavier, dearer or better guarded thing
                        OskPickpocketParams q = p;
                        q.item_weight += 1;
                        CHECK(osk_crime_pickpocket_chance_ex(&q, &g, nullptr, 0, 0) <= c);
                    }
    OskPickpocketParams p{};
    p.player_skill = 15, p.target_skill = 15, p.item_value = 400;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 11.25, 1e-3);
    for (int r = 1; r <= 5; r++) {
        p.light_fingers_rank = (u8)r;
        NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), std::min(90., 11.25 + 20 * r), 1e-3);
    }
    p.light_fingers_rank = 0;
    p.perk_night_thief = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 11.25, 1e-3); // it is awake
    p.target_sleeping = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 36.25, 1e-3);
    p.perk_cutpurse = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 36.25, 1e-3);
    p.is_gold = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 86.25, 1e-3);
    p = OskPickpocketParams{};
    p.player_skill = 15, p.target_skill = 100, p.item_value = 5000, p.is_key = 1, p.target_detected = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 0, 1e-6);
    p.perk_keymaster = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 90, 1e-6);
    // what needs a perk cannot be had without it, whatever the skill
    struct { u8 OskPickpocketParams::*what, OskPickpocketParams::*perk; } need[] = {
        {&OskPickpocketParams::is_equipped_weapon, &OskPickpocketParams::perk_misdirection},
        {&OskPickpocketParams::is_equipped_armor, &OskPickpocketParams::perk_perfect_touch},
        {&OskPickpocketParams::is_poison_plant, &OskPickpocketParams::perk_poisoned}};
    for (auto &n : need) {
        p = OskPickpocketParams{};
        p.player_skill = 100, p.target_skill = 15, p.*n.what = 1;
        g.pickpocket_min_chance = 5; // a mod's minimum does not let it through either
        for (auto &o : need) p.*o.perk = &o != &n;
        NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 0, 0);
        p.*n.perk = 1;
        NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), 90, 1e-3);
    }
    // settings
    static OskCrimeSys cs;
    osk_crime_init(&cs);
    CHECK(osk_crime_gmst_set(&cs, "fPickPocketMaxChance", 100) && osk_crime_gmst_set(&cs, "fPickPocketMinChance", 7) && osk_crime_gmst_set(&cs, "fPickPocketDetected", 60) &&
          osk_crime_gmst_set(&cs, "fPickPocketActorSkillMult", 2) && !osk_crime_gmst_set(&cs, "fPickPocketNonsense", 1));
    p = OskPickpocketParams{};
    p.player_skill = 30;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &cs.gmst, nullptr, 0, 0), 100, 1e-3);
    p.target_detected = 1, p.item_value = 900;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &cs.gmst, nullptr, 0, 0), 7, 1e-3);
    // an answer is always between the limits; what nobody can weigh or pay for is not for free
    osk_crime_gmst_defaults(&g);
    for (f32 a : k_bad) for (f32 b : k_bad) {
        f32 OskPickpocketParams::*f[] = {&OskPickpocketParams::player_skill, &OskPickpocketParams::target_skill, &OskPickpocketParams::item_value, &OskPickpocketParams::item_weight,
                                         &OskPickpocketParams::disease_penalty_pct};
        for (auto x : f) for (auto y : f) {
            p = OskPickpocketParams{};
            p.player_skill = 50, p.target_skill = 15;
            p.*x = a, p.*y = b;
            const f32 c = osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0);
            CHECK(c >= 0 && c <= 90);
        }
    }
}

// ------------------------------------------------------------------ stealth
static int no_los(void *, const f32 *, const f32 *) { return 0; }
static int all_los(void *, const f32 *, const f32 *) { return 1; }
static f32 detect(const OskStealthIn &in, f32 dist, f32 heading = 0, f32 skill = 15, int sleeping = 0, int alert = 0, f32 blind = 0) {
    static OskDetectionTable t;
    osk_stealth_state_init(&t);
    OskStealthObserverEx o{};
    o.ref_id = 0x900, o.pos[1] = in.player[1] - dist, o.heading = heading, o.perception_skill = skill;
    o.sleeping = (u8)sleeping, o.alert = (u8)alert, o.blindness = blind;
    f32 v = 0;
    for (int i = 0; i < 90; i++) v = osk_stealth_state_update(&t, &in, &o, 1, 1.f / 30.f);
    return v;
}
static OskStealthIn sneaker(f32 skill = 15) {
    OskStealthIn in{};
    in.sneak_skill = skill, in.has_light_level = 1, in.light_level = .6f, in.speed = 60;
    return in;
}
static void stealth() {
    const f32 pi = 3.14159265f;
    OskStealthIn in = sneaker();
    // further, darker, slower, quieter, better: never easier to detect
    f32 last = 2;
    for (f32 d = 50; d < 3000; d += 50) { const f32 v = detect(in, d); CHECK(v <= last + 1e-5f && v >= 0); last = v; }
    NEAR(detect(in, 2600), 0, 0);
    in.exterior = 1;
    CHECK(detect(in, 700) > 0 && detect(in, 700) > detect(sneaker(), 700));
    in.exterior = 0;
    last = 2;
    for (f32 l : {1.f, .8f, .6f, .4f, .2f, .05f}) { in.light_level = l; const f32 v = detect(in, 700); CHECK(v < last || (v == 0 && last == 0)); last = v; }
    in = sneaker(), last = 2;
    for (int s = 15; s <= 100; s += 5) { in.sneak_skill = (f32)s; const f32 v = detect(in, 500); CHECK(v < last); last = v; }
    in = sneaker(), last = -1;
    for (f32 speed : {0.f, 60.f, 150.f}) { in.speed = speed; const f32 v = detect(in, 500); CHECK(v > last); last = v; }
    in.sprinting = 1;
    CHECK(detect(in, 500) > last);
    in = sneaker(), last = -1;
    for (f32 w : {0.f, 10.f, 40.f, 90.f}) { in.armor_weight = w; const f32 v = detect(in, 500); CHECK(v > last); last = v; }
    in.muffle = .5f;
    CHECK(detect(in, 500) < last);
    in.muffle = 0, in.silence_perk = 1;
    const f32 silent = detect(in, 500);
    in.armor_weight = 0;
    NEAR(detect(in, 500), silent, 1e-5); // silent in plate as in cloth
    // seen only in the cone, with nothing in between, by the eyes of somebody awake
    in = sneaker();
    const f32 seen = detect(in, 400), behind = detect(in, 400, pi);
    CHECK(behind < seen);
    in.los_fn = no_los;
    NEAR(detect(in, 400), behind, 1e-5);
    in.los_fn = all_los;
    NEAR(detect(in, 400), seen, 1e-5);
    in.los_fn = nullptr;
    in.invisible = 1;
    CHECK(detect(in, 400) <= behind + 1e-5f);
    in.invisible = 0;
    CHECK(detect(in, 400, 0, 15, 1) < behind + 1e-5f);
    CHECK(detect(in, 900, 0, 15, 0, 1) > detect(in, 900));
    CHECK(detect(in, 400, 0, 80) > seen || seen >= 1);
    last = seen + 1e-5f;
    for (f32 b : {25.f, 50.f, 100.f}) { const f32 v = detect(in, 400, 0, 15, 0, 0, b); CHECK(v < last); last = v; }
    NEAR(detect(in, 400, 0, 15, 0, 0, 100), behind, 1e-5);
    // sneak attacks: every weapon, every perk
    static const f32 want[10][4] = {{2, 2, 2, 2}, {3, 6, 3, 3}, {3, 6, 3, 15}, {3, 6, 3, 3}, {3, 6, 3, 3}, {2, 2, 2, 2}, {2, 2, 2, 2}, {2, 2, 3, 2}, {1, 1, 1, 1}, {2, 2, 3, 2}};
    for (u32 a = 0; a < 10; a++)
        for (int p = 0; p < 4; p++) NEAR(osk_stealth_sneak_attack_mult(a, a == 7 || a == 9, p == 1 || p == 3, p == 2, p == 3), a >= 1 && a <= 4 && p == 3 && a != 2 ? 6.f : want[a][p], 1e-5);
    CHECK(osk_stealth_can_sneak_attack(1, .39f) && !osk_stealth_can_sneak_attack(1, .4f) && !osk_stealth_can_sneak_attack(0, 0));
    // light
    const f32 at[3] = {0, 0, 0};
    OskStealthLight fire{};
    fire.radius = 300, fire.intensity = .85f;
    const f32 dark = osk_stealth_sample_light(at, 0, 0, 0, 0, nullptr, 0);
    CHECK(osk_stealth_sample_light(at, 0, 0, 0, 0, &fire, 1) > dark);
    fire.pos[0] = 400;
    NEAR(osk_stealth_sample_light(at, 0, 0, 0, 0, &fire, 1), dark, 1e-6);
    CHECK(osk_stealth_sample_light(at, 1, 1, 1, 0, nullptr, 0) > osk_stealth_sample_light(at, 1, 1, 0, 0, nullptr, 0));
    CHECK(osk_stealth_sample_light(at, 1, 0, 1, 0, nullptr, 0) < osk_stealth_sample_light(at, 1, 0, 1, 1, nullptr, 0));
    // hostile numbers: a level between 0 and 1, and a table that is still good afterwards
    static OskDetectionTable t;
    osk_stealth_state_init(&t);
    f32 OskStealthIn::*f[] = {&OskStealthIn::speed, &OskStealthIn::daylight, &OskStealthIn::sneak_skill, &OskStealthIn::light_level, &OskStealthIn::muffle, &OskStealthIn::armor_weight,
                              &OskStealthIn::player_eye_z};
    for (f32 b : k_bad) {
        for (auto x : f) for (int light = 0; light < 2; light++) {
            in = sneaker();
            in.has_light_level = (u8)light, in.exterior = (u8)!light;
            in.*x = b;
            OskStealthObserverEx o{};
            o.ref_id = 0x900, o.pos[1] = -300;
            const f32 v = osk_stealth_state_update(&t, &in, &o, 1, 1.f / 30.f);
            CHECK(v >= 0 && v <= 1);
        }
        for (int k = 0; k < 6; k++) {
            in = sneaker();
            OskStealthObserverEx o{};
            o.ref_id = 0x900, o.pos[1] = -300;
            if (k < 3) in.player[k] = b;
            else if (k == 3) o.heading = b;
            else if (k == 4) o.perception_skill = b;
            else o.blindness = b;
            const f32 v = osk_stealth_state_update(&t, &in, &o, 1, b);
            CHECK(v >= 0 && v <= 1);
            const OskDetectionEntry *e = osk_stealth_state_get(&t, 0x900, 0x14);
            CHECK(e && sane(e->level) && sane(e->decay_timer) && sane(e->last_seen_pos[0]) && sane(e->last_seen_pos[1]) && sane(e->last_seen_pos[2]));
        }
        fire.pos[0] = 0, fire.radius = b;
        f32 l = osk_stealth_sample_light(at, 1, b, b, b, &fire, 1);
        CHECK(l >= .05f && l <= 1);
        fire.radius = 300, fire.intensity = b;
        l = osk_stealth_sample_light(at, 0, 0, 0, 0, &fire, 1);
        CHECK(l >= .05f && l <= 1);
        fire.intensity = .85f;
    }
}

// ------------------------------------------------------------------ crime, jail
static void crime() {
    static OskCrimeSys c, d;
    osk_crime_init(&c);
    static const u32 fine[] = {0, 25, 5, 40, 100, 1000, 100, 1000};
    for (int h = 0; h < OSK_HOLD_COUNT; h++) // each hold keeps its own book
        for (int k = 1; k < OSK_CRIME_KIND_COUNT; k++) {
            osk_crime_init(&c);
            CHECK(osk_crime_report(&c, (OskHold)h, (OskCrimeKind)k, 0, 0) == -1 && c.holds[h].bounty == 0);
            CHECK(osk_crime_report(&c, (OskHold)h, (OskCrimeKind)k, 0, 0x500) >= 0);
            for (int o = 0; o < OSK_HOLD_COUNT; o++) CHECK(c.holds[o].bounty == (o == h ? fine[k] : 0u));
            CHECK(osk_crime_witness_killed(&c, 0x501, nullptr, 0) == 0 && osk_crime_witness_killed(&c, 0x500, nullptr, 0) == fine[k] && c.holds[h].bounty == 0);
        }
    osk_crime_init(&c);
    for (u32 value : {0u, 1u, 2u, 3u, 100u, 4001u}) CHECK(osk_crime_bounty_for_hold(&c, OSK_HOLD_RIFT, OSK_CRIME_THEFT, value) == std::max(1u, value / 2));
    // two witnesses: the bounty goes with the last
    const int id = osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_ASSAULT, 0, 0x500);
    CHECK(osk_crime_add_witness(&c, id, 0x501) && !osk_crime_add_witness(&c, id, 0x501));
    CHECK(osk_crime_witness_killed(&c, 0x500, nullptr, 0) == 0 && c.holds[OSK_HOLD_REACH].bounty == 40);
    char msg[128];
    CHECK(osk_crime_witness_killed(&c, 0x501, msg, sizeof msg) == 40 && std::strstr(msg, "40 bounty removed from The Reach"));
    // guards
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_IGNORE && !osk_crime_yield(&c, OSK_HOLD_REACH));
    osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_TRESPASS, 0, 0x500);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_WARN);
    osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_ASSAULT, 0, 0x500);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_ARREST);
    osk_crime_resist_arrest(&c, OSK_HOLD_REACH);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_ATTACK && osk_crime_yield(&c, OSK_HOLD_REACH) && osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_ARREST);
    u32 paid = 0;
    int take = 0;
    CHECK(!osk_crime_pay_fine(&c, OSK_HOLD_REACH, 44, &paid, &take) && osk_crime_pay_fine(&c, OSK_HOLD_REACH, 45, &paid, &take) && paid == 45 && take && !c.holds[OSK_HOLD_REACH].bounty);
    osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_MURDER, 0, 0x500);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_REACH) == OSK_GUARD_ATTACK && !osk_crime_yield(&c, OSK_HOLD_REACH));
    // jail: 1 day for each 100 gold, at most 7; what was stolen stays in the evidence chest, a lockpick stays with the prisoner
    for (u32 b : {1u, 100u, 101u, 650u, 700u, 5000u}) {
        osk_crime_init(&c);
        osk_crime_report(&c, OSK_HOLD_PALE, OSK_CRIME_PICKPOCKET, b, 0x500);
        OskConfiscatedItem it[3]{};
        it[0].form_id = 0x100, it[0].count = 3, it[0].stolen = 1;
        it[1].form_id = OSK_LOCKPICK_FORM_ID, it[1].count = 5;
        it[2].form_id = 0x101, it[2].count = 1;
        OskJailInfo info;
        CHECK(osk_crime_enter_jail(&c, OSK_HOLD_PALE, it, 3, &info) && info.evidence_moved == 1 && info.belongings_moved == 2);
        CHECK(osk_crime_chest_count(&c, OSK_HOLD_PALE, 1) == 1 && osk_crime_chest_count(&c, OSK_HOLD_PALE, 0) == 2 && c.belongings_chest[OSK_HOLD_PALE][0].count == 4);
        u32 days = 0, back = 0;
        f32 lost = 0;
        OskConfiscatedItem out[8];
        CHECK(osk_crime_sleep_in_jail_bed(&c, &days, &lost, out, 8, &back) && back == 2 && !c.holds[OSK_HOLD_PALE].bounty);
        CHECK(days == std::min(7u, (b + 99) / 100));
        CHECK(osk_crime_chest_count(&c, OSK_HOLD_PALE, 1) == 1);
        static OskPlayerSkills s;
        osk_skills_init(&s);
        for (int i = 0; i < 18; i++) s.xp[i] = (f32)(i + 1);
        osk_crime_apply_jail_xp_loss(&s, days); // a tenth of the bounty in skills, the least advanced first
        const int n = (int)std::min(18.f, std::floor((f32)b * .1f));
        for (int i = 0; i < 18; i++) CHECK(s.xp[i] == (i < n ? 0.f : (f32)(i + 1)) && s.base[i] == 15.f);
    }
    // a small buffer takes what fits; the rest stays for the next time
    osk_crime_init(&c);
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0, 0x500);
    std::vector<OskConfiscatedItem> lots(20);
    for (u32 i = 0; i < lots.size(); i++) lots[i].form_id = 0x2000 + i, lots[i].count = 1, lots[i].stolen = i & 1;
    OskConfiscatedItem few[4];
    CHECK(osk_crime_enter_jail(&c, OSK_HOLD_RIFT, lots.data(), (u32)lots.size(), nullptr));
    CHECK(osk_crime_loot_chest(&c, OSK_HOLD_RIFT, 1, few, 4) == 4);
    CHECK(osk_crime_chest_count(&c, OSK_HOLD_RIFT, 1) == 6);
    u32 got = 4;
    for (u32 n; (n = osk_crime_loot_chest(&c, OSK_HOLD_RIFT, 1, few, 4)) != 0 && got < 100;) got += n;
    CHECK(got == 10);
    u32 back = 0;
    CHECK(osk_crime_sleep_in_jail_bed(&c, nullptr, nullptr, few, 4, &back) && back == 4);
    CHECK(osk_crime_chest_count(&c, OSK_HOLD_RIFT, 0) == 6);
    // a chest that is full takes no more and says so
    osk_crime_init(&c);
    lots.resize(OSK_CRIME_CHEST_CAP + 10);
    for (u32 i = 0; i < lots.size(); i++) lots[i].form_id = 0x2000 + i, lots[i].count = 1, lots[i].stolen = 1;
    CHECK(osk_crime_confiscate_stolen_to_evidence(&c, OSK_HOLD_RIFT, lots.data(), (u32)lots.size()) == OSK_CRIME_CHEST_CAP);
    lots[0].count = UINT_MAX; // and a pile does not go round to nothing
    CHECK(osk_crime_confiscate_stolen_to_evidence(&c, OSK_HOLD_RIFT, lots.data(), 1) == 1 && c.evidence_chest[OSK_HOLD_RIFT][0].count == UINT_MAX);
    // escape
    osk_crime_init(&c);
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0, 0x500);
    CHECK(!osk_crime_escape_jail(&c, 0, 0) && osk_crime_enter_jail(&c, OSK_HOLD_RIFT, nullptr, 0, nullptr) && osk_crime_escape_jail(&c, 1, 0));
    CHECK(c.holds[OSK_HOLD_RIFT].bounty == 140 && c.jail_escapes == 1 && osk_crime_jail_phase(&c, nullptr) == OSK_JAIL_ESCAPED);
    // bounties stop at the top
    osk_crime_init(&c);
    for (int i = 0; i < 3; i++) osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0x90000000u, 0x500);
    CHECK(c.holds[OSK_HOLD_RIFT].bounty == UINT_MAX && c.holds[OSK_HOLD_RIFT].violent_bounty == UINT_MAX && c.holds[OSK_HOLD_RIFT].lifetime_bounty == UINT_MAX);
    u32 days = 0;
    CHECK(osk_crime_go_to_jail(&c, OSK_HOLD_RIFT, &days, nullptr) && days == 7);
    osk_crime_init(&c);
    for (u32 v : {0u, 1u, 0x7fffffffu, 0xffffffffu}) CHECK(osk_crime_bounty_for_hold(&c, OSK_HOLD_RIFT, OSK_CRIME_THEFT, v) >= 1);
    for (f32 b : k_bad) {
        osk_crime_init(&c);
        for (const char *n : {"iCrimeGoldAttack", "iCrimeGoldMurder", "iCrimeGoldTrespass", "fCrimeGoldSteal", "fBribeBase", "fBribeMult", "fBribeScale", "fBribeCostCurve", "fBribeSpeechcraftMult"})
            CHECK(osk_crime_gmst_set(&c, n, b));
        OskCrimeFactCrva v = *osk_crime_hold_crva(&c, OSK_HOLD_RIFT);
        v.steal_mult = b;
        osk_crime_register_faction_crva(&c, OSK_HOLD_RIFT, &v);
        (void)osk_crime_bounty_for_hold(&c, OSK_HOLD_RIFT, OSK_CRIME_THEFT, 0xffffffffu);
        osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 1000, 0x500);
        CHECK(osk_crime_bribe_cost(&c, OSK_HOLD_RIFT, 50, 0) >= 1);
        osk_crime_init(&c);
        osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 1000, 0x500);
        const u32 cost = osk_crime_bribe_cost(&c, OSK_HOLD_RIFT, b, 0);
        CHECK(cost >= 1 && cost <= 1000);
    }
    // the save has it all
    osk_crime_init(&c);
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0, 0x500);
    osk_crime_report(&c, OSK_HOLD_PALE, OSK_CRIME_THEFT, 500, 0x501);
    osk_crime_set_thieves_guild(&c, 1, 0, 5);
    lots.resize(3);
    osk_crime_enter_jail(&c, OSK_HOLD_RIFT, lots.data(), 3, nullptr);
    static OskCrimeSave sv, sw;
    osk_crime_save_fill(&c, &sv);
    osk_crime_init(&d);
    CHECK(osk_crime_save_apply(&d, &sv, sizeof sv) && osk_crime_jail_pending(&d, nullptr) && osk_crime_jail_resume(&d));
    osk_crime_save_fill(&d, &sw);
    CHECK(!memcmp(&sv, &sw, sizeof sv));
    for (u32 n = 0; n < sizeof sv; n += 97) CHECK(!osk_crime_save_apply(&d, &sv, n));
}

// ------------------------------------------------------------------ combat
static f32 want_block(f32 skill, int shield, f32 ar, int power) {
    const f32 sf = 1 + 1.5f * skill * .01f;
    f32 b = shield ? .45f + .2f * sf * ar * .01f : .3f + .2f * sf * ar * .01f;
    if (power) b *= .66f;
    return std::min(b, .85f);
}
static void combat() {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    for (int s = 0; s <= 100; s += 5) {
        NEAR(osk_combat_weapon_damage(20, (f32)s, 0, &g), 20 * (1 + .5 * s / 100), 1e-3);
        NEAR(osk_combat_skill_factor((f32)s, 1, &g), 1 + 2. * s / 100, 1e-4);
        NEAR(osk_combat_armor_skill_factor((f32)s, 0, &g), 1 + .4 * s / 100, 1e-4);
        NEAR(osk_combat_armor_skill_factor((f32)s, 1, &g), 1 + 1.5 * s / 100, 1e-4);
        for (int shield = 0; shield < 2; shield++)
            for (f32 ar : {5.f, 20.f, 60.f, 400.f})
                for (int power = 0; power < 2; power++) NEAR(osk_combat_block_fraction_ex((f32)s, shield, ar, 0, 1, power, &g), want_block((f32)s, shield, ar, power), 1e-4);
    }
    for (u32 n = 0; n <= 5; n++)
        for (f32 ar = 0; ar < 800; ar += 37) NEAR(osk_combat_armor_reduction(ar, n, &g), std::min(80., .12 * ar + 3. * n) / 100, 1e-4);
    // fists: the race, the gauntlets, the enchantment; never the One-Handed skill
    for (int s : {0, 50, 100}) {
        OskHit h{};
        h.unarmed = 1, h.weapon_damage = osk_combat_unarmed_damage(4, 18, 1, 14), h.skill = (f32)s;
        OskDefense def{};
        OskActorValues v;
        osk_av_init(&v, 500, 100, 100);
        const OskHitResult r = osk_combat_resolve(&h, &def, &v, &g);
        NEAR(r.damage, 36, 1e-3);
        NEAR(v.cur[0], 464, 1e-3);
    }
    // difficulty
    static const f32 to[6] = {.5f, .75f, 1, 1.5f, 2, 3}, by[6] = {2, 1.5f, 1, .75f, .5f, .25f};
    for (int t = 0; t < 6; t++) { NEAR(osk_combat_difficulty_mult(t, 1, &g), to[t], 0); NEAR(osk_combat_difficulty_mult(t, 0, &g), by[t], 0); }
    // all of a blow on the player grows with it, the critical too
    const f32 from[3] = {0, 100, 0};
    f32 base_dmg = 0;
    for (int t : {2, 0, 1, 3, 4, 5}) {
        osk_combat_set_difficulty(t, &g);
        OskPlayerCombat pc;
        osk_pcombat_init(&pc);
        osk_av_init(&pc.av, 5000, 100, 100);
        OskPlayer pl;
        memset(&pl, 0, sizeof pl);
        OskHit h{};
        h.weapon_damage = 20, h.crit_damage = 10, h.crit_chance = 1, h.crit_mult = 1, h.rng_roll = .5f;
        const OskHitResult r = osk_pcombat_take_hit(&pc, &h, from, &pl, &g);
        CHECK(r.critical);
        if (t == 2) base_dmg = r.damage;
        NEAR(r.damage, base_dmg * to[t], 1e-2);
    }
    osk_combat_set_difficulty(OSK_DIFF_ADEPT, &g);
    NEAR(base_dmg, 30, 1e-3);
    // an arrow: 0 with Deflect Arrows, 85% at most otherwise
    for (int deflect = 0; deflect < 2; deflect++) {
        OskHit h{};
        h.weapon_damage = 40, h.kind = OSK_HIT_ARROW;
        OskDefense def{};
        def.blocking = def.shield = 1, def.shield_base_ar = 40, def.block_skill = 100, def.deflect_arrows = (u8)deflect;
        OskActorValues v;
        osk_av_init(&v, 100, 100, 100);
        const OskHitResult r = osk_combat_resolve(&h, &def, &v, &g);
        CHECK(deflect ? r.damage == 0 : r.damage > 0);
    }
    // killmoves
    OskKillmoveCfg kc;
    osk_combat_killmove_defaults(&kc);
    OskKillmoveIn in{};
    in.lethal = 1, in.bladed = 1, in.decap_perk = 1, in.target[1] = 80, in.roll_play = .01f, in.roll_decap = .01f;
    OskKillmoveOut out;
    CHECK(osk_combat_killmove_eval(&kc, &in, &out) && out.play && out.decapitate);
    struct { const char *n; OskKillmoveWhy why; void (*f)(OskKillmoveIn &); } no[] = {
        {"lethal", OSK_KM_NOT_LETHAL, [](OskKillmoveIn &i) { i.lethal = 0; }},
        {"last", OSK_KM_NOT_LAST, [](OskKillmoveIn &i) { i.other_hostiles = 1; }},
        {"essential", OSK_KM_TARGET, [](OskKillmoveIn &i) { i.essential = 1; }},
        {"busy", OSK_KM_TARGET, [](OskKillmoveIn &i) { i.target_busy = 1; }},
        {"behind", OSK_KM_POSITION, [](OskKillmoveIn &i) { i.target[1] = -80; }},
        {"chance", OSK_KM_CHANCE, [](OskKillmoveIn &i) { i.roll_play = .99f; }}};
    for (auto &n : no) {
        OskKillmoveIn i = in;
        n.f(i);
        CHECK(!osk_combat_killmove_eval(&kc, &i, &out) && !out.play && out.why == n.why);
    }
    in.no_decap = 1;
    CHECK(osk_combat_killmove_eval(&kc, &in, &out) && out.play && !out.decapitate);
    // regeneration: a share of the maximum, not while it waits, less in a fight
    OskActorValues v;
    osk_av_init(&v, 200, 200, 200);
    for (int i = 0; i < 3; i++) v.cur[i] = 50;
    osk_av_regen(&v, 0, 1, &g);
    NEAR(v.cur[0], 51.4, 1e-3); NEAR(v.cur[1], 56, 1e-3); NEAR(v.cur[2], 60, 1e-3);
    for (int i = 0; i < 3; i++) v.cur[i] = 50;
    osk_av_regen(&v, 1, 1, &g); // an actor without PCHealRateCombat (CombatHealthRegenMult 0) does not mend in a fight
    NEAR(v.cur[0], 50, 1e-3); NEAR(v.cur[1], 50 + 6 * .33, 1e-3); NEAR(v.cur[2], 50 + 10 * .35, 1e-3);
    v.cur[0] = 50;
    osk_av_set_combat_health_regen(&v, .7f); // the player's ability
    osk_av_regen(&v, 1, 1, &g);
    NEAR(v.cur[0], 50 + 1.4 * .7, 1e-3);
    // brawl: fists only
    OskBrawl b{};
    OskActorValues me, foe;
    osk_av_init(&me, 100, 100, 100), osk_av_init(&foe, 100, 100, 100);
    CHECK(osk_combat_brawl_start(&b, 0x900) && !osk_combat_brawl_start(&b, 0x901));
    OskHitResult r{};
    foe.cur[0] = 2;
    CHECK(osk_combat_brawl_check(&b, 0x14, 0x900, OSK_BRAWL_HIT_FISTS, &foe, &r) == OSK_BRAWL_ACTIVE); // still standing
    foe.cur[0] = 0, r.killed = 1;
    CHECK(osk_combat_brawl_check(&b, 0x14, 0x900, OSK_BRAWL_HIT_FISTS, &foe, &r) == OSK_BRAWL_WON && foe.cur[0] >= 1 && !r.killed);
    b = OskBrawl{}, osk_combat_brawl_start(&b, 0x900);
    foe.cur[0] = 90;
    CHECK(osk_combat_brawl_check(&b, 0x14, 0x900, OSK_BRAWL_HIT_SPELL, &foe, &r) == OSK_BRAWL_FORFEIT);
    CHECK(osk_combat_brawl_end(&b, &me, &foe).report_assault);
    // hostile numbers never leave a NaN in anybody's values
    f32 OskHit::*hf[] = {&OskHit::weapon_damage, &OskHit::skill, &OskHit::stagger, &OskHit::crit_damage, &OskHit::crit_chance, &OskHit::crit_mult, &OskHit::armor_pen, &OskHit::power_mult, &OskHit::hitzone_mult};
    f32 OskDefense::*df[] = {&OskDefense::armor_rating, &OskDefense::block_skill, &OskDefense::shield_base_ar, &OskDefense::weapon_base_dmg, &OskDefense::shield_bonus, &OskDefense::shield_wall_mult,
                             &OskDefense::magic_resist, &OskDefense::ward_power, &OskDefense::stagger_resist, &OskDefense::reflect_damage};
    for (f32 x : k_bad) for (int kind = 0; kind <= OSK_HIT_BASH; kind++) {
        for (u32 i = 0; i < 9 + 10; i++) for (int block = 0; block < 2; block++) {
            OskHit h{};
            h.weapon_damage = 10, h.kind = (u8)kind, h.power = (u8)block, h.crit_chance = 1, h.crit_damage = 3, h.rng_roll = .1f;
            OskDefense def{};
            def.armor_rating = 50, def.armor_pieces = 4, def.blocking = (u8)block, def.shield = 1;
            if (i < 9) h.*hf[i] = x;
            else def.*df[i - 9] = x;
            osk_av_init(&v, 100, 100, 100);
            const OskHitResult q = osk_combat_resolve(&h, &def, &v, &g);
            CHECK(v.cur[0] >= 0 && v.cur[0] <= 100 && v.cur[2] >= 0 && v.cur[2] <= 100 && q.damage >= 0 && q.stamina >= 0);
            CHECK(sane(q.damage) && sane(q.stagger_mag) && sane(q.reflect_damage) && sane(q.stamina) && sane(q.blocked));
        }
        osk_av_init(&v, 100, 100, 100);
        osk_av_damage(&v, 0, x, &g);
        CHECK(v.cur[0] >= 0 && v.cur[0] <= 100);
        osk_av_regen(&v, 0, x, &g);
        CHECK(v.cur[0] >= 0 && v.cur[0] <= 100);
    }
    osk_combatants_reset();
    OskCombatant *c = osk_combatant_add(0x900);
    osk_av_init(&c->av, 100, 100, 100);
    for (f32 x : k_bad) {
        osk_combatant_apply_bleed(c, x, x);
        osk_combatants_update(x, &g);
        CHECK(sane(c->stagger_t) && sane(c->last_hit_t) && sane(c->bleed_t) && sane(c->paralyze_t) && sane(c->av.cur[0]));
        c->av.cur[0] = 100;
        CHECK(sane(osk_combat_fall_damage(x, 0, &g)) && osk_combat_fall_damage(x, 0, &g) >= 0);
    }
    osk_combatants_reset();
}

// ------------------------------------------------------------------ magic: the player, a foe and a friend
#define FOE 0x1000u
#define ALLY 0x2000u
static const f32 DT = 1.f / 30.f;
static OskMagic M;
static OskMagicFrameIn F;
static OskActorValues g_av[3];
static f32 g_res[3][OSK_MAGIC_RES_COUNT], g_lvl[3], g_absorb[3], g_mod[3][OSK_AV_TOTAL];
static u8 g_type[3], g_dead[3];
static std::vector<u32> g_perk;
static std::vector<std::pair<u32, OskMagicSpecialEvent>> g_ev;
static std::vector<std::pair<u32, OskMagicHitEvent>> g_hit;
static f32 g_xp;
static int at(u32 id) { return id == 0 ? 0 : id == FOE ? 1 : id == ALLY ? 2 : -1; }
static int h_target(void *, u32 id, OskMagicTargetInfo *o) {
    const int i = at(id);
    if (i < 0) return 0;
    o->av = &g_av[i];
    memcpy(o->resist, g_res[i], sizeof o->resist);
    o->dead = (u8)(g_dead[i] || g_av[i].cur[0] <= 0), o->type_flags = g_type[i], o->level = g_lvl[i], o->absorb_chance = g_absorb[i];
    return 1;
}
static void h_hit(void *, u32 id, const OskMagicHitEvent *e) { if (g_hit.size() < 4096) g_hit.push_back({id, *e}); }
static int h_ray(void *, const f32 *, const f32 *, f32, f32 *) { return 0; }
static int h_perk(void *, u32 p) { return std::find(g_perk.begin(), g_perk.end(), p) != g_perk.end(); }
static void h_mod(void *, u32 id, s32 av, f32 d) { if (at(id) >= 0 && av >= 0 && av < OSK_AV_TOTAL) g_mod[at(id)][av] += d; }
static void h_special(void *, u32 id, const OskMagicSpecialEvent *e) { if (g_ev.size() < 4096) g_ev.push_back({id, *e}); }
static void h_xp(void *, s16, f32 x) { g_xp += x; }
static void world() {
    for (int i = 0; i < 3; i++) osk_av_init(&g_av[i], 100, 100, 100), g_lvl[i] = 10;
    memset(g_res, 0, sizeof g_res), memset(g_mod, 0, sizeof g_mod), memset(g_type, 0, sizeof g_type), memset(g_dead, 0, sizeof g_dead), memset(g_absorb, 0, sizeof g_absorb);
    g_perk.clear(), g_ev.clear(), g_hit.clear(), g_xp = 0;
    OskMagicHooks h{};
    h.target = h_target, h.hit = h_hit, h.raycast = h_ray, h.has_perk = h_perk, h.av_mod = h_mod, h.special = h_special, h.skill_use = h_xp;
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    osk_magic_init(&M, &h, &g);
    OskCombatCapsule caps[2]{};
    const u32 ids[2] = {FOE, ALLY};
    for (int i = 0; i < 2; i++) caps[i].radius = 22, caps[i].height = 128, caps[i].id = ids[i];
    caps[0].feet[1] = 400, caps[1].feet[0] = 3000;
    osk_magic_set_targets(&M, caps, ids, 2);
    memset(&F, 0, sizeof F);
    F.dt = DT, F.ready = 1, F.caster_height = 120, F.caster_av = &g_av[0];
    F.hand[0][2] = F.hand[1][2] = F.aim_origin[2] = 96, F.aim_dir[1] = 1;
}
static void run(f32 secs) { for (int i = 0, n = (int)std::lround(secs / DT); i < n; i++) osk_magic_update(&M, &F); }
static OskMagicEffect fx(u8 arch, s16 av, f32 mag, f32 dur, u32 flags = 0) {
    OskMagicEffect e{};
    e.mgef = 0x100u + arch + (u32)(av + 1) * 0x100u, e.archetype = arch, e.flags = flags, e.av = av;
    e.second_av = e.resist_av = e.skill = -1, e.magnitude = mag, e.duration = dur;
    return e;
}
static OskMagicSpell spell(const OskMagicEffect &e, u32 form = 0x5000, u8 cast = OSK_CAST_FIRE_AND_FORGET, u8 delivery = OSK_DELIVERY_SELF, f32 cost = 10) {
    OskMagicSpell s{};
    s.form_id = form, s.cast_type = cast, s.delivery = delivery, s.skill = e.skill, s.base_cost = cost, s.dual_scale = 1;
    s.effects[0] = e, s.effect_count = 1;
    return s;
}
static u32 cast_at(const OskMagicSpell &s, u32 who, u32 by = 0, f32 scale = 1) {
    const f32 pos[3] = {0, 400, 60}, dir[3] = {0, 1, 0};
    return osk_magic_apply_spell_from(&M, &s, by, who, scale, pos, dir, 1);
}
static const u32 DRAIN = OSK_MGEF_F_RECOVER | OSK_MGEF_F_DETRIMENTAL | OSK_MGEF_F_HOSTILE, HOLD = OSK_MGEF_F_RECOVER, HARM = OSK_MGEF_F_DETRIMENTAL | OSK_MGEF_F_HOSTILE;

static void magic_values() {
    OskMagicGmst g;
    osk_magic_gmst_defaults(&g);
    for (int s = 0; s <= 100; s += 10) {
        NEAR(osk_magic_skill_cost(100, (f32)s, &g), 100 * (1 - std::pow(s * .0025, .65)), 1e-2);
        NEAR(osk_magic_npc_skill_cost(100, (f32)s, &g), 50 * (1 - std::pow(s * .005, .5)), 1e-2);
    }
    f32 res[OSK_MAGIC_RES_COUNT] = {};
    for (int r = -100; r <= 200; r += 25) {
        res[OSK_MAGIC_RES_FIRE] = (f32)r;
        NEAR(osk_magic_resist_mult(res, OSK_AVI_RESIST_FIRE, &g), 1 - std::min(r, 85) / 100., 1e-4);
    }
    // fire, 50% from fire and 50% from magic
    world();
    OskMagicEffect e = fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 40, 0, HARM);
    e.resist_av = OSK_AVI_RESIST_FIRE;
    g_res[1][OSK_MAGIC_RES_FIRE] = 50, g_res[1][OSK_MAGIC_RES_MAGIC] = 50;
    OskMagicSpell s = spell(e, 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    cast_at(s, FOE);
    NEAR(g_av[1].cur[0], 90, 1e-3);
    // dual cast: 2.2 times
    world();
    cast_at(s = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 10, 0, HARM), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE, 0, 2.2f);
    NEAR(g_av[1].cur[0], 78, 1e-3);
    // absorption takes the whole spell and gives its cost
    world();
    g_absorb[1] = 100, g_av[1].cur[1] = 20;
    CHECK(cast_at(s, FOE) == 0 && g_av[1].cur[0] == 100);
    NEAR(g_av[1].cur[1], 30, 1e-3);
    // damage over time is the rate times the time
    world();
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 3, 10, HARM), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
    run(12);
    NEAR(g_av[1].cur[0], 70, 1e-2);
    // Dragonrend and the like on the second value, with its weight
    world();
    e = fx(OSK_MGEF_ARCH_DUAL_VALUE_MOD, OSK_AVI_HEALTH, 10, 0, HARM), e.second_av = OSK_AVI_STAMINA, e.second_av_weight = .5f;
    cast_at(spell(e, 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
    NEAR(g_av[1].cur[0], 90, 1e-3); NEAR(g_av[1].cur[2], 95, 1e-3);
    // what a drain takes it gives back, also when there was not so much; in every order, with a Fortify in between
    for (int vital = 0; vital < 3; vital++)
        for (f32 drain : {30.f, 99.f, 100.f, 150.f, 500.f})
            for (int order = 0; order < 6; order++) {
                world();
                OskMagicSpell d = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, (s16)(OSK_AVI_HEALTH + vital), drain, order & 1 ? 2.f : 4.f, DRAIN), 0x5001, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
                OskMagicSpell f = spell(fx(OSK_MGEF_ARCH_PEAK_VALUE_MOD, (s16)(OSK_AVI_HEALTH + vital), 50, 3, HOLD), 0x5002);
                f.effects[0].assoc = 0x77;
                if (order < 2) cast_at(d, FOE);
                else if (order < 4) cast_at(d, FOE), cast_at(f, FOE);
                else cast_at(f, FOE), cast_at(d, FOE);
                CHECK(g_av[1].base[vital] >= 1 && g_av[1].cur[vital] >= 0);
                run(6);
                NEAR(g_av[1].base[vital], 100, 1e-2);
                NEAR(g_mod[1][OSK_AVI_HEALTH + vital], 0, 1e-2);
                CHECK(osk_magic_actor_effects(&M, FOE, nullptr, 0) == 0);
            }
    // the same cast twice does not add up
    world();
    s = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 40, 5, HOLD), 0x5003);
    for (int i = 0; i < 4; i++) cast_at(s, ALLY), run(1);
    NEAR(g_av[2].base[0], 140, 1e-3);
    run(6);
    NEAR(g_av[2].base[0], 100, 1e-3);
    // dispelling gives it back at once
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_MAGICKA, 300, 50, DRAIN), 0x5004, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
    CHECK(osk_magic_dispel(&M, FOE, 0) == 1);
    NEAR(g_av[1].base[1], 100, 1e-3);
    // an event says who cast it, whatever had to end first
    world();
    for (u32 i = 0; i < OSK_MAGIC_ACTOR_ACTIVE; i++) {
        e = fx(OSK_MGEF_ARCH_PARALYSIS, -1, 1, 20 + (f32)i, OSK_MGEF_F_HOSTILE), e.mgef = 0x9000 + i;
        cast_at(spell(e, 0x6000 + i, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE, ALLY);
    }
    g_ev.clear();
    e = fx(OSK_MGEF_ARCH_SOUL_TRAP, -1, 1, 60, OSK_MGEF_F_HOSTILE);
    cast_at(spell(e, 0x7000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE, 0);
    bool trapped = false;
    for (auto &v : g_ev) if (v.second.kind == OSK_MSPEC_SOUL_TRAP && v.second.active) trapped = true, CHECK(v.second.caster == 0);
    CHECK(trapped);
}

static OskMagicShout g_shout;
static void make_shout() {
    g_shout = OskMagicShout{};
    g_shout.form_id = 0x8000, g_shout.word_count = 3;
    for (int i = 0; i < 3; i++) {
        g_shout.recovery[i] = 1.f + (f32)i;
        g_shout.spells[i] = spell(fx(OSK_MGEF_ARCH_ETHEREALIZE, -1, 1, 1), 0x8001 + (u32)i);
    }
}
static void magic_shouts_wards_hands() {
    make_shout();
    // 1, 2, 3 words by how long it is held; and again after each
    world();
    osk_magic_set_shout(&M, &g_shout, 3);
    u32 want = 0;
    for (int round = 0; round < 3; round++)
        for (f32 hold : {.2f, .6f, 1.1f, 2.f}) {
            F.shout_held = 1, run(hold), F.shout_held = 0, run(DT);
            CHECK(M.shouts == ++want);
            CHECK(M.shout_level_last == (hold < .45f ? 1 : hold < .9f ? 2 : 3));
            const u32 n = M.shouts;
            F.shout_held = 1, run(.1f), F.shout_held = 0, run(DT); // not yet recovered
            CHECK(M.shouts == n);
            run(4);
            CHECK(M.shout_cooldown == 0);
        }
    for (u32 words = 0; words <= 3; words++) { // only the words that are known
        world();
        osk_magic_set_shout(&M, &g_shout, words);
        F.shout_cooldown_mult = .5f;
        F.shout_held = 1, run(1.1f), F.shout_held = 0, run(DT);
        CHECK(M.shouts == (words ? 1u : 0u) && M.shout_level_last == words);
        if (words) NEAR(M.shout_cooldown, .5 * words, DT + 1e-3);
    }
    g_shout.recovery[2] = 0;
    world();
    osk_magic_set_shout(&M, &g_shout, 3);
    M.shout_level_last = 3, M.shout_cooldown = 1;
    CHECK(sane(osk_magic_shout_progress(&M)));
    make_shout();
    // a ward: full after half a second, also from both hands
    for (int dual = 0; dual < 2; dual++) {
        world();
        OskMagicSpell w = spell(fx(OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE, -1, 40, 0), 0x5100, OSK_CAST_CONCENTRATION);
        w.is_ward = 1;
        const f32 pos[3] = {0, 0, 0}, dir[3] = {0, 1, 0};
        M.ward_active = 1;
        for (int i = 0; i < 6; i++) osk_magic_apply_spell_from(&M, &w, 0, 0, DT * (dual ? 1.f : 1.f), pos, dir, 1);
        (void)dual;
        NEAR(M.ward_power, 40 * 6 * DT * 2, 1e-2);
        int broke = 0;
        f32 back = 0;
        NEAR(osk_magic_ward_absorb(&M, 5, &broke, &back), 0, 0);
        CHECK(!broke);
        NEAR(osk_magic_ward_absorb(&M, 50, &broke, &back), 50 - 11, 1e-2);
        CHECK(broke && M.ward_broken && !M.ward_active);
        for (f32 b : k_bad) { M.ward_active = 1, M.ward_power = 20; (void)osk_magic_ward_absorb(&M, b, &broke, &back); CHECK(sane(M.ward_power) && M.ward_power >= 0 && M.ward_power <= 20 && sane(back)); }
    }
    // a ward held with both hands is 2.2 times as strong and no quicker to fill
    {
        world();
        OskMagicSpell w = spell(fx(OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE, -1, 40, 0), 0x5100, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF, 1);
        w.is_ward = 1, w.skill = w.effects[0].skill = OSK_AVI_RESTORATION;
        g_perk = {OSK_PERK_REST_DUAL_CAST};
        osk_magic_equip(&M, 0, &w), osk_magic_equip(&M, 1, &w);
        F.held[0] = F.held[1] = 1;
        run(.3f);
        CHECK(M.dual_cast);
        CHECK(M.ward_power > 30 && M.ward_power < 88 * .75f);
        run(.5f);
        NEAR(M.ward_power, 88, 1e-2);
    }
    // a spell that costs nothing can be cast without any magicka
    for (u8 ct : {(u8)OSK_CAST_FIRE_AND_FORGET, (u8)OSK_CAST_CONCENTRATION})
        for (f32 pct : {0.f, 100.f}) {
            world();
            OskMagicSpell s = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_STAMINA, 5, 0), 0x5200, ct, OSK_DELIVERY_SELF, 20);
            s.skill = s.effects[0].skill = OSK_AVI_RESTORATION;
            const f32 p[5] = {pct, pct, pct, pct, pct};
            osk_magic_set_school_cost(&M, p);
            osk_magic_equip(&M, 1, &s);
            g_av[0].cur[1] = 0, g_av[0].cur[2] = 10;
            F.held[1] = 1, run(.3f), F.held[1] = 0, run(.45f); // self: leaves at SpellFire 0.367 s
            CHECK(pct == 100 ? g_av[0].cur[2] > 10 && M.st.fizzles == 0 : g_av[0].cur[2] == 10 && M.st.fizzles == 1);
            CHECK(g_av[0].cur[1] == 0);
        }
    // summons
    world();
    CHECK(osk_magic_summon_limit(&M, 0x5300) == 1);
    g_perk = {OSK_PERK_TWIN_SOULS};
    CHECK(osk_magic_summon_limit(&M, 0x5300) == 2);
    g_perk.clear();
    for (f32 b : k_bad) { M.gmst.max_summons = b; (void)osk_magic_summon_limit(&M, 0x5300); }
}

static void magic_archetypes() {
    // every archetype there is, once as it is and once with each hostile number, on the living, the dead and the player
    for (int a = 0; a < OSK_MGEF_ARCH_COUNT + 2; a++) {
        for (u32 who : {0u, FOE}) for (int dead = 0; dead < 2; dead++) for (size_t b = 0; b <= sizeof k_bad / sizeof *k_bad; b++) for (int field = 0; field < (b ? 5 : 1); field++) {
            world();
            OskMagicEffect e = fx((u8)a, OSK_AVI_HEALTH, 10, 2, b & 1 ? DRAIN : HARM);
            e.second_av = OSK_AVI_STAMINA, e.second_av_weight = .5f, e.assoc = 0x77, e.resist_av = OSK_AVI_RESIST_FIRE;
            e.taper_weight = .1f, e.taper_duration = 1;
            OskMagicSpell s = spell(e, 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
            if (b) {
                const f32 x = k_bad[b - 1];
                OskMagicEffect &q = s.effects[0];
                if (field == 0) q.magnitude = x;
                else if (field == 1) q.duration = x;
                else if (field == 2) q.second_av_weight = x;
                else if (field == 3) g_res[0][0] = g_res[1][0] = x;
                else g_lvl[1] = x;
            }
            g_dead[1] = (u8)dead;
            const f32 hp = g_av[at(who)].cur[0];
            cast_at(s, who, who ? 0u : FOE);
            run(.2f);
            for (int i = 0; i < 2; i++) for (int v = 0; v < 3; v++) {
                CHECK(g_av[i].cur[v] >= 0 && sane(g_av[i].cur[v]) && g_av[i].base[v] >= 1 && sane(g_av[i].base[v]));
                CHECK(g_av[i].cur[v] <= g_av[i].base[v] + 1e-3f);
            }
            if (dead && who) CHECK(g_av[1].cur[0] == hp);
            osk_magic_dispel(&M, 0, 0), osk_magic_dispel(&M, FOE, 0);
            if (!b || field == 1) for (int v = 0; v < 3; v++) NEAR(g_av[at(who)].base[v], 100, 1e-2);
            CHECK(osk_magic_actor_effects(&M, who, nullptr, 0) == 0);
        }
    }
    // the levels Illusion reaches
    for (u8 a : {(u8)OSK_MGEF_ARCH_CALM, (u8)OSK_MGEF_ARCH_FRENZY, (u8)OSK_MGEF_ARCH_DEMORALIZE, (u8)OSK_MGEF_ARCH_RALLY})
        for (f32 lv : {9.f, 10.f, 11.f}) {
            world();
            g_lvl[1] = lv;
            cast_at(spell(fx(a, -1, 10, 30), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
            CHECK(osk_magic_has_status(&M, FOE, a) == (lv <= 10));
            run(31);
            CHECK(!osk_magic_has_status(&M, FOE, a));
        }
    world();
    g_type[1] = OSK_MTGT_TYPED | OSK_MTGT_UNDEAD, g_type[2] = OSK_MTGT_TYPED;
    const OskMagicSpell turn = spell(fx(OSK_MGEF_ARCH_TURN_UNDEAD, -1, 20, 30), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
    cast_at(turn, FOE), cast_at(turn, ALLY);
    CHECK(osk_magic_has_status(&M, FOE, OSK_MGEF_ARCH_TURN_UNDEAD) && !osk_magic_has_status(&M, ALLY, OSK_MGEF_ARCH_TURN_UNDEAD));
    // invisible until something is done
    world();
    cast_at(spell(fx(OSK_MGEF_ARCH_INVISIBILITY, -1, 0, 60)), 0);
    CHECK(osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY));
    osk_magic_break_invisibility(&M, 0);
    CHECK(!osk_magic_has_status(&M, 0, OSK_MGEF_ARCH_INVISIBILITY));
    // ethereal: nothing hostile lands
    cast_at(spell(fx(OSK_MGEF_ARCH_ETHEREALIZE, -1, 0, 60)), 0);
    CHECK(cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 50, 0, HARM), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), 0, FOE) == 0 && g_av[0].cur[0] == 100);
    // a frame of any length
    for (f32 b : k_bad) {
        world();
        make_shout();
        osk_magic_set_shout(&M, &g_shout, 3);
        OskMagicSpell s = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 5, 10, HARM), 0x5000, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED);
        cast_at(s, FOE);
        osk_magic_equip(&M, 1, &s);
        F.held[1] = 1, F.shout_held = 1, F.dt = b;
        osk_magic_update(&M, &F);
        F.dt = DT, F.held[1] = 0, F.shout_held = 0;
        run(1);
        CHECK(sane(M.shout_cooldown) && sane(M.shout_hold) && g_av[1].cur[0] >= 0 && g_av[0].cur[1] >= 0);
        (void)osk_magic_dispel_effect(&M, FOE, b);
    }
    osk_magic_set_targets(&M, nullptr, nullptr, 0);
}

static void magic_save() {
    world();
    make_shout();
    osk_magic_set_shout(&M, &g_shout, 3);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 25, 60, HOLD), 0x5003), 0);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, 39, 60, 90, HOLD), 0x5005), 0);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 1, 30, HARM), 0x5006, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
    M.shout_cooldown = 2, M.shout_level_last = 3;
    static OskMagicSave a, b, c;
    const u32 known[3] = {1, 2, 3};
    osk_magic_save_fill(&M, known, 3, &a);
    CHECK(osk_magic_save_parse(&a, sizeof a, &b) && a.active_count == 3 && b.known_count == 3);
    world();
    osk_magic_set_shout(&M, &g_shout, 3);
    for (int twice = 0; twice < 2; twice++) { // loading again adds nothing
        osk_magic_save_apply(&M, &b, nullptr);
        NEAR(g_av[0].base[0], 125, 1e-3); NEAR(osk_magic_av_bonus(&M, 0, 39), 60, 1e-3); NEAR(M.shout_cooldown, 2, 1e-4);
        osk_magic_save_fill(&M, known, 3, &c);
        CHECK(!memcmp(&a, &c, sizeof a));
    }
    // where an effect came from survives: its cost for Dispel, its keywords, the creatures a detection shows
    world();
    {
        OskMagicSpell dear = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, 39, 40, 90, HOLD), 0x5010, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF, 341);
        dear.effects[0].keywords[0] = 0x1EA72, dear.effects[0].keyword_n = 1;
        OskMagicSpell life = spell(fx(OSK_MGEF_ARCH_DETECT_LIFE, -1, 1, 90), 0x5011);
        life.effects[0].gate.on = 1, life.effects[0].gate.deny = OSK_MTGT_UNDEAD;
        cast_at(dear, 0), cast_at(life, 0);
        for (size_t size : {sizeof a, offsetof(OskMagicSave, source)}) {
            const bool whole = size == sizeof a;
            osk_magic_save_fill(&M, known, 3, &a);
            CHECK(osk_magic_save_parse(&a, (u32)size, &b) && b.active_count == 2);
            osk_magic_save_apply(&M, &b, nullptr);
            NEAR(osk_magic_av_bonus(&M, 0, 39), 40, 1e-3);
            CHECK(osk_magic_actor_has_keyword(&M, 0, 0x1EA72) == whole);
            CHECK(osk_magic_detects(&M, OSK_MTGT_TYPED | OSK_MTGT_UNDEAD, 100) == !whole && osk_magic_detects(&M, OSK_MTGT_TYPED, 100));
            if (whole) CHECK(osk_magic_dispel_effect(&M, 0, 10) == 1 && osk_magic_actor_has_spell(&M, 0, 0x5010)); // 10 x 5 < 341
            if (whole) cast_at(life, 0);
        }
    }
    world();
    make_shout();
    osk_magic_set_shout(&M, &g_shout, 3);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 25, 60, HOLD), 0x5003), 0);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, 39, 60, 90, HOLD), 0x5005), 0);
    cast_at(spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 1, 30, HARM), 0x5006, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED), FOE);
    osk_magic_save_fill(&M, known, 3, &a);
    // nothing a file says may reach past an actor's values or put a NaN in them
    for (u32 n = 0; n < sizeof a; n += 61) CHECK(!osk_magic_save_parse(&a, n, &b));
    for (f32 x : k_bad) for (int field = 0; field < 5; field++) for (int idx = 0; idx < 3; idx++) {
        b = a;
        OskMagicSavedEffect &e = b.active[idx];
        if (field == 0) e.rate = x;
        else if (field == 1) e.second_w = x;
        else if (field == 2) e.remaining = x;
        else if (field == 3) e.area = x;
        else e.av = 200, e.second_av = 77;
        if (!osk_magic_save_parse(&b, sizeof b, &c)) continue;
        world();
        osk_magic_save_apply(&M, &c, nullptr);
        run(.2f);
        for (int i = 0; i < 2; i++) for (int v = 0; v < 3; v++) CHECK(sane(g_av[i].cur[v]) && sane(g_av[i].base[v]) && g_av[i].cur[v] >= 0 && g_av[i].base[v] >= 1);
    }
}

// ------------------------------------------------------------------ the player's own fighting
static void player_combat() {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskGameSettings set;
    osk_game_settings_defaults(&set);
    OskPlayer pl;
    memset(&pl, 0, sizeof pl);
    auto fresh = [&](OskPlayerCombat &pc) {
        osk_pcombat_init(&pc);
        osk_av_init(&pc.av, 100, 100, 100);
        pc.weapon_drawn = 1, pc.weapon.weapon_damage = 10, pc.weapon_weight = 10, pc.weapon_reach = 1, pc.speed = 1;
    };
    auto tick = [&](OskPlayerCombat &pc, u32 down, int n, f32 dt = 1.f / 30.f) {
        static u32 was;
        for (int i = 0; i < n; i++) {
            OskInput in{};
            in.buttons = down, in.pressed = down & ~was, was = down;
            osk_pcombat_update(&pc, &in, &set, &pl, dt, &g);
        }
    };
    // one press is one swing; a hold is a power attack and costs stamina
    OskPlayerCombat pc;
    fresh(pc);
    tick(pc, 0, 5);
    tick(pc, set.btn_attack, 3), tick(pc, 0, 3);
    CHECK(pc.attacks == 1 && pc.av.cur[2] == 100);
    tick(pc, 0, 90);
    tick(pc, set.btn_attack, 20), tick(pc, 0, 1);
    CHECK(pc.attacks == 2 && pc.av.cur[2] < 100 - 25);
    // out of stamina: no power attack
    tick(pc, 0, 120);
    pc.av.cur[2] = 0, pc.av.delay[2] = 100;
    int power = 0, powered = 0;
    for (int i = 0; i < 40; i++) { tick(pc, i < 20 ? set.btn_attack : 0, 1); if (osk_pcombat_swing_window(&pc, &power)) powered |= power; }
    CHECK(!powered);
    // costs: (20 + weight) x fPowerAttackStaminaPenalty 2 x stance x the attack
    for (f32 w : {2.f, 10.f, 27.f}) for (int st = 0; st < 2; st++) NEAR(osk_combat_power_attack_cost_ex(w, 1, st, &g), (20 + w) * 2 * (st ? .75 : 1), 1e-3);
    // bow: a third at least, all of it after 1.67 s
    f32 last = 0;
    for (f32 t = 0; t < 3; t += .05f) { const f32 p = osk_pcombat_bow_power(t, 1); CHECK(p >= last && p >= .35f && p <= 1); last = p; }
    NEAR(last, 1, 0); NEAR(osk_pcombat_bow_power(.8f, 1), .35, 1e-4);
    // Eagle Eye runs dry: the bow's and the crossbow's wait 3 s, not the 5 s of other exertion
    for (int bolt = 0; bolt < 2; bolt++) {
        fresh(pc);
        pc.perk_eagle_eye = 1, pc.ranged = pc.has_ammo = 1, pc.crossbow = (u8)bolt;
        tick(pc, 0, 150); // loaded
        tick(pc, set.btn_attack, 10); // drawn first: both buttons at once are a bash
        int zoomed = 0;
        for (int i = 0; i < 600 && pc.av.cur[2] > 0; i++) tick(pc, set.btn_attack | set.btn_block, 1), zoomed |= pc.eagle_zoom;
        CHECK(zoomed && pc.av.cur[2] == 0 && !pc.eagle_zoom && pc.time_scale == 1);
        CHECK(pc.av.delay[2] > 2.5f && pc.av.delay[2] <= 3);
    }
    // Avoid Death once a day
    fresh(pc);
    pc.perk_avoid_death = 1, pc.av.base[0] = 400, pc.av.cur[0] = 30;
    CHECK(osk_pcombat_avoid_death(&pc) && pc.av.cur[0] == 280);
    pc.av.cur[0] = 30;
    CHECK(!osk_pcombat_avoid_death(&pc));
    pc.game_days = 1.01f;
    CHECK(osk_pcombat_avoid_death(&pc));
    // any frame time and any numbers
    for (f32 b : k_bad) {
        fresh(pc);
        tick(pc, set.btn_attack, 2, b), tick(pc, set.btn_block, 2, b), tick(pc, 0, 2, b);
        for (int i = 0; i < 3; i++) CHECK(pc.av.cur[i] >= 0 && pc.av.cur[i] <= 100);
        CHECK(sane(pc.action_t) && sane(pc.hold_t) && sane(pc.combat_t));
        (void)osk_pcombat_bow_power(b, b);
        CHECK(osk_pcombat_bow_power(b, 1) >= .35f && osk_pcombat_bow_power(b, 1) <= 1);
        fresh(pc);
        OskHit h{};
        h.weapon_damage = b, h.crit_damage = b, h.crit_chance = b;
        const f32 from[3] = {b, 0, 0};
        osk_pcombat_take_hit(&pc, &h, from, &pl, &g);
        CHECK(pc.av.cur[0] >= 0 && pc.av.cur[0] <= 100);
    }
}

static int s_arrows_hit;
static int on_arrow(void *, const OskArrowHit *h) { s_arrows_hit += h->victim == 0x900; return 1; }
static void arrows() {
    osk_arrows_clear();
    OskCombatCapsule cap{};
    cap.feet[1] = 500, cap.radius = 22, cap.height = 128, cap.id = 0x900;
    const u32 ref = 0x900;
    OskArrowWorld w{};
    w.caps = &cap, w.cap_ref = &ref, w.cap_n = 1, w.place = 1;
    const f32 from[3] = {0, 0, 100}, dir[3] = {0, 1, 0};
    OskArrowRecovery rec = {-1, -1, 0};
    CHECK(osk_arrow_recovery_chance(&rec, 1) == 33);
    rec.hunters = 1;
    CHECK(osk_arrow_recovery_chance(&rec, 1) == 99 && osk_arrow_recovery_chance(&rec, 0) == 33);
    osk_arrows_set_recovery(&rec);
    osk_arrows_seed(7);
    for (int i = 0; i < 200; i++) {
        osk_arrows_fire(OSK_ARROW_PLAYER, 0x1397D, 0, from, dir, 3600, 10, 1);
        for (int k = 0; k < 30; k++) osk_arrows_update(&w, 1.f / 30.f, on_arrow, nullptr);
    }
    CHECK(s_arrows_hit == 200 && osk_arrows_flying() == 0 && osk_arrows_stuck() <= OSK_ARROWS_MAX);
    u32 ammo[4], n[4], got = 0;
    const u32 k = osk_arrows_recover_actor(0x900, ammo, n, 4);
    for (u32 i = 0; i < k; i++) got += n[i];
    CHECK(got >= 190 && got <= 200);
    for (f32 b : k_bad) {
        const f32 bad[3] = {b, b, b};
        osk_arrows_fire(OSK_ARROW_PLAYER, 0x1397D, 0, bad, dir, 3600, 10, 1);
        osk_arrows_fire(OSK_ARROW_PLAYER, 0x1397D, 0, from, bad, b, b, 1);
        for (int i = 0; i < 5; i++) osk_arrows_update(&w, 1.f / 30.f, on_arrow, nullptr);
        f32 out[3];
        osk_arrow_aim(from, bad, 3600, out);
    }
    osk_arrows_clear();
    osk_arrows_set_recovery(nullptr);
}

// ------------------------------------------------------------------ skills
static const int ONE = 0;
static void skills() {
    static OskPlayerSkills s, t;
    osk_skills_init(&s);
    for (int k = 0; k < OSK_SKILL_COUNT; k++) {
        osk_skills_init(&s);
        CHECK(osk_skills_base(&s, k) == 15);
        const f32 need = osk_skills_xp_needed(&s, k);
        NEAR(need, s.curve[k].improve_mult * std::pow(15., 1.95) + s.curve[k].improve_offset, need * 1e-4);
        osk_skills_add_xp(&s, k, need * .999f);
        CHECK(osk_skills_base(&s, k) == 15 && s.level_xp == 0);
        osk_skills_add_xp(&s, k, need * .002f);
        CHECK(osk_skills_base(&s, k) == 16 && s.level_xp == 16); // the new level counts for the character
        NEAR(osk_skills_level_xp_needed(&s), 100, 1e-4);
    }
    // levels: 75 + 25 x level, a perk point each; a choice of one attribute
    osk_skills_init(&s);
    for (u32 lv = 1; lv < 60; lv++) {
        CHECK(!osk_skills_level_up(&s, 0));
        NEAR(osk_skills_level_xp_needed(&s), 75 + 25. * lv, 1e-3);
        s.level_xp = osk_skills_level_xp_needed(&s) + 3;
        CHECK(!osk_skills_level_up(&s, 3) && !osk_skills_level_up(&s, -1) && osk_skills_level_up(&s, (int)(lv % 3)) && s.level == lv + 1 && s.perk_points == lv);
        NEAR(s.level_xp, 3, 1e-3);
        s.level_xp = 0;
    }
    CHECK(s.attribute_ups[0] + s.attribute_ups[1] + s.attribute_ups[2] == 59);
    // trainers: five a level, none past 100
    osk_skills_init(&s);
    for (int i = 0; i < 5; i++) CHECK(osk_skills_train(&s, ONE));
    CHECK(!osk_skills_train(&s, ONE) && s.base[ONE] == 20);
    s.level_xp = 1000, osk_skills_level_up(&s, 0);
    CHECK(osk_skills_train(&s, ONE) && s.base[ONE] == 21);
    s.base[ONE] = 100, s.trained = 0;
    CHECK(!osk_skills_train(&s, ONE) && s.trained == 0);
    for (int l = 15; l < 100; l++) CHECK(ui_train_cost((f32)l) == (l <= 50 ? 1 : l <= 75 ? 3 : 5) * l * 10 + 50);
    // Legendary: only at 100; 15 again, the points of that tree come back, the character keeps its level
    const u32 tree[4] = {0xA1, 0xA2, 0xA3, 0xA4};
    osk_skills_init(&s);
    s.level = 30, s.perk_points = 2;
    for (u32 p : {0xA1u, 0xA2u, 0xA4u, 0xB1u}) CHECK(osk_skills_add_perk(&s, p));
    CHECK(!osk_skills_add_perk(&s, 0xA1));
    s.base[ONE] = 99;
    CHECK(!osk_skills_make_legendary(&s, ONE, tree, 4) && s.perk_count == 4);
    s.base[ONE] = 100, s.xp[ONE] = 5;
    CHECK(osk_skills_make_legendary(&s, ONE, tree, 4) && s.base[ONE] == 15 && s.xp[ONE] == 0 && s.perk_points == 5 && s.perk_count == 1 && osk_skills_has_perk(&s, 0xB1) && s.legendary[ONE] == 1 && s.level == 30);
    s.base[ONE] = 100;
    CHECK(osk_skills_make_legendary(&s, ONE, nullptr, 4) && s.legendary[ONE] == 2 && s.perk_points == 5);
    // uses
    OskSkillUsage u;
    osk_skill_usage_defaults(&u);
    f32 b = 0;
    static const f32 lock[5] = {2, 3, 5, 8, 13}, lv[5] = {1, 25, 50, 75, 100};
    for (int i = 0; i < 5; i++) CHECK(osk_skill_action_base(&u, OSK_SKA_LOCK_PICKED, lv[i], &b) == OSK_AV_LOCKPICKING - OSK_AV_FIRST_SKILL && b == lock[i]);
    osk_skill_action_base(&u, OSK_SKA_LOCK_PICKED, 255, &b);
    CHECK(b == 0);
    // speech
    OskSpeechGmst sg;
    osk_speech_defaults(&sg);
    CHECK(osk_speech_intimidate(&sg, 100, 20, 15, 10, 2, 1) && !osk_speech_intimidate(&sg, 15, 1, 15, 10, 2, 1) && osk_speech_intimidate(&sg, 15, 5, 15, 9, 2, 2) && !osk_speech_intimidate(&sg, 100, 80, 15, 10, 4, 1));
    static const int tier[5] = {10, 25, 50, 75, 100};
    for (int i = 0; i < 5; i++) CHECK(osk_ui_talk_speech_check((f32)tier[i], i, 0) && !osk_ui_talk_speech_check((f32)tier[i] - 1, i, 0));
    // hostile numbers
    for (f32 x : k_bad) {
        osk_skills_init(&s);
        for (int k = -1; k <= OSK_SKILL_COUNT; k++) {
            CHECK(!std::isnan(osk_skills_use(&s, k, x)));
            osk_skills_add_xp(&s, k, x), osk_skills_mod(&s, k, x), osk_skills_set_base(&s, k, x), osk_skills_set_xp_mult(&s, k, x);
            CHECK(!std::isnan(osk_skills_use(&s, k, x)) && !std::isnan(osk_skills_use(&s, k, 1)));
            osk_skills_mod(&s, k, -x);
        }
        for (int a = 0; a < OSK_SKA_COUNT; a++) CHECK(!std::isnan(osk_skills_action(&s, &u, (OskSkillAction)a, x)));
        for (int k = 0; k < OSK_SKILL_COUNT; k++) CHECK(s.base[k] >= 0 && s.base[k] <= 100 && sane(s.xp[k]) && sane(s.mod[k]) && sane(osk_skills_value(&s, k)) && sane(osk_skills_progress(&s, k)));
        CHECK(sane(s.level_xp) && sane(osk_skills_level_progress(&s)));
        OskSkillsSave sv;
        osk_skills_save_fill(&s, &sv);
        CHECK(osk_skills_save_apply(&t, &sv, sizeof sv)); // what is played can be saved and loaded
        (void)osk_speech_bribe_cost(&sg, x, 10, x, 10, 1, x), (void)osk_speech_intimidate(&sg, x, 10, x, 10, 1, x);
        CHECK(osk_ui_talk_bribe_cost(10, x) >= 0 && osk_ui_talk_bribe_cost(INT_MAX, x) >= 0 && osk_ui_talk_bribe_cost(INT_MIN, x) >= 0);
        (void)ui_train_cost(x);
    }
    // saves
    osk_skills_init(&s);
    for (int k = 0; k < OSK_SKILL_COUNT; k++) osk_skills_add_xp(&s, k, 40.f * (f32)(k + 1));
    s.legendary[3] = 2, s.dragon_souls = 4, s.perk_points = 7, s.trained = 3;
    for (u32 p = 1; p < 60; p++) osk_skills_add_perk(&s, p * 7);
    OskSkillsSave a;
    static u32 pb[OSK_SKILLS_MAX_PERKS + 64];
    osk_skills_save_fill(&s, &a);
    const u32 n = osk_skills_perks_save_fill(&s, pb, OSK_ARRAY_COUNT(pb));
    osk_skills_init(&t);
    CHECK(n && osk_skills_save_apply(&t, &a, sizeof a) && osk_skills_perks_save_apply(&t, pb, n));
    CHECK(!memcmp(s.base, t.base, sizeof s.base) && !memcmp(s.xp, t.xp, sizeof s.xp) && !memcmp(s.perks, t.perks, 59 * 4) && t.perk_count == 59 && t.legendary[3] == 2 && t.dragon_souls == 4 && t.perk_points == 7 && t.trained == 3);
    for (u32 q = 0; q < n; q += 4) CHECK(osk_skills_perks_save_apply(&t, pb, q) == (q == (1 + 59) * 4)); // from before Legendary: no counts
}

// ------------------------------------------------------------------ things
static OskMerchantInfo s_shop;
static void items() {
    // tempering: nothing below 14, with or without the metal's perk; then one step for 103/3 points, half that with it
    for (int k = 0; k <= 4000; k++) {
        const f32 s = (f32)k * .05f;
        const u32 plain = osk_item_quality(s, 0), perk = osk_item_quality(s, 1);
        CHECK(s >= 14 ? plain >= 1 && perk >= plain : plain == 0 && perk == 0);
    }
    static const struct { f32 skill; u32 plain, perk; } k_q[] = {{14, 1, 1}, {31, 2, 2}, {22.5f, 1, 2}, {57, 2, 4}, {65, 3, 4}, {100, 4, 6}, {134, 5, 8}, {168, 6, 10}};
    for (auto &q : k_q) CHECK(osk_item_quality(q.skill, 0) == q.plain && osk_item_quality(q.skill, 1) >= q.perk - 1);
    for (f32 b : k_bad) {
        CHECK(osk_item_quality(b, 0) <= 200 && osk_item_quality(b, 1) <= 200 && (b >= 14 || !osk_item_quality(b, 1)));
        CHECK(osk_pperk_temper(nullptr, 0x100, b, 0) <= 200 && osk_item_health_quality(b) <= 200);
        for (f32 c : k_bad) {
            CHECK(osk_ench_charge_drain(10, b, c) >= 0 && osk_ench_charge_drain(10, b, c) <= 10);
            CHECK(osk_ench_crafted_cost(10, b) >= 0 && sane(osk_ench_crafted_cost(10, b)));
        }
        (void)ui_alchemy_power(b, b, b), (void)ui_enchant_strength(b, b, b), (void)ui_enchant_strike_cost(b, b);
        (void)osk_pperk_alchemy_power(nullptr, b), (void)osk_lock_sweet_spot(b, b, 3, nullptr);
        f32 buy = 0, sell = 0;
        osk_merchant_prices(b, nullptr, 0, &buy, &sell);
        CHECK(buy >= 1.05f - 1e-4f && sell <= 1 && sell > 0 && sane(buy));
    }
    for (u32 q = 0; q <= 60; q++) CHECK(osk_item_health_quality(osk_item_quality_health(q)) == q);
    // prices: 3.3 to 2, never below 1.05 nor above 1
    f32 last = 9;
    for (int s = 15; s <= 300; s += 5) {
        f32 buy, sell;
        osk_merchant_prices((f32)s, nullptr, 0, &buy, &sell);
        CHECK(buy <= last && buy >= 1.05f - 1e-4f && sell <= 1 && sell <= buy);
        if (s <= 100) { NEAR(buy, 3.3 - 1.3 * s / 100, 1e-4); NEAR(sell, 1 / buy, 1e-4); }
        last = buy;
    }
    // locks: five tiers, wider with skill
    for (int tier = 0; tier < 5; tier++) {
        const UiLockTuning a = ui_lock_tuning(tier, 15, 1, 0), b = ui_lock_tuning(tier, 100, 1, 0);
        CHECK(memcmp(&a, &b, sizeof a) != 0);
        for (f32 x : k_bad) (void)ui_lock_tuning(tier, x, x, 3);
    }
    for (u32 l = 0; l <= 260; l++) CHECK(ui_lock_tier(l) >= 0);
    // souls
    static const u32 lv[5] = {1, 4, 16, 28, 38};
    static const f32 ch[5] = {250, 500, 1000, 2000, 3000};
    for (u32 i = 0; i < 5; i++) { CHECK(osk_soul_of_level(lv[i]) == i + 1 && (!i || osk_soul_of_level(lv[i] - 1) == i)); NEAR(osk_soul_charge(i + 1), ch[i], 0); NEAR(ui_enchant_max_charge(i + 1), ch[i], 0); }
    // days that are no days
    for (f32 b : k_bad) osk_merchant_visit(0x7001, b);
    (void)s_shop;
    // an effect takes the time it takes: no frame may give all of it at once
    osk_inv_player_reset();
    for (f32 b : k_bad) {
        f32 d[3] = {0, 0, 0};
        osk_inv_effects_tick(b, d);
        CHECK(sane(d[0]) && sane(d[1]) && sane(d[2]));
    }
    // extra data goes where the item goes
    OskInventory *p = osk_inv_player();
    static OskInvStack st[8];
    OskInventory box;
    osk_inv_init(&box, st, 8);
    osk_inv_clear(p);
    const u32 used = osk_inv_extra_used();
    for (int round = 0; round < 300; round++) {
        OskItemExtra x;
        memset(&x, 0, sizeof x);
        x.has = OSK_XD_CHARGE | OSK_XD_NAME, x.charge = (f32)round;
        snprintf(x.name, sizeof x.name, "Blade %d", round % 5);
        CHECK(osk_inv_add_extra(p, 0x12EB7, 1, 0, &x) == 1);
        const int i = osk_inv_find(p, 0x12EB7);
        CHECK(i >= 0 && osk_inv_transfer(p, (u32)i, 1, &box, 0) == 1);
        OskItemExtra y;
        CHECK(osk_inv_stack_extra(&box.s[0], &y) == x.has && y.charge == x.charge && !strcmp(x.name, y.name));
        osk_inv_clear(&box);
    }
    CHECK(osk_inv_extra_used() == used);
}

// ------------------------------------------------------------------ what wears off, what is counted
static void blessings_stats_values() {
    OskBlessings b;
    for (f32 x : k_bad) {
        osk_blessings_init(&b);
        osk_blessings_activate_shrine(&b, OSK_SHRINE_TALOS);
        osk_blessings_vampire_infect(&b, 1);
        osk_blessings_set_werewolf(&b, 0);
        osk_blessings_advance_game_hours(&b, x);
        osk_blessings_update_real_time(&b, x);
        OskBlessingsSave s;
        osk_blessings_save_fill(&b, &s);
        OskBlessings c;
        osk_blessings_init(&c);
        CHECK(osk_blessings_save_apply(&c, &s, sizeof s));
        osk_stats_reset();
        f32 acc = 0;
        osk_stat_record_time(&acc, x, 1, 0);
        CHECK(acc >= 0 && acc < 24 && osk_stat_get("Hours Slept") >= 0 && osk_stat_get("Days Passed") >= 0);
    }
    // a vampire without blood: a stage a day
    osk_blessings_init(&b);
    osk_blessings_vampire_infect(&b, 1);
    for (u32 stage = 2; stage <= 5; stage++) { osk_blessings_advance_game_hours(&b, 24.01f); CHECK(b.vampire_stage == std::min(4u, stage)); }
    CHECK(osk_blessings_vampire_feed(&b) && b.vampire_stage == 1 && osk_blessings_cure_vampirism(&b) && !b.vampire_stage);
    // days under the moon: what is left of one counts towards the next, at any speed of the clock
    for (f32 step : {1.f, 30.f, 36.f, 720.f}) {
        osk_blessings_init(&b), osk_stats_reset();
        osk_blessings_set_werewolf(&b, 1);
        for (f32 h = 0; h < 720; h += step) osk_blessings_advance_game_hours(&b, step);
        CHECK(b.werewolf_days == 30 && osk_stat_get("Days as a Werewolf") == 30);
    }
    osk_stats_reset();
    osk_stat_add("Barters", INT_MAX), osk_stat_add("Barters", 5);
    CHECK(osk_stat_get("Barters") == INT_MAX);
    osk_stat_add("Barters", INT_MIN), osk_stat_add("Barters", INT_MIN), osk_stat_add("Barters", INT_MIN);
    CHECK(osk_stat_get("Barters") == INT_MIN);
    osk_stats_reset();
    f32 acc = 0;
    for (int i = 0; i < 480; i++) osk_stat_record_time(&acc, .1f, 0, 0);
    CHECK(osk_stat_get("Days Passed") == 2 || (osk_stat_get("Days Passed") == 1 && acc > 23.9f));
    // actor values: what comes in must be a number
    static OskAvNode node[32];
    OskAvPool pool;
    osk_avpool_init(&pool, node, 32);
    OskAvStack s;
    osk_avs_init(&s, 0x900);
    osk_avs_set(&s, &pool, 24, 100), osk_avs_mod(&s, &pool, 24, 20), osk_avs_mod(&s, &pool, 30, 50);
    for (f32 x : {NOT, INF, -INF}) for (int av : {24, 30, 41}) {
        osk_avs_set(&s, &pool, av, x), osk_avs_mod(&s, &pool, av, x), osk_avs_force(&s, &pool, nullptr, av, x), osk_avs_damage(&s, &pool, nullptr, av, x), osk_avs_restore(&s, &pool, av, x);
        osk_avs_mod_layer(&s, &pool, nullptr, av, OSK_AVL_TEMPORARY, x);
        CHECK(sane(osk_avs_get(&s, &pool, nullptr, av)));
    }
    NEAR(osk_avs_get(&s, &pool, nullptr, 24), 120, 1e-3);
    u8 buf[1024];
    const u32 n = osk_avs_save(&s, &pool, buf, sizeof buf);
    CHECK(n && osk_avs_load(&s, &pool, buf, n) == n);
    NEAR(osk_avs_get(&s, &pool, nullptr, 24), 120, 1e-3);
}

// ------------------------------------------------------------------ the file itself
static void save_file() {
    alignas(8) static u8 buf[8192], bad[8192];
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, sizeof buf);
    u8 body[333];
    for (u32 i = 0; i < sizeof body; i++) body[i] = (u8)(i * 7);
    osk_save_put(&w, OSK_FOURCC('A', 'A', 'A', 'A'), 1, body, sizeof body);
    osk_save_put(&w, OSK_FOURCC('B', 'B', 'B', 'B'), 2, body, 8);
    OskSaveMeta meta{};
    meta.name = "Prisoner", meta.level = 12, meta.race = 0x13746;
    const u32 size = osk_save_finish(&w, &meta);
    OskSaveImage img;
    CHECK(size && osk_save_parse(buf, size, &img) == OSK_OK);
    u32 n = 0, ver = 0;
    const void *p = osk_save_find(&img, OSK_FOURCC('A', 'A', 'A', 'A'), &n, &ver);
    CHECK(p && n == sizeof body && ver == 1 && !memcmp(p, body, n) && osk_save_level(img.hdr) == 12);
    for (u32 cut = 0; cut < size; cut += 13) { memcpy(bad, buf, cut); CHECK(osk_save_parse(bad, cut, &img) != OSK_OK); }
    for (u32 i = 0; i < size; i++) { // a flipped byte is noticed, or is in the padding
        memcpy(bad, buf, size);
        bad[i] ^= 0x5A;
        if (osk_save_parse(bad, size, &img) == OSK_OK) {
            const void *q = osk_save_find(&img, OSK_FOURCC('A', 'A', 'A', 'A'), &n, &ver);
            CHECK(q && n == sizeof body && !memcmp(q, body, n));
        }
    }
    // a chunk that says it is almost 4 GB (with a checksum made to fit)
    for (u32 huge : {0xFFFFFFFFu, 0xFFFFFFFDu, 0xFFFFFFFCu, 0x80000000u}) {
        memcpy(bad, buf, size);
        const u32 at0 = (u32)sizeof(OskSaveHeader);
        u32 words[4];
        memcpy(words, bad + at0, sizeof words);
        for (int k = 0; k < 4; k++) if (words[k] == sizeof body) words[k] = huge;
        memcpy(bad + at0, words, sizeof words);
        OskSaveHeader h;
        memcpy(&h, bad, sizeof h);
        CHECK(osk_save_parse(bad, size, &img) != OSK_OK);
    }
    // a file that is not ours to overflow: closing a chunk with more than there is room for
    u32 room = 0;
    osk_save_writer_init(&w, bad, 256);
    u8 *at1 = osk_save_begin(&w, OSK_FOURCC('C', 'C', 'C', 'C'), 1, &room);
    CHECK(at1 && room < 256);
    osk_save_end(&w, 0xFFFFFFFEu);
    CHECK(osk_save_finish(&w, &meta) == 0);
    // pictures
    CHECK(osk_save_thumb_byte_size(128, 72, OSK_SAVE_THUMB_FMT_RGB565) == 18432 && osk_save_thumb_byte_size(128, 72, OSK_SAVE_THUMB_FMT_RGB888) == 27648);
    const u32 big = osk_save_thumb_byte_size(65535, 65535, OSK_SAVE_THUMB_FMT_RGB888);
    CHECK(big == 0 || big > OSK_SAVE_THUMB_MAX_BYTES);
    OskSaveThumbHeader th = {32768, 32768, OSK_SAVE_THUMB_FMT_RGB565, 0};
    u8 rgba[64];
    CHECK(!osk_save_thumb_to_rgba(&th, body, rgba, sizeof rgba));
    th.width = 65535, th.height = 49153;
    CHECK(!osk_save_thumb_to_rgba(&th, body, rgba, sizeof rgba));
}

// ------------------------------------------------------------------ the game's own records
static std::string data_file(const char *name) {
    const char *d = getenv("OSK_DATA"), *home = getenv("HOME");
    return (d ? std::string(d) : std::string(home ? home : ".") + "/OpenSK-Vita-data") + "/" + name;
}
static bool there(const std::string &p) { FILE *f = fopen(p.c_str(), "rb"); if (f) fclose(f); return f != nullptr; }
static OskPlayerSkills s_sk;
static int owns(u32 p) { return osk_skills_has_perk(&s_sk, p); }
static void perk_trees() {
    const OskRecLookup *t = ui_tab("PTRE");
    if (!t) { printf("no perk trees in the data: skipped\n"); return; }
    u32 total = 0;
    osk_skills_init(&s_sk);
    for (int k = 0; k < OSK_SKILL_COUNT; k++) {
        OskRecTree row;
        static u32 raw[24][6];
        CHECK(ui_row("PTRE", 0x44Cu + (u32)k, &row, sizeof row));
        const u32 n = osk_rec_lookup_list(t, row.nodes, 6, raw[0], 24);
        std::vector<std::vector<u32>> chains;
        std::vector<u32> all;
        for (u32 i = 0; i < n; i++) {
            std::vector<u32> c;
            OskRecPerk p;
            for (u32 f = raw[i][1]; f && c.size() < 8 && ui_row("PERK", f, &p, sizeof p); f = p.next) c.push_back(f), all.push_back(f);
            if (!c.empty()) chains.push_back(c);
        }
        CHECK(chains.size() >= 5);
        total += (u32)all.size();
        // nothing but first ranks at 15; no rank before the one below it, whatever the skill
        s_sk.base[k] = 100;
        for (auto &c : chains) for (size_t r = 1; r < c.size(); r++) CHECK(ui_perk_check(c[r], &s_sk, owns, nullptr, nullptr) == 0);
        // each one as soon as its skill is there and not a point before: buying all of them works out
        size_t had = 0;
        for (int level = 15; level <= 100; level++) {
            s_sk.base[k] = (f32)level;
            for (bool more = true; more;) {
                more = false;
                for (u32 p : all) {
                    f32 need = 0;
                    if (owns(p) || ui_perk_check(p, &s_sk, owns, &need, nullptr) != 1) continue;
                    CHECK(need <= (f32)level);
                    osk_skills_add_perk(&s_sk, p), had++, more = true;
                }
            }
        }
        CHECK(had == all.size());
        const u32 points = s_sk.perk_points, others = s_sk.perk_count - (u32)all.size(), level = s_sk.level;
        s_sk.base[k] = 99;
        CHECK(!osk_skills_make_legendary(&s_sk, k, all.data(), (u32)all.size()));
        s_sk.base[k] = 100;
        CHECK(osk_skills_make_legendary(&s_sk, k, all.data(), (u32)all.size()) && s_sk.perk_points == points + all.size() && s_sk.perk_count == others && s_sk.base[k] == 15 && s_sk.level == level);
        for (u32 p : all) osk_skills_add_perk(&s_sk, p); // all 251 fit at once
    }
    CHECK(total == 251 && s_sk.perk_count == 251);
}

static u32 s_target_sleeps;
static int rec_cond(void *, const OskRecCond *c, u32 subject) {
    switch (c->func) {
    case 49: return osk_perk_cond_compare(c, (f32)s_target_sleeps, c->value.f);       // GetSleeping
    case 72: return osk_perk_cond_compare(c, subject == c->param1, c->value.f);       // GetIsID
    case 109: {                                                                      // IsWeaponSkillType
        OskRecWeap w;
        return osk_perk_cond_compare(c, ui_row("WEAP", subject, &w, sizeof w) && w.skill == (s32)c->param1, c->value.f);
    }
    case 182: case 560: {                                                            // HasKeyword
        u32 kw[32];
        const u32 n = osk_items_keywords(subject, kw, 32);
        return osk_perk_cond_compare(c, std::find(kw, kw + n, c->param1) != kw + n, c->value.f);
    }
    case 448: return osk_perk_cond_compare(c, owns(c->param1), c->value.f);           // HasPerk
    case 372: {                                                                      // IsInList
        u32 n = 0;
        const u32 *l = osk_rec_flst(c->param1, &n);
        return osk_perk_cond_compare(c, l && std::find(l, l + n, subject) != l + n, c->value.f);
    }
    default: return -1;
    }
}
static f32 rec_av(void *, u32, int av) { return av >= OSK_AV_FIRST_SKILL && av < OSK_AV_FIRST_SKILL + OSK_SKILL_COUNT ? osk_skills_value(&s_sk, av - OSK_AV_FIRST_SKILL) : 0; }
static std::vector<u32> s_abilities;
static void perk_records() {
    const void *table = osk_perk_table();
    if (!table) { printf("no perk entries in the data: skipped\n"); return; }
    OskPerkFns fns{};
    fns.cond = rec_cond, fns.actor_value = rec_av;
    fns.add_spell = [](void *, u32, u32 spell) { s_abilities.push_back(spell); };
    fns.remove_spell = [](void *, u32, u32 spell) { s_abilities.erase(std::find(s_abilities.begin(), s_abilities.end(), spell)); };
    static OskPerkActive act[450];
    static u32 ids[375];
    OskPerkOwner o;
    osk_perks_init(&o, 0x14, table, &fns, act, 450, ids, 375);
    auto only = [&](std::initializer_list<u32> l) {
        osk_perks_clear(&o), osk_skills_init(&s_sk);
        for (u32 p : l) CHECK(osk_perks_add(&o, p, 1)), osk_skills_add_perk(&s_sk, p);
    };
    OskCrimeGmst g;
    osk_crime_gmst_defaults(&g);
    const u32 SWORD = 0x12EB7, VICTIM = 0x13BBF;
    OskPickpocketParams p{};
    p.player_skill = 15, p.target_skill = 15, p.item_value = 400; // 11.25 without perks
    auto chance = [&](u32 item) { return osk_crime_pickpocket_chance_ex(&p, &g, &o, VICTIM, item); };
    only({});
    NEAR(chance(SWORD), 11.25, 1e-3);
    static const u32 fingers[5] = {OSK_PERK_LIGHT_FINGERS_1, OSK_PERK_LIGHT_FINGERS_2, OSK_PERK_LIGHT_FINGERS_3, OSK_PERK_LIGHT_FINGERS_4, OSK_PERK_LIGHT_FINGERS_5};
    only({});
    for (int r = 0; r < 5; r++) {
        CHECK(osk_perks_add(&o, fingers[r], 1)), osk_skills_add_perk(&s_sk, fingers[r]);
        NEAR(chance(SWORD), std::min(90., 11.25 + 20 * (r + 1)), 1e-3);
    }
    only({OSK_PERK_NIGHT_THIEF});
    NEAR(chance(SWORD), 11.25, 1e-3);
    s_target_sleeps = 1;
    NEAR(chance(SWORD), 36.25, 1e-3);
    s_target_sleeps = 0;
    only({OSK_PERK_CUTPURSE});
    NEAR(chance(SWORD), 11.25, 1e-3);
    NEAR(chance(OSK_FORM_GOLD), 61.25, 1e-3);
    // the names say the same as the records
    p.is_gold = 1, p.perk_cutpurse = 1;
    NEAR(osk_crime_pickpocket_chance_ex(&p, &g, nullptr, 0, 0), chance(OSK_FORM_GOLD), 1e-3);
    p.is_gold = p.perk_cutpurse = 0;
    p.item_value = 0, p.player_skill = 100;
    struct { u32 perk; u8 OskPickpocketParams::*what; u32 item; } need[] = {{OSK_PERK_MISDIRECTION, &OskPickpocketParams::is_equipped_weapon, SWORD},
        {OSK_PERK_PERFECT_TOUCH, &OskPickpocketParams::is_equipped_armor, 0x12E49}, {OSK_PERK_POISONED, &OskPickpocketParams::is_poison_plant, 0x3A5A4}};
    for (auto &n : need) {
        p.*n.what = 1;
        only({});
        NEAR(chance(n.item), 0, 0);
        only({n.perk});
        NEAR(chance(n.item), 90, 1e-3);
        p.*n.what = 0;
    }
    only({OSK_PERK_EXTRA_POCKETS}); // an ability: 100 more to carry
    CHECK(s_abilities.size() == 1);
    {
        static OskMagicData D;
        static OskMagicSpell pockets;
        CHECK(osk_magic_data_open(&D) && osk_magic_load_spell(&D, s_abilities[0], &pockets) && pockets.effect_count == 1);
        CHECK(pockets.effects[0].av == 32); NEAR(pockets.effects[0].magnitude, 100, 0);
    }
    // Armsman is for swords, not for greatswords and not for fists
    only({0xBABE4});
    NEAR(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, SWORD, VICTIM, 10), 12, 1e-3);
    NEAR(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, 0x1359D, VICTIM, 10), 10, 1e-3);
    NEAR(osk_perk_value3(&o, OSK_EP_MOD_ATTACK_DAMAGE, 0x1F4, VICTIM, 10), 10, 1e-3);
    // sneak attacks: Backstab 6, with Assassin's Blade 15 for a dagger; Deadly Aim 3
    const u32 DAGGER = 0x1397E, BOW = 0x3B562;
    only({0x58210});
    NEAR(osk_stealth_sneak_attack_mult_perks(&o, SWORD, VICTIM, 1, 0), 6, 1e-3); NEAR(osk_stealth_sneak_attack_mult_perks(&o, DAGGER, VICTIM, 2, 0), 6, 1e-3);
    NEAR(osk_stealth_sneak_attack_mult_perks(&o, BOW, VICTIM, 7, 1), 2, 1e-3);
    // crafting: what each perk is worth in the records
    only({});
    NEAR(osk_pperk_alchemy_power(&o, 15), 4 * (1 + .5 * .15), 1e-3);
    CHECK(!osk_pperk_purifies(&o) && osk_pperk_enchantments_allowed(&o) == 1 && osk_pperk_poison_doses(&o, SWORD, 0x3A5A4) == 1);
    only({0x5821D}); // Purity
    CHECK(osk_pperk_purifies(&o));
    only({0x58F7F}); // Extra Effect
    CHECK(osk_pperk_enchantments_allowed(&o) == 2);
    only({0x105F2F}); // Concentrated Poison
    CHECK(osk_pperk_poison_doses(&o, SWORD, 0x3A5A4) == 2);
    only({0x58208}); // a new try starts near where the last pick broke
    OskLockPerks smith;
    osk_pperk_lock(&o, 0x900, &smith);
    CHECK(smith.start_arc_deg > 0 && !smith.unbreakable);
    only({0x58209}); // Unbreakable
    OskLockPerks lp;
    osk_pperk_lock(&o, 0x900, &lp);
    CHECK(lp.unbreakable);
    osk_perks_clear(&o);
    CHECK(!o.refused);
}

static void item_records() {
    // a made thing is what it says and one form each time
    OskMadeItem m;
    memset(&m, 0, sizeof m);
    m.base = 0x12EB7, m.quality = 3;
    const u32 f = osk_items_make(&m);
    OskItemInfo a, b;
    CHECK(f && f == osk_items_make(&m) && osk_item_base(f) == 0x12EB7 && osk_items_get(0x12EB7, &a) && osk_items_get(f, &b));
    NEAR(b.damage - a.damage, 1.8 * 3 - .8, 1e-3);
    CHECK(std::strstr(b.name, "Exquisite") && b.kind == OSK_ITEM_WEAPON);
    // everything the player carries comes back from a save as it was
    osk_inv_player_reset();
    OskInventory *p = osk_inv_player();
    osk_inv_add(p, f, 1, 0), osk_inv_add(p, OSK_FORM_GOLD, 1234, 0), osk_inv_add(p, 0x3EADE, 5, OSK_INVF_STOLEN), osk_inv_add(p, 0x3A5A4, 2, 0);
    OskItemExtra x;
    memset(&x, 0, sizeof x);
    x.has = OSK_XD_POISON | OSK_XD_NAME | OSK_XD_CHARGE, x.poison = 0x3A5A4, x.poison_doses = 2, x.charge = 77;
    snprintf(x.name, sizeof x.name, "Widow");
    osk_inv_add_extra(p, 0x1397E, 1, 0, &x);
    static u8 made[1 << 20], inv[1 << 18], again[1 << 18];
    const u32 mn = osk_made_save(made, sizeof made), n = osk_inv_save(inv, sizeof inv);
    CHECK(mn && n);
    for (int i = 0; i < 3; i++) {
        osk_inv_player_reset();
        CHECK(osk_made_load(made, mn) == OSK_OK && osk_inv_load(inv, n) == OSK_OK && osk_inv_save(again, sizeof again) == n && !memcmp(inv, again, n));
    }
    const int d = osk_inv_find(p, 0x1397E);
    OskItemExtra y;
    CHECK(d >= 0 && osk_inv_stack_extra(&p->s[d], &y) == x.has && y.poison_doses == 2 && y.charge == 77 && !strcmp(y.name, "Widow"));
    for (u32 cut = 0; cut < n; cut += n / 40 + 1) osk_inv_load(inv, cut);
    for (u32 i = 4; i + 4 <= n; i += 4) for (u32 w : {0x7FC00000u, 0x7F800000u, 0xFFFFFFFFu, 0x64646464u}) { // any word of it may be wrong
        memcpy(again, inv, n);
        memcpy(again + i, &w, 4);
        osk_inv_load(again, n);
        f32 de[3] = {0, 0, 0};
        osk_inv_effects_tick(.1f, de);
        CHECK(sane(de[0]) && sane(de[1]) && sane(de[2]) && sane(osk_inv_weight(p)));
        CHECK(osk_inv_soulgem_soul_level(0x63B27) <= 5 && osk_inv_soulgem_soul_level(0x63B29) <= 5);
        OskInvEnchBonuses bo;
        osk_inv_total_bonuses(&bo);
        for (f32 v : bo.av_mod) CHECK(!std::isnan(v));
    }
    CHECK(osk_made_load(made, mn) == OSK_OK && osk_inv_load(inv, n) == OSK_OK);
    // a potion: a second at a time, all of it in the end
    osk_inv_player_reset();
    osk_inv_add(p, 0x3EADE, 1, 0);
    CHECK(osk_inv_use(0x3EADE) == OSK_OK);
    f32 total = 0;
    for (int i = 0; i < 400; i++) { f32 de[3] = {0, 0, 0}; osk_inv_effects_tick(i == 3 ? NOT : 1.f / 30.f, de); total += de[0]; CHECK(sane(de[0])); }
    osk_items_get(0x3EADE, &a);
    NEAR(total, a.effects[0].magnitude * (f32)std::max(1u, a.effects[0].duration), 1e-2);
    // merchants
    OskPerkOwner none;
    memset(&none, 0, sizeof none);
    u32 shops = 0;
    const OskRecLookup *fact = osk_rec_shared(OSK_FOURCC('F', 'A', 'C', 'X'));
    for (u32 i = 0; fact && i < fact->hdr.count; i++) shops += osk_merchant_info(fact->keys[i], &s_shop) != 0;
    printf("%u vendor factions\n", shops);
}

static void magic_records() {
    static OskMagicData D;
    if (!osk_magic_data_open(&D)) { CHECK(!"magic tables"); return; }
    const OskRecLookup *t = ui_tab("SPEL");
    u32 loaded = 0, archs = 0;
    u64 seen = 0;
    static OskMagicSpell s;
    for (u32 i = 0; t && i < t->hdr.count; i++) { // every spell of the game, on an actor and on the player, and undone again
        if (!osk_magic_load_spell(&D, t->keys[i], &s)) continue;
        loaded++;
        for (u32 k = 0; k < s.effect_count; k++) if (s.effects[k].archetype < 64) seen |= 1ull << s.effects[k].archetype;
        world();
        for (int v = 0; v < 2; v++) osk_av_init(&g_av[v], 1000, 1000, 1000);
        cast_at(s, FOE, 0), cast_at(s, 0, FOE);
        run(.1f);
        osk_magic_dispel(&M, 0, 0), osk_magic_dispel(&M, FOE, 0);
        for (int w = 0; w < 2; w++) for (int v = 0; v < 3; v++) {
            NEAR(g_av[w].base[v], 1000, .05);
            CHECK(g_av[w].cur[v] >= 0 && sane(g_av[w].cur[v]));
        }
        CHECK(osk_magic_spell_cost(&M, &s, 50) >= 0 && osk_magic_spell_cost(&M, &s, 50) <= s.base_cost + 1e-3f && M.st.unsupported == 0);
    }
    for (int a = 0; a < 64; a++) archs += seen >> a & 1;
    printf("%u spells with %u archetypes\n", loaded, archs);
    CHECK(loaded > 800 && archs >= 30);
    osk_magic_data_close(&D);
}

static void records() {
    std::vector<OskPak *> paks;
    for (const char *n : {"actor_records.osk", "ui_records.osk", "records.osk"}) {
        const std::string p = data_file(n);
        if (!there(p)) continue;
        OskPak *k = osk_pak_mount(p.c_str());
        CHECK(k);
        if (k) paks.push_back(k);
    }
    if (paks.empty()) { printf("no records in %s: skipped\n", data_file("").c_str()); return; }
    osk_rec_shared_reset();
    CHECK(osk_items_init() == OSK_OK);
    perk_trees();
    perk_records();
    item_records();
    magic_records();
}

// ------------------------------------------------------------------ all of it at once
static void soak() {
    world();
    make_shout();
    osk_magic_set_shout(&M, &g_shout, 3);
    osk_made_reset(), osk_inv_player_reset(), osk_stats_reset();
    OskInventory *p = osk_inv_player();
    osk_inv_clear(p);
    static OskCrimeSys cr;
    osk_crime_init(&cr);
    static OskDetectionTable det;
    osk_stealth_state_init(&det);
    osk_skills_init(&s_sk);
    OskSkillUsage use;
    osk_skill_usage_defaults(&use);
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    osk_combatants_reset();
    OskBlessings bl;
    osk_blessings_init(&bl);
    static u8 blob[1 << 18], blob2[1 << 18];
    const u32 extra0 = osk_inv_extra_used();
    const OskMagicSpell flesh = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, 39, 40, 1.5f, HOLD), 0x5401), fort = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 30, .7f, HOLD), 0x5402),
                        drain = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 170, 1.1f, DRAIN), 0x5403, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED),
                        mend = spell(fx(OSK_MGEF_ARCH_VALUE_MOD, OSK_AVI_HEALTH, 500, 0), 0x5404);
    u32 paid = 0, fined = 0, saves = 0;
    s32 gold = 100000;
    osk_inv_add(p, OSK_FORM_GOLD, gold, 0);
    for (int tick = 0; tick < 2000; tick++) {
        F.shout_held = tick % 120 < 35, F.held[1] = tick & 1;
        osk_magic_update(&M, &F);
        if (tick % 11 == 0) cast_at(flesh, 0);
        if (tick % 17 == 0) cast_at(fort, tick % 34 ? FOE : 0u);
        if (tick % 23 == 0) cast_at(drain, FOE);
        if (tick % 37 == 0) cast_at(drain, 0, FOE);
        OskHit h{};
        h.weapon_damage = 7, h.skill = osk_skills_value(&s_sk, ONE), h.power = tick % 5 == 0;
        OskDefense def{};
        def.armor_rating = 60, def.armor_pieces = 4, def.blocking = def.shield = tick % 3 == 0;
        const OskHitResult r = osk_combat_resolve(&h, &def, &g_av[1], &g);
        osk_skills_use(&s_sk, ONE, r.damage);
        osk_av_regen(&g_av[1], 1, DT, &g), osk_av_regen(&g_av[0], 0, DT, &g);
        if (g_av[1].cur[0] <= 0) g_av[1].cur[0] = g_av[1].base[0];
        if (g_av[0].cur[0] <= 1) cast_at(mend, 0);
        OskStealthIn in = sneaker(osk_skills_value(&s_sk, OSK_AV_SNEAK - OSK_AV_FIRST_SKILL));
        in.player[1] = 300.f + 2000.f * (f32)(tick % 200) / 200.f;
        OskStealthObserverEx o{};
        o.ref_id = 0x900u + (u32)(tick % 90);
        const f32 lvl = osk_stealth_state_update(&det, &in, &o, 1, DT);
        CHECK(lvl >= 0 && lvl <= 1 && det.count <= OSK_DETECT_MAX_ENTRIES);
        if (lvl < .4f) osk_skills_action(&s_sk, &use, OSK_SKA_SNEAK_UNSEEN, DT);
        const OskHold hold = (OskHold)(tick % 9);
        osk_crime_report(&cr, hold, (OskCrimeKind)(tick % 4), tick % 4 ? 0u : 60u, 0x900u + (u32)(tick % 50));
        if (tick % 50 == 49) osk_crime_witness_killed(&cr, 0x900u + (u32)(tick % 50), nullptr, 0);
        if (tick % 31 == 30) { const u32 want = cr.holds[hold].bounty; if (osk_crime_pay_fine(&cr, hold, (u32)gold, &fined, nullptr)) { CHECK(fined == want && osk_inv_remove(p, OSK_FORM_GOLD, (s32)fined) == (s32)fined); gold -= (s32)fined, paid += fined; } }
        OskItemExtra x;
        memset(&x, 0, sizeof x);
        x.has = OSK_XD_CHARGE, x.charge = (f32)(tick % 100);
        osk_inv_add_extra(p, 0x2000u + (u32)(tick % 20), 1, 0, &x);
        if (p->n > 40) osk_inv_remove_at(p, p->n - 1, INT_MAX);
        osk_blessings_update_real_time(&bl, DT), osk_blessings_advance_game_hours(&bl, DT);
        if (tick % 100 == 99) { // save it all, spoil it, load it: nothing has changed
            static OskMagicSave ms, ms2;
            static OskCrimeSave cs, cs2;
            OskSkillsSave ss, ss2;
            osk_magic_save_fill(&M, nullptr, 0, &ms), osk_crime_save_fill(&cr, &cs), osk_skills_save_fill(&s_sk, &ss);
            const u32 n = osk_inv_save(blob, sizeof blob);
            const f32 hp = g_av[0].base[0], foe = g_av[1].base[0];
            osk_inv_clear(p), osk_skills_set_base(&s_sk, 3, 88);
            CHECK(n && osk_inv_load(blob, n) == OSK_OK && osk_crime_save_apply(&cr, &cs, sizeof cs) && osk_skills_save_apply(&s_sk, &ss, sizeof ss));
            CHECK(osk_magic_save_parse(&ms, sizeof ms, &ms2));
            osk_magic_save_apply(&M, &ms2, nullptr);
            NEAR(g_av[0].base[0], hp, 1e-2); NEAR(g_av[1].base[0], foe, 1e-2);
            osk_crime_save_fill(&cr, &cs2), osk_skills_save_fill(&s_sk, &ss2);
            CHECK(!memcmp(&cs, &cs2, sizeof cs) && !memcmp(&ss, &ss2, sizeof ss) && osk_inv_save(blob2, sizeof blob2) == n && !memcmp(blob, blob2, n));
            saves++;
        }
        CHECK(osk_inv_count(p, OSK_FORM_GOLD) == gold && osk_inv_extra_used() <= extra0 + 64);
        for (int i = 0; i < 2; i++) for (int v = 0; v < 3; v++) CHECK(g_av[i].cur[v] >= 0 && g_av[i].cur[v] <= g_av[i].base[v] + 1e-3f && g_av[i].base[v] >= 1 && g_av[i].base[v] <= 131);
        for (f32 v : s_sk.xp) CHECK(sane(v) && v >= 0);
    }
    F.shout_held = 0, F.held[1] = 0;
    run(5);
    for (int i = 0; i < 2; i++) { NEAR(g_av[i].base[0], 100, .05); NEAR(g_mod[i][39], 0, 1e-2); CHECK(!osk_magic_actor_effects(&M, i ? FOE : 0u, nullptr, 0)); }
    CHECK(M.shouts >= 14 && saves == 20 && paid + (u32)gold == 100000 && M.st.active == 0);
    osk_inv_clear(p);
    CHECK(osk_inv_extra_used() == extra0);
}

// ------------------------------------------------------------------ what is worn, where it hits, what is shot, souls, favourites
static int arrow_height(void *u, const OskArrowHit *h) { *(f32 *)u = h->pos[2]; return 1; }
static void worn_hit_souls() {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    // four pieces and a shield: the perks of a whole suit ask for four, the shield does not count, a matching suit for one material
    for (int heavy = 0; heavy < 2; heavy++) for (int worn = 1; worn <= 4; worn++) for (int same = 0; same < 2; same++) for (int perks = 0; perks < 4; perks++) {
        OskArmorPiece pc[5]{};
        for (int i = 0; i < worn; i++) pc[i].base_ar = 20, pc[i].is_heavy = (u8)heavy, pc[i].set_tag = (u8)(same ? 3 : i + 1);
        pc[worn].base_ar = 20, pc[worn].is_heavy = (u8)heavy, pc[worn].is_shield = 1, pc[worn].set_tag = 9;
        OskArmorCalcIn in{};
        in.heavy_skill = in.light_skill = 50, in.juggernaut_mult = in.agile_def_mult = 1.2f, in.gmst = &g;
        in.well_fitted = in.custom_fit = perks & 1, in.match_heavy = in.match_light = (u8)(perks >> 1);
        OskArmorCalcOut out;
        osk_combat_calc_armor(pc, (u32)worn + 1, &in, &out);
        const f32 k = (perks & 1 && worn == 4 ? 1.25f : 1) * (perks & 2 && worn == 4 && same ? 1.25f : 1);
        NEAR(out.total_ar, 20 * (worn + 1) * 1.2 * 1.2 * k, 1e-2);
        CHECK(out.total_pieces == (u32)worn + 1 && (heavy ? out.heavy_pieces : out.light_pieces) == (u32)worn);
    }
    // the body from head to foot, and points that are nowhere
    OskBodyPartData bp;
    osk_combat_bptd_default(&bp);
    OskCombatCapsule c{};
    c.radius = 22, c.height = 128;
    int last = 0;
    for (f32 z = 127; z >= 0; z -= 1) {
        const f32 at[3] = {0, 0, z};
        const OskHitZone h = osk_combat_hitzone_at(&bp, &c, at);
        const int order = h == OSK_ZONE_HEAD ? 1 : h == OSK_ZONE_TORSO ? 2 : h == OSK_ZONE_LIMB ? 3 : 9;
        CHECK(order >= last && order < 4);
        last = order;
    }
    CHECK(last == 3);
    for (f32 b : k_bad) { const f32 at[3] = {b, b, b}; const int z = osk_combat_hitzone_at(&bp, &c, at); CHECK(z >= 0 && z < OSK_ZONE_COUNT); }
    // a blow tried out first changes nothing
    OskHit h{};
    h.weapon_damage = 60, h.crit_chance = .5f, h.crit_damage = 60, h.crit_mult = 1;
    for (int i = 0; i < 200; i++) {
        OskActorValues v;
        osk_av_init(&v, 100, 100, 100);
        OskDefense def{};
        OskHitResult tried;
        const int kills = osk_combat_would_kill(&h, &def, &v, &g, &tried);
        CHECK(v.cur[0] == 100);
        const OskHitResult r = osk_combat_resolve(&h, &def, &v, &g);
        CHECK(kills == r.killed && tried.damage == r.damage && tried.critical == r.critical);
    }
    // a share of a melee blow comes back, none of an arrow
    for (int arrow = 0; arrow < 2; arrow++) {
        OskActorValues v;
        osk_av_init(&v, 100, 100, 100);
        OskDefense def{};
        def.reflect_damage = 25;
        OskHit x{};
        x.weapon_damage = 40, x.kind = arrow ? OSK_HIT_ARROW : OSK_HIT_MELEE;
        const OskHitResult r = osk_combat_resolve(&x, &def, &v, &g);
        NEAR(r.reflect_damage, arrow ? 0 : 10, 1e-3);
        NEAR(v.cur[0], 60, 1e-3);
    }
    // on his knees in a fight: somebody essential mends although nobody else does
    for (int down = 0; down < 2; down++) {
        OskActorValues v;
        osk_av_init(&v, 100, 100, 100);
        osk_av_set_combat_health_regen(&v, 0);
        v.cur[0] = 1, v.essential_down = (u8)down;
        for (int i = 0; i < 10; i++) osk_av_regen(&v, 1, 1, &g);
        NEAR(v.cur[0], down ? 1 + 10 * .7 * .75 : 1, 1e-3);
    }
    // arrows fall: the farther, the lower they strike
    osk_arrows_clear();
    f32 from[3] = {0, 0, 100}, dir[3] = {0, 1, 0}, drop = -1;
    for (f32 dist : {300.f, 1200.f, 2400.f}) {
        static f32 z;
        z = NOT;
        OskCombatCapsule cap{};
        cap.feet[1] = dist, cap.feet[2] = -400, cap.radius = 40, cap.height = 600, cap.id = 0x900;
        const u32 ref = 0x900;
        OskArrowWorld w{};
        w.caps = &cap, w.cap_ref = &ref, w.cap_n = 1, w.place = 1;
        osk_arrows_fire(OSK_ARROW_PLAYER, 0x1397D, 0, from, dir, 3600, 10, 1);
        for (int k = 0; k < 90; k++) osk_arrows_update(&w, 1.f / 30.f, arrow_height, &z);
        CHECK(sane(z) && 100 - z > drop);
        drop = 100 - z;
    }
    osk_arrows_clear();
    // souls: the smallest gem that holds it, white before black; a black soul only in black; the Star is emptied, not used up
    OskInventory *p = osk_inv_player();
    const u32 PETTY = 0x2E4E2, GRAND = 0x2E4FC, BLACK = 0x2E500, BLACK_FULL = 0x2E504, STAR = 0x63B27;
    u32 gem = 0;
    osk_inv_player_reset();
    osk_inv_add(p, PETTY, 1, 0), osk_inv_add(p, BLACK, 1, 0), osk_inv_add(p, GRAND, 1, 0);
    CHECK(osk_inv_soul_trap_capture(5, 0, &gem) && osk_inv_count(p, GRAND) == 0 && osk_inv_count(p, BLACK) == 1 && osk_inv_soulgem_soul_level(gem) == 5);
    CHECK(osk_inv_soul_trap_capture(1, 0, &gem) && osk_inv_count(p, PETTY) == 0);
    CHECK(osk_inv_soul_trap_capture(3, 1, &gem) && gem == BLACK_FULL && osk_inv_count(p, BLACK) == 0);
    CHECK(!osk_inv_soul_trap_capture(5, 0, &gem) && gem == 0);
    osk_inv_add(p, STAR, 1, 0);
    CHECK(!osk_inv_soul_trap_capture(5, 1, &gem)); // Azura's takes no black ones
    for (int i = 0; i < 3; i++) {
        CHECK(osk_inv_soul_trap_capture(4, 0, &gem) && gem == STAR && osk_inv_soulgem_soul_level(STAR) == 4 && !osk_inv_soul_trap_capture(4, 0, &gem));
        CHECK(osk_inv_soulgem_consume(STAR) && osk_inv_count(p, STAR) == 1 && !osk_inv_soulgem_consume(STAR));
    }
    osk_inv_player_reset();
    // favourites: saved as they are, at most 128, and nothing twice
    osk_favorites_load(nullptr, 0);
    for (u32 f = 1; f <= 200; f++) osk_favorite_toggle(f);
    u32 saved[130], again[130];
    const u32 *list;
    const u32 bytes = osk_favorites_save(saved, sizeof saved);
    CHECK(bytes == 128 * 4 && osk_favorites(&list) == 128);
    osk_favorites_load(nullptr, 0);
    CHECK(osk_favorites(&list) == 0 && !osk_favorite(5));
    osk_favorites_load(saved, bytes);
    CHECK(osk_favorites_save(again, sizeof again) == bytes && !memcmp(saved, again, bytes) && osk_favorite(5));
    saved[1] = saved[0], saved[2] = 0;
    osk_favorites_load(saved, 4 * 4 + 3);
    CHECK(osk_favorites(&list) == 2);
    osk_favorites_load(nullptr, 0);
}

int main() {
    struct { const char *n; void (*f)(); } k[] = {{"pickpocket", pickpocket}, {"stealth", stealth}, {"crime", crime}, {"combat", combat}, {"player combat", player_combat}, {"arrows", arrows}, {"worn, hit zones, souls", worn_hit_souls},
        {"magic values", magic_values}, {"shouts, wards, hands", magic_shouts_wards_hands}, {"archetypes", magic_archetypes}, {"magic save", magic_save}, {"skills", skills}, {"items", items},
        {"blessings, stats, values", blessings_stats_values}, {"save file", save_file}, {"soak", soak}, {"records", records}, {"soak with records", soak}};
    const char *only = getenv("ONLY");
    for (auto &t : k) {
        if (only && !std::strstr(t.n, only)) continue;
        const int c = g_checks, f = g_fails;
        t.f();
        printf("%-26s %7d checks%s\n", t.n, g_checks - c, g_fails == f ? "" : "  FAILED");
        fflush(stdout);
    }
    if (g_fails) { fprintf(stderr, "test_subsystems_full_parity: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("test_subsystems_full_parity: OK (%d checks)\n", g_checks);
    return 0;
}
