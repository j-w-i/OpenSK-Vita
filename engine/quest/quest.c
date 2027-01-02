/* Quest runtime core: state, aliases, globals, reference/value stores, persistence. See quest.h. Owner: Q1. */
#include "core/fidelity.h"
#include "quest/quest_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#include <osk/records_subrec.h>
#include <osk/actors.h>

#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"
#include "core/say.h"
#include "game/stats.h"

#define CELL_SIZE 4096.0f

static inline u32 dead0_hash(u32 form) { return ((form * 0x9E3779B1u) >> 19) & 8191u; } /* T-QUEST4: dead0_bits */
static void stop_clear_step(OskQuestSys *qs, f32 dt); /* T-QUEST8 */
static void clear_fills(OskQuestSys *qs, u32 qi);
static int osk_name_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return *a == *b;
}
static size_t align16(size_t v) { return (v + 15) & ~(size_t)15; }
static u32 pow2_at_least(u32 v, u32 def) {
    if (!v) v = def;
    u32 p = 16;
    while (p < v) p <<= 1;
    return p;
}

static const OskRecTableHeader *hdr(const void *t) { return (const OskRecTableHeader *)t; }
static int table_ok(const void *t, u32 fourcc, u32 row_size) {
    if (!t) return 0;
    const OskRecTableHeader *h = hdr(t);
    return h->magic == OSK_RECORDS_MAGIC && h->rec_type == fourcc && (!row_size || h->row_size == row_size);
}

void osk_quest_default_config(OskQuestConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->max_refs = 4096;
    cfg->max_values = 8192;
    cfg->detail_radius = 2;
    cfg->instant_scenes = 1;
    cfg->timescale = 20.f;
    cfg->start_game_days = 0.0f;
    cfg->cond_unknown_pass = 1;
}

static u32 lists_entries(const void *t, u32 w) { return t ? hdr(t)->lists_count / w + 1 : 1; }

static u32 lcrt_pairs(const void *lctn, const void *own) { /* location ref-type pairs (HasRefType index, quest_cond.c) */
    if (!lctn || !table_ok(lctn, OSK_FOURCC('L', 'C', 'T', 'N'), sizeof(OskRecLctn))) return 0;
    const OskRecLctn *rows = (const OskRecLctn *)((const u8 *)lctn + hdr(lctn)->rows_offset);
    u32 n = 0;
    for (u32 i = 0; i < hdr(lctn)->count; i++) n += rows[i].refs.count;
    if (!own || !table_ok(own, OSK_FOURCC('X', 'L', 'R', 'T'), sizeof(OskRecRefType))) return n;
    const OskRecRefType *o = (const OskRecRefType *)((const u8 *)own + hdr(own)->rows_offset);
    for (u32 i = 0; i < hdr(own)->count; i++) n += o[i].refs.count;
    return n;
}

static u32 refl_actor_count(const void *refl) { /* actor rows (ACHR) of the REFL table */
    if (!refl || !table_ok(refl, OSK_FOURCC('R', 'E', 'F', 'L'), sizeof(OskRecRefLoc))) return 0;
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)refl + hdr(refl)->rows_offset);
    u32 n = 0;
    for (u32 i = 0; i < hdr(refl)->count; i++) n += (rows[i].flags & OSK_REFL_ACTOR) != 0;
    return n;
}

typedef struct QScriptObjEntry { u32 cell, world, row; } QScriptObjEntry;

static u32 refl_script_obj_count(const void *refl, const void *bind) {
    if (!refl || !bind || !table_ok(refl, OSK_FOURCC('R', 'E', 'F', 'L'), sizeof(OskRecRefLoc))) return 0;
    const OskRecTableHeader *h = hdr(refl);
    const u32 *keys = (const u32 *)((const u8 *)refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)refl + h->rows_offset);
    u32 n = 0;
    for (u32 i = 0; i < h->count; i++) {
        if (rows[i].flags & OSK_REFL_ACTOR) continue;
        if (osk_script_bindings_find(bind, keys[i]) || osk_script_bindings_find(bind, rows[i].base)) n++;
    }
    return n;
}

static int cmp_script_obj(const void *a, const void *b) {
    const QScriptObjEntry *x = (const QScriptObjEntry *)a, *y = (const QScriptObjEntry *)b;
    if (x->cell != y->cell) return x->cell < y->cell ? -1 : 1;
    if (x->world != y->world) return x->world < y->world ? -1 : 1;
    return x->row < y->row ? -1 : (x->row > y->row ? 1 : 0);
}

size_t osk_quest_sys_mem_size(const OskQuestConfig *cfg) {
    u32 nq = cfg->tables.qust ? hdr(cfg->tables.qust)->count : 0;
    u32 ng = cfg->tables.glob ? hdr(cfg->tables.glob)->count : 0;
    size_t s = align16(sizeof(OskQuestSys));
    s += align16((size_t)nq * sizeof(QState));
    s += align16(lists_entries(cfg->tables.qust, 4) / 8 + 1);
    s += align16(lists_entries(cfg->tables.qust, 8));
    s += align16((size_t)lists_entries(cfg->tables.qust, 16) * 4);
    s += align16((size_t)ng * 4);
    s += align16((size_t)pow2_at_least(cfg->max_refs, 4096) * sizeof(RefState));
    s += align16((size_t)pow2_at_least(cfg->max_values, 8192) * (sizeof(KvSlot) + 1u));
    s += align16((size_t)lcrt_pairs(cfg->tables.lctn, cfg->tables.xlrt) * 8);
    s += align16((size_t)refl_actor_count(cfg->tables.refl) * 4);
    s += align16((size_t)refl_script_obj_count(cfg->tables.refl, cfg->bindings) * sizeof(QScriptObjEntry));
    s += osk_q_story_index_size(&cfg->tables);
    return s;
}

static void update_to_aliases(void *qs, u32 form, u32 event) { osk_q_alias_event(qs, form, event, NULL, 0); }

static u32 vm_object_for_class(void *user, u32 form, u32 cls);
OskQuestSys *osk_quest_sys_create(const OskQuestConfig *cfg) {
    if (!cfg->vm || !cfg->mem) return NULL;
    size_t need = osk_quest_sys_mem_size(cfg);
    if (cfg->mem_size < need) {
        OSK_LOGE("quest: state block too small (%u < %u)", (unsigned)cfg->mem_size, (unsigned)need);
        return NULL;
    }
    memset(cfg->mem, 0, need);
    u8 *p = (u8 *)cfg->mem;
    OskQuestSys *qs = (OskQuestSys *)p;
    p += align16(sizeof *qs);
    qs->cfg = *cfg;
    qs->vm = cfg->vm;
    qs->bind = cfg->bindings;
    qs->t = cfg->tables;
    if (qs->t.qust && !table_ok(qs->t.qust, OSK_FOURCC('Q', 'U', 'S', 'T'), sizeof(OskRecQust))) qs->t.qust = NULL;
    if (qs->t.glob && !table_ok(qs->t.glob, OSK_FOURCC('G', 'L', 'O', 'B'), sizeof(OskRecGlob))) qs->t.glob = NULL;
    if (qs->t.refl && !table_ok(qs->t.refl, OSK_FOURCC('R', 'E', 'F', 'L'), sizeof(OskRecRefLoc))) qs->t.refl = NULL;
    if (qs->t.lctn && !table_ok(qs->t.lctn, OSK_FOURCC('L', 'C', 'T', 'N'), sizeof(OskRecLctn))) qs->t.lctn = NULL;
    if (qs->t.fdir && !table_ok(qs->t.fdir, OSK_FOURCC('F', 'D', 'I', 'R'), 4)) qs->t.fdir = NULL;
    if (qs->t.btyp && !table_ok(qs->t.btyp, OSK_FOURCC('B', 'T', 'Y', 'P'), 4)) qs->t.btyp = NULL;
    if (qs->t.npc && !table_ok(qs->t.npc, OSK_FOURCC('N', 'P', 'C', '_'), sizeof(OskRecNpc))) qs->t.npc = NULL;
    if (qs->t.agro && !table_ok(qs->t.agro, OSK_FOURCC('A', 'G', 'R', 'O'), sizeof(OskRecAggro))) qs->t.agro = NULL;
    if (qs->t.lvln && !table_ok(qs->t.lvln, OSK_FOURCC('L', 'V', 'L', 'N'), sizeof(OskRecLvl))) qs->t.lvln = NULL;
    if (qs->t.clas && !table_ok(qs->t.clas, OSK_FOURCC('C', 'L', 'A', 'S'), sizeof(OskRecClas))) qs->t.clas = NULL;
    if (qs->t.alvl && !table_ok(qs->t.alvl, OSK_FOURCC('A', 'L', 'V', 'L'), sizeof(OskRecActorLevel))) qs->t.alvl = NULL;
    if (qs->t.czon && !table_ok(qs->t.czon, OSK_FOURCC('C', 'Z', 'O', 'N'), 4)) qs->t.czon = NULL;
    if (qs->t.eczn && !table_ok(qs->t.eczn, OSK_FOURCC('E', 'C', 'Z', 'N'), sizeof(OskRecEczn))) qs->t.eczn = NULL;
    if (qs->t.fact && !table_ok(qs->t.fact, OSK_FOURCC('F', 'A', 'C', 'T'), sizeof(OskRecFact))) qs->t.fact = NULL;
    if (qs->t.strp && !table_ok(qs->t.strp, OSK_FOURCC('S', 'T', 'R', 'P'), 1)) qs->t.strp = NULL;
    osk_q2_init(qs);
    if (qs->t.qust) {
        qs->nquest = hdr(qs->t.qust)->count;
        qs->qkeys = (const u32 *)((const u8 *)qs->t.qust + hdr(qs->t.qust)->keys_offset);
        qs->qrows = (const OskRecQust *)((const u8 *)qs->t.qust + hdr(qs->t.qust)->rows_offset);
    }
    qs->qstate = (QState *)p;
    p += align16((size_t)qs->nquest * sizeof(QState));
    qs->stage_done = p;
    p += align16(lists_entries(qs->t.qust, 4) / 8 + 1);
    qs->obj_state = p;
    p += align16(lists_entries(qs->t.qust, 8));
    qs->alias_fill = (u32 *)p;
    p += align16((size_t)lists_entries(qs->t.qust, 16) * 4);
    u32 ng = qs->t.glob ? hdr(qs->t.glob)->count : 0;
    qs->glob_val = (f32 *)p;
    p += align16((size_t)ng * 4);
    qs->ref_cap = pow2_at_least(cfg->max_refs, 4096);
    qs->refs = (RefState *)p;
    p += align16((size_t)qs->ref_cap * sizeof(RefState));
    if (qs->t.xlrt && !table_ok(qs->t.xlrt, OSK_FOURCC('X', 'L', 'R', 'T'), sizeof(OskRecRefType))) qs->t.xlrt = NULL;
    qs->nlcrt = lcrt_pairs(qs->t.lctn, qs->t.xlrt);
    qs->lcrt = (u32 *)p;
    p += align16((size_t)qs->nlcrt * 8);
    qs->actor_rows = (u32 *)p;
    if (qs->t.refl) {
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + hdr(qs->t.refl)->rows_offset);
        for (u32 i = 0; i < hdr(qs->t.refl)->count; i++)
            if (rows[i].flags & OSK_REFL_ACTOR) {
                qs->actor_rows[qs->nactor_rows++] = i;
                if (rows[i].flags & OSK_REFL_STARTS_DEAD) {
                    u32 h = dead0_hash(((const u32 *)((const u8 *)qs->t.refl + hdr(qs->t.refl)->keys_offset))[i]);
                    qs->dead0_bits[h >> 5] |= 1u << (h & 31);
                    qs->ndead0++;
                }
            }
    }
    p += align16((size_t)refl_actor_count(qs->t.refl) * 4);
    qs->script_objs = (void *)p;
    u32 nso = 0;
    if (qs->t.refl && qs->bind) {
        const OskRecTableHeader *h = hdr(qs->t.refl);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        for (u32 i = 0; i < h->count; i++) {
            if (rows[i].flags & OSK_REFL_ACTOR) continue;
            if (!osk_script_bindings_find(qs->bind, keys[i]) && !osk_script_bindings_find(qs->bind, rows[i].base)) continue;
            qs->script_objs[nso].cell = rows[i].cell;
            qs->script_objs[nso].world = rows[i].cell ? 0u : rows[i].world;
            qs->script_objs[nso].row = i;
            nso++;
        }
        if (nso > 1u) qsort(qs->script_objs, nso, sizeof qs->script_objs[0], cmp_script_obj);
    }
    qs->nscript_objs = nso;
    p += align16((size_t)nso * sizeof qs->script_objs[0]);
    osk_q_story_index(qs, (s16 *)p);
    p += osk_q_story_index_size(&qs->t);
    qs->kv_cap = pow2_at_least(cfg->max_values, 8192);
    qs->kv = (KvSlot *)p;
    qs->kv_kind = (u8 *)(qs->kv + qs->kv_cap);
    if (qs->t.glob) {
        const OskRecGlob *g = (const OskRecGlob *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->rows_offset);
        for (u32 i = 0; i < ng; i++) qs->glob_val[i] = g[i].value;
    }
    for (int k = 0; k < 6; k++) { /* Skyrim.esm GameYear 0x35 .. TimeScale 0x3A (verified against the ESM) */
        const OskRecGlob *row = qs->t.glob ? (const OskRecGlob *)osk_rec_find(qs->t.glob, 0x35u + (u32)k) : NULL;
        qs->clock_glob[k] = row ? (s32)(row - (const OskRecGlob *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->rows_offset)) : -1;
    }
    qs->next_dyn = OSK_DYN_REF_BASE;
    qs->enable_gen = 1u; /* T-NEON2: non-zero initial generation */
    osk_q_route_reset();
    qs->game_days = cfg->start_game_days;
    qs->save_plugins = ~0u;
    qs->st.quests = qs->nquest;
    qs->n_oninit = osk_script_name(qs->vm, "oninit");
    qs->n_ondeath = osk_script_name(qs->vm, "ondeath");
    qs->n_ondying = osk_script_name(qs->vm, "ondying");
    qs->n_onactivate = osk_script_name(qs->vm, "onactivate");
    qs->cls_actor = osk_script_name(qs->vm, "actor");
    qs->cls_objectreference = osk_script_name(qs->vm, "objectreference");
    qs->cls_quest = osk_script_name(qs->vm, "quest");
    qs->cls_referencealias = osk_script_name(qs->vm, "referencealias");
    qs->cls_locationalias = osk_script_name(qs->vm, "locationalias");
    qs->cls_alias = osk_script_name(qs->vm, "alias");
    osk_script_set_object_resolver(qs->vm, vm_object_for_class, qs);
    osk_script_set_update_relay(qs->vm, update_to_aliases, qs);
    osk_mem_track(OSK_MEM_SCRIPT, 0); /* the block is tracked by its owner */
    osk_q_cells_inside(qs);
    osk_q_bind_natives(qs);
    osk_q2_lcrt_build(qs);
    osk_q_ai_init(qs); /* T-QUEST: AI tables + package / trigger / animation-event natives */
    osk_q_more_natives(qs);
    OSK_LOGI("quest: %u quests, %u globals, %u script refs (%u actors start dead), state %u KB", qs->nquest, ng,
             qs->t.refl ? hdr(qs->t.refl)->count : 0u, (unsigned)qs->ndead0, (unsigned)(need >> 10));
    return qs;
}

void osk_quest_sys_destroy(OskQuestSys *qs) { /* the state is the caller's; only tables that outgrew it are ours */
    if (!qs) return;
    if (qs->refs_own) { free(qs->refs); qs->refs = NULL, qs->ref_cap = 0, qs->refs_own = 0; }
    if (qs->kv_own) { free(qs->kv); qs->kv = NULL, qs->kv_kind = NULL, qs->kv_cap = 0, qs->kv_own = 0; }
}
void osk_quest_sys_set_hooks(OskQuestSys *qs, const OskQuestHooks *hooks) { qs->cfg.hooks = *hooks; }
void osk_quest_sys_get_hooks(const OskQuestSys *qs, OskQuestHooks *out) { *out = qs->cfg.hooks; }

/* ---------------------------------------------------------------- lookups */
int osk_q_index(const OskQuestSys *qs, u32 quest) {
    u32 lo = 0, hi = qs->nquest;
    while (lo < hi) {
        u32 m = lo + ((hi - lo) >> 1);
        if (qs->qkeys[m] < quest) lo = m + 1;
        else hi = m;
    }
    return lo < qs->nquest && qs->qkeys[lo] == quest ? (int)lo : -1;
}

const char *osk_q_str(const OskQuestSys *qs, u32 off) {
    if (!qs->t.strp || !off || off >= hdr(qs->t.strp)->count) return "";
    return (const char *)qs->t.strp + hdr(qs->t.strp)->rows_offset + off;
}

u32 osk_q_fdir(const OskQuestSys *qs, u32 form) {
    if (!qs->t.fdir) return 0;
    const u32 *v = (const u32 *)osk_rec_find(qs->t.fdir, form);
    return v ? *v : 0;
}

u32 osk_q_base_type(const OskQuestSys *qs, u32 base) {
    const u32 t = base ? osk_q_fdir(qs, base) : 0;
    const u32 *v = !t && base && qs->t.btyp ? (const u32 *)osk_rec_find(qs->t.btyp, base) : NULL;
    return v ? *v : t;
}

int g_osk_q_refl_cache_opt = 0; /* T-NEON2: default OFF (cpu_opt.txt / OSK_CPU_OPT) */

void osk_quest_set_refl_cache_opt(int on) { g_osk_q_refl_cache_opt = on ? 1 : 0; }
int osk_quest_refl_cache_opt(void) { return g_osk_q_refl_cache_opt; }

void osk_quest_refl_cache_stats(const OskQuestSys *qs, u32 *hits, u32 *misses) {
    if (hits) *hits = qs ? qs->refl_hits : 0u;
    if (misses) *misses = qs ? qs->refl_misses : 0u;
}

u32 osk_quest_enable_gen(const OskQuestSys *qs) { return qs ? qs->enable_gen : 0u; }
u32 osk_quest_enable_changes(const OskQuestSys *qs, u32 since, u32 *refs, u32 max) {
    const u32 n = qs ? qs->enable_gen - since : 0u;
    if (n > max || n > 32u) return max + 1u;
    for (u32 k = 0; k < n; k++) {
        const u32 g = since + 1u + k;
        if (qs->enable_log[g & 31u].gen != g || !qs->enable_log[g & 31u].ref) return max + 1u;
        refs[k] = qs->enable_log[g & 31u].ref;
    }
    return n;
}
int osk_quest_ref_has_word(const OskQuestSys *qs, u32 ref) {
    const RefState *r = qs ? osk_q_ref((OskQuestSys *)qs, ref, 0) : NULL;
    return r && (r->flags & (RS_DISABLED_SET | RS_DELETED) || osk_quest_ref_elsewhere(qs, ref));
}
u32 osk_quest_refs_said(OskQuestSys *qs, const u32 **refs, int *any) {
    const u32 n = qs ? qs->n_said : 0u;
    *any = n > OSK_Q_SAID_MAX;
    if (!n) return 0;
    *refs = qs->said;
    qs->n_said = 0;
    return *any ? 0 : n;
}
u32 osk_quest_alias_gen(const OskQuestSys *qs) { return qs ? (qs->alias_gen ^ (qs->run_gen * 2654435761u)) : 0u; }

const OskRecRefLoc *osk_q_refl(const OskQuestSys *qs, u32 form) {
    if (!qs->t.refl) return NULL;
    OskQuestSys *m = (OskQuestSys *)qs; /* memo only: the table never changes */
    u32 k = osk_q_refl_slot(form);
    if (m->refl_memo[k].form == form && form) {
        m->refl_hits++;
        return m->refl_memo[k].row;
    }
    m->refl_misses++;
    const OskRecRefLoc *r = (const OskRecRefLoc *)osk_rec_find(qs->t.refl, form);
    m->refl_memo[k].form = form;
    m->refl_memo[k].row = r;
    return r;
}

static u32 hash32(u32 x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

RefState *osk_q_ref(OskQuestSys *qs, u32 form, int create) {
    if (!form) return NULL;
    u32 m = qs->ref_cap - 1;
    for (u32 i = hash32(form) & m, n = 0; n < qs->ref_cap; i = (i + 1) & m, n++) {
        RefState *r = &qs->refs[i];
        if (r->form == form) return r;
        if (!r->form) {
            if (!create) return NULL;
            if (qs->ref_used * 4 >= qs->ref_cap * 3) {
                if (!qs->ref_full_told) OSK_LOGW("quest: reference state table full (%u)", qs->ref_used);
                qs->ref_full_told = 1;
                return NULL;
            }
            memset(r, 0, sizeof *r);
            r->form = form;
            if (form >= OSK_DYN_REF_BASE && form < qs->next_dyn) r->flags = RS_DYNAMIC | RS_DELETED; /* its row was given back: it stays deleted */
            qs->ref_used++;
            return r;
        }
    }
    return NULL;
}
/* A created reference that was deleted: its row says so, or the row was given back (osk_q_refs_reclaim). */
int osk_q_ref_gone(const OskQuestSys *qs, u32 form) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, form, 0);
    return r ? (r->flags & RS_DELETED) != 0 : form >= OSK_DYN_REF_BASE && form < qs->next_dyn;
}
static int ref_placed(const OskQuestSys *qs, u32 form);
/* A long game creates and deletes references all the time (ambushes, visitors, summons), and each kept its row for good:
 * the table filled up late in the main quest, and from then on nothing could be moved, disabled or created. The rows that
 * say nothing go back when it gets that far: deleted creations (an id below next_dyn without a row is one) and references
 * in their original state. Only between two updates' work, as callers hold RefState pointers. */
static int ref_row_idle(const RefState *r) {
    if ((r->flags & (RS_DYNAMIC | RS_DELETED)) == (RS_DYNAMIC | RS_DELETED)) return 1;
    return r->form < OSK_DYN_REF_BASE && !(r->flags & ~(0x7Fu << RS_PLACE_SHIFT)) && !r->lock_level && !r->base;
}
static void ref_row_remove(OskQuestSys *qs, u32 i) { /* open addressing: the rows after it close up */
    const u32 m = qs->ref_cap - 1;
    for (u32 j = (i + 1) & m; qs->refs[j].form; j = (j + 1) & m) {
        const u32 home = hash32(qs->refs[j].form) & m;
        if (((j - home) & m) >= ((j - i) & m)) { qs->refs[i] = qs->refs[j]; i = j; }
    }
    memset(&qs->refs[i], 0, sizeof qs->refs[i]);
    qs->ref_used--;
}
u32 osk_q_refs_reclaim(OskQuestSys *qs) {
    const u32 had = qs->ref_used;
    for (u32 i = 0; i < qs->ref_cap;) {
        if (qs->refs[i].form && ref_row_idle(&qs->refs[i])) ref_row_remove(qs, i); /* look at the row that moved in */
        else i++;
    }
    if (had != qs->ref_used) OSK_LOGI("quest: reference states %u -> %u", (unsigned)had, (unsigned)qs->ref_used);
    return had - qs->ref_used;
}
/* What a whole questline leaves behind is more than the tables start with (the Dark Brotherhood with its contracts: over
 * 3072 references moved, killed or created), and a full table loses the next change for good. They double, up to
 * OSK_Q_TABLE_MAX slots, before that: between two updates or while a save loads, as callers hold pointers into them. */
