/* Inventories, the player's equipment, consumables, poisons, runtime enchantments and the INVT save blob. */
#include "game/play_perks.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"
#include "core/say.h"

#include <osk/utf8.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/log.h"

#define MAX_COUNT 0x3FFFFFFF

/* ------------------------------------------------------------------ generic inventory */
void osk_inv_init(OskInventory *inv, OskInvStack *storage, u32 cap) {
    inv->s = storage;
    inv->cap = (u16)(cap > 0xFFFFu ? 0xFFFFu : cap);
    inv->n = 0;
    inv->revision = 1;
}

void osk_inv_clear(OskInventory *inv) {
    for (u32 i = 0; i < inv->n; i++) inv_xd_free(inv_xid(&inv->s[i]));
    inv->n = 0;
    inv->revision++;
}

static int has_room(OskInventory *inv) { return inv->n < inv->cap || inv_loot_grow(inv); }

static int stack_of(const OskInventory *inv, u32 form, u16 flags, u32 id) {
    const u16 key = flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST);
    for (u32 i = 0; i < inv->n; i++) {
        const OskInvStack *s = &inv->s[i];
        if (s->form == form && (s->flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST)) == key && inv_xd_equal(inv_xid(s), id)) return (int)i;
    }
    return -1;
}

s32 inv_add_id(OskInventory *inv, u32 form, s32 count, u16 flags, u32 id) {
    if (!inv || !form || count <= 0) return 0;
    if (inv_is_lvli(form)) { /* issue #29: a levelled list is never an item: what it gives goes in */
        static u32 seed;
        if (!seed) seed = osk_loot_seed(form);
        if (!osk_loot_resolve_lvli(form, count, &seed, osk_loot_level(), inv)) return 0;
        inv_xd_free(id);
        return count;
    }
    flags &= (u16)(form == OSK_FORM_GOLD ? OSK_INVF_QUEST : OSK_INVF_STOLEN | OSK_INVF_QUEST); /* (nobody can tell whose a coin was: guards took them along with the fine) */
    int i = stack_of(inv, form, flags, id);
    if (i < 0) {
        if (!has_room(inv)) return 0;
        i = inv->n++;
        OskInvStack *s = &inv->s[i];
        s->form = form;
        s->count = 0;
        s->flags = flags;
        u8 k = osk_items_kind(form);
        s->kind = k ? k : (u8)OSK_ITEM_MISC;
        s->pad = 0;
        inv_set_xid(s, id);
    } else if (id && inv_xid(&inv->s[i]) != id) {
        inv_xd_free(id);
    }
    if (count > MAX_COUNT - inv->s[i].count) count = MAX_COUNT - inv->s[i].count;
    inv->s[i].count += count;
    inv->revision++;
    return count;
}

s32 osk_inv_add(OskInventory *inv, u32 form, s32 count, u16 flags) { return inv_add_id(inv, form, count, flags, 0); }

s32 osk_inv_add_extra(OskInventory *inv, u32 form, s32 count, u16 flags, const OskItemExtra *x) {
    if (!inv || !form || count <= 0) return 0;
    const u32 id = x ? inv_xd_new(x) : 0;
    const s32 n = inv_add_id(inv, form, count, flags, id);
    if (n <= 0) inv_xd_free(id);
    return n;
}

static void drop_stack(OskInventory *inv, u32 i) {
    if (inv->s[i].flags & (OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L)) inv_player_mark_dirty();
    inv_xd_free(inv_xid(&inv->s[i]));
    memmove(&inv->s[i], &inv->s[i + 1], sizeof(OskInvStack) * (inv->n - i - 1));
    inv->n--;
}

/* The thing itself or what the player made of it. */
static int is(const OskInvStack *s, u32 form) { return s->form == form || osk_item_base(s->form) == form; }

static int from_both_hands(const OskInventory *inv, const OskInvStack *s) { /* (the player's only: nobody else keeps anything) */
    return s->flags & OSK_INVF_EQUIPPED && s->count <= 0 && inv == osk_inv_player() && osk_inv_hands_of(s->form) == 3;
}
static int scroll_for_both(u32 form) { /* one of it fills both hands */
    OskItemInfo it;
    return osk_items_kind(form) == OSK_ITEM_SCROLL && osk_items_get(form, &it) && it.anim_type;
}
s32 osk_inv_remove_at(OskInventory *inv, u32 idx, s32 count) {
    if (!inv || idx >= inv->n || count <= 0) return 0;
    OskInvStack *s = &inv->s[idx];
    s32 take = s->count < count ? s->count : count;
    s->count -= take;
    const int both = from_both_hands(inv, s);
    if (s->count <= 0) {
        drop_stack(inv, idx);
    } else if (s->count == 1 && (s->flags & OSK_INVF_EQUIP_R) && (s->flags & OSK_INVF_EQUIP_L) && !scroll_for_both(s->form)) {
        /* Can no longer dual-wield two copies from a single-item stack. */
        s->flags &= (u16)~OSK_INVF_EQUIP_L;
        inv_player_mark_dirty();
    }
    inv->revision++;
    if (both) osk_inv_hands_back();
    return take;
}

s32 osk_inv_remove(OskInventory *inv, u32 form, s32 count) {
    if (!inv || count <= 0) return 0;
    s32 left = count;
    int both = 0;
    /* plain stacks first, quest/stolen after (scripts remove what they gave), improved ones last; of each, those with
     * extra data last */
    for (int pass = 0, own = osk_inv_extra_used() ? 1 : 2; pass < 8 && left > 0; pass += own)
        for (u32 i = inv->n; i-- > 0 && left > 0;) {
            OskInvStack *s = &inv->s[i];
            if (!is(s, form) || (s->form != form) != pass >> 2 || ((s->flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST)) != 0) != (pass >> 1 & 1) ||
                (inv_xid(s) != 0) != (pass & 1)) continue;
            s32 take = s->count < left ? s->count : left;
            s->count -= take;
            left -= take;
            both |= from_both_hands(inv, s);
            if (s->count <= 0) drop_stack(inv, i);
            else if (s->count == 1 && (s->flags & OSK_INVF_EQUIP_R) && (s->flags & OSK_INVF_EQUIP_L) && !scroll_for_both(s->form)) {
                s->flags &= (u16)~OSK_INVF_EQUIP_L;
                inv_player_mark_dirty();
            }
        }
    if (left != count) inv->revision++;
    if (both) osk_inv_hands_back();
    return count - left;
}

s32 osk_inv_count(const OskInventory *inv, u32 form) {
    s32 n = 0;
    for (u32 i = 0; inv && i < inv->n; i++)
        if (is(&inv->s[i], form)) n += inv->s[i].count;
    return n;
}

int osk_inv_find(const OskInventory *inv, u32 form) {
    for (u32 i = 0; inv && i < inv->n; i++)
        if (inv->s[i].form == form) return (int)i;
    return -1;
}

f32 osk_inv_weight(const OskInventory *inv) {
    f32 w = 0.f;
    for (u32 i = 0; inv && i < inv->n; i++) {
        if (inv->s[i].kind == OSK_ITEM_GOLD) continue;
        w += osk_items_weight(inv->s[i].form, NULL, NULL) * (f32)inv->s[i].count;
    }
    return w;
}

static const OskPerkOwner *s_perks;
void osk_inv_set_perks(const OskPerkOwner *o) { s_perks = o; }
static void worn_begin(u32 form);

f32 osk_inv_carry_weight(const OskInventory *inv, int weightless_heavy, int weightless_light) {
    f32 w = 0.f;
    const OskPerkOwner *po = s_perks && inv == osk_inv_player() ? s_perks : NULL;
    for (u32 i = 0; inv && i < inv->n; i++) {
        if (inv->s[i].kind == OSK_ITEM_GOLD) continue;
        u32 kind = 0;
        s32 armor_type = 0, cnt = inv->s[i].count;
        const f32 each = osk_items_weight(inv->s[i].form, &kind, &armor_type);
        if ((inv->s[i].flags & OSK_INVF_EQUIPPED) && kind == OSK_ITEM_ARMOR && cnt > 0) {
            int free_worn = (armor_type == 1 && weightless_heavy) || (armor_type == 0 && weightless_light);
            if (free_worn) cnt -= 1;
            else if (po) cnt -= 1, w += osk_pperk_armor_weight(po, osk_item_base(inv->s[i].form), each); /* the worn one alone */
        }
        if (cnt > 0) w += each * (f32)cnt;
    }
    return w;
}

u32 osk_inv_list(const OskInventory *inv, u32 cat, u16 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; inv && i < inv->n && n < cap; i++)
        if (osk_item_in_category(inv->s[i].kind, cat) && osk_item_shown(inv->s[i].form)) out[n++] = (u16)i;
    /* insertion sort: equipped first, then name, then form (stable for equal names) */
    for (u32 i = 1; i < n; i++) {
        u16 v = out[i];
        const OskInvStack *a = &inv->s[v];
        OskItemInfo ia;
        osk_items_get(a->form, &ia);
        u32 j = i;
        while (j > 0) {
            const OskInvStack *b = &inv->s[out[j - 1]];
            int ea = (a->flags & OSK_INVF_EQUIPPED) != 0, eb = (b->flags & OSK_INVF_EQUIPPED) != 0;
            int less;
            if (ea != eb) less = ea > eb;
            else {
                OskItemInfo ib;
                osk_items_get(b->form, &ib);
                int c = strcmp(ia.name, ib.name);
                less = c < 0 || (c == 0 && a->form < b->form);
            }
            if (!less) break;
            out[j] = out[j - 1];
            j--;
        }
        out[j] = v;
    }
    return n;
}

s32 osk_inv_transfer(OskInventory *src, u32 idx, s32 count, OskInventory *dst, u16 add_flags) {
    if (!src || !dst || idx >= src->n || count <= 0) return 0;
    OskInvStack s = src->s[idx];
    if (count > s.count) count = s.count;
    u16 fl = (u16)((s.flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST)) | add_flags);
    const u32 own = inv_xid(&s), id = own && count < s.count ? inv_xd_clone(own) : own;
    s32 moved = inv_add_id(dst, s.form, count, fl, id);
    if (moved <= 0) {
        if (id != own) inv_xd_free(id);
        return 0;
    }
    if (id && id == own) inv_set_xid(&src->s[idx], 0); /* it went along */
    osk_inv_remove_at(src, idx, moved);
    return moved;
}

/* ------------------------------------------------------------------ extra data of a stack (the pool: extra_data.c) */
u32 osk_inv_stack_extra(const OskInvStack *s, OskItemExtra *out) { return inv_xd_get(inv_xid(s), out); }

/* One item of stack idx on its own, with the stack's flags (a hand each when both hold one; hand -1 = the right one
 * first). Returns its index, idx itself when it cannot be split. */
static int isolate(OskInventory *inv, u32 idx, int hand) {
    if (inv->s[idx].count <= 1 || !has_room(inv)) return (int)idx;
    OskInvStack *s = &inv->s[idx];
    const u32 own = inv_xid(s), id = own ? inv_xd_clone(own) : 0;
    if (own && !id) return (int)idx;
    OskInvStack *o = &inv->s[inv->n];
    *o = *s;
    o->count = 1;
    inv_set_xid(o, id);
    s->count--;
    if ((s->flags & OSK_INVF_EQUIP_R) && (s->flags & OSK_INVF_EQUIP_L)) {
        o->flags &= (u16)~(hand == 1 ? OSK_INVF_EQUIP_R : OSK_INVF_EQUIP_L);
        s->flags &= (u16)~(hand == 1 ? OSK_INVF_EQUIP_L : OSK_INVF_EQUIP_R);
    } else {
        s->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
    }
    inv->revision++;
    return inv->n++;
}

/* Puts stack idx together with an equal one. Returns where it is. */
static int rejoin(OskInventory *inv, int idx) {
    const OskInvStack *s = &inv->s[idx];
    const u16 key = s->flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST);
    for (u32 i = 0; i < inv->n; i++) {
        OskInvStack *o = &inv->s[i];
        if ((int)i == idx || o->form != s->form || (o->flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST)) != key || !inv_xd_equal(inv_xid(o), inv_xid(s)) || o->count > MAX_COUNT - s->count) continue;
        o->count += s->count;
        o->flags |= s->flags & (OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
        inv_xd_free(inv_xid(s));
        memmove(&inv->s[idx], &inv->s[idx + 1], sizeof(OskInvStack) * (inv->n - (u32)idx - 1u));
        inv->n--;
        inv->revision++;
        return (int)i > idx ? (int)i - 1 : (int)i;
    }
    return idx;
}

