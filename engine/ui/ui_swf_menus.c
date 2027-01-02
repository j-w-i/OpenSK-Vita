/* What each interface movie is told and asked (ui_swf.h). The names are the movies' own. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "combat/combat.h"
#include "game/combat_perks.h"
#include "game/crime.h"
#include "game/favorites.h"
#include "game/num.h"
#include "game/perks.h"
#include "game/play_perks.h"
#include "game/skills.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "ui/ui_data.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"

#define W ui_swf
#define PLAYER_SHIFT 10 /* in a container menu the player's categories have the next ten bits */
#define ITEMS "Menu_mc.InventoryLists_mc.ItemsListHolder.List_mc"

/* ---- items -------------------------------------------------------------------------------------------------------- */
enum { F_FAV = 1, F_WEAPON = 2, F_APPAREL = 4, F_POTION = 8, F_SCROLL = 16, F_FOOD = 32, F_INGR = 64, F_BOOK = 128, F_KEY = 256, F_MISC = 512 };
static u32 item_flag(u8 kind) {
    switch (kind) {
    case OSK_ITEM_WEAPON: case OSK_ITEM_AMMO: return F_WEAPON;
    case OSK_ITEM_ARMOR: return F_APPAREL;
    case OSK_ITEM_POTION: case OSK_ITEM_POISON: return F_POTION;
    case OSK_ITEM_SCROLL: return F_SCROLL;
    case OSK_ITEM_FOOD: return F_FOOD;
    case OSK_ITEM_INGREDIENT: return F_INGR;
    case OSK_ITEM_BOOK: return F_BOOK;
    case OSK_ITEM_KEY: return F_KEY;
    default: return F_MISC;
    }
}
static u32 taught_spell(const OskItemInfo *it) { /* the spell a spell tome teaches, 0 = no such book */
    OskRecBook b;
    return it->kind == OSK_ITEM_BOOK && it->flags & 4u && ui_row("BOOK", osk_item_base(it->form), &b, sizeof b) ? b.teaches : 0;
}
static int item_card(const OskItemInfo *it) { /* InventoryDefines.ICT_*, as 0x86cfe0 gives them */
    switch (it->kind) {
    case OSK_ITEM_WEAPON: case OSK_ITEM_AMMO: return 2;
    case OSK_ITEM_ARMOR: return 1;
    case OSK_ITEM_POTION: case OSK_ITEM_POISON: return 6;
    case OSK_ITEM_SCROLL: return 6;
    case OSK_ITEM_FOOD: return 5;
    case OSK_ITEM_INGREDIENT: return 8;
    case OSK_ITEM_BOOK: return taught_spell(it) ? 6 : 4;
    case OSK_ITEM_KEY: return 9;
    case OSK_ITEM_SOULGEM: return 12;
    default: return 3;
    }
}
static int ui_has_perk_cb(void *u, u32 perk) {
    (void)u;
    return W.ctx && W.ctx->has_perk ? W.ctx->has_perk(perk) : 0;
}
static f32 skill(int av) {
    return W.ctx && W.ctx->skills && osk_av_is_skill(av) ? osk_skills_value(W.ctx->skills, av - OSK_AV_FIRST_SKILL) : 15.f;
}
static f32 shown_damage(const OskItemInfo *it) {
    if (it->kind != OSK_ITEM_WEAPON) return it->damage;
    int av = it->anim_type == 7 || it->anim_type == 9 ? OSK_AV_MARKSMAN : it->anim_type == 5 || it->anim_type == 6 ? OSK_AV_TWO_HANDED : OSK_AV_ONE_HANDED;
    const f32 d = it->damage * (1.f + 0.005f * skill(av));
    if (W.ctx && W.ctx->perks) { /* with what is worn and drunk, against nobody */
        OskBlow b;
        memset(&b, 0, sizeof b);
        b.attacker = W.ctx->perks, b.attacker_ref = 0x14u, b.weapon = osk_item_base(it->form), b.anim_type = it->anim_type;
        return osk_cperk_attack_damage(&b, osk_cperk_weapon_damage(b.attacker, b.weapon, 0, 0, d));
    }
    return d * osk_perk_weapon_damage_mult(ui_has_perk_cb, NULL, av);
}
static f32 shown_armor(const OskItemInfo *it) {
    if (it->armor_type > 1) return 0.f;
    const int av = it->armor_type ? OSK_AV_HEAVY_ARMOR : OSK_AV_LIGHT_ARMOR;
    const f32 ar = osk_combat_armor_piece(it->armor_rating, 1.f + 0.004f * skill(av));
    return W.ctx && W.ctx->perks ? osk_cperk_armor_rating(W.ctx->perks, osk_item_base(it->form), ar) : ar * osk_perk_armor_mult(ui_has_perk_cb, NULL, av);
}
static double tenth(f32 v) { return floor((double)v * 10.0 + 0.5) / 10.0; }

static void effects_text(const OskItemInfo *it, char *out, u32 cap) {
    UiEffect e[OSK_ITEM_EFFECTS];
    OskRecMgtx own; /* what the item itself says comes before what its enchantment does */
    const OskMadeItem *made = osk_item_made(it->form);
    if (!(made && made->ench) && ui_row("ITDS", osk_item_base(it->form), &own, sizeof own)) {
        ui_desc_text_u(own.desc, out, cap);
        if (out[0]) return;
    }
    if (!it->effect_count && (it->kind == OSK_ITEM_WEAPON || it->kind == OSK_ITEM_ARMOR)) {
        ui_effects_text(ui_item_ench(it->form), e, ui_ench_effects(ui_item_ench(it->form), e, OSK_ARRAY_COUNT(e)), out, cap);
        return;
    }
    const u32 spell = it->kind == OSK_ITEM_SCROLL ? osk_item_base(it->form) : taught_spell(it);
    if (spell) {
        ui_effects_text(spell, e, ui_spell_effects(spell, e, OSK_ARRAY_COUNT(e)), out, cap);
        return;
    }
    for (u32 i = 0; i < it->effect_count; i++) e[i] = (UiEffect){it->effects[i].mgef, it->effects[i].magnitude, 0, it->effects[i].duration};
    ui_effects_text(made ? 0 : it->form, e, it->effect_count, out, cap);
}

