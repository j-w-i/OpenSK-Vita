/* Unit tests for Skyrim LE World & RPG systems:
 *   - engine/game/blessings.{h,c}: 13 Standing Stones + Aetherial Crown, 9 Divines Shrines, 7 Diseases,
 *     72h Sanguinare Vampiris -> Vampirism Stages 1-4 + sunlight + feeding, Lycanthropy + Beast Form,
 *     Sleep Rested bonuses, skills XP sync, and 'BLES' OSKV save chunk.
 *   - engine/game/crime.{h,c}: 9 Holds mapped by Crime Faction FormIDs, Skyrim LE bounty rules,
 *     witness tracking & last-witness-killed removal message, guard reactions, resist/yield/fine/jail,
 *     pickpocketing formula + all perks, and 'CRIM' OSKV save chunk.
 *   - engine/game/mount.{h,c}: Horse riding speeds/stamina/jump/steep-slope climbing/mounted combat/owned horse
 *     fast-travel transfer, furniture sitting (chair/bench/throne/bed), hold-Activate object grab & Telekinesis
 *     critically-damped spring-damper controller. */
#include "game_test.h"

#include "game/blessings.h"
#include "game/crime.h"
#include "game/mount.h"
#include "game/skills.h"
#include "save/save.h"

/* ============================================================================
 * 1. BLESSINGS, STANDING STONES, SHRINES, DISEASES, VAMPIRISM & LYCANTHROPY
 * ============================================================================ */
static void test_standing_stones_and_crown(void) {
    OskBlessings b;
    OskBlessingBonuses bon;
    osk_blessings_init(&b);

    /* All 13 Standing Stones have unique names and valid Skyrim.esm FormIDs. */
    for (int i = 1; i < OSK_STONE_COUNT; i++) {
        const OskStoneInfo *info = osk_blessings_stone_info((OskStandingStone)i);
        CHECK(info && info->id == (OskStandingStone)i && info->name && info->name[0] != '\0');
        const u32 fid = info->ability_form ? info->ability_form : info->power_form;
        CHECK(fid != 0u);
        CHECK(osk_blessings_stone_from_form(fid) == (OskStandingStone)i);
        if (info->perk_form) CHECK(osk_blessings_stone_from_form(info->perk_form) == (OskStandingStone)i);
    }

    /* Mutually exclusive activation without Aetherial Crown. */
    CHECK(osk_blessings_activate_stone(&b, OSK_STONE_STEED) == 1); /* newly discovered */
    CHECK(osk_blessings_activate_stone(&b, OSK_STONE_STEED) == 0); /* already discovered */
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.carry_weight_bonus, 100.f, 1e-5);
    CHECK(bon.weightless_equipped_armor == 1);
    CHECK(bon.active_power_form == 0u);

    CHECK(osk_blessings_activate_stone(&b, OSK_STONE_LORD) == 1);
    CHECK(!osk_blessings_has_stone(&b, OSK_STONE_STEED));
    CHECK(osk_blessings_has_stone(&b, OSK_STONE_LORD));
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.carry_weight_bonus, 0.f, 1e-5);
    CHECK(bon.weightless_equipped_armor == 0);
    CHECK_NEAR(bon.armor_rating_bonus, 50.f, 1e-5);
    CHECK_NEAR(bon.magic_resist_pct, 25.f, 1e-5);

    /* Atronach, Apprentice, Lady, and active power stones (Ritual/Serpent/Shadow/Tower). */
    osk_blessings_activate_stone(&b, OSK_STONE_ATRONACH);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.magicka_bonus, 50.f, 1e-5);
    CHECK_NEAR(bon.spell_absorb_pct, 50.f, 1e-5);
    CHECK_NEAR(bon.magicka_regen_pct, -50.f, 1e-5);

    osk_blessings_activate_stone(&b, OSK_STONE_APPRENTICE);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.magicka_regen_pct, 100.f, 1e-5);
    CHECK_NEAR(bon.magic_resist_pct, -100.f, 1e-5);

    osk_blessings_activate_stone(&b, OSK_STONE_LADY);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.health_regen_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.stamina_regen_pct, 25.f, 1e-5);

    osk_blessings_activate_stone(&b, OSK_STONE_RITUAL);
    osk_blessings_compute(&b, 0, &bon);
    CHECK(bon.active_power_form == OSK_STONE_PW_RITUAL);
    osk_blessings_activate_stone(&b, OSK_STONE_SERPENT);
    osk_blessings_compute(&b, 0, &bon);
    CHECK(bon.active_power_form == OSK_STONE_PW_SERPENT);
    osk_blessings_activate_stone(&b, OSK_STONE_SHADOW);
    osk_blessings_compute(&b, 0, &bon);
    CHECK(bon.active_power_form == OSK_STONE_PW_SHADOW);
    osk_blessings_activate_stone(&b, OSK_STONE_TOWER);
    osk_blessings_compute(&b, 0, &bon);
    CHECK(bon.active_power_form == OSK_STONE_PW_TOWER);

    /* Aetherial Crown second stone slot. */
    osk_blessings_activate_stone(&b, OSK_STONE_WARRIOR);
    osk_blessings_set_aetherial_crown(&b, 1);
    osk_blessings_activate_stone(&b, OSK_STONE_STEED); /* Warrior moves to crown slot */
    CHECK(osk_blessings_has_stone(&b, OSK_STONE_STEED) && osk_blessings_has_stone(&b, OSK_STONE_WARRIOR));
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.carry_weight_bonus, 100.f, 1e-5);
    CHECK(bon.skill_stone_mask == OSK_SKILL_STONE_WARRIOR);

    /* Unequipping crown disables crown stone while keeping it stored. */
    osk_blessings_set_aetherial_crown(&b, 0);
    CHECK(osk_blessings_has_stone(&b, OSK_STONE_STEED) && !osk_blessings_has_stone(&b, OSK_STONE_WARRIOR));
    osk_blessings_set_aetherial_crown(&b, 1);
    CHECK(osk_blessings_has_stone(&b, OSK_STONE_WARRIOR));
}