static int set_extra(OskInventory *inv, int idx, int hand, const OskItemExtra *x) {
    const u32 want = x ? x->has : 0;
    if (!want && !inv_xid(&inv->s[idx])) return idx;
    idx = isolate(inv, (u32)idx, hand);
    OskInvStack *s = &inv->s[idx];
    const u32 id = inv_xid(s);
    if (id && want) inv_set_xid(s, inv_xd_set(id, x));
    else if (id) { inv_xd_free(id); inv_set_xid(s, 0); }
    else inv_set_xid(s, inv_xd_new(x));
    return inv_xid(s) ? idx : rejoin(inv, idx);
}

int osk_inv_set_extra(OskInventory *inv, u32 idx, const OskItemExtra *x) {
    if (!inv || idx >= inv->n) return -1;
    if (inv->s[idx].count > 1 && !has_room(inv)) return -1;
    const int at = set_extra(inv, (int)idx, -1, x);
    inv->revision++;
    if (inv->s[at].flags & OSK_INVF_EQUIPPED) inv_player_mark_dirty();
    return x && x->has && !inv_xid(&inv->s[at]) ? -1 : at;
}

int osk_inv_remake(OskInventory *inv, u32 idx, u32 form, u32 drop) {
    if (!inv || !form || idx >= inv->n) return -1;
    int at = isolate(inv, idx, -1);
    OskInvStack *s = &inv->s[at];
    if (s->count != 1) return -1;
    OskItemExtra x;
    if (osk_inv_stack_extra(s, &x) & drop) {
        x.has &= ~drop;
        inv_set_xid(s, inv_xd_set(inv_xid(s), &x));
    }
    s->form = form;
    const u8 k = osk_items_kind(form);
    if (k) s->kind = k;
    at = rejoin(inv, at);
    inv->revision++;
    if (inv->s[at].flags & OSK_INVF_EQUIPPED) inv_player_mark_dirty();
    return at;
}

static void apply_extra(const OskInvStack *s, OskItemInfo *it) {
    OskItemExtra x;
    const u32 has = osk_inv_stack_extra(s, &x);
    if (has & OSK_XD_NAME) snprintf(it->name, sizeof it->name, "%s", x.name), osk_utf8_trim(it->name);
    if (has & OSK_XD_HEALTH) {
        OskMadeItem m;
        memset(&m, 0, sizeof m);
        m.quality = (u8)osk_item_health_quality(x.health);
        inv_made_info(&m, it);
    }
}
int osk_inv_stack_info(const OskInvStack *s, OskItemInfo *out) {
    const int known = osk_items_get(s->form, out);
    if (inv_xid(s)) apply_extra(s, out);
    return known;
}

/* ------------------------------------------------------------------ player */
#define FORM_IRON_SWORD 0x00012EB7u
#define FORM_IRON_SHIELD 0x00012EB6u
#define FORM_AZURAS_STAR 0x00063B27u
#define FORM_BLACK_STAR 0x00063B29u
#define PERK_EXPERIMENTER_1 0x00058218u
#define PERK_EXPERIMENTER_2 0x00105F2Au
#define PERK_EXPERIMENTER_3 0x00105F2Bu
#define PERK_CONCENTRATED_POISON 0x00105F2Fu

static const u32 kStartArmor[] = {0x00012E49u /* cuirass */, 0x00012E46u /* gauntlets */, 0x00012E4Bu /* boots */,
                                  0x00012E4Du /* helmet */, FORM_IRON_SHIELD};
static f32 fallback_ar(u32 form) {
    switch (form) {
    case 0x00012E49u: return 25.f;
    case 0x00012E46u: return 10.f;
    case 0x00012E4Bu: return 10.f;
    case 0x00012E4Du: return 15.f;
    case FORM_IRON_SHIELD: return 20.f;
    default: return 0.f;
    }
}
static u32 fallback_biped(u32 form) {
    switch (form) {
    case 0x00012E49u: return 1u << 2;
    case 0x00012E46u: return 1u << 3;
    case 0x00012E4Bu: return 1u << 7;
    case 0x00012E4Du: return (1u << 0) | (1u << 1);
    case FORM_IRON_SHIELD: return 1u << 9;
    default: return 0u;
    }
}

#define MAX_EFFECTS_V1 8
#define MAX_EFFECTS 32
#define MAX_WORN 16
#define MAX_WEAP_CHARGES 64
#define MAX_WEAP_POISONS 8 /* these two: in blobs before v4 */

enum { FX_VITAL = 0, FX_MOD = 1, FX_INVIS = 2, FX_WATERBREATHE = 3 };

typedef struct ActiveEffectV1 {
    u32 av;
    f32 per_s;
    f32 left;
    f32 instant;
} ActiveEffectV1;

typedef struct ActiveEffect {
    u32 mgef;
    s16 av;          /* FX_VITAL: 0/1/2 (HP/MP/SP); FX_MOD: Skyrim AV index */
    u8 kind;         /* FX_* */
    u8 detrimental;
    f32 per_s;       /* FX_VITAL: signed per second; FX_MOD: signed magnitude */
    f32 left;        /* seconds left */
    f32 instant;     /* FX_VITAL: applied on next tick */
    u32 from;        /* what he took; in a save these follow all the rest */
} ActiveEffect;
#define EFFECT_SAVED ((u32)offsetof(ActiveEffect, from))

typedef struct ActivePoison {
    u32 form;
    u32 charges;
    u32 nfx;
    OskItemEffect fx[OSK_MADE_EFFECTS]; /* (as in saves of before 1.0) */
} ActivePoison;

typedef struct WeaponPoisonSlot {
    u32 weapon_form;
    ActivePoison poison;
} WeaponPoisonSlot;

typedef struct WeapCharge {
    u32 form;
    f32 cur, max, cost;
} WeapCharge;

static int (*s_perk_fn)(u32 perk);
void osk_inv_set_perk_fn(int (*fn)(u32 perk)) { s_perk_fn = fn; }
static int (*s_quest_item_fn)(u32 base);
void osk_inv_set_quest_item_fn(int (*fn)(u32 base)) { s_quest_item_fn = fn; }
static int (*s_quest_place_fn)(u32 base, u32 container);
void osk_inv_set_quest_place_fn(int (*fn)(u32 base, u32 container)) { s_quest_place_fn = fn; }
int osk_inv_stays(const OskInvStack *s, u32 container) {
    return osk_inv_quest_item(s) && !(container && s_quest_place_fn && s_quest_place_fn(osk_item_base(s->form), container));
}
int osk_inv_quest_item(const OskInvStack *s) {
    return s && (s->flags & OSK_INVF_QUEST || (s_quest_item_fn && s_quest_item_fn(osk_item_base(s->form))));
}
static void (*s_left_fn)(u32 form, s32 count, u32 to);
void osk_inv_set_left_fn(void (*fn)(u32 form, s32 count, u32 to)) { s_left_fn = fn; }
void osk_inv_left(u32 form, s32 count, u32 to) { if (s_left_fn && count > 0) s_left_fn(form, count, to); }
static int player_has_perk(u32 perk) { return s_perk_fn ? s_perk_fn(perk) : 0; }
int inv_perk(u32 perk) { return player_has_perk(perk); }

static f32 (*s_skill_fn)(int av);
void osk_inv_set_skill_fn(f32 (*fn)(int av)) { s_skill_fn = fn; }
static u32 (*s_charge_fn)(u32 weapon_base);
void osk_inv_set_charge_fn(u32 (*fn)(u32 weapon_base)) {
    s_charge_fn = fn;
    inv_items_forget(); /* values have the charge in them */
}
u32 inv_weapon_eamt(u32 weapon_base) {
    const u32 n = s_charge_fn ? s_charge_fn(weapon_base) : 0u;
    return n == ~0u ? 0u : n;
}
static f32 player_skill(int av) { return s_skill_fn ? s_skill_fn(av) : 0.f; }

static struct {
    int init;
    OskInvStack st[OSK_INV_PLAYER_CAP];
    OskInventory inv;
    u32 equip_rev;
    ActiveEffect fx[MAX_EFFECTS];
    u32 nfx;
    u32 cured_disease, cured_poison;
    struct { u32 form; f32 cur; } loose[8];
    u32 next_loose;
    struct Worn { u32 form; f32 mag[OSK_ITEM_EFFECTS]; } worn[MAX_WORN]; /* what their enchantments came to when they were put on; form 0 = as it says */
    s8 star_soul[2]; /* -1 = read base SLGM once, 0 = empty, 1..5 = filled soul level ([0]=Azura, [1]=Black Star) */
} P;

static void player_init_once(void) {
    if (P.init) return;
    memset(&P, 0, sizeof P);
    osk_inv_init(&P.inv, P.st, OSK_INV_PLAYER_CAP);
    P.equip_rev = 1;
    P.star_soul[0] = P.star_soul[1] = -1;
    P.init = 1;
}

OskInventory *osk_inv_player(void) {
    player_init_once();
    return &P.inv;
}

void inv_player_mark_dirty(void) {
    player_init_once();
    P.equip_rev++;
}

u32 osk_inv_equip_revision(void) {
    player_init_once();
    return P.equip_rev;
}

static int is_two_handed(u8 anim) { return anim == 5 || anim == 6 || anim == 7 || anim == 9; }

static void info_of(u32 form, OskItemInfo *it) {
    if (!osk_items_get(form, it)) { /* unknown: keep the G1 fallbacks for the starting set */
        if (form == FORM_IRON_SWORD) it->kind = OSK_ITEM_WEAPON, it->anim_type = 1, it->damage = 7.f, it->weight = 9.f, it->reach = 1.f;
        else if (fallback_biped(form)) it->kind = OSK_ITEM_ARMOR, it->biped = fallback_biped(form), it->armor_rating = fallback_ar(form);
    }
}

void osk_inv_player_reset(void) {
    player_init_once();
    osk_inv_clear(&P.inv);
    P.nfx = 0;
    P.cured_disease = P.cured_poison = 0;
    memset(P.loose, 0, sizeof P.loose);
    P.star_soul[0] = P.star_soul[1] = -1;
    osk_inv_hands_forget();
    osk_inv_add(&P.inv, FORM_IRON_SWORD, 1, 0);
    for (u32 i = 0; i < sizeof kStartArmor / sizeof kStartArmor[0]; i++) osk_inv_add(&P.inv, kStartArmor[i], 1, 0);
    for (u32 i = 0; i < P.inv.n; i++) {
        OskItemInfo it;
        info_of(P.inv.s[i].form, &it); /* fallback kinds when the rows are missing */
        P.inv.s[i].kind = it.kind;
        P.inv.s[i].flags |= OSK_INVF_EQUIPPED;
        if (it.kind == OSK_ITEM_WEAPON) P.inv.s[i].flags |= OSK_INVF_EQUIP_R;
        else if (it.kind == OSK_ITEM_ARMOR && (it.biped & (1u << 9))) P.inv.s[i].flags |= OSK_INVF_EQUIP_L;
    }
    P.equip_rev++;
}

int osk_inv_is_equipped(u32 form) {
    player_init_once();
    for (u32 i = 0; i < P.inv.n; i++)
        if (P.inv.s[i].form == form && (P.inv.s[i].flags & OSK_INVF_EQUIPPED)) return 1;
    return 0;
}

static void clear_hand_flag(OskInvStack *o, u16 hand_bit) {
    o->flags &= (u16)~hand_bit;
    if (!(o->flags & (OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L))) o->flags &= (u16)~OSK_INVF_EQUIPPED;
}

static void unequip_left_hand_items(int skip_idx) {
    for (u32 i = 0; i < P.inv.n; i++) {
        OskInvStack *o = &P.inv.s[i];
        if (!(o->flags & OSK_INVF_EQUIPPED) || (int)i == skip_idx) continue;
        OskItemInfo oi;
        info_of(o->form, &oi);
        if (o->kind == OSK_ITEM_WEAPON) {
            if (is_two_handed(oi.anim_type)) o->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
            else if (o->flags & OSK_INVF_EQUIP_L) clear_hand_flag(o, OSK_INVF_EQUIP_L);
        } else if (o->kind == OSK_ITEM_ARMOR && (oi.biped & (1u << 9))) {
            o->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
        } else if (o->kind == OSK_ITEM_LIGHT) {
            o->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
        } else if (o->kind == OSK_ITEM_SCROLL && (o->flags & OSK_INVF_EQUIP_L)) {
            if (oi.anim_type) clear_hand_flag(o, OSK_INVF_EQUIP_R);
            clear_hand_flag(o, OSK_INVF_EQUIP_L);
        }
    }
}

