/* Item database over the records tables (see inventory.h). Agent I1. */
#include "inventory/inventory.h"
#include "inventory/inv_internal.h"
#include "game/num.h"

#include <osk/actors.h>
#include <osk/records.h>
#include <osk/records_magic.h>
#include <osk/records_quest.h>

#include <stdio.h>
#include <string.h>

#include "asset/pak.h"
#include "core/log.h"
#include "game/rec_lookup.h"

#include "not_playable.inc.h"

enum { T_WEAP, T_ARMO, T_AMMO, T_MISC, T_KEYM, T_BOOK, T_ALCH, T_INGR, T_SLGM, T_CONT, T_LVLI, T_OTFT, T_NPC, T_STRP,
       T_ARMA, T_ASTR, T_LIGH, T_SCRL, T_ENCH, T_MGEF, T_GLOB, T_COUNT };
static const char kTab[T_COUNT][5] = {"WEAP", "ARMO", "AMMO", "MISC", "KEYM", "BOOK", "ALCH", "INGR", "SLGM",
                                      "CONT", "LVLI", "OTFT", "NPC_", "STRP", "ARMA", "ASTR", "LIGH", "SCRL",
                                      "ENCH", "MGEF", "GLOB"};

#define CACHE_N 512u /* power of two */

typedef struct CacheEnt {
    u32 form;    /* 0 = empty */
    u8 known, used, tagged, pad;
    OskItemInfo info;
} CacheEnt;

#define ITEM_BLOOM_BITS 131072u /* 16 KB, 2-hash Bloom filter for the 11 item tables -> O(1) miss rejection */
#define ITEM_BLOOM_MASK (ITEM_BLOOM_BITS - 1u)
#define CONT_BLOOM_BITS 16384u  /* 2 KB, 2-hash Bloom filter for T_CONT */
#define CONT_BLOOM_MASK (CONT_BLOOM_BITS - 1u)

static inline void bloom_set(u32 *bits, u32 mask, u32 key) {
    u32 h1 = key * 2654435761u;
    u32 h2 = (key ^ (key >> 16)) * 2246822519u;
    u32 b1 = (h1 >> 15) & mask, b2 = (h2 >> 15) & mask;
    bits[b1 >> 5] |= 1u << (b1 & 31u);
    bits[b2 >> 5] |= 1u << (b2 & 31u);
}

static inline int bloom_has(const u32 *bits, u32 mask, u32 key) {
    u32 h1 = key * 2654435761u;
    u32 h2 = (key ^ (key >> 16)) * 2246822519u;
    u32 b1 = (h1 >> 15) & mask, b2 = (h2 >> 15) & mask;
    return ((bits[b1 >> 5] >> (b1 & 31u)) & (bits[b2 >> 5] >> (b2 & 31u)) & 1u) != 0;
}

static struct {
    int init;
    OskRecLookup t[T_COUNT];
    CacheEnt cache[CACHE_N];
    u32 hand;
    OskItemDbStats st;
    struct { u32 npc; char name[OSK_NAME_LEN]; } npc_name[8]; /* the last asked for */
    u32 npc_name_next;
    u32 item_bloom[ITEM_BLOOM_BITS / 32u];
    u32 cont_bloom[CONT_BLOOM_BITS / 32u];
} D;
static const OskRecNpcLook *(*s_look_fn)(u32 npc);

static u32 fcc(const char *s) { return OSK_FOURCC(s[0], s[1], s[2], s[3]); }

OskResult osk_items_init(void) {
    if (D.init) return OSK_OK;
    memset(&D, 0, sizeof D);
    u32 missing = 0;
    char miss[T_COUNT * 5 + 1];
    miss[0] = 0;
    for (int i = 0; i < T_COUNT; i++) {
        if (osk_rec_lookup_open(&D.t[i], fcc(kTab[i]))) {
            D.st.tables++;
            D.st.key_bytes += D.t[i].keys ? D.t[i].hdr.count * 4u : 0u;
        } else {
            size_t n = strlen(miss);
            snprintf(miss + n, sizeof miss - n, " %.4s", kTab[i]);
            missing++;
        }
    }
    static const int k_item_tabs[] = {T_WEAP, T_ARMO, T_MISC, T_ALCH, T_INGR, T_BOOK, T_AMMO, T_KEYM, T_SLGM, T_LIGH, T_SCRL};
    for (u32 ti = 0; ti < OSK_ARRAY_COUNT(k_item_tabs); ti++) {
        const OskRecLookup *tb = &D.t[k_item_tabs[ti]];
        if (!tb->ok || !tb->keys) continue;
        for (u32 k = 0; k < tb->hdr.count; k++) bloom_set(D.item_bloom, ITEM_BLOOM_MASK, tb->keys[k]);
    }
    if (D.t[T_CONT].ok && D.t[T_CONT].keys) {
        for (u32 k = 0; k < D.t[T_CONT].hdr.count; k++) bloom_set(D.cont_bloom, CONT_BLOOM_MASK, D.t[T_CONT].keys[k]);
    }
    D.init = 1;
    if (missing) OSK_LOGW("items: %u of %d record tables missing:%s (reduced item data)", missing, T_COUNT, miss);
    OSK_LOGI("items: %u tables, %u KB key columns, cache %u entries (%u KB)", D.st.tables, D.st.key_bytes >> 10, CACHE_N,
             (unsigned)(sizeof D.cache >> 10));
    return OSK_OK;
}

