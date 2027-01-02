/* Levelled-list loot resolution and the container/corpse store (see inventory.h). Agent I1.
 *
 * LVLI rules: roll chance-none first (evaluating LVLG global when present, else LVLD); "use all" (0x4) resolves
 * every entry at or below the player/encounter level; otherwise one entry is picked uniformly among entries <= level,
 * restricted to the highest such level unless "calculate from all levels" (0x1) is set; "calculate for each item in
 * count" (0x2) repeats the roll count times instead of multiplying the result. Lists nest (depth cap 8). */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"

#include <osk/records.h>
#include <osk/records_ext.h>

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#define LVL_MAX_ENTRIES 64
#define LVL_MAX_DEPTH 8

u32 osk_loot_seed(u32 ref) {
    u32 h = ref * 0x9E3779B1u ^ 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h ? h : 1u;
}

static u32 s_loot_level = 1u;
static OskLootGlobalFn s_global_fn;
static OskLootAddedFn s_added_fn;

void osk_loot_set_level(u32 level) { s_loot_level = level ? level : 1u; }
u32 osk_loot_level(void) { return s_loot_level ? s_loot_level : 1u; }
void osk_loot_set_global_fn(OskLootGlobalFn fn) { s_global_fn = fn; }
void osk_loot_set_added_fn(OskLootAddedFn fn) { s_added_fn = fn; }

/* ------------------------------------------------------------------ encounter levels */
u32 osk_zone_level(const OskRecEczn *z, u32 level) {
    if (!z) return level;
    if (level < z->min_level && !(z->flags & OSK_ECZN_F_MATCH_PC_BELOW_MIN)) return z->min_level;
    return z->max_level && level > z->max_level ? z->max_level : level;
}
u32 osk_zone_level_form(u32 zone, u32 level) {
    const OskRecLookup *t = zone ? osk_rec_shared(OSK_FOURCC('E', 'C', 'Z', 'N')) : NULL;
    return osk_zone_level(t ? (const OskRecEczn *)osk_rec_lookup_row_ptr(t, zone) : NULL, level);
}
u32 osk_leveled_actor_level(u32 level, int difficulty) {
    static const struct { const char *name; f32 def; } k[4] = {
        {"fLeveledActorMultEasy", 0.33f}, {"fLeveledActorMultMedium", 0.67f}, {"fLeveledActorMultHard", 1.f}, {"fLeveledActorMultVeryHard", 1.25f}};
    static OskRecGmstCache c[4];
    const f32 m = difficulty >= 0 && difficulty < 4 ? osk_rec_gmst_f32_cached(&c[difficulty], k[difficulty].name, k[difficulty].def) : 1.f;
    const f32 v = (f32)level * m + 0.5f;
    return v < 1.f ? 1u : (u32)v;
}

/* While one is dressed (inv_roll_person): every weapon, armour and ammunition the lists give, the ones nobody gets to loot
 * too. Each once: a hundred arrows are up to 32 rolls. from = where the outfit starts. */
static struct { u32 *form, n, cap, from; } s_rolled;
static void rolled(u32 form) {
    const u8 k = osk_items_kind(form);
    if (k != OSK_ITEM_WEAPON && k != OSK_ITEM_ARMOR && k != OSK_ITEM_AMMO) return;
    for (u32 i = s_rolled.from; i < s_rolled.n; i++) if (s_rolled.form[i] == form) return;
    if (s_rolled.n < s_rolled.cap) s_rolled.form[s_rolled.n++] = form;
}

static u32 add_item(OskInventory *out, u32 form, s32 count) {
    if (count <= 0) return 0;
    if (s_rolled.form) return rolled(form), 1u;
    u8 k = osk_items_kind(form);
    if (k == OSK_ITEM_NONE) return 0;
    OskItemInfo it;
    /* (what is no gear comes along unseen: a Hearthfire planter's harvest is such a thing, its script makes three gourds of it) */
    if (osk_items_get(form, &it) && !it.playable && !(k == OSK_ITEM_MISC && it.flags & OSK_RMISC_NOT_PLAYABLE)) return 0;
    return osk_inv_add(out, form, count, 0) > 0;
}