#define OSK_Q_TABLE_MAX 65536u
static u32 table_size_for(u32 cap, u32 used) { /* at most 5/8 full */
    while ((u64)used * 8 >= (u64)cap * 5 && cap < OSK_Q_TABLE_MAX) cap *= 2;
    return cap;
}
static void refs_make_room(OskQuestSys *qs, u32 used) {
    const u32 cap = table_size_for(qs->ref_cap, used), m = cap - 1;
    if (cap == qs->ref_cap) return;
    RefState *t = (RefState *)calloc(cap, sizeof *t);
    if (!t) return; /* as before: full at 3/4 */
    for (u32 i = 0; i < qs->ref_cap; i++) {
        if (!qs->refs[i].form) continue;
        u32 j = hash32(qs->refs[i].form) & m;
        while (t[j].form) j = (j + 1) & m;
        t[j] = qs->refs[i];
    }
    if (qs->refs_own) free(qs->refs);
    OSK_LOGI("quest: reference state table %u -> %u slots (%u used)", (unsigned)qs->ref_cap, (unsigned)cap, (unsigned)qs->ref_used);
    qs->refs = t;
    qs->ref_cap = cap;
    qs->refs_own = 1;
}

int osk_q_ref_dead(OskQuestSys *qs, u32 form) {
    const RefState *r = osk_q_ref(qs, form, 0);
    if (r && (r->flags & RS_DEAD)) return 1;
    if (r && (r->flags & RS_ALIVE_SET)) return 0;
    u32 h = dead0_hash(form);
    if (!(qs->dead0_bits[h >> 5] & (1u << (h & 31)))) return 0;
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    return l && (l->flags & OSK_REFL_ACTOR) && (l->flags & OSK_REFL_STARTS_DEAD);
}

static u32 kv_hash(u32 kind, u32 a, u32 b) { return hash32(a ^ hash32(b ^ hash32(kind * 0x9E3779B9u))); }
static u32 kv_slot_hash(const KvSlot *s) {
    return s->kind == KV_LEGACY ? hash32(s->a ^ hash32(s->b)) : kv_hash(s->kind, s->a, s->b);
}

/* Removes slot i (linear probing: the probe chain behind it moves up, so no tombstones are needed). */
static void kv_remove_at(OskQuestSys *qs, u32 i) {
    u32 m = qs->kv_cap - 1;
    if (qs->kv[i].kind == KV_LEGACY && qs->kv_legacy) qs->kv_legacy--;
    memset(&qs->kv[i], 0, sizeof qs->kv[i]);
    qs->kv_kind[i] = 0;
    qs->kv_used--;
    for (u32 j = (i + 1) & m; qs->kv[j].kind; j = (j + 1) & m) {
        u32 h = kv_slot_hash(&qs->kv[j]) & m;
        /* the slot at j may move to the hole at i when its home h is not cyclically within (i, j] */
        int stay = i <= j ? (i < h && h <= j) : (i < h || h <= j);
        if (stay) continue;
        qs->kv[i] = qs->kv[j], qs->kv_kind[i] = qs->kv_kind[j];
        memset(&qs->kv[j], 0, sizeof qs->kv[j]);
        qs->kv_kind[j] = 0;
        i = j;
    }
}

static KvSlot *kv_insert_raw(OskQuestSys *qs, const KvSlot *src) {
    u32 m = qs->kv_cap - 1;
    for (u32 j = kv_slot_hash(src) & m, n = 0; n < qs->kv_cap; j = (j + 1) & m, n++)
        if (!qs->kv[j].kind) {
            qs->kv[j] = *src, qs->kv_kind[j] = osk_q_kv_tag(src->kind);
            qs->kv_used++;
            if (src->kind == KV_LEGACY) qs->kv_legacy++;
            return &qs->kv[j];
        }
    return NULL;
}

/* The next slot from `i` on that may hold `kind` (or an old save's), kv_cap = none: what one person holds, wears or knows is looked for
 * through the whole table, 16 bytes a slot (0.4 ms of the Vita's, and several a person); this passes 64 slots at a time. */
u32 osk_q_kv_next(const OskQuestSys *qs, u32 i, u32 kind) {
    if (!qs) return 0;
    const u8 *k = qs->kv_kind, tag = osk_q_kv_tag(kind), old = qs->kv_legacy ? 255u : tag;
    const u32 cap = qs->kv_cap;
    for (; i < cap && i & 63u; i++) if (k[i] == tag || k[i] == old) return i;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint8x16_t t = vdupq_n_u8(tag), o = vdupq_n_u8(old);
#define SAME(at) vorrq_u8(vceqq_u8(vld1q_u8(k + i + (at)), t), vceqq_u8(vld1q_u8(k + i + (at)), o))
    for (; i < cap; i += 64u) { /* (cap is a power of two from 8192 on) */
        const uint8x16_t any = vorrq_u8(vorrq_u8(SAME(0), SAME(16)), vorrq_u8(SAME(32), SAME(48)));
        if (vget_lane_u64(vreinterpret_u64_u8(vorr_u8(vget_low_u8(any), vget_high_u8(any))), 0)) break;
    }
#undef SAME
#endif
    for (; i < cap; i++) if (k[i] == tag || k[i] == old) return i;
    return cap;
}

static void kv_make_room(OskQuestSys *qs, u32 used) {
    const u32 cap = table_size_for(qs->kv_cap, used), was = qs->kv_cap, legacy = qs->kv_legacy;
    if (cap == was) return;
    KvSlot *t = (KvSlot *)calloc(cap, sizeof *t + 1u), *old = qs->kv;
    if (!t) return;
    qs->kv = t, qs->kv_kind = (u8 *)(t + cap);
    qs->kv_cap = cap;
    qs->kv_used = 0;
    for (u32 i = 0; i < was; i++) if (old[i].kind) kv_insert_raw(qs, &old[i]);
    qs->kv_legacy = legacy;
    if (qs->kv_own) free(old);
    qs->kv_own = 1;
    OSK_LOGI("quest: value table %u -> %u slots (%u used)", (unsigned)was, (unsigned)cap, (unsigned)qs->kv_used);
}

/* A version 1 save's slot of this key (packed u64 key), taken out of the table: 1 = found (*val set). */
static int kv_take_legacy(OskQuestSys *qs, u32 kind, u32 a, u32 b, u32 *val) {
    u64 key = osk_q_kv_legacy_key(kind, a, b);
    u32 lo = (u32)key, hi = (u32)(key >> 32), m = qs->kv_cap - 1;
    for (u32 i = hash32(lo ^ hash32(hi)) & m, n = 0; n < qs->kv_cap && qs->kv[i].kind; i = (i + 1) & m, n++) {
        KvSlot *s = &qs->kv[i];
        if (s->kind == KV_LEGACY && s->a == lo && s->b == hi) {
            *val = s->val;
            kv_remove_at(qs, i);
            return 1;
        }
    }
    return 0;
}

u32 *osk_q_kv(OskQuestSys *qs, u32 kind, u32 a, u32 b, int create) {
    if (!kind || kind >= KV_LEGACY) return NULL;
    u32 m = qs->kv_cap - 1;
    for (u32 i = kv_hash(kind, a, b) & m, n = 0; n < qs->kv_cap; i = (i + 1) & m, n++) {
        KvSlot *s = &qs->kv[i];
        if (s->kind == kind && s->a == a && s->b == b) return &s->val;
        if (!s->kind) {
            u32 old = 0;
            int had = qs->kv_legacy && kv_take_legacy(qs, kind, a, b, &old);
            if (!create && !had) return NULL;
            if (qs->kv_used * 4 >= qs->kv_cap * 3) {
                OSK_LOGW("quest: value table full (%u)", qs->kv_used);
                return NULL;
            }
            if (kind == KV_FACTION) qs->fact_gen++;
            KvSlot ns;
            memset(&ns, 0, sizeof ns);
            ns.kind = (u16)kind, ns.a = a, ns.b = b, ns.val = old;
            KvSlot *d = had ? kv_insert_raw(qs, &ns) : s; /* the removal may have moved the chain */
            if (!had) { *s = ns, qs->kv_kind[s - qs->kv] = osk_q_kv_tag(kind); qs->kv_used++; }
            return d ? &d->val : NULL;
        }
    }
    return NULL;
}

void osk_q_kv_remove(OskQuestSys *qs, u32 kind, u32 a, u32 b) {
    if (!kind || kind >= KV_LEGACY) return;
    u32 m = qs->kv_cap - 1, v;
    for (u32 i = kv_hash(kind, a, b) & m, n = 0; n < qs->kv_cap && qs->kv[i].kind; i = (i + 1) & m, n++)
        if (qs->kv[i].kind == kind && qs->kv[i].a == a && qs->kv[i].b == b) { kv_remove_at(qs, i); break; }
    if (qs->kv_legacy) kv_take_legacy(qs, kind, a, b, &v);
}

u32 osk_quest_ref_base(const OskQuestSys *qs, u32 ref) { return qs && ref ? osk_q_ref_base(qs, ref) : 0; }
u32 osk_quest_ref_kind(const OskQuestSys *qs, u32 ref) {
    const u32 b = osk_quest_ref_base(qs, ref);
    return b ? osk_q_fdir(qs, b) : 0;
}
u32 osk_q_ref_base(const OskQuestSys *qs, u32 form) {
    if (form == OSK_PLAYER_REF) return 0x7; /* Player NPC_ */
    const RefState *r = osk_q_ref((OskQuestSys *)qs, form, 0);
    if (r && r->base) return r->base;
    const u32 rolled = qs->itf.stands_for ? qs->itf.stands_for(qs->itf.user, form) : 0;
    if (rolled) return rolled;
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    if (l) return l->base;
    for (u32 i = 0; i < OSK_Q_SUMMONS && form; i++) if (qs->conjured[i].ref == form) return qs->conjured[i].base;
    /* T-QUEST: package / trigger refs that are not script-relevant (quest_ai.osk 'AREF' / 'TRIG') */
    const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, form) : NULL;
    if (a) return a->base;
    const OskRecTrig *t = qs->t.trig ? (const OskRecTrig *)osk_rec_find(qs->t.trig, form) : NULL;
    return t ? t->base : form && form == qs->used_ref ? qs->used_base : 0;
}

static int ref_loc_stored(const OskQuestSys *qs, u32 form, f32 pos[3], f32 rot[3], u32 *world, u32 *cell);
/* Where a reference is. An actor the game has (loaded, or simulated off-screen) is where the game has it, as the quest AI
 * (ref_spot) and the quest markers already took it: GetDistance from a dragon that came down dead used the spot the
 * quest last flew it to, 3500 units up the mountain, so MQ106DragonScript never saw the player come up to the body
 * (deathFXrange 1024) and A Blade in the Dark stood at 150. An actor a quest package moves is the quest's own (the hook
 * says no for it). */
int osk_q_ref_loc(const OskQuestSys *qs, u32 form, f32 pos[3], f32 rot[3], u32 *world, u32 *cell) {
    const int have = ref_loc_stored(qs, form, pos, rot, world, cell);
    if (form == OSK_PLAYER_REF || !qs->wf.ref_position) return have;
    /* (Cicero's journal, kicked off his bedside table: the marker and GetDistance go to where it lies) */
    if (have && pos && qs->wf.thing_position && qs->wf.thing_position(qs->wf.user, form, pos)) return have;
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    const RefState *r = l ? NULL : osk_q_ref((OskQuestSys *)qs, form, 0);
    if (!(l ? (l->flags & OSK_REFL_ACTOR) : r && (r->flags & RS_DYNAMIC) && r->base && qs->t.npc && osk_rec_find(qs->t.npc, r->base))) return have;
    f32 p[3];
    u32 w = 0, c = 0;
    if (!qs->wf.ref_position(qs->wf.user, form, p, &w, &c)) return have;
    if (pos) memcpy(pos, p, 12);
    if (!have && rot) memset(rot, 0, 12);
    if (world) *world = c ? 0 : w;
    if (cell) *cell = c;
    return 1;
}
static int ref_loc_stored(const OskQuestSys *qs, u32 form, f32 pos[3], f32 rot[3], u32 *world, u32 *cell) {
    if (form == OSK_PLAYER_REF) {
        if (pos) memcpy(pos, qs->player_pos, 12);
        if (rot) memset(rot, 0, 12);
        if (world) *world = qs->player_world;
        if (cell) *cell = qs->player_cell;
        return 1;
    }
    { /* T-QUEST4: a reference in a container is where the container is */
        const u32 *k = osk_q_kv((OskQuestSys *)qs, KV_INCONT, form, 0, 0);
        static int depth;
        if (k && *k && *k != form && depth < 4) {
            depth++;
            int ok = osk_q_ref_loc(qs, *k, pos, rot, world, cell);
            depth--;
            return ok;
        }
    }
    const RefState *r = osk_q_ref((OskQuestSys *)qs, form, 0);
    if (r && (r->flags & RS_MOVED)) {
        if (pos) memcpy(pos, r->pos, 12);
        if (rot) memcpy(rot, r->rot, 12);
        if (world) *world = r->world;
        if (cell) *cell = r->cell;
        return 1;
    }
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    if (!l) {
        const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, form) : NULL;
        if (a) {
            if (pos) memcpy(pos, a->pos, 12);
            if (rot) { rot[0] = rot[1] = 0; rot[2] = a->rot_z; }
            if (world) *world = a->world;
            if (cell) *cell = a->cell;
            return 1;
        }
        const OskRecTrig *t = qs->t.trig ? (const OskRecTrig *)osk_rec_find(qs->t.trig, form) : NULL;
        if (!t) return 0;
        if (pos) memcpy(pos, t->pos, 12);
        if (rot) memset(rot, 0, 12);
        if (world) *world = t->world;
        if (cell) *cell = t->cell;
        return 1;
    }
    if (pos) memcpy(pos, l->pos, 12);
    if (rot) memcpy(rot, l->rot, 12);
    if (world) *world = l->world;
    if (cell) *cell = l->cell;
    return 1;
}

int osk_q_form_keywords_magic(const OskQuestSys *qs, u32 form, const u32 **out, u32 *n) {
    const OskQuestFormKw *k = (const OskQuestFormKw *)qs->t.fkw;
    if (!k || !form) return 0;
    const u32 *rows = (const u32 *)(k + 1); /* {form, first, count} */
    u32 lo = 0, hi = k->count;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (rows[3 * m] < form) lo = m + 1; else hi = m;
    }
    if (lo >= k->count || rows[3 * lo] != form) return 0;
    *out = rows + 3 * k->count + rows[3 * lo + 1];
    *n = rows[3 * lo + 2];
    return 1;
}

int osk_q_ref_loaded(const OskQuestSys *qs, u32 form) {
    if (qs->cfg.assume_loaded || form == OSK_PLAYER_REF) return 1;
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_q_ref_loc(qs, form, p, NULL, &w, &c)) return 1; /* unknown (non-persistent, loaded with its cell) */
    if (c) return c == qs->player_cell;
    if (w != qs->player_world || qs->player_cell) return 0;
    s32 gx = (s32)floorf(p[0] / CELL_SIZE), gy = (s32)floorf(p[1] / CELL_SIZE);
    s32 px = (s32)floorf(qs->player_pos[0] / CELL_SIZE), py = (s32)floorf(qs->player_pos[1] / CELL_SIZE);
    s32 r = (s32)qs->cfg.detail_radius;
    return gx >= px - r && gx <= px + r && gy >= py - r && gy <= py + r;
}

/* It stands there to be seen: not while a script's MoveTo is still taking the player to the place (Azura's last scene waits for
 * Aranea at the shrine, and was over before he had left the Star). */
int osk_q_ref_has_3d(const OskQuestSys *qs, u32 form) {
    return (form == OSK_PLAYER_REF || qs->cfg.assume_loaded || !qs->player_move_pending) && !osk_quest_ref_disabled(qs, form) && osk_q_ref_loaded(qs, form);
}

int osk_quest_in_faction(OskQuestSys *qs, u32 actor, u32 faction) { return osk_q_faction_rank(qs, actor, faction) >= 0; }

/* The other side of a load door (XTEL): one lock holds both. The data has it on one side only, for most shops the inside. */
u32 osk_quest_door_partner(const OskQuestSys *qs, u32 ref) {
    const OskRecDoor *d = qs && ref && qs->t.door ? (const OskRecDoor *)osk_rec_find(qs->t.door, ref) : NULL;
    return d && d->dest_door != ref && osk_rec_find(qs->t.door, d->dest_door) ? d->dest_door : 0;
}

int osk_quest_door_front(const OskQuestSys *qs, u32 ref, f32 out[3]) {
    const u32 other = osk_quest_door_partner(qs, ref);
    const OskRecDoor *d = other ? (const OskRecDoor *)osk_rec_find(qs->t.door, other) : NULL;
    if (!d || d->dest_door != ref) return 0;
    memcpy(out, d->dest_pos, 12);
    return 1;
}

int osk_quest_ref_lock(const OskQuestSys *qs, u32 ref, s32 *level) {
    OskQuestSys *q = (OskQuestSys *)qs;
    if (level) *level = 0;
    if (!qs || !ref) return -1;
    const RefState *r = osk_q_ref(q, ref, 0);
    const u32 other = osk_quest_door_partner(qs, ref);
    const RefState *o = other ? osk_q_ref(q, other, 0) : NULL;
    if (level) *level = r && r->lock_level ? r->lock_level : o ? o->lock_level : 0;
    const int hours = osk_q_door_hours(q, ref);
    const RefState *s = r && (r->flags & RS_LOCKED_SET) ? r : o && (o->flags & RS_LOCKED_SET) ? o : NULL;
    if (s && !(hours == 0 && (s->flags & RS_LOCK_BROKEN))) return (s->flags & RS_LOCKED) != 0;
    if (s) { /* opening time: the owner has seen to the forced lock, it holds again from tonight on */
        RefState *w[2] = {osk_q_ref(q, ref, 0), other ? osk_q_ref(q, other, 0) : NULL};
        for (u32 i = 0; i < 2; i++) if (w[i]) w[i]->flags &= ~(u32)(RS_LOCKED_SET | RS_LOCK_BROKEN);
    }
    return hours;
}

int osk_q_ref_is_locked(const OskQuestSys *qs, u32 ref) {
    if (!qs || !ref) return 0;
    const int st = osk_quest_ref_lock(qs, ref, NULL);
    if (st >= 0) return st;
    if (qs->t.door) {
        const OskRecDoor *d = (const OskRecDoor *)osk_rec_find(qs->t.door, ref);
        const OskRecDoor *o = d ? (const OskRecDoor *)osk_rec_find(qs->t.door, d->dest_door) : NULL;
        if ((d && (d->flags & 0x100u)) || (o && (o->flags & 0x100u))) return 1;
    }
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    return l && (l->flags & OSK_REFL_LOCKED_BIT) != 0;
}

int osk_quest_owner(OskQuestSys *qs, u32 form, u32 *owner) {
    const u32 *k = qs && form ? osk_q_kv(qs, KV_OWNER, form, 0, 0) : NULL;
    if (!k && qs && form && qs->t.actor_owner) k = osk_rec_fsub(qs->t.actor_owner, form, OSK_FOURCC('X', 'O', 'W', 'N'), OSK_FSUB_NO_SCOPE, 0);
    if (k) *owner = *k;
    return k != NULL;
}

static void lock_flags(OskQuestSys *qs, u32 ref, u32 clear, u32 set) {
    const u32 side[2] = {ref, osk_quest_door_partner(qs, ref)};
    int changed = 0;
    for (u32 i = 0; i < 2; i++) {
        RefState *r = side[i] ? osk_q_ref(qs, side[i], 1) : NULL;
        if (r) { r->flags = (r->flags & ~clear) | set; changed = 1; }
    }
    if (changed) qs->lock_gen++;
}
void osk_quest_ref_set_locked(OskQuestSys *qs, u32 ref, int locked) {
    if (!qs || !ref) return;
    /* (a lock that is locked again is not broken any more) */
    if (locked) lock_flags(qs, ref, RS_LOCK_BROKEN, RS_LOCKED_SET | RS_LOCKED);
    else lock_flags(qs, ref, RS_LOCKED, RS_LOCKED_SET);
}
void osk_quest_ref_set_lock_broken(OskQuestSys *qs, u32 ref) {
    if (qs && ref) lock_flags(qs, ref, RS_LOCKED, RS_LOCKED_SET | RS_LOCK_BROKEN);
}

int osk_quest_door_open(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    if (r && (r->flags & (RS_OPEN_SET | RS_OPEN))) return (r->flags & RS_OPEN) != 0;
    return qs->t.drop && osk_rec_find(qs->t.drop, ref) != NULL;
}
void osk_quest_door_set_open(OskQuestSys *qs, u32 ref, int open) {
    RefState *r = ref ? osk_q_ref(qs, ref, 1) : NULL;
    if (!r) return;
    if (osk_quest_door_open(qs, ref) != (open != 0)) osk_q_live_door(qs, ref, open);
    r->flags = (r->flags & ~RS_OPEN) | RS_OPEN_SET | (open ? RS_OPEN : 0u);
    qs->door_gen++;
}
u32 osk_quest_door_gen(const OskQuestSys *qs) { return qs->door_gen; }

int osk_quest_ref_disabled(const OskQuestSys *qs, u32 ref) { return osk_quest_ref_disabled_or(qs, ref, 0); }
int osk_quest_ref_disabled_or(const OskQuestSys *qs, u32 ref, int placed) {
    int invert = 0;
    for (int depth = 0; ref && depth < 8; depth++) {
        const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
        if (osk_q_ref_gone(qs, ref)) return invert ? 0 : 1;
        if (r && (r->flags & RS_DISABLED_SET)) return ((r->flags & RS_DISABLED) != 0) ^ invert;
        const OskRecRefLoc *l = osk_q_refl(qs, ref);
        if (!l) return (!depth && placed) ^ invert;
        if (!l->enable_parent) return ((l->flags & OSK_REFL_INITIALLY_DISABLED) != 0) ^ invert;
        /* enable parent: same state as the parent, or the opposite with flag 0x1 */
        invert ^= (int)(l->enable_flags & 1u);
        ref = l->enable_parent;
    }
    return invert;
}

