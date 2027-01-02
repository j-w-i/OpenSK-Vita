/* engine/combat host tests (Agent G1): Skyrim formulas against the Skyrim.esm GMST values, actor value regen, hit
 * resolution, and hit detection on synthetic capsules. Plus a micro-benchmark (HOST timings). */
#include "combat/combat.h"
#include "core_check.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define NEAR(a, b, eps) CHECK(fabsf((f32)(a) - (f32)(b)) <= (eps))

static void test_gmst(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    NEAR(g.armor_scaling, 0.12f, 1e-6f);
    NEAR(g.armor_max, 80.f, 1e-6f);
    NEAR(g.fall_min, 600.f, 1e-6f);
    NEAR(g.combat_distance, 141.f, 1e-6f);
    CHECK(osk_combat_gmst_set(&g, "fArmorScalingFactor", 0.2f) == 1);
    NEAR(g.armor_scaling, 0.2f, 1e-6f);
    CHECK(osk_combat_gmst_set(&g, "fNotACombatSetting", 1.f) == 0);
    CHECK(osk_combat_gmst_count() >= 25);
    for (u32 i = 0; i < osk_combat_gmst_count(); i++) {
        const char *n = osk_combat_gmst_name(i);
        CHECK(n && (n[0] == 'f' || n[0] == 'i'));
        OskCombatGmst t;
        osk_combat_gmst_defaults(&t);
        CHECK(osk_combat_gmst_set(&t, n, 1.f) == 1); /* every listed name is accepted */
    }
}

static void test_formulas(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    /* weapon: Iron Sword 7, skill 20 => 7 * 1.1 = 7.7; power x2 = 15.4; skill 100 => x1.5 */
    NEAR(osk_combat_weapon_damage(7.f, 20.f, 0, &g), 7.7f, 1e-4f);
    NEAR(osk_combat_weapon_damage(7.f, 20.f, 1, &g), 15.4f, 1e-4f);
    NEAR(osk_combat_weapon_damage(7.f, 100.f, 0, &g), 10.5f, 1e-4f);
    NEAR(osk_combat_weapon_damage(7.f, 0.f, 0, &g), 7.f, 1e-4f);
    NEAR(osk_combat_weapon_damage(7.f, 250.f, 0, &g), 15.75f, 1e-4f); /* TESV.exe FUN_00599900: skill > 100 is not clamped */
    /* armour (UESP): AR 80 + 5 pieces => 9.6% + 15% = 24.6%; cap 80% at AR 567+ (with 4 pieces: (80-12)/0.12) */
    NEAR(osk_combat_armor_reduction(80.f, 5, &g), 0.246f, 1e-4f);
    NEAR(osk_combat_armor_reduction(0.f, 0, &g), 0.f, 1e-6f);
    NEAR(osk_combat_armor_reduction(567.f, 4, &g), 0.8f, 1e-3f);
    NEAR(osk_combat_armor_reduction(5000.f, 4, &g), 0.8f, 1e-6f);
    /* fall: below 600 nothing; 1000 => (40)^1.45 */
    NEAR(osk_combat_fall_damage(500.f, 0, &g), 0.f, 1e-6f);
    NEAR(osk_combat_fall_damage(600.f, 0, &g), 0.f, 1e-6f);
    NEAR(osk_combat_fall_damage(1000.f, 0, &g), powf(40.f, 1.45f), 1e-2f);
    NEAR(osk_combat_fall_damage(1000.f, 1, &g), powf(55.f, 1.65f), 1e-1f);
    CHECK(osk_combat_fall_damage(2000.f, 0, &g) > 100.f); /* ~2000 units kills a fresh character */
    /* sprint: 7 * (1 + 0.02 * 9) = 8.26 /s; power attack: (20 + 9) * fPowerAttackStaminaPenalty 2 = 58 stamina */
    NEAR(osk_combat_sprint_drain(9.f, &g), 8.26f, 1e-4f);
    NEAR(osk_combat_power_attack_cost(9.f, &g), 58.f, 1e-4f);
    /* block (exact Skyrim LE formula: skillFactor = 1.0 + 1.5 * skill/100; shield AR 20, weapon dmg 7 defaults) */
    NEAR(osk_combat_block_fraction(0.f, 1, 0, &g), 0.45f + 0.20f * 1.0f * 0.20f, 1e-5f);
    NEAR(osk_combat_block_fraction(100.f, 1, 0, &g), 0.45f + 0.20f * 2.5f * 0.20f, 1e-5f);
    NEAR(osk_combat_block_fraction(50.f, 0, 0, &g), 0.30f + 0.20f * 1.75f * 0.07f, 1e-5f);
    /* Shield Wall perk applied without clamping block_skill to 100; power attack * 0.66 BEFORE clamping to 0.85 */
    f32 daedric_sw = osk_combat_block_fraction_ex(100.f, 1, 36.f, 0.f, 1.40f, 0, &g);
    NEAR(daedric_sw, 0.85f, 1e-5f); /* raw = (0.45 + 0.20 * 2.5 * 0.36) * 1.40 = 0.882 -> capped at 0.85 */
    f32 daedric_pa = osk_combat_block_fraction_ex(100.f, 1, 36.f, 0.f, 1.40f, 1, &g);
    NEAR(daedric_pa, (0.45f + 0.20f * 2.5f * 0.36f) * 1.40f * 0.66f, 1e-5f); /* * 0.66 BEFORE cap, NOT 0.85 * 0.66! */
    CHECK(osk_combat_block_fraction_ex(100.f, 1, 20.f, 0.f, 1.40f, 0, &g) >
          osk_combat_block_fraction_ex(100.f, 1, 20.f, 0.f, 1.00f, 0, &g)); /* Shield Wall still helps at Block 100 */
    /* fall damage extended: deep water (>= 0.7 submersion), height_scale, Cushioned perk */
    NEAR(osk_combat_fall_damage_ex(2000.f, 0, 1.0f, 0.7f, 0, &g), 0.f, 1e-6f);
    CHECK(osk_combat_fall_damage_ex(2000.f, 0, 1.0f, 0.5f, 0, &g) > 100.f);
    NEAR(osk_combat_fall_damage_ex(650.f, 0, 1.2f, 0.f, 0, &g), 0.f, 1e-6f); /* minHeight = 600 * 1.2 = 720 */
    NEAR(osk_combat_fall_damage_ex(1000.f, 0, 1.0f, 0.f, 1, &g),
         0.5f * osk_combat_fall_damage(1000.f, 0, &g), 1e-3f); /* Cushioned halves */
    /* per-piece Heavy/Light armor scaling + Matching Set + Tower of Strength + Reflect Blows + Deft Movement */
    OskArmorPiece mixed[4] = {
        {30.f, 1, 0, 0, 1}, {15.f, 1, 0, 1, 1}, {12.f, 0, 0, 0, 2}, {10.f, 0, 0, 0, 2},
    };
    OskArmorCalcIn ai;
    memset(&ai, 0, sizeof ai);
    ai.heavy_skill = 100.f; ai.light_skill = 50.f; ai.juggernaut_mult = 2.0f; ai.agile_def_mult = 1.4f;
    OskArmorCalcOut ao;
    osk_combat_calc_armor(mixed, 4, &ai, &ao);
    NEAR(ao.total_ar, (42.f + 21.f) * 2.0f + (15.f + 12.f) * 1.4f, 1e-3f); /* each piece rounded up by itself: 14.4 is 15 */
    NEAR(ao.heavy_gauntlet_base_ar, 15.f, 1e-5f);
    CHECK(!ao.full_heavy && !ao.full_light);
    OskArmorPiece full_h[4] = {{40.f, 1, 0, 0, 7}, {18.f, 1, 0, 1, 7}, {18.f, 1, 0, 0, 7}, {20.f, 1, 0, 0, 7}};
    ai.well_fitted = 1; ai.match_heavy = 1; ai.tower_of_strength = 1; ai.reflect_blows = 1;
    osk_combat_calc_armor(full_h, 4, &ai, &ao);
    CHECK(ao.full_heavy && ao.matching_heavy);
    NEAR(ao.stagger_resist, 0.50f, 1e-5f);
    NEAR(ao.reflect_chance, 0.10f, 1e-5f);
    NEAR(ao.total_ar, (56.f + 26.f + 26.f + 28.f) * 2.0f * 1.25f * 1.25f, 1e-2f);
}