void osk_items_shutdown(void) {
    if (!D.init) return;
    for (int i = 0; i < T_COUNT; i++) osk_rec_lookup_close(&D.t[i]);
    inv_items_forget();
    memset(&D, 0, sizeof D);
}

void osk_items_stats(OskItemDbStats *out) { *out = D.st; }

int inv_tab_has(int tab, u32 key) {
    const OskRecLookup *t = &D.t[tab];
    if (!t->ok || !t->keys) return 0;
    u32 lo = 0, hi = t->hdr.count;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if (t->keys[mid] < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < t->hdr.count && t->keys[lo] == key;
}

const OskRecLookup *inv_tab(int which) {
    switch (which) {
    case INV_TAB_CONT: return &D.t[T_CONT];
    case INV_TAB_LVLI: return &D.t[T_LVLI];
    case INV_TAB_OTFT: return &D.t[T_OTFT];
    case INV_TAB_NPC: return &D.t[T_NPC];
    case INV_TAB_ENCH: return &D.t[T_ENCH];
    case INV_TAB_MGEF: return &D.t[T_MGEF];
    case INV_TAB_SLGM: return &D.t[T_SLGM];
    case INV_TAB_GLOB: return &D.t[T_GLOB];
    case INV_TAB_WEAP: return &D.t[T_WEAP];
    case INV_TAB_ARMO: return &D.t[T_ARMO];
    case INV_TAB_ARMA: return &D.t[T_ARMA];
    default: return NULL;
    }
}

u8 osk_items_kind(u32 form) {
    const OskMadeItem *made = osk_item_made(form);
    if (made) return made->kind ? made->kind : osk_items_kind(made->base);
    if (!form) return OSK_ITEM_NONE;
    if (form == OSK_FORM_GOLD) return OSK_ITEM_GOLD;
    if (!D.init || !bloom_has(D.item_bloom, ITEM_BLOOM_MASK, form)) return OSK_ITEM_NONE;
    if (inv_tab_has(T_WEAP, form)) return OSK_ITEM_WEAPON;
    if (inv_tab_has(T_ARMO, form)) return OSK_ITEM_ARMOR;
    if (inv_tab_has(T_MISC, form)) return OSK_ITEM_MISC;
    if (inv_tab_has(T_ALCH, form)) {
        /* food / poison flags need the row. T-P3: the row alone (resident table, no IO), not osk_items_get: its name
         * (STRP, a ~3 ms card read) and effect lists are not needed here, and cell setup asks for every ALCH ref */
        OskRecAlch al;
        if (!osk_rec_lookup_row(&D.t[T_ALCH], form, &al, sizeof al)) return OSK_ITEM_MISC;
        return (al.flags & 0x20000u) ? OSK_ITEM_POISON : (al.flags & 0x2u) ? OSK_ITEM_FOOD : OSK_ITEM_POTION;
    }
    if (inv_tab_has(T_INGR, form)) return OSK_ITEM_INGREDIENT;
    if (inv_tab_has(T_BOOK, form)) return OSK_ITEM_BOOK;
    if (inv_tab_has(T_AMMO, form)) return OSK_ITEM_AMMO;
    if (inv_tab_has(T_KEYM, form)) return OSK_ITEM_KEY;
    if (inv_tab_has(T_SLGM, form)) return OSK_ITEM_SOULGEM;
    if (inv_tab_has(T_LIGH, form)) {
        OskRecLigh lg;
        if (osk_rec_lookup_row(&D.t[T_LIGH], form, &lg, sizeof lg) && (lg.flags & 0x2u)) return OSK_ITEM_LIGHT;
    }
    if (inv_tab_has(T_SCRL, form)) return OSK_ITEM_SCROLL;
    return OSK_ITEM_NONE;
}

int osk_items_is_container(u32 f) { return f && D.init && bloom_has(D.cont_bloom, CONT_BLOOM_MASK, f) && inv_tab_has(T_CONT, f); }
int osk_items_is_npc(u32 f) { return f && inv_tab_has(T_NPC, f); }
int osk_items_is_list(u32 f) { return inv_is_lvli(f); }
int inv_is_lvli(u32 f) { return f && inv_tab_has(T_LVLI, f); }

static void str_of(int pool, u32 off, char *out, u32 cap) {
    out[0] = 0;
    if (off && D.t[pool].ok) osk_rec_lookup_str(&D.t[pool], off, out, cap);
}

static void fill_common(OskItemInfo *o, const OskRecItem *it) {
    str_of(T_STRP, it->name, o->name, sizeof o->name);
    o->weight = it->weight;
    o->value = o->base_value = it->value;
    o->model_key = it->model_key;
}

static void fill_effects(OskItemInfo *o, int tab, OskRecList l) {
    u32 e[OSK_ITEM_EFFECTS * 4];
    u32 n = osk_rec_lookup_list(&D.t[tab], l, 4, e, OSK_ITEM_EFFECTS);
    D.st.row_reads += n ? 1 : 0;
    for (u32 i = 0; i < n; i++) {
        o->effects[i].mgef = e[i * 4];
        memcpy(&o->effects[i].magnitude, &e[i * 4 + 1], 4);
        o->effects[i].duration = e[i * 4 + 3];
    }
    o->effect_count = (u8)n;
}

static void value_ench(OskItemInfo *o, u32 charge) { /* what the enchantment in its record is worth */
    if (!o->enchantment || o->base_value <= 0) return;
    o->ench_value = osk_ench_value_added(o->kind == OSK_ITEM_ARMOR, (f32)charge, osk_ench_cost(o->enchantment));
    o->value = o->base_value + o->ench_value;
}
static int in_list(const u32 *l, u32 n, u32 form) {
    u32 a = 0;
    for (u32 b = n; a < b;) {
        const u32 m = (a + b) / 2;
        if (l[m] < form) a = m + 1;
        else b = m;
    }
    return a < n && l[a] == form;
}
/* ---- Survival Mode (docs/survival/README.md): arrows, bolts and lockpicks weigh something only while it is on, and clothes keep one warm. */
static int s_survival;
#define SURVIVAL_LIGHT_WEIGHT 0.1f /* what every one of them weighs in the Special Edition's records */
#define FORM_LOCKPICK 0xAu
#define FORM_BOUND_ARROW 0x10b0a7u
/* Reads a form's row into o. Returns 1 when found. */
static int load_info(u32 form, OskItemInfo *o) {
    memset(o, 0, sizeof *o);
    o->form = form;
    o->playable = 1;
    union {
        OskRecWeap w;
        OskRecArmo a;
        OskRecAmmo am;
        OskRecItem m;
        OskRecMisc ms;
        OskRecBook b;
        OskRecAlch al;
        OskRecIngr in;
        OskRecSlgm sg;
    } u;
    D.st.row_reads++;
    if (inv_tab_has(T_WEAP, form) && osk_rec_lookup_row(&D.t[T_WEAP], form, &u.w, sizeof u.w)) {
        fill_common(o, &u.w.item);
        o->fourcc = fcc("WEAP"), o->kind = OSK_ITEM_WEAPON;
        o->playable = !(u.w.flags & 0x80u);
        o->damage = (f32)u.w.damage, o->reach = u.w.reach, o->speed = u.w.speed, o->anim_type = u.w.anim_type;
        o->enchantment = u.w.enchantment;
        value_ench(o, u.w.enchantment ? inv_weapon_eamt(form) : 0u);
        return 1;
    }
    if (inv_tab_has(T_ARMO, form) && osk_rec_lookup_row(&D.t[T_ARMO], form, &u.a, sizeof u.a)) {
        fill_common(o, &u.a.item);
        o->fourcc = fcc("ARMO"), o->kind = OSK_ITEM_ARMOR;
        o->playable = !(u.a.flags & OSK_RARMO_NOT_PLAYABLE) && !in_list(kNotPlayable, OSK_ARRAY_COUNT(kNotPlayable), form);
        o->armor_rating = osk_armo_rating(&u.a), o->biped = u.a.biped_flags, o->armor_type = u.a.armor_type;
        o->enchantment = u.a.enchantment;
        u32 addon = 0;
        if (u.a.addons.count && osk_rec_lookup_list(&D.t[T_ARMO], u.a.addons, 1, &addon, 1)) o->addon = addon;
        value_ench(o, 0);
        return 1;
    }
    const int misc = inv_tab_has(T_MISC, form) && osk_rec_lookup_row(&D.t[T_MISC], form, &u.ms, sizeof u.ms);
    if (misc || form == OSK_FORM_GOLD) {
        if (misc) fill_common(o, &u.ms.item); /* issue #29: gold's row was filled in without being read */
        if (misc) o->flags = u.ms.flags, o->playable = !(u.ms.flags & OSK_RMISC_NOT_PLAYABLE);
        if (form == OSK_FORM_GOLD && !o->name[0]) snprintf(o->name, sizeof o->name, "Gold"), o->value = 1;
        o->fourcc = fcc("MISC"), o->kind = form == OSK_FORM_GOLD ? OSK_ITEM_GOLD : OSK_ITEM_MISC;
        if (form == OSK_FORM_GOLD) o->weight = 0.f;
        if (form == FORM_LOCKPICK) o->weight = s_survival ? SURVIVAL_LIGHT_WEIGHT : 0.f;
        return 1;
    }
    if (inv_tab_has(T_ALCH, form) && osk_rec_lookup_row(&D.t[T_ALCH], form, &u.al, sizeof u.al)) {
        fill_common(o, &u.al.item);
        o->fourcc = fcc("ALCH"), o->flags = u.al.flags;
        o->kind = (u.al.flags & 0x20000u) ? OSK_ITEM_POISON : (u.al.flags & 0x2u) ? OSK_ITEM_FOOD : OSK_ITEM_POTION;
        fill_effects(o, T_ALCH, u.al.effects);
        return 1;
    }
    if (inv_tab_has(T_INGR, form) && osk_rec_lookup_row(&D.t[T_INGR], form, &u.in, sizeof u.in)) {
        fill_common(o, &u.in.item);
        o->fourcc = fcc("INGR"), o->kind = OSK_ITEM_INGREDIENT, o->flags = u.in.flags;
        fill_effects(o, T_INGR, u.in.effects);
        return 1;
    }
    if (inv_tab_has(T_BOOK, form) && osk_rec_lookup_row(&D.t[T_BOOK], form, &u.b, sizeof u.b)) {
        fill_common(o, &u.b.item);
        o->fourcc = fcc("BOOK"), o->kind = OSK_ITEM_BOOK, o->flags = u.b.flags;
        return 1;
    }
    if (inv_tab_has(T_AMMO, form) && osk_rec_lookup_row(&D.t[T_AMMO], form, &u.am, sizeof u.am)) {
        fill_common(o, &u.am.item);
        o->fourcc = fcc("AMMO"), o->kind = OSK_ITEM_AMMO, o->damage = u.am.damage, o->flags = u.am.flags;
        o->playable = !(u.am.flags & 0x2u);
        o->weight = s_survival && form != FORM_BOUND_ARROW ? SURVIVAL_LIGHT_WEIGHT : 0.f;
        return 1;
    }
    if (inv_tab_has(T_KEYM, form) && osk_rec_lookup_row(&D.t[T_KEYM], form, &u.m, sizeof u.m)) {
        fill_common(o, &u.m);
        o->fourcc = fcc("KEYM"), o->kind = OSK_ITEM_KEY;
        return 1;
    }
    if (inv_tab_has(T_SLGM, form) && osk_rec_lookup_row(&D.t[T_SLGM], form, &u.sg, sizeof u.sg)) {
        fill_common(o, &u.sg.item);
        o->fourcc = fcc("SLGM"), o->kind = OSK_ITEM_SOULGEM;
        return 1;
    }
    if (inv_tab_has(T_LIGH, form)) {
        OskRecLigh lg;
        if (osk_rec_lookup_row(&D.t[T_LIGH], form, &lg, sizeof lg) && (lg.flags & 0x2u)) {
            str_of(T_STRP, lg.name, o->name, sizeof o->name);
            o->fourcc = fcc("LIGH"), o->kind = OSK_ITEM_LIGHT;
            o->model_key = lg.model_key;
            o->weight = 0.5f;
            o->value = 2;
            o->flags = lg.flags;
            return 1;
        }
    }
    OskRecScrl scrl;
    if (inv_tab_has(T_SCRL, form) && osk_rec_lookup_row(&D.t[T_SCRL], form, &scrl, sizeof scrl)) {
        fill_common(o, &scrl.item);
        o->fourcc = fcc("SCRL"), o->kind = OSK_ITEM_SCROLL;
        o->anim_type = scrl.equip_type == OSK_EQUP_BOTH_HANDS;
        return 1;
    }
    D.st.row_reads--;
    o->kind = OSK_ITEM_MISC;
    return 0;
}

/* What each thing weighs. The whole bag is weighed several times a frame, and a full one holds twice as many sorts as D.cache
 * has room for: each of them was read from its record again and again (1.8 times a whole new game's frame for 1000 sorts). */
#define WEIGHT_N 2048u
static struct { u32 form; f32 weight; u8 kind; s8 armor_type; } s_weight[WEIGHT_N];
void inv_items_forget(void) {
    memset(D.cache, 0, sizeof D.cache);
    memset(s_weight, 0, sizeof s_weight);
}
f32 osk_items_weight(u32 form, u32 *kind, s32 *armor_type) {
    const u32 base = osk_item_base(form), first = (base * 2654435761u) >> 21; /* 11 bits: WEIGHT_N */
    u32 h = first;
    for (u32 p = 0; p < 16u && s_weight[h].form && s_weight[h].form != base; p++) h = (h + 1u) & (WEIGHT_N - 1u);
    if (s_weight[h].form && s_weight[h].form != base) h = first; /* no room near: the first one goes */
    if (s_weight[h].form != base || !base) {
        OskItemInfo it;
        osk_items_get_plain(base, &it);
        s_weight[h].weight = it.weight, s_weight[h].kind = (u8)it.kind, s_weight[h].armor_type = (s8)it.armor_type;
        s_weight[h].form = D.init ? base : 0;
    }
    if (kind) *kind = s_weight[h].kind;
    if (armor_type) *armor_type = s_weight[h].armor_type;
    return s_weight[h].weight;
}
/* "Letter from <Alias=Enemy>": whoever knows the quests fills the name in. That goes through the aliases of every quest (13 ms on
 * the Vita), and what the player carries is asked for several times a frame: a name is kept as long as `gen` stays the same. */
#define SAID_N 32u
static void (*s_name_fn)(u32 form, char *name, u32 cap);
static u32 (*s_name_gen)(void);
static struct { u32 form, gen; char name[OSK_NAME_LEN]; } s_said[SAID_N];
static u32 s_said_next, s_names_made;
static int s_no_name;
void osk_items_set_name_fn(void (*fn)(u32 form, char *name, u32 cap), u32 (*gen)(void)) {
    s_name_fn = fn, s_name_gen = gen;
    memset(s_said, 0, sizeof s_said);
}
u32 osk_items_names_made(void) { return s_names_made; }
static void named(OskItemInfo *out, int tagged) {
    if (!tagged || !s_name_fn || s_no_name) return;
    const u32 gen = s_name_gen ? s_name_gen() : 0;
    u32 at = SAID_N;
    for (u32 i = 0; i < SAID_N && at == SAID_N; i++)
        if (s_said[i].form == out->form) at = i;
    if (at < SAID_N && s_name_gen && s_said[at].gen == gen) {
        memcpy(out->name, s_said[at].name, sizeof out->name);
        return;
    }
    if (at == SAID_N) at = s_said_next++ % SAID_N;
    s_name_fn(out->form, out->name, sizeof out->name), s_names_made++;
    s_said[at].form = out->form, s_said[at].gen = gen;
    memcpy(s_said[at].name, out->name, sizeof out->name);
}
/* All but the name a quest gives it. */
int osk_items_get_plain(u32 form, OskItemInfo *out) {
    s_no_name++;
    const int known = osk_items_get(form, out);
    s_no_name--;
    return known;
}
int osk_items_get(u32 form, OskItemInfo *out) {
    const OskMadeItem *made = osk_item_made(form);
    if (made) {
        const int known = osk_items_get(made->base, out);
        out->form = form;
        inv_made_info(made, out);
        return known;
    }
    u32 h = (form * 2654435761u) >> 23; /* 9 bits */
    for (u32 p = 0; p < 8; p++) {
        CacheEnt *c = &D.cache[(h + p) & (CACHE_N - 1)];
        if (c->form == form && form) {
            c->used = 1;
            D.st.cache_hits++;
            *out = c->info;
            named(out, c->tagged);
            return c->known;
        }
    }
    D.st.cache_misses++;
    int known = D.init ? load_info(form, out) : (memset(out, 0, sizeof *out), out->form = form, out->kind = OSK_ITEM_MISC, 0);
    if (form == OSK_FORM_GOLD && !known) {
        snprintf(out->name, sizeof out->name, "Gold");
        out->kind = OSK_ITEM_GOLD, out->value = 1, known = 1;
    }
    if (known && !out->name[0] && form != OSK_FORM_GOLD) out->playable = 0; /* unnamed rows: skins, non-playable */
    if (!out->name[0]) snprintf(out->name, sizeof out->name, "%08X", (unsigned)form);
    /* insert: free slot in the probe window, else clock eviction within it */
    CacheEnt *victim = NULL;
    for (u32 p = 0; p < 8 && !victim; p++) {
        CacheEnt *c = &D.cache[(h + p) & (CACHE_N - 1)];
        if (!c->form) victim = c;
    }
    for (u32 spin = 0; !victim && spin < 16; spin++) {
        CacheEnt *c = &D.cache[(h + (D.hand++ & 7u)) & (CACHE_N - 1)];
        if (c->used) c->used = 0;
        else victim = c;
    }
    if (!victim) victim = &D.cache[h & (CACHE_N - 1)];
    victim->form = form;
    victim->known = (u8)known;
    victim->used = 1;
    victim->info = *out;
    victim->tagged = strchr(out->name, '<') != NULL;
    named(out, victim->tagged);
    return known;
}

int osk_item_shown(u32 form) {
    OskItemInfo it;
    return !osk_items_get(form, &it) || it.playable;
}

u32 osk_items_keywords(u32 form, u32 *out, u32 cap) {
    static const u8 tabs[] = {T_WEAP, T_ARMO, T_MISC, T_ALCH, T_INGR, T_BOOK, T_AMMO, T_KEYM, T_SLGM, T_SCRL};
    form = osk_item_base(form);
    for (u32 i = 0; form && i < sizeof tabs; i++) {
        OskRecItem it; /* every item row starts with it */
        if (!inv_tab_has(tabs[i], form)) continue;
        return osk_rec_lookup_row(&D.t[tabs[i]], form, &it, sizeof it) ? osk_rec_lookup_list(&D.t[tabs[i]], it.keywords, 1, out, cap) : 0;
    }
    return 0;
}

void osk_items_set_survival(int on) {
    if (s_survival == (on != 0)) return;
    s_survival = on != 0;
    memset(D.cache, 0, sizeof D.cache); /* (the weights in them) */
    memset(s_weight, 0, sizeof s_weight);
}
int osk_items_survival(void) { return s_survival; }
/* 0x41e180 of SkyrimSE.exe: a piece counts for each part of the body its keywords name; one table for what is called warm,
 * one for what is called cold, one for all the rest. */
f32 osk_item_warmth(u32 form) {
    enum { KW_COLD = 0x01002ED8, KW_WARM = 0x01002ED9, KW_JEWELRY = 0x0006BBE9 };
    static const u32 k_part[4][2] = {{0x0006C0EC, 0x000A8657}, {0x0006C0EE, 0x0010CD11}, {0x0006C0EF, 0x0010CD13}, {0x0006C0ED, 0x0010CD12}};
    static const f32 k_warmth[3][4] = {{27.f, 18.f, 13.f, 13.f}, {54.f, 29.f, 24.f, 24.f}, {17.f, 8.f, 7.f, 7.f}}; /* body, head, hands, feet */
    u32 kw[64], n = osk_items_keywords(form, kw, 32);
    OskRecArmo a;
    const u32 base = osk_item_base(form);
    if (!inv_tab_has(T_ARMO, base) || !osk_rec_lookup_row(&D.t[T_ARMO], base, &a, sizeof a)) return 0.f;
    if (a.template_form && a.template_form != base) n += osk_items_keywords(a.template_form, kw + n, 32);
    u32 kind = 0, parts = 0;
    for (u32 i = 0; i < n; i++) {
        if (kw[i] == KW_JEWELRY) return 0.f;
        if (kw[i] == KW_COLD) kind = 2; /* (the last one counts) */
        else if (kw[i] == KW_WARM) kind = 1;
        for (u32 p = 0; p < 4; p++) if (kw[i] == k_part[p][0] || kw[i] == k_part[p][1]) parts |= 1u << p;
    }
    f32 w = 0.f;
    for (u32 p = 0; p < 4; p++) if (parts >> p & 1u) w += k_warmth[kind][p];
    return w;
}

int osk_items_container_info(u32 cont, char *name, u32 cap, u32 *flags) {
    OskRecCont c;
    if (name && cap) name[0] = 0;
    if (!inv_tab_has(T_CONT, cont) || !osk_rec_lookup_row(&D.t[T_CONT], cont, &c, sizeof c)) return 0;
    if (name) str_of(T_STRP, c.name, name, cap);
    if (flags) *flags = c.flags;
    return 1;
}

void osk_items_set_npc_look_fn(const OskRecNpcLook *(*fn)(u32 npc)) {
    s_look_fn = fn;
    memset(D.npc_name, 0, sizeof D.npc_name);
}
/* The first name on the way up the NPC_ templates. A levelled list ends it: no NPC_ row. */
static int template_name(u32 npc, char *name, u32 cap) {
    OskRecNpc n;
    for (int d = 0; d < 8 && npc; d++, npc = n.template_form) {
        if (!inv_tab_has(T_NPC, npc) || !osk_rec_lookup_row(&D.t[T_NPC], npc, &n, sizeof n)) return 0;
        str_of(T_STRP, n.name, name, cap);
        if (name[0]) return 1;
    }
    return 0;
}
int osk_items_npc_name(u32 npc, char *name, u32 cap) {
    name[0] = 0;
    if (!npc || !cap) return 0;
    /* asked for every frame somebody's body is looked at: not a read of the card each time */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.npc_name); i++)
        if (D.npc_name[i].npc == npc) { snprintf(name, cap, "%s", D.npc_name[i].name); return name[0] != 0; }
    if (!inv_tab_has(T_NPC, npc)) return 0;
    char full[sizeof D.npc_name[0].name] = "";
    if (!template_name(npc, full, sizeof full)) {
        const OskRecNpcLook *l = s_look_fn ? s_look_fn(npc) : NULL;
        if (l) str_of(T_ASTR, l->name, full, sizeof full);
        if (l && !full[0] && l->traits_npc != npc) template_name(l->traits_npc, full, sizeof full);
    }
    D.npc_name[D.npc_name_next].npc = npc;
    memcpy(D.npc_name[D.npc_name_next].name, full, sizeof full);
    D.npc_name_next = (D.npc_name_next + 1) % OSK_ARRAY_COUNT(D.npc_name);
    snprintf(name, cap, "%s", full);
    return name[0] != 0;
}