/* T-QUEST2: current location. The player: what the game reported (CLOC). An NPC that moved (logical AI walk, MoveTo)
 * or that the game reports live: the LCTN of the cell it is in (wf.location); otherwise its editor location (REFL).
 * MQ102A's friend greeting (GetInCurrentLoc Riverwood) needs Hadvar where he walked, not in Helgen. */
static u32 xloc_find(const OskQuestSys *qs, u32 world, s32 gx, s32 gy) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.xloc;
    const OskRecExtCellLoc *rows = (const OskRecExtCellLoc *)((const u8 *)qs->t.xloc + h->rows_offset);
    u32 lo = 0, hi = h->count;
    while (lo < hi) { /* rows sorted by (world, grid y, grid x) */
        u32 mid = lo + ((hi - lo) >> 1);
        const OskRecExtCellLoc *c = &rows[mid];
        int less = c->world != world ? c->world < world : c->grid_y != gy ? c->grid_y < gy : c->grid_x < gx;
        if (less) lo = mid + 1; else hi = mid;
    }
    if (lo < h->count && rows[lo].world == world && rows[lo].grid_x == gx && rows[lo].grid_y == gy) return rows[lo].location;
    return 0;
}
u32 osk_quest_exterior_location(const OskQuestSys *qs, u32 world, s32 gx, s32 gy) {
    if (!qs || !qs->t.xloc || !world) return 0;
    if (((const OskRecTableHeader *)qs->t.xloc)->row_size != sizeof(OskRecExtCellLoc)) return 0;
    u32 loc = xloc_find(qs, world, gx, gy);
    return loc ? loc : xloc_find(qs, world, OSK_XLOC_WORLD, OSK_XLOC_WORLD);
}

/* the location a place belongs to: the game's cell table, then records.osk's exterior cells (T-QUEST7: outside the
 * slice the game's table knows nothing) */
static u32 place_location(const OskQuestSys *qs, const f32 p[3], u32 w, u32 c) {
    const u32 loc = qs->wf.location ? qs->wf.location(qs->wf.user, p, w, c) : 0;
    if (loc || c || !w) return loc;
    return osk_quest_exterior_location(qs, w, (s32)floorf(p[0] / OSK_CELL_SIZE), (s32)floorf(p[1] / OSK_CELL_SIZE));
}
/* Where a reference was placed: the location of the cell it was placed in, or its own (XLCN) when that is the more
 * precise one. XLCN is the persistent location: the town of a unique actor who is at home in a house of it (Ysolda's
 * says Whiterun, her editor cell is WhiterunYsoldasHouseLocation, as the town's LCUN row has it), so the cell's wins
 * when it lies within the XLCN; a ref whose XLCN is not around its cell (an exterior ref of a dungeon) keeps the XLCN.
 * Without the cell's, the Favor quests' "house" (HasSameEditorLocAsRefAlias QuestGiver, LocTypeDwelling) never
 * filled. Map markers and the location centre markers carry no XLCN: without the cell's, no alias asking for "the
 * marker in the same location as ..." ever filled, and no quest with such an alias (the radiant ones, most world
 * encounters) started. */
u32 osk_q_editor_location(const OskQuestSys *qs, u32 ref) {
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (!l) return 0;
    const u32 at = place_location(qs, l->pos, l->world, l->cell);
    return !l->location ? at : at && osk_quest_location_in(qs, at, l->location) ? at : l->location;
}

u32 osk_q_ref_location(const OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) return qs->player_location;
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (!qs->wf.location) return osk_q_editor_location(qs, ref);
    f32 p[3];
    u32 w = 0, c = 0;
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    int have = 0;
    if (r && (r->flags & RS_MOVED)) { memcpy(p, r->pos, 12); w = r->world; c = r->cell; have = 1; }
    else if (l && (l->flags & OSK_REFL_ACTOR) && qs->wf.ref_position) have = qs->wf.ref_position(qs->wf.user, ref, p, &w, &c);
    if (!have) { /* where it was placed: the cell's, not its own (XLCN names the town of somebody who is at home in a house) */
        const u32 at = l ? place_location(qs, l->pos, l->world, l->cell) : 0;
        return at ? at : osk_q_editor_location(qs, ref);
    }
    return place_location(qs, p, w, c);
}

int osk_quest_ref_position(const OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell) {
    return osk_q_ref_loc(qs, ref, pos, NULL, world, cell);
}

static int ref_enable_state(const OskQuestSys *qs, u32 ref, int root_initial) {
    int invert = 0;
    for (int depth = 0; ref && depth < 8; depth++) {
        const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
        if (osk_q_ref_gone(qs, ref)) return invert ? OSK_QREF_ENABLED : OSK_QREF_DISABLED;
        if (r && (r->flags & RS_DISABLED_SET)) return ((r->flags & RS_DISABLED) != 0) ^ invert ? OSK_QREF_DISABLED : OSK_QREF_ENABLED;
        const OskRecRefLoc *l = osk_q_refl(qs, ref);
        if (!l) return OSK_QREF_DEFAULT;
        if (!l->enable_parent) {
            /* root of an XESP chain: its initial state decides the children (CWWhiterunAttackSiegeEnabler starts
             * disabled, so the siege smoke parented to it via CWOutsideFires is hidden at game start). A ref without
             * an enable parent keeps its own flag (DEFAULT). */
            if (!depth && !root_initial) return OSK_QREF_DEFAULT;
            return ((l->flags & OSK_REFL_INITIALLY_DISABLED) != 0) ^ invert ? OSK_QREF_DISABLED : OSK_QREF_ENABLED;
        }
        invert ^= (int)(l->enable_flags & 1); /* child = parent XOR opposite */
        ref = l->enable_parent;
    }
    return OSK_QREF_DEFAULT;
}
int osk_quest_ref_enable_state(const OskQuestSys *qs, u32 ref) { return ref_enable_state(qs, ref, 0); }
int osk_quest_ref_resolved_state(const OskQuestSys *qs, u32 ref) { return ref_enable_state(qs, ref, 1); }

u32 osk_quest_ref_place_count(const OskQuestSys *qs, u32 ref) {
    const RefState *r = qs && ref ? osk_q_ref((OskQuestSys *)qs, ref, 0) : NULL;
    return r ? RS_PLACE(r->flags) : 0;
}
int osk_quest_ref_moved(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u32 *world, u32 *cell) {
    const RefState *r = ref == OSK_PLAYER_REF ? NULL : osk_q_ref((OskQuestSys *)qs, ref, 0);
    if (!r || !(r->flags & RS_MOVED)) return 0;
    if (pos) memcpy(pos, r->pos, 12);
    if (rot) memcpy(rot, r->rot, 12);
    if (world) *world = r->world;
    if (cell) *cell = r->cell;
    return 1;
}

/* What a levelled list gives at the player's level: an LVLN an NPC_, an LVLI an item (lists in lists too). 0 = nothing
 * (its chance of none, or every entry is above the player's level); any other form, or a list without its record, is
 * itself. The random numbers are the scripts' (saved with the game). */
static u32 from_levelled_list(OskQuestSys *qs, u32 form) {
    enum { MAX_ENTRIES = 128 };
    const u32 npcs = OSK_FOURCC('L', 'V', 'L', 'N'), items = OSK_FOURCC('L', 'V', 'L', 'I');
    u32 kind = osk_q_fdir(qs, form), e[MAX_ENTRIES][3];
    if ((kind != npcs && kind != items) || !qs->cb.form_row || !qs->cb.form_list) return form;
    const s32 pl = osk_q_actor_level(qs, OSK_PLAYER_REF);
    const u32 level = pl > 1 ? (u32)pl : 1u;
    for (int depth = 0; kind == npcs || kind == items; depth++, kind = osk_q_fdir(qs, form)) {
        OskRecLvl l;
        if (depth > 8) return 0;
        if (!qs->cb.form_row(qs->cb.user, kind, form, &l, sizeof l)) return depth ? 0 : form;
        u32 n = qs->cb.form_list(qs->cb.user, kind, l.entries, 3, e[0], MAX_ENTRIES);
        u32 af = 0; /* Leveled*.AddForm: what scripts added counts like the list's own entries */
        s32 alv = 1, ac = 1;
        for (u32 i = 0, m = osk_quest_leveled_added(qs, form, 0, &af, &alv, &ac); i < m && n < MAX_ENTRIES; i++) {
            osk_quest_leveled_added(qs, form, i, &af, &alv, &ac);
            if (af) e[n][0] = alv > 1 ? (u32)alv : 1u, e[n][1] = af, e[n][2] = ac > 1 ? (u32)ac : 1u, n++;
        }
        const f32 none = l.global ? osk_quest_global(qs, l.global) : (f32)l.chance_none;
        u32 top = 0, fits = 0, r = osk_script_rng_state(qs->vm);
        for (int k = 0; k < 2; k++) r ^= r << 13, r ^= r >> 17, r ^= r << 5;
        osk_script_seed(qs->vm, r);
        if ((f32)(r % 100u) < none) return 0;
        for (u32 i = 0; i < n; i++) if (e[i][0] <= level && e[i][0] > top) top = e[i][0];
        for (u32 i = 0; i < n; i++) fits += e[i][0] <= level && ((l.flags & 1u) || e[i][0] == top);
        if (!fits) return 0;
        u32 pick = (r >> 8) % fits, got = 0;
        for (u32 i = 0; i < n && !got; i++)
            if (e[i][0] <= level && ((l.flags & 1u) || e[i][0] == top) && pick-- == 0) got = e[i][1];
        form = got;
    }
    return form;
}

u32 osk_q_place(OskQuestSys *qs, u32 base, u32 at_ref) {
    if (!(base = from_levelled_list(qs, base))) return 0;
    u32 f = qs->next_dyn++;
    RefState *r = osk_q_ref(qs, f, 1);
    if (!r) return 0;
    r->flags = RS_DYNAMIC | RS_MOVED;
    r->base = base;
    osk_q_item_base(qs, f, NULL); /* a quest's reward may be a levelled list: what it gives is decided here */
    r = osk_q_ref(qs, f, 1);
    if (!r) return 0;
    osk_q_ref_loc(qs, at_ref, r->pos, r->rot, &r->world, &r->cell);
    return f;
}

void osk_quest_sys_set_player(OskQuestSys *qs, const f32 pos[3], u32 world, u32 interior_cell) {
    if (qs->player_move_pending) { /* a script MoveTo'd the player: ignore the old position until the game is there */
        f32 dx = pos[0] - qs->player_pos[0], dy = pos[1] - qs->player_pos[1];
        if (dx * dx + dy * dy > 512.f * 512.f || interior_cell != qs->player_cell) { qs->player_move_pending--; return; }
        qs->player_move_pending = 0;
    }
    const u32 w = qs->player_world, c = qs->player_cell;
    memcpy(qs->player_pos, pos, 12);
    qs->player_world = world;
    qs->player_cell = interior_cell;
    if ((w || c) && (c != interior_cell || (!c && w != world))) osk_q_ai_player_left(qs, w, c);
}

u64 osk_quest_sys_menu_update(OskQuestSys *qs, f32 real_dt, u32 budget_us) {
    if (!qs) return 0;
    osk_script_set_menu_mode(qs->vm, 1);
    osk_script_tick_real(qs->vm, real_dt); /* Utility.WaitMenuMode threads wake; Utility.Wait ones stay put (dt 0) */
    return osk_script_run(qs->vm, 0.f, budget_us, 0);
}

u64 osk_quest_sys_update(OskQuestSys *qs, f32 dt, u32 budget_us) {
    u64 t0 = osk_time_us();
    if (dt > 0) osk_script_set_menu_mode(qs->vm, 0);
    if (!qs->clock_external) qs->game_days += (double)dt * qs->cfg.timescale / 86400.0; /* else the game's clock (sync_clock) */
    qs->fx_clock += dt; /* T-QUEST6: real seconds (recent magic effects) */
    osk_q_live_step(qs, dt);
    /* again only once a sixteenth of the table has come on top of what the last pass had to keep (the cell-load pass walks
     * the table in its second half only: not moved then) */
    const int walked = qs->cl_active && qs->cl_mnext;
    if (qs->ref_used * 8 >= qs->ref_cap * 5 && qs->ref_used >= qs->ref_kept + qs->ref_cap / 16 && !walked) {
        osk_q_refs_reclaim(qs);
        refs_make_room(qs, qs->ref_used);
        qs->ref_kept = qs->ref_used;
    }
    if (qs->kv_used * 8 >= qs->kv_cap * 5 && !walked) kv_make_room(qs, qs->kv_used);
    if (qs->nstop_clear) stop_clear_step(qs, dt);
    if (qs->nfading) osk_q_fading_step(qs, dt);
    if (qs->sleep_stop && !--qs->sleep_stop) osk_quest_sleep_event(qs, 0, 0.f, 0.f);
    osk_quest_scenes_update(qs, dt);
    u64 t1 = osk_time_us();
    qs->reserves = 1;
    qs->start_left_us = (s32)qs->cfg.start_slice_us; /* T-QSPIKE: start work allowed in this update period */
    osk_q_start_jobs_run(qs);
    u64 t2 = osk_time_us();
    osk_q_slides_step(qs, dt);
    osk_q_more_step(qs, dt);
    osk_q_los_step(qs, dt);
    osk_q_stats_step(qs);
    osk_quest_ai_update(qs, dt); /* T-QUEST: packages, trigger volumes, emulated animation events */
    u64 t3 = osk_time_us();
    osk_script_set_game_hours(qs->vm, qs->game_days * 24.0); /* T-QUEST2: game-time timers */
    u64 n = osk_script_run(qs->vm, dt, budget_us, 0);
    u64 t4 = osk_time_us();
    qs->upd_us[0] = (u32)(t1 - t0); /* T-QSPIKE: last update's parts (osk_quest_update_parts) */
    qs->upd_us[1] = (u32)(t2 - t1);
    qs->upd_us[2] = (u32)(t3 - t2);
    qs->upd_us[3] = (u32)(t4 - t3);
    return n;
}

f32 osk_quest_wait(OskQuestSys *qs, f32 hours) {
    if (hours > 0 && !qs->clock_external) qs->game_days += (double)hours / 24.0;
    return hours;
}
f32 osk_quest_next_game_timer_hours(const OskQuestSys *qs, u32 form) {
    double t = osk_script_next_game_timer(qs->vm, form);
    if (t < 0) return -1.f;
    double d = t - qs->game_days * 24.0;
    return d > 0 ? (f32)d : 0.f;
}

/* ---------------------------------------------------------------- quests */
static const OskRecQust *qrow(const OskQuestSys *qs, u32 quest, int *idx) {
    int i = osk_q_index(qs, quest);
    if (idx) *idx = i;
    return i < 0 ? NULL : &qs->qrows[i];
}

int osk_q_alias_filled_index(const OskQuestSys *qs, u32 quest, u32 alias_id, u32 *abs_index) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return 0;
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++)
        if (a[i].id == alias_id) { *abs_index = q->aliases.first + i; return 1; }
    return 0;
}

u32 osk_quest_alias_slot(const OskQuestSys *qs, u32 quest, u32 alias_id) {
    u32 k;
    return osk_q_alias_filled_index(qs, quest, alias_id, &k) ? k + 1u : 0;
}
u32 osk_quest_alias_slot_ref(const OskQuestSys *qs, u32 slot) { return slot ? qs->alias_fill[slot - 1u] : 0; }
u32 osk_quest_alias_ref(const OskQuestSys *qs, u32 quest, u32 alias_id) {
    u32 k;
    return osk_q_alias_filled_index(qs, quest, alias_id, &k) ? qs->alias_fill[k] : 0;
}

/* T-QUEST8: "force into alias when filled" (ALFI: CW03's BalgruufAlive / BalgruufDead into Balgruuf) */
static void force_into(OskQuestSys *qs, u32 quest, u32 alias_id, u32 form, int depth) {
    const OskRecList *l = qs->t.qafi && form && depth < 4 ? (const OskRecList *)osk_rec_find(qs->t.qafi, quest) : NULL;
    const u32 *e = l ? osk_rec_list(qs->t.qafi, *l, 2) : NULL;
    for (u32 i = 0; e && i < l->count; i++) {
        u32 k;
        if (e[2 * i] != alias_id || !osk_q_alias_filled_index(qs, quest, e[2 * i + 1], &k)) continue;
        if (!qs->alias_fill[k]) qs->st.aliases_filled++;
        if (qs->alias_fill[k] != form) osk_q_alias_joins(qs, k, form);
        qs->alias_fill[k] = form;
        qs->alias_gen++;
        force_into(qs, quest, e[2 * i + 1], form, depth + 1);
    }
}
void osk_quest_alias_force(OskQuestSys *qs, u32 quest, u32 alias_id, u32 form) {
    u32 k;
    if (!osk_q_alias_filled_index(qs, quest, alias_id, &k)) return;
    int qi = osk_q_index(qs, quest);
    /* T-QUEST8: filled for the next run while the last run's fills wait to be cleared (osk_quest_stop) */
    if (form && qi >= 0 && (qs->qstate[qi].flags & QS_CLEARING)) clear_fills(qs, (u32)qi);
    if (form && !qs->alias_fill[k]) qs->st.aliases_filled++;
    if (form && qs->alias_fill[k] != form) osk_q_alias_joins(qs, k, form);
    qs->alias_fill[k] = form;
    qs->alias_gen++;
    force_into(qs, quest, alias_id, form, 0);
}

/* Location-ref-type lookup in a location's LCSR list. T-QUEST8: for alias `al` of `q`: a ref another alias of the quest
 * holds is taken (the 25 bandits of Fort Hraggstad, CW01A), unless the alias allows reuse; a living, enabled one first. */
static u32 lctn_ref_of_type(OskQuestSys *qs, u32 loc, const OskRecQust *q, const OskRecQuestAlias *al) {
    if (!qs->t.lctn || !loc) return 0;
    const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc);
    if (!l) return 0;
    const u32 *e = osk_q_list(qs->t.lctn, l->refs, 2);
    u32 gone = 0, best = 0;
    f32 at = 1e30f;
    for (u32 i = 0; i < l->refs.count; i++) { /* one of them by chance, as in the original */
        const u32 f = e[2 * i + 1];
        if (e[2 * i] != al->ref_type) continue;
        int used = 0;
        for (u32 k = 0; !used && k < q->aliases.count && !(al->flags & OSK_QALIAS_F_ALLOW_REUSE); k++)
            used = qs->alias_fill[q->aliases.first + k] == f;
        if (used || !osk_q2_alias_free(qs, al, f, 1)) continue;
        if (osk_q_ref_dead(qs, f) || osk_quest_ref_disabled(qs, f)) {
            if (!gone) gone = f;
            continue;
        }
        const f32 d = osk_q_rand01(qs);
        if (d < at) at = d, best = f;
    }
    return best ? best : gone;
}

/* T-QUEST8: GetRefTypeAliveCount / GetRefTypeDeadCount: the location's actors of a ref type that live (are there), or died
 * (the bandits of Fort Hraggstad, CW00A; the garrisons of the war) */
u32 osk_q_reftype_count(OskQuestSys *qs, u32 loc, u32 ref_type, int dead) {
    if (!qs->t.lctn || !loc) return 0;
    const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc);
    if (!l) return 0;
    const u32 *e = osk_q_list(qs->t.lctn, l->refs, 2);
    u32 n = 0;
    for (u32 i = 0; i < l->refs.count; i++) {
        if (e[2 * i] != ref_type) continue;
        if (osk_q_ref_dead(qs, e[2 * i + 1])) n += dead != 0;
        else n += !dead && !osk_quest_ref_disabled(qs, e[2 * i + 1]);
    }
    return n;
}

static void undo_set(u8 *bits, u32 i) { if (i < OSK_Q_UNDO_BITS) bits[i >> 3] |= (u8)(1u << (i & 7)); }
static int undo_get(const u8 *bits, u32 i) { return i < OSK_Q_UNDO_BITS && (bits[i >> 3] >> (i & 7)) & 1; }
/* Fills the quest's aliases in order (pass 0: everything but created refs, pass 1: created refs), resuming at
 * j->pass / j->alias. Returns 1 when done, 0 when the deadline (0 = none) passed. qs->cur_event / fill_gen are the
 * caller's (the job's). */