/* The player's skill and an NPC's go through different settings, for blows and for armour. */
static void test_skill_factors(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskActorValues v;
    OskHit h = {.weapon_damage = 10.f, .skill = 50.f};
    osk_av_init(&v, 1000.f, 100.f, 100.f);
    NEAR(osk_combat_resolve(&h, NULL, &v, &g).raw, 12.5f, 1e-4f);
    h.npc_attacker = 1;
    NEAR(osk_combat_resolve(&h, NULL, &v, &g).raw, 20.f, 1e-4f);
    CHECK(osk_combat_gmst_set(&g, "fDamageSkillMin", 2.f) && osk_combat_gmst_set(&g, "fDamageSkillMax", 4.f));
    NEAR(osk_combat_resolve(&h, NULL, &v, &g).raw, 30.f, 1e-4f);
    h.npc_attacker = 0;
    NEAR(osk_combat_resolve(&h, NULL, &v, &g).raw, 12.5f, 1e-4f);

    const OskArmorPiece pc[2] = {{10.f, 1, 0, 0, 0}, {20.f, 0, 0, 0, 0}};
    OskArmorCalcIn in = {.heavy_skill = 50.f, .light_skill = 100.f};
    OskArmorCalcOut out;
    osk_combat_calc_armor(pc, 2, &in, &out);
    NEAR(out.total_ar, 12.f + 28.f, 1e-3f); /* 1 .. 1.4 */
    in.npc = 1;
    osk_combat_calc_armor(pc, 2, &in, &out);
    NEAR(out.total_ar, 18.f + 50.f, 1e-3f); /* 1 .. 2.5, and 17.5 is 18 */
    in.gmst = &g;
    CHECK(osk_combat_gmst_set(&g, "fArmorRatingPCBase", 2.f) && osk_combat_gmst_set(&g, "fArmorRatingPCMax", 3.f));
    osk_combat_calc_armor(pc, 2, &in, &out);
    NEAR(out.total_ar, 68.f, 1e-3f);
    in.npc = 0;
    osk_combat_calc_armor(pc, 2, &in, &out);
    NEAR(out.total_ar, 25.f + 60.f, 1e-3f);

    CHECK(osk_combat_armor_piece(20.f, 1.2f) == 24.f && osk_combat_armor_piece(21.f, 1.2f) == 26.f && osk_combat_armor_piece(25.f, 1.2f) == 30.f && osk_combat_armor_piece(0.f, 1.2f) == 0.f);
    /* no regeneration delay is longer than its maximum */
    osk_combat_gmst_set(&g, "fDamagedMagickaRegenDelay", 9.f), osk_combat_gmst_set(&g, "fDamagedHealthRegenDelay", 9.f);
    osk_combat_gmst_set(&g, "fDamagedStaminaRegenDelay", 9.f);
    osk_av_init(&v, 100.f, 100.f, 100.f);
    osk_av_set_combat_health_regen(&v, 0.f);
    for (int i = 0; i < 3; i++) { osk_av_damage(&v, i, 1.f, &g); NEAR(v.delay[i], 5.f, 1e-5f); v.delay[i] = 0.f; }
    CHECK(osk_combat_gmst_set(&g, "fHealthRegenDelayMax", 2.f) && osk_combat_gmst_set(&g, "fMagickaRegenDelayMax", 3.f));
    osk_av_damage(&v, 0, 1.f, &g), osk_av_damage(&v, 1, 1.f, &g);
    NEAR(v.delay[0], 2.f, 1e-5f);
    NEAR(v.delay[1], 3.f, 1e-5f);

    /* down and essential: mends in a fight although its CombatHealthRegenMult is 0 */
    v.cur[0] = 50.f, v.delay[0] = 0.f;
    osk_av_regen(&v, 1, 1.f, &g);
    NEAR(v.cur[0], 50.f, 1e-5f);
    v.essential_down = 1;
    osk_av_regen(&v, 1, 1.f, &g);
    NEAR(v.cur[0], 50.f + .7f * .75f, 1e-4f);
    CHECK(osk_combat_gmst_set(&g, "fEssentialDownCombatHealthRegenMult", .5f));
    osk_av_regen(&v, 1, 1.f, &g);
    NEAR(v.cur[0], 50.f + .7f * 1.25f, 1e-4f);
}

static void test_regen(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskActorValues v;
    osk_av_init(&v, 100.f, 100.f, 100.f);
    NEAR(v.rate[0], 0.7f, 1e-6f);
    NEAR(v.rate[1], 3.f, 1e-6f);
    NEAR(v.rate[2], 5.f, 1e-6f);
    v.cur[0] = 50.f, v.cur[1] = 50.f, v.cur[2] = 50.f;
    for (int i = 0; i < 100; i++) osk_av_regen(&v, 0, 0.1f, &g); /* 10 s out of combat */
    NEAR(v.cur[0], 57.f, 1e-2f);
    NEAR(v.cur[1], 80.f, 1e-2f);
    NEAR(v.cur[2], 100.f, 1e-2f);
    /* in combat: health uses AV CombatHealthRegenMult (0.7 => 0.49%/s), NOT dead fCombatHealthRegenRateMult=0;
     * magicka x0.33, stamina x0.35. */
    CHECK(osk_combat_gmst_set(&g, "fCombatHealthRegenRateMult", 0.0f) == 1); /* dead GMST must not zero health regen */
    v.cur[0] = 50.f, v.cur[1] = 50.f, v.cur[2] = 50.f;
    for (int i = 0; i < 100; i++) osk_av_regen(&v, 1, 0.1f, &g);
    NEAR(v.cur[0], 50.f, 1e-4f); /* an NPC: AV CombatHealthRegenMult defaults to 0, no health back in combat */
    osk_av_set_combat_health_regen(&v, 0.7f); /* the player (PCHealRateCombat) */
    v.cur[0] = 50.f, v.cur[1] = 50.f, v.cur[2] = 50.f;
    for (int i = 0; i < 100; i++) osk_av_regen(&v, 1, 0.1f, &g);
    NEAR(v.cur[0], 50.f + 7.f * 0.7f, 1e-2f); /* 0.49%/s * 10s = +4.9 HP */
    NEAR(v.cur[1], 50.f + 30.f * 0.33f, 1e-2f);
    NEAR(v.cur[2], 50.f + 50.f * 0.35f, 1e-2f);
    /* shared dt mutation bug regression: Health delay expiring mid-step must NOT truncate Magicka/Stamina dt */
    osk_av_init(&v, 100.f, 100.f, 100.f);
    v.cur[0] = 50.f; v.cur[1] = 50.f; v.cur[2] = 50.f;
    v.delay[0] = 0.1f; v.delay[1] = 0.5f; v.delay[2] = 0.5f;
    osk_av_regen(&v, 0, 0.3f, &g);
    NEAR(v.delay[0], 0.f, 1e-5f);
    NEAR(v.cur[0], 50.f + 0.7f * 0.2f, 1e-4f);
    NEAR(v.delay[1], 0.2f, 1e-5f); /* full 0.3s subtracted, NOT 0.2s */
    NEAR(v.delay[2], 0.2f, 1e-5f);
    /* damage pauses regen for fDamaged*RegenDelay (0.5 s) */
    osk_av_init(&v, 100.f, 100.f, 100.f);
    CHECK(osk_av_damage(&v, OSK_AV_STAMINA, 40.f, &g) == 0);
    osk_av_regen(&v, 0, 0.4f, &g);
    NEAR(v.cur[2], 60.f, 1e-5f);
    osk_av_regen(&v, 0, 0.2f, &g); /* 0.1 s past the delay */
    NEAR(v.cur[2], 60.5f, 1e-3f);
    /* TESV.exe: a loss empties the bar: still only fDamagedStaminaRegenDelay (0.5 s) */
    CHECK(osk_av_damage(&v, OSK_AV_STAMINA, 500.f, &g) == 1);
    NEAR(v.cur[2], 0.f, 1e-6f);
    NEAR(v.delay[2], 0.5f, 1e-6f);
    /* an action's cost empties it: wait for the overdraft (5/s out of combat: 20 over -> 4 s), capped at 5 s */
    osk_av_init(&v, 100.f, 100.f, 100.f);
    v.cur[2] = 10.f;
    CHECK(osk_av_spend(&v, OSK_AV_STAMINA, 30.f, &g) == 1);
    NEAR(v.delay[2], 4.f, 1e-4f);
    v.cur[2] = 10.f, v.delay[2] = 0.f;
    CHECK(osk_av_spend(&v, OSK_AV_STAMINA, 90.f, &g) == 1);
    NEAR(v.delay[2], 5.f, 1e-4f); /* fStaminaRegenDelayMax */
    for (int i = 0; i < 49; i++) osk_av_regen(&v, 0, 0.1f, &g);
    NEAR(v.cur[2], 0.f, 1e-6f);
    for (int i = 0; i < 11; i++) osk_av_regen(&v, 0, 0.1f, &g);
    CHECK(v.cur[2] > 0.f);
    /* sprinting it empty: fOutOfBreathStaminaRegenDelay (3 s) */
    v.cur[2] = 1.f, v.delay[2] = 0.f;
    CHECK(osk_av_drain_sprint(&v, 2.f, &g) == 1);
    NEAR(v.delay[2], 3.f, 1e-6f);
    /* Health: the player (CombatHealthRegenMult 0.7) has no pause after a blow, an NPC (0) has fDamagedHealthRegenDelay */
    osk_av_init(&v, 100.f, 100.f, 100.f);
    osk_av_damage(&v, OSK_AV_HEALTH, 10.f, &g);
    NEAR(v.delay[0], 0.5f, 1e-6f);
    osk_av_set_combat_health_regen(&v, 0.7f);
    v.delay[0] = 0.f;
    osk_av_damage(&v, OSK_AV_HEALTH, 10.f, &g);
    NEAR(v.delay[0], 0.f, 1e-6f);
    /* RateMult (enchantments, potions, perks) multiplies: +100 % = twice as fast; -100 % = none */
    osk_av_init(&v, 200.f, 100.f, 100.f);
    v.rate_mult_add[1] = 100.f;
    NEAR(osk_av_regen_per_sec(&v, OSK_AV_MAGICKA, 0, &g), 6.f, 1e-4f);
    NEAR(osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 0, &g), 1.4f, 1e-4f);
    v.rate_mult_add[0] = -100.f;
    NEAR(osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 0, &g), 0.f, 1e-6f);
    /* essential / protected NPCs out of combat: + fEssentialNonCombatHealRateBonus (5) health a second */
    osk_av_init(&v, 100.f, 100.f, 100.f);
    v.essential = 1;
    NEAR(osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 0, &g), 0.7f + 5.f, 1e-4f);
    NEAR(osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 1, &g), 0.f, 1e-6f);
    osk_av_init(&v, 100.f, 100.f, 100.f);
    /* dead stays dead */
    CHECK(osk_av_damage(&v, OSK_AV_HEALTH, 1000.f, &g) == 1);
    for (int i = 0; i < 100; i++) osk_av_regen(&v, 0, 0.1f, &g);
    NEAR(v.cur[0], 0.f, 1e-6f);
    NEAR(osk_av_fraction(&v, OSK_AV_HEALTH), 0.f, 1e-6f);
}