static void unequip_right_hand_items(int skip_idx) {
    for (u32 i = 0; i < P.inv.n; i++) {
        OskInvStack *o = &P.inv.s[i];
        if (!(o->flags & OSK_INVF_EQUIPPED) || (int)i == skip_idx) continue;
        OskItemInfo oi;
        info_of(o->form, &oi);
        if (o->kind == OSK_ITEM_WEAPON) {
            if (is_two_handed(oi.anim_type)) o->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
            else if ((o->flags & OSK_INVF_EQUIP_R) || !(o->flags & OSK_INVF_EQUIP_L)) clear_hand_flag(o, OSK_INVF_EQUIP_R);
        } else if (o->kind == OSK_ITEM_SCROLL && ((o->flags & OSK_INVF_EQUIP_R) || !(o->flags & OSK_INVF_EQUIP_L))) {
            if (oi.anim_type) clear_hand_flag(o, OSK_INVF_EQUIP_L);
            clear_hand_flag(o, OSK_INVF_EQUIP_R);
        }
    }
}

void osk_inv_empty_hands(void) {
    player_init_once();
    unequip_right_hand_items(-1);
    unequip_left_hand_items(-1);
    P.equip_rev++;
    P.inv.revision++;
}
int osk_inv_free_hand(int hand) {
    player_init_once();
    u32 was = 0, now = 0;
    for (u32 i = 0; i < P.inv.n; i++) was += (u32)P.inv.s[i].flags * (i + 1u);
    if (hand) unequip_left_hand_items(-1);
    else unequip_right_hand_items(-1);
    for (u32 i = 0; i < P.inv.n; i++) now += (u32)P.inv.s[i].flags * (i + 1u);
    if (was == now) return 0;
    P.equip_rev++;
    P.inv.revision++;
    return 1;
}

int osk_inv_two_handed(u32 form) {
    OskItemInfo it;
    if (!form) return 0;
    info_of(form, &it);
    return it.kind == OSK_ITEM_WEAPON && is_two_handed(it.anim_type);
}

int osk_inv_hands_of(u32 form) {
    OskItemInfo it;
    if (!form) return 0;
    info_of(form, &it);
    return it.kind == OSK_ITEM_WEAPON ? (is_two_handed(it.anim_type) ? 3 : 2) : it.kind == OSK_ITEM_SCROLL ? (it.anim_type ? 3 : 2) :
           it.kind == OSK_ITEM_LIGHT || (it.kind == OSK_ITEM_ARMOR && it.biped & (1u << 9)) ? 1 : 0;
}

OskResult osk_inv_equip_hand(u32 form, int hand, int on) {
    player_init_once();
    const u16 bit = hand ? OSK_INVF_EQUIP_L : OSK_INVF_EQUIP_R, other = hand ? OSK_INVF_EQUIP_R : OSK_INVF_EQUIP_L;
    int idx = -1, rank = -1;
    for (u32 i = 0; i < P.inv.n; i++) {
        const OskInvStack *s = &P.inv.s[i];
        if (s->form != form) continue;
        /* on: the one in this hand, then one that is free, then the other hand's; off: an equipped one, this hand's first */
        const int r = on ? ((s->flags & bit) ? 2 : (s->flags & other) && s->count < 2 ? 0 : 1)
                         : ((s->flags & OSK_INVF_EQUIPPED) ? ((s->flags & bit) ? 2 : 1) : 0);
        if (on && idx >= 0 && (osk_inv_stack_extra(s, NULL) & OSK_XD_CANNOT_WEAR)) continue;
        if (idx >= 0 && on && (osk_inv_stack_extra(&P.inv.s[idx], NULL) & OSK_XD_CANNOT_WEAR)) rank = -1; /* better than that one */
        if (r > rank) rank = r, idx = (int)i;
    }
    return idx < 0 ? OSK_ERR_NOT_FOUND : osk_inv_equip_stack((u32)idx, hand, on);
}

OskResult osk_inv_equip_stack(u32 at, int hand, int on) {
    player_init_once();
    if (at >= P.inv.n) return OSK_ERR_NOT_FOUND;
    const int left = hand != 0, idx = (int)at;
    OskInvStack *s = &P.inv.s[idx];
    const u32 form = s->form;
    if (on && (osk_inv_stack_extra(s, NULL) & OSK_XD_CANNOT_WEAR)) return OSK_ERR_UNSUPPORTED;
    if (!on) {
        if (s->flags & OSK_INVF_EQUIPPED) {
            if (s->kind == OSK_ITEM_WEAPON || s->kind == OSK_ITEM_SCROLL) {
                const u16 bit = left ? OSK_INVF_EQUIP_L : OSK_INVF_EQUIP_R;
                if ((s->flags & bit) && !scroll_for_both(form)) clear_hand_flag(s, bit);
                else s->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
            } else {
                s->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
            }
            P.equip_rev++;
            P.inv.revision++;
            if (osk_inv_hands_of(form) == 3) osk_inv_hands_back();
        }
        return OSK_OK;
    }
    const int of = osk_inv_hands_of(form), hands = of == 2 && left ? 1 : of;
    const u32 back = osk_inv_hands_take(hands);
    OskItemInfo it;
    info_of(form, &it);
    if (it.kind == OSK_ITEM_WEAPON) {
        if (is_two_handed(it.anim_type)) {
            unequip_right_hand_items(idx);
            unequip_left_hand_items(idx);
            s->flags &= (u16)~OSK_INVF_EQUIP_L;
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R);
        } else if (left) {
            unequip_left_hand_items(idx);
            if ((s->flags & OSK_INVF_EQUIP_R) && s->count < 2) s->flags &= (u16)~OSK_INVF_EQUIP_R;
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
        } else {
            unequip_right_hand_items(idx);
            if ((s->flags & OSK_INVF_EQUIP_L) && s->count < 2) s->flags &= (u16)~OSK_INVF_EQUIP_L;
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R);
        }
    } else if (it.kind == OSK_ITEM_ARMOR) {
        const int on_already = (s->flags & OSK_INVF_EQUIPPED) != 0;
        for (u32 i = 0; i < P.inv.n; i++) {
            OskInvStack *o = &P.inv.s[i];
            if (!(o->flags & OSK_INVF_EQUIPPED) || (int)i == idx) continue;
            OskItemInfo oi;
            info_of(o->form, &oi);
            if (o->kind == OSK_ITEM_ARMOR && (oi.biped & it.biped))
                o->flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
        }
        if (it.biped & (1u << 9)) {
            unequip_left_hand_items(idx);
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
        } else {
            s->flags |= OSK_INVF_EQUIPPED;
        }
        if (!on_already) worn_begin(form);
    } else if (it.kind == OSK_ITEM_AMMO) {
        for (u32 i = 0; i < P.inv.n; i++)
            if ((int)i != idx && P.inv.s[i].kind == OSK_ITEM_AMMO) P.inv.s[i].flags &= (u16)~OSK_INVF_EQUIPPED;
        s->flags |= OSK_INVF_EQUIPPED;
    } else if (it.kind == OSK_ITEM_LIGHT) {
        unequip_left_hand_items(idx);
        s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
    } else if (it.kind == OSK_ITEM_SCROLL) {
        if (it.anim_type) {
            unequip_right_hand_items(idx);
            unequip_left_hand_items(idx);
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
        } else if (left) {
            unequip_left_hand_items(idx);
            if ((s->flags & OSK_INVF_EQUIP_R) && s->count < 2) s->flags &= (u16)~OSK_INVF_EQUIP_R;
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_L);
        } else {
            unequip_right_hand_items(idx);
            if ((s->flags & OSK_INVF_EQUIP_L) && s->count < 2) s->flags &= (u16)~OSK_INVF_EQUIP_L;
            s->flags |= (u16)(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R);
        }
    } else {
        return OSK_ERR_UNSUPPORTED;
    }
    P.equip_rev++;
    P.inv.revision++;
    osk_inv_hands_give(back, hands == 2);
    return OSK_OK;
}

OskResult osk_inv_equip(u32 form, int on) {
    player_init_once();
    if (!on) {
        int idx = -1;
        for (u32 i = 0; i < P.inv.n && idx < 0; i++)
            if (P.inv.s[i].form == form && (P.inv.s[i].flags & OSK_INVF_EQUIPPED)) idx = (int)i;
        if (idx < 0) idx = osk_inv_find(&P.inv, form);
        if (idx < 0) return OSK_ERR_NOT_FOUND;
        if (P.inv.s[idx].flags & OSK_INVF_EQUIPPED) {
            P.inv.s[idx].flags &= (u16)~(OSK_INVF_EQUIPPED | OSK_INVF_EQUIP_R | OSK_INVF_EQUIP_L);
            P.equip_rev++;
            P.inv.revision++;
            if (osk_inv_hands_of(form) == 3) osk_inv_hands_back();
        }
        return OSK_OK;
    }
    return osk_inv_equip_hand(form, 0, 1);
}

void osk_inv_equip_stats(OskInvEquipStats *o) {
    player_init_once();
    memset(o, 0, sizeof *o);
    for (u32 i = 0; i < P.inv.n; i++) {
        const OskInvStack *s = &P.inv.s[i];
        if (!(s->flags & OSK_INVF_EQUIPPED)) continue;
        OskItemInfo it;
        info_of(s->form, &it);
        if (inv_xid(s)) apply_extra(s, &it);
        if (it.kind == OSK_ITEM_WEAPON) {
            const int in_r = (s->flags & OSK_INVF_EQUIP_R) || !(s->flags & OSK_INVF_EQUIP_L);
            const int in_l = (s->flags & OSK_INVF_EQUIP_L) != 0;
            if (in_r) {
                o->weapon = s->form;
                o->weapon_damage = it.damage;
                o->weapon_weight = it.weight;
                o->weapon_reach = it.reach > 0.f ? it.reach : 1.f;
                o->weapon_speed = it.speed;
                o->weapon_anim = it.anim_type;
                o->equip_weight += it.weight;
            }
            if (in_l) {
                o->offhand_weapon = s->form;
                o->offhand_damage = it.damage;
                o->offhand_weight = it.weight;
                o->offhand_reach = it.reach > 0.f ? it.reach : 1.f;
                o->offhand_speed = it.speed;
                o->offhand_anim = it.anim_type;
                o->equip_weight += it.weight;
            }
        } else if (it.kind == OSK_ITEM_ARMOR) {
            o->armor_rating += it.armor_rating;
            if (it.armor_rating > 0.f) o->armor_pieces++;
            o->equip_weight += osk_pperk_armor_weight(s_perks, osk_item_base(s->form), it.weight);
            if (it.biped & (1u << 9)) o->shield = s->form;
            else if (o->worn_count < OSK_INV_WORN_MAX) o->worn[o->worn_count++] = s->form;
        } else if (it.kind == OSK_ITEM_AMMO) {
            o->ammo = s->form;
            o->ammo_damage = it.damage;
            o->ammo_count = (u32)s->count;
        } else if (it.kind == OSK_ITEM_LIGHT) {
            o->torch = s->form;
            o->equip_weight += it.weight;
        } else if (it.kind == OSK_ITEM_SCROLL) {
            if (s->flags & OSK_INVF_EQUIP_L) o->offhand_scroll = s->form;
            if ((s->flags & OSK_INVF_EQUIP_R) || !(s->flags & OSK_INVF_EQUIP_L)) o->scroll = s->form;
        }
    }
    o->dual_wield = (u8)(o->weapon != 0 && o->offhand_weapon != 0);
    o->revision = P.equip_rev;
}

/* ------------------------------------------------------------------ enchantment & modifier aggregation */
/* An effect put on the player by himself, a worn enchantment's or a potion's, passes the perks once as it begins (TESV.exe
 * 0x664060, 0x654a90: duration, magnitude, then the incoming ones) and stays so. "Of which school" asks for the costliest effect
 * of the whole. Fortify Restoration (AlchemySkillBoosts) so raises what is put on or drunk while it lasts, #246. */