static u32 lvli_rec(u32 form, s32 count, u32 *seed, u32 level, OskInventory *out, int depth) {
    if (count <= 0) return 0;
    if (!inv_is_lvli(form)) return add_item(out, form, count);
    if (depth >= LVL_MAX_DEPTH) return 0;
    const OskRecLookup *t = inv_tab(INV_TAB_LVLI);
    OskRecLvl l;
    if (!osk_rec_lookup_row(t, form, &l, sizeof l)) return 0;
    u32 e[LVL_MAX_ENTRIES * 3];
    u32 n = osk_rec_lookup_list(t, l.entries, 3, e, LVL_MAX_ENTRIES);
    if (s_added_fn) { /* what scripts added to the list counts like its own entries */
        u32 f = 0;
        s32 lv = 1, c = 1;
        for (u32 i = 0, m = s_added_fn(form, 0, &f, &lv, &c); i < m && n < LVL_MAX_ENTRIES; i++) {
            s_added_fn(form, i, &f, &lv, &c);
            if (!f) continue;
            e[n * 3] = lv > 1 ? (u32)lv : 1u, e[n * 3 + 1] = f, e[n * 3 + 2] = c > 1 ? (u32)c : 1u;
            n++;
        }
    }
    if (!n) return 0;
    u32 chance_none = l.chance_none;
    if (l.global && inv_merchant_unlocks(l.global, e, n)) {
        chance_none = 0;
    } else if (l.global) {
        f32 gv = -1.f;
        if (s_global_fn) gv = s_global_fn(l.global);
        else if (!inv_read_glob(l.global, &gv)) gv = -1.f;
        if (gv >= 0.f) chance_none = gv >= 100.f ? 100u : (u32)(gv + 0.5f);
    }
    int each = (l.flags & 0x2u) != 0, all = (l.flags & 0x4u) != 0, all_levels = (l.flags & 0x1u) != 0;
    u32 rolls = each ? (u32)(count > 32 ? 32 : count) : 1u;
    s32 mult = each ? 1 : count;
    u32 added = 0;
    for (u32 r = 0; r < rolls; r++) {
        if (chance_none && (inv_rand(seed) % 100u) < chance_none) continue;
        if (all) {
            for (u32 i = 0; i < n; i++)
                if (e[i * 3] <= level) added += lvli_rec(e[i * 3 + 1], (s32)e[i * 3 + 2] * mult, seed, level, out, depth + 1);
            continue;
        }
        u32 top = 0, cand = 0;
        for (u32 i = 0; i < n; i++)
            if (e[i * 3] <= level && e[i * 3] > top) top = e[i * 3];
        for (u32 i = 0; i < n; i++)
            if (e[i * 3] <= level && (all_levels || e[i * 3] == top)) cand++;
        if (!cand) continue;
        u32 pick = inv_rand(seed) % cand;
        for (u32 i = 0; i < n; i++) {
            if (!(e[i * 3] <= level && (all_levels || e[i * 3] == top))) continue;
            if (pick-- == 0) {
                added += lvli_rec(e[i * 3 + 1], (s32)e[i * 3 + 2] * mult, seed, level, out, depth + 1);
                break;
            }
        }
    }
    return added;
}

u32 osk_loot_resolve_lvli(u32 lvli, s32 count, u32 *seed, u32 level, OskInventory *out) {
    return lvli_rec(lvli, count, seed, level ? level : 1u, out, 0);
}

u32 osk_loot_add_entry(u32 form, s32 count, u32 *seed, u32 level, OskInventory *out) {
    return lvli_rec(form, count, seed, level ? level : 1u, out, 0);
}

u32 osk_loot_resolve_container(u32 cont, u32 seed, u32 level, OskInventory *out) {
    const OskRecLookup *t = inv_tab(INV_TAB_CONT);
    OskRecCont c;
    if (!t || !osk_rec_lookup_row(t, cont, &c, sizeof c)) return 0;
    u32 e[64 * 2];
    u32 n = osk_rec_lookup_list(t, c.items, 2, e, 64), added = 0;
    for (u32 i = 0; i < n; i++) added += osk_loot_add_entry(e[i * 2], (s32)e[i * 2 + 1], &seed, level, out);
    return added;
}

static void (*s_carries_fn)(u32 npc, u32 *inventory, u32 *weapon, u32 *shield);
void osk_items_set_npc_carries_fn(void (*fn)(u32 npc, u32 *inventory, u32 *weapon, u32 *shield)) { s_carries_fn = fn; }

