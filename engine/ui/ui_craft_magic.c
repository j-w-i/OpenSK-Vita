/* The alchemy lab and the enchanter (ui_swf_craft.h). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>

#include "game/num.h"
#include "game/perks.h"
#include "game/skills.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_craft.h"

#define W ui_swf

static void names_of(u32 mgef, char *out, u32 cap) { ui_mgef_name(mgef, out, cap); }
static f32 ranks(const u32 *perk, u32 n, f32 each) { /* each of them adds this much */
    f32 k = 1.f;
    for (u32 i = 0; i < n; i++)
        if (craft_perk(perk[i])) k += each;
    return k;
}

/* ---- alchemy ------------------------------------------------------------------------------------------------------ */
#define PICKS 3
#define MAX_FX 60
#define ALL_INGREDIENTS 0xFFFFFFFFu
static struct {
    u32 pick[PICKS], n;      /* ingredients in the pot */
    u32 fx[MAX_FX], nfx;     /* the effects with a category: number i + 1 */
    char name[MAX_FX][40];
} A;

static u32 fx_number(u32 mgef) {
    char name[40];
    names_of(mgef, name, sizeof name);
    for (u32 i = 0; i < A.nfx; i++)
        if (!strcmp(A.name[i], name)) return i + 1;
    return 0;
}
static int picked(u32 form) {
    for (u32 i = 0; i < A.n; i++)
        if (A.pick[i] == form) return 1;
    return 0;
}
static int fx_order(const void *a, const void *b) { return strcasecmp(a, b); }
static void find_effects(void) { /* what the player knows of what they carry */
    const OskInventory *inv = osk_inv_player();
    A.nfx = 0;
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (inv->s[i].kind != OSK_ITEM_INGREDIENT) continue;
        osk_items_get(inv->s[i].form, &it);
        for (u32 k = 0; k < it.effect_count && A.nfx < MAX_FX; k++)
            if (osk_ingr_known(it.form) >> k & 1 && !fx_number(it.effects[k].mgef)) names_of(it.effects[k].mgef, A.name[A.nfx++], sizeof A.name[0]);
    }
    qsort(A.name, A.nfx, sizeof A.name[0], fx_order);
}
static void alchemy_open(void) {
    A.n = 0;
    find_effects();
}
static void alchemy_categories(void) {
    SwfVal a[3 * (MAX_FX + 1)];
    int n = 0;
    for (u32 i = 0; i <= A.nfx; i++) {
        char up[40] = "INGREDIENTS";
        for (u32 k = 0; i && (up[k] = A.name[i - 1][k]); k++)
            if (up[k] >= 'a' && up[k] <= 'z') up[k] -= 32;
        a[n++] = swfm_str(up);
        a[n++] = swf_num(i ? i : ALL_INGREDIENTS);
        a[n++] = swf_bool(1);
    }
    swfm_call("Menu.InventoryLists.SetCategoriesList", n, a);
}
static void alchemy_rows(void) {
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++) {
        OskItemInfo it;
        if (inv->s[i].kind != OSK_ITEM_INGREDIENT) continue;
        osk_items_get(inv->s[i].form, &it);
        u32 flag = 0;
        for (u32 k = 0; k < it.effect_count && k < 4; k++)
            if (osk_ingr_known(it.form) >> k & 1) flag |= fx_number(it.effects[k].mgef) << (8 * k);
        CraftRow *r = craft_add(it.form, (u32)inv->s[i].count, flag);
        if (!r) break;
        r->on = (u8)picked(it.form);
        r->ok = r->on || A.n < PICKS;
    }
    craft_sort();
}

