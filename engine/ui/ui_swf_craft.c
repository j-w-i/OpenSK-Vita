/* The crafting stations: Skyrim's craftingmenu movie and what all of them share (ui_swf_craft.h). What each does:
 * ui_craft_smith.c (forge, smelter, tanning rack, cooking pot, grindstone, workbench), ui_craft_magic.c (alchemy lab,
 * enchanter). */
#include "ui/ui_help.h"
#include "ui/ui_swf_craft.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "game/skills.h"
#include "ui/ui_internal.h"

#define W ui_swf
#define GRINDSTONE 0x00088108u
#define ARMOR_BENCH 0x000ADB78u

Craft craft;
static int s_ready, s_clear; /* can craft, clear */
static const char *s_select;

/* ---- for the modes ---- */
CraftRow *craft_add(u32 form, u32 count, u32 flag) {
    if (!craft.row || craft.n >= CRAFT_ROWS) return NULL;
    CraftRow *r = &craft.row[craft.n++];
    memset(r, 0, sizeof *r);
    r->form = form;
    r->count = count;
    r->flag = flag;
    r->ok = 1;
    return r;
}
static void name_of(const CraftRow *r, char *out, u32 cap) {
    if (r->name[0]) {
        snprintf(out, cap, "%s", r->name);
        return;
    }
    OskItemInfo it;
    osk_items_get(r->form, &it);
    snprintf(out, cap, "%s", it.name);
}
static int by_name(const void *a, const void *b) {
    char p[OSK_NAME_LEN], q[OSK_NAME_LEN];
    name_of(a, p, sizeof p);
    name_of(b, q, sizeof q);
    const int c = strcasecmp(p, q);
    return c ? c : (int)((const CraftRow *)a)->count - (int)((const CraftRow *)b)->count;
}
void craft_sort(void) { qsort(craft.row, craft.n, sizeof *craft.row, by_name); }

static void fill(int again) {
    if (again) {
        craft.n = 0;
        craft.mode->rows();
    }
    craft.rev = osk_inv_player()->revision;
    SwfVal a = swf_array(W.p);
    for (u32 i = 0; i < craft.n; i++) {
        const CraftRow *r = &craft.row[i];
        char name[OSK_NAME_LEN];
        name_of(r, name, sizeof name);
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "text", name);
        swfm_setn(e, "count", r->count);
        swfm_setn(e, "filterFlag", r->flag);
        swfm_setb(e, "enabled", r->ok);
        swfm_setn(e, "equipState", r->on);
        swf_push(W.p, a, e);
    }
    swf_set(W.p, swf_path(W.p, "Menu.ItemList"), "entryList", a);
}
static const CraftRow *highlighted(void) { return craft.sel >= 0 && craft.sel < (int)craft.n ? &craft.row[craft.sel] : NULL; }
static void select_row(int i) {
    craft.sel = i;
    craft.mode->show(highlighted());
}
void craft_refresh(void) {
    fill(1);
    swfm_call("Menu.InventoryLists.InvalidateListData", 0, NULL);
    select_row(craft.sel);
}
void craft_redraw(void) {
    fill(0);
    SwfVal no = swf_bool(0);
    swfm_call("Menu.ItemList.InvalidateData", 0, NULL);
    swfm_call("Menu.UpdateItemList", 1, &no);
    select_row(craft.sel);
}
void craft_text(const char *path, const char *t) { swf_set(W.p, swf_path(W.p, path), "text", swfm_str(t)); }
void craft_list(const char *title, const CraftPart *p, u32 n, int counts) {
    SwfVal list = swf_array(W.p);
    for (u32 i = 0; i < n; i++) {
        SwfVal e = swf_object(W.p);
        swfm_sets(e, "Name", p[i].name);
        swfm_setn(e, "RequiredCount", p[i].need);
        swfm_setn(e, "PlayerCount", p[i].have);
        swf_push(W.p, list, e);
    }
    SwfVal a[3] = {swfm_str(title), list, swf_bool(counts)};
    swfm_call("Menu.UpdateIngredients", 3, a);
}
void craft_card(SwfVal info) { swf_set(W.p, swf_path(W.p, "Menu.ItemInfo"), "itemInfo", info); }
static void buttons(void) {
    const char *const t[] = {s_select ? s_select : craft.mode->select, "Exit", s_clear ? "Clear Selections" : "", s_ready ? "Craft" : ""};
    SwfVal a = swf_array(W.p);
    for (int i = 0; i < 4; i++) swf_push(W.p, a, swfm_str(t[i]));
    swf_set(W.p, swf_path(W.p, "Menu"), "ButtonText", a);
    swf_set(W.p, swf_path(W.p, "Menu"), "bCanCraft", swf_bool(s_ready));
}
void craft_can(int on) {
    if (s_ready == on) return;
    s_ready = on;
    buttons();
}
void craft_keys(const char *select, int clear) {
    if (select == s_select && clear == s_clear) return;
    s_select = select;
    s_clear = clear;
    buttons();
}
static void answered(void *user, int button) {
    if (button == 0 && W.menu == &swf_menu_craft) ((OskUiBoxFn)user)(NULL, 0);
}
void craft_ask(const char *text, OskUiBoxFn yes) {
    static const char *const k[] = {"Yes", "No"};
    osk_ui_box(text, k, 2, answered, (void *)yes);
}
f32 craft_skill(void) {
    const int k = craft.f.skill - OSK_AV_FIRST_SKILL;
    return W.ctx->skills && osk_av_is_skill(craft.f.skill) ? osk_skills_value(W.ctx->skills, k) : 15.f;
}
int craft_perk(u32 perk) { return W.ctx->has_perk && W.ctx->has_perk(perk); }
static void skill_bar(void) {
    const int k = craft.f.skill - OSK_AV_FIRST_SKILL;
    const OskPlayerSkills *s = W.ctx->skills;
    if (!s || !osk_av_is_skill(craft.f.skill)) return;
    char name[OSK_NAME_LEN];
    swfm_skill_name(k, name, sizeof name);
    SwfVal a[3] = {swfm_str(name), swf_num(osk_skills_base(s, k)), swf_num(100.0 * (double)osk_skills_progress(s, k))};
    swfm_call("Menu.BottomBarInfo.UpdateCraftingInfo", 3, a);
}
void craft_done(f32 xp, u32 form, s32 count) {
    if (W.ctx->crafted) W.ctx->crafted(craft.f.skill, xp, form, count);
    const u8 b = craft.f.bench;
    if (craft.mode == &craft_mode_make) { /* TESV.exe 0x858e20: by what was made */
        const int k = osk_items_kind(form);
        ui_swf_sound(k == OSK_ITEM_WEAPON ? "UISmithingImproveWeapon" : k == OSK_ITEM_ARMOR ? "UISmithingImproveArmor" : "UISmithingCreateGeneric");
        return;
    }
    ui_swf_sound(b == OSK_BENCH_ENCHANT || b == OSK_BENCH_ENCHANT2 ? "UIEnchantingItemCreate" : b == OSK_BENCH_ALCHEMY || b == OSK_BENCH_ALCHEMY2 ? osk_items_kind(form) == OSK_ITEM_POISON ? "UIAlchemyCreatePoison" : "UIAlchemyCreatePotion"
                 : b == OSK_BENCH_ARMOR ? "UISmithingImproveArmor" : b == OSK_BENCH_FORGE ? "UISmithingCreateGeneric" : "UISmithingImproveWeapon");
}