static int fill_aliases(OskQuestSys *qs, QStartJob *j, u64 deadline) {
    const int qi = j->qi;
    const OskRecQust *q = &qs->qrows[qi];
    u32 quest = qs->qkeys[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    /* (an alias others are forced into may still get its reference from one further down) */
    const int early = !qs->cfg.lenient_alias_fill && quest != 0x0003372Bu && !(qs->t.qafi && osk_rec_find(qs->t.qafi, quest));
    for (; j->pass < 2; j->pass++, j->alias = 0) {
        for (; j->alias < q->aliases.count; j->alias++) {
            const u32 i = j->alias;
            u32 *fill = &qs->alias_fill[q->aliases.first + i];
            if (*fill) continue;
            if (deadline && !j->scan.active && osk_time_us() >= deadline) return 0;
            u32 f = a[i].resolved;
            if (a[i].fill == OSK_QFILL_LOC_ALIAS_REF && qs->t.lctn && osk_quest_alias_ref(qs, quest, (u32)a[i].alias_ref)) f = 0; /* T-QUEST8: the converter's is the first of its type, not one of its own */
            if (a[i].fill == OSK_QFILL_EXTERNAL) {
                /* Live external quest alias takes precedence over static converter guess */
                u32 ext = osk_quest_alias_ref(qs, a[i].ext_quest, (u32)a[i].alias_ref);
                if (ext || osk_quest_is_running(qs, a[i].ext_quest)) f = ext;
            } else if (a[i].fill == OSK_QFILL_LOC_OF_ALIAS) {
                /* Live location of referenced alias takes precedence over static converter guess */
                const u32 r = osk_quest_alias_ref(qs, quest, (u32)a[i].alias_ref);
                if (r) {
                    const OskRecRefLoc *l = osk_q_refl(qs, r);
                    u32 loc = osk_q_ref_location(qs, r);
                    if (!loc && l) loc = l->location;
                    if (!loc && osk_q_fdir(qs, r) == OSK_FOURCC('L', 'C', 'T', 'N')) loc = r;
                    /* with a keyword: the nearest one up from there that has it ("the Hold of the centre marker") */
                    if (a[i].ref_type) loc = osk_q_loc_up_kw(qs, loc, a[i].ref_type);
                    if (loc || qs->t.refl || qs->wf.location) f = loc;
                }
            }
            if (!f && a[i].fill != OSK_QFILL_EXTERNAL && a[i].fill != OSK_QFILL_LOC_OF_ALIAS) {
                switch (a[i].fill) {
                case OSK_QFILL_UNIQUE_ACTOR: if (a[i].unique_actor == 0x7u) f = OSK_PLAYER_REF; break; /* T-QUEST8: the player's record has no placed ref */
                case OSK_QFILL_LOC_ALIAS_REF:
                    f = lctn_ref_of_type(qs, osk_quest_alias_ref(qs, quest, (u32)a[i].alias_ref), q, &a[i]);
                    break;
                case OSK_QFILL_CREATED:
                    if (j->pass == 1 && a[i].create_obj) {
                        s16 at = (s16)(a[i].create_at & 0xFFFF);
                        u32 at_ref = at >= 0 ? osk_quest_alias_ref(qs, quest, (u32)at) : 0;
                        if (!osk_q2_alias_fits(qs, qi, &a[i], at_ref ? at_ref : OSK_PLAYER_REF)) break; /* (one of Sorine's six schematics a time: DLC1RH05RunCount) */
                        f = osk_q_place(qs, a[i].create_obj, at_ref ? at_ref : OSK_PLAYER_REF);
                        /* T-QUEST4: ALCA flag 0x8000 "In": created in the alias's inventory (C00's gear, the bard
                         * instruments, Favor quest items), not next to it */
                        /* (start_finish puts it in: a start that fails gives nobody anything) */
                    }
                    break;
                case OSK_QFILL_CONDITIONS: case OSK_QFILL_FROM_EVENT:
                    if (j->pass == 0 && !osk_q2_fill_alias_step(qs, qi, &a[i], &j->scan, deadline, &f)) return 0;
                    break;
                default: break;
                }
            }
            if (f && (a[i].fill == OSK_QFILL_FORCED_REF || a[i].fill == OSK_QFILL_SPECIFIC_LOC || a[i].fill == OSK_QFILL_UNIQUE_ACTOR) &&
                (!osk_q2_alias_free(qs, &a[i], f, a[i].fill == OSK_QFILL_UNIQUE_ACTOR) || !osk_q2_alias_fits(qs, qi, &a[i], f))) f = 0;
            if (f) {
                *fill = f;
                qs->alias_gen++;
                qs->st.aliases_filled++;
                force_into(qs, quest, a[i].id, f, 0);
                if (a[i].kind == OSK_QALIAS_REF && (a[i].flags & OSK_QALIAS_F_INITIALLY_DISABLED)) {
                    RefState *r = osk_q_ref(qs, f, 1);
                    if (r && (r->flags & (RS_DISABLED_SET | RS_DISABLED)) != (RS_DISABLED_SET | RS_DISABLED)) {
                        undo_set(j->undo.disabled, i);
                        if (r->flags & RS_DISABLED_SET) undo_set(j->undo.was_set, i);
                        r->flags |= RS_DISABLED_SET | RS_DISABLED;
                        osk_q_ref_said(qs, f);
                    }
                }
            } else if (early && (a[i].fill == OSK_QFILL_CONDITIONS || a[i].fill == OSK_QFILL_FROM_EVENT) && !(a[i].flags & OSK_QALIAS_F_OPTIONAL))
                return 1; /* required and nobody fits: the rest need not be looked for */
        }
    }
    return 1;
}

static int fill_aliases_run(OskQuestSys *qs, QStartJob *j, u64 deadline) {
    const int was = qs->filling;
    qs->filling = j->qi + 1;
    const int done = fill_aliases(qs, j, deadline);
    qs->filling = was;
    return done;
}

static void send_oninit(OskQuestSys *qs, int qi) {
    if (qs->n_oninit == OSK_SCR_NONE) return;
    const OskRecQust *q = &qs->qrows[qi];
    u32 quest = qs->qkeys[qi];
    osk_script_send_event(qs->vm, osk_script_obj(quest, 0), qs->n_oninit, NULL, 0);
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++)
        osk_script_send_event(qs->vm, osk_script_obj(quest, (u16)(a[i].id + 1)), qs->n_oninit, NULL, 0);
}

/* T-QUEST8: the alias fills of a stopped quest go a moment after it stopped, not at once: its last fragments (the shut
 * down stage, the fragment that called Stop) still run and use them. */
#define STOP_CLEAR_SECONDS 5.f
/* A quest whose letter or note speaks of its aliases ("the bandits at <Alias=BountyLocation>"): he may read it any time later. */
static int has_note(const OskQuestSys *qs, u32 qi) {
    const OskRecQust *q = &qs->qrows[qi];
    for (u32 i = 0; qs->wf.names_aliases && i < q->aliases.count; i++) {
        const u32 f = qs->alias_fill[q->aliases.first + i], base = f ? osk_q_ref_base(qs, f) : 0;
        if (base && qs->wf.names_aliases(qs->wf.user, base)) return 1;
    }
    return 0;
}
static void clear_fills(OskQuestSys *qs, u32 qi) {
    const OskRecQust *q = &qs->qrows[qi];
    const int shown = *osk_q_str(qs, q->name) != 0 || has_note(qs, qi);
    for (u32 i = 0; i < q->aliases.count; i++) {
        u32 *f = &qs->alias_fill[q->aliases.first + i], *was = shown && *f ? osk_q_kv(qs, KV_WASALIAS, qs->qkeys[qi], i, 1) : NULL;
        const u32 base = was && *f >= OSK_DYN_REF_BASE ? osk_q_ref_base(qs, *f) : 0; /* (what a quest made may be gone by then) */
        if (was) *was = base ? base : *f;
        *f = 0;
    }
    qs->alias_gen++;
    qs->qstate[qi].flags &= (u16)~QS_CLEARING;
}
static void stop_clear_drop(OskQuestSys *qs, u32 k) { qs->stop_clear[k] = qs->stop_clear[--qs->nstop_clear]; }
static void stop_clear_later(OskQuestSys *qs, u32 qi) {
    if (qs->qstate[qi].flags & QS_CLEARING) return;
    if (qs->nstop_clear == OSK_Q_STOP_CLEARS) { /* full: the one that waited longest goes now */
        u32 k = 0;
        for (u32 i = 1; i < qs->nstop_clear; i++) if (qs->stop_clear[i].left < qs->stop_clear[k].left) k = i;
        clear_fills(qs, qs->stop_clear[k].qi);
        stop_clear_drop(qs, k);
    }
    qs->qstate[qi].flags |= QS_CLEARING;
    qs->stop_clear[qs->nstop_clear].qi = qi, qs->stop_clear[qs->nstop_clear].stack = 0;
    qs->stop_clear[qs->nstop_clear++].left = STOP_CLEAR_SECONDS;
}
/* The shut down stage's script is heard out however long it waits: a wayside encounter's stays for its people to be out of
 * sight (DeleteWhenAble) and only then arms its trigger again. Without the trigger nothing ever happened there any more. */
static void stop_clear_wait(OskQuestSys *qs, u32 qi, u32 stack) {
    for (u32 k = 0; stack && k < qs->nstop_clear; k++) if (qs->stop_clear[k].qi == qi) qs->stop_clear[k].stack = stack;
}
int osk_q_stopping(const OskQuestSys *qs, int qi) {
    for (u32 k = 0; qi >= 0 && (qs->qstate[qi].flags & QS_CLEARING) && k < qs->nstop_clear; k++)
        if (qs->stop_clear[k].qi == (u32)qi) return qs->stop_clear[k].stack && osk_script_stack_alive(qs->vm, qs->stop_clear[k].stack);
    return 0;
}
static void stop_clear_step(OskQuestSys *qs, f32 dt) {
    for (u32 k = 0; k < qs->nstop_clear;) {
        u32 qi = qs->stop_clear[k].qi;
        if (!(qs->qstate[qi].flags & QS_CLEARING)) { stop_clear_drop(qs, k); continue; }
        if ((qs->stop_clear[k].left -= dt) > 0.f || (qs->stop_clear[k].stack && osk_script_stack_alive(qs->vm, qs->stop_clear[k].stack))) { k++; continue; }
        clear_fills(qs, qi);
        stop_clear_drop(qs, k);
    }
}
/* T-QUEST8: a quest that ran before starts over, as in the game: stages, objectives and the complete / failed flags are
 * reset, the aliases filled again and its scripts begin with their initial variables (the Companions' radiant jobs,
 * bounties and world encounters run many times and never reset themselves: IsAccepted would stay true, the new target
 * would be the old one, and stages done once could never be set again). */
static void restart_reset(OskQuestSys *qs, u32 qi, QStartUndo *un) {
    const OskRecQust *q = &qs->qrows[qi];
    un->restarted = 1;
    un->stage = qs->qstate[qi].stage;
    memcpy(un->objectives, &qs->obj_state[q->objectives.first], q->objectives.count < sizeof un->objectives ? q->objectives.count : sizeof un->objectives);
    for (u32 i = 0; i < q->stages.count; i++) {
        u32 b = q->stages.first + i;
        if ((qs->stage_done[b >> 3] >> (b & 7)) & 1) undo_set(un->stages, i);
        qs->stage_done[b >> 3] &= (u8)~(1u << (b & 7));
    }
    memset(&qs->obj_state[q->objectives.first], 0, q->objectives.count);
    qs->journal_gen++;
    if (qs->qstate[qi].flags & QS_COMPLETED) qs->done_again[qs->ndone_again++ % 8] = qs->qkeys[qi];
    qs->qstate[qi].stage = 0;
    qs->qstate[qi].flags &= (u16)~(QS_COMPLETED | QS_FAILED | QS_TOLD);
}
/* ... and its scripts, once the start is certain: their variables could not be put back */
static void restart_scripts(OskQuestSys *qs, u32 qi) {
    const OskRecQust *q = &qs->qrows[qi];
    if (qs->bind && (qs->qstate[qi].flags & QS_ATTACHED)) {
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        osk_script_reinit_object(qs->vm, qs->qkeys[qi], 0);
        for (u32 i = 0; i < q->aliases.count; i++) osk_script_reinit_object(qs->vm, qs->qkeys[qi], (u16)(a[i].id + 1));
        osk_script_reapply_bound(qs->vm, qs->bind, qs->qkeys[qi]);
    }
}

/* The quest is running from here on (conditions, IsRunning, the story manager's "not running" check). */
static void start_begin(OskQuestSys *qs, int qi, QStartJob *j, const OskStoryEvent *ev) {
    const u16 prev = qs->qstate[qi].flags;
    if (qs->qstate[qi].flags & QS_CLEARING) clear_fills(qs, (u32)qi); /* T-QUEST8: the last run's fills */
    memset(j, 0, sizeof *j);
    const OskRecQust *q = &qs->qrows[qi];
    for (u32 i = 0; i < q->aliases.count; i++) if (qs->alias_fill[q->aliases.first + i]) undo_set(j->undo.kept, i);
    if (qs->qstate[qi].flags & QS_STARTED) restart_reset(qs, (u32)qi, &j->undo);
    qs->qstate[qi].start_aborted = 0;
    qs->qstate[qi].flags |= QS_RUNNING | QS_STARTED | QS_TOUCHED;
    qs->run_gen++;
    qs->journal_gen++;
    qs->st.quests_started++;
    j->qi = qi;
    j->gen = ++qs->fill_gen_next; /* new candidate cache (osk_q2_fill_alias) */
    j->prev_flags = (u16)(prev & ~(u16)(QS_CLEARING | QS_STARTING));
    if (ev) { j->ev = *ev; j->has_ev = 1; }
}

/* "The reference of this type in that location", where the location is always the same one and the tables hold no list of
 * references for it at all: no world could ever fill the alias, so the list is what is missing, not the reference. (An
 * override of a location that only adds to its lists replaces them in the converted table: Update.esm's Thalmor Embassy
 * and Windhelm.) The quest starts without it. */
static int refs_not_known(const OskQuestSys *qs, int qi, const OskRecQuestAlias *al) {
    if (al->fill != OSK_QFILL_LOC_ALIAS_REF || !qs->t.lctn) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++) {
        if (a[i].kind != OSK_QALIAS_LOC || (s32)a[i].id != al->alias_ref) continue;
        const u32 loc = a[i].fill == OSK_QFILL_SPECIFIC_LOC ? qs->alias_fill[q->aliases.first + i] : 0;
        const OskRecLctn *l = loc ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
        return l && !l->refs.count;
    }
    return 0;
}
/* A required alias (not "Optional") that stayed empty: the quest does not start (Quest.Start() returns false, the story
 * manager tries its next node). Returns that alias's index + 1, 0 = all filled. MQ101 is exempt (the opening must run:
 * some of its fills are the converter's best guess), and OskQuestConfig.lenient_alias_fill turns the check off. */
static u32 required_alias_missing(const OskQuestSys *qs, int qi) {
    if (qs->cfg.lenient_alias_fill || qs->qkeys[qi] == 0x0003372Bu) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++)
        if (!(a[i].flags & OSK_QALIAS_F_OPTIONAL) && !qs->alias_fill[q->aliases.first + i] && !refs_not_known(qs, qi, &a[i])) return i + 1;
    return 0;
}

/* Undoes start_begin + the fills of a start whose required alias stayed empty: the quest is as it was before. */
static void start_abort(OskQuestSys *qs, const QStartJob *j, u32 missing) {
    const int qi = j->qi;
    const QStartUndo *un = &j->undo;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++) {
        u32 *fill = &qs->alias_fill[q->aliases.first + i];
        if (!*fill || undo_get(un->kept, i)) continue;
        RefState *r = osk_q_ref(qs, *fill, 0);
        if (r && a[i].fill == OSK_QFILL_CREATED && *fill >= OSK_DYN_REF_BASE) r->flags |= RS_DELETED | RS_DISABLED_SET | RS_DISABLED; /* what the start created goes again */
        else if (r && undo_get(un->disabled, i)) r->flags &= ~(RS_DISABLED | (undo_get(un->was_set, i) ? 0u : (u32)RS_DISABLED_SET));
        *fill = 0;
        qs->st.aliases_filled--;
    }
    qs->alias_gen++;
    if (un->restarted) {
        for (u32 i = 0; i < q->stages.count; i++)
            if (undo_get(un->stages, i)) { const u32 b = q->stages.first + i; qs->stage_done[b >> 3] |= (u8)(1u << (b & 7)); }
        memcpy(&qs->obj_state[q->objectives.first], un->objectives, q->objectives.count < sizeof un->objectives ? q->objectives.count : sizeof un->objectives);
        qs->qstate[qi].stage = un->stage;
    }
    osk_q_bump_enable_gen(qs);
    qs->qstate[qi].flags = j->prev_flags;
    qs->qstate[qi].start_aborted = 1;
    qs->run_gen++;
    qs->journal_gen++;
    qs->st.quests_started--;
    qs->q2.starts_failed++;
    OSK_LOGI("quest: %s does not start: required alias %u is empty (%s, fill %u, flags %04x)", osk_quest_edid(qs, qs->qkeys[qi]),
             (unsigned)a[missing - 1].id, osk_q_str(qs, a[missing - 1].name), (unsigned)a[missing - 1].fill, (unsigned)a[missing - 1].flags);
    osk_trace("quest", "%s start failed alias %u", osk_quest_edid(qs, qs->qkeys[qi]), (unsigned)a[missing - 1].id);
}

/* Aliases are filled: scripts attach, OnInit, the story manager's OnStory* event (ev: the event that started it),
 * start-with-quest scenes, the startup stage. */
static void start_finish(OskQuestSys *qs, const QStartJob *j, const OskStoryEvent *ev) {
    const int qi = j->qi;
    QState *s = &qs->qstate[qi];
    u32 quest = qs->qkeys[qi];
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *al = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    if (j->undo.restarted) restart_scripts(qs, (u32)qi);
    for (u32 i = 0; i < q->aliases.count; i++) { /* created "in" another alias: it gets them now */
        const u32 f = qs->alias_fill[q->aliases.first + i];
        if (al[i].fill != OSK_QFILL_CREATED || f < OSK_DYN_REF_BASE || !((al[i].create_at >> 16) & 0x8000u) || undo_get(j->undo.kept, i)) continue;
        const s16 at = (s16)(al[i].create_at & 0xFFFF);
        const u32 at_ref = at >= 0 ? osk_quest_alias_ref(qs, quest, (u32)at) : 0;
        if (at_ref) osk_q_item_add(qs, at_ref, f, 1);
    }
    s->flags &= (u16)~QS_STARTING;
    if (qs->bind && !(s->flags & QS_ATTACHED)) {
        osk_script_attach_bound(qs->vm, qs->bind, quest);
        s->flags |= QS_ATTACHED;
    }
    send_oninit(qs, qi);
    if (ev) osk_q_story_script_event(qs, quest, ev);
    osk_q2_quest_started(qs, quest);
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    for (u32 i = 0; i < q->stages.count; i++)
        if (sg[i].flags & OSK_QSTAGE_F_START_UP) { osk_quest_set_stage(qs, quest, sg[i].index); break; }
    osk_q_story_quest_started(qs, quest);
}

/* Fills with the job's event and cache generation; returns 1 when the aliases are done. */
static int job_fill(OskQuestSys *qs, QStartJob *j, u64 deadline) {
    const OskStoryEvent *saved = qs->cur_event;
    u32 saved_gen = qs->fill_gen;
    qs->cur_event = j->has_ev ? &j->ev : NULL;
    qs->fill_gen = j->gen;
    u64 t0 = osk_time_us();
    int done = fill_aliases_run(qs, j, deadline);
    j->us += (u32)(osk_time_us() - t0);
    j->updates++;
    qs->cur_event = saved;
    qs->fill_gen = saved_gen;
    return done;
}

static void start_waiters_check(OskQuestSys *qs) {
    for (u32 w = 0; w < qs->nstart_waiters;) {
        int pending = 0;
        for (u32 k = 0; k < qs->nstart_jobs && !pending; k++) pending = qs->start_jobs[k].seq == qs->start_waiters[w].seq;
        if (pending) { w++; continue; }
        u32 stack = qs->start_waiters[w].stack;
        int ok = qs->start_waiters[w].ok;
        qs->start_waiters[w] = qs->start_waiters[--qs->nstart_waiters];
        osk_script_resume(qs->vm, stack, osk_script_bool(ok));
    }
}

static void job_done(OskQuestSys *qs, u32 k, int finish) {
    QStartJob j = qs->start_jobs[k];
    memmove(&qs->start_jobs[k], &qs->start_jobs[k + 1], (qs->nstart_jobs - k - 1) * sizeof(QStartJob));
    qs->nstart_jobs--;
    if (j.updates > qs->q2.start_updates_max) qs->q2.start_updates_max = j.updates;
    if (j.us > qs->q2.start_us_max) qs->q2.start_us_max = j.us;
    if (j.updates > 1)
        OSK_LOGI("quest: %s start finished over %u updates (alias fills %u us)", osk_quest_edid(qs, qs->qkeys[j.qi]), j.updates, j.us);
    int ok = 0;
    if (finish) {
        u32 miss = required_alias_missing(qs, j.qi);
        if (miss) start_abort(qs, &j, miss);
        else { start_finish(qs, &j, j.has_ev ? &j.ev : NULL); ok = 1; }
    }
    for (u32 w = 0; w < qs->nstart_waiters; w++) {
        if (qs->start_waiters[w].quest) {
            if (qs->start_waiters[w].quest == qs->qkeys[j.qi]) qs->start_waiters[w].ok = (u8)ok;
        } else if (ok && j.seq == qs->start_waiters[w].seq) {
            qs->start_waiters[w].ok = 1;
        }
    }
    if (j.has_walk) { /* the story event goes on: its other quests, or the next one when this start failed */
        const u32 was = j.walk.started, seq = qs->walk_seq;
        qs->walk_seq = j.walk.seq = j.seq;
        osk_q_story_resume(qs, &j.walk, qs->qkeys[j.qi], ok);
        qs->walk_seq = seq;
        for (u32 w = 0; w < qs->nstart_waiters && j.walk.started > was; w++)
            if (!qs->start_waiters[w].quest && j.seq == qs->start_waiters[w].seq) qs->start_waiters[w].ok = 1;
    }
    start_waiters_check(qs);
}

int osk_q_quest_ran(const OskQuestSys *qs, u32 quest) {
    int qi;
    return qrow(qs, quest, &qi) && (qs->qstate[qi].flags & QS_STARTED);
}

int osk_quest_start(OskQuestSys *qs, u32 quest) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q) return 0;
    QState *s = &qs->qstate[qi];
    if (s->flags & QS_STARTING) { osk_q_start_complete(qs, qi); return (s->flags & QS_RUNNING) != 0; }
    if (s->flags & QS_RUNNING) return 1;
    if ((q->flags & OSK_QUST_F_RUN_ONCE) && (s->flags & QS_STARTED)) return 0;
    QStartJob j;
    if (quest == 0x0003372Bu) { /* MQ101: the carts go in by the east gate (people open it on their way); its script shuts it */
        osk_quest_door_set_open(qs, 0x000AA79Fu, 1);
    }
    start_begin(qs, qi, &j, NULL);
    j.has_ev = 0;
    /* synchronous: the caller's story event (if any) stays current, as before T-QSPIKE */
    u32 saved_gen = qs->fill_gen;
    qs->fill_gen = j.gen;
    fill_aliases_run(qs, &j, 0);
    qs->fill_gen = saved_gen;
    u32 miss = required_alias_missing(qs, qi);
    if (miss) {
        start_abort(qs, &j, miss);
        return 0;
    }
    start_finish(qs, &j, qs->cur_event);
    return 1;
}