#define MAG_MAX 1e9f /* (the original has no end to it but the whole numbers') */
static int s_school = -1;
int osk_inv_effect_school(void) { return s_school; }
static void effects_begin(u32 form, OskItemEffect *fx, u32 n) {
    if (!s_perks || !n) return;
    f32 most = -1.f;
    int school = 0;
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        const f32 c = osk_item_effect_cost(fx[i].mgef, fx[i].magnitude, fx[i].duration);
        if (c > most && inv_read_mgef(fx[i].mgef, &m)) most = c, school = m.skill > 0 ? m.skill : 0;
    }
    s_school = school;
    for (u32 i = 0; i < n; i++) {
        if (fx[i].duration) {
            const f32 d = osk_perk_value2(s_perks, OSK_EP_MOD_INCOMING_SPELL_DURATION, form, osk_perk_value3(s_perks, OSK_EP_MOD_SPELL_DURATION, form, OSK_FORM_PLAYER, (f32)fx[i].duration));
            fx[i].duration = d >= 1.f ? (u32)d : 1u;
        }
        if (fx[i].magnitude > 0.f) {
            const f32 g = osk_perk_value2(s_perks, OSK_EP_MOD_INCOMING_SPELL_MAGNITUDE, form, osk_perk_value3(s_perks, OSK_EP_MOD_SPELL_MAGNITUDE, form, OSK_FORM_PLAYER, fx[i].magnitude));
            fx[i].magnitude = !(g > 0.f) ? 0.f : g < MAG_MAX ? g : MAG_MAX;
        }
    }
    s_school = -1;
}
static u32 armor_effects(u32 form, OskItemEffect fx[OSK_ITEM_EFFECTS], u32 *ench) { /* as the thing says */
    const OskMadeItem *made = osk_item_made(form);
    u32 n = 0;
    OskItemInfo it;
    info_of(form, &it);
    *ench = made && made->ench ? made->ench : it.enchantment;
    if (made && made->n > 0) {
        for (; n < made->n && n < OSK_ITEM_EFFECTS; n++) fx[n] = made->fx[n], fx[n].duration = 0;
        return n;
    }
    return it.enchantment && inv_read_ench(it.enchantment, NULL, fx, OSK_ITEM_EFFECTS, &n) ? n : 0;
}
static u32 worn_effects(u32 form, OskItemEffect fx[OSK_ITEM_EFFECTS]) { /* as they work on the wearer */
    u32 ench;
    const u32 n = armor_effects(form, fx, &ench);
    for (u32 w = 0; w < MAX_WORN && n; w++)
        if (P.worn[w].form == form) {
            for (u32 k = 0; k < n; k++) fx[k].magnitude = P.worn[w].mag[k];
            break;
        }
    return n;
}
static void worn_begin(u32 form) { /* just put on; what else he wears counts already, this not yet */
    OskItemEffect fx[OSK_ITEM_EFFECTS];
    u32 ench, at = MAX_WORN;
    for (u32 w = 0; w < MAX_WORN; w++) { /* those taken off */
        if (P.worn[w].form == form || (P.worn[w].form && !osk_inv_is_equipped(P.worn[w].form))) P.worn[w].form = 0;
        if (!P.worn[w].form && at == MAX_WORN) at = w;
    }
    const u32 n = armor_effects(form, fx, &ench);
    if (!n || !s_perks || at == MAX_WORN) return;
    f32 was[OSK_ITEM_EFFECTS];
    int same = 1;
    memset(&P.worn[at], 0, sizeof P.worn[at]);
    P.worn[at].form = form;
    P.inv.revision++;
    for (u32 k = 0; k < n; k++) was[k] = fx[k].magnitude;
    effects_begin(ench, fx, n);
    for (u32 k = 0; k < n; k++) P.worn[at].mag[k] = fx[k].magnitude, same &= fx[k].magnitude == was[k];
    if (same) P.worn[at].form = 0;
    P.inv.revision++;
}
/* An actor value raised by s. The <skill>Mod values (enchantments, through the perk PerkSkillBoosts) and the
 * <skill>PowerMod values (potions, AlchemySkillBoosts) are percentages the perks turn into these bonuses. */
static void add_av_bonus(OskInvEnchBonuses *b, s32 av, f32 s) {
    if (av < 0 || av >= OSK_AV_TOTAL) return;
    b->av_mod[av] += s;
    if (av >= OSK_AV_HEAL_RATE_MULT && av <= OSK_AV_STAMINA_RATE_MULT) {
        b->regen_mult_pct[av - OSK_AV_HEAL_RATE_MULT] += s;
        return;
    }
    const int mod = osk_av_mod_skill(av), power = osk_av_power_mod_skill(av);
    const int skill = mod >= 0 ? mod : power;
    /* (a skill itself, as Fortify Enchanting raises it, is av_mod alone: osk_skills_set_item_mod) */
    switch (skill) {
    case OSK_AV_ONE_HANDED: case OSK_AV_TWO_HANDED: case OSK_AV_MARKSMAN: b->weapon_dmg_pct[skill - OSK_AV_ONE_HANDED] += s; break;
    case OSK_AV_BLOCK: b->fortify_block += s; break;
    case OSK_AV_SMITHING: b->fortify_smithing += s; break;
    case OSK_AV_HEAVY_ARMOR: case OSK_AV_LIGHT_ARMOR: b->armor_taken_pct[skill - OSK_AV_HEAVY_ARMOR] += s; break;
    case OSK_AV_PICKPOCKET: b->fortify_pickpocket += s; break;
    case OSK_AV_LOCKPICKING: b->fortify_lockpicking += s; break;
    case OSK_AV_SNEAK: b->fortify_sneak += s; break;
    case OSK_AV_ALCHEMY: b->fortify_alchemy += s; break;
    case OSK_AV_SPEECHCRAFT: b->fortify_barter += s; break;
    case OSK_AV_ALTERATION: case OSK_AV_CONJURATION: case OSK_AV_DESTRUCTION: case OSK_AV_ILLUSION: case OSK_AV_RESTORATION:
        if (mod >= 0) b->school_cost_pct[skill - OSK_AV_ALTERATION] += s;
        else b->school_power_pct[skill - OSK_AV_ALTERATION] += s;
        break;
    default: break;
    }
}

static void accumulate_effect_bonus(OskInvEnchBonuses *b, u32 mgef, f32 mag, int force_detrimental) {
    OskRecMgef gm;
    if (!inv_read_mgef(mgef, &gm)) return;
    const int det = force_detrimental || ((gm.flags & OSK_MGEF_F_DETRIMENTAL) != 0);
    if (gm.archetype == OSK_MGEF_ARCH_INVISIBILITY || gm.actor_value == 54) {
        if (!det) b->invisibility = 1;
        return;
    }
    if (gm.actor_value == 57) { /* WaterBreathing */
        if (!det) b->waterbreathing = 1;
        return;
    }
    if (gm.actor_value == 92) { /* MovementNoiseMult (Muffle) */
        /* starts at 1 and what fortifies it takes away (TESV.exe 0x5ae14a, flags 0x10200); 1 or more is silent, as the
         * Nightingale boots' 35 and the Guild boots' 20 */
        b->muffle += det ? -mag : mag;
        if (b->muffle > 1.f) b->muffle = 1.f;
        return;
    }
    mag = osk_mgef_worth(gm.flags, gm.archetype, mag);
    const f32 s = det ? -mag : mag;
    add_av_bonus(b, gm.actor_value, s);
    if (gm.archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD && gm.second_av >= 0) add_av_bonus(b, gm.second_av, s * gm.second_av_weight);
}

void osk_inv_ench_bonuses(OskInvEnchBonuses *out) {
    player_init_once();
    memset(out, 0, sizeof *out);
    for (u32 i = 0; i < P.inv.n; i++) {
        const OskInvStack *s = &P.inv.s[i];
        if (!(s->flags & OSK_INVF_EQUIPPED) || s->kind != OSK_ITEM_ARMOR) continue;
        OskItemEffect fx[OSK_ITEM_EFFECTS];
        const u32 n = worn_effects(s->form, fx);
        for (u32 k = 0; k < n; k++) accumulate_effect_bonus(out, fx[k].mgef, fx[k].magnitude, 0);
    }
}

/* Peak Value Modifier (TESV.exe 0x667300): of the potions that share a keyword and an actor value only the strongest counts;
 * the others run on and take over when it ends. */
static int outdone(const ActiveEffect *e) {
    OskRecMgef a, b;
    if (!e->mgef || !inv_read_mgef(e->mgef, &a) || a.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD || !a.assoc_item) return 0;
    const f32 mine = fabsf(e->per_s);
    for (const ActiveEffect *o = P.fx; o < P.fx + P.nfx; o++) {
        if (o == e || o->left <= 0.f || o->kind != FX_MOD || o->av != e->av || !o->mgef) continue;
        if (o->mgef != e->mgef && (!inv_read_mgef(o->mgef, &b) || b.archetype != a.archetype || b.assoc_item != a.assoc_item)) continue;
        const f32 its = fabsf(o->per_s);
        if (its > mine || (its == mine && o < e)) return 1;
    }
    return 0;
}

void osk_inv_consumable_bonuses(OskInvEnchBonuses *out) {
    player_init_once();
    memset(out, 0, sizeof *out);
    for (u32 i = 0; i < P.nfx; i++) {
        const ActiveEffect *e = &P.fx[i];
        if (e->left <= 0.f) continue;
        if (e->kind == FX_INVIS) { out->invisibility = 1; continue; }
        if (e->kind == FX_WATERBREATHE) { out->waterbreathing = 1; continue; }
        if (e->kind == FX_MOD) {
            if (outdone(e)) continue;
            if (e->mgef && inv_read_mgef(e->mgef, &(OskRecMgef){0})) {
                accumulate_effect_bonus(out, e->mgef, fabsf(e->per_s), e->detrimental);
            } else if (e->av >= 0 && e->av < OSK_AV_NAMED_COUNT) {
                out->av_mod[e->av] += e->per_s;
            }
        }
    }
}

void osk_inv_total_bonuses(OskInvEnchBonuses *out) {
    OskInvEnchBonuses c;
    osk_inv_ench_bonuses(out);
    osk_inv_consumable_bonuses(&c);
    for (u32 i = 0; i < OSK_AV_NAMED_COUNT; i++) out->av_mod[i] += c.av_mod[i];
    for (int i = 0; i < 5; i++) out->school_cost_pct[i] += c.school_cost_pct[i];
    for (int i = 0; i < 5; i++) out->school_power_pct[i] += c.school_power_pct[i];
    for (int i = 0; i < 2; i++) out->armor_taken_pct[i] += c.armor_taken_pct[i];
    for (int i = 0; i < 3; i++) out->weapon_dmg_pct[i] += c.weapon_dmg_pct[i];
    for (int i = 0; i < 3; i++) out->regen_mult_pct[i] += c.regen_mult_pct[i];
    out->fortify_smithing += c.fortify_smithing;
    out->fortify_alchemy += c.fortify_alchemy;
    out->fortify_barter += c.fortify_barter;
    out->fortify_block += c.fortify_block;
    out->fortify_sneak += c.fortify_sneak;
    out->fortify_lockpicking += c.fortify_lockpicking;
    out->fortify_pickpocket += c.fortify_pickpocket;
    out->muffle += c.muffle;
    if (out->muffle > 1.f) out->muffle = 1.f;
    out->waterbreathing |= c.waterbreathing;
    out->invisibility |= c.invisibility;
}

void osk_inv_consume_cures(u32 *cured_disease, u32 *cured_poison) {
    player_init_once();
    if (cured_disease) *cured_disease = P.cured_disease;
    if (cured_poison) *cured_poison = P.cured_poison;
    P.cured_disease = P.cured_poison = 0;
}

void osk_inv_break_invisibility(void) {
    player_init_once();
    for (u32 i = 0; i < P.nfx; i++)
        if (P.fx[i].kind == FX_INVIS) P.fx[i].left = 0.f;
}
u32 osk_inv_end_effects(void) {
    u32 n = 0;
    player_init_once();
    for (u32 i = 0; i < P.nfx; i++) n += P.fx[i].left > 0.f, P.fx[i].left = 0.f;
    return n;
}