/* ---- the menu ---- */
static void craft_open(void) {
    char t[160];
    SwfVal frame = swfm_str(craft.mode->frame), plat[2] = {swf_num(3), swf_bool(0)}, mouse = swfm_str("Mouse"), packed = swf_bool(craft.mode->packed);
    craft.row = calloc(CRAFT_ROWS, sizeof *craft.row);
    craft.sel = -1;
    s_ready = s_clear = 0;
    s_select = NULL;
    craft.item = 0;
    if (craft.f.bench == 3 || craft.f.bench == 4) osk_ui_help_first(OSK_HELP_ENCHANTING);
    else if (craft.f.bench == 5 || craft.f.bench == 6) osk_ui_help_first(OSK_HELP_ALCHEMY);
    else for (u32 i = 0; i < craft.nkw; i++) ui_help_bench(craft.kw[i]);
    swfm_call("Menu.gotoAndStop", 1, &frame);
    swfm_call("SetPlatform", 2, plat);
    swfm_call("Menu.Initialize", 0, NULL);
    swfm_call("SetPlatform", 2, plat);
    swfm_call("Menu.InventoryLists.CategoriesListHolder.ListBackground.gotoAndStop", 1, &mouse);
    swfm_call("Menu.InventoryLists.ItemsListHolder.ListBackground.gotoAndStop", 1, &mouse);
    swfm_call("Menu.SetPartitionedFilterMode", 1, &packed);
    if (craft.mode->title[0]) snprintf(t, sizeof t, "%s: %s", craft.name, ui_say(craft.mode->title));
    else snprintf(t, sizeof t, "%s", craft.name);
    craft_text("Menu.MenuDescription", t);
    craft_text("Menu.AdditionalDescription", "");
    buttons();
    skill_bar();
    if (craft.mode->open) craft.mode->open();
    fill(1);
    craft.mode->categories();
    swfm_call("Menu.InventoryLists.InvalidateListData", 0, NULL);
    if (craft.sel < 0) craft.mode->show(NULL);
}
static void craft_request(const char *n, SwfVal id, int argc, const SwfVal *argv) {
    const int at = argc ? (int)swf_tonum(W.p, argv[0]) : -1;
    if (craft_enchant_request(n, argc, argv)) return;
    if (!strcmp(n, "SetSelectedItem")) select_row(at);
    else if (!strcmp(n, "ChooseItem") || !strcmp(n, "CraftSelectedItem")) {
        craft.sel = at;
        if (highlighted()) craft.mode->choose(&craft.row[at]);
    } else if (!strcmp(n, "ShowItem3D")) W.item = craft.item ? craft.item : argc && swf_tobool(W.p, argv[0]) && highlighted() ? highlighted()->form : 0;
    else if (!strcmp(n, "CraftButtonPress")) {
        if (s_ready && craft.mode->craft) craft.mode->craft();
    } else if (!strcmp(n, "AuxButtonPress")) {
        if (s_clear && craft.mode->clear) craft.mode->clear();
    } else if (!strcmp(n, "CanFadeItemInfo")) { /* what is in the making stays up */
        SwfVal yes = swf_bool(!(s_ready && craft.mode->clear) && !craft.item);
        swf_respond(W.p, id, 1, &yes);
    } else if (!strcmp(n, "RenameItem") || !strcmp(n, "SetItemName")) {
        if (argc && argv[0].t == SWF_STR) {
            craft_enchant_set_name(swf_tostr(W.p, argv[0]));
            craft_redraw();
        } else if (W.ctx && W.ctx->rename_item) {
            char buf[44] = "";
            if (W.ctx->rename_item(buf, sizeof buf)) {
                craft_enchant_set_name(buf);
                craft_redraw();
            }
        }
    } else if (!strcmp(n, "CloseMenu")) swfm_go(OSK_UI_NONE);
}
static int craft_buttons(u32 pressed) {
    if (craft_enchant_busy()) return 0; /* all for the slider */
    if (pressed & (OSK_BTN_CIRCLE | OSK_BTN_START)) {
        swfm_go(OSK_UI_NONE);
        return 1;
    }
    if (pressed & OSK_BTN_TRIANGLE && s_clear && craft.mode->clear) craft.mode->clear();
    if (pressed & OSK_BTN_SQUARE && s_ready && craft.mode->craft) craft.mode->craft();
    return 0;
}
static void craft_tick(f32 dt) {
    (void)dt;
    if (craft.rev == osk_inv_player()->revision) return;
    craft_refresh();
    skill_bar();
}
static void craft_close(void) {
    free(craft.row);
    craft.row = NULL;
    craft.n = 0;
}
const SwfMenu swf_menu_craft = {craft_open, craft_request, craft_buttons, craft_tick, craft_close, NULL};

