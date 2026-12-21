/* engine/game/play_perks: see play_perks.h. Addresses are the functions of TESV.exe 1.9.32 that ask each entry point. */
#include "game/play_perks.h"

#include "game/num.h"
#include "game/rec_lookup.h"

#include <math.h>
#include <string.h>

/* Settings: Skyrim.esm's value, or the executable's where the esm has none. */
enum {
    G_fLockpickSkillSweetSpotMult,
    G_fLockpickSkillSweetSpotBase,
    G_fLockpickBrokenPicksMult,
    G_iMaxPlayerRunes,
    G_fAlchemySkillFactor,
    G_fAlchemyIngredientInitMult,
    G_fEnchantingSkillFactor,
    G_fSmithingConditionFactor,
    G_iSoulLevelValuePetty,
    G_iSoulLevelValueLesser,
    G_iSoulLevelValueCommon,
    G_iSoulLevelValueGreater,
    G_iSoulLevelValueGrand,
    G_iGrandSoulActorLevel,
    G_iGreaterSoulActorLevel,
    G_iCommonSoulActorLevel,
    G_iLesserSoulActorLevel,
    G_COUNT
};
static f32 gs(u32 i) {
    static const struct { const char *name; f32 def; } k[G_COUNT] = {
        {"fLockpickSkillSweetSpotMult", 0.006f},
        {"fLockpickSkillSweetSpotBase", 0.82f},
        {"fLockpickBrokenPicksMult", 0.f},
        {"iMaxPlayerRunes", 1.f},
        {"fAlchemySkillFactor", 1.5f},
        {"fAlchemyIngredientInitMult", 4.f},
        {"fEnchantingSkillFactor", 1.25f},
        {"fSmithingConditionFactor", 0.5825f},
        {"iSoulLevelValuePetty", 250.f},
        {"iSoulLevelValueLesser", 500.f},
        {"iSoulLevelValueCommon", 1000.f},
        {"iSoulLevelValueGreater", 2000.f},
        {"iSoulLevelValueGrand", 3000.f},
        {"iGrandSoulActorLevel", 38.f},
        {"iGreaterSoulActorLevel", 28.f},
        {"iCommonSoulActorLevel", 16.f},
        {"iLesserSoulActorLevel", 4.f},
    };
    static OskRecGmstCache c[G_COUNT];
    return osk_rec_gmst_f32_cached(&c[i], k[i].name, k[i].def);
}

static f32 at_least_0(f32 v) { return v > 0.f ? v : 0.f; }
static f32 ask1(const OskPerkOwner *o, int ep, f32 v) { return o ? osk_perk_value1(o, ep, v) : v; }
static f32 ask2(const OskPerkOwner *o, int ep, u32 a, f32 v) { return o ? osk_perk_value2(o, ep, a, v) : v; }
static f32 ask3(const OskPerkOwner *o, int ep, u32 a, u32 b, f32 v) { return o ? osk_perk_value3(o, ep, a, b, v) : v; }
static u32 whole(f32 v) { return osk_u32_of(v + 0.5f); } /* rounded, as the counts are */
static f32 percent(f32 v) { return v >= 100.f ? 1.f : at_least_0(v) * 0.01f; }

/* ------------------------------------------------------------------ the body */
f32 osk_pperk_carry_weight(const OskPerkOwner *o, f32 v) { return at_least_0(ask1(o, OSK_EP_GET_MAX_CARRY_WEIGHT, v)); } /* 0x6a8610 */
f32 osk_pperk_armor_weight(const OskPerkOwner *o, u32 armor, f32 w) { return at_least_0(ask2(o, OSK_EP_MOD_ARMOR_WEIGHT, armor, w)); } /* 0x476211 */
f32 osk_pperk_regen_health(const OskPerkOwner *o, f32 v) { return at_least_0(ask1(o, OSK_EP_MODIFY_RECOVERED_HEALTH, v)); } /* 0x6df560 */
u32 osk_pperk_book_points(const OskPerkOwner *o) { return whole(ask1(o, OSK_EP_ADJUST_BOOK_SKILL_POINTS, 1.f)); } /* 0x4a3b70 */
f32 osk_pperk_skill_use(const OskPerkOwner *o, f32 xp) { return at_least_0(ask1(o, OSK_EP_MODIFY_SKILL_USE, xp)); } /* 0x76034c */
int osk_pperk_can_mount(const OskPerkOwner *o, u32 mount) { return ask2(o, OSK_EP_ALLOW_MOUNT_ACTOR, mount, 0.f) != 0.f; } /* 0x6e7dc9 */