static void test_shrines_diseases_vampirism_lycanthropy_sleep(void) {
    OskBlessings b;
    OskBlessingBonuses bon;
    OskPlayerSkills sk;
    osk_blessings_init(&b);
    osk_skills_init(&sk);

    /* All 9 Divines shrine metadata & lookup */
    for (int i = 1; i < OSK_SHRINE_COUNT; i++) {
        const OskShrineInfo *si = osk_blessings_shrine_info((OskShrineDivine)i);
        CHECK(si && si->spell_form != 0u && osk_blessings_shrine_from_form(si->spell_form) == (OskShrineDivine)i);
    }

    /* Contract diseases respecting resistance */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ROCKJOINT, 50.f, 0.75f) == 0); /* resisted */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ROCKJOINT, 50.f, 0.25f) == 1); /* contracted */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ROCKJOINT, 0.f, 0.0f) == 0);   /* already infected */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ATAXIA, 100.f, 0.0f) == 0);    /* 100% resist */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ATAXIA, 0.f, 0.0f) == 1);
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_WITBANE, 0.f, 0.0f) == 1);
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_BONE_BREAK_FEVER, 0.f, 0.0f) == 1);
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_BRAIN_ROT, 0.f, 0.0f) == 1);
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_RATTLES, 0.f, 0.0f) == 1);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.melee_damage_pct, -25.f, 1e-5);
    CHECK_NEAR(bon.magicka_regen_pct, -50.f, 1e-5);
    CHECK_NEAR(bon.stamina_regen_pct, -50.f, 1e-5);
    CHECK_NEAR(bon.lockpick_penalty_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.pickpocket_penalty_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.stamina_bonus, -25.f, 1e-5);
    CHECK_NEAR(bon.magicka_bonus, -25.f, 1e-5);

    /* Activating any Divine Shrine cures ALL diseases and grants an 8-real-hour blessing. */
    CHECK(osk_blessings_activate_shrine(&b, OSK_SHRINE_TALOS) == 6);
    CHECK(b.disease_mask == 0u && b.active_shrine == OSK_SHRINE_TALOS);
    CHECK_NEAR(b.shrine_time_left_s, OSK_SHRINE_DURATION_S, 1e-3);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.shout_cooldown_mult, 0.80f, 1e-5);

    /* Activating another shrine replaces the previous one. */
    osk_blessings_activate_shrine(&b, OSK_SHRINE_DIBELLA);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.shout_cooldown_mult, 1.00f, 1e-5);
    CHECK_NEAR(bon.skill_bonus[OSK_AV_SPEECHCRAFT - OSK_AV_FIRST_SKILL], 10.f, 1e-5);

    /* Real-time expiry after 8 hours. */
    osk_blessings_update_real_time(&b, OSK_SHRINE_DURATION_S + 1.f);
    CHECK(b.active_shrine == OSK_SHRINE_NONE);

    /* 72-hour Sanguinare Vampiris -> Vampirism Stages 1..4 */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_SANGUINARE_VAMPIRIS, 0.f, 0.0f) == 1);
    osk_blessings_compute(&b, 0, &bon);
    CHECK_NEAR(bon.health_bonus, -25.f, 1e-5);
    osk_blessings_advance_game_hours(&b, 71.f);
    CHECK(b.vampire_stage == 0 && osk_blessings_has_disease(&b, OSK_DISEASE_SANGUINARE_VAMPIRIS));
    osk_blessings_advance_game_hours(&b, 1.f); /* 72 hours reached */
    CHECK(b.vampire_stage == 1 && !osk_blessings_has_disease(&b, OSK_DISEASE_SANGUINARE_VAMPIRIS));

    /* Vampires are 100% immune to diseases. */
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ROCKJOINT, 0.f, 0.0f) == 0);

    /* Stage 1 -> Stage 4 over 72 unfed hours, sunlight penalties & frost/fire/illusion/sneak. */
    osk_blessings_advance_game_hours(&b, 72.f);
    CHECK(b.vampire_stage == 4);
    osk_blessings_compute(&b, 1 /* in_sunlight */, &bon);
    CHECK_NEAR(bon.frost_resist_pct, 100.f, 1e-5);
    CHECK_NEAR(bon.fire_resist_pct, -100.f, 1e-5);
    CHECK_NEAR(bon.illusion_mag_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.sneak_bonus_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.health_bonus, -60.f, 1e-5);
    CHECK_NEAR(bon.magicka_bonus, -60.f, 1e-5);
    CHECK_NEAR(bon.stamina_bonus, -60.f, 1e-5);
    CHECK(bon.sunlight_no_regen == 1 && bon.vampire_hated == 1);
    CHECK(bon.vampire_servant_form == OSK_VAMP_POWER_SERVANT_4);

    /* Feeding resets Stage 4 -> Stage 1. */
    CHECK(osk_blessings_vampire_feed(&b) == 1);
    CHECK(b.vampire_stage == 1 && b.vampire_feeds == 1);
    osk_blessings_compute(&b, 0 /* night / indoors */, &bon);
    CHECK_NEAR(bon.frost_resist_pct, 25.f, 1e-5);
    CHECK_NEAR(bon.fire_resist_pct, -25.f, 1e-5);
    CHECK_NEAR(bon.health_bonus, 0.f, 1e-5);
    CHECK(bon.sunlight_no_regen == 0 && bon.vampire_hated == 0);

    /* Sleep bonuses & skills XP sync */
    CHECK(osk_blessings_cure_vampirism(&b) == 1 && b.vampire_stage == 0);
    osk_blessings_activate_stone(&b, OSK_STONE_WARRIOR);
    CHECK(osk_blessings_on_sleep(&b, 0, 0) == OSK_SKILL_RESTED);
    CHECK(osk_blessings_on_sleep(&b, 1, 0) == OSK_SKILL_WELL_RESTED);
    osk_blessings_sync_skills(&b, &sk);
    CHECK_NEAR(osk_skills_xp_mult(&sk, 0 /* One-Handed */), 1.32f, 1e-5);
    CHECK(osk_blessings_on_sleep(&b, 1, 1) == OSK_SKILL_LOVERS_COMFORT);
    osk_blessings_sync_skills(&b, &sk);
    CHECK_NEAR(osk_skills_xp_mult(&sk, 0), 1.20f * 1.15f, 1e-5);

    /* Lover Stone blocks sleep bonus. */
    osk_blessings_activate_stone(&b, OSK_STONE_LOVER);
    CHECK(osk_blessings_on_sleep(&b, 1, 1) == OSK_SKILL_RESTED_NONE);
    osk_blessings_sync_skills(&b, &sk);
    CHECK_NEAR(osk_skills_xp_mult(&sk, 0), 1.15f, 1e-5);

    /* Lycanthropy: 100% disease immunity, disables rested bonuses, Beast Form state/feed/expiry. */
    osk_blessings_activate_stone(&b, OSK_STONE_WARRIOR);
    osk_blessings_set_werewolf(&b, 1);
    CHECK(osk_blessings_contract_disease(&b, OSK_DISEASE_ROCKJOINT, 0.f, 0.0f) == 0);
    CHECK(osk_blessings_on_sleep(&b, 1, 1) == OSK_SKILL_RESTED_NONE);
    CHECK(osk_blessings_beast_form_start(&b) == 1 && b.beast_form_active == 1);
    CHECK_NEAR(b.beast_form_time_left_s, OSK_BEAST_FORM_BASE_S, 1e-3);
    CHECK(osk_blessings_beast_form_feed(&b) == 1);
    CHECK_NEAR(b.beast_form_time_left_s, OSK_BEAST_FORM_BASE_S + OSK_BEAST_FORM_FEED_S, 1e-3);
    osk_blessings_compute(&b, 0, &bon);
    CHECK(bon.beast_form_active == 1);
    CHECK_NEAR(bon.health_bonus, 100.f, 1e-5);
    CHECK_NEAR(bon.stamina_bonus, 100.f, 1e-5);
    CHECK_NEAR(bon.carry_weight_bonus, 100.f, 1e-5);
    osk_blessings_update_real_time(&b, 200.f);
    CHECK(b.beast_form_active == 0);

    /* BLES OSKV save chunk round-trip & corruption rejection. */
    static u8 buf[4096];
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, sizeof buf);
    OskBlessingsSave sv;
    osk_blessings_save_fill(&b, &sv);
    osk_save_put(&w, OSK_SAVE_CHUNK_BLESS, OSK_BLESSINGS_SAVE_VERSION, &sv, sizeof sv);
    OskSaveMeta meta;
    memset(&meta, 0, sizeof meta);
    meta.label = "bless test";
    const u32 n = osk_save_finish(&w, &meta);
    CHECK(n > 0);
    OskSaveImage img;
    CHECK(osk_save_parse(buf, n, &img) == OSK_OK);
    u32 sz = 0, ver = 0;
    const void *p = osk_save_find(&img, OSK_SAVE_CHUNK_BLESS, &sz, &ver);
    CHECK(p && sz == sizeof(OskBlessingsSave) && ver == OSK_BLESSINGS_SAVE_VERSION);
    OskBlessings b2;
    osk_blessings_init(&b2);
    CHECK(osk_blessings_save_apply(&b2, p, sz) == 1);
    CHECK(b2.active_stone == b.active_stone && b2.is_werewolf == 1 && b2.beast_transformations == 1);
    sv.active_stone = 99;
    CHECK(osk_blessings_save_apply(&b2, &sv, sizeof sv) == 0);
}