/* ------------------------------------------------------------------ consumables & poisons */
/* TESV.exe 0x664060: the same thing taken again ends what it did before; another one with the same effect runs beside it.
 * (An old save does not say where an effect came from: 0.) */
static ActiveEffect *effect_slot(u32 from, u32 mgef, u8 kind, s16 av, int detrimental) {
    ActiveEffect *e = NULL;
    for (u32 i = 0; i < P.nfx && !e; i++)
        if (P.fx[i].left > 0.f && P.fx[i].mgef == mgef && P.fx[i].kind == kind && P.fx[i].av == av && (P.fx[i].from == from || !P.fx[i].from)) e = &P.fx[i];
    if (!e && P.nfx < MAX_EFFECTS) e = &P.fx[P.nfx++];
    if (!e) { /* full: the one nearest its end makes room */
        e = &P.fx[0];
        for (u32 i = 1; i < P.nfx; i++) if (P.fx[i].instant == 0.f && (e->instant != 0.f || P.fx[i].left < e->left)) e = &P.fx[i];
    }
    memset(e, 0, sizeof *e);
    e->mgef = mgef, e->kind = kind, e->av = av, e->detrimental = (u8)(detrimental != 0), e->from = from;
    return e;
}
static void add_vital_effect(u32 from, u32 mgef, u32 av, f32 mag, u32 dur, int detrimental) {
    if (mag <= 0.f) return;
    ActiveEffect *e = effect_slot(from, mgef, FX_VITAL, (s16)av, detrimental);
    if (detrimental) mag = -mag;
    if (dur) e->per_s = mag, e->left = (f32)dur;
    else e->instant = mag;
}

static void add_mod_effect(u32 from, u32 mgef, u8 kind, s16 av, f32 mag, u32 dur, int detrimental) {
    ActiveEffect *e = effect_slot(from, mgef, kind, av, detrimental);
    e->per_s = detrimental ? -mag : mag;
    e->left = dur > 0 ? (f32)dur : 60.f;
}

static f32 (*s_resist_fn)(s32 av);
void osk_inv_set_resist_fn(f32 (*fn)(s32 av)) { s_resist_fn = fn; }
/* `resisted`: 0 nothing, 1 what is hostile, 2 everything (TESV.exe 0x6e93d0: a potion effect by effect, an ingredient as a whole
 * once one of its effects is hostile, unless it is food) */
static void consumable_effect(u32 from, const OskItemEffect *of, int resisted) {
    OskRecMgef gm;
    OskItemEffect it = *of;
    const OskItemEffect *ef = &it;
    if (inv_read_mgef(ef->mgef, &gm)) {
        if (gm.archetype == OSK_MGEF_ARCH_CURE_DISEASE) { P.cured_disease++; return; }
        if (gm.archetype == OSK_MGEF_ARCH_CURE_POISON) { P.cured_poison++; return; }
        if (gm.archetype == OSK_MGEF_ARCH_INVISIBILITY || gm.actor_value == 54) {
            add_mod_effect(from, ef->mgef, FX_INVIS, 54, 1.f, ef->duration ? ef->duration : 30u, 0);
            return;
        }
        if (gm.actor_value == 57) { /* WaterBreathing */
            add_mod_effect(from, ef->mgef, FX_WATERBREATHE, 57, 1.f, ef->duration ? ef->duration : 60u, 0);
            return;
        }
        const int det = (gm.flags & OSK_MGEF_F_DETRIMENTAL) != 0;
        if (s_resist_fn && (resisted > 1 || (resisted && gm.flags & OSK_MGEF_F_HOSTILE))) {
            const f32 k = s_resist_fn(gm.resist_av);
            if (!(k > 0.f)) return;
            it.magnitude *= k;
        }
        const int rec = (gm.flags & OSK_MGEF_F_RECOVER) != 0;
        const int is_vital = gm.actor_value == OSK_AV_IDX_HEALTH || gm.actor_value == OSK_AV_IDX_MAGICKA || gm.actor_value == OSK_AV_IDX_STAMINA;
        if (is_vital && !rec) {
            add_vital_effect(from, ef->mgef, (u32)(gm.actor_value - OSK_AV_IDX_HEALTH), ef->magnitude, ef->duration, det);
            return;
        }
        if (gm.actor_value >= 0) {
            add_mod_effect(from, ef->mgef, FX_MOD, (s16)gm.actor_value, ef->magnitude, ef->duration, det);
            return;
        }
    }
    int av = osk_item_effect_av(ef->mgef);
    if (av >= 0) add_vital_effect(from, ef->mgef, (u32)av, ef->magnitude, ef->duration, 0);
}

u32 osk_inv_effect_list(OskInvEffect *out, u32 cap) {
    player_init_once();
    u32 n = 0;
    for (u32 i = 0; i < P.nfx && n < cap; i++)
        if (P.fx[i].left > 0.f && P.fx[i].mgef && !(P.fx[i].kind == FX_MOD && outdone(&P.fx[i]))) out[n++] = (OskInvEffect){P.fx[i].from, P.fx[i].mgef, fabsf(P.fx[i].per_s), P.fx[i].left};
    for (u32 i = 0; i < P.inv.n; i++) {
        const OskInvStack *s = &P.inv.s[i];
        if (!(s->flags & OSK_INVF_EQUIPPED) || s->kind != OSK_ITEM_ARMOR) continue;
        OskItemEffect fx[OSK_ITEM_EFFECTS];
        const u32 k = worn_effects(s->form, fx);
        for (u32 j = 0; j < k && n < cap; j++) out[n++] = (OskInvEffect){s->form, fx[j].mgef, fx[j].magnitude, 0.f};
    }
    return n;
}

/* The player's weapon of this form: in that hand (-1 = the right one first), else the first carried. -1 = none. */
static int weapon_stack(u32 form, int hand) {
    static struct { u32 form, inv_rev, equip_rev; int hand, idx; } c;
    if (!form) return -1;
    if (c.form == form && c.hand == hand && c.inv_rev == P.inv.revision && c.equip_rev == P.equip_rev) return c.idx;
    int idx = -1, rank = -1;
    for (u32 i = 0; i < P.inv.n; i++) {
        const OskInvStack *s = &P.inv.s[i];
        if (s->form != form) continue;
        const int l = (s->flags & OSK_INVF_EQUIP_L) != 0, r = (s->flags & OSK_INVF_EQUIPPED) && ((s->flags & OSK_INVF_EQUIP_R) || !l);
        const int k = (hand == 1 ? l : r) ? 2 : (l || r) ? 1 : 0;
        if (k > rank) rank = k, idx = (int)i;
    }
    c.form = form, c.hand = hand, c.inv_rev = P.inv.revision, c.equip_rev = P.equip_rev, c.idx = idx;
    return idx;
}

static u32 active_poison_weapon(void) {
    OskInvEquipStats es;
    osk_inv_equip_stats(&es);
    return es.weapon ? es.weapon : es.offhand_weapon;
}

OskResult osk_inv_apply_poison(u32 weapon_form, u32 poison_form) {
    player_init_once();
    if (!weapon_form) return OSK_ERR_UNSUPPORTED;
    if (osk_inv_find(&P.inv, poison_form) < 0) return OSK_ERR_NOT_FOUND;
    OskItemInfo it;
    osk_items_get(poison_form, &it);
    if (it.kind != OSK_ITEM_POISON) return OSK_ERR_UNSUPPORTED;
    const int at = weapon_stack(weapon_form, -1);
    if (at < 0) return OSK_ERR_NOT_FOUND;
    OskItemExtra x;
    osk_inv_stack_extra(&P.inv.s[at], &x);
    x.has |= OSK_XD_POISON;
    x.poison = poison_form;
    const u32 doses = s_perks ? osk_pperk_poison_doses(s_perks, osk_item_base(weapon_form), osk_item_base(poison_form))
                              : player_has_perk(PERK_CONCENTRATED_POISON) ? 2u : 1u;
    x.poison_doses = (u8)(doses > 255u ? 255u : doses);
    if (!(osk_inv_stack_extra(&P.inv.s[set_extra(&P.inv, at, -1, &x)], NULL) & OSK_XD_POISON)) return OSK_ERR_GENERIC;
    P.inv.revision++;
    osk_inv_remove(&P.inv, poison_form, 1);
    OSK_LOGI("items: applied poison %s (%08x) to %08x, %u charges", it.name, (unsigned)poison_form,
             (unsigned)weapon_form, (unsigned)x.poison_doses);
    return OSK_OK;
}

static void (*s_learnt_fn)(int av, f32 xp);
void osk_inv_set_learnt_fn(void (*fn)(int av, f32 xp)) { s_learnt_fn = fn; }

static void (*s_used_fn)(u32 form, const OskItemEffect *fx, u32 n);
void osk_inv_set_used_fn(void (*fn)(u32 form, const OskItemEffect *fx, u32 n)) { s_used_fn = fn; }

static void (*s_found_fn)(u32 form, u32 mgef);
void osk_inv_set_found_fn(void (*fn)(u32 form, u32 mgef)) { s_found_fn = fn; }

OskResult osk_inv_use(u32 form) {
    player_init_once();
    if (osk_inv_find(&P.inv, form) < 0) return OSK_ERR_NOT_FOUND;
    OskItemInfo it;
    osk_items_get(form, &it);
    if (it.kind == OSK_ITEM_POISON) {
        u32 wf = active_poison_weapon();
        if (!wf) return OSK_ERR_UNSUPPORTED;
        return osk_inv_apply_poison(wf, form);
    }
    if (it.kind != OSK_ITEM_POTION && it.kind != OSK_ITEM_FOOD && it.kind != OSK_ITEM_INGREDIENT) return OSK_ERR_UNSUPPORTED;
    u32 n = it.effect_count;
    if (it.kind == OSK_ITEM_INGREDIENT) {
        u32 reveal = 1u + (u32)player_has_perk(PERK_EXPERIMENTER_1) + (u32)player_has_perk(PERK_EXPERIMENTER_2) +
                     (u32)player_has_perk(PERK_EXPERIMENTER_3);
        if (s_perks) reveal = osk_pperk_ingredient_effects(s_perks, form, it.effect_count);
        if (reveal > it.effect_count) reveal = it.effect_count;
        if (reveal > OSK_ITEM_EFFECTS) reveal = OSK_ITEM_EFFECTS;
        n = reveal;
    }
    int resisted = 1;
    if (it.kind == OSK_ITEM_INGREDIENT) {
        OskRecMgef gm;
        resisted = 0;
        for (u32 i = 0; i < it.effect_count && i < OSK_ITEM_EFFECTS && !(it.flags & 2u); i++)
            if (inv_read_mgef(it.effects[i].mgef, &gm) && gm.flags & OSK_MGEF_F_HOSTILE) resisted = 2;
    }
    P.inv.revision++; /* (what was drunk a moment ago counts) */
    effects_begin(form, it.effects, n < OSK_ITEM_EFFECTS ? n : OSK_ITEM_EFFECTS);
    for (u32 i = 0; i < n; i++) consumable_effect(form, &it.effects[i], resisted);
    if (it.kind == OSK_ITEM_INGREDIENT && n > 0) { /* 0x6ea720: each that is new is told */
        const u32 knew = osk_ingr_known(form);
        osk_ingr_learn(form, (1u << n) - 1u);
        for (u32 i = 0; s_found_fn && i < n; i++)
            if (!(knew >> i & 1u)) s_found_fn(form, it.effects[i].mgef);
    }
    if (it.kind == OSK_ITEM_INGREDIENT && s_learnt_fn) { /* TESV.exe 0x406070: a twentieth of what all its effects cost */
        static OskRecGmstCache c;
        f32 cost = 0.f;
        for (u32 i = 0; i < it.effect_count && i < OSK_ITEM_EFFECTS; i++)
            cost += osk_item_effect_cost(it.effects[i].mgef, it.effects[i].magnitude, it.effects[i].duration);
        s_learnt_fn(OSK_AV_ALCHEMY, cost * osk_rec_gmst_f32_cached(&c, "fDefaultIngredientSkillUseModifier", 0.05f));
    }
    osk_inv_remove(&P.inv, form, 1);
    if (s_used_fn) s_used_fn(form, it.effects, n < OSK_ITEM_EFFECTS ? n : OSK_ITEM_EFFECTS);
    OSK_LOGI("items: used %s (%08x), %u effects active", it.name, (unsigned)form, (unsigned)P.nfx);
    return OSK_OK;
}