/* What one of that race and sex has on with this piece: a model for every addon made for the race, as Skyrim has it (a hooded
 * robe is a robe and a hood; beasts have gauntlets and helmets of their own). race 0 = the first addon, whoever it is for. Women
 * wear the men's where there is none for them. With both weights the heavy one, when it is there. Returns how many; `biped` (may be
 * NULL): the slots all of them take. */
static int arma_for(const OskRecArma *a, u32 race) {
    if (a->race == race) return 1;
    u32 r[64];
    const u32 n = osk_rec_lookup_list(&D.t[T_ARMA], a->races, 1, r, OSK_ARRAY_COUNT(r));
    for (u32 i = 0; i < n; i++) if (r[i] == race) return 1;
    return 0;
}
/* In first person (as the game picks it): the model the addon names for it, the women's or else the men's, and where it names
 * none the ordinary one: that is how half of the gauntlets are (dwarven, steel plate, iron, daedric). */
static int arma_path(const OskRecArma *a, int female, int first_person, char *full, u32 cap) {
    char path[200];
    const int sx = female && a->model[1] ? 1 : 0;
    const int old = D.t[T_ARMA].hdr.row_size < sizeof *a; /* records from before format 23 have no names for first person */
    full[0] = 0;
    const OskRecStr named = first_person ? a->first[female && a->first[1] ? 1 : 0] : 0;
    if (!named && !a->model[sx]) return 0;
    str_of(T_ASTR, named ? named : a->model[sx], path, sizeof path);
    if (!path[0]) return 0;
    for (char *p = path; *p; p++) {
        if (*p == '\\') *p = '/';
        else if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    }
    const char *rel = strncmp(path, "meshes/", 7) == 0 ? path + 7 : path;
    snprintf(full, cap, "meshes/%s", rel);
    if (first_person && old) { /* the same folder, "1stperson" before the file's name, when there is such a file */
        char own[OSK_ITEM_PATH];
        const char *slash = strrchr(rel, '/');
        const size_t dir = slash ? (size_t)(slash - rel + 1) : 0;
        snprintf(own, sizeof own, "meshes/%.*s1stperson%s", (int)dir, rel, rel + dir);
        if (osk_assets_find(inv_path_key(own), NULL)) snprintf(full, cap, "%s", own);
    }
    const size_t len = strlen(full);
    if (len > 6 && full[len - 6] == '_' && (full[len - 5] == '0' || full[len - 5] == '1') && !strcmp(full + len - 4, ".nif")) {
        const char was = full[len - 5];
        full[len - 5] = '1';
        if (!osk_assets_find(inv_path_key(full), NULL)) {
            full[len - 5] = '0';
            if (!osk_assets_find(inv_path_key(full), NULL)) full[len - 5] = a->weight_slider[sx] & 2u ? '1' : was;
        }
    }
    if (named && !osk_assets_find(inv_path_key(full), NULL)) { /* (Linwe's armour names one that was never made) */
        OskRecArma b = *a;
        b.first[0] = b.first[1] = 0;
        return arma_path(&b, female, first_person, full, cap);
    }
    return 1;
}
/* What first person shows: body, hands, forearms, rings, shields and the first effect slot (the first person flags of the RACE
 * records, the same for everyone one can play). No helmets, hoods or boots. */