/* What one takes in hand: 0 nothing, 1 a weapon, 2 a bow, 3 a shield. */
static int held_as(const OskItemInfo *i) {
    if (i->kind == OSK_ITEM_WEAPON) return i->anim_type == 7 || i->anim_type == 9 ? 2 : 1;
    return i->kind == OSK_ITEM_ARMOR && i->biped & 0x200u ? 3 : 0;
}
/* The weapon and the shield someone was seen with are on the body: in place of the one the levelled lists gave here (they
 * were rolled apart from the converter's), or added. own = the NPC_'s items, what is not from a list stays. */
static u32 add_held(u32 form, const u32 *own, u32 n, OskInventory *out) {
    OskItemInfo h, it;
    const int as = osk_items_get(form, &h) ? held_as(&h) : 0;
    if (!as || osk_inv_count(out, form)) return 0;
    for (u32 i = 0; i < out->n; i++) {
        u32 k = 0;
        while (k < n && own[k * 2] != out->s[i].form) k++;
        if (k < n || !osk_items_get(out->s[i].form, &it) || held_as(&it) != as) continue;
        osk_inv_remove(out, out->s[i].form, 1);
        break;
    }
    return add_item(out, form, 1);
}

static u32 (*s_outfit_fn)(u32 ref);
static u32 s_outfit; /* the outfit of who is rolled, 0 = its record's */
void osk_loot_set_outfit_fn(u32 (*fn)(u32 ref)) { s_outfit_fn = fn; }
/* The items and the outfit of an NPC_, in this order always: what one wears and what its body has are the same rolls.
 * own = its items (what is not from a list). */
static u32 roll_things(const OskRecNpc *n, u32 *seed, u32 level, OskInventory *out, u32 own[64 * 2], u32 *nown, u32 *outfit_at) {
    u32 added = 0;
    *nown = osk_rec_lookup_list(inv_tab(INV_TAB_NPC), n->inventory, 2, own, 64);
    for (u32 i = 0; i < *nown; i++) added += osk_loot_add_entry(own[i * 2], (s32)own[i * 2 + 1], seed, level, out);
    if (outfit_at) *outfit_at = s_rolled.from = s_rolled.n;
    const OskRecLookup *ot = inv_tab(INV_TAB_OTFT);
    OskRecOtft o;
    if ((n->outfit || s_outfit) && ot && osk_rec_lookup_row(ot, s_outfit ? s_outfit : n->outfit, &o, sizeof o)) {
        u32 items[32];
        const u32 m = osk_rec_lookup_list(ot, o.items, 1, items, 32);
        for (u32 i = 0; i < m; i++) added += osk_loot_add_entry(items[i], 1, seed, level, out);
    }
    return added;
}
u32 inv_roll_person(u32 inventory, u32 ref, u32 level, u32 *form, u32 cap, u32 *outfit_at) {
    OskRecNpc n;
    u32 own[64 * 2], k, seed = osk_loot_seed(ref);
    if (!osk_rec_lookup_row(inv_tab(INV_TAB_NPC), inventory, &n, sizeof n)) return 0;
    s_rolled.form = form, s_rolled.cap = cap, s_rolled.n = s_rolled.from = 0;
    s_outfit = s_outfit_fn ? s_outfit_fn(ref) : 0;
    roll_things(&n, &seed, level ? level : 1u, NULL, own, &k, outfit_at);
    s_rolled.form = NULL, s_outfit = 0;
    return s_rolled.n;
}
static OskLootPersonFn s_person_fn;
void osk_loot_set_person_fn(OskLootPersonFn fn) { s_person_fn = fn; }
/* The death item is the first one on the way up its templates. */
static u32 death_item(u32 npc) {
    OskRecNpc n;
    for (int d = 0; d < 8 && npc && osk_rec_lookup_row(inv_tab(INV_TAB_NPC), npc, &n, sizeof n); d++) {
        if (n.death_item) return n.death_item;
        npc = n.template_flags & 0x100u ? n.template_form : 0;
    }
    return 0;
}
static u32 resolve_person(const OskLootPerson *p, u32 seed, OskInventory *out) {
    OskRecNpc n;
    u32 own[64 * 2], k;
    if (!osk_rec_lookup_row(inv_tab(INV_TAB_NPC), p->inventory, &n, sizeof n)) return 0;
    u32 added = roll_things(&n, &seed, p->level, out, own, &k, NULL);
    if (p->weapon) added += add_held(p->weapon, own, k, out);
    if (p->shield) added += add_held(p->shield, own, k, out);
    const u32 last = death_item(p->base), dead = last ? last : death_item(p->entry);
    if (dead) added += osk_loot_add_entry(dead, 1, &seed, p->level, out);
    return added;
}