/* ============================================================================
 * 2. CRIME, BOUNTY, WITNESSES, GUARD ARREST, JAIL, YIELD & PICKPOCKETING
 * ============================================================================ */
static int world_has_perk_cb(void *u, u32 perk) {
    return osk_skills_has_perk((const OskPlayerSkills *)u, perk);
}

static void test_crime_and_pickpocket(void) {
    OskCrimeSys c;
    osk_crime_init(&c);

    /* All 9 Holds mapped bijectively by Crime Faction FormIDs. */
    for (int h = 0; h < OSK_HOLD_COUNT; h++) {
        const u32 fac = osk_crime_hold_faction((OskHold)h);
        CHECK(fac != 0u && osk_crime_hold_from_faction(fac) == h);
        CHECK(osk_crime_hold_name((OskHold)h)[0] != '\0');
    }
    CHECK(osk_crime_hold_from_faction(OSK_CRIME_FACTION_WHITERUN) == OSK_HOLD_WHITERUN);
    CHECK(osk_crime_hold_from_faction(0xDEADBEEFu) == -1);

    /* Exact Skyrim LE bounty values */
    CHECK(osk_crime_default_bounty(OSK_CRIME_THEFT, 1) == 1u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_THEFT, 50) == 25u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_PICKPOCKET, 0) == 25u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_TRESPASS, 0) == 5u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_ASSAULT, 0) == 40u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_HORSE_THEFT, 0) == 100u);
    CHECK(osk_crime_default_bounty(OSK_CRIME_MURDER, 0) == 1000u);

    /* Unwitnessed theft increments stolen_count but adds 0 bounty. */
    CHECK(osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_THEFT, 200, 0) == -1);
    CHECK(c.holds[OSK_HOLD_WHITERUN].stolen_count == 1 && c.holds[OSK_HOLD_WHITERUN].bounty == 0);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_IGNORE);

    /* Witnessed trespass (5g -> WARN), assault (40g -> ARREST), resist -> ATTACK, yield -> ARREST. */
    CHECK(osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_TRESPASS, 0, 0x1001u) >= 0);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 5u && osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_WARN);
    CHECK(osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_ASSAULT, 0, 0x1001u) >= 0);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 45u && c.holds[OSK_HOLD_WHITERUN].violent_bounty == 40u);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_ARREST);

    osk_crime_resist_arrest(&c, OSK_HOLD_WHITERUN);
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_ATTACK);
    CHECK(osk_crime_yield(&c, OSK_HOLD_WHITERUN) == 1); /* non-murder yield accepted! */
    CHECK(osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_ARREST);

    /* Pay fine: insufficient gold rejected; sufficient gold clears bounty & flags stolen confiscation. */
    u32 paid = 0;
    int confiscate = 0;
    CHECK(osk_crime_pay_fine(&c, OSK_HOLD_WHITERUN, 20, &paid, &confiscate) == 0);
    CHECK(osk_crime_pay_fine(&c, OSK_HOLD_WHITERUN, 100, &paid, &confiscate) == 1);
    CHECK(paid == 45u && confiscate == 1 && c.holds[OSK_HOLD_WHITERUN].bounty == 0u && c.fines_paid == 1u);

    /* Multi-witness murder: killing 1 of 2 keeps bounty; killing last clears bounty + prints exact HUD line. */
    const int inc = osk_crime_report(&c, OSK_HOLD_WHITERUN, OSK_CRIME_MURDER, 0, 0x2001u);
    CHECK(inc >= 0 && osk_crime_add_witness(&c, inc, 0x2002u) == 1);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 1000u && osk_crime_guard_check(&c, OSK_HOLD_WHITERUN) == OSK_GUARD_ATTACK);
    CHECK(osk_crime_yield(&c, OSK_HOLD_WHITERUN) == 0); /* murder bounty -> yield refused */

    char msg[96];
    CHECK(osk_crime_witness_killed(&c, 0x2001u, msg, sizeof msg) == 0u && msg[0] == '\0');
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 1000u);
    CHECK(osk_crime_witness_killed(&c, 0x2002u, msg, sizeof msg) == 1000u);
    CHECK(c.holds[OSK_HOLD_WHITERUN].bounty == 0u && c.holds[OSK_HOLD_WHITERUN].violent_bounty == 0u);
    CHECK(strcmp(msg, "Last witness killed. 1000 bounty removed from Whiterun.") == 0);

    /* Jail time & skill XP progress loss (without reducing base skill levels). */
    osk_crime_report(&c, OSK_HOLD_RIFT, OSK_CRIME_THEFT, 500, 0x3001u); /* 250g bounty -> 3 days */
    CHECK(c.holds[OSK_HOLD_RIFT].bounty == 250u);
    u32 days = 0;
    f32 xp_lost = 0.f;
    CHECK(osk_crime_go_to_jail(&c, OSK_HOLD_RIFT, &days, &xp_lost) == 1);
    CHECK(days == 3u && c.holds[OSK_HOLD_RIFT].bounty == 0u && c.times_jailed == 1u && c.days_jailed == 3u);
    CHECK_NEAR(xp_lost, 3.0f / 7.0f, 1e-5);

    OskPlayerSkills sk;
    osk_skills_init(&sk);
    osk_skills_add_xp(&sk, 0, 100.f);
    const f32 base_before = sk.base[0];
    const f32 xp_before = sk.xp[0];
    osk_crime_apply_jail_xp_loss(&sk, days);
    CHECK_NEAR(sk.base[0], base_before, 1e-6);
    CHECK(xp_before > 0.f && sk.xp[0] == 0.f); /* 250 gold x fCrimeGoldSkillPenaltyMult: more skills than have progress */

    /* Jail skill penalty: floor(gold x mult) skills lose all their progress, the least progress first */
    {
        OskCrimeGmst cg;
        osk_crime_gmst_defaults(&cg);
        CHECK_NEAR(cg.skill_penalty_mult, 0.1f, 1e-7);
        for (int i = 0; i < OSK_SKILL_COUNT; i++) sk.xp[i] = (f32)(i + 1);
        CHECK(osk_crime_jail_skill_penalty(&sk, 49u, cg.skill_penalty_mult) == 4u);
        for (int i = 0; i < OSK_SKILL_COUNT; i++) CHECK_NEAR(sk.xp[i], i < 4 ? 0.f : (f32)(i + 1), 0);
        CHECK(osk_crime_jail_skill_penalty(&sk, 49u, 0.2f) == 9u); /* mutated setting: 9 more */
        CHECK(sk.xp[12] == 0.f && sk.xp[13] == 14.f);
        CHECK(osk_crime_jail_skill_penalty(&sk, 49u, 0.f) == 0u && sk.xp[13] == 14.f);
        CHECK(osk_crime_jail_skill_penalty(&sk, 1000u, cg.skill_penalty_mult) == 5u); /* until none has progress */
        /* the sentence carries its gold to osk_crime_apply_jail_xp_loss: 40 gold = 4 skills, not the day's 100 */
        for (int i = 0; i < OSK_SKILL_COUNT; i++) sk.xp[i] = (f32)(i + 1);
        osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_ASSAULT, 0, 0x3002u);
        CHECK(osk_crime_go_to_jail(&c, OSK_HOLD_REACH, &days, &xp_lost) == 1 && days == 1u);
        osk_crime_apply_jail_xp_loss(&sk, days);
        CHECK(sk.xp[3] == 0.f && sk.xp[4] == 5.f);
        osk_crime_apply_jail_xp_loss(&sk, 1u); /* no sentence before it: 100 gold a day */
        CHECK(sk.xp[13] == 0.f && sk.xp[14] == 15.f);
        c.times_jailed = 1u, c.days_jailed = 3u;
    }

    /* Default bounties: literal, so a changed default fails */
    CHECK(osk_crime_default_bounty(OSK_CRIME_JAILBREAK, 0) == 100u && osk_crime_default_bounty(OSK_CRIME_PICKPOCKET, 0) == 25u);
    {
        OskCrimeSys d;
        osk_crime_init(&d);
        CHECK(d.gmst.gold_escape == 100u && d.gmst.gold_pickpocket == 25u);
        CHECK(osk_crime_bounty_for_hold(&d, OSK_HOLD_PALE, OSK_CRIME_JAILBREAK, 0) == 100u);
        CHECK(osk_crime_bounty_for_hold(&d, OSK_HOLD_PALE, OSK_CRIME_PICKPOCKET, 0) == 25u);
        osk_crime_report(&d, OSK_HOLD_PALE, OSK_CRIME_PICKPOCKET, 0, 0x3003u);
        CHECK(d.holds[OSK_HOLD_PALE].bounty == 25u);

        /* Bribes. Guards: (10 + 1.3 x 1000) x 0.5 x ((1 + 0.1 (100 - speech)) / 11) ^ 1.4 */
        d.holds[OSK_HOLD_PALE].bounty = 1000u;
        CHECK(osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 0.f, 0) == 655u);
        CHECK(osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 50.f, 0) == 280u);
        CHECK(osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 100.f, 0) == 23u);
        static const struct { const char *name; f32 v; u32 cost; } k[] = {
            {"fBribeScale", 1.f, 561u}, {"fBribeCostCurve", 1.f, 357u}, {"fBribeSpeechcraftMult", 0.03f, 339u},
            {"fBribeMult", 0.f, 216u}, {"fBribeBase", 110.f, 302u}};
        for (u32 i = 0; i < sizeof k / sizeof k[0]; i++) {
            OskCrimeSys m = d;
            CHECK(osk_crime_gmst_set(&m, k[i].name, k[i].v));
            CHECK_NEAR(osk_crime_bribe_cost(&m, OSK_HOLD_PALE, 50.f, 0), k[i].cost, 0);
        }
        /* Thieves Guild: a share of the bounty, whatever the settings and the speech */
        osk_crime_set_thieves_guild(&d, 1, 0, 0u);
        osk_crime_gmst_set(&d, "fBribeScale", 9.f);
        CHECK(osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 50.f, 1) == 500u && osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 0.f, 1) == 500u);
        osk_crime_set_thieves_guild(&d, 1, 0, 1u << OSK_HOLD_PALE);
        CHECK(osk_crime_bribe_cost(&d, OSK_HOLD_PALE, 50.f, 1) == 250u);
        /* the same three defaults as the dialogue bribe: 0.5 x (10 + 1) x (1 + 0.1 x 100) ^ 1.4 = 157.8 */
        OskSpeechGmst sg;
        osk_speech_defaults(&sg);
        osk_crime_gmst_defaults(&d.gmst);
        CHECK(sg.bribe_scale == d.gmst.bribe_scale && sg.bribe_curve == d.gmst.bribe_cost_curve && sg.bribe_speech == d.gmst.bribe_speech_mult);
        CHECK(osk_speech_bribe_cost(&sg, 15.f, 10u, 15.f, 10u, 0, 1.f) == 157);
    }

    /* Pickpocketing formula + all Skyrim LE perks */
    OskPickpocketParams pp;
    memset(&pp, 0, sizeof pp);
    pp.player_skill = 15.f;
    pp.target_skill = 15.f;
    pp.item_value = 100.f;
    pp.item_weight = 1.f;
    const f32 base_ch = osk_crime_pickpocket_chance(&pp);
    CHECK_NEAR(base_ch, 37.25f, 1e-4); /* 20 + 15 + 20 - 0.25 x 15 - 0.1 x 100 - 4 x 1 */

    /* Detection reduces chance */
    pp.target_detected = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), base_ch - 25.f, 1e-4);
    pp.target_detected = 0;

    /* Light Fingers 1..5 increases chance */
    pp.light_fingers_rank = 2;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), base_ch + 40.f, 1e-4);
    pp.light_fingers_rank = 0;

    /* Night Thief (+25% sleeping) */
    pp.target_sleeping = 1;
    pp.perk_night_thief = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), base_ch + 25.f, 1e-4);
    pp.target_sleeping = 0;
    pp.perk_night_thief = 0;

    /* Cutpurse (+50% gold) */
    pp.is_gold = 1;
    pp.item_weight = 0.f;
    const f32 gold_no_perk = osk_crime_pickpocket_chance(&pp);
    pp.perk_cutpurse = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), gold_no_perk + 50.f > 90.f ? 90.f : gold_no_perk + 50.f, 1e-4);
    pp.is_gold = 0;
    pp.perk_cutpurse = 0;

    /* The perks, then the clamp: a key with Keymaster has the maximum whatever it weighs */
    pp.player_skill = 100.f;
    pp.item_value = 10.f;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 90.f, 1e-5);
    pp.is_key = 1;
    pp.player_skill = 0.f, pp.item_weight = 50.f;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 0.f, 1e-5);
    pp.perk_keymaster = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 90.f, 1e-5);
    pp.player_skill = 100.f, pp.item_weight = 0.f;
    pp.is_key = 0;
    pp.perk_keymaster = 0;

    /* Equipped weapon (Misdirection), equipped armor (Perfect Touch), reverse poison (Poisoned) */
    pp.is_equipped_weapon = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 0.f, 1e-6);
    pp.perk_misdirection = 1;
    CHECK(osk_crime_pickpocket_chance(&pp) > 0.f);
    pp.is_equipped_weapon = 0;

    pp.is_equipped_armor = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 0.f, 1e-6);
    pp.perk_perfect_touch = 1;
    CHECK(osk_crime_pickpocket_chance(&pp) > 0.f);
    pp.is_equipped_armor = 0;

    pp.is_poison_plant = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp), 0.f, 1e-6);
    pp.perk_poisoned = 1;
    CHECK(osk_crime_pickpocket_chance(&pp) > 0.f);

    /* Verify osk_crime_pickpocket_fill_perks against OskPlayerSkills */
    osk_skills_add_perk(&sk, OSK_PERK_LIGHT_FINGERS_1);
    osk_skills_add_perk(&sk, OSK_PERK_LIGHT_FINGERS_2);
    osk_skills_add_perk(&sk, OSK_PERK_KEYMASTER);
    osk_skills_add_perk(&sk, OSK_PERK_POISONED);
    OskPickpocketParams pp2;
    memset(&pp2, 0, sizeof pp2);
    osk_crime_pickpocket_fill_perks(&pp2, world_has_perk_cb, &sk);
    CHECK(pp2.light_fingers_rank == 2 && pp2.perk_keymaster == 1 && pp2.perk_poisoned == 1 && pp2.perk_cutpurse == 0);
    pp2.is_key = 1;
    CHECK_NEAR(osk_crime_pickpocket_chance(&pp2), 90.f, 1e-5);

    /* fPickPocketMinChance / fPickPocketMaxChance are the clamp */
    {
        OskCrimeSys d;
        osk_crime_init(&d);
        OskPickpocketParams hard, easy;
        memset(&hard, 0, sizeof hard);
        hard.player_skill = 15.f, hard.item_value = 100000.f;
        memset(&easy, 0, sizeof easy);
        easy.player_skill = 100.f;
        CHECK_NEAR(osk_crime_pickpocket_chance(&hard), 0.f, 0);
        CHECK_NEAR(osk_crime_pickpocket_chance(&easy), 90.f, 0);
        CHECK_NEAR(osk_crime_pickpocket_chance_ex(&hard, &d.gmst, NULL, 0, 0), 0.f, 0);
        CHECK_NEAR(osk_crime_pickpocket_chance_ex(&easy, &d.gmst, NULL, 0, 0), 90.f, 0);
        CHECK(osk_crime_gmst_set(&d, "fPickPocketMinChance", 12.f) && osk_crime_gmst_set(&d, "fPickPocketMaxChance", 75.f));
        CHECK_NEAR(osk_crime_pickpocket_chance_ex(&hard, &d.gmst, NULL, 0, 0), 12.f, 0);
        CHECK_NEAR(osk_crime_pickpocket_chance_ex(&easy, &d.gmst, NULL, 0, 0), 75.f, 0);
    }

    /* CRIM save chunk round-trip */
    osk_crime_report(&c, OSK_HOLD_EASTMARCH, OSK_CRIME_HORSE_THEFT, 0, 0x4001u);
    static u8 buf[sizeof(OskCrimeSave) + 1024];
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, sizeof buf);
    OskCrimeSave sv;
    osk_crime_save_fill(&c, &sv);
    osk_save_put(&w, OSK_SAVE_CHUNK_CRIME, OSK_CRIME_SAVE_VERSION, &sv, sizeof sv);
    OskSaveMeta meta;
    memset(&meta, 0, sizeof meta);
    meta.label = "crime test";
    const u32 n = osk_save_finish(&w, &meta);
    OskSaveImage img;
    CHECK(n > 0 && osk_save_parse(buf, n, &img) == OSK_OK);
    u32 sz = 0;
    const void *p = osk_save_find(&img, OSK_SAVE_CHUNK_CRIME, &sz, NULL);
    OskCrimeSys c2;
    osk_crime_init(&c2);
    CHECK(p && osk_crime_save_apply(&c2, p, sz) == 1);
    CHECK(c2.holds[OSK_HOLD_EASTMARCH].bounty == 100u && c2.holds[OSK_HOLD_EASTMARCH].horse_thefts == 1u);
    CHECK(c2.times_jailed == 1u && c2.fines_paid == 1u);
}