static f32 worn_armor(u32 biped) { /* rating of what wearing this would replace */
    const OskInventory *inv = osk_inv_player();
    f32 sum = 0;
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (!(inv->s[i].flags & OSK_INVF_EQUIPPED) || inv->s[i].kind != OSK_ITEM_ARMOR) continue;
        osk_items_get(inv->s[i].form, &it);
        if (it.biped & biped) sum += ceilf(shown_armor(&it));
    }
    return sum;
}
static f32 worn_warmth(u32 biped) { /* the same of its warmth */
    const OskInventory *inv = osk_inv_player();
    f32 sum = 0;
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (!(inv->s[i].flags & OSK_INVF_EQUIPPED) || inv->s[i].kind != OSK_ITEM_ARMOR) continue;
        osk_items_get(inv->s[i].form, &it);
        if (it.biped & biped) sum += floorf(osk_item_warmth(it.form) + 0.5f);
    }
    return sum;
}
SwfVal ui_swf_item_card(const OskItemInfo *info, s32 count, u16 flags) {
    const OskItemInfo it = *info;
    SwfVal o = swf_object(W.p);
    UiEffect e[OSK_ITEM_EFFECTS];
    char fx[400];
    effects_text(&it, fx, sizeof fx);
    swfm_setn(o, "type", item_card(&it));
    swfm_sets(o, "name", it.name);
    swfm_setn(o, "count", count);
    swfm_setn(o, "weight", tenth(it.weight));
    swfm_setn(o, "value", it.value);
    swfm_sets(o, "effects", fx);
    swfm_sets(o, "skillText", "");
    swfm_setb(o, "stolen", (flags & OSK_INVF_STOLEN) != 0);
    if (it.kind == OSK_ITEM_WEAPON || it.kind == OSK_ITEM_AMMO) {
        const f32 d = floorf(shown_damage(&it) + 0.5f);
        swfm_setn(o, "damage", d);
        u32 pform = 0, pcharges = 0;
        const int is_poisoned = (it.kind == OSK_ITEM_WEAPON && (flags & OSK_INVF_EQUIPPED) &&
                                 osk_inv_weapon_poison(&pform, &pcharges, NULL, 0) > 0 && pcharges > 0);
        swfm_setb(o, "poisoned", is_poisoned);
        f32 ch_cur = 0.f, ch_max = 0.f, ch_use = 0.f;
        if (it.kind == OSK_ITEM_WEAPON && osk_inv_weapon_charge(it.form, &ch_cur, &ch_max, &ch_use) && ch_max > 0.f) {
            /* what it has, and what the next hit leaves (0x86cfe0) */
            swfm_setn(o, "charge", 100.0 * ch_cur / ch_max);
            swfm_setn(o, "usedCharge", 100.0 * fmaxf(0.f, ch_cur - ch_use) / ch_max);
        } else if (it.kind == OSK_ITEM_AMMO) { /* (a weapon without a charge: no meter) */
            swfm_setn(o, "usedCharge", 100), swfm_setn(o, "charge", 100);
        }
        if (it.kind == OSK_ITEM_WEAPON && !(flags & OSK_INVF_EQUIPPED)) {
            OskInvEquipStats es;
            osk_inv_equip_stats(&es);
            OskItemInfo w;
            if (es.weapon && osk_items_get(es.weapon, &w)) swfm_setn(o, "damageChange", d - floorf(shown_damage(&w) + 0.5f));
        }
    } else if (it.kind == OSK_ITEM_ARMOR) {
        const f32 a = ceilf(shown_armor(&it));
        swfm_setn(o, "armor", a);
        char skill[64] = "";
        if (it.armor_type <= 1) swfm_skill_name((it.armor_type ? OSK_AV_HEAVY_ARMOR : OSK_AV_LIGHT_ARMOR) - OSK_AV_FIRST_SKILL, skill, sizeof skill);
        swfm_sets(o, "skillText", skill);
        if (!(flags & OSK_INVF_EQUIPPED)) swfm_setn(o, "armorChange", a - worn_armor(it.biped));
        if (W.ctx && W.ctx->survival) { /* (the card has a line for it only then: 0x9472c0 of SkyrimSE.exe) */
            const f32 w = floorf(osk_item_warmth(it.form) + 0.5f);
            swfm_setn(o, "warmth", w);
            if (!(flags & OSK_INVF_EQUIPPED)) swfm_setn(o, "warmthChange", w - worn_warmth(it.biped));
        }
    } else if (it.kind == OSK_ITEM_POTION || it.kind == OSK_ITEM_FOOD) {
        int a = it.effect_count ? osk_item_effect_av(it.effects[0].mgef) : -1;
        if (a >= 0) swfm_setn(o, "potionType", a);
    } else if (it.kind == OSK_ITEM_INGREDIENT) {
        static const char *const k[] = {"itemEffect0", "itemEffect1", "itemEffect2", "itemEffect3"};
        const u32 known = osk_ingr_known(it.form);
        swfm_setn(o, "numItemEffects", it.effect_count);
        for (u32 i = 0; i < 4; i++) {
            char name[OSK_NAME_LEN] = "";
            if (known >> i & 1 && i < it.effect_count) ui_mgef_name(it.effects[i].mgef, name, sizeof name);
            swfm_sets(o, k[i], name);
        }
    } else if (it.kind == OSK_ITEM_BOOK) {
        const u32 spell = taught_spell(&it), n = spell ? ui_spell_effects(spell, e, OSK_ARRAY_COUNT(e)) : 0;
        char school[64] = "";
        for (u32 i = 0; i < n && !school[0]; i++) {
            OskRecMgef m;
            if (ui_row("MGEF", e[i].mgef, &m, sizeof m) && osk_av_is_skill(m.skill)) swfm_skill_name(m.skill - OSK_AV_FIRST_SKILL, school, sizeof school);
        }
        if (spell) swfm_sets(o, "skillName", school);
        else swfm_sets(o, "description", "");
    }
    return o;
}
SwfVal ui_swf_item_info(const OskInvStack *s) {
    OskItemInfo it;
    osk_items_get(s->form, &it);
    SwfVal o = ui_swf_item_card(&it, s->count, s->flags);
    if (it.kind == OSK_ITEM_SOULGEM) swfm_sets(o, "soulLVL", ui_soul_name[osk_inv_stack_soul(s) % 6u]); /* (else the card keeps the movie's sample text) */
    return o;
}

static f32 s_ui_bless_barter_bonus;
static f32 s_ui_bless_pp_penalty;
static f32 s_ui_bless_carry_bonus;
static int s_ui_bless_weightless_armor;
static f32 s_ui_armor_bonus; /* DamageResist that nothing worn gives: spells, stones */
static void (*s_ui_trade_cb)(s32 gold_value, int is_buy);
static void (*s_ui_pickpocket_cb)(u32 target_ref, int success, u32 item_form, s32 count, s32 item_value);

void osk_ui_set_armor_bonus(f32 rating) { s_ui_armor_bonus = rating; }
void osk_ui_set_blessing_mods(f32 barter_bonus_pct, f32 pp_penalty_pct, f32 carry_weight_bonus, int weightless_armor) {
    s_ui_bless_barter_bonus = barter_bonus_pct;
    s_ui_bless_pp_penalty = pp_penalty_pct > 0.f ? pp_penalty_pct : 0.f;
    s_ui_bless_carry_bonus = carry_weight_bonus;
    s_ui_bless_weightless_armor = weightless_armor != 0;
}
void osk_ui_set_trade_cb(void (*fn)(s32 gold_value, int is_buy)) { s_ui_trade_cb = fn; }
void osk_ui_set_pickpocket_cb(void (*fn)(u32 target_ref, int success, u32 item_form, s32 count, s32 item_value)) {
    s_ui_pickpocket_cb = fn;
}

