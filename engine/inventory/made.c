/* Things the player made (see inventory.h). */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"

#include "core/log.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define ENCH_MAX 256
#define INGR_MAX 256
typedef struct Ingr { u32 form, known; } Ingr;
static struct {
    OskMadeItem m[OSK_MADE_MAX];
    u32 ench[ENCH_MAX];
    Ingr ingr[INGR_MAX];
    u32 n, nench, ningr;
} M;

const OskMadeItem *osk_item_made(u32 form) {
    return form >= OSK_FORM_MADE && form - OSK_FORM_MADE < M.n ? &M.m[form - OSK_FORM_MADE] : NULL;
}
u32 osk_item_base(u32 form) {
    const OskMadeItem *m = osk_item_made(form);
    return m ? m->base : form;
}
static u8 s_had[OSK_MADE_MAX];
static void (*s_uses_fn)(void (*fn)(u32 form));
void osk_items_set_uses(void (*uses)(void (*fn)(u32 form))) { s_uses_fn = uses; }
static void had(u32 form) {
    if (form >= OSK_FORM_MADE && form - OSK_FORM_MADE < OSK_MADE_MAX) s_had[form - OSK_FORM_MADE] = 1;
}
u32 osk_items_make(const OskMadeItem *m) {
    for (u32 i = 0; i < M.n; i++)
        if (!memcmp(&M.m[i], m, sizeof *m)) return OSK_FORM_MADE + i;
    if (M.n >= OSK_MADE_MAX) { /* what nobody has any more (drunk, sold and gone) makes room: base 0 = free */
        memset(s_had, 0, sizeof s_had);
        const OskInventory *pl = osk_inv_player();
        for (u32 i = 0; i < pl->n; i++) had(pl->s[i].form);
        inv_loot_forms(had);
        inv_drops_forms(had);
        if (s_uses_fn) s_uses_fn(had);
        for (u32 i = 0; i < OSK_MADE_MAX; i++)
            if (!s_had[i]) memset(&M.m[i], 0, sizeof M.m[i]);
        for (u32 i = 0; i < OSK_MADE_MAX; i++)
            if (!M.m[i].base) return M.m[i] = *m, inv_items_changed(OSK_FORM_MADE + i), OSK_FORM_MADE + i;
        OSK_LOGW("items: %u made things, no room for another", OSK_MADE_MAX);
        return 0;
    }
    M.m[M.n] = *m;
    return OSK_FORM_MADE + M.n++;
}
void osk_made_reset(void) { M.n = M.nench = M.ningr = 0; }

int osk_ench_known(u32 ench) {
    for (u32 i = 0; i < M.nench; i++)
        if (M.ench[i] == ench) return 1;
    return 0;
}
void osk_ench_learn(u32 ench) {
    if (ench && !osk_ench_known(ench) && M.nench < ENCH_MAX) M.ench[M.nench++] = ench;
}
u32 osk_ench_list(u32 *out, u32 cap) {
    const u32 n = M.nench < cap ? M.nench : cap;
    memcpy(out, M.ench, n * sizeof *out);
    return n;
}
u32 osk_ingr_known(u32 form) {
    for (u32 i = 0; i < M.ningr; i++)
        if (M.ingr[i].form == form) return M.ingr[i].known;
    return 0;
}
void osk_ingr_learn(u32 form, u32 effects) {
    u32 i = 0;
    while (i < M.ningr && M.ingr[i].form != form) i++;
    if (i == INGR_MAX || !effects) return;
    if (i == M.ningr) M.ingr[M.ningr++] = (Ingr){form, 0};
    M.ingr[i].known |= effects;
}

static const char *quality_name(u32 q) {
    static const char *const k[] = {"", "Fine", "Superior", "Exquisite", "Flawless", "Epic", "Legendary"};
    return k[q < 6 ? q : 6];
}
void inv_made_info(const OskMadeItem *m, OskItemInfo *o) {
    const f32 q = m->quality, up = q > 0.f ? 1.8f * q - 0.8f : 0.f;
    char name[sizeof o->name];
    if (m->kind) o->kind = m->kind;
    if (m->name[0]) memcpy(o->name, m->name, sizeof o->name);
    if (m->quality) {
        memcpy(name, o->name, sizeof name);
        snprintf(o->name, sizeof o->name, "%.*s (%s)", (int)sizeof o->name - 13, name, quality_name(m->quality));
    }
    if (o->kind == OSK_ITEM_WEAPON || o->kind == OSK_ITEM_AMMO) o->damage += up;
    if (o->kind == OSK_ITEM_ARMOR) o->armor_rating += o->biped & (1u << 2) ? 2.f * up : up;
    if (m->value) o->value = m->value;
    if (m->ench) o->enchantment = m->ench;
    if (m->n) {
        o->effect_count = m->n;
        memcpy(o->effects, m->fx, sizeof o->effects);
    }
}