int osk_quest_start_at(OskQuestSys *qs, u32 quest, u32 loc) {
    const OskStoryEvent ev = {.type = OSK_FOURCC('C', 'L', 'O', 'C'), .ref1 = OSK_PLAYER_REF, .loc2 = loc}, *saved = qs->cur_event;
    qs->cur_event = &ev;
    const int r = osk_quest_start(qs, quest);
    qs->cur_event = saved;
    return r;
}
int osk_q_start_deferred(OskQuestSys *qs, u32 quest, const OskStoryEvent *ev) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q) return 0;
    QState *s = &qs->qstate[qi];
    if (!qs->cfg.start_slice_us || qs->nstart_jobs >= OSK_Q_START_JOBS || (s->flags & QS_RUNNING)) {
        const OskStoryEvent *saved = qs->cur_event;
        qs->cur_event = ev;
        int ok = osk_quest_start(qs, quest);
        qs->cur_event = saved;
        return ok && osk_quest_is_running(qs, quest);
    }
    if ((q->flags & OSK_QUST_F_RUN_ONCE) && (s->flags & QS_STARTED)) return 0;
    QStartJob *j = &qs->start_jobs[qs->nstart_jobs++];
    start_begin(qs, qi, j, ev);
    j->seq = qs->walk_seq ? qs->walk_seq : ++qs->start_seq;
    s->flags |= QS_STARTING;
    /* as much as the update period's budget allows right away: cheap starts finish inside the event, as before */
    osk_q_start_jobs_run(qs);
    if (s->flags & QS_STARTING) { qs->q2.starts_deferred++; return 2; }
    return !s->start_aborted && osk_quest_is_running(qs, quest);
}
void osk_q_start_walk(OskQuestSys *qs, u32 quest, SmWalk *w) {
    for (u32 k = 0; k < qs->nstart_jobs; k++) {
        QStartJob *j = &qs->start_jobs[k];
        if (qs->qkeys[j->qi] != quest) continue;
        if (!w->seq) w->seq = j->seq;
        j->walk = *w;
        j->has_walk = 1;
        return;
    }
}

static int start_wait_add(OskQuestSys *qs, u32 stack, u32 seq, u32 quest, int initial_ok) {
    if (!qs->nstart_jobs) return 0;
    if (qs->nstart_waiters >= OSK_Q_START_WAITERS) { osk_q_start_complete_all(qs); return 0; }
    qs->start_waiters[qs->nstart_waiters].stack = stack;
    qs->start_waiters[qs->nstart_waiters].seq = seq;
    qs->start_waiters[qs->nstart_waiters].quest = quest;
    qs->start_waiters[qs->nstart_waiters].ok = (u8)(initial_ok != 0);
    qs->nstart_waiters++;
    return 1;
}

int osk_q_start_script(OskQuestSys *qs, u32 quest, u32 stack) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q) return 0;
    QState *s = &qs->qstate[qi];
    if (s->flags & QS_STARTING) { /* already starting: wait with it */
        u32 wseq = qs->start_seq;
        for (u32 k = 0; k < qs->nstart_jobs; k++)
            if (qs->start_jobs[k].qi == qi) { wseq = qs->start_jobs[k].seq; break; }
        return start_wait_add(qs, stack, wseq, quest, 0) ? -1 : !s->start_aborted;
    }
    if (!qs->cfg.start_slice_us || qs->nstart_jobs >= OSK_Q_START_JOBS || qs->nstart_waiters >= OSK_Q_START_WAITERS ||
        (s->flags & QS_RUNNING) || ((q->flags & OSK_QUST_F_RUN_ONCE) && (s->flags & QS_STARTED)))
        return osk_quest_start(qs, quest);
    QStartJob *j = &qs->start_jobs[qs->nstart_jobs++];
    start_begin(qs, qi, j, NULL);
    u32 jseq = ++qs->start_seq;
    j->seq = jseq;
    s->flags |= QS_STARTING;
    osk_q_start_jobs_run(qs);
    if (!(s->flags & QS_STARTING)) return !s->start_aborted;
    qs->q2.starts_deferred++;
    return start_wait_add(qs, stack, jseq, quest, 0) ? -1 : !s->start_aborted;
}

/* The start that comes next: one a script stands and waits for, else the oldest. On the Vita what the story manager looks for
 * (a companion's errand: every person of the game asked) took a minute of small shares, and all that time a script's own
 * Start() was in the queue behind it: the player cast "Vampire Lord" and nothing happened. */
static u32 job_next(const OskQuestSys *qs, int *waited) {
    for (u32 k = 0; k < qs->nstart_jobs; k++)
        for (u32 w = 0; w < qs->nstart_waiters; w++)
            if (qs->start_jobs[k].seq == qs->start_waiters[w].seq) return *waited = 1, k;
    return *waited = 0, 0;
}
#define START_WAITED_US 1000 /* a frame's share for those, at least */
void osk_q_start_jobs_run(OskQuestSys *qs) {
    int waited = 0;
    if (qs->start_busy || !qs->nstart_jobs || qs->start_left_us <= 0) return;
    qs->start_busy = 1;
    const s32 share = qs->start_left_us;
    u64 t0 = osk_time_us(), deadline;
    while (qs->nstart_jobs) {
        const u32 k = job_next(qs, &waited);
        deadline = t0 + (u64)(waited && share < START_WAITED_US ? START_WAITED_US : share);
        if (!job_fill(qs, &qs->start_jobs[k], deadline)) break;
        job_done(qs, k, 1); /* OnInit / startup stage may queue more starts (busy: they wait for the loop) */
        if (osk_time_us() >= deadline) break;
    }
    u32 us = (u32)(osk_time_us() - t0);
    qs->start_left_us -= (s32)us;
    if (us > qs->q2.start_run_us_max) qs->q2.start_run_us_max = us;
    qs->start_busy = 0;
}

void osk_q_start_complete(OskQuestSys *qs, int qi) {
    for (u32 k = 0; k < qs->nstart_jobs; k++) {
        if (qs->start_jobs[k].qi != qi) continue;
        job_fill(qs, &qs->start_jobs[k], 0);
        job_done(qs, k, 1);
        return;
    }
    qs->qstate[qi].flags &= (u16)~QS_STARTING; /* no job (should not happen) */
}

void osk_q_start_complete_all(OskQuestSys *qs) {
    while (qs->nstart_jobs) osk_q_start_complete(qs, qs->start_jobs[0].qi);
}

int osk_q_start_wait_ex(OskQuestSys *qs, u32 stack, int initial_ok) { /* for the start its event has just put in the queue, if any */
    u32 k = 0;
    while (k < qs->nstart_jobs && qs->start_jobs[k].seq != qs->start_seq) k++;
    if (k == qs->nstart_jobs) return 0;
    return start_wait_add(qs, stack, qs->start_seq, 0, initial_ok);
}


void osk_quest_sys_set_start_slice(OskQuestSys *qs, u32 us) {
    qs->cfg.start_slice_us = us;
    qs->start_left_us = 0; /* the new slice applies from the next update period */
    if (!us) osk_q_start_complete_all(qs);
}
void osk_quest_sys_set_repeatable(OskQuestSys *qs, int on) {
    qs->repeatable = on;
    if (on) qs->rng = 0x2545F491u;
    if (on && qs->cfg.start_slice_us) osk_quest_sys_set_start_slice(qs, 1000000000u);
}
int osk_quest_sys_repeatable(const OskQuestSys *qs) { return qs->repeatable; }
u32 osk_quest_starts_pending(const OskQuestSys *qs) { return qs->nstart_jobs; }
void osk_quest_update_parts(const OskQuestSys *qs, u32 out[4]) { memcpy(out, qs->upd_us, sizeof qs->upd_us); }

void osk_quest_stop(OskQuestSys *qs, u32 quest) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q || !(qs->qstate[qi].flags & QS_RUNNING)) return;
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE stop %s at stage %d", osk_quest_edid(qs, quest), (int)qs->qstate[qi].stage);
    if (qs->qstate[qi].flags & QS_STARTING) osk_q_start_complete(qs, qi); /* Skyrim: Stop waits for the start */
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    for (u32 i = 0; i < q->stages.count; i++)
        if ((sg[i].flags & OSK_QSTAGE_F_SHUT_DOWN) && !(qs->stage_done[(q->stages.first + i) >> 3] & (1u << ((q->stages.first + i) & 7)))) {
            osk_quest_set_stage(qs, quest, sg[i].index);
            break;
        }
    osk_script_drop_timers(qs->vm, quest); /* (Markarth's murder set a stage an hour after its end: it began anew, and DA10 waited for ever) */
    qs->qstate[qi].flags &= (u16)~QS_RUNNING;
    qs->run_gen++;
    qs->journal_gen++;
    stop_clear_later(qs, (u32)qi);
}

int osk_quest_set_stage(OskQuestSys *qs, u32 quest, u32 stage) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q) return 0;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    u32 k = 0;
    for (; k < q->stages.count; k++) if (sg[k].index == stage) break;
    if (k == q->stages.count) return 0;
    if (qs->qstate[qi].flags & QS_STARTING) osk_q_start_complete(qs, qi); /* startup stage and OnInit first */
    u32 bit = q->stages.first + k;
    int done = (qs->stage_done[bit >> 3] >> (bit & 7)) & 1;
    if (done && !(q->flags & OSK_QUST_F_ALLOW_REPEATED_STAGES)) return 0;
    QState *s = &qs->qstate[qi];
    osk_trace("stage", "%s %u", osk_quest_edid(qs, quest), (unsigned)stage);
    if (!(s->flags & QS_RUNNING)) {
        /* SetStage on a stopped quest starts it (start-up stage first, as the game does) */
        if (!osk_quest_start(qs, quest)) {
            /* A run-once quest that already ran cannot restart, but the stage still happens (done bit, log flags,
             * fragment) with the quest left stopped. MQ102A stage 30 shuts MQ101 down (1000) one fragment before
             * MQ102 stage 10 sets MQ101 900, the stage that completes "Unbound" (T-QUEST2). */
            if (!((q->flags & OSK_QUST_F_RUN_ONCE) && (s->flags & QS_STARTED))) return 0;
        } else {
            done = (qs->stage_done[bit >> 3] >> (bit & 7)) & 1;
            if (done && !(q->flags & OSK_QUST_F_ALLOW_REPEATED_STAGES)) return 1;
        }
    }
    qs->stage_done[bit >> 3] |= (u8)(1u << (bit & 7));
    /* the current stage (GetStage) only moves up: MQ101 sets 14 after 15 and its "GetStage >= 15" packages keep
     * running in the game; the lower stage still runs its fragment and counts as done */
    if ((s32)stage > s->stage) s->stage = (s32)stage;
    s->flags |= QS_TOUCHED;
    qs->journal_gen++;
    qs->st.stages_set++;
    /* Log entries (QSDT + CTDA): every entry whose conditions pass happens -- its flags and its fragment, in order.
     * MQ101 needs this: stage 250 log 0 (no conditions) displays "Escape Helgen", log 1 / 2 (FactionPath == 1 / 2)
     * start the Hadvar / Ralof keep scene; stage 10 log 0 (MQQuickstart == 0) is the normal cart, log 2 the shared
     * part. A stage with one entry runs its fragment whatever index the binding recorded (log -1), when its conditions
     * pass (a single entry has conditions too). */
    u32 pass_mask = 1; /* bit per log entry (stages have a handful) */
    u32 nlog = sg[k].log_count;
    if (nlog >= 1) {
        pass_mask = 0;
        const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
        const OskRecQuestLogCond *lc = qc ? (const OskRecQuestLogCond *)osk_rec_list(qs->t.qcnd, qc->logs, 4) : NULL;
        OskCondCtx ctx = {quest, OSK_PLAYER_REF, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
        for (u32 lg = 0; lg < nlog && lg < 32; lg++) {
            int pass = 1;
            for (u32 c = 0; lc && c < qc->logs.count; c++)
                if (lc[c].stage == stage && lc[c].log == lg) { pass = osk_quest_cond_eval(qs, lc[c].cond, &ctx); break; }
            if (pass) pass_mask |= 1u << lg;
        }
    }
    for (u32 lg = 0; lg < nlog && lg < 32; lg++) {
        if (!(pass_mask & (1u << lg))) continue;
        const OskRecQuestLog *e = (const OskRecQuestLog *)osk_q_list(qs->t.qust, q->logs, 4) + sg[k].log_first + lg;
        if (e->flags & OSK_QLOG_F_COMPLETE_QUEST) osk_q_quest_over(qs, (u32)qi, 0);
        if (e->flags & OSK_QLOG_F_FAIL_QUEST) osk_q_quest_over(qs, (u32)qi, 1);
    }
    if (qs->cfg.hooks.stage) qs->cfg.hooks.stage(qs->cfg.hooks.user, quest, stage);
    const int trace = getenv("OSK_QUEST_TRACE") != NULL;
    u32 last = 0;
    if (nlog < 2) {
        u32 sid = last = qs->bind && (pass_mask & 1u) ? osk_script_run_fragment_log(qs->vm, qs->bind, quest, OSK_SCR_FK_STAGE, (u16)stage, -1) : 0;
        if (sid) qs->st.fragments_started++;
        if (trace) OSK_LOGI("TRACE stage %s %u fragment %u", osk_quest_edid(qs, quest), stage, sid);
    } else {
        for (u32 lg = 0; lg < nlog && lg < 32; lg++) {
            if (!(pass_mask & (1u << lg))) continue;
            u32 sid = qs->bind ? osk_script_run_fragment_log(qs->vm, qs->bind, quest, OSK_SCR_FK_STAGE, (u16)stage, (s32)lg) : 0;
            if (sid) qs->st.fragments_started++, last = sid;
            if (trace) OSK_LOGI("TRACE stage %s %u log %u/%u fragment %u", osk_quest_edid(qs, quest), stage, lg, nlog, sid);
        }
        if (trace && !pass_mask) OSK_LOGI("TRACE stage %s %u: no log entry passes (%u)", osk_quest_edid(qs, quest), stage, nlog);
    }
    if (sg[k].flags & OSK_QSTAGE_F_SHUT_DOWN) {
        qs->journal_gen++;
        s->flags &= (u16)~QS_RUNNING;
        qs->run_gen++;
        stop_clear_later(qs, (u32)qi);
        stop_clear_wait(qs, (u32)qi, last);
    }
    osk_q_ai_on_stage_set(qs, quest);
    /* a log entry's "Next Quest" (NAM0) starts when the entry completes this quest */
    for (u32 lg = 0; lg < nlog && lg < 32; lg++) {
        if (!(pass_mask & (1u << lg))) continue;
        const OskRecQuestLog *e = (const OskRecQuestLog *)osk_q_list(qs->t.qust, q->logs, 4) + sg[k].log_first + lg;
        if (e->next_quest && e->next_quest != quest && (e->flags & OSK_QLOG_F_COMPLETE_QUEST) && !osk_quest_is_running(qs, e->next_quest))
            osk_quest_start(qs, e->next_quest);
    }
    return 1;
}

int osk_quest_get_stage(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    return qi < 0 ? 0 : qs->qstate[qi].stage;
}

int osk_quest_stage_done(const OskQuestSys *qs, u32 quest, u32 stage) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return 0;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    for (u32 k = 0; k < q->stages.count; k++)
        if (sg[k].index == stage) {
            u32 bit = q->stages.first + k;
            return (qs->stage_done[bit >> 3] >> (bit & 7)) & 1;
        }
    return 0;
}

u32 osk_quest_type(const OskQuestSys *qs, u32 quest) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    return q ? q->type : 0;
}
u32 osk_quest_journal_entry(const OskQuestSys *qs, u32 quest) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return 0;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    const OskRecQuestLog *lg = (const OskRecQuestLog *)osk_q_list(qs->t.qust, q->logs, 4);
    u32 text = 0;
    for (u32 k = 0; k < q->stages.count; k++) {
        u32 bit = q->stages.first + k;
        if (!((qs->stage_done[bit >> 3] >> (bit & 7)) & 1)) continue;
        for (u32 i = 0; i < sg[k].log_count && sg[k].log_first + i < q->logs.count; i++)
            if (lg[sg[k].log_first + i].text) {
                text = lg[sg[k].log_first + i].text;
                break;
            }
    }
    return text;
}
int osk_quest_active(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    return qi >= 0 && (qs->qstate[qi].flags & QS_ACTIVE);
}
void osk_quest_set_active(OskQuestSys *qs, u32 quest, int on) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0) return;
    qs->journal_gen++;
    if (on) qs->qstate[qi].flags |= QS_ACTIVE;
    else qs->qstate[qi].flags &= (u16)~QS_ACTIVE;
}
void osk_quest_fill_text(const OskQuestSys *qs, u32 quest, const char *in, char *out, u32 cap) { osk_q_subst_aliases(qs, quest, in, out, cap); }

int osk_quest_is_running(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    return qi >= 0 && (qs->qstate[qi].flags & QS_RUNNING);
}
int osk_quest_is_completed(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    return qi >= 0 && (qs->qstate[qi].flags & QS_COMPLETED);
}

static int obj_index(const OskQuestSys *qs, const OskRecQust *q, u32 objective) {
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
    for (u32 i = 0; i < q->objectives.count; i++) if (o[i].index == objective) return (int)i;
    return -1;
}

int osk_quest_objective_state(const OskQuestSys *qs, u32 quest, u32 objective) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return -1;
    int i = obj_index(qs, q, objective);
    return i < 0 ? -1 : qs->obj_state[q->objectives.first + (u32)i];
}

/* ---- news for the HUD ---- */
#define QUEST_MISC 6u /* it has no name in the HUD, only objectives */
static void news_add(OskQuestSys *qs, u32 quest, u32 kind, u32 objective) {
    char t[sizeof qs->news[0].text] = "";
    if (kind >= OSK_QNEWS_OBJECTIVE) osk_quest_objective_line(qs, quest, objective, t, sizeof t);
    else if (qrow(qs, quest, NULL)->name) osk_quest_fill_text(qs, quest, osk_quest_name(qs, quest), t, sizeof t);
    if (!t[0]) return;
    if (qs->nnews == OSK_QUEST_NEWS) memmove(qs->news, qs->news + 1, --qs->nnews * sizeof qs->news[0]);
    OskQuestNews *n = &qs->news[qs->nnews++];
    n->quest = quest, n->kind = kind;
    memcpy(n->text, t, sizeof t);
}
int osk_quest_news(OskQuestSys *qs, OskQuestNews *out) {
    if (!qs || !qs->nnews) return 0;
    *out = qs->news[0];
    memmove(qs->news, qs->news + 1, --qs->nnews * sizeof qs->news[0]);
    return 1;
}
/* TESV.exe 0x56eef0, 0x56bc90: once, a completed quest does not fail any more, and it is no longer the active one. */
void osk_q_quest_over(OskQuestSys *qs, u32 qi, int failed) {
    QState *s = &qs->qstate[qi];
    const OskRecQust *q = &qs->qrows[qi];
    if (s->flags & (failed ? QS_COMPLETED | QS_FAILED : QS_COMPLETED)) return;
    s->flags = (u16)((s->flags | QS_TOUCHED | (failed ? QS_FAILED : QS_COMPLETED)) & ~QS_ACTIVE);
    qs->journal_gen++;
    int shown = 0; /* (helpers with a name and no objective, "Riften Scripted Scene North Gate", are not told) */
    for (u32 i = 0; i < q->objectives.count; i++) shown |= qs->obj_state[q->objectives.first + i] & OSK_QOBJ_DISPLAYED;
    if (q->type != QUEST_MISC && shown) news_add(qs, qs->qkeys[qi], failed ? OSK_QNEWS_FAILED : OSK_QNEWS_COMPLETED, 0);
}
/* TESV.exe 0x737100: does an active quest show the way already? Then a new one does not become active by itself. */
static int follows_one(const OskQuestSys *qs) {
    for (u32 i = 0; i < qs->nquest; i++) {
        if ((qs->qstate[i].flags & (QS_RUNNING | QS_ACTIVE | QS_COMPLETED | QS_FAILED)) != (QS_RUNNING | QS_ACTIVE)) continue;
        const OskRecQust *q = &qs->qrows[i];
        int shown = 0, open = 0;
        for (u32 k = 0; k < q->objectives.count; k++) {
            const u8 o = qs->obj_state[q->objectives.first + k];
            shown |= o != 0, open |= o == OSK_QOBJ_DISPLAYED;
        }
        if (q->type == QUEST_MISC ? open : shown) return 1;
    }
    return 0;
}

/* Quest.SetObjectiveDisplayed / Completed / Failed (0x9156a0, 0x915590, 0x9157b0 and 0x5521f0). An objective is dormant, displayed,
 * completed or failed, and the last two whether it was displayed or not: one the player never got stays out of the journal.
 * Taking any of them back makes it dormant. Completed and failed ones stay so until they are displayed again. */
const char *osk_q_objective_set(OskQuestSys *qs, u32 quest, u32 objective, u32 bit, int on) {
    int qi;
    const OskRecQust *q = qrow(qs, quest, &qi);
    if (!q) return NULL;
    int i = obj_index(qs, q, objective);
    if (i < 0) return NULL;
    QState *s = &qs->qstate[qi];
    u8 *st = &qs->obj_state[q->objectives.first + (u32)i];
    const u8 before = *st, over = OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED;
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8) + i;
    const char *text = osk_q_str(qs, o->text);
    if (bit != OSK_QOBJ_COMPLETED && (s->flags & QS_COMPLETED)) return text;
    if (on && (bit == OSK_QOBJ_DISPLAYED ? (before & OSK_QOBJ_DISPLAYED) && on != 2 : (before & over) != 0)) return text;
    *st = (u8)(!on ? 0u : bit == OSK_QOBJ_DISPLAYED ? bit : bit | (before & OSK_QOBJ_DISPLAYED));
    if (*st == before && !on) return text;
    qs->journal_gen++;
    s->flags |= QS_TOUCHED;
    if (*st == OSK_QOBJ_DISPLAYED) {
        if (!(s->flags & QS_TOLD)) {
            if (q->type != QUEST_MISC) news_add(qs, quest, OSK_QNEWS_STARTED, 0), s->flags |= QS_TOLD;
            if (!follows_one(qs)) s->flags |= QS_ACTIVE;
        }
        news_add(qs, quest, OSK_QNEWS_OBJECTIVE, objective);
        qs->st.objectives_shown++;
        qs->hud_quest = quest;
        qs->hud_obj = objective;
    } else if (before == OSK_QOBJ_DISPLAYED && on && (!(s->flags & QS_COMPLETED) || q->type == QUEST_MISC))
        news_add(qs, quest, bit == OSK_QOBJ_COMPLETED ? OSK_QNEWS_OBJECTIVE_DONE : OSK_QNEWS_OBJECTIVE_FAILED, objective);
    if (bit == OSK_QOBJ_COMPLETED && on) qs->st.objectives_done++;
    if (*st == (OSK_QOBJ_COMPLETED | OSK_QOBJ_DISPLAYED) && *st != before && q->type == QUEST_MISC) osk_stat_add("Misc Objectives Completed", 1); /* each of them, and again (0x6a52f0) */
    if (qs->cfg.hooks.objective)
        qs->cfg.hooks.objective(qs->cfg.hooks.user, quest, objective, bit == OSK_QOBJ_DISPLAYED ? 1 : bit == OSK_QOBJ_COMPLETED ? 2 : 3, text);
    OSK_LOGI("quest %s: objective %u %s%s: %s", osk_quest_edid(qs, quest), objective,
             bit == OSK_QOBJ_DISPLAYED ? "displayed" : bit == OSK_QOBJ_COMPLETED ? "completed" : "failed", !on ? " (cleared)" : *st & OSK_QOBJ_DISPLAYED ? "" : " (never displayed)", text);
    return text;
}