u32 osk_inv_effects_tick(f32 dt, f32 delta[3]) {
    player_init_once();
    if (!(dt > 0.f)) dt = 0.f;
    u32 w = 0;
    for (u32 i = 0; i < P.nfx; i++) {
        ActiveEffect *e = &P.fx[i];
        if (e->kind == FX_VITAL && e->av >= 0 && e->av < 3) {
            if (delta) delta[e->av] += e->instant;
            e->instant = 0.f;
            if (e->left > 0.f) {
                f32 t = dt < e->left ? dt : e->left;
                if (delta) delta[e->av] += e->per_s * t;
                e->left -= t;
            }
        } else if (e->left > 0.f) {
            e->left -= dt;
            if (e->left < 0.f) e->left = 0.f;
        }
        if (e->left > 0.f || fabsf(e->instant) > 1e-6f) P.fx[w++] = *e;
    }
    P.nfx = w;
    return w;
}

/* What a poison does, at most max_fx effects into out_fx (may be NULL). Returns how many. */
static u32 poison_effects(u32 poison, OskItemEffect *out_fx, u32 max_fx) {
    OskItemInfo it;
    osk_items_get(poison, &it);
    u32 n = it.effect_count < OSK_ITEM_EFFECTS ? it.effect_count : OSK_ITEM_EFFECTS;
    if (out_fx && max_fx > 0) {
        if (n > max_fx) n = max_fx;
        memcpy(out_fx, it.effects, n * sizeof(OskItemEffect));
    }
    return n;
}

u32 osk_inv_weapon_poison_for(u32 weapon_form, u32 *poison_form, u32 *charges_left, OskItemEffect *out_fx, u32 max_fx) {
    player_init_once();
    if (poison_form) *poison_form = 0;
    if (charges_left) *charges_left = 0;
    const int at = osk_inv_extra_used() ? weapon_stack(weapon_form, -1) : -1;
    OskItemExtra x;
    if (at < 0 || !(osk_inv_stack_extra(&P.inv.s[at], &x) & OSK_XD_POISON)) return 0;
    if (poison_form) *poison_form = x.poison;
    if (charges_left) *charges_left = x.poison_doses;
    return poison_effects(x.poison, out_fx, max_fx);
}

u32 osk_inv_weapon_poison(u32 *poison_form, u32 *charges_left, OskItemEffect *out_fx, u32 max_fx) {
    player_init_once();
    return osk_inv_weapon_poison_for(active_poison_weapon(), poison_form, charges_left, out_fx, max_fx);
}

static u32 consume_poison_for(u32 weapon_form, int hand, OskItemEffect *out_fx, u32 max_fx, u32 *poison) {
    const int at = osk_inv_extra_used() ? weapon_stack(weapon_form, hand) : -1;
    OskItemExtra x;
    if (at < 0 || !(osk_inv_stack_extra(&P.inv.s[at], &x) & OSK_XD_POISON)) return 0;
    const u32 n = poison_effects(x.poison, out_fx, max_fx);
    if (poison) *poison = x.poison;
    if (--x.poison_doses == 0) x.has &= ~(u32)OSK_XD_POISON;
    set_extra(&P.inv, at, hand, &x);
    return n;
}

u32 osk_inv_weapon_consume_poison(OskItemEffect *out_fx, u32 max_fx) {
    player_init_once();
    return consume_poison_for(active_poison_weapon(), -1, out_fx, max_fx, NULL);
}

/* ------------------------------------------------------------------ weapon enchantment charge & strike */
static u32 weapon_ench_effects(u32 weapon_form, OskItemEffect *out, u32 max_fx, f32 *default_max, f32 *default_cost) {
    if (default_max) *default_max = 0.f;
    if (default_cost) *default_cost = 0.f;
    const OskMadeItem *made = osk_item_made(weapon_form);
    if (made && made->n > 0 && made->ench) {
        u32 n = made->n < max_fx ? made->n : max_fx;
        memcpy(out, made->fx, n * sizeof(OskItemEffect));
        OskRecEnch e;
        f32 mx = made->max_charge > 0.f ? made->max_charge : (inv_read_ench(made->ench, &e, NULL, 0, NULL) && e.charge > 0 ? (f32)e.charge : 1000.f);
        f32 cst = made->charge_cost > 0.f ? made->charge_cost : osk_ench_cost(made->ench);
        if (default_max) *default_max = mx;
        if (default_cost) *default_cost = cst;
        return n;
    }
    OskItemInfo it;
    info_of(weapon_form, &it);
    if (!it.enchantment) return 0;
    OskRecEnch e;
    u32 nfx = 0;
    if (!inv_read_ench(it.enchantment, &e, out, max_fx, &nfx) || !nfx) return 0;
    const u32 eamt = s_charge_fn ? s_charge_fn(osk_item_base(weapon_form)) : ~0u; /* the weapon's own (EAMT): what Skyrim fills */
    if (default_max) *default_max = eamt != ~0u ? (f32)eamt : e.charge > 0 ? (f32)e.charge : 1000.f;
    if (default_cost) *default_cost = osk_ench_cost(it.enchantment); /* (its record's only where that is set by hand) */
    return nfx;
}

/* What an enchanted weapon holds when full and spends per hit. 0 = no enchantment, or one without a charge. Kept for the last few forms: the HUD
 * asks every frame. */
static int charge_limits(u32 form, f32 *mx, f32 *cost) {
    static struct { u32 form, rev; f32 mx, cost; } c[4];
    static u32 next;
    for (u32 i = 0; i < 4; i++)
        if (c[i].form == form && c[i].rev == P.equip_rev) { *mx = c[i].mx, *cost = c[i].cost; return *mx > 0.f; }
    OskItemEffect fx[OSK_ITEM_EFFECTS];
    if (!weapon_ench_effects(form, fx, OSK_ITEM_EFFECTS, mx, cost)) *mx = 0.f;
    c[next].form = form, c[next].rev = P.equip_rev, c[next].mx = *mx, c[next].cost = *cost;
    next = (next + 1) & 3u;
    return *mx > 0.f;
}

/* Weapons the player does not carry (conjured, somebody else's) are known by form only, the last few of them. */
static f32 *loose_charge(u32 form, int make) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(P.loose); i++)
        if (P.loose[i].form == form) return &P.loose[i].cur;
    if (!make) return NULL;
    const u32 i = P.next_loose++ % OSK_ARRAY_COUNT(P.loose);
    P.loose[i].form = form;
    return &P.loose[i].cur;
}

static f32 charge_left(u32 form, int at, f32 mx) {
    OskItemExtra x;
    f32 cur = mx;
    if (at >= 0) {
        if (osk_inv_stack_extra(&P.inv.s[at], &x) & OSK_XD_CHARGE) cur = x.charge;
    } else {
        const f32 *c = loose_charge(form, 0);
        if (c) cur = *c;
    }
    return cur < mx ? cur : mx;
}

static void set_charge(u32 form, int at, int hand, f32 cur, f32 mx) {
    OskItemExtra x;
    if (at < 0) { *loose_charge(form, 1) = cur; return; }
    osk_inv_stack_extra(&P.inv.s[at], &x);
    x.charge = cur;
    if (cur < mx - 0.01f) x.has |= OSK_XD_CHARGE;
    else x.has &= ~(u32)OSK_XD_CHARGE;
    set_extra(&P.inv, at, hand, &x);
}

int osk_inv_weapon_charge(u32 weapon_form, f32 *cur, f32 *max_charge, f32 *cost_per_use) {
    player_init_once();
    f32 mx, cost;
    if (!weapon_form || !charge_limits(weapon_form, &mx, &cost)) return 0;
    if (cur) *cur = charge_left(weapon_form, weapon_stack(weapon_form, -1), mx);
    if (max_charge) *max_charge = mx;
    if (cost_per_use) *cost_per_use = cost;
    return 1;
}

int osk_inv_weapon_charge_hand(u32 weapon_form, int hand, f32 spend, f32 *cur, f32 *max_charge, f32 *cost_per_use) {
    player_init_once();
    f32 mx, cost;
    if (!weapon_form || !charge_limits(weapon_form, &mx, &cost)) return 0;
    const int at = weapon_stack(weapon_form, hand);
    f32 c = charge_left(weapon_form, at, mx);
    if (spend > 0.f) {
        c = c > spend ? c - spend : 0.f;
        set_charge(weapon_form, at, hand, c, mx);
    }
    if (cur) *cur = c;
    if (max_charge) *max_charge = mx;
    if (cost_per_use) *cost_per_use = cost;
    return 1;
}

static void classify_strike_effect(OskWeaponStrikeResult *r, const OskItemEffect *ef) {
    if (r->effect_count < OSK_ITEM_EFFECTS * 2) r->effects[r->effect_count++] = *ef;
    OskRecMgef gm;
    if (!inv_read_mgef(ef->mgef, &gm)) {
        r->health_dmg += ef->magnitude;
        return;
    }
    switch (gm.archetype) {
    case OSK_MGEF_ARCH_ABSORB:
        if (gm.actor_value == OSK_AV_IDX_HEALTH) r->health_dmg += ef->magnitude, r->absorb_health += ef->magnitude;
        else if (gm.actor_value == OSK_AV_IDX_MAGICKA) r->magicka_dmg += ef->magnitude, r->absorb_magicka += ef->magnitude;
        else if (gm.actor_value == OSK_AV_IDX_STAMINA) r->stamina_dmg += ef->magnitude, r->absorb_stamina += ef->magnitude;
        break;
    case OSK_MGEF_ARCH_SOUL_TRAP:
        if ((f32)ef->duration > r->soul_trap_s) r->soul_trap_s = ef->duration ? (f32)ef->duration : 1.f;
        break;
    case OSK_MGEF_ARCH_PARALYSIS:
        if ((f32)ef->duration > r->paralyze_s) r->paralyze_s = ef->duration ? (f32)ef->duration : 2.f;
        break;
    case OSK_MGEF_ARCH_DEMORALIZE:
        if (ef->magnitude > r->fear_level) r->fear_level = ef->magnitude;
        break;
    case OSK_MGEF_ARCH_TURN_UNDEAD:
        if (ef->magnitude > r->turn_undead_level) r->turn_undead_level = ef->magnitude;
        break;
    default:
        if (gm.flags & OSK_MGEF_F_DETRIMENTAL) {
            if (gm.resist_av == 41) r->fire_dmg += ef->magnitude;
            else if (gm.resist_av == 43) r->frost_dmg += ef->magnitude;
            else if (gm.resist_av == 42) r->shock_dmg += ef->magnitude;
            else if (gm.actor_value == OSK_AV_IDX_MAGICKA) r->magicka_dmg += ef->magnitude;
            else if (gm.actor_value == OSK_AV_IDX_STAMINA) r->stamina_dmg += ef->magnitude;
            else if (gm.actor_value == OSK_AV_IDX_HEALTH) r->health_dmg += ef->magnitude;
            if (gm.archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD) {
                const f32 s2 = ef->magnitude * gm.second_av_weight;
                if (gm.second_av == OSK_AV_IDX_MAGICKA) r->magicka_dmg += s2;
                else if (gm.second_av == OSK_AV_IDX_STAMINA) r->stamina_dmg += s2;
                else if (gm.second_av == OSK_AV_IDX_HEALTH) r->health_dmg += s2;
            }
        }
        break;
    }
}

int osk_inv_weapon_strike(u32 weapon_form, OskWeaponStrikeResult *out) { return osk_inv_weapon_strike_hand(weapon_form, -1, out); }

