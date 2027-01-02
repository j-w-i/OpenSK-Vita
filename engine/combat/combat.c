/* engine/combat: see combat.h (Agent G1). */
#include "combat/combat.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "game/num.h"

#define MAX_DAMAGE 1e9f /* of one blow: whatever a mod makes of the numbers, they stay numbers */
static f32 clampf(f32 v, f32 lo, f32 hi) { return osk_f32_in(v, lo, hi); } /* NaN: lo */

static u32 s_cbt_rng = 0x51A9C3E7u;
static f32 cbt_roll(f32 override_roll) {
    if (override_roll > 0.f && isfinite(override_roll)) return override_roll;
    u32 x = s_cbt_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_cbt_rng = x ? x : 0x51A9C3E7u;
    return (f32)((s_cbt_rng & 0x00FFFFFFu) + 1u) / 16777217.f;
}

/* ------------------------------------------------------------------ GMST */
void osk_combat_gmst_defaults(OskCombatGmst *g) {
    memset(g, 0, sizeof *g);
    g->damage_skill_min = 1.0f;  /* (1 + skill/200) at min 1.0 / max 1.5 */
    g->damage_skill_max = 1.5f;
    g->power_attack_bonus = 1.0f;
    g->armor_scaling = 0.12f;
    g->armor_max = 80.0f;
    g->armor_base = 0.03f;
    g->fall_min = 600.0f, g->fall_mult = 0.1f, g->fall_exp = 1.45f;
    g->fall_min_npc = 450.0f, g->fall_mult_npc = 0.1f, g->fall_exp_npc = 1.65f;
    /* Health uses AV CombatHealthRegenMult (default 0.7 -> 0.49%/s in combat); Magicka 0.33, Stamina 0.35. */
    g->combat_regen_mult[OSK_AV_HEALTH] = 0.7f;
    g->combat_regen_mult[OSK_AV_MAGICKA] = 0.33f;
    g->combat_regen_mult[OSK_AV_STAMINA] = 0.35f;
    g->damaged_regen_delay[0] = g->damaged_regen_delay[1] = g->damaged_regen_delay[2] = 0.5f;
    g->stamina_regen_delay_max = 5.0f;
    g->sprint_drain = 7.0f, g->sprint_weight_base = 1.0f, g->sprint_weight_mult = 0.02f;
    g->stamina_attack_base = 20.0f, g->stamina_attack_mult = 1.0f;
    g->block_max = 0.7f, g->block_weapon_base = 0.3f, g->block_weapon_scaling = 0.2f, g->block_weapon_mult = 1.0f;
    g->block_power_mult = 0.66f;
    g->stamina_block_base = 0.0f, g->stamina_block_mult = 0.25f;
    g->combat_distance = 141.0f;
    g->attack_strike_angle_mult = 0.67f, g->attack_overrun = 128.0f;
    g->armor_rating_base = 1.0f;
    g->armor_rating_max = 2.5f;
    g->shield_base_factor = 0.45f;
    g->shield_scaling_factor = 0.20f;
    g->player_max_resistance = 85.0f;
    g->stamina_block_stagger_mult = 5.0f;
    g->dead_combat_health_regen = 0.0f;
    g->power_attack_stamina_penalty = 2.0f; /* Skyrim.esm (TESV.exe multiplies the whole cost by it) */
    g->bow_zoom_stamina_regen_delay = 3.0f;
    g->stamina_bash_base = 35.0f;
    g->stamina_power_bash_base = 55.0f;
    g->shield_bash_min = 0.05f, g->shield_bash_max = 0.25f, g->shield_bash_pc_min = 0.1f, g->shield_bash_pc_max = 0.25f;
    g->weapon_bash_min = 0.1f, g->weapon_bash_max = 0.25f, g->weapon_bash_pc_min = 0.1f, g->weapon_bash_pc_max = 0.5f;
    g->stagger_chance = 50.f;
    static const f32 to_pc[OSK_DIFF_COUNT] = {0.5f, 0.75f, 1.f, 1.5f, 2.f, 3.f}, by_pc[OSK_DIFF_COUNT] = {2.f, 1.5f, 1.f, 0.75f, 0.5f, 0.25f};
    memcpy(g->diff_to_pc, to_pc, sizeof to_pc);
    memcpy(g->diff_by_pc, by_pc, sizeof by_pc);
    g->stagger_attack_base = 0.5f, g->stagger_attack_mult = 0.01f;
    g->stagger_shield = 1.f, g->stagger_1h = 0.2f, g->stagger_2h = 0.5f;
    g->stagger_recoiling = 1.5f, g->stagger_running = 1.5f, g->stagger_blocking = 0.f;
    g->stagger_min = 0.f;
    g->stagger_mass_base = 0.f, g->stagger_mass_mult = 1.f;
    g->stagger_mass_offset_base = 2.1f, g->stagger_mass_offset_mult = 0.15f;
    g->stagger_player_mass = 2.5f;
    g->stagger_block_base = 0.001f, g->stagger_block_mult = 0.005f;
    g->stagger_block_item_base = 0.01f, g->stagger_block_item_mult = 0.001f;
    g->stagger_ar_dagger = 5.f, g->stagger_ar_1h = 10.f, g->stagger_ar_2h = 15.f, g->stagger_ar_bow = 5.f;
    g->stagger_max_duration = 3.f;
    g->npc_skill_min = 1.f, g->npc_skill_max = 3.f;
    g->armor_pc_base = 1.f, g->armor_pc_max = 1.4f;
    g->regen_delay_max[0] = g->regen_delay_max[1] = g->regen_delay_max[2] = 5.f;
    g->essential_down_regen = 0.75f;
    g->out_of_breath_delay = 3.f;      /* TESV.exe default (not in Skyrim.esm) */
    g->essential_noncombat_heal = 5.f; /* TESV.exe default (not in Skyrim.esm) */
}

typedef struct GmstField { const char *name; size_t off; } GmstField;
#define F(n, f) {n, offsetof(OskCombatGmst, f)}
static const GmstField kFields[] = {
    F("fDamagePCSkillMin", damage_skill_min), F("fDamagePCSkillMax", damage_skill_max),
    F("fPowerAttackDefaultBonus", power_attack_bonus), F("fArmorScalingFactor", armor_scaling),
    F("fMaxArmorRating", armor_max), F("fArmorBaseFactor", armor_base), F("fJumpFallHeightMin", fall_min),
    F("fJumpFallHeightMult", fall_mult), F("fJumpFallHeightExponent", fall_exp), F("fJumpFallHeightMinNPC", fall_min_npc),
    F("fJumpFallHeightMultNPC", fall_mult_npc), F("fJumpFallHeightExponentNPC", fall_exp_npc),
    F("fCombatHealthRegenRateMult", dead_combat_health_regen), F("fCombatMagickaRegenRateMult", combat_regen_mult[1]),
    F("fCombatStaminaRegenRateMult", combat_regen_mult[2]), F("fDamagedHealthRegenDelay", damaged_regen_delay[0]),
    F("fDamagedMagickaRegenDelay", damaged_regen_delay[1]), F("fDamagedStaminaRegenDelay", damaged_regen_delay[2]),
    F("fStaminaRegenDelayMax", stamina_regen_delay_max), F("fSprintStaminaDrainMult", sprint_drain),
    F("fSprintStaminaWeightBase", sprint_weight_base), F("fSprintStaminaWeightMult", sprint_weight_mult),
    F("fStaminaAttackWeaponBase", stamina_attack_base), F("fStaminaAttackWeaponMult", stamina_attack_mult),
    F("fBlockMax", block_max), F("fBlockWeaponBase", block_weapon_base), F("fBlockWeaponScaling", block_weapon_scaling),
    F("fBlockAmountWeaponMult", block_weapon_mult), F("fBlockPowerAttackMult", block_power_mult),
    F("fStaminaBlockBase", stamina_block_base), F("fStaminaBlockDmgMult", stamina_block_mult),
    F("fStaminaBlockStaggerMult", stamina_block_stagger_mult), F("fArmorRatingBase", armor_rating_base),
    F("fArmorRatingMax", armor_rating_max), F("fShieldBaseFactor", shield_base_factor),
    F("fShieldScalingFactor", shield_scaling_factor), F("fPlayerMaxResistance", player_max_resistance),
    F("fCombatAttackStrikeAngleMult", attack_strike_angle_mult), F("fCombatAttackAllowedOverrunDistance", attack_overrun),
    F("fCombatDistance", combat_distance), F("fPowerAttackStaminaPenalty", power_attack_stamina_penalty),
    F("fBowZoomStaminaRegenDelay", bow_zoom_stamina_regen_delay),
    F("fStaminaBashBase", stamina_bash_base), F("fStaminaPowerBashBase", stamina_power_bash_base),
    F("fShieldBashMin", shield_bash_min), F("fShieldBashMax", shield_bash_max),
    F("fShieldBashPCMin", shield_bash_pc_min), F("fShieldBashPCMax", shield_bash_pc_max),
    F("fWeaponBashMin", weapon_bash_min), F("fWeaponBashMax", weapon_bash_max),
    F("fWeaponBashPCMin", weapon_bash_pc_min), F("fWeaponBashPCMax", weapon_bash_pc_max),
    F("iStaggerAttackChance", stagger_chance),
    F("fDiffMultHPToPCVE", diff_to_pc[0]), F("fDiffMultHPByPCVE", diff_by_pc[0]),
    F("fDiffMultHPToPCE", diff_to_pc[1]), F("fDiffMultHPByPCE", diff_by_pc[1]),
    F("fDiffMultHPToPCN", diff_to_pc[2]), F("fDiffMultHPByPCN", diff_by_pc[2]),
    F("fDiffMultHPToPCH", diff_to_pc[3]), F("fDiffMultHPByPCH", diff_by_pc[3]),
    F("fDiffMultHPToPCVH", diff_to_pc[4]), F("fDiffMultHPByPCVH", diff_by_pc[4]),
    F("fDiffMultHPToPCL", diff_to_pc[5]), F("fDiffMultHPByPCL", diff_by_pc[5]),
    F("fStaggerAttackBase", stagger_attack_base), F("fStaggerAttackMult", stagger_attack_mult),
    F("fStaggerShieldMult", stagger_shield), F("fStagger1WeapMult", stagger_1h), F("fStagger2WeapMult", stagger_2h),
    F("fStaggerRecoilingMult", stagger_recoiling), F("fStaggerRunningMult", stagger_running),
    F("fStaggerBlockingMult", stagger_blocking), F("fStaggerMin", stagger_min),
    F("fStaggerMassBase", stagger_mass_base), F("fStaggerMassMult", stagger_mass_mult),
    F("fStaggerMassOffsetBase", stagger_mass_offset_base), F("fStaggerMassOffsetMult", stagger_mass_offset_mult),
    F("fStaggerPlayerMassMult", stagger_player_mass), F("fStaggerBlockBase", stagger_block_base),
    F("fStaggerBlockMult", stagger_block_mult), F("fStaggerBlockAttackShieldBase", stagger_block_item_base),
    F("fStaggerBlockAttackShieldMult", stagger_block_item_mult), F("fStaggerDaggerAR", stagger_ar_dagger),
    F("fStagger1WeapAR", stagger_ar_1h), F("fStagger2WeapAR", stagger_ar_2h), F("fStaggerBowAR", stagger_ar_bow),
    F("fStaggerMaxDuration", stagger_max_duration),
    F("fDamageSkillMin", npc_skill_min), F("fDamageSkillMax", npc_skill_max),
    F("fArmorRatingPCBase", armor_pc_base), F("fArmorRatingPCMax", armor_pc_max),
    F("fHealthRegenDelayMax", regen_delay_max[0]), F("fMagickaRegenDelayMax", regen_delay_max[1]),
    F("fEssentialDownCombatHealthRegenMult", essential_down_regen),
    F("fOutOfBreathStaminaRegenDelay", out_of_breath_delay), F("fEssentialNonCombatHealRateBonus", essential_noncombat_heal),
};
#undef F