f32 osk_quest_global(const OskQuestSys *qs, u32 glob) {
    if (qs->t.glob) {
        const OskRecTableHeader *h = hdr(qs->t.glob);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.glob + h->keys_offset);
        const OskRecGlob *row = (const OskRecGlob *)osk_rec_find(qs->t.glob, glob);
        (void)keys;
        if (row) return qs->glob_val[row - (const OskRecGlob *)((const u8 *)qs->t.glob + h->rows_offset)];
    }
    u32 *v = osk_q_kv((OskQuestSys *)qs, KV_GLOBAL_EXTRA, glob, 0, 0);
    f32 f = 0;
    if (v) memcpy(&f, v, 4);
    return f;
}

void osk_quest_set_global(OskQuestSys *qs, u32 glob, f32 v) {
    if (qs->t.glob) {
        const OskRecTableHeader *h = hdr(qs->t.glob);
        const OskRecGlob *row = (const OskRecGlob *)osk_rec_find(qs->t.glob, glob);
        if (row) {
            if (row->flags & OSK_GLOB_F_CONSTANT) return;
            if (row->type == 's' || row->type == 'l') v = (f32)(s32)v;
            f32 *at = &qs->glob_val[row - (const OskRecGlob *)((const u8 *)qs->t.glob + h->rows_offset)];
            if (*at != v && getenv("OSK_GLOBAL_TRACE")) OSK_LOGI("TRACE global %08X %.1f -> %.1f", glob, (double)*at, (double)v);
            *at = v;
            return;
        }
    }
    u32 *slot = osk_q_kv(qs, KV_GLOBAL_EXTRA, glob, 0, 1);
    if (slot) memcpy(slot, &v, 4);
}

const char *osk_quest_name(const OskQuestSys *qs, u32 quest) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return "";
    const char *n = osk_q_str(qs, q->name);
    return *n ? n : osk_q_str(qs, q->edid);
}
const char *osk_quest_edid(const OskQuestSys *qs, u32 quest) {
    const OskRecQust *q = qrow(qs, quest, NULL);
    return q ? osk_q_str(qs, q->edid) : "";
}

/* Name shown for an alias token: the filled ref's base NPC name / the location name / the alias name. */
static const char *ref_name(const OskQuestSys *qs, u32 ref, int base_only);
static int tok_ieq(const char *a, u32 alen, const char *b);
/* ALDN: what the alias calls whoever fills it ("<Alias=Player>'s Horse", "Jarl <BaseName>"). */
static const char *alias_calls(const OskQuestSys *qs, u32 quest, const OskRecQuestAlias *a, u32 ref) {
    static char ring[4][96];
    static u32 slot;
    const char *dn = a->display_name && qs->wf.form_name ? qs->wf.form_name(qs->wf.user, a->display_name) : NULL;
    if (!dn || !strchr(dn, '<')) return dn;
    char in[96], *out = ring[slot++ & 3u];
    snprintf(in, sizeof in, "%s", dn);
    osk_quest_subst_text(qs, quest, ref, in, out, sizeof ring[0]);
    return out;
}
const char *osk_quest_display_name(const OskQuestSys *qs, u32 ref) {
    const OskRecQuestAlias *best = NULL;
    u32 quest = 0;
    int pri = -1;
    if (!qs || !ref || ref == OSK_PLAYER_REF || !osk_quest_in_running_alias(qs, ref)) return "";
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        const OskRecQust *q = &qs->qrows[qi];
        if (!(qs->qstate[qi].flags & QS_RUNNING) || (int)q->priority <= pri) continue;
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++)
            if (a[i].display_name && qs->alias_fill[q->aliases.first + i] == ref) best = &a[i], quest = qs->qkeys[qi], pri = q->priority;
    }
    const char *n = best ? alias_calls(qs, quest, best, ref) : NULL;
    return n ? n : "";
}
/* <Alias.WORD=...>: how the text speaks of whoever fills the alias (TESV.exe 0x560f90): he/she, his/hers, the race, the short
 * name; any other word (<Alias.Cap=...>) is the plain name, without what the alias calls it. */
static const char *spoken_of(const OskQuestSys *qs, u32 ref, const char *word, u32 len) {
    static const struct { const char *word, *en[2]; } k[] = {
        {"Pronoun", {"he", "she"}}, {"PronounObj", {"him", "her"}}, {"PronounPos", {"his", "hers"}}, {"PronounPosObj", {"his", "her"}},
        {"PronounRef", {"himself", "herself"}}, {"PronounInt", {"himself", "herself"}}, {"Gender", {"male", "female"}}};
    const int player = ref == OSK_PLAYER_REF;
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    if (!n && !player && qs->t.npc) n = (const OskRecNpc *)osk_rec_find(qs->t.npc, ref); /* (gone: who it was) */
    if (tok_ieq(word, len, "Race")) {
        const u32 *set = osk_q_kv((OskQuestSys *)qs, KV_RACE, ref, 0, 0), race = set && *set ? *set : player && qs->cfg.player_race ? qs->cfg.player_race : n ? n->race : 0;
        return race && qs->wf.form_name ? qs->wf.form_name(qs->wf.user, race) : NULL;
    }
    if (tok_ieq(word, len, "ShortName")) {
        const u32 base = player ? 0 : osk_q_ref_base(qs, ref);
        const OskRecNpc *who = base && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
        if (who && who->short_name && *osk_q_str(qs, who->short_name)) return osk_q_str(qs, who->short_name);
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) {
        if (!tok_ieq(word, len, k[i].word) || !(player || n)) continue;
        const int she = player ? qs->cfg.player_female != 0 : (int)(n->acbs_flags & 1u);
        char key[32];
        snprintf(key, sizeof key, "s%s%s", k[i].word, she ? "Female" : "Male");
        const char *said = osk_say(key);
        return strcmp(said, key) ? said : k[i].en[she];
    }
    return NULL;
}
/* Whom an alias of an ended quest held, for a save from before that was kept (KV_WASALIAS): what its record says, and in "Before
 * the Storm", whose scripts choose the two friends, those of the half that was played (Ralof and Gerdur, else Hadvar and Alvor). */
static u32 alias_held(const OskQuestSys *qs, u32 quest, const OskRecQuestAlias *a) {
    if (a->fill == OSK_QFILL_FORCED_REF || a->fill == OSK_QFILL_UNIQUE_ACTOR || a->fill == OSK_QFILL_SPECIFIC_LOC) return a->resolved;
    if (quest != 0x0004E50Du || (a->id != 1 && a->id != 3)) return 0;
    const int rebels = osk_quest_get_stage(qs, 0x0002610Au) > osk_quest_get_stage(qs, 0x0002BF9Cu);
    return a->id == 1 ? (rebels ? 0x0002BF9Eu : 0x0002BFA2u) : (rebels ? 0x00013489u : 0x00013482u);
}
static const char *alias_display(const OskQuestSys *qs, u32 quest, const char *alias_name, u32 len, const char *word, u32 wlen) {
    if (tok_ieq(alias_name, len, "player")) { /* in every quest, with or without such an alias (TESV.exe 0x551440) */
        const char *s = word ? spoken_of(qs, OSK_PLAYER_REF, word, wlen) : NULL;
        return s ? s : ref_name(qs, OSK_PLAYER_REF, 0);
    }
    const OskRecQust *q = qrow(qs, quest, NULL);
    if (!q) return NULL;
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++) {
        const char *n = osk_q_str(qs, a[i].name);
        if (strlen(n) != len || strncmp(n, alias_name, len) != 0) {
            /* case-insensitive compare */
            u32 j = 0;
            if (strlen(n) != len) continue;
            for (; j < len; j++) {
                char x = n[j], y = alias_name[j];
                if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
                if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
                if (x != y) break;
            }
            if (j != len) continue;
        }
        u32 f = qs->alias_fill[q->aliases.first + i];
        if (!f && !osk_quest_is_running(qs, quest)) {
            const u32 *was = osk_q_kv((OskQuestSys *)qs, KV_WASALIAS, quest, i, 0);
            f = was ? *was : alias_held(qs, quest, &a[i]);
        }
        const char *dn = word ? (a[i].kind == OSK_QALIAS_REF && f ? spoken_of(qs, f, word, wlen) : NULL) : alias_calls(qs, quest, &a[i], f);
        if (dn && *dn) return dn;
        if (a[i].kind == OSK_QALIAS_REF && f) {
            const char *rn = ref_name(qs, f, 0);
            if (rn) return rn;
        }
        if (a[i].kind == OSK_QALIAS_LOC && qs->t.lctn && f) {
            const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, f);
            if (l && l->name) return osk_q_str(qs, l->name);
        } else if (f && qs->t.npc) {
            u32 base = osk_q_ref_base(qs, f);
            const OskRecNpc *npc = base ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
            if (npc && npc->name) return osk_q_str(qs, npc->name);
        }
        return n;
    }
    return NULL;
}

static int tok_ieq(const char *a, u32 alen, const char *b) {
    u32 n = (u32)strlen(b);
    if (alen != n) return 0;
    for (u32 i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return 1;
}

/* the name a reference shows: the game's (world fns), else its NPC_ record's */
static const char *ref_name(const OskQuestSys *qs, u32 ref, int base_only) {
    if (!ref) return NULL;
    const char *n = NULL;
    if (!base_only && qs->wf.form_name) n = qs->wf.form_name(qs->wf.user, ref);
    u32 base = osk_q_ref_base(qs, ref);
    if ((!n || !*n) && base && qs->wf.form_name) n = qs->wf.form_name(qs->wf.user, base);
    if ((!n || !*n) && base && qs->t.npc) {
        const OskRecNpc *npc = (const OskRecNpc *)osk_rec_find(qs->t.npc, base);
        if (npc && npc->name) n = osk_q_str(qs, npc->name);
    }
    if ((!n || !*n) && !base_only) { /* a thing to use (the ship model of the Burglary Job) */
        const OskRecActv *a = osk_q_actv(qs, ref);
        if (a && a->name) n = osk_q_aist(qs, a->name);
    }
    return n && *n ? n : NULL;
}

int osk_quest_global_named(const OskQuestSys *qs, const char *edid, u32 len, f32 *v) {
    char e[96];
    if (!qs || !qs->wf.edid_form || len + 1 > sizeof e) return 0;
    memcpy(e, edid, len);
    e[len] = 0;
    const u32 g = qs->wf.edid_form(qs->wf.user, e);
    if (g) *v = osk_quest_global(qs, g);
    return g != 0;
}

/* <Global=Name>: the quest's instance copy (UpdateCurrentInstanceGlobal), else the global itself; <Global.WORD=...>: a number of
 * days since the game began as a date (TESV.exe 0x68d720) */
static int global_text(const OskQuestSys *qs, u32 quest, const char *name, u32 len, const char *word, u32 wlen, char *buf, u32 cap) {
    char e[96];
    if (!qs->wf.edid_form || len + 1 > sizeof e) return 0;
    memcpy(e, name, len);
    e[len] = 0;
    const u32 g = qs->wf.edid_form(qs->wf.user, e);
    if (!g) return 0;
    f32 v = osk_quest_global(qs, g);
    const u32 *k = quest ? osk_q_kv((OskQuestSys *)qs, KV_INSTGLOB, quest, g, 0) : NULL;
    if (k) memcpy(&v, k, 4);
    static const char *const month[] = {"Morning Star", "Sun's Dawn", "First Seed", "Rain's Hand", "Second Seed", "Midyear",
                                        "Sun's Height", "Last Seed", "Hearthfire", "Frostfall", "Sun's Dusk", "Evening Star"};
    static const char *const week[] = {"Sundas", "Morndas", "Tirdas", "Middas", "Turdas", "Fredas", "Loredas"};
    static const u8 days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const u32 passed = v > 0 ? (u32)v : 0;
    u32 d = 17u + passed, m = 7u, y = 201u; /* it begins on the 17th of Last Seed, 4E 201 */
    while (d > days[m]) {
        d -= days[m];
        if (++m == 12u) m = 0, y++;
    }
    if (word && tok_ieq(word, wlen, "Day")) snprintf(buf, cap, "%u", (unsigned)d);
    else if (word && tok_ieq(word, wlen, "Month")) snprintf(buf, cap, "%u", (unsigned)m + 1u);
    else if (word && tok_ieq(word, wlen, "MonthWord")) snprintf(buf, cap, "%s", osk_say(month[m]));
    else if (word && tok_ieq(word, wlen, "Weekday")) snprintf(buf, cap, "%s", osk_say(week[passed % 7u]));
    else if (word && tok_ieq(word, wlen, "Year")) snprintf(buf, cap, "%u", (unsigned)y);
    else snprintf(buf, cap, "%.0f", (double)v);
    return 1;
}

/* Text replacement tags in journal / objective / dialogue text (Creation Kit "text replacement"):
 *   <Alias=Name>                             the alias fill's name (ALDN display name first), a location's name
 *   <Alias.ShortName=Name> <Alias.PronounObj=Name> ...  see spoken_of
 *   <Global=Name> <Global.MonthWord=Name>    a global's value (the quest's instance copy), or a date
 *   <BribeCost>                              the speaker's bribe price
 *   <BaseName>                               the speaker's base name
 * Unknown tags are kept as written. */
void osk_quest_subst_text(const OskQuestSys *qs, u32 quest, u32 speaker, const char *in, char *out, u32 cap) {
    u32 o = 0;
    if (!cap) return;
    if (!in) in = "";
    while (*in && o + 1 < cap) {
        if (*in == '<') {
            const char *end = strchr(in, '>');
            const char *eq = end ? memchr(in, '=', (size_t)(end - in)) : NULL;
            const char *rep = NULL;
            char num[48];
            int cap1 = 0;
            if (end && eq) {
                const char *dot = memchr(in, '.', (size_t)(eq - in)), *word = dot ? dot + 1 : NULL;
                const u32 klen = (u32)((dot ? dot : eq) - in - 1), vlen = (u32)(end - eq - 1);
                u32 wlen = word ? (u32)(eq - word) : 0;
                if (wlen >= 3 && !strncmp(word + wlen - 3, "Cap", 3)) wlen -= 3, cap1 = 1; /* begins with a capital */
                if (tok_ieq(in + 1, klen, "alias")) rep = alias_display(qs, quest, eq + 1, vlen, word, wlen);
                else if (tok_ieq(in + 1, klen, "global") && global_text(qs, quest, eq + 1, vlen, word, wlen, num, sizeof num))
                    rep = num;
            } else if (end) {
                const u32 klen = (u32)(end - in - 1);
                if (tok_ieq(in + 1, klen, "bribecost") && speaker) {
                    snprintf(num, sizeof num, "%d", (int)osk_q_bribe_amount(qs, speaker));
                    rep = num;
                } else if (tok_ieq(in + 1, klen, "basename") && speaker) {
                    rep = ref_name(qs, speaker, 1);
                }
            }
            if (rep) {
                if (cap1 && *rep >= 'a' && *rep <= 'z' && o + 1 < cap) out[o++] = (char)(*rep++ - 32);
                while (*rep && o + 1 < cap) out[o++] = *rep++;
                in = end + 1;
                continue;
            }
        }
        out[o++] = *in++;
    }
    out[o] = 0;
}

/* The quest a letter or note belongs to (0 = none), for the names in it: the one that holds this very thing in an alias, one that
 * holds another of its kind, one that did when it ended, one that would make it. */
u32 osk_quest_note_quest(OskQuestSys *qs, u32 base, u32 ref) {
    u32 best = 0;
    int rank = 0;
    if (!qs || !base) return 0;
    if (!ref) ref = osk_q_carried_ref(qs, OSK_PLAYER_REF, base);
    for (u32 qi = 0; qi < qs->nquest && rank < 4; qi++) {
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; a && i < q->aliases.count; i++) {
            if (a[i].kind != OSK_QALIAS_REF) continue;
            const u32 f = qs->alias_fill[q->aliases.first + i];
            int r = a[i].create_obj == base ? 1 : 0;
            if (f) r = f == ref ? 4 : osk_q_ref_base(qs, f) == base ? 3 : r;
            else {
                const u32 *was = osk_q_kv(qs, KV_WASALIAS, qs->qkeys[qi], i, 0);
                if (was && (*was == base || (ref && *was == ref))) r = 2;
            }
            if (r > rank) rank = r, best = qs->qkeys[qi];
        }
    }
    return best;
}

void osk_q_subst_aliases(const OskQuestSys *qs, u32 quest, const char *in, char *out, u32 cap) {
    osk_quest_subst_text(qs, quest, 0, in, out, cap);
}

u32 osk_quest_journal_gen(const OskQuestSys *qs) { return qs->journal_gen; }

/* A quest steers the player (markers, the HUD line) while it runs and is neither completed nor failed. A completed
 * quest often runs on, to let its script finish; an objective of a stage the player walked past is never completed by
 * any fragment, and it used to keep its marker and its line with no dialogue left to answer them (the Golden Claw). */
static int q_steering(const OskQuestSys *qs, int qi) {
    return qi >= 0 && (qs->qstate[qi].flags & (QS_RUNNING | QS_COMPLETED | QS_FAILED)) == QS_RUNNING;
}
int osk_quest_steers(const OskQuestSys *qs, u32 quest) { return q_steering(qs, osk_q_index(qs, quest)); }
void osk_q_open_objectives(OskQuestSys *qs) {
    if (qs->open_gen == qs->journal_gen + 1) return;
    qs->open_gen = qs->journal_gen + 1;
    qs->nopen = 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!q_steering(qs, (int)qi)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        for (u32 i = 0; i < q->objectives.count; i++) {
            u8 s = qs->obj_state[q->objectives.first + i];
            if (!(s & OSK_QOBJ_DISPLAYED) || (s & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
            if (qs->nopen == OSK_Q_OPEN_OBJ) return;
            qs->open[qs->nopen].qi = (u16)qi;
            qs->open[qs->nopen++].obj = (u16)i;
        }
    }
}

int osk_quest_active_objective(const OskQuestSys *qs, char *buf, u32 cap, u32 *quest_out) {
    u32 quest = qs->hud_quest, obj = qs->hud_obj;
    int st = quest ? osk_quest_objective_state(qs, quest, obj) : -1;
    if (st < 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) || !osk_quest_steers(qs, quest)) {
        quest = 0;
        /* fall back: any running quest with a displayed open objective (highest priority wins) */
        int best_pri = -1;
        osk_q_open_objectives((OskQuestSys *)qs); /* only its list changes */
        for (u32 k = 0; k < qs->nopen; k++) {
            u32 qi = qs->open[k].qi;
            const OskRecQust *q = &qs->qrows[qi];
            if ((int)q->priority <= best_pri) continue;
            best_pri = q->priority;
            quest = qs->qkeys[qi];
            obj = ((const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8))[qs->open[k].obj].index;
        }
        if (!quest) return 0;
    }
    const OskRecQust *q = qrow(qs, quest, NULL);
    int i = obj_index(qs, q, obj);
    if (i < 0) return 0;
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8) + i;
    osk_q_subst_aliases(qs, quest, osk_q_str(qs, o->text), buf, cap);
    if (quest_out) *quest_out = quest;
    return 1;
}

void osk_quest_sys_stats(const OskQuestSys *qs, OskQuestStats *out) {
    *out = qs->st;
    out->quests_running = 0;
    for (u32 i = 0; i < qs->nquest; i++) out->quests_running += (qs->qstate[i].flags & QS_RUNNING) != 0;
    out->refs_used = qs->ref_used;
    out->values_used = qs->kv_used;
}

u32 osk_quest_list_touched(const OskQuestSys *qs, u32 *forms, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < qs->nquest && n < cap; i++)
        if (qs->qstate[i].flags & QS_TOUCHED) forms[n++] = qs->qkeys[i];
    return n;
}

u32 osk_quest_sys_start_game(OskQuestSys *qs, u32 new_game_quest) {
    u32 n = 0;
    osk_quest_people_seed(qs);
    qs->reserves = 0;
    for (u32 i = 0; i < qs->nquest; i++) {
        const OskRecQust *q = &qs->qrows[i];
        if ((q->flags & OSK_QUST_F_START_GAME_ENABLED) && !q->event) {
            n += osk_quest_start(qs, qs->qkeys[i]) != 0;
            /* dispatch the queued OnInit events now (load time) so hundreds of quests do not overflow the VM's
             * event queue; bounded per quest, anything longer keeps running in the frame loop */
            osk_script_run(qs->vm, 0.f, 0, 20000);
        }
    }
    if (new_game_quest) n += osk_quest_start(qs, new_game_quest) != 0;
    OSK_LOGI("quest: start game: %u quests started", n);
    return n;
}

static u32 base_of_scripts(void *user, u32 form) {
    OskQuestSys *qs = (OskQuestSys *)user;
    return osk_q_index(qs, form) >= 0 ? 0 : osk_q_scripts_base(qs, form);
}
/* A DLC that came after the save was made: none of its quests are in it, and those that run from the start of a game begin now,
 * as they do in the original. */
u32 osk_quest_start_new_plugins(OskQuestSys *qs) {
    u32 n = 0, made = 0, new_ones = 0;
    const u32 seen = qs->save_plugins;
    qs->save_plugins = ~0u;
    for (u32 i = 0; i < qs->nquest && seen != ~0u; i++) if (qs->qkeys[i] >> 24 < 32u) new_ones |= ~seen & 1u << (qs->qkeys[i] >> 24);
    if (new_ones && qs->bind) { /* what they hang on quests and references the save has already */
        for (u32 i = 0; i < qs->nquest; i++)
            if (qs->qstate[i].flags & QS_ATTACHED)
                made += osk_script_attach_missing(qs->vm, qs->bind, qs->qkeys[i], qs->qkeys[i], qs->qstate[i].flags & QS_RUNNING ? qs->n_oninit : OSK_SCR_NONE);
        for (u32 i = 0; i < qs->ref_cap; i++) {
            const u32 ref = qs->refs[i].form, base = ref && qs->refs[i].flags & 1u << 31 ? base_of_scripts(qs, ref) : 0;
            if (!ref || !(qs->refs[i].flags & 1u << 31)) continue;
            if (base && base != ref) made += osk_script_attach_missing(qs->vm, qs->bind, base, ref, qs->n_oninit);
            made += osk_script_attach_missing(qs->vm, qs->bind, ref, ref, qs->n_oninit);
        }
        osk_script_run(qs->vm, 0.f, 0, 20000);
    }
    if (made) OSK_LOGI("quest: %u scripts of DLCs this save has not seen yet attached", (unsigned)made);
    for (u32 i = 0; i < qs->nquest && seen != ~0u; i++) {
        const u32 plugin = qs->qkeys[i] >> 24;
        const OskRecQust *q = &qs->qrows[i];
        if (plugin >= 32u || (seen >> plugin & 1u) || !(q->flags & OSK_QUST_F_START_GAME_ENABLED) || q->event || (qs->qstate[i].flags & QS_STARTED)) continue;
        n += osk_quest_start(qs, qs->qkeys[i]) != 0;
        osk_script_run(qs->vm, 0.f, 0, 20000);
    }
    if (n) OSK_LOGI("quest: %u quests of DLCs this save has not seen yet started", (unsigned)n);
    return n;
}

