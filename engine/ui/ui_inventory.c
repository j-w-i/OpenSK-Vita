/* Inventory and container/corpse transfer screens (see ui.h). Agent I1.
 *
 * Both screens draw through the debug-text callback like the rest of engine/ui. Lists are index arrays into the
 * inventories (osk_inv_list), rebuilt only when the inventory revision or the category changes; drawing formats
 * the visible rows only. No allocation. */
#include "ui/ui_internal.h"
#include "ui/ui_swf_int.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/profile.h"
#include "game/num.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "ui/ui_data.h"

#define GW UI_GW
#define LH UI_LH

#define C_WHITE 0xffffffffu
#define C_GOLD 0xff40d0ffu
#define C_DIM 0xff909090u
#define C_RED 0xff5050ffu
#define C_GREEN 0xff60ff60u
#define C_TITLE 0xff80e8ffu

#define INV_ROWS 16
#define CONT_ROWS 18

typedef struct List {
    u16 idx[OSK_INV_PLAYER_CAP];
    u32 n, rev, cat;
    int sel, scroll;
    int gift; /* only what the gift menu takes */
    const OskInventory *inv;
} List;

static struct {
    OskUiItemListener lis;
    List inv;            /* inventory screen */
    u32 cat;
    /* container screen */
    u32 ref, base, kind;
    int owned;
    char name[48], title[48];
    OskInventory *cont;
    List cl, pl;         /* container column, player column */
    int col;             /* 0 container, 1 player */
    f32 auto_t;
    int auto_on;
    OskUiBarter barter;
    OskUiGift gift;
    char gift_name[48];
    /* QuantityMenu pending action context */
    struct {
        int kind; /* 1 drop, 2 take, 3 store, 4 gift */
        u32 idx;
    } qctx;
    OskUiInvStats st;
} I;