typedef struct Fx { u32 mgef, flags; f32 mag, cost; u32 dur; } Fx;
#define PERK_PURITY 0x0005821Du
static const u32 k_alchemist[] = {0xBE127, 0xC07CA, 0xC07CB, 0xC07CC, 0xC07CD};
f32 ui_alchemy_power(f32 skill, f32 perks, f32 fortify_pct) {
    return ui_gmst_f("fAlchemyIngredientInitMult", 4.f) * (1.f + (ui_gmst_f("fAlchemySkillFactor", 1.5f) - 1.f) * skill / 100.f) * perks *
           (1.f + fortify_pct * 0.01f);
}
static Fx brewed(const OskItemEffect *e) {
    OskRecMgef m;
    Fx f = {e->mgef, 0, e->magnitude, 0, e->duration};
    if (!ui_row("MGEF", e->mgef, &m, sizeof m)) return f;
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    f32 power = ui_alchemy_power(craft_skill(), ranks(k_alchemist, OSK_ARRAY_COUNT(k_alchemist), 0.2f), eb.fortify_alchemy);
    const int hostile = (m.flags & (OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL)) != 0;
    if (!hostile && (m.actor_value == OSK_AV_IDX_HEALTH || m.actor_value == OSK_AV_IDX_MAGICKA || m.actor_value == OSK_AV_IDX_STAMINA) &&
        craft_perk(OSK_PERK_PHYSICIAN))
        power *= 1.25f;
    if (!hostile && craft_perk(OSK_PERK_BENEFACTOR)) power *= 1.25f;
    if (hostile && craft_perk(OSK_PERK_POISONER)) power *= 1.25f;
    f.flags = m.flags;
    if (m.flags & OSK_MGEF_F_POWER_MAGNITUDE) f.mag = roundf(f.mag * power);
    if (m.flags & OSK_MGEF_F_POWER_DURATION) f.dur = osk_u32_of(roundf((f32)f.dur * power));
    f.cost = m.base_cost * powf(f.mag < 1.f ? 1.f : f.mag, 1.1f) * powf(f.dur ? (f32)f.dur / 10.f : 1.f, 1.1f);
    return f;
}
/* What the pot makes: 0 = nothing. known: the player knows why. */
static int brew(OskMadeItem *m, int *known) {
    OskItemInfo it[PICKS];
    Fx out[8];
    u32 n = 0;
    f32 value = 0.f;
    *known = 1;
    for (u32 i = 0; i < A.n; i++) osk_items_get(A.pick[i], &it[i]);
    for (u32 i = 0; i < A.n; i++)
        for (u32 k = 0; k < it[i].effect_count; k++) {
            const u32 mgef = it[i].effects[k].mgef;
            u32 seen = 0, knows = 0, at = 0;
            Fx best = {0};
            while (at < n && out[at].mgef != mgef) at++;
            if (at < n || n == OSK_ARRAY_COUNT(out)) continue;
            for (u32 j = 0; j < A.n; j++)
                for (u32 e = 0; e < it[j].effect_count; e++) {
                    if (it[j].effects[e].mgef != mgef) continue;
                    const Fx f = brewed(&it[j].effects[e]);
                    if (!seen || f.cost > best.cost) best = f;
                    seen++;
                    knows += osk_ingr_known(it[j].form) >> e & 1;
                    break;
                }
            if (seen < 2) continue;
            if (knows < 2) *known = 0;
            out[n++] = best;
            value += floorf(best.cost);
        }
    if (!n) return 0;
    for (u32 i = 1; i < n; i++) /* the strongest first */
        for (u32 k = i; k && out[k].cost > out[k - 1].cost; k--) {
            const Fx t = out[k];
            out[k] = out[k - 1];
            out[k - 1] = t;
        }
    const int bad = (out[0].flags & OSK_MGEF_F_HOSTILE) != 0;
    if (craft_perk(PERK_PURITY)) {
        /* Purity (Alchemy 100): remove all negative effects from potions and all positive effects from poisons. */
        u32 kept = 0;
        value = 0.f;
        for (u32 i = 0; i < n; i++) {
            const int fx_bad = (out[i].flags & OSK_MGEF_F_HOSTILE) != 0;
            if (fx_bad != bad) continue;
            out[kept++] = out[i];
            value += floorf(out[i].cost);
        }
        n = kept;
        if (!n) return 0;
    }
    char name[40];
    names_of(out[0].mgef, name, sizeof name);
    memset(m, 0, sizeof *m);
    m->kind = bad ? OSK_ITEM_POISON : OSK_ITEM_POTION;
    m->n = (u8)(n < OSK_ITEM_EFFECTS ? n : OSK_ITEM_EFFECTS);
    for (u32 i = 0; i < m->n; i++) {
        m->fx[i].mgef = out[i].mgef;
        m->fx[i].magnitude = out[i].mag;
        m->fx[i].duration = out[i].dur;
    }
    m->value = value > 1.f ? osk_s32_of(value) : 1;
    snprintf(m->name, sizeof m->name, "%s%.30s", bad ? "Poison of " : "Potion of ", name);
    return 1;
}
static u32 bottle(const OskMadeItem *m) { /* the game's own potion with that effect, for its looks */
    static u32 last, form;
    if (last == m->fx[0].mgef && form) return form;
    last = m->fx[0].mgef;
    form = m->kind == OSK_ITEM_POISON ? 0x00073F31u : 0x0003EADDu;
    const OskRecLookup *t = ui_tab("ALCH");
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskItemInfo it;
        if (osk_items_get(t->keys[i], &it) && it.kind == m->kind && it.effect_count && it.effects[0].mgef == m->fx[0].mgef) {
            form = it.form;
            break;
        }
    }
    return form;
}
static void alchemy_show(const CraftRow *r) {
    OskMadeItem m;
    OskItemInfo it;
    int known;
    const int makes = A.n >= 2 && brew(&m, &known);
    craft_can(A.n >= 2);
    craft.item = 0;
    if (A.n >= 2) {
        memset(&it, 0, sizeof it);
        if (makes && known) {
            m.base = 0x0003EADDu;
            osk_item_preview(&m, &it);
        } else {
            it.kind = OSK_ITEM_POTION;
            it.weight = 0.5f;
            snprintf(it.name, sizeof it.name, "Potion of Unknown Effect");
        }
        SwfVal card = ui_swf_item_card(&it, 1, 0);
        if (!makes || !known) swfm_sets(card, "effects", "Unknown Effect");
        craft_card(card);
        ui_swf.item = craft.item = makes && known ? bottle(&m) : 0x0003EADDu;
    } else if (r) {
        osk_items_get(r->form, &it);
        craft_card(ui_swf_item_card(&it, (s32)r->count, 0));
    }
    craft_keys(r && r->on ? "Remove" : "Add", A.n > 0);
    OskItemInfo in[PICKS];
    CraftPart p[PICKS] = {{"Ingredient", 1, 0}, {"Ingredient", 1, 0}, {"Optional", 1, 0}};
    for (u32 i = 0; i < A.n; i++) {
        osk_items_get(A.pick[i], &in[i]);
        p[i] = (CraftPart){in[i].name, 1, 1};
    }
    craft_list("Requires", p, PICKS, 0);
}
static void alchemy_choose(CraftRow *r) {
    if (r->on) {
        u32 k = 0;
        for (u32 i = 0; i < A.n; i++)
            if (A.pick[i] != r->form) A.pick[k++] = A.pick[i];
        A.n = k;
    } else if (A.n < PICKS)
        A.pick[A.n++] = r->form;
    else
        return;
    for (u32 i = 0; i < craft.n; i++) craft.row[i].on = (u8)picked(craft.row[i].form), craft.row[i].ok = craft.row[i].on || A.n < PICKS;
    craft_redraw();
}
static void alchemy_clear(void) {
    A.n = 0;
    craft_refresh();
}
static void alchemy_craft(void) {
    OskMadeItem m;
    int known;
    if (A.n < 2) return;
    const int makes = brew(&m, &known);
    u32 form = 0;
    char found[900], fx[40];
    u32 f = (u32)snprintf(found, sizeof found, "<font color='#999999'>Created %s\n\nDiscovered effects:", makes ? m.name : "");
    const u32 none = f;
    if (makes) {
        m.base = bottle(&m);
        form = osk_items_make(&m);
        if (!form || osk_inv_add(osk_inv_player(), form, 1, 0) <= 0) { /* the ingredients stay */
            osk_ui_notice("Inventory is full.");
            return;
        }
        for (u32 i = 0; i < A.n; i++) {
            OskItemInfo it, o;
            osk_items_get(A.pick[i], &it);
            for (u32 e = 0; e < it.effect_count; e++)
                for (u32 j = 0; j < A.n; j++) {
                    osk_items_get(A.pick[j], &o);
                    for (u32 k = 0; j != i && k < o.effect_count; k++) {
                        if (o.effects[k].mgef != it.effects[e].mgef || osk_ingr_known(it.form) >> e & 1) continue;
                        osk_ingr_learn(it.form, 1u << e);
                        names_of(it.effects[e].mgef, fx, sizeof fx);
                        if (f < sizeof found) f += (u32)snprintf(found + f, sizeof found - f, "\n<font color='#FFFFFF'>%s</font> (%s)", fx, it.name);
                    }
                }
        }
    }
    for (u32 i = 0; i < A.n; i++) osk_inv_remove(osk_inv_player(), A.pick[i], 1);
    u32 k = 0;
    for (u32 i = 0; i < A.n; i++)
        if (osk_inv_count(osk_inv_player(), A.pick[i]) > 0) A.pick[k++] = A.pick[i];
    A.n = k;
    if (form) {
        craft_done((f32)m.value, form, 1);
        if (f > none && f + 8 < sizeof found) {
            memcpy(found + f, "</font>", 8);
            osk_ui_box(found, NULL, 0, NULL, NULL);
        }
    } else
        osk_ui_notice("Potion creation failed");
    find_effects();
    alchemy_categories();
    craft_refresh();
}
const CraftMode craft_mode_alchemy = {"Alchemy", "Combine ingredients to make potions", "Add", 1, alchemy_open, alchemy_categories, alchemy_rows, alchemy_show, alchemy_choose, alchemy_craft, alchemy_clear};

