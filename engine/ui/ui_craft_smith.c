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
#define COOKING_POT 0x000A5CB3u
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
    switch (c[2] & 0xffff) {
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
    default: return 0;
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
static const struct { const char *name; u32 keyword[4]; } k_metal[] = {
    {"HIDE", {0x6BBDD}},
    {"IRON", {0x6BBE3, 0x6BBE4, 0x1E718}},
    {"STUDDED", {0x6BBDF}},
    {"IMPERIAL", {0x6BBE2, 0x6BBE1, 0x6BBE0, 0xC5C00}},
    {"STEEL", {0x6BBE6, 0x6BBE7, 0x1E719}},
    {"ADVANCED", {0x6BBDE, 0x6BBE8}},
    {"LEATHER", {0x6BBDB}},
    {"DRAUGR", {0xC5C01, 0xC5C02}},
    {"DWARVEN", {0x6BBD7, 0x1E71A}},
    {"ELVEN", {0x6BBD9, 0x6BBDA, 0x1E71B}},
    {"FALMER", {0xC5C03, 0xC5C04}},
    {"ORCISH", {0x6BBE5, 0x1E71C}},
    {"EBONY", {0x6BBD8, 0x1E71E}},
    {"GLASS", {0x6BBDC, 0x1E71D}},
    {"DRAGON", {0x6BBD5, 0x6BBD6}},
    {"DAEDRIC", {0x6BBD4, 0x1E71F}},
    {"WOOD", {0x1E717}},
    {"JEWELRY", {0x6BBE9, 0x8F95A}},
};
#define METALS OSK_ARRAY_COUNT(k_metal)
#define FLAG_FOOD (1u << (METALS + 1))

static u32 metal_of(u32 form) { /* METALS = none of them */
    u32 kw[24];
    const u32 n = ui_item_keywords(osk_item_base(form), kw, OSK_ARRAY_COUNT(kw));
    for (u32 m = 0; m < METALS; m++)
        for (u32 i = 0; i < n; i++)
            for (u32 k = 0; k < 4 && k_metal[m].keyword[k]; k++)
                if (kw[i] == k_metal[m].keyword[k]) return m;
    return METALS;
}
static void categories(void) {
    SwfVal a[3 * (METALS + 2)];
    int n = 0;
    for (u32 m = 0; m < METALS + 2; m++) {
        a[n++] = swfm_str(m < METALS ? k_metal[m].name : m == METALS ? "MISC" : "FOOD");
        a[n++] = swf_num(1u << m);
        a[n++] = swf_bool(0);
    }
    swfm_call("Menu.InventoryLists.SetCategoriesList", n, a);
}
static void show_item(u32 form, u32 count) {
    const OskInvStack s = {form, (s32)count, 0, osk_items_kind(form), 0};
    craft_card(ui_swf_item_info(&s));
}

/* ---- making ---- */
static void make_rows(void) {
    const OskRecLookup *t = ui_tab("COBJ");
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecCobj c;
        if (!osk_rec_lookup_row_at(t, i, &c, sizeof c) || c.bench != craft.f.keyword || !allowed(&c, 0, c.created)) continue;
        CraftRow *r = craft_add(c.created, c.count, craft.f.keyword == COOKING_POT ? FLAG_FOOD : 1u << metal_of(c.created));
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
    /* Cooking pot does not award Smithing XP. */
    const f32 xp = (craft.f.keyword == COOKING_POT) ? 0.f : make_xp(r.form, r.count);
    craft_done(xp, r.form, (s32)r.count);
}
static void make_choose(CraftRow *r) {
    if (r->ok) craft_ask("Do you want to create this item?", make);
    else osk_ui_notice("You lack the required components to create this item");
}
const CraftMode craft_mode_make = {"ConstructibleObject", "Choose an item to create", "Create", 0, NULL, categories, make_rows, make_show, make_choose, NULL, NULL, NULL};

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
/* How good the player can make it (0x856490): the skill, then the metals' perks and Fortify Smithing on what it gains. */
static u32 reachable(u32 form, u32 now) { return osk_pperk_temper(W.ctx->perks, osk_item_base(form), craft_skill(), now); }
static OskMadeItem improved(u32 form, u32 now) {
    const OskMadeItem *was = osk_item_made(form);
    OskMadeItem m;
    memset(&m, 0, sizeof m);
    if (was) m = *was;
    m.base = osk_item_base(form);
    m.quality = (u8)reachable(form, now);
    return m;
}
static u32 quality_at(const CraftRow *r) {
    const OskInventory *inv = osk_inv_player();
    return r->stack < inv->n && inv->s[r->stack].form == r->form ? quality_of(&inv->s[r->stack]) : 0;
}
static void improve_rows(void) {
    const OskInventory *inv = osk_inv_player();
    const OskRecLookup *t = ui_tab("COBJ");
    for (u32 k = 0; t && k < t->hdr.count; k++) {
        OskRecCobj c;
        if (!osk_rec_lookup_row_at(t, k, &c, sizeof c) || c.bench != craft.f.keyword) continue;
        for (u32 i = 0; i < inv->n; i++) {
            const u32 form = inv->s[i].form;
            if (osk_item_base(form) != c.created || reachable(form, quality_of(&inv->s[i])) <= quality_of(&inv->s[i])) continue;
            CraftRow *r = craft_add(form, (u32)inv->s[i].count, osk_items_kind(form) == OSK_ITEM_WEAPON ? FLAG_WEAPON : FLAG_ARMOR);
            if (!r) break;
            r->rec = k;
            r->stack = i;
            OskItemInfo it;
            if (osk_inv_stack_extra(&inv->s[i], NULL) & (OSK_XD_NAME | OSK_XD_HEALTH)) osk_inv_stack_info(&inv->s[i], &it), snprintf(r->name, sizeof r->name, "%s", it.name);
            r->what = (u8)(!allowed(&c, enchanted(form), form) ? enchanted(form) && !craft_perk(ARCANE_BLACKSMITH) ? NO_ARCANE : NO_PERK
                           : !have_parts(k)                                                                        ? NO_PARTS
                                                                                                                   : CAN);
            r->ok = r->what == CAN;
        }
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
        const OskMadeItem m = improved(r->form, quality_at(r));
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
    const OskMadeItem m = improved(r.form, old_q);
    const u32 form = osk_items_make(&m);
    OskItemInfo base_it;
    osk_items_get(osk_item_base(r.form), &base_it);
    if (!form || osk_inv_remake(inv, r.stack, form, OSK_XD_HEALTH) < 0) {
        osk_ui_notice("Inventory is full.");
        return;
    }
    use_parts(r.rec);
    craft_done(ui_smith_improve_xp(base_it.base_value, osk_item_quality_health(old_q), osk_item_quality_health(m.quality)), 0, 0);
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
        const OskMadeItem m = improved(r->form, quality_at(r));
        osk_item_preview(&m, &it);
        snprintf(r->name, sizeof r->name, "%s", it.name);
        r->on = 1;
    }
    craft_can(picked() != NULL);
    craft_redraw();
}
static void improve_craft(void) { craft_ask("Do you want to improve this item?", improve); }
const CraftMode craft_mode_improve = {"Smithing", "Choose an item to improve", "Select", 0, NULL, improve_categories, improve_rows, improve_show, improve_choose, improve_craft, NULL, NULL};