#define FIRST_SLOTS 0x8000025Cu
u32 osk_items_armor_paths(u32 armo, u32 race, int female, int first_person, char (*full)[OSK_ITEM_PATH], u32 cap, u32 *biped) {
    OskItemInfo it;
    OskRecArma a;
    OskRecArmo row;
    u32 ad[24], out = 0;
    if (biped) *biped = 0;
    if (!cap || !osk_items_get(armo, &it) || it.kind != OSK_ITEM_ARMOR || !it.addon) return 0;
    const u32 base = osk_item_base(armo);
    u32 n = race && inv_tab_has(T_ARMO, base) && osk_rec_lookup_row(&D.t[T_ARMO], base, &row, sizeof row) ? osk_rec_lookup_list(&D.t[T_ARMO], row.addons, 1, ad, OSK_ARRAY_COUNT(ad)) : 0;
    if (!race) ad[0] = it.addon, n = 1;
    for (u32 i = 0; i < n; i++) {
        if (!inv_tab_has(T_ARMA, ad[i]) || !osk_rec_lookup_row(&D.t[T_ARMA], ad[i], &a, sizeof a) || (race && !arma_for(&a, race))) continue;
        if (first_person && !(a.biped_flags & FIRST_SLOTS)) continue;
        if (biped) *biped |= a.biped_flags;
        if (out < cap && arma_path(&a, female, first_person, full[out], OSK_ITEM_PATH)) out++;
    }
    return out;
}
/* (the rule of tools/oskc/actor_records.cpp arma_model: _0 below weight 50 where there is one) */
u64 inv_arma_key(const OskRecArma *a, int female, f32 weight) {
    char p[200];
    const int sx = (female && a->model[1]) || !a->model[0] ? 1 : 0;
    if (!a->model[sx]) return 0;
    str_of(T_ASTR, a->model[sx], p, sizeof p);
    const size_t n = strlen(p);
    if (n > 6 && p[n - 6] == '_' && (p[n - 5] == '0' || p[n - 5] == '1') && !strcmp(p + n - 4, ".nif")) {
        p[n - 5] = weight < 50.f ? '0' : '1';
        const u64 k = inv_path_key(p);
        if (osk_assets_find(k, NULL)) return k;
    }
    return a->model_key[sx];
}
u64 osk_items_armor_model(u32 armo, int first_person) {
    char full[1][OSK_ITEM_PATH];
    return osk_items_armor_paths(armo, 0, 0, first_person, full, 1, NULL) ? inv_path_key(full[0]) : 0;
}

