/* Smithing and cooking (ui_swf_craft.h): things made from a recipe (COBJ), and what the player carries improved. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "game/play_perks.h"
#include "quest/quest.h"
#include "ui/ui_internal.h"
#include "ui/ui_swf_craft.h"

#define W ui_swf
#define MAX_PARTS 8
#define ARCANE_BLACKSMITH 0x0005218Eu

/* ---- recipes ---- */
typedef struct Part { u32 form, count; } Part;
static u32 parts_of(u32 cobj, Part *out) {
    OskRecCobj c;
    if (!osk_rec_lookup_row_at(ui_tab("COBJ"), cobj, &c, sizeof c)) return 0;
    return osk_rec_lookup_list(ui_tab("COBJ"), c.items, 2, &out[0].form, MAX_PARTS);
}
static int have_parts(u32 cobj) {
    Part p[MAX_PARTS];
    const u32 n = parts_of(cobj, p);
    for (u32 i = 0; i < n; i++)
        if (osk_inv_count(osk_inv_player(), p[i].form) < (s32)p[i].count) return 0;
    return 1;
}
static void use_parts(u32 cobj) {
    Part p[MAX_PARTS];
    const u32 n = parts_of(cobj, p);
    for (u32 i = 0; i < n; i++) osk_inv_remove(osk_inv_player(), p[i].form, (s32)p[i].count);
}
static void show_parts(u32 cobj) {
    Part p[MAX_PARTS];
    OskItemInfo it[MAX_PARTS];
    CraftPart c[MAX_PARTS];
    const u32 n = parts_of(cobj, p);
    for (u32 i = 0; i < n; i++) {
        osk_items_get(p[i].form, &it[i]);
        c[i] = (CraftPart){it[i].name, p[i].count, osk_inv_count(osk_inv_player(), p[i].form)};
    }
    craft_list("Requires", c, n, 1);
}
static int item_has_kw(u32 form, u32 kw) {
    u32 list[24];
    const u32 n = ui_item_keywords(osk_item_base(form), list, OSK_ARRAY_COUNT(list));
    for (u32 i = 0; i < n; i++)
        if (list[i] == kw) return 1;
    return 0;
}
static int worn_has_kw(u32 kw) {
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++)
        if ((inv->s[i].flags & OSK_INVF_EQUIPPED) && item_has_kw(inv->s[i].form, kw)) return 1;
    return 0;
}
static int holds(const u32 c[OSK_REC_COND_U32], int enchanted, u32 item_form) {
    f32 v = 0.f, want = 0.f;
    memcpy(&want, &c[1], 4);
    switch (c[5] == 2 && (c[2] & 0xffff) == 560 ? 0 : c[2] & 0xffff) { /* (HasKeyword of the player: a vampire) */
    case 448: v = (f32)craft_perk(c[3]); break;                                            /* HasPerk */
    case 47: v = (f32)osk_inv_count(osk_inv_player(), c[3]); break;                        /* GetItemCount */
    case 659: v = (f32)enchanted; break;                                                   /* EPTemperingItemIsEnchanted */
    case 74: v = W.ctx->quests ? osk_quest_global(W.ctx->quests, c[3]) : 0.f; break;        /* GetGlobalValue */
    case 59: v = W.ctx->quests ? (f32)osk_quest_stage_done(W.ctx->quests, c[3], (s32)c[4]) : 0.f; break; /* GetStageDone */
    case 58: v = W.ctx->quests ? (f32)osk_quest_get_stage(W.ctx->quests, c[3]) : 0.f; break; /* GetStage */
    case 543: v = W.ctx->quests ? (f32)osk_quest_is_completed(W.ctx->quests, c[3]) : 0.f; break; /* GetQuestCompleted */
    case 560: v = (f32)(item_form ? item_has_kw(item_form, c[3]) : 0); break;              /* HasKeyword */
    case 566: v = (f32)worn_has_kw(c[3]); break;                                           /* WornHasKeyword */
    case 80: v = W.ctx->skills ? (f32)W.ctx->skills->level : 1.f; break;                   /* GetLevel */
    case 71: v = (f32)(W.ctx->in_faction ? W.ctx->in_faction(c[3]) : 0); break;            /* GetInFaction */
    case 69: v = (f32)(W.ctx->player_race && W.ctx->player_race == c[3]); break;           /* GetPCIsRace */
    case 14: {                                                                             /* GetActorValue */
        const int av = (int)c[3];
        if (W.ctx->get_av) v = W.ctx->get_av(av);
        else if (W.ctx->skills && osk_av_is_skill(av)) v = osk_skills_value(W.ctx->skills, av - OSK_AV_FIRST_SKILL);
        else v = 0.f;
        break;
    }
    case 277: {                                                                            /* GetBaseActorValue */
        const int av = (int)c[3];
        v = (W.ctx->skills && osk_av_is_skill(av)) ? osk_skills_base(W.ctx->skills, av - OSK_AV_FIRST_SKILL) : 0.f;
        break;
    }
    case 494: v = (f32)osk_inv_is_equipped(c[3]); break;                                   /* GetEquipped */
    case 367: {                                                                            /* IsWeaponInList */
        OskInvEquipStats es;
        osk_inv_equip_stats(&es);
        v = (f32)(es.weapon ? ui_item_in_list(osk_item_base(es.weapon), "WEAP", c[3]) : 0);
        break;
    }
    default: return ui_cond_player(W.ctx->quests, c); /* (HasSpell of the staffs, the house a workbench is at, ...) */
    }
    switch ((c[0] & 0xff) >> 5) {
    case 0: return v == want;
    case 1: return v != want;
    case 2: return v > want;
    case 3: return v >= want;
    case 4: return v < want;
    default: return v <= want;
    }
}
static int allowed(const OskRecCobj *r, int enchanted, u32 item_form) {
    u32 c[16][OSK_REC_COND_U32];
    const u32 n = osk_rec_lookup_list(ui_tab("COBJ"), r->conds, OSK_REC_COND_U32, c[0], 16);
    int any = 0;
    for (u32 i = 0; i < n; i++) {
        any |= holds(c[i], enchanted, item_form);
        if (c[i][0] & 1 && i + 1 < n) continue; /* OR the next one */
        if (!any) return 0;
        any = 0;
    }
    return 1;
}