/* ============================================================================
 * 3. HORSE RIDING, MOUNTED COMBAT, FURNITURE SITTING & OBJECT GRAB / TELEKINESIS
 * ============================================================================ */
static void test_mount_sit_grab(void) {
    /* --- Horse Riding & Mounted Combat --- */
    OskMountState m;
    osk_mount_init(&m);
    const f32 start[3] = {0.f, 0.f, 0.f};
    osk_mount_set_owned_horse(&m, 0x00068D73u /* Shadowmere */, start, 0.f);
    CHECK(osk_mount_owned_horse(&m) == 0x00068D73u);
    CHECK(osk_mount_enter(&m, 0x00068D73u, start, 0.f) == 1);
    CHECK(!osk_mount_can_cast_magic(&m));

    /* Walk -> Trot -> Gallop -> Sprint speeds & stamina drain */
    OskMountInput in;
    memset(&in, 0, sizeof in);
    in.throttle = 0.3f;
    for (int i = 0; i < 30; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_WALK && m.vel[1] > 100.f && m.vel[1] < 160.f);

    in.throttle = 0.6f;
    for (int i = 0; i < 40; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_TROT && m.vel[1] > 220.f && m.vel[1] < 290.f);

    in.throttle = 1.0f;
    for (int i = 0; i < 40; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_GALLOP && m.vel[1] > 400.f);

    in.sprint_held = 1;
    const f32 stam0 = m.stamina;
    for (int i = 0; i < 60; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_SPRINT && m.vel[1] > 550.f && m.stamina < stam0);

    /* Horse jump & landing */
    in.sprint_held = 0;
    in.jump_pressed = 1;
    osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.jumped == 1 && !m.grounded && m.pos[2] > 0.f);
    in.jump_pressed = 0;
    for (int i = 0; i < 120 && !m.grounded; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.grounded && fabsf(m.pos[2]) < 1e-2f);

    /* Steep-slope horse climbing: 60 deg & 69 deg climbable, 75 deg rejected. */
    const f32 n60[3] = {0.f, -sinf(60.f * 3.14159265f / 180.f), cosf(60.f * 3.14159265f / 180.f)};
    const f32 n69[3] = {0.f, -sinf(69.f * 3.14159265f / 180.f), cosf(69.f * 3.14159265f / 180.f)};
    const f32 n75[3] = {0.f, -sinf(75.f * 3.14159265f / 180.f), cosf(75.f * 3.14159265f / 180.f)};
    CHECK(osk_mount_can_climb_slope(n60) == 1);
    CHECK(osk_mount_can_climb_slope(n69) == 1);
    CHECK(osk_mount_can_climb_slope(n75) == 0);

    /* Mounted melee left & right swings + hit window */
    memset(&in, 0, sizeof in);
    in.combat_mode = OSK_MOUNT_COMBAT_MELEE;
    in.aim_yaw = -0.8f; /* left of heading 0 */
    in.attack_pressed = 1;
    osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.swinging == 1 && m.swing_side == OSK_MOUNT_SIDE_LEFT);
    in.attack_pressed = 0;
    int hit_opened = 0, side = -1, pwr = -1;
    for (int i = 0; i < 40; i++) {
        osk_mount_update(&m, &in, 1.f / 60.f, NULL);
        if (osk_mount_combat_swing_window(&m, &side, &pwr)) {
            hit_opened = 1;
            osk_mount_combat_swing_done(&m);
        }
    }
    CHECK(hit_opened && side == OSK_MOUNT_SIDE_LEFT && pwr == 0);

    /* Mounted bow aim arc clamping & draw/release power curve */
    memset(&in, 0, sizeof in);
    in.combat_mode = OSK_MOUNT_COMBAT_BOW;
    in.aim_yaw = 3.1f; /* directly behind horse -> clamped to +135 deg */
    in.has_ammo = 1;
    in.attack_held = 1;
    for (int i = 0; i < 110; i++) osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.bow_drawn == 1 && m.bow_aim_yaw < 2.4f);
    in.attack_held = 0;
    osk_mount_update(&m, &in, 1.f / 60.f, NULL);
    CHECK(m.bow_shot == 1 && m.bow_shot_power >= 0.99f);

    /* Dismount & fast-travel transfer of owned horse + MNTS save round-trip */
    f32 dismount[3] = {0};
    CHECK(osk_mount_exit(&m, dismount) == 1 && !m.active && osk_mount_can_cast_magic(&m));
    const f32 dest[3] = {1000.f, 2000.f, 50.f};
    CHECK(osk_mount_fast_travel_transfer(&m, dest, 1.2f) == 1);
    CHECK_NEAR(m.owned_horse_pos[0], 1000.f, 1e-4);
    CHECK_NEAR(m.owned_horse_pos[1], 2000.f, 1e-4);

    OskMountSave msv;
    osk_mount_save_fill(&m, &msv);
    OskMountState m2;
    osk_mount_init(&m2);
    CHECK(osk_mount_save_apply(&m2, &msv, sizeof msv) == 1);
    CHECK(m2.owned_horse_ref == 0x00068D73u && fabsf(m2.owned_horse_pos[0] - 1000.f) < 1e-4f);

    /* Real OskCollisionWorld 58-degree steep slope climb test (blocked on foot at 47 deg, climbable on horse <= 70 deg). */
    OskCollisionWorld *w = test_world();
    test_floor(w, -400.f, -400.f, 400.f, 100.f, 0.f);
    {
        /* 58 deg ramp rising in +Y: rise/run = tan(58 deg) ~= 1.600 */
        f32 a[3] = {-200.f, 50.f, 0.f}, b[3] = {200.f, 50.f, 0.f};
        f32 c[3] = {200.f, 250.f, 320.f}, d[3] = {-200.f, 250.f, 320.f};
        test_quad(w, a, b, c, d, 300);
    }
    const f32 ramp_start[3] = {0.f, 0.f, 0.f};
    CHECK(osk_mount_enter(&m, 0x00068D73u, ramp_start, 0.f) == 1);
    memset(&in, 0, sizeof in);
    in.throttle = 1.0f;
    for (int i = 0; i < 60; i++) osk_mount_update(&m, &in, 1.f / 60.f, w);
    CHECK(m.pos[1] > 80.f && m.pos[2] > 30.f); /* climbed well up the 58-degree ramp! */
    /* w is not freed: it is the memory rounded up to 16 bytes, not the pointer malloc returned (which on 32-bit has 8) */

    /* --- Furniture Sitting (Chair, Bench, Throne, Bed) --- */
    OskSitState sit;
    osk_sit_init(&sit);
    const f32 seat[3] = {100.f, 200.f, 10.f};
    const f32 pre_pos[3] = {100.f, 250.f, 10.f};
    CHECK(osk_sit_enter(&sit, 0x0001A2B3u, seat, 0.5f, OSK_SIT_FURN_THRONE) == 1);
    osk_sit_set_entry_pos(&sit, pre_pos);
    f32 ppos[3] = {0};
    /* Free look unlocked while feet stay locked to seat_pos */
    for (int i = 0; i < 30; i++) {
        CHECK(osk_sit_update(&sit, 0.05f, 0.02f, 0.f, 0, 1.f / 60.f, ppos) == 1);
        CHECK_NEAR(ppos[0], seat[0], 1e-4);
        CHECK_NEAR(ppos[1], seat[1], 1e-4);
        CHECK_NEAR(ppos[2], seat[2], 1e-4);
    }
    CHECK(sit.settled == 1 && sit.look_yaw_offset > 0.5f && sit.look_pitch > 0.2f);
    /* Move stick exits cleanly and restores pre-sit entry position */
    CHECK(osk_sit_update(&sit, 0.f, 0.f, 0.8f, 0, 1.f / 60.f, ppos) == 0 && !sit.active);
    CHECK_NEAR(ppos[0], pre_pos[0], 1e-4);
    CHECK_NEAR(ppos[1], pre_pos[1], 1e-4);
    /* Bed & jump/cancel immediate exit */
    CHECK(osk_sit_enter(&sit, 0x0001A2B4u, seat, 0.f, OSK_SIT_FURN_BED) == 1);
    CHECK(osk_sit_update(&sit, 0.f, 0.f, 0.f, 1 /* cancel */, 1.f / 60.f, ppos) == 0 && !sit.active);

    /* --- Hold-Activate Object Grab/Carry & Telekinesis --- */
    OskGrabState g;
    osk_grab_init(&g);
    const f32 obj0[3] = {0.f, 80.f, 100.f};
    const f32 eye[3] = {0.f, 0.f, 120.f};
    const f32 fwd[3] = {0.f, 1.f, 0.f};

    /* Overweight item rejected for hand grab, accepted for Telekinesis */
    CHECK(osk_grab_start(&g, 0x5555u, obj0, 100.f) == 0);
    CHECK(osk_grab_start(&g, 0x5555u, obj0, 5.f) == 1);

    /* Critically-damped spring-damper converges smoothly to eye + fwd * hold_dist even at large dt */
    f32 vel[3] = {0};
    for (int i = 0; i < 60; i++) {
        CHECK(osk_grab_update(&g, eye, fwd, 0.05f, vel) == 1);
    }
    CHECK_NEAR(g.obj_pos[0], 0.f, 0.5f);
    CHECK_NEAR(g.obj_pos[1], OSK_GRAB_HAND_HOLD_DIST, 0.5f);
    CHECK_NEAR(g.obj_pos[2], 120.f, 0.5f);
    CHECK(osk_grab_release(&g, 0.f, vel) == 0x5555u && !g.active);

    /* Telekinesis pull & high-speed throw */
    const f32 far_obj[3] = {20.f, 800.f, 120.f};
    CHECK(osk_grab_start_telekinesis(&g, 0x6666u, far_obj, 50.f, 0.f) == 1);
    for (int i = 0; i < 60; i++) CHECK(osk_grab_update(&g, eye, fwd, 1.f / 30.f, vel) == 1);
    CHECK_NEAR(g.obj_pos[1], OSK_GRAB_TK_HOLD_DIST, 2.0f);
    CHECK(osk_grab_release(&g, OSK_GRAB_TK_THROW_SPEED, vel) == 0x6666u);
    CHECK_NEAR(vel[1], OSK_GRAB_TK_THROW_SPEED, 1e-2f);

    /* Auto-release when pulled beyond break_dist */
    const f32 too_far[3] = {0.f, 1000.f, 120.f};
    CHECK(osk_grab_start(&g, 0x7777u, too_far, 2.f) == 1);
    CHECK(osk_grab_update(&g, eye, fwd, 1.f / 60.f, vel) == 0 && !g.active);
}

int main(void) {
    test_standing_stones_and_crown();
    test_shrines_diseases_vampirism_lycanthropy_sleep();
    test_crime_and_pickpocket();
    test_mount_sit_grab();
    TEST_REPORT();
}