u32 osk_loot_resolve_npc(u32 npc, u32 seed, u32 level, OskInventory *out) {
    const OskRecLookup *t = inv_tab(INV_TAB_NPC);
    OskRecNpc n;
    if (!t || !osk_rec_lookup_row(t, npc, &n, sizeof n)) return 0;
    u32 death_item = n.death_item;
    /* "use inventory" template flag (ACBS template flags 0x100): inventory + outfit come from the template NPC_ */
    for (int d = 0; d < 4 && (n.template_flags & 0x100u) && n.template_form && osk_items_is_npc(n.template_form); d++) {
        OskRecNpc tn;
        if (!osk_rec_lookup_row(t, n.template_form, &tn, sizeof tn)) break;
        n = tn;
        if (!death_item) death_item = n.death_item;
    }
    u32 from = 0, held = 0, shield = 0;
    if (s_carries_fn) s_carries_fn(npc, &from, &held, &shield);
    if ((n.template_flags & 0x100u) && n.template_form && from) { /* ... and where that is a levelled list, from its pick */
        OskRecNpc tn;
        if (osk_rec_lookup_row(t, from, &tn, sizeof tn)) {
            n = tn;
            if (!death_item) death_item = n.death_item;
        }
    }
    u32 e[64 * 2], k, added = roll_things(&n, &seed, level, out, e, &k, NULL);
    if (held) added += add_held(held, e, k, out);
    if (shield) added += add_held(shield, e, k, out);
    if (death_item) added += osk_loot_add_entry(death_item, 1, &seed, level, out);
    return added;
}

/* ------------------------------------------------------------------ container store
 * The stacks of all containers share one pool: a container starts with CONT_START of them, gives back what its contents
 * do not need, and gets more while things are put in (a merchant's chest can roll over 80 stacks, most have 5). Spans
 * move when the pool is packed, so a stack's address is good only until the next thing is added somewhere. */
#define CONT_POOL 16384u
#define CONT_START 48u
typedef struct ContSlot {
    u32 ref, base;
    u8 kind, modified, used;
    u8 robbed;           /* osk_loot_rob */
    u8 safe;             /* a container that never fills up again by itself (CONT, no "respawns"): where people keep things */
    u32 lru;
    u32 level, zone;     /* rolled for */
    u32 off;             /* inv.s = C.st + off, inv.cap stacks */
    OskInventory inv;
} ContSlot;

static struct {
    ContSlot s[OSK_CONT_MAX];
    OskInvStack st[CONT_POOL];
    u32 ref[OSK_CONT_MAX]; /* s[].ref, 0 = free: what a search runs over */
    u32 clock, top;      /* st[top..] is free */
    u32 some[512];       /* a bit for each reference there may be a slot of: most have none, and a cell that goes asks for all of its */
    u8 told;
} C;

u32 inv_loot_bytes(void) { return (u32)sizeof C; }

static void free_slot(ContSlot *s) {
    if (s->used) {
        osk_inv_clear(&s->inv); /* its items' extra data */
        if (s->off + s->inv.cap == C.top) C.top = s->off;
    }
    memset(s, 0, sizeof *s);
    C.ref[s - C.s] = 0;
}
void inv_loot_reset(void) {
    for (u32 i = 0; i < OSK_CONT_MAX; i++) free_slot(&C.s[i]);
    C.clock = C.top = 0;
    memset(C.some, 0, sizeof C.some);
}