static s32 ui_swf_shop(const char **name);
f32 osk_ui_worn_damage(void) { /* 0x730af0: what both hands hold, each to the whole number, and the arrow with a bow */
    OskInvEquipStats es;
    OskItemInfo it;
    osk_inv_equip_stats(&es);
    const u32 hits[3] = {es.weapon, es.offhand_weapon, es.weapon_anim == 7 || es.weapon_anim == 9 ? es.ammo : 0u};
    f32 d = 0.f;
    for (int i = 0; i < 3; i++) if (hits[i] && osk_items_get(hits[i], &it)) d += floorf(shown_damage(&it) + 0.5f);
    return d;
}
void ui_swf_player_info(void) {
    const OskInventory *inv = osk_inv_player();
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    f32 armor = 0;
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (!(inv->s[i].flags & OSK_INVF_EQUIPPED)) continue;
        osk_items_get(inv->s[i].form, &it);
        if (it.kind == OSK_ITEM_ARMOR) armor += shown_armor(&it);
    }
    SwfVal o = swf_object(W.p);
    static const char *const cur[] = {"health", "magicka", "stamina"}, *const max[] = {"maxHealth", "maxMagicka", "maxStamina"};
    for (int i = 0; i < 3; i++) {
        swfm_setn(o, cur[i], W.ctx->av_max[i] > 0 ? W.ctx->av[i] : 100);
        swfm_setn(o, max[i], W.ctx->av_max[i] > 0 ? W.ctx->av_max[i] : 100);
    }
    swfm_setn(o, "gold", osk_inv_count(inv, OSK_FORM_GOLD));
    if (W.ctx->survival) swfm_setn(o, "warmth", floorf(W.ctx->warmth + 0.5f));
    /* Honor Conditioning (Heavy), Unhindered (Light), and Steed Stone (all worn armor) in carry weight. */
    const int wl_heavy = ui_has_perk_cb(NULL, OSK_PERK_CONDITIONING) || s_ui_bless_weightless_armor;
    const int wl_light = ui_has_perk_cb(NULL, OSK_PERK_UNHINDERED) || s_ui_bless_weightless_armor;
    swfm_setn(o, "encumbrance", osk_inv_carry_weight(inv, wl_heavy, wl_light));
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    swfm_setn(o, "maxEncumbrance", 300 + 5 * (W.ctx->skills ? (int)W.ctx->skills->attribute_ups[2] : 0) +
              (int)floorf(eb.av_mod[32] + s_ui_bless_carry_bonus + 0.5f));
    swfm_setn(o, "armor", floorf(armor + eb.av_mod[39] + s_ui_armor_bonus));
    swfm_setn(o, "damage", osk_ui_worn_damage());
    char ds[32];
    const u32 souls = W.ctx ? W.ctx->dragon_souls : 0u;
    snprintf(ds, sizeof ds, "%u Dragon Soul%s", (unsigned)souls, souls == 1u ? "" : "s");
    swfm_sets(o, "dragonSoulText", ds);
    const char *shop = NULL;
    const s32 theirs = ui_swf_shop(&shop);
    if (shop) {
        SwfVal a[4] = {swf_num(osk_inv_count(inv, OSK_FORM_GOLD)), swf_num(theirs), swfm_str(shop), o};
        swf_delegate(W.p, "UpdatePlayerInfo", 4, a);
        return;
    }
    swf_delegate(W.p, "UpdatePlayerInfo", 1, &o);
}

/* The list as the movie has it: where each entry comes from. */
typedef struct Row { u16 idx; u16 cont; } Row; /* stack; 1 = in the container */
static struct {
    Row row[OSK_INV_PLAYER_CAP + OSK_CONT_STACKS];
    u32 n, rev, crev;
    OskInventory *cont;
    double saved[16];
    int nsaved, to_tween, back; /* back: from a book, to the list it was in */
    int barter, gift;
    /* Live-NPC pickpocket preview state (set via osk_ui_set_pickpocket before opening container menu). */
    int pickpocket, pp_target_skill, pp_sleeping, pp_detected;
    u32 pp_target_ref;
} V;

/* The chance to take count of this (or to put it there) out of the pockets of osk_ui_set_pickpocket's target. flags: the
 * stack's OSK_INVF_*; what is worn can only be taken, and poison only placed, with the perk for it. */
static f32 pick_chance(const OskItemInfo *it, s32 count, u32 flags, int placing, int target_skill, int sleeping, int detected) {
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    OskPickpocketParams pp;
    memset(&pp, 0, sizeof pp);
    osk_crime_pickpocket_fill_perks(&pp, ui_has_perk_cb, NULL);
    const int by_name = !W.ctx || !W.ctx->perks; /* else what is worn, drunk or caught is among the perks' entries */
    pp.player_skill = skill(OSK_AV_PICKPOCKET) * (!by_name ? 1.f : 1.f + (eb.fortify_pickpocket > 0.f ? eb.fortify_pickpocket : 0.f) * 0.01f);
    pp.target_skill = target_skill > 0 ? (f32)target_skill : 15.f;
    pp.item_value = (f32)(it->value > 0 ? it->value : 0) * (f32)count;
    pp.item_weight = (it->weight > 0.f ? it->weight : 0.f) * (f32)count;
    pp.is_gold = (u8)(it->kind == OSK_ITEM_GOLD);
    pp.is_key = (u8)(it->kind == OSK_ITEM_KEY);
    pp.is_equipped_weapon = (u8)(!placing && (flags & OSK_INVF_EQUIPPED) && it->kind == OSK_ITEM_WEAPON);
    pp.is_equipped_armor = (u8)(!placing && (flags & OSK_INVF_EQUIPPED) && it->kind == OSK_ITEM_ARMOR);
    pp.is_poison_plant = (u8)(placing && it->kind == OSK_ITEM_POISON);
    pp.target_sleeping = (u8)(sleeping != 0);
    pp.target_detected = (u8)(detected != 0);
    pp.disease_penalty_pct = by_name ? s_ui_bless_pp_penalty : 0.f;
    return osk_crime_pickpocket_chance_ex(&pp, NULL, W.ctx ? W.ctx->perks : NULL, V.pp_target_ref, it->form);
}
int osk_ui_pickpocket_chance(const OskItemInfo *item, s32 count, int target_skill, int target_sleeping, int player_detected) {
    return item ? (int)floorf(pick_chance(item, count > 1 ? count : 1, 0, 0, target_skill, target_sleeping, player_detected) + 0.5f) : 0;
}
static int row_chance(const OskInvStack *s, const OskItemInfo *it, int cont) { /* in %, as the list and the card show it */
    if (!cont && osk_inv_quest_item(s)) return 0;
    return (int)floorf(pick_chance(it, s->count, s->flags, !cont, V.pp_target_skill, V.pp_sleeping, V.pp_detected) + 0.5f);
}

