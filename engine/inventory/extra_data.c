/* The pool of per-item extra data (see inventory.h): OSK_XD_MAX entries of fixed size, names apart (few items have
 * one). One entry belongs to one stack or dropped pile; its id is kept in the stack's spare bits. */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"

#include <math.h>
#include <string.h>

#include "core/log.h"
#include "game/num.h"

/* ------------------------------------------------------------------ what enchantments use and are worth */
static f32 skill_share(f32 skill, f32 per_point, f32 exponent) { /* what is left of a cost at this skill */
    const f32 x = skill * per_point, k = x > 0.f ? 1.f - powf(x, exponent) : 1.f;
    return k > 0.f ? k : 0.f;
}
f32 osk_ench_charge_drain(f32 cost, f32 skill, f32 fortify) {
    static OskRecGmstCache c[2];
    const f32 k = skill_share(skill, osk_rec_gmst_f32_cached(&c[0], "fMagicCasterPCSkillCostBase", 0.0025f),
                              osk_rec_gmst_f32_cached(&c[1], "fMagicPCSkillCostScale", 0.65f));
    return osk_f32_in(cost, 0.f, 1e9f) * k * (1.f - osk_f32_in(fortify, 0.f, 1.f));
}
f32 osk_ench_crafted_cost(f32 cost, f32 skill) {
    static OskRecGmstCache c[4];
    if (!(cost > 0.f)) return 0.f;
    cost = osk_f32_in(cost, 0.f, 1e9f);
    return osk_rec_gmst_f32_cached(&c[0], "fEnchantingSkillCostMult", 3.f) * powf(cost, osk_rec_gmst_f32_cached(&c[1], "fEnchantingCostExponent", 1.1f)) *
           skill_share(skill, osk_rec_gmst_f32_cached(&c[2], "fEnchantingSkillCostBase", 0.005f), osk_rec_gmst_f32_cached(&c[3], "fEnchantingSkillCostScale", 0.5f));
}
f32 osk_ench_item_value(f32 base, f32 max_charge, f32 ench_cost) {
    static OskRecGmstCache c[2];
    if (base == 0.f) return 0.f;
    return base + osk_rec_gmst_f32_cached(&c[0], "fEnchantmentPointsMult", 0.12f) * max_charge +
           osk_rec_gmst_f32_cached(&c[1], "fEnchantmentEffectPointsMult", 8.f) * ench_cost;
}

f32 osk_item_effect_cost(u32 mgef, f32 mag, u32 dur) {
    static OskRecGmstCache c[3];
    OskRecMgef m;
    if (!inv_read_mgef(mgef, &m)) return 0.f;
    if (m.flags & OSK_MGEF_F_NO_MAGNITUDE || !(mag > 1.f)) mag = 1.f;
    if (dur && !(m.flags & OSK_MGEF_F_NO_DURATION) && m.cast_type != 2) mag *= (f32)dur * osk_rec_gmst_f32_cached(&c[0], "fMagicDurMagBaseCostMult", 0.1f);
    return m.base_cost * powf(mag, osk_rec_gmst_f32_cached(&c[1], "fMagicCostScale", 1.1f)) *
           (m.delivery == 2 ? osk_rec_gmst_f32_cached(&c[2], "fMagicRangeTargetCostMult", 1.f) : 1.f);
}
f32 osk_ench_cost(u32 ench) {
    OskRecEnch e;
    OskItemEffect fx[OSK_ITEM_EFFECTS];
    u32 n = 0;
    f32 sum = 0.f;
    if (!inv_read_ench(ench, &e, fx, OSK_ITEM_EFFECTS, &n)) return 0.f;
    if (e.flags & 1u) return e.cost > 0 ? (f32)e.cost : 0.f; /* set by hand */
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        if (inv_read_mgef(fx[i].mgef, &m) && !(m.flags & 0x01000000u)) /* (effects that are left out of every cost) */
            sum += osk_item_effect_cost(fx[i].mgef, fx[i].magnitude, fx[i].duration);
    }
    return sum;
}
s32 osk_ench_value_added(int worn, f32 max_charge, f32 cost) {
    return osk_s32_of(worn ? floorf(cost + 0.5f) : osk_ench_item_value(1.f, max_charge, cost) - 1.f);
}
f32 osk_item_health_value(f32 value, f32 health) { /* (the best health the original names is 1.6) */
    static OskRecGmstCache c;
    const f32 top = osk_rec_gmst_f32_cached(&c, "fHealthDataValue6", 1.6f);
    return top > 1.f ? ((health - 1.f) / (top - 1.f) + 1.f) * value : value;
}