int osk_combat_gmst_set(OskCombatGmst *g, const char *name, f32 value) {
    if (!name || !isfinite(value)) return 0;
    for (size_t i = 0; i < sizeof kFields / sizeof kFields[0]; i++)
        if (!strcmp(kFields[i].name, name)) {
            *(f32 *)((u8 *)g + kFields[i].off) = value;
            g->loaded++;
            return 1;
        }
    return 0;
}

int osk_combat_gmst_get(const OskCombatGmst *g, const char *name, f32 *out) {
    if (!g || !name) return 0;
    for (size_t i = 0; i < sizeof kFields / sizeof kFields[0]; i++)
        if (!strcmp(kFields[i].name, name)) {
            if (out) *out = *(const f32 *)((const u8 *)g + kFields[i].off);
            return 1;
        }
    return 0;
}

u32 osk_combat_gmst_count(void) { return (u32)(sizeof kFields / sizeof kFields[0]); }
const char *osk_combat_gmst_name(u32 i) { return i < osk_combat_gmst_count() ? kFields[i].name : NULL; }

/* ------------------------------------------------------------------ actor values */
void osk_av_init(OskActorValues *v, f32 health, f32 magicka, f32 stamina) {
    memset(v, 0, sizeof *v);
    v->cur[0] = v->base[0] = health;
    v->cur[1] = v->base[1] = magicka;
    v->cur[2] = v->base[2] = stamina;
    v->rate[0] = 0.7f; /* RACE DATA of the playable races; creatures get theirs from the app */
    v->rate[1] = 3.0f;
    v->rate[2] = 5.0f;
    v->combat_health_regen_mult = 0.f; /* AV CombatHealthRegenMult defaults to 0: NPCs do not mend in combat */
    v->combat_health_regen_set = 1;
}

void osk_av_set_combat_health_regen(OskActorValues *v, f32 mult) {
    if (!v || !isfinite(mult)) return;
    v->combat_health_regen_mult = mult < 0.f ? 0.f : mult;
    v->combat_health_regen_set = 1;
}

static f32 chrm(const OskActorValues *v) { return v->combat_health_regen_set ? v->combat_health_regen_mult : 0.7f; }

f32 osk_av_regen_per_sec(const OskActorValues *v, int i, int in_combat, const OskCombatGmst *g) {
    if (!v || !g || i < 0 || i >= OSK_AV_COUNT || (i == OSK_AV_HEALTH && (v->essential & 4u) && !(v->cur[i] > 0.f))) return 0.f;
    const f32 mult = 100.f + v->rate_mult_add[i];
    f32 r = v->rate[i] > 0.f && mult > 0.f ? v->rate[i] * 0.01f * v->base[i] * mult * 0.01f : 0.f;
    if (in_combat) {
        if (i == OSK_AV_HEALTH) {
            f32 hm = chrm(v);
            if (hm == 0.f && v->essential_down) hm = g->essential_down_regen;
            r *= hm;
        } else {
            r *= g->combat_regen_mult[i];
        }
    } else if (i == OSK_AV_HEALTH && (v->essential & 1u)) {
        r += g->essential_noncombat_heal;
    }
    return isfinite(r) && r > 0.f ? r : 0.f;
}

void osk_av_regen(OskActorValues *v, int in_combat, f32 dt, const OskCombatGmst *g) {
    if (!v || !g || !(dt > 0.f) || !isfinite(dt)) return;
    v->in_combat = (u8)(in_combat != 0);
    for (int i = 0; i < OSK_AV_COUNT; i++) {
        f32 step_dt = dt;
        if (v->delay[i] > 0.f) {
            v->delay[i] -= step_dt;
            if (v->delay[i] > 0.f) continue;
            step_dt = -v->delay[i]; /* regen only for the part of the step after the delay */
            v->delay[i] = 0.f;
        }
        if (i == OSK_AV_HEALTH && v->cur[i] <= 0.f) continue; /* dead stays dead */
        v->cur[i] = clampf(v->cur[i] + osk_av_regen_per_sec(v, i, in_combat, g) * step_dt, 0.f, v->base[i]);
    }
}

static f32 delay_cap(int av, const OskCombatGmst *g) {
    return av == OSK_AV_STAMINA ? g->stamina_regen_delay_max : g->regen_delay_max[av];
}

static void delay_raise(OskActorValues *v, int av, f32 d, const OskCombatGmst *g) { /* TESV.exe: only ever longer, capped */
    const f32 cap = delay_cap(av, g);
    if (cap > 0.f && d > cap) d = cap;
    if (isfinite(d) && d > v->delay[av]) v->delay[av] = d;
}

f32 osk_av_damaged_delay(const OskActorValues *v, int av, const OskCombatGmst *g) {
    if (!v || !g || av < 0 || av >= OSK_AV_COUNT) return 0.f;
    if (av == OSK_AV_HEALTH && chrm(v) != 0.f) return 0.f; /* who mends in combat mends at once */
    const f32 d = g->damaged_regen_delay[av], cap = delay_cap(av, g);
    return cap > 0.f && d > cap ? cap : d;
}

int osk_av_damage(OskActorValues *v, int av, f32 amount, const OskCombatGmst *g) {
    if (av == OSK_AV_HEALTH && (v->essential & 2u)) return v->cur[av] <= 0.f;
    return osk_av_damage_script(v, av, amount, g);
}

int osk_av_damage_script(OskActorValues *v, int av, f32 amount, const OskCombatGmst *g) {
    if (!(amount > 0.f)) return v->cur[av] <= 0.f;
    v->cur[av] -= amount;
    int empty = !(v->cur[av] > 0.f);
    if (empty) v->cur[av] = 0.f;
    delay_raise(v, av, osk_av_damaged_delay(v, av, g), g);
    return empty && !(av == OSK_AV_HEALTH && (v->essential & 4u));
}

int osk_av_spend(OskActorValues *v, int av, f32 amount, const OskCombatGmst *g) {
    if (!(amount > 0.f)) return v->cur[av] <= 0.f;
    const f32 before = v->cur[av] > 0.f ? v->cur[av] : 0.f;
    const int empty = osk_av_damage(v, av, amount, g);
    if (empty) {
        const f32 per_s = osk_av_regen_per_sec(v, av, v->in_combat, g);
        delay_raise(v, av, per_s > 0.f ? (amount - before) / per_s : delay_cap(av, g), g);
    }
    return empty;
}

int osk_av_drain_sprint(OskActorValues *v, f32 amount, const OskCombatGmst *g) {
    const int empty = osk_av_damage(v, OSK_AV_STAMINA, amount, g);
    if (empty && amount > 0.f) delay_raise(v, OSK_AV_STAMINA, g->out_of_breath_delay, g);
    return empty;
}

/* ------------------------------------------------------------------ formulas */
f32 osk_combat_weapon_damage(f32 base, f32 skill, int power, const OskCombatGmst *g) {
    return base * osk_combat_skill_factor(skill, 0, g) * (1.f + (power ? g->power_attack_bonus : 0.f));
}

static f32 skill_lerp(f32 lo, f32 hi, f32 skill) { /* does NOT clamp skill to 100 (Fortify skill > 100 scales linearly) */
    return lo + (hi - lo) * ((isfinite(skill) && skill > 0.f ? skill : 0.f) * 0.01f);
}

f32 osk_combat_skill_factor(f32 skill, int npc, const OskCombatGmst *g) { /* TESV.exe FUN_00599900 */
    return npc ? skill_lerp(g->npc_skill_min, g->npc_skill_max, skill) : skill_lerp(g->damage_skill_min, g->damage_skill_max, skill);
}