void osk_ui_set_pickpocket(int active, u32 target_ref, int target_skill, int target_sleeping, int player_detected) {
    V.pickpocket = active != 0;
    V.pp_target_ref = active ? target_ref : 0u;
    V.pp_target_skill = active ? target_skill : 0;
    V.pp_sleeping = active && target_sleeping != 0;
    V.pp_detected = active && player_detected != 0;
}

int osk_ui_is_pickpocket(void) { return V.pickpocket; }
static s32 ui_swf_shop(const char **name) { /* a merchant's gold */
    if (!V.barter || !V.cont) return 0;
    *name = ui_inv_barter()->name;
    return osk_inv_count(V.cont, OSK_FORM_GOLD);
}
static const OskInventory *s_sort;
static int by_name(const void *a, const void *b) {
    const u32 x = ((const Row *)a)->idx, y = ((const Row *)b)->idx;
    OskItemInfo p, q;
    osk_items_get(s_sort->s[x].form, &p);
    osk_items_get(s_sort->s[y].form, &q);
    int c = strcasecmp(p.name, q.name);
    return c ? c : (int)x - (int)y;
}
static int traded(const OskInvStack *s, int cont) { /* merchants show neither their gold nor what they do not want */
    if (s->kind == OSK_ITEM_GOLD) return 0;
    const OskUiBarter *b = ui_inv_barter();
    OskItemInfo it;
    if (cont && !b->own) return 1;
    osk_items_get(s->form, &it);
    const char type[5] = {(char)it.fourcc, (char)(it.fourcc >> 8), (char)(it.fourcc >> 16), (char)(it.fourcc >> 24), 0};
    if (cont) return !osk_inv_quest_item(s) && it.value > 0 && ui_inv_kept(s, 1) < s->count && (!b->list || ui_item_in_list(osk_item_base(s->form), type, b->list) != !!b->not_list);
    const int stolen = (s->flags & OSK_INVF_STOLEN) != 0;
    const int invested = b->invested || (W.ctx && W.ctx->barter_invested && W.ctx->barter_invested(b->chest));
    const int can_fence = ui_has_perk_cb(NULL, OSK_PERK_FENCE) && invested;
    if (osk_inv_quest_item(s) || it.value <= 0) return 0;
    if (stolen && !b->only_stolen && !can_fence) return 0;
    if (!stolen && b->only_stolen) return 0;
    if (!b->list || ui_has_perk_cb(NULL, OSK_PERK_MERCHANT)) return 1;
    return ui_item_in_list(osk_item_base(s->form), type, b->list) != !!b->not_list;
}
static s32 offered(const OskInvStack *s) { /* so many of what the container has are to be had */
    if (V.barter) return s->count - ui_inv_kept(s, ui_inv_barter()->own);
    const int may = !V.pickpocket || (W.ctx && W.ctx->perks ? osk_pperk_can_steal_worn(W.ctx->perks, V.pp_target_ref, osk_item_base(s->form))
                                                            : ui_has_perk_cb(NULL, s->kind == OSK_ITEM_ARMOR ? OSK_PERK_PERFECT_TOUCH : OSK_PERK_MISDIRECTION));
    return s->count - ui_inv_kept(s, !may);
}
static u32 rows_of(const OskInventory *inv, Row *out, int cont) {
    static u16 idx[OSK_INV_PLAYER_CAP];
    const u32 all = osk_inv_list(inv, OSK_ICAT_ALL, idx, OSK_ARRAY_COUNT(idx));
    u32 n = 0;
    for (u32 i = 0; i < all; i++)
        if ((!V.barter || traded(&inv->s[idx[i]], cont)) && (!V.gift || ui_gift_takes(&inv->s[idx[i]])) && (!cont || offered(&inv->s[idx[i]]) > 0)) out[n++] = (Row){idx[i], (u16)cont};
    s_sort = inv;
    qsort(out, n, sizeof *out, by_name);
    return n;
}
static const OskInvStack *stack_of(int row) {
    if (row < 0 || row >= (int)V.n) return NULL;
    const OskInventory *inv = V.row[row].cont ? V.cont : osk_inv_player();
    return inv && V.row[row].idx < inv->n ? &inv->s[V.row[row].idx] : NULL;
}
static s32 count_of(int row) { /* as the list shows it */
    const OskInvStack *s = stack_of(row);
    return !s ? 0 : V.row[row].cont ? offered(s) : s->count;
}
static int selected(void) { /* row, -1 */
    double d = swfm_getn(ITEMS ".iSelectedIndex");
    return d >= 0 && d < V.n ? (int)d : -1;
}

/* Best of each kind the player carries (the original's triangle): per weapon type, per armour slot and weight. */
static int best(const OskInventory *inv, u32 i) {
    OskItemInfo a, b;
    osk_items_get(inv->s[i].form, &a);
    if (a.kind != OSK_ITEM_WEAPON && a.kind != OSK_ITEM_ARMOR && a.kind != OSK_ITEM_AMMO) return 0;
    if (a.kind == OSK_ITEM_ARMOR && a.armor_rating <= 0) return 0;
    for (u32 k = 0; k < inv->n; k++) {
        if (k == i || inv->s[k].kind != a.kind) continue;
        osk_items_get(inv->s[k].form, &b);
        if (a.kind == OSK_ITEM_ARMOR) {
            if ((a.biped & b.biped) && a.armor_type == b.armor_type && b.armor_rating > a.armor_rating) return 0;
        } else if ((a.kind == OSK_ITEM_AMMO || a.anim_type == b.anim_type) && b.damage > a.damage)
            return 0;
    }
    return 1;
}

static void fill_list(void) {
    const OskInventory *inv = osk_inv_player();
    V.n = V.cont ? rows_of(V.cont, V.row, 1) : 0;
    V.n += rows_of(inv, V.row + V.n, 0);
    V.rev = inv->revision;
    V.crev = V.cont ? V.cont->revision : 0;
    SwfVal a = swf_array(W.p);
    for (u32 i = 0; i < V.n; i++) {
        const int cont = V.row[i].cont;
        const OskInvStack *s = stack_of((int)i);
        OskItemInfo it;
        osk_items_get(s->form, &it);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", it.name);
        swfm_setn(e, "count", count_of((int)i));
        if (it.kind == OSK_ITEM_SOULGEM && osk_inv_stack_soul(s)) swfm_sets(e, "soulLVL", ui_soul_name[osk_inv_stack_soul(s) % 6u]); /* "Petty Soul Gem (Petty)": a filled one */
        int eq_state = 0;
        if (!cont && (s->flags & OSK_INVF_EQUIPPED)) {
            if (it.kind == OSK_ITEM_WEAPON && it.anim_type >= 1 && it.anim_type <= 4) {
                const int in_r = (s->flags & OSK_INVF_EQUIP_R) || !(s->flags & OSK_INVF_EQUIP_L);
                const int in_l = (s->flags & OSK_INVF_EQUIP_L) != 0;
                eq_state = (in_r && in_l) ? 4 : in_l ? 2 : 3;
            } else {
                eq_state = 1;
            }
        }
        swfm_setn(e, "equipState", eq_state);
        const int fav = !V.cont && osk_favorite(s->form);
        swfm_setn(e, "filterFlag", (item_flag(it.kind) | (fav ? F_FAV : 0)) << (V.cont && !cont ? PLAYER_SHIFT : 0));
        swfm_setb(e, "enabled", cont || !V.cont || !osk_inv_stays(s, ui_inv_container_ref()));
        swfm_setb(e, "favorite", fav);
        swfm_setb(e, "bestInClass", !cont && best(inv, V.row[i].idx));
        swfm_setb(e, "isStealing", (cont && !V.barter && (ui_inv_container_owned() || V.pickpocket)) || (!cont && (s->flags & OSK_INVF_STOLEN)));
        if (V.pickpocket && !V.barter) {
            swfm_setn(e, "pickpocketChance", row_chance(s, &it, cont));
        }
        swf_push(W.p, a, e);
    }
    swf_set(W.p, swf_path(W.p, ITEMS), "entryList", a);
    swf_delegate(W.p, "InvalidateListData", 0, NULL);
    ui_swf_player_info();
}