/* ---- categories: what things are made of ---- */
/* The original's list in its order (TESV.exe 0x857e70), and the keywords that put a thing under each: its default objects (DOBJ), of
 * which the add-ons bring some. The names are game settings (ui_say.inc.h); Dragonborn's four
 * are the movie's own words. */
static const struct { const char *name; u32 perk, keyword[4]; } k_cat[] = {
    {"WOOD", 0, {0x1E717}},
    {"HIDE", 0, {0x6BBDD}},
    {"DRAUGR", 0xCB40D, {0xC5C01, 0xC5C02}},
    {"IRON", 0, {0x1E718, 0x6BBE3, 0x6BBE4}},
    {"STUDDED", 0, {0x6BBDF}},
    {"IMPERIAL", 0xCB40D, {0xC5C00, 0x6BBE0, 0x6BBE2, 0x6BBE1}},
    {"STEEL", 0xCB40D, {0x1E719, 0x6BBDE, 0x6BBE6, 0x6BBE7}},
    {"LEATHER", 0, {0x6BBDB, 0xAC13A}},
    {"DWARVEN", 0xCB40E, {0x1E71A, 0x6BBD7}},
    {"ELVEN", 0xCB40F, {0x1E71B, 0x6BBD9, 0x6BBDA}},
    {"FALMER", 0xCB40F, {0xC5C03, 0xC5C04}},
    {"ORCISH", 0xCB410, {0x1E71C, 0x6BBE5}},
    {"EBONY", 0xCB412, {0x1E71E, 0x6BBD8}},
    {"GLASS", 0xCB411, {0x1E71D, 0x6BBDC}},
    {"DRAGON", 0x52190, {0x6BBD5, 0x6BBD6, 0x02019822}},
    {"DAEDRIC", 0xCB413, {0x1E71F, 0x6BBD4}},
    {"JEWELRY", 0, {0x6BBE9}},
    {"FOOD", 0, {0}},
    {"HOUSE", 0, {0x03008AD4}},
    {"CONTAINERS", 0, {0x03008AC3}},
    {"FURNITURE", 0, {0x03008AC0}},
    {"WEAPON RACKS", 0, {0x03008AC2}},
    {"SHELVES", 0, {0x03008AC1}},
    {"EXTERIOR", 0, {0x03008A9B}},
    {"BUILDING MATERIALS", 0, {0x03000807}},
    {"BITS", 0, {0}},
    {"$Crafting_$DLC2ArmorBonemold", 0, {0x04024100, 0x04024101}},
    {"$Crafting_$DLC2ArmorChitin", 0, {0x04024102, 0x04024103}},
    {"$Crafting_$DLC2ArmorNordic", 0, {0x04026230, 0x04024104, 0x04024105}},
    {"$Crafting_$DLC2ArmorStalhrim", 0, {0x0402622F, 0x04024107, 0x04024106}},
    {"MISC", 0, {0}},
};
#define CATS OSK_ARRAY_COUNT(k_cat)
#define CAT_FOOD 17u
#define CAT_MISC (CATS - 1u)
OSK_STATIC_ASSERT(CATS == 31, "a row's flag is one bit per category");

