/* See perk_engine.h. */
#include "game/perk_engine.h"

#include <math.h>
#include <string.h>

#include "game/rec_lookup.h"

/* ------------------------------------------------------------------ static tables */
static const char *const kEpName[OSK_EP_COUNT] = {
#define X(id, ID, name, tabs, result, names) [id] = name,
    OSK_EP_LIST(X)
#undef X
};
static const u8 kEpTabs[OSK_EP_COUNT] = {
#define X(id, ID, name, tabs, result, names) [id] = tabs,
    OSK_EP_LIST(X)
#undef X
};
static const u8 kEpResult[OSK_EP_COUNT] = {
#define X(id, ID, name, tabs, result, names) [id] = result,
    OSK_EP_LIST(X)
#undef X
};
static const s8 kFnResult[OSK_EPF_COUNT] = {-1, 0, 0, 0, 0, 0, 0, 0, OSK_EPR_LEVELED_LIST, OSK_EPR_ACTIVATE, OSK_EPR_SPELL,
                                            OSK_EPR_GRAPH_VARIABLE, 0, 0, 0, OSK_EPR_TEXT};

const char *osk_perk_ep_name(int ep) { return (u32)ep < OSK_EP_COUNT ? kEpName[ep] : NULL; }
int osk_perk_ep_tabs(int ep) { return (u32)ep < OSK_EP_COUNT ? kEpTabs[ep] : 0; }
int osk_perk_ep_result(int ep) { return (u32)ep < OSK_EP_COUNT ? kEpResult[ep] : -1; }
int osk_perk_function_result(int f) { return (u32)f < OSK_EPF_COUNT ? kFnResult[f] : -1; }

