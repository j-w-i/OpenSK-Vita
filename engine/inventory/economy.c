/* Merchants (vendor factions, restocking, Investor, Master Trader, fences) and the staff enchanter's recipes. See
 * inventory.h. The gold a merchant has is in the levelled lists of the container; the two perks work by making lists
 * certain that otherwise never give anything (a GLOB holds their chance of nothing: 100, set to 0). */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"

#include <osk/records_ui.h>

#include <math.h>
#include <string.h>

#include "core/log.h"
#include "game/num.h"
#include "game/perk_engine.h"

#define PERK_MERCHANT 0x00058F7Au
#define PERK_FENCE 0x00058F79u
#define PERK_INVESTOR 0x00058F7Bu
#define GLOB_INVEST_AMOUNT 0x000F7CB2u
#define GLOB_MASTER_TRADER 0x0010C1CBu
#define LVLI_STORE_UPGRADE 0x000ABD99u /* PerkInvestorStoreUpgrade, 500 gold */

typedef struct Merchant {
    u32 chest;
    s32 last_day;   /* of the last restock, -1 = never */
    u32 invested;
} Merchant;         /* 12 B, saved as it is */

static struct {
    Merchant m[OSK_MERCHANT_MAX];
    u32 n;
    u32 master;
    const Merchant *now;  /* whose container is being rolled */
    u32 upgraded;         /* its store upgrade list was found */
} E;

static Merchant *find(u32 chest, int make) {
    for (u32 i = 0; i < E.n; i++)
        if (E.m[i].chest == chest) return &E.m[i];
    if (!make || !chest) return NULL;
    u32 at = E.n;
    if (at == OSK_MERCHANT_MAX) { /* never in vanilla (145): the one longest not visited and without an investment */
        at = 0;
        for (u32 i = 1; i < E.n; i++)
            if (E.m[i].invested < E.m[at].invested || (E.m[i].invested == E.m[at].invested && E.m[i].last_day < E.m[at].last_day)) at = i;
    } else {
        E.n++;
    }
    E.m[at] = (Merchant){chest, -1, 0};
    return &E.m[at];
}

/* ------------------------------------------------------------------ vendor factions */
int osk_merchant_info(u32 faction, OskMerchantInfo *o) {
    memset(o, 0, sizeof *o);
    const OskRecFacx *f = osk_rec_facx(faction);
    if (f) {
        if (!(f->flags & OSK_FACT_F_VENDOR) && !f->merchant_chest) return 0;
        o->chest = f->merchant_chest, o->base = f->merchant_base, o->list = f->vendor_list;
        o->start_hour = f->start_hour, o->end_hour = f->end_hour;
        o->buys_stolen = f->buys_stolen, o->not_list = f->not_sell_buy;
    } else { /* older paks */
        const OskRecLookup *t = osk_rec_shared(OSK_FOURCC('V', 'E', 'N', 'D'));
        const OskRecVend *v = t ? (const OskRecVend *)osk_rec_lookup_row_ptr(t, faction) : NULL;
        if (!v) return 0;
        o->chest = v->chest, o->base = v->base, o->list = v->list;
        o->start_hour = v->from, o->end_hour = v->to;
        o->buys_stolen = v->only_stolen, o->not_list = v->not_list;
    }
    o->faction = faction;
    return 1;
}

int osk_merchant_open_now(const OskMerchantInfo *m, f32 h) {
    const f32 a = m->start_hour, b = m->end_hour;
    return a < b ? h >= a && h < b : a > b ? h >= a || h < b : 0;
}

/* ------------------------------------------------------------------ restocking */
int osk_merchant_visit(u32 chest, f32 days) {
    static OskRecGmstCache respawn;
    Merchant *m = find(chest, 1);
    if (!m) return 0;
    const s32 today = (s32)osk_f32_in(days, 0.f, 2e9f);
    if (m->last_day != -1 && (u32)today - (u32)m->last_day < (u32)osk_rec_gmst_i32_cached(&respawn, "iDaysToRespawnVendor", 2)) return 0;
    m->last_day = today;
    osk_loot_forget(chest);
    return 1;
}