f32 osk_combat_armor_skill_factor(f32 skill, int npc, const OskCombatGmst *g) { /* TESV.exe FUN_00599e30 */
    if (!g) return npc ? skill_lerp(1.f, 2.5f, skill) : skill_lerp(1.f, 1.4f, skill);
    return npc ? skill_lerp(g->armor_rating_base, g->armor_rating_max, skill) : skill_lerp(g->armor_pc_base, g->armor_pc_max, skill);
}

f32 osk_combat_armor_reduction(f32 ar, u32 pieces, const OskCombatGmst *g) {
    f32 pct = (ar > 0.f ? ar : 0.f) * g->armor_scaling + (f32)pieces * g->armor_base * 100.f;
    return clampf(pct, 0.f, g->armor_max) * 0.01f;
}

f32 osk_combat_fall_damage_ex(f32 h, int npc, f32 height_scale, f32 water_submersion, int cushioned_heavy_armor,
                              const OskCombatGmst *g) {
    if (!g || !isfinite(h)) return 0.f;
    if (water_submersion >= 0.7f) return 0.f; /* deep water negates fall damage */
    f32 hs = (isfinite(height_scale) && height_scale > 0.1f) ? height_scale : 1.0f;
    f32 mn = (npc ? g->fall_min_npc : g->fall_min) * hs;
    f32 mu = npc ? g->fall_mult_npc : g->fall_mult;
    f32 ex = npc ? g->fall_exp_npc : g->fall_exp;
    if (!(h > mn)) return 0.f;
    f32 dmg = clampf(powf((h - mn) * mu, ex), 0.f, MAX_DAMAGE);
    if (cushioned_heavy_armor) dmg *= 0.5f;
    return dmg;
}

f32 osk_combat_fall_damage(f32 h, int npc, const OskCombatGmst *g) {
    return osk_combat_fall_damage_ex(h, npc, 1.0f, 0.0f, 0, g);
}

f32 osk_combat_sprint_drain(f32 w, const OskCombatGmst *g) {
    return g->sprint_drain * (g->sprint_weight_base + g->sprint_weight_mult * (w > 0.f ? w : 0.f));
}

f32 osk_combat_power_attack_cost(f32 w, const OskCombatGmst *g) {
    f32 pen = (g && g->power_attack_stamina_penalty > 0.f) ? g->power_attack_stamina_penalty : 1.0f;
    return pen * (g->stamina_attack_base + (w > 0.f ? w : 0.f) * g->stamina_attack_mult);
}

f32 osk_combat_power_attack_cost_ex(f32 w, f32 attack_stamina_mult, int stance_perk, const OskCombatGmst *g) {
    if (!g) return 0.f;
    f32 cost = osk_combat_power_attack_cost(w, g);
    if (stance_perk) cost *= 0.75f; /* Fighting Stance / Champion's Stance (-25%) */
    f32 am = (isfinite(attack_stamina_mult) && attack_stamina_mult > 0.f) ? attack_stamina_mult : 1.0f;
    return cost * am;
}

f32 osk_combat_block_fraction_ex(f32 skill, int shield, f32 base_ar_or_dmg, f32 shield_bonus, f32 shield_wall_mult,
                                 int power_hit, const OskCombatGmst *g) {
    if (!g) return 0.f;
    f32 sk = (isfinite(skill) && skill > 0.f) ? skill : 0.f; /* do NOT pre-clamp to 100 before formula */
    f32 item = (isfinite(base_ar_or_dmg) && base_ar_or_dmg > 0.f) ? base_ar_or_dmg : 0.f;
    f32 bonus = (isfinite(shield_bonus) && shield_bonus > 0.f) ? shield_bonus : 0.f;
    f32 sw = (isfinite(shield_wall_mult) && shield_wall_mult > 0.f) ? shield_wall_mult : 1.0f;
    f32 ar_base = g->armor_rating_base > 0.f ? g->armor_rating_base : 1.0f;
    f32 ar_max = g->armor_rating_max > ar_base ? g->armor_rating_max : 2.5f;
    f32 skill_factor = ar_base + (ar_max - ar_base) * (sk * 0.01f);
    f32 f;
    if (shield) {
        f32 sb = g->shield_base_factor > 0.f ? g->shield_base_factor : 0.45f;
        f32 ss = g->shield_scaling_factor > 0.f ? g->shield_scaling_factor : 0.20f;
        f = sb + ss * (skill_factor + bonus) * (item * 0.01f);
    } else {
        f = g->block_weapon_base + g->block_weapon_scaling * skill_factor * (item * 0.01f);
    }
    f *= sw;
    if (power_hit) f *= g->block_power_mult; /* power attack mult applied BEFORE capping at 85% */
    f32 cap = (g->player_max_resistance > 0.f ? g->player_max_resistance : 85.0f) * 0.01f;
    return clampf(f, 0.f, cap);
}

f32 osk_combat_block_fraction(f32 skill, int shield, int power_hit, const OskCombatGmst *g) {
    return osk_combat_block_fraction_ex(skill, shield, shield ? 20.0f : 7.0f, 0.0f, 1.0f, power_hit, g);
}

f32 osk_combat_bash_damage(int shield, f32 item, f32 block_skill, int npc, const OskCombatGmst *g) { /* TESV.exe FUN_00599aa0 */
    const f32 lo = shield ? (npc ? g->shield_bash_min : g->shield_bash_pc_min) : (npc ? g->weapon_bash_min : g->weapon_bash_pc_min);
    const f32 hi = shield ? (npc ? g->shield_bash_max : g->shield_bash_pc_max) : (npc ? g->weapon_bash_max : g->weapon_bash_pc_max);
    const f32 k = lo + (hi - lo) * (block_skill > 0.f ? block_skill : 0.f) * 0.01f;
    return k * (item > 0.f ? item : shield ? 0.f : 1.f);
}

/* TESV.exe FUN_0059a540: a bash costs fStaminaBashBase, a power bash fStaminaPowerBashBase (Skyrim.esm 35 / 55). */
f32 osk_combat_bash_cost(int power_bash) {
    return power_bash ? 55.0f : 35.0f;
}

f32 osk_combat_bash_cost_ex(int power_bash, const OskCombatGmst *g) {
    const f32 v = g ? (power_bash ? g->stamina_power_bash_base : g->stamina_bash_base) : 0.f;
    return v > 0.f ? v : osk_combat_bash_cost(power_bash);
}

void osk_combat_calc_armor(const OskArmorPiece *pieces, u32 count, const OskArmorCalcIn *in, OskArmorCalcOut *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!pieces || !count || !in) return;
    f32 h_skill = in->heavy_skill > 0.f ? in->heavy_skill : 0.f;
    f32 l_skill = in->light_skill > 0.f ? in->light_skill : 0.f;
    const f32 h_factor = osk_combat_armor_skill_factor(h_skill, in->npc, in->gmst);
    const f32 l_factor = osk_combat_armor_skill_factor(l_skill, in->npc, in->gmst);
    f32 h_perk = in->juggernaut_mult > 0.f ? in->juggernaut_mult : 1.0f;
    f32 l_perk = in->agile_def_mult > 0.f ? in->agile_def_mult : 1.0f;
    f32 h_ar = 0.f, l_ar = 0.f;
    u8 h_tag = 0, l_tag = 0;
    int h_match = 1, l_match = 1;
    for (u32 i = 0; i < count; i++) {
        const OskArmorPiece *p = &pieces[i];
        const f32 ar = p->base_ar > 0.f ? p->base_ar : 0.f;
        f32 worn = osk_combat_armor_piece(ar, p->is_heavy ? h_factor : l_factor);
        if (in->perk) worn = in->perk(in->perk_user, p->form, worn);
        out->total_pieces++;
        if (p->is_heavy) {
            h_ar += worn * h_perk;
            if (!p->is_shield) {
                out->heavy_pieces++;
                if (p->set_tag == 0) h_match = 0;
                else if (h_tag == 0) h_tag = p->set_tag;
                else if (h_tag != p->set_tag) h_match = 0;
            }
            if (p->is_gauntlet && ar > out->heavy_gauntlet_base_ar) out->heavy_gauntlet_base_ar = ar;
        } else {
            l_ar += worn * l_perk;
            if (!p->is_shield) {
                out->light_pieces++;
                if (p->set_tag == 0) l_match = 0;
                else if (l_tag == 0) l_tag = p->set_tag;
                else if (l_tag != p->set_tag) l_match = 0;
            }
        }
    }
    out->full_heavy = (u8)(out->heavy_pieces >= 4);
    out->full_light = (u8)(out->light_pieces >= 4);
    out->matching_heavy = (u8)(out->full_heavy && h_match && h_tag != 0);
    out->matching_light = (u8)(out->full_light && l_match && l_tag != 0);
    if (out->full_heavy && in->well_fitted) h_ar *= 1.25f;
    if (out->matching_heavy && in->match_heavy) h_ar *= 1.25f;
    if (out->full_light && in->custom_fit) l_ar *= 1.25f;
    if (out->matching_light && in->match_light) l_ar *= 1.25f;
    out->total_ar = h_ar + l_ar;
    if (out->full_heavy && in->tower_of_strength) out->stagger_resist = 0.50f;
    if (out->full_heavy && in->reflect_blows) out->reflect_chance = 0.10f;
    if (out->full_light && in->deft_movement) out->dodge_chance = 0.10f;
}

f32 osk_difficulty_dealt = 1.f, osk_difficulty_taken = 1.f;

f32 osk_combat_difficulty_mult(int tier, int to_player, const OskCombatGmst *g) {
    const int t = tier < 0 ? 0 : tier >= OSK_DIFF_COUNT ? OSK_DIFF_COUNT - 1 : tier;
    return !g ? 1.f : to_player ? g->diff_to_pc[t] : g->diff_by_pc[t];
}
void osk_combat_set_difficulty(int tier, const OskCombatGmst *g) {
    osk_difficulty_taken = osk_combat_difficulty_mult(tier, 1, g);
    osk_difficulty_dealt = osk_combat_difficulty_mult(tier, 0, g);
}

