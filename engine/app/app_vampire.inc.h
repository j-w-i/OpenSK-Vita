/* The player's diseases and vampirism. Included by app.c.
 * The game's scripts run it: Sanguinare Vampiris is a disease whose effect counts three days (VampireDiseaseEffectScript), then
 * PlayerVampireQuestScript changes the player's race, gives the powers and abilities of a stage and moves on a stage a day.
 * Here only what follows from what they did: the race's abilities, the eyes, the stage the rest of the game asks for, and the
 * effect the sun has. */
#define VAMPIRE_QUEST 0x000EAFD5u /* PlayerVampireQuest */
static const u32 kSunWeakness[4] = {0x000C1E8Bu, 0x000ED09Au, 0x000ED09Bu, 0x000ED09Cu}; /* VampireSunDamage01.. */
static const u32 kSunEffect[4] = {0x000ED096u, 0x000FD806u, 0x000FD80Au, 0x000FD80Bu};   /* of each the one that tells of it */

static struct { u8 loaded, asked, burns; } VF;

static int app_in_sun(void) { return !DR.interior && osk_world_current_form() != 0x0002EE41u /* Sovngarde */ && A.env_ok && A.env_state.hour >= 5.f && A.env_state.hour <= 19.f; }

/* What the player has as spells and what osk_blessings counts are the same diseases. */
static void vampire_diseases(OskQuestSys *qs) {
    u32 ab[128], known = 0;
    for (u32 i = app_magic_abilities(ab, OSK_ARRAY_COUNT(ab)); i-- > 0;) { /* (a trap's Ataxia is Ataxia under a form of its own) */
        const OskDisease d = osk_blessings_disease_from_form(ab[i]);
        if (d == OSK_DISEASE_COUNT) continue;
        if (osk_blessings_has_disease(&s_bless, d) && !(known >> d & 1u)) known |= 1u << d;
        else osk_quest_add_spell(qs, 0x14u, ab[i], 0); /* cured; or he had it already */
    }
    for (u32 d = 0; d < OSK_DISEASE_COUNT; d++) { /* from a blow, or a save of before */
        const OskDiseaseInfo *di = osk_blessings_disease_info((OskDisease)d);
        if (di && !(known >> d & 1u) && osk_blessings_has_disease(&s_bless, (OskDisease)d)) osk_quest_add_spell(qs, 0x14u, di->spell_form, 1);
    }
}
/* What his race gives him goes by the race he is of: turned, cured, or in the form of a beast (its race's Animal Vigor and
 * Power of the Grave are abilities that ask for the perk). */
static void race_follow(OskQuestSys *qs) {
    const u32 is = osk_quest_player_race(qs), living = osk_cg_base_race_form(is), had = app_magic_race();
    const int vampire = is != living, beast = is == BEAST_RACE || is == VLORD_RACE;
    if (beast ? had == is : had != BEAST_RACE && had != VLORD_RACE && vampire == (osk_cg_base_race_form(had) != had)) return;
    const OskCgLook *l = osk_app_player_look();
    app_magic_set_race(beast || vampire ? is : l && l->race ? l->race : living);
    if (CB.ok) cb_apply_skills();
}
static void vampire_tick(void) {
    OskQuestSys *qs = osk_quest_app_sys();
    osk_blessings_set_scripted(&s_bless, qs != NULL);
    if (!qs || BF.on) return;
    const u32 is = osk_quest_player_race(qs), living = osk_cg_base_race_form(is);
    const int vampire = is != living;
    race_follow(qs);
    app_chargen_set_creature_form(vampire ? OSK_CG_FORM_VAMPIRE : OSK_CG_FORM_NORMAL);
    u32 stage = 0;
    for (u32 k = 0; k < 4; k++) if (app_magic_has_ability(kSunWeakness[k])) stage = k + 1;
    if (VF.loaded && s_bless.vampire_stage && !stage && !vampire && !VF.asked) { /* 1.0 had a vampirism of its own: now for real */
        const OskScriptInst si = osk_script_instance_find(osk_quest_vm(qs), VAMPIRE_QUEST, 0, osk_script_name(osk_quest_vm(qs), "playervampirequestscript"));
        const OskScriptValue who = osk_script_obj(0x14u, 0);
        if (si) VF.asked = (u8)(osk_script_call(osk_quest_vm(qs), si, osk_script_name(osk_quest_vm(qs), "vampirechange"), &who, 1) != 0);
    }
    if (stage || !vampire) osk_blessings_vampire_follow(&s_bless, stage); /* (between two stages it has neither's) */
    vampire_diseases(qs);
    const int sun = app_in_sun();
    if (VF.burns != (sun ? stage : 0)) { /* health, magicka and stamina go at once, and come back */
        VF.burns = (u8)(sun ? stage : 0);
        if (CB.ok) cb_apply_skills();
    }
    for (u32 k = 0; k < 4; k++) osk_quest_ability_effect(qs, kSunEffect[k], sun && stage == k + 1);
    VF.loaded = 0;
}
static void vampire_forget(int loaded) { VF.loaded = (u8)loaded, VF.asked = 0, VF.burns = 0xFFu; }