static void test_resolve(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskActorValues t;
    osk_av_init(&t, 100.f, 50.f, 100.f);
    OskHit h = {.weapon_damage = 7.f, .skill = 20.f};
    OskDefense d;
    memset(&d, 0, sizeof d);
    d.armor_rating = 80.f, d.armor_pieces = 5;
    OskHitResult r = osk_combat_resolve(&h, &d, &t, &g);
    NEAR(r.raw, 7.7f, 1e-4f);
    NEAR(r.damage, 7.7f * (1.f - 0.246f), 1e-3f);
    NEAR(t.cur[0], 100.f - r.damage, 1e-3f);
    CHECK(!r.killed && !r.stagger && !r.block_hit);
    /* a power attack that gets through staggers half the time (iStaggerAttackChance); a blow without stagger never */
    h.power = 1;
    r = osk_combat_resolve(&h, &d, &t, &g);
    CHECK(!r.stagger);
    h.stagger = 0.75f, h.rng_roll = 0.5f;
    r = osk_combat_resolve(&h, &d, &t, &g);
    CHECK(r.stagger && !r.block_hit);
    NEAR(r.stagger_mag, 0.75f, 1e-6f);
    h.rng_roll = 0.51f;
    CHECK(!osk_combat_resolve(&h, &d, &t, &g).stagger);
    h.kind = OSK_HIT_BASH; /* a bash always */
    CHECK(osk_combat_resolve(&h, &d, &t, &g).stagger);
    h.kind = OSK_HIT_MELEE;
    /* blocked with a shield (skill 20, Iron Shield base AR 20): exact Skyrim LE block + stamina cost */
    d.blocking = 1, d.shield = 1, d.block_skill = 20.f, d.shield_base_ar = 20.f;
    h.power = 0;
    h.stagger = 0.f;
    f32 st = t.cur[2];
    f32 exp_bf = osk_combat_block_fraction_ex(20.f, 1, 20.f, 0.f, 1.f, 0, &g);
    r = osk_combat_resolve(&h, &d, &t, &g);
    CHECK(r.block_hit && !r.stagger && !r.guard_break);
    NEAR(r.blocked, 7.7f * exp_bf, 1e-3f);
    NEAR(r.damage, 7.7f * (1.f - exp_bf) * (1.f - 0.246f), 1e-3f);
    NEAR(r.stopped, r.raw - r.damage, 1e-3f); /* what Block learns from: guard and armour */
    NEAR(r.stamina, 0.25f * r.blocked, 1e-4f); /* TESV.exe FUN_0059a600: d * bf, not d * bf^2 */
    NEAR(t.cur[2], st - r.stamina, 1e-4f);
    /* blocking the stamina away: the guard holds (FUN_006e4770 staggers by the blow alone) */
    t.cur[2] = 0.1f;
    r = osk_combat_resolve(&h, &d, &t, &g);
    CHECK(r.block_hit && r.guard_break && !r.stagger && t.cur[2] == 0.f);
    t.cur[2] = 100.f;
    /* a blocked power attack: the guard takes some of the stagger, what is left always moves him, and costs stamina */
    h.power = 1, h.stagger = 0.75f, h.rng_roll = 1.f;
    r = osk_combat_resolve(&h, &d, &t, &g);
    CHECK(r.block_hit && r.stagger);
    const f32 left = osk_combat_stagger_blocked(0.75f, 20.f, 20.f, 1.f, &g);
    NEAR(r.stagger_mag, left, 1e-5f);
    NEAR(r.stamina, 5.f * left + 0.25f * r.blocked, 1e-4f);
    h.stagger = 0.1f;
    CHECK(!osk_combat_resolve(&h, &d, &t, &g).stagger); /* none is left */
    /* the difficulty counts at the very end: health, not stamina, and the critical with the rest */
    OskActorValues v1, v2;
    osk_av_init(&v1, 1000.f, 0.f, 100.f), osk_av_init(&v2, 1000.f, 0.f, 100.f);
    h.crit_chance = 1.f, h.crit_damage = 5.f;
    const OskHitResult n1 = osk_combat_resolve(&h, &d, &v1, &g);
    d.health_mult = 3.f;
    const OskHitResult n3 = osk_combat_resolve(&h, &d, &v2, &g);
    d.health_mult = 0.f;
    NEAR(n3.damage, 3.f * n1.damage, 1e-3f);
    NEAR(n3.stamina, n1.stamina, 1e-5f);
    CHECK(n1.critical && n3.critical);
    /* arrows: weapon block CANNOT block arrows; shield + Deflect Arrows = 0 damage */
    OskHit arr = {.weapon_damage = 20.f, .kind = OSK_HIT_ARROW};
    OskDefense wdef;
    memset(&wdef, 0, sizeof wdef);
    wdef.blocking = 1; wdef.shield = 0; wdef.block_skill = 100.f;
    OskActorValues a_hp;
    osk_av_init(&a_hp, 100.f, 50.f, 100.f);
    r = osk_combat_resolve(&arr, &wdef, &a_hp, &g);
    CHECK(!r.block_hit && r.blocked == 0.f && r.damage == 20.f);
    /* a weapon that blocks: what it is does not count, what strikes does. A bear's 35 at Block 15, 60 and 100, with swords, a dagger, a
     * greatsword or a warhammer: 30 % less in the original each time; an axe of 10 is stopped a little better by who can block */
    OskHit beast = {.weapon_damage = 35.f, .npc_attacker = 1}, axe = {.weapon_damage = 35.f, .npc_attacker = 1, .weapon_base = 10.f};
    for (int i = 0; i < 3; i++) {
        wdef.block_skill = i == 0 ? 15.f : i == 1 ? 60.f : 100.f, wdef.weapon_base_dmg = 6.f * (f32)(i + 1);
        osk_av_init(&a_hp, 100.f, 50.f, 100.f);
        r = osk_combat_resolve(&beast, &wdef, &a_hp, &g);
        NEAR(r.blocked, 0.3f * r.raw, 1e-3f);
        osk_av_init(&a_hp, 100.f, 50.f, 100.f);
        r = osk_combat_resolve(&axe, &wdef, &a_hp, &g);
        NEAR(r.blocked, osk_combat_block_fraction_ex(wdef.block_skill, 0, 10.f, 0.f, 1.f, 0, &g) * r.raw, 1e-3f);
    }
    osk_av_init(&a_hp, 100.f, 50.f, 100.f);
    wdef.shield = 1; wdef.deflect_arrows = 1;
    r = osk_combat_resolve(&arr, &wdef, &a_hp, &g);
    CHECK(r.block_hit && r.damage == 0.f && r.blocked == 20.f);
    /* dragon fire breath (OSK_HIT_FIRE): ignores physical armor & weapon block, uses Magic/Fire resist + Ward + Elemental Protection */
    OskHit fire = {.weapon_damage = 40.f, .npc_attacker = 1, .kind = OSK_HIT_FIRE};
    OskDefense fdef;
    memset(&fdef, 0, sizeof fdef);
    fdef.armor_rating = 600.f; fdef.armor_pieces = 4; fdef.blocking = 1; fdef.shield = 0; /* weapon + max armor */
    osk_av_init(&a_hp, 100.f, 50.f, 100.f);
    r = osk_combat_resolve(&fire, &fdef, &a_hp, &g);
    NEAR(r.damage, 40.f, 1e-4f); /* zero reduction from physical armor or weapon block */
    fdef.shield = 1; fdef.elem_protection = 1; fdef.ward_power = 10.f; fdef.magic_resist = 25.f; fdef.fire_resist = 50.f;
    r = osk_combat_resolve(&fire, &fdef, &a_hp, &g);
    /* (40 - 10 ward) * 0.5 elem_prot * 0.75 magic * 0.5 fire = 5.625 */
    NEAR(r.damage, 5.625f, 1e-4f);
    /* critical hit (CRDT) + unarmed decoupled from 1H skill */
    OskHit crit = {.weapon_damage = 10.f, .skill = 100.f, .crit_damage = 8.f, .crit_chance = 1.0f, .crit_mult = 1.5f};
    osk_av_init(&a_hp, 100.f, 50.f, 100.f);
    r = osk_combat_resolve(&crit, NULL, &a_hp, &g);
    CHECK(r.critical);
    NEAR(r.raw, 15.f + 12.f, 1e-4f);
    OskHit unarm = {.weapon_damage = 22.f, .skill = 100.f, .unarmed = 1};
    r = osk_combat_resolve(&unarm, NULL, &a_hp, &g);
    NEAR(r.raw, 22.f, 1e-4f); /* unaffected by skill=100 */
    /* however much of the health it takes, a blow without stagger moves nobody; lethal hit kills once */
    OskActorValues w;
    osk_av_init(&w, 22.f, 0.f, 50.f); /* wolf */
    OskHit big = {.weapon_damage = 7.f, .skill = 20.f};
    r = osk_combat_resolve(&big, NULL, &w, &g);
    CHECK(!r.stagger && !r.killed);
    r = osk_combat_resolve(&big, NULL, &w, &g);
    big.power = 1;
    r = osk_combat_resolve(&big, NULL, &w, &g);
    CHECK(r.killed);
    r = osk_combat_resolve(&big, NULL, &w, &g);
    CHECK(!r.killed); /* already dead */
}