/* ---- enchanting --------------------------------------------------------------------------------------------------- */
#define KW_DISALLOW_ENCHANT 0x000C27BDu /* MagicDisallowEnchanting */
enum { TAKE, ITEM, ENCH, SOUL, KINDS }; /* categories; CraftRow.what */
static struct {
    u32 pick[KINDS];
    u32 pick_ench2;      /* second enchantment (Extra Effect perk) */
    f32 fill;            /* how strong a weapon's enchantment is made, of the most the player can do */
    f32 was;             /* before the slider came up */
    f32 max;             /* the slider's top: the magnitude of the dearest effect at its best */
    int slider;          /* it is up */
    char custom_name[44];
} E;
static const char *const k_soul[] = {"", "Petty", "Lesser", "Common", "Greater", "Grand"};
static const f32 k_charge[] = {0, 250, 500, 1000, 2000, 3000};

void craft_enchant_set_name(const char *name) {
    if (!name) E.custom_name[0] = 0;
    else snprintf(E.custom_name, sizeof E.custom_name, "%s", name);
}

static int item_disallows_enchanting(u32 form) {
    u32 kw[24];
    const u32 n = ui_item_keywords(osk_item_base(form), kw, OSK_ARRAY_COUNT(kw));
    for (u32 i = 0; i < n; i++)
        if (kw[i] == KW_DISALLOW_ENCHANT) return 1;
    return 0;
}