OskInventory *osk_merchant_open(const OskMerchantInfo *m, f32 days) {
    if (!m->chest) return NULL;
    if (m->own) {
        OskInventory *pack = osk_loot_open(m->chest, m->base, OSK_CONT_KIND_CORPSE);
        osk_loot_touch(m->chest);
        return pack;
    }
    osk_merchant_visit(m->chest, days);
    OskInventory *inv = osk_loot_open(m->chest, m->base, OSK_CONT_KIND_CONTAINER);
    if (inv && !inv->n) { /* who buys all of it leaves his gold there: with nothing at all it was filled while the card could not be read */
        osk_loot_forget(m->chest);
        inv = osk_loot_open(m->chest, m->base, OSK_CONT_KIND_CONTAINER);
    }
    if (inv && inv->n) osk_loot_touch(m->chest); /* keep it: what is sold and bought stays until the next restock */
    return inv;
}

s32 osk_merchant_gold(u32 chest) {
    return osk_loot_origin(chest, NULL, NULL) ? osk_inv_count(osk_loot_open(chest, 0, OSK_CONT_KIND_CONTAINER), OSK_FORM_GOLD) : 0;
}
s32 osk_merchant_last_restock(u32 chest) {
    const Merchant *m = find(chest, 0);
    return m ? m->last_day : -1;
}

u32 inv_merchant_begin(u32 chest, u32 seed) {
    E.now = E.n ? find(chest, 0) : NULL;
    E.upgraded = 0;
    if (!E.now || E.now->last_day < 0) return seed;
    const u32 s = seed ^ ((u32)E.now->last_day + 1u) * 0x9E3779B1u; /* other goods each time, the same when asked again */
    return s ? s : 1u;
}
int inv_merchant_unlocks(u32 global, const u32 *e, u32 n) {
    if (E.master && global == GLOB_MASTER_TRADER) return 1;
    for (u32 i = 0; E.now && E.now->invested && i < n; i++)
        if (e[i * 3 + 1] == LVLI_STORE_UPGRADE) { E.upgraded = 1; return 1; }
    return 0;
}
void inv_merchant_end(OskInventory *inv) {
    /* a store without an upgrade list of its own */
    if (E.now && E.now->invested && !E.upgraded) osk_inv_add(inv, OSK_FORM_GOLD, OSK_MERCHANT_INVESTMENT, 0);
    E.now = NULL;
}

/* ------------------------------------------------------------------ deals */
u32 osk_merchant_invest_global(u32 cont) {
    const OskRecLookup *tc = inv_tab(INV_TAB_CONT), *tl = inv_tab(INV_TAB_LVLI);
    OskRecCont c;
    if (!osk_items_is_container(cont) || !osk_rec_lookup_row(tc, cont, &c, sizeof c)) return 0;
    u32 e[64 * 2], x[8 * 3];
    const u32 n = osk_rec_lookup_list(tc, c.items, 2, e, 64);
    for (u32 i = 0; i < n; i++) {
        OskRecLvl l;
        if (!inv_is_lvli(e[i * 2]) || !osk_rec_lookup_row(tl, e[i * 2], &l, sizeof l) || !l.global) continue;
        const u32 k = osk_rec_lookup_list(tl, l.entries, 3, x, 8);
        for (u32 j = 0; j < k; j++)
            if (x[j * 3 + 1] == LVLI_STORE_UPGRADE) return l.global;
    }
    return 0;
}

int osk_merchant_invested(u32 chest) {
    const Merchant *m = find(chest, 0);
    return m && m->invested;
}