static u32 some_bit(u32 ref) { return (ref * 2654435761u) >> 18; }
static void slot_ref(ContSlot *s, u32 ref) {
    C.ref[s - C.s] = s->ref = ref;
    C.some[some_bit(ref) >> 5] |= 1u << (some_bit(ref) & 31u);
}
static ContSlot *find(u32 ref) {
    if (!(C.some[some_bit(ref) >> 5] >> (some_bit(ref) & 31u) & 1u)) return NULL;
    for (u32 i = 0; ref && i < OSK_CONT_MAX; i++)
        if (C.ref[i] == ref) return &C.s[i];
    return NULL;
}

static int slot_has_quest(const ContSlot *s) {
    for (u32 i = 0; i < s->inv.n; i++)
        if (s->inv.s[i].flags & OSK_INVF_QUEST) return 1;
    return 0;
}

/* The container to give up for another one, never `keep`: the first of these, the longest untouched among equals: one the
 * player changed nothing in, a corpse, a container that fills up again in time anyway (the empty before the others), then
 * those people keep things in, with quest items last. */
static u32 worth(const ContSlot *s) {
    if (!s->modified) return 0;
    const u32 full = s->inv.n != 0;
    return (slot_has_quest(s) ? 8u : 0u) + (s->safe ? 5u : s->kind == OSK_CONT_KIND_CONTAINER ? 2u : 1u) + 2u * full;
}
static ContSlot *victim(const ContSlot *keep) {
    ContSlot *best = NULL;
    u32 bw = 0;
    for (u32 i = 0; i < OSK_CONT_MAX; i++) {
        ContSlot *s = &C.s[i];
        if (!s->used || s == keep) continue;
        const u32 w = worth(s);
        if (!best || w < bw || (w == bw && s->lru < best->lru)) best = s, bw = w;
    }
    if (bw && !C.told) C.told = 1, OSK_LOGW("items: the container store is full: changed containers are forgotten");
    return best;
}

static int by_off(const void *a, const void *b) {
    const u32 x = C.s[*(const u16 *)a].off, y = C.s[*(const u16 *)b].off;
    return x < y ? -1 : x > y;
}
static void pack(const ContSlot *keep, int tight) { /* spans together, in the order they are in; tight: without their spare stacks */
    static u16 order[OSK_CONT_MAX];
    u32 at = 0, n = 0;
    for (u32 i = 0; i < OSK_CONT_MAX; i++)
        if (C.s[i].used && C.s[i].inv.cap) order[n++] = (u16)i;
    qsort(order, n, sizeof *order, by_off);
    for (u32 k = 0; k < n; k++) {
        ContSlot *s = &C.s[order[k]];
        if (tight && s != keep) s->inv.cap = s->inv.n;
        if (s->off != at) {
            memmove(&C.st[at], s->inv.s, s->inv.n * sizeof(OskInvStack));
            s->off = at, s->inv.s = &C.st[at];
        }
        at += s->inv.cap;
    }
    C.top = at;
}
static int make_room(u32 n, const ContSlot *keep) {
    if (CONT_POOL - C.top >= n) return 1;
    pack(keep, 0);
    if (CONT_POOL - C.top < n) pack(keep, 1);
    while (CONT_POOL - C.top < n) {
        ContSlot *v = victim(keep);
        if (!v) return 0;
        free_slot(v);
        pack(keep, 0);
    }
    return 1;
}

/* A full container gets more stacks. Returns 0 for any other inventory, or when it has OSK_CONT_STACKS. */
int inv_loot_grow(OskInventory *inv) {
    ContSlot *s = NULL;
    for (u32 i = 0; i < OSK_CONT_MAX && !s; i++)
        if (C.s[i].used && &C.s[i].inv == inv) s = &C.s[i];
    if (!s || inv->cap >= OSK_CONT_STACKS) return 0;
    const u32 cap = inv->cap + 32u < OSK_CONT_STACKS ? inv->cap + 32u : OSK_CONT_STACKS;
    if (!make_room(cap, s)) return 0;
    if (s->off + inv->cap != C.top) { /* not the last one: to the end */
        memcpy(&C.st[C.top], inv->s, inv->n * sizeof(OskInvStack));
        s->off = C.top, inv->s = &C.st[C.top];
    }
    inv->cap = (u16)cap;
    C.top = s->off + cap;
    return 1;
}