const char *osk_item_kind_name(u8 k) {
    static const char *const n[OSK_ITEM_KIND_COUNT] = {"", "WEAPON", "APPAREL", "AMMO", "POTION", "FOOD", "POISON",
                                                       "INGREDIENT", "BOOK", "KEY", "SOUL GEM", "MISC", "GOLD",
                                                       "TORCH", "SCROLL"};
    return k < OSK_ITEM_KIND_COUNT ? n[k] : "";
}

const char *osk_item_category_name(u32 c) {
    static const char *const n[OSK_ICAT_COUNT] = {"ALL", "WEAPONS", "APPAREL", "POTIONS", "FOOD", "INGREDIENTS",
                                                  "BOOKS", "KEYS", "MISC"};
    return c < OSK_ICAT_COUNT ? n[c] : "";
}

int osk_item_in_category(u8 k, u32 c) {
    switch (c) {
    case OSK_ICAT_ALL: return 1;
    case OSK_ICAT_WEAPONS: return k == OSK_ITEM_WEAPON || k == OSK_ITEM_AMMO;
    case OSK_ICAT_APPAREL: return k == OSK_ITEM_ARMOR;
    case OSK_ICAT_POTIONS: return k == OSK_ITEM_POTION || k == OSK_ITEM_POISON || k == OSK_ITEM_SCROLL;
    case OSK_ICAT_FOOD: return k == OSK_ITEM_FOOD;
    case OSK_ICAT_INGREDIENTS: return k == OSK_ITEM_INGREDIENT;
    case OSK_ICAT_BOOKS: return k == OSK_ITEM_BOOK;
    case OSK_ICAT_KEYS: return k == OSK_ITEM_KEY;
    case OSK_ICAT_MISC: return k == OSK_ITEM_MISC || k == OSK_ITEM_SOULGEM || k == OSK_ITEM_GOLD || k == OSK_ITEM_LIGHT || k == OSK_ITEM_NONE;
    default: return 0;
    }
}