/* ------------------------------------------------------------------ stagger */
static f32 heavy_offset(f32 mass, const OskCombatGmst *g) { /* TESV.exe: heavier than fStaggerMassOffsetBase shrugs some off */
    return mass > g->stagger_mass_offset_base ? (mass - g->stagger_mass_offset_base) * g->stagger_mass_offset_mult : 0.f;
}
static f32 over_mass(f32 v, f32 mass, const OskCombatGmst *g) {
    const f32 d = g->stagger_mass_base + mass * g->stagger_mass_mult;
    return d != 0.f ? v / d : v;
}

f32 osk_combat_stagger(f32 weapon_stagger, f32 attack_mult, f32 mass, int target_is_player, f32 bow_bonus, const OskCombatGmst *g) {
    if (!g) return 0.f;
    if (target_is_player) mass *= g->stagger_player_mass;
    const f32 v = over_mass(weapon_stagger * attack_mult, mass, g) - heavy_offset(mass, g) + (bow_bonus > 0.f ? bow_bonus : 0.f);
    return v > 0.f ? v : 0.f;
}

f32 osk_combat_bash_stagger(const OskBashStagger *b, const OskCombatGmst *g) {
    if (!b || !g) return 0.f;
    f32 k = b->item == 1 ? g->stagger_shield : b->item == 2 ? g->stagger_2h : g->stagger_1h;
    if (b->recoiling) k *= g->stagger_recoiling;
    if (b->running) k *= g->stagger_running;
    if (b->blocking) k *= g->stagger_blocking;
    const f32 v = over_mass(g->stagger_attack_base + g->stagger_attack_mult * b->block_skill, b->target_mass, g) * k * b->attack_stagger_mult;
    return v > g->stagger_min ? v : g->stagger_min;
}

f32 osk_combat_stagger_blocked(f32 magnitude, f32 skill, f32 item_ar, f32 mass, const OskCombatGmst *g) {
    if (!g) return magnitude;
    const f32 v = magnitude - (g->stagger_block_base + g->stagger_block_mult * skill) -
                  (g->stagger_block_item_base + g->stagger_block_item_mult * item_ar) - heavy_offset(mass, g);
    return v > 0.f ? v : 0.f;
}

f32 osk_combat_stagger_weapon_ar(u32 anim_type, const OskCombatGmst *g) {
    switch (anim_type) {
    case 2: return g->stagger_ar_dagger;
    case 1: case 3: case 4: return g->stagger_ar_1h;
    case 5: case 6: return g->stagger_ar_2h;
    case 7: case 9: return g->stagger_ar_bow;
    default: return 0.f;
    }
}

f32 osk_combat_stagger_duration(f32 s, const OskCombatGmst *g) {
    return s > 0.f ? (g && g->stagger_max_duration > 0.f && s > g->stagger_max_duration ? g->stagger_max_duration : s) : 0.f;
}

static f32 guard_stagger(f32 stagger, const OskDefense *d, const OskCombatGmst *g) {
    if (!(stagger > 0.f)) return 0.f;
    const f32 ar = d->stagger_ar > 0.f ? d->stagger_ar : d->shield ? d->shield_base_ar : g->stagger_ar_1h;
    return osk_combat_stagger_blocked(stagger, d->block_skill, ar, d->mass > 0.f ? d->mass : 1.f, g);
}

OskHitResult osk_combat_resolve(const OskHit *hit, const OskDefense *def, OskActorValues *t, const OskCombatGmst *g) {
    OskHitResult r;
    memset(&r, 0, sizeof r);
    if (!hit || !t || !g) return r;
    const u8 kind = hit->kind;
    const int is_elem = (kind >= OSK_HIT_FIRE && kind <= OSK_HIT_MAGIC);
    const f32 hm = def && def->health_mult > 0.f ? def->health_mult : 1.f; /* TESV.exe FUN_006aaeb0: the last thing */
    f32 stag = hit->stagger > 0.f ? hit->stagger : 0.f; /* less what the guard takes of it (FUN_00797370) */

    /* 1. Raw damage */
    const f32 pmult = !hit->power ? 1.f : hit->power_mult > 0.f ? hit->power_mult : 1.f + g->power_attack_bonus;
    if (is_elem || kind == OSK_HIT_BASH) {
        r.raw = hit->weapon_damage > 0.f ? hit->weapon_damage : 0.f;
    } else if (hit->unarmed) {
        r.raw = (hit->weapon_damage > 0.f ? hit->weapon_damage : 0.f) * pmult;
    } else {
        r.raw = hit->weapon_damage * osk_combat_skill_factor(hit->skill, hit->npc_attacker, g) * pmult;
    }

    /* 2. Critical hits (WEAP CRDT + Bladesman / Deep Wounds / Critical Shot / Critical Charge) */
    if ((kind == OSK_HIT_MELEE || kind == OSK_HIT_ARROW) && hit->crit_chance > 0.f) {
        f32 cc = clampf(hit->crit_chance, 0.f, 1.f);
        if (cc >= 1.f || cbt_roll(hit->rng_roll) < cc) {
            f32 cm = hit->crit_mult > 0.f ? hit->crit_mult : 1.0f;
            f32 cbonus = (hit->crit_damage > 0.f || hit->crit_exact ? hit->crit_damage : hit->weapon_damage * 0.5f) * cm;
            r.raw += cbonus;
            r.critical = 1;
        }
    }

    if (hit->hitzone_mult > 0.f && (kind == OSK_HIT_MELEE || kind == OSK_HIT_ARROW)) r.raw *= hit->hitzone_mult; /* BPTD */
    r.raw = clampf(r.raw, 0.f, MAX_DAMAGE);

    f32 d = r.raw;

    /* 3. Deft Movement (dodge) & Reflect Blows (melee only) */
    if (def && kind == OSK_HIT_MELEE) {
        if (def->dodge_chance > 0.f && cbt_roll(hit->rng_roll) < clampf(def->dodge_chance, 0.f, 1.f)) {
            r.dodged = 1;
            r.damage = 0.f;
            return r;
        }
        if (def->reflect_chance > 0.f && cbt_roll(hit->rng_roll) < clampf(def->reflect_chance, 0.f, 1.f)) {
            r.reflected = 1;
            r.reflect_damage = r.raw;
            r.damage = 0.f;
            return r;
        }
    }

    /* 4. Elemental / Magic damage path: Wards + Elemental Protection + Magic/Elemental Resist (NO physical armor/weapon block) */
    if (is_elem) {
        if (def) {
            if (def->ward_power > 0.f) {
                f32 absorbed = d < def->ward_power ? d : def->ward_power;
                r.blocked += absorbed;
                d -= absorbed;
            }
            if (def->blocking && def->shield && def->elem_protection && kind != OSK_HIT_MAGIC && d > 0.f) {
                f32 eb = d * 0.5f;
                r.blocked += eb;
                d -= eb;
                r.block_hit = 1;
            }
            f32 cap = g->player_max_resistance > 0.f ? g->player_max_resistance : 85.0f;
            /* No 0 lower clamp: negative resistances (weaknesses like Apprentice Stone / Vampire fire) amplify damage. */
            f32 mr_pct = isfinite(def->magic_resist) ? (def->magic_resist > cap ? cap : def->magic_resist) : 0.f;
            d *= (1.f - mr_pct * 0.01f);
            f32 er_raw = kind == OSK_HIT_FIRE ? def->fire_resist
                       : kind == OSK_HIT_FROST ? def->frost_resist
                       : kind == OSK_HIT_SHOCK ? def->shock_resist : 0.f;
            f32 er_pct = isfinite(er_raw) ? (er_raw > cap ? cap : er_raw) : 0.f;
            d = clampf(d * (1.f - er_pct * 0.01f), 0.f, MAX_DAMAGE);
        }
        d *= hm;
        r.damage = d;
        r.killed = (u8)(t->cur[OSK_AV_HEALTH] > 0.f && osk_av_damage(t, OSK_AV_HEALTH, d, g));
        if (hit->stagger > 0.f) { /* a spell staggers by its own effect; this is a ward that broke */
            r.stagger = 1;
            r.stagger_mag = osk_combat_stagger_duration(hit->stagger * (def ? (1.f - clampf(def->stagger_resist, 0.f, 0.9f)) : 1.f), g);
        }
        return r;
    }

    /* 5. Physical damage path (Melee, Arrow, Bash) */
    if (def && def->blocking) {
        if (kind == OSK_HIT_ARROW) {
            /* Weapons CANNOT block arrows; only shields can block arrows (0 dmg with Deflect Arrows). */
            if (def->shield) {
                r.block_hit = 1;
                if (def->deflect_arrows) {
                    r.blocked = d;
                    d = 0.f;
                } else {
                    f32 sar = def->shield_base_ar > 0.f ? def->shield_base_ar : 20.0f;
                    f32 sw = def->shield_wall_mult > 0.f ? def->shield_wall_mult : 1.0f;
                    f32 bf = osk_combat_block_fraction_ex(def->block_skill, 1, sar, def->shield_bonus, sw, 0, g);
                    r.blocked = d * bf;
                    d -= r.blocked;
                    stag = guard_stagger(stag, def, g);
                    /* TESV.exe FUN_0059a600: fStaminaBlockBase + fStaminaBlockStaggerMult*stagger + fStaminaBlockDmgMult*bf*d */
                    r.stamina = g->stamina_block_base + g->stamina_block_stagger_mult * stag +
                                g->stamina_block_mult * r.blocked;
                    r.stamina = clampf(r.stamina, 0.f, MAX_DAMAGE);
                    if (r.stamina > 0.f && osk_av_damage(t, OSK_AV_STAMINA, r.stamina, g)) r.guard_break = 1;
                }
            }
        } else {
            f32 item = def->shield ? (def->shield_base_ar > 0.f ? def->shield_base_ar : 20.0f)
                                   : (def->weapon_base_dmg > 0.f ? def->weapon_base_dmg : 7.0f);
            f32 sw = def->shield_wall_mult > 0.f ? def->shield_wall_mult : 1.0f;
            f32 bf = osk_combat_block_fraction_ex(def->block_skill, def->shield, item, def->shield_bonus, sw, hit->power, g);
            r.blocked = d * bf;
            d -= r.blocked;
            r.block_hit = 1;
            stag = guard_stagger(stag, def, g);
            /* TESV.exe FUN_0059a600: fStaminaBlockBase + fStaminaBlockStaggerMult*stagger + fStaminaBlockDmgMult*bf*d */
            r.stamina = g->stamina_block_base + g->stamina_block_stagger_mult * stag +
                        g->stamina_block_mult * r.blocked;
            r.stamina = clampf(r.stamina, 0.f, MAX_DAMAGE);
            if (r.stamina > 0.f && osk_av_damage(t, OSK_AV_STAMINA, r.stamina, g)) r.guard_break = 1;
        }
    }

    if (def) {
        /* TESV.exe FUN_007975e0:900-912: apply armor penetration to total armor reduction (AR + hidden per-piece bonus), then cap. */
        f32 ap = clampf(hit->armor_pen, 0.f, 0.75f);
        f32 ar = def->armor_rating > 0.f ? def->armor_rating : 0.f;
        f32 raw_pct = ar * g->armor_scaling + (f32)def->armor_pieces * g->armor_base * 100.f;
        f32 red = clampf(raw_pct * (1.f - ap), 0.f, g->armor_max) * 0.01f;
        d *= 1.f - red;
    }

    r.stopped = r.raw - d;
    d *= hm;
    r.damage = d;
    r.killed = (u8)(t->cur[OSK_AV_HEALTH] > 0.f && osk_av_damage(t, OSK_AV_HEALTH, d, g));
    if (def) r.reflect_damage = d * osk_combat_reflect_fraction(def->reflect_damage, kind == OSK_HIT_ARROW);
    if (r.reflect_damage > 0.f) r.reflected = 1;
    if (r.critical && hit->crit_spell && (!hit->crit_on_death || r.killed)) r.crit_spell = hit->crit_spell;

    f32 sres = def ? (1.f - clampf(def->stagger_resist, 0.f, 0.9f)) : 1.f;
    if (stag > 0.f && (kind != OSK_HIT_MELEE || r.block_hit || cbt_roll(hit->rng_roll) * 100.f <= g->stagger_chance)) {
        r.stagger = 1; /* FUN_006e4770: a blow of a melee weapon that is not blocked only sometimes (iStaggerAttackChance) */
        r.stagger_mag = stag * sres;
    }
    if (kind == OSK_HIT_BASH && hit->disarm) r.disarmed = 1;
    r.stagger_mag = osk_combat_stagger_duration(r.stagger_mag, g);
    if (hit->disarm && !r.block_hit && kind != OSK_HIT_BASH) r.disarmed = 1;
    return r;
}