#define XD_NAMES 64
typedef struct Xd {
    u16 has, level;
    f32 charge, health;
    u32 owner, poison, dropper, leveled, zone;
    u8 doses, soul;
    u8 name;  /* 1 + index of the name */
    u8 pad;
} Xd;         /* 36 B */
OSK_STATIC_ASSERT(sizeof(Xd) == 36, "Xd");

static struct {
    Xd x[OSK_XD_MAX + 1];  /* [0] unused; a free entry has has = 0 and the next free id in level */
    char name[XD_NAMES][44];
    u64 name_used;
    u32 used, high;        /* entries 1..high were ever used */
    u16 free_head;
    u8 told;
} X;

u32 inv_xd_bytes(void) { return (u32)sizeof X; }
u32 osk_inv_extra_used(void) { return X.used; }

/* Only what counts, in range. */
static void clean(OskItemExtra *x) {
    OskItemExtra o;
    memset(&o, 0, sizeof o);
    u32 h = x->has;
    if ((h & OSK_XD_CHARGE) && !(isfinite(x->charge) && x->charge >= 0.f)) h &= ~(u32)OSK_XD_CHARGE;
    if ((h & OSK_XD_HEALTH) && !(isfinite(x->health) && x->health > 0.f)) h &= ~(u32)OSK_XD_HEALTH;
    if ((h & OSK_XD_SOUL) && !x->soul) h &= ~(u32)OSK_XD_SOUL;
    if ((h & OSK_XD_OWNER) && !x->owner) h &= ~(u32)OSK_XD_OWNER;
    if ((h & OSK_XD_POISON) && (!x->poison || !x->poison_doses)) h &= ~(u32)OSK_XD_POISON;
    if ((h & OSK_XD_NAME) && !x->name[0]) h &= ~(u32)OSK_XD_NAME;
    if ((h & OSK_XD_DROPPER) && !x->dropper) h &= ~(u32)OSK_XD_DROPPER;
    if ((h & OSK_XD_ZONE) && !x->zone) h &= ~(u32)OSK_XD_ZONE;
    o.has = h & 0x7FFu;
    if (h & OSK_XD_CHARGE) o.charge = x->charge;
    if (h & OSK_XD_HEALTH) o.health = x->health;
    if (h & OSK_XD_SOUL) o.soul = x->soul > 5 ? 5 : x->soul;
    if (h & OSK_XD_OWNER) o.owner = x->owner;
    if (h & OSK_XD_POISON) o.poison = x->poison, o.poison_doses = x->poison_doses;
    if (h & OSK_XD_DROPPER) o.dropper = x->dropper;
    if (h & OSK_XD_LEVELED) o.leveled = x->leveled, o.level = x->level;
    if (h & OSK_XD_ZONE) o.zone = x->zone;
    if (h & OSK_XD_NAME)
        for (u32 i = 0; i + 1 < sizeof o.name && x->name[i]; i++) o.name[i] = x->name[i];
    *x = o;
}

static void name_free(Xd *e) {
    if (e->name) X.name_used &= ~(1ull << (e->name - 1));
    e->name = 0;
}

static void store(Xd *e, const OskItemExtra *x) { /* x is clean */
    name_free(e);
    e->has = (u16)x->has, e->level = x->level;
    e->charge = x->charge, e->health = x->health;
    e->owner = x->owner, e->poison = x->poison, e->dropper = x->dropper, e->leveled = x->leveled, e->zone = x->zone;
    e->doses = x->poison_doses, e->soul = x->soul;
    if (!(x->has & OSK_XD_NAME)) return;
    for (u32 i = 0; i < XD_NAMES; i++)
        if (!(X.name_used >> i & 1u)) {
            X.name_used |= 1ull << i;
            memcpy(X.name[i], x->name, sizeof X.name[i]);
            e->name = (u8)(i + 1);
            return;
        }
    e->has &= (u16)~OSK_XD_NAME;
    OSK_LOGW("items: no room for one more item name");
}

