/* engine/game/combat_perks: see combat_perks.h. The order of the entry points is that of TESV.exe's hit data. */
#include "game/combat_perks.h"

#include "game/rec_lookup.h"
#include "game/stealth.h"

static f32 at_least_0(f32 v) { return v > 0.f ? v : 0.f; }

f32 osk_cperk_weapon_damage(const OskPerkOwner *a, u32 weapon, u32 target, int power, f32 v) {
    if (!a) return v;
    if (power) v = osk_perk_value3(a, OSK_EP_MOD_POWER_ATTACK_DAMAGE, weapon, target, v);
    return osk_perk_value3(a, OSK_EP_CALCULATE_WEAPON_DAMAGE, weapon, target, v);
}

f32 osk_cperk_attack_damage(const OskBlow *b, f32 v) {
    if (b->attacker) v = osk_perk_value3(b->attacker, OSK_EP_MOD_ATTACK_DAMAGE, b->weapon, b->target_ref, v);
    if (b->target) v = osk_perk_value3(b->target, OSK_EP_MOD_INCOMING_DAMAGE, b->attacker_ref, b->weapon, v);
    return v;
}

f32 osk_cperk_crit_chance(const OskBlow *b, f32 v) {
    v *= b->crit_chance_mult; /* (0x59a410: of his own chance only; an iron sword's is 0, and Bladesman works with it all the same) */
    if (b->attacker) v = osk_perk_value3(b->attacker, OSK_EP_CALCULATE_MY_CRITICAL_HIT_CHANCE, b->weapon, b->target_ref, v);
    if (b->target) v = osk_perk_value3(b->target, OSK_EP_MODIFY_ENEMY_CRITICAL_HIT_CHANCE, b->weapon, b->attacker_ref, v);
    return v > 0.f ? (v < 100.f ? v * 0.01f : 1.f) : 0.f;
}

f32 osk_cperk_crit_damage(const OskBlow *b, f32 v) {
    if (b->attacker) v = osk_perk_value3(b->attacker, OSK_EP_CALCULATE_MY_CRITICAL_HIT_DAMAGE, b->weapon, b->target_ref, v);
    return at_least_0(v);
}

f32 osk_cperk_bash_damage(const OskPerkOwner *a, u32 target, f32 v) {
    return a ? osk_perk_value2(a, OSK_EP_MOD_BASHING_DAMAGE, target, v) : v;
}

f32 osk_cperk_power_attack_cost(const OskPerkOwner *a, u32 weapon, f32 weight, f32 attack_mult, const OskCombatGmst *g) {
    f32 v = osk_combat_power_attack_cost(weight, g);
    if (a) v = osk_perk_value2(a, OSK_EP_MOD_POWER_ATTACK_STAMINA, weapon, v);
    return at_least_0(v * (attack_mult > 0.f ? attack_mult : 1.f));
}

f32 osk_cperk_stagger(const OskBlow *b, f32 v) {
    if (b->attacker) v = osk_perk_value2(b->attacker, OSK_EP_MOD_TARGET_STAGGER, b->target_ref, v);
    if (b->target) v = osk_perk_value2(b->target, OSK_EP_MOD_INCOMING_STAGGER, b->attacker_ref, v);
    return at_least_0(v);
}

f32 osk_cperk_armor_fraction(const OskBlow *b) {
    const f32 v = b->attacker ? osk_perk_value3(b->attacker, OSK_EP_MOD_TARGET_DAMAGE_RESISTANCE, b->weapon, b->target_ref, 1.f) : 1.f;
    return v < 0.f ? 0.f : v > 1.f ? 1.f : v;
}

f32 osk_cperk_block_fraction(const OskPerkOwner *o, f32 v, const OskCombatGmst *g) {
    const f32 cap = g->player_max_resistance * 0.01f;
    if (o) v = osk_perk_value1(o, OSK_EP_MOD_PERCENT_BLOCKED, v);
    return v > cap ? cap : at_least_0(v);
}

f32 osk_cperk_fall_damage(const OskPerkOwner *o, f32 v) {
    return at_least_0(o && v > 0.f ? osk_perk_value1(o, OSK_EP_MODIFY_FALLING_DAMAGE, v) : v);
}

f32 osk_cperk_armor_rating(const OskPerkOwner *o, u32 armor, f32 v) {
    return at_least_0(o ? osk_perk_value2(o, OSK_EP_MODIFY_ARMOR_RATING, armor, v) : v);
}

f32 osk_cperk_limb_damage(const OskBlow *b, f32 v) { /* 0x6e4c78 */
    return at_least_0(b->target ? osk_perk_value3(b->target, OSK_EP_ADJUST_LIMB_DAMAGE, b->attacker_ref, b->weapon, v) : v);
}
int osk_cperk_should_attack(const OskPerkOwner *o, u32 target, int would) { /* 0x6d020a */
    return (o ? osk_perk_value2(o, OSK_EP_GET_SHOULD_ATTACK, target, would ? 1.f : 0.f) : would ? 1.f : 0.f) != 0.f;
}
static f32 percent(f32 v) { return v >= 100.f ? 1.f : at_least_0(v) * 0.01f; }
f32 osk_cperk_deflect_chance(const OskPerkOwner *o) { /* 0x78c2ff */
    return o ? percent(osk_perk_value1(o, OSK_EP_MOD_SHIELD_DEFLECT_ARROW_CHANCE, 0.f)) : 0.f;
}
int osk_cperk_sweeps(const OskPerkOwner *o, u32 weapon) { /* 0x6e775c */
    return o && osk_perk_value2(o, OSK_EP_SET_SWEEP_ATTACK, weapon, 0.f) != 0.f;
}
f32 osk_cperk_bow_zoom(const OskPerkOwner *o, u32 weapon) { /* 0x74f365, 0x782b92: without an entry there is no zoom */
    return o ? at_least_0(osk_perk_value2(o, OSK_EP_MODIFY_BOW_ZOOM, weapon, 0.f)) : 0.f;
}
f32 osk_cperk_bow_zoom_drain(const OskPerkOwner *o, u32 weapon) { /* 0x74ef80 */
    static OskRecGmstCache c;
    const f32 v = osk_rec_gmst_f32_cached(&c, "fBowZoomStaminaDrainMult", 0.f);
    return at_least_0(o ? osk_perk_value2(o, OSK_EP_MOD_POWER_ATTACK_STAMINA, weapon, v) : v);
}
f32 osk_cperk_arrow_recovery(const OskPerkOwner *o) { /* 0x799cce */
    static OskRecGmstCache c;
    const f32 v = osk_rec_gmst_f32_cached(&c, "iArrowInventoryChance", 33.f);
    return percent(o ? osk_perk_value1(o, OSK_EP_MODIFY_RECOVER_ARROW_CHANCE, v) : v);
}

