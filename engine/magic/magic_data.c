/* engine/magic records loader: see magic_data.h (Agent M1). */
#include "magic/magic_data.h"

#include <math.h>
#include <string.h>

/* issue #4: the models the game shows for an effect (records.osk ARTO / PROJ / IPDS / EXPL; tables that are missing
 * leave 0). */
static void art_of(OskMagicData *d, const OskRecMgef *m, OskMagicSpell *out) {
    OskRecArto a;
    if (m->casting_art && osk_rec_lookup_row(&d->arto, m->casting_art, &a, sizeof a)) out->art_hand = a.model_key;
    if (m->hit_art && osk_rec_lookup_row(&d->arto, m->hit_art, &a, sizeof a)) out->art_hit = a.model_key;
    out->dual_scale = m->dual_cast_scale > 0.01f ? m->dual_cast_scale : 1.f;
    OskRecProj p;
    if (m->projectile && osk_rec_lookup_row(&d->proj, m->projectile, &p, sizeof p)) out->art_proj = p.model_key;
    OskRecExpl e;
    const u32 ip = m->impact_data;
    if (m->explosion && osk_rec_lookup_row(&d->expl, m->explosion, &e, sizeof e)) {
        out->art_expl = e.model_key, out->expl = m->explosion, out->expl_own = 1;
    }
    OskRecIpds i;
    out->impact_set = ip;
    if (ip && osk_rec_lookup_row(&d->ipds, ip, &i, sizeof i)) {
        out->art_impact = i.model_key;
        out->mark.texture = i.mark_key, out->mark.flags = i.mark_flags;
        memcpy(out->mark.w, i.mark_w, sizeof i.mark_w), memcpy(out->mark.color, i.mark_color, 3);
    }
    if (!out->expl && m->projectile && p.explosion) out->expl = p.explosion;
    if (!out->art_expl && m->projectile && p.explosion && osk_rec_lookup_row(&d->expl, p.explosion, &e, sizeof e)) out->art_expl = e.model_key;
    OskRecSpel ab; /* the ability that comes with it in the hand: a master spell's light about the caster */
    OskRecMgef am;
    u32 e0[4];
    if (m->equip_ability && osk_rec_lookup_row(&d->spel, m->equip_ability, &ab, sizeof ab) && osk_rec_lookup_list(&d->spel, ab.effects, 4, e0, 1) &&
        osk_rec_lookup_row(&d->mgef, e0[0], &am, sizeof am) && am.hit_art && osk_rec_lookup_row(&d->arto, am.hit_art, &a, sizeof a))
        out->art_body = a.model_key;
}

int osk_magic_data_open(OskMagicData *d) {
    memset(d, 0, sizeof *d);
    osk_rec_lookup_open(&d->spel, OSK_FOURCC('S', 'P', 'E', 'L'));
    osk_rec_lookup_open(&d->mgef, OSK_FOURCC('M', 'G', 'E', 'F'));
    osk_rec_lookup_open(&d->proj, OSK_FOURCC('P', 'R', 'O', 'J'));
    osk_rec_lookup_open(&d->ligh, OSK_FOURCC('L', 'I', 'G', 'H'));
    osk_rec_lookup_open(&d->shou, OSK_FOURCC('S', 'H', 'O', 'U'));
    osk_rec_lookup_open(&d->woop, OSK_FOURCC('W', 'O', 'O', 'P'));
    osk_rec_lookup_open(&d->strp, OSK_FOURCC('S', 'T', 'R', 'P'));
    osk_rec_lookup_open(&d->arto, OSK_FOURCC('A', 'R', 'T', 'O'));
    osk_rec_lookup_open(&d->expl, OSK_FOURCC('E', 'X', 'P', 'L'));
    osk_rec_lookup_open(&d->ipds, OSK_FOURCC('I', 'P', 'D', 'S'));
    osk_rec_lookup_open(&d->ench, OSK_FOURCC('E', 'N', 'C', 'H'));
    osk_rec_lookup_open(&d->scrl, OSK_FOURCC('S', 'C', 'R', 'L'));
    osk_rec_lookup_open(&d->efcd, OSK_FOURCC('E', 'F', 'C', 'D'));
    osk_rec_lookup_open(&d->hazd, OSK_FOURCC('H', 'A', 'Z', 'D'));
    d->ok = d->spel.ok && d->mgef.ok;
    return d->ok;
}

void osk_magic_data_close(OskMagicData *d) {
    osk_rec_lookup_close(&d->spel);
    osk_rec_lookup_close(&d->mgef);
    osk_rec_lookup_close(&d->proj);
    osk_rec_lookup_close(&d->ligh);
    osk_rec_lookup_close(&d->shou);
    osk_rec_lookup_close(&d->woop);
    osk_rec_lookup_close(&d->strp);
    osk_rec_lookup_close(&d->ench);
    osk_rec_lookup_close(&d->scrl);
    osk_rec_lookup_close(&d->efcd);
    osk_rec_lookup_close(&d->hazd);
    osk_rec_lookup_close(&d->arto);
    osk_rec_lookup_close(&d->expl);
    osk_rec_lookup_close(&d->ipds);
    d->ok = 0;
}

int osk_magic_load_light(OskMagicData *d, u32 form, OskMagicLightDef *out) {
    memset(out, 0, sizeof *out);
    OskRecLigh l;
    if (!form || !osk_rec_lookup_row(&d->ligh, form, &l, sizeof l)) return 0;
    f32 fade = l.fade > 0.f ? l.fade : 1.f;
    out->form = form;
    out->radius = (f32)l.radius;
    for (int i = 0; i < 3; i++) out->rgb[i] = (f32)l.color[i] * (fade / 255.f); /* as osk_world_light_candidates */
    return 1;
}

/* Conditions (CTDA) of Skyrim.esm's magic effects, compiled from the plugin: what each needs of the caster's perks and of
 * the target. Read by form id (sorted). Not here = its conditions ask for quest or script state this engine does not
 * evaluate by themselves: hooks.holds does (with 'EFCD' in the records; else the effect stays skipped). Left out on purpose because the perk code covers them: Impact (0x153D3), Respite's
 * stamina and the three Mage Armor bonuses. Conditions on detection, combat state and "no detect / no reanimate" keywords
 * are the app's (aim_ref, osk_magic_detects). */
enum { GP_NONE = 0, GP_MIND, GP_FLAMES, GP_FREEZE, GP_DISINT, GP_POTENCY, GP_MYSTIC, GP_SOULS };
static const u32 kGatePerk[] = {0u, 0x00059B76u /* Master of the Mind */, 0x000F392Eu /* Intense Flames */, 0x000F3933u /* Deep Freeze */,
                                0x000F3F0Eu /* Disintegrate */, 0x000CB41Au /* Elemental Potency */, 0x000640B3u /* Mystic Binding */,
                                0x000581DEu /* Dark Souls */};