int inv_read_ench(u32 ench_form, OskRecEnch *out, OskItemEffect *fx, u32 max_fx, u32 *fx_count) {
    if (fx_count) *fx_count = 0;
    if (!ench_form || !D.init || !inv_tab_has(T_ENCH, ench_form)) return 0;
    OskRecEnch e;
    if (!osk_rec_lookup_row(&D.t[T_ENCH], ench_form, &e, sizeof e)) return 0;
    if (out) *out = e;
    if (fx && max_fx > 0) {
        u32 raw[OSK_ITEM_EFFECTS * 4];
        u32 cap = max_fx > OSK_ITEM_EFFECTS ? OSK_ITEM_EFFECTS : max_fx;
        u32 n = osk_rec_lookup_list(&D.t[T_ENCH], e.effects, 4, raw, cap);
        for (u32 i = 0; i < n; i++) {
            fx[i].mgef = raw[i * 4];
            memcpy(&fx[i].magnitude, &raw[i * 4 + 1], 4);
            fx[i].duration = raw[i * 4 + 3];
        }
        if (fx_count) *fx_count = n;
    }
    return 1;
}

int inv_read_mgef(u32 mgef_form, OskRecMgef *out) {
    if (!mgef_form || !D.init || !inv_tab_has(T_MGEF, mgef_form)) return 0;
    return osk_rec_lookup_row(&D.t[T_MGEF], mgef_form, out, sizeof *out);
}