/* ------------------------------------------------------------------ hit detection */
static f32 dot3(const f32 a[3], const f32 b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

f32 osk_combat_seg_seg_dist2(const f32 p0[3], const f32 p1[3], const f32 q0[3], const f32 q1[3], f32 *so, f32 *to) {
    /* Ericson, Real-Time Collision Detection 5.1.9 */
    f32 d1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    f32 d2[3] = {q1[0] - q0[0], q1[1] - q0[1], q1[2] - q0[2]};
    f32 r[3] = {p0[0] - q0[0], p0[1] - q0[1], p0[2] - q0[2]};
    f32 a = dot3(d1, d1), e = dot3(d2, d2), f = dot3(d2, r);
    f32 s, t;
    const f32 eps = 1e-8f;
    if (a <= eps && e <= eps) {
        s = t = 0.f;
    } else if (a <= eps) {
        s = 0.f;
        t = clampf(f / e, 0.f, 1.f);
    } else {
        f32 c = dot3(d1, r);
        if (e <= eps) {
            t = 0.f;
            s = clampf(-c / a, 0.f, 1.f);
        } else {
            f32 b = dot3(d1, d2), den = a * e - b * b;
            s = den > eps ? clampf((b * f - c * e) / den, 0.f, 1.f) : 0.f;
            t = (b * s + f) / e;
            if (t < 0.f) { t = 0.f; s = clampf(-c / a, 0.f, 1.f); }
            else if (t > 1.f) { t = 1.f; s = clampf((b - c) / a, 0.f, 1.f); }
        }
    }
    f32 c1[3], c2[3], dd[3];
    for (int i = 0; i < 3; i++) {
        c1[i] = p0[i] + d1[i] * s;
        c2[i] = q0[i] + d2[i] * t;
        dd[i] = c1[i] - c2[i];
    }
    if (so) *so = s;
    if (to) *to = t;
    return dot3(dd, dd);
}

int osk_combat_seg_capsule(const f32 a[3], const f32 b[3], f32 r, const OskCombatCapsule *c) {
    f32 q0[3] = {c->feet[0], c->feet[1], c->feet[2] + c->radius};
    f32 q1[3] = {c->feet[0], c->feet[1], c->feet[2] + (c->height > 2.f * c->radius ? c->height - c->radius : c->radius)};
    f32 rr = r + c->radius;
    return osk_combat_seg_seg_dist2(a, b, q0, q1, NULL, NULL) <= rr * rr;
}

u32 osk_combat_sweep_blade(const f32 h0[3], const f32 t0[3], const f32 h1[3], const f32 t1[3], f32 br,
                           const OskCombatCapsule *caps, u32 n, u32 steps, u8 *hit) {
    if (steps < 1) steps = 1;
    u32 count = 0;
    for (u32 k = 0; k <= steps; k++) {
        f32 u = (f32)k / (f32)steps, a[3], b[3];
        for (int i = 0; i < 3; i++) {
            a[i] = h0[i] + (h1[i] - h0[i]) * u;
            b[i] = t0[i] + (t1[i] - t0[i]) * u;
        }
        for (u32 j = 0; j < n; j++) {
            if (hit[j]) continue;
            if (osk_combat_seg_capsule(a, b, br, &caps[j])) { hit[j] = 1; count++; }
        }
    }
    return count;
}

static f32 wrap_pi(f32 a) {
    if (!isfinite(a)) return 0.f;
    const f32 pi = 3.14159265358979323846f;
    const f32 two_pi = 6.28318530717958647692f;
    a = fmodf(a + pi, two_pi);
    if (a < 0.f) a += two_pi;
    return a - pi;
}

int osk_combat_facing(const f32 from[3], f32 heading, const f32 target[3], f32 half_angle) {
    f32 dx = target[0] - from[0], dy = target[1] - from[1];
    if (dx * dx + dy * dy < 1e-4f) return 1;
    return fabsf(wrap_pi(atan2f(dx, dy) - heading)) <= half_angle;
}

u32 osk_combat_arc_hits(const f32 o[3], f32 heading, f32 reach, f32 half_angle, const OskCombatCapsule *caps, u32 n,
                        u8 *hit) {
    u32 count = 0;
    for (u32 j = 0; j < n; j++) {
        if (hit[j]) continue;
        const OskCombatCapsule *c = &caps[j];
        f32 dx = c->feet[0] - o[0], dy = c->feet[1] - o[1];
        f32 dist = sqrtf(dx * dx + dy * dy);
        f32 d = dist - c->radius;
        if (d > reach) continue;
        /* up and down as far as the others' blows reach (feet to feet; o is 80 over them): a skeever a few steps lower on a
         * stair bit the player and could not be struck. The original's test (TESV.exe 007e6960) has an angle to the side only */
        if ((o[2] + 96.f < c->feet[2] || o[2] - 96.f > c->feet[2] + c->height) && fabsf(o[2] - 80.f - c->feet[2]) > 160.f) continue;
        /* angular test against the capsule's silhouette: widen by asin(radius / distance) */
        f32 widen = dist > c->radius ? asinf(c->radius / dist) : 3.14159265f;
        if (fabsf(wrap_pi(atan2f(dx, dy) - heading)) > half_angle + widen) continue;
        hit[j] = 1;
        count++;
    }
    return count;
}

u32 osk_combat_arc_hits_3d(const f32 o[3], f32 heading, f32 pitch, f32 reach, f32 yaw_half_angle,
                           f32 pitch_half_angle, const OskCombatCapsule *caps, u32 n, u8 *hit) {
    if (!o || !caps || !hit || !isfinite(heading) || !isfinite(pitch)) return 0;
    const f32 ph = pitch_half_angle > 0.f ? pitch_half_angle : 0.45f;
    const f32 aim_lo = pitch - ph, aim_hi = pitch + ph;
    u32 count = 0;
    for (u32 j = 0; j < n; j++) {
        if (hit[j]) continue;
        const OskCombatCapsule *c = &caps[j];
        f32 dx = c->feet[0] - o[0], dy = c->feet[1] - o[1];
        f32 dist_xy = sqrtf(dx * dx + dy * dy);
        f32 z_lo = c->feet[2] + c->radius;
        f32 z_hi = c->feet[2] + (c->height > 2.f * c->radius ? c->height - c->radius : c->radius);
        f32 cz = clampf(o[2], z_lo, z_hi);
        f32 dz = cz - o[2];
        f32 dist_3d = sqrtf(dx * dx + dy * dy + dz * dz) - c->radius;
        if (dist_3d > reach) continue;
        /* Horizontal yaw cone (widened by capsule silhouette) */
        f32 widen = dist_xy > c->radius ? asinf(c->radius / dist_xy) : 3.14159265f;
        if (fabsf(wrap_pi(atan2f(dx, dy) - heading)) > yaw_half_angle + widen) continue;
        /* Vertical pitch cone against capsule vertical span [feet.z, feet.z + height] */
        if (dist_xy > c->radius) {
            f32 d_eff = dist_xy - c->radius;
            f32 cap_lo = atan2f(c->feet[2] - o[2], d_eff);
            f32 cap_hi = atan2f(c->feet[2] + c->height - o[2], d_eff);
            if (aim_hi < cap_lo || aim_lo > cap_hi) continue;
        } else {
            /* Directly above/below: require pitch to roughly point toward capsule if outside vertical span */
            if (o[2] > c->feet[2] + c->height && aim_lo > 0.f) continue;
            if (o[2] < c->feet[2] && aim_hi < 0.f) continue;
        }
        hit[j] = 1;
        count++;
    }
    return count;
}

/* ------------------------------------------------------------------ registry */
static OskCombatant s_cbt[OSK_COMBATANTS_MAX];
#define CBT_HASH_CAP 256u /* power of two >= 4 * OSK_COMBATANTS_MAX; 0 = empty, else slot + 1 */
static u8 s_cbt_hash[CBT_HASH_CAP];

static inline u32 cbt_hash(u32 ref) { return (ref * 2654435761u) >> 24; }

static void cbt_hash_rebuild(void) {
    memset(s_cbt_hash, 0, sizeof s_cbt_hash);
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) {
        if (!s_cbt[i].ref_id) continue;
        u32 h = cbt_hash(s_cbt[i].ref_id);
        while (s_cbt_hash[h]) h = (h + 1u) & (CBT_HASH_CAP - 1u);
        s_cbt_hash[h] = (u8)(i + 1u);
    }
}