typedef struct GateRow { u32 mgef; u8 perk, health, chance, need, deny, flags; } GateRow; /* flags 0x80: also covers the spell's own CTDA */
_Static_assert(OSK_MTGT_UNDEAD == 0x01 && OSK_MTGT_DAEDRA == 0x10 && OSK_MTGT_DRAGON == 0x20 && OSK_MTGT_DWARVEN == 0x40 &&
               OSK_MTGT_ANIMAL == 0x80 && OSK_MGATE_NOT_PERSON == 0x20, "kGate holds these as numbers");
static const GateRow kGate[] = {
    {0x16B4Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFTargetActor0 */
    {0x16C0Fu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFTargetActor25 */
    {0x16C3Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFTargetActor50 */
    {0x16C3Du, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFTargetActor75 */
    {0x16CF3u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* DragonVoiceDisarmEffect */
    {0x16D41u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* DragonVoiceStormCallEffect */
    {0x17192u, GP_NONE, 0, 0, 0x20, 0x00, 0x00}, /* VoiceDragonrendBlankHostile */
    {0x173DCu, GP_NONE, 0, 0, 0x10, 0x00, 0x00}, /* BanishDmgHealthFFTargetActor */
    {0x1CE9Eu, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x01}, /* BoundBattleAxeFFSelf */
    {0x1CE9Fu, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x01}, /* BoundSwordFFSelf */
    {0x1CEA0u, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x01}, /* BoundBowFFSelf */
    {0x1CEA5u, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* RestoreHealthConcActor */
    {0x1CEA7u, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* RestoreHealthFFActor */
    {0x1CEAAu, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonFlameAtronach */
    {0x1CEABu, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonFrostAtronach */
    {0x1CEACu, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonStormAtronach */
    {0x1EA6Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* InvisibillityFFActor */
    {0x1EA6Eu, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* ParalysisFFAimed */
    {0x1EA74u, GP_NONE, 0, 0, 0x00, 0x51, 0x84}, /* DetectLifeFriendInteriorConcSelf */
    {0x1EA75u, GP_NONE, 0, 0, 0x01, 0x50, 0xC4}, /* DetectUndeadEnemyInteriorConcSelf */
    {0x1EA76u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfUpFFAimedArea */
    {0x1EA77u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfDownFFAimed */
    {0x1EA78u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceAggUpFFAimedArea */
    {0x1EA79u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfUpFFAimed */
    {0x1EA7Au, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfDownFFAimedArea */
    {0x23959u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* VoiceDismayingEffect1 */
    {0x2395Cu, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* VoiceDismayingEffect2 */
    {0x2395Du, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* VoiceDismayingEffect3 */
    {0x26D7Cu, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfUpFFAimedAreaSecondary */
    {0x26D7Eu, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfUpFFAimedSecondary */
    {0x369C9u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* doomRitualEffect */
    {0x3AE9Eu, GP_NONE, 0, 0, 0x00, 0x00, 0x80}, /* FireCloakFFSelf */
    {0x3AEA0u, GP_NONE, 0, 0, 0x00, 0x00, 0x80}, /* FrostCloakFFSelf */
    {0x3AEA1u, GP_NONE, 0, 0, 0x00, 0x00, 0x80}, /* ShockCloakFFSelf */
    {0x3EA30u, GP_NONE, 0, 0, 0x20, 0x00, 0x00}, /* VoiceDragonrendEffectScript */
    {0x3F508u, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkiesEffect1 */
    {0x3F509u, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkiesEffect2 */
    {0x3F50Au, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkiesEffect3 */
    {0x424FAu, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x00}, /* BoundSwordMysticFFSelf */
    {0x424FFu, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x00}, /* BoundBattleAxeMysticFFSelf */
    {0x42500u, GP_MYSTIC, 0, 0, 0x00, 0x00, 0x00}, /* BoundBowMysticFFSelf */
    {0x44255u, GP_NONE, 0, 0, 0x20, 0x00, 0x00}, /* VoiceDragonrendEffect */
    {0x4B145u, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* TurnUndeadFFAimed25 */
    {0x4D3F7u, GP_NONE, 0, 0, 0x01, 0x10, 0x00}, /* TurnUndeadFFAimedArea50 */
    {0x4D3F9u, GP_NONE, 0, 0, 0x01, 0x10, 0x80}, /* TurnUndeadPushFFAimed */
    {0x4DEDFu, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceAggDownFFAimedArea */
    {0x4DEE6u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceAggUpFFAimed */
    {0x4DEE7u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceAggDownFFAimed */
    {0x4E80Bu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* HazardCircleOfProtectionFFContact */
    {0x4E93Eu, GP_NONE, 0, 0, 0x00, 0x11, 0x00}, /* PerkRestoreStaminaConcActor */
    {0x4E93Fu, GP_NONE, 0, 0, 0x00, 0x11, 0x00}, /* PerkRestoreStaminaFFActor */
    {0x4E945u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* PerkSummonFlameAtronachPotent */
    {0x4E946u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* PerkSummonFrostAtronachPotent */
    {0x4E947u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* PerkSummonStormAtronachPotent */
    {0x50CEAu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* ConfUpFortifyHealth00 */
    {0x50CEBu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* ConfUpFortifyStamina00 */
    {0x50CECu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindFortifyHealth00 */
    {0x50CEDu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindFortifyStamina00 */
    {0x50CEEu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* ConfUpAreaFortifyHealth50 */
    {0x50CEFu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* ConfUpAreaFortifyStamina50 */
    {0x50CF0u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAreaFortifyHealth50 */
    {0x50CF1u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAreaFortifyStamina50 */
    {0x50CF2u, GP_NONE, 0, 0, 0x00, 0x51, 0x02}, /* CallToArmsFortifyHealth100 */
    {0x50CF3u, GP_NONE, 0, 0, 0x00, 0x51, 0x02}, /* CallToArmsFortifyStamina100 */
    {0x50CF4u, GP_MIND, 0, 0, 0x51, 0x00, 0x02}, /* PerkMasterMindAreaFortifyHealth100 */
    {0x50CF5u, GP_MIND, 0, 0, 0x51, 0x00, 0x02}, /* PerkMasterMindAreaFortifyStamina100 */
    {0x5DD5Bu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* TurnUndeadFFAimed50 */
    {0x5DD5Cu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* TurnUndeadFFAimed75 */
    {0x5DD5Fu, GP_NONE, 0, 0, 0x01, 0x10, 0x00}, /* TurnUndeadFFAimedArea75 */
    {0x65BD6u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFAimed0 */
    {0x6D22Bu, GP_NONE, 0, 0, 0x10, 0x00, 0x00}, /* BanishFFActor50 */
    {0x6D22Du, GP_NONE, 0, 0, 0x10, 0x00, 0x00}, /* DaedraPushFFActor */
    {0x6E0C1u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceFactionEffect */
    {0x6F702u, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* ParalysisFFContact */
    {0x6F951u, GP_NONE, 0, 0, 0x10, 0x00, 0x00}, /* BanishFFActor75 */
    {0x6F954u, GP_NONE, 0, 0, 0x10, 0x00, 0x00}, /* CommandFFActor */
    {0x78B9Du, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkies1Self */
    {0x78B9Fu, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkies2Self */
    {0x78BA1u, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceClearSkies3Self */
    {0x7E5D2u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonFlameThrall */
    {0x7E5D3u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonFrostThrall */
    {0x7E5D4u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x01}, /* SummonStormThrall */
    {0x7E8D6u, GP_NONE, 0, 0, 0x00, 0x71, 0x02}, /* InfluenceAggUpFFSelfArea250 */
    {0x7E8D8u, GP_NONE, 0, 0, 0x00, 0x71, 0x02}, /* InfluenceConfDownFFSelfArea250 */
    {0x7E8DCu, GP_NONE, 0, 0, 0x00, 0x71, 0x80}, /* InfluenceAggDownFFSelfArea250 */
    {0x7E8E0u, GP_NONE, 0, 0, 0x00, 0x00, 0x10}, /* ReanimateThrallFFAimed */
    {0x7F82Fu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* VoiceUnrelentingForceEffect03 */
    {0x82A36u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceEffect2 */
    {0x82A37u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceEffect1 */
    {0x82A38u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceEffect3 */
    {0x82A50u, GP_NONE, 0, 0, 0x00, 0x20, 0x02}, /* MG08ParalysisSpellEffect */
    {0x82A52u, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* MG08ParalysisAbilityEffect */
    {0x8AFCBu, GP_NONE, 0, 0, 0x00, 0x00, 0x04}, /* VoiceAuraWhisperInterior */
    {0x8BB26u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* VoiceDisarmEffect01 */
    {0x8BB2Bu, GP_NONE, 0, 0, 0x00, 0x51, 0x82}, /* CallToArmsFortifyOneHanded100 */
    {0x8BB2Cu, GP_NONE, 0, 0, 0x00, 0x51, 0x82}, /* CallToArmsFortifyTwoHanded100 */
    {0x8BB2Du, GP_NONE, 0, 0, 0x00, 0x51, 0x82}, /* CallToARmsFortifyMarksman100 */
    {0x8C1AAu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* TurnUndeadFFMassSelfArea */
    {0x8D5C4u, GP_NONE, 0, 0, 0x00, 0x40, 0x00}, /* crVampireAbsorbStaminaConcAimed */
    {0x8D5C5u, GP_NONE, 0, 0, 0x00, 0x40, 0x00}, /* crVampireAbsorbHealthConcAimed */
    {0x8D5C6u, GP_NONE, 0, 0, 0x00, 0x40, 0x00}, /* crVampireAbsorbMagickaConcAimed */
    {0x96D0Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFAimed25 */
    {0x96D0Cu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFAimed50 */
    {0x96D0Du, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ReanimateFFAimed75 */
    {0x9CD4Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* PerkDisarmEffect */
    {0x9DD4Eu, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* MS08ParalysisFFAimed */
    {0x9E0BBu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggDownFFAimed */
    {0x9E0BCu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggDownFFAimedArea */
    {0x9E0BDu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggDownFFSelfArea250 */
    {0x9E0BEu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggUpFFAimed */
    {0x9E0BFu, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggUpFFAimedArea */
    {0x9E0C0u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindAggUpFFSelfArea250 */
    {0x9E0C1u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindConfDownFFAimed */
    {0x9E0C2u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindConfDownFFAimedArea */
    {0x9E0C3u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindConfDownFFSelfArea250 */
    {0x9E0C4u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindConfUpFFAimed */
    {0x9E0C5u, GP_MIND, 0, 0, 0x51, 0x00, 0x00}, /* PerkMasterMindConfUpFFAimedArea */
    {0x9E0C8u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceAnimalAllegianceEffect1 */
    {0x9E0CAu, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceAnimalAllegianceEffect2 */
    {0x9E0CBu, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceAnimalAllegianceEffect3 */
    {0xA0366u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* VoiceIceFormEffect */
    {0xA1A58u, GP_NONE, 0, 0, 0x00, 0x00, 0x0a}, /* VoiceStormCallEffect1 */
    {0xA1A5Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x0a}, /* VoiceStormCallEffect3 */
    {0xA1A5Cu, GP_NONE, 0, 0, 0x00, 0x00, 0x0a}, /* VoiceStormCallEffect2 */
    {0xA44C0u, GP_NONE, 0, 0, 0x20, 0x00, 0x80}, /* StaggerPushFFAimed */
    {0xB62E5u, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* ParalysisFFSelfArea */
    {0xB62EDu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* RestoreHealthFFSelfArea */
    {0xB729Du, GP_NONE, 0, 0, 0x00, 0x00, 0x82}, /* FrostSlowConcAimed */
    {0xB79E7u, GP_NONE, 0, 0, 0x00, 0x51, 0x88}, /* DetectLifeFriendExteriorConcSelf */
    {0xB79E8u, GP_NONE, 0, 0, 0x01, 0x50, 0xC8}, /* DetectUndeadEnemyExteriorConcSelf */
    {0xB8F30u, GP_NONE, 0, 0, 0x00, 0x00, 0x80}, /* PowerDarkElfFireCloakFFSelf */
    {0xC1E98u, GP_NONE, 0, 25, 0x00, 0x20, 0x00}, /* PerkGrandmaster1HParalysisFFSelf */
    {0xC1E9Au, GP_NONE, 0, 25, 0x00, 0x20, 0x00}, /* PerkGrandmaster2HParalysisFFSelf */
    {0xC5C0Au, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* FireDamageFFSelfAreaUndead */
    {0xC5C0Bu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* StaggerAttackAreaEffectUndead80 */
    {0xCAB63u, GP_SOULS, 0, 0, 0x00, 0x00, 0x00}, /* PerkDarkSoulsReanimateEffect */
    {0xCD088u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* VoiceDisarmEffect02 */
    {0xCD089u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* VoiceDisarmEffect03 */
    {0xCDECFu, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* SummonFlameThrallPotent */
    {0xCDED0u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* SummonFrostThrallPotent */
    {0xCEDFFu, GP_NONE, 0, 0, 0x00, 0x51, 0xC8}, /* DetectLifeEnemyExteriorConcSelf */
    {0xCEE00u, GP_NONE, 0, 0, 0x00, 0x51, 0xC4}, /* DetectLifeEnemyInteriorConcSelf */
    {0xCF789u, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* HowlWerewolfDetectLifeEffect1 */
    {0xCF78Au, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* HowlWerewolfDetectLifeEffect2 */
    {0xCF78Bu, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* HowlWerewolfDetectLifeEffect3 */
    {0xCF796u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* HowlWerewolfFearEffect1 */
    {0xCF797u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* HowlWerewolfFearEffect2 */
    {0xCF798u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* HowlWerewolfFearEffect3 */
    {0xD5E81u, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceStormCallEffect3Self */
    {0xD61E2u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* TG05KarliahInvisibility */
    {0xE0CD2u, GP_NONE, 0, 0, 0x00, 0x00, 0x02}, /* GuardianCircleRestoreHealthFFContact */
    {0xE0CD4u, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* HazardGuardianCircleFFContact */
    {0xE152Au, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* dunReanimateSelfEffect */
    {0xE3F09u, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceStormCallEffect2Self */
    {0xE3F0Au, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceStormCallEffect1Self */
    {0xE40C2u, GP_NONE, 0, 0, 0x00, 0x51, 0x00}, /* RaceNordBattleCryEffect */
    {0xE40C9u, GP_NONE, 0, 0, 0x00, 0x00, 0x10}, /* RaceImperialPacify */
    {0xE40D0u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* RaceWoodElfCommandAnimal */
    {0xE5F5Bu, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* doomSerpentParalyzeEffect */
    {0xE8269u, GP_NONE, 0, 0, 0x01, 0x50, 0x88}, /* DetectUndeadFriendExteriorConcSelf */
    {0xE826Au, GP_NONE, 0, 0, 0x01, 0x50, 0x84}, /* DetectUndeadFriendInteriorConcSelf */
    {0xEA290u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* DA08InfluenceAggDownFFSelf */
    {0xECFFDu, GP_NONE, 0, 0, 0x01, 0x10, 0x00}, /* dunReachwaterRockReforgeSpell */
    {0xF198Bu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* TGNightingaleSubterfugeEffect */
    {0xF23C7u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* DA02PoisonDamageFFContact */
    {0xF392Du, GP_FLAMES, 20, 0, 0x00, 0x51, 0x00}, /* PerkIntenseFlamesConfDownFFAimed */
    {0xF392Fu, GP_FLAMES, 20, 0, 0x00, 0x51, 0x00}, /* PerkIntenseFlamesConfDownConcAimed */
    {0xF3930u, GP_FLAMES, 20, 0, 0x00, 0x51, 0x00}, /* PerkIntenseFlamesConfDownFFAimedArea */
    {0xF3931u, GP_FLAMES, 20, 0, 0x00, 0x51, 0x02}, /* PerkIntenseFlamesConfDownFFSelfArea100 */
    {0xF3932u, GP_FREEZE, 20, 0, 0x00, 0x20, 0x00}, /* PerkDeepFreezeParalysisFFAimed */
    {0xF3934u, GP_FREEZE, 20, 0, 0x00, 0x20, 0x00}, /* PerkDeepFreezeParalysisConcAimed */
    {0xF3935u, GP_FREEZE, 20, 0, 0x00, 0x20, 0x00}, /* PerkDeepFreezeParalysisFFAimedArea15 */
    {0xF3936u, GP_FREEZE, 20, 0, 0x00, 0x20, 0x00}, /* PerkDeepFreezeParalysisFFSelfArea40 */
    {0xF3F0Cu, GP_DISINT, 15, 0, 0x00, 0x30, 0x00}, /* PerkDisintegrateConcAimed */
    {0xF3F0Du, GP_DISINT, 15, 0, 0x00, 0x00, 0x00}, /* PerkDisintegrateFFAimed */
    {0xF3F0Fu, GP_DISINT, 15, 0, 0x00, 0x00, 0x00}, /* PerkDisintegrateFFAimedArea */
    {0xF52ABu, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* ReanimateSecondayFFAimed */
    {0xF5B57u, GP_NONE, 0, 0, 0x00, 0x40, 0x00}, /* PlayerVampireAbsorbHealthConcAimed */
    {0xF82E2u, GP_NONE, 100, 0, 0x00, 0x00, 0x00}, /* DunLabyDamageHealthConcSelf */
    {0xFEE35u, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* DA09EncDawnbreakerStaggerAttackAreaEffectUndead80 */
    {0xFEE37u, GP_NONE, 0, 0, 0x01, 0x10, 0x00}, /* DA09EncDawnbreakerTurnUndeadFFMassSelfArea */
    {0xFEE39u, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* DA09EncDawnbreakerFireDamageFFSelfAreaUndead */
    {0x1019D8u, GP_NONE, 0, 0, 0x00, 0x51, 0xC8}, /* DetectLifeEnemyExteriorSelfFF */
    {0x1019D9u, GP_NONE, 0, 0, 0x00, 0x51, 0xC4}, /* DetectLifeEnemyInteriorSelfFF */
    {0x1019DAu, GP_NONE, 0, 0, 0x00, 0x51, 0x88}, /* DetectLifeFriendExteriorSelfFF */
    {0x1019DBu, GP_NONE, 0, 0, 0x00, 0x51, 0x84}, /* DetectLifeFriendInteriorSelfFF */
    {0x10319Eu, GP_NONE, 0, 0, 0x00, 0x00, 0x08}, /* VoiceAuraWhisperExterior */
    {0x105A01u, GP_NONE, 0, 60, 0x00, 0x00, 0x00}, /* dunKatariahScimitarEffect */
    {0x105F1Bu, GP_NONE, 0, 25, 0x00, 0x00, 0x00}, /* PerkTrickShotDisarm */
    {0x106255u, GP_NONE, 0, 25, 0x00, 0x00, 0x00}, /* PerkWarmasterEffect */
    {0x10757Fu, GP_NONE, 0, 0, 0x00, 0x00, 0x22}, /* MQ101DragonVoiceUnrelentingForceEffect */
    {0x1092A0u, GP_NONE, 0, 0, 0x00, 0x70, 0x00}, /* dunTransmogrifyFFAimed */
    {0x10CAAAu, GP_NONE, 0, 0, 0x00, 0x00, 0x02}, /* werewolfKnockbackEffect */
    {0x10CAADu, GP_NONE, 0, 0, 0x00, 0x20, 0x00}, /* shieldChargeKnockbackConcAimed */
    {0x10CBDDu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* FireDamageConcAimedCloak */
    {0x10CBDEu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* FrostDamageConcAimedCloak */
    {0x10CBDFu, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* ShockDamageConcAimedPerk */
    {0x10E4F6u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceDetectLife1 */
    {0x10E4F7u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceDetectLife2 */
    {0x10E4F8u, GP_NONE, 0, 0, 0x80, 0x01, 0x00}, /* VoiceKynesPeaceDetectLife3 */
    {0x10E834u, GP_NONE, 100, 0, 0x00, 0x00, 0x00}, /* dunLabyRestoreMagickaConcSelf */
    {0x10EAD9u, GP_NONE, 0, 0, 0x01, 0x00, 0x00}, /* ReanimateSecondayTargetActor */
    {0x10EE44u, GP_POTENCY, 0, 0, 0x00, 0x00, 0x00}, /* PerkSummonStormAtronachPCPotent */
    {0x10F9B8u, GP_NONE, 0, 0, 0x00, 0x71, 0x00}, /* InfluenceConfUpFFSelfAreaSecondary */
    {0x10FDD1u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* crFireDamageConcAimed */
    {0x10FDD2u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* crShockDamageConcAimed */
    {0x10FDD3u, GP_NONE, 0, 0, 0x00, 0x00, 0x00}, /* crFrostDamageConcAimed */
};

static const GateRow *gate_row(u32 mgef) {
    u32 lo = 0, hi = OSK_ARRAY_COUNT(kGate);
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2u;
        if (kGate[mid].mgef < mgef) lo = mid + 1u;
        else hi = mid;
    }
    return lo < OSK_ARRAY_COUNT(kGate) && kGate[lo].mgef == mgef ? &kGate[lo] : NULL;
}

int osk_magic_gate_lookup(u32 mgef, OskMagicGate *out) {
    const GateRow *r = gate_row(mgef);
    memset(out, 0, sizeof *out);
    if (!r) return 0;
    out->perk = kGatePerk[r->perk];
    out->health_below = r->health, out->chance = r->chance, out->need = r->need, out->deny = r->deny;
    out->flags = (u8)(r->flags & 0x7fu);
    out->on = 1;
    return 1;
}

/* The walls reach their hazards through what their stream does to what it strikes; those are keyed by effect. */
static const struct { u32 mgef, hazd; } kWall[] = {
    {0x0008F3EDu, 0x0008F3EEu}, {0x0008F3F7u, 0x0008F3F4u}, {0x000BB96Fu, 0x000591A5u}}; /* Barrier<Fire|Frost|Shock>ConcAimed */
#define FEET 21.333f
#define GUARDIAN_LOOK 0x000FEAD3u /* GuardianCircleTurnHazard: the circle that is seen; */
#define GUARDIAN_HEAL 0x000E0CD3u /* GuardianCircleHazard: the one that heals */
static OskMagicHazardDef s_hazd[40]; /* loaded once each; spells keep pointers to them */

const OskMagicHazardDef *osk_magic_load_hazard(OskMagicData *d, u32 form) {
    static int busy; /* a hazard's own spell leaves no hazard */
    if (!form || busy) return NULL;
    OskMagicHazardDef *h = NULL;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_hazd) && !h; i++) {
        if (s_hazd[i].form == form) return &s_hazd[i];
        if (!s_hazd[i].form) h = &s_hazd[i];
    }
    OskRecHazd r, heal;
    if (!h || !osk_rec_lookup_row(&d->hazd, form, &r, sizeof r)) return NULL;
    if (form == GUARDIAN_LOOK && osk_rec_lookup_row(&d->hazd, GUARDIAN_HEAL, &heal, sizeof heal)) r.spell = heal.spell, r.target_interval = heal.target_interval;
    memset(h, 0, sizeof *h);
    if (r.spell) { /* (some only light the place) */
        busy = 1;
        const int ok = osk_magic_load_spell(d, r.spell, &h->payload);
        busy = 0;
        if (!ok) return NULL;
    }
    h->form = form, h->flags = r.flags, h->limit = r.limit < 1000u ? r.limit : 0u; /* (two placed ones hold a float there) */
    /* Guardian Circle: the healing effect's condition leaves out the player in the record, but it heals its caster */
    for (u32 k = 0; form == GUARDIAN_LOOK && k < h->payload.effect_count; k++)
        if (h->payload.effects[k].mgef == 0x000E0CD2u) h->payload.effects[k].gate.on = 0, h->payload.effects[k].skipped = 0;
    h->radius = r.radius * FEET, h->lifetime = r.lifetime, h->interval = r.target_interval;
    h->sound = r.sound, h->model = r.model_key;
    osk_magic_load_light(d, r.light, &h->light);
    return h;
}

/* DUAL (MGEF dual casting data; no converted table): what a dual cast fires instead. */
static const struct { u32 dual, proj; } kDual[] = {
    {0x000201F3u, 0x000201F2u}, /* FrostStormDualCastData -> FrostStormDualProjectile */
    {0x000E5F62u, 0x0006EBC8u}, /* doomSerpentDualCastData -> ParalyzeProjectile */
};

static int proj_def(OskMagicData *d, u32 form, OskMagicProjDef *out, u64 *model) {
    OskRecProj p;
    if (!form || !osk_rec_lookup_row(&d->proj, form, &p, sizeof p)) return 0;
    out->form = form;
    out->flags = p.flags;
    out->type = p.type;
    out->speed = p.speed;
    out->range = p.range;
    out->gravity = p.gravity;
    out->radius = p.collision_radius;
    out->cone_spread = p.cone_spread;
    out->impact_force = p.impact_force;
    out->fade = p.fade_duration;
    out->sound = p.sound;
    osk_magic_load_light(d, p.light, &out->light);
    OskRecExpl e;
    if ((p.flags & 4u) && (p.type & OSK_PROJ_LOBBER)) out->proximity = p.proximity > 0.f ? p.proximity : 150.f; /* (every rune's) */
    if (p.explosion && osk_rec_lookup_row(&d->expl, p.explosion, &e, sizeof e)) out->blast = e.radius;
    if (model) *model = p.model_key;
    return 1;
}

/* dual cast projectile and ground hazard of a spell's leading effect */
static void extras_of(OskMagicData *d, const OskMagicEffect *fx, const OskRecMgef *m, OskMagicSpell *out) {
    for (u32 i = 0; m->dual_cast && i < OSK_ARRAY_COUNT(kDual); i++)
        if (kDual[i].dual == m->dual_cast && proj_def(d, kDual[i].proj, &out->proj_dual, &out->art_proj_dual)) out->has_dual = 1;
    u32 hz = m->archetype == OSK_MGEF_ARCH_SPAWN_HAZARD ? m->assoc_item : 0u;
    for (u32 i = 0; !hz && i < OSK_ARRAY_COUNT(kWall); i++) if (kWall[i].mgef == fx->mgef) hz = kWall[i].hazd;
    OskRecExpl e;
    if (!hz && m->explosion && osk_rec_lookup_row(&d->expl, m->explosion, &e, sizeof e)) hz = e.placed_object;
    if (hz) out->hazard = osk_magic_load_hazard(d, hz);
}

/* Scripted effects whose script does what an archetype does. */
u8 osk_magic_archetype(u32 mgef, u32 arch) {
    if (arch != OSK_MGEF_ARCH_SCRIPT) return (u8)arch;
    if (mgef == 0x0006B10Cu) return OSK_MGEF_ARCH_NIGHT_EYE;  /* NightEyeEffect: Khajiit Night Eye, Vampire's Sight */
    if (mgef == 0x0004DBA3u || mgef == 0x0005B452u) return OSK_MGEF_ARCH_SOUL_TRAP; /* SoulTrapFFActor, EnchSoulTrapFFContact */
    return (u8)arch;
}

static u8 fx_family(const OskRecMgef *m) {
    if (m->archetype == OSK_MGEF_ARCH_LIGHT) return OSK_MAGIC_FX_LIGHT;
    if (m->archetype == OSK_MGEF_ARCH_STAGGER) return OSK_MAGIC_FX_FORCE;
    if (m->archetype == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) return OSK_MAGIC_FX_WARD;
    switch (m->resist_av) {
    case 41: return OSK_MAGIC_FX_FIRE;
    case 42: return OSK_MAGIC_FX_SHOCK;
    case 43: return OSK_MAGIC_FX_FROST;
    default: break;
    }
    if (!(m->flags & OSK_MGEF_F_DETRIMENTAL) && m->actor_value == OSK_AVI_HEALTH) return OSK_MAGIC_FX_HEAL;
    if (m->skill == OSK_AVI_ALTERATION) return OSK_MAGIC_FX_ALTERATION;
    if (m->skill == OSK_AVI_ALTERATION + 1) return OSK_MAGIC_FX_CONJURE;
    if (m->skill == OSK_AVI_ALTERATION + 3) return OSK_MAGIC_FX_ILLUSION;
    if (m->skill == OSK_AVI_RESTORATION) return OSK_MAGIC_FX_HEAL;
    return OSK_MAGIC_FX_GENERIC;
}

/* The effects of a SPEL or ENCH row (`tbl` holds its effect list) and what the first applied one brings: skill, art,
 * sounds, lights, projectile, hazard. Returns the formula cost (the SPIT/ENIT cost when that is 0). */
typedef struct LoadHead { OskRecList effects; u32 cond_mask; u8 type, cast_type; } LoadHead;
static f32 load_effects(OskMagicData *d, OskRecLookup *tbl, const LoadHead *h, OskMagicSpell *out);

#define NO_COST 0x01000000u /* MGEF flag: left out of the spell's cost and casting time */
static f32 effect_cost(const OskRecMgef *m, const OskMagicEffect *fx) { /* TESV.exe 0x4032f0 */
    return osk_magic_effect_cost(m->base_cost, m->flags & OSK_MGEF_F_NO_MAGNITUDE ? 0.f : fx->magnitude,
                                 m->flags & OSK_MGEF_F_NO_DURATION ? 0.f : fx->duration, m->cast_type == OSK_CAST_CONCENTRATION);
}
/* What each effect teaches (TESV.exe 0x4098a0): its cost, not above one set by hand, x the MGEF's skill usage multiplier. */
static void teaching(OskMagicData *d, OskMagicSpell *out, int by_hand) {
    for (u32 i = 0; i < out->effect_count; i++) {
        OskRecMgef m;
        if (!osk_rec_lookup_row(&d->mgef, out->effects[i].mgef, &m, sizeof m)) continue;
        f32 c = effect_cost(&m, &out->effects[i]);
        if (by_hand && c > out->base_cost) c = out->base_cost;
        out->effects[i].xp = c * m.skill_usage_mult;
    }
}

/* TESV.exe 0x406ef0, 0x409ab0: the stored cost and time count only when they are set by hand; else the effects' costs add up
 * and the slowest effect gives the time (the stored ones are often old: Incinerate 171, really 298) */
static void cost_and_time(OskMagicData *d, OskMagicSpell *out, int by_hand, f32 stored, f32 formula) {
    out->base_cost = by_hand ? stored : formula;
    if (by_hand) return;
    out->charge_time = 0.f;
    for (u32 i = 0; i < out->effect_count; i++) {
        OskRecMgef m;
        if (osk_rec_lookup_row(&d->mgef, out->effects[i].mgef, &m, sizeof m) && !(m.flags & NO_COST) && m.cast_time > out->charge_time)
            out->charge_time = m.cast_time;
    }
}

int osk_magic_load_spell(OskMagicData *d, u32 form, OskMagicSpell *out) {
    memset(out, 0, sizeof *out);
    OskRecSpel s;
    if (!d->ok) return 0;
    if (!osk_rec_lookup_row(&d->spel, form, &s, sizeof s)) return osk_magic_load_scroll(d, form, out); /* (its effects, by its form) */
    out->form_id = form;
    osk_rec_lookup_str(&d->strp, s.name, out->name, sizeof out->name);
    out->type = s.type;
    out->cast_type = s.cast_type;
    out->delivery = s.delivery;
    out->equip = s.equip_type;
    out->flags = s.flags;
    out->charge_time = s.charge_time;
    out->range = s.range;
    const LoadHead h = {s.effects, s.cond_mask, s.type, s.cast_type};
    const f32 formula = load_effects(d, &d->spel, &h, out);
    const int by_hand = (s.flags & OSK_SPEL_F_MANUAL_COST) != 0;
    cost_and_time(d, out, by_hand, (f32)s.base_cost, formula);
    teaching(d, out, by_hand);
    if (!out->name[0]) osk_rec_lookup_str(&d->strp, 0, out->name, sizeof out->name);
    return 1;
}

/* A staff's enchantment (ENCH type 12, ENIT): cast like a spell from the staff, paid from its charge, not magicka. */
int osk_magic_load_ench(OskMagicData *d, u32 form, OskMagicSpell *out) {
    memset(out, 0, sizeof *out);
    OskRecEnch r;
    if (!d->ok || !d->ench.ok || !osk_rec_lookup_row(&d->ench, form, &r, sizeof r)) return 0;
    out->form_id = form;
    osk_rec_lookup_str(&d->strp, r.name, out->name, sizeof out->name);
    out->type = OSK_SPEL_SPELL;
    out->cast_type = r.cast_type;
    out->delivery = r.delivery;
    out->equip = OSK_EQUP_EITHER_HAND;
    out->charge_time = r.charge_time;
    out->staff = OSK_MAGIC_BY_STAFF;
    const LoadHead h = {r.effects, r.cond_mask, OSK_SPEL_SPELL, r.cast_type};
    const f32 formula = load_effects(d, &d->ench, &h, out);
    out->base_cost = r.flags & OSK_SPEL_F_MANUAL_COST ? (f32)r.cost : formula; /* charge per use (concentration: per second) */
    return 1;
}

int osk_magic_load_scroll(OskMagicData *d, u32 form, OskMagicSpell *out) {
    memset(out, 0, sizeof *out);
    OskRecScrl r;
    if (!d->ok || !d->scrl.ok || !osk_rec_lookup_row(&d->scrl, form, &r, sizeof r)) return 0;
    out->form_id = form;
    osk_rec_lookup_str(&d->strp, r.item.name, out->name, sizeof out->name);
    out->type = OSK_SPEL_SCROLL;
    out->cast_type = OSK_CAST_FIRE_AND_FORGET; /* (theirs is 3, "scroll") */
    out->delivery = r.delivery;
    out->equip = r.equip_type;
    out->flags = r.flags;
    out->charge_time = r.charge_time;
    out->range = r.range;
    out->staff = OSK_MAGIC_BY_SCROLL;
    const LoadHead h = {r.effects, r.cond_mask, OSK_SPEL_SPELL, out->cast_type};
    const f32 formula = load_effects(d, &d->scrl, &h, out);
    cost_and_time(d, out, (r.flags & OSK_SPEL_F_MANUAL_COST) != 0, (f32)r.base_cost, formula); /* (the cost: for Dispel) */
    return 1;
}

u64 osk_magic_ench_art(OskMagicData *d, u32 form) {
    OskRecEnch r;
    u32 e[OSK_MAGIC_MAX_EFFECTS * 4];
    if (!form || !d->ok || !d->ench.ok || !osk_rec_lookup_row(&d->ench, form, &r, sizeof r)) return 0;
    const u32 n = osk_rec_lookup_list(&d->ench, r.effects, 4, e, OSK_MAGIC_MAX_EFFECTS);
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        OskRecArto a;
        if (osk_rec_lookup_row(&d->mgef, e[i * 4], &m, sizeof m) && m.enchant_art && osk_rec_lookup_row(&d->arto, m.enchant_art, &a, sizeof a))
            return a.model_key;
    }
    return 0;
}

u32 osk_magic_ench_shader(OskMagicData *d, u32 form) {
    OskRecEnch r;
    u32 e[OSK_MAGIC_MAX_EFFECTS * 4];
    if (!form || !d->ok || !d->ench.ok || !osk_rec_lookup_row(&d->ench, form, &r, sizeof r)) return 0;
    const u32 n = osk_rec_lookup_list(&d->ench, r.effects, 4, e, OSK_MAGIC_MAX_EFFECTS);
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        if (osk_rec_lookup_row(&d->mgef, e[i * 4], &m, sizeof m) && m.enchant_shader) return m.enchant_shader;
    }
    return 0;
}

static f32 load_effects(OskMagicData *d, OskRecLookup *tbl, const LoadHead *h, OskMagicSpell *out) {
    const LoadHead s = *h;
    out->skill = -1;
    u32 e[OSK_MAGIC_MAX_EFFECTS * 4];
    u32 n = osk_rec_lookup_list(tbl, s.effects, 4, e, OSK_MAGIC_MAX_EFFECTS);
    f32 formula = 0.f, dearest = -1.f;
    int first = -1;
    s32 school = -1;
    u32 learner = 0;
    for (u32 i = 0; i < n; i++) {
        OskMagicEffect *fx = &out->effects[out->effect_count++];
        OskRecMgef m;
        memset(fx, 0, sizeof *fx);
        fx->mgef = e[i * 4];
        memcpy(&fx->magnitude, &e[i * 4 + 1], 4);
        fx->area = e[i * 4 + 2];
        fx->duration = (f32)e[i * 4 + 3];
        fx->av = fx->second_av = fx->resist_av = fx->skill = -1;
        if (!osk_rec_lookup_row(&d->mgef, fx->mgef, &m, sizeof m)) { fx->skipped = 1; continue; }
        fx->flags = m.flags;
        fx->archetype = osk_magic_archetype(fx->mgef, m.archetype);
        fx->magnitude = osk_mgef_worth(m.flags, fx->archetype, fx->magnitude);
        fx->from_record = 1;
        fx->hit_shader = m.hit_shader;
        fx->enchant_shader = m.enchant_shader;
        fx->dual_cast = m.dual_cast;
        fx->keyword_n = (u8)osk_rec_lookup_list(&d->mgef, m.keywords, 1, fx->keywords, OSK_MAGIC_EFFECT_KW);
        fx->cast_type = m.cast_type;
        fx->delivery = m.delivery;
        fx->av = (s16)m.actor_value;
        fx->second_av = (s16)m.second_av;
        fx->resist_av = (s16)m.resist_av;
        fx->skill = (s16)m.skill;
        fx->base_cost = m.base_cost;
        fx->second_av_weight = m.second_av_weight;
        fx->taper_weight = m.taper_weight;
        fx->taper_curve = m.taper_curve > 0.f ? m.taper_curve : 0.f;
        fx->taper_duration = m.taper_duration;
        fx->assoc = m.assoc_item;
        fx->projectile = m.projectile;
        fx->casting_light = m.casting_light;
        memcpy(fx->sounds, m.sounds, sizeof fx->sounds);
        /* conditioned effects (MGEF CTDA or the spell's per-effect CTDA): gated when kGate knows the conditions, else
         * skipped. Voice spells with others use them to pick a per-target variant of the same effect (Unrelenting Force 3:
         * two Stagger effects, both conditioned): the first effect of each archetype is kept. */
        const int own = m.conditions > 0, by_spell = i < 32 && (s.cond_mask & (1u << i));
        const GateRow *gr = own || by_spell ? gate_row(fx->mgef) : NULL;
        int cond = (own && !gr) || (by_spell && !(gr && (gr->flags & 0x80u)));
        if (cond && s.type == OSK_SPEL_VOICE) {
            int dup = 0;
            for (u32 k = 0; k + 1 < out->effect_count; k++)
                dup |= !out->effects[k].skipped && out->effects[k].archetype == fx->archetype;
            cond = dup;
        }
        if (!cond && gr) osk_magic_gate_lookup(fx->mgef, &fx->gate);
        fx->item = out->form_id, fx->index = (u8)i;
        if (d->efcd.ok) fx->asks = (u8)((own ? 1 : 0) | (by_spell ? 2 : 0)); /* asked when it is about to reach somebody */
        const int unsure = cond && fx->asks;
        fx->skipped = (u8)(cond && !unsure);
        const f32 cost = effect_cost(&m, fx);
        if (!(m.flags & NO_COST)) formula += cost;
        if (cost > dearest) dearest = cost, school = m.skill, learner = m.min_skill; /* its school, whoever it reaches (TESV.exe 0x409980) */
        if (fx->skipped) continue;
        if (m.archetype == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) out->is_ward = 1;
        if (!out->hazard) extras_of(d, fx, &m, out);
        if (unsure) continue; /* what does not always work does not name the spell */
        if (fx->gate.on && fx->gate.perk) continue; /* a perk's extra never names the spell */
        if (first < 0) { /* skill, visuals, sounds, lights: first applied effect */
            first = (int)out->effect_count - 1;
            out->skill = fx->skill;
            out->min_skill = m.min_skill;
            out->fx = fx_family(&m);
            memcpy(out->sounds, m.sounds, sizeof out->sounds);
            osk_magic_load_light(d, m.casting_light, &out->hand_light);
            if (m.archetype == OSK_MGEF_ARCH_LIGHT) osk_magic_load_light(d, m.assoc_item, &out->effect_light);
            art_of(d, &m, out);
        }
        if (!out->proj.form) proj_def(d, m.projectile, &out->proj, NULL); /* projectile: first applied effect that has one */
    }
    /* Spells whose every effect carries target-level/type conditions (Fury, Calm, Fear, Turn Undead, etc.) still need
     * their primary MGEF's art, sounds, visual family, light, and projectile so hand/cast visuals render authentically. */
    if (first < 0 && out->effect_count > 0) {
        OskRecMgef m;
        if (osk_rec_lookup_row(&d->mgef, out->effects[0].mgef, &m, sizeof m)) {
            if (m.archetype == OSK_MGEF_ARCH_ACCUMULATE_MAGNITUDE) out->is_ward = 1;
            out->skill = m.skill;
            out->min_skill = m.min_skill;
            out->fx = fx_family(&m);
            memcpy(out->sounds, m.sounds, sizeof out->sounds);
            osk_magic_load_light(d, m.casting_light, &out->hand_light);
            if (m.archetype == OSK_MGEF_ARCH_LIGHT) osk_magic_load_light(d, m.assoc_item, &out->effect_light);
            art_of(d, &m, out);
            if (!out->proj.form) proj_def(d, m.projectile, &out->proj, NULL);
            extras_of(d, &out->effects[0], &m, out);
        }
    }
    if (dearest >= 0.f) out->skill = (s16)school, out->min_skill = learner;
    return formula;
}

int osk_magic_load_shout(OskMagicData *d, u32 form, OskMagicShout *out) {
    memset(out, 0, sizeof *out);
    OskRecShou s;
    if (!d->ok || !osk_rec_lookup_row(&d->shou, form, &s, sizeof s)) return 0;
    out->form_id = form;
    osk_rec_lookup_str(&d->strp, s.name, out->name, sizeof out->name);
    for (int k = 0; k < 3; k++) {
        OskRecWoop w;
        if (s.words[k] && osk_rec_lookup_row(&d->woop, s.words[k], &w, sizeof w)) {
            char raw[16];
            osk_rec_lookup_str(&d->strp, w.name, raw, sizeof raw);
            /* WOOP FULL is written for the dragon-script font, which draws digraphs as digits: WordDah is "D4".
             * Only 4 = "ah" is confirmed by the data; other digits are left as they are. */
            u32 o = 0;
            for (const char *c = raw; *c && o + 3 < sizeof out->words[k]; c++) {
                if (*c == '4') out->words[k][o++] = 'a', out->words[k][o++] = 'h';
                else out->words[k][o++] = *c;
            }
            out->words[k][o] = 0;
        }
        out->recovery[k] = s.recovery[k];
        if (s.spells[k] && osk_magic_load_spell(d, s.spells[k], &out->spells[k])) out->word_count = (u32)k + 1;
        else break;
    }
    return out->word_count > 0;
}

u32 osk_magic_conditions(const OskMagicData *d, u32 form, u32 effect, OskRecCond *out, u32 cap) {
    OskRecEfcd r;
    OskRecEffectCond c[96];
    u32 n = 0;
    if (!d->efcd.ok || !osk_rec_lookup_row(&d->efcd, form, &r, sizeof r)) return 0;
    const u32 k = osk_rec_lookup_list(&d->efcd, r.conds, sizeof c[0] / 4u, (u32 *)c, OSK_ARRAY_COUNT(c));
    for (u32 i = 0; i < k && n < cap; i++) if (c[i].effect == effect) out[n++] = c[i].cond;
    return n;
}

u32 osk_magic_resist_from_spells(OskMagicData *d, const u32 *spells, u32 n, f32 resist[OSK_MAGIC_RES_COUNT]) {
    u32 used = 0;
    for (u32 i = 0; i < n; i++) {
        OskRecSpel s;
        if (!spells[i] || !osk_rec_lookup_row(&d->spel, spells[i], &s, sizeof s) || s.type != OSK_SPEL_ABILITY) continue;
        u32 e[8 * 4];
        u32 k = osk_rec_lookup_list(&d->spel, s.effects, 4, e, 8);
        for (u32 j = 0; j < k; j++) {
            OskRecMgef m;
            if (!osk_rec_lookup_row(&d->mgef, e[j * 4], &m, sizeof m) || m.conditions || (s.cond_mask >> j & 1u)) continue;
            if (m.archetype != OSK_MGEF_ARCH_VALUE_MOD && m.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD) continue;
            int r = osk_magic_resist_index(m.actor_value);
            if (r < 0) continue;
            f32 mag;
            memcpy(&mag, &e[j * 4 + 1], 4);
            mag = osk_mgef_worth(m.flags, m.archetype, mag);
            resist[r] += m.flags & OSK_MGEF_F_DETRIMENTAL ? -mag : mag; /* (a troll's weakness to fire) */
            used++;
        }
    }
    return used;
}

void osk_magic_describe_active(OskMagicData *d, OskMagicActive *a) {
    OskRecMgef m;
    OskMagicGate g;
    if (!a || a->remaining <= 0.f || !osk_rec_lookup_row(&d->mgef, a->mgef, &m, sizeof m)) return;
    a->keyword_n = (u8)osk_rec_lookup_list(&d->mgef, m.keywords, 1, a->keywords, OSK_MAGIC_EFFECT_KW);
    a->shader = m.hit_shader;
    a->outlives = (m.flags & OSK_MGEF_F_NO_DEATH_DISPEL) != 0;
    if (a->archetype == OSK_MGEF_ARCH_DETECT_LIFE && osk_magic_gate_lookup(a->mgef, &g)) a->need = g.need, a->deny = g.deny, a->enemies = (g.flags & OSK_MGATE_ENEMY) != 0;
}