int osk_inv_weapon_strike_hand(u32 weapon_form, int hand, OskWeaponStrikeResult *out) {
    player_init_once();
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (weapon_form) {
        OskItemEffect fx[OSK_ITEM_EFFECTS];
        f32 mx = 0.f, cst = 0.f;
        u32 nfx = weapon_ench_effects(weapon_form, fx, OSK_ITEM_EFFECTS, &mx, &cst);
        if (nfx > 0) {
            const int at = weapon_stack(weapon_form, hand); /* -1: not one the player carries */
            f32 cur = mx > 0.f ? charge_left(weapon_form, at, mx) : 0.f;
            /* Scale weapon charge drain by enchantment school skill level (FUN_0059be10) AND Fortify <School>. */
            int school_av = OSK_AV_DESTRUCTION;
            OskRecMgef gm;
            if (inv_read_mgef(fx[0].mgef, &gm) && gm.skill >= OSK_AV_ALTERATION && gm.skill <= OSK_AV_RESTORATION)
                school_av = gm.skill;
            const int sidx = school_av - OSK_AV_ALTERATION;
            f32 sk = player_skill(school_av);
            OskInvEnchBonuses eb;
            osk_inv_total_bonuses(&eb);
            f32 red = (sidx >= 0 && sidx < 5) ? eb.school_cost_pct[sidx] * 0.01f : 0.f;
            const f32 takes = osk_ench_charge_drain(cst, sk, red);
            if (cur >= floorf(takes)) { /* 0x6ecc90 */
                if (mx > 0.f && takes > 0.f) {
                    cur -= takes;
                    if (cur <= 0.f) { cur = 0.f; out->depleted = 1; }
                    set_charge(weapon_form, at, hand, cur, mx);
                }
                out->triggered_ench = 1;
                const OskMadeItem *made = osk_item_made(weapon_form);
                OskItemInfo it;
                info_of(weapon_form, &it);
                out->ench = made && made->n > 0 && made->ench ? made->ench : it.enchantment;
                for (u32 i = 0; i < nfx; i++) classify_strike_effect(out, &fx[i]);
                out->ench_effects = out->effect_count;
            } else {
                out->depleted = 1;
            }
        }
    }
    if (weapon_form) {
        OskItemEffect pfx[OSK_ITEM_EFFECTS];
        u32 np = consume_poison_for(weapon_form, hand, pfx, OSK_ITEM_EFFECTS, &out->poison);
        if (np > 0) {
            out->triggered_poison = 1;
            for (u32 i = 0; i < np; i++) classify_strike_effect(out, &pfx[i]);
        }
    }
    return out->triggered_ench || out->triggered_poison;
}

/* ------------------------------------------------------------------ soul gems & Azura's Star */
#define FORM_SLGM_PETTY_EMPTY    0x0002E4E2u
#define FORM_SLGM_PETTY_FILLED   0x0002E4E3u
#define FORM_SLGM_LESSER_EMPTY   0x0002E4E4u
#define FORM_SLGM_LESSER_FILLED  0x0002E4E5u
#define FORM_SLGM_COMMON_EMPTY   0x0002E4E6u
#define FORM_SLGM_COMMON_FILLED  0x0002E4F3u
#define FORM_SLGM_GREATER_EMPTY  0x0002E4F4u
#define FORM_SLGM_GREATER_FILLED 0x0002E4FBu
#define FORM_SLGM_GRAND_EMPTY    0x0002E4FCu
#define FORM_SLGM_GRAND_FILLED   0x0002E4FFu
#define FORM_SLGM_BLACK_EMPTY    0x0002E500u
#define FORM_SLGM_BLACK_FILLED   0x0002E504u

static u8 fallback_slgm_cap(u32 form, int *is_black) {
    if (is_black) *is_black = 0;
    switch (form) {
    case FORM_SLGM_PETTY_EMPTY:   case FORM_SLGM_PETTY_FILLED:   return 1;
    case FORM_SLGM_LESSER_EMPTY:  case FORM_SLGM_LESSER_FILLED:  return 2;
    case FORM_SLGM_COMMON_EMPTY:  case FORM_SLGM_COMMON_FILLED:  return 3;
    case FORM_SLGM_GREATER_EMPTY: case FORM_SLGM_GREATER_FILLED: return 4;
    case FORM_SLGM_GRAND_EMPTY:   case FORM_SLGM_GRAND_FILLED:   return 5;
    case FORM_SLGM_BLACK_EMPTY:   case FORM_SLGM_BLACK_FILLED:   if (is_black) *is_black = 1; return 5;
    case FORM_AZURAS_STAR: return 5;
    case FORM_BLACK_STAR:  if (is_black) *is_black = 1; return 5;
    default: return 0;
    }
}

static u8 fallback_slgm_soul(u32 form) {
    switch (form) {
    case FORM_SLGM_PETTY_FILLED:   return 1;
    case FORM_SLGM_LESSER_FILLED:  return 2;
    case FORM_SLGM_COMMON_FILLED:  return 3;
    case FORM_SLGM_GREATER_FILLED: return 4;
    case FORM_SLGM_GRAND_FILLED:   return 5;
    case FORM_SLGM_BLACK_FILLED:   return 5;
    default: return 0;
    }
}

static u32 vanilla_filled_gem_for(u32 empty_form, u32 soul_level) {
    if (empty_form == FORM_SLGM_PETTY_EMPTY && soul_level == 1u) return FORM_SLGM_PETTY_FILLED;
    if (empty_form == FORM_SLGM_LESSER_EMPTY && soul_level == 2u) return FORM_SLGM_LESSER_FILLED;
    if (empty_form == FORM_SLGM_COMMON_EMPTY && soul_level == 3u) return FORM_SLGM_COMMON_FILLED;
    if (empty_form == FORM_SLGM_GREATER_EMPTY && soul_level == 4u) return FORM_SLGM_GREATER_FILLED;
    if (empty_form == FORM_SLGM_GRAND_EMPTY && soul_level == 5u) return FORM_SLGM_GRAND_FILLED;
    if (empty_form == FORM_SLGM_BLACK_EMPTY && soul_level == 5u) return FORM_SLGM_BLACK_FILLED;
    return 0u;
}

/* The player's gem of this form with the greatest soul of its own (extra data), -1 = none has one. */
static int gem_with_soul(u32 form, u8 *soul) {
    int at = -1;
    *soul = 0;
    for (u32 i = 0; osk_inv_extra_used() && i < P.inv.n; i++) {
        OskItemExtra x;
        if (P.inv.s[i].form == form && (osk_inv_stack_extra(&P.inv.s[i], &x) & OSK_XD_SOUL) && x.soul > *soul) at = (int)i, *soul = x.soul;
    }
    return at;
}
static u8 form_soul(u32 soulgem_form);
u8 osk_inv_stack_soul(const OskInvStack *s) {
    OskItemExtra x;
    return (osk_inv_stack_extra(s, &x) & OSK_XD_SOUL) ? x.soul : form_soul(s->form);
}
u8 osk_inv_soulgem_soul_level(u32 soulgem_form) {
    u8 own = form_soul(soulgem_form), x;
    if (!own && gem_with_soul(soulgem_form, &x) >= 0) own = x;
    return own;
}
static u8 form_soul(u32 soulgem_form) {
    player_init_once();
    if (!soulgem_form) return 0;
    if (soulgem_form == FORM_AZURAS_STAR || soulgem_form == FORM_BLACK_STAR) {
        const int si = soulgem_form == FORM_BLACK_STAR ? 1 : 0;
        if (P.star_soul[si] < 0) {
            OskRecSlgm sg;
            P.star_soul[si] = inv_read_slgm(soulgem_form, &sg) ? (s8)(sg.soul < 6 ? sg.soul : 5) : 0;
        }
        return (u8)P.star_soul[si];
    }
    const OskMadeItem *made = osk_item_made(soulgem_form);
    if (made && made->kind == OSK_ITEM_SOULGEM) return made->quality < 6 ? made->quality : 5;
    OskRecSlgm sg;
    if (inv_read_slgm(soulgem_form, &sg)) return sg.soul < 6 ? sg.soul : 5;
    return fallback_slgm_soul(soulgem_form);
}

int osk_inv_soulgem_consume(u32 soulgem_form) {
    player_init_once();
    if (!soulgem_form || osk_inv_count(&P.inv, soulgem_form) <= 0) return 0;
    if (soulgem_form == FORM_AZURAS_STAR || soulgem_form == FORM_BLACK_STAR) {
        if (form_soul(soulgem_form) == 0) return 0;
        P.star_soul[soulgem_form == FORM_BLACK_STAR ? 1 : 0] = 0; /* empty in place; reusable! */
        P.inv.revision++;
        return 1;
    }
    u8 soul;
    const int at = form_soul(soulgem_form) ? -1 : gem_with_soul(soulgem_form, &soul);
    return at >= 0 ? osk_inv_remove_at(&P.inv, (u32)at, 1) > 0 : osk_inv_remove(&P.inv, soulgem_form, 1) > 0;
}

int osk_inv_soul_trap_capture(u32 soul_level, int is_black, u32 *out_gem_form) {
    player_init_once();
    if (out_gem_form) *out_gem_form = 0;
    if (soul_level < 1u) soul_level = 1u;
    if (soul_level > 5u) soul_level = 5u;
    if (is_black) soul_level = 5u; /* Humanoid/NPC black souls are always Grand (5) */

    int best_idx = -1;
    u8 best_cap = 255;
    int best_black = 2;
    for (u32 i = 0; i < P.inv.n; i++) {
        const u32 form = P.inv.s[i].form;
        if (P.inv.s[i].count <= 0) continue;
        int is_sg = P.inv.s[i].kind == OSK_ITEM_SOULGEM || fallback_slgm_cap(form, NULL) > 0;
        if (!is_sg) continue;
        if (osk_inv_stack_soul(&P.inv.s[i]) != 0) continue; /* already filled */
        int gem_black = 0;
        u8 cap = fallback_slgm_cap(form, &gem_black);
        OskRecSlgm sg;
        if (inv_read_slgm(form, &sg)) {
            if (sg.capacity > 0) cap = sg.capacity < 6 ? sg.capacity : 5;
            if (form == FORM_SLGM_BLACK_EMPTY || form == FORM_BLACK_STAR) gem_black = 1;
        }
        if (cap < soul_level) continue;
        if (is_black && !gem_black) continue; /* black souls require Black Soul Gem or The Black Star */
        /* Prefer smallest fitting gem; for white souls prefer non-black gems over black gems at equal capacity. */
        if (best_idx < 0 || cap < best_cap || (!is_black && cap == best_cap && gem_black < best_black)) {
            best_idx = (int)i;
            best_cap = cap;
            best_black = gem_black;
        }
    }
    if (best_idx < 0) return 0;

    const u32 gem = P.inv.s[best_idx].form;
    if (gem == FORM_AZURAS_STAR || gem == FORM_BLACK_STAR) {
        P.star_soul[gem == FORM_BLACK_STAR ? 1 : 0] = (s8)soul_level;
        P.inv.revision++;
        if (out_gem_form) *out_gem_form = gem;
        return 1;
    }

    u32 filled = vanilla_filled_gem_for(gem, soul_level);
    if (!filled) {
        static const char *const kSName[6] = {"Empty", "Petty", "Lesser", "Common", "Greater", "Grand"};
        OskItemInfo it;
        osk_items_get(gem, &it);
        OskMadeItem m;
        memset(&m, 0, sizeof m);
        m.base = osk_item_base(gem);
        m.kind = OSK_ITEM_SOULGEM;
        m.quality = (u8)soul_level;
        m.value = it.value + (s32)(soul_level * 25u);
        it.name[28] = 0, osk_utf8_trim(it.name);
        snprintf(m.name, sizeof m.name, "%s (%s)", it.name, osk_say(kSName[soul_level]));
        osk_utf8_trim(m.name);
        filled = osk_items_make(&m);
        if (!filled) return 0;
    }
    const u16 keep = (u16)(P.inv.s[best_idx].flags & (OSK_INVF_STOLEN | OSK_INVF_QUEST));
    if (osk_inv_add(&P.inv, filled, 1, keep) <= 0) return 0;
    osk_inv_remove_at(&P.inv, (u32)best_idx, 1);
    if (out_gem_form) *out_gem_form = filled;
    return 1;
}