int osk_combat_threat(OskCombatant *c, f32 dist, int notices, int loud, int (*sees)(void *user), void *user, f32 dt) {
    const f32 warn = (f32)c->ring[0], mid = (f32)c->ring[1], near = (f32)c->ring[2], strikes = mid > near ? mid : near;
    if (dist > (warn > strikes ? warn : strikes) || (!c->threatens && !notices)) return c->threatens = c->threats = 0, OSK_THREAT_NONE;
    if (!c->threatens) c->threatens = 1, c->threats = 0, c->threat_t = OSK_THREAT_S; /* (the first comes at once) */
    c->threat_t += dt;
    if (dist < near || (loud && dist < strikes) || (c->threat_t > OSK_THREAT_S && c->threats > 2)) return c->threatens = c->threats = 0, OSK_THREAT_ATTACKS;
    if (c->threat_t <= OSK_THREAT_S || !notices || (sees && !sees(user))) return OSK_THREAT_WAITS;
    c->threat_t = 0.f;
    if (dist < mid) c->threats++;
    return OSK_THREAT_NOW;
}
void osk_combatants_reset(void) {
    memset(s_cbt, 0, sizeof s_cbt);
    memset(s_cbt_hash, 0, sizeof s_cbt_hash);
}

static u32 s_tick; /* osk_combatants_update calls */

OskCombatant *osk_combatant_get(u32 ref) {
    if (!ref) return NULL;
    u32 h = cbt_hash(ref);
    for (; s_cbt_hash[h]; h = (h + 1u) & (CBT_HASH_CAP - 1u)) {
        OskCombatant *c = &s_cbt[s_cbt_hash[h] - 1u];
        if (c->ref_id == ref) return c;
    }
    return NULL;
}

f32 osk_combat_arm_score(f32 damage, f32 skill, f32 speed, f32 style_mult, int bow, const OskCombatGmst *g) {
    const f32 dps = (bow ? 0.2f : 1.f) * speed * damage * osk_combat_skill_factor(skill, 1, g); /* fCombatDPSBowSpeedMult, fCombatDPSMeleeSpeedMult */
    return dps * style_mult * (bow ? 2.f : 1.f); /* fCombatInventoryRangedScoreMult: what reaches farther than fCombatRangedDistance */
}
int osk_combat_arm_pick(const f32 score[2], f32 blade_reach, f32 radii, f32 dist, int bow) {
    f32 blade_s = score[0], bow_s = score[1];
    const f32 far = blade_reach + 256.f + radii;                        /* fCombatInventoryMeleeEquipRange */
    if (dist > far + (bow ? 0.f : 384.f)) blade_s *= far * 0.1f / dist; /* fCombatInventoryMaxRangeEquippedBonus, .._MaxRangeScoreMult */
    if (dist < 256.f + radii + (bow ? 0.f : 256.f)) bow_s *= 0.1f;      /* fCombatRangedMinimumRange, fCombatInventoryMinRangeUnequippedBonus, .._MinRangeScoreMult */
    if (bow) bow_s += 0.1f; else blade_s += 0.1f;                       /* fCombatInventoryEquippedScoreBonus */
    return bow_s > blade_s;
}
f32 osk_combat_strength(f32 damage, f32 health, f32 armor_reduction) {
    if (damage <= 0.f || health <= 0.f) return 0.f;
    return damage * health / (1.f - (armor_reduction < 0.f ? 0.f : armor_reduction > 0.99f ? 0.99f : armor_reduction));
}
f32 osk_combat_nerve(int confidence, f32 nerve, const OskNerveGmst *g) {
    f32 c = (f32)confidence + (confidence > 0 && confidence < 4 ? nerve : 0.f);
    c = c < 0.f ? 0.f : c > 4.f ? 4.f : c;
    const int lo = (int)c, hi = lo < 4 ? lo + 1 : 4;
    return g->confidence[lo] + (g->confidence[hi] - g->confidence[lo]) * (c - (f32)lo);
}
int osk_combat_flees(int confidence, f32 nerve, f32 own, f32 theirs, f32 hurt_ago, const OskNerveGmst *g) {
    const f32 ratio = hurt_ago < OSK_THREAT_HURT_S && own > 0.f && theirs > 0.f ? own / theirs : 100.f;
    return ratio < osk_combat_nerve(confidence, nerve, g);
}

int osk_combat_stands_off(const OskCombatStand *s) {
    if (s->spell <= 0.f || s->spell_range <= 1024.f) return 0; /* fCombatRangedDistance: a short stream is no reason to stay away */
    if (s->both ? s->blade < 0.1f * s->spell : s->blade <= s->spell) return 1; /* fCombatInventoryEquipmentMinScoreMult: the spell alone */
    if (s->dist < s->foe_range + 512.f) return 0;                              /* fmodifiedTargetAttackRange */
    const f32 x = s->defensive - s->offensive, much = x > 0.f ? 2.f + 0.5f * x : 1.5f + 0.5f * (x + 1.f); /* fCombatInventoryDesiredRangeScoreMultMin, Mid, Max */
    return s->blade + (s->both ? s->spell : 0.f) <= much * s->spell;
}
/* TESV.exe 0x6e2740: a blow is remembered for fFriendHitTimer (10 s), those within fFriendMinimumLastHitTime (0.5 s) of the
 * last are one with it; allowed are iFriendHitCombatAllowed (Skyrim.esm: 4), iFriendHitNonCombatAllowed (0),
 * iAllyHitCombatAllowed (1000 and more: any number, and those before are forgotten), iAllyHitNonCombatAllowed (3). */
int osk_combat_slips(const OskCombatant *c, f32 now) {
    int n = 0;
    for (u32 i = 0; i < c->slip_n; i++) n += now - c->slips[i] <= 10.f && c->slips[i] <= now;
    return n;
}
int osk_combat_slip(OskCombatant *c, int kind, int fighting, f32 now) {
    const int allowed = kind == 2 ? 1000 : kind == 3 ? (fighting ? 1000 : 3) : (fighting ? 4 : 0);
    if (allowed < 1) return 0;
    if (allowed >= 1000) c->slip_n = 0;
    u32 n = 0;
    for (u32 i = 0; i < c->slip_n; i++)
        if (now - c->slips[i] <= 10.f && c->slips[i] <= now) c->slips[n++] = c->slips[i];
    if (!n || now - c->slips[n - 1] >= 0.5f) {
        if (n == OSK_SLIPS_MAX) memmove(c->slips, c->slips + 1, --n * sizeof c->slips[0]);
        c->slips[n++] = now;
    }
    c->slip_n = (u8)n;
    return (int)n <= allowed;
}
OskCombatant *osk_combatant_add(u32 ref) {
    OskCombatant *c = osk_combatant_get(ref);
    if (!ref) return NULL;
    if (c) {
        c->seen = s_tick;
        return c;
    }
    int pick = -1;
    for (u32 i = 0; i < OSK_COMBATANTS_MAX && pick < 0; i++)
        if (!s_cbt[i].ref_id) pick = (int)i;
    int evicted = 0;
    /* full: the one not seen for longest among the bystanders gone from this tick, then among all gone, then the bystanders, then all.
     * (Evicting by last hit alone threw out actors standing here and registered them again every frame.) */
    for (int pass = 0; pass < 4 && pick < 0; pass++) {
        u32 best = 0;
        for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) {
            const OskCombatant *e = &s_cbt[i];
            const u32 age = s_tick - e->seen;
            if (pass < 2 && age < 2) continue;
            if (pass != 1 && pass != 3 && (e->flags & (OSK_CBT_F_HOSTILE | OSK_CBT_F_IN_COMBAT))) continue;
            if (pick < 0 || age > best) { best = age; pick = (int)i; evicted = 1; }
        }
    }
    c = &s_cbt[pick];
    memset(c, 0, sizeof *c);
    c->ref_id = ref;
    c->last_hit_t = c->anger_t = 1e9f;
    c->seen = s_tick;
    if (evicted) {
        cbt_hash_rebuild();
    } else {
        u32 h = cbt_hash(ref);
        while (s_cbt_hash[h]) h = (h + 1u) & (CBT_HASH_CAP - 1u);
        s_cbt_hash[h] = (u8)(pick + 1);
    }
    return c;
}