u32 inv_xd_new(const OskItemExtra *in) {
    OskItemExtra x = *in;
    clean(&x);
    if (!x.has) return 0;
    u32 id = X.free_head;
    if (id) X.free_head = X.x[id].level;
    else if (X.high < OSK_XD_MAX) id = ++X.high;
    else {
        if (!X.told++) OSK_LOGW("items: extra data pool full (%u)", OSK_XD_MAX);
        return 0;
    }
    memset(&X.x[id], 0, sizeof X.x[id]);
    store(&X.x[id], &x);
    if (!X.x[id].has) { X.x[id].level = X.free_head; X.free_head = (u16)id; return 0; } /* only a name, and no room */
    X.used++;
    return id;
}

void inv_xd_free(u32 id) {
    if (!id || id > OSK_XD_MAX || !X.x[id].has) return;
    name_free(&X.x[id]);
    memset(&X.x[id], 0, sizeof X.x[id]);
    X.x[id].level = X.free_head;
    X.free_head = (u16)id;
    X.used--;
    X.told = 0;
}

u32 inv_xd_get(u32 id, OskItemExtra *o) {
    if (o) memset(o, 0, sizeof *o);
    if (!id || id > OSK_XD_MAX) return 0;
    const Xd *e = &X.x[id];
    if (o && e->has) {
        o->has = e->has, o->level = e->level;
        o->charge = e->charge, o->health = e->health;
        o->owner = e->owner, o->poison = e->poison, o->dropper = e->dropper, o->leveled = e->leveled, o->zone = e->zone;
        o->poison_doses = e->doses, o->soul = e->soul;
        if (e->name) memcpy(o->name, X.name[e->name - 1], sizeof o->name);
    }
    return e->has;
}

/* Changes an entry in place. Returns 0 when nothing of it is left (the entry is freed). */
u32 inv_xd_set(u32 id, const OskItemExtra *in) {
    OskItemExtra x = *in;
    clean(&x);
    if (!x.has) { inv_xd_free(id); return 0; }
    store(&X.x[id], &x);
    if (!X.x[id].has) { X.x[id].has = 1; inv_xd_free(id); return 0; }
    return id;
}

u32 inv_xd_clone(u32 id) {
    OskItemExtra x;
    return inv_xd_get(id, &x) ? inv_xd_new(&x) : 0;
}

int inv_xd_equal(u32 a, u32 b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    Xd p = X.x[a], q = X.x[b];
    const u8 na = p.name, nb = q.name;
    p.name = q.name = 0;
    return !memcmp(&p, &q, sizeof p) && (na && nb ? !memcmp(X.name[na - 1], X.name[nb - 1], sizeof X.name[0]) : na == nb);
}

/* ------------------------------------------------------------------ in save blobs: {u32 index of the stack, OskItemExtra} */
u32 inv_xd_save(const OskInvStack *s, u32 n, u8 *p) {
    u32 k = 0;
    for (u32 i = 0; i < n; i++) {
        OskItemExtra x;
        if (!inv_xd_get(inv_xid(&s[i]), &x)) continue;
        if (p) {
            memcpy(p, &i, 4);
            memcpy(p + 4, &x, sizeof x);
            p += INV_XD_SAVED;
        }
        k++;
    }
    return k;
}
/* The stacks as they are saved: without ids, which mean nothing in another session. */
void inv_stacks_put(u8 *p, const OskInvStack *s, u32 n) {
    for (u32 i = 0; i < n; i++) {
        OskInvStack c = s[i];
        inv_set_xid(&c, 0);
        memcpy(p + i * sizeof c, &c, sizeof c);
    }
}
void inv_xd_load(OskInvStack *s, u32 n, const u8 *p, u32 k) {
    for (u32 i = 0; i < k; i++, p += INV_XD_SAVED) {
        u32 at;
        OskItemExtra x;
        memcpy(&at, p, 4);
        memcpy(&x, p + 4, sizeof x);
        if (at < n && !inv_xid(&s[at])) inv_set_xid(&s[at], inv_xd_new(&x));
    }
}

u32 osk_item_health_quality(f32 h) {
    const f32 q = (h - 1.f) * 10.f + 0.5f;
    return (u32)osk_f32_in(q, 0.f, 200.f);
}
f32 osk_item_quality_health(u32 q) { return 1.f + 0.1f * (f32)q; }