static u8 safe_cont(u32 base, u32 kind) {
    OskRecCont c;
    return kind == OSK_CONT_KIND_CONTAINER && inv_tab(INV_TAB_CONT) && osk_rec_lookup_row(inv_tab(INV_TAB_CONT), base, &c, sizeof c) && !(c.flags & 2u);
}
static ContSlot *new_slot(u32 cap) {
    ContSlot *s = NULL;
    for (u32 i = 0; i < OSK_CONT_MAX && !s; i++)
        if (!C.s[i].used) s = &C.s[i];
    if (!s) free_slot(s = victim(NULL));
    if (!make_room(cap, s)) return NULL;
    s->used = 1;
    s->off = C.top;
    osk_inv_init(&s->inv, &C.st[C.top], cap);
    C.top += cap;
    return s;
}

int osk_loot_emptied(u32 ref) {
    const ContSlot *s = ref ? find(ref) : NULL;
    return s && !s->inv.n;
}
static u32 s_anew; /* a refill gives other things than the last time */
static OskLootExtraFn s_extra;
void osk_loot_set_extra(OskLootExtraFn fn) { s_extra = fn; }
/* What the game puts in it; the level it was made for */
static u32 roll(u32 ref, u32 base, u32 kind, u32 level, u32 zone, OskInventory *inv) {
    u32 seed = inv_merchant_begin(ref, osk_loot_seed(ref) ^ s_anew);
    u32 lv = osk_zone_level_form(zone, level ? level : osk_loot_level());
    OskLootPerson who;
    memset(&who, 0, sizeof who);
    const int known = kind == OSK_CONT_KIND_CORPSE && s_person_fn && s_person_fn(ref, base, &who);
    if (known && !level && who.level) lv = who.level; /* as it was met at */
    s_outfit = kind == OSK_CONT_KIND_CORPSE && s_outfit_fn ? s_outfit_fn(ref) : 0;
    if (known && who.inventory) who.level = lv, resolve_person(&who, seed, inv);
    else if (kind == OSK_CONT_KIND_CORPSE) osk_loot_resolve_npc(base, seed, lv, inv);
    else if (kind == OSK_CONT_KIND_CONTAINER) osk_loot_resolve_container(base, seed, lv, inv);
    s_outfit = 0;
    inv_merchant_end(inv);
    if (s_extra) s_extra(ref, inv, &seed);
    return lv;
}
void osk_loot_peek(u32 ref, u32 base, u32 kind, OskInventory *out) {
    osk_inv_clear(out);
    if (!find(ref)) roll(ref, base, kind, 0, 0, out);
}
OskInventory *osk_loot_open_level(u32 ref, u32 base, u32 kind, u32 level) { return osk_loot_open_zone(ref, base, kind, level, 0); }
OskInventory *osk_loot_open_zone(u32 ref, u32 base, u32 kind, u32 level, u32 zone) {
    ContSlot *s = find(ref);
    if (!s) {
        s = new_slot(CONT_START);
        if (!s) return NULL; /* (does not happen: containers are given up for it) */
        slot_ref(s, ref);
        s->base = base;
        s->kind = (u8)kind, s->robbed = 0;
        s->safe = safe_cont(base, kind);
        s->zone = zone;
        s->level = roll(ref, base, kind, level, zone, &s->inv);
        s->inv.revision = 1;
        if (s->off + s->inv.cap == C.top && s->inv.n + 4u < s->inv.cap) { /* a few spare ones stay */
            s->inv.cap = (u16)(s->inv.n + 4u);
            C.top = s->off + s->inv.cap;
        }
    }
    s->lru = ++C.clock;
    return &s->inv;
}
OskInventory *osk_loot_open(u32 ref, u32 base, u32 kind) {
    return osk_loot_open_level(ref, base, kind, 0);
}

int osk_loot_origin(u32 ref, u32 *level, u32 *zone) {
    const ContSlot *s = ref ? find(ref) : NULL;
    if (level) *level = s ? s->level : 0;
    if (zone) *zone = s ? s->zone : 0;
    return s != NULL;
}
void osk_loot_forget(u32 ref) {
    ContSlot *s = ref ? find(ref) : NULL;
    if (s) free_slot(s);
    osk_witems_fallen_gone(ref);
}