void osk_combatant_touch(OskCombatant *c) {
    if (c) c->seen = s_tick;
}

int osk_combat_on_compass(OskCombatant *c, int his, int notices) {
    const int dead = (c->flags & OSK_CBT_F_DEAD) != 0, enemy = (c->flags & OSK_CBT_F_HOSTILE) != 0;
    if (dead || !c->foe || !enemy) c->known = 0;
    else if (notices) c->known = 1;
    return !dead && ((c->flags & OSK_CBT_F_IN_COMBAT) || (c->foe && (his || c->known)));
}

int osk_combat_lost(OskCombatant *c, int notices, f32 dist, const f32 player[3], f32 dt) { /* TESV.exe FUN_007b7960, FUN_007b77a0 */
    c->far_t = dist > OSK_LOST_FAR ? c->far_t + dt : 0.f;
    if (notices) {
        c->lost_t = 0.f;
        memcpy(c->last_seen, player, sizeof c->last_seen);
    } else c->lost_t += dt;
    if (c->far_t >= OSK_LOST_FAR_S || c->lost_t >= OSK_LOST_AFTER_S + OSK_LOST_SEARCH_S) {
        c->lost_t = c->far_t = 0.f;
        return OSK_LOST_GIVES_UP;
    }
    return c->lost_t >= OSK_LOST_AFTER_S ? OSK_LOST_SEARCHES : OSK_LOST_FIGHTS;
}

int osk_combat_area(OskCombatant *c, const f32 self[3], const f32 target[3], f32 heading, f32 view_cone) { /* TESV.exe CombatAreaStandard FUN_007ac250, FUN_007acfc0 */
    const f32 dx = self[0] - target[0], dy = self[1] - target[1], dz = self[2] - target[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
    int here = !c->area_on || c->last_hit_t < 1.f;
    if (!here) {
        const f32 off = fabsf(remainderf(atan2f(dx, dy) - heading, 6.2831853f)), half = view_cone * 0.5f * 0.01745329f;
        here = off < half && dist < OSK_AREA_VIEW_FAR + (OSK_AREA_VIEW_NEAR - OSK_AREA_VIEW_FAR) * off / half;
    }
    if (here) memcpy(c->area, self, sizeof c->area), c->area_on = 1, c->area_back = 0;
    const f32 radius = c->last_hit_t < OSK_AREA_STRUCK_S ? OSK_AREA_STRUCK_RADIUS : OSK_AREA_RADIUS;
    f32 s2 = 0.f, t2 = 0.f;
    for (int k = 0; k < 3; k++) s2 += (self[k] - c->area[k]) * (self[k] - c->area[k]), t2 += (target[k] - c->area[k]) * (target[k] - c->area[k]);
    const f32 in = radius - 256.f;
    if (t2 < radius * radius) return c->area_back = 0, OSK_AREA_FREE;
    if (s2 >= radius * radius) c->area_back = 1;
    else if (s2 < in * in) c->area_back = 0;
    return c->area_back ? OSK_AREA_BACK : s2 >= in * in ? OSK_AREA_HOLDS : OSK_AREA_FREE;
}

int osk_combat_hold(const f32 center[3], f32 radius, const f32 self[3], const f32 target[3], u8 *back) { /* TESV.exe CombatAreaHoldPosition, FUN_007abb20 */
    f32 s2 = 0.f, t2 = 0.f;
    for (int k = 0; k < 3; k++) s2 += (self[k] - center[k]) * (self[k] - center[k]), t2 += (target[k] - center[k]) * (target[k] - center[k]);
    const f32 in = radius - 64.f, edge = radius - 32.f; /* (stops short of the edge it may not cross) */
    if (s2 >= radius * radius) *back = 1;
    else if (s2 < in * in) *back = 0;
    if (t2 < radius * radius && !*back) return OSK_AREA_FREE;
    return *back ? OSK_AREA_BACK : s2 >= edge * edge ? OSK_AREA_HOLDS : OSK_AREA_FREE;
}

static int has_part(const char *e, const char *part) {
    for (; *e; e++) {
        const char *a = e, *b = part;
        while (*b && (*a == *b || (*a >= 'A' && *a <= 'Z' && *a + 32 == *b))) a++, b++;
        if (!*b) return 1;
    }
    return 0;
}
void osk_combat_attack_add(OskAttackList *l, const char *e, u32 flags, const OskAttack *atk, int held) {
    if (!l || !e || !atk || l->n >= OSK_ATTACKS_MAX || !(atk->chance > 0.f) || !(atk->damage > 0.f)) return;
    if (has_part(e, "_mc_") || has_part(e, "sprint") || has_part(e, "backward") ||
        (held != OSK_HELD_ANY && (has_part(e, "dualwield") || (has_part(e, "lefthand") && !has_part(e, "h2h"))))) return;
    const int kind = flags & 2u ? OSK_ATTACK_BASH : flags & 4u ? OSK_ATTACK_POWER : OSK_ATTACK_LIGHT;
    if (kind != OSK_ATTACK_BASH && held != OSK_HELD_ANY) { /* (a hand's own attack has its name in it) */
        const int h2h = has_part(e, "h2h"), one = has_part(e, "1hm"), two = has_part(e, "2hm"), gs = has_part(e, "startgs");
        if (h2h ? held != OSK_HELD_FISTS : one ? held != OSK_HELD_1H : two ? held != OSK_HELD_2H : gs ? held != OSK_HELD_GREATSWORD : 0) return;
    }
    OskAttack *a = &l->a[l->n++];
    *a = *atk;
    a->kind = (u8)kind, a->event = osk_attack_event_id(e), a->ready_at = 0.f;
    if (!(a->stagger > 0.f)) a->stagger = 0.f;
    l->now = OSK_ATTACKS_MAX;
}
static f32 rnd01(u32 *s) {
    *s = *s ? *s * 1664525u + 1013904223u : 0x9E3779B9u;
    return (f32)(*s >> 8) * (1.f / 16777216.f);
}
f32 osk_combat_attack_off(const OskAttack *a, f32 angle) {
    const f32 d = fmodf(angle - a->angle, 360.f);
    return fabsf(d > 180.f ? d - 360.f : d < -180.f ? d + 360.f : d);
}
int osk_combat_attack_pick(OskAttackList *l, const OskAttackMood *m, f32 now, u32 *rng) {
    f32 w[OSK_ATTACKS_MAX], draw[OSK_ATTACKS_MAX], normal = 0.f, heavy = 0.f, sum = 0.f;
    l->now = OSK_ATTACKS_MAX;
    for (u32 i = 0; i < l->n; i++) {
        const OskAttack *a = &l->a[i];
        const int power = a->kind == OSK_ATTACK_POWER;
        w[i] = 0.f;
        if (m->out >> i & 1u) continue;
        if (a->kind == OSK_ATTACK_BASH || a->ready_at > now || (power && m->tired && a->stamina > 0.f)) continue;
        w[i] = a->chance * (m->target_staggered ? (power ? m->power_staggered : m->staggered) : power && m->target_blocking ? m->power_blocking : 1.f);
        if (!(w[i] > 0.f)) w[i] = 0.f;
        /* Balance the number of available animations BEFORE applying
         * style multipliers. A blocking target should not make all NPCs
         * with multiple power directions equally likely to use them. */
        if (w[i] > 0.f) {
            if (power) heavy += a->chance;
            else normal += a->chance;
        }
    }
    /* Power directions share a draw budget. Do not turn four animation choices into
     * four votes against one normal swing. Keep each record's acceptance probability
     * and relative weight. If no light can reach, keep the actor's legal attacks. */
    f32 scale = 1.f;
    if (normal > 0.f && heavy > 0.f) {
        const f32 budget = normal * (m->target_blocking || m->target_staggered ? 1.f : 0.5f);
        scale = fminf(1.f, budget / heavy);
    }
    for (u32 i = 0; i < l->n; i++) {
        draw[i] = w[i] * (l->a[i].kind == OSK_ATTACK_POWER ? scale : 1.f);
        sum += draw[i];
    }
    while (sum > 1e-4f) {
        f32 r = rnd01(rng) * sum;
        int k = -1;
        for (u32 i = 0; i < l->n; i++) {
            if (!(draw[i] > 0.f)) continue;
            k = (int)i;
            if ((r -= draw[i]) < 0.f) break;
        }
        if (k < 0) break;
        if (rnd01(rng) <= w[k]) {
            l->a[k].ready_at = now + l->a[k].rest;
            /* Share recovery across directions in mixed movesets. Use existing
             * ATKD timers so that longer rests and legacy actor layouts survive. */
            if (l->a[k].kind == OSK_ATTACK_POWER) {
                int mixed = 0;
                for (u32 j = 0; j < l->n; j++)
                    if (l->a[j].kind == OSK_ATTACK_LIGHT) { mixed = 1; break; }
                if (mixed) {
                    for (u32 j = 0; j < l->n; j++)
                        if (l->a[j].kind == OSK_ATTACK_POWER)
                            l->a[j].ready_at = fmaxf(l->a[j].ready_at, now + 2.5f);
                }
            }
            l->now = (u8)k;
            return k;
        }
        sum -= draw[k], draw[k] = 0.f;
    }
    return -1;
}
const OskAttack *osk_combat_attack_of(const OskAttackList *l, int kind, u32 *rng) {
    static const OskAttack none[3] = {{1.f, 1.f, 0.f, 1.f, 0.f, 0.f, 0.f, 35.f, 0u, 0u, OSK_ATTACK_LIGHT}, {1.f, 1.5f, 0.5f, 1.f, 0.f, 0.f, 0.f, 35.f, 0u, 0u, OSK_ATTACK_POWER},
                                      {1.f, OSK_BASH_DAMAGE, OSK_BASH_STAGGER, 1.f, 0.f, 0.f, 0.f, 35.f, 0u, 0u, OSK_ATTACK_BASH}};
    f32 sum = 0.f;
    if (l->now < l->n && l->a[l->now].kind == kind) return &l->a[l->now];
    for (u32 i = 0; i < l->n; i++) if (l->a[i].kind == kind) sum += l->a[i].chance;
    f32 r = sum > 0.f ? rnd01(rng) * sum : 0.f;
    const OskAttack *last = &none[kind];
    for (u32 i = 0; i < l->n; i++) {
        if (l->a[i].kind != kind) continue;
        last = &l->a[i];
        if ((r -= l->a[i].chance) < 0.f) break;
    }
    return last;
}

void osk_combatant_apply_hit_stagger(OskCombatant *c, const OskHitResult *r) {
    if (!c || !r || !r->stagger) return;
    f32 dur = r->stagger_mag > 0.f ? r->stagger_mag : 0.8f;
    if (dur > c->stagger_t) c->stagger_t = dur;
}

void osk_combatant_apply_bleed(OskCombatant *c, f32 dps, f32 duration) {
    if (!c || !(dps > 0.f) || !(duration > 0.f)) return;
    dps = clampf(dps, 0.f, MAX_DAMAGE), duration = clampf(duration, 0.f, MAX_DAMAGE);
    if (dps >= c->bleed_dps) c->bleed_dps = dps;
    if (duration > c->bleed_t) c->bleed_t = duration;
}

void osk_combatants_update(f32 dt, const OskCombatGmst *g) {
    if (!(dt > 0.f) || !isfinite(dt)) dt = 0.f;
    s_tick++;
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) {
        OskCombatant *c = &s_cbt[i];
        if (!c->ref_id) continue;
        if (c->stagger_t > 0.f) {
            c->stagger_t -= dt;
            if (c->stagger_t < 0.f) c->stagger_t = 0.f;
        }
        if (c->paralyze_t > 0.f) {
            c->paralyze_t -= dt;
            if (c->paralyze_t < 0.f) c->paralyze_t = 0.f;
        }
        if (c->last_hit_t < 1e8f) c->last_hit_t += dt;
        if (c->anger_t < 1e8f) c->anger_t += dt;
        if (c->flags & OSK_CBT_F_DEAD) continue;
        if (c->bleed_t > 0.f && c->bleed_dps > 0.f && dt > 0.f) {
            f32 bt = dt < c->bleed_t ? dt : c->bleed_t;
            c->bleed_t -= bt;
            if (c->bleed_t <= 0.f) { c->bleed_t = 0.f; c->bleed_dps = 0.f; }
            if (osk_av_damage(&c->av, OSK_AV_HEALTH, c->bleed_dps * bt, g)) {
                if (c->flags & OSK_CBT_F_ESSENTIAL) c->av.cur[OSK_AV_HEALTH] = 1.f;
                else c->flags |= OSK_CBT_F_DEAD;
            }
            if (c->flags & OSK_CBT_F_DEAD) continue;
        }
        if ((c->flags & OSK_CBT_F_IN_COMBAT) && c->last_hit_t > 20.f && !(c->flags & OSK_CBT_F_HOSTILE))
            c->flags &= ~OSK_CBT_F_IN_COMBAT;
        /* TESV.exe: the combat rates while the actor IS in combat (not for a while after a blow) */
        c->av.essential = (u8)(((c->flags & (OSK_CBT_F_ESSENTIAL | OSK_CBT_F_PROTECTED)) != 0) | ((c->flags & OSK_CBT_F_UNHURT) ? 2 : 0) | ((c->flags & OSK_CBT_F_HELD) ? 4 : 0));
        osk_av_regen(&c->av, (c->flags & OSK_CBT_F_IN_COMBAT) || c->foe, dt, g);
    }
}