/* ------------------------------------------------------------------ difficulty, stagger, criticals, reflected damage */
static void test_difficulty(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    static const struct { const char *suffix; f32 taken, dealt; } k[OSK_DIFF_COUNT] = {
        {"VE", 0.5f, 2.f}, {"E", 0.75f, 1.5f}, {"N", 1.f, 1.f}, {"H", 1.5f, 0.75f}, {"VH", 2.f, 0.5f}, {"L", 3.f, 0.25f}};
    const f32 d0 = osk_difficulty_dealt, t0 = osk_difficulty_taken;
    for (int i = 0; i < OSK_DIFF_COUNT; i++) {
        NEAR(osk_combat_difficulty_mult(i, 1, &g), k[i].taken, 0.f);
        NEAR(osk_combat_difficulty_mult(i, 0, &g), k[i].dealt, 0.f);
        osk_combat_set_difficulty(i, &g);
        NEAR(osk_difficulty_taken, k[i].taken, 0.f);
        NEAR(osk_difficulty_dealt, k[i].dealt, 0.f);
        char to[32], by[32];
        snprintf(to, sizeof to, "fDiffMultHPToPC%s", k[i].suffix), snprintf(by, sizeof by, "fDiffMultHPByPC%s", k[i].suffix);
        OskCombatGmst m = g;
        CHECK(osk_combat_gmst_set(&m, to, 7.f) && osk_combat_gmst_set(&m, by, 9.f));
        for (int j = 0; j < OSK_DIFF_COUNT; j++) {
            NEAR(osk_combat_difficulty_mult(j, 1, &m), j == i ? 7.f : k[j].taken, 0.f);
            NEAR(osk_combat_difficulty_mult(j, 0, &m), j == i ? 9.f : k[j].dealt, 0.f);
        }
    }
    NEAR(osk_combat_difficulty_mult(-1, 1, &g), 0.5f, 0.f);
    NEAR(osk_combat_difficulty_mult(99, 1, &g), 3.f, 0.f);
    osk_difficulty_dealt = d0, osk_difficulty_taken = t0;
}

static void test_stagger(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    /* a hit: weapon x attack over the mass */
    NEAR(osk_combat_stagger(0.75f, 1.f, 1.f, 0, 0.f, &g), 0.75f, 1e-5f);
    NEAR(osk_combat_stagger(1.f, 1.25f, 2.f, 0, 0.f, &g), 0.625f, 1e-5f);
    NEAR(osk_combat_stagger(4.f, 1.f, 4.1f, 0, 0.f, &g), 4.f / 4.1f - 2.f * 0.15f, 1e-5f); /* over 2.1: shrugs some off */
    NEAR(osk_combat_stagger(1.f, 1.f, 1.f, 1, 0.f, &g), 1.f / 2.5f - 0.4f * 0.15f, 1e-5f); /* the player weighs 2.5 times as much */
    NEAR(osk_combat_stagger(0.75f, 1.f, 1.f, 1, 0.f, &g), 0.24f, 1e-5f);                /* a mace's and a draugr's power attacks on the player, */
    NEAR(osk_combat_stagger(1.15f, 1.f, 1.f, 1, 0.f, &g), 0.40f, 1e-5f);                /* as measured in the original */
    NEAR(osk_combat_stagger(0.1f, 1.f, 10.f, 0, 0.f, &g), 0.f, 0.f);
    NEAR(osk_combat_stagger(0.f, 1.f, 1.f, 0, 0.25f, &g), 0.25f, 1e-5f);                   /* BowStaggerBonus of Power Shot */
    /* a bash: (0.5 + 0.01 x Block) x what it is done with */
    OskBashStagger b = {40.f, 1.f, 1.f, 1, 0, 0, 0};
    NEAR(osk_combat_bash_stagger(&b, &g), 0.9f, 1e-5f);
    b.item = 0;
    NEAR(osk_combat_bash_stagger(&b, &g), 0.18f, 1e-5f);
    b.item = 2;
    NEAR(osk_combat_bash_stagger(&b, &g), 0.45f, 1e-5f);
    b.recoiling = 1;
    NEAR(osk_combat_bash_stagger(&b, &g), 0.675f, 1e-5f);
    b.recoiling = 0, b.running = 1, b.target_mass = 2.f, b.attack_stagger_mult = 0.5f;
    NEAR(osk_combat_bash_stagger(&b, &g), 0.45f * 1.5f / 4.f, 1e-5f);
    b.blocking = 1;
    NEAR(osk_combat_bash_stagger(&b, &g), 0.f, 0.f);
    CHECK(osk_combat_gmst_set(&g, "fStaggerMin", 0.05f));
    NEAR(osk_combat_bash_stagger(&b, &g), 0.05f, 0.f);
    osk_combat_gmst_defaults(&g);
    /* blocked: skill, the item and a heavy body each take some */
    NEAR(osk_combat_stagger_blocked(1.f, 50.f, 20.f, 1.f, &g), 1.f - 0.251f - 0.03f, 1e-5f);
    NEAR(osk_combat_stagger_blocked(1.f, 50.f, 20.f, 3.1f, &g), 1.f - 0.251f - 0.03f - 0.15f, 1e-5f);
    NEAR(osk_combat_stagger_blocked(0.2f, 100.f, 20.f, 1.f, &g), 0.f, 0.f);
    static const f32 ar[10] = {0.f, 10.f, 5.f, 10.f, 10.f, 15.f, 15.f, 5.f, 0.f, 5.f};
    for (u32 i = 0; i < 10; i++) NEAR(osk_combat_stagger_weapon_ar(i, &g), ar[i], 0.f);
    NEAR(osk_combat_stagger_duration(2.9f, &g), 2.9f, 0.f);
    NEAR(osk_combat_stagger_duration(5.f, &g), 3.f, 0.f);
    OskActorValues t;
    osk_av_init(&t, 1000.f, 0.f, 0.f);
    const OskHit h = {.weapon_damage = 1.f, .stagger = 8.f, .rng_roll = 0.01f};
    const OskHitResult r = osk_combat_resolve(&h, NULL, &t, &g);
    CHECK(r.stagger);
    NEAR(r.stagger_mag, 3.f, 0.f);
}