/* Opens the two lists: categories (the container's, a divider, the player's) and the items. */
typedef struct Cat { const char *name; u32 flag; int keep; } Cat;
static u32 add_cats(SwfVal *a, const char *all, int favorites, u32 shift, u32 max) {
    const Cat cat[] = {
        {"FAVORITES", F_FAV, 0}, {all, 1023 & ~F_FAV, 1}, {"WEAPONS", F_WEAPON, 0}, {"APPAREL", F_APPAREL, 0}, {"POTIONS", F_POTION, 0},
        {"SCROLLS", F_SCROLL, 0}, {"FOOD", F_FOOD, 0}, {"INGREDIENTS", F_INGR, 0}, {"BOOKS", F_BOOK, 0}, {"KEYS", F_KEY, 0}, {"MISC", F_MISC, 0},
    };
    u32 n = 0;
    for (u32 i = favorites ? 0 : 1; i < OSK_ARRAY_COUNT(cat) && n < max * 3; i++) {
        a[n++] = swfm_str(cat[i].name);
        a[n++] = swf_num((double)(cat[i].flag << shift));
        a[n++] = swf_bool(cat[i].keep);
    }
    return n;
}
static void open_lists(OskInventory *cont) {
    V.cont = cont;
    V.to_tween = 0;
    SwfVal plat[2] = {swf_num(3), swf_bool(0)}, mouse = swfm_str("Mouse");
    swfm_call("SetPlatform", 2, plat);
    swfm_call("Menu_mc.InitExtensions", 0, NULL);
    /* the panels without the console's arrows, as on the desktop */
    swfm_call("Menu_mc.InventoryLists_mc.CategoriesListHolder.ListBackground.gotoAndStop", 1, &mouse);
    swfm_call("Menu_mc.InventoryLists_mc.ItemsListHolder.ListBackground.gotoAndStop", 1, &mouse);
    SwfVal a[72];
    u32 n = 0;
    const char *from = "", *me = W.ctx->player_name && W.ctx->player_name[0] ? W.ctx->player_name : "Prisoner";
    if (cont) {
        ui_inv_container(&from);
        n = add_cats(a, from, 0, 0, 1);
        a[n++] = swfm_str("");
        a[n++] = swf_num(0);
        a[n++] = swf_bool(1);
    }
    n += add_cats(a + n, cont ? me : "ALL", !cont, cont ? PLAYER_SHIFT : 0, 99);
    swf_delegate(W.p, "SetCategoriesList", (int)n, a);
    fill_list();
}

/* ---- inventory ---- */
void ui_swf_inv_back(void) { V.back = 1; }
static void inv_open(void) {
    if (!V.back) ui_swf_sound("UIInventoryOpenSD");
    V.barter = 0;
    V.pickpocket = 0;
    open_lists(NULL);
    /* "Charge" is on R2 there, which a Vita has not got: SELECT, for which the movie has no picture */
    SwfVal art = swf_object(W.p), a[2] = {art, swf_num(3)};
    swfm_sets(art, "PCArt", "None"), swfm_sets(art, "XBoxArt", "None"), swfm_sets(art, "PS3Art", "None");
    swfm_call("Menu_mc.BottomBar_mc.SetButtonArt", 2, a);
    swf_alias(W.p, "$Charge", "[Select] ");
    if (V.nsaved) {
        SwfVal s[16];
        for (int i = 0; i < V.nsaved; i++) s[i] = swf_num(V.saved[i]);
        swf_delegate(W.p, "RestoreIndices", V.nsaved, s);
    }
    if (V.back) swfm_call("Menu_mc.InventoryLists_mc.ShowItemsList", 0, NULL);
    V.back = 0;
}
int ui_swf_numbers(SwfVal a, double *out, int cap) { /* an array's numbers */
    const double len = swf_tonum(W.p, swf_get(W.p, a, "length"));
    int n = 0;
    for (; n < cap && n < (int)len; n++) {
        char k[8];
        snprintf(k, sizeof k, "%d", n);
        out[n] = swf_tonum(W.p, swf_get(W.p, a, k));
    }
    return n;
}
static int item_request(const char *n, SwfVal id, int argc, const SwfVal *argv) { /* what every item menu asks */
    const int sel = selected();
    const OskInvStack *s = stack_of(sel);
    if (!strcmp(n, "RequestItemCardInfo")) {
        if (s) {
            SwfVal o = ui_swf_item_info(s);
            if (V.cont && V.pickpocket && !V.barter) {
                OskItemInfo it;
                osk_items_get(s->form, &it);
                const int pct = row_chance(s, &it, V.row[sel].cont);
                swfm_setn(o, "pickpocketChance", pct);
                swfm_setb(o, "isPickpocket", 1);
                char pp[64];
                const char *cur = swf_tostr(W.p, swf_get(W.p, o, "skillText"));
                if (cur && cur[0]) snprintf(pp, sizeof pp, "%s  (%d%%)", cur, pct);
                else snprintf(pp, sizeof pp, "%s: %d%%", V.row[sel].cont ? "Chance to Steal" : "Chance to Place", pct);
                swfm_sets(o, "skillText", pp);
            }
            swf_respond(W.p, id, 1, &o);
        }
    } else if (!strcmp(n, "UpdateItem3D")) {
        W.item = argc && swf_tobool(W.p, argv[0]) && s ? s->form : 0;
    } else
        return 0;
    return 1;
}
/* "Charge": the filled soul gems as a list on the weapon's card, each with how much of its charge it would give back
 * (TESV.exe 0x86adf0); the one chosen is used up (0x86ab00). */