int inv_read_slgm(u32 form, OskRecSlgm *out) {
    if (!form || !D.init || !inv_tab_has(T_SLGM, form)) return 0;
    return osk_rec_lookup_row(&D.t[T_SLGM], form, out, sizeof *out);
}

int inv_read_glob(u32 form, f32 *out) {
    if (!form || !D.init || !inv_tab_has(T_GLOB, form)) return 0;
    OskRecGlob g;
    if (!osk_rec_lookup_row(&D.t[T_GLOB], form, &g, sizeof g)) return 0;
    if (out) *out = g.value;
    return 1;
}

/* Restore effects of potions/food: checks mounted MGEF table first, with fallback for the core Skyrim.esm IDs. */
int osk_item_effect_av(u32 mgef) {
    OskRecMgef gm;
    if (inv_read_mgef(mgef, &gm)) {
        if ((gm.archetype == OSK_MGEF_ARCH_VALUE_MOD || gm.archetype == OSK_MGEF_ARCH_PEAK_VALUE_MOD) &&
            !(gm.flags & (OSK_MGEF_F_DETRIMENTAL | OSK_MGEF_F_RECOVER))) {
            if (gm.actor_value == OSK_AV_IDX_HEALTH) return 0;
            if (gm.actor_value == OSK_AV_IDX_MAGICKA) return 1;
            if (gm.actor_value == OSK_AV_IDX_STAMINA) return 2;
        }
        return -1;
    }
    switch (mgef) {
    case 0x0003EB15u: case 0x000F33CBu: return 0;
    case 0x0003EB17u: return 1;
    case 0x0003EB16u: return 2;
    default: return -1;
    }
}