static void test_bash_and_attack_data(void) { /* TESV.exe FUN_00599aa0; RACE ATKD */
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    NEAR(osk_combat_bash_damage(1, 20.f, 0.f, 0, &g), 2.f, 1e-5f);     /* the player: 10% of the shield's rating .. 25% */
    NEAR(osk_combat_bash_damage(1, 20.f, 100.f, 0, &g), 5.f, 1e-5f);
    NEAR(osk_combat_bash_damage(1, 20.f, 0.f, 1, &g), 1.f, 1e-5f);     /* others: 5% .. 25% */
    NEAR(osk_combat_bash_damage(1, 20.f, 50.f, 1, &g), 3.f, 1e-5f);
    NEAR(osk_combat_bash_damage(0, 10.f, 15.f, 0, &g), 1.6f, 1e-5f);   /* a weapon: 10% .. 50% of its damage */
    NEAR(osk_combat_bash_damage(0, 10.f, 100.f, 1, &g), 2.5f, 1e-5f);  /* others: 10% .. 25% */
    NEAR(osk_combat_bash_damage(0, 0.f, 100.f, 0, &g), 0.5f, 1e-5f);   /* bare hands count as 1 */
    CHECK(osk_combat_gmst_set(&g, "fShieldBashPCMax", 0.5f) && osk_combat_gmst_set(&g, "iStaggerAttackChance", 100.f));
    NEAR(osk_combat_bash_damage(1, 20.f, 100.f, 0, &g), 10.f, 1e-5f);
    OskActorValues v;
    osk_av_init(&v, 100.f, 0.f, 0.f);
    const OskHit h = {.weapon_damage = 1.f, .stagger = 1.f, .rng_roll = 1.f};
    CHECK(osk_combat_resolve(&h, NULL, &v, &g).stagger);
    static OskAttackList l; /* what it holds decides, then the chances */
    const OskAttack cut = {1.f, 1.f, 0.f, 1.f, 0.f, 0.f, 0.f, 35.f, 0u, 0u, 0}, strong = {0.5f, 2.f, 1.f, 1.f, 2.f, 0.f, 90.f, 35.f, 0x53474u, 0u, 0}, never = {0.f, 9.f, 0.f, 1.f, 0.f, 0.f, 0.f, 35.f, 0u, 0u, 0};
    osk_combat_attack_add(&l, "attackStart", 0u, &cut, OSK_HELD_1H);
    osk_combat_attack_add(&l, "attackPowerStartForward", 4u, &strong, OSK_HELD_1H);
    osk_combat_attack_add(&l, "attackPowerStartH2HCombo", 4u, &cut, OSK_HELD_1H);         /* fists: not with a weapon */
    osk_combat_attack_add(&l, "attackStart2HMSlash", 0u, &cut, OSK_HELD_1H);
    osk_combat_attack_add(&l, "attackPowerStart_MC_1HMRight", 4u, &cut, OSK_HELD_1H);     /* from the saddle */
    osk_combat_attack_add(&l, "attackPowerStart_Sprint", 4u, &never, OSK_HELD_1H);
    osk_combat_attack_add(&l, "attackStartLeftHand", 8u, &cut, OSK_HELD_1H);
    osk_combat_attack_add(&l, "attackPowerStartBackward", 4u, &cut, OSK_HELD_1H);
    CHECK(l.n == 2 && l.a[1].kind == OSK_ATTACK_POWER && l.a[1].event == osk_attack_event_id("ATTACKPOWERSTARTFORWARD"));
    OskAttackMood m = {1.f, 1.f, 1.f, 0, 0, 0, 0u};
    u32 seed = 7u;
    int n[2] = {0, 0};
    for (int i = 0; i < 4000; i++) { const int k = osk_combat_attack_pick(&l, &m, (f32)i * 3.f, &seed); if (k >= 0) n[k]++; }
    CHECK(n[0] + n[1] == 4000 && n[1] > 550 && n[1] < 780); /* drawn one time in three, then made one time in two */
    CHECK(osk_combat_attack_pick(&l, &m, 1e6f, &seed) >= 0);
    l.a[0].ready_at = 0.f, l.a[1].ready_at = 1e6f + 2.f;
    for (int i = 0; i < 50; i++) CHECK(osk_combat_attack_pick(&l, &m, 1e6f, &seed) == 0); /* it recovers */
    m.tired = 1, l.a[1].ready_at = 0.f;
    for (int i = 0; i < 50; i++) CHECK(osk_combat_attack_pick(&l, &m, 1e6f, &seed) == 0); /* no stamina */
    m.tired = 0, m.out = 1u;
    CHECK(osk_combat_attack_pick(&l, &m, 1e6f, &seed) != 0); /* not from there */
    l.a[1].ready_at = 0.f, m.out = 0u;
    CHECK(osk_combat_attack_off(&l.a[1], 80.f) == 10.f && osk_combat_attack_off(&l.a[1], -170.f) == 100.f && osk_combat_attack_off(&l.a[0], 350.f) == 10.f);
    m.target_staggered = 1, m.staggered = 0.f, m.power_staggered = 2.f;
    CHECK(osk_combat_attack_pick(&l, &m, 1e6f, &seed) == 1);
    CHECK(osk_combat_attack_of(&l, OSK_ATTACK_POWER, &seed)->spell == 0x53474u && osk_combat_attack_of(&l, OSK_ATTACK_LIGHT, &seed)->damage == 1.f);
    CHECK(osk_combat_attack_of(&l, OSK_ATTACK_BASH, &seed)->damage == 0.5f); /* it has none: the default */
    memset(&l, 0, sizeof l); /* a storm atronach's are all of the left hand's kind */
    osk_combat_attack_add(&l, "attackStart_Attack_Swipe", 8u, &cut, OSK_HELD_FISTS);
    CHECK(l.n == 1);
}

static void test_settings(void) { /* defaults, and that each number is the one used */
    OskCombatGmst g, m;
    osk_combat_gmst_defaults(&g);
    NEAR(osk_combat_bash_cost_ex(0, &g), 35.f, 0.f);
    NEAR(osk_combat_bash_cost_ex(1, &g), 55.f, 0.f);
    NEAR(osk_combat_power_attack_cost(10.f, &g), 60.f, 1e-5f); /* (20 + 10) x fPowerAttackStaminaPenalty 2 */
    NEAR(g.combat_distance, 141.f, 0.f);
    NEAR(g.bow_zoom_stamina_regen_delay, 3.f, 0.f);
    for (int i = 0; i < 3; i++) NEAR(g.damaged_regen_delay[i], 0.5f, 0.f);
    m = g;
    CHECK(osk_combat_gmst_set(&m, "fStaminaBashBase", 12.f) && osk_combat_gmst_set(&m, "fStaminaPowerBashBase", 13.f));
    CHECK(osk_combat_gmst_set(&m, "fPowerAttackStaminaPenalty", 2.f) && osk_combat_gmst_set(&m, "fCombatDistance", 100.f));
    CHECK(osk_combat_gmst_set(&m, "fBowZoomStaminaRegenDelay", 4.f) && osk_combat_gmst_set(&m, "fDamagedMagickaRegenDelay", 2.f));
    CHECK(osk_combat_gmst_set(&m, "fDamagedHealthRegenDelay", 1.5f));
    NEAR(osk_combat_bash_cost_ex(0, &m), 12.f, 0.f);
    NEAR(osk_combat_bash_cost_ex(1, &m), 13.f, 0.f);
    NEAR(osk_combat_power_attack_cost(10.f, &m), 60.f, 1e-5f);
    NEAR(m.combat_distance, 100.f, 0.f);
    NEAR(m.bow_zoom_stamina_regen_delay, 4.f, 0.f);
    const OskCombatGmst *set[2] = {&g, &m};
    for (int i = 0; i < 2; i++) {
        OskActorValues v;
        osk_av_init(&v, 100.f, 100.f, 100.f);
        osk_av_damage(&v, OSK_AV_MAGICKA, 10.f, set[i]);
        NEAR(v.delay[OSK_AV_MAGICKA], i ? 2.f : 0.5f, 0.f);
        osk_av_set_combat_health_regen(&v, 0.f); /* only one who does not heal in combat waits */
        osk_av_damage(&v, OSK_AV_HEALTH, 10.f, set[i]);
        NEAR(v.delay[OSK_AV_HEALTH], i ? 1.5f : 0.5f, 0.f);
    }
}

static void test_crit_spell_and_avs(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskActorValues t;
    /* the spell of a critical hit: only of one, and for an "on death" spell only of a killing one */
    OskHit h = {.weapon_damage = 10.f, .crit_damage = 5.f, .crit_chance = 1.f, .crit_spell = 0x1234u};
    osk_av_init(&t, 100.f, 0.f, 0.f);
    OskHitResult r = osk_combat_resolve(&h, NULL, &t, &g);
    CHECK(r.critical && r.crit_spell == 0x1234u);
    NEAR(r.damage, 15.f, 1e-4f);
    h.crit_on_death = 1;
    r = osk_combat_resolve(&h, NULL, &t, &g);
    CHECK(r.critical && !r.killed && r.crit_spell == 0);
    t.cur[0] = 15.f;
    r = osk_combat_resolve(&h, NULL, &t, &g);
    CHECK(r.killed && r.crit_spell == 0x1234u);
    h.crit_on_death = 0, h.crit_chance = 0.f;
    osk_av_init(&t, 100.f, 0.f, 0.f);
    r = osk_combat_resolve(&h, NULL, &t, &g);
    CHECK(!r.critical && r.crit_spell == 0);
    /* no CRDT damage: half the weapon's, unless the caller says 0 is meant */
    h.crit_chance = 1.f, h.crit_damage = 0.f;
    NEAR(osk_combat_resolve(&h, NULL, &t, &g).damage, 15.f, 1e-4f);
    h.crit_exact = 1;
    NEAR(osk_combat_resolve(&h, NULL, &t, &g).damage, 10.f, 1e-4f);

    /* ReflectDamage: that share of what the blow did after armour goes back as well; at most all, never of an arrow */
    OskDefense d;
    memset(&d, 0, sizeof d);
    d.armor_rating = 250.f, d.reflect_damage = 40.f; /* 30% armour */
    const OskHit blow = {.weapon_damage = 10.f};
    osk_av_init(&t, 100.f, 0.f, 0.f);
    r = osk_combat_resolve(&blow, &d, &t, &g);
    NEAR(r.damage, 7.f, 1e-4f);
    NEAR(r.reflect_damage, 2.8f, 1e-4f);
    CHECK(r.reflected);
    d.reflect_damage = 150.f;
    NEAR(osk_combat_resolve(&blow, &d, &t, &g).reflect_damage, 7.f, 1e-4f);
    const OskHit arrow = {.weapon_damage = 10.f, .kind = OSK_HIT_ARROW};
    r = osk_combat_resolve(&arrow, &d, &t, &g);
    CHECK(r.reflect_damage == 0.f && !r.reflected);
    NEAR(osk_combat_reflect_fraction(-5.f, 0), 0.f, 0.f);

    /* LeftWeaponSpeedMult, BowSpeedBonus, DragonRend */
    NEAR(osk_combat_weapon_speed(1.3f, 0.f), 1.3f, 0.f);
    NEAR(osk_combat_weapon_speed(1.3f, 1.35f), 1.755f, 1e-5f);
    NEAR(osk_combat_weapon_speed(0.f, 1.2f), 1.2f, 1e-5f);
    NEAR(osk_combat_bow_zoom_time(0.f), 1.f, 0.f);
    NEAR(osk_combat_bow_zoom_time(0.5f), 0.5f, 0.f);
    CHECK(!osk_combat_dragonrend_grounds(0.f) && osk_combat_dragonrend_grounds(1.f) && !osk_combat_dragonrend_grounds(-1.f));
}