static void textf(const OskUiDraw *d, int x, int y, u32 rgba, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
static void textf(const OskUiDraw *d, int x, int y, u32 rgba, const char *fmt, ...) {
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (buf[0]) d->text(d->user, x, y, rgba, buf);
}

void osk_ui_set_item_listener(const OskUiItemListener *l) {
    if (l) I.lis = *l;
    else memset(&I.lis, 0, sizeof I.lis);
}

void osk_ui_inventory_stats(OskUiInvStats *o) { *o = I.st; }

static void list_reset(List *l, const OskInventory *inv, u32 cat) {
    l->inv = inv;
    l->cat = cat;
    l->rev = 0;
    l->n = 0;
    l->sel = l->scroll = l->gift = 0;
}

int ui_gift_takes(const OskInvStack *s) {
    OskItemInfo it;
    if (osk_inv_quest_item(s) || (s->flags & OSK_INVF_STOLEN && !I.gift.stolen)) return 0;
    if (!I.gift.filter_list) return 1;
    osk_items_get(s->form, &it);
    const char type[5] = {(char)it.fourcc, (char)(it.fourcc >> 8), (char)(it.fourcc >> 16), (char)(it.fourcc >> 24), 0};
    return ui_item_in_list(osk_item_base(s->form), type, I.gift.filter_list);
}

static void list_sync(List *l, int rows) {
    if (!l->inv) { l->n = 0; return; }
    if (l->rev != l->inv->revision || l->rev == 0) {
        u64 t0 = osk_time_us();
        l->n = osk_inv_list(l->inv, l->cat, l->idx, OSK_INV_PLAYER_CAP);
        if (l->gift) {
            u32 n = 0;
            for (u32 i = 0; i < l->n; i++)
                if (ui_gift_takes(&l->inv->s[l->idx[i]])) l->idx[n++] = l->idx[i];
            l->n = n;
        }
        l->rev = l->inv->revision;
        u32 us = (u32)(osk_time_us() - t0);
        I.st.builds++;
        I.st.last_build_us = us;
        if (us > I.st.max_build_us) I.st.max_build_us = us;
    }
    if (l->sel >= (int)l->n) l->sel = l->n ? (int)l->n - 1 : 0;
    if (l->sel < 0) l->sel = 0;
    if (l->sel < l->scroll) l->scroll = l->sel;
    if (l->sel >= l->scroll + rows) l->scroll = l->sel - rows + 1;
    if (l->scroll > 0 && l->scroll > (int)l->n - rows) l->scroll = (int)l->n > rows ? (int)l->n - rows : 0;
}

static void list_nav(List *l, u32 pressed) {
    if (!l->n) return;
    if (pressed & OSK_BTN_UP) l->sel = (l->sel + (int)l->n - 1) % (int)l->n;
    if (pressed & OSK_BTN_DOWN) l->sel = (l->sel + 1) % (int)l->n;
}

static const OskInvStack *list_stack(const List *l) {
    if (!l->inv || (u32)l->sel >= l->n || l->idx[l->sel] >= l->inv->n) return NULL;
    return &l->inv->s[l->idx[l->sel]];
}

void ui_inv_enter(OskUiScreen s) {
    if (s == OSK_UI_INVENTORY) {
        list_reset(&I.inv, osk_inv_player(), I.cat);
    }
}

void osk_ui_open_inventory(void) {
    ui_inv_enter(OSK_UI_INVENTORY);
    ui_enter_screen(OSK_UI_INVENTORY, OSK_UI_NONE);
}

int osk_ui_open_container(u32 ref, u32 base, u32 kind, int owned, const char *name, f32 auto_close_s) {
    OskInventory *c = osk_loot_open(ref, base, kind);
    if (!c) return 0;
    I.cont = c;
    I.ref = ref, I.base = base, I.kind = kind, I.owned = owned;
    snprintf(I.title, sizeof I.title, "%s", name && name[0] ? name : kind == OSK_CONT_KIND_CORPSE ? "Corpse" : "Container");
    osk_ui_sanitize(I.name, sizeof I.name, name && name[0] ? name : kind == OSK_CONT_KIND_CORPSE ? "CORPSE" : "CONTAINER");
    list_reset(&I.cl, c, OSK_ICAT_ALL);
    list_reset(&I.pl, osk_inv_player(), OSK_ICAT_ALL);
    I.col = 0;
    I.auto_on = auto_close_s > 0.f;
    I.auto_t = auto_close_s;
    ui_enter_screen(OSK_UI_CONTAINER, OSK_UI_NONE);
    return 1;
}

int osk_ui_open_barter(const OskUiBarter *b) {
    if (!(I.cont = osk_loot_open(b->chest, b->base, OSK_CONT_KIND_CONTAINER))) return 0;
    I.ref = b->chest, I.base = b->base, I.kind = OSK_CONT_KIND_CONTAINER, I.owned = 0;
    snprintf(I.title, sizeof I.title, "%s", b->name);
    I.barter = *b;
    I.barter.name = I.title;
    ui_enter_screen(OSK_UI_BARTER, OSK_UI_NONE);
    return 1;
}
const OskUiBarter *ui_inv_barter(void) { return &I.barter; }
const OskUiGift *ui_inv_gift(void) { return &I.gift; }

int osk_ui_open_gift(const OskUiGift *g) {
    if (!g) return 0;
    I.gift = *g;
    snprintf(I.gift_name, sizeof I.gift_name, "%s", g->name && g->name[0] ? g->name : "Recipient");
    I.gift.name = I.gift_name;
    I.cont = g->target_ref ? osk_loot_open(g->target_ref, g->target_base, OSK_CONT_KIND_CONTAINER) : NULL;
    I.ref = g->target_ref;
    I.base = g->target_base;
    I.kind = OSK_CONT_KIND_CONTAINER;
    I.owned = 0;
    snprintf(I.title, sizeof I.title, "%s", I.gift_name);
    osk_ui_sanitize(I.name, sizeof I.name, I.gift_name);
    list_reset(&I.pl, osk_inv_player(), OSK_ICAT_ALL);
    I.pl.gift = 1;
    ui_enter_screen(OSK_UI_GIFT, OSK_UI_NONE);
    return 1;
}

static void msgf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

s32 ui_inv_give_gift(u32 idx, s32 count) {
    OskInventory *p = osk_inv_player();
    if (idx >= p->n) return 0;
    const OskInvStack s = p->s[idx];
    if (osk_inv_quest_item(&s)) {
        msgf("Quest Items cannot be given as gifts.");
        return 0;
    }
    if (!ui_gift_takes(&s)) {
        msgf("Cannot give that item.");
        return 0;
    }
    const s32 qty = (count > 0 && count < s.count) ? count : s.count;
    OskItemInfo it;
    osk_items_get(s.form, &it);
    s32 moved = 0;
    if (I.cont) {
        moved = osk_inv_transfer(p, idx, qty, I.cont, 0);
        if (moved > 0) osk_loot_touch(I.ref);
    } else {
        moved = osk_inv_remove_at(p, idx, qty);
    }
    if (moved <= 0) {
        msgf("Cannot give that item.");
        return 0;
    }
    const s32 total_val = osk_s32_sat((s64)it.value * moved);
    /* Skyrim disposition boost scales with gift value (clamped 0..100). */
    const s32 disp_add = total_val >= 100 ? 15 : total_val >= 25 ? 10 : 5;
    I.gift.disposition += disp_add;
    if (I.gift.disposition > 100) I.gift.disposition = 100;
    ui_swf_item_sound(s.form, 0);
    I.st.transfers++;
    if (I.gift.on_gift)
        I.gift.on_gift(I.gift.user, I.gift.target_ref, s.form, moved, total_val);
    return moved;
}

/* ------------------------------------------------------------------ actions */
static void msgf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void msgf(const char *fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    osk_ui_notice(b);
}

static int (*g_book_hook)(u32 form);
void osk_ui_set_book_hook(int (*fn)(u32 form)) { g_book_hook = fn; }

static void (*g_equip_hook)(u32 form);
void osk_ui_set_equip_hook(void (*fn)(u32 form)) { g_equip_hook = fn; }

static void inv_activate_hand(const OskInvStack *s, int hand) {
    OskItemInfo it;
    osk_items_get(s->form, &it);
    switch (it.kind) {
    case OSK_ITEM_WEAPON:
    case OSK_ITEM_ARMOR:
    case OSK_ITEM_AMMO:
    case OSK_ITEM_LIGHT:
    case OSK_ITEM_SCROLL: {
        const u16 hand_bit = hand ? OSK_INVF_EQUIP_L : OSK_INVF_EQUIP_R;
        int on;
        if (it.kind == OSK_ITEM_WEAPON || it.kind == OSK_ITEM_SCROLL) {
            on = !(s->flags & hand_bit) && !(!hand && (s->flags & OSK_INVF_EQUIPPED) && !(s->flags & OSK_INVF_EQUIP_L));
        } else {
            on = !(s->flags & OSK_INVF_EQUIPPED);
        }
        const u32 form = s->form;
        OskResult r = osk_inv_equip_hand(form, hand, on);
        if (r == OSK_ERR_UNSUPPORTED) msgf("You cannot equip that.");
        if (r == OSK_OK && on && g_equip_hook) g_equip_hook(form);
        if (r == OSK_OK) ui_swf_item_sound(form, on);
        break;
    }
    case OSK_ITEM_POTION:
    case OSK_ITEM_FOOD:
    case OSK_ITEM_INGREDIENT:
        if (osk_inv_use(s->form) == OSK_OK) {
            ui_swf_sound(it.kind == OSK_ITEM_POTION ? "ITMPotionUse" : "ITMFoodEat");
            osk_stat_add(it.kind == OSK_ITEM_POTION ? "Potions Used" : it.kind == OSK_ITEM_FOOD ? "Food Eaten" : "Ingredients Eaten", 1);
        }
        break;
    case OSK_ITEM_POISON: {
        OskResult r = osk_inv_use(s->form);
        if (r == OSK_OK) {
            ui_swf_sound("ITMPotionUse");
            osk_stat_add("Poisons Used", 1);
            msgf("Poison applied to weapon.");
        } else {
            msgf("You have no weapon equipped.");
        }
        break;
    }
    case OSK_ITEM_BOOK:
        if (!g_book_hook || g_book_hook(s->form)) osk_ui_open_book(s->form, 0, 0, 0);
        break;
    default: break;
    }
}
static void inv_activate(const OskInvStack *s) { inv_activate_hand(s, 0); }

static s32 move_stack(OskInventory *src, u32 idx, OskInventory *dst, int to_player, s32 count);

static void inv_qty_cb(void *user, s32 amount) {
    (void)user;
    if (amount <= 0) return;
    switch (I.qctx.kind) {
    case 1: ui_inv_drop_stack(I.qctx.idx, amount); break;
    case 2: if (I.cont) move_stack(I.cont, I.qctx.idx, osk_inv_player(), 1, amount); break;
    case 3: if (I.cont) move_stack(osk_inv_player(), I.qctx.idx, I.cont, 0, amount); break;
    case 4: ui_inv_give_gift(I.qctx.idx, amount); break;
    default: break;
    }
}

static void inv_drop(const List *l) {
    const OskInvStack *s = list_stack(l);
    if (!s) return;
    if (osk_inv_quest_item(s)) { msgf("Quest Items cannot be removed from your Inventory."); return; }
    if (s->count >= osk_ui_quantity_threshold()) {
        I.qctx.kind = 1;
        I.qctx.idx = l->idx[l->sel];
        osk_ui_open_quantity("DROP HOW MANY?", 1, s->count, s->count, inv_qty_cb, NULL);
        return;
    }
    const u32 form = s->form;
    s32 n = osk_witems_drop(l->idx[l->sel], s->kind == OSK_ITEM_GOLD ? s->count : 1);
    if (n <= 0) msgf("You do not have enough room to drop this object.");
    else if (I.lis.left) I.lis.left(I.lis.user, form, n, 0);
}

void ui_inv_activate_stack(u32 idx) {
    const OskInventory *p = osk_inv_player();
    if (idx < p->n) {
        OskInvStack s = p->s[idx];
        inv_activate(&s);
    }
}
void ui_inv_activate_stack_hand(u32 idx, int hand) {
    const OskInventory *p = osk_inv_player();
    if (idx < p->n) {
        OskInvStack s = p->s[idx];
        inv_activate_hand(&s, hand);
    }
}
int ui_inv_container_owned(void) { return I.owned; }
void ui_inv_drop_stack(u32 idx, s32 count) {
    const OskInventory *p = osk_inv_player();
    if (idx >= p->n) return;
    const u32 form = p->s[idx].form;
    if (osk_inv_quest_item(&p->s[idx])) msgf("Quest Items cannot be removed from your Inventory.");
    else if ((count = osk_witems_drop(idx, count)) <= 0) msgf("You do not have enough room to drop this object.");
    else {
        ui_swf_item_sound(form, 0);
        if (I.lis.left) I.lis.left(I.lis.user, form, count, 0);
    }
}

/* Moves `count` (0 = all) of stack `idx` of src to dst; returns the count moved. */
static s32 move_stack(OskInventory *src, u32 idx, OskInventory *dst, int to_player, s32 count) {
    if (idx >= src->n) return 0;
    OskInvStack s = src->s[idx];
    if (!to_player && osk_inv_quest_item(&s)) { msgf("Quest Items cannot be removed from your Inventory."); return 0; }
    u16 add = (u16)((to_player && I.owned) ? OSK_INVF_STOLEN : 0);
    s32 n = osk_inv_transfer(src, idx, count > 0 && count < s.count ? count : s.count, dst, add);
    if (n <= 0) { msgf("There is no room for that."); return 0; }
    osk_loot_touch(I.ref);
    ui_swf_item_sound(s.form, to_player);
    I.st.transfers++;
    if (to_player && I.lis.acquired) I.lis.acquired(I.lis.user, s.form, n, I.ref, I.owned);
    if (!to_player && I.lis.left) I.lis.left(I.lis.user, s.form, n, I.ref);
    return n;
}

/* The price is for count of them; whoever gets fewer pays for those. Returns how many changed hands. */
s32 ui_inv_trade(int buy, u32 idx, s32 count, s32 price) {
    OskInventory *p = osk_inv_player(), *from = buy ? I.cont : p, *to = buy ? p : I.cont;
    const s32 has = osk_inv_count(to, OSK_FORM_GOLD);
    if (!I.cont || idx >= from->n) return 0;
    const OskInvStack s = from->s[idx];
    const s32 want = count > 0 && count < s.count ? count : s.count;
    if (price < 0) price = 0;
    if (count > want) price = (s32)((s64)price * want / count);
    if (buy && has < price) {
        msgf("You don't have enough gold.");
        return 0;
    }
    /* the gold first: nothing is given away when there is no place for it */
    const s32 offer = price < has ? price : has, got = osk_inv_add(from, OSK_FORM_GOLD, offer, 0);
    const s32 n = got == offer ? osk_inv_transfer(from, idx, want, to, 0) : 0;
    const s32 paid = n <= 0 ? 0 : (s32)((s64)offer * n / want);
    osk_inv_remove(from, OSK_FORM_GOLD, got - paid);
    osk_inv_remove(to, OSK_FORM_GOLD, paid);
    if (n <= 0) {
        msgf("There is no room for that.");
        return 0;
    }
    osk_loot_touch(I.ref);
    osk_stat_add("Barters", 1);
    if (buy && I.lis.acquired) I.lis.acquired(I.lis.user, s.form, n, I.ref, 0);
    if (!buy && I.lis.left) I.lis.left(I.lis.user, s.form, n, I.ref);
    return n;
}

static void take_all(void) {
    OskInventory *p = osk_inv_player();
    for (u32 guard = 0; I.cont && I.cont->n && guard < OSK_CONT_STACKS + 1; guard++)
        if (move_stack(I.cont, (u32)(I.cont->n - 1), p, 1, 0) <= 0) break;
}

/* the container screen as a movie (ui_swf_menus.c) */
OskInventory *ui_inv_container(const char **name) {
    if (name) *name = I.title;
    return I.cont;
}
s32 ui_inv_move(int take, u32 idx, s32 count) {
    return I.cont ? move_stack(take ? I.cont : osk_inv_player(), idx, take ? osk_inv_player() : I.cont, take, count) : 0;
}
void ui_inv_take_all(void) { take_all(); }

int ui_inv_update(OskUiScreen s, u32 pressed, f32 dt) {
    if (s == OSK_UI_INVENTORY) {
        List *l = &I.inv;
        if (pressed & (OSK_BTN_LEFT | OSK_BTN_RIGHT)) {
            int d = (pressed & OSK_BTN_RIGHT) ? 1 : OSK_ICAT_COUNT - 1;
            I.cat = (I.cat + (u32)d) % OSK_ICAT_COUNT;
            list_reset(l, osk_inv_player(), I.cat);
        }
        list_sync(l, INV_ROWS);
        list_nav(l, pressed);
        list_sync(l, INV_ROWS);
        const OskInvStack *st = list_stack(l);
        if ((pressed & OSK_BTN_CROSS) && st) inv_activate(st);
        if (pressed & OSK_BTN_SQUARE) inv_drop(l);
        list_sync(l, INV_ROWS);
        return (pressed & OSK_BTN_CIRCLE) != 0;
    }
    if (s == OSK_UI_CONTAINER) {
        if (!I.cont) return 1;
        if (I.auto_on) {
            I.auto_t -= dt;
            if (I.auto_t <= 0.f) {
                take_all();
                I.auto_on = 0;
                return 1;
            }
        }
        if (pressed & (OSK_BTN_LEFT | OSK_BTN_RIGHT)) I.col = (pressed & OSK_BTN_RIGHT) ? 1 : 0;
        List *l = I.col ? &I.pl : &I.cl;
        list_sync(&I.cl, CONT_ROWS);
        list_sync(&I.pl, CONT_ROWS);
        list_nav(l, pressed);
        list_sync(l, CONT_ROWS);
        if ((pressed & OSK_BTN_CROSS) && l->n) {
            const OskInvStack *st = list_stack(l);
            if (st && st->count >= osk_ui_quantity_threshold()) {
                I.qctx.kind = I.col == 0 ? 2 : 3;
                I.qctx.idx = l->idx[l->sel];
                osk_ui_open_quantity(I.col == 0 ? "TAKE HOW MANY?" : "STORE HOW MANY?", 1, st->count, st->count, inv_qty_cb, NULL);
            } else if (I.col == 0) {
                move_stack(I.cont, I.cl.idx[I.cl.sel], osk_inv_player(), 1, 0);
            } else {
                move_stack(osk_inv_player(), I.pl.idx[I.pl.sel], I.cont, 0, 0);
            }
        }
        if (pressed & OSK_BTN_TRIANGLE) take_all();
        list_sync(&I.cl, CONT_ROWS);
        list_sync(&I.pl, CONT_ROWS);
        return (pressed & OSK_BTN_CIRCLE) != 0;
    }
    if (s == OSK_UI_GIFT) {
        List *l = &I.pl;
        list_sync(l, INV_ROWS);
        list_nav(l, pressed);
        list_sync(l, INV_ROWS);
        const OskInvStack *st = list_stack(l);
        if ((pressed & OSK_BTN_CROSS) && st) {
            if (st->count >= osk_ui_quantity_threshold()) {
                I.qctx.kind = 4;
                I.qctx.idx = l->idx[l->sel];
                osk_ui_open_quantity("GIFT HOW MANY?", 1, st->count, 1, inv_qty_cb, NULL);
            } else {
                ui_inv_give_gift(l->idx[l->sel], 1);
            }
        }
        list_sync(l, INV_ROWS);
        return (pressed & OSK_BTN_CIRCLE) != 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ drawing */
static const char *armor_type_name(u32 t) { return t == 0 ? "LIGHT" : t == 1 ? "HEAVY" : "CLOTHING"; }

static void effect_text(const OskItemEffect *e, char *out, size_t cap) {
    static const char *av[3] = {"HEALTH", "MAGICKA", "STAMINA"};
    int a = osk_item_effect_av(e->mgef);
    if (a < 0) { snprintf(out, cap, "EFFECT %08X (NOT SIMULATED)", (unsigned)e->mgef); return; }
    if (e->duration) snprintf(out, cap, "RESTORE %s %.0f/S FOR %u S", av[a], (double)e->magnitude, (unsigned)e->duration);
    else snprintf(out, cap, "RESTORE %s %.0f", av[a], (double)e->magnitude);
}

static void detail(const OskUiDraw *d, int x, int y, u32 form) {
    OskItemInfo it;
    osk_items_get(form, &it);
    char l1[96] = "", l2[96] = "";
    switch (it.kind) {
    case OSK_ITEM_WEAPON:
        snprintf(l1, sizeof l1, "WEAPON   DAMAGE %.0f   REACH %.1f   SPEED %.1f%s", (double)it.damage, (double)it.reach,
                 (double)it.speed, it.anim_type > 6 ? "   (RANGED: NOT YET)" : "");
        break;
    case OSK_ITEM_ARMOR:
        snprintf(l1, sizeof l1, "APPAREL   ARMOR %.0f   %s%s", (double)it.armor_rating, armor_type_name(it.armor_type),
                 (it.biped & (1u << 9)) ? "   SHIELD" : "");
        break;
    case OSK_ITEM_AMMO: snprintf(l1, sizeof l1, "AMMO   DAMAGE %.0f", (double)it.damage); break;
    case OSK_ITEM_POTION:
    case OSK_ITEM_FOOD:
    case OSK_ITEM_POISON:
    case OSK_ITEM_INGREDIENT: {
        snprintf(l1, sizeof l1, "%s", osk_item_kind_name(it.kind));
        size_t n = 0;
        for (u32 i = 0; i < it.effect_count && i < 2 && n < sizeof l2; i++) {
            char e[48];
            effect_text(&it.effects[i], e, sizeof e);
            n += (size_t)snprintf(l2 + n, sizeof l2 - n, "%s%s", i ? "  /  " : "", e);
        }
        break;
    }
    default: snprintf(l1, sizeof l1, "%s", osk_item_kind_name(it.kind)); break;
    }
    textf(d, x, y, C_WHITE, "%s", l1);
    if (l2[0]) textf(d, x, y + LH, C_DIM, "%.70s", l2);
}

static void inv_row(const OskUiDraw *d, int x, int y, int cols, const OskInvStack *s, int sel, int active, int wide) {
    OskItemInfo it;
    osk_items_get(s->form, &it);
    char nm[48];
    osk_ui_sanitize(nm, sizeof nm, it.name);
    if (sel) ui_bar(d, x - 6, y, cols);
    u32 col = sel ? (active ? C_GOLD : C_WHITE) : C_WHITE;
    if (s->flags & OSK_INVF_EQUIPPED) textf(d, x, y, C_GREEN, "E");
    if (s->flags & OSK_INVF_STOLEN) textf(d, x + GW, y, C_RED, "S");
    if (wide)
        textf(d, x + 2 * GW, y, col, "%-32.32s %5d %7.1f %6d", nm, (int)s->count, (double)it.weight, (int)it.value);
    else
        textf(d, x + 2 * GW, y, col, "%-26.26s %5d", nm, (int)s->count);
}

static void draw_inventory(const OskUiDraw *d) {
    List *l = &I.inv;
    list_sync(l, INV_ROWS);
    const int x0 = 36, cols = 74, rows = 28, y0 = 20, tx = x0 + 18;
    ui_panel(d, x0, y0, cols, rows, 2);
    textf(d, x0 + (cols * GW - 9 * GW) / 2, y0 + LH / 2, C_TITLE, "INVENTORY");
    const OskInventory *p = osk_inv_player();
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    textf(d, tx, y0 + LH * 2, C_WHITE, "GOLD %d   WEIGHT %.1f   ARMOR %.0f   DAMAGE %.0f", (int)osk_inv_count(p, OSK_FORM_GOLD),
          (double)osk_inv_weight(p), (double)es.armor_rating, (double)es.weapon_damage);
    /* category tabs */
    int x = tx, y = y0 + LH * 3 + 6;
    textf(d, x, y, C_DIM, "$");
    x += 2 * GW;
    for (u32 c = 0; c < OSK_ICAT_COUNT; c++) {
        const char *n = osk_item_category_name(c);
        textf(d, x, y, c == I.cat ? C_GOLD : C_DIM, "%s", n);
        x += ((int)strlen(n) + 1) * GW;
    }
    textf(d, x, y, C_DIM, ";");
    y += LH + 6;
    textf(d, tx + 2 * GW, y, C_DIM, "%-32s %5s %7s %6s", "NAME", "QTY", "WEIGHT", "VALUE");
    y += LH;
    if (!l->n) textf(d, tx + 2 * GW, y, C_DIM, "NOTHING IN THIS CATEGORY");
    for (int i = l->scroll; i < (int)l->n && i < l->scroll + INV_ROWS; i++, y += LH)
        inv_row(d, tx, y, cols - 4, &p->s[l->idx[i]], i == l->sel, 1, 1);
    if (l->scroll > 0) textf(d, x0 + (cols - 2) * GW, y0 + LH * 6, C_DIM, "@");
    if (l->scroll + INV_ROWS < (int)l->n) textf(d, x0 + (cols - 2) * GW, y0 + LH * (5 + INV_ROWS), C_DIM, "&");
    const OskInvStack *st = list_stack(l);
    y = y0 + LH * 23 + 4;
    const char *act = "";
    if (st) {
        detail(d, tx, y, st->form);
        switch (st->kind) {
        case OSK_ITEM_WEAPON: case OSK_ITEM_ARMOR: case OSK_ITEM_AMMO:
            act = (st->flags & OSK_INVF_EQUIPPED) ? "~ UNEQUIP   " : "~ EQUIP   ";
            break;
        case OSK_ITEM_POTION: act = "~ DRINK   "; break;
        case OSK_ITEM_FOOD: case OSK_ITEM_INGREDIENT: act = "~ EAT   "; break;
        default: break;
        }
    }
    textf(d, tx, y0 + LH * 26 + 4, C_DIM, "%s[] DROP   $; CATEGORY   @& MOVE   } BACK", act);
}

static void draw_column(const OskUiDraw *d, int x0, int y0, int cols, List *l, int active, const char *title,
                        const char *sub, u32 sub_col) {
    ui_panel(d, x0, y0, cols, 25, 2);
    textf(d, x0 + 18, y0 + LH / 2, active ? C_TITLE : C_DIM, "%.34s", title);
    if (sub) textf(d, x0 + 18, y0 + LH * 3 / 2, sub_col, "%.34s", sub);
    int y = y0 + LH * 3;
    if (!l->n) textf(d, x0 + 18 + 2 * GW, y, C_DIM, "EMPTY");
    for (int i = l->scroll; i < (int)l->n && i < l->scroll + CONT_ROWS; i++, y += LH)
        inv_row(d, x0 + 18, y, cols - 3, &l->inv->s[l->idx[i]], i == l->sel && active, active, 0);
    if (l->scroll + CONT_ROWS < (int)l->n) textf(d, x0 + (cols - 2) * GW, y0 + LH * (2 + CONT_ROWS), C_DIM, "&");
}

static void draw_container(const OskUiDraw *d) {
    list_sync(&I.cl, CONT_ROWS);
    list_sync(&I.pl, CONT_ROWS);
    const int y0 = 24, cols = 38;
    char ptitle[64], psub[64];
    const OskInventory *p = osk_inv_player();
    snprintf(ptitle, sizeof ptitle, "PLAYER");
    snprintf(psub, sizeof psub, "GOLD %d   WEIGHT %.1f", (int)osk_inv_count(p, OSK_FORM_GOLD), (double)osk_inv_weight(p));
    draw_column(d, 24, y0, cols, &I.cl, I.col == 0, I.name, I.owned ? "OWNED - TAKING IS STEALING" : NULL, C_RED);
    draw_column(d, 24 + cols * GW + 12, y0, cols, &I.pl, I.col == 1, ptitle, psub, C_DIM);
    const List *l = I.col ? &I.pl : &I.cl;
    const OskInvStack *st = list_stack(l);
    int y = y0 + LH * 25 + 6;
    ui_panel(d, 24, y, 2 * cols + 1, 3, 2);
    if (st) detail(d, 42, y + 2, st->form);
    const char *verb = I.col ? "STORE" : I.owned ? "STEAL" : "TAKE";
    textf(d, 42, y + LH * 2 + 2, C_DIM, "~ %s   ^ %s ALL   $; SWITCH   @& MOVE   } CLOSE", verb, I.owned ? "STEAL" : "TAKE");
}

static void draw_gift(const OskUiDraw *d) {
    List *l = &I.pl;
    list_sync(l, INV_ROWS);
    const OskInventory *p = osk_inv_player();
    const int x0 = 48, y0 = 24, cols = 72;
    ui_panel(d, x0, y0, cols, 26, 2);
    const int tx = x0 + 18;
    textf(d, tx, y0 + LH / 2, C_TITLE, "GIFT TO %-28.28s   DISPOSITION %d", I.name, (int)I.gift.disposition);
    int y = y0 + LH * 3;
    if (!l->n) textf(d, tx + 2 * GW, y, C_DIM, "NO ITEMS TO GIFT");
    for (int i = l->scroll; i < (int)l->n && i < l->scroll + INV_ROWS; i++, y += LH)
        inv_row(d, tx, y, cols - 4, &p->s[l->idx[i]], i == l->sel, 1, 1);
    const OskInvStack *st = list_stack(l);
    if (st) detail(d, tx, y0 + LH * 21 + 4, st->form);
    textf(d, tx, y0 + LH * 24 + 4, C_DIM, "~ GIVE GIFT   @& MOVE   } DONE");
}

void ui_inv_draw(OskUiScreen s, const OskUiDraw *d) {
    u64 t0 = osk_time_us();
    if (s == OSK_UI_INVENTORY) draw_inventory(d);
    else if (s == OSK_UI_CONTAINER) draw_container(d);
    else if (s == OSK_UI_GIFT) draw_gift(d);
    u32 us = (u32)(osk_time_us() - t0);
    I.st.last_draw_us = us;
    if (us > I.st.max_draw_us) I.st.max_draw_us = us;
}