f32 osk_inv_recharge_amount(u32 weapon_form, u32 soul) { return osk_pperk_recharge(s_perks, osk_item_base(weapon_form), soul); }
OskResult osk_inv_weapon_recharge(u32 weapon_form, u32 soulgem_form) {
    player_init_once();
    if (!weapon_form || !soulgem_form) return OSK_ERR_NOT_FOUND;
    if (osk_inv_count(&P.inv, soulgem_form) <= 0) return OSK_ERR_NOT_FOUND;
    f32 mx, cost;
    int at = weapon_stack(weapon_form, -1);
    if (at < 0 || !charge_limits(weapon_form, &mx, &cost)) return OSK_ERR_UNSUPPORTED;
    for (u32 i = 0; i < P.inv.n && charge_left(weapon_form, at, mx) >= mx - 0.01f; i++) /* the one in the hand is full: another? */
        if (P.inv.s[i].form == weapon_form) at = (int)i;
    f32 cur = charge_left(weapon_form, at, mx);
    if (cur >= mx - 0.01f) return OSK_ERR_UNSUPPORTED;
    const u8 soul_lv = osk_inv_soulgem_soul_level(soulgem_form);
    if (soul_lv == 0) return OSK_ERR_UNSUPPORTED;
    const f32 got = osk_inv_recharge_amount(weapon_form, soul_lv);
    cur += got;
    set_charge(weapon_form, at, -1, cur > mx ? mx : cur, mx);
    if (s_learnt_fn && got > 0.f) { /* TESV.exe 0x86ab00: of all that was in the gem */
        static OskRecGmstCache c;
        s_learnt_fn(OSK_AV_ENCHANTING, got * osk_rec_gmst_f32_cached(&c, "fSkillUsageRechargeMult", 0.0002f));
    }
    osk_inv_soulgem_consume(soulgem_form);
    osk_stat_add("Soul Gems Used", 1);
    P.inv.revision++;
    return OSK_OK;
}

f32 osk_inv_weapon_soul_siphon(u32 weapon_form, int hand, u32 target_ref, u32 target_level) {
    player_init_once();
    f32 mx, cost;
    const f32 got = s_perks ? osk_pperk_soul_siphon(s_perks, target_ref, osk_item_base(weapon_form), target_level) : 0.f;
    if (!(got > 0.f)) return 0.f;
    const int at = weapon_stack(weapon_form, hand);
    if (at < 0 || !charge_limits(weapon_form, &mx, &cost)) return 0.f;
    const f32 cur = charge_left(weapon_form, at, mx), now = cur + got > mx ? mx : cur + got;
    if (now <= cur) return 0.f;
    set_charge(weapon_form, at, hand, now, mx);
    P.inv.revision++;
    return now - cur;
}

/* ------------------------------------------------------------------ INVT blob */
#define INVT_MAGIC OSK_FOURCC('O', 'S', 'I', 'N')
#define INVT_VER_V1 1u
#define INVT_VER_V2 2u
#define INVT_VER_V3 3u
#define INVT_VER_V4 4u /* v3 with each item's extra data in place of the charges and poisons by form */

#define INVT_WORN OSK_FOURCC('W', 'O', 'R', 'N') /* behind all the rest since 1.5: what the worn enchantments come to */
#define INVT_HANDS OSK_FOURCC('H', 'A', 'N', 'D') /* and behind that since 1.6: what the hands get back (hands.c) */

/* The levelled lists of a save made before issue #29 was fixed become what they give. */
u32 inv_unlist(OskInventory *inv) {
    u32 n = 0;
    for (int i = (int)inv->n - 1; i >= 0; i--) {
        const u32 form = inv->s[i].form;
        const s32 count = inv->s[i].count;
        if (!inv_is_lvli(form)) continue;
        osk_inv_remove(inv, form, count);
        osk_inv_add(inv, form, count, 0);
        n++;
    }
    return n;
}

/* Not playable things that saves made before 1.1.2 let people take off the dead. The cuffs are a script's (MQ101). What is no
 * gear stays: the game keeps it there unseen and counts it (each part of a Hearthfire house, by which its recipes know what
 * stands). */
u32 inv_drop_hidden(OskInventory *inv) {
    u32 n = 0;
    for (u32 i = inv->n; i-- > 0;) {
        const u32 form = inv->s[i].form;
        if (form == 0x00103941u || form == 0x0010E2D8u || osk_item_shown(form) || osk_items_kind(form) == OSK_ITEM_MISC) continue;
        osk_inv_remove_at(inv, i, inv->s[i].count);
        n++;
    }
    return n;
}

u32 osk_inv_save(void *dst, u32 cap) {
    player_init_once();
    const u32 n = P.inv.n, nfx = P.nfx, nx = inv_xd_save(P.inv.s, n, NULL);
    const u32 need = 28u + n * (u32)sizeof(OskInvStack) + nfx * (EFFECT_SAVED + 4u) + nx * INV_XD_SAVED + 4u + (u32)sizeof P.worn + 12u;
    if (cap < need) return 0;
    const u32 star = ((u32)(u8)P.star_soul[0]) | (((u32)(u8)P.star_soul[1]) << 8);
    const u32 head[7] = {INVT_MAGIC, INVT_VER_V4, n, nfx, nx, nfx, star};
    u8 *p = (u8 *)dst;
    INV_PUT(p, head);
    inv_stacks_put(p, P.inv.s, n);
    p += n * sizeof(OskInvStack);
    for (u32 i = 0; i < nfx; i++, p += EFFECT_SAVED) memcpy(p, &P.fx[i], EFFECT_SAVED);
    inv_xd_save(P.inv.s, n, p);
    p += nx * INV_XD_SAVED;
    for (u32 i = 0; i < nfx; i++, p += 4) memcpy(p, &P.fx[i].from, 4);
    const u32 worn = INVT_WORN;
    INV_PUT(p, worn);
    INV_PUT(p, P.worn);
    u32 kept[3] = {INVT_HANDS, 0, 0};
    osk_inv_hands_kept(kept + 1);
    INV_PUT(p, kept);
    return need;
}

/* A charge or poison from a blob that kept them by form: to the weapon of that form in the hand, or the first. */
static void take_old_extra(u32 form, const WeapCharge *ch, const ActivePoison *ps) {
    const int at = weapon_stack(form, -1);
    if (at < 0) return;
    OskItemExtra x;
    osk_inv_stack_extra(&P.inv.s[at], &x);
    if (ch && ch->cur < ch->max - 0.01f) x.has |= OSK_XD_CHARGE, x.charge = ch->cur > 0.f ? ch->cur : 0.f;
    if (ps && ps->form && ps->charges) x.has |= OSK_XD_POISON, x.poison = ps->form, x.poison_doses = (u8)(ps->charges > 255u ? 255u : ps->charges);
    if (x.has) set_extra(&P.inv, at, -1, &x);
}

OskResult osk_inv_load(const void *src, u32 size) {
    player_init_once();
    const u8 *p = (const u8 *)src;
    u32 head[7] = {0}; /* magic, version, stacks, effects; v2: charges; v3: charges, poisons, stars; v4: extras, effects whose source follows, stars */
    if (size < 16) return OSK_ERR_FORMAT;
    memcpy(head, p, 16);
    const u32 ver = head[1], n = head[2], nfx = head[3];
    const u32 hs = ver == INVT_VER_V1 ? 16u : ver == INVT_VER_V2 ? 20u : 28u;
    if (head[0] != INVT_MAGIC || ver < INVT_VER_V1 || ver > INVT_VER_V4 || size < hs || n > OSK_INV_PLAYER_CAP) return OSK_ERR_FORMAT;
    memcpy(head, p, hs);
    const u32 nch = ver == INVT_VER_V4 ? 0u : head[4], np = ver == INVT_VER_V3 ? head[5] : ver == INVT_VER_V2 ? 1u : 0u;
    const u32 nx = ver == INVT_VER_V4 ? head[4] : 0u;
    const u32 fxs = ver == INVT_VER_V1 ? (u32)sizeof(ActiveEffectV1) : EFFECT_SAVED;
    const u32 from = ver == INVT_VER_V4 && head[5] == nfx ? nfx * 4u : 0u; /* (saves before had 0 there) */
    const u32 ps = ver == INVT_VER_V2 ? (u32)sizeof(ActivePoison) : (u32)sizeof(WeaponPoisonSlot);
    if (nfx > (ver == INVT_VER_V1 ? MAX_EFFECTS_V1 : MAX_EFFECTS) || nch > MAX_WEAP_CHARGES || np > MAX_WEAP_POISONS || nx > n ||
        size < hs + n * sizeof(OskInvStack) + nfx * fxs + np * ps + nch * sizeof(WeapCharge) + nx * INV_XD_SAVED + from)
        return OSK_ERR_FORMAT;
    const u32 body = hs + n * (u32)sizeof(OskInvStack) + nfx * fxs + np * ps + nch * (u32)sizeof(WeapCharge) + nx * INV_XD_SAVED + from;
    u32 worn = 0;
    if (size - body >= 4u) memcpy(&worn, p + body, 4);
    if (worn == INVT_WORN && size - body < 4u + (u32)sizeof P.worn) return OSK_ERR_FORMAT;
    const u32 more = worn == INVT_WORN ? size - body - 4u - (u32)sizeof P.worn : 0u; /* (none in 1.5's) */
    if (more && more < 12u) return OSK_ERR_FORMAT;
    p += hs;
    osk_inv_clear(&P.inv);
    memcpy(P.inv.s, p, n * sizeof(OskInvStack));
    p += n * sizeof(OskInvStack);
    P.inv.n = (u16)n;
    for (u32 i = 0; i < n; i++) {
        OskInvStack *s = &P.inv.s[i];
        inv_set_xid(s, 0);
        u8 k = osk_items_kind(s->form); /* kinds as this build's tables have them */
        if (k) s->kind = k;
        else if (!s->kind || s->kind >= OSK_ITEM_KIND_COUNT) s->kind = OSK_ITEM_MISC;
        s->count = s->count <= 0 ? 1 : s->count > MAX_COUNT ? MAX_COUNT : s->count;
    }
    for (u32 i = 0; i < nfx; i++, p += fxs) {
        ActiveEffect *e = &P.fx[i];
        if (ver == INVT_VER_V1) {
            ActiveEffectV1 v1;
            memcpy(&v1, p, sizeof v1);
            memset(e, 0, sizeof *e);
            e->av = (s16)v1.av;
            e->kind = FX_VITAL;
            e->per_s = v1.per_s;
            e->left = v1.left > 3600.f ? 0.f : v1.left;
            e->instant = v1.instant;
        } else {
            memset(e, 0, sizeof *e);
            memcpy(e, p, EFFECT_SAVED);
        }
        if (!(e->left >= 0.f && e->left <= 86400.f)) e->left = 0.f;
        if (!isfinite(e->per_s) || fabsf(e->per_s) > MAG_MAX) e->per_s = e->left = 0.f;
        if (!isfinite(e->instant) || fabsf(e->instant) > MAG_MAX) e->instant = 0.f;
    }
    P.nfx = nfx;
    if (from)
        for (u32 i = 0; i < nfx; i++) memcpy(&P.fx[i].from, p + nx * INV_XD_SAVED + i * 4u, 4);
    memset(P.loose, 0, sizeof P.loose);
    for (u32 i = 0; i < 2; i++) {
        const u32 soul = head[6] >> (8 * i) & 0xFFu;
        P.star_soul[i] = ver >= INVT_VER_V3 && soul < 6 ? (s8)soul : -1;
    }
    P.inv.revision++;
    P.equip_rev++;
    for (u32 i = 0; i < np; i++, p += ps) {
        WeaponPoisonSlot w;
        memset(&w, 0, sizeof w);
        if (ver == INVT_VER_V2) {
            memcpy(&w.poison, p, sizeof w.poison);
            w.weapon_form = active_poison_weapon();
        } else {
            memcpy(&w, p, sizeof w);
        }
        take_old_extra(w.weapon_form, NULL, &w.poison);
    }
    for (u32 i = 0; i < nch; i++, p += sizeof(WeapCharge)) {
        WeapCharge c;
        memcpy(&c, p, sizeof c);
        take_old_extra(c.form, &c, NULL);
    }
    inv_xd_load(P.inv.s, n, p, nx);
    memset(P.worn, 0, sizeof P.worn);
    if (worn == INVT_WORN) memcpy(P.worn, (const u8 *)src + body + 4, sizeof P.worn);
    for (u32 i = 0; i < MAX_WORN; i++)
        for (u32 k = 0; k < OSK_ITEM_EFFECTS; k++) if (!(P.worn[i].mag[k] >= 0.f && P.worn[i].mag[k] <= MAG_MAX)) P.worn[i].form = 0;
    u32 kept[3] = {0, 0, 0};
    if (more) memcpy(kept, (const u8 *)src + body + 4 + sizeof P.worn, 12);
    if (kept[0] != INVT_HANDS) kept[1] = kept[2] = 0;
    osk_inv_hands_keep(kept + 1);
    return OSK_OK;
}