static int same_text(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        const int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}
int osk_pperk_graph_variable(const OskPerkOwner *o, const char *name) { /* 0x6bc296 */
    if (!o || !name) return 0;
    const OskPerkActive *a[16];
    u32 n = osk_perk_collect(o, OSK_EP_SET_BOOLEAN_GRAPH_VARIABLE, &o->ref, 1, a, 16);
    if (n > 16) n = 16;
    for (u32 i = 0; i < n; i++) {
        char s[64];
        if (osk_rec_shared_str(a[i]->entry->label, s, sizeof s) && same_text(s, name)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ activation */
int osk_pperk_activation_blocked(const OskPerkOwner *o, u32 target) { return ask2(o, OSK_EP_FILTER_ACTIVATION, target, 0.f) != 0.f; } /* 0x73a0e9 */

u32 osk_pperk_activate_choices(const OskPerkOwner *o, u32 target, const OskPerkActive **out, u32 cap) { /* 0x7432b5 */
    const u32 args[2] = {o ? o->ref : 0u, target};
    return o ? osk_perk_collect(o, OSK_EP_ACTIVATE, args, 2, out, out ? cap : 0u) : 0u;
}
OskRecStr osk_pperk_activate_label(const OskPerkOwner *o, u32 target) { /* 0x73a15e */
    const u32 args[2] = {o ? o->ref : 0u, target};
    return o ? osk_perk_text(o, OSK_EP_SET_ACTIVATE_LABEL, args, 2) : 0;
}
u32 osk_pperk_death_lists(const OskPerkOwner *o, u32 target, u32 *out, u32 cap) { /* 0x6d718a */
    if (!o) return 0;
    const OskPerkActive *a[8];
    const u32 args[2] = {o->ref, target};
    u32 n = osk_perk_collect(o, OSK_EP_ADD_LEVELED_LIST_ON_DEATH, args, 2, a, 8);
    if (n > 8) n = 8;
    for (u32 i = 0; i < n && i < cap; i++) out[i] = a[i]->entry->form;
    return n;
}
u32 osk_pperk_harvest(const OskPerkOwner *o, u32 item, u32 count) { /* 0x455e58 */
    return count * whole(ask2(o, OSK_EP_MODIFY_INGREDIENTS_HARVESTED, item, 1.f));
}
int osk_pperk_can_steal_worn(const OskPerkOwner *o, u32 target, u32 item) { /* 0x849296 */
    return ask3(o, OSK_EP_CAN_PICKPOCKET_EQUIPPED_ITEM, target, item, 0.f) != 0.f;
}
int osk_pperk_applies_placed(const OskPerkOwner *o, u32 target, u32 item) { /* 0x84a130 */
    return ask3(o, OSK_EP_SHOULD_APPLY_PLACED_ITEM, target, item, 0.f) > 0.f;
}

/* ------------------------------------------------------------------ locks and traps */
void osk_pperk_lock(const OskPerkOwner *o, u32 ref, OskLockPerks *p) {
    memset(p, 0, sizeof *p);
    p->sweet_spot_mult = ask2(o, OSK_EP_MODIFY_LOCKPICK_SWEET_SPOT, ref, 1.f);                     /* 0x870598 */
    p->start_arc_deg = at_least_0(ask1(o, OSK_EP_SET_LOCKPICK_STARTING_ARC, 0.f));                 /* 0x87068b */
    const f32 seen = ask2(o, OSK_EP_MODIFY_LOCKPICKING_CRIME_CHANCE, ref, 1.f);                    /* 0x870b9e: 0..1 */
    p->crime_chance = seen > 1.f ? 1.f : at_least_0(seen);
    p->key_chance = percent(ask2(o, OSK_EP_MODIFY_LOCKPICKING_KEY_REWARD_CHANCE, ref, 0.f));       /* 0x872231 */
    p->unbreakable = ask1(o, OSK_EP_MAKE_LOCKPICKS_UNBREAKABLE, 0.f) != 0.f;                       /* 0x870c3c */
    p->broken_lock_level = ask1(o, OSK_EP_IGNORE_BROKEN_LOCK, 0.f) != 0.f ? 2 : 1;                 /* 0x42242a */
}
f32 osk_lock_sweet_spot(f32 lock_mult, f32 skill, u32 broken, const OskLockPerks *p) { /* 0x59b2d0 */
    const f32 k = gs(G_fLockpickSkillSweetSpotMult) * skill + gs(G_fLockpickSkillSweetSpotBase);
    return 0.5f * (lock_mult * k * (p ? p->sweet_spot_mult : 1.f) + (f32)broken * gs(G_fLockpickBrokenPicksMult));
}
f32 osk_pperk_mine_explodes(const OskPerkOwner *o, u32 mine) { /* 0x79f685 */
    return percent(ask2(o, OSK_EP_CALCULATE_MINE_EXPLODE_CHANCE, mine, 100.f));
}
u32 osk_pperk_max_mines(const OskPerkOwner *o) { /* 0x59c0f7 */
    return whole(ask1(o, OSK_EP_MODIFY_MAX_PLACEABLE_MINES, gs(G_iMaxPlayerRunes)));
}

/* ------------------------------------------------------------------ crafting */
f32 osk_pperk_alchemy_power(const OskPerkOwner *o, f32 skill, u32 effect, int poison) { /* 0x59b6f0, 0x853eb7 */
    const f32 v = (skill * 0.01f * (gs(G_fAlchemySkillFactor) - 1.f) + 1.f) * gs(G_fAlchemyIngredientInitMult);
    const OskPerkAsk what = {effect, (u8)(poison != 0), {0}};
    osk_perk_ask(&what);
    const f32 p = at_least_0(ask1(o, OSK_EP_MODIFY_ALCHEMY_EFFECTIVENESS, v));
    osk_perk_ask(NULL);
    return p;
}
int osk_pperk_purifies(const OskPerkOwner *o) { return ask1(o, OSK_EP_PURIFY_ALCHEMY_INGREDIENTS, 0.f) > 0.f; } /* 0x85399f */
u32 osk_pperk_potions_made(const OskPerkOwner *o, u32 potion) { return whole(ask2(o, OSK_EP_MODIFY_POTIONS_CREATED, potion, 1.f)); } /* 0x85539c */
u32 osk_pperk_ingredient_effects(const OskPerkOwner *o, u32 ingr, u32 have) { /* 0x6ea786 */
    const u32 n = whole(ask2(o, OSK_EP_MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, ingr, 1.f));
    return n < have ? n : have;
}
f32 osk_pperk_enchant_power(const OskPerkOwner *o, u32 ench, u32 item, f32 skill, f32 mag) { /* 0x59b5e0, 0x84f1c6 */
    f32 ramp = (skill - 14.f) / 85.f;
    if (ramp < 0.01f) ramp = 0.01f;
    const f32 v = (skill * 0.01f * (gs(G_fEnchantingSkillFactor) - 1.f) * ramp + 1.f) * mag;
    return at_least_0(ask3(o, OSK_EP_MODIFY_ENCHANTMENT_POWER, ench, item, v));
}
f32 osk_pperk_enchant_charge(const OskPerkOwner *o, u32 ench, u32 item, f32 charge) { /* 0x851d28 */
    return at_least_0(ask3(o, OSK_EP_MOD_SOUL_GEM_ENCHANTING, ench, item, charge));
}
u32 osk_pperk_enchantments_allowed(const OskPerkOwner *o) { /* 0x850f4a */
    return whole(ask1(o, OSK_EP_MOD_NUM_APPLIED_ENCHANTMENTS_ALLOWED, 1.f));
}
/* 0x59b840: health = 1 + ((skill - 15) x fSmithingConditionFactor + 1) / 100 x 0.5, in steps of 0.1; 0x856555: the entry changes
 * what is gained over the health the item has, and the sum is rounded. The first step is had from skill 14 on. */
u32 osk_pperk_temper(const OskPerkOwner *o, u32 item, f32 skill, u32 now) {
    if (!(skill >= 14.f)) return now;
    const f32 has = now ? (f32)(now - 1u) : 0.f;
    const f32 gain = ((skill - 15.f) * gs(G_fSmithingConditionFactor) + 1.f) * 0.05f - has;
    if (gain <= 0.f) return now;
    const f32 steps = at_least_0(ask2(o, OSK_EP_MODIFY_TEMPERING_HEALTH, item, gain)) + has + 0.5f;
    const u32 q = 1u + (u32)osk_f32_in(steps, 0.f, 199.f);
    return q < now ? now : q;
}

/* ------------------------------------------------------------------ souls and poisons */
f32 osk_soul_charge(u32 soul) {
    switch (soul) {
    case 0: return 0.f;
    case 1: return gs(G_iSoulLevelValuePetty);
    case 2: return gs(G_iSoulLevelValueLesser);
    case 3: return gs(G_iSoulLevelValueCommon);
    case 4: return gs(G_iSoulLevelValueGreater);
    default: return gs(G_iSoulLevelValueGrand);
    }
}
u32 osk_soul_of_level(u32 level) { /* 0x59c090 */
    const f32 l = (f32)level;
    return l >= gs(G_iGrandSoulActorLevel) ? 5u : l >= gs(G_iGreaterSoulActorLevel) ? 4u
         : l >= gs(G_iCommonSoulActorLevel) ? 3u : l >= gs(G_iLesserSoulActorLevel) ? 2u : 1u;
}
f32 osk_pperk_recharge(const OskPerkOwner *o, u32 weapon, u32 soul) { /* 0x86ac23 */
    return soul ? at_least_0(ask2(o, OSK_EP_MOD_SOUL_GEM_RECHARGE, weapon, osk_soul_charge(soul))) : 0.f;
}
f32 osk_pperk_soul_siphon(const OskPerkOwner *o, u32 target, u32 weapon, u32 level) { /* 0x6e8cc7 */
    const f32 k = at_least_0(ask3(o, OSK_EP_MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, target, weapon, 0.f));
    return k > 0.f ? k * osk_soul_charge(osk_soul_of_level(level)) : 0.f;
}
u32 osk_pperk_poison_doses(const OskPerkOwner *o, u32 weapon, u32 poison) { /* 0x743de4 */
    const u32 n = whole(ask3(o, OSK_EP_MOD_POISON_DOSE_COUNT, weapon, poison, 1.f));
    return n ? n : 1u;
}