int osk_loot_changed(u32 ref) {
    const ContSlot *s = ref ? find(ref) : NULL;
    return s && s->kind == OSK_CONT_KIND_CONTAINER && s->modified;
}
/* TESObjectREFR::ResetInventory: a container that fills up again is rolled anew, for the level the player has come with. */
void osk_loot_refill(u32 ref) {
    static u32 times;
    ContSlot *s = ref ? find(ref) : NULL;
    if (!s || s->kind != OSK_CONT_KIND_CONTAINER || s->safe) return;
    const u32 base = s->base, zone = s->zone;
    free_slot(s);
    s_anew = ++times * 0x9E3779B1u ^ osk_loot_level() * 7919u;
    osk_loot_open_zone(ref, base, OSK_CONT_KIND_CONTAINER, 0, zone);
    s_anew = 0;
    osk_loot_touch(ref);
}

void osk_loot_touch(u32 ref) {
    ContSlot *s = find(ref);
    if (s) s->modified = 1, inv_fallen_sync(ref, &s->inv);
}

void osk_loot_give(u32 ref, u32 form, s32 n, int dead) {
    ContSlot *s = ref ? find(ref) : NULL;
    for (u32 i = 0; s && s->kind == OSK_CONT_KIND_CORPSE && i < s->inv.n; i++)
        if (osk_item_base(s->inv.s[i].form) == osk_item_base(form) && (!dead || s->inv.s[i].count <= n)) /* (a body that has one on already keeps it on) */
            s->inv.s[i].flags |= dead ? OSK_INVF_LAID : OSK_INVF_GIVEN;
}
int osk_loot_laid(u32 ref, u32 form) {
    const ContSlot *s = ref ? find(ref) : NULL;
    for (u32 i = 0; s && i < s->inv.n; i++)
        if (osk_item_base(s->inv.s[i].form) == form && s->inv.s[i].flags & OSK_INVF_LAID && !(s->inv.s[i].flags & OSK_INVF_GIVEN)) return 1;
    return 0;
}
u32 osk_loot_given(u32 ref, u32 *form, u32 cap) {
    const ContSlot *s = ref ? find(ref) : NULL;
    u32 n = 0;
    for (u32 i = 0; s && s->kind == OSK_CONT_KIND_CORPSE && i < s->inv.n && n < cap; i++)
        if (s->inv.s[i].flags & OSK_INVF_GIVEN && s->inv.s[i].count > 0) form[n++] = osk_item_base(s->inv.s[i].form);
    return n;
}

u32 osk_loot_outfit(u32 ref, u32 *form, u32 cap) {
    const ContSlot *s = ref ? find(ref) : NULL;
    OskLootPerson who;
    memset(&who, 0, sizeof who);
    if (!s || s->kind != OSK_CONT_KIND_CORPSE || !cap) return 0;
    const int known = s_person_fn && s_person_fn(ref, s->base, &who);
    u32 all[64], from = 0, n = 0;
    const u32 got = inv_roll_person(known && who.inventory ? who.inventory : s->base, ref, s->level, all, OSK_ARRAY_COUNT(all), &from);
    for (u32 i = from; i < got && n < cap; i++) form[n++] = all[i];
    return n;
}

void osk_loot_rob(u32 ref) {
    ContSlot *s = ref ? find(ref) : NULL;
    if (s && s->kind == OSK_CONT_KIND_CORPSE) s->robbed = 1, osk_loot_touch(ref);
}
int osk_loot_robbed(u32 ref) {
    const ContSlot *s = ref ? find(ref) : NULL;
    return s && s->kind == OSK_CONT_KIND_CORPSE ? s->robbed ? 2 : s->modified : 0;
}
int osk_loot_has(u32 ref, u32 form) {
    const ContSlot *s = ref ? find(ref) : NULL;
    for (u32 i = 0; s && i < s->inv.n; i++) if (osk_item_base(s->inv.s[i].form) == form && s->inv.s[i].count > 0) return 1;
    return !s;
}

u32 osk_loot_stored(void) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_CONT_MAX; i++) n += C.s[i].used && C.s[i].modified;
    return n;
}

/* v1: magic, version, containers; each {ref, base, kind, stacks} + the stacks.
 * v2: each {ref, base, kind, stacks, level, zone, extras} + the stacks + their extra data; then the merchants. */
u32 osk_loot_unlist(void) {
    u32 n = inv_unlist(osk_inv_player());
    for (u32 i = 0; i < OSK_CONT_MAX; i++)
        if (C.s[i].used) n += inv_unlist(&C.s[i].inv);
    return n + inv_drops_unlist();
}