int osk_ui_open_craft(u32 furniture) {
    OskRecUnam name;
    if (!ui_row("UFRN", furniture, &craft.f, sizeof craft.f)) return 0;
    craft.nkw = osk_rec_lookup_list(ui_tab("UFRN"), craft.f.keywords, 1, craft.kw, OSK_ARRAY_COUNT(craft.kw));
    craft.base = furniture;
    craft.name[0] = 0;
    switch (craft.f.bench) {
    case 3: case 4: craft.mode = &craft_mode_enchant; break;
    case 5: case 6: craft.mode = &craft_mode_alchemy; break;
    default: /* (7 is the armour workbench; Dragonborn's staff enchanter makes things from recipes like a forge) */
        if (!craft.f.keyword) return 0;
        craft.mode = (craft.f.keyword == GRINDSTONE || craft.f.keyword == ARMOR_BENCH) ? &craft_mode_improve : &craft_mode_make;
    }
    if (ui_row("UNAM", furniture, &name, sizeof name)) ui_stru(name.name, craft.name, sizeof craft.name);
    if (craft.mode == &craft_mode_improve) snprintf(craft.name, sizeof craft.name, "%s", ui_say(craft.f.keyword == GRINDSTONE ? "Weapon Smithing" : "Armor Smithing"));
    if (craft.mode->clear || craft.mode == &craft_mode_enchant) swfm_skill_name(craft.f.skill - OSK_AV_FIRST_SKILL, craft.name, sizeof craft.name);
    osk_ui_open(OSK_UI_CRAFT);
    return 1;
}
#ifndef __vita__
void osk_ui_craft_print(void) {
    printf("craft: \"%s\", %u rows\n", craft.name, (unsigned)craft.n);
    for (u32 i = 0; i < craft.n; i++) {
        const CraftRow *r = &craft.row[i];
        char name[OSK_NAME_LEN];
        name_of(r, name, sizeof name);
        printf("craft: %08x x%u %s flags %08x \"%s\"\n", (unsigned)r->form, (unsigned)r->count, r->ok ? "yes" : "no", (unsigned)r->flag, name);
    }
}
#endif