static u32 category_of(u32 form) { /* by the first of its keywords that is in the list; anything to eat is food (0x857c60) */
    u32 kw[24];
    if (osk_items_kind(form) == OSK_ITEM_FOOD) return CAT_FOOD;
    const u32 n = ui_item_keywords(osk_item_base(form), kw, OSK_ARRAY_COUNT(kw));
    for (u32 i = 0; i < n; i++)
        for (u32 c = 0; c < CATS; c++)
            for (u32 k = 0; k < 4 && k_cat[c].keyword[k]; k++)
                if (kw[i] == k_cat[c].keyword[k]) return c;
    return CAT_MISC;
}
static void categories(void) {
    SwfVal a[3 * CATS];
    int n = 0;
    for (u32 c = 0; c < CATS; c++) {
        a[n++] = swfm_str(k_cat[c].name);
        a[n++] = swf_num(1u << c);
        a[n++] = swf_bool(0);
    }
    swfm_call("Menu.InventoryLists.SetCategoriesList", n, a);
}
static void show_item(u32 form, u32 count) {
    const OskInvStack s = {form, (s32)count, 0, osk_items_kind(form), 0};
    craft_card(ui_swf_item_info(&s));
}

static int made_here(u32 bench) {
    if (bench == craft.f.keyword) return bench != 0;
    for (u32 i = 0; i < craft.nkw; i++) if (craft.kw[i] == bench) return 1;
    return 0;
}

/* ---- making ---- */
static void make_rows(void) {
    const OskRecLookup *t = ui_tab("COBJ");
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecCobj c;
        if (!osk_rec_lookup_row_at(t, i, &c, sizeof c) || !made_here(c.bench) || !allowed(&c, 0, c.created)) continue;
        CraftRow *r = craft_add(c.created, c.count, 1u << category_of(c.created));
        if (!r) break;
        r->rec = i;
        r->ok = (u8)have_parts(i);
    }
    craft_sort();
}
static void make_show(const CraftRow *r) {
    if (!r) return;
    show_item(r->form, r->count);
    show_parts(r->rec);
}
f32 ui_smith_make_xp(s32 value, u32 count) {
    f32 total = (f32)value * (f32)(count ? count : 1u);
    if (total < 1.f) total = 1.f;
    return ui_gmst_f("fConstructibleSkillUseMult", 3.f) * powf(total, ui_gmst_f("fConstructibleSkilluseExp", 0.65f)) +
           ui_gmst_f("fConstructibleSkillUseConst", 25.f);
}
f32 ui_smith_improve_xp(s32 value, f32 h0, f32 h1) {
    const f32 v = value > 1 ? (f32)value : 1.f;
    return fmaxf(0.f, h1 - h0) * ui_gmst_f("fTemperingSkillUseMult", 1.f) *
           (ui_gmst_f("fTemperingSkillUseItemValMult", 8.f) * powf(v, ui_gmst_f("fTemperingSkillUseItemValExp", 0.6f)) +
            ui_gmst_f("fTemperingSkillUseItemValConst", 25.f));
}
static f32 make_xp(u32 form, u32 count) {
    OskItemInfo it;
    osk_items_get(form, &it);
    return ui_smith_make_xp(it.base_value, count);
}
static void make(void *user, int button) {
    (void)user, (void)button;
    if (craft.sel < 0 || craft.sel >= (int)craft.n) return;
    const CraftRow r = craft.row[craft.sel];
    if (!have_parts(r.rec)) return;
    /* Check inventory capacity BEFORE consuming ingredients! */
    if (osk_inv_add(osk_inv_player(), r.form, (s32)r.count, 0) <= 0) {
        osk_ui_notice("Inventory is full.");
        return;
    }
    use_parts(r.rec);
    craft_done(make_xp(r.form, r.count), r.form, (s32)r.count); /* (to the station's skill: pots, ovens and building benches have none) */
}
static void make_choose(CraftRow *r) {
    if (r->ok) craft_ask("Do you want to create this item?", make);
    else osk_ui_notice("You lack the required components to create this item");
}
const CraftMode craft_mode_make = {"ConstructibleObject", "Choose an item to create", "Create", 0, NULL, categories, make_rows, make_show, make_choose, NULL, NULL};