u32 osk_loot_drop_hidden(void) {
    u32 n = inv_drop_hidden(osk_inv_player());
    for (u32 i = 0; i < OSK_CONT_MAX; i++)
        if (C.s[i].used) n += inv_drop_hidden(&C.s[i].inv);
    return n;
}

#define KIND_ROBBED 0x100u /* with the kind, in a save */
#define LOOT_MAGIC OSK_FOURCC('O', 'S', 'L', 'T')
u32 osk_loot_save(void *dst, u32 cap) {
    u8 *p = (u8 *)dst, *end = p + cap;
    const u32 head[3] = {LOOT_MAGIC, 2, osk_loot_stored()};
    if (cap < sizeof head) return 0;
    INV_PUT(p, head);
    for (u32 i = 0; i < OSK_CONT_MAX; i++) {
        const ContSlot *s = &C.s[i];
        if (!s->used || !s->modified) continue;
        const u32 n = s->inv.n, nx = inv_xd_save(s->inv.s, n, NULL);
        const u32 h[7] = {s->ref, s->base, s->kind | (s->robbed ? KIND_ROBBED : 0u), n, s->level, s->zone, nx};
        if ((size_t)(end - p) < sizeof h + n * sizeof(OskInvStack) + nx * INV_XD_SAVED) return 0;
        INV_PUT(p, h);
        inv_stacks_put(p, s->inv.s, n);
        p += n * sizeof(OskInvStack);
        p += inv_xd_save(s->inv.s, n, p) * INV_XD_SAVED;
    }
    if ((size_t)(end - p) < inv_merchant_save(NULL)) return 0;
    p += inv_merchant_save(p);
    return (u32)(p - (u8 *)dst);
}

OskResult osk_loot_load(const void *src, u32 size) {
    const u8 *p = (const u8 *)src, *end = p + size;
    u32 head[3];
    if (size < sizeof head) return OSK_ERR_FORMAT;
    INV_GET(p, head);
    const u32 ver = head[1], n = head[2], hs = ver == 1 ? 16u : 28u;
    if (head[0] != LOOT_MAGIC || (ver != 1 && ver != 2) || n > OSK_CONT_MAX) return OSK_ERR_FORMAT;
    /* validate first, then apply */
    const u8 *q = p;
    for (u32 i = 0, all = 0; i < n; i++) {
        u32 h[7] = {0};
        if ((size_t)(end - q) < hs) return OSK_ERR_FORMAT;
        memcpy(h, q, hs);
        if (h[3] > OSK_CONT_STACKS || h[6] > h[3] || (size_t)(end - q) < hs + h[3] * sizeof(OskInvStack) + h[6] * INV_XD_SAVED ||
            (all += h[3]) > CONT_POOL)
            return OSK_ERR_FORMAT;
        q += hs + h[3] * sizeof(OskInvStack) + h[6] * INV_XD_SAVED;
    }
    inv_merchant_reset();
    if (ver == 2 && !inv_merchant_load(q, (u32)(end - q))) return OSK_ERR_FORMAT;
    inv_loot_reset();
    for (u32 i = 0; i < n; i++) {
        u32 h[7] = {0};
        memcpy(h, p, hs);
        p += hs;
        ContSlot *s = new_slot(h[3]);
        if (!s) return OSK_ERR_FORMAT; /* (they were counted) */
        slot_ref(s, h[0]);
        s->base = h[1], s->kind = (u8)h[2], s->level = h[4], s->zone = h[5];
        s->robbed = (h[2] & KIND_ROBBED) != 0;
        s->safe = safe_cont(h[1], s->kind);
        s->modified = 1;
        memcpy(s->inv.s, p, h[3] * sizeof(OskInvStack));
        p += h[3] * sizeof(OskInvStack);
        s->inv.n = (u16)h[3];
        for (u32 k = 0; k < h[3]; k++) {
            inv_set_xid(&s->inv.s[k], 0);
            if (s->inv.s[k].count <= 0) s->inv.s[k].count = 1;
        }
        inv_xd_load(s->inv.s, h[3], p, h[6]);
        p += h[6] * INV_XD_SAVED;
        s->lru = ++C.clock;
    }
    return OSK_OK;
}