/* ---------------------------------------------------------------- VM hooks */
#define FCC(s) OSK_FOURCC(s[0], s[1], s[2], s[3])
static u32 table_has(const void *t, u32 form) { return t && osk_rec_find(t, form) != NULL; }

u32 osk_q_form_type(const OskQuestSys *qs, u32 form) {
    if (!form) return 0;
    if (form == OSK_PLAYER_REF) return FCC("ACHR");
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    if (l) return (l->flags & OSK_REFL_ACTOR) ? FCC("ACHR") : FCC("REFR");
    const RefState *r = osk_q_ref((OskQuestSys *)qs, form, 0);
    if (r && r->base) {
        u32 bt = osk_q_fdir(qs, r->base);
        return bt == FCC("NPC_") || bt == FCC("LVLN") ? FCC("ACHR") : FCC("REFR");
    }
    if (form >= OSK_DYN_REF_BASE) return FCC("REFR"); /* created references */
    if ((qs->t.aref && osk_rec_find(qs->t.aref, form)) || osk_q_trig_row(qs, form) >= 0) return FCC("REFR");
    u32 t = osk_q_fdir(qs, form);
    if (t) return t;
    if (osk_q_index(qs, form) >= 0) return FCC("QUST");
    if (table_has(qs->t.glob, form)) return FCC("GLOB");
    if (table_has(qs->t.lctn, form)) return FCC("LCTN");
    if (table_has(qs->t.flst, form)) return FCC("FLST");
    if (table_has(qs->t.dial, form)) return FCC("DIAL");
    if (table_has(qs->t.info, form)) return FCC("INFO");
    if (table_has(qs->t.scen, form)) return FCC("SCEN");
    if (table_has(qs->t.vtyp, form)) return FCC("VTYP");
    if (table_has(qs->t.pkai, form)) return FCC("PACK");
    if (table_has(qs->t.furn, form)) return FCC("FURN");
    if (table_has(qs->t.idlc, form)) return FCC("IDLE");
    if (table_has(qs->t.race, form)) return FCC("RACE");
    if (table_has(qs->t.fact, form)) return FCC("FACT");
    if (table_has(qs->t.npc, form)) return FCC("NPC_");
    if (table_has(qs->t.btyp, form)) return osk_q_base_type(qs, form);
    if (table_has(qs->t.door, form)) return FCC("DOOR");
    const OskScrBindForm *bf = qs->bind ? osk_script_bindings_find(qs->bind, form) : NULL; /* the converter's 'FDIR' leaves some bases out */
    if (bf && bf->kind == OSK_SCR_BK_ACTI) return FCC("ACTI");
    if (bf && bf->kind == OSK_SCR_BK_NPC_) return FCC("NPC_");
    if (r) return FCC("REFR"); /* a reference a script touched (no table knows its base) */
    return osk_q_magic_form_type(qs, form);
}

/* Papyrus class -> the record types whose forms are of it (subclasses included). */
static const struct { const char *cls; const char *types; } kClassTypes[] = {
    {"objectreference", "REFRACHR"}, {"actor", "ACHR"}, {"quest", "QUST"},
    {"actorbase", "NPC_"}, {"weapon", "WEAP"}, {"armor", "ARMO"}, {"armoraddon", "ARMA"}, {"potion", "ALCH"},
    {"ingredient", "INGR"}, {"miscobject", "MISCKEYMSLGMAPPA"}, {"key", "KEYM"}, {"soulgem", "SLGM"},
    {"apparatus", "APPA"}, {"book", "BOOK"}, {"ammo", "AMMO"}, {"scroll", "SCRL"}, {"light", "LIGH"},
    {"spell", "SPEL"}, {"shout", "SHOU"}, {"wordofpower", "WOOP"}, {"magiceffect", "MGEF"},
    {"activemagiceffect", "MGEF"}, {"enchantment", "ENCH"}, {"perk", "PERK"}, {"faction", "FACT"},
    {"keyword", "KYWDLCRT"}, {"locationreftype", "LCRT"}, {"location", "LCTN"}, {"cell", "CELL"},
    {"worldspace", "WRLD"}, {"race", "RACE"}, {"formlist", "FLST"}, {"globalvariable", "GLOB"}, {"idle", "IDLE"},
    {"package", "PACK"}, {"scene", "SCEN"}, {"sound", "SOUN"}, {"sounddescriptor", "SNDR"}, {"weather", "WTHR"},
    {"activator", "ACTIFLORFURNTACT"}, {"flora", "FLOR"}, {"talkingactivator", "TACT"}, {"container", "CONT"},
    {"door", "DOOR"}, {"furniture", "FURN"}, {"static", "STAT"}, {"tree", "TREE"}, {"leveleditem", "LVLI"},
    {"leveledactor", "LVLN"}, {"leveledspell", "LVSP"}, {"topic", "DIAL"}, {"topicinfo", "INFO"},
    {"visualeffect", "RFCT"}, {"effectshader", "EFSH"}, {"imagespacemodifier", "IMAD"}, {"impactdataset", "IPDS"},
    {"projectile", "PROJ"}, {"outfit", "OTFT"}, {"class", "CLAS"}, {"voicetype", "VTYP"},
    {"associationtype", "ASTP"}, {"message", "MESG"}, {"musictype", "MUSC"}, {"explosion", "EXPL"},
    {"hazard", "HAZD"}, {"encounterzone", "ECZN"}, {"constructibleobject", "COBJ"}, {"colorform", "CLFM"},
    {"combatstyle", "CSTY"}, {"equipslot", "EQUP"}, {"headpart", "HDPT"}, {"textureset", "TXST"},
    {"art", "ARTO"}, {"actorvalueinfo", "AVIF"}, {"camerashot", "CAMS"}, {"shaderparticlegeometry", "SPGD"},
};

static int types_has(const char *types, u32 t) {
    for (; types[0]; types += 4) if (FCC(types) == t) return 1;
    return 0;
}

static int alias_kind_of(const OskQuestSys *qs, u32 quest, u16 alias_obj) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0) return -1;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    for (u32 i = 0; i < q->aliases.count; i++) if (a[i].id + 1u == alias_obj) return (int)a[i].kind;
    return -1;
}

/* A cast to a native class: 1 when the object is of that class (or one derived from it), 2 when the table above says so
 * (the class is the engine's for certain, though its script declares nothing). Forms whose record type no
 * table knows are let through (the engine cannot tell; the cast used to succeed for everything). */
int osk_quest_vm_form_is_a(void *user, u32 form, u16 alias, u32 cls) {
    OskQuestSys *qs = ((OskQuestVmUser *)user)->sys;
    if (!qs) return 1;
    if (!form) return 0;
    const char *cn = osk_script_name_str(qs->vm, cls);
    if (!cn) cn = "";
    if (alias && osk_q_index(qs, form) >= 0) { /* (quest, alias id + 1): ReferenceAlias / LocationAlias / Alias, never a form class */
        if (cls == qs->cls_alias) return 1;
        int k = alias_kind_of(qs, form, alias);
        if (cls == qs->cls_referencealias) return k < 0 || k == OSK_QALIAS_REF;
        if (cls == qs->cls_locationalias) return k < 0 || k == OSK_QALIAS_LOC;
        return 0;
    }
    if (cls == qs->cls_alias || cls == qs->cls_referencealias || cls == qs->cls_locationalias) return 0;
    if (osk_name_ieq(cn, "form")) return 1;
    u32 t = osk_q_form_type(qs, form);
    if (cls == qs->cls_actor) {
        if (t == FCC("ACHR")) return 1;
        if (t == FCC("REFR")) { /* a reference whose base is an actor (spawned by the game, no RefState base) */
            if (osk_q_refl(qs, form)) return 0; /* placed: the REFL actor flag said no */
            if (qs->wf.actor_traits_npc && qs->wf.actor_traits_npc(qs->wf.user, form)) return 1;
            u32 b = osk_q_ref_base(qs, form), bt = osk_q_fdir(qs, b);
            return bt == FCC("NPC_") || bt == FCC("LVLN") || (!b && form >= OSK_DYN_REF_BASE);
        }
        return t == 0;
    }
    if (cls == qs->cls_quest) return t == FCC("QUST") || (!t && !qs->nquest);
    for (u32 i = 0; i < sizeof kClassTypes / sizeof kClassTypes[0]; i++)
        if (osk_name_ieq(cn, kClassTypes[i].cls)) return t ? types_has(kClassTypes[i].types, t) ? 2 : 0 : 2;
    return 1; /* a native class this table does not list: no way to check */
}
#undef FCC

/* The placed reference of a unique actor base: the LCUN / ACUN rows of the locations ({NPC_, ref}). 0 = none. */
u32 osk_q_unique_ref(const OskQuestSys *qs, u32 npc) {
    if (!qs->t.lctn || !npc) return 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.lctn;
    const OskRecLctn *rows = (const OskRecLctn *)((const u8 *)qs->t.lctn + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        const u32 *u = osk_rec_list(qs->t.lctn, rows[i].uniques, 2);
        for (u32 k = 0; u && k < rows[i].uniques.count; k++) if (u[2 * k] == npc && u[2 * k + 1]) return u[2 * k + 1];
    }
    return 0;
}
/* VMAD value -> property (osk_script_set_object_resolver): a unique ActorBase in a property of a reference class (Actor,
 * ObjectReference, or a script attached to that actor base) is the unique actor's reference, as the game fills it.
 * Only bound at attach time (a base form in such a property is rare: the scan is not per frame). */
static u32 vm_object_for_class(void *user, u32 form, u32 cls) {
    const OskQuestSys *qs = (const OskQuestSys *)user;
    if (!qs->t.npc || osk_q_fdir(qs, form) != OSK_FOURCC('N', 'P', 'C', '_')) return 0;
    const OskRecNpc *n = (const OskRecNpc *)osk_rec_find(qs->t.npc, form);
    if (!n || !(n->acbs_flags & 0x20)) return 0; /* ACBS unique */
    if (cls != qs->cls_actor && cls != qs->cls_objectreference) {
        const char *cn = osk_script_name_str(qs->vm, cls);
        if (!cn || osk_name_ieq(cn, "actorbase") || osk_name_ieq(cn, "form") || !qs->bind || !osk_script_bindings_find(qs->bind, form)) return 0;
    }
    return osk_q_unique_ref(qs, form);
}

/* T-QUEST5: an actor base with the "use script" template flag runs its template's scripts (Mirmulnir -> DragonActorScript on the
 * dragon template); T-QUEST8: unless it has scripts of its own (Malkoran, whose shade rises from its OnDying, DA09) */
u32 osk_q_scripts_base(const OskQuestSys *qs, u32 ref) {
    const u32 base = osk_q_ref_base(qs, ref);
    return base && osk_script_bindings_find(qs->bind, base) ? base : osk_q_npc_part_form(qs, base, OSK_TPL_SCRIPT);
}
/* Another one stands where this one died: its scripts begin again, too (a dragon's wait for its death in the state "alive"). */
void osk_q_scripts_anew(OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref(qs, ref, 0);
    if (!qs->bind || !qs->vm || !r || !(r->flags & (1u << 31))) return; /* (they never ran) */
    osk_script_reinit_object(qs->vm, ref, 0);
    osk_script_attach_reference(qs->vm, qs->bind, ref, osk_q_scripts_base(qs, ref));
    if (qs->n_oninit != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_oninit, NULL, 0);
}

/* a thing with a place in the world's data; people hear it from the pass over who is there (osk_quest_actor_here) */
static int ref_placed(const OskQuestSys *qs, u32 form) {
    const OskRecRefLoc *l = osk_q_refl(qs, form);
    return l ? !(l->flags & OSK_REFL_ACTOR) : osk_q_trig_row(qs, form) >= 0;
}
int osk_quest_vm_attach_on_demand(void *user, OskScriptVM *vm, u32 form, u16 alias) {
    OskQuestSys *qs = ((OskQuestVmUser *)user)->sys;
    if (!qs || !qs->bind) return 0;
    int qi = osk_q_index(qs, form);
    if (qi >= 0) {
        /* T-QUEST8: a quest's scripts (and its aliases') exist before it starts: other scripts read and set its
         * properties and call its functions while it is stopped (the Companions' story quests start each other through
         * CompanionsStoryQuest.Setup; the Dark Brotherhood counts jobs in quests that run later). They used to attach
         * at the start only, so every cast to them gave None. OnInit still comes with the start. */
        if (qs->qstate[qi].flags & (QS_ATTACHED | QS_STARTING)) return 0;
        qs->journal_gen++;
        qs->qstate[qi].flags |= QS_ATTACHED | QS_TOUCHED;
        return osk_script_attach_bound(vm, qs->bind, form) > 0;
    }
    if (alias) return 0;
    RefState *r = osk_q_ref(qs, form, 0);
    if (!r && form < OSK_DYN_REF_BASE && !osk_q_ref_base(qs, form)) {
        /* A base form: its scripts run on the references made of it, never on itself. A cast of one ("GetAt(i) as
         * Activator") took it for a reference, gave it a place in the reference table and started its scripts. */
        const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, form);
        if (!bf || bf->kind == OSK_SCR_BK_ACTI || bf->kind == OSK_SCR_BK_NPC_) return 0;
    }
    if (!r) r = osk_q_ref(qs, form, 1);
    if (!r) return 0;
    if (r->flags & (1u << 31)) { /* tried before */
        /* Whatever touches it now, it has to hear first that it loaded: load events are handed out a few an update, and
         * one who arrives inside a trigger's volume set that off before its turn came (the Dark Brotherhood's word wall
         * keeps itself in a variable on OnLoad, and taught nothing). */
        if ((!(r->flags & RS_LOADED) || r->flags & RS_LOADED_OFF) && ref_placed(qs, form) && osk_q_ref_loaded(qs, form)) osk_q_ref_load(qs, form);
        return 0;
    }
    r->flags |= 1u << 31;
    const u32 base = osk_q_scripts_base(qs, form);
    u32 n = base ? osk_script_attach_reference(vm, qs->bind, form, base) : osk_script_attach_bound(vm, qs->bind, form);
    /* an attach waiting on async class loads makes nothing yet (0) but is queued; events sent to it now queue behind
     * it, so it still gets its OnInit / OnLoad (FXChargenFXScript's OnLoad was lost that way) */
    if (!n && ((base && osk_script_bindings_find(qs->bind, base)) || osk_script_bindings_find(qs->bind, form))) n = 1;
    /* T-QUEST5: a reference's scripts initialise once, when the game first creates them: OnInit before any other event.
     * Without it, scripts that pick their state there never leave the empty state (DragonActorScript goes to "alive",
     * where its OnDeath lives: no dragon soul without it). */
    if (n > 0 && qs->n_oninit != OSK_SCR_NONE) osk_script_send_event(vm, osk_script_obj(form, 0), qs->n_oninit, NULL, 0);
    /* a placed ref first touched (trigger, activation, property) while its cell is loaded: its scripts get the OnLoad
     * the cell load would have sent (trigger scripts cache their quest there), queued before the touching event */
    const int made = form >= OSK_DYN_REF_BASE && base && osk_q_form_type(qs, form) == OSK_FOURCC('R', 'E', 'F', 'R'); /* what a script put here (the College's rupture) has it too; people get it in the AI's pass */
    if (n > 0 && ref_placed(qs, form) && !osk_q_ref_loaded(qs, form)) osk_q_ref_told(qs, form, 0); /* (it hears it when somebody comes) */
    else if (n > 0 && (made || osk_q_refl(qs, form) || osk_q_trig_row(qs, form) >= 0) && osk_q_ref_loaded(qs, form)) {
        /* T-QUEST2: + OnCellLoad (puzzle pieces set their state there; disabled refs get it too, not OnLoad) */
        if (qs->n_onload != OSK_SCR_NONE && !osk_quest_ref_disabled(qs, form))
            osk_script_send_event(vm, osk_script_obj(form, 0), qs->n_onload, NULL, 0);
        if (qs->n_oncellload != OSK_SCR_NONE) osk_script_send_event(vm, osk_script_obj(form, 0), qs->n_oncellload, NULL, 0);
        /* T-QUEST8: + OnCellAttach (MG02's Jyrik starts his update loop there) */
        if (qs->n_oncellattach != OSK_SCR_NONE) osk_script_send_event(vm, osk_script_obj(form, 0), qs->n_oncellattach, NULL, 0);
        osk_q_ref_told(qs, form, 1);
    }
    return n > 0;
}
void osk_q_ref_told(OskQuestSys *qs, u32 ref, int loaded) {
    RefState *r = osk_q_ref(qs, ref, 0);
    if (!r) return;
    r->flags = (r->flags & ~(u32)(RS_LOADED | RS_UNLOADED | RS_LOADED_SAVE | RS_LOADED_OFF)) | (loaded ? RS_LOADED : RS_UNLOADED);
    if (loaded && osk_quest_ref_disabled(qs, ref)) r->flags |= RS_LOADED_OFF;
}
/* The player's crosshair is on it: outdoors a thing's scripts start when it is first touched, and what they do as it loads
 * (BlockActivation on the chopping blocks: no wood without an axe) came too late for that first use. */
void osk_quest_aimed_at(OskQuestSys *qs, u32 ref) {
    if (!qs || !qs->bind || !ref || ref >= OSK_DYN_REF_BASE) return;
    const RefState *r = osk_q_ref(qs, ref, 0);
    const u32 base = osk_q_ref_base(qs, ref);
    if ((r && r->flags & (1u << 31)) || (!osk_script_bindings_find(qs->bind, ref) && !(base && osk_script_bindings_find(qs->bind, base)))) return;
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
}

/* ---------------------------------------------------------------- persistence */
#define QSAVE_MAGIC OSK_FOURCC('O', 'S', 'Q', 'S')
#define QSAVE_VERSION 3 /* 2: KvSlot (kind, a, b) keys; runtime extension chunks after the VM blob; 3: reference states without their zeros */
#define QSAVE_VERSION_MIN 1

/* Version 2 extension chunks (tag, size, bytes): runtime state that used to be dropped on load. A chunk whose size
 * does not match this build's struct is skipped (that table starts empty, as before). */
#define QEXT_SCENES OSK_FOURCC('S', 'C', 'N', 'R')
#define QEXT_RUNTIME OSK_FOURCC('R', 'T', 'M', 'E')
#define QEXT_DIALOGUE OSK_FOURCC('D', 'L', 'G', 'S')
typedef struct QRuntimeSave { /* fixed-size tables of OskQuestSys (raw: form ids, floats, VM name ids) */
    f32 fx_clock, los_t;
    u32 player_controls, ntied, npose, ntrig_in, nriders, ntethers, nidle_play, nsummons_rr, nbreak, nxact, npending;
    u32 player_seat, player_vehicle, once_at, nscene_stop;
    u8 camera, race_menu_open, ai_driven, pad; /* ai_driven: Game.SetPlayerAIDriven, 1 off, 2 on, 0 a save from before it was kept */
    f32 player_seat_pos[3], player_vehicle_pos[3];
} QRuntimeSave;

typedef struct { u8 *p; u32 n, cap; int over; } QW;
static void qw(QW *w, const void *d, u32 k) {
    if (w->n + k > w->cap) { w->over = 1; return; }
    memcpy(w->p + w->n, d, k);
    w->n += k;
}
static void qw32(QW *w, u32 v) { qw(w, &v, 4); }

#define QEXT_TABLES(X)                                                                                         \
    X(OSK_FOURCC('O', 'N', 'C', 'E'), qs->once) X(OSK_FOURCC('P', 'O', 'S', 'E'), qs->pose)                            \
    X(OSK_FOURCC('T', 'I', 'E', 'D'), qs->tied) X(OSK_FOURCC('T', 'R', 'I', 'N'), qs->trig_in)                         \
    X(OSK_FOURCC('A', 'N', 'I', 'M'), qs->anim) X(OSK_FOURCC('A', 'N', 'M', 'S'), qs->anim_names)                      \
    X(OSK_FOURCC('S', 'L', 'I', 'D'), qs->slides) X(OSK_FOURCC('L', 'O', 'S', '_'), qs->los)                           \
    X(OSK_FOURCC('R', 'I', 'D', 'R'), qs->riders) X(OSK_FOURCC('T', 'E', 'T', 'H'), qs->tethers)                       \
    X(OSK_FOURCC('I', 'D', 'L', 'P'), qs->idle_play) X(OSK_FOURCC('F', 'X', 'R', 'C'), qs->fx_recent)                  \
    X(OSK_FOURCC('S', 'U', 'M', 'N'), qs->summons) X(OSK_FOURCC('B', 'R', 'K', 'S'), qs->breaks)                       \
    X(OSK_FOURCC('X', 'A', 'C', 'T'), qs->xact) X(OSK_FOURCC('P', 'T', 'R', 'G'), qs->pending_trigs)                   \
    X(OSK_FOURCC('S', 'C', 'S', 'T'), qs->scene_stop) X(OSK_FOURCC('S', 'L', 'D', '2'), qs->slide_way)                   \
    X(OSK_FOURCC('S', 'A', 'Y', 'S'), qs->says) X(OSK_FOURCC('F', 'G', 'T', 'S'), qs->fights_real)

static void qw_chunk(QW *w, u32 tag, const void *d, u32 k) {
    qw32(w, tag);
    qw32(w, k);
    qw(w, d, k);
}