/* ---- improving ---- */
enum { FLAG_WEAPON = 1, FLAG_ARMOR = 2 };
enum { CAN, NO_PARTS, NO_SKILL, NO_PERK, NO_ARCANE };
static int enchanted(u32 form) { return ui_item_ench(form) != 0; }
static u32 quality_of(const OskInvStack *s) { /* made by the player, or found so (its extra health) */
    const OskMadeItem *m = osk_item_made(s->form);
    OskItemExtra x;
    const u32 q = m ? m->quality : 0, h = osk_inv_stack_extra(s, &x) & OSK_XD_HEALTH ? osk_item_health_quality(x.health) : 0;
    return h > q ? h : q;
}
static u32 reachable(const OskInvStack *s) {
    const u32 form = s->form, c = category_of(form);
    /* the metals' perks, what is worn and drunk: "Modify Tempering Health", over what it has */
    if (W.ctx && W.ctx->perks) return osk_pperk_temper(W.ctx->perks, osk_item_base(form), craft_skill(), quality_of(s));
    OskInvEnchBonuses eb;
    osk_inv_total_bonuses(&eb);
    const f32 eff_skill = craft_skill() * (1.f + eb.fortify_smithing * 0.01f);
    return osk_item_quality(eff_skill, k_cat[c].perk && craft_perk(k_cat[c].perk));
}
static OskMadeItem improved(const CraftRow *r) {
    const OskInventory *inv = osk_inv_player();
    const u32 form = r->form;
    const OskMadeItem *was = osk_item_made(form);
    OskMadeItem m;
    memset(&m, 0, sizeof m);
    if (was) m = *was;
    m.base = osk_item_base(form);
    if (r->stack < inv->n && inv->s[r->stack].form == form) m.quality = (u8)reachable(&inv->s[r->stack]);
    return m;
}
/* What a found enchanted thing was made after: 4916 of them have no recipe of their own. */
static u32 template_of(u32 base) {
    OskRecWeap w;
    OskRecArmo a;
    if (ui_row("WEAP", base, &w, sizeof w)) return w.template_form;
    return ui_row("ARMO", base, &a, sizeof a) ? a.template_form : 0;
}
/* Everything that has a recipe here, its own or its template's (0x857350), also what cannot be improved now: the menu says why (0x856d90). */
static void improve_rows(void) {
    static struct { u32 made, rec; } here[640]; /* (516 in the game) */
    const OskInventory *inv = osk_inv_player();
    const OskRecLookup *t = ui_tab("COBJ");
    OskRecCobj c;
    u32 n = 0;
    for (u32 k = 0; t && k < t->hdr.count && n < OSK_ARRAY_COUNT(here); k++)
        if (osk_rec_lookup_row_at(t, k, &c, sizeof c) && made_here(c.bench)) here[n].made = c.created, here[n++].rec = k;
    for (u32 i = 0; i < inv->n; i++) {
        const u32 form = inv->s[i].form;
        const OskItemKind kind = osk_items_kind(form);
        if ((kind != OSK_ITEM_WEAPON && kind != OSK_ITEM_ARMOR) || !osk_item_shown(form)) continue;
        u32 k = n;
        for (u32 f = osk_item_base(form), pass = 0; f && k == n && pass < 2; f = template_of(f), pass++)
            for (k = 0; k < n && here[k].made != f;) k++;
        if (k == n || !osk_rec_lookup_row_at(t, here[k].rec, &c, sizeof c)) continue;
        CraftRow *r = craft_add(form, (u32)inv->s[i].count, kind == OSK_ITEM_WEAPON ? FLAG_WEAPON : FLAG_ARMOR);
        if (!r) break;
        r->rec = here[k].rec;
        r->stack = i;
        OskItemInfo it;
        if (osk_inv_stack_extra(&inv->s[i], NULL) & (OSK_XD_NAME | OSK_XD_HEALTH)) osk_inv_stack_info(&inv->s[i], &it), snprintf(r->name, sizeof r->name, "%s", it.name);
        r->what = (u8)(!allowed(&c, enchanted(form), form)                ? enchanted(form) && !craft_perk(ARCANE_BLACKSMITH) ? NO_ARCANE : NO_PERK
                       : reachable(&inv->s[i]) <= quality_of(&inv->s[i]) ? NO_SKILL
                       : !have_parts(r->rec)                             ? NO_PARTS
                                                                         : CAN);
        r->ok = r->what == CAN;
    }
    craft_sort();
}
static CraftRow *picked(void) {
    for (u32 i = 0; i < craft.n; i++)
        if (craft.row[i].on) return &craft.row[i];
    return NULL;
}
static void improve_categories(void) {
    SwfVal a[6] = {swfm_str("WEAPONS"), swf_num(FLAG_WEAPON), swf_bool(0), swfm_str("ARMOR"), swf_num(FLAG_ARMOR), swf_bool(0)};
    swfm_call("Menu.InventoryLists.SetCategoriesList", 6, a);
}
static void improve_show(const CraftRow *r) {
    if (!r) return;
    if (r->on) { /* what it will be */
        OskItemInfo it;
        const OskMadeItem m = improved(r);
        osk_item_preview(&m, &it);
        craft_card(ui_swf_item_card(&it, 1, osk_inv_is_equipped(r->form) ? OSK_INVF_EQUIPPED : 0));
    } else show_item(r->form, r->count);
    show_parts(r->rec);
}
static void improve(void *user, int button) {
    (void)user, (void)button;
    if (!picked()) return;
    const CraftRow r = *picked();
    craft_can(0);
    if (!r.ok || !have_parts(r.rec)) return;
    OskInventory *inv = osk_inv_player();
    if (r.stack >= inv->n || inv->s[r.stack].form != r.form) return;
    const u32 old_q = quality_of(&inv->s[r.stack]);
    const OskMadeItem m = improved(&r);
    const u32 form = osk_items_make(&m);
    OskItemInfo base_it;
    osk_items_get(osk_item_base(r.form), &base_it);
    if (!form || osk_inv_remake(inv, r.stack, form, OSK_XD_HEALTH) < 0) {
        osk_ui_notice("Inventory is full.");
        return;
    }
    use_parts(r.rec);
    craft_done(ui_smith_improve_xp(base_it.base_value, osk_item_quality_health(old_q), osk_item_quality_health(m.quality)), form, 0);
}
static void improve_choose(CraftRow *r) {
    static const char *const no[] = {"", "You lack the required components to improve this item", "You lack the required skill to improve this item",
                                     "You lack the required perks to improve this item", "You lack the perk to improve magical items"};
    if (!r->ok) {
        osk_ui_notice(no[r->what]);
        return;
    }
    CraftRow *was = picked();
    if (was) was->on = 0, was->name[0] = 0;
    if (was != r) {
        OskItemInfo it;
        const OskMadeItem m = improved(r);
        osk_item_preview(&m, &it);
        snprintf(r->name, sizeof r->name, "%s", it.name);
        r->on = 1;
    }
    craft_can(picked() != NULL);
    craft_redraw();
}
static void improve_craft(void) { craft_ask("Do you want to improve this item?", improve); }
const CraftMode craft_mode_improve = {"Smithing", "Choose an item to improve", "Select", 0, NULL, improve_categories, improve_rows, improve_show, improve_choose, improve_craft, NULL};