int osk_perk_cond_compare(const OskRecCond *c, f32 v, f32 cmp) {
    switch (c->op) {
    case OSK_COND_EQ: return v == cmp;
    case OSK_COND_NE: return v != cmp;
    case OSK_COND_GT: return v > cmp;
    case OSK_COND_GE: return v >= cmp;
    case OSK_COND_LT: return v < cmp;
    case OSK_COND_LE: return v <= cmp;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ table */
static OskPerkAsk s_ask;
void osk_perk_ask(const OskPerkAsk *what) {
    if (what) s_ask = *what;
    else memset(&s_ask, 0, sizeof s_ask);
}
const OskPerkAsk *osk_perk_asked(void) { return &s_ask; }

const void *osk_perk_table(void) {
    const OskRecLookup *t = osk_rec_shared(OSK_FOURCC('P', 'R', 'K', 'E'));
    return t && t->res && t->res_off == 0 && t->res_size >= sizeof(OskRecTableHeader) && t->hdr.row_size == sizeof(OskRecPerkEntries)
               ? t->res : NULL;
}

static int list_ok(const OskRecTableHeader *h, OskRecList l, u32 eu) {
    return ((u64)l.first + l.count) * eu <= h->lists_count;
}

int osk_perk_def(const void *table, u32 perk, OskPerkDef *d) {
    memset(d, 0, sizeof *d);
    const OskRecPerkEntries *r = table && perk ? (const OskRecPerkEntries *)osk_rec_find(table, perk) : NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)table;
    if (!r || !list_ok(h, r->entries, 8) || !list_ok(h, r->conds, 9) || !list_ok(h, r->perk_conds, 8)) return 0;
    d->form = perk;
    d->entries = (const OskRecPerkEntry *)osk_rec_list(table, r->entries, 8);
    d->conds = (const OskRecPerkCond *)osk_rec_list(table, r->conds, 9);
    d->perk_conds = (const OskRecCond *)osk_rec_list(table, r->perk_conds, 8);
    d->entry_count = r->entries.count;
    d->cond_count = r->conds.count;
    d->perk_cond_count = r->perk_conds.count;
    d->next_perk = r->next_perk;
    return 1;
}

/* A run of conditions joined by OR up to and including the first one without the flag is one group; all groups must
 * hold. Skips what a group no longer needs to know. */
int osk_perk_available(const OskPerkDef *d, const OskPerkFns *f, u32 subject) {
    int group = 0, open = 0;
    for (u32 i = 0; i < d->perk_cond_count; i++) {
        const OskRecCond *c = &d->perk_conds[i];
        if (!open) group = 0;
        if (!group) group = f && f->cond && f->cond(f->user, c, subject);
        open = c->flags & OSK_COND_F_OR;
        if (!open && !group) return 0;
    }
    return !open || group;
}

/* ------------------------------------------------------------------ owner */
void osk_perks_init(OskPerkOwner *o, u32 ref, const void *table, const OskPerkFns *fns, OskPerkActive *active, u32 active_cap,
                    u32 *perks, u32 perk_cap) {
    memset(o, 0, sizeof *o);
    o->ref = ref;
    o->table = table;
    o->fns = fns;
    o->active = active;
    o->perks = perks;
    o->active_cap = (u16)(active_cap > 0xFFFFu ? 0xFFFFu : active_cap);
    o->perk_cap = (u16)(perk_cap > 0xFFFFu ? 0xFFFFu : perk_cap);
}

static u32 perk_at(const OskPerkOwner *o, u32 perk) { /* lower bound */
    u32 lo = 0, hi = o->perk_count;
    while (lo < hi) {
        const u32 mid = lo + ((hi - lo) >> 1);
        if (o->perks[mid] < perk) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}
int osk_perks_has(const OskPerkOwner *o, u32 perk) {
    const u32 i = perk_at(o, perk);
    return i < o->perk_count && o->perks[i] == perk;
}

/* Does `a` come after `b`? > 0: yes (lower priority, then higher rank); 0: equal. TESV.exe's comparison. */
static int order(const OskRecPerkEntry *a, const OskRecPerkEntry *b) {
    if (a->priority != b->priority) return a->priority < b->priority ? 1 : -1;
    return (int)a->rank - (int)b->rank;
}

static void insert(OskPerkOwner *o, const OskPerkDef *d, const OskRecPerkEntry *e) {
    const int ep = e->entry_point;
    /* the original's binary search: an equal entry found on the way is where the new one goes */
    int lo = o->first[ep], hi = (int)o->first[ep + 1] - 1, at = -1;
    while (lo <= hi) {
        const int mid = lo + ((hi - lo) >> 1), c = order(e, o->active[mid].entry);
        if (!c) { at = mid; break; }
        if (c > 0) lo = mid + 1;
        else hi = mid - 1;
    }
    if (at < 0) at = lo;
    const u32 total = o->first[OSK_EP_COUNT];
    memmove(&o->active[at + 1], &o->active[at], (total - (u32)at) * sizeof *o->active);
    OskPerkActive *a = &o->active[at];
    memset(a, 0, sizeof *a);
    a->entry = e;
    a->conds = d->conds + e->cond_first;
    a->perk = d->form;
    for (u32 i = 0; i < e->cond_count; i++) a->tab_mask |= (u8)(1u << (a->conds[i].tab & 7u));
    for (int i = ep + 1; i <= OSK_EP_COUNT; i++) o->first[i]++;
}

static int indexed(const OskPerkDef *d, const OskRecPerkEntry *e) {
    return e->type == OSK_PERK_ENTRY_POINT && e->entry_point < OSK_EP_COUNT && (u32)e->cond_first + e->cond_count <= d->cond_count;
}

int osk_perks_add(OskPerkOwner *o, u32 perk, int quiet) {
    const u32 at = perk_at(o, perk);
    if (!perk || (at < o->perk_count && o->perks[at] == perk)) return 0;
    OskPerkDef d;
    osk_perk_def(o->table, perk, &d);
    u32 need = 0;
    for (u32 i = 0; i < d.entry_count; i++) need += (u32)indexed(&d, &d.entries[i]);
    if (o->perk_count >= o->perk_cap || o->first[OSK_EP_COUNT] + need > o->active_cap) { o->refused++; return 0; }
    memmove(&o->perks[at + 1], &o->perks[at], (o->perk_count - at) * sizeof *o->perks);
    o->perks[at] = perk;
    o->perk_count++;
    const OskPerkFns *f = o->fns;
    for (u32 i = 0; i < d.entry_count; i++)
        if (indexed(&d, &d.entries[i])) insert(o, &d, &d.entries[i]);
    /* outside calls last: they may ask this owner */
    for (u32 i = 0; f && i < d.entry_count; i++) {
        const OskRecPerkEntry *e = &d.entries[i];
        if (e->type == OSK_PERK_ENTRY_ABILITY && f->add_spell && e->form) f->add_spell(f->user, o->ref, e->form);
        if (e->type == OSK_PERK_ENTRY_QUEST && !quiet && f->quest_stage && e->form) f->quest_stage(f->user, e->form, e->stage_or_flags);
    }
    return 1;
}

int osk_perks_remove(OskPerkOwner *o, u32 perk) {
    const u32 at = perk_at(o, perk);
    if (at >= o->perk_count || o->perks[at] != perk) return 0;
    o->perk_count--;
    memmove(&o->perks[at], &o->perks[at + 1], (o->perk_count - at) * sizeof *o->perks);
    u32 w = 0, r = 0;
    for (int ep = 0; ep < OSK_EP_COUNT; ep++) {
        const u32 end = o->first[ep + 1];
        o->first[ep] = (u16)w;
        for (; r < end; r++)
            if (o->active[r].perk != perk) {
                if (w != r) o->active[w] = o->active[r];
                w++;
            }
    }
    o->first[OSK_EP_COUNT] = (u16)w;
    OskPerkDef d;
    const OskPerkFns *f = o->fns;
    if (f && f->remove_spell && osk_perk_def(o->table, perk, &d))
        for (u32 i = 0; i < d.entry_count; i++)
            if (d.entries[i].type == OSK_PERK_ENTRY_ABILITY && d.entries[i].form) f->remove_spell(f->user, o->ref, d.entries[i].form);
    return 1;
}

void osk_perks_clear(OskPerkOwner *o) {
    while (o->perk_count) osk_perks_remove(o, o->perks[o->perk_count - 1]);
}

/* ------------------------------------------------------------------ evaluation */
static int tab_holds(const OskPerkActive *a, const OskPerkFns *f, u32 tab, u32 subject) {
    int group = 0, open = 0;
    for (u32 i = 0; i < a->entry->cond_count; i++) {
        const OskRecPerkCond *c = &a->conds[i];
        if (c->tab != tab) continue;
        if (!open) group = 0;
        if (!group) group = f && f->cond && f->cond(f->user, &c->cond, subject);
        open = c->cond.flags & OSK_COND_F_OR;
        if (!open && !group) return 0;
    }
    return !open || group;
}

int osk_perk_entry_applies(const OskPerkOwner *o, const OskPerkActive *a, const u32 *args, u32 nargs) {
    if (a->entry->cond_tabs != nargs) return 0;
    for (u32 t = 0, mask = a->tab_mask; mask && t < nargs; t++, mask >>= 1)
        if ((mask & 1u) && (!args[t] || !tab_holds(a, o->fns, t, args[t]))) return 0;
    return 1;
}

/* EPFD of the actor value functions starts with the index as a float ("145.0"); a small number is taken as it is. */
static f32 entry_av(const OskPerkOwner *o, const OskRecPerkEntry *e) {
    int av = (int)e->form;
    if (e->form >= 0x10000u) {
        f32 x;
        memcpy(&x, &e->form, sizeof x);
        av = x >= 0.f && x < (f32)OSK_AV_TOTAL ? (int)x : -1;
    }
    return av >= 0 && av < OSK_AV_TOTAL && o->fns && o->fns->actor_value ? o->fns->actor_value(o->fns->user, o->ref, av) : 0.f;
}

f32 osk_perk_value(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs, f32 v) {
    if ((u32)ep >= OSK_EP_COUNT || kEpTabs[ep] != nargs || kEpResult[ep] != OSK_EPR_VALUE) return v;
    for (const OskPerkActive *a = o->active + o->first[ep], *end = o->active + o->first[ep + 1]; a < end; a++) {
        if (!osk_perk_entry_applies(o, a, args, nargs)) continue;
        const OskRecPerkEntry *e = a->entry;
        switch (e->function) {
        case OSK_EPF_SET: v = e->value[0]; break;
        case OSK_EPF_ADD: v += e->value[0]; break;
        case OSK_EPF_MULTIPLY: v *= e->value[0]; break;
        case OSK_EPF_ADD_RANGE:
            v += o->fns && o->fns->random ? o->fns->random(o->fns->user, e->value[0], e->value[1]) : e->value[0];
            break;
        case OSK_EPF_ADD_AV_MULT: v += entry_av(o, e) * e->value[0]; break;
        case OSK_EPF_ABS: v = fabsf(v); break;
        case OSK_EPF_NEG_ABS: v = -fabsf(v); break;
        case OSK_EPF_SET_TO_AV_MULT: v = entry_av(o, e) * e->value[0]; break;
        case OSK_EPF_MULTIPLY_AV_MULT: v *= entry_av(o, e) * e->value[0]; break;
        case OSK_EPF_MULTIPLY_1_PLUS_AV_MULT: v *= 1.f + entry_av(o, e) * e->value[0]; break;
        default: break;
        }
    }
    return v;
}

u32 osk_perk_collect(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs, const OskPerkActive **out, u32 cap) {
    if ((u32)ep >= OSK_EP_COUNT || kEpTabs[ep] != nargs) return 0;
    u32 n = 0;
    for (const OskPerkActive *a = o->active + o->first[ep], *end = o->active + o->first[ep + 1]; a < end; a++)
        if (osk_perk_function_result(a->entry->function) == kEpResult[ep] && osk_perk_entry_applies(o, a, args, nargs)) {
            if (n < cap) out[n] = a;
            n++;
        }
    return n;
}

static const OskRecPerkEntry *last_of(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs) {
    if ((u32)ep >= OSK_EP_COUNT || kEpTabs[ep] != nargs) return NULL;
    /* from the end: the first that applies is the last one evaluated */
    for (u32 i = o->first[ep + 1]; i-- > o->first[ep];) {
        const OskPerkActive *a = &o->active[i];
        if (osk_perk_function_result(a->entry->function) == kEpResult[ep] && osk_perk_entry_applies(o, a, args, nargs)) return a->entry;
    }
    return NULL;
}
u32 osk_perk_spell(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs) {
    const OskRecPerkEntry *e = osk_perk_ep_result(ep) == OSK_EPR_SPELL ? last_of(o, ep, args, nargs) : NULL;
    return e ? e->form : 0;
}
OskRecStr osk_perk_text(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs) {
    const int r = osk_perk_ep_result(ep);
    const OskRecPerkEntry *e = r == OSK_EPR_TEXT || r == OSK_EPR_GRAPH_VARIABLE ? last_of(o, ep, args, nargs) : NULL;
    return e ? e->label : 0;
}