static struct { u32 weapon, n, gem[32]; } G_;
static int gem_list(u32 weapon) {
    const OskInventory *inv = osk_inv_player();
    f32 cur = 0.f, mx = 0.f;
    if (!osk_inv_weapon_charge(weapon, &cur, &mx, NULL) || !(mx > 0.f) || cur >= mx - 0.01f) return 0;
    SwfVal list = swf_array(W.p);
    G_.weapon = weapon, G_.n = 0;
    for (u32 i = 0; i < inv->n && G_.n < OSK_ARRAY_COUNT(G_.gem); i++) {
        const u8 soul = inv->s[i].kind == OSK_ITEM_SOULGEM ? osk_inv_stack_soul(&inv->s[i]) : 0;
        OskItemInfo it;
        if (!soul) continue;
        osk_inv_stack_info(&inv->s[i], &it);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", it.name);
        swfm_setn(e, "count", inv->s[i].count);
        swfm_setn(e, "chargeAdded", 100.0 * osk_inv_recharge_amount(weapon, soul) / mx);
        char k[8];
        snprintf(k, sizeof k, "%u", (unsigned)G_.n);
        swf_set(W.p, list, k, e);
        G_.gem[G_.n++] = inv->s[i].form;
    }
    if (!G_.n) {
        const char *none = ui_text("sNoChargeItems", "You have no filled soul gems.");
        osk_ui_notice(none);
        return 0;
    }
    SwfVal o = swf_object(W.p);
    swfm_setn(o, "type", 14); /* InventoryDefines.ICT_LIST */
    swf_set(W.p, o, "listItems", list);
    swfm_setn(o, "currentCharge", 100.0 * cur / mx);
    swfm_call("Menu_mc.UpdateItemCardInfo", 1, &o);
    return 1;
}
static void gem_used(int i) {
    if (i < 0 || (u32)i >= G_.n || osk_inv_weapon_recharge(G_.weapon, G_.gem[i]) != OSK_OK) return;
    G_.n = 0;
    ui_swf_sound("UIEnchantRecharge");
}

static struct {
    int kind; /* 1 drop, 2 cont transfer, 3 barter, 4 gift */
    int cont;
    u32 idx;
    s32 each;
} Q_;

static s32 trade(int buy, u32 idx, s32 count, s32 each) {
    const OskInventory *from = buy ? ui_inv_container(NULL) : osk_inv_player();
    OskItemInfo it = {0};
    if (idx < from->n) osk_items_get(from->s[idx].form, &it); /* before it goes */
    const s32 n = ui_inv_trade(buy, idx, count, osk_s32_sat((s64)count * each));
    if (n > 0 && s_ui_trade_cb) s_ui_trade_cb(it.value, buy != 0); /* TESV.exe 0x843510: Speech learns from the worth of one, however many */
    return n;
}
static void swf_qty_cb(void *user, s32 amount) {
    (void)user;
    if (amount <= 0) return;
    switch (Q_.kind) {
    case 1:
        ui_inv_drop_stack(Q_.idx, amount);
        break;
    case 2:
        ui_inv_move(Q_.cont, Q_.idx, amount);
        break;
    case 3:
        trade(Q_.cont, Q_.idx, amount, Q_.each);
        break;
    case 4:
        ui_inv_give_gift(Q_.idx, amount);
        break;
    default:
        break;
    }
}

static void inv_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    if (item_request(n, id, argc, argv)) return;
    const int sel = selected();
    if (!strcmp(n, "ItemSelect")) {
        if (sel >= 0) {
            const int hand = (argc > 0 && swf_tonum(W.p, argv[0]) == 1) ? 1 : 0;
            ui_inv_activate_stack_hand(V.row[sel].idx, hand);
        }
    } else if (!strcmp(n, "ItemDrop")) {
        if (sel >= 0) {
            const OskInvStack *s = stack_of(sel);
            if (!argc && s && s->count >= osk_ui_quantity_threshold()) {
                Q_.kind = 1; Q_.idx = V.row[sel].idx;
                osk_ui_open_quantity(NULL, 1, s->count, s->count, swf_qty_cb, NULL);
            } else {
                ui_inv_drop_stack(V.row[sel].idx, argc ? (s32)swf_tonum(W.p, argv[0]) : 1);
            }
        }
    } else if (!strcmp(n, "ShowSoulGemList")) {
        const OskInvStack *s = stack_of(sel);
        if (s && s->kind == OSK_ITEM_WEAPON) gem_list(s->form);
    } else if (!strcmp(n, "ItemCardListCallback")) {
        if (argc) gem_used((int)swf_tonum(W.p, argv[0]));
    } else if (!strcmp(n, "ShowTweenMenu")) {
        V.to_tween = 1;
    } else if (!strcmp(n, "CloseMenu")) {
        swfm_go(V.to_tween ? OSK_UI_TWEEN : OSK_UI_NONE);
    } else if (!strcmp(n, "SaveIndices") && argc) {
        V.nsaved = ui_swf_numbers(argv[0], V.saved, 16);
    }
}
void ui_swf_hands(u32 pressed) { /* L / R: left or right hand */
    if (pressed & (OSK_BTN_L | OSK_BTN_R)) {
        SwfVal slot = swf_num(pressed & OSK_BTN_L ? 1 : 0);
        swf_delegate(W.p, "AttemptEquip", 1, &slot);
    }
}
static int inv_start(u32 pressed) {
    if (pressed & OSK_BTN_START) swfm_go(OSK_UI_NONE);
    return (pressed & OSK_BTN_START) != 0;
}
static int inv_buttons(u32 pressed) {
    if (pressed & OSK_BTN_START) {
        swfm_go(OSK_UI_NONE);
        return 1;
    }
    ui_swf_hands(pressed);
    if (pressed & OSK_BTN_SQUARE) swf_delegate(W.p, "DropItem", 0, NULL);
    const OskInvStack *s = stack_of(selected());
    if (pressed & OSK_BTN_SELECT && s && s->kind == OSK_ITEM_WEAPON) {
        swf_delegate(W.p, "AttemptChargeItem", 0, NULL);
        return 1;
    }
    if (pressed & OSK_BTN_TRIANGLE && s) {
        if (s->kind == OSK_ITEM_KEY || s->kind == OSK_ITEM_MISC || s->kind == OSK_ITEM_GOLD) osk_ui_notice("You cannot favorite that item.");
        else osk_favorite_toggle(s->form), fill_list();
        osk_ui_help_first(OSK_HELP_FAVORITES);
    }
    return 0;
}
static void inv_tick(f32 dt) {
    (void)dt;
    if (V.rev != osk_inv_player()->revision) fill_list();
}
const SwfMenu swf_menu_inventory = {inv_open, inv_request, inv_buttons, inv_tick, NULL, NULL};