static void save_ext(OskQuestSys *qs, QW *w) {
    qs->fights_real = 2;
    /* running scenes (phase, action states, timers): a save in the middle of a scene goes on from there */
    u32 nsc = 0;
    for (u32 i = 0; i < OSK_Q_MAX_SCENES; i++) nsc += qs->scenes[i].scene != 0;
    qw32(w, QEXT_SCENES);
    qw32(w, 8 + nsc * (u32)sizeof(SceneRun));
    qw32(w, nsc);
    qw32(w, (u32)sizeof(SceneRun));
    for (u32 i = 0; i < OSK_Q_MAX_SCENES; i++) if (qs->scenes[i].scene) qw(w, &qs->scenes[i], sizeof(SceneRun));
    QRuntimeSave rt;
    memset(&rt, 0, sizeof rt);
    rt.fx_clock = (f32)qs->fx_clock, rt.los_t = qs->los_t;
    rt.player_controls = qs->player_controls, rt.ntied = qs->ntied, rt.npose = qs->npose, rt.ntrig_in = qs->ntrig_in;
    rt.nriders = qs->nriders, rt.ntethers = qs->ntethers, rt.nidle_play = qs->nidle_play, rt.nsummons_rr = qs->summon_rr;
    rt.nbreak = qs->break_rr | qs->nbreak_self << 16, rt.nxact = qs->nxact, rt.npending = qs->npending_trigs;
    rt.player_seat = qs->player_seat, rt.player_vehicle = qs->player_vehicle, rt.once_at = qs->once_at;
    rt.nscene_stop = qs->nscene_stop;
    rt.camera = qs->camera, rt.race_menu_open = qs->race_menu_open;
    rt.ai_driven = qs->player_ai_driven ? 2 : 1;
    memcpy(rt.player_seat_pos, qs->player_seat_pos, 12);
    memcpy(rt.player_vehicle_pos, qs->player_vehicle_pos, 12);
    qw_chunk(w, QEXT_RUNTIME, &rt, sizeof rt);
    u8 settled[OSK_Q_TETHERS]; /* a load snaps the cart springs anew (settled 0): saved as 0, so a save loads back as it was */
    for (u32 i = 0; i < OSK_Q_TETHERS; i++) settled[i] = qs->tethers[i].settled, qs->tethers[i].settled = 0;
#define QEXT_PUT(tag, field) qw_chunk(w, tag, &field, (u32)sizeof(field));
    QEXT_TABLES(QEXT_PUT)
#undef QEXT_PUT
    for (u32 i = 0; i < OSK_Q_TETHERS; i++) qs->tethers[i].settled = settled[i];
    if (qs->xsave) {
        u32 at = w->n;
        qw32(w, QEXT_DIALOGUE);
        qw32(w, 0);
        if (!w->over) {
            u32 k = qs->xsave(qs->xsave_user, w->p + w->n, w->cap - w->n);
            w->n += k;
            memcpy(w->p + at + 4, &k, 4);
        }
    }
}

static void load_ext(OskQuestSys *qs, const u8 *p, u32 n) {
    u32 pos = 0;
    while (pos + 8 <= n) {
        u32 tag, k;
        memcpy(&tag, p + pos, 4);
        memcpy(&k, p + pos + 4, 4);
        pos += 8;
        if (k > n - pos) break;
        const u8 *d = p + pos;
        pos += k;
        if (tag == QEXT_SCENES && k >= 8) {
            u32 nsc, sz;
            memcpy(&nsc, d, 4);
            memcpy(&sz, d + 4, 4);
            if (sz != sizeof(SceneRun) || 8 + (u64)nsc * sz > k) continue;
            for (u32 i = 0, at = 0; i < nsc && at < OSK_Q_MAX_SCENES; i++) {
                SceneRun sr;
                memcpy(&sr, d + 8 + i * sz, sz);
                sr.settle_stack = 0; /* the fragment thread it waited on is not the restored one */
                if (sr.scene) qs->scenes[at++] = sr;
            }
        } else if (tag == QEXT_RUNTIME && k == sizeof(QRuntimeSave)) {
            QRuntimeSave rt;
            memcpy(&rt, d, sizeof rt);
            qs->fx_clock = rt.fx_clock, qs->los_t = rt.los_t;
            qs->player_controls = rt.player_controls;
#define QCLAMP(v, arr) ((v) <= sizeof(arr) / sizeof((arr)[0]) ? (v) : (u32)(sizeof(arr) / sizeof((arr)[0])))
            qs->ntied = QCLAMP(rt.ntied, qs->tied), qs->npose = QCLAMP(rt.npose, qs->pose);
            qs->ntrig_in = QCLAMP(rt.ntrig_in, qs->trig_in), qs->nriders = QCLAMP(rt.nriders, qs->riders);
            qs->ntethers = QCLAMP(rt.ntethers, qs->tethers), qs->nidle_play = QCLAMP(rt.nidle_play, qs->idle_play);
            qs->nxact = QCLAMP(rt.nxact, qs->xact), qs->npending_trigs = QCLAMP(rt.npending, qs->pending_trigs);
            qs->nscene_stop = QCLAMP(rt.nscene_stop, qs->scene_stop);
#undef QCLAMP
            qs->summon_rr = rt.nsummons_rr % OSK_Q_SUMMONS;
            qs->break_rr = (rt.nbreak & 0xFFFFu) % OSK_Q_BREAK, qs->nbreak_self = rt.nbreak >> 16;
            qs->player_seat = rt.player_seat, qs->player_vehicle = rt.player_vehicle, qs->once_at = rt.once_at;
            qs->camera = rt.camera, qs->race_menu_open = 0; /* a menu is never open in a loaded game */
            qs->player_ai_driven = rt.ai_driven ? rt.ai_driven == 2 : osk_q_scene_moves_player(qs);
            memcpy(qs->player_seat_pos, rt.player_seat_pos, 12);
            memcpy(qs->player_vehicle_pos, rt.player_vehicle_pos, 12);
        } else if (tag == QEXT_DIALOGUE) {
            if (qs->xload) qs->xload(qs->xsave_user, d, k);
        }
#define QEXT_GET(t, field) else if (tag == (t) && k == sizeof(field)) memcpy(&field, d, k);
        else if (tag == OSK_FOURCC('B', 'R', 'K', 'S') && k < sizeof qs->breaks && k % sizeof qs->breaks[0] == 0) memcpy(qs->breaks, d, k); /* (a save from when it had fewer) */
        QEXT_TABLES(QEXT_GET)
#undef QEXT_GET
    }
}

void osk_quest_set_save_extra(OskQuestSys *qs, u32 (*save)(void *user, void *out, u32 cap),
                              void (*load)(void *user, const void *data, u32 size), void *user) {
    if (!qs) return;
    qs->xsave = save, qs->xload = load, qs->xsave_user = user;
}

/* A reference state: which of its words are not 0 (bit 0 = form), then those. Most say little more than "its scripts run". */
#define REF_WORDS (u32)(sizeof(RefState) / 4u)
OSK_STATIC_ASSERT(sizeof(RefState) / 4u <= 16u, "RefState words");
/* RS_UNLOADED for a placed reference with scripts that has not been here since they began: they are told when it is. */
static u32 ref_untold(const OskQuestSys *qs, const RefState *s) {
    return !(s->flags & RS_LOADED) && s->flags & 1u << 31 && !(s->flags & (RS_DYNAMIC | RS_DELETED)) && ref_placed(qs, s->form) ? RS_UNLOADED : 0u;
}
static void qw_ref(QW *w, const RefState *s) {
    u32 v[REF_WORDS];
    u16 set = 0;
    RefState r = *s;
    r.flags &= ~(u32)RS_LOADED_SAVE; /* (of this session) */
    memcpy(v, &r, sizeof v);
    for (u32 i = 0; i < REF_WORDS; i++) set |= (u16)((v[i] != 0u) << i);
    qw(w, &set, 2);
    for (u32 i = 0; i < REF_WORDS; i++) if (v[i]) qw32(w, v[i]);
}

u32 osk_quest_save(OskQuestSys *qs, void *out, u32 cap) {
    osk_q_fading_step(qs, -1.f);
    osk_q_start_complete_all(qs); /* T-QSPIKE: no half-started quests in a save (saving blocks anyway) */
    QW w = {(u8 *)out, 0, cap, 0};
    qw32(&w, QSAVE_MAGIC);
    qw32(&w, QSAVE_VERSION);
    u32 size_at = w.n;
    qw32(&w, 0);
    double gd = qs->game_days;
    qw(&w, &gd, 8);
    qw32(&w, qs->next_dyn);
    qw32(&w, qs->hud_quest);
    qw32(&w, qs->hud_obj);
    /* quests: form, flags, stage, stages done (indices), objective states, alias fills */
    u32 nt = 0;
    for (u32 i = 0; i < qs->nquest; i++) nt += (qs->qstate[i].flags & (QS_TOUCHED | QS_STARTED)) != 0;
    qw32(&w, nt);
    for (u32 i = 0; i < qs->nquest; i++) {
        const QState *s = &qs->qstate[i];
        if (!(s->flags & (QS_TOUCHED | QS_STARTED))) continue;
        const OskRecQust *q = &qs->qrows[i];
        qw32(&w, qs->qkeys[i]);
        qw32(&w, s->flags); /* T-QUEST8: QS_ATTACHED (scripts of a quest not started yet) and QS_CLEARING too */
        qw32(&w, (u32)s->stage);
        const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
        u32 nd = 0;
        for (u32 k = 0; k < q->stages.count; k++) nd += (qs->stage_done[(q->stages.first + k) >> 3] >> ((q->stages.first + k) & 7)) & 1;
        qw32(&w, nd);
        for (u32 k = 0; k < q->stages.count; k++)
            if ((qs->stage_done[(q->stages.first + k) >> 3] >> ((q->stages.first + k) & 7)) & 1) qw32(&w, sg[k].index);
        const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
        qw32(&w, q->objectives.count);
        for (u32 k = 0; k < q->objectives.count; k++) { qw32(&w, o[k].index); qw32(&w, qs->obj_state[q->objectives.first + k]); }
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        qw32(&w, q->aliases.count);
        for (u32 k = 0; k < q->aliases.count; k++) { qw32(&w, a[k].id); qw32(&w, qs->alias_fill[q->aliases.first + k]); }
    }
    /* globals that differ from the record */
    u32 ng = qs->t.glob ? hdr(qs->t.glob)->count : 0, nch = 0;
    const OskRecGlob *g = ng ? (const OskRecGlob *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->rows_offset) : NULL;
    const u32 *gk = ng ? (const u32 *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->keys_offset) : NULL;
    for (u32 i = 0; i < ng; i++) nch += qs->glob_val[i] != g[i].value;
    qw32(&w, nch);
    for (u32 i = 0; i < ng; i++)
        if (qs->glob_val[i] != g[i].value) { qw32(&w, gk[i]); qw(&w, &qs->glob_val[i], 4); }
    /* reference states and key-values (raw) */
    qw32(&w, qs->ref_used);
    for (u32 i = 0; i < qs->ref_cap; i++)
        if (qs->refs[i].form) {
            RefState rs = qs->refs[i];
            rs.flags |= ref_untold(qs, &rs); /* (as it is loaded: the same game saved again is the same save) */
            qw_ref(&w, &rs);
        }
    qw32(&w, qs->kv_used);
    for (u32 i = 0; i < qs->kv_cap; i++) if (qs->kv[i].kind) qw(&w, &qs->kv[i], sizeof(KvSlot));
    /* VM blob */
    u32 vm_at = w.n;
    qw32(&w, 0);
    if (w.over) return 0;
    u32 vm_bytes = osk_script_save(qs->vm, w.p + w.n, w.cap - w.n);
    if (!vm_bytes) return 0;
    memcpy(w.p + vm_at, &vm_bytes, 4);
    w.n += vm_bytes;
    save_ext(qs, &w);
    if (w.over) return 0;
    memcpy(w.p + size_at, &w.n, 4);
    return w.n;
}

typedef struct { const u8 *p; u32 n, pos; int bad; } QR;
static void qr(QR *r, void *d, u32 k) {
    if (r->bad || k > r->n - r->pos) { r->bad = 1; memset(d, 0, k); return; }
    memcpy(d, r->p + r->pos, k);
    r->pos += k;
}
static u32 qr32(QR *r) { u32 v; qr(r, &v, 4); return v; }

static void qr_skip(QR *r, u64 k) {
    if (r->bad || k > r->n - r->pos) r->bad = 1;
    else r->pos += (u32)k;
}
static void qr_ref(QR *r, u32 version, RefState *s) {
    if (version < 3u) { qr(r, s, sizeof *s); return; }
    u32 v[REF_WORDS];
    u16 set = 0;
    qr(r, &set, 2);
    if (set >> REF_WORDS) r->bad = 1;
    for (u32 i = 0; i < REF_WORDS; i++) v[i] = !r->bad && (set >> i & 1u) ? qr32(r) : 0u;
    memcpy(s, v, sizeof *s);
}
OskResult osk_quest_save_check(const void *data, u32 size) {
    QR r = {(const u8 *)data, size, 0, 0};
    if (qr32(&r) != QSAVE_MAGIC) return OSK_ERR_FORMAT;
    const u32 version = qr32(&r), total = qr32(&r);
    if (r.bad || version < QSAVE_VERSION_MIN || total > size) return OSK_ERR_FORMAT;
    if (version > QSAVE_VERSION) return OSK_ERR_UNSUPPORTED;
    qr_skip(&r, 20);
    for (u32 n = qr32(&r); n && !r.bad; n--) {
        qr_skip(&r, 12);
        qr_skip(&r, (u64)qr32(&r) * 4u);
        qr_skip(&r, (u64)qr32(&r) * 8u);
        qr_skip(&r, (u64)qr32(&r) * 8u);
    }
    qr_skip(&r, (u64)qr32(&r) * 8u);
    for (u32 n = qr32(&r); n && !r.bad; n--) {
        RefState rs;
        qr_ref(&r, version, &rs);
    }
    qr_skip(&r, (u64)qr32(&r) * (version == 1u ? 16u : sizeof(KvSlot)));
    const u32 vm_bytes = qr32(&r);
    if (r.bad || r.pos > total || vm_bytes > total - r.pos) return OSK_ERR_FORMAT;
    return osk_script_save_check(r.p + r.pos, vm_bytes);
}

OskResult osk_quest_load(OskQuestSys *qs, const void *data, u32 size) {
    const OskResult whole = osk_quest_save_check(data, size); /* before anything of the running game is dropped */
    if (whole != OSK_OK) return whole;
    QR r = {(const u8 *)data, size, 0, 0};
    if (qr32(&r) != QSAVE_MAGIC) return OSK_ERR_FORMAT;
    u32 version = qr32(&r);
    if (version < QSAVE_VERSION_MIN || version > QSAVE_VERSION) return OSK_ERR_FORMAT;
    u32 total = qr32(&r);
    if (total > size) return OSK_ERR_FORMAT;
    /* reset dynamic state: quests, ref/value stores, running scenes, globals (back to their GLOB record values, so
     * globals changed after the save do not survive), the story event in flight, then the script VM (instances,
     * timers, suspended threads and queued events of the session being replaced) before its blob is loaded */
    memset(qs->scenes, 0, sizeof qs->scenes); /* (version 2 saves bring the running ones back below) */
    memset(qs->once, 0, sizeof qs->once);
    memset(qs->stats_memo, 0, sizeof qs->stats_memo);
    memset(qs->entry_memo, 0, sizeof qs->entry_memo);
    qs->once_at = 0;
    qs->nstop_clear = 0, qs->nfading = 0;
    qs->nscene_stop = 0;
    memset(qs->scene_upset, 0, sizeof qs->scene_upset);
    qs->walk_seq = 0;
    memset(qs->emotion, 0, sizeof qs->emotion);
    memset(qs->paths, 0, sizeof qs->paths); /* their threads make the call again (osk_script_load) */
    qs->shader_next = 0.f;
    qs->save_request = 0;
    qs->nstart_jobs = qs->nstart_waiters = 0; /* T-QSPIKE: starts in flight belong to the replaced session */
    osk_q_ai_reset(qs); /* T-QUEST: packages are re-evaluated after a load (not saved) */
    osk_q_kills_forget();
    qs->cur_event = NULL;
    if (qs->t.glob) {
        const OskRecGlob *g = (const OskRecGlob *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->rows_offset);
        for (u32 i = 0, ng = hdr(qs->t.glob)->count; i < ng; i++) qs->glob_val[i] = g[i].value;
    }
    osk_script_reset(qs->vm);
    if (qs->xload) qs->xload(qs->xsave_user, NULL, 0); /* the extra layer forgets the replaced session (old saves too) */
    qs->q3.loads++;
    qs->q3.vm_resets++;
    memset(qs->qstate, 0, (size_t)qs->nquest * sizeof(QState));
    memset(qs->stage_done, 0, lists_entries(qs->t.qust, 4) / 8 + 1);
    memset(qs->obj_state, 0, lists_entries(qs->t.qust, 8));
    memset(qs->alias_fill, 0, (size_t)lists_entries(qs->t.qust, 16) * 4);
    for (u32 i = 0; i < qs->ngifts; i++) qs->qgift[i].has = 0;
    qs->gift_gen = 0;
    memset(&qs->pmount, 0, sizeof qs->pmount);
    qs->alias_gen++;
    qs->run_gen++;
    memset(qs->refs, 0, (size_t)qs->ref_cap * sizeof(RefState));
    memset(qs->kv, 0, (size_t)qs->kv_cap * (sizeof(KvSlot) + 1u));
    qs->invfilt_flst_dirty = 1;
    osk_q_perks_changed();
    qs->ref_used = qs->ref_kept = qs->kv_used = qs->kv_legacy = 0;
    osk_q_any_ref_said(qs);
    qs->door_gen++;
    qr(&r, &qs->game_days, 8);
    qs->next_dyn = qr32(&r);
    qs->hud_quest = qr32(&r);
    qs->hud_obj = qr32(&r);
    qs->nnews = 0;
    qs->journal_gen++;
    u32 nt = qr32(&r), clearing[OSK_Q_STOP_CLEARS], nclearing = 0;
    qs->save_plugins = 1u;
    for (u32 i = 0; i < nt && !r.bad; i++) {
        u32 form = qr32(&r), flags = qr32(&r), stage = qr32(&r);
        int qi = osk_q_index(qs, form);
        const OskRecQust *q = qi >= 0 ? &qs->qrows[qi] : NULL;
        if (form >> 24 < 32u) qs->save_plugins |= 1u << (form >> 24);
        if (q) {
            qs->qstate[qi].flags = (u16)(flags & ~(u32)QS_CLEARING);
            qs->qstate[qi].stage = (s32)stage;
            if ((flags & QS_CLEARING) && nclearing < OSK_Q_STOP_CLEARS) clearing[nclearing++] = (u32)qi;
        }
        u32 nd = qr32(&r);
        for (u32 k = 0; k < nd && !r.bad; k++) {
            u32 si = qr32(&r);
            if (!q) continue;
            const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
            for (u32 j = 0; j < q->stages.count; j++)
                if (sg[j].index == si) { u32 b = q->stages.first + j; qs->stage_done[b >> 3] |= (u8)(1u << (b & 7)); }
        }
        u32 no = qr32(&r);
        for (u32 k = 0; k < no && !r.bad; k++) {
            u32 oi = qr32(&r), os = qr32(&r);
            if (!q) continue;
            int ix = obj_index(qs, q, oi);
            if (ix >= 0) qs->obj_state[q->objectives.first + (u32)ix] = (u8)os;
        }
        u32 na = qr32(&r);
        for (u32 k = 0; k < na && !r.bad; k++) {
            u32 id = qr32(&r), f = qr32(&r);
            u32 ak;
            if (q && osk_q_alias_filled_index(qs, form, id, &ak)) qs->alias_fill[ak] = f;
        }
    }
    for (u32 i = 0; i < nclearing; i++) stop_clear_later(qs, clearing[i]);
    u32 nch = qr32(&r);
    for (u32 i = 0; i < nch && !r.bad; i++) {
        u32 gf = qr32(&r);
        f32 v;
        qr(&r, &v, 4);
        osk_quest_set_global(qs, gf, v);
    }
    /* the saved clock globals are the saved clock (the caller restores its clock too): not a script write */
    for (int k = 0; k < 6; k++) qs->clock_written[k] = qs->clock_glob[k] >= 0 ? qs->glob_val[qs->clock_glob[k]] : 0.f;
    u32 nref = qr32(&r);
    if (!r.bad && nref <= OSK_Q_TABLE_MAX) refs_make_room(qs, nref);
    u32 nlost = 0;
    for (u32 i = 0; i < nref && !r.bad; i++) {
        RefState rs;
        qr_ref(&r, version, &rs);
        RefState *d = r.bad || !rs.form ? NULL : osk_q_ref(qs, rs.form, 1);
        if (d) {
            if (rs.flags & RS_LOADED) rs.flags |= RS_LOADED_SAVE;
            /* scripts that began while it was away, in a version that did not note that they have to be told */
            else rs.flags |= ref_untold(qs, &rs);
            *d = rs;
        }
        else if (!r.bad) nlost++;
    }
    u32 nkv = qr32(&r);
    if (!r.bad && nkv <= OSK_Q_TABLE_MAX) kv_make_room(qs, nkv);
    for (u32 i = 0; i < nkv && !r.bad; i++) {
        KvSlot s;
        if (version == 1) { /* packed u64 key: kept as is until its key is looked up (osk_q_kv) */
            struct { u64 key; u32 val, pad; } old;
            qr(&r, &old, sizeof old);
            memset(&s, 0, sizeof s);
            s.kind = KV_LEGACY, s.a = (u32)old.key, s.b = (u32)(old.key >> 32), s.val = old.val;
            if (!old.key) continue;
        } else {
            qr(&r, &s, sizeof s);
            if (!s.kind) continue;
        }
        if (qs->kv_used * 4 >= qs->kv_cap * 3 || !kv_insert_raw(qs, &s)) nlost++;
    }
    qs->fact_gen++;
    if (nlost) OSK_LOGE("quest: %u references or values of the save do not fit (%u, %u)", (unsigned)nlost, (unsigned)nref, (unsigned)nkv);
    u32 vm_bytes = qr32(&r);
    if (r.bad || r.pos > size || r.pos > total || vm_bytes > size - r.pos || vm_bytes > total - r.pos) return OSK_ERR_FORMAT;
    if (version >= 2) {
        qs->fights_real = 0; /* (a save of 1.1 or before does not say) */
        load_ext(qs, r.p + r.pos + vm_bytes, total - (r.pos + vm_bytes));
        osk_q_ai_after_load(qs);
    }
    /* script instances of running quests come back from the VM blob */
    for (u32 i = 0; i < qs->nquest; i++) if (qs->qstate[i].flags & QS_STARTED) qs->qstate[i].flags |= QS_ATTACHED;
    osk_script_set_game_hours(qs->vm, qs->game_days * 24.0); /* T-QUEST2: game-time timers restore against the saved clock */
    return osk_script_load_bound(qs->vm, r.p + r.pos, vm_bytes, qs->bind, base_of_scripts, qs);
}

const char *osk_quest_location_name(const OskQuestSys *qs, u32 location) {
    if (!qs || !qs->t.lctn || !location) return "";
    const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, location);
    const char *n = l && l->name ? osk_q_str(qs, l->name) : NULL;
    return n ? n : "";
}