static void test_seg(void) {
    f32 p0[3] = {0, 0, 0}, p1[3] = {10, 0, 0}, q0[3] = {5, 5, -5}, q1[3] = {5, 5, 5}, s, t;
    NEAR(osk_combat_seg_seg_dist2(p0, p1, q0, q1, &s, &t), 25.f, 1e-4f);
    NEAR(s, 0.5f, 1e-5f);
    NEAR(t, 0.5f, 1e-5f);
    /* parallel */
    f32 a0[3] = {0, 3, 0}, a1[3] = {10, 3, 0};
    NEAR(osk_combat_seg_seg_dist2(p0, p1, a0, a1, NULL, NULL), 9.f, 1e-4f);
    /* endpoint-to-endpoint */
    f32 b0[3] = {13, 4, 0}, b1[3] = {20, 4, 0};
    NEAR(osk_combat_seg_seg_dist2(p0, p1, b0, b1, NULL, NULL), 25.f, 1e-4f);
    /* degenerate (points) */
    NEAR(osk_combat_seg_seg_dist2(p0, p0, b0, b0, NULL, NULL), 13.f * 13.f + 16.f, 1e-3f);
    /* random: closest distance never larger than any sampled pair */
    for (int k = 0; k < 200; k++) {
        f32 P0[3], P1[3], Q0[3], Q1[3];
        for (int i = 0; i < 3; i++) P0[i] = rnd_range(-50, 50), P1[i] = rnd_range(-50, 50), Q0[i] = rnd_range(-50, 50),
                                    Q1[i] = rnd_range(-50, 50);
        f32 d2 = osk_combat_seg_seg_dist2(P0, P1, Q0, Q1, NULL, NULL);
        for (int a = 0; a <= 8; a++)
            for (int b = 0; b <= 8; b++) {
                f32 u = a / 8.f, v = b / 8.f, e = 0.f;
                for (int i = 0; i < 3; i++) {
                    f32 x = (P0[i] + (P1[i] - P0[i]) * u) - (Q0[i] + (Q1[i] - Q0[i]) * v);
                    e += x * x;
                }
                CHECK(d2 <= e + 1e-2f);
            }
    }
}

static OskCombatCapsule cap(f32 x, f32 y, f32 z, f32 r, f32 h, u32 id) {
    OskCombatCapsule c = {{x, y, z}, r, h, id};
    return c;
}

static void test_detection(void) {
    /* player at origin facing +Y; three targets: ahead (in reach), behind, far ahead */
    OskCombatCapsule caps[4] = {cap(0, 100, 0, 30, 120, 1), cap(0, -100, 0, 30, 120, 2), cap(0, 400, 0, 30, 120, 3),
                                cap(90, 90, 0, 30, 120, 4)};
    f32 o[3] = {0, 0, 60};
    u8 hit[4] = {0};
    u32 n = osk_combat_arc_hits(o, 0.f, 141.f, 0.6f, caps, 4, hit);
    CHECK(hit[0] && !hit[1] && !hit[2]);
    CHECK(hit[3]); /* 45 deg off-axis, widened by asin(30/127) */
    CHECK(n == 2);
    /* already-hit capsules are skipped */
    CHECK(osk_combat_arc_hits(o, 0.f, 141.f, 0.6f, caps, 4, hit) == 0);
    /* facing east (heading +90deg clockwise from +Y = +X) */
    memset(hit, 0, sizeof hit);
    OskCombatCapsule east = cap(100, 0, 0, 30, 120, 5);
    CHECK(osk_combat_arc_hits(o, 1.5708f, 141.f, 0.6f, &east, 1, hit) == 1);
    memset(hit, 0, sizeof hit);
    CHECK(osk_combat_arc_hits(o, -1.5708f, 141.f, 0.6f, &east, 1, hit) == 0);
    /* height: target on a ledge 300 above is out of the +-96 band */
    memset(hit, 0, sizeof hit);
    OskCombatCapsule ledge = cap(0, 100, 300, 30, 120, 6);
    CHECK(osk_combat_arc_hits(o, 0.f, 141.f, 0.6f, &ledge, 1, hit) == 0);

    /* blade sweep: a horizontal swing right -> forward -> left in front of the player hits capsule 0 (ahead) only. */
    f32 hilt0[3] = {20, 30, 100}, tip0[3] = {110, 30, 100}; /* blade pointing right */
    f32 hilt1[3] = {-20, 30, 100}, tip1[3] = {-110, 30, 100}; /* pointing left */
    f32 hiltA[3] = {0, 30, 100}, tipA[3] = {0, 120, 100};   /* ...through forward */
    OskCombatCapsule t1[2] = {cap(0, 100, 0, 30, 140, 1), cap(0, -100, 0, 30, 140, 2)};
    u8 h1[2] = {0};
    /* two-segment swing: right -> forward -> left */
    u32 c1 = osk_combat_sweep_blade(hilt0, tip0, hiltA, tipA, 3.f, t1, 2, 6, h1);
    c1 += osk_combat_sweep_blade(hiltA, tipA, hilt1, tip1, 3.f, t1, 2, 6, h1);
    CHECK(c1 == 1 && h1[0] && !h1[1]);
    /* tunnelling: a forward-pointing blade sliding from x=-200 to x=+200 in one frame. End poses miss capsule 0;
     * 8 sub-steps find it, 1 step (end poses only) does not. */
    f32 sh0[3] = {-200, 30, 100}, st0[3] = {-200, 150, 100}, sh1[3] = {200, 30, 100}, st1[3] = {200, 150, 100};
    u8 h2[2] = {0};
    CHECK(osk_combat_sweep_blade(sh0, st0, sh1, st1, 3.f, t1, 2, 1, h2) == 0);
    CHECK(osk_combat_sweep_blade(sh0, st0, sh1, st1, 3.f, t1, 2, 8, h2) == 1 && h2[0] && !h2[1]);
    /* seg vs capsule */
    f32 a[3] = {-50, 100, 60}, b[3] = {50, 100, 60};
    CHECK(osk_combat_seg_capsule(a, b, 1.f, &t1[0]));
    f32 c[3] = {-50, 140, 60}, d[3] = {50, 140, 60};
    CHECK(!osk_combat_seg_capsule(c, d, 1.f, &t1[0]));     /* 40 away, radius 30 + 1 */
    CHECK(osk_combat_seg_capsule(c, d, 12.f, &t1[0]));     /* thick blade reaches */
    f32 e[3] = {-50, 100, 200}, f[3] = {50, 100, 200};
    CHECK(!osk_combat_seg_capsule(e, f, 1.f, &t1[0]));     /* above the head (top 140) */
    /* facing (including wrap_pi safety against +/-Inf, NaN, and huge floats) */
    f32 from[3] = {0, 0, 0}, ahead[3] = {10, 100, 0}, side[3] = {100, 0, 0};
    CHECK(osk_combat_facing(from, 0.f, ahead, 1.05f));
    CHECK(!osk_combat_facing(from, 0.f, side, 1.05f));
    CHECK(osk_combat_facing(from, 1.5708f, side, 1.05f));
    (void)osk_combat_facing(from, INFINITY, ahead, 1.05f);
    (void)osk_combat_facing(from, -INFINITY, ahead, 1.05f);
    (void)osk_combat_facing(from, NAN, ahead, 1.05f);
    CHECK(osk_combat_facing(from, 6.2831853f * 10000.f, ahead, 1.05f));

    /* 3D pitch-aware melee hit check */
    f32 eye[3] = {0, 0, 118};
    OskCombatCapsule standing = cap(0, 100, 0, 24, 128, 10);
    OskCombatCapsule mudcrab = cap(0, 80, 0, 20, 24, 11);
    OskCombatCapsule dragon_head = cap(0, 100, 200, 30, 60, 12);
    u8 h3d[1] = {0};
    /* level aim hits standing enemy, misses mudcrab below and dragon head above */
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, 0.f, 141.f, 0.6f, 0.45f, &standing, 1, h3d) == 1);
    h3d[0] = 0;
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, 1.3f, 141.f, 0.6f, 0.45f, &standing, 1, h3d) == 0); /* looking up misses */
    h3d[0] = 0;
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, 0.f, 141.f, 0.6f, 0.45f, &mudcrab, 1, h3d) == 0);
    h3d[0] = 0;
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, -0.8f, 141.f, 0.6f, 0.45f, &mudcrab, 1, h3d) == 1); /* looking down hits */
    h3d[0] = 0;
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, 0.f, 160.f, 0.6f, 0.45f, &dragon_head, 1, h3d) == 0);
    h3d[0] = 0;
    CHECK(osk_combat_arc_hits_3d(eye, 0.f, 0.9f, 160.f, 0.6f, 0.45f, &dragon_head, 1, h3d) == 1); /* looking up hits */
}