/* ---- containers ---- */
static void cont_open(void) {
    V.barter = 0;
    open_lists(ui_inv_container(NULL));
    SwfVal m = swf_path(W.p, "Menu_mc");
    if (m.t == SWF_OBJ) {
        if (V.pickpocket) swfm_setb(m, "isPickpocket", 1);
        swfm_setb(m, "bNPCMode", V.pickpocket || ui_inv_trades()); /* no "Take All" (TESV.exe 0x84ba92) */
    }
    swfm_call("Menu_mc.ShowItemsList", 0, NULL);
}
static void cont_close(void) {
    V.pickpocket = 0;
}
static int try_pickpocket_transfer(const OskInvStack *s, int from_cont, u32 idx, s32 qty) {
    if (!V.pickpocket || !s) return 1;
    OskItemInfo it;
    const u32 form = s->form; /* the stack is gone when all of it moves */
    osk_items_get(form, &it);
    const s32 most = from_cont ? offered(s) : s->count, count = qty < 1 ? 1 : qty < most ? qty : most;
    if (count <= 0) return 1;
    const f32 chance = pick_chance(&it, count, s->flags, !from_cont, V.pp_target_skill, V.pp_sleeping, V.pp_detected);
    const f32 roll = (f32)(rand() % 100);
    if (roll < chance) {
        s32 moved = ui_inv_move(from_cont, idx, count);
        if (moved > 0) {
            osk_stat_add("Pockets Picked", 1);
            if (s_ui_pickpocket_cb) s_ui_pickpocket_cb(V.pp_target_ref, 1, form, moved, osk_s32_sat((s64)it.value * moved));
        }
        return 1;
    }
    osk_ui_notice("You've been caught pickpocketing.");
    if (s_ui_pickpocket_cb) s_ui_pickpocket_cb(V.pp_target_ref, 0, form, count, osk_s32_sat((s64)it.value * count));
    swfm_go(OSK_UI_NONE);
    return 0;
}

static void cont_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    if (item_request(n, id, argc, argv)) return;
    const int sel = selected();
    const OskInvStack *s = stack_of(sel);
    if (!strcmp(n, "ItemTransfer")) {
        if (s) {
            const s32 all = count_of(sel);
            if (!argc && !V.pickpocket && all >= osk_ui_quantity_threshold()) {
                Q_.kind = 2; Q_.cont = V.row[sel].cont; Q_.idx = V.row[sel].idx;
                osk_ui_open_quantity(NULL, 1, all, all, swf_qty_cb, NULL);
            } else {
                const s32 qty = argc ? (s32)swf_tonum(W.p, argv[0]) : 1;
                if (V.pickpocket) try_pickpocket_transfer(s, V.row[sel].cont, V.row[sel].idx, qty);
                else ui_inv_move(V.row[sel].cont, V.row[sel].idx, qty);
            }
        }
    } else if (!strcmp(n, "EquipItem")) {
        if (!s) return;
        const u32 form = s->form;
        if (V.row[sel].cont) {
            const s32 qty = argc > 1 ? (s32)swf_tonum(W.p, argv[1]) : 1;
            if (V.pickpocket) {
                if (!try_pickpocket_transfer(s, 1, V.row[sel].idx, qty)) return;
            } else if (ui_inv_move(1, V.row[sel].idx, qty) <= 0) {
                return;
            }
        }
        const OskInventory *p = osk_inv_player();
        for (u32 i = 0; i < p->n; i++)
            if (p->s[i].form == form) {
                ui_inv_activate_stack(i);
                break;
            }
    } else if (!strcmp(n, "TakeAllItems")) {
        if (V.pickpocket || ui_inv_trades()) return; /* (nobody hands over everything) */
        ui_inv_take_all();
        swfm_go(OSK_UI_NONE);
    } else if (!strcmp(n, "CloseMenu")) {
        swfm_go(OSK_UI_NONE);
    }
}
static int cont_buttons(u32 pressed) {
    if (pressed & OSK_BTN_START) {
        swfm_go(OSK_UI_NONE);
        return 1;
    }
    ui_swf_hands(pressed);
    if (pressed & OSK_BTN_SQUARE) swf_delegate(W.p, "XButtonPress", 0, NULL);
    return 0;
}
static void cont_tick(f32 dt) {
    if (!V.cont || ui_inv_update(OSK_UI_CONTAINER, 0, dt)) swfm_go(OSK_UI_NONE); /* a capture's automatic close */
    else if (V.rev != osk_inv_player()->revision || V.crev != V.cont->revision) fill_list();
}
const SwfMenu swf_menu_container = {cont_open, cont_request, cont_buttons, cont_tick, cont_close, NULL};

/* ---- buying and selling ---- */
static struct { u32 chest; f32 last_hours; } s_merch_visit[32];
static void barter_check_refresh(const OskUiBarter *b) {
    if (!b || !b->chest || !W.ctx) return;
    const f32 now = (f32)W.ctx->day * 24.f + W.ctx->hour;
    int slot = -1;
    for (int i = 0; i < (int)OSK_ARRAY_COUNT(s_merch_visit); i++) {
        if (s_merch_visit[i].chest == b->chest) { slot = i; break; }
        if (slot < 0 && !s_merch_visit[i].chest) slot = i;
    }
    if (slot < 0) slot = 0;
    if (s_merch_visit[slot].chest == b->chest) {
        if (now < s_merch_visit[slot].last_hours) s_merch_visit[slot].last_hours = now; /* an earlier save was loaded */
        if (now - s_merch_visit[slot].last_hours >= 48.f) {
            if (W.ctx->barter_refresh) W.ctx->barter_refresh(b->chest, b->base, now);
            s_merch_visit[slot].last_hours = now;
        }
    } else {
        s_merch_visit[slot].chest = b->chest;
        s_merch_visit[slot].last_hours = now;
    }
}

/* What this merchant asks for a thing of value 1, and gives for one. The Speech formula, its limits and the perks' own entries
 * are osk_merchant_prices; without them there come on top the bonuses the game keeps in the SpeechcraftMod and SpeechcraftPowerMod values, which
 * PerkSkillBoosts and AlchemySkillBoosts turn into buy x (1 - v / 100) and sell x (1 + v / 100). */
static void barter_prices(const OskUiBarter *b, f32 *buy, f32 *sell) {
    static OskRecGmstCache c[2];
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    /* entries with a condition on the merchant (Allure, the College's vendors) need to know who that is */
    const struct OskPerkOwner *perks = W.ctx && b->merchant_ref ? W.ctx->perks : NULL;
    osk_merchant_prices(skill(OSK_AV_SPEECHCRAFT), perks, b->merchant_ref, buy, sell); /* speech is not limited to 100 */
    if (!perks) { /* a caller that only knows which perks there are */
        *buy *= osk_perk_haggling_buy_mult(ui_has_perk_cb, NULL);
        *sell *= 1.f + osk_perk_haggling_bonus(ui_has_perk_cb, NULL);
        if ((b->opposite_sex || (W.ctx && W.ctx->barter_opposite_sex && W.ctx->barter_opposite_sex())) && ui_has_perk_cb(NULL, OSK_PERK_ALLURE))
            *buy *= OSK_PERK_ALLURE_BUY_MULT, *sell *= OSK_PERK_ALLURE_SELL_MULT;
    }
    const f32 boost = perks ? 0.f : (eb.fortify_barter + s_ui_bless_barter_bonus) * 0.01f;
    *buy = fmaxf(*buy * (1.f - boost), fmaxf(osk_rec_gmst_f32_cached(&c[0], "fMinBuyMult", 1.05f), 1.f));
    *sell = fminf(*sell * (1.f + boost), fminf(osk_rec_gmst_f32_cached(&c[1], "fMaxSellMult", 1.f), 1.f));
}