OskResult osk_merchant_invest(u32 chest) {
    Merchant *m;
    if (!chest || !inv_perk(PERK_INVESTOR) || osk_merchant_invested(chest)) return OSK_ERR_UNSUPPORTED;
    f32 amount = OSK_MERCHANT_INVESTMENT;
    inv_read_glob(GLOB_INVEST_AMOUNT, &amount);
    const s32 gold = amount > 0.f ? (s32)amount : 0;
    if (osk_inv_count(osk_inv_player(), OSK_FORM_GOLD) < gold) return OSK_ERR_NOT_FOUND;
    if (!(m = find(chest, 1))) return OSK_ERR_UNSUPPORTED;
    osk_inv_remove(osk_inv_player(), OSK_FORM_GOLD, gold);
    m->invested = 1;
    OSK_LOGI("items: invested %d gold in merchant %08x", (int)gold, (unsigned)chest);
    return OSK_OK;
}

void osk_merchant_set_master_trader(int on) { E.master = on != 0; }
int osk_merchant_master_trader(void) { return (int)E.master; }

/* ------------------------------------------------------------------ what they buy */
int osk_merchant_buys(const OskMerchantInfo *m, const OskInvStack *s, int any_goods, int any_stolen) {
    OskItemInfo it;
    if (s->kind == OSK_ITEM_KEY || s->kind == OSK_ITEM_GOLD || osk_inv_quest_item(s)) return 0;
    if (osk_items_get(s->form, &it) && !it.playable) return 0;
    if (m->list && !any_goods) {
        u32 kw[32], n, listed = 0;
        const u32 nk = osk_items_keywords(s->form, kw, 32);
        const u32 *l = osk_rec_flst(m->list, &n);
        if (!nk) return 0;
        for (u32 i = 0; i < n && !listed; i++)
            for (u32 k = 0; k < nk && !listed; k++) listed = l[i] == kw[k];
        if (listed == (u32)(m->not_list != 0)) return 0;
    }
    return m->buys_stolen || any_stolen || !(s->flags & OSK_INVF_STOLEN);
}

void osk_merchant_player_perks(int *any_goods, int *any_stolen) {
    OskInvEnchBonuses b; /* actor values BypassVendorStolenCheck 93, BypassVendorKeywordCheck 94 (TESV.exe 0x842da8) */
    osk_inv_total_bonuses(&b);
    *any_goods = inv_perk(PERK_MERCHANT) || b.av_mod[94] != 0.f;
    *any_stolen = inv_perk(PERK_FENCE) || b.av_mod[93] != 0.f;
}

void osk_merchant_prices(f32 speech, const OskPerkOwner *buyer, u32 merchant_ref, f32 *buy, f32 *sell) {
    static OskRecGmstCache c[6];
    const f32 hi = osk_rec_gmst_f32_cached(&c[0], "fBarterMax", 3.3f), lo = osk_rec_gmst_f32_cached(&c[1], "fBarterMin", 2.f);
    f32 b = hi - (hi - lo) * osk_f32_in(speech, 0.f, 1e6f) * 0.01f;
    b = fmaxf(b, osk_rec_gmst_f32_cached(&c[2], "fBarterBuyMin", 1.05f));
    f32 s = fminf(1.f / b, osk_rec_gmst_f32_cached(&c[3], "fBarterSellMax", 0.95f));
    if (buyer) {
        b = osk_perk_value2(buyer, OSK_EP_MODIFY_BUY_PRICES, merchant_ref, b);
        s = osk_perk_value2(buyer, OSK_EP_MODIFY_SELL_PRICES, merchant_ref, s);
    }
    if (buy) *buy = fmaxf(fmaxf(b, osk_rec_gmst_f32_cached(&c[4], "fMinBuyMult", 1.05f)), 1.f);
    if (sell) *sell = fminf(fminf(s, osk_rec_gmst_f32_cached(&c[5], "fMaxSellMult", 1.f)), 1.f);
}