void osk_item_preview(const OskMadeItem *m, OskItemInfo *out) {
    osk_items_get(m->base, out);
    inv_made_info(m, out);
}

/* The original's improvement table: Fine from 14, Legendary from 100 (57 with the metal's perk). Below 14 nothing can be
 * improved, perk or not: the perk counts twice what is over 13.29, so on its own it would let 13.65 through. */
u32 osk_item_quality(f32 skill, int perk) {
    if (!(skill >= 14.f)) return 0u;
    const f32 eff = perk ? (skill - 13.29f) * 2.f + 13.29f : skill;
    const f32 q = floorf((eff + 38.f) * 3.f / 103.f);
    return q < 1.f ? 0u : q > 200.f ? 200u : (u32)q;
}

#define MADE_VERSION_V1 1u
#define MADE_VERSION 2u

typedef struct MadeItemV1 {
    u32 base;
    u8 kind, quality, n, pad;
    s32 value;
    OskItemEffect fx[OSK_ITEM_EFFECTS];
    u32 ench;
    char name[44];
} MadeItemV1;

u32 osk_made_save(void *dst, u32 cap) {
    const u32 head[4] = {MADE_VERSION, M.n, M.nench, M.ningr};
    const u32 a = M.n * (u32)sizeof *M.m, b = M.nench * (u32)sizeof *M.ench, c = M.ningr * (u32)sizeof *M.ingr, size = sizeof head + a + b + c;
    u8 *p = dst;
    if (cap < size) return 0;
    memcpy(p, head, sizeof head);
    memcpy(p + sizeof head, M.m, a);
    memcpy(p + sizeof head + a, M.ench, b);
    memcpy(p + sizeof head + a + b, M.ingr, c);
    return size;
}
OskResult osk_made_load(const void *src, u32 size) {
    const u8 *p = src;
    u32 head[4];
    osk_made_reset();
    if (size < sizeof head) return OSK_ERR_FORMAT;
    memcpy(head, p, sizeof head);
    if ((head[0] != MADE_VERSION && head[0] != MADE_VERSION_V1) || head[1] > OSK_MADE_MAX || head[2] > ENCH_MAX || head[3] > INGR_MAX)
        return OSK_ERR_FORMAT;
    const u32 rec_sz = head[0] == MADE_VERSION_V1 ? (u32)sizeof(MadeItemV1) : (u32)sizeof *M.m;
    const u32 a = head[1] * rec_sz, b = head[2] * (u32)sizeof *M.ench, c = head[3] * (u32)sizeof *M.ingr;
    if (size < sizeof head + a + b + c) return OSK_ERR_FORMAT;
    if (head[0] == MADE_VERSION_V1) {
        const u8 *q = p + sizeof head;
        for (u32 i = 0; i < head[1]; i++, q += sizeof(MadeItemV1)) {
            MadeItemV1 v1;
            memcpy(&v1, q, sizeof v1);
            OskMadeItem *m = &M.m[i];
            memset(m, 0, sizeof *m);
            m->base = v1.base;
            m->kind = v1.kind;
            m->quality = v1.quality;
            m->n = v1.n;
            m->value = v1.value;
            memcpy(m->fx, v1.fx, sizeof m->fx);
            m->ench = v1.ench;
            memcpy(m->name, v1.name, sizeof m->name);
        }
    } else {
        memcpy(M.m, p + sizeof head, a);
    }
    for (u32 i = 0; i < head[1]; i++) {
        OskMadeItem *m = &M.m[i];
        m->name[sizeof m->name - 1] = 0;
        if (m->n > OSK_ITEM_EFFECTS || m->kind >= OSK_ITEM_KIND_COUNT || m->base >= OSK_FORM_MADE) return OSK_ERR_FORMAT;
        int bad = !isfinite(m->max_charge) || !isfinite(m->charge_cost);
        for (u32 k = 0; k < m->n; k++) bad |= !isfinite(m->fx[k].magnitude);
        if (bad) return OSK_ERR_FORMAT;
    }
    memcpy(M.ench, p + sizeof head + a, b);
    memcpy(M.ingr, p + sizeof head + a + b, c);
    M.n = head[1];
    M.nench = head[2];
    M.ningr = head[3];
    return OSK_OK;
}