static u32 base_of(u32 ench) {
    OskRecEnch e;
    if (!ench || !ui_row("ENCH", ench, &e, sizeof e)) return 0;
    return e.base_enchantment ? e.base_enchantment : ench;
}
static int fits(u32 ench, u32 item) {
    OskRecEnch e;
    if (!ench || !item) return 1;
    const int weapon = osk_items_kind(item) == OSK_ITEM_WEAPON;
    if (!ui_row("ENCH", ench, &e, sizeof e) || weapon != (e.delivery == 1)) return 0;
    return !e.worn_restrictions || ui_item_in_list(osk_item_base(item), weapon ? "WEAP" : "ARMO", e.worn_restrictions);
}
static void enchant_open(void) {
    memset(&E, 0, sizeof E);
    E.fill = 1.f;
}
static void enchant_categories(void) {
    SwfVal a[] = {swfm_str("Disenchant"), swf_num(1 << TAKE), swf_bool(1), swfm_str(""), swf_num(0), swf_bool(1), swfm_str("Item"), swf_num(1 << ITEM), swf_bool(1),
                  swfm_str("Enchantment"), swf_num(1 << ENCH), swf_bool(1), swfm_str("Soul Gem"), swf_num(1 << SOUL), swf_bool(1)};
    swfm_call("Menu.InventoryLists.SetCategoriesList", (int)OSK_ARRAY_COUNT(a), a);
}
static void state(CraftRow *r) {
    r->on = r->what == ENCH ? (E.pick[ENCH] == r->form || E.pick_ench2 == r->form) : (r->what != TAKE && E.pick[r->what] == r->form);
    r->ok = r->what == TAKE ? !osk_ench_known(base_of(ui_item_ench(r->form)))
            : r->what == ITEM ? (fits(E.pick[ENCH], r->form) && (!E.pick_ench2 || fits(E.pick_ench2, r->form)))
            : r->what == ENCH ? fits(r->form, E.pick[ITEM])
            : 1;
}
static void enchant_rows(void) {
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++) {
        const OskInvStack *s = &inv->s[i];
        const OskMadeItem *made = osk_item_made(s->form);
        int what = -1;
        if (s->kind == OSK_ITEM_WEAPON || s->kind == OSK_ITEM_ARMOR) {
            const u32 e = ui_item_ench(s->form);
            OskRecEnch r;
            if (!e) what = ITEM;
            else if (!(made && made->ench) && !item_disallows_enchanting(s->form) && ui_row("ENCH", e, &r, sizeof r))
                what = TAKE;
        } else if (s->kind == OSK_ITEM_SOULGEM && osk_inv_soulgem_soul_level(s->form) > 0)
            what = SOUL;
        CraftRow *r = what >= 0 ? craft_add(s->form, (u32)s->count, 1u << what) : NULL;
        if (!r) continue;
        r->what = (u8)what;
        if (what == SOUL) {
            const u8 slv = osk_inv_soulgem_soul_level(s->form);
            OskItemInfo it;
            osk_items_get(s->form, &it);
            snprintf(r->name, sizeof r->name, "%.40s (%s)", it.name, k_soul[slv < 6 ? slv : 5]);
        }
        state(r);
    }
    u32 ench[128];
    const u32 n = osk_ench_list(ench, OSK_ARRAY_COUNT(ench));
    for (u32 i = 0; i < n; i++) {
        OskRecEnch e;
        CraftRow *r = ui_row("ENCH", ench[i], &e, sizeof e) ? craft_add(ench[i], 1, 1u << ENCH) : NULL;
        if (!r) continue;
        r->what = ENCH;
        ui_strp(e.name, r->name, sizeof r->name);
        state(r);
    }
    craft_sort();
}
static const u32 k_enchanter[] = {0xBEE97, 0xC367C, 0xC367D, 0xC367E, 0xC367F};
/* Exact Skyrim LE quadratic enchanting skill curve + Fortify Enchanting + Enchanter ranks. */
f32 ui_enchant_strength(f32 skill, f32 fortify_pct, f32 perks) {
    const f32 sk = fmaxf(0.f, skill * (1.f + fortify_pct * 0.01f));
    const f32 t = fmaxf((sk - 14.0f) / 85.0f, 0.01f);
    return (1.f + (ui_gmst_f("fEnchantingSkillFactor", 1.25f) - 1.f) * (sk / 100.f) * t) * perks;
}
static f32 enchanting_strength(void) {
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    return ui_enchant_strength(craft_skill(), eb.fortify_enchanting, ranks(k_enchanter, OSK_ARRAY_COUNT(k_enchanter), 0.2f));
}
static u32 effects_of_cap(u32 ench, f32 strength, OskItemEffect *out, u32 cap) {
    OskRecEnch e;
    u32 raw[OSK_ITEM_EFFECTS * 4];
    if (!ui_row("ENCH", ench, &e, sizeof e) || !cap) return 0;
    const u32 lim = cap < OSK_ITEM_EFFECTS ? cap : OSK_ITEM_EFFECTS;
    const u32 n = osk_rec_lookup_list(ui_tab("ENCH"), e.effects, 4, raw, lim);
    for (u32 i = 0; i < n; i++) {
        f32 mag;
        memcpy(&mag, &raw[i * 4 + 1], 4);
        f32 pm = 1.f;
        OskRecMgef gm;
        if (ui_row("MGEF", raw[i * 4], &gm, sizeof gm)) {
            if (gm.resist_av == 41 && craft_perk(OSK_PERK_FIRE_ENCH)) pm *= 1.25f;
            else if (gm.resist_av == 43 && craft_perk(OSK_PERK_FROST_ENCH)) pm *= 1.25f;
            else if (gm.resist_av == 42 && craft_perk(OSK_PERK_STORM_ENCH)) pm *= 1.25f;
            if (osk_av_is_skill(gm.actor_value) && craft_perk(OSK_PERK_INSIGHT_ENCH)) pm *= 1.25f;
            if ((gm.actor_value == OSK_AV_IDX_HEALTH || gm.actor_value == OSK_AV_IDX_MAGICKA || gm.actor_value == OSK_AV_IDX_STAMINA) &&
                !(gm.flags & OSK_MGEF_F_DETRIMENTAL) && craft_perk(OSK_PERK_CORPUS_ENCH))
                pm *= 1.25f;
        }
        mag *= strength * pm;
        out[i] = (OskItemEffect){0};
        out[i].mgef = raw[i * 4];
        out[i].magnitude = mag > 1.f ? floorf(mag + 1e-3f) : mag > 0.f ? 1.f : 0.f;
        out[i].duration = raw[i * 4 + 3];
    }
    return n;
}
static u32 soul(void) {
    const u8 lv = E.pick[SOUL] ? osk_inv_soulgem_soul_level(E.pick[SOUL]) : 0;
    return lv < 6 ? lv : 5;
}
/* fEnchantingSkillCostMult * cost^fEnchantingCostExponent * (1 - (fEnchantingSkillCostBase * skill)^fEnchantingSkillCostScale) */
f32 ui_enchant_strike_cost(f32 cost_sum, f32 skill) {
    return osk_ench_crafted_cost(cost_sum, skill);
}
f32 ui_enchant_max_charge(u32 soul) { return k_charge[soul < OSK_ARRAY_COUNT(k_charge) ? soul : OSK_ARRAY_COUNT(k_charge) - 1u]; }
/* cost of an effect in an enchantment: base * magnitude^1.1 * (seconds / 10)^1.1, as the ENCH records' own costs */
static f32 effect_cost(u32 mgef, f32 mag, u32 dur) {
    OskRecMgef g;
    if (!ui_row("MGEF", mgef, &g, sizeof g)) return 0.f;
    return g.base_cost * powf(mag < 1.f ? 1.f : mag, 1.1f) * (dur ? powf((f32)dur * 0.1f, 1.1f) : 1.f);
}
static f32 ench_cost(u32 ench, f32 fill) {
    OskRecEnch e;
    u32 raw[OSK_ITEM_EFFECTS * 4];
    f32 sum = 0.f;
    if (!ench || !ui_row("ENCH", ench, &e, sizeof e)) return 0.f;
    const u32 n = osk_rec_lookup_list(ui_tab("ENCH"), e.effects, 4, raw, OSK_ITEM_EFFECTS);
    for (u32 i = 0; i < n; i++) {
        f32 mag;
        memcpy(&mag, &raw[i * 4 + 1], 4);
        sum += effect_cost(raw[i * 4], mag, raw[i * 4 + 3]) * (mag > 0.f ? fill : 1.f);
    }
    return sum;
}
static int enchanted(OskMadeItem *m) {
    if (!E.pick[ITEM] || !E.pick[ENCH]) return 0;
    const OskMadeItem *was = osk_item_made(E.pick[ITEM]);
    const int weapon = osk_items_kind(E.pick[ITEM]) == OSK_ITEM_WEAPON;
    const f32 soul_cap = soul() ? k_charge[soul()] : k_charge[5];
    const f32 soul_frac = soul_cap / k_charge[5];
    /* Skyrim LE: armor scales magnitude by soul gem fraction; weapons scale MAX CHARGE by soul gem size & magnitude by the slider only. */
    const f32 fill = weapon ? E.fill : soul_frac;
    const f32 str = fill * enchanting_strength();
    memset(m, 0, sizeof *m);
    if (was) *m = *was;
    m->base = osk_item_base(E.pick[ITEM]);
    m->ench = E.pick[ENCH];
    m->ench2 = craft_perk(OSK_PERK_EXTRA_EFFECT) ? E.pick_ench2 : 0;
    u32 n = effects_of_cap(m->ench, str, m->fx, OSK_ITEM_EFFECTS);
    if (m->ench2 && n < OSK_ITEM_EFFECTS)
        n += effects_of_cap(m->ench2, str, m->fx + n, OSK_ITEM_EFFECTS - n);
    m->n = (u8)n;
    if (E.custom_name[0]) snprintf(m->name, sizeof m->name, "%s", E.custom_name);
    if (weapon) m->max_charge = soul_cap;
    /* of the enchantment as its record has it: a better enchanter's hits are stronger, not dearer; the slider makes both less */
    m->charge_cost = fmaxf(1.f, floorf(ui_enchant_strike_cost(ench_cost(m->ench, fill) + ench_cost(m->ench2, fill), craft_skill()) + 0.5f));
    m->value = 0; /* from the charge and the cost (inv_made_info) */
    return 1;
}
/* The soul is enough for one hit; if not as strong as picked, then at the weakest. */
static int enough_charge(void) {
    OskMadeItem m;
    if (!enchanted(&m) || osk_items_kind(E.pick[ITEM]) != OSK_ITEM_WEAPON || m.max_charge >= m.charge_cost) return 1;
    if (!(E.max > 1.f)) return 0;
    const f32 was = E.fill;
    E.fill = 1.f / E.max;
    if (enchanted(&m) && m.max_charge >= m.charge_cost) return 1;
    E.fill = was;
    return 0;
}
/* The magnitude of the dearest effect at the player's best: what the slider goes up to. */
static f32 strongest(void) {
    OskItemEffect f[OSK_ITEM_EFFECTS];
    f32 best = 0.f, mag = 0.f;
    const u32 n = effects_of_cap(E.pick[ENCH], enchanting_strength(), f, OSK_ITEM_EFFECTS);
    for (u32 i = 0; i < n; i++) {
        const f32 c = effect_cost(f[i].mgef, f[i].magnitude, f[i].duration);
        if (c > best) best = c, mag = f[i].magnitude;
    }
    return mag;
}
/* A weapon and an enchantment are picked: how strong is asked with the movie's own slider (0x851750). */
static void slider_open(void) {
    if (E.slider || !E.pick[ITEM] || !E.pick[ENCH] || osk_items_kind(E.pick[ITEM]) != OSK_ITEM_WEAPON || !(E.max > 1.f)) return;
    const f32 step = E.max > ui_gmst_f("fEnchantingRuleOfTen", 120.f) ? 10.f : E.max > ui_gmst_f("fEnchantingRuleOfFive", 60.f) ? 5.f
                     : E.max > ui_gmst_f("fEnchantingRuleOfTwo", 30.f) ? 2.f : 1.f;
    SwfVal a[4] = {swf_num(E.max), swf_num(1), swf_num(floorf(E.fill * E.max + 0.5f)), swf_num(step)};
    E.slider = 1;
    E.was = E.fill;
    swfm_call("Menu.ShowSlider", 4, a);
}
static void enchant_show(const CraftRow *r);
int craft_enchant_request(const char *n, int argc, const SwfVal *argv) {
    OskMadeItem m;
    if (craft.mode != &craft_mode_enchant || !E.slider) return 0;
    if (!strcmp(n, "CalculateCharge") && argc) {
        const f32 before = E.fill, v = (f32)swf_tonum(W.p, argv[0]);
        if (v == v) E.fill = osk_f32_in(v, 1.f, E.max) / E.max;
        if (E.pick[SOUL] && enchanted(&m) && m.max_charge < m.charge_cost) {
            SwfVal back = swf_num(floorf(before * E.max + 0.5f));
            E.fill = before;
            osk_ui_notice("Insufficient charge for enchantment");
            swfm_call("Menu.SetSliderValue", 1, &back);
        }
    } else if (!strcmp(n, "SliderClose")) { /* taken or not; how strong is as CalculateCharge said last */
        if (!argc || !swf_tobool(W.p, argv[0])) E.fill = E.was;
        E.slider = 0;
    } else
        return 0;
    enchant_show(craft.sel >= 0 && craft.sel < (int)craft.n ? &craft.row[craft.sel] : NULL);
    return 1;
}
int craft_enchant_busy(void) { return craft.mode == &craft_mode_enchant && E.slider; }
static void enchant_show(const CraftRow *r) {
    const int all = E.pick[ITEM] && E.pick[ENCH] && E.pick[SOUL];
    OskMadeItem m;
    OskItemInfo it;
    static const CraftRow none = {.what = ENCH};
    static const char *const part[] = {"Item", "Enchantment", "Soul Gem"};
    char names[3][64];
    CraftPart p[3];
    craft_can(all);
    for (u32 i = 0; i < 3; i++) {
        OskRecEnch e;
        const u32 on = E.pick[ITEM + i];
        snprintf(names[i], sizeof names[i], "%s", part[i]);
        if (on && ITEM + i == ENCH) {
            if (ui_row("ENCH", on, &e, sizeof e)) ui_strp(e.name, names[i], sizeof names[i]);
        } else if (on)
            osk_items_get(on, &it), snprintf(names[i], sizeof names[i], "%s", it.name);
        p[i] = (CraftPart){names[i], 1, on != 0};
    }
    craft_list("Requires", p, 3, 0);
    craft.item = E.pick[ITEM] && (!r || r->what == ENCH || r->what == SOUL) ? E.pick[ITEM] : 0; /* what is in the making */
    if (craft.item) W.item = craft.item;
    if (!r && E.pick[ITEM]) r = &none;
    if (!r || r->what == TAKE) {
        if (!r) return;
        osk_items_get(r->form, &it);
        craft_card(ui_swf_item_card(&it, 1, 0));
        return;
    }
    /* what is picked, and over it what the list is on */
    const u32 form = r->what == ITEM && !E.pick[ITEM] ? r->form : E.pick[ITEM];
    if (form && !E.pick[ENCH] && !E.pick[SOUL] && (r->what == ITEM || r == &none)) {
        osk_items_get(form, &it);
        craft_card(ui_swf_item_card(&it, 1, 0));
        return;
    }
    SwfVal o = swf_object(W.p);
    char fx[400] = "", name[64] = "";
    UiEffect e[OSK_ITEM_EFFECTS];
    OskItemEffect f[OSK_ITEM_EFFECTS];
    u32 n = 0;
    if (enchanted(&m)) memcpy(f, m.fx, sizeof f), n = m.n;
    else if ((E.pick[ENCH] || r->what == ENCH) && r != &none)
        n = effects_of_cap(E.pick[ENCH] ? E.pick[ENCH] : r->form, enchanting_strength(), f, OSK_ITEM_EFFECTS);
    for (u32 i = 0; i < n; i++) e[i] = (UiEffect){f[i].mgef, f[i].magnitude, 0, f[i].duration};
    if (n) ui_effects_text(e, n, fx, sizeof fx);
    if (form) osk_items_get(form, &it); /* also under a typed name: "it" was the soul gem then */
    if (E.custom_name[0])
        snprintf(name, sizeof name, "%s", E.custom_name);
    else if (form)
        snprintf(name, sizeof name, "%s", it.name);
    else if (r->name[0])
        snprintf(name, sizeof name, "%s", r->name);
    swfm_setn(o, "type", 15);
    swfm_sets(o, "name", name);
    if (form && it.kind == OSK_ITEM_WEAPON) swfm_setn(o, "damage", swf_tonum(W.p, swf_get(W.p, ui_swf_item_card(&it, 1, 0), "damage")));
    else if (form) {
        SwfVal card = ui_swf_item_card(&it, 1, 0);
        swfm_setn(o, "armor", swf_tonum(W.p, swf_get(W.p, card, "armor")));
        swfm_sets(o, "skillText", swf_tostr(W.p, swf_get(W.p, card, "skillText")));
    } else if (r->what == SOUL || E.pick[SOUL]) {
        const u8 slv = osk_inv_soulgem_soul_level(E.pick[SOUL] ? E.pick[SOUL] : r->form);
        if (slv > 0) swfm_sets(o, "soulLVL", k_soul[slv < 6 ? slv : 5]);
    }
    swfm_sets(o, "effects", fx);
    if (E.pick[ITEM] && E.pick[ENCH] && osk_items_kind(E.pick[ITEM]) == OSK_ITEM_WEAPON) { /* how often it can be used (0x851380) */
        swfm_setn(o, "totalCharges", floorf(m.max_charge / m.charge_cost));
        swfm_setn(o, "usedCharge", m.max_charge > m.charge_cost ? (double)((m.max_charge - m.charge_cost) * 100.f / m.max_charge) : 0.0);
    } else
        swfm_setn(o, "usedCharge", E.pick[SOUL] ? (double)(k_charge[soul()] / k_charge[5]) * 100.0 : 0.0);
    if (E.slider) swfm_setb(o, "sliderShown", 1);
    if (!form && r->what == SOUL) osk_items_get(r->form, &it);
    if (all) {
        OskItemInfo made;
        osk_item_preview(&m, &made);
        it.value = made.value;
    }
    if (form || r->what == SOUL) swfm_setn(o, "weight", (double)it.weight), swfm_setn(o, "value", it.value);
    craft_card(o);
}
static u32 s_take;
static void take(void *user, int button) {
    (void)user, (void)button;
    char t[128], name[64];
    const u32 ench = ui_item_ench(s_take), base = base_of(ench);
    OskRecEnch e;
    if (!base || osk_inv_count(osk_inv_player(), s_take) < 1 || !ui_row("ENCH", base, &e, sizeof e)) return;
    osk_ench_learn(base);
    osk_inv_remove(osk_inv_player(), s_take, 1);
    ui_strp(e.name, name, sizeof name);
    snprintf(t, sizeof t, "You learned the %s enchantment from destroying this item.", name);
    osk_ui_notice(t);
    craft_done(osk_ench_cost(ench) * ui_gmst_f("fDisenchantSkillUse", 0.0025f), 0, 0);
}
static void enchant_choose(CraftRow *r) {
    if (r->what == TAKE) {
        s_take = r->form;
        if (r->ok) craft_ask("Are you sure you want to destroy this item and learn its effects?", take);
        else osk_ui_notice("The enchantment on this item is already known");
        return;
    }
    if (!r->ok) {
        osk_ui_notice("Chosen enchantment cannot be applied to this item");
        return;
    }
    const u32 was = E.pick[r->what], was2 = E.pick_ench2;
    const f32 was_fill = E.fill, was_max = E.max;
    if (r->what == ENCH && craft_perk(OSK_PERK_EXTRA_EFFECT)) {
        if (E.pick[ENCH] == r->form) { E.pick[ENCH] = E.pick_ench2; E.pick_ench2 = 0; }
        else if (E.pick_ench2 == r->form) E.pick_ench2 = 0;
        else if (!E.pick[ENCH]) E.pick[ENCH] = r->form;
        else E.pick_ench2 = r->form;
    } else {
        E.pick[r->what] = r->on ? 0 : r->form;
        if (r->what == ENCH) E.pick_ench2 = 0;
    }
    if (r->what != SOUL) E.fill = 1.f, E.max = strongest(); /* as strong as can be */
    if (E.pick[SOUL] && !enough_charge()) {
        E.pick[r->what] = was, E.pick_ench2 = was2;
        E.fill = was_fill, E.max = was_max;
        osk_ui_notice("Insufficient charge for enchantment");
    }
    for (u32 i = 0; i < craft.n; i++) state(&craft.row[i]);
    craft_redraw();
    if (r->what == ENCH && r->on) slider_open();
}
static void enchant(void *user, int button) {
    (void)user, (void)button;
    OskMadeItem m;
    if (!E.pick[SOUL] || !enchanted(&m)) return;
    const u32 form = osk_items_make(&m);
    OskInventory *inv = osk_inv_player();
    const int at = osk_inv_find(inv, E.pick[ITEM]);
    const f32 xp = k_charge[soul()] * 0.0002f;
    if (at < 0 || !form || osk_inv_remake(inv, (u32)at, form, OSK_XD_CHARGE | (E.custom_name[0] ? OSK_XD_NAME : 0u)) < 0) {
        osk_ui_notice("Inventory is full.");
        return;
    }
    /* Azura's Star & The Black Star empty in place instead of disappearing! */
    osk_inv_soulgem_consume(E.pick[SOUL]);
    enchant_open();
    craft_done(xp, form, 1);
}
static void enchant_craft(void) { craft_ask("Enchant item?", enchant); }
const CraftMode craft_mode_enchant = {"EnchantConstruct", "Choose an item to destroy and learn its Enchantment, or combine an Item, Enchantment, and Soul Gem to create magic items", "Select", 0, enchant_open, enchant_categories, enchant_rows, enchant_show, enchant_choose, enchant_craft, NULL};