/* ------------------------------------------------------------------ saved with the containers: count, master trader, Merchant each */
void inv_merchant_reset(void) { memset(&E, 0, sizeof E); }
u32 inv_merchant_save(u8 *p) {
    if (p) {
        memcpy(p, &E.n, 4);
        memcpy(p + 4, &E.master, 4);
        memcpy(p + 8, E.m, E.n * sizeof *E.m);
    }
    return 8u + E.n * (u32)sizeof *E.m;
}
u32 inv_merchant_load(const u8 *p, u32 size) {
    u32 h[2];
    if (size < sizeof h) return 0;
    memcpy(h, p, sizeof h);
    if (h[0] > OSK_MERCHANT_MAX || size < 8u + h[0] * sizeof *E.m) return 0;
    memcpy(E.m, p + 8, h[0] * sizeof *E.m);
    E.n = h[0];
    E.master = h[1] != 0;
    return 8u + h[0] * (u32)sizeof *E.m;
}

/* ------------------------------------------------------------------ staffs */
#define ANIM_STAFF 8
int osk_staff_is_blank(u32 form) {
    OskItemInfo it;
    return osk_items_kind(form) == OSK_ITEM_WEAPON && osk_items_get(form, &it) && it.anim_type == ANIM_STAFF && !it.enchantment;
}

u32 osk_staff_recipes(u32 bench, OskStaffRecipe *out, u32 cap) {
    const OskRecLookup *t = bench ? osk_rec_shared(OSK_FOURCC('C', 'O', 'B', 'J')) : NULL;
    u32 found = 0;
    for (u32 i = 0; t && i < t->hdr.count; i++) {
        OskRecCobj c;
        OskItemInfo it;
        if (!osk_rec_lookup_row_at(t, i, &c, sizeof c) || c.bench != bench) continue;
        if (osk_items_kind(c.created) != OSK_ITEM_WEAPON || !osk_items_get(c.created, &it) || it.anim_type != ANIM_STAFF) continue;
        u32 e[8 * 2];
        const u32 n = osk_rec_lookup_list(t, c.items, 2, e, 8);
        OskStaffRecipe r = {c.created, 0, 0, 0, t->keys[i]};
        for (u32 k = 0; k < n; k++) {
            if (!r.blank && osk_staff_is_blank(e[k * 2])) r.blank = e[k * 2];
            else if (!r.stone) r.stone = e[k * 2], r.stone_count = (s32)e[k * 2 + 1];
        }
        if (!r.blank) continue;
        if (found < cap) out[found] = r;
        found++;
    }
    return found;
}

static OskResult pay(u32 blank, u32 stone, s32 stones) {
    OskInventory *inv = osk_inv_player();
    const int at = osk_inv_find(inv, blank); /* (osk_inv_count counts staffs already made out of it) */
    if (at < 0 || (stone && osk_inv_count(inv, stone) < stones)) return OSK_ERR_NOT_FOUND;
    osk_inv_remove_at(inv, (u32)at, 1);
    if (stone) osk_inv_remove(inv, stone, stones);
    return OSK_OK;
}

OskResult osk_staff_craft(const OskStaffRecipe *r) {
    if (!r->created || !r->blank) return OSK_ERR_UNSUPPORTED;
    const OskResult e = pay(r->blank, r->stone, r->stone_count);
    if (e == OSK_OK) osk_inv_add(osk_inv_player(), r->created, 1, 0); /* room: the blank staff's stack or a new one */
    return e;
}

u32 osk_staff_enchant(u32 blank, u32 ench, u32 stone, s32 stones) {
    OskRecEnch e;
    OskMadeItem m;
    u32 n = 0;
    memset(&m, 0, sizeof m);
    if (!osk_staff_is_blank(blank) || !inv_read_ench(ench, &e, m.fx, OSK_MADE_EFFECTS, &n) || !n) return 0;
    m.base = osk_item_base(blank);
    m.n = (u8)n;
    m.ench = ench;
    m.max_charge = e.charge > 0 ? (f32)e.charge : 0.f;
    m.charge_cost = osk_ench_cost(ench);
    const u32 form = osk_items_make(&m);
    if (!form || pay(blank, stone, stones) != OSK_OK) return 0;
    osk_inv_add(osk_inv_player(), form, 1, 0);
    return form;
}