static void test_registry(void) {
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    osk_combatants_reset();
    CHECK(osk_combatants_count() == 0);
    CHECK(osk_combatant_get(0x1234) == NULL);
    OskCombatant *c = osk_combatant_add(0x1234);
    CHECK(c && c->ref_id == 0x1234);
    CHECK(osk_combatant_add(0x1234) == c);
    CHECK(osk_combatant_get(0x1234) == c);
    osk_av_init(&c->av, 50.f, 0.f, 50.f);
    c->av.cur[2] = 10.f;
    c->stagger_t = 0.5f;
    osk_combatants_update(1.f, &g);
    CHECK(c->av.cur[2] > 10.f);
    CHECK(c->stagger_t <= 0.f);
    /* fill: the registry never runs out, hostile combatants are kept */
    c->flags |= OSK_CBT_F_HOSTILE;
    for (u32 i = 1; i <= OSK_COMBATANTS_MAX + 10; i++) CHECK(osk_combatant_add(0x10000 + i) != NULL);
    CHECK(osk_combatants_count() == OSK_COMBATANTS_MAX);
    CHECK(osk_combatant_get(0x1234) == c);
    u32 seen = 0;
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) seen += osk_combatant_at(i) != NULL;
    CHECK(seen == OSK_COMBATANTS_MAX);
    /* a full registry: actors standing here are registered once, not again every tick (40 here + stale hostiles) */
    osk_combatants_reset();
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) osk_combatant_add(0x20000 + i)->flags |= OSK_CBT_F_HOSTILE;
    u32 registered = 0;
    osk_combatants_update(1.f / 60.f, &g); /* the hostiles have been gone for a tick */
    for (int t = 0; t < 20; t++) {
        osk_combatants_update(1.f / 60.f, &g);
        for (u32 i = 0; i < 40; i++) {
            if (!osk_combatant_get(0x30000 + i)) registered++;
            osk_combatant_add(0x30000 + i);
        }
    }
    CHECK(registered == 40);
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void bench(void) {
    /* HOST timing: blade sweep (6 sub-steps) against 32 capsules, and 32 hit resolutions. */
    OskCombatCapsule caps[32];
    for (int i = 0; i < 32; i++) caps[i] = cap(rnd_range(-300, 300), rnd_range(-300, 300), 0, 30, 120, (u32)i);
    f32 h0[3] = {20, 30, 100}, t0[3] = {110, 30, 100}, h1[3] = {-20, 30, 100}, t1[3] = {-110, 30, 100};
    const int iters = 20000;
    volatile u32 sink = 0;
    double t = now_s();
    for (int k = 0; k < iters; k++) {
        u8 hit[32] = {0};
        sink += osk_combat_sweep_blade(h0, t0, h1, t1, 3.f, caps, 32, 6, hit);
    }
    double sweep_us = (now_s() - t) * 1e6 / iters;
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    OskHit h = {.weapon_damage = 7.f, .skill = 20.f};
    OskDefense d;
    memset(&d, 0, sizeof d);
    t = now_s();
    for (int k = 0; k < iters; k++) {
        OskActorValues v;
        osk_av_init(&v, 100.f, 100.f, 100.f);
        for (int j = 0; j < 32; j++) sink += osk_combat_resolve(&h, &d, &v, &g).killed;
    }
    double res_us = (now_s() - t) * 1e6 / iters;
    printf("HOST combat: blade sweep 6 steps x 32 capsules %.2f us; 32 hit resolves %.2f us (sink %u)\n", sweep_us, res_us,
           (unsigned)sink);
}

/* how many blows a friend takes for a slip, and that he forgets them (TG08B: Brynjolf, struck six times in ten minutes) */
/* A ghost (Actor.SetGhost: Nazir and his attacker until the player is there, DB10) loses no health to anything, but magicka. */
/* Actor.StartDeferredKill: down to nothing, and there he stays without dying of it, or mending */
static void test_deferred_kill(void) {
    OskCombatGmst g;
    OskActorValues v;
    osk_combat_gmst_defaults(&g);
    osk_av_init(&v, 100.f, 100.f, 100.f);
    v.rate[OSK_AV_HEALTH] = 10.f;
    v.essential = 4;
    CHECK(!osk_av_damage(&v, OSK_AV_HEALTH, 500.f, &g) && v.cur[OSK_AV_HEALTH] == 0.f);
    CHECK(!osk_av_damage_script(&v, OSK_AV_HEALTH, 5.f, &g) && osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 0, &g) == 0.f);
    CHECK(osk_av_damage(&v, OSK_AV_STAMINA, 500.f, &g));
    v.cur[OSK_AV_HEALTH] = 1.f;
    CHECK(osk_av_regen_per_sec(&v, OSK_AV_HEALTH, 0, &g) > 0.f);
}
/* a Hold Position package while he fights: within its sphere he is free, never past its edge, and back in when he is out of it */
static void test_hold(void) {
    const f32 c[3] = {0.f, 0.f, 0.f}, in[3] = {100.f, 0.f, 0.f}, edge[3] = {240.f, 0.f, 0.f}, out[3] = {300.f, 0.f, 0.f}, far_[3] = {2000.f, 0.f, 0.f}, inner[3] = {180.f, 0.f, 0.f};
    u8 back = 0;
    CHECK(osk_combat_hold(c, 256.f, in, in, &back) == OSK_AREA_FREE);
    CHECK(osk_combat_hold(c, 256.f, in, far_, &back) == OSK_AREA_FREE); /* to the edge */
    CHECK(osk_combat_hold(c, 256.f, edge, far_, &back) == OSK_AREA_HOLDS);
    CHECK(osk_combat_hold(c, 256.f, edge, in, &back) == OSK_AREA_FREE);
    CHECK(osk_combat_hold(c, 256.f, out, in, &back) == OSK_AREA_BACK && back);
    CHECK(osk_combat_hold(c, 256.f, edge, in, &back) == OSK_AREA_BACK); /* (not to and fro over the line) */
    CHECK(osk_combat_hold(c, 256.f, inner, in, &back) == OSK_AREA_FREE && !back);
}
static void test_ghost_unhurt(void) {
    OskCombatGmst g;
    OskActorValues v;
    osk_combat_gmst_defaults(&g);
    memset(&v, 0, sizeof v);
    for (int i = 0; i < OSK_AV_COUNT; i++) v.cur[i] = v.base[i] = 100.f;
    v.essential = 2;
    CHECK(!osk_av_damage(&v, OSK_AV_HEALTH, 500.f, &g) && v.cur[OSK_AV_HEALTH] == 100.f);
    osk_av_damage(&v, OSK_AV_MAGICKA, 30.f, &g);
    CHECK(v.cur[OSK_AV_MAGICKA] == 70.f);
    CHECK(!osk_av_damage_script(&v, OSK_AV_HEALTH, 50.f, &g) && v.cur[OSK_AV_HEALTH] == 50.f); /* a script's does count */
    CHECK(osk_av_damage_script(&v, OSK_AV_HEALTH, 10000.f, &g) && v.cur[OSK_AV_HEALTH] == 0.f);
    v.cur[OSK_AV_HEALTH] = 100.f;
    v.essential = 1;
    osk_av_damage(&v, OSK_AV_HEALTH, 40.f, &g);
    CHECK(v.cur[OSK_AV_HEALTH] == 60.f);
}
static void test_friend_slips(void) {
    OskCombatant c;
    memset(&c, 0, sizeof c);
    CHECK(!osk_combat_slip(&c, 1, 0, 1.f)); /* a friend, no fight: an attack */
    for (int i = 0; i < 4; i++) CHECK(osk_combat_slip(&c, 1, 1, 10.f + (f32)i));
    CHECK(osk_combat_slip(&c, 1, 1, 13.2f)); /* one with the last */
    CHECK(!osk_combat_slip(&c, 1, 1, 14.f)); /* the fifth */
    CHECK(osk_combat_slip(&c, 1, 1, 30.f)); /* forgotten */
    for (int i = 0; i < 40; i++) CHECK(osk_combat_slip(&c, 1, 1, 100.f + 4.f * (f32)i));
    for (int i = 0; i < 40; i++) CHECK(osk_combat_slip(&c, 3, 1, 300.f + (f32)i)); /* an ally in a fight: any number */
    for (int i = 0; i < 3; i++) CHECK(osk_combat_slip(&c, 3, 0, 400.f + (f32)i));
    CHECK(!osk_combat_slip(&c, 3, 0, 403.f));
    /* what GetFriendHit gives, which the Companions' "you want to go?" asks for 2 of */
    CHECK(osk_combat_slips(&c, 403.f) == 4 && osk_combat_slips(&c, 411.5f) == 2 && osk_combat_slips(&c, 420.f) == 0);
    for (int i = 0; i < 5; i++) CHECK(osk_combat_slip(&c, 3, 1, 500.f + (f32)i) && osk_combat_slips(&c, 500.f + (f32)i) == 1);
    CHECK(osk_combat_slip(&c, 2, 0, 505.f) && osk_combat_slips(&c, 505.f) == 1);
    CHECK(osk_combat_slip(&c, 1, 1, 506.f) && osk_combat_slips(&c, 506.f) == 2);
}