u32 osk_combatants_count(void) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_COMBATANTS_MAX; i++) n += s_cbt[i].ref_id != 0;
    return n;
}

OskCombatant *osk_combatant_at(u32 i) { return i < OSK_COMBATANTS_MAX && s_cbt[i].ref_id ? &s_cbt[i] : NULL; }

/* ------------------------------------------------------------------ body part hit zones */
void osk_combat_bptd_default(OskBodyPartData *b) {
    memset(b, 0, sizeof *b);
    for (int i = 0; i < OSK_ZONE_COUNT; i++) b->damage_mult[i] = 1.f; /* Skyrim.esm: every BPND damage mult is 1.0 */
    b->head_frac = 0.84f; /* [ASSUMED] the human head / hips on the actor capsule */
    b->hip_frac = 0.45f;
}

OskHitZone osk_combat_hitzone_at(const OskBodyPartData *b, const OskCombatCapsule *c, const f32 p[3]) {
    if (!c || !p || !(c->height > 0.f)) return OSK_ZONE_NONE;
    const f32 hf = b && b->head_frac > 0.f ? b->head_frac : 0.84f, lf = b && b->hip_frac > 0.f ? b->hip_frac : 0.45f;
    const f32 z = (p[2] - c->feet[2]) / c->height;
    if (z < -0.2f || z > 1.2f) return OSK_ZONE_NONE;
    if (z >= hf) return OSK_ZONE_HEAD;
    return z < lf ? OSK_ZONE_LIMB : OSK_ZONE_TORSO;
}

void osk_combat_apply_hitzone(OskHit *h, const OskBodyPartData *b, OskHitZone zone) {
    if (!h) return;
    const int z = zone > OSK_ZONE_NONE && zone < OSK_ZONE_COUNT ? (int)zone : OSK_ZONE_NONE;
    h->hitzone = (u8)z;
    h->hitzone_mult = z && b ? b->damage_mult[z] : 0.f;
}

int osk_combat_would_kill(const OskHit *hit, const OskDefense *def, const OskActorValues *t, const OskCombatGmst *g,
                          OskHitResult *out) {
    OskHitResult r;
    memset(&r, 0, sizeof r);
    if (hit && t && g) {
        OskActorValues v = *t;
        const u32 rng = s_cbt_rng;
        r = osk_combat_resolve(hit, def, &v, g);
        s_cbt_rng = rng;
    }
    if (out) *out = r;
    return r.killed;
}

/* ------------------------------------------------------------------ brawls */
static int is_player_ref(u32 ref) { return ref == 0u || ref == 0x14u; }

int osk_combat_brawl_start(OskBrawl *b, u32 opponent) {
    if (!b || is_player_ref(opponent) || b->state == OSK_BRAWL_ACTIVE) return 0;
    memset(b, 0, sizeof *b);
    b->opponent = opponent;
    b->state = OSK_BRAWL_ACTIVE;
    return 1;
}

OskBrawlState osk_combat_brawl_check(OskBrawl *b, u32 attacker, u32 victim, int how, OskActorValues *v, OskHitResult *r) {
    if (!osk_combat_brawl_active(b)) return b ? (OskBrawlState)b->state : OSK_BRAWL_NONE;
    const int ap = is_player_ref(attacker), vp = is_player_ref(victim);
    const int ao = attacker == b->opponent, vo = victim == b->opponent;
    if (!vp && !vo) return OSK_BRAWL_ACTIVE; /* somebody else's fight */
    if (!((ap && vo) || (ao && vp))) {       /* a third party strikes one of the two: the brawl is off */
        b->state = OSK_BRAWL_ABORTED;
        return OSK_BRAWL_ABORTED;
    }
    if (how != OSK_BRAWL_HIT_FISTS) { /* steel or magic: the rules are broken, whatever the damage */
        b->state = OSK_BRAWL_FORFEIT;
        b->by_player = (u8)ap;
        return OSK_BRAWL_FORFEIT;
    }
    if (v) {
        const f32 floor_h = fmaxf(1.f, v->base[OSK_AV_HEALTH] * OSK_BRAWL_YIELD_FRAC);
        if (v->cur[OSK_AV_HEALTH] <= floor_h) {
            v->cur[OSK_AV_HEALTH] = floor_h;
            if (r) r->killed = 0;
            b->state = vo ? OSK_BRAWL_WON : OSK_BRAWL_LOST;
        }
    }
    return (OskBrawlState)b->state;
}

OskBrawlState osk_combat_brawl_update(OskBrawl *b, f32 dt, f32 dist) {
    if (!osk_combat_brawl_active(b)) return b ? (OskBrawlState)b->state : OSK_BRAWL_NONE;
    b->t += dt > 0.f && isfinite(dt) ? dt : 0.f;
    if (dist > OSK_BRAWL_LEAVE_DIST) b->state = OSK_BRAWL_ABORTED;
    return (OskBrawlState)b->state;
}

OskBrawlResult osk_combat_brawl_end(OskBrawl *b, OskActorValues *player, OskActorValues *opponent) {
    OskBrawlResult r;
    memset(&r, 0, sizeof r);
    if (!b || b->state == OSK_BRAWL_NONE) return r;
    if (b->state == OSK_BRAWL_ACTIVE) b->state = OSK_BRAWL_ABORTED;
    r.state = b->state;
    r.player_won = b->state == OSK_BRAWL_WON;
    r.report_assault = b->state == OSK_BRAWL_FORFEIT && b->by_player;
    r.opponent_hostile = b->state == OSK_BRAWL_FORFEIT;
    if (b->state != OSK_BRAWL_FORFEIT) { /* both get up again */
        OskActorValues *const two[2] = {player, opponent};
        for (int i = 0; i < 2; i++) {
            if (!two[i]) continue;
            const f32 floor_h = fmaxf(1.f, two[i]->base[OSK_AV_HEALTH] * OSK_BRAWL_YIELD_FRAC);
            if (two[i]->cur[OSK_AV_HEALTH] < floor_h) two[i]->cur[OSK_AV_HEALTH] = floor_h;
        }
    }
    memset(b, 0, sizeof *b);
    return r;
}