static void barter_open(void) {
    const OskUiBarter *b = ui_inv_barter();
    f32 buy, sell;
    barter_check_refresh(b);
    barter_prices(b, &buy, &sell);
    V.barter = 1;
    V.pickpocket = 0;
    open_lists(ui_inv_container(NULL));
    SwfVal a[2] = {swf_num(buy), swf_num(sell)};
    swf_delegate(W.p, "SetBarterMultipliers", 2, a);
    swfm_call("Menu_mc.ShowItemsList", 0, NULL);
}
static void barter_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    if (item_request(n, id, argc, argv)) return;
    const int sel = selected();
    if (!strcmp(n, "ItemSelect") && argc > 1) {
        const s32 all = count_of(sel), asked = (s32)swf_tonum(W.p, argv[0]), count = asked < all ? asked : all, each = (s32)swf_tonum(W.p, argv[1]);
        const OskInvStack *s = stack_of(sel);
        if (sel >= 0 && count <= 0 && s && all >= osk_ui_quantity_threshold()) {
            Q_.kind = 3; Q_.cont = V.row[sel].cont; Q_.idx = V.row[sel].idx; Q_.each = each;
            osk_ui_open_quantity(NULL, 1, all, 1, swf_qty_cb, NULL);
        } else if (sel >= 0 && trade(V.row[sel].cont, V.row[sel].idx, count > 0 ? count : 1, each) > 0) {
            fill_list();
        }
    } else if (!strcmp(n, "GetRawDealWarningString") && argc) {
        char t[96];
        const char *shop;
        snprintf(t, sizeof t, ui_say("Transaction value: %d gold.\nVendor only has %d gold."), (int)swf_tonum(W.p, argv[0]), (int)ui_swf_shop(&shop));
        SwfVal s = swfm_str(t);
        swf_respond(W.p, id, 1, &s);
    } else if (!strcmp(n, "CloseMenu")) {
        swfm_go(OSK_UI_NONE);
    }
}
static void barter_tick(f32 dt) {
    (void)dt;
    if (!V.cont) swfm_go(OSK_UI_NONE);
    else if (V.rev != osk_inv_player()->revision || V.crev != V.cont->revision) fill_list();
}
const SwfMenu swf_menu_barter = {barter_open, barter_request, inv_start, barter_tick, NULL, NULL};

/* ---- GiftMenu (followers, spouses, children) ---------------------------------------------------------------------- */
static void gift_open(void) {
    V.barter = 0;
    V.gift = 1;
    V.pickpocket = 0;
    open_lists(NULL);
    const OskUiGift *g = ui_inv_gift();
    if (g && g->name) {
        SwfVal nm = swfm_str(g->name);
        swf_delegate(W.p, "SetRecipientName", 1, &nm);
    }
    swfm_call("Menu_mc.ShowItemsList", 0, NULL);
}
static void gift_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    if (item_request(n, id, argc, argv)) return;
    const int sel = selected();
    const OskInvStack *s = stack_of(sel);
    if (!strcmp(n, "ItemSelect") || !strcmp(n, "GiveItem")) {
        if (sel >= 0 && s) {
            const s32 count = argc ? (s32)swf_tonum(W.p, argv[0]) : 0;
            if (count <= 0 && s->count >= osk_ui_quantity_threshold()) {
                Q_.kind = 4; Q_.idx = V.row[sel].idx;
                osk_ui_open_quantity(NULL, 1, s->count, 1, swf_qty_cb, NULL);
            } else if (ui_inv_give_gift(V.row[sel].idx, count > 0 ? count : 1) > 0) {
                fill_list();
            }
        }
    } else if (!strcmp(n, "CloseMenu")) {
        swfm_go(OSK_UI_NONE);
    }
}
static void gift_close(void) { V.gift = 0; }
static void gift_tick(f32 dt) {
    (void)dt;
    if (V.rev != osk_inv_player()->revision) fill_list();
}
const SwfMenu swf_menu_gift = {gift_open, gift_request, inv_start, gift_tick, gift_close, NULL};

/* ---- the four-way menu -------------------------------------------------------------------------------------------- */
/* A word longer than its place ("ПРЕДМЕТЫ", where "ITEMS" stood) gives up the wide gaps between its letters before their size. */
static void tween_label(const char *path) {
    const SwfVal f = swf_path(W.p, path);
    if (f.t != SWF_OBJ) return;
    swfm_sets(f, "textAutoSize", "none");
    for (int gap = 5; gap >= 0 && swf_tonum(W.p, swf_get(W.p, f, "textWidth")) > swf_tonum(W.p, swf_get(W.p, f, "_width")) - 3.0; gap--) {
        SwfVal fmt = swf_object(W.p);
        swfm_setn(fmt, "letterSpacing", gap);
        swf_method(W.p, f, "setTextFormat", 1, &fmt);
    }
    swfm_sets(f, "textAutoSize", "shrink");
}
static void tween_open(void) {
    ui_swf_sound("UIMenuActive");
    char date[96];
    swfm_date(date, sizeof date, W.ctx->hour, W.ctx->day);
    swfm_call("TweenMenu_mc.InitExtensions", 0, NULL);
    const OskPlayerSkills *sk = W.ctx->skills;
    SwfVal a[4] = {swf_bool(osk_ui_level_ready(W.ctx)), swfm_str(date), swf_num(sk ? sk->level : 1), swf_num(0)};
    if (sk) {
        a[3] = swf_num(100.0 * (double)osk_skills_level_progress(sk));
    }
    swf_delegate(W.p, "StartOpenMenuAnim", 4, a);
    tween_label("TweenMenu_mc.Selections_mc.SkillsText_mc.textField");
    tween_label("TweenMenu_mc.Selections_mc.MagicText.MagicTextInstance");
    tween_label("TweenMenu_mc.Selections_mc.InventoryText.ItemsTextInstance");
    tween_label("TweenMenu_mc.Selections_mc.MapText.MapTextInstance");
}
static void tween_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    (void)id;
    if (!strcmp(n, "OpenHighlightedMenu") && argc) {
        switch ((int)swf_tonum(W.p, argv[0])) {
        case 1: swfm_go(OSK_UI_SKILLS); break;
        case 2:
            swfm_go(OSK_UI_MAGIC);
            break;
        case 3: swfm_go(OSK_UI_INVENTORY); break;
        case 4: swfm_go(OSK_UI_MAP); break;
        default: break;
        }
    } else if (!strcmp(n, "CloseMenu")) {
        swfm_go(OSK_UI_NONE);
    }
}
static int tween_buttons(u32 pressed) {
    if (pressed & OSK_BTN_START) {
        swfm_go(OSK_UI_NONE);
        return 1;
    }
    return 0;
}
const SwfMenu swf_menu_tween = {tween_open, tween_request, tween_buttons, NULL, NULL, NULL};