static u32 spell3(const OskPerkOwner *o, int ep, u32 a, u32 b) {
    const u32 args[3] = {o ? o->ref : 0u, a, b};
    return o ? osk_perk_spell(o, ep, args, 3) : 0u;
}
u32 osk_cperk_hit_spell(const OskBlow *b) { return spell3(b->attacker, OSK_EP_APPLY_COMBAT_HIT_SPELL, b->weapon, b->target_ref); } /* 0x6eccca, 0x78c41e */
u32 osk_cperk_bash_spell(const OskPerkOwner *o, u32 target) { /* 0x6e737a */
    const u32 args[2] = {o ? o->ref : 0u, target};
    return o ? osk_perk_spell(o, OSK_EP_APPLY_BASHING_SPELL, args, 2) : 0u;
}
u32 osk_cperk_reanimate_spell(const OskPerkOwner *o, u32 spell, u32 body) { return spell3(o, OSK_EP_APPLY_REANIMATE_SPELL, spell, body); } /* 0x6ecc37 */
u32 osk_cperk_swing_spell(const OskBlow *b) { return spell3(b->target, OSK_EP_APPLY_WEAPON_SWING_SPELL, b->attacker_ref, b->weapon); } /* 0x6e3de4 */
u32 osk_cperk_sneak_spell(const OskPerkOwner *o) { return o ? osk_perk_spell(o, OSK_EP_APPLY_SNEAKING_SPELL, &o->ref, 1) : 0u; } /* 0x6abb3d */

static f32 roll01(f32 given) { /* (0, 1]; `given` when the hit brings its own */
    static u32 s = 0x2545F491u;
    if (given > 0.f) return given;
    s ^= s << 13, s ^= s >> 17, s ^= s << 5;
    return (f32)((s & 0xFFFFFFu) + 1u) / 16777216.f;
}

void osk_cperk_prepare_hit(const OskBlow *b, OskHit *h, OskDefense *d, const OskCombatGmst *g) {
    if (!b || !h || !g) return;
    const int arrow = h->kind == OSK_HIT_ARROW;
    if (h->kind == OSK_HIT_MELEE || arrow || h->kind == OSK_HIT_BASH) {
        /* the entries see the blow's damage with skill and power attack in it; resolve() multiplies those in again */
        const f32 k = h->kind == OSK_HIT_BASH ? 1.f
                      : (h->unarmed ? 1.f : osk_combat_skill_factor(h->skill, h->npc_attacker, g)) *
                            (!h->power ? 1.f : h->power_mult > 0.f ? h->power_mult : 1.f + g->power_attack_bonus);
        f32 v = h->weapon_damage * k;
        if (h->kind == OSK_HIT_BASH) v = osk_cperk_bash_damage(b->attacker, b->target_ref, v);
        else v = osk_cperk_weapon_damage(b->attacker, b->weapon, b->target_ref, h->power, v);
        if (b->sneak_attack && h->kind != OSK_HIT_BASH)
            v *= osk_stealth_sneak_attack_mult_perks(b->attacker, b->weapon, b->target_ref, b->anim_type, arrow);
        v = osk_cperk_attack_damage(b, v);
        if (b->attack_damage_mult > 0.f) v *= b->attack_damage_mult;
        h->weapon_damage = k > 0.f ? at_least_0(v) / k : 0.f;
    }
    if (h->kind == OSK_HIT_MELEE || arrow) {
        h->crit_chance = osk_cperk_crit_chance(b, h->crit_chance * 100.f);
        h->crit_damage = osk_cperk_crit_damage(b, h->crit_damage);
        h->crit_mult = 1.f;
        h->crit_exact = 1;
        const f32 ignored = 1.f - osk_cperk_armor_fraction(b);
        if (ignored > h->armor_pen) h->armor_pen = ignored;
    }
    h->stagger = osk_cperk_stagger(b, h->stagger);
    if (d && d->blocking && d->shield && arrow && b->target) d->deflect_arrows = roll01(h->rng_roll) <= osk_cperk_deflect_chance(b->target);
    if (d && d->blocking && b->target) {
        const f32 wall = d->shield_wall_mult > 0.f ? d->shield_wall_mult : 1.f;
        const f32 item = d->shield ? (d->shield_base_ar > 0.f ? d->shield_base_ar : 20.f) : d->weapon_base_dmg > 0.f ? d->weapon_base_dmg : 7.f;
        const f32 f = osk_combat_block_fraction_ex(d->block_skill, d->shield, item, d->shield_bonus, wall, h->power, g);
        if (f > 0.f) d->shield_wall_mult = wall * osk_cperk_block_fraction(b->target, f, g) / f;
    }
}