/* ---- staff enchanter (Dragonborn / Skyrim parity) ---------------------------------------------------------------- */
enum { STAFF_ITEM = 0, STAFF_SPELL = 1, STAFF_GEM = 2, STAFF_KINDS = 3 };
static struct {
    u32 pick[STAFF_KINDS];
} ST;

static void staff_open(void) { memset(&ST, 0, sizeof ST); }
static void staff_categories(void) {
    SwfVal a[] = {swfm_str("Unenchanted Staff"), swf_num(1 << STAFF_ITEM), swf_bool(1),
                  swfm_str("Spell"), swf_num(1 << STAFF_SPELL), swf_bool(1),
                  swfm_str("Soul Gem / Heart Stone"), swf_num(1 << STAFF_GEM), swf_bool(1)};
    swfm_call("Menu.InventoryLists.SetCategoriesList", (int)OSK_ARRAY_COUNT(a), a);
}
static void staff_rows(void) {
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++) {
        const OskInvStack *s = &inv->s[i];
        OskItemInfo it;
        osk_items_get(s->form, &it);
        int what = -1;
        if (s->kind == OSK_ITEM_WEAPON && it.anim_type == 8 && !ui_item_ench(s->form)) what = STAFF_ITEM;
        else if (s->kind == OSK_ITEM_SOULGEM && osk_inv_soulgem_soul_level(s->form) > 0) what = STAFF_GEM;
        else if (s->form == 0x04017749u) what = STAFF_GEM; /* Heart Stone */
        CraftRow *r = what >= 0 ? craft_add(s->form, (u32)s->count, 1u << what) : NULL;
        if (!r) continue;
        r->what = (u8)what;
        r->on = ST.pick[what] == s->form;
        r->ok = 1;
    }
    /* Known player spells available for binding into a staff */
    if (W.ctx && W.ctx->magic && W.ctx->magic->list) {
        OskUiSpell sp[64];
        u32 ns = W.ctx->magic->list(sp, OSK_ARRAY_COUNT(sp));
        for (u32 i = 0; i < ns; i++) {
            if (sp[i].kind != OSK_UI_SPELL) continue;
            CraftRow *r = craft_add(sp[i].form, 1, 1u << STAFF_SPELL);
            if (!r) break;
            r->what = STAFF_SPELL;
            r->on = ST.pick[STAFF_SPELL] == sp[i].form;
            r->ok = 1;
            OskRecUnam nm;
            if (ui_row("UNAM", sp[i].form, &nm, sizeof nm)) ui_stru(nm.name, r->name, sizeof r->name);
            else snprintf(r->name, sizeof r->name, "Spell %08X", (unsigned)sp[i].form);
        }
    }
    craft_sort();
}
static void staff_show(const CraftRow *r) {
    const int all = ST.pick[STAFF_ITEM] && ST.pick[STAFF_SPELL] && ST.pick[STAFF_GEM];
    craft_can(all);
    static const char *const labels[3] = {"Unenchanted Staff", "Spell", "Soul Gem / Heart Stone"};
    char names[3][64];
    CraftPart p[3];
    for (int i = 0; i < 3; i++) {
        snprintf(names[i], sizeof names[i], "%s", labels[i]);
        if (ST.pick[i]) {
            if (i == STAFF_SPELL) {
                OskRecUnam nm;
                if (ui_row("UNAM", ST.pick[i], &nm, sizeof nm)) ui_stru(nm.name, names[i], sizeof names[i]);
            } else {
                OskItemInfo it;
                osk_items_get(ST.pick[i], &it);
                snprintf(names[i], sizeof names[i], "%s", it.name);
            }
        }
        p[i] = (CraftPart){names[i], 1, ST.pick[i] != 0};
    }
    craft_list("Requires", p, 3, 0);
    if (r) {
        OskItemInfo it;
        osk_items_get(r->form, &it);
        craft_card(ui_swf_item_card(&it, (s32)r->count, 0));
    }
}
static void staff_choose(CraftRow *r) {
    if (!r) return;
    ST.pick[r->what] = r->on ? 0 : r->form;
    for (u32 i = 0; i < craft.n; i++) craft.row[i].on = ST.pick[craft.row[i].what] == craft.row[i].form;
    craft_redraw();
}
static void staff_do_craft(void *user, int button) {
    (void)user; (void)button;
    if (!ST.pick[STAFF_ITEM] || !ST.pick[STAFF_SPELL] || !ST.pick[STAFF_GEM]) return;
    OskMadeItem m;
    memset(&m, 0, sizeof m);
    m.base = osk_item_base(ST.pick[STAFF_ITEM]);
    m.ench = ST.pick[STAFF_SPELL];
    OskItemInfo it;
    osk_items_get(ST.pick[STAFF_ITEM], &it);
    const u8 slv = osk_inv_soulgem_soul_level(ST.pick[STAFF_GEM]);
    const f32 charge = slv > 0 && slv < 6 ? k_charge[slv] : 2000.0f;
    m.max_charge = charge;
    m.charge_cost = 40.0f;
    m.value = it.value + (s32)(charge * 0.25f);
    OskRecUnam sn;
    char spname[40] = "Magic";
    if (ui_row("UNAM", ST.pick[STAFF_SPELL], &sn, sizeof sn)) ui_stru(sn.name, spname, sizeof spname);
    snprintf(m.name, sizeof m.name, "Staff of %.32s", spname);
    const u32 form = osk_items_make(&m);
    if (!form) return;
    OskInventory *inv = osk_inv_player();
    if (osk_inv_add(inv, form, 1, 0) <= 0) {
        osk_ui_notice("Inventory is full.");
        return;
    }
    osk_inv_remove(inv, ST.pick[STAFF_ITEM], 1);
    if (ST.pick[STAFF_GEM] == 0x04017749u) osk_inv_remove(inv, ST.pick[STAFF_GEM], 1);
    else osk_inv_soulgem_consume(ST.pick[STAFF_GEM]);
    memset(&ST, 0, sizeof ST);
    craft_done(charge * 0.0004f, form, 1);
}
static void staff_craft(void) { craft_ask("Enchant staff?", staff_do_craft); }
const CraftMode craft_mode_staff = {"EnchantConstruct", "Combine an unenchanted staff, a known spell, and a Soul Gem or Heart Stone", "Select", 0, staff_open, staff_categories, staff_rows, staff_show, staff_choose, staff_craft, NULL};