static int sees_yes(void *u) { ++*(int *)u; return 1; }
static int sees_no(void *u) { (void)u; return 0; }
static void test_arm_pick(void) { /* a guard: iron sword 7, hunting bow 7 with iron arrows 8 */
    OskCombatGmst g;
    osk_combat_gmst_defaults(&g);
    const f32 s[2] = {osk_combat_arm_score(7.f, 20.f, 1.f, 1.f, 0, &g), osk_combat_arm_score(15.f, 20.f, 1.f, 1.f, 1, &g)};
    CHECK(s[0] > s[1]); /* face to face the sword is the better one */
    CHECK(!osk_combat_arm_pick(s, 141.f, 60.f, 150.f, 0) && !osk_combat_arm_pick(s, 141.f, 60.f, 150.f, 1));
    CHECK(!osk_combat_arm_pick(s, 141.f, 60.f, 800.f, 0)); /* the sword in hand is kept a while longer ... */
    CHECK(osk_combat_arm_pick(s, 141.f, 60.f, 800.f, 1));  /* ... the bow until he is near */
    CHECK(!osk_combat_arm_pick(s, 141.f, 60.f, 440.f, 1));
    CHECK(osk_combat_arm_pick(s, 141.f, 60.f, 2000.f, 0)); /* a dragon overhead */
    const f32 brute[2] = {s[0], 0.f}; /* a style that has no use for bows */
    CHECK(!osk_combat_arm_pick(brute, 141.f, 60.f, 2000.f, 0));
}
static void test_flees(void) {
    const OskNerveGmst g = {{1000.f, 0.375f, 0.15f, 0.0375f, 0.f}, -0.25f, 1.f};
    CHECK(osk_combat_strength(10.f, 50.f, 0.5f) == 1000.f);
    CHECK(osk_combat_flees(0, 1.f, 1e6f, 1.f, 1e9f, &g));    /* a coward always, on sight */
    CHECK(!osk_combat_flees(1, 0.f, 1.f, 1e6f, 1e9f, &g));   /* nobody else before it is hurt */
    CHECK(osk_combat_flees(1, -0.25f, 1e6f, 1.f, 1e9f, &g)); /* (but one nearly as timid) */
    CHECK(!osk_combat_flees(1, 0.f, 40.f, 100.f, 1.f, &g));  /* a horse among a few bandits stands */
    CHECK(osk_combat_flees(1, 0.f, 37.f, 100.f, 1.f, &g));   /* and runs when it has had enough */
    CHECK(!osk_combat_flees(2, 0.f, 16.f, 100.f, 1.f, &g) && osk_combat_flees(2, 0.f, 14.f, 100.f, 1.f, &g));
    CHECK(!osk_combat_flees(4, 0.f, 0.001f, 1e6f, 1.f, &g)); /* the foolhardy never */
}

static void test_stands_off(void) { /* who has a spell and a blade, or claws */
    OskCombatStand s = {23.5f, 18.f, 2000.f, 600.f, 141.f, 0.5f, 0.5f, 0, 1};
    CHECK(!osk_combat_stands_off(&s)); /* a spider: near enough to run in and bite */
    s.dist = 1500.f;
    CHECK(osk_combat_stands_off(&s)); /* too far: it spits */
    s.blade = 60.f;
    CHECK(!osk_combat_stands_off(&s)); /* the bite is worth far more */
    s.blade = 10.f, s.dist = 300.f;
    CHECK(osk_combat_stands_off(&s)); /* a mage with a dagger */
    s.spell_range = 400.f;
    CHECK(!osk_combat_stands_off(&s)); /* flames reach no farther */
    s.spell = 0.f, s.spell_range = 2000.f;
    CHECK(!osk_combat_stands_off(&s));
    const OskCombatStand both = {10.f, 18.f, 2000.f, 300.f, 141.f, 0.5f, 0.5f, 1, 0};
    CHECK(!osk_combat_stands_off(&both)); /* a sword in one hand, the spell in the other */
}
static void test_on_compass(void) {
    OskCombatant c;
    memset(&c, 0, sizeof c);
    c.flags = OSK_CBT_F_HOSTILE;
    CHECK(!osk_combat_on_compass(&c, 0, 1)); /* an enemy, but not in a fight */
    c.flags |= OSK_CBT_F_IN_COMBAT;
    CHECK(osk_combat_on_compass(&c, 0, 0)); /* fights the player; searches for him */
    c.flags = OSK_CBT_F_HOSTILE, c.foe = 0xa2c94u;
    CHECK(osk_combat_on_compass(&c, 1, 0)); /* fights his follower */
    CHECK(!osk_combat_on_compass(&c, 0, 0)); /* bandits and a bear: none of his business until they know of him */
    CHECK(osk_combat_on_compass(&c, 0, 1) && osk_combat_on_compass(&c, 0, 0)); /* ... from then on, without a flicker */
    c.foe = 0;
    CHECK(!osk_combat_on_compass(&c, 0, 0));
    c.foe = 0x1234u;
    CHECK(!osk_combat_on_compass(&c, 0, 0)); /* (another fight) */
    c.flags = 0;
    CHECK(!osk_combat_on_compass(&c, 0, 1)); /* a guard who fights a wolf */
    c.flags = OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT | OSK_CBT_F_DEAD;
    CHECK(!osk_combat_on_compass(&c, 1, 1));
}
static void test_threat(void) { /* a giant: 1024, 750, 375 */
    OskCombatant c;
    int looks = 0;
    memset(&c, 0, sizeof c);
    c.ring[0] = 1024, c.ring[1] = 750, c.ring[2] = 375;
    CHECK(osk_combat_threat(&c, 1100.f, 1, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_NONE);
    CHECK(osk_combat_threat(&c, 900.f, 0, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_NONE); /* not noticed */
    int said = 0;
    for (int i = 0; i < 1200; i++) { /* two minutes in the outer ring */
        const int r = osk_combat_threat(&c, 900.f, 1, 1, sees_yes, &looks, 0.1f); /* (loud, but out there) */
        CHECK(r == OSK_THREAT_WAITS || r == OSK_THREAT_NOW);
        said += r == OSK_THREAT_NOW;
    }
    CHECK(said >= 23 && said <= 25 && looks == said && c.threats == 0);
    CHECK(osk_combat_threat(&c, 1030.f, 1, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_NONE && !c.threatens);
    f32 t = 0.f; /* in the middle one: at 0, 5 and 10 s, and at 15 it comes */
    said = 0;
    for (int r = 0; r != OSK_THREAT_ATTACKS && t < 60.f; t += 0.05f) r = osk_combat_threat(&c, 600.f, 1, 0, NULL, NULL, 0.05f), said += r == OSK_THREAT_NOW;
    CHECK(said == 3 && t > 14.8f && t < 15.6f && !c.threatens);
    CHECK(osk_combat_threat(&c, 600.f, 1, 0, sees_no, NULL, 0.1f) == OSK_THREAT_WAITS && c.threatens); /* only to whom it sees */
    CHECK(osk_combat_threat(&c, 600.f, 1, 1, sees_no, NULL, 0.1f) == OSK_THREAT_ATTACKS); /* a blow struck there */
    CHECK(osk_combat_threat(&c, 300.f, 1, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_ATTACKS); /* too near */
    c.ring[0] = 0, c.ring[1] = c.ring[2] = 600; /* older records: one ring */
    CHECK(osk_combat_threat(&c, 601.f, 1, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_NONE && osk_combat_threat(&c, 599.f, 1, 0, sees_yes, &looks, 0.1f) == OSK_THREAT_ATTACKS);
}

/* A mammoth after someone who runs, faster than him by half: it lets him be at the edge of its fight, as the original does. */
static f32 hunt(OskCombatant *c, f32 looks_back, f32 hit_t, int *held) {
    f32 self[3] = {0, 0, 0}, he[3] = {0, 600, 0}, far = 0.f;
    memset(c, 0, sizeof *c);
    c->last_hit_t = hit_t;
    *held = 0;
    for (int i = 0; i < 600; i++) { /* a minute */
        he[1] += 35.f;
        const int a = osk_combat_area(c, self, he, looks_back, 190.f);
        *held += a != OSK_AREA_FREE;
        if (a == OSK_AREA_FREE && he[1] - self[1] > 150.f) self[1] += 50.f;
        if (a == OSK_AREA_BACK) self[1] -= 50.f;
        if (self[1] > far) far = self[1];
        c->last_hit_t += 0.1f;
    }
    return far;
}
static void test_area(void) {
    OskCombatant c;
    int held;
    f32 far = hunt(&c, 0.f, 1e9f, &held);
    CHECK(far > 3800.f && far <= 4096.f + 50.f && held > 400);
    far = hunt(&c, 0.f, 5.f, &held); /* he struck it */
    CHECK(far > 7900.f && far <= 8192.f + 50.f && held > 300);
    far = hunt(&c, 3.14159f, 1e9f, &held); /* he looks at it all the time: it stays with him */
    CHECK(far > 20000.f && held == 0);
    /* pushed out of it: back until it is well inside; and free at once when he comes back in */
    memset(&c, 0, sizeof c);
    c.last_hit_t = 1e9f;
    const f32 o[3] = {0, 0, 0}, out[3] = {0, 4200, 0}, edge[3] = {0, 3900, 0}, in[3] = {0, 3700, 0}, he[3] = {0, 9000, 0}, near[3] = {0, 3000, 0};
    CHECK(osk_combat_area(&c, o, he, 0.f, 190.f) == OSK_AREA_FREE);
    CHECK(osk_combat_area(&c, edge, he, 0.f, 190.f) == OSK_AREA_HOLDS);
    CHECK(osk_combat_area(&c, out, he, 0.f, 190.f) == OSK_AREA_BACK && osk_combat_area(&c, edge, he, 0.f, 190.f) == OSK_AREA_BACK);
    CHECK(osk_combat_area(&c, in, he, 0.f, 190.f) == OSK_AREA_FREE && osk_combat_area(&c, edge, he, 0.f, 190.f) == OSK_AREA_HOLDS);
    CHECK(osk_combat_area(&c, out, near, 3.14159f, 190.f) == OSK_AREA_FREE);
}

int main(void) {
    test_area();
    test_threat();
    test_on_compass();
    test_friend_slips();
    test_ghost_unhurt();
    test_deferred_kill();
    test_hold();
    test_gmst();
    test_formulas();
    test_skill_factors();
    test_regen();
    test_resolve();
    test_difficulty();
    test_stagger();
    test_bash_and_attack_data();
    test_settings();
    test_crit_spell_and_avs();
    test_seg();
    test_detection();
    test_registry();
    test_arm_pick();
    test_stands_off();
    test_flees();
    bench();
    printf("combat ok\n");
    return 0;
}
