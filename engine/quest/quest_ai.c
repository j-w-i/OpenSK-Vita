/* AI package runtime, trigger volumes, emulated animation events and player control state. Owner: T-QUEST.
 * Data: quest_ai.osk (osk/records_ai.h, tool osk-questai). See quest.h "T-QUEST: AI packages" for the model.
 *
 * Cost model (game thread, no allocation): tracking scan once per second over running quests with alias packages and
 * running scenes; package selection (condition runs) for at most AI_EVALS_PER_UPDATE actors per update, each actor
 * every 0.5 s; movement + completion checks for every tracked actor each update (a few float ops each); trigger
 * volumes every 0.1 s against a near list (<= 256 volumes in the player's space) rebuilt when the player moved 1024
 * units. */
#include "core/fidelity.h"
#include "game/stats.h"
#include "quest/quest_internal.h"

#include <osk/actor_values.h>
#include <osk/packages.h>
#include <osk/records_door.h>
#include <osk/records_magic.h>
#include <osk/records_subrec.h>
#include <osk/records_ui.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/math.h"
#include "core/profile.h"

#define AI_EVAL_PERIOD 0.5f
#define AI_EVALS_PER_UPDATE 8
#define AI_SCAN_PERIOD 1.0f
#define SCAN_NEAR 8192.f /* T-QUEST8: the last slots are for actors this near to the player */
#define SCAN_NEAR_SLOTS 24
#define TRIG_PERIOD 0.2f /* the player: twice as often */
#define POSE_BLOCK 0x000AA7CCu    /* MQ101's block */
static int block_mark(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading);
static void pose_enter(OskQuestSys *qs, u32 ref);
#define ANIM_DELAY 2.0f        /* PlayIdle -> registered animation event */
#define ANIM_FALLBACK 6.0f     /* registered event with no animation call seen: delivered after this (emulated) */
#define USE_TIME 4.0f          /* a use of a weapon or a spell */

/* walk, jog, run, fast walk (units/s): NPC_Default_MT's walk and run, and 0.65 and 0.15 of the way from one to the other
 * (fJog- and fFastWalkInterpolationBetweenWalkAndRun). Measured in the original: Hadvar on the road to Riverwood 265, Camilla 123. */
static const f32 kSpeed[4] = {80.f, 268.f, 370.f, 124.f};

/* ---------------------------------------------------------------- tables */
static const OskRecTableHeader *th(const void *t) { return (const OskRecTableHeader *)t; }
static int tab_ok(const void *t, u32 fourcc, u32 row) {
    if (!t) return 0;
    const OskRecTableHeader *h = th(t);
    return h->magic == OSK_RECORDS_MAGIC && h->rec_type == fourcc && h->row_size == row;
}
static const OskRecPkai *pkai_of(const OskQuestSys *qs, u32 pkg) {
    return qs->t.pkai && pkg ? (const OskRecPkai *)osk_rec_find(qs->t.pkai, pkg) : NULL;
}
static u8 goes_at(const OskRecPkai *p) { return p ? osk_package_speed(p->pkdt_flags, p->speed) : 0; }
static const OskRecPkaiLeaf *leaves_of(const OskQuestSys *qs, const OskRecPkai *p) {
    return (const OskRecPkaiLeaf *)osk_rec_list(qs->t.pkai, p->leaves, 5);
}
static const OskRecPkaiInput *inputs_of(const OskQuestSys *qs, const OskRecPkai *p) {
    return (const OskRecPkaiInput *)osk_rec_list(qs->t.pkai, p->inputs, 4);
}
static int conds_ok(OskQuestSys *qs, OskRecCondRef r, const OskCondCtx *ctx) {
    if (!r.count || !qs->t.aicn) return 1;
    const OskRecTableHeader *h = th(qs->t.aicn);
    if (r.first + r.count > h->count) return 1;
    qs->ai_st.cond_evals++;
    const OskRecCond *pool = (const OskRecCond *)((const u8 *)qs->t.aicn + h->rows_offset);
    return osk_quest_cond_eval_list(qs, pool + r.first, r.count, ctx);
}
/* ... of a package or of a step in it: "package data" is that package's, also before he runs it (DefaultMasterPackage patrols from
 * a link "if linked to it": its whole tree was judged by what he did just then, and said no). */
static int pkg_conds_ok(OskQuestSys *qs, OskRecCondRef r, const OskCondCtx *ctx, u32 pkg) {
    const u32 ref = qs->cond_ref, was = qs->cond_pkg;
    qs->cond_ref = ctx->subject, qs->cond_pkg = pkg;
    const int ok = conds_ok(qs, r, ctx);
    qs->cond_ref = ref, qs->cond_pkg = was;
    return ok;
}
int osk_q_trig_row(const OskQuestSys *qs, u32 form) {
    if (!qs->t.trig) return -1;
    const OskRecTrig *t = (const OskRecTrig *)osk_rec_find(qs->t.trig, form);
    if (!t) return -1;
    return (int)(t - (const OskRecTrig *)((const u8 *)qs->t.trig + th(qs->t.trig)->rows_offset));
}
static const OskRecTrig *trig_at(const OskQuestSys *qs, u32 row, u32 *form) {
    const OskRecTableHeader *h = th(qs->t.trig);
    if (form) *form = ((const u32 *)((const u8 *)qs->t.trig + h->keys_offset))[row];
    return (const OskRecTrig *)((const u8 *)qs->t.trig + h->rows_offset) + row;
}

/* PSDT window (same semantics as engine/actor/schedule.c: duration in minutes, 0 = 1 hour) */
static int sched_ok(const OskQuestSys *qs, const OskRecPkai *p) {
    double days = qs->game_days;
    int dow = (int)(((u32)days + 1u) % 7u);
    if (p->day_of_week >= 0) {
        int d = p->day_of_week, ok;
        switch (d) {
        case 7: ok = dow >= 1 && dow <= 5; break;
        case 8: ok = dow == 0 || dow == 6; break;
        case 9: ok = dow == 1 || dow == 3 || dow == 5; break;
        case 10: ok = dow == 2 || dow == 4; break;
        default: ok = d == dow; break;
        }
        if (!ok) return 0;
    }
    if (p->hour < 0) return 1;
    f32 hour = (f32)((days - floor(days)) * 24.0);
    f32 start = (f32)p->hour + (p->minute > 0 ? (f32)p->minute / 60.f : 0.f);
    f32 len = p->duration > 0 ? (f32)p->duration / 60.f : 1.f;
    if (len >= 24.f) return 1;
    f32 rel = hour - start;
    while (rel < 0.f) rel += 24.f;
    while (rel >= 24.f) rel -= 24.f;
    return rel < len;
}

static int proc_completes(u8 proc) {
    switch (proc) {
    case OSK_AIPROC_TRAVEL: case OSK_AIPROC_ESCORT: case OSK_AIPROC_FOLLOW_TO: case OSK_AIPROC_PATROL:
    case OSK_AIPROC_SIT: case OSK_AIPROC_SLEEP: case OSK_AIPROC_EAT: case OSK_AIPROC_USE_IDLE_MARKER:
    case OSK_AIPROC_ACTIVATE: case OSK_AIPROC_ACQUIRE: case OSK_AIPROC_SAY: case OSK_AIPROC_SHOUT:
    case OSK_AIPROC_FORCE_GREET: case OSK_AIPROC_LOCK_DOORS: case OSK_AIPROC_UNLOCK_DOORS: case OSK_AIPROC_FIND:
    case OSK_AIPROC_FLEE: case OSK_AIPROC_USE_WEAPON: case OSK_AIPROC_USE_MAGIC: case OSK_AIPROC_DIALOGUE_ACTIVATE:
    case OSK_AIPROC_FLIGHT_GRAB: case OSK_AIPROC_WAIT: case OSK_AIPROC_OTHER:
        return 1;
    default: return 0;
    }
}

static int quest_trace_on(void) {
    static int cached = -1;
    if (cached < 0) cached = getenv("OSK_QUEST_TRACE") != NULL;
    return cached;
}

/* Per-AiActor auxiliary state for Sandbox, Wander, Wait, Guard, Pursue, Dialogue, Done, TreeConditionalItem,
 * and cached door_toward() result (eliminates scanning ~7,500 doors/actor/frame in move_step).
 * Indexed by (a - qs->ai); zero heap allocation. */
typedef struct AiProcAux {
    const OskQuestSys *qs;
    const void *refl_tab;
    const OskQuestSys *door_qs;
    u32 ref;
    f32 anchor[3];
    u32 anchor_world, anchor_cell;
    f32 sub_timer;     /* time remaining in current sandbox / wander / guard phase */
    f32 wait_dur;      /* WAIT / HOLD duration from package float input (0 = indefinite) */
    u32 rng;
    u8 sub_mode;       /* SANDBOX: 0 idle/pause, 1 wander, 2 furniture/idle marker, 3 converse; OTHER: 1 pursue, 2 done */
    u8 has_anchor;
    u8 guard_phase;
    u8 starts_dead;    /* cached REFL OSK_REFL_STARTS_DEAD: 0 unknown, 1 alive, 2 starts dead */
    /* Cached door_toward() result for move_step: -1 uncached, -2 none, >=0 row index in qs->t.door. */
    s32 door_row;
    u32 door_sw, door_sc, door_tw, door_tc, door_egen;
    u8 door_seen;
    f32 door_pos[2], door_goal[2];
    f32 esc_t;             /* ESCORT: until he looks again whether the other keeps up */
    u8 esc_waits;          /* ... and what he does meanwhile */
    u8 fol_on;             /* FOLLOW: on his way to them */
    f32 pace_at[2], pace_t; /* walker_step: how long he has been about this place without getting away from it */
    /* Cached immutable per-actor lookups + stationary trigger generation */
    const OskRecList *npkg_row;
    u8 npkg_valid;
    u8 trig_egen_valid;
    u16 pad_aux;
    u32 trig_egen;
    u32 trig_rgen;
    f32 day_pos[3];        /* from_his_day: where his day had him as the quest took him */
    u32 day;
    u32 again;             /* the package he does once more (body_moved): its end has been told */
    f32 settle_t;          /* SANDBOX: until he looks again (settle_at) */
    u8 settled, settle_load;
} AiProcAux;
static AiProcAux s_ai_aux[OSK_Q_AI_MAX];

static AiProcAux *ai_aux(const OskQuestSys *qs, const AiActor *a) {
    ptrdiff_t idx = a - qs->ai;
    if (idx < 0 || idx >= (ptrdiff_t)OSK_Q_AI_MAX) return NULL;
    AiProcAux *x = &s_ai_aux[idx];
    if (x->ref != a->ref || x->qs != qs || x->refl_tab != qs->t.refl) {
        memset(x, 0, sizeof *x);
        x->qs = qs;
        x->refl_tab = qs->t.refl;
        x->ref = a->ref;
        x->door_row = -1;
        x->rng = a->ref ^ 0x9E3779B9u;
        if (!x->rng) x->rng = 0x13579BDFu;
    }
    return x;
}
static f32 ai_aux_rng(AiProcAux *x) {
    u32 s = x->rng ? x->rng : 0x13579BDFu;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    x->rng = s;
    return (f32)(s & 0xFFFFu) * (1.f / 65536.f);
}
static int package_completes(const OskQuestSys *qs, u32 pkg) {
    const OskRecPkai *p = pkai_of(qs, pkg);
    if (!p) return 0;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    for (u32 i = 0; i < p->leaves.count; i++) if (proc_completes(l[i].proc)) return 1;
    return 0;
}

/* ---------------------------------------------------------------- refs / space */
typedef struct Spot { f32 pos[3]; u32 world, cell; } Spot;
static int same_space(u32 w1, u32 c1, u32 w2, u32 c2) { return c1 ? c1 == c2 : (!c2 && w1 == w2); }
static f32 dist2d(const f32 a[3], const f32 b[3]) {
    f32 dx = a[0] - b[0], dy = a[1] - b[1];
    return sqrtf(dx * dx + dy * dy);
}
static int live_pos(const OskQuestSys *qs, u32 ref, Spot *s) {
    return ref != OSK_PLAYER_REF && qs->wf.ref_position && qs->wf.ref_position(qs->wf.user, ref, s->pos, &s->world, &s->cell);
}
static int ref_spot(const OskQuestSys *qs, u32 ref, Spot *s) {
    memset(s, 0, sizeof *s);
    if (!ref) return 0;
    if (live_pos(qs, ref, s)) return 1;
    return osk_q_ref_loc(qs, ref, s->pos, NULL, &s->world, &s->cell);
}
static int editor_spot(const OskQuestSys *qs, u32 ref, Spot *s) {
    memset(s, 0, sizeof *s);
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (l) { memcpy(s->pos, l->pos, 12); s->world = l->world; s->cell = l->cell; return 1; }
    const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, ref) : NULL;
    if (a) { memcpy(s->pos, a->pos, 12); s->world = a->world; s->cell = a->cell; return 1; }
    return 0;
}
int osk_quest_ref_editor_place(const OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell) {
    Spot s;
    if (!qs || !editor_spot(qs, ref, &s)) return 0;
    memcpy(pos, s.pos, 12), *world = s.world, *cell = s.cell;
    return 1;
}
int osk_quest_ref_gone_to(void *user, u32 ref, u32 *world, u32 *cell, f32 pos[3]) {
    const OskQuestSys *qs = (const OskQuestSys *)user;
    Spot now, was;
    if (!qs || ref == OSK_PLAYER_REF || !editor_spot(qs, ref, &was) || !ref_spot(qs, ref, &now) || (!now.world && !now.cell)) return 0;
    if (same_space(now.world, now.cell, was.world, was.cell)) {
        const f32 dx = now.pos[0] - was.pos[0], dy = now.pos[1] - was.pos[1], dz = now.pos[2] - was.pos[2];
        if (dx * dx + dy * dy + dz * dz < 64.f * 64.f) return 0;
    }
    memcpy(pos, now.pos, 12), *world = now.cell ? 0u : now.world, *cell = now.cell;
    return 1;
}
static u32 linked_ref(const OskQuestSys *qs, u32 ref, u32 keyword) {
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (l && l->linked.count) {
        const u32 *e = osk_q_list(qs->t.refl, l->linked, 2);
        for (u32 i = 0; i < l->linked.count; i++) if (e[2 * i] == keyword) return e[2 * i + 1];
    }
    const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, ref) : NULL;
    if (a && a->linked.count) {
        const u32 *e = osk_rec_list(qs->t.aref, a->linked, 2);
        for (u32 i = 0; i < a->linked.count; i++) if (e[2 * i] == keyword) return e[2 * i + 1];
    }
    return 0;
}
static int is_actor(const OskQuestSys *qs, u32 ref) {
    if (ref == OSK_PLAYER_REF) return 1;
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (l) return (l->flags & OSK_REFL_ACTOR) != 0;
    const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, ref) : NULL;
    if (a) return (a->flags & OSK_AREF_F_ACTOR) != 0;
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    return r && (r->flags & RS_DYNAMIC) && r->base && qs->t.npc && osk_rec_find(qs->t.npc, r->base);
}
int osk_quest_ref_is_actor(const OskQuestSys *qs, u32 ref) { return qs && ref && is_actor(qs, ref); }
static int ref_dead(OskQuestSys *qs, u32 ref) { return osk_q_ref_dead(qs, ref); }
/* no place in Skyrim is a million units out: a position like that is a fault upstream (Paarthurnax was put in High
 * Hrothgar at 77 million, MQ301 10 waited for him there 2250 s); kept where he was */
static void set_logical_at(OskQuestSys *qs, u32 ref, const f32 pos[3], u32 world, u32 cell, int line) {
    if (!(fabsf(pos[0]) < 1e6f && fabsf(pos[1]) < 1e6f && fabsf(pos[2]) < 1e6f)) {
        static u32 warned;
        if (warned++ < 8)
            OSK_LOGW("quest: %08x not moved to (%.0f %.0f %.0f) world %08x cell %08x (quest_ai.c:%d)", (unsigned)ref, (double)pos[0], (double)pos[1],
                     (double)pos[2], (unsigned)world, (unsigned)cell, line);
        return;
    }
    RefState *r = osk_q_ref(qs, ref, 1);
    if (!r) return;
#ifndef __vita__
    { /* OSK_AI_TRACE: who was put somewhere at once, and by what */
        static u32 tr = 1;
        if (tr == 1) { const char *e = getenv("OSK_AI_TRACE"); tr = e ? (u32)strtoul(e, NULL, 16) : 0; }
        if (tr && ref == tr && (r->world != (cell ? 0 : world) || r->cell != cell || dist2d(r->pos, pos) > 300.f))
            OSK_LOGI("AITRACE %08X put (%.0f %.0f %.0f) w%X c%X -> (%.0f %.0f %.0f) w%X c%X by quest_ai.c:%d", (unsigned)ref, (double)r->pos[0], (double)r->pos[1], (double)r->pos[2],
                     (unsigned)r->world, (unsigned)r->cell, (double)pos[0], (double)pos[1], (double)pos[2], (unsigned)world, (unsigned)cell, line);
    }
#endif
    r->flags |= RS_MOVED;
    memcpy(r->pos, pos, 12);
    r->world = cell ? 0 : world;
    r->cell = cell;
}
#define set_logical(qs, ref, pos, world, cell) set_logical_at((qs), (ref), (pos), (world), (cell), __LINE__)

/* Door routing (T-QUEST5): a breadth-first search over the door graph finds the first space on a shortest chain of
 * doors from (w, c) to (tw, tc) (porch worldspace -> city -> Tamriel -> mountain interior); the walker then takes the
 * nearest door into that space. One-hop lookups (the old behaviour) left walkers stuck in any space with no door straight
 * into the target. Results are cached per (from, to) pair, so the scan (<= DR_DEPTH passes over the door table) runs
 * once per trip. */
#define DR_DEPTH 8
#define DR_HASH 4096u /* spaces visited per search (power of two) */
#define DR_CACHE 32u
typedef struct { u32 w, c; } DrSpace; /* normalised: an interior has w == 0 */
typedef struct { DrSpace s, hop; u8 level, used; } DrNode;
typedef struct { const void *tab; DrSpace from, to, hop; u32 egen; u8 ok; } DrCache;
static DrNode g_dr_nodes[DR_HASH];
static DrCache g_dr_cache[DR_CACHE];
static u32 g_dr_next;
static DrSpace dr_space(u32 w, u32 c) { DrSpace s = {c ? 0u : w, c}; return s; }
static int dr_eq(DrSpace a, DrSpace b) { return a.w == b.w && a.c == b.c; }
static DrNode *dr_slot(DrSpace s, int add) {
    u32 h = (s.c * 2654435761u) ^ (s.w * 40503u);
    for (u32 i = 0; i < DR_HASH; i++) {
        DrNode *n = &g_dr_nodes[(h + i) & (DR_HASH - 1)];
        if (!n->used) {
            if (!add || i > DR_HASH / 2) return NULL;
            n->used = 1;
            n->s = s;
            return n;
        }
        if (dr_eq(n->s, s)) return n;
    }
    return NULL;
}
/* A door nobody walks through: the PrisonMarker (DOOR 00000004) in a jail cell, whose XTEL only the jail uses to let the
 * prisoner out. Riften's stood in the Ratway (RiftenJail01) and the main-quest run walked to it for 300 s on its way
 * out to Riften. */
static int door_marker(const OskQuestSys *qs, u32 ref) {
    const OskRecRefLoc *l = qs->t.refl ? (const OskRecRefLoc *)osk_rec_find(qs->t.refl, ref) : NULL;
    return l && l->base == 0x00000004u;
}
/* First space on a shortest chain of enabled doors from `from` to `to`; 0 when none within DR_DEPTH doors. */
static int door_first_hop(const OskQuestSys *qs, DrSpace from, DrSpace to, DrSpace *hop) {
    for (u32 i = 0; i < DR_CACHE; i++) {
        const DrCache *k = &g_dr_cache[i];
        if (k->tab == qs->t.door && k->egen == qs->enable_gen && dr_eq(k->from, from) && dr_eq(k->to, to)) { *hop = k->hop; return k->ok; }
    }
    const OskRecTableHeader *h = th(qs->t.door);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    memset(g_dr_nodes, 0, sizeof g_dr_nodes);
    DrNode *root = dr_slot(from, 1);
    int found = 0;
    DrSpace res = {0, 0};
    if (root) root->level = 0;
    for (u8 lv = 0; root && lv < DR_DEPTH && !found; lv++) {
        int grew = 0;
        for (u32 i = 0; i < h->count && !found; i++) {
            const OskRecDoor *d = &rows[i];
            DrNode *src = dr_slot(dr_space(d->world, d->cell), 0);
            if (!src || src->level != lv) continue;
            DrSpace ds = dr_space(d->dest_world, d->dest_cell);
            if (!ds.w && !ds.c) continue;
            if (dr_slot(ds, 0) || osk_quest_ref_disabled((OskQuestSys *)qs, keys[i]) || door_marker(qs, keys[i])) continue;
            DrNode *n = dr_slot(ds, 1);
            if (!n) continue;
            n->level = (u8)(lv + 1);
            n->hop = lv == 0 ? ds : src->hop;
            grew = 1;
            if (dr_eq(ds, to)) { found = 1; res = n->hop; }
        }
        if (!grew) break;
    }
    DrCache *k = &g_dr_cache[g_dr_next++ % DR_CACHE];
    k->tab = qs->t.door;
    k->from = from;
    k->to = to;
    k->egen = qs->enable_gen;
    k->hop = res;
    k->ok = (u8)found;
    *hop = res;
    return found;
}
/* Door from space (w, c) at pos leading towards (tw, tc): the nearest door into the first space of a shortest door
 * chain, else (from an interior) any door to an exterior. Returns the DOOR row or NULL. A door that leads right into the
 * goal's space counts with the way from its other side to the goal: Arngeir, on his way to High Hrothgar's courtyard, went
 * out of the front door whenever that was a step nearer, and stood there for good (MQ105 100). A floor up or down is a flight
 * of stairs away, and a back door (locked, or for "minimal use") is only for who has no other nearby: Camilla led the way to the
 * bridge by the shop's locked door upstairs and was gone. */
static f32 door_way(const f32 a[3], const f32 b[3]) {
    const f32 dz = fabsf(b[2] - a[2]);
    return dist2d(a, b) + (dz > 64.f ? 2.f * dz : 0.f);
}
static f32 door_cost(const OskRecDoor *d, const f32 pos[3], const f32 *goal) {
    return door_way(pos, d->pos) + (goal ? door_way(d->dest_pos, goal) : 0.f) + (d->flags & 0x100u ? 1024.f : 0.f) +
           (d->flags & 0x200u ? 8192.f : 0.f);
}
static const OskRecDoor *door_toward(const OskQuestSys *qs, u32 w, u32 c, const f32 pos[3], const f32 goal[3], u32 tw, u32 tc, u32 *form,
                                     int multi) {
    if (!qs->t.door) return NULL;
    const OskRecTableHeader *h = th(qs->t.door);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    DrSpace hop = dr_space(tw, tc);
    const int have_hop = multi ? door_first_hop(qs, dr_space(w, c), hop, &hop) : 1;
    const OskRecDoor *best = NULL, *any_out = NULL;
    f32 bd2 = 1e30f, ad2 = 1e30f;
    u32 bf = 0, af = 0;
    const int ends = goal && have_hop && dr_eq(hop, dr_space(tw, tc));
    for (u32 i = 0; i < h->count; i++) {
        const OskRecDoor *d = &rows[i];
        if (c ? d->cell != c : (d->cell || d->world != w)) continue;
        /* Check destination BEFORE distance and BEFORE osk_quest_ref_disabled: eliminates >99.9% of Tamriel's ~3000 doors! */
        const int is_hop = have_hop && (hop.c ? d->dest_cell == hop.c : (!d->dest_cell && d->dest_world == hop.w));
        if (is_hop) {
            const f32 dd2 = door_cost(d, pos, ends ? goal : NULL);
            if (dd2 >= bd2) continue;
            if (osk_quest_ref_disabled((OskQuestSys *)qs, keys[i]) || door_marker(qs, keys[i])) continue;
            bd2 = dd2; best = d; bf = keys[i];
        } else if (!best && c && !d->dest_cell && d->dest_world) {
            const f32 dd2 = door_cost(d, pos, NULL);
            if (dd2 >= ad2) continue;
            if (osk_quest_ref_disabled((OskQuestSys *)qs, keys[i]) || door_marker(qs, keys[i])) continue;
            ad2 = dd2; any_out = d; af = keys[i];
        }
    }
    if (best) { if (form) *form = bf; return best; }
    if (form) *form = af;
    return any_out;
}

/* Cached door_toward() for move_step: avoids rescanning all ~7,500 doors every frame while an actor walks toward a door in the
 * same space. Re-queries when space, goal, enable_gen, or >512 u position changes. seen: where no door leads right there, the first
 * of the way (a housecarl on the tundra whose place is Dragonsreach). */
static const OskRecDoor *door_toward_cached(const OskQuestSys *qs, const AiActor *a, u32 w, u32 c, const f32 pos[3],
                                            const f32 goal[3], u32 tw, u32 tc, int seen) {
    if (!qs->t.door) return NULL;
    AiProcAux *ax = ai_aux(qs, a);
    const OskRecTableHeader *h = th(qs->t.door);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    if (ax && ax->door_qs == qs && ax->door_row != -1 &&
        ax->door_sw == w && ax->door_sc == c && ax->door_tw == tw && ax->door_tc == tc &&
        ax->door_egen == qs->enable_gen && ax->door_seen == (u8)seen) {
        if (ax->door_row == -2) return NULL;
        const f32 dx = pos[0] - ax->door_pos[0], dy = pos[1] - ax->door_pos[1];
        if (dx * dx + dy * dy < 512.f * 512.f && (u32)ax->door_row < h->count && dist2d(ax->door_goal, goal) < 512.f)
            return &rows[ax->door_row];
    }
    const OskRecDoor *d = door_toward(qs, w, c, pos, goal, tw, tc, NULL, 0);
    if (!d && seen) d = door_toward(qs, w, c, pos, goal, tw, tc, NULL, 1);
    if (ax) {
        ax->door_qs = qs;
        ax->door_sw = w; ax->door_sc = c;
        ax->door_tw = tw; ax->door_tc = tc;
        ax->door_egen = qs->enable_gen;
        ax->door_seen = (u8)seen;
        ax->door_pos[0] = pos[0]; ax->door_pos[1] = pos[1];
        ax->door_goal[0] = goal[0]; ax->door_goal[1] = goal[1];
        ax->door_row = d ? (s32)(d - rows) : -2;
    }
    return d;
}
/* A point to aim for inside interior cell `cell`: the arrival marker of a door leading into it. */
static int cell_entry(const OskQuestSys *qs, u32 cell, Spot *s) {
    if (!qs->t.door) return 0;
    const OskRecTableHeader *h = th(qs->t.door);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    for (u32 i = 0; i < h->count; i++)
        if (rows[i].dest_cell == cell) {
            memcpy(s->pos, rows[i].dest_pos, 12);
            s->world = 0;
            s->cell = cell;
            return 1;
        }
    return 0;
}

/* ---------------------------------------------------------------- tracking */
static inline int ai_slot_of(const OskQuestSys *qs, u32 ref) {
    if (!ref) return -1;
    u32 h = (ref * 2654435761u) >> 24;
    for (u32 step = 0; step < 256u; step++) {
        u8 v = qs->ai_hash[(h + step) & 255u];
        if (!v) return -1;
        if (qs->ai_ref[v - 1u] == ref) return (int)(v - 1u);
    }
    return -1;
}
static void ai_hash_rebuild(OskQuestSys *qs) {
    memset(qs->ai_hash, 0, sizeof qs->ai_hash);
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        u32 ref = qs->ai_ref[i];
        if (!ref) continue;
        u32 h = (ref * 2654435761u) >> 24;
        while (qs->ai_hash[h]) h = (h + 1u) & 255u;
        qs->ai_hash[h] = (u8)(i + 1u);
    }
}
static AiActor *ai_find(OskQuestSys *qs, u32 ref) {
    const int i = ai_slot_of(qs, ref);
    return i >= 0 ? &qs->ai[i] : NULL;
}
static AiActor *ai_add(OskQuestSys *qs, u32 ref) {
    AiActor *a = ai_find(qs, ref);
    if (a) return a;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++)
        if (!qs->ai[i].ref) {
            a = &qs->ai[i];
            memset(a, 0, sizeof *a);
            a->ref = qs->ai_ref[i] = ref;
            u32 h = (ref * 2654435761u) >> 24;
            while (qs->ai_hash[h]) h = (h + 1u) & 255u;
            qs->ai_hash[h] = (u8)(i + 1u);
            a->scene_act = -1;
            qs->ai_st.tracked++;
            if (qs->ai_st.tracked > qs->ai_st.tracked_peak) qs->ai_st.tracked_peak = qs->ai_st.tracked;
            return a;
        }
    return NULL;
}

/* Alias scripts of the quests that hold `ref` with packages (and its own scripts) receive package events. */
static void send_pkg_event(OskQuestSys *qs, AiActor *a, u32 name, u32 pkg) {
    if (name == OSK_SCR_NONE) return;
    OskScriptValue arg = osk_script_obj(pkg, 0);
    if (a->ref != OSK_PLAYER_REF) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, a->ref, 0);
    osk_script_send_event(qs->vm, osk_script_obj(a->ref, 0), name, &arg, 1);
    if (a->quest) {
        int qi = osk_q_index(qs, a->quest);
        if (qi >= 0) {
            const OskRecQust *q = &qs->qrows[qi];
            const OskRecQuestAlias *al = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
            for (u32 i = 0; i < q->aliases.count; i++)
                if (al[i].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + i] == a->ref)
                    osk_script_send_event(qs->vm, osk_script_obj(a->quest, (u16)(al[i].id + 1)), name, &arg, 1);
        }
    }
}

static void pkg_fragment(OskQuestSys *qs, AiActor *a, u32 pkg, u16 kind) {
    const OskRecPkai *p = pkai_of(qs, pkg);
    if (!p || !(p->flags & OSK_PKAI_F_HAS_FRAGMENTS) || !qs->bind) return;
    OskScriptValue arg = osk_script_obj(a->ref, 0);
    u32 sid = osk_script_run_fragment_args(qs->vm, qs->bind, pkg, kind, 0, &arg, 1);
    if (sid) qs->ai_st.fragments_run++;
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE package %08X fragment kind %u on %08X: %u", pkg, kind, a->ref, sid);
}

/* ---------------------------------------------------------------- leaves */
static u32 alias_target(OskQuestSys *qs, const AiActor *a, u32 alias_id) {
    u32 q = a->quest;
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (p && p->quest) q = p->quest;
    return q ? osk_quest_alias_ref(qs, q, alias_id) : 0;
}

/* Resolves a Location / SingleRef / TargetSelector input to a spot (and the ref it names). */
static int input_spot(OskQuestSys *qs, AiActor *a, const OskRecPkaiInput *in, Spot *s, u32 *ref, f32 *radius) {
    u32 r = 0;
    *ref = 0;
    if (radius) *radius = 0;
    if (in->kind == OSK_AIIN_LOCATION) {
        if (radius) *radius = (f32)in->b;
        switch (in->sub) {
        case OSK_PLOC_NEAR_REF: r = in->a; break;
        case OSK_PLOC_IN_CELL: return cell_entry(qs, in->a, s);
        case OSK_PLOC_NEAR_EDITOR: return editor_spot(qs, a->ref, s);
        case 6: r = linked_ref(qs, a->ref, in->a); break;   /* near linked ref (keyword) */
        case 8: r = alias_target(qs, a, in->a); break;      /* alias ref */
        default: return ref_spot(qs, a->ref, s);            /* near current / self / package loc / alias loc */
        }
    } else if (in->kind == OSK_AIIN_SINGLE_REF || in->kind == OSK_AIIN_TARGET_SELECTOR) {
        switch (in->sub) {
        case OSK_AITGT_REF: r = in->a; break;
        case OSK_AITGT_LINKED_REF: r = linked_ref(qs, a->ref, in->a); break;
        case OSK_AITGT_ALIAS: r = alias_target(qs, a, in->a); break;
        case OSK_AITGT_SELF: r = a->ref; break;
        default: return 0;
        }
    } else return 0;
    *ref = r;
    return r ? ref_spot(qs, r, s) : 0;
}

static int leaf_runnable(OskQuestSys *qs, AiActor *a, const OskRecPkaiLeaf *lf) {
    OskCondCtx ctx = {a->quest, a->ref, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
    return pkg_conds_ok(qs, lf->cond, &ctx, a->pkg);
}

/* ---------------------------------------------------------------- horses ("Ride Horse if Possible?") */
static int is_horse(const OskQuestSys *qs, u32 ref) {
    u32 base = qs->t.hrse && ref ? osk_q_ref_base((OskQuestSys *)qs, ref) : 0;
    return base && osk_rec_find(qs->t.hrse, base) != NULL;
}
static void set_mounted(OskQuestSys *qs, u32 horse, int on) { /* (a dragon: its own packages lead it) */
    AiActor *h = horse ? ai_find(qs, horse) : NULL;
    if (h) h->mounted = (u8)on;
}
static void dismount(OskQuestSys *qs, AiActor *a) {
    if (!a->mount) return;
    if (!a->on_dragon) set_mounted(qs, a->mount, 0);
    a->mount = 0, a->on_dragon = 0;
}
/* A horse for rider `a`: an enabled, living horse of one of the rider's quest aliases (the quest that gives the package)
 * within 2048 units, not ridden by another tracked actor. Quest horses are aliases (MQ101 TulliusHorse, HadvarHorse). */
static void mount_pick(OskQuestSys *qs, AiActor *a) {
    if (a->mount || !a->quest || !qs->t.hrse || a->ref == OSK_PLAYER_REF) return;
    Spot me;
    if (!ref_spot(qs, a->ref, &me)) return;
    int qi = osk_q_index(qs, a->quest);
    const OskRecQust *q = qi < 0 ? NULL : &qs->qrows[qi];
    u32 n = q ? q->aliases.count : 0;
    u32 best = 0;
    f32 bd = 2048.f;
    for (u32 al = 0; al < n; al++) {
        u32 h = qs->alias_fill[q->aliases.first + al];
        if (!h || h == a->ref || !is_horse(qs, h) || ref_dead(qs, h) || osk_quest_ref_disabled(qs, h)) continue;
        int taken = 0;
        for (u32 i = 0; i < OSK_Q_AI_MAX && !taken; i++) taken = qs->ai[i].ref && qs->ai[i].mount == h;
        Spot hs;
        if (taken || !ref_spot(qs, h, &hs) || !same_space(hs.world, hs.cell, me.world, me.cell)) continue;
        f32 d = dist2d(hs.pos, me.pos);
        if (d < bd) { bd = d; best = h; }
    }
    if (!best) return;
    a->mount = best;
    set_mounted(qs, best, 1);
    qs->ai_st.mounts++;
}

#define AI_PLAYER_NEAR 8192.f /* "around the player": same space, within this distance (about the loaded 5x5 cells) */
static void flee_inputs(OskQuestSys *qs, const AiActor *a, int *from, f32 *radius, f32 *dist);
static int near_player(const OskQuestSys *qs, u32 ref) {
    Spot me, pl;
    if (!ref_spot(qs, ref, &me) || !ref_spot(qs, OSK_PLAYER_REF, &pl)) return 0;
    return same_space(me.world, me.cell, pl.world, pl.cell) && dist2d(me.pos, pl.pos) <= AI_PLAYER_NEAR;
}

/* The dragon perch a package uses (Alduin's towers at Helgen; issue #4: the walls he lands on as the player follows
 * Hadvar are DragonPerchRockL02 markers, which were taken for goals on the ground: he flew into the ground there). */
static u32 perch_kind(const OskQuestSys *qs, u32 ref) {
    const u32 base = ref && ref != OSK_PLAYER_REF ? osk_q_ref_base(qs, ref) : 0;
    return base == 0x0001E595u ? OSK_QAI_PERCH_TOP : base == 0x0006CF46u ? OSK_QAI_PERCH_HOLE
         : base == 0x000AA934u ? OSK_QAI_PERCH_ROCK : base == 0x0001CC4Au ? OSK_QAI_PERCH_WORDWALL : OSK_QAI_PERCH_NONE;
}
static u32 perch_ref(OskQuestSys *qs, const AiActor *a, const OskRecPkai *p) {
    const OskRecPkaiLeaf *lf = leaves_of(qs, p);
    for (u32 l = 0; l < p->leaves.count; l++) {
        const OskRecPkaiInput *in = inputs_of(qs, p) + lf[l].input_first;
        for (u32 i = 0; i < lf[l].input_count; i++) {
            u32 r = 0;
            if (in[i].kind == OSK_AIIN_LOCATION) {
                if (in[i].sub == OSK_PLOC_NEAR_REF) r = in[i].a;
                else if (in[i].sub == 6) r = linked_ref(qs, a->ref, in[i].a);
                else if (in[i].sub == 8) r = alias_target(qs, a, in[i].a);
            } else if (in[i].kind == OSK_AIIN_SINGLE_REF || in[i].kind == OSK_AIIN_TARGET_SELECTOR) {
                if (in[i].sub == OSK_AITGT_REF) r = in[i].a;
                else if (in[i].sub == OSK_AITGT_LINKED_REF) r = linked_ref(qs, a->ref, in[i].a);
                else if (in[i].sub == OSK_AITGT_ALIAS) r = alias_target(qs, a, in[i].a);
            }
            if (r && perch_kind(qs, r)) return r;
        }
    }
    return 0;
}

static int ai_flies(OskQuestSys *qs, AiActor *a);
/* issue #18: a dragon's Travel that leads to a Shout, to a marker on the ground: it comes down there and shouts standing
 * (dunCGAlduinBTravelRubbleOneShoutPkg, dunCGAlduinDTravelGateBlockerPkg). It used to stop in the air over the marker. */
#define LAND_NEAR 300.f
static int lands_to_shout(OskQuestSys *qs, AiActor *a, const OskRecPkai *p, u32 marker, const Spot *at) {
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const u32 base = marker && marker != OSK_PLAYER_REF ? osk_q_ref_base(qs, marker) : 0;
    f32 gz;
    if ((base != 0x34u && base != 0x3Bu) || !ai_flies(qs, a)) return 0; /* XMarkerHeading, XMarker */
    /* ... or that ends there, the package's last step (MQ204PaarthurnaxHoldPosition, a Travel to MQ204PaarthurnaxGroundMarker
     * on the summit, for the Fire Breath, MQ204 135: he circled 2000 units out over it and the shout reached him by
     * chance), or holds it at one */
    const int ends = a->proc == OSK_AIPROC_HOLD_POSITION || a->leaf + 1u >= p->leaves.count;
    if (!ends && l[a->leaf + 1u].proc != OSK_AIPROC_SHOUT) return 0;
    if (!qs->wf.ground || !qs->wf.ground(qs->wf.user, at->pos[0], at->pos[1], at->pos[2] + LAND_NEAR, at->world, at->cell, &gz)) return 0;
    return fabsf(at->pos[2] - gz) < LAND_NEAR;
}
/* The n-th Float input of the leaf it is on, `none` without one. */
static f32 leaf_float(const OskQuestSys *qs, const AiActor *a, u32 n, f32 none) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || a->leaf >= p->leaves.count) return none;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    for (u32 i = 0; i < lf->input_count; i++) {
        f32 v;
        if (in[i].kind != OSK_AIIN_FLOAT || n--) continue;
        memcpy(&v, &in[i].a, 4);
        return v;
    }
    return none;
}

/* Issue #18: a dragon's fly-past (dunCGAlduinShoutStrafeTemplate: Patrol, Simultaneous{Shout, Patrol}, Patrol) breathes while it
 * flies on: the way is the leaf it runs, the shout goes with it. Returns the leaf it flies; *with: the shout, + 1. */
static u32 fly_past(OskQuestSys *qs, AiActor *a, const OskRecPkai *p, u8 *with) {
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const u32 at = a->leaf;
    *with = 0;
    if (at >= p->leaves.count || l[at].proc != OSK_AIPROC_SHOUT || l[at].branch != OSK_AIBR_SIMULTANEOUS || !ai_flies(qs, a)) return at;
    for (u32 i = at + 1u; i < p->leaves.count && l[i].branch == OSK_AIBR_SIMULTANEOUS && l[i].depth == l[at].depth; i++)
        if ((l[i].proc == OSK_AIPROC_PATROL || l[i].proc == OSK_AIPROC_TRAVEL || l[i].proc == OSK_AIPROC_ORBIT) && leaf_runnable(qs, a, &l[i])) { *with = (u8)(at + 1u); return i; }
    return at;
}
/* Patrol: (start, radius, "Repeatable?", "Start At Nearest?", ...) */
enum { PATROL_REPEATS, PATROL_NEAREST };
static int patrol_says(OskQuestSys *qs, const AiActor *a, u32 which) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    const OskRecPkaiLeaf *lf = p && a->leaf < p->leaves.count ? &leaves_of(qs, p)[a->leaf] : NULL;
    const OskRecPkaiInput *in = lf ? inputs_of(qs, p) + lf->input_first : NULL;
    for (u32 i = 0, nb = 0; lf && i < lf->input_count; i++)
        if (in[i].kind == OSK_AIIN_BOOL && nb++ == which) return in[i].a != 0;
    return 0;
}
static u32 patrol_start(OskQuestSys *qs, AiActor *a, Spot *at) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    const OskRecPkaiLeaf *lf = p && a->leaf < p->leaves.count ? &leaves_of(qs, p)[a->leaf] : NULL;
    const OskRecPkaiInput *in = lf ? inputs_of(qs, p) + lf->input_first : NULL;
    f32 rad;
    u32 ref = 0;
    for (u32 i = 0; lf && i < lf->input_count; i++)
        if ((in[i].kind == OSK_AIIN_SINGLE_REF || in[i].kind == OSK_AIIN_TARGET_SELECTOR) && input_spot(qs, a, &in[i], at, &ref, &rad)) return ref;
    return 0;
}
/* Where it was on its round. There are places for only so many people: who gives his up (far from the player, in a game with much
 * going on) and gets one again goes on from there, as after a save. He used to begin anew, at the marker closest to him: the
 * caravans turned back each time, on the road between Whiterun and Markarth for good. */
static u32 round_id(const AiActor *a) { return a->pkg ^ (u32)a->leaf << 20; }
static void round_at(OskQuestSys *qs, const AiActor *a) {
    osk_q_x_set(qs, a->ref, OSK_QX_ROUND, a->node);
    osk_q_x_set(qs, a->ref, OSK_QX_ROUND_OF, a->node ? round_id(a) : 0u);
}
static void round_over(OskQuestSys *qs, u32 ref) {
    if (!osk_q_x(qs, ref, OSK_QX_ROUND_OF)) return;
    osk_q_x_set(qs, ref, OSK_QX_ROUND, 0u);
    osk_q_x_set(qs, ref, OSK_QX_ROUND_OF, 0u);
}
static u32 round_was_at(OskQuestSys *qs, const AiActor *a, Spot *at) {
    const u32 node = osk_q_x(qs, a->ref, OSK_QX_ROUND_OF) == round_id(a) ? osk_q_x(qs, a->ref, OSK_QX_ROUND) : 0u;
    Spot s;
    if (!node || !ref_spot(qs, node, &s)) return 0;
    *at = s;
    return node;
}
/* The marker of the round that is closest to where it stands (*at: where that is). */
static u32 patrol_nearest(OskQuestSys *qs, const AiActor *a, u32 start, Spot *at) {
    Spot me, s;
    u32 best = start, node = start;
    f32 bd = 1e30f;
    if (!ref_spot(qs, a->ref, &me)) return start;
    for (int k = 0; k < 64 && node && ref_spot(qs, node, &s); k++) {
        const f32 d = dist2d(me.pos, s.pos);
        if (same_space(me.world, me.cell, s.world, s.cell) && d < bd) bd = d, best = node, *at = s;
        if ((node = linked_ref(qs, node, 0)) == start) break;
    }
    return best;
}
/* Find puts what it found on a list (one of the package's inputs), and a later step sits, sleeps or eats there: Sit is
 * Simultaneous{Find, Sequence{Travel, Wander}}, then Sit. The list a step reads or fills, -1 for none. */
static int leaf_list(const OskQuestSys *qs, const OskRecPkai *p, u32 leaf) {
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    for (u32 i = 0; i < lf->input_count; i++) if (in[i].kind == OSK_AIIN_OBJECT_LIST) return in[i].index;
    return -1;
}
static int leaf_rests(const OskRecPkaiLeaf *lf) {
    return lf->proc == OSK_AIPROC_SIT || lf->proc == OSK_AIPROC_SLEEP || lf->proc == OSK_AIPROC_EAT;
}
/* The step that uses what the Find `at` found, or p->leaves.count. The way there was taken for the end of the package:
 * Hadvar stood inside Alvor's door for the whole talk (issue #122), nobody with one of the 129 Sit packages ever sat down. */
static u32 find_used_by(OskQuestSys *qs, AiActor *a, const OskRecPkai *p, u32 at) {
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const int list = l[at].proc == OSK_AIPROC_FIND ? leaf_list(qs, p, at) : -1;
    for (u32 i = at + 1u; list >= 0 && i < p->leaves.count; i++)
        if (leaf_rests(&l[i]) && leaf_list(qs, p, i) == list && leaf_runnable(qs, a, &l[i])) return i;
    return p->leaves.count;
}
static const OskRecPkaiLeaf *found_by(const OskQuestSys *qs, const OskRecPkai *p, u32 at) {
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const int list = leaf_rests(&l[at]) ? leaf_list(qs, p, at) : -1;
    for (u32 i = at; list >= 0 && i-- > 0;) if (l[i].proc == OSK_AIPROC_FIND && leaf_list(qs, p, i) == list) return &l[i];
    return NULL;
}
/* What a Find that names no reference is after, 0 for "any seat near there": the nearest one of a kind (Alvor's grindstone,
 * the wounded's place in Winterhold), or with "any furniture" the piece the place itself is (Ralof's lean, a chopping block). */
#define PTDA_FURNITURE 10u
static u32 find_thing(const OskQuestSys *qs, const OskRecPkaiInput *in, u32 n, const Spot *loc, u32 loc_ref, f32 rad) {
    for (u32 i = 0; i < n; i++) {
        if (in[i].kind != OSK_AIIN_TARGET_SELECTOR) continue;
        const OskRecRefLoc *l = loc_ref && loc_ref != OSK_PLAYER_REF ? osk_q_refl(qs, loc_ref) : NULL;
        if (l && l->flags & OSK_REFL_ACTOR) l = NULL;
        if (in[i].sub == OSK_AITGT_OBJECT_TYPE) return in[i].a == PTDA_FURNITURE && l && l->base != 0x34u && l->base != 0x3Bu ? loc_ref : 0;
        if (in[i].sub != OSK_AITGT_OBJECT_ID || !qs->t.refl) return 0;
        if (l && l->base == in[i].a) return loc_ref;
        const OskRecTableHeader *h = th(qs->t.refl);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        u32 best = 0;
        f32 bd = rad > 128.f ? rad : 128.f;
        for (u32 k = 0; k < h->count; k++) {
            if (rows[k].base != in[i].a || !same_space(rows[k].world, rows[k].cell, loc->world, loc->cell)) continue;
            const f32 d = dist2d(rows[k].pos, loc->pos);
            if (d < bd) bd = d, best = keys[k];
        }
        return best;
    }
    return 0;
}
/* A package may send somebody on his feet to one that flies (MQ206HeroAttackAlduin: within 425 of Alduin, who is over the
 * abyss by then). He goes as near as the ground leads: the heroes of the Elder Scroll's vision walked over the edge, and their
 * scene waited for them for ever, the player's controls gone. */
#define HANGS 300.f
static void on_foot_to(OskQuestSys *qs, AiActor *a) {
    Spot me;
    f32 gz;
    if (a->kind != OSK_QAI_DIR_GOTO || !qs->wf.under || a->perch || ai_flies(qs, a) || !ref_spot(qs, a->ref, &me) ||
        !same_space(me.world, me.cell, a->goal_world, a->goal_cell) || !qs->wf.ground ||
        !qs->wf.ground(qs->wf.user, a->goal[0], a->goal[1], a->goal[2], me.world, me.cell, &gz) || a->goal[2] - gz < HANGS) return;
    if (!qs->wf.under(qs->wf.user, me.pos, a->goal, me.world, me.cell)) memcpy(a->goal, me.pos, 12); /* (he stays) */
}
static void leaf_begin(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    a->with = 0;
    if (p) a->leaf = (u8)fly_past(qs, a, p, &a->with);
    a->t = 0;
    a->used = a->strikes = 0;
    a->target = a->node = a->mark = 0;
    a->kind = OSK_QAI_DIR_HOLD;
    a->proc = OSK_AIPROC_HOLD_POSITION;
    a->walking = a->ghost = a->here = 0;
    { AiProcAux *ax = ai_aux(qs, a); if (ax) ax->esc_t = 0.f, ax->esc_waits = ax->fol_on = 0; }
    a->radius = 128.f;
    a->speed = goes_at(p);
    Spot cur;
    if (ref_spot(qs, a->ref, &cur)) { memcpy(a->goal, cur.pos, 12); a->goal_world = cur.world; a->goal_cell = cur.cell; }
    const u32 prev_perch = a->fly == OSK_QAI_FLY_SITS ? a->fly_perch : 0;
    a->perch = p ? perch_ref(qs, a, p) : 0;
    if (!p || a->leaf >= p->leaves.count) return;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    a->proc = lf->proc;
    if (quest_trace_on()) {
        char s[200];
        int n = 0;
        for (u32 i = 0; i < p->leaves.count && n < (int)sizeof s - 16; i++) n += snprintf(s + n, sizeof s - (size_t)n, " %s%u:%u/%u%s", i == a->leaf ? ">" : "", leaves_of(qs, p)[i].proc, leaves_of(qs, p)[i].branch, leaves_of(qs, p)[i].depth, leaf_runnable(qs, a, &leaves_of(qs, p)[i]) ? "" : "-");
        OSK_LOGI("TRACE leaf %08X package %08X%s", (unsigned)a->ref, (unsigned)a->pkg, s);
    }
    /* Keep Alduin/dragon seated on his current perch when a perched shout/magic/hold leaf has no explicit perch input. */
    if (!a->perch && prev_perch &&
        (a->proc == OSK_AIPROC_SHOUT || a->proc == OSK_AIPROC_USE_MAGIC || a->proc == OSK_AIPROC_HOLD_POSITION ||
         a->proc == OSK_AIPROC_WAIT || a->proc == OSK_AIPROC_SAY || a->proc == OSK_AIPROC_KEEP_EYE_ON))
        a->perch = prev_perch;
    {
        int rides = (p->flags & OSK_PKAI_F_RIDE_HORSE) &&
                    (a->proc == OSK_AIPROC_TRAVEL || a->proc == OSK_AIPROC_PATROL || a->proc == OSK_AIPROC_ESCORT ||
                     a->proc == OSK_AIPROC_FOLLOW || a->proc == OSK_AIPROC_FOLLOW_TO || a->proc == OSK_AIPROC_FIND);
        if (rides) mount_pick(qs, a);
        else if (!a->on_dragon || a->src == AI_SRC_NPC) dismount(qs, a); /* (from a dragon once no quest leads him) */
    }
    Spot loc, tgt;
    u32 loc_ref = 0, tgt_ref = 0;
    int have_loc = 0, have_tgt = 0;
    f32 rad = 0;
    const OskRecPkaiLeaf *finds = found_by(qs, p, a->leaf); /* where, and what */
    const u32 nin = finds ? finds->input_count : lf->input_count;
    if (finds) in = inputs_of(qs, p) + finds->input_first;
    for (u32 i = 0; i < nin; i++) {
        u32 r;
        f32 rr;
        Spot s;
        if (in[i].role) continue;
        if (in[i].kind == OSK_AIIN_LOCATION && !have_loc && input_spot(qs, a, &in[i], &s, &r, &rr)) {
            loc = s; loc_ref = r; rad = rr; have_loc = 1;
        } else if ((in[i].kind == OSK_AIIN_SINGLE_REF || in[i].kind == OSK_AIIN_TARGET_SELECTOR) && !have_tgt) {
            if (input_spot(qs, a, &in[i], &s, &r, &rr)) { tgt = s; tgt_ref = r; have_tgt = 1; }
            else if (r) tgt_ref = r;
        }
    }
    if (finds && have_loc && !tgt_ref) {
        const u32 it = find_thing(qs, in, nin, &loc, loc_ref, rad);
        if (it && ref_spot(qs, it, &tgt)) tgt_ref = it, have_tgt = 1;
    }
    /* a package aimed at the player (travel near / force greet / follow the player) only drives actors around the
     * player: Skyrim runs packages of loaded actors only, so Eorlund in Jorrvaskr does not cross Skyrim to greet a
     * player in Helgen (our logical walkers would, through the no-route teleport) */
    if ((loc_ref == OSK_PLAYER_REF || tgt_ref == OSK_PLAYER_REF || a->proc == OSK_AIPROC_FORCE_GREET) && !near_player(qs, a->ref)) {
        if (loc_ref == OSK_PLAYER_REF) have_loc = 0;
        if (tgt_ref == OSK_PLAYER_REF) have_tgt = 0;
    }
    f32 arrive = rad > 64.f ? (rad < 512.f ? rad : 512.f) : 128.f;
    if (a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_SLEEP || a->proc == OSK_AIPROC_EAT || a->proc == OSK_AIPROC_USE_IDLE_MARKER)
        a->mark = have_tgt ? tgt_ref : loc_ref;
    else if (have_loc && rad <= 64.f) a->mark = loc_ref;
    if ((a->proc == OSK_AIPROC_TRAVEL || a->proc == OSK_AIPROC_HOLD_POSITION) && have_loc && !a->perch &&
        lands_to_shout(qs, a, p, loc_ref, &loc))
        a->perch = loc_ref;
    switch (a->proc) {
    case OSK_AIPROC_TRAVEL: case OSK_AIPROC_FOLLOW_TO: case OSK_AIPROC_FIND:
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; a->kind = OSK_QAI_DIR_GOTO; }
        else if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; a->kind = OSK_QAI_DIR_GOTO; }
        a->radius = arrive;
        break;
    case OSK_AIPROC_ESCORT:
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; a->kind = OSK_QAI_DIR_GOTO; }
        a->target = tgt_ref;
        a->radius = arrive;
        break;
    case OSK_AIPROC_PATROL:
        a->node = have_tgt ? tgt_ref : 0;
        if (have_tgt) {
            const u32 was = round_was_at(qs, a, &tgt);
            if (was) a->node = was;
            else if (patrol_says(qs, a, PATROL_NEAREST)) a->node = patrol_nearest(qs, a, a->node, &tgt);
            round_at(qs, a);
        }
        if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; a->kind = OSK_QAI_DIR_GOTO; }
        a->radius = 50.f; /* Skyrim PatrolStaticPathing template default Patrol Radius = 50 */
        break;
    case OSK_AIPROC_SIT: case OSK_AIPROC_SLEEP: case OSK_AIPROC_EAT: case OSK_AIPROC_USE_IDLE_MARKER: {
        const Spot *s = have_tgt ? &tgt : have_loc ? &loc : NULL;
        if (s) { memcpy(a->goal, s->pos, 12); a->goal_world = s->world; a->goal_cell = s->cell; }
        a->target = tgt_ref;
        a->kind = s ? OSK_QAI_DIR_USE : OSK_QAI_DIR_HOLD;
        a->radius = finds && !have_tgt ? arrive : 64.f;
        if (tgt_ref == POSE_BLOCK) { /* each to his own side of it */
            f32 turn;
            block_mark(qs, a->ref, a->goal, &turn);
            a->radius = 40.f;
        }
        break;
    }
    case OSK_AIPROC_ACTIVATE:
        a->target = tgt_ref;
        if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; a->kind = OSK_QAI_DIR_GOTO; }
        a->radius = 128.f;
        break;
    case OSK_AIPROC_FOLLOW:
        a->target = tgt_ref ? tgt_ref : OSK_PLAYER_REF;
        a->kind = OSK_QAI_DIR_FOLLOW;
        a->radius = 256.f;
        break;
    case OSK_AIPROC_FORCE_GREET:
        a->target = OSK_PLAYER_REF;
        a->kind = OSK_QAI_DIR_FOLLOW;
        a->radius = 192.f;
        a->topic = 0;
        for (u32 i = 0; i < lf->input_count; i++)
            if (in[i].kind == OSK_AIIN_TOPIC && in[i].sub == 0) { a->topic = in[i].a; break; }
        break;
    case OSK_AIPROC_ORBIT: case OSK_AIPROC_HOVER:
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; }
        else if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; }
        a->kind = OSK_QAI_DIR_GOTO;
        a->radius = rad > 512.f ? rad : 1400.f;
        break;
    case OSK_AIPROC_FLIGHT_GRAB:
        a->target = tgt_ref;
        if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; a->kind = OSK_QAI_DIR_GOTO; }
        else if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; a->kind = OSK_QAI_DIR_GOTO; }
        a->radius = arrive;
        break;
    case OSK_AIPROC_FLEE: {
        int from;
        f32 far;
        AiProcAux *ax = ai_aux(qs, a);
        flee_inputs(qs, a, &from, &a->radius, &far);
        a->target = tgt_ref;
        a->kind = OSK_QAI_DIR_HOLD;
        if (!from && have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; a->kind = OSK_QAI_DIR_GOTO; }
        if (ax) ax->sub_timer = 0.f;
        break;
    }
    case OSK_AIPROC_USE_WEAPON: case OSK_AIPROC_USE_MAGIC: case OSK_AIPROC_KEEP_EYE_ON:
        a->target = tgt_ref;
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; }
        break;
    case OSK_AIPROC_SANDBOX: case OSK_AIPROC_WANDER: {
        AiProcAux *ax = ai_aux(qs, a);
        const Spot *s = have_loc ? &loc : have_tgt ? &tgt : NULL;
        if (s) { memcpy(a->goal, s->pos, 12); a->goal_world = s->world; a->goal_cell = s->cell; }
        a->target = tgt_ref;
        a->radius = rad > 128.f ? rad : 512.f;
        a->kind = s ? OSK_QAI_DIR_GOTO : OSK_QAI_DIR_HOLD;
        if (ax) {
            memcpy(ax->anchor, a->goal, 12);
            ax->anchor_world = a->goal_world;
            ax->anchor_cell = a->goal_cell;
            ax->has_anchor = 1;
            ax->sub_mode = 0;
            ax->sub_timer = 1.5f + 2.5f * ai_aux_rng(ax);
            ax->wait_dur = 0.f;
        }
        break;
    }
    case OSK_AIPROC_WAIT: case OSK_AIPROC_HOLD_POSITION: {
        AiProcAux *ax = ai_aux(qs, a);
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; }
        else {
            const RefState *r = osk_q_ref(qs, a->ref, 0);
            a->here = 1;
            a->here_place = r ? (u8)RS_PLACE(r->flags) : 0;
        }
        a->radius = rad > 32.f ? rad : 96.f;
        a->kind = OSK_QAI_DIR_HOLD;
        if (ax) {
            f32 dur = 0.f;
            for (u32 i = 0; i < lf->input_count; i++) {
                if (in[i].kind == OSK_AIIN_FLOAT) {
                    f32 fv = 0.f;
                    memcpy(&fv, &in[i].a, 4);
                    if (fv > 0.f) { dur = fv; break; }
                } else if (in[i].kind == OSK_AIIN_INT && (s32)in[i].a > 0) {
                    dur = (f32)(s32)in[i].a;
                    break;
                }
            }
            ax->wait_dur = dur;
            ax->sub_mode = 0;
            ax->sub_timer = 0.f;
        }
        break;
    }
    case OSK_AIPROC_GUARD: {
        AiProcAux *ax = ai_aux(qs, a);
        const Spot *s = have_loc ? &loc : have_tgt ? &tgt : NULL;
        if (s) { memcpy(a->goal, s->pos, 12); a->goal_world = s->world; a->goal_cell = s->cell; }
        a->target = tgt_ref;
        a->radius = rad > 64.f ? rad : 256.f;
        a->kind = s ? OSK_QAI_DIR_GOTO : OSK_QAI_DIR_HOLD;
        if (ax) {
            memcpy(ax->anchor, a->goal, 12);
            ax->anchor_world = a->goal_world;
            ax->anchor_cell = a->goal_cell;
            ax->has_anchor = 1;
            ax->guard_phase = 0;
            ax->sub_timer = 4.0f;
        }
        break;
    }
    case OSK_AIPROC_SAY: case OSK_AIPROC_DIALOGUE_ACTIVATE: {
        a->target = tgt_ref;
        a->topic = 0;
        for (u32 i = 0; i < lf->input_count; i++)
            if (in[i].kind == OSK_AIIN_TOPIC && in[i].sub == 0) { a->topic = in[i].a; break; }
        if (have_tgt) {
            memcpy(a->goal, tgt.pos, 12);
            a->goal_world = tgt.world;
            a->goal_cell = tgt.cell;
            a->kind = a->proc == OSK_AIPROC_SAY && a->topic ? OSK_QAI_DIR_HOLD : OSK_QAI_DIR_GOTO;
            a->radius = 220.f;
        } else if (have_loc) {
            memcpy(a->goal, loc.pos, 12);
            a->goal_world = loc.world;
            a->goal_cell = loc.cell;
            a->kind = OSK_QAI_DIR_HOLD;
            a->radius = arrive;
        }
        break;
    }
    case OSK_AIPROC_OTHER: {
        /* Covers BGSProcedurePursue (target present: run toward target) and BGSProcedureDone (no target/loc: done). */
        AiProcAux *ax = ai_aux(qs, a);
        a->target = tgt_ref;
        if (have_tgt || tgt_ref) {
            if (have_tgt) { memcpy(a->goal, tgt.pos, 12); a->goal_world = tgt.world; a->goal_cell = tgt.cell; }
            a->kind = OSK_QAI_DIR_FOLLOW;
            a->speed = 2; /* run when pursuing */
            a->radius = rad > 64.f ? rad : 160.f;
            if (ax) ax->sub_mode = 1; /* pursue */
        } else if (!have_loc) {
            if (ax) ax->sub_mode = 2; /* done */
        } else {
            memcpy(a->goal, loc.pos, 12);
            a->goal_world = loc.world;
            a->goal_cell = loc.cell;
            a->radius = arrive;
            if (ax) ax->sub_mode = 0;
        }
        break;
    }
    default: /* fallback ongoing procedures: stay at the location */
        if (have_loc) { memcpy(a->goal, loc.pos, 12); a->goal_world = loc.world; a->goal_cell = loc.cell; }
        else {
            const RefState *r = osk_q_ref(qs, a->ref, 0);
            a->here = 1;
            a->here_place = r ? (u8)RS_PLACE(r->flags) : 0;
        }
        a->radius = rad > 128.f ? rad : 128.f;
        break;
    }
    on_foot_to(qs, a);
}

/* T-QUEST2: next point of a logical walk inside one space: the navmesh waypoints from the game's path function when it
 * has one (roads: the trigger volumes on them see the walker), else the goal itself (straight line, as before). */
#define ROUTE_FAR 5000.f /* further off than this, outside: by the way between cells */
#define ROUTE_REACH 500.f
static void path_target(OskQuestSys *qs, AiActor *a, const Spot *cur, const f32 to[3], u32 world, u32 cell, f32 step, f32 tgt[3]) {
    memcpy(tgt, to, 12);
    if (!qs->wf.path) return;
    u32 space = world ? world : cell;
    if (a->wp_space != space || fabsf(a->wp_goal[0] - to[0]) > 64.f || fabsf(a->wp_goal[1] - to[1]) > 64.f) {
        a->nwp = a->iwp = 0;
        a->wp_none = 0;
        a->wp_space = space;
        memcpy(a->wp_goal, to, 12);
    }
    if (a->wp_none) return;
    if (a->iwp < a->nwp && dist2d(cur->pos, a->wp[a->iwp]) > 16384.f) a->nwp = a->iwp = 0; /* moved away (MoveTo): replan */
    while (a->iwp < a->nwp && dist2d(cur->pos, a->wp[a->iwp]) <= (step > 24.f ? step : 24.f)) a->iwp++;
    if (a->iwp >= a->nwp) {
        if (a->nwp && a->nwp < OSK_Q_AI_WP) return; /* complete path walked: the goal is next */
        u32 n = qs->wf.path(qs->wf.user, a->ref, cur->pos, to, world, world ? 0 : cell, a->wp, OSK_Q_AI_WP);
        qs->ai_st.path_queries++;
        a->iwp = 0;
        /* he went out of the door before the player: the way is known once that is there (Erandur, leading from Dawnstar's inn to
         * Nightcaller Temple, kept to the straight line, up the cliffs) */
        if (n == OSK_QUEST_PATH_LATER) { a->nwp = 0; return; }
        a->nwp = (u8)(n > OSK_Q_AI_WP ? OSK_Q_AI_WP : n);
        if (!a->nwp) { a->wp_none = 1; return; }
        while (a->iwp < a->nwp && dist2d(cur->pos, a->wp[a->iwp]) <= 24.f) a->iwp++;
        if (a->iwp >= a->nwp) return;
    }
    memcpy(tgt, a->wp[a->iwp], 12);
}

/* The game walks `a` to `to` itself: its logical position is where the actor stands. Returns 1 there (within radius),
 * 0 on the way, -1: not walked by the game (or it has been stuck: the logical walk goes on). */
#define WALK_STUCK_S 5.f
#define WALK_FIGHT_S 30.f
#define WALK_PACE 300.f /* up and down in a place this wide is stuck as well (Arngeir at High Hrothgar's front door) */
#define WALK_PACE_S 15.f
/* On the floor of `to`, not on another one over or under it (the bride on the balcony over her chair, DB05). A marker may hang in the
 * air: then the floor below it counts. */
static int same_floor(OskQuestSys *qs, const Spot *at, const f32 to[3]) {
    f32 gz;
    if (fabsf(at->pos[2] - to[2]) <= 160.f) return 1;
    return !qs->wf.ground || !qs->wf.ground(qs->wf.user, to[0], to[1], to[2] + 32.f, at->world, at->cell, &gz) || fabsf(at->pos[2] - gz) <= 160.f;
}
/* About a place indoors he is there on its storey only: Saadia, sent up to her room (MS08 160), came within 250 of it down in the kitchen and
 * stayed there, or on the stairs. Where the game does not know the floor he goes on, all the way to the place if need be. */
static int storey_off(OskQuestSys *qs, const AiActor *a, const f32 at[3]) {
    if (!a->goal_cell || !qs->wf.storey || (a->proc != OSK_AIPROC_SANDBOX && a->proc != OSK_AIPROC_WANDER) || fabsf(at[2] - a->goal[2]) <= 160.f) return 0;
    return qs->wf.storey(qs->wf.user, at, a->goal, a->goal_cell) != 1;
}
/* Who is about a place goes about it in straight lines while the player is elsewhere, through walls and floors. Now that the player comes he
 * is where one can have got to on foot: Saadia, hidden in her room (MS08 160), stood in the wall behind it or hung between the floors of the
 * inn, and nobody could speak to her. `there`: 0 on his way to where he is to be about, -1 on his way to `about`, where he has some other business: he is
 * only put where one can be and goes on from there (she hung in the floor of her inn, on her way up). */
static void settle_at(OskQuestSys *qs, AiActor *a, AiProcAux *ax, const f32 about[3], f32 radius, int there, u32 world, u32 cell, f32 dt) {
    if (!qs->wf.settle || a->ref == OSK_PLAYER_REF) return;
    if (ax->settle_load != qs->loading) ax->settle_load = qs->loading, ax->settled = 0, ax->settle_t = 0.f;
    if ((ax->settle_t -= dt) > 0.f) return;
    ax->settle_t = qs->loading ? 0.f : 0.5f;
    const RefState *r = osk_q_ref(qs, a->ref, 0);
    if (!r || !(r->flags & RS_MOVED) || !same_space(r->world, r->cell, world, cell) || a->mount || a->mounted) return;
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == a->ref) return; /* (it pulls a cart) */
    f32 to[3];
    const int is = qs->wf.settle(qs->wf.user, a->ref, about, radius, there, world, cell, r->pos, ax->settled ? NULL : to);
    if (is < 0) ax->settled = 0;
    if (is <= 0 || ax->settled) return;
    ax->settled = 1;
    if (is != 2) return;
    OSK_LOGI("quest ai: %08x was %s his place at (%.0f %.0f %.0f), where nobody can be: now at (%.0f %.0f %.0f)", (unsigned)a->ref, there > 0 ? "about" : "on his way to", (double)r->pos[0],
             (double)r->pos[1], (double)r->pos[2], (double)to[0], (double)to[1], (double)to[2]);
    osk_quest_put_ref(qs, a->ref, to, r->rot[2], r->world, r->cell);
    if (there < 0) return;
    memcpy(a->goal, to, 12); /* (there he is, not on his way through the wall any more) */
    a->kind = OSK_QAI_DIR_HOLD;
    a->moving = a->walking = 0;
    ax->sub_mode = 0;
    ax->sub_timer = 2.0f + 4.0f * ai_aux_rng(ax);
}
static int walker_step(OskQuestSys *qs, AiActor *a, Spot *cur, const f32 to[3], f32 radius, f32 dt) {
    f32 at[3];
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == a->ref) return -1; /* pulls a cart */
    int w = qs->wf.walker && !a->mount ? qs->wf.walker(qs->wf.user, a->ref, at) : 0;
    if (!w) return -1;
    { /* a script put it somewhere: until it stands there */
        const RefState *r = osk_q_ref(qs, a->ref, 0);
        const u8 place = r ? (u8)RS_PLACE(r->flags) : 0;
        if (place != a->place) {
            a->place_t += dt;
            /* (up or down counts: Saadia, knee-deep in the floor of her inn, was put a step aside and up onto it, and taken back down every time) */
            if ((dist2d(at, cur->pos) > 64.f || fabsf(at[2] - cur->pos[2]) > 24.f) && a->place_t < 1.5f) return 0;
            a->place = place;
            a->place_t = 0.f;
        }
    }
    if (a->ghost) {
        if (fabsf(a->walk[0] - to[0]) < 64.f && fabsf(a->walk[1] - to[1]) < 64.f) return -1;
        /* only the next place on the same way, and his body still in the hole he got into: on past it (one of the heroes of Sovngarde, 5000 from
         * where they shout, was taken back down among the rocks every time, and MQ305 never went on) */
        if (fabsf(a->ghost_to[0] - a->goal[0]) < 64.f && fabsf(a->ghost_to[1] - a->goal[1]) < 64.f && dist2d(at, cur->pos) > 64.f) { memcpy(a->walk, to, 12); return -1; }
        a->ghost = 0;
    }
    if (fabsf(a->walk[0] - to[0]) > 64.f || fabsf(a->walk[1] - to[1]) > 64.f ||
        fabsf(a->walk_at[0] - at[0]) + fabsf(a->walk_at[1] - at[1]) > 40.f) {
        a->stall_t = 0.f;
        a->walk_at[0] = at[0];
        a->walk_at[1] = at[1];
    } else a->stall_t += dt;
    AiProcAux *ax = ai_aux(qs, a);
    if (ax) {
        if (fabsf(a->walk[0] - to[0]) > 64.f || fabsf(a->walk[1] - to[1]) > 64.f ||
            fabsf(ax->pace_at[0] - at[0]) + fabsf(ax->pace_at[1] - at[1]) > WALK_PACE) {
            ax->pace_at[0] = at[0], ax->pace_at[1] = at[1];
            ax->pace_t = 0.f;
        } else ax->pace_t += dt;
    }
    memcpy(a->walk, to, 12);
    a->walk_world = cur->world;
    a->walk_cell = cur->cell;
    memcpy(cur->pos, at, 12);
    set_logical(qs, a->ref, at, cur->world, cur->cell);
    a->moving = 1;
    qs->ai_st.moves_live++;
    {
        f32 tol = radius > 64.f ? radius : 64.f;
        if (a->stall_t > 2.f && tol < 200.f) tol = 200.f;
        if (dist2d(at, to) <= tol && same_floor(qs, cur, to) && !storey_off(qs, a, at)) return 1; /* (others stand there) */
    }
    a->walking = 1;
    if (a->stall_t > (w == 2 ? WALK_FIGHT_S : WALK_STUCK_S) || (ax && ax->pace_t > (w == 2 ? WALK_FIGHT_S : WALK_PACE_S))) {
        if (ax && ax->sub_mode == 1 && w != 2 && (a->proc == OSK_AIPROC_SANDBOX || a->proc == OSK_AIPROC_WANDER)) {
            /* only strolling: elsewhere then (the logical walk took him there through the walls, seen by the player) */
            ax->pace_t = ax->sub_timer = a->stall_t = 0.f;
            a->walking = 0;
            return 0;
        }
        a->ghost = 1;
        memcpy(a->ghost_to, a->goal, sizeof a->ghost_to);
        if (ax) ax->pace_t = 0.f;
        a->walking = 0;
        OSK_LOGI("quest ai: %08x stuck at (%.0f %.0f %.0f) on the way to (%.0f %.0f %.0f), pkg %08x", (unsigned)a->ref, (double)at[0],
                 (double)at[1], (double)at[2], (double)to[0], (double)to[1], (double)to[2], (unsigned)a->pkg);
        return -1;
    }
    return 0;
}

#define AV_NO_FLY 153u /* "Dragonrend Effect - Prevent Flying" and the tamed dragon's abilities */
/* Dragons fly where a package sends them (the game's speed for it: Dragon_Flying_MT), slower as they come down on it. */
#define DRAGON_SPEED 2000.f
/* With the player on its back: fFlyingMountBaseTargetSpeed, Fast in the worlds of default object FMFF (Apocrypha). */
static f32 fly_speed(const OskQuestSys *qs, const AiActor *a) {
    return qs->pmount.ref != a->ref || !qs->pmount.flies ? DRAGON_SPEED : a->goal_world == 0x0401C0B2u ? 1400.f : 700.f;
}
static int is_dragon(OskQuestSys *qs, u32 ref) {
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    return n && osk_q_npc_has_keyword(qs, n, 0x00035D59u); /* ActorTypeDragon */
}
static int ai_flies(OskQuestSys *qs, AiActor *a) {
    if (!a->flies) a->flies = is_dragon(qs, a->ref) ? 2 : 1;
    return a->flies == 2;
}
/* An ability of actor value 153 keeps it on the ground while its conditions hold (the tamed dragon's, one for when it is badly hurt). */
static int ability_grounds(OskQuestSys *qs, u32 ref) {
    u32 sp[16];
    const u32 n = qs->cb.form_row && qs->cb.form_list ? osk_quest_added_spells(qs, ref, sp, OSK_ARRAY_COUNT(sp)) : 0u;
    for (u32 i = 0; i < n; i++) {
        OskRecSpel s;
        OskRecEfcd ec;
        u32 e[4 * 8];
        if (!qs->cb.form_row(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), sp[i], &s, sizeof s) || s.type != OSK_SPEL_ABILITY) continue;
        const u32 ne = qs->cb.form_list(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), s.effects, 4, e, 8);
        for (u32 k = 0; k < ne; k++) {
            OskRecMgef m;
            OskRecEffectCond c[16];
            OskRecCond own[16];
            u32 nown = 0;
            if (!qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), e[4 * k], &m, sizeof m) || m.actor_value != AV_NO_FLY) continue;
            const u32 nc = qs->cb.form_row(qs->cb.user, OSK_FOURCC('E', 'F', 'C', 'D'), sp[i], &ec, sizeof ec)
                               ? qs->cb.form_list(qs->cb.user, OSK_FOURCC('E', 'F', 'C', 'D'), ec.conds, sizeof c[0] / 4u, (u32 *)c, OSK_ARRAY_COUNT(c)) : 0u;
            for (u32 j = 0; j < nc; j++) if (c[j].effect == k) own[nown++] = c[j].cond;
            const OskCondCtx ctx = {0, ref, ref, NULL, 0, 0, 0, NULL};
            if (!nown || osk_quest_cond_eval_list(qs, own, nown, &ctx)) return 1;
        }
    }
    return 0;
}
/* May it be in the air? Not when a script said so (Actor.SetAllowFlying(false)), by an ability, or as the rider wants to get off. */
static int may_fly(OskQuestSys *qs, AiActor *a) {
    const u32 st = osk_quest_actor_state(qs, a->ref);
    if (st & OSK_QAS_NO_FLY || (a->ref == qs->pmount.ref && qs->pmount.land && qs->pmount.found)) return 0;
    if (a->proc == OSK_AIPROC_PATROL && a->node && is_actor(qs, a->node)) return 0; /* it waits by somebody (a tamed dragon for the player): down it comes */
    if (!(st & OSK_QAS_GROUNDS)) return 1;
    if ((a->ground_t -= qs->last_dt) <= 0.f) a->ground_t = 0.5f, a->grounds = (u8)ability_grounds(qs, a->ref);
    return !a->grounds;
}
/* Whether it goes through the air now: one that may not fly walks, once it is down. */
static int ai_airborne(OskQuestSys *qs, AiActor *a) {
    return ai_flies(qs, a) && (a->fly != OSK_QAI_FLY_NONE || may_fly(qs, a));
}
static f32 dist3d(const f32 a[3], const f32 b[3]) {
    const f32 x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
/* Where a dragon's body is when it is on the perch, and which way it looks.
 * special_alduintower*.hkx clips are authored directly in the tower-hole REFR's origin space (LHand at Z=+206, RHand
 * at Z=+402, Head at Z=+323..+422 matching the hole [Z+186..Z+536]), so no furniture-marker offset is added. */
static int perch_spot(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading) {
    f32 rot[3];
    if (!ref || !osk_q_ref_loc(qs, ref, pos, rot, NULL, NULL)) return 0;
    *heading = rot[2];
    return 1;
}
/* The game's own motions, from its animation data: it comes down on a perch from 2048 behind and 2048 over it, in 3.33 s
 * (1.33 s at the hole in the tower's side); it leaves a tower's top straight up, 2048 in 4 s, and the hole backwards. */
/* issue #4: in free flight a dragon keeps above the ground (Alduin flew through Helgen's ground and houses on his way to
 * a goal on the ground). The game's dragons fly with a minimum height over the land [ASSUMED 900: over Helgen's roofs];
 * the ground under it and a second ahead is looked at, and it climbs (no teleport: the height comes up quickly). */
#define DRAGON_CLEAR 900.f
static void fly_clear_ground(OskQuestSys *qs, AiActor *a, Spot *cur, f32 clear, f32 dt) {
    if (!qs->wf.ground || dt <= 0.f) return;
    f32 want = -1e30f;
    for (int k = 0; k < 2; k++) {
        const f32 x = cur->pos[0] + a->fly_v[0] * (f32)k, y = cur->pos[1] + a->fly_v[1] * (f32)k;
        f32 gz;
        if (qs->wf.ground(qs->wf.user, x, y, cur->pos[2] + 4000.f, cur->world, cur->cell, &gz) && gz + clear > want) want = gz + clear;
    }
    if (cur->pos[2] >= want) return;
    static int trace = -1;
    static f32 trace_t;
    if (trace < 0) trace = getenv("OSK_DRAGON_TRACE") != NULL;
    if (trace && (trace_t += dt) > 1.f) { /* the path would have taken it under the clearance */
        trace_t = 0.f;
        OSK_LOGI("dragon %08x climbs: at %.0f %.0f %.0f, %.0f under the clearance", (unsigned)a->ref, (double)cur->pos[0], (double)cur->pos[1],
                 (double)cur->pos[2], (double)(want - cur->pos[2]));
    }
    const f32 rise = (want - cur->pos[2]) * (dt * 4.f < 1.f ? dt * 4.f : 1.f);
    cur->pos[2] += rise;
    if (a->fly_v[2] < rise / dt) a->fly_v[2] = rise / dt;
}
/* issue #18: turns its velocity into `want` (no harder than `pull`) and takes it on, over the ground. */
static void fly_steer(OskQuestSys *qs, AiActor *a, Spot *cur, const f32 want[3], f32 pull, f32 clear, f32 dt) {
    f32 dv[3], k = 0.f;
    for (int i = 0; i < 3; i++) dv[i] = want[i] - a->fly_v[i], k += dv[i] * dv[i];
    k = sqrtf(k);
    const f32 f = k > pull * dt ? pull * dt / k : 1.f;
    for (int i = 0; i < 3; i++) a->fly_v[i] += dv[i] * f, cur->pos[i] += a->fly_v[i] * dt;
    fly_clear_ground(qs, a, cur, clear, dt);
    set_logical(qs, a->ref, cur->pos, cur->world, cur->cell);
    /* (a fight that ended as it came down left it "landed"; in a fight that goes on it may well be on the ground: Odahviing
     * in Dragonsreach's trap) */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->dragon_ground); i++)
        if (qs->dragon_ground[i] == a->ref && osk_q_cond_value(qs, OSK_CF_IS_IN_COMBAT, a->ref, 0, 0) == 0.f) qs->dragon_ground[i] = 0;
    a->moving = a->fly_stepped = 1;
    qs->ai_st.moves_logical++;
}
/* OSK_DRAGON_TRACE: what the packages have a dragon do */
static void fly_trace(OskQuestSys *qs, const AiActor *a, f32 dt) {
    static int on = -1;
    static f32 t;
    if (on < 0) on = getenv("OSK_DRAGON_TRACE") != NULL;
    if (!on || (t += dt) < 0.2f) return;
    t = 0.f;
    Spot cur;
    memset(&cur, 0, sizeof cur);
    osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell);
    OSK_LOGI("dpkg %08x pkg %08x leaf %u proc %u kind %u done %u t %.1f fly %u %.1f perch %08x goal %.0f %.0f %.0f w %x r %.0f at %.0f %.0f %.0f w %x dis %d", (unsigned)a->ref,
             (unsigned)a->pkg, a->leaf, a->proc, a->kind, a->done, (double)a->t, a->fly, (double)a->fly_t, (unsigned)a->perch, (double)a->goal[0],
             (double)a->goal[1], (double)a->goal[2], (unsigned)a->goal_world, (double)a->radius, (double)cur.pos[0], (double)cur.pos[1],
             (double)cur.pos[2], (unsigned)cur.world, osk_quest_ref_disabled(qs, a->ref));
}
#define PERCH_OFF 2048.f
#define DRAGON_PULL 1800.f /* [ASSUMED] how hard it can turn, units per second squared */
/* What the perch it is sent to is: one of the perch markers, or (lands_to_shout) the ground at a plain one. */
static u32 fly_perch_kind(const OskQuestSys *qs, u32 ref) {
    const u32 k = ref ? perch_kind(qs, ref) : 0;
    return ref && !k ? OSK_QAI_PERCH_GROUND : k;
}
static int fly_step(OskQuestSys *qs, AiActor *a, Spot *cur, f32 radius, f32 dt) {
    f32 P[3], h = 0.f, to[3];
    const int perch = a->perch && perch_spot(qs, a->perch, P, &h);
    const u32 kind = perch ? fly_perch_kind(qs, a->perch) : 0;
    const int hole = kind == OSK_QAI_PERCH_HOLE;
    if (kind == OSK_QAI_PERCH_GROUND) { /* the marker may hang a little over it */
        f32 gz;
        if (qs->wf.ground && qs->wf.ground(qs->wf.user, P[0], P[1], P[2] + LAND_NEAR, cur->world, cur->cell, &gz) && fabsf(gz - P[2]) < LAND_NEAR) P[2] = gz;
    }
    a->fly_t += dt;
    if (a->fly == OSK_QAI_FLY_NONE) {
        a->fly = perch && dist3d(cur->pos, P) < 300.f ? OSK_QAI_FLY_SITS : OSK_QAI_FLY_FREE; /* a save made while it sat there */
        a->fly_perch = a->perch;
        a->fly_t = 0.f;
        memset(a->fly_v, 0, sizeof a->fly_v);
    }
    if ((a->fly == OSK_QAI_FLY_SITS || a->fly == OSK_QAI_FLY_LANDS) && (!perch || a->fly_perch != a->perch)) {
        a->fly = a->fly == OSK_QAI_FLY_SITS ? OSK_QAI_FLY_LEAVES : OSK_QAI_FLY_FREE;
        a->fly_t = 0.f;
        memcpy(a->fly_from, cur->pos, sizeof a->fly_from);
    }
    if (a->fly == OSK_QAI_FLY_SITS) {
        if (dist3d(cur->pos, P) > 1.f) set_logical(qs, a->ref, P, cur->world, cur->cell);
        return 1;
    }
    a->moving = a->fly_stepped = 1;
    qs->ai_st.moves_logical++;
    if (a->fly == OSK_QAI_FLY_LEAVES) {
        f32 F[3], fh = 0.f;
        const int back = perch_spot(qs, a->fly_perch, F, &fh) && perch_kind(qs, a->fly_perch) == OSK_QAI_PERCH_HOLE;
        const f32 len = back ? 1.67f : 4.f, t = a->fly_t;
        f32 up, away = 0.f;
        if (back) {
            up = t > 0.2f ? (t - 0.2f) / (len - 0.2f) * 514.f : 0.f;
            away = t / len * PERCH_OFF;
        } else up = t < 0.6f ? t / 0.6f * 88.f : 88.f + (t - 0.6f) / (len - 0.6f) * (PERCH_OFF - 88.f);
        for (int i = 0; i < 3; i++) to[i] = cur->pos[i];
        cur->pos[0] = a->fly_from[0] - sinf(fh) * away;
        cur->pos[1] = a->fly_from[1] - cosf(fh) * away;
        cur->pos[2] = a->fly_from[2] + up;
        if (dt > 0.f) for (int i = 0; i < 3; i++) a->fly_v[i] = (cur->pos[i] - to[i]) / dt;
        if (t >= len) a->fly = OSK_QAI_FLY_FREE, a->fly_t = 0.f;
        set_logical(qs, a->ref, cur->pos, cur->world, cur->cell);
        return 0;
    }
    if (a->fly == OSK_QAI_FLY_LANDS) {
        const f32 len = hole ? 1.33f : 3.33f, u = a->fly_t / len;
        if (u >= 1.f) {
            a->fly = OSK_QAI_FLY_SITS;
            a->fly_t = 0.f;
            set_logical(qs, a->ref, P, cur->world, cur->cell);
            return 1;
        }
        /* from where and how it flew, to the perch and down on it */
        const f32 u2 = u * u, u3 = u2 * u, h1 = u3 - 2.f * u2 + u, h01 = 3.f * u2 - 2.f * u3, h11 = u3 - u2;
        const f32 end[3] = {sinf(h) * 500.f, cosf(h) * 500.f, -500.f};
        for (int i = 0; i < 3; i++)
            cur->pos[i] = a->fly_from[i] * (1.f - h01) + P[i] * h01 + a->fly_v[i] * len * h1 + end[i] * len * h11;
        if (u < 0.8f) { /* the curve's dip (its start velocity) stays above the ground; the perch itself is above it anyway */
            f32 gz;
            if (qs->wf.ground && qs->wf.ground(qs->wf.user, cur->pos[0], cur->pos[1], cur->pos[2] + 4000.f, cur->world, cur->cell, &gz) &&
                cur->pos[2] < gz + 250.f && P[2] > gz + 100.f)
                cur->pos[2] = gz + 250.f;
        }
        if (kind == OSK_QAI_PERCH_GROUND && cur->pos[2] < P[2]) cur->pos[2] = P[2];
        set_logical(qs, a->ref, cur->pos, cur->world, cur->cell);
        return 0;
    }
    if (perch) {
        to[0] = P[0] - sinf(h) * PERCH_OFF;
        to[1] = P[1] - cosf(h) * PERCH_OFF;
        to[2] = P[2] + PERCH_OFF;
    } else {
        memcpy(to, a->goal, sizeof to);
        const f32 over = dist2d(cur->pos, to) * 0.3f - 400.f;
        to[2] += over < 0.f ? 0.f : over > 2000.f ? 2000.f : over; /* high while it is far */
        f32 gz; /* a goal on the ground: it gets there over it (fly_clear_ground) */
        if (qs->wf.ground && qs->wf.ground(qs->wf.user, to[0], to[1], to[2] + 4000.f, cur->world, cur->cell, &gz) && to[2] < gz + DRAGON_CLEAR)
            to[2] = gz + DRAGON_CLEAR;
    }
    const f32 d = dist3d(cur->pos, to), reach = perch ? 300.f : radius > 200.f ? radius : 200.f;
    if (d <= reach) {
        if (!perch) { a->fly_stepped = 0; return 1; } /* there: fly_on takes it on from here */
        a->fly = OSK_QAI_FLY_LANDS;
        a->fly_t = 0.f;
        a->fly_perch = a->perch;
        memcpy(a->fly_from, cur->pos, sizeof a->fly_from);
        for (int i = 0; i < 3; i++) if (fabsf(a->fly_v[i]) > 1100.f) a->fly_v[i] = a->fly_v[i] > 0.f ? 1100.f : -1100.f;
        return 0;
    }
    const f32 sp = sqrtf(a->fly_v[0] * a->fly_v[0] + a->fly_v[1] * a->fly_v[1] + a->fly_v[2] * a->fly_v[2]);
    f32 want = fly_speed(qs, a), at = 0.f;
    for (int i = 0; i < 3; i++) at += (to[i] - cur->pos[i]) * a->fly_v[i];
    if (sp > 1.f && at < 0.5f * d * sp) want = 900.f; /* round it comes */
    if (perch && !hole && d < 2500.f && want > 900.f + d * 0.44f) want = 900.f + d * 0.44f;
    const f32 v[3] = {(to[0] - cur->pos[0]) / d * want, (to[1] - cur->pos[1]) / d * want, (to[2] - cur->pos[2]) / d * want};
    fly_steer(qs, a, cur, v, DRAGON_PULL + (d < 2500.f ? 300.f * a->fly_t : 0.f), DRAGON_CLEAR, dt); /* it does not circle for ever */
    return 0;
}
/* issue #18: round and round `c`, `r` from it and `up` over it, at a steady pace: towards a point of the circle ahead of
 * where it is, the way it is already going round. It used to chase a goal that went round slower than it flies: it caught
 * up, stopped dead, jerked on, and turned on the spot over and over. */
static void fly_orbit(OskQuestSys *qs, AiActor *a, Spot *cur, const f32 c[3], f32 r, f32 up, f32 dt) {
    const f32 x = cur->pos[0] - c[0], y = cur->pos[1] - c[1], ahead = 0.5f;
    const f32 round = y * a->fly_v[0] - x * a->fly_v[1] < 0.f ? -1.f : 1.f, w = (x * x + y * y > 1.f ? atan2f(x, y) : 0.f) + round * ahead;
    f32 to[3] = {c[0] + sinf(w) * r, c[1] + cosf(w) * r, c[2] + up}, gz;
    if (qs->wf.ground && qs->wf.ground(qs->wf.user, to[0], to[1], to[2] + 4000.f, cur->world, cur->cell, &gz) && to[2] < gz + DRAGON_CLEAR)
        to[2] = gz + DRAGON_CLEAR;
    f32 sp = sqrtf(0.6f * DRAGON_PULL * r); /* as fast as it can turn in this circle */
    if (sp > fly_speed(qs, a)) sp = fly_speed(qs, a);
    const f32 d = dist3d(cur->pos, to), k = d > 1.f ? sp / d : 0.f;
    const f32 v[3] = {(to[0] - cur->pos[0]) * k, (to[1] - cur->pos[1]) * k, (to[2] - cur->pos[2]) * k};
    fly_steer(qs, a, cur, v, DRAGON_PULL, DRAGON_CLEAR, dt);
}
/* issue #18: to `to` and there it hangs in the air, slowing down into it. 1 = it does. */
static int fly_hover(OskQuestSys *qs, AiActor *a, Spot *cur, const f32 to[3], f32 dt) {
    const f32 d = dist3d(cur->pos, to), in = sqrtf(0.8f * DRAGON_PULL * d), sp = in < d * 1.5f ? in : d * 1.5f;
    const f32 k = d > 1.f ? (sp < fly_speed(qs, a) ? sp : fly_speed(qs, a)) / d : 0.f;
    const f32 v[3] = {(to[0] - cur->pos[0]) * k, (to[1] - cur->pos[1]) * k, (to[2] - cur->pos[2]) * k};
    f32 clear = DRAGON_CLEAR, gz;
    if (qs->wf.ground && qs->wf.ground(qs->wf.user, to[0], to[1], to[2] + 64.f, cur->world, cur->cell, &gz) && to[2] - gz < clear)
        clear = to[2] - gz > 250.f ? to[2] - gz : 250.f; /* its place may be lower than it flies otherwise */
    fly_steer(qs, a, cur, v, DRAGON_PULL, d < 1500.f ? clear : DRAGON_CLEAR, dt);
    return d < 120.f;
}
/* issue #18: a dragon in the air that the package does not move in this update (it shouts, waits, or the package is over)
 * goes on flying. It used to stay where it was, stock-still, until the next package. */
static void fly_on(OskQuestSys *qs, AiActor *a, f32 dt) {
    static const f32 still[3] = {0.f, 0.f, 0.f};
    Spot cur;
    if (!a->fly || a->fly == OSK_QAI_FLY_SITS || a->live || !osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) return;
    if (!same_space(cur.world, cur.cell, a->goal_world, a->goal_cell)) return;
    if (a->fly != OSK_QAI_FLY_FREE) { fly_step(qs, a, &cur, 64.f, dt); return; } /* coming down or taking off */
    a->fly_t += dt;
    const f32 sp = sqrtf(a->fly_v[0] * a->fly_v[0] + a->fly_v[1] * a->fly_v[1] + a->fly_v[2] * a->fly_v[2]);
    { /* one that stands on the ground stays there */
        f32 gz;
        const int known = qs->wf.ground && qs->wf.ground(qs->wf.user, cur.pos[0], cur.pos[1], cur.pos[2] + 64.f, cur.world, cur.cell, &gz);
        if (sp < 100.f && (!known || cur.pos[2] - gz < 200.f)) return;
    }
    const int waits = a->proc == OSK_AIPROC_WAIT || a->proc == OSK_AIPROC_HOLD_POSITION;
    if (!a->done && (waits || (a->proc == OSK_AIPROC_SHOUT && sp < 400.f))) {
        fly_steer(qs, a, &cur, still, DRAGON_PULL, 0.f, dt); /* hangs there */
        return;
    }
    if (!a->done && a->t < 4.f && sp > 400.f) { /* on the way from one place to the next, or shouting as it flies by */
        const f32 k = fly_speed(qs, a) / sp, v[3] = {a->fly_v[0] * k, a->fly_v[1] * k, 0.f};
        fly_steer(qs, a, &cur, v, 600.f, DRAGON_CLEAR, dt);
        return;
    }
    fly_orbit(qs, a, &cur, a->goal, 2000.f, 1200.f, dt);
}

/* Whom the package has it shout at, 0 nobody: it is down before it does. */
static u32 shout_target(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    for (u32 k = 0; p && k < p->leaves.count; k++) {
        const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[k];
        const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
        if (lf->proc != OSK_AIPROC_SHOUT && lf->proc != OSK_AIPROC_USE_MAGIC) continue;
        for (u32 i = 0; i < lf->input_count; i++) {
            Spot s;
            u32 r;
            if ((in[i].kind == OSK_AIIN_SINGLE_REF || in[i].kind == OSK_AIIN_TARGET_SELECTOR) && input_spot(qs, a, &in[i], &s, &r, NULL) && r != a->ref) return r;
        }
    }
    return 0;
}

/* The rider wants to get off: a level place with room for it, the nearest first (fDragonLandingForPlayerSearchDist 3000,
 * fDragonLandingForPlayerNavMeshSize 250). A few places a step; round again as it flies on. */
static void mount_looks(OskQuestSys *qs, const AiActor *a) {
    Spot cur, m;
    const u32 mark = osk_quest_landing_marker(qs, a->ref);
    if (!osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) return;
    if (mark && ref_spot(qs, mark, &m) && same_space(cur.world, cur.cell, m.world, m.cell)) { memcpy(qs->pmount.at, m.pos, 12); qs->pmount.found = 1; return; }
    for (int k = 0; k < 2 && qs->wf.land_room; k++) {
        const u32 i = qs->pmount.look++ % 49u;
        const f32 r = i ? 500.f * (f32)((i - 1u) / 8u + 1u) : 0.f, w = (f32)i * 0.7853982f + (f32)((i - 1u) / 8u) * 0.39f;
        f32 at[3] = {cur.pos[0] + sinf(w) * r, cur.pos[1] + cosf(w) * r, cur.pos[2]};
        if (!qs->wf.land_room(qs->wf.user, at, 250.f, cur.world, cur.cell)) continue;
        memcpy(qs->pmount.at, at, 12);
        qs->pmount.found = 1;
        return;
    }
}
void osk_quest_set_loading(OskQuestSys *qs, int on) { if (qs) qs->loading = on != 0; }
void osk_quest_player_mounted(OskQuestSys *qs, u32 mount, int flies) {
    if (!qs || (qs->pmount.ref == mount && qs->pmount.flies == (u8)(flies != 0))) return;
    memset(&qs->pmount, 0, sizeof qs->pmount);
    qs->pmount.ref = mount, qs->pmount.flies = (u8)(flies != 0);
}
int osk_quest_mount_land(OskQuestSys *qs, int on) {
    if (!qs || !qs->pmount.flies) return 0;
    const u32 loc = osk_quest_player_location(qs);
    if (on && osk_q_x(qs, 0, OSK_QX_GAMEFLAGS) & OSK_QG_NO_LANDING) return 0;
    for (u32 i = 0, f; on && loc && (f = osk_q_flst_at(qs, 0x0402507Du, (s32)i)) != 0; i++) if (osk_quest_location_in(qs, loc, f)) return 0; /* DLC2TameDragonBadLocations (default object DMXL) */
    if (qs->pmount.land != (u8)(on != 0)) qs->pmount.found = 0, qs->pmount.look = 0;
    qs->pmount.land = (u8)(on != 0);
    return 1;
}
int osk_quest_flying_state(const OskQuestSys *qs, u32 ref) {
    int fly = 0;
    osk_q_ai_cond_state(qs, ref, NULL, NULL, &fly);
    return fly;
}
int osk_quest_mount_landing(const OskQuestSys *qs) { return !qs || !qs->pmount.land ? 0 : qs->pmount.found ? 2 : 1; }
/* The worlds with the data for flying over them (WRLD MHDT; condition CanFlyHere). */
int osk_quest_can_fly_here(const OskQuestSys *qs, u32 world) {
    static const u32 k[] = {0x3Cu, 0x1691Du, 0x16BB4u, 0x16D71u, 0x1A26Fu, 0x278DDu, 0x29AB7u, 0x2EE41u, 0x37EDFu, 0x46033u,
                            0x02000BB5u, 0x02001408u, 0x02001DB8u, 0x0200528Du, 0x04000800u, 0x0401C0B2u};
    (void)qs;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++) if (k[i] == world) return 1;
    return 0;
}
int osk_quest_dragon_mount(OskQuestSys *qs, u32 ref) {
    int fly = 0;
    if (!qs || !ref || !osk_q_alias_keyword(qs, ref, 0x0401BD7Du) || osk_q_ref_dead(qs, ref)) return 0; /* DLC2DragonMountKeyword (default object MNT2) */
    osk_q_ai_cond_state(qs, ref, NULL, NULL, &fly);
    const AiActor *a = fly == 5 ? ai_find(qs, ref) : NULL; /* sent to a marker on the ground it stands there as well as on a perch */
    return !fly || (a && fly_perch_kind(qs, a->fly_perch) == OSK_QAI_PERCH_GROUND);
}
/* A dragon in the air that may not fly any more comes down: on its forced landing marker, else where its package sends it
 * (when that is near), else under itself. It lands the way it does on a perch; then it is on its feet (GetFlyingState 0).
 * One that sits on its perch stays there. Returns 1 while this moves it. */
#define GROUND_NEAR 6000.f
#define LAND_BEFORE 700.f /* [ASSUMED] that far from its target it comes down */
static int fly_ground_step(OskQuestSys *qs, AiActor *a, f32 dt) {
    const int ridden = a->ref == qs->pmount.ref && qs->pmount.land;
    if (ridden && !qs->pmount.found) mount_looks(qs, a);
    if (a->fly == OSK_QAI_FLY_FREE && !a->here && may_fly(qs, a)) memcpy(a->fly_way, a->goal, sizeof a->fly_way), a->fly_led = 1;
    if (a->fly == OSK_QAI_FLY_NONE || a->fly == OSK_QAI_FLY_SITS || may_fly(qs, a)) return 0;
    if (!ai_flies(qs, a)) return 0;
    Spot cur, m;
    if (live_pos(qs, a->ref, &cur) || !osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) return 0;
    const f32 len = 3.33f;
    f32 gz;
    a->fly_t += dt;
    a->moving = 1;
    qs->ai_st.moves_logical++;
    if (a->fly != OSK_QAI_FLY_LANDS || a->fly_perch) { /* on the way there */
        f32 to[3];
        const u32 mark = osk_quest_landing_marker(qs, a->ref);
        if (mark && ref_spot(qs, mark, &m) && same_space(cur.world, cur.cell, m.world, m.cell)) memcpy(to, m.pos, sizeof to);
        else if (ridden && qs->pmount.found) memcpy(to, qs->pmount.at, sizeof to);
        else if (!a->perch && same_space(cur.world, cur.cell, a->goal_world, a->goal_cell) && dist2d(cur.pos, a->goal) < GROUND_NEAR)
            memcpy(to, a->goal, sizeof to);
        else memcpy(to, cur.pos, sizeof to);
        /* it shouts from where it is just now, maybe high over a slope: down before the one it goes for (MQ206's first dragon, on the
         * summit's ledge; it came down beside that, out of Gormlaith's reach), else to where it was led before */
        if (!mark && !(ridden && qs->pmount.found) && (a->here || dist2d(cur.pos, a->goal) < 100.f)) {
            f32 far;
            const u32 foe = a->target ? a->target : shout_target(qs, a);
            if (foe && foe != a->ref && ref_spot(qs, foe, &m) && same_space(cur.world, cur.cell, m.world, m.cell) && (far = dist2d(cur.pos, m.pos)) < GROUND_NEAR && far > LAND_BEFORE) {
                const f32 p[3] = {m.pos[0] + (cur.pos[0] - m.pos[0]) * LAND_BEFORE / far, m.pos[1] + (cur.pos[1] - m.pos[1]) * LAND_BEFORE / far, m.pos[2] + 200.f};
                if (qs->wf.ground && qs->wf.ground(qs->wf.user, p[0], p[1], p[2], cur.world, cur.cell, &gz) && fabsf(gz - m.pos[2]) < 300.f) memcpy(to, p, sizeof to);
            } else if (a->fly_led && dist2d(cur.pos, a->fly_way) < GROUND_NEAR) memcpy(to, a->fly_way, sizeof to);
        }
        if (qs->wf.ground && qs->wf.ground(qs->wf.user, to[0], to[1], to[2], cur.world, cur.cell, &gz)) to[2] = gz;
        else if (to[2] == cur.pos[2]) to[2] = a->goal[2] < to[2] ? a->goal[2] : to[2]; /* nobody knows the ground: as low as its goal */
        const f32 far = dist2d(cur.pos, to), high = cur.pos[2] - to[2];
        if (far <= PERCH_OFF * 1.2f && high <= PERCH_OFF * 1.2f) {
            a->fly = OSK_QAI_FLY_LANDS;
            a->fly_t = 0.f;
            a->fly_perch = 0;
            memcpy(a->fly_from, cur.pos, sizeof a->fly_from);
            memcpy(a->fly_to, to, sizeof a->fly_to);
            for (int i = 0; i < 3; i++) if (fabsf(a->fly_v[i]) > 1100.f) a->fly_v[i] = a->fly_v[i] > 0.f ? 1100.f : -1100.f;
            return 1;
        }
        a->fly = OSK_QAI_FLY_FREE;
        to[2] += PERCH_OFF;
        const f32 d = dist3d(cur.pos, to), step = fly_speed(qs, a) * dt;
        for (int i = 0; i < 3; i++) {
            a->fly_v[i] = d > 1.f ? (to[i] - cur.pos[i]) / d * fly_speed(qs, a) : 0.f;
            cur.pos[i] = d > step ? cur.pos[i] + a->fly_v[i] * dt : to[i];
        }
        set_logical(qs, a->ref, cur.pos, cur.world, cur.cell);
        return 1;
    }
    const f32 u = a->fly_t / len;
    if (u >= 1.f) {
        a->fly = OSK_QAI_FLY_NONE;
        a->fly_t = 0.f;
        memset(a->fly_v, 0, sizeof a->fly_v);
        a->moving = 0;
        set_logical(qs, a->ref, a->fly_to, cur.world, cur.cell);
        return 1;
    }
    const f32 u2 = u * u, u3 = u2 * u, h1 = u3 - 2.f * u2 + u, h01 = 3.f * u2 - 2.f * u3;
    for (int i = 0; i < 3; i++) cur.pos[i] = a->fly_from[i] * (1.f - h01) + a->fly_to[i] * h01 + a->fly_v[i] * len * h1;
    if (cur.pos[2] < a->fly_to[2]) cur.pos[2] = a->fly_to[2];
    if (qs->wf.ground && qs->wf.ground(qs->wf.user, cur.pos[0], cur.pos[1], cur.pos[2] + 500.f, cur.world, cur.cell, &gz) && cur.pos[2] < gz) cur.pos[2] = gz;
    set_logical(qs, a->ref, cur.pos, cur.world, cur.cell);
    return 1;
}

/* A dragon sent to a place in another worldspace (WEDragonsFlyHomeMarker, in Skuldafn's) flies off towards it: such a world has the
 * coordinates of the one it lies in. Out of the player's sight it is there. (Alduin, sent home after Helgen, went round and round
 * over Honningbrew Meadery for the rest of the game: #153.) */
#define FLY_AWAY_SEEN 14000.f /* beyond the loaded cells */
static int fly_away_step(OskQuestSys *qs, AiActor *a, Spot *cur, f32 radius, f32 dt) {
    Spot pl;
    const int seen = ref_spot(qs, OSK_PLAYER_REF, &pl) && same_space(cur->world, cur->cell, pl.world, pl.cell) && dist2d(cur->pos, pl.pos) < FLY_AWAY_SEEN;
    if (seen && !fly_step(qs, a, cur, radius, dt)) { a->fly_world = cur->world; return 0; }
    a->moving = 0;
    set_logical(qs, a->ref, a->goal, a->goal_world, 0);
    return 1;
}

/* Moves `a` towards its goal (logically, unless the game reports it live). Returns 1 when within radius. */
static int move_step(OskQuestSys *qs, AiActor *a, f32 dt, f32 radius) {
    Spot cur;
    if (a->ref == OSK_PLAYER_REF) {
        if (!ref_spot(qs, a->ref, &cur)) return 1;
        return same_space(cur.world, cur.cell, a->goal_world, a->goal_cell) && dist2d(cur.pos, a->goal) <= radius;
    }
    a->live = (u8)live_pos(qs, a->ref, &cur);
    if (!a->live && !osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) return 1; /* nowhere: done */
    /* logical walkers step onto markers (patrol nodes, travel refs): a road trigger a few units wide can sit right on the
     * last node (MQ101 stage 20); a location radius (> 128) is a real "anywhere within" */
    if (a->perch && ai_airborne(qs, a)) radius = 64.f; /* on it, not near it */
    const f32 walk_r = radius;
    if (!a->live && radius <= 128.f) radius = 8.f;
    int here = same_space(cur.world, cur.cell, a->goal_world, a->goal_cell);
    { static u32 watch = 1; static f32 wt; /* OSK_AI_WATCH=<ref hex>: where one walker is and goes (logs) */
      if (watch == 1) { const char *e = getenv("OSK_AI_WATCH"); watch = e ? (u32)strtoul(e, NULL, 16) : 0; }
      if (watch && a->ref == watch && (wt += dt) >= 5.f) {
          wt = 0.f;
          OSK_LOGI("quest ai: watch %08x pkg %08x live %d at (%.0f %.0f %.0f) w %08x c %08x -> (%.0f %.0f %.0f) w %08x c %08x",
                   (unsigned)a->ref, (unsigned)a->pkg, a->live, (double)cur.pos[0], (double)cur.pos[1], (double)cur.pos[2],
                   (unsigned)cur.world, (unsigned)cur.cell, (double)a->goal[0], (double)a->goal[1], (double)a->goal[2],
                   (unsigned)a->goal_world, (unsigned)a->goal_cell);
      } }
    const int air = here && !a->live && ai_airborne(qs, a);
    if (here && !air && dist2d(cur.pos, a->goal) <= radius && same_floor(qs, &cur, a->goal) && !storey_off(qs, a, cur.pos)) { a->moving = 0; return 1; }
    if (osk_quest_actor_bleeding(qs, a->ref)) { a->moving = a->walking = 0, a->stall_t = 0.f; return 0; } /* on its knees: it goes nowhere until it is up again (Ildari, beaten, slid off to where her orders send her) */
    /* a dragon goes through no door: Paarthurnax, about to greet the player, came after him into High Hrothgar and hung in its hall
     * (MQ301 10). He waits where he is until the player is back */
    if (!here && a->goal_cell && ai_flies(qs, a)) { a->moving = 0; return 0; }
    if (!here && !cur.cell && !a->live && ai_airborne(qs, a)) return fly_away_step(qs, a, &cur, walk_r, dt);
    if (a->live && here) { qs->ai_st.moves_live++; return 0; } /* the game walks it (directive) */
    if (qs->loading) return 0;
    if (air) return fly_step(qs, a, &cur, walk_r, dt);
    /* logical movement: straight line (or navmesh waypoints, T-QUEST2) at package speed, doors between spaces */
    f32 tgt[3];
    const OskRecDoor *door = NULL;
    if (here) {
        const int far = cur.world && dist2d(cur.pos, a->goal) > ROUTE_FAR;
        memcpy(tgt, a->goal, sizeof tgt);
        if (far) path_target(qs, a, &cur, a->goal, a->goal_world, a->goal_cell, ROUTE_REACH, tgt);
        a->leg = far && dist2d(tgt, a->goal) > 1.f;
        const int w = walker_step(qs, a, &cur, tgt, far ? ROUTE_REACH : walk_r, dt);
        if (w > 0 && far) return 0;
        if (w > 0) {
            a->moving = 0;
            if (walk_r <= 128.f) set_logical(qs, a->ref, a->goal, cur.world, cur.cell); /* on the marker */
            return 1;
        }
        if (!w) return 0;
    }
    if (here) path_target(qs, a, &cur, a->goal, a->goal_world, a->goal_cell, kSpeed[a->speed & 3] * dt, tgt);
    else {
        f32 at[3];
        const int seen = qs->wf.walker && !a->mount && qs->wf.walker(qs->wf.user, a->ref, at) != 0; /* (it goes there on its feet) */
        door = door_toward_cached(qs, a, cur.world, cur.cell, cur.pos, a->goal, a->goal_world, a->goal_cell, seen);
        if (!door) { /* no route: appear there once the trip time is over */
            if (a->t > 5.f) { set_logical(qs, a->ref, a->goal, a->goal_world, a->goal_cell); qs->ai_st.door_hops++; }
            return 0;
        }
        memcpy(tgt, door->pos, 12);
        const int far = cur.world && dist2d(cur.pos, tgt) > ROUTE_FAR; /* (Barbas made for Haemar's Shame in a straight line, over the mountains) */
        if (far) path_target(qs, a, &cur, door->pos, cur.world, 0, ROUTE_REACH, tgt);
        a->leg = far && dist2d(tgt, door->pos) > 1.f;
        const int w = walker_step(qs, a, &cur, tgt, far ? ROUTE_REACH : 110.f, dt);
        if (w > 0 && far) return 0;
        if (far) door = NULL; /* (not there yet) */
        if (w > 0) { /* through the door */
            set_logical(qs, a->ref, door->dest_pos, door->dest_world, door->dest_cell);
            qs->ai_st.door_hops++;
            return 0;
        }
        if (!w) return 0;
    }
    f32 d = dist2d(cur.pos, tgt), step = kSpeed[a->speed & 3] * dt;
    /* Skyrim PKDT flag 0x8 ("maintain speed at goal"): when clear (e.g. MQ101 Patrol5), smoothly decelerate over the
     * final 150 u into the goal node instead of halting abruptly at full speed. */
    if (here) {
        const OskRecPkai *pk = pkai_of(qs, a->pkg);
        const int final_leg = a->proc != OSK_AIPROC_PATROL || !a->node || !linked_ref(qs, a->node, 0);
        if (pk && !(pk->pkdt_flags & 0x8u) && final_leg) {
            const f32 dgoal = dist2d(cur.pos, a->goal);
            if (dgoal < 150.f) {
                f32 slow = 0.25f + 0.75f * (dgoal / 150.f);
                if (slow < 0.25f) slow = 0.25f;
                step *= slow;
            }
        }
    }
    if (d <= step + 1.f) {
        if (door) {
            set_logical(qs, a->ref, door->dest_pos, door->dest_world, door->dest_cell);
            qs->ai_st.door_hops++;
            dismount(qs, a); /* the horse stays outside */
            return 0;
        }
        memcpy(cur.pos, tgt, 12);
    } else {
        f32 k = step / d;
        cur.pos[0] += (tgt[0] - cur.pos[0]) * k;
        cur.pos[1] += (tgt[1] - cur.pos[1]) * k;
        cur.pos[2] += (tgt[2] - cur.pos[2]) * k;
    }
    set_logical(qs, a->ref, cur.pos, cur.world, cur.cell);
    if (a->mount && !a->on_dragon) set_logical(qs, a->mount, cur.pos, cur.world, cur.cell);
    a->moving = 1;
    qs->ai_st.moves_logical++;
    return here && dist2d(cur.pos, a->goal) <= radius && !storey_off(qs, a, cur.pos);
}

/* The player waited, slept or travelled and `a` was on its way: it is there, anywhere within the radius of the place. (Seen in the
 * original: Falion, 7450 units from his circle before four hours' wait, stood 282 from it after; on foot he stops at 610 of his
 * 700, where VC01's line, within 500, is not said and the quest hangs.) */
#define SKIP_SETTLES_S 3.f /* the new hour's packages are found and begin */
void osk_quest_hour_passes(OskQuestSys *qs, f32 seconds) {
    if (!qs) return;
    if (seconds > 0.f) qs->fx_clock += seconds; /* what lasts so many seconds */
    qs->skipped_t = SKIP_SETTLES_S;
    memset(qs->ai_arrived, 0, sizeof qs->ai_arrived);
    qs->turns_due = 1;
    qs->put_i = qs->ref_cap;
}
static int arrives_now(OskQuestSys *qs, AiActor *a) {
    f32 at[3], p[3], pts[8][3];
    const u32 slot = (u32)(a - qs->ai);
    if (qs->ai_arrived[slot] == a->ref) return 0; /* once: his round of several places goes on from there */
    if (a->kind != OSK_QAI_DIR_GOTO || a->src == AI_SRC_SCENE || a->ref == OSK_PLAYER_REF || a->target == OSK_PLAYER_REF || a->mount || a->perch || ai_flies(qs, a)) return 0;
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == a->ref) return 0;
    const int live = qs->wf.walker ? qs->wf.walker(qs->wf.user, a->ref, at) : 0;
    if (live == 2) return 0; /* fights, talks */
    memcpy(p, a->goal, 12);
    AiProcAux *ax = a->radius > 128.f && qs->wf.path ? ai_aux(qs, a) : NULL;
    if (ax) {
        const f32 ang = ai_aux_rng(ax) * 6.2831853f, r = ai_aux_rng(ax) * 0.9f * a->radius;
        const f32 to[3] = {p[0] + sinf(ang) * r, p[1] + cosf(ang) * r, p[2]};
        const u32 n = qs->wf.path(qs->wf.user, a->ref, a->goal, to, a->goal_world, a->goal_cell, pts, 8);
        if (n && n < 8 && dist2d(pts[n - 1], a->goal) < a->radius && fabsf(pts[n - 1][2] - p[2]) < 256.f) memcpy(p, pts[n - 1], 12);
    }
    if (live) osk_quest_put_ref(qs, a->ref, p, atan2f(a->goal[0] - p[0], a->goal[1] - p[1]), a->goal_world, a->goal_cell);
    else set_logical(qs, a->ref, p, a->goal_world, a->goal_cell);
    OSK_LOGI("quest ai: hours passed: %08x is there (package %08x) at (%.0f %.0f %.0f) world %08x cell %08x, live %d", (unsigned)a->ref, (unsigned)a->pkg,
             (double)p[0], (double)p[1], (double)p[2], (unsigned)a->goal_world, (unsigned)a->goal_cell, live);
    a->moving = 0;
    qs->ai_arrived[slot] = a->ref;
    return 1;
}

/* ... and who was on the way to a day's work, a meal or a bed out of his sight is there, too: a woman of Ivarstead, wed in Riften, was
 * still on the road the next evening. */
static int near_spot(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell);
static void arrives_unseen(OskQuestSys *qs, AiActor *a) {
    f32 at[3];
    Spot cur;
    switch (a->proc) {
    case OSK_AIPROC_SANDBOX: case OSK_AIPROC_WANDER: case OSK_AIPROC_SIT: case OSK_AIPROC_SLEEP: case OSK_AIPROC_EAT: case OSK_AIPROC_ACTIVATE:
    case OSK_AIPROC_USE_IDLE_MARKER: case OSK_AIPROC_WAIT: case OSK_AIPROC_HOLD_POSITION: case OSK_AIPROC_GUARD: case OSK_AIPROC_PATROL: break;
    default: return;
    }
    if (a->here || a->src == AI_SRC_SCENE || a->ref == OSK_PLAYER_REF || a->target == OSK_PLAYER_REF || a->mount || a->perch || ai_flies(qs, a) || !ref_spot(qs, a->ref, &cur) ||
        (qs->wf.walker && qs->wf.walker(qs->wf.user, a->ref, at)) || (!a->goal_world && !a->goal_cell)) return;
    if (same_space(cur.world, cur.cell, a->goal_world, a->goal_cell) && dist2d(cur.pos, a->goal) <= a->radius + 512.f) return;
    if (near_spot(qs, cur.pos, cur.world, cur.cell) || near_spot(qs, a->goal, a->goal_world, a->goal_cell) || osk_quest_actor_restrained(qs, a->ref)) return;
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == a->ref) return;
    set_logical(qs, a->ref, a->goal, a->goal_world, a->goal_cell);
    a->moving = 0;
}

/* Flee: (from whom: a reference or the list the Find before it made, to where, "Flee From?", goal radius, avoid radius,
 * distance to flee ...). Without "Flee From?" it makes for the place; with it, away from them until it is that far off. */
#define FLEE_FAR 1500.f /* [ASSUMED] "Distance to Flee" 0: as far as that */
static void flee_inputs(OskQuestSys *qs, const AiActor *a, int *from, f32 *radius, f32 *dist) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    const OskRecPkaiLeaf *lf = p && a->leaf < p->leaves.count ? &leaves_of(qs, p)[a->leaf] : NULL;
    const OskRecPkaiInput *in = lf ? inputs_of(qs, p) + lf->input_first : NULL;
    u32 nb = 0, nf = 0;
    *from = 1, *radius = 0.f, *dist = 0.f;
    for (u32 i = 0; lf && i < lf->input_count; i++) {
        f32 v;
        memcpy(&v, &in[i].a, 4);
        if (in[i].kind == OSK_AIIN_BOOL && !nb++) *from = in[i].a != 0;
        if (in[i].kind == OSK_AIIN_FLOAT && ++nf == 1) *radius = v;
        else if (in[i].kind == OSK_AIIN_FLOAT && nf == 3) *dist = v;
    }
    if (*radius < 64.f) *radius = 64.f;
    if (*dist <= 0.f) *dist = FLEE_FAR;
}
static u32 flee_from(OskQuestSys *qs, const AiActor *a) { /* whom: the package's, whom it fights, the nearest who is after it */
    if (a->target) return a->target;
    const u32 *k = osk_q_kv(qs, KV_COMBAT, a->ref, 0, 0);
    if (k && *k && !ref_dead(qs, *k)) return *k;
    Spot me, o;
    u32 best = 0;
    f32 bd = 4096.f;
    if (!ref_spot(qs, a->ref, &me)) return 0;
    for (u32 i = 0; i <= OSK_Q_AI_MAX; i++) {
        const u32 r = i < OSK_Q_AI_MAX ? qs->ai_ref[i] : OSK_PLAYER_REF;
        if (!r || r == a->ref || ref_dead(qs, r) || !ref_spot(qs, r, &o) || !same_space(me.world, me.cell, o.world, o.cell)) continue;
        const f32 d = dist2d(me.pos, o.pos);
        if (d < bd && osk_q_hostile_to(qs, r, a->ref)) best = r, bd = d;
    }
    return best;
}
static int flee_step(OskQuestSys *qs, AiActor *a, f32 dt) {
    int from;
    f32 radius, far;
    flee_inputs(qs, a, &from, &radius, &far);
    if (!from) return a->kind != OSK_QAI_DIR_GOTO || move_step(qs, a, dt, a->radius);
    AiProcAux *ax = ai_aux(qs, a);
    Spot me, them;
    const u32 who = flee_from(qs, a);
    if (!who || !ref_spot(qs, a->ref, &me) || !ref_spot(qs, who, &them) || !same_space(me.world, me.cell, them.world, them.cell)) {
        a->kind = OSK_QAI_DIR_HOLD; /* nobody there to run from (any more) */
        a->moving = 0;
        return a->t >= 10.f;
    }
    const f32 d = dist2d(me.pos, them.pos);
    if (d >= far) { a->kind = OSK_QAI_DIR_HOLD; return 1; }
    if (ax) ax->sub_timer -= dt;
    /* they came round: that way leads to them now (not again at once, a corner may leave no better one) */
    const int cut_off = (a->goal[0] - me.pos[0]) * (them.pos[0] - me.pos[0]) + (a->goal[1] - me.pos[1]) * (them.pos[1] - me.pos[1]) > 0.f;
    if (a->kind != OSK_QAI_DIR_GOTO || dist2d(me.pos, a->goal) <= radius || !ax || ax->sub_timer <= (cut_off ? 1.5f : 0.f)) {
        /* straight away from them; where no path leads there, more and more to the side */
        const f32 out = far - d + radius + 128.f, way = d > 1.f ? atan2f(me.pos[0] - them.pos[0], me.pos[1] - them.pos[1]) : 0.f;
        static const f32 kTurn[] = {0.f, 0.6f, -0.6f, 1.2f, -1.2f, 1.8f, -1.8f, 0.f};
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kTurn); i++) {
            f32 pts[OSK_Q_AI_WP][3];
            a->goal[0] = me.pos[0] + sinf(way + kTurn[i]) * out;
            a->goal[1] = me.pos[1] + cosf(way + kTurn[i]) * out;
            a->goal[2] = me.pos[2];
            const u32 n = qs->wf.path ? qs->wf.path(qs->wf.user, a->ref, me.pos, a->goal, me.world, me.world ? 0 : me.cell, pts, OSK_Q_AI_WP) : 1u;
            if (n && n != OSK_QUEST_PATH_LATER) break;
        }
        a->goal_world = me.world, a->goal_cell = me.cell;
        a->kind = OSK_QAI_DIR_GOTO;
        if (ax) ax->sub_timer = 2.f; /* they move: look again */
    }
    move_step(qs, a, dt, radius);
    return a->t >= 30.f; /* driven into a corner */
}

/* T-QUEST8: force greet, 1 = the player is not at the package's trigger location yet; goal = the wait location. Files
 * without these inputs: 0. A trigger "near self / current location" moves with the NPC. */
/* The force greet's wait location (where the NPC hangs out until the player comes), 0 = it has none. */
static int greet_wait_spot(OskQuestSys *qs, AiActor *a, Spot *out) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || a->leaf >= p->leaves.count) return 0;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    u32 r;
    f32 rad;
    for (u32 i = 0; i < lf->input_count; i++)
        if (in[i].role == OSK_AIIN_ROLE_WAIT) return input_spot(qs, a, &in[i], out, &r, &rad);
    return 0;
}
/* He greeted the player on the way to where he waits, and the package still holds: it begins again, so he goes on there
 * and greets anew (Riften's steward: "Not here. Come with me", and in the side room she hears him out, CWMission07 25). */
enum { GREETED = 1, GREETS_AGAIN = 2 };
static int greet_goes_on(OskQuestSys *qs, AiActor *a, f32 dt) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || a->leaf >= p->leaves.count) return 0;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    for (u32 i = 0; i < lf->input_count; i++) {
        Spot s, me;
        u32 r;
        f32 rad;
        if (in[i].role != OSK_AIIN_ROLE_WAIT) continue;
        if (!input_spot(qs, a, &in[i], &s, &r, &rad) || !r || r == a->ref || r == OSK_PLAYER_REF || is_actor(qs, r) || !ref_spot(qs, a->ref, &me)) return 0;
        rad = fmaxf(rad, 64.f);
        if (!same_space(me.world, me.cell, s.world, s.cell) || dist2d(me.pos, s.pos) <= rad + 32.f) return 0;
        memcpy(a->goal, s.pos, 12);
        a->goal_world = s.world;
        a->goal_cell = s.cell;
        a->radius = rad;
        a->kind = OSK_QAI_DIR_GOTO;
        if (dt > 0.f) move_step(qs, a, dt, rad);
        return 1;
    }
    return 0;
}
static int greet_waits(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || a->used || a->leaf >= p->leaves.count) return 0;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first, *wait = NULL, *trigger = NULL;
    for (u32 i = 0; i < lf->input_count; i++) {
        if (in[i].role == OSK_AIIN_ROLE_WAIT) wait = &in[i];
        else if (in[i].role == OSK_AIIN_ROLE_TRIGGER) trigger = &in[i];
    }
    Spot s, pl;
    u32 r;
    f32 rad;
    if (!trigger || !ref_spot(qs, OSK_PLAYER_REF, &pl) || !input_spot(qs, a, trigger, &s, &r, &rad) || rad <= 0.f) return 0;
    /* a trigger location around the player himself ("within 5000 of the player") means the greeter's own distance to him:
     * Astrid (DB02) waits in the Sanctuary, she does not come out through the Black Door to meet him in the pine forest */
    Spot me;
    const int of_player = r == OSK_PLAYER_REF && ref_spot(qs, a->ref, &me);
    const Spot *at = of_player ? &me : &s;
    if (same_space(at->world, at->cell, pl.world, pl.cell) && dist2d(at->pos, pl.pos) <= rad) return 0;
    const int go = wait && input_spot(qs, a, wait, &s, &r, &rad);
    if (of_player && go && !same_space(me.world, me.cell, pl.world, pl.cell) && same_space(s.world, s.cell, pl.world, pl.cell)) return 0;
    if (!go && !ref_spot(qs, a->ref, &s)) return 0;
    memcpy(a->goal, s.pos, 12);
    a->goal_world = s.world;
    a->goal_cell = s.cell;
    a->radius = go && rad > 64.f ? (rad < 512.f ? rad : 512.f) : 64.f;
    return 1;
}

u32 osk_quest_greet_player_goal(OskQuestSys *qs, const u32 *quests, u32 nquests, f32 pos[3], u32 *world, u32 *cell, f32 *within) {
    for (u32 i = 0; qs && i < OSK_Q_AI_MAX; i++) {
        AiActor *a = &qs->ai[i];
        if (!a->ref || a->ref == OSK_PLAYER_REF || a->proc != OSK_AIPROC_FORCE_GREET || a->used) continue;
        int ours = !nquests;
        for (u32 k = 0; k < nquests && !ours; k++) ours = quests[k] == a->quest;
        const OskRecPkai *p = ours ? pkai_of(qs, a->pkg) : NULL;
        if (!p || a->leaf >= p->leaves.count) continue;
        const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
        const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
        for (u32 j = 0; j < lf->input_count; j++) {
            Spot s;
            u32 r;
            f32 rad;
            if (in[j].role != OSK_AIIN_ROLE_TRIGGER || !input_spot(qs, a, &in[j], &s, &r, &rad) || rad <= 0.f) continue;
            memcpy(pos, s.pos, 12);
            *world = s.world, *cell = s.cell, *within = rad;
            return a->ref;
        }
    }
    return 0;
}

#define PKDT_ONCE_PER_DAY 0x400u
#define PKDT_ALWAYS_SNEAK 0x20000u
#define TEAMMATE_DRAWS 2000.f /* fAIDistanceTeammateDrawWeapon */
/* Done today already, and not meant to be done twice (the dragon's flight to the Western Watchtower: after it he fights). */
static int done_today(const OskQuestSys *qs, u32 ref, u32 pkg) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->once); i++)
        if (qs->once[i].pkg == pkg && qs->once[i].ref == ref && qs->once[i].day == (s32)qs->game_days) return 1;
    return 0;
}
/* A package ends by a procedure that is marked for it (FNAM 1, "success completes package": 005deaf0 sets the package's end
 * only then); without one it goes on as it is until another takes over, and its end is never told. Who hangs in a web sits in
 * it, and was told free by it (Selveni thanked the player for a cut that nobody had made, and stayed). */
static int ends_itself(const OskQuestSys *qs, const OskRecPkai *p) {
    const OskRecPkaiLeaf *l = p ? leaves_of(qs, p) : NULL;
    for (u32 i = 0; p && i < p->leaves.count; i++)
        if (l[i].flags & OSK_AILEAF_F_SUCCESS_COMPLETES || l[i].proc == OSK_AIPROC_OTHER) return 1;
    return !p || !p->leaves.count;
}
static void package_done(OskQuestSys *qs, AiActor *a) {
    if (a->done) return;
    a->done = 1;
    a->done_pkg = a->pkg;
    { const AiProcAux *ax = ai_aux(qs, a); if (ax && ax->again == a->pkg) { a->kind = OSK_QAI_DIR_HOLD; return; } }
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!ends_itself(qs, p)) { a->kind = OSK_QAI_DIR_HOLD; return; }
    if (p && (p->pkdt_flags & PKDT_ONCE_PER_DAY)) {
        const u32 k = qs->once_at++ % OSK_ARRAY_COUNT(qs->once);
        qs->once[k].ref = a->ref, qs->once[k].pkg = a->pkg, qs->once[k].day = (s32)qs->game_days;
    }
    a->kind = OSK_QAI_DIR_HOLD;
    qs->ai_st.packages_completed++;
    pkg_fragment(qs, a, a->pkg, OSK_SCR_FK_END);
    send_pkg_event(qs, a, qs->n_onpackageend, a->pkg);
}

/* Selects a runnable leaf for a procedure tree, honoring TreeConditionalItem conditions, Stacked priority,
 * Sequence order, Simultaneous siblings, and Random sibling selection. */
static u32 select_runnable_leaf(OskQuestSys *qs, AiActor *a, const OskRecPkai *p, u32 start_idx) {
    if (!p || !p->leaves.count || start_idx >= p->leaves.count) return p ? p->leaves.count : 0u;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    for (u32 i = start_idx; i < p->leaves.count; i++) {
        if (l[i].branch == OSK_AIBR_RANDOM) {
            /* Collect contiguous runnable siblings at this depth in the Random branch and pick one deterministically. */
            u32 cands[16], nc = 0;
            u32 j = i;
            for (; j < p->leaves.count && l[j].branch == OSK_AIBR_RANDOM && l[j].depth == l[i].depth; j++) {
                if (leaf_runnable(qs, a, &l[j]) && nc < 16) cands[nc++] = j;
            }
            if (nc > 0) {
                AiProcAux *ax = ai_aux(qs, a);
                u32 pick_idx = ax ? (u32)(ai_aux_rng(ax) * (f32)nc) % nc : 0u;
                return cands[pick_idx];
            }
            i = j - 1u;
            continue;
        }
        if (!leaf_runnable(qs, a, &l[i])) continue;
        if (l[i].proc == OSK_AIPROC_GUARD && l[i].branch == OSK_AIBR_SIMULTANEOUS) {
            /* Guard has no end and no way of its own when something goes on beside it (Simultaneous{Guard, Patrol}): he does the
             * other. He used to stand guard for good: the road patrols, Paarthurnax over the Throat of the World (issue #18). */
            for (u32 j = i + 1u; j < p->leaves.count && l[j].depth >= l[i].depth; j++)
                if (l[j].proc != OSK_AIPROC_GUARD && leaf_runnable(qs, a, &l[j])) {
                    const u32 k = select_runnable_leaf(qs, a, p, j);
                    return k < p->leaves.count ? k : i;
                }
        }
        return i;
    }
    return p->leaves.count;
}
/* TravelBackAndForthAndGuard (Simultaneous{Guard, Sequence{Travel, Travel}}): to and fro for as long as it runs. The leaf it
 * starts again with, or 0. */
static u32 to_and_fro(const OskQuestSys *qs, const OskRecPkai *p) {
    const OskRecPkaiLeaf *l = p ? leaves_of(qs, p) : NULL;
    if (!p || p->leaves.count < 3 || l[0].proc != OSK_AIPROC_GUARD || l[0].branch != OSK_AIBR_SIMULTANEOUS) return 0;
    for (u32 i = 1; i < p->leaves.count; i++)
        if (l[i].proc != OSK_AIPROC_TRAVEL || l[i].branch != OSK_AIBR_SEQUENCE || (l[i].flags & OSK_AILEAF_F_SUCCESS_COMPLETES)) return 0;
    return 1;
}

/* Next runnable leaf after the current one in a sequence / simultaneous branch; 0 = none (package complete). */
static int next_leaf(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p) return 0;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const OskRecPkaiLeaf *cur = &l[a->leaf];
    if (cur->flags & OSK_AILEAF_F_SUCCESS_COMPLETES) return 0;
    const u32 use = find_used_by(qs, a, p, a->leaf);
    if (use < p->leaves.count) { a->leaf = (u8)use; leaf_begin(qs, a); return 1; }
    for (u32 i = a->leaf + 1u; i < p->leaves.count; i++) {
        /* a sequence also goes on into a branch of its own (Alduin: flies there, and then [fights, and waits]): the part of
         * the branch that fights. The others of such branches have no end of their own: the package ends before them. */
        u8 with = 0;
        if (cur->branch == OSK_AIBR_SEQUENCE && l[i].depth > cur->depth && l[i].proc == OSK_AIPROC_SHOUT) {
            const u8 at = a->leaf;
            a->leaf = (u8)i, fly_past(qs, a, p, &with), a->leaf = at; /* a dragon's shout on the wing */
        }
        const int into = cur->branch == OSK_AIBR_SEQUENCE && l[i].depth > cur->depth &&
                         (with || l[i].proc == OSK_AIPROC_USE_WEAPON || l[i].proc == OSK_AIPROC_USE_MAGIC);
        const int sim = cur->branch == OSK_AIBR_SIMULTANEOUS && l[i].branch == OSK_AIBR_SIMULTANEOUS &&
                        l[i].depth == cur->depth;
        if (l[i].branch != OSK_AIBR_SEQUENCE && !into && !sim) continue;
        if (!leaf_runnable(qs, a, &l[i])) continue;
        a->leaf = (u8)i;
        leaf_begin(qs, a);
        return 1;
    }
    return 0;
}

/* T-QUEST6: spell / shout -> the NPC_ it conjures (OskQuestTables.summ), 0 = none */
u32 osk_q_summon_npc(const OskQuestSys *qs, u32 form) {
    const u32 *s = (const u32 *)qs->t.summ;
    if (!s || !form) return 0;
    u32 lo = 0, hi = s[0];
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (s[1 + 2 * m] < form) lo = m + 1; else hi = m;
    }
    return lo < s[0] && s[1 + 2 * lo] == form ? s[2 + 2 * lo] : 0;
}
/* T-QUEST6: an actor casts `form` (spell or shout) at `target`: a Summon Creature effect places its NPC_ at the target
 * (or the caster) as a dynamic actor, one living summon per caster (Skyrim replaces the previous one). */
static const OskQuestSpellRow *spell_row(const OskQuestSys *qs, u32 form) {
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    const OskQuestSpellRow *r = x ? (const OskQuestSpellRow *)(x + 1) : NULL;
    u32 lo = 0, hi = x ? x->count : 0;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (r[m].form < form) lo = m + 1; else hi = m;
    }
    return x && lo < x->count && r[lo].form == form ? &r[lo] : NULL;
}
/* 'SPEL' / 'SHOU' when the spell index lists the form, 'MGEF' for an effect of a listed spell, else 0 */
u32 osk_q_magic_form_type(const OskQuestSys *qs, u32 form) {
    const OskQuestSpellRow *r = spell_row(qs, form);
    if (r) return (r->flags & OSK_QSPELL_SHOUT) ? OSK_FOURCC('S', 'H', 'O', 'U') : OSK_FOURCC('S', 'P', 'E', 'L');
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    if (!x || !form) return 0;
    const u32 *fx = (const u32 *)((const OskQuestSpellRow *)(x + 1) + x->count);
    for (u32 i = 0; i < x->fx_count + x->ward_count; i++) if (fx[i] == form) return OSK_FOURCC('M', 'G', 'E', 'F');
    return 0;
}
u32 osk_q_spell_flags(const OskQuestSys *qs, u32 spell) {
    const OskQuestSpellRow *r = spell_row(qs, spell);
    return r ? r->flags : 0;
}
int osk_quest_ward_up(const OskQuestSys *qs, u32 actor) {
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    if (!x || !x->ward_count) return 0;
    const u32 *w = (const u32 *)((const OskQuestSpellRow *)(x + 1) + x->count) + x->fx_count;
    for (u32 i = 0; i < OSK_Q_FX_RECENT; i++) {
        if (qs->fx_recent[i].target != actor || qs->fx_recent[i].until < qs->fx_clock) continue;
        for (u32 k = 0; k < x->ward_count; k++) if (w[k] == qs->fx_recent[i].mgef) return 1;
    }
    return 0;
}
void osk_quest_magic_script_cast(OskQuestSys *qs, u32 ref, u32 spell) {
    if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_COMBAT_SPELL, ref, spell, ref, NULL, 0, NULL);
    osk_q_spell_lands(qs, ref, spell, ref);
}
/* T-QUEST8: what the spell does at its target, for the scripts. */
const OskQuestSpellRow *osk_q_spell_row(OskQuestSys *qs, u32 spell) { return spell_row(qs, spell); }
void osk_q_spell_lands(OskQuestSys *qs, u32 caster, u32 spell, u32 target) {
    const OskQuestSpellRow *r = spell_row(qs, spell);
    if (!r) return;
    if (r->delivery == OSK_DELIVERY_SELF) target = caster;
    if (!target) return;
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    const u32 *fx = (const u32 *)((const OskQuestSpellRow *)(x + 1) + x->count) + r->first;
    const int hit = target != caster && (r->flags & OSK_QSPELL_HITS);
    if (getenv("OSK_QUEST_TRACE"))
        OSK_LOGI("TRACE %08X casts %08X at %08X (%u effects%s%s)", (unsigned)caster, (unsigned)spell, (unsigned)target, (unsigned)r->n,
                 hit ? ", hit" : "", hit && osk_quest_ward_up(qs, target) ? " on a ward" : "");
    if (hit && osk_quest_ward_up(qs, target)) {
        /* OnWardHit(akCaster, akSpell, aiStatus): 1 absorbed */
        OskScriptValue a[3];
        memset(a, 0, sizeof a);
        a[0] = osk_script_obj(caster, 0);
        a[1] = osk_script_obj(spell, 0);
        a[2].type = OSK_SCR_T_INT;
        a[2].v.i = 1;
        osk_q_ref_event(qs, target, osk_script_name(qs->vm, "onwardhit"), a, 3);
        osk_quest_actor_hit(qs, target, caster, spell); /* (and OnHit: the student's lesson counts those that come while the ward is up) */
        return;
    }
    u32 e[4 * 16];
    const u32 n = osk_q_magic_list(qs, spell, e);
    for (u32 i = 0; i < r->n; i++) { /* each for as long as the spell says (whom Soul Tear raises fell to ashes after ten seconds of sixty) */
        u32 k = 0;
        f32 mag = 0.f;
        while (k < n && e[4 * k] != fx[i]) k++;
        if (k < n) memcpy(&mag, &e[4 * k + 1], 4);
        osk_quest_magic_effect_applied_ex(qs, target, caster, fx[i], k < n ? (f32)e[4 * k + 3] : 0.f, mag);
    }
    if (hit) osk_quest_actor_hit(qs, target, caster, spell);
}
static void summon_gone(OskQuestSys *qs, u32 slot) { /* out of the world */
    const u32 ref = qs->summons[slot].ref;
    RefState *rs = ref ? osk_q_ref(qs, ref, 0) : NULL;
    qs->summons[slot].ref = 0;
    if (rs) rs->flags |= RS_DELETED, osk_q_bump_enable_ref(qs, ref);
    if (ref) osk_q_kv_remove(qs, KV_COMMANDER, ref, 0);
}
u32 osk_quest_summoned(const OskQuestSys *qs, u32 i, u32 *form) {
    if (!qs || i >= OSK_Q_SUMMONS) return 0;
    const u32 ref = qs->summons[i].ref;
    *form = ref && qs->summon_by[i].ref == ref ? qs->summon_by[i].form : 0;
    return ref;
}
void osk_quest_summon_over(OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; qs && ref && i < OSK_Q_SUMMONS; i++)
        if (qs->summons[i].ref == ref) summon_gone(qs, i);
}
u32 osk_quest_actor_cast(OskQuestSys *qs, u32 caster, u32 form, u32 target) {
    osk_quest_spell_cast(qs, caster, form);
    osk_q_spell_lands(qs, caster, form, target);
    u32 npc = osk_q_summon_npc(qs, form);
    if (!npc) return 0;
    u32 slot = OSK_Q_SUMMONS;
    for (u32 i = 0; i < OSK_Q_SUMMONS; i++)
        if (qs->summons[i].caster == caster) { slot = i; break; }
    if (slot < OSK_Q_SUMMONS) {
        const u32 old = qs->summons[slot].ref;
        if (old && !osk_q_ref_dead(qs, old) && !osk_quest_ref_disabled(qs, old)) return 0; /* still there */
        summon_gone(qs, slot);
    } else {
        slot = qs->summon_rr++ % OSK_Q_SUMMONS;
        summon_gone(qs, slot);
    }
    u32 f = osk_q_place(qs, npc, target ? target : caster);
    qs->summons[slot].caster = caster;
    qs->summons[slot].ref = f;
    qs->summon_by[slot].ref = f, qs->summon_by[slot].form = form;
    osk_quest_set_commander(qs, f, caster);
    qs->ai_st.summons++;
    if (f) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, f, 0); /* the base's scripts (phantom form) */
    if (getenv("OSK_QUEST_TRACE"))
        OSK_LOGI("TRACE %08X casts %08X: conjures %08X (base %08X) at %08X", (unsigned)caster, (unsigned)form, (unsigned)f, (unsigned)npc,
                 (unsigned)(target ? target : caster));
    return f;
}
u32 osk_quest_spawn(OskQuestSys *qs, u32 base, const f32 pos[3], f32 heading, u32 commander) {
    const u32 f = qs && base ? osk_q_place(qs, base, OSK_PLAYER_REF) : 0;
    RefState *r = f ? osk_q_ref(qs, f, 0) : NULL;
    if (!r) return 0;
    if (pos && fabsf(pos[0]) + fabsf(pos[1]) + fabsf(pos[2]) > 1.f) memcpy(r->pos, pos, sizeof r->pos);
    r->rot[0] = r->rot[1] = 0.f, r->rot[2] = heading;
    if (commander && osk_rec_find(qs->t.npc, base)) osk_quest_set_commander(qs, f, commander);
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, f, 0);
    return f;
}
u32 osk_quest_dynamic_base(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    return r && (r->flags & RS_DYNAMIC) ? r->base : 0;
}
u32 osk_quest_dynamic_actors_near(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell, f32 range, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < qs->ref_cap && n < cap; i++) {
        REFS_AHEAD(qs, i);
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & RS_DYNAMIC) || (r->flags & (RS_DEAD | RS_DELETED)) || !r->base) continue;
        /* (here first: a look into the game's tables costs 5 us on the Vita, and a built house has a thousand rows) */
        if (cell ? r->cell != cell : (r->cell || r->world != world)) continue;
        f32 dx = r->pos[0] - pos[0], dy = r->pos[1] - pos[1], dz = r->pos[2] - pos[2];
        if (dx * dx + dy * dy + dz * dz > range * range) continue;
        if (osk_q_fdir(qs, r->base) == OSK_FOURCC('N', 'P', 'C', '_') && !osk_quest_ref_disabled(qs, r->form)) out[n++] = r->form;
    }
    return n;
}
/* Its cell, where it was placed, is among the loaded ones: engine/world has it. */
static int home_loaded(const OskQuestSys *qs, u32 ref) {
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (!l || (l->flags & OSK_REFL_ACTOR)) return 1; /* (nobody knows, or not a thing) */
    if (l->cell || qs->player_cell) return l->cell == qs->player_cell;
    const s32 r = (s32)qs->cfg.detail_radius, dx = (s32)floorf(l->pos[0] / 4096.f) - (s32)floorf(qs->player_pos[0] / 4096.f);
    const s32 dy = (s32)floorf(l->pos[1] / 4096.f) - (s32)floorf(qs->player_pos[1] / 4096.f);
    return l->world == qs->player_world && dx >= -r && dx <= r && dy >= -r && dy <= r;
}
int osk_quest_ref_elsewhere(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    const OskRecRefLoc *l = r && (r->flags & (RS_MOVED | RS_DYNAMIC)) == RS_MOVED ? osk_q_refl(qs, ref) : NULL;
    return l && !(l->flags & OSK_REFL_ACTOR) && (l->cell != r->cell || (!l->cell && l->world != r->world));
}
int osk_quest_dynamic_thing(const OskQuestSys *qs, u32 ref, u32 world, u32 cell, OskQuestThing *out) {
    OskQuestSys *q = (OskQuestSys *)qs;
    const RefState *r = qs ? osk_q_ref(q, ref, 0) : NULL;
    if (!r || ref == OSK_PLAYER_REF || !(r->flags & (RS_DYNAMIC | RS_MOVED)) || (r->flags & RS_DELETED) || (cell ? r->cell != cell : (r->cell || r->world != world))) return 0;
    if (osk_quest_ref_disabled(qs, ref) || osk_q_ref_container(q, ref) || osk_q_destroyed(qs, ref)) return 0;
    if (!(r->flags & RS_DYNAMIC) && home_loaded(qs, ref)) return 0;
    out->ref = ref, out->base = r->flags & RS_DYNAMIC ? r->base : osk_q_ref_base(q, ref);
    if (!out->base) return 0;
    memcpy(out->pos, r->pos, 12), memcpy(out->rot, r->rot, 12);
    out->scale = osk_quest_ref_scale(qs, ref);
    out->hung = osk_q_x(q, ref, OSK_QX_HUNG);
    return 1;
}
u32 osk_quest_dynamic_things(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell, f32 range, u32 *at, OskQuestThing *out, u32 cap) {
    u32 n = 0;
    const u32 first = qs && at && *at < qs->ref_cap ? *at : 0, last = !qs ? 0 : at && qs->ref_cap - first > qs->ref_cap / 16u ? first + qs->ref_cap / 16u : qs->ref_cap; /* (a step begun before the table grew does not end at its end) */
    if (at) *at = last;
    for (u32 i = first; i < last && n < cap; i++) {
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & (RS_DYNAMIC | RS_MOVED)) || (r->flags & RS_DELETED)) continue;
        const f32 d[3] = {r->pos[0] - pos[0], r->pos[1] - pos[1], r->pos[2] - pos[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > range * range) continue;
        if (cell ? r->cell != cell : (r->cell || r->world != world)) continue;
        const u32 kind = r->base ? osk_q_fdir(qs, r->base) : 0;
        if (kind == OSK_FOURCC('N', 'P', 'C', '_') || kind == OSK_FOURCC('E', 'X', 'P', 'L') || kind == OSK_FOURCC('H', 'A', 'Z', 'D')) continue;
        n += (u32)osk_quest_dynamic_thing(qs, r->form, world, cell, &out[n]);
    }
    return n;
}
/* The first of their own spells that is thrown at somebody: what a package means by "a spell" (an object type, no form). */
static u32 own_attack_spell(OskQuestSys *qs, u32 actor) {
    const OskRecNpc *n = qs->t.npc ? osk_q_actor_npc_part(qs, actor, OSK_TPL_SPELL_LIST) : NULL;
    const u32 *sp = n ? osk_q_list(qs->t.npc, n->spells, 1) : NULL;
    for (u32 i = 0; sp && i < n->spells.count; i++) {
        const OskQuestSpellRow *r = spell_row(qs, sp[i]);
        if (r && (r->flags & OSK_QSPELL_HITS) && r->delivery != OSK_DELIVERY_SELF) return sp[i];
    }
    return 0;
}
/* How often a UseMagic package has it cast: its first number where that is a handful (the student of the wards five times,
 * J'zargo at practice three). Once for the rest: Ancano's thousand at the Eye are one long spell. */
static u32 casts_of(const OskQuestSys *qs, const AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || a->proc != OSK_AIPROC_USE_MAGIC || a->leaf >= p->leaves.count) return 1;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    for (u32 i = 0; i < lf->input_count; i++) if (in[i].kind == OSK_AIIN_INT) return in[i].a > 1u && in[i].a <= 20u ? in[i].a : 1u;
    return 1;
}
#define CAST_EVERY 3.f /* s from one of those to the next */
/* UseWeapon, in the order the procedure has them: where, kind of weapon, at whom; "Always Hit?", "Never End?", "Pause between
 * Barrages?", "Crouch to Reload?", "Do No Damage?", "Hold when Blocked?"; the shortest and longest pause; "End after this many
 * Barrages", the fewest and the most attacks in one; "Max Time spent Attacking"; "Allow Combat Start on hit?", "Aim Only, Don't
 * Fire?", "Always Power Attack?" */
enum { USE_ALWAYS_HITS, USE_NEVER_ENDS, USE_PAUSES, USE_CROUCHES, USE_NO_DAMAGE, USE_HOLDS, USE_FIGHTS, USE_AIMS };
enum { USE_ROUNDS, USE_LEAST, USE_MOST };
/* A sandbox's switches in the order its procedure has them (TESV.exe 0x5d0c10 asks them): eating, sleeping, conversation, idle
 * markers, sitting, wandering, "preferred path only", special furniture. A smith at his forge may not wander: he goes from one
 * piece of his work to the next. */
u32 osk_quest_package_may(void *user, u32 pkg) {
    static const u8 bit[8] = {OSK_QMAY_EAT, OSK_QMAY_SLEEP, OSK_QMAY_TALK, OSK_QMAY_MARKERS, OSK_QMAY_SIT, OSK_QMAY_WANDER, 0, OSK_QMAY_SPECIAL};
    const OskQuestSys *qs = (const OskQuestSys *)user;
    const OskRecPkai *p = qs ? pkai_of(qs, pkg) : NULL;
    for (u32 l = 0; p && l < p->leaves.count; l++) {
        const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[l];
        if (lf->proc != OSK_AIPROC_SANDBOX) continue;
        const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
        u32 may = 0, n = 0;
        for (u32 i = 0; i < lf->input_count; i++) if (in[i].kind == OSK_AIIN_BOOL && n < 8u) may |= in[i].a ? bit[n] : 0u, n++;
        return n == 8u ? may : OSK_QMAY_ALL;
    }
    return OSK_QMAY_ALL;
}
#define USE_LONGEST 30.f /* he does not get at it */
#define USE_THERE 160.f  /* at the place he does it from */
static u32 use_input(const OskQuestSys *qs, const AiActor *a, u32 kind, u32 which, u32 none) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    const OskRecPkaiLeaf *lf = p && a->leaf < p->leaves.count ? &leaves_of(qs, p)[a->leaf] : NULL;
    const OskRecPkaiInput *in = lf ? inputs_of(qs, p) + lf->input_first : NULL;
    for (u32 i = 0, n = 0; lf && i < lf->input_count; i++) if (in[i].kind == kind && n++ == which) return in[i].a;
    return none;
}
static void use_says(const OskQuestSys *qs, const AiActor *a, OskQuestAiDirective *d) {
    static const u8 k_how[][2] = {{USE_ALWAYS_HITS, OSK_QAI_FIRE_ALWAYS_HITS}, {USE_NO_DAMAGE, OSK_QAI_FIRE_NO_DAMAGE}, {USE_FIGHTS, OSK_QAI_FIRE_FIGHT}, {USE_AIMS, OSK_QAI_FIRE_AIM}};
    d->fires_at = a->done && !a->flies ? 0 : a->target;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_how); i++) if (use_input(qs, a, OSK_AIIN_BOOL, k_how[i][0], 0)) d->fires_how |= k_how[i][1];
    if (use_input(qs, a, OSK_AIIN_BOOL, USE_PAUSES, 0))
        for (u32 i = 0; i < 2u; i++) {
            const u32 n = use_input(qs, a, OSK_AIIN_INT, USE_LEAST + i, 1), s = use_input(qs, a, OSK_AIIN_FLOAT, i, 0);
            d->fires_n[i] = n ? n : 1u;
            memcpy(&d->fires_rest[i], &s, 4);
        }
}
void osk_quest_ai_struck(OskQuestSys *qs, u32 ref) {
    AiActor *a = qs ? ai_find(qs, ref) : NULL;
    if (a && a->pkg && !a->done && a->proc == OSK_AIPROC_USE_WEAPON && a->strikes < 255u) a->strikes++;
}
static void ai_cast(OskQuestSys *qs, AiActor *a, u32 leaf) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!p || leaf >= p->leaves.count) return;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    u32 form = 0, target = 0, aim = 0;
    for (u32 i = 0; i < lf->input_count; i++) {
        if (in[i].kind != OSK_AIIN_SINGLE_REF && in[i].kind != OSK_AIIN_TARGET_SELECTOR) continue;
        u32 r = 0;
        if (in[i].sub == OSK_AITGT_OBJECT_ID && !form) form = in[i].a; /* the spell / shout to use */
        else if (in[i].sub == OSK_AITGT_REF) r = in[i].a;
        else if (in[i].sub == OSK_AITGT_ALIAS) r = alias_target(qs, a, in[i].a);
        else if (in[i].sub == OSK_AITGT_LINKED_REF) r = linked_ref(qs, a->ref, in[i].a);
        else if (in[i].sub == OSK_AITGT_SELF && !target) target = a->ref;
        if (r && !target) target = r;
        if (r && !aim) aim = r;
        if (in[i].sub == OSK_AITGT_OBJECT_TYPE && lf->proc == OSK_AIPROC_USE_MAGIC && !form) form = own_attack_spell(qs, a->ref);
    }
    if (form) osk_quest_actor_cast(qs, a->ref, form, target);
    /* issue #4: where it shouts. The dragons' perched-shout packages (dunCGAlduinPerchShoutTemplate) give "nearSelf"
     * (Self) before "ShoutTarget": Helgen's tower shouts are aimed at MQ101AlduinTowerAttackTargetREF in the yard and scene
     * C's fire at dunCGAlduinCShoutTarget01REF in the street; Self for both means straight ahead (the tower hole). */
    if (lf->proc == OSK_AIPROC_SHOUT || form) a->act = OSK_QAI_ACT_SHOUT, a->act_n++, a->act_form = form, a->act_at = aim;
}

/* T-QUEST8: a follower (Follow procedure). Near its leader it walks behind it; when the leader goes through a door or
 * travels fast, a follower that was with it (or a teammate of the player) is there too a moment later. The game walks
 * the live ones (directive). a->used: it has been with the leader; a->t: seconds since then. */
#define FOLLOW_WITH 4096.f
static void follow_step(OskQuestSys *qs, AiActor *a, f32 dt) {
    Spot me, to;
    if (!a->target || !ref_spot(qs, a->ref, &me) || !ref_spot(qs, a->target, &to)) return;
    const int same = same_space(me.world, me.cell, to.world, to.cell);
    const f32 d = same ? dist2d(me.pos, to.pos) : 0.f;
    if (same && d <= FOLLOW_WITH) {
        a->used = 1;
        a->t = 0.f;
        memcpy(a->goal, to.pos, 12);
        a->goal_world = to.world;
        a->goal_cell = to.cell;
        const OskRecPkai *p = pkai_of(qs, a->pkg);
        a->speed = d > (a->speed == 2 ? 320.f : 640.f) ? 2 : goes_at(p); /* runs to catch up, and until he is close again (0x6fdc30) */
        /* TESV.exe 0x005C62A0, 0x005C7930: off once they are farther than Max Radius, and on until within Min Radius (128 and
         * 256 where the package names none). With one distance for both he set off and stopped at every step of theirs. */
        f32 lo = 128.f, hi = 256.f;
        if (p && a->leaf < p->leaves.count) {
            const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
            const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
            for (u32 i = 0, nf = 0; i < lf->input_count && nf < 2u; i++)
                if (in[i].kind == OSK_AIIN_FLOAT) memcpy(nf++ ? &hi : &lo, &in[i].a, 4);
        }
        if (hi < lo) { const f32 t = lo; lo = hi, hi = t; }
        if (hi < lo + 64.f) hi = lo + 64.f; /* (the game's template "Follow" hands Min Radius on for both; there he falls in with their pace, here he waits a step) */
        AiProcAux *ax = ai_aux(qs, a);
        const int on = ax && ax->fol_on;
        if (d > (on ? lo : hi)) move_step(qs, a, dt, lo);
        else a->moving = 0;
        if (ax) ax->fol_on = (u8)(d > (on ? lo : hi));
        return;
    }
    a->moving = 0;
    if (!a->used && a->target == OSK_PLAYER_REF) {
        const u32 *k = osk_q_kv(qs, KV_TEAMMATE, a->ref, 0, 0);
        a->used = k && *k;
    }
    if (!a->used) { /* never with its leader (the package came on once he had gone, or a save was loaded): it goes after
                     * him, as the game's follower does, running, through the doors between (MQ203: Esbern, told to follow
                     * the player to Sky Haven while he was out of the inn, stood in it; the puzzle scene waited at
                     * Karthspire's seal for him and the run stood there 600 s) */
        memcpy(a->goal, to.pos, 12);
        a->goal_world = to.world;
        a->goal_cell = to.cell;
        a->speed = 2;
        move_step(qs, a, dt, FOLLOW_WITH * 0.5f);
        return;
    }
    if (a->t < 1.5f) return;
    a->t = 0.f;
    if (qs->wf.beside) (void)qs->wf.beside(qs->wf.user, to.pos, 0, to.world, to.cell); /* (else where the leader is: a fixed step to the side was in a wall, or the rock) */
    set_logical(qs, a->ref, to.pos, to.world, to.cell);
    qs->ai_st.door_hops++;
}
/* Who goes with the player is through the door with him, in the same moment: a script at the other side looks at once who has
 * come out (Darkwater Pass's Derkeethus; a second and a half later he had other orders, and went back into his pit). */
void osk_q_ai_player_left(OskQuestSys *qs, u32 world, u32 cell) {
    u32 n = 0;
    memset(qs->beside, 0, sizeof qs->beside);
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        AiActor *a = &qs->ai[i];
        Spot me;
        if (!a->ref || a->proc != OSK_AIPROC_FOLLOW || a->target != OSK_PLAYER_REF || !a->used || ref_dead(qs, a->ref) || !ref_spot(qs, a->ref, &me) || !same_space(me.world, me.cell, world, cell)) continue;
        osk_quest_put_ref(qs, a->ref, qs->player_pos, 0.f, qs->player_world, qs->player_cell); /* (he still stands at the old place: it is not to be written over the new one) */
        a->moving = 0, a->t = 0.f;
        qs->ai_st.door_hops++;
        if (n < OSK_ARRAY_COUNT(qs->beside)) qs->beside[n].ref = a->ref, qs->beside[n++].t = 5.f;
    }
}
/* They stand where the player came out until the floor there is known (a few frames, under the loading screen); then each has a
 * place of his own beside him. A fixed step to the south-west, as it was, ended in a wall or in the rock at every third door
 * (issue #202: Thorald at Northwatch Keep). */
static void beside_step(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0, nth = 0; i < OSK_ARRAY_COUNT(qs->beside); i++) {
        const u32 ref = qs->beside[i].ref;
        Spot me;
        if (!ref) continue;
        f32 at[3];
        memcpy(at, qs->player_pos, 12);
        const int here = qs->wf.beside && !ref_dead(qs, ref) && ref_spot(qs, ref, &me) && same_space(me.world, me.cell, qs->player_world, qs->player_cell) && dist2d(me.pos, at) < 200.f;
        const int found = here ? qs->wf.beside(qs->wf.user, at, nth, me.world, me.cell) : 0;
        if (here && found < 1 && (found < 0 || (qs->beside[i].t -= dt) > 0.f)) continue; /* (as long as it takes to load does not count) */
        if (here && found > 0) {
            nth++;
            osk_quest_put_ref(qs, ref, at, atan2f(qs->player_pos[0] - at[0], qs->player_pos[1] - at[1]), me.world, me.cell);
            OSK_LOGI("quest ai: %08x comes with the player to (%.0f %.0f %.0f)", (unsigned)ref, (double)at[0], (double)at[1], (double)at[2]);
        }
        qs->beside[i].ref = 0;
    }
}

/* Lock Doors / Unlock Doors: the doors at the package's location that have a lock, either side of them. Indoors that is the
 * cell, as the location is where they sleep or work [ASSUMED], outside its radius. A door without a lock stays as it is. */
static void ai_doors(OskQuestSys *qs, const AiActor *a, int lock) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    if (!qs->t.door || !p || a->leaf >= p->leaves.count || (!a->goal_cell && !a->goal_world)) return;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    f32 radius = 0.f;
    for (u32 i = 0; i < lf->input_count; i++) {
        if (in[i].role) continue;
        if (in[i].kind == OSK_AIIN_BOOL && !in[i].a) return; /* "Lock Doors?" no */
        if (in[i].kind == OSK_AIIN_LOCATION) radius = (f32)in[i].b;
    }
    const OskRecTableHeader *h = th(qs->t.door);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        const OskRecDoor *d = &rows[i];
        if (a->goal_cell ? d->cell != a->goal_cell : d->cell || d->world != a->goal_world || dist2d(d->pos, a->goal) > radius) continue;
        if (!d->cell != !d->dest_cell && osk_q_door_hours(qs, keys[i]) >= 0) continue; /* kept by its owners' hours */
        const OskRecDoor *o = d->dest_door ? (const OskRecDoor *)osk_rec_find(qs->t.door, d->dest_door) : NULL;
        if ((d->flags & 0x100u) && osk_q_ref_is_locked(qs, keys[i]) != lock) osk_quest_ref_set_locked(qs, keys[i], lock);
        if (o && (o->flags & 0x100u) && osk_q_ref_is_locked(qs, d->dest_door) != lock) osk_quest_ref_set_locked(qs, d->dest_door, lock);
    }
}

/* The shout of a fly-past: once it has turned to what it shouts at (3 s at the latest, or the way would be over). */
static void fly_past_shout(OskQuestSys *qs, AiActor *a) {
    const u32 leaf = a->with - 1u;
    a->with = 0;
    ai_cast(qs, a, leaf);
}
static int fly_past_faces(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = pkai_of(qs, a->pkg);
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->with - 1u];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    Spot me, at;
    f32 rad;
    u32 r;
    if (!ref_spot(qs, a->ref, &me)) return 1;
    for (u32 i = 0; i < lf->input_count; i++) {
        if (in[i].kind != OSK_AIIN_SINGLE_REF || !input_spot(qs, a, &in[i], &at, &r, &rad) || !r || r == a->ref) continue;
        const f32 x = at.pos[0] - me.pos[0], y = at.pos[1] - me.pos[1], l = sqrtf(x * x + y * y), v = hypotf(a->fly_v[0], a->fly_v[1]);
        return l < 1.f || v < 1.f || (x * a->fly_v[0] + y * a->fly_v[1]) > 0.8f * l * v;
    }
    return 1;
}
#define ESCORT_HYSTERESIS 50.f  /* fAIEscortHysteresisWidth (TESV.exe 0x0071B7A0) */
#define ESCORT_START_STOP_S 1.f /* fAIEscortStartStopDelayTime (0x005BF8A0) */
static void leaf_step(OskQuestSys *qs, AiActor *a, f32 dt) {
    a->walking = 0;
    if (a->fly || a->flies == 2) fly_trace(qs, a, dt);
    a->fly_stepped = 0;
    a->fly_world = 0;
    if (a->on_dragon) { /* wherever that takes him */
        Spot m;
        a->moving = 0;
        if (ref_spot(qs, a->mount, &m)) set_logical(qs, a->ref, m.pos, m.world, m.cell);
        return;
    }
    if (!a->pkg || a->done) { if (a->pkg) fly_on(qs, a, dt); return; }
    /* Issue #33: pause AI package movement while the player is actively talking to this actor
     * so they never walk away or transition through a load door mid-conversation. */
    if (qs->talking && a->ref == qs->talking) {
        if (a->fly == OSK_QAI_FLY_LANDS || a->fly == OSK_QAI_FLY_LEAVES) fly_on(qs, a, dt); /* one that speaks as it comes down does not stop in the air */
        return;
    }
    a->t += dt;
    /* T-QUEST8: after the wind-up: the package's begin fragment has run by then */
    if ((a->proc == OSK_AIPROC_SHOUT || a->proc == OSK_AIPROC_USE_MAGIC) && a->used < casts_of(qs, a) && a->t >= 0.5f + CAST_EVERY * (f32)a->used) { a->used++; ai_cast(qs, a, a->leaf); }
    if (a->proc == OSK_AIPROC_SHOUT && a->perch && (a->fly == OSK_QAI_FLY_FREE || a->fly == OSK_QAI_FLY_LANDS) && ai_flies(qs, a)) {
        a->t = 0.f; /* Simultaneous{Shout, Sit}: down on its perch first */
        move_step(qs, a, dt, a->radius);
        return;
    }
    if (a->with && a->fly == OSK_QAI_FLY_FREE && (a->t > 3.f || fly_past_faces(qs, a))) fly_past_shout(qs, a);
    int fin = 0;
    if (qs->skipped_t > 0.f) arrives_unseen(qs, a);
    switch (a->proc) {
    case OSK_AIPROC_TRAVEL: case OSK_AIPROC_FOLLOW_TO: case OSK_AIPROC_FIND:
        if (qs->skipped_t > 0.f && a->proc == OSK_AIPROC_TRAVEL && arrives_now(qs, a)) { fin = 1; break; }
        if (qs->loading && a->proc == OSK_AIPROC_TRAVEL && a->kind == OSK_QAI_DIR_GOTO && a->goal_cell) { /* (indoors: caught between two floors as the player comes in) */
            AiProcAux *ax = ai_aux(qs, a);
            if (ax) settle_at(qs, a, ax, a->goal, a->radius, -1, a->goal_world, a->goal_cell, dt);
        }
        fin = a->kind != OSK_QAI_DIR_GOTO || move_step(qs, a, dt, a->radius);
        break;
    case OSK_AIPROC_ESCORT: {
        /* waits for the escorted one to keep up ("Distance to Wait for Follower(s)"); one that went ahead, nearer to
         * where they go, is not behind: the escort walks on, and runs past "Run If Behind Distance" */
        Spot me, them;
        int near = 1;
        AiProcAux *ax = ai_aux(qs, a);
        const int waits = ax && ax->esc_waits;
        const OskRecPkai *p = pkai_of(qs, a->pkg);
        f32 wait = 512.f, behind = 250.f;
        if (p && a->leaf < p->leaves.count) {
            const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
            const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
            int nf = 0;
            for (u32 i = 0; i < lf->input_count; i++) {
                if (in[i].kind != OSK_AIIN_FLOAT) continue;
                f32 v;
                memcpy(&v, &in[i].a, 4);
                if (nf == 0 && v > 0.f) wait = v;
                if (nf == 3 && v > 0.f) behind = v;
                nf++;
            }
        }
        if (!waits) wait += ESCORT_HYSTERESIS; /* one on his way lets them fall this much farther behind */
        if (a->target && ref_spot(qs, a->ref, &me) && ref_spot(qs, a->target, &them)) {
            f32 d = dist2d(me.pos, them.pos);
            const int same = same_space(me.world, me.cell, them.world, them.cell);
            const int dest_same = same_space(me.world, me.cell, a->goal_world, a->goal_cell);
            const int them_at_dest = !same && same_space(them.world, them.cell, a->goal_world, a->goal_cell);
            if (them_at_dest) {
                /* Escorted player already went through the door into the destination cell (e.g. Helgen Keep):
                 * keep moving at run speed through the door instead of freezing outside! */
                near = 1;
                a->speed = 2;
            } else if (same && dest_same && (!me.world || d < 4000.f)) {
                /* Who is nearer the end of the way, as in the original (0x71b7a0, which measures both ways): not behind, and not waited
                 * for, is who is nearer to it than the leader, or not at his back (round the corner of a building, past the place
                 * itself), or ahead on his path. On a long way outside that end is the next place on it: the road to Riverwood goes
                 * off to the west first. The leader runs, whatever pace his package has, once he is farther from it than they are by
                 * more than "Run if Behind Distance" (0x5bf8a0), and walks when they fall back beyond two thirds of the distance he
                 * waits at. */
                const int leg = a->walking && a->leg && same_space(me.world, me.cell, a->walk_world, a->walk_cell);
                const f32 *const end = leg ? a->walk : a->goal;
                const f32 gx = end[0] - me.pos[0], gy = end[1] - me.pos[1];
                const f32 glen = sqrtf(gx * gx + gy * gy), theirs = dist2d(them.pos, end);
                const f32 vx = them.pos[0] - me.pos[0], vy = them.pos[1] - me.pos[1];
                int ahead = theirs < glen + (leg ? 0.f : 256.f);
                if (!ahead && glen > 1.f && d > 1.f && (vx * gx + vy * gy) > -0.25f * d * glen) ahead = 1;
                if (!ahead && !a->walking && a->iwp < a->nwp) { /* (on his feet he has no such points: those of an earlier walk are left) */
                    const f32 wx = a->wp[a->iwp][0] - me.pos[0], wy = a->wp[a->iwp][1] - me.pos[1];
                    if (vx * wx + vy * wy > 0.f) ahead = 1;
                }
                near = ahead || d < wait;
                a->speed = glen > theirs + behind ? 2 : !ahead && d > wait * (2.f / 3.f) ? 0 : goes_at(p);
            } else {
                near = same && d < wait;
                a->speed = goes_at(p);
            }
        }
        if (ax && dt > 0.f) { /* it is decided once a second and holds until then: he set off and stopped again several times a second */
            if ((ax->esc_t -= dt) <= 0.f) ax->esc_t = ESCORT_START_STOP_S, ax->esc_waits = (u8)!near;
            near = !ax->esc_waits;
        }
        if (near || a->t < 0.5f) fin = a->kind != OSK_QAI_DIR_GOTO || move_step(qs, a, dt, a->radius);
        if (!near) a->moving = 0;
        break;
    }
    case OSK_AIPROC_FOLLOW:
        follow_step(qs, a, dt);
        break;
    case OSK_AIPROC_PATROL:
        if (a->kind != OSK_QAI_DIR_GOTO) { fin = 1; break; }
        if (move_step(qs, a, dt, a->radius)) {
            u32 next = a->node ? linked_ref(qs, a->node, 0) : 0;
            const int repeats = patrol_says(qs, a, PATROL_REPEATS); /* round and round (Vald in Mercer's yard stood still after one) */
            Spot s;
            if (!next || next == a->node || !ref_spot(qs, next, &s)) {
                next = repeats ? patrol_start(qs, a, &s) : 0; /* at its end: from the start again */
                if (!next || next == a->node) { round_over(qs, a->ref); fin = 1; break; }
            }
            a->node = next;
            memcpy(a->goal, s.pos, 12);
            a->goal_world = s.world;
            a->goal_cell = s.cell;
            if (next == a->target && !repeats) fin = 1; /* loop closed */
            if (fin) round_over(qs, a->ref);
            else round_at(qs, a);
            if (!a->target) a->target = a->node;
        }
        break;
    case OSK_AIPROC_SIT: case OSK_AIPROC_SLEEP: case OSK_AIPROC_EAT: case OSK_AIPROC_USE_IDLE_MARKER:
        if (a->kind == OSK_QAI_DIR_USE && !move_step(qs, a, dt, a->radius)) break;
        {   /* seated / at the marker: an idle marker completes after its idle time, furniture once in use */
            const OskRecAiRef *ar = a->target && qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, a->target) : NULL;
            const int hole_wall = a->target && perch_kind(qs, a->target) == OSK_QAI_PERCH_HOLE;
            const int already_perched = ai_flies(qs, a) && a->fly == OSK_QAI_FLY_SITS && a->fly_perch == a->target;
            f32 need = a->proc == OSK_AIPROC_USE_IDLE_MARKER ? (ar && ar->param > 0 ? ar->param : 5.f)
                     : already_perched ? 0.f : 1.5f;
            if (a->moving) { a->moving = 0; a->t = 0; }
            /* getting into furniture activates it (chopping block, beds, levers used as markers...) EXCEPT a dragon
             * tower-hole wall (OSK_DOORF_WALL), which must stay intact until PerchTowerAttackSmashBite fires 'Open'! */
            if (!a->used && a->target) {
                a->used = 1;
                if (!hole_wall) osk_quest_activate(qs, a->target, a->ref);
                if (a->target == POSE_BLOCK) pose_enter(qs, a->ref);
            }
            fin = a->t >= need;
        }
        break;
    case OSK_AIPROC_ACTIVATE:
        if (a->kind != OSK_QAI_DIR_GOTO || move_step(qs, a, dt, a->radius)) {
            if (a->target) osk_quest_activate(qs, a->target, a->ref);
            fin = 1;
        }
        break;
    case OSK_AIPROC_ACQUIRE: /* quest_ai.osk does not say what they go for: on to what they do with it */
        fin = 1;
        break;
    case OSK_AIPROC_LOCK_DOORS: case OSK_AIPROC_UNLOCK_DOORS:
        ai_doors(qs, a, a->proc == OSK_AIPROC_LOCK_DOORS);
        fin = 1;
        break;
    case OSK_AIPROC_SAY:
        /* a line of the topic, at once and from where it stands; to the player only when they are about (as every package
         * aimed at them). A greeting (no topic of its own) is a conversation's. */
        if (a->topic) {
            if (a->target == OSK_PLAYER_REF && !near_player(qs, a->ref)) { a->t = 0.f; break; }
            if (!a->used) { a->used = 1; osk_q_say(qs, a->ref, a->topic); }
            fin = a->t >= 0.5f && !osk_q_saying(qs, a->ref);
            break;
        } /* fallthrough */
    case OSK_AIPROC_DIALOGUE_ACTIVATE: {
        if (a->target) {
            Spot tgt;
            if (ref_spot(qs, a->target, &tgt)) {
                memcpy(a->goal, tgt.pos, 12);
                a->goal_world = tgt.world;
                a->goal_cell = tgt.cell;
            }
            if (a->kind == OSK_QAI_DIR_GOTO && !move_step(qs, a, dt, a->radius)) break;
            if (a->moving) { a->moving = 0; a->t = 0.f; }
            if (!a->used && a->target == OSK_PLAYER_REF && qs->player_busy) { a->t = 0.f; break; }
            if (!a->used) {
                a->used = 1;
                if (a->target == OSK_PLAYER_REF && qs->cfg.hooks.force_greet)
                    qs->cfg.hooks.force_greet(qs->cfg.hooks.user, a->ref, a->topic);
                else if (a->proc == OSK_AIPROC_DIALOGUE_ACTIVATE)
                    osk_quest_activate(qs, a->target, a->ref);
            }
        }
        fin = a->t >= 2.f;
        break;
    }
    case OSK_AIPROC_SHOUT:
        /* Skyrim dragon perch shout clips: shout_towerinhale (1.0 s) + shout_towerexhale* (3.0 s) = 4.0 s. */
        fin = a->t >= (ai_flies(qs, a) ? 4.0f : 2.f);
        break;
    case OSK_AIPROC_ORBIT: case OSK_AIPROC_HOVER:
        if (ai_airborne(qs, a)) {
            Spot cur;
            if (!osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) break;
            if (!cur.cell && !a->goal_cell && cur.world != a->goal_world) fin = fly_away_step(qs, a, &cur, a->radius, dt);
            else if (same_space(cur.world, cur.cell, a->goal_world, a->goal_cell)) {
                if (a->fly != OSK_QAI_FLY_FREE) { fly_step(qs, a, &cur, 320.f, dt); break; } /* off its perch first */
                a->fly_t += dt;
                if (a->proc == OSK_AIPROC_ORBIT) {
                    /* InnerRadius, OuterRadius, Height: anywhere between the two; nearer in, where it is seen [ASSUMED] */
                    const f32 in = leaf_float(qs, a, 0, 0.f), out = leaf_float(qs, a, 1, 0.f);
                    f32 r = in > 0.f ? in + (out > in ? (out - in) * 0.25f : 0.f) : a->radius > 600.f ? a->radius : 1400.f;
                    f32 up = in > 0.f ? leaf_float(qs, a, 2, 0.f) : 1200.f;
                    if (r < 1000.f) r = 1000.f;
                    if (r > 5000.f) r = 5000.f;
                    if (up > 2000.f) up = 2000.f; /* the template's 4000 is out of sight here */
                    fly_orbit(qs, a, &cur, a->goal, r, up, dt);
                    const OskRecPkai *p = pkai_of(qs, a->pkg); /* Simultaneous{Shout, Orbit}: once a round [ASSUMED] */
                    if (p && a->leaf && a->t > fmaxf(6.2831853f * r / fly_speed(qs, a), 8.f)) {
                        u8 with;
                        a->t = 0.f, a->leaf--;
                        fly_past(qs, a, p, &with);
                        a->leaf++, a->with = with;
                    }
                } else {
                    const f32 to[3] = {a->goal[0], a->goal[1], a->goal[2] + leaf_float(qs, a, 0, 650.f)};
                    if (fly_hover(qs, a, &cur, to, dt) || a->t > 20.f) { /* there; on to the shout when there is one */
                        const OskRecPkai *p = pkai_of(qs, a->pkg);
                        fin = p && a->leaf + 1u < p->leaves.count;
                    }
                }
            }
        } else {
            move_step(qs, a, dt, a->radius);
        }
        break;
    case OSK_AIPROC_FLEE:
        fin = flee_step(qs, a, dt);
        break;
    case OSK_AIPROC_FLIGHT_GRAB:
        fin = a->kind != OSK_QAI_DIR_GOTO || move_step(qs, a, dt, a->radius) || a->t >= 10.f;
        break;
    case OSK_AIPROC_FORCE_GREET: {
        /* T-QUEST8: until the player is at the trigger location the NPC hangs out at its wait location */
        if (a->used == GREETS_AGAIN) {
            if (!greet_goes_on(qs, a, dt)) a->used = 0;
            break;
        }
        if (greet_waits(qs, a)) {
            a->kind = OSK_QAI_DIR_GOTO;
            move_step(qs, a, dt, a->radius);
            break;
        }
        a->kind = OSK_QAI_DIR_FOLLOW;
        a->radius = 192.f;
        /* walk up to the player once it is around (same space, within sight), then open the package topic; the
         * conversation's INFO fragments move the quest on (MQ101 Ralof / Hadvar: stage 195 / 190) */
        Spot me, pl;
        if (!ref_spot(qs, a->ref, &me) || !ref_spot(qs, OSK_PLAYER_REF, &pl)) break;
        if (!same_space(me.world, me.cell, pl.world, pl.cell)) {
            /* the player is at the trigger but the greeter is in another space (Whiterun's gate guard stands in WhiterunWorld,
             * his wait marker and the player are outside the gate in Tamriel): over there first, through the doors */
            Spot w;
            if (!greet_wait_spot(qs, a, &w) || !same_space(w.world, w.cell, pl.world, pl.cell)) w = pl;
            memcpy(a->goal, w.pos, 12);
            a->goal_world = w.world;
            a->goal_cell = w.cell;
            a->kind = OSK_QAI_DIR_GOTO;
            move_step(qs, a, dt, 128.f);
            break;
        }
        f32 d = dist2d(me.pos, pl.pos);
        /* the player sits (MQ302's council table, ~600 units across): the greeter speaks from where it is, it does not
         * come round the table; without this the council waited out its 300 s phase timeout at stage 90 */
        /* a dragon on its perch greets from its own size off: Paarthurnax's middle is 280 units over the rock the player
         * stands on before his head (MQ204 140 "Talk to Paarthurnax" waited out the stage) */
        const f32 reach = ai_flies(qs, a) ? 600.f : 256.f;
        if (d > reach && !(qs->player_seat && d < 1024.f)) {
            if (d < AI_PLAYER_NEAR) {
                memcpy(a->goal, pl.pos, 12);
                a->goal_world = pl.world;
                a->goal_cell = pl.cell;
                move_step(qs, a, dt, 192.f);
            }
            break;
        }
        if (a->moving) a->moving = 0;
        if (!a->used && qs->player_busy) break;
        if (!a->used) {
            a->used = 1;
            if (qs->cfg.hooks.force_greet && !qs->cfg.hooks.force_greet(qs->cfg.hooks.user, a->ref, a->topic)) a->used = 0;
            else qs->ai_st.force_greets++;
            if (a->used && getenv("OSK_QUEST_TRACE"))
                OSK_LOGI("TRACE force greet %08X topic %08X pkg %08X at (%.0f %.0f %.0f) w%X c%X, player (%.0f %.0f %.0f) w%X c%X: %s",
                         (unsigned)a->ref, (unsigned)a->topic, (unsigned)a->pkg, (double)me.pos[0], (double)me.pos[1], (double)me.pos[2],
                         (unsigned)me.world, (unsigned)me.cell, (double)pl.pos[0], (double)pl.pos[1], (double)pl.pos[2], (unsigned)pl.world,
                         (unsigned)pl.cell, a->used ? "talking" : "nothing to say");
        }
        fin = a->used;
        break;
    }
    case OSK_AIPROC_USE_WEAPON: case OSK_AIPROC_USE_MAGIC:
        /* What comes of it is the spell's or the shot's own doing. Whoever was aimed at used to be dead after four seconds of this:
         * Kematu's spell only paralyses Saadia (MS08), and she died of it. */
        if (a->proc == OSK_AIPROC_USE_MAGIC) { if (a->t >= USE_TIME + CAST_EVERY * (f32)(casts_of(qs, a) - 1u)) fin = 1; break; }
        /* A weapon: as many blows as it says, where the game has him strike; without end if it says so, as long as there is a target */
        if (use_input(qs, a, OSK_AIIN_BOOL, USE_NEVER_ENDS, 0) != 0u) { fin = a->t >= USE_TIME && (!a->target || ref_dead(qs, a->target) || osk_quest_ref_disabled(qs, a->target)); break; }
        {
            Spot at;
            const u32 rounds = use_input(qs, a, OSK_AIIN_INT, USE_ROUNDS, 1), n = use_input(qs, a, OSK_AIIN_INT, USE_LEAST, 1);
            const u32 all = (rounds ? rounds : 1u) * (n ? n : 1u);
            if (a->strikes >= (all < 255u ? all : 255u) || (a->t >= USE_TIME && (a->flies || !live_pos(qs, a->ref, &at))) || a->t >= USE_LONGEST) fin = 1;
        }
        break;
    case OSK_AIPROC_SANDBOX: case OSK_AIPROC_WANDER: {
        AiProcAux *ax = ai_aux(qs, a);
        const f32 rad = a->radius > 64.f ? a->radius : 384.f;
        if (!ax) { move_step(qs, a, dt, rad); break; }
        settle_at(qs, a, ax, ax->anchor, a->radius, a->kind != OSK_QAI_DIR_GOTO || ax->sub_mode, ax->anchor_world, ax->anchor_cell, dt);
        /* First walk into the sandbox/wander radius around the anchor if displaced. */
        if (a->kind == OSK_QAI_DIR_GOTO && ax->sub_mode == 0) {
            if (!move_step(qs, a, dt, rad)) break;
            a->kind = OSK_QAI_DIR_HOLD;
            ax->sub_timer = 2.0f + 4.0f * ai_aux_rng(ax);
            break;
        }
        if (ax->sub_mode == 1) {
            /* Walking to a picked wander point inside radius */
            if (move_step(qs, a, dt, 64.f) || ax->sub_timer <= 0.f) {
                a->moving = 0;
                a->kind = OSK_QAI_DIR_HOLD;
                ax->sub_mode = 0;
                ax->sub_timer = 2.5f + 5.0f * ai_aux_rng(ax);
            } else {
                ax->sub_timer -= dt;
            }
            break;
        }
        if (ax->sub_mode == 2) {
            /* Using a sandbox furniture / idle marker */
            if (a->kind == OSK_QAI_DIR_USE && !move_step(qs, a, dt, 64.f)) break;
            a->moving = 0;
            ax->sub_timer -= dt;
            if (ax->sub_timer <= 0.f) {
                ax->sub_mode = 0;
                a->kind = OSK_QAI_DIR_HOLD;
                ax->sub_timer = 2.0f + 3.0f * ai_aux_rng(ax);
            }
            break;
        }
        if (ax->sub_mode == 3) {
            /* Sandbox conversation / idle pause near another actor */
            a->moving = 0;
            ax->sub_timer -= dt;
            if (ax->sub_timer <= 0.f) {
                ax->sub_mode = 0;
                ax->sub_timer = 2.0f + 4.0f * ai_aux_rng(ax);
            }
            break;
        }
        /* Idle pause between sandbox / wander activities */
        a->moving = 0;
        ax->sub_timer -= dt;
        if (ax->sub_timer <= 0.f) {
            const f32 roll = ai_aux_rng(ax);
            if (a->proc == OSK_AIPROC_SANDBOX && roll < 0.30f && a->target) {
                /* Sandbox furniture/idle marker selection */
                Spot fs;
                if (ref_spot(qs, a->target, &fs)) {
                    memcpy(a->goal, fs.pos, 12);
                    a->goal_world = fs.world;
                    a->goal_cell = fs.cell;
                    a->kind = OSK_QAI_DIR_USE;
                    ax->sub_mode = 2;
                    ax->sub_timer = 6.0f + 8.0f * ai_aux_rng(ax);
                    break;
                }
            }
            if (a->proc == OSK_AIPROC_SANDBOX && roll < 0.50f) {
                /* Sandbox conversation / pause */
                ax->sub_mode = 3;
                ax->sub_timer = 4.0f + 6.0f * ai_aux_rng(ax);
                break;
            }
            /* Pick a new wander point within radius of anchor: one that can be walked to (in a house most of the circle
             * is wall or outside: they walked into the walls and through them) */
            f32 to[3];
            Spot from;
            /* Who may not wander still goes to the idle markers about: those are near what he does there. Neither: he stays. */
            const u32 may = a->proc == OSK_AIPROC_SANDBOX ? osk_quest_package_may(qs, a->pkg) : OSK_QMAY_ALL;
            if (!(may & (OSK_QMAY_WANDER | OSK_QMAY_MARKERS))) { ax->sub_timer = 6.0f + 8.0f * ai_aux_rng(ax); break; }
            const f32 about = may & OSK_QMAY_WANDER ? rad : fminf(rad, 256.f);
            const int known = qs->wf.stroll && ref_spot(qs, a->ref, &from) && from.world == ax->anchor_world && from.cell == ax->anchor_cell;
            int found = 0;
            for (int k = 0; k < 8 && !found; k++) {
                const f32 ang = ai_aux_rng(ax) * 6.2831853f;
                const f32 r = (0.25f + 0.70f * ai_aux_rng(ax)) * about;
                to[0] = ax->anchor[0] + sinf(ang) * r;
                to[1] = ax->anchor[1] + cosf(ang) * r;
                to[2] = ax->anchor[2];
                found = !known || qs->wf.stroll(qs->wf.user, from.pos, to, ax->anchor_world, ax->anchor_cell);
            }
            if (!found) { ax->sub_timer = 2.0f + 2.0f * ai_aux_rng(ax); break; }
            memcpy(a->goal, to, 12);
            a->goal_world = ax->anchor_world;
            a->goal_cell = ax->anchor_cell;
            a->kind = OSK_QAI_DIR_GOTO;
            ax->sub_mode = 1;
            ax->sub_timer = 12.0f + (known ? dist2d(from.pos, to) / 60.f : 0.f);
        }
        break;
    }
    case OSK_AIPROC_WAIT: {
        AiProcAux *ax = ai_aux(qs, a);
        if (a->kind == OSK_QAI_DIR_HOLD && !a->here) move_step(qs, a, dt, a->radius);
        if (ax && ax->wait_dur > 0.f && a->t >= ax->wait_dur) fin = 1;
        break;
    }
    case OSK_AIPROC_HOLD_POSITION: {
        AiProcAux *ax = ai_aux(qs, a);
        if (!a->here) {
            if (move_step(qs, a, dt, a->radius)) a->moving = 0;
        } else {
            a->moving = 0;
        }
        if (ax && ax->wait_dur > 0.f && a->t >= ax->wait_dur) fin = 1;
        break;
    }
    case OSK_AIPROC_GUARD: {
        AiProcAux *ax = ai_aux(qs, a);
        if (a->kind == OSK_QAI_DIR_GOTO) {
            if (move_step(qs, a, dt, a->radius)) {
                a->kind = OSK_QAI_DIR_HOLD;
                a->moving = 0;
            }
            break;
        }
        a->moving = 0;
        if (ax) {
            ax->sub_timer -= dt;
            if (ax->sub_timer <= 0.f) {
                ax->guard_phase = (u8)((ax->guard_phase + 1u) & 3u);
                ax->sub_timer = 4.0f + 3.0f * ai_aux_rng(ax);
            }
        }
        break;
    }
    case OSK_AIPROC_OTHER: {
        AiProcAux *ax = ai_aux(qs, a);
        if (ax && ax->sub_mode == 2) {
            /* BGSProcedureDone: completes immediately */
            fin = 1;
            break;
        }
        if (ax && ax->sub_mode == 1 && a->target) {
            /* BGSProcedurePursue: run after moving target until within catch radius or target dead */
            if (ref_dead(qs, a->target)) { fin = 1; break; }
            Spot tgt;
            if (!ref_spot(qs, a->target, &tgt)) { fin = 1; break; }
            memcpy(a->goal, tgt.pos, 12);
            a->goal_world = tgt.world;
            a->goal_cell = tgt.cell;
            a->speed = 2;
            if (move_step(qs, a, dt, a->radius)) fin = 1;
            break;
        }
        if (a->kind == OSK_QAI_DIR_HOLD && a->t < 60.f) move_step(qs, a, dt, a->radius);
        break;
    }
    default: /* ongoing procedures: hold the position; walk back if away (logical) */
        if (a->kind == OSK_QAI_DIR_HOLD && a->t < 60.f) move_step(qs, a, dt, a->radius);
        break;
    }
    if (fin) {
        a->moving = 0; /* there: the last step of a walk left it on, and IsMoving said so for good */
        if (!next_leaf(qs, a)) {
            const u32 again = to_and_fro(qs, pkai_of(qs, a->pkg));
            if (again && a->t > 0.5f) a->leaf = (u8)again, leaf_begin(qs, a); /* (both ends in one place: over) */
            else package_done(qs, a);
        }
    }
    if (!a->fly_stepped) fly_on(qs, a, dt);
}

/* ---------------------------------------------------------------- selection */
static int pkg_ok(OskQuestSys *qs, u32 pkg, u32 quest, u32 ref, int need_sched) {
    const OskRecPkai *p = pkai_of(qs, pkg);
    if (!p) return 0;
    if (need_sched && !sched_ok(qs, p)) return 0;
    OskCondCtx ctx = {p->quest ? p->quest : quest, ref, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
    return pkg_conds_ok(qs, p->cond, &ctx, pkg);
}

/* Who acts in the running scenes: one walk over them per update (the intro's has 251 actions), not one per actor. */
static struct {
    const OskQuestSys *qs;
    int valid;
    u32 scene_gen, alias_gen;
    u32 n;
    struct {
        u32 ref, quest, scene, act_idx;
        const OskRecList *sl;
        u16 k, i;
    } e[512];
} s_acting;
static void acting_list(OskQuestSys *qs) {
    s_acting.qs = qs;
    s_acting.valid = 1;
    s_acting.scene_gen = qs->scene_gen;
    s_acting.alias_gen = qs->alias_gen;
    s_acting.n = 0;
    /* The scene that began last comes first, whatever slot it got: an actor is in one scene at a time, and a new one takes
     * them over. An old scene may wait for ever (its stage was passed by: MQ101KeepScene2A's storeroom), with the actor's
     * package in it long done: Hadvar stood there and never came to the cave's lever, nor to the bear. */
    u8 by_age[OSK_Q_MAX_SCENES];
    u32 nrun = 0;
    for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
        if (!qs->scenes[k].scene) continue;
        u32 j = nrun++;
        /* (<=: in a save from before the order was kept, the later slot is the better guess) */
        for (; j && qs->scenes[by_age[j - 1]].order <= qs->scenes[k].order; j--) by_age[j] = by_age[j - 1];
        by_age[j] = (u8)k;
    }
    for (u32 o = 0; o < nrun; o++) {
        const u32 k = by_age[o];
        const SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? (const OskRecScen *)osk_rec_find(qs->t.scen, r->scene) : NULL;
        if (!s) continue;
        const OskRecList *sl = (const OskRecList *)osk_rec_find(qs->t.scap, r->scene);
        if (!sl) continue;
        const OskRecSceneAction *ac = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
        for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS && s_acting.n < OSK_ARRAY_COUNT(s_acting.e); i++) {
            if (r->act[i] != SA_RUNNING || ac[i].type != OSK_SCEN_ACT_PACKAGE || ac[i].actor < 0) continue;
            s_acting.e[s_acting.n].ref = osk_quest_alias_ref(qs, s->quest, (u32)ac[i].actor);
            s_acting.e[s_acting.n].quest = s->quest;
            s_acting.e[s_acting.n].scene = r->scene;
            s_acting.e[s_acting.n].act_idx = ac[i].index;
            s_acting.e[s_acting.n].sl = sl;
            s_acting.e[s_acting.n].k = (u16)k;
            s_acting.e[s_acting.n++].i = (u16)i;
        }
    }
}

#include "quest_fight.inc.h"
static u32 pick(OskQuestSys *qs, AiActor *a, u32 *quest, u32 *scene, s16 *act, u8 *src) {
    qs->ai_st.evals++;
    *quest = 0; *scene = 0; *act = -1; *src = AI_SRC_NONE;
    { /* 0. in a fight, what it is to do instead */
        const u32 o = order_package(qs, a->ref, quest, src);
        if (o) return o;
    }
    /* 1. scene package actions running on this actor */
    if (qs->t.scap && qs->t.scen) {
        if (!s_acting.valid || s_acting.qs != qs || s_acting.scene_gen != qs->scene_gen || s_acting.alias_gen != qs->alias_gen)
            acting_list(qs);
        for (u32 n = 0; n < s_acting.n; n++) {
            if (s_acting.e[n].ref != a->ref) continue;
            const SceneRun *r = &qs->scenes[s_acting.e[n].k];
            const u32 i = s_acting.e[n].i;
            if (r->scene != s_acting.e[n].scene || r->act[i] != SA_RUNNING) continue;
            const OskRecList *sl = s_acting.e[n].sl;
            const u32 *e = osk_rec_list(qs->t.scap, *sl, 2);
            const u32 act_idx = s_acting.e[n].act_idx;
            const u32 qf = s_acting.e[n].quest;
            for (u32 j = 0; j < sl->count; j++)
                if (e[2 * j] == act_idx && pkg_ok(qs, e[2 * j + 1], qf, a->ref, 0)) {
                    *quest = qf; *scene = r->scene; *act = (s16)i; *src = AI_SRC_SCENE;
                    return e[2 * j + 1];
                }
        }
    }
    /* 2. alias packages, highest quest priority first, list order within a quest */
    u32 best = 0, best_q = 0;
    int best_prio = -1;
    /* flattened at init (qapk_build): one compare per entry; a quest's entries are contiguous in list order, so the
     * first acceptable one of the highest-priority quest wins */
    if (a->qapk_gen != qs->alias_gen + 1u) { /* the aliases changed: this actor's entries again (one scan) */
        a->qapk_gen = qs->alias_gen + 1u;
        a->qapk_n = 0;
        for (u32 i = 0; i < qs->nqapk; i++) {
            if (qs->alias_fill[qs->qapk[i].slot] != a->ref) continue;
            if (a->qapk_n < 15) a->qapk_idx[a->qapk_n] = (u16)i;
            a->qapk_n++;
        }
    }
    const int all = a->qapk_n > 15;
    for (u32 n = 0, cnt = all ? qs->nqapk : a->qapk_n; n < cnt; n++) {
        u32 i = all ? n : a->qapk_idx[n];
        if (qs->alias_fill[qs->qapk[i].slot] != a->ref) continue;
        u32 qi = qs->qapk[i].qi;
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        int prio = qs->qrows[qi].priority;
        if (prio <= best_prio) continue;
        if (done_today(qs, a->ref, qs->qapk[i].pkg) || !pkg_ok(qs, qs->qapk[i].pkg, qs->qkeys[qi], a->ref, 1)) continue;
        best = qs->qapk[i].pkg; best_q = qs->qkeys[qi]; best_prio = prio;
    }
    if (best) { *quest = best_q; *src = AI_SRC_ALIAS; return best; }
    /* 3. the NPC's own packages */
    if (qs->t.npkg && a->ref != OSK_PLAYER_REF) {
        AiProcAux *ax = ai_aux(qs, a);
        const OskRecList *l = NULL;
        if (ax && ax->npkg_valid) {
            l = ax->npkg_row;
        } else {
            u32 base = osk_q_ref_base(qs, a->ref);
            l = base ? (const OskRecList *)osk_rec_find(qs->t.npkg, base) : NULL;
            if (ax && base) { ax->npkg_row = l; ax->npkg_valid = 1; }
        }
        if (l) {
            const u32 *e = osk_rec_list(qs->t.npkg, *l, 1);
            for (u32 j = 0; j < l->count; j++)
                if (!done_today(qs, a->ref, e[j]) && pkg_ok(qs, e[j], 0, a->ref, 1)) { *src = AI_SRC_NPC; return e[j]; }
        }
    }
    return 0;
}

static void evaluate_now(OskQuestSys *qs, AiActor *a);
static void evaluate(OskQuestSys *qs, AiActor *a) {
    s_acting.valid = 0; /* something just changed */
    if (qs->player_new_space && a->pkg) { a->eval_t = 0.f; return; } /* (in a moment: osk_quest_ai_update) */
    evaluate_now(qs, a);
}
/* Who has walked up to a body goes after it when it did not stay there: a dragon shot down over Kynesgrove slides a thousand units
 * down the slope after Delphine set out, and she took the player to where it had come down, too far from it for its soul (MQ106 150). */
static void body_moved(OskQuestSys *qs, AiActor *a) {
    const OskRecPkai *p = a->proc == OSK_AIPROC_TRAVEL && a->src != AI_SRC_SCENE ? pkai_of(qs, a->pkg) : NULL;
    AiProcAux *ax = p && a->leaf < p->leaves.count ? ai_aux(qs, a) : NULL;
    if (!ax) return;
    const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[a->leaf];
    const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
    for (u32 i = 0; i < lf->input_count; i++) {
        Spot at;
        u32 r;
        f32 rad;
        if (in[i].role || in[i].kind != OSK_AIIN_LOCATION) continue;
        if (!input_spot(qs, a, &in[i], &at, &r, &rad) || !r || r == a->ref || !is_actor(qs, r) || !ref_dead(qs, r) ||
            !same_space(at.world, at.cell, a->goal_world, a->goal_cell) || dist2d(at.pos, a->goal) < 300.f)
            return;
        ax->again = a->pkg;
        a->done = 0;
        leaf_begin(qs, a);
        return;
    }
}
/* A package takes over somebody far away: he sets out from where his day has him, not from where the editor put him (Pavo Attius,
 * in Left Hand Mine for the quest, set out from his house beside the mine the Forsworn hold, and they killed him). Called before the
 * package is his: from then on nobody but the quest says where he is. */
#define DAY_AWAY 4096.f
static int in_body(const OskQuestSys *qs, u32 ref) { /* (osk_q_ref_loaded is by cells: he may be near enough and not have come up yet) */
    f32 p[3];
    return qs->wf.walker ? qs->wf.walker(qs->wf.user, ref, p) != 0 : osk_q_ref_loaded(qs, ref);
}
static void from_his_day(OskQuestSys *qs, AiActor *a) {
    Spot day, ed;
    AiProcAux *ax = ai_aux(qs, a);
    if (!ax || a->ref == OSK_PLAYER_REF) return;
    ax->day = 0;
    const RefState *r = osk_q_ref(qs, a->ref, 0);
    if (r && (r->flags & (RS_MOVED | RS_DYNAMIC | RS_DELETED))) return;
    if (in_body(qs, a->ref) || ref_dead(qs, a->ref) || !editor_spot(qs, a->ref, &ed) || !live_pos(qs, a->ref, &day)) return;
    if (same_space(day.world, day.cell, ed.world, ed.cell) && dist2d(day.pos, ed.pos) < DAY_AWAY) return;
    set_logical(qs, a->ref, day.pos, day.world, day.cell);
    memcpy(ax->day_pos, day.pos, sizeof ax->day_pos);
    ax->day = 1;
}
/* ... and it did not take him anywhere: his day goes on. */
static void on_with_his_day(OskQuestSys *qs, const AiActor *a) {
    AiProcAux *ax = ai_aux(qs, a);
    RefState *r = ax && ax->day ? osk_q_ref(qs, a->ref, 0) : NULL;
    if (ax) ax->day = 0;
    if (!r || !(r->flags & RS_MOVED) || RS_PLACE(r->flags) || in_body(qs, a->ref) || memcmp(r->pos, ax->day_pos, sizeof ax->day_pos)) return;
    r->flags &= ~(u32)RS_MOVED;
    osk_q_bump_enable_ref(qs, r->form);
}
static void evaluate_now(OskQuestSys *qs, AiActor *a) {
    u32 quest, scene;
    s16 act;
    u8 src;
    a->eval_t = AI_EVAL_PERIOD + (qs->repeatable ? 0.f : (f32)(((a->ref * 2654435761u) >> 24) & 7u) * 0.02f);
    u32 pkg = pick(qs, a, &quest, &scene, &act, &src);
    if (pkg == a->pkg && scene == a->scene && act == a->scene_act) {
        if (pkg && a->done) body_moved(qs, a);
        if (pkg && a->done && a->proc == OSK_AIPROC_FORCE_GREET && a->src != AI_SRC_SCENE && a->used == GREETED && !qs->talking && greet_goes_on(qs, a, 0.f))
            a->done = 0, a->used = GREETS_AGAIN, a->t = 0.f;
        /* in a scene it goes on as long as the phase does: five more spells for who had no ward up in time */
        if (pkg && a->done && a->src == AI_SRC_SCENE && casts_of(qs, a) > 1u) a->done = a->used = 0, a->t = 0.f;
        /* TreeConditionalItem / Stacked branch dynamic re-evaluation: if a higher-priority conditional sibling
         * became runnable (or the active leaf's condition turned false), switch branches cleanly! */
        if (pkg && (!a->done || a->src != AI_SRC_SCENE)) {
            const OskRecPkai *p = pkai_of(qs, pkg);
            if (p && p->leaves.count > 1u && a->leaf < p->leaves.count) {
                const OskRecPkaiLeaf *l = leaves_of(qs, p);
                const OskRecPkaiLeaf *cur = &l[a->leaf];
                /* done: it begins again from the top, and another branch may be the one by now (Tullius waited at the first of
                 * his five places while the battle went on through Windhelm) */
                if (a->done && cur->branch != OSK_AIBR_STACKED) return;
                if (cur->branch == OSK_AIBR_STACKED || !leaf_runnable(qs, a, cur)) {
                    u32 best_l = select_runnable_leaf(qs, a, p, 0u);
                    if (best_l < p->leaves.count && best_l != a->leaf) {
                        a->leaf = (u8)best_l, a->done = 0;
                        leaf_begin(qs, a);
                    }
                }
            }
        }
        return;
    }
    u32 old = a->pkg, old_quest = a->quest;
    if (old && !a->done) send_pkg_event(qs, a, qs->n_onpackageend, old);
    if (old) {
        qs->ai_st.package_changes++;
        send_pkg_event(qs, a, qs->n_onpackagechange, old);
        pkg_fragment(qs, a, old, OSK_SCR_FK_CHANGE);
    }
    (void)old_quest;
    if (old) round_over(qs, a->ref); /* something else to do: the next round begins anew */
    if (pkg && !old) from_his_day(qs, a);
    a->pkg = pkg;
    a->quest = quest;
    a->scene = scene;
    a->scene_act = act;
    a->src = src;
    a->done = 0;
    { AiProcAux *ax = ai_aux(qs, a); if (ax) ax->again = 0; }
    a->leaf = 0;
    a->moving = 0;
    if (!pkg) { a->kind = OSK_QAI_DIR_NONE; on_with_his_day(qs, a); return; }
    qs->ai_st.packages_started++;
    const OskRecPkai *p = pkai_of(qs, pkg);
    const OskRecPkaiLeaf *l = p ? leaves_of(qs, p) : NULL;
    u32 i = p ? select_runnable_leaf(qs, a, p, 0u) : 0u;
    a->leaf = (u8)(p && i < p->leaves.count ? i : 0);
    /* a force greet with a trigger location (T-QUEST8): its procedure waits, walks up and greets by itself */
    for (u32 k = a->leaf; p && k < p->leaves.count; k++) {
        if (l[k].proc != OSK_AIPROC_FORCE_GREET) continue;
        const OskRecPkaiInput *in = inputs_of(qs, p) + l[k].input_first;
        for (u32 j = 0; j < l[k].input_count; j++)
            if (in[j].role == OSK_AIIN_ROLE_TRIGGER && leaf_runnable(qs, a, &l[k])) { a->leaf = (u8)k; break; }
        break;
    }
    leaf_begin(qs, a);
    send_pkg_event(qs, a, qs->n_onpackagestart, pkg);
    pkg_fragment(qs, a, pkg, OSK_SCR_FK_BEGIN);
}

/* ---------------------------------------------------------------- issue #10: non-alias force greeters */
static int want_add(u32 *want, u32 *n, u32 ref);
/* The first of the NPC's own packages that may run now (pick's third tier): what the game would have it do. */
static u32 npc_first_pkg(OskQuestSys *qs, u32 ref, u32 base) {
    const OskRecList *l = qs->t.npkg && base ? (const OskRecList *)osk_rec_find(qs->t.npkg, base) : NULL;
    if (!l) return 0;
    const u32 *e = osk_rec_list(qs->t.npkg, *l, 1);
    for (u32 j = 0; j < l->count; j++)
        if (!done_today(qs, ref, e[j]) && pkg_ok(qs, e[j], 0, ref, 1)) return e[j];
    return 0;
}
/* ---------------------------------------------------------------- opening hours (issue #13) */
/* Shops and houses are locked by the people who live there: the sleep packages have a Lock Doors procedure, the others an
 * Unlock Doors one. The AI here runs only those who are in an alias or greet somebody, so who keeps a shop never came round
 * to its door, and it stood open all night. This asks their package lists instead what they would be at now. */
#define HOURS_OPEN 8.f /* nobody of the house says anything: the shops' hours [ASSUMED] */
#define HOURS_SHUT 20.f
#define HOURS_WHO 8
static struct {
    const OskQuestSys *qs;
    u32 cell, owner, stamp;
    u8 n, res;
    u32 base[HOURS_WHO], ref[HOURS_WHO];
} s_hours[64];
static u32 s_hours_next;

static void hours_people(OskQuestSys *qs, u32 owner, u32 *base, u32 *ref, u8 *n) {
    *n = 0;
    if (!qs->t.npkg || !qs->t.npc) return;
    if (osk_rec_find(qs->t.npc, owner)) base[(*n)++] = owner;
    else {
        const OskRecTableHeader *h = th(qs->t.npc);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.npc + h->keys_offset);
        const OskRecNpc *rows = (const OskRecNpc *)((const u8 *)qs->t.npc + h->rows_offset);
        for (u32 i = 0; i < h->count && *n < HOURS_WHO; i++) {
            const OskRecNpc *p = &rows[i];
            const u32 *f = osk_rec_list(qs->t.npc, p->factions, 2);
            for (u32 j = 0; f && j < p->factions.count; j++)
                if (f[2 * j] == owner && (s32)f[2 * j + 1] >= 0) {
                    if (keys[i] != 7u && osk_rec_find(qs->t.npkg, keys[i])) base[(*n)++] = keys[i];
                    break;
                }
        }
    }
    const OskRecTableHeader *h = *n && qs->t.refl ? th(qs->t.refl) : NULL;
    const u32 *keys = h ? (const u32 *)((const u8 *)qs->t.refl + h->keys_offset) : NULL;
    const OskRecRefLoc *rows = h ? (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset) : NULL;
    u8 found = 0;
    for (u32 i = 0; h && i < h->count && found < *n; i++) {
        if (!(rows[i].flags & OSK_REFL_ACTOR)) continue;
        const u32 b = rows[i].base;
        for (u32 j = 0; j < *n; j++) if (b == base[j] && !ref[j]) { ref[j] = keys[i]; found++; break; }
    }
}

/* What one of them does about the doors of `cell` at this hour: 1 locked, 0 open, -1 nothing. */
static int hours_one(OskQuestSys *qs, u32 base, u32 ref, u32 cell) {
    if (ref && (osk_q_ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref))) return -1;
    const u32 pkg = npc_first_pkg(qs, ref, base);
    const OskRecPkai *p = pkg ? pkai_of(qs, pkg) : NULL;
    if (!p) return -1;
    const OskRecPkaiLeaf *lf = leaves_of(qs, p);
    AiActor who;
    memset(&who, 0, sizeof who);
    who.ref = ref;
    who.pkg = pkg;
    int sleeps = 0, eats = 0, r = -1;
    for (u32 i = 0; i < p->leaves.count; i++) {
        eats |= lf[i].proc == OSK_AIPROC_EAT;
        const int lock = lf[i].proc == OSK_AIPROC_LOCK_DOORS;
        if (lf[i].proc == OSK_AIPROC_SLEEP) sleeps = 1;
        if (r >= 0 || (!lock && lf[i].proc != OSK_AIPROC_UNLOCK_DOORS)) continue;
        const OskRecPkaiInput *in = inputs_of(qs, p) + lf[i].input_first;
        int here = 0, does = 1;
        for (u32 j = 0; j < lf[i].input_count; j++) {
            Spot s;
            u32 t;
            if (in[j].kind == OSK_AIIN_BOOL && !in[j].a) does = 0;
            if (in[j].kind != OSK_AIIN_LOCATION || in[j].role) continue;
            /* where they were placed is taken for home when they are not in the data's list of references */
            here = !ref && in[j].sub == OSK_PLOC_NEAR_EDITOR ? 1 : input_spot(qs, &who, &in[j], &s, &t, NULL) && s.cell == cell;
        }
        if (here && does) r = lock;
    }
    if (r == 1 || (r < 0 && sleeps)) return 1;
    /* Open for business is a package with its hours. One without (what they do with the rest of the day) and a meal have the
     * procedure too, with "Unlock on Arrival" off in the package's data, which the records do not carry. */
    return r == 0 && p->hour >= 0 && !eats ? 0 : -1;
}

int osk_quest_door_hours(OskQuestSys *qs, u32 ref) { return osk_q_door_hours(qs, ref); }
int osk_q_door_hours(OskQuestSys *qs, u32 ref) {
    const OskRecDoor *d = qs && qs->t.door && ref ? (const OskRecDoor *)osk_rec_find(qs->t.door, ref) : NULL;
    if (!d || !d->cell == !d->dest_cell || !qs->cb.form_row) return -1;
    const OskRecDoor *o = (const OskRecDoor *)osk_rec_find(qs->t.door, d->dest_door);
    OskRecLock lk, lo;
    const u32 cell = d->cell ? d->cell : d->dest_cell;
    const int a = qs->cb.form_row(qs->cb.user, OSK_FOURCC('U', 'L', 'C', 'K'), ref, &lk, sizeof lk);
    const int b = o && qs->cb.form_row(qs->cb.user, OSK_FOURCC('U', 'L', 'C', 'K'), d->dest_door, &lo, sizeof lo);
    if (!a && !b && !((d->flags | (o ? o->flags : 0u)) & 0x100u)) return -1; /* no lock: an inn, a temple, a hall */
    const s32 level = a ? (s32)lk.level : b ? (s32)lo.level : 1;
    if (level > 100) return -1; /* needs a key, whatever the hour */
    u32 owner = 0;
    OskRecOwn own;
    if (!osk_quest_owner(qs, cell, &owner) && qs->cb.form_row(qs->cb.user, OSK_FOURCC('U', 'O', 'W', 'N'), cell, &own, sizeof own))
        owner = own.owner;
    if (!owner || owner == 7u || owner == OSK_PLAYER_REF || osk_q_faction_rank(qs, OSK_PLAYER_REF, owner) >= 0) return -1; /* the player's */
    const u32 stamp = 1u + (u32)(qs->game_days * 96.0); /* every quarter of an hour */
    u32 k = 0;
    while (k < OSK_ARRAY_COUNT(s_hours) && (s_hours[k].qs != qs || s_hours[k].cell != cell || s_hours[k].owner != owner)) k++;
    if (k == OSK_ARRAY_COUNT(s_hours)) {
        k = s_hours_next++ % OSK_ARRAY_COUNT(s_hours);
        memset(&s_hours[k], 0, sizeof s_hours[k]);
        s_hours[k].qs = qs;
        s_hours[k].cell = cell;
        s_hours[k].owner = owner;
        hours_people(qs, owner, s_hours[k].base, s_hours[k].ref, &s_hours[k].n);
    }
    if (s_hours[k].stamp != stamp) {
        int open = 0, shut = 0;
        for (u32 i = 0; i < s_hours[k].n; i++) {
            const int r = hours_one(qs, s_hours[k].base[i], s_hours[k].ref[i], cell);
            open |= r == 0;
            shut |= r == 1;
        }
        const f32 h = (f32)fmod(qs->game_days * 24.0, 24.0);
        /* a better lock is for keeping people out: it opens only for somebody who says so */
        s_hours[k].res = open ? 0 : shut ? 1 : level > 1 ? 1 : h < HOURS_OPEN || h >= HOURS_SHUT;
        s_hours[k].stamp = stamp;
    }
    return s_hours[k].res;
}

static int pkg_greets(const OskQuestSys *qs, u32 pkg) {
    const OskRecPkai *p = pkai_of(qs, pkg);
    if (!p) return 0;
    if (p->proc == OSK_AIPROC_FORCE_GREET) return 1;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    for (u32 i = 0; i < p->leaves.count; i++) if (l[i].proc == OSK_AIPROC_FORCE_GREET) return 1;
    return 0;
}
static int base_greets(const OskQuestSys *qs, u32 base) {
    const OskRecList *l = qs->t.npkg && base ? (const OskRecList *)osk_rec_find(qs->t.npkg, base) : NULL;
    if (!l) return 0;
    const u32 *e = osk_rec_list(qs->t.npkg, *l, 1);
    for (u32 j = 0; j < l->count; j++) if (pkg_greets(qs, e[j])) return 1;
    return 0;
}
/* Cached static placement of fg_refs[] from REFL so greeters_want skips out-of-range greeters in O(1). */
static struct {
    const OskQuestSys *qs;
    u32 n;
    u32 ref[OSK_Q_GREETERS], world[OSK_Q_GREETERS], cell[OSK_Q_GREETERS];
    f32 x[OSK_Q_GREETERS], y[OSK_Q_GREETERS];
} s_fg_loc;
static void greeter_add(OskQuestSys *qs, u32 ref, u32 world, u32 cell, f32 x, f32 y) {
    for (u32 i = 0; i < qs->nfg; i++) if (qs->fg_refs[i] == ref) return;
    if (qs->nfg < OSK_Q_GREETERS) {
        const u32 idx = qs->nfg++;
        qs->fg_refs[idx] = ref;
        if (s_fg_loc.qs == qs) {
            s_fg_loc.ref[idx] = ref;
            s_fg_loc.world[idx] = world;
            s_fg_loc.cell[idx] = cell;
            s_fg_loc.x[idx] = x;
            s_fg_loc.y[idx] = y;
            s_fg_loc.n = qs->nfg;
        }
    }
}
/* Placed actors with a force greet among their own packages: 'REFL' walked a slice per update, once. */
#define FG_ROWS 8192
static void greeters_step(OskQuestSys *qs) {
    if (qs->fg_built || !qs->t.npkg || !qs->t.pkai) return;
    if (!qs->t.refl) { qs->fg_built = 1; return; }
    if (qs->fg_next == 0) { s_fg_loc.qs = qs; s_fg_loc.n = 0; }
    const OskRecTableHeader *h = th(qs->t.refl);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    const u32 end = qs->fg_next + FG_ROWS < h->count ? qs->fg_next + FG_ROWS : h->count;
    for (u32 i = qs->fg_next; i < end; i++)
        if ((rows[i].flags & OSK_REFL_ACTOR) && base_greets(qs, rows[i].base))
            greeter_add(qs, keys[i], rows[i].world, rows[i].cell, rows[i].pos[0], rows[i].pos[1]);
    qs->fg_next = end;
    if (end >= h->count) {
        qs->fg_built = 1;
        OSK_LOGI("quest: %u NPCs in no alias have a force greet package", (unsigned)qs->nfg);
    }
}
/* Enrol the greeters around the player whose current own package is the force greet (into want, slots allowing). */
#define GREET_SCAN 6144.f
static void greeters_want(OskQuestSys *qs, u32 *want, u32 *nwant) {
    if (!qs->t.npkg || !qs->t.pkai) return;
    u32 cand[OSK_Q_GREETERS + 64], nc = 0;
    const int have_loc = s_fg_loc.qs == qs && s_fg_loc.n == qs->nfg;
    for (u32 i = 0; i < qs->nfg && nc < OSK_ARRAY_COUNT(cand); i++) {
        const u32 ref = qs->fg_refs[i];
        if (have_loc && s_fg_loc.ref[i] == ref) {
            const RefState *rs = osk_q_ref(qs, ref, 0);
            if (!(rs && (rs->flags & RS_MOVED))) {
                if (!same_space(s_fg_loc.world[i], s_fg_loc.cell[i], qs->player_world, qs->player_cell)) continue;
                if (!s_fg_loc.cell[i] &&
                    (fabsf(s_fg_loc.x[i] - qs->player_pos[0]) > GREET_SCAN + 2048.f ||
                     fabsf(s_fg_loc.y[i] - qs->player_pos[1]) > GREET_SCAN + 2048.f))
                    continue;
            }
        }
        cand[nc++] = ref;
    }
    if (qs->near_actors_fn) { /* loaded non-persistent actors the tables do not place */
        OskQuestNearActor na[64];
        u32 n = qs->near_actors_fn(qs->near_actors_user, na, 64);
        if (n > 64) n = 64;
        for (u32 i = 0; i < n && nc < OSK_ARRAY_COUNT(cand); i++) {
            if (!na[i].ref || na[i].ref == OSK_PLAYER_REF) continue;
            u32 base = osk_q_ref_base(qs, na[i].ref);
            if (!base && na[i].base) { /* its base, for conditions and topics (GetIsID, the package list) */
                RefState *r = osk_q_ref(qs, na[i].ref, 1);
                if (r && !r->base) r->base = na[i].base;
                base = na[i].base;
            }
            if (base && base_greets(qs, base)) cand[nc++] = na[i].ref;
        }
    }
    for (u32 i = 0; i < nc && *nwant < OSK_Q_AI_MAX; i++) {
        const u32 ref = cand[i];
        if (ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref)) continue;
        Spot sp;
        if (!ref_spot(qs, ref, &sp) || !same_space(sp.world, sp.cell, qs->player_world, qs->player_cell) ||
            dist2d(sp.pos, qs->player_pos) > GREET_SCAN)
            continue;
        const AiActor *cur = ai_find(qs, ref);
        const int greeting = cur && cur->pkg && cur->src == AI_SRC_NPC && pkg_greets(qs, cur->pkg) && !cur->done;
        const u32 pkg = greeting ? cur->pkg : npc_first_pkg(qs, ref, osk_q_ref_base(qs, ref));
        if (!pkg || !pkg_greets(qs, pkg)) continue; /* its conditions say no (a quest stage moved on): the schedule has it */
        if (greeting && !pkg_ok(qs, pkg, 0, ref, 1)) continue;
        want_add(want, nwant, ref);
    }
}
u32 osk_quest_ai_greeters(const OskQuestSys *qs, u32 *known) {
    if (known) *known = qs ? qs->nfg : 0;
    u32 n = 0;
    for (u32 i = 0; qs && i < OSK_Q_AI_MAX; i++) {
        const AiActor *a = &qs->ai[i];
        if (a->ref && a->src == AI_SRC_NPC && a->pkg && pkg_greets(qs, a->pkg)) n++;
    }
    return n;
}
void osk_quest_set_near_actors_fn(OskQuestSys *qs, OskQuestNearActorsFn fn, void *user) {
    if (!qs) return;
    qs->near_actors_fn = fn;
    qs->near_actors_user = user;
}

/* ---------------------------------------------------------------- issue #10: package conditions / targets for the schedules */
int osk_quest_package_conditions(void *user, u32 pack, u32 actor) {
    OskQuestSys *qs = (OskQuestSys *)user;
    if (!qs || !pkai_of(qs, pack)) return -1;
    return pkg_ok(qs, pack, 0, actor, 0) ? 1 : 0;
}
int osk_quest_package_target(void *user, u32 pack, u32 actor, u32 *world, u32 *cell, f32 pos[3]) {
    OskQuestSys *qs = (OskQuestSys *)user;
    const OskRecPkai *p = qs ? pkai_of(qs, pack) : NULL;
    if (!p || !actor) return 0;
    AiActor tmp; /* the package as this actor would run it (aliases of the package's quest) */
    memset(&tmp, 0, sizeof tmp);
    tmp.ref = actor;
    tmp.quest = p->quest;
    tmp.pkg = pack;
    const int greets = pkg_greets(qs, pack);
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    const OskRecPkaiInput *in0 = inputs_of(qs, p);
    for (u32 i = 0; i < p->leaves.count; i++) {
        const u8 pr = l[i].proc;
        /* destinations: travel / patrol / escort / follow-to, the place of a sandbox, seat, bed, marker, guard post, and
         * carry-like ones (acquire / activate / the rest) */
        if (pr != OSK_AIPROC_TRAVEL && pr != OSK_AIPROC_PATROL && pr != OSK_AIPROC_ESCORT && pr != OSK_AIPROC_SANDBOX &&
            pr != OSK_AIPROC_FOLLOW_TO && pr != OSK_AIPROC_SIT && pr != OSK_AIPROC_SLEEP && pr != OSK_AIPROC_EAT &&
            pr != OSK_AIPROC_USE_IDLE_MARKER && pr != OSK_AIPROC_ACTIVATE && pr != OSK_AIPROC_ACQUIRE &&
            pr != OSK_AIPROC_GUARD && pr != OSK_AIPROC_HOLD_POSITION && pr != OSK_AIPROC_OTHER)
            continue;
        if (!leaf_runnable(qs, &tmp, &l[i])) continue;
        const OskRecPkaiInput *in = in0 + l[i].input_first;
        for (int pass = 0; pass < 2; pass++) /* a location first, then a reference to go to */
            for (u32 j = 0; j < l[i].input_count; j++) {
                if (in[j].role != OSK_AIIN_ROLE_NONE) continue;
                if (pass == 0 ? in[j].kind != OSK_AIIN_LOCATION
                              : in[j].kind != OSK_AIIN_SINGLE_REF && in[j].kind != OSK_AIIN_TARGET_SELECTOR)
                    continue;
                Spot sp;
                u32 r;
                f32 rad;
                if (in[j].kind == OSK_AIIN_LOCATION && in[j].sub != OSK_PLOC_NEAR_REF && in[j].sub != OSK_PLOC_IN_CELL &&
                    in[j].sub != 6 && in[j].sub != 8)
                    continue; /* near self / current location: no destination */
                if (!input_spot(qs, &tmp, &in[j], &sp, &r, &rad)) continue;
                /* who is to speak to the player goes about at the place he waits at until the player comes by; the way over to
                 * the player is greeters_want's (the guard of Markarth's museum came after him into Bleak Falls Barrow, #250).
                 * Nor does who keeps an eye on him in the house go where he is (Alva and Hroggar) */
                if (r == actor || (r == OSK_PLAYER_REF && (greets || pass))) continue;
                if (world) *world = sp.cell ? 0u : sp.world;
                if (cell) *cell = sp.cell;
                if (pos) memcpy(pos, sp.pos, 12);
                return 1;
            }
    }
    return 0;
}

u32 osk_quest_package_seat(OskQuestSys *qs, u32 pack, u32 actor) {
    const OskRecPkai *p = qs && actor ? pkai_of(qs, pack) : NULL;
    if (!p) return 0;
    AiActor tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.ref = actor, tmp.quest = p->quest, tmp.pkg = pack;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    for (u32 i = 0; i < p->leaves.count; i++) {
        if (l[i].proc != OSK_AIPROC_SIT && l[i].proc != OSK_AIPROC_SLEEP && l[i].proc != OSK_AIPROC_USE_IDLE_MARKER) continue;
        const OskRecPkaiInput *in = inputs_of(qs, p) + l[i].input_first;
        for (u32 j = 0; j < l[i].input_count; j++) {
            Spot sp;
            u32 r = 0;
            f32 rad;
            if (in[j].role != OSK_AIIN_ROLE_NONE || (in[j].kind != OSK_AIIN_SINGLE_REF && in[j].kind != OSK_AIIN_TARGET_SELECTOR)) continue;
            if (input_spot(qs, &tmp, &in[j], &sp, &r, &rad) && r && r != OSK_PLAYER_REF && r != actor) return r;
        }
    }
    return 0;
}

/* The daily round has it too: guards at the dummies and the targets of a training yard. */
int osk_quest_package_uses(OskQuestSys *qs, u32 pack, u32 actor, OskQuestAiDirective *out) {
    const OskRecPkai *p = qs && actor ? pkai_of(qs, pack) : NULL;
    if (!p) return 0;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    AiActor tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.ref = actor, tmp.quest = p->quest, tmp.pkg = pack;
    for (u32 i = 0; i < p->leaves.count; i++) {
        if (l[i].proc != OSK_AIPROC_USE_WEAPON || !leaf_runnable(qs, &tmp, &l[i])) continue;
        const OskRecPkaiInput *in = inputs_of(qs, p) + l[i].input_first;
        Spot sp, me;
        f32 rad;
        u32 r;
        memset(out, 0, sizeof *out);
        for (u32 j = 0; j < l[i].input_count; j++) {
            if (in[j].role != OSK_AIIN_ROLE_NONE) continue;
            if (in[j].kind == OSK_AIIN_LOCATION && in[j].sub != 12u /* near self */ && input_spot(qs, &tmp, &in[j], &sp, &r, &rad) &&
                (!ref_spot(qs, actor, &me) || !same_space(sp.world, sp.cell, me.world, me.cell) || dist2d(sp.pos, me.pos) > fmaxf(rad, USE_THERE))) return 0; /* on his way */
            if (in[j].kind == OSK_AIIN_SINGLE_REF && !tmp.target && input_spot(qs, &tmp, &in[j], &sp, &r, &rad) && r != actor) tmp.target = r;
        }
        if (!tmp.target) return 0;
        tmp.leaf = (u8)i;
        out->ref = actor, out->package = pack;
        use_says(qs, &tmp, out);
        return 1;
    }
    return 0;
}

int osk_quest_package_round(void *user, u32 pack, u32 actor, u32 *node, u32 *world, u32 *cell, f32 pos[4], f32 *stay) {
    OskQuestSys *qs = (OskQuestSys *)user;
    const OskRecPkai *p = qs ? pkai_of(qs, pack) : NULL;
    if (!p || !actor) return 0;
    AiActor tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.ref = actor, tmp.quest = p->quest, tmp.pkg = pack;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    u32 i = 0;
    while (i < p->leaves.count && !leaf_runnable(qs, &tmp, &l[i])) i++;
    if (i == p->leaves.count || l[i].proc != OSK_AIPROC_PATROL) return 0;
    tmp.leaf = (u8)i;
    Spot at, s;
    const u32 start = patrol_start(qs, &tmp, &at);
    if (!start || start == actor) return 0;
    const u32 after = linked_ref(qs, start, 0);
    const int post = !after || after == start || !ref_spot(qs, after, &s);
    u32 go = start;
    if (!*node && !post && patrol_says(qs, &tmp, PATROL_NEAREST)) go = patrol_nearest(qs, &tmp, start, &at);
    else if (*node && !post) {
        go = linked_ref(qs, *node, 0);
        if (!go || go == *node || !ref_spot(qs, go, &at)) go = start, ref_spot(qs, start, &at);
    }
    const OskRecAiRef *ar = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, go) : NULL;
    *node = go;
    *world = at.cell ? 0u : at.world, *cell = at.cell;
    memcpy(pos, at.pos, 12);
    pos[3] = ar ? ar->rot_z : 0.f;
    *stay = ar ? ar->param : 0.f;
    return post ? 2 : 1;
}

/* Tracked set: scene package actors first, then alias actors of running quests by quest priority (highest first),
 * up to OSK_Q_AI_MAX. Actors no longer wanted are dropped (OnPackageEnd when a package was running). */
static int want_add(u32 *want, u32 *n, u32 ref) {
    for (u32 i = 0; i < *n; i++) if (want[i] == ref) return 1;
    if (*n >= OSK_Q_AI_MAX) return 0;
    want[(*n)++] = ref;
    return 1;
}
/* Time-sliced AI actor scan (eliminates 6-8 ms every-60-frames spikes from synchronous scan() on Vita) with an
 * O(1) open-addressing ref status cache so actors referenced across multiple quests are validated once. */
#define SCAN_SEEN_CAP 1024u
#define SCAN_SEEN_MASK (SCAN_SEEN_CAP - 1u)
enum { SCAN_ST_NONE = 0, SCAN_ST_BAD = 1, SCAN_ST_WANT = 2, SCAN_ST_OK = 3 };
static struct {
    const OskQuestSys *qs;
    u32 nquest, nqapk, nqnpk;
    u8 active, stage; /* stage 0: qnpk, stage 1: qapk, stage 2: greeters + commit */
    u32 want[OSK_Q_AI_MAX], nwant;
    u32 qnpk_far[OSK_Q_AI_MAX], nqnpk_far;
    u32 late[OSK_Q_AI_MAX], nlate;
    u32 q_first[512], q_cnt[512], nq, qo, qj, last_slot;
    u32 qnpk_i;
    u32 seen_ref[SCAN_SEEN_CAP];
    u8 seen_st[SCAN_SEEN_CAP];
} s_scan;

static u32 scan_seen_slot(u32 ref) {
    u32 h = (ref * 2654435761u) & SCAN_SEEN_MASK;
    for (u32 step = 0; step < SCAN_SEEN_CAP; step++) {
        const u32 idx = (h + step) & SCAN_SEEN_MASK;
        if (!s_scan.seen_ref[idx] || s_scan.seen_ref[idx] == ref) return idx;
    }
    return SCAN_SEEN_CAP;
}

static u8 scan_seen_get(u32 ref) {
    const u32 idx = scan_seen_slot(ref);
    return (idx < SCAN_SEEN_CAP && s_scan.seen_ref[idx] == ref) ? s_scan.seen_st[idx] : SCAN_ST_NONE;
}

static void scan_seen_set(u32 ref, u8 st) {
    const u32 idx = scan_seen_slot(ref);
    if (idx < SCAN_SEEN_CAP) {
        s_scan.seen_ref[idx] = ref;
        s_scan.seen_st[idx] = st;
    }
}

static int scan_want_add(u32 ref) {
    if (scan_seen_get(ref) == SCAN_ST_WANT) return 1;
    if (s_scan.nwant >= OSK_Q_AI_MAX) return 0;
    s_scan.want[s_scan.nwant++] = ref;
    scan_seen_set(ref, SCAN_ST_WANT);
    return 1;
}

/* Returns 1 if actor is valid & eligible (caches result in s_scan.seen_st to skip repeat REFL walks). */
static int scan_actor_valid(OskQuestSys *qs, u32 ref) {
    const u8 st = scan_seen_get(ref);
    if (st == SCAN_ST_BAD) return 0;
    if (st == SCAN_ST_WANT || st == SCAN_ST_OK) return 1;
    if (!is_actor(qs, ref) || ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref)) {
        scan_seen_set(ref, SCAN_ST_BAD);
        return 0;
    }
    scan_seen_set(ref, SCAN_ST_OK);
    return 1;
}

/* An objective of it is open: the player waits for its people (Falion at dawn, VC01: priority 60 of many, he got no slot). */
static u32 scan_rank(const OskQuestSys *qs, u32 qi) {
    const OskRecQust *q = &qs->qrows[qi];
    u32 open = 0;
    for (u32 i = 0; i < q->objectives.count && !open; i++) {
        const u32 st = qs->obj_state[q->objectives.first + i];
        open = (st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED));
    }
    return q->priority + (open ? 256u : 0u);
}
static void scan_begin(OskQuestSys *qs) {
    s_scan.qs = qs;
    s_scan.nquest = qs->nquest;
    s_scan.nqapk = qs->nqapk;
    s_scan.nqnpk = qs->nqnpk;
    s_scan.active = 1;
    s_scan.stage = 0;
    s_scan.nwant = 0;
    s_scan.nqnpk_far = 0;
    s_scan.nlate = 0;
    s_scan.qnpk_i = 0;
    s_scan.nq = 0;
    s_scan.qo = 0;
    s_scan.qj = 0;
    s_scan.last_slot = 0xFFFFFFFFu;
    memset(s_scan.seen_ref, 0, sizeof s_scan.seen_ref);
    if (qs->t.scap && qs->t.scen)
        for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
            const SceneRun *r = &qs->scenes[k];
            const OskRecScen *s = r->scene ? (const OskRecScen *)osk_rec_find(qs->t.scen, r->scene) : NULL;
            if (!s) continue;
            const OskRecSceneAction *ac = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
            for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++) {
                if (ac[i].type != OSK_SCEN_ACT_PACKAGE || r->act[i] != SA_RUNNING || ac[i].actor < 0) continue;
                u32 f = osk_quest_alias_ref(qs, s->quest, (u32)ac[i].actor);
                if (f && !ref_dead(qs, f)) scan_want_add(f);
            }
        }
    /* T-QUEST8: who follows the player keeps its slot */
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        const AiActor *a = &qs->ai[i];
        if (a->ref && a->proc == OSK_AIPROC_FOLLOW && a->used && a->target == OSK_PLAYER_REF && !ref_dead(qs, a->ref) &&
            !osk_quest_ref_disabled(qs, a->ref)) scan_want_add(a->ref);
    }
    if (qs->player_ai_driven) scan_want_add(OSK_PLAYER_REF);
    for (u32 i = 0; s_orders_qs == qs && i < ORDERS_MAX; i++)
        if (s_orders[i].ref && s_orders[i].o.kind == OSK_QFO_INSTEAD && !ref_dead(qs, s_orders[i].ref)) scan_want_add(s_orders[i].ref);
    if (qs->nqapk) {
        u32 order[512], rank[512], n = 0;
        for (u32 i = 0; i < qs->nqapk; ) {
            const u32 qi = qs->qapk[i].qi;
            u32 end_i = i + 1u;
            while (end_i < qs->nqapk && qs->qapk[end_i].qi == qi) end_i++;
            if ((qs->qstate[qi].flags & QS_RUNNING) && n < 512u) {
                u32 k = n++;
                const u32 mine = scan_rank(qs, qi);
                while (k && rank[k - 1] < mine) {
                    order[k] = order[k - 1];
                    rank[k] = rank[k - 1];
                    s_scan.q_first[k] = s_scan.q_first[k - 1];
                    s_scan.q_cnt[k] = s_scan.q_cnt[k - 1];
                    k--;
                }
                order[k] = qi;
                rank[k] = mine;
                s_scan.q_first[k] = i;
                s_scan.q_cnt[k] = end_i - i;
            }
            i = end_i;
        }
        s_scan.nq = n;
    }
}

/* Its scene is over with nobody looking: it goes about its day from where it is (Urag, on his way to the college's roof as
 * MG04 ended, hung over the courtyard for the rest of the game, and nobody was in the Arcanaeum). */
static int is_rider(const OskQuestSys *qs, u32 ref);
static int own_day(OskQuestSys *qs, u32 ref) { /* no quest has a package for him now */
    AiActor a;
    u32 quest, scene;
    s16 act;
    u8 src;
    memset(&a, 0, sizeof a);
    a.ref = ref;
    (void)pick(qs, &a, &quest, &scene, &act, &src);
    return src == AI_SRC_NPC || src == AI_SRC_NONE;
}
static void let_go(OskQuestSys *qs, RefState *r, int by_day) {
    if (!r || r->form == OSK_PLAYER_REF || !(r->flags & RS_MOVED) || (r->flags & (RS_DYNAMIC | RS_DELETED)) || !qs->wf.let_go || is_rider(qs, r->form) || ref_dead(qs, r->form)) return;
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == r->form) return; /* (its cart leads it) */
    const int own = by_day && own_day(qs, r->form);
    for (u32 i = 0; i < qs->nqapk && !own; i++) /* (out of a slot, but with something to do yet: Erandur on his way out of the inn) */
        if (qs->alias_fill[qs->qapk[i].slot] == r->form && (qs->qstate[qs->qapk[i].qi].flags & QS_RUNNING)) return;
    if (qs->wf.let_go(qs->wf.user, r->form, r->pos, r->world, r->cell)) r->flags &= ~(u32)RS_MOVED;
}
/* Nobody walks him any more and it was his own day he went about, no script put him there: his schedule has him again. (Skulvar
 * was taken home for the night and stayed there for good: far from the player he got no slot, and in his house he is far.) */
static void back_to_schedule(OskQuestSys *qs, u32 ref) {
    RefState *r = osk_q_ref(qs, ref, 0);
    if (!r || (r->flags & (RS_MOVED | RS_DYNAMIC)) != RS_MOVED || RS_PLACE(r->flags) || osk_q_ref_loaded(qs, ref) || !osk_q_refl(qs, ref)) return;
    if (qs->wf.let_go) (void)qs->wf.let_go(qs->wf.user, ref, r->pos, r->world, r->cell); /* (from where he is: he had just gone through a door, #263) */
    r->flags &= ~(u32)RS_MOVED;
    osk_q_bump_enable_ref(qs, r->form);
}
void osk_quest_ref_went_on(OskQuestSys *qs, u32 ref) {
    RefState *r = qs && ref != OSK_PLAYER_REF ? osk_q_ref(qs, ref, 0) : NULL;
    if (!r || (r->flags & (RS_MOVED | RS_DYNAMIC | RS_DELETED)) != RS_MOVED || !osk_q_refl(qs, ref)) return;
    r->flags &= ~(u32)RS_MOVED;
    osk_q_bump_enable_ref(qs, r->form);
}
/* The same for him who has no row in the schedule, since all his packages keep him about the place he was put at in the editor:
 * the one of them that runs says where he belongs. */
static void home_again(OskQuestSys *qs, RefState *r) {
    const u32 ref = r->form, base = osk_q_ref_base(qs, ref);
    const OskRecRefLoc *home = osk_q_refl(qs, ref);
    const OskRecList *l = base && home && qs->t.npkg ? (const OskRecList *)osk_rec_find(qs->t.npkg, base) : NULL;
    if (!l || is_rider(qs, ref) || !own_day(qs, ref)) return;
    const u32 *e = osk_rec_list(qs->t.npkg, *l, 1);
    u32 pkg = 0, world = 0, cell = 0;
    for (u32 j = 0; j < l->count && !pkg; j++) if (pkg_ok(qs, e[j], 0, ref, 1)) pkg = e[j];
    f32 pos[3];
    if (!pkg || !osk_quest_package_target(qs, pkg, ref, &world, &cell, pos)) {
        const OskRecPkai *p = pkg ? pkai_of(qs, pkg) : NULL;
        int editor = 0;
        for (u32 i = 0; p && i < p->leaves.count && !editor; i++) {
            const OskRecPkaiLeaf *lf = &leaves_of(qs, p)[i];
            const OskRecPkaiInput *in = inputs_of(qs, p) + lf->input_first;
            for (u32 k = 0; k < lf->input_count; k++) editor |= in[k].kind == OSK_AIIN_LOCATION && in[k].sub == OSK_PLOC_NEAR_EDITOR;
        }
        if (!editor) return; /* (wherever he is) */
        world = home->cell ? 0u : home->world, cell = home->cell;
        memcpy(pos, home->pos, sizeof pos);
    }
    if (cell ? r->cell == cell : !r->cell && r->world == world && dist2d(r->pos, pos) < 4096.f) return; /* there he is */
    if (cell ? home->cell == cell : !home->cell && home->world == world) r->flags &= ~(u32)RS_MOVED, osk_q_bump_enable_ref(qs, ref);
    else osk_quest_ref_place(qs, ref, pos, 0.f, world, cell);
}
/* ---------------------------------------------------------------- those without a slot
 * With the DLCs some 250 people in aliases have packages, and there are OSK_Q_AI_MAX slots. Those of the lesser quests who are far
 * from the player got none and stood where the last one had them for the rest of the game: the adopted child out in front of the
 * house from noon on, the steward, bards and caravans wherever they were seen last. They are asked in turn what they would be at
 * now, and are there: nobody sees how. Who would be near the player gets a slot and comes on foot. */
#define TURN_EVERY_S 0.25f
#define TURN_LOOKS 16u /* entries looked through per update */
#define TURN_COMING 8u
static struct {
    const OskQuestSys *qs;
    u32 i, left; /* left: entries of the round after the player waited, slept or travelled: all of them soon */
    f32 wait;
    u32 coming[TURN_COMING], n_coming;
} s_turn;
static int near_spot(const OskQuestSys *qs, const f32 pos[3], u32 world, u32 cell) {
    return same_space(world, cell, qs->player_world, qs->player_cell) && (cell || dist2d(pos, qs->player_pos) < SCAN_NEAR);
}
static int is_coming(OskQuestSys *qs, u32 ref) {
    if (s_turn.qs != qs) return 0;
    for (u32 i = 0; i < TURN_COMING; i++) if (s_turn.coming[i] == ref) {
        const AiActor *a = ai_find(qs, ref);
        if (!a || !a->pkg || (a->kind == OSK_QAI_DIR_GOTO || a->kind == OSK_QAI_DIR_USE ? near_spot(qs, a->goal, a->goal_world, a->goal_cell) : 0)) return 1;
        s_turn.coming[i] = 0;
    }
    return 0;
}
static void turn_of(OskQuestSys *qs, u32 ref) {
    AiActor a;
    Spot cur;
    u32 quest, scene;
    s16 act;
    u8 src;
    if (!ref_spot(qs, ref, &cur) || near_spot(qs, cur.pos, cur.world, cur.cell) || in_body(qs, ref) || is_rider(qs, ref) ||
        osk_quest_actor_restrained(qs, ref)) return;
    for (u32 i = 0; i < qs->ntethers; i++) if (qs->tethers[i].horse == ref) return;
    memset(&a, 0, sizeof a);
    a.ref = ref;
    a.pkg = pick(qs, &a, &quest, &scene, &act, &src);
    a.quest = quest, a.src = src;
    const OskRecPkai *p = a.pkg && src == AI_SRC_ALIAS ? pkai_of(qs, a.pkg) : NULL;
    if (!p || ai_flies(qs, &a)) return;
    const u32 l = select_runnable_leaf(qs, &a, p, 0u);
    if (l >= p->leaves.count) return;
    switch (leaves_of(qs, p)[l].proc) {
    case OSK_AIPROC_TRAVEL: case OSK_AIPROC_SANDBOX: case OSK_AIPROC_WANDER: case OSK_AIPROC_SIT: case OSK_AIPROC_SLEEP: case OSK_AIPROC_EAT:
    case OSK_AIPROC_USE_IDLE_MARKER: case OSK_AIPROC_WAIT: case OSK_AIPROC_HOLD_POSITION: case OSK_AIPROC_GUARD: case OSK_AIPROC_PATROL: break;
    default: return;
    }
    a.leaf = (u8)l;
    leaf_begin(qs, &a);
    dismount(qs, &a);
    if (a.here || a.target == OSK_PLAYER_REF) return;
    if (a.proc == OSK_AIPROC_PATROL && a.node && s_turn.left && same_space(cur.world, cur.cell, a.goal_world, a.goal_cell) && dist2d(cur.pos, a.goal) <= a.radius) { /* there: on to the next marker of his round, one an hour (about what he would walk) */
        Spot s;
        u32 next = linked_ref(qs, a.node, 0);
        if ((!next || next == a.node || !ref_spot(qs, next, &s)) && (next = patrol_says(qs, &a, PATROL_REPEATS) ? patrol_start(qs, &a, &s) : 0) == 0) return;
        a.node = next;
        memcpy(a.goal, s.pos, 12);
        a.goal_world = s.world, a.goal_cell = s.cell;
        round_at(qs, &a);
    }
    if (same_space(cur.world, cur.cell, a.goal_world, a.goal_cell) && dist2d(cur.pos, a.goal) <= a.radius) return;
    const RefState *r = osk_q_ref(qs, ref, 0);
    if (r && (r->flags & RS_MOVED) && same_space(r->world, r->cell, a.goal_world, a.goal_cell) && dist2d(r->pos, a.goal) <= a.radius) return;
    if (near_spot(qs, a.goal, a.goal_world, a.goal_cell)) {
        if (!is_coming(qs, ref)) s_turn.coming[s_turn.n_coming++ % TURN_COMING] = ref;
        return;
    }
    set_logical(qs, ref, a.goal, a.goal_world, a.goal_cell);
    osk_q_bump_enable_ref(qs, ref);
    if (quest_trace_on()) OSK_LOGI("TRACE turn %08X package %08X is at (%.0f %.0f) world %08X cell %08X", (unsigned)ref, (unsigned)a.pkg, (double)a.goal[0],
                                   (double)a.goal[1], (unsigned)a.goal_world, (unsigned)a.goal_cell);
}
static void turns_step(OskQuestSys *qs, f32 dt) {
    if (s_turn.qs != qs) { memset(&s_turn, 0, sizeof s_turn); s_turn.qs = qs; }
    if (!qs->nqapk || qs->ai_st.tracked < OSK_Q_AI_MAX) { s_turn.left = 0; return; } /* (everybody has one) */
    if (qs->turns_due && qs->skipped_t < 2.f) qs->turns_due = 0, s_turn.left = qs->nqapk; /* (the clock has the new hour) */
    if (s_turn.i >= qs->nqapk) s_turn.i = 0;
    if ((s_turn.wait -= dt) > 0.f && !s_turn.left) return;
    for (u32 n = 0; n < TURN_LOOKS; n++) {
        const u32 i = s_turn.i;
        s_turn.i = i + 1u < qs->nqapk ? i + 1u : 0u;
        if (s_turn.left) s_turn.left--;
        if (i && qs->qapk[i].slot == qs->qapk[i - 1u].slot) continue;
        const u32 f = qs->alias_fill[qs->qapk[i].slot];
        if (!f || f == OSK_PLAYER_REF || !(qs->qstate[qs->qapk[i].qi].flags & QS_RUNNING) || ai_find(qs, f)) continue;
        if (!is_actor(qs, f) || ref_dead(qs, f) || osk_quest_ref_disabled(qs, f)) continue;
        turn_of(qs, f);
        s_turn.wait = TURN_EVERY_S;
        break;
    }
}
/* A script puts somebody down once, and from there his day goes on. Whom the player sees has walked off by himself (went_on in actor.c);
 * who was left behind there, or on his way home, goes on when an hour has passed: the bride stood on the road from the temple, or in
 * it, until the player came back. Nobody who has something to do in a running quest, or is held there. */
static void put_step(OskQuestSys *qs) {
    const u64 t0 = osk_time_us();
    for (u32 n = 0; qs->put_i && n < 256u; n++) {
        if (!qs->repeatable && n && osk_time_us() - t0 > 250u) return; /* (the rest with the next updates) */
        if (--qs->put_i >= qs->ref_cap) continue;
        RefState *r = &qs->refs[qs->put_i];
        const u32 f = r->form;
        if (!f || !(r->flags & RS_MOVED) || !RS_PLACE(r->flags) || osk_q_ref_loaded(qs, f) || near_spot(qs, r->pos, r->world, r->cell) || !is_actor(qs, f) ||
            ai_find(qs, f) || osk_quest_ref_disabled(qs, f) || osk_quest_actor_restrained(qs, f) || osk_quest_actor_in_scene(qs, f)) continue;
        let_go(qs, r, 1);
        if (r->flags & RS_MOVED) home_again(qs, r);
        if (quest_trace_on() && !(r->flags & RS_MOVED)) OSK_LOGI("TRACE put %08X goes on with its day from (%.0f %.0f) world %08X cell %08X", (unsigned)f,
                                                                 (double)r->pos[0], (double)r->pos[1], (unsigned)r->world, (unsigned)r->cell);
    }
}
static void scan_step(OskQuestSys *qs) {
    if (!s_scan.active || s_scan.qs != qs || s_scan.nquest != qs->nquest || s_scan.nqapk != qs->nqapk ||
        s_scan.nqnpk != qs->nqnpk) {
        s_scan.active = 0;
        return;
    }
    const u64 t0 = osk_time_us();
    const int timed = !qs->repeatable;
    /* Stage 0: qnpk_want_split (alias actors with quest-relevant NPC packages) */
    if (s_scan.stage == 0) {
        while (s_scan.qnpk_i < qs->nqnpk && s_scan.nwant < OSK_Q_AI_MAX) {
            const u32 i = s_scan.qnpk_i++;
            if (!(qs->qstate[qs->qnpk[i].qi].flags & QS_RUNNING)) continue;
            const u32 f = qs->alias_fill[qs->qnpk[i].slot];
            if (!f || f == OSK_PLAYER_REF || scan_seen_get(f) == SCAN_ST_WANT || !scan_actor_valid(qs, f)) continue;
            Spot sp;
            const int here = ref_spot(qs, f, &sp) && same_space(sp.world, sp.cell, qs->player_world, qs->player_cell) &&
                             (sp.cell || dist2d(sp.pos, qs->player_pos) < SCAN_NEAR);
            if (here) {
                if (!scan_want_add(f)) break;
            } else if (s_scan.nqnpk_far < OSK_Q_AI_MAX) {
                want_add(s_scan.qnpk_far, &s_scan.nqnpk_far, f);
            }
            if (timed && (i & 7u) == 7u && (osk_time_us() - t0) >= 350u) return;
        }
        /* issue #10: NPCs in no alias whose own package is a force greet now (Whiterun's gate guard). Only those near the
         * player, so few; before the alias actors elsewhere, which fill every slot by then (the guard never got one: MQ102
         * stood at the locked gate) */
        const u32 had = s_scan.nwant;
        greeters_want(qs, s_scan.want, &s_scan.nwant);
        for (u32 k = had; k < s_scan.nwant; k++) scan_seen_set(s_scan.want[k], SCAN_ST_WANT);
        s_scan.stage = 1;
        if (timed && (osk_time_us() - t0) >= 350u) return;
    }
    /* Stage 1: running quests' alias packages in quest-priority order */
    if (s_scan.stage == 1) {
        while (s_scan.qo < s_scan.nq && s_scan.nwant < OSK_Q_AI_MAX) {
            const u32 first = s_scan.q_first[s_scan.qo], cnt = s_scan.q_cnt[s_scan.qo];
            while (s_scan.qj < cnt) {
                const u32 j = s_scan.qj++;
                const u32 slot = qs->qapk[first + j].slot;
                if (slot == s_scan.last_slot) continue;
                s_scan.last_slot = slot;
                const u32 f = qs->alias_fill[slot];
                if (!f || (f == OSK_PLAYER_REF && !qs->player_ai_driven)) continue;
                if (scan_seen_get(f) == SCAN_ST_WANT || !scan_actor_valid(qs, f)) continue;
                if (s_scan.nwant < OSK_Q_AI_MAX - SCAN_NEAR_SLOTS) { scan_want_add(f); continue; }
                Spot sp;
                const int near_player = f == OSK_PLAYER_REF || is_coming(qs, f) || (ref_spot(qs, f, &sp) && same_space(sp.world, sp.cell, qs->player_world, qs->player_cell) &&
                                                                dist2d(sp.pos, qs->player_pos) < SCAN_NEAR);
                if (near_player) { if (!scan_want_add(f)) break; }
                else want_add(s_scan.late, &s_scan.nlate, f);
                if (timed && (j & 7u) == 7u && (osk_time_us() - t0) >= 350u) return;
            }
            if (s_scan.qj >= cnt) {
                s_scan.qo++;
                s_scan.qj = 0;
                s_scan.last_slot = 0xFFFFFFFFu;
            }
            if (timed && (osk_time_us() - t0) >= 350u) return;
        }
        for (u32 k = 0; k < s_scan.nlate; k++) if (!scan_want_add(s_scan.late[k])) break;
        for (u32 k = 0; k < s_scan.nqnpk_far; k++) if (!scan_want_add(s_scan.qnpk_far[k])) break;
        s_scan.stage = 2;
        if (timed && (osk_time_us() - t0) >= 350u) return;
    }
    /* Stage 2: atomic commit to qs->ai[] */
    int dropped = 0;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        AiActor *a = &qs->ai[i];
        if (!a->ref) continue;
        int keep = 0;
        for (u32 k = 0; k < s_scan.nwant && !keep; k++) keep = s_scan.want[k] == a->ref;
        if (keep) continue;
        if (a->pkg && !a->done) send_pkg_event(qs, a, qs->n_onpackageend, a->pkg);
        dismount(qs, a);
        on_with_his_day(qs, a);
        RefState *was = osk_q_ref(qs, a->ref, 0);
        if (a->src == AI_SRC_NPC && was && RS_PLACE(was->flags) && !osk_q_ref_loaded(qs, a->ref)) let_go(qs, was, 1); /* (on from where a script had put it) */
        else if (a->src == AI_SRC_NPC || a->src == AI_SRC_NONE) back_to_schedule(qs, a->ref);
        else if (!ai_flies(qs, a)) let_go(qs, osk_q_ref(qs, a->ref, 0), 0);
        memset(a, 0, sizeof *a);
        qs->ai_ref[i] = 0;
        qs->ai_st.tracked--;
        dropped = 1;
    }
    if (dropped) ai_hash_rebuild(qs);
    for (u32 k = 0; k < s_scan.nwant; k++) {
        AiActor *a = ai_add(qs, s_scan.want[k]);
        if (a) a->seen = 1;
    }
    if (qs->let_go_due) { /* a save from before they were let go: those who only ever walked to where they are, no script put them there */
        qs->let_go_due = 0;
        for (u32 i = 0; i < qs->ref_cap; i++) {
            RefState *r = &qs->refs[i];
            if (r->form && (r->flags & RS_MOVED) && !RS_PLACE(r->flags) && is_actor(qs, r->form) && !ai_find(qs, r->form)) let_go(qs, r, 0);
        }
    }
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) qs->ai[i].mounted = 0;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        AiActor *a = &qs->ai[i];
        if (a->mount && (ref_dead(qs, a->mount) || osk_quest_ref_disabled(qs, a->mount))) a->mount = 0, a->on_dragon = 0;
        if (a->ref && a->mount && !a->on_dragon) set_mounted(qs, a->mount, 1);
    }
    s_scan.active = 0;
}

/* ---------------------------------------------------------------- load events of scripted aliases */
static void load_event(OskQuestSys *qs, const AiLoad *l, int loaded) {
    u32 names[3];
    u32 n = 0;
    if (loaded) {
        if (!osk_quest_ref_disabled(qs, l->ref)) names[n++] = qs->n_onload;
        names[n++] = qs->n_oncellload;
        names[n++] = qs->n_oncellattach;
    }
    else {
        names[n++] = qs->n_onunload;
        names[n++] = qs->n_oncelldetach;
        for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) { /* its animations are gone with it; who waits for one of them hears so */
            const AiAnimReg *g = &qs->anim[i];
            if (!g->name || g->sender != l->ref) continue;
            const OskScriptValue a[2] = {osk_script_obj(l->ref, 0), osk_script_string(qs->vm, qs->anim_names[i])};
            osk_script_send_event(qs->vm, g->recv, osk_script_name(qs->vm, "onanimationeventunregistered"), a, 2);
        }
    }
    for (u32 i = 0; i < n; i++) {
        if (names[i] == OSK_SCR_NONE) continue;
        osk_script_send_event(qs->vm, osk_script_obj(l->quest, (u16)(l->alias + 1)), names[i], NULL, 0);
    }
    if (loaded) qs->ai_st.load_events++; else qs->ai_st.unload_events++;
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE load %s quest %s alias %u ref %08X", loaded ? "on" : "off", osk_quest_edid(qs, l->quest), l->alias, l->ref);
}
/* T-QUEST7: Actor.OnLocationChange for NPC aliases (MQ203EsbernScript: Esbern reaching Sky Haven Temple). The player's
 * comes from osk_quest_player_changed_location; here an actor whose alias script handles the event is watched at the
 * load scan's pace. */
/* Cached per-quest bind lookup + per-AiLoad OnLocationChange handler check (eliminates 333+ binary searches and
 * hundreds of VM handler lookups per second inside load_pass_step). */
#define QBIND_CACHE_MAX 2048u
static struct {
    const OskQuestSys *qs;
    const void *bind;
    u32 nquest;
    const OskScrBindForm *bf[QBIND_CACHE_MAX];
} s_qbind;
static const OskScrBindForm *qbind_of(const OskQuestSys *qs, u32 qi) {
    if (qi >= QBIND_CACHE_MAX) return osk_script_bindings_find(qs->bind, qs->qkeys[qi]);
    if (s_qbind.qs != qs || s_qbind.bind != qs->bind || s_qbind.nquest != qs->nquest) {
        s_qbind.qs = qs;
        s_qbind.bind = qs->bind;
        s_qbind.nquest = qs->nquest;
        const u32 lim = qs->nquest < QBIND_CACHE_MAX ? qs->nquest : QBIND_CACHE_MAX;
        for (u32 i = 0; i < lim; i++) s_qbind.bf[i] = osk_script_bindings_find(qs->bind, qs->qkeys[i]);
    }
    return s_qbind.bf[qi];
}
static struct {
    const OskQuestSys *qs;
    const void *vm;
    u32 n_onloc;
    u32 quest[OSK_Q_LOAD_MAX];
    u16 alias[OSK_Q_LOAD_MAX];
    u8 handles[OSK_Q_LOAD_MAX]; /* 0 unknown, 1 no, 2 yes */
} s_loc_h;
static void loc_step(OskQuestSys *qs, AiLoad *l) {
    if (qs->n_onlocchange == OSK_SCR_NONE) return;
    if (s_loc_h.qs != qs || s_loc_h.vm != qs->vm || s_loc_h.n_onloc != qs->n_onlocchange) {
        memset(&s_loc_h, 0, sizeof s_loc_h);
        s_loc_h.qs = qs;
        s_loc_h.vm = qs->vm;
        s_loc_h.n_onloc = qs->n_onlocchange;
    }
    const u32 idx = (u32)(l - qs->load);
    const OskScriptValue self = osk_script_obj(l->quest, (u16)(l->alias + 1));
    int handles;
    if (idx < OSK_Q_LOAD_MAX && s_loc_h.handles[idx] && s_loc_h.quest[idx] == l->quest && s_loc_h.alias[idx] == l->alias) {
        handles = s_loc_h.handles[idx] == 2u;
    } else {
        handles = osk_script_handles(qs->vm, self, qs->n_onlocchange);
        if (idx < OSK_Q_LOAD_MAX) {
            s_loc_h.quest[idx] = l->quest;
            s_loc_h.alias[idx] = l->alias;
            s_loc_h.handles[idx] = (u8)(handles ? 2u : 1u);
        }
    }
    if (!handles) return;
    const u32 loc = osk_q_ref_location(qs, l->ref), old = l->loc;
    const int known = l->loc_known;
    l->loc = loc;
    l->loc_known = 1;
    if (!known || loc == old) return;
    const OskScriptValue a[2] = {osk_script_obj(old, 0), osk_script_obj(loc, 0)};
    osk_script_send_event(qs->vm, self, qs->n_onlocchange, a, 2);
    if (quest_trace_on()) OSK_LOGI("TRACE location %s alias %u ref %08X: %08X -> %08X", osk_quest_edid(qs, l->quest), l->alias, l->ref, (unsigned)old, (unsigned)loc);
}
#define LOAD_EVENTS_PER_SCAN 24 /* transitions per update (<= 3 VM events each): a new game loads ~300 at once */
#define LOAD_PASS_FRAMES 24     /* T-QSPIKE: spread load pass across 24 frames (~0.4 s at 60 Hz) to eliminate 3-5 ms AI spikes */
/* Starts a pass over the running quests' scripted aliases (every AI_SCAN_PERIOD); load_pass_step walks it. */
static void load_pass_begin(OskQuestSys *qs) {
    if (!qs->bind) return;
    for (u32 i = 0; i < qs->nload; i++) qs->load[i].seen = 0;
    qs->load_qi = 0;
    qs->load_cur = 0;
    qs->load_backlog = 0;
    qs->load_active = 1;
}
static void load_pass_step(OskQuestSys *qs) {
    if (!qs->load_active) return;
    u32 sent = 0;
    const u64 t_lp0 = osk_time_us();
    const u32 end = qs->load_qi + qs->nquest / LOAD_PASS_FRAMES + 1 < qs->nquest ? qs->load_qi + qs->nquest / LOAD_PASS_FRAMES + 1 : qs->nquest;
    const int assume = qs->cfg.assume_loaded != 0;
    const s32 px = (s32)floorf(qs->player_pos[0] * (1.f / 4096.f));
    const s32 py = (s32)floorf(qs->player_pos[1] * (1.f / 4096.f));
    const s32 dr = (s32)qs->cfg.detail_radius;
    u32 cur = qs->load_cur; /* entries were appended in this walk order: the next one usually matches */
    u32 qi = qs->load_qi;
    for (; qi < end; qi++) {
        if (qi > qs->load_qi && !qs->repeatable && (osk_time_us() - t_lp0) >= 350u) break;
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskScrBindForm *bf = qbind_of(qs, qi);
        if (!bf) continue;
        const OskRecQust *qr = &qs->qrows[qi];
        const OskRecQuestAlias *qa = qr->aliases.count ? (const OskRecQuestAlias *)osk_q_list(qs->t.qust, qr->aliases, 16) : NULL;
        const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off);
        for (u32 k = 0; k < bf->attach_count; k++) {
            if (!at[k].alias) continue;
            u32 alias = (u32)at[k].alias - 1u, quest = qs->qkeys[qi];
            AiLoad *l = NULL;
            if (cur < qs->nload && qs->load[cur].quest == quest && qs->load[cur].alias == alias) l = &qs->load[cur++];
            for (u32 i = 0; i < qs->nload && !l; i++)
                if (qs->load[i].quest == quest && qs->load[i].alias == alias) l = &qs->load[i], cur = i + 1;
            if (!l) {
                if (qs->nload >= OSK_Q_LOAD_MAX) {
                    static int told;
                    if (!told++) OSK_LOGW("quest AI: more than %u aliases wait for load events: %s hears none", (u32)OSK_Q_LOAD_MAX, osk_quest_edid(qs, quest));
                    continue;
                }
                l = &qs->load[qs->nload++];
                memset(l, 0, sizeof *l);
                l->quest = quest;
                l->alias = (u16)alias;
            }
            if (l->seen) continue; /* several scripts on one alias: one state */
            l->seen = 1;
            /* Direct alias lookup via already-known qi (avoids binary searching qs->qkeys per alias). */
            u32 ref = 0;
            if (qa) {
                for (u32 ai = 0; ai < qr->aliases.count; ai++) {
                    if (qa[ai].id == alias) { ref = qs->alias_fill[qr->aliases.first + ai]; break; }
                }
            }
            /* emptied or given to another: nobody hears OnUnload for that, the reference is still there (the carriage's seat
             * is let go as the player climbs in: an OnUnload then would forget where the ride was going) */
            if (ref != l->ref) { l->ref = ref; l->loaded = 0; l->loc_known = 0; }
            static struct { const OskQuestSys *qs; const void *refl; u32 ref; const OskRecRefLoc *rl; } s_load_rl[OSK_Q_LOAD_MAX];
            const u32 lidx = (u32)(l - qs->load);
            const OskRecRefLoc *rl = NULL;
            if (ref && ref != OSK_PLAYER_REF) {
                if (lidx < OSK_Q_LOAD_MAX && s_load_rl[lidx].qs == qs && s_load_rl[lidx].refl == qs->t.refl &&
                    s_load_rl[lidx].ref == ref) {
                    rl = s_load_rl[lidx].rl;
                } else {
                    rl = osk_q_refl(qs, ref);
                    if (lidx < OSK_Q_LOAD_MAX) {
                        s_load_rl[lidx].qs = qs;
                        s_load_rl[lidx].refl = qs->t.refl;
                        s_load_rl[lidx].ref = ref;
                        s_load_rl[lidx].rl = rl;
                    }
                }
            }
            /* refs with a known placement, and those the quest or a script made (the prisoners of the war's fort, CWMission04 15) */
            const RefState *made = !rl && ref && ref != OSK_PLAYER_REF ? osk_q_ref(qs, ref, 0) : NULL;
            if (!rl && !(made && made->flags & RS_DYNAMIC)) continue;
            if (rl ? (rl->flags & OSK_REFL_ACTOR) != 0 : is_actor(qs, ref)) loc_step(qs, l);
            int now;
            if (assume) {
                now = 1;
            } else if (made) {
                now = osk_q_ref_loaded(qs, ref);
            } else {
                const RefState *rs = osk_q_ref(qs, ref, 0);
                if ((rs && (rs->flags & RS_MOVED)) || osk_q_kv(qs, KV_INCONT, ref, 0, 0)) {
                    now = osk_q_ref_loaded(qs, ref);
                } else if (rl->cell) {
                    now = rl->cell == qs->player_cell;
                } else if (rl->world != qs->player_world || qs->player_cell) {
                    now = 0;
                } else {
                    const s32 gx = (s32)floorf(rl->pos[0] * (1.f / 4096.f));
                    const s32 gy = (s32)floorf(rl->pos[1] * (1.f / 4096.f));
                    now = gx >= px - dr && gx <= px + dr && gy >= py - dr && gy <= py + dr;
                }
            }
            if (now != l->loaded) {
                if (sent >= LOAD_EVENTS_PER_SCAN) { qs->load_backlog = 1; continue; } /* next pass */
                sent++;
                l->loaded = (u8)now;
                load_event(qs, l, now);
            }
        }
    }
    qs->load_qi = qi;
    qs->load_cur = cur;
    if (qi < qs->nquest) return;
    for (u32 i = 0; i < qs->nload;) { /* entries of quests that stopped (or lost the script) */
        if (qs->load[i].seen) { i++; continue; }
        qs->load[i] = qs->load[--qs->nload];
    }
    qs->load_active = 0;
    if (qs->load_backlog) load_pass_begin(qs); /* transitions over the cap: walk again from the next update */
}

/* ---------------------------------------------------------------- triggers */
static int trig_disabled(OskQuestSys *qs, u32 form, const OskRecTrig *t) {
    const RefState *r = osk_q_ref(qs, form, 0);
    if (osk_q_ref_gone(qs, form)) return 1;
    if (r && (r->flags & RS_DISABLED_SET)) return (r->flags & RS_DISABLED) != 0;
    if (osk_q_refl(qs, form)) return osk_quest_ref_disabled(qs, form);
    if (!t->enable_parent) return (t->flags & OSK_TRIG_F_INITIALLY_DISABLED) != 0;
    int parent = osk_quest_ref_disabled(qs, t->enable_parent);
    return (t->enable_flags & 1) ? !parent : parent;
}
u32 osk_quest_nav_cuts(OskQuestSys *qs, u32 world, u32 cell, const f32 at[3], f32 reach, OskQuestNavCut *out, u32 max) {
    if (!qs || !qs->t.ncut) return 0;
    const OskRecTableHeader *h = th(qs->t.ncut);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.ncut + h->keys_offset);
    const OskRecTrig *rows = (const OskRecTrig *)((const u8 *)qs->t.ncut + h->rows_offset);
    u32 n = 0;
    for (u32 i = 0; i < h->count && n < max; i++) {
        const OskRecTrig *t = &rows[i];
        if (cell ? t->cell != cell : t->cell || t->world != world) continue;
        if (!cell && (fabsf(t->pos[0] - at[0]) > reach || fabsf(t->pos[1] - at[1]) > reach)) continue;
        if (trig_disabled(qs, keys[i], t)) continue;
        out[n].ref = keys[i];
        memcpy(out[n].pos, t->pos, 12), memcpy(out[n].half, t->half, 12);
        out[n].axis[0] = t->rot[0], out[n].axis[1] = t->rot[3]; /* (they stand upright, or nearly) */
        n++;
    }
    return n;
}
static int trig_inside(const OskRecTrig *t, const f32 p[3]) {
    f32 d[3] = {p[0] - t->pos[0], p[1] - t->pos[1], p[2] - t->pos[2]};
    u32 shape = t->flags >> 16;
    if (shape == OSK_TRIG_SPHERE) return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= (t->half[0] + 32.f) * (t->half[0] + 32.f);
    f32 l[3];
    for (int j = 0; j < 3; j++) l[j] = t->rot[0 * 3 + j] * d[0] + t->rot[1 * 3 + j] * d[1] + t->rot[2 * 3 + j] * d[2];
    return fabsf(l[0]) <= t->half[0] + 16.f && fabsf(l[1]) <= t->half[1] + 16.f && fabsf(l[2]) <= t->half[2] + 64.f;
}
/* Swept segment [p0, p1] intersection against a trigger volume so fast sprinting or a hitching frame can never
 * tunnel through thin triggers (e.g. MQ101DragonAttack 001095d8 half=27u, 00107a90 half=44u, 000e151b half=80u). */
static int trig_inside_seg(const OskRecTrig *t, const f32 p0[3], const f32 p1[3]) {
    if (!p0) return trig_inside(t, p1);
    const f32 sx = p1[0] - p0[0], sy = p1[1] - p0[1], sz = p1[2] - p0[2];
    const f32 len2 = sx * sx + sy * sy + sz * sz;
    if (len2 < 4.f || len2 > 2048.f * 2048.f) return trig_inside(t, p1); /* stationary or teleport: test endpoint */
    u32 shape = t->flags >> 16;
    if (shape == OSK_TRIG_SPHERE) {
        const f32 r = t->half[0] + 32.f;
        const f32 vx = t->pos[0] - p0[0], vy = t->pos[1] - p0[1], vz = t->pos[2] - p0[2];
        f32 u = (vx * sx + vy * sy + vz * sz) / len2;
        if (u < 0.f) u = 0.f;
        else if (u > 1.f) u = 1.f;
        const f32 dx = p0[0] + sx * u - t->pos[0], dy = p0[1] + sy * u - t->pos[1], dz = p0[2] + sz * u - t->pos[2];
        return dx * dx + dy * dy + dz * dz <= r * r;
    }
    const f32 d0[3] = {p0[0] - t->pos[0], p0[1] - t->pos[1], p0[2] - t->pos[2]};
    const f32 d1[3] = {p1[0] - t->pos[0], p1[1] - t->pos[1], p1[2] - t->pos[2]};
    const f32 pad[3] = {16.f, 16.f, 64.f};
    f32 tmin = 0.f, tmax = 1.f;
    for (int j = 0; j < 3; j++) {
        const f32 a = t->rot[0 * 3 + j] * d0[0] + t->rot[1 * 3 + j] * d0[1] + t->rot[2 * 3 + j] * d0[2];
        const f32 b = t->rot[0 * 3 + j] * d1[0] + t->rot[1 * 3 + j] * d1[1] + t->rot[2 * 3 + j] * d1[2];
        const f32 e = t->half[j] + pad[j];
        const f32 dir = b - a;
        if (fabsf(dir) < 1e-5f) {
            if (fabsf(a) > e) return 0;
        } else {
            f32 t0 = (-e - a) / dir, t1 = (e - a) / dir;
            if (t0 > t1) { f32 tmp = t0; t0 = t1; t1 = tmp; }
            if (t0 > tmin) tmin = t0;
            if (t1 < tmax) tmax = t1;
            if (tmin > tmax) return 0;
        }
    }
    return 1;
}
/* Grid of trigger volumes: (space, 4096-unit cell) -> rows; interiors use cell (0, 0) of their space. */
#define TRIG_CELL 4096.f
#define TRIG_CELL2 65536.f /* second level for volumes wider than 2x2 cells (stored with gx/gy + TRIG_L2) */
#define TRIG_L2 20000
#define TRIG_BIG (-32768)
static u32 space_key(u32 world, u32 cell) { return cell ? cell : (world | 0x80000000u); }
static int tcell_cmp(const AiTrigCell *a, u32 space, s16 gx, s16 gy) {
    if (a->space != space) return a->space < space ? -1 : 1;
    if (a->gx != gx) return a->gx < gx ? -1 : 1;
    if (a->gy != gy) return a->gy < gy ? -1 : 1;
    return 0;
}
static void trig_grid_build(OskQuestSys *qs) {
    qs->ntrig_grid = 0;
    if (!qs->t.trig) return;
    const OskRecTableHeader *h = th(qs->t.trig);
    u32 dropped = 0;
    for (u32 i = 0; i < h->count; i++) {
        const OskRecTrig *t = trig_at(qs, i, NULL);
        u32 sp = space_key(t->world, t->cell);
        const f32 around = sqrtf(t->half[0] * t->half[0] + t->half[1] * t->half[1] + t->half[2] * t->half[2]) + 96.f;
        f32 r = t->cell ? 0.f : around;
        s32 x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        if (!t->cell) {
            x0 = (s32)floorf((t->pos[0] - r) / TRIG_CELL), x1 = (s32)floorf((t->pos[0] + r) / TRIG_CELL);
            y0 = (s32)floorf((t->pos[1] - r) / TRIG_CELL), y1 = (s32)floorf((t->pos[1] + r) / TRIG_CELL);
            if ((x1 - x0 + 1) * (y1 - y0 + 1) > 4) {
                x0 = (s32)floorf((t->pos[0] - r) / TRIG_CELL2) + TRIG_L2, x1 = (s32)floorf((t->pos[0] + r) / TRIG_CELL2) + TRIG_L2;
                y0 = (s32)floorf((t->pos[1] - r) / TRIG_CELL2) + TRIG_L2, y1 = (s32)floorf((t->pos[1] + r) / TRIG_CELL2) + TRIG_L2;
                if ((x1 - x0 + 1) * (y1 - y0 + 1) > 4) x0 = x1 = y0 = y1 = TRIG_BIG; /* huge: checked from anywhere in its space */
            }
        }
        for (s32 x = x0; x <= x1; x++)
            for (s32 y = y0; y <= y1; y++) {
                if (qs->ntrig_grid >= OSK_Q_TRIG_GRID) { dropped++; continue; }
                AiTrigCell c = {sp, (s16)x, (s16)y, i, t->pos[0], t->pos[1], around * around};
                u32 k = qs->ntrig_grid++;
                while (k && tcell_cmp(&qs->trig_grid[k - 1], c.space, c.gx, c.gy) > 0) { qs->trig_grid[k] = qs->trig_grid[k - 1]; k--; }
                qs->trig_grid[k] = c;
            }
    }
    if (dropped) OSK_LOGW("quest AI: trigger grid full, %u volume cells dropped", dropped);
}
/* Rows of the grid cell (space, gx, gy): [*first, *first + return) */
static u32 trig_grid_find(const OskQuestSys *qs, u32 space, s16 gx, s16 gy, u32 *first) {
    u32 lo = 0, hi = qs->ntrig_grid;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (tcell_cmp(&qs->trig_grid[m], space, gx, gy) < 0) lo = m + 1; else hi = m;
    }
    u32 n = 0;
    while (lo + n < qs->ntrig_grid && !tcell_cmp(&qs->trig_grid[lo + n], space, gx, gy)) n++;
    *first = lo;
    return n;
}
static int trig_in_find(const OskQuestSys *qs, u32 trig, u32 ref) {
    for (u32 i = 0; i < qs->ntrig_in; i++) if (qs->trig_in[i].trig == trig && qs->trig_in[i].ref == ref) return (int)i;
    return -1;
}
static void trig_event(OskQuestSys *qs, u32 trig, u32 who, u32 name) {
    if (name == OSK_SCR_NONE) return;
    OskScriptValue arg = osk_script_obj(who, 0);
    if (who != OSK_PLAYER_REF && quest_trace_on()) OSK_LOGI("TRACE trigger %08X %s %08X", trig, name == qs->n_ontriggerleave ? "left by" : "entered by", who);
    /* T-QUEST8: the scripts on quest aliases the volume fills as well (DA02's shrine, DA09's statue, DA11's shrine room) */
    osk_q_ref_event(qs, trig, name, &arg, 1);
}
/* What the player takes from where it stood leaves the volumes there. Only the shelves of his homes go by things (a book taken from the shelf
 * is no longer in the container behind it): PlayerBookShelfTrigger, PlayerPotionRackTrigger. */
void osk_q_thing_taken(OskQuestSys *qs, u32 ref) {
    Spot s;
    u32 first, form;
    if (!qs->t.trig || !ref_spot(qs, ref, &s) || !s.cell) return;
    const u32 n = trig_grid_find(qs, space_key(s.world, s.cell), 0, 0, &first);
    for (u32 k = 0; k < n; k++) {
        const OskRecTrig *t = trig_at(qs, qs->trig_grid[first + k].row, &form);
        if (t->base != 0x000DC9E9u && t->base != 0x000F1463u) continue;
        const f32 d[3] = {s.pos[0] - t->pos[0], s.pos[1] - t->pos[1], s.pos[2] - t->pos[2]};
        int in = 1;
        for (int j = 0; j < 3 && in; j++) in = fabsf(t->rot[j] * d[0] + t->rot[3 + j] * d[1] + t->rot[6 + j] * d[2]) <= t->half[j] + 4.f;
        if (in && !osk_quest_ref_disabled(qs, form)) { trig_event(qs, form, ref, qs->n_ontriggerleave); return; }
    }
}
static int ref_in_running_alias(const OskQuestSys *qs, u32 ref);
/* a script of the volume, or of a running quest's alias it fills, has OnTrigger */
static int trig_wants_inside(OskQuestSys *qs, u32 trig) {
    if (osk_script_handles(qs->vm, osk_script_obj(trig, 0), qs->n_ontrigger)) return 1;
    if (!ref_in_running_alias(qs, trig)) return 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++)
            if (a[i].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + i] == trig &&
                osk_script_handles(qs->vm, osk_script_obj(qs->qkeys[qi], (u16)(a[i].id + 1)), qs->n_ontrigger)) return 1;
    }
    return 0;
}
static const OskScrBindProp *bind_prop(const OskQuestSys *qs, u32 form, u32 name);
static struct { const OskScriptVM *vm; u32 triggeractor, myquest, stage, prereq; } s_tnames;
static void trig_names_ensure(const OskQuestSys *qs) {
    if (s_tnames.vm == qs->vm) return;
    s_tnames.vm = qs->vm;
    s_tnames.triggeractor = qs->vm ? osk_script_name(qs->vm, "triggeractor") : OSK_SCR_NONE;
    s_tnames.myquest = qs->vm ? osk_script_name(qs->vm, "myquest") : OSK_SCR_NONE;
    s_tnames.stage = qs->vm ? osk_script_name(qs->vm, "stage") : OSK_SCR_NONE;
    s_tnames.prereq = qs->vm ? osk_script_name(qs->vm, "prereqstageopt") : OSK_SCR_NONE;
}
static int trig_actor_matches(OskQuestSys *qs, u32 form, u32 ref) {
    if (ref == OSK_PLAYER_REF) return 1;
    if (!qs->bind || !qs->vm) return 0;
    trig_names_ensure(qs);
    const OskScrBindProp *pa = bind_prop(qs, form, s_tnames.triggeractor);
    if (!pa || pa->value.type != OSK_SCR_T_OBJECT || !pa->value.v.u) return 0;
    const u32 want = pa->value.v.u;
    if (want == ref) return 1;
    const u32 base = osk_q_ref_base(qs, ref);
    return base != 0 && want == base;
}
static void pending_trig_record(OskQuestSys *qs, u32 form, u32 quest, u32 actor, s32 stage, s32 prereq, u8 was_disabled) {
    for (u32 k = 0; k < qs->npending_trigs; k++) {
        if (qs->pending_trigs[k].trig == form && qs->pending_trigs[k].actor == actor) {
            qs->pending_trigs[k].age = 0.f;
            qs->pending_trigs[k].was_disabled = was_disabled;
            return;
        }
    }
    if (qs->npending_trigs >= OSK_ARRAY_COUNT(qs->pending_trigs)) {
        /* Evict oldest entry */
        u32 best = 0;
        for (u32 k = 1; k < qs->npending_trigs; k++)
            if (qs->pending_trigs[k].age > qs->pending_trigs[best].age) best = k;
        qs->pending_trigs[best] = qs->pending_trigs[--qs->npending_trigs];
    }
    qs->pending_trigs[qs->npending_trigs].trig = form;
    qs->pending_trigs[qs->npending_trigs].quest = quest;
    qs->pending_trigs[qs->npending_trigs].actor = actor;
    qs->pending_trigs[qs->npending_trigs].stage = stage;
    qs->pending_trigs[qs->npending_trigs].prereq = prereq;
    qs->pending_trigs[qs->npending_trigs].age = 0.f;
    qs->pending_trigs[qs->npending_trigs].was_disabled = was_disabled;
    qs->npending_trigs++;
}
/* A volume may ask for a keyword (ACTI KNAM): 943 are set off by the player alone, the box before the lever in Dustman's
 * Cairn only by a Companion (it counted the player, and the lever never moved). */
static int trig_takes(const OskQuestSys *qs, const OskRecTrig *t, u32 ref) {
    const u32 *kw = qs->t.trkw ? (const u32 *)osk_rec_find(qs->t.trkw, t->base) : NULL;
    return !kw || osk_q_form_has_keyword(qs, ref, *kw);
}
/* A place in the list of who stands in what. When it is full whoever is not followed any more gives up theirs, and for the
 * player anybody: a full list was a world whose triggers were dead (the bridge of DB09, late in a game: 92 of 128 long gone). */
static int trig_room(OskQuestSys *qs, u32 ref) {
    if (qs->ntrig_in < OSK_Q_TRIG_IN) return 1;
    for (int any = 0; any < (ref == OSK_PLAYER_REF ? 2 : 1); any++)
        for (u32 i = 0; i < qs->ntrig_in; i++) {
            const u32 r = qs->trig_in[i].ref;
            if (r == OSK_PLAYER_REF || (!any && ai_find(qs, r))) continue;
            qs->trig_in[i] = qs->trig_in[--qs->ntrig_in];
            return 1;
        }
    return 0;
}
static void trig_visit(OskQuestSys *qs, u32 ref, const Spot *s, const f32 *prev_pos, const AiTrigCell *c) {
    const f32 dx = s->pos[0] - c->x, dy = s->pos[1] - c->y;
    if (dx * dx + dy * dy > c->r2) {
        if (!prev_pos) return;
        const f32 px = prev_pos[0] - c->x, py = prev_pos[1] - c->y;
        const f32 seg_pad = sqrtf(c->r2) + 512.f;
        if (px * px + py * py > seg_pad * seg_pad && dx * dx + dy * dy > seg_pad * seg_pad) return;
    }
    const u32 row = c->row;
    u32 form;
    const OskRecTrig *t = trig_at(qs, row, &form);
    qs->ai_st.trig_checks++;
    /* entering only: leaving (moved out, other space, disabled) is the sweep at the end of trig_check_ref */
    if (!trig_inside_seg(t, prev_pos, s->pos) || !trig_takes(qs, t, ref)) return;
    if (trig_in_find(qs, form, ref) >= 0) return;
    if (trig_disabled(qs, form, t)) {
        /* If the player or a specific-actor trigger's actor crossed a disabled stage trigger of a running quest
         * right before an earlier stage fragment's EnableNoWait() ran, remember briefly so Enable catches it. */
        if (qs->bind && qs->vm && trig_actor_matches(qs, form, ref)) {
            trig_names_ensure(qs);
            const OskScrBindProp *pq = bind_prop(qs, form, s_tnames.myquest);
            const OskScrBindProp *ps = bind_prop(qs, form, s_tnames.stage);
            if (pq && ps && pq->value.type == OSK_SCR_T_OBJECT && ps->value.type == OSK_SCR_T_INT &&
                osk_quest_is_running(qs, pq->value.v.u) &&
                !osk_quest_stage_done(qs, pq->value.v.u, (u32)ps->value.v.i)) {
                const OskScrBindProp *pp = bind_prop(qs, form, s_tnames.prereq);
                s32 pre = (pp && pp->value.type == OSK_SCR_T_INT) ? pp->value.v.i : -1;
                pending_trig_record(qs, form, pq->value.v.u, ref, ps->value.v.i, pre, 1);
            }
        }
        return;
    }
    if (trig_room(qs, ref)) {
        qs->trig_in[qs->ntrig_in].trig = form;
        qs->trig_in[qs->ntrig_in].ref = ref;
        qs->trig_in[qs->ntrig_in].tick = 0;
        qs->trig_in[qs->ntrig_in].inside = 0;
        const u32 at = qs->ntrig_in++;
        qs->ai_st.trig_enter++;
        trig_event(qs, form, ref, qs->n_ontriggerenter);
        qs->trig_in[at].inside = (u16)trig_wants_inside(qs, form);
        /* Remember if the player or a specific-actor trigger's NPC (e.g. Hadvar crossing dunCGHadvarSetStage158REF
         * 0x0010326D before stage 151 sets) crossed a prereq-gated stage trigger before prereqStageOPT completed. */
        if (qs->bind && qs->vm && trig_actor_matches(qs, form, ref)) {
            trig_names_ensure(qs);
            const OskScrBindProp *pq = bind_prop(qs, form, s_tnames.myquest);
            const OskScrBindProp *ps = bind_prop(qs, form, s_tnames.stage);
            const OskScrBindProp *pp = bind_prop(qs, form, s_tnames.prereq);
            if (pq && ps && pp && pq->value.type == OSK_SCR_T_OBJECT && ps->value.type == OSK_SCR_T_INT &&
                pp->value.type == OSK_SCR_T_INT && pp->value.v.i > 0 && osk_quest_is_running(qs, pq->value.v.u) &&
                !osk_quest_stage_done(qs, pq->value.v.u, (u32)ps->value.v.i) &&
                !osk_quest_stage_done(qs, pq->value.v.u, (u32)pp->value.v.i)) {
                pending_trig_record(qs, form, pq->value.v.u, ref, ps->value.v.i, pp->value.v.i, 0);
            }
        }
    }
}

/* Things in flight set off two kinds of volume only (collision layer 12, of the scripts that ask for more than an actor): the
 * beam that holds up the ramp behind Mercer's house (TG07RampTrigger; its script takes whatever is not an actor and not in its
 * list, so "nothing" stands for the shot), and the glowing lines on the stone door of Bloodskal Barrow
 * (DLC2BloodskalHitTrigger; its script asks what the thing is made from: the wave of the blade's upright blow or that of a
 * sidelong one. The wave's own record stands for it, r_base_object gives that back). */
#define SHOT_TRIG_BASE 0x00075923u
#define SHOT_TRIG_WAVE 0x04033CCAu
u32 osk_quest_shot_passes(OskQuestSys *qs, const f32 p0[3], const f32 p1[3], u32 spell) {
    Spot ps;
    if (!qs || !qs->ntrig_grid || !ref_spot(qs, OSK_PLAYER_REF, &ps)) return 0;
    const f32 d[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]}, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const u32 n = 1u + (u32)(fminf(l, 16384.f) / (TRIG_CELL * 0.5f)); /* no grid cell on the way is left out */
    for (u32 i = 0; i <= n; i++) {
        const f32 u = (f32)i / (f32)n;
        u32 first;
        const u32 k = trig_grid_find(qs, space_key(ps.world, ps.cell), ps.cell ? 0 : (s16)floorf((p0[0] + d[0] * u) / TRIG_CELL),
                                     ps.cell ? 0 : (s16)floorf((p0[1] + d[1] * u) / TRIG_CELL), &first);
        for (u32 j = first; j < first + k; j++) {
            u32 form;
            const OskRecTrig *t = trig_at(qs, qs->trig_grid[j].row, &form);
            if ((t->base != SHOT_TRIG_BASE && t->base != SHOT_TRIG_WAVE) || trig_inside(t, p0) || !trig_inside_seg(t, p0, p1) || trig_disabled(qs, form, t)) continue;
            const OskQuestSpellRow *sr = t->base == SHOT_TRIG_WAVE && spell ? spell_row(qs, spell) : NULL;
            trig_event(qs, form, sr ? sr->projectile : 0, qs->n_ontriggerenter);
            return form;
        }
    }
    return 0;
}

void osk_q_ai_on_ref_enabled(OskQuestSys *qs, u32 ref) {
    if (!qs || !ref || !qs->ntrig_grid) return;
    int row = osk_q_trig_row(qs, ref);
    if (row < 0) return;
    const OskRecTrig *t = trig_at(qs, (u32)row, NULL);
    if (!t || trig_disabled(qs, ref, t)) return;
    /* 1. If the player or a tracked NPC is already inside this newly-enabled trigger volume, fire OnTriggerEnter now. */
    for (u32 slot = 0; slot <= OSK_Q_AI_MAX; slot++) {
        const u32 who = slot == 0 ? OSK_PLAYER_REF : qs->ai[slot - 1].ref;
        if (!who) continue;
        Spot ps;
        if (ref_spot(qs, who, &ps) && same_space(t->world, t->cell, ps.world, ps.cell) && trig_inside(t, ps.pos) && trig_takes(qs, t, who)) {
            if (trig_in_find(qs, ref, who) < 0 && trig_room(qs, who)) {
                qs->trig_in[qs->ntrig_in].trig = ref;
                qs->trig_in[qs->ntrig_in].ref = who;
                qs->trig_in[qs->ntrig_in].tick = 0;
                qs->trig_in[qs->ntrig_in].inside = 0;
                const u32 at = qs->ntrig_in++;
                qs->ai_st.trig_enter++;
                trig_event(qs, ref, who, qs->n_ontriggerenter);
                qs->trig_in[at].inside = (u16)trig_wants_inside(qs, ref);
            }
        }
    }
    /* 2. If the player/NPC just crossed this trigger seconds before EnableNoWait() ran, fire it now if prereq is satisfied. */
    for (u32 i = 0; i < qs->npending_trigs;) {
        if (qs->pending_trigs[i].trig != ref) { i++; continue; }
        const u32 q = qs->pending_trigs[i].quest, actor = qs->pending_trigs[i].actor;
        const s32 st = qs->pending_trigs[i].stage, pre = qs->pending_trigs[i].prereq;
        if (osk_quest_stage_done(qs, q, (u32)st)) {
            qs->pending_trigs[i] = qs->pending_trigs[--qs->npending_trigs];
            continue;
        }
        if (pre > 0 && !osk_quest_stage_done(qs, q, (u32)pre)) {
            qs->pending_trigs[i].was_disabled = 0;
            i++;
            continue;
        }
        qs->pending_trigs[i] = qs->pending_trigs[--qs->npending_trigs];
        trig_event(qs, ref, actor ? actor : OSK_PLAYER_REF, qs->n_ontriggerenter);
    }
}

void osk_q_ai_on_stage_set(OskQuestSys *qs, u32 quest) {
    if (!qs || !qs->vm || !qs->bind || !quest) return;
    static int depth = 0;
    if (depth >= 4) return;
    depth++;
    const u32 n_q = osk_script_name(qs->vm, "myquest");
    const u32 n_s = osk_script_name(qs->vm, "stage");
    /* 1. Re-fire triggers that the player or an actor is STILL standing inside waiting on this quest's prereq. */
    for (u32 i = 0; i < qs->ntrig_in; i++) {
        const u32 tf = qs->trig_in[i].trig, ref = qs->trig_in[i].ref;
        const OskScrBindProp *pq = bind_prop(qs, tf, n_q);
        const OskScrBindProp *ps = bind_prop(qs, tf, n_s);
        if (!pq || pq->value.type != OSK_SCR_T_OBJECT || pq->value.v.u != quest) continue;
        if (ps && ps->value.type == OSK_SCR_T_INT && osk_quest_stage_done(qs, quest, (u32)ps->value.v.i)) continue;
        int row = osk_q_trig_row(qs, tf);
        const OskRecTrig *t = row >= 0 ? trig_at(qs, (u32)row, NULL) : NULL;
        if (t && trig_disabled(qs, tf, t)) continue;
        trig_event(qs, tf, ref, qs->n_ontriggerenter);
    }
    /* 2. Fire prereq-gated triggers the player or specific NPC already crossed once their prereq stage is now done. */
    for (u32 i = 0; i < qs->npending_trigs;) {
        if (qs->pending_trigs[i].quest != quest) { i++; continue; }
        if (osk_quest_stage_done(qs, quest, (u32)qs->pending_trigs[i].stage)) {
            qs->pending_trigs[i] = qs->pending_trigs[--qs->npending_trigs];
            continue;
        }
        if (!osk_quest_stage_done(qs, quest, (u32)qs->pending_trigs[i].prereq)) { i++; continue; }
        const u32 tf = qs->pending_trigs[i].trig, actor = qs->pending_trigs[i].actor;
        int row = osk_q_trig_row(qs, tf);
        const OskRecTrig *t = row >= 0 ? trig_at(qs, (u32)row, NULL) : NULL;
        if (t && trig_disabled(qs, tf, t)) { i++; continue; }
        qs->pending_trigs[i] = qs->pending_trigs[--qs->npending_trigs];
        trig_event(qs, tf, actor ? actor : OSK_PLAYER_REF, qs->n_ontriggerenter);
    }
    depth--;
}

u32 osk_q_ai_pkg_quest(const OskQuestSys *qs, u32 pkg) {
    if (!qs || !pkg) return 0;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++)
        if (qs->ai[i].ref && qs->ai[i].pkg == pkg && qs->ai[i].quest) return qs->ai[i].quest;
    for (u32 r = 0; r < OSK_Q_MAX_SCENES; r++) {
        const u32 sf = qs->scenes[r].scene;
        if (!sf || !qs->t.scen || !qs->t.scap) continue;
        const OskRecScen *sc = (const OskRecScen *)osk_rec_find(qs->t.scen, sf);
        const OskRecList *sl = sc && sc->quest ? (const OskRecList *)osk_rec_find(qs->t.scap, sf) : NULL;
        if (!sl) continue;
        const u32 *e = osk_rec_list(qs->t.scap, *sl, 2);
        for (u32 j = 0; j < sl->count; j++)
            if (e[2 * j + 1] == pkg) return sc->quest;
    }
    return 0;
}
static void trig_check_ref(OskQuestSys *qs, u32 ref, AiActor *known_a) {
    Spot s;
    if (!ref_spot(qs, ref, &s)) return;
    u32 sp = space_key(s.world, s.cell);
    f32 prev_buf[3];
    const f32 *prev_pos = NULL;
    int stationary = 0;
    if (ref == OSK_PLAYER_REF) {
        /* not across what lies between when a script moved the player: no horse makes 512 units in one update */
        const f32 dx = s.pos[0] - qs->player_trig_prev[0], dy = s.pos[1] - qs->player_trig_prev[1];
        if (qs->player_trig_valid && qs->player_trig_space == sp && dx * dx + dy * dy < 512.f * 512.f) {
            memcpy(prev_buf, qs->player_trig_prev, sizeof prev_buf);
            prev_pos = prev_buf;
        }
        memcpy(qs->player_trig_prev, s.pos, sizeof qs->player_trig_prev);
        qs->player_trig_space = sp;
        qs->player_trig_valid = 1;
    } else {
        AiActor *a = known_a ? known_a : ai_find(qs, ref);
        if (a) {
            AiProcAux *ax = ai_aux(qs, a);
            const RefState *rs = osk_q_ref(qs, ref, 0);
            const u8 place = rs ? (u8)RS_PLACE(rs->flags) : 0;
            /* Do not sweep across intermediate trigger volumes when a script MoveTo teleported the actor. */
            if (a->trig_prev_valid && a->trig_prev_space == sp && a->trig_prev_place == place) {
                if (ax && ax->trig_egen_valid && ax->trig_egen == qs->enable_gen && ax->trig_rgen == qs->run_gen &&
                    s.pos[0] == a->trig_prev[0] && s.pos[1] == a->trig_prev[1] && s.pos[2] == a->trig_prev[2]) {
                    stationary = 1;
                } else {
                    memcpy(prev_buf, a->trig_prev, sizeof prev_buf);
                    prev_pos = prev_buf;
                }
            }
            if (!stationary) {
                memcpy(a->trig_prev, s.pos, sizeof a->trig_prev);
                a->trig_prev_space = sp;
                a->trig_prev_place = place;
                a->trig_prev_valid = 1;
                if (ax) { ax->trig_egen = qs->enable_gen; ax->trig_rgen = qs->run_gen; ax->trig_egen_valid = 1; }
            }
        }
    }
    if (!stationary) {
        s16 gx = s.cell ? 0 : (s16)floorf(s.pos[0] / TRIG_CELL), gy = s.cell ? 0 : (s16)floorf(s.pos[1] / TRIG_CELL);
        u32 first, n = trig_grid_find(qs, sp, gx, gy, &first);
        for (u32 k = 0; k < n; k++) trig_visit(qs, ref, &s, prev_pos, &qs->trig_grid[first + k]);
        if (!s.cell && prev_pos) {
            s16 pgx = (s16)floorf(prev_pos[0] / TRIG_CELL), pgy = (s16)floorf(prev_pos[1] / TRIG_CELL);
            if (pgx != gx || pgy != gy) {
                n = trig_grid_find(qs, sp, pgx, pgy, &first);
                for (u32 k = 0; k < n; k++) trig_visit(qs, ref, &s, prev_pos, &qs->trig_grid[first + k]);
            }
        }
        if (!s.cell) {
            n = trig_grid_find(qs, sp, (s16)((s32)floorf(s.pos[0] / TRIG_CELL2) + TRIG_L2), (s16)((s32)floorf(s.pos[1] / TRIG_CELL2) + TRIG_L2), &first);
            for (u32 k = 0; k < n; k++) trig_visit(qs, ref, &s, prev_pos, &qs->trig_grid[first + k]);
            n = trig_grid_find(qs, sp, TRIG_BIG, TRIG_BIG, &first);
            for (u32 k = 0; k < n; k++) trig_visit(qs, ref, &s, prev_pos, &qs->trig_grid[first + k]);
        }
    }
    /* volumes it was in that are not listed in this cell (moved away / other space): leave */
    for (u32 i = 0; i < qs->ntrig_in;) {
        if (qs->trig_in[i].ref != ref) { i++; continue; }
        if (stationary) {
            if ((f32)++qs->trig_in[i].tick * TRIG_PERIOD >= 0.5f) {
                qs->trig_in[i].tick = 0;
                if (qs->trig_in[i].inside) trig_event(qs, qs->trig_in[i].trig, ref, qs->n_ontrigger);
            }
            i++;
            continue;
        }
        int row = osk_q_trig_row(qs, qs->trig_in[i].trig);
        const OskRecTrig *t = row >= 0 ? trig_at(qs, (u32)row, NULL) : NULL;
        if (t && same_space(t->world, t->cell, s.world, s.cell) && trig_inside(t, s.pos) && !trig_disabled(qs, qs->trig_in[i].trig, t)) {
            /* T-QUEST8: OnTrigger while inside (the game: about every frame; here twice a second), to the few scripts that want it */
            if ((f32)++qs->trig_in[i].tick * TRIG_PERIOD >= 0.5f) {
                qs->trig_in[i].tick = 0;
                if (qs->trig_in[i].inside) trig_event(qs, qs->trig_in[i].trig, ref, qs->n_ontrigger);
            }
            i++;
            continue;
        }
        u32 tf = qs->trig_in[i].trig;
        qs->trig_in[i] = qs->trig_in[--qs->ntrig_in];
        qs->ai_st.trig_leave++;
        trig_event(qs, tf, ref, qs->n_ontriggerleave);
    }
}
/* Who is not followed any more (the town they stood in is far away) and has left what they stood in, or is no more. */
static void trig_left_behind(OskQuestSys *qs) {
    for (u32 k = 0; k < 4u && qs->ntrig_in; k++) {
        const u32 i = qs->trig_gone_rr++ % qs->ntrig_in, r = qs->trig_in[i].ref;
        Spot s;
        if (r == OSK_PLAYER_REF || ai_find(qs, r)) continue;
        const u32 t = qs->trig_in[i].trig;
        const int row = osk_q_trig_row(qs, t);
        const OskRecTrig *v = row >= 0 ? trig_at(qs, (u32)row, NULL) : NULL;
        if (v && ref_spot(qs, r, &s) && same_space(v->world, v->cell, s.world, s.cell) && trig_inside(v, s.pos) && !trig_disabled(qs, t, v)) continue;
        qs->trig_in[i] = qs->trig_in[--qs->ntrig_in];
        trig_event(qs, t, r, qs->n_ontriggerleave);
    }
}
static void qapk_build(OskQuestSys *qs) {
    qs->nqapk = 0;
    if (!qs->t.qapk) return;
    const OskRecTableHeader *h = th(qs->t.qapk);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.qapk + h->keys_offset);
    const OskRecList *rows = (const OskRecList *)((const u8 *)qs->t.qapk + h->rows_offset);
    u32 dropped = 0;
    for (u32 i = 0; i < h->count; i++) {
        int qi = osk_q_index(qs, keys[i]);
        if (qi < 0) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        const u32 *e = osk_rec_list(qs->t.qapk, rows[i], 2);
        for (u32 k = 0; k < rows[i].count; k++) {
            u32 slot = ~0u;
            for (u32 j = 0; j < q->aliases.count && slot == ~0u; j++)
                if (a[j].id == e[2 * k]) slot = q->aliases.first + j;
            if (slot == ~0u) continue;
            if (qs->nqapk >= OSK_Q_QAPK) { dropped++; continue; }
            qs->qapk[qs->nqapk].slot = slot;
            qs->qapk[qs->nqapk].pkg = e[2 * k + 1];
            qs->qapk[qs->nqapk].qi = (u32)qi;
            qs->nqapk++;
        }
    }
    if (dropped) OSK_LOGW("quest AI: %u alias packages over the %u cap ignored", dropped, OSK_Q_QAPK);
}
/* qs->qnpk: (alias slot, quest) for every reference alias whose actor is known before the start (forced ref, unique
 * actor) and whose NPC_ packages belong to the quest (QNAM) or test it (a condition with the quest as its form
 * parameter: GetStage, GetStageDone, GetQuestRunning ...). Built once at init: no per-frame cost. */
static int pkg_names_quest(const OskQuestSys *qs, u32 pkg, u32 quest) {
    const OskRecPkai *p = pkai_of(qs, pkg);
    if (!p) return 0;
    if (p->quest == quest) return 1;
    if (!p->cond.count || !qs->t.aicn || p->cond.first + p->cond.count > th(qs->t.aicn)->count) return 0;
    const OskRecCond *cd = (const OskRecCond *)((const u8 *)qs->t.aicn + th(qs->t.aicn)->rows_offset) + p->cond.first;
    for (u32 c = 0; c < p->cond.count; c++) if (cd[c].param1 == quest || cd[c].param2 == quest) return 1;
    return 0;
}
static void qnpk_build(OskQuestSys *qs) {
    qs->nqnpk = 0;
    if (!qs->t.npkg) return;
    u32 dropped = 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 j = 0; j < q->aliases.count; j++) {
            if (a[j].kind != OSK_QALIAS_REF) continue;
            const u32 ref = a[j].forced ? a[j].forced : a[j].resolved;
            const u32 base = a[j].unique_actor ? a[j].unique_actor : ref ? osk_q_ref_base(qs, ref) : 0;
            const OskRecList *l = base ? (const OskRecList *)osk_rec_find(qs->t.npkg, base) : NULL;
            if (!l) continue;
            const u32 *e = osk_rec_list(qs->t.npkg, *l, 1);
            int hit = 0;
            for (u32 k = 0; k < l->count && !hit; k++) hit = pkg_names_quest(qs, e[k], qs->qkeys[qi]);
            if (!hit) continue;
            if (qs->nqnpk >= OSK_Q_QNPK) { dropped++; continue; }
            qs->qnpk[qs->nqnpk].slot = q->aliases.first + j;
            qs->qnpk[qs->nqnpk].qi = (u16)qi;
            qs->nqnpk++;
        }
    }
    OSK_LOGI("quest AI: %u alias actors with packages of their own for their quest%s", (unsigned)qs->nqnpk, dropped ? " (cap reached)" : "");
}
static void qafc_build(OskQuestSys *qs) {
    qs->nqafc = 0;
    if (!qs->t.qafc) return;
    const OskRecTableHeader *h = th(qs->t.qafc);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.qafc + h->keys_offset);
    const OskRecList *rows = (const OskRecList *)((const u8 *)qs->t.qafc + h->rows_offset);
    u32 dropped = 0;
    for (u32 i = 0; i < h->count; i++) {
        int qi = osk_q_index(qs, keys[i]);
        if (qi < 0) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        const u32 *e = osk_rec_list(qs->t.qafc, rows[i], 2);
        for (u32 k = 0; k < rows[i].count; k++) {
            u32 slot = ~0u;
            for (u32 j = 0; j < q->aliases.count && slot == ~0u; j++)
                if (a[j].id == e[2 * k] && a[j].kind == OSK_QALIAS_REF) slot = q->aliases.first + j;
            if (slot == ~0u) continue;
            if (qs->nqafc >= OSK_Q_QAFC) { dropped++; continue; }
            u32 f = e[2 * k + 1], n = qs->nqafc++;
            while (n && qs->qafc[n - 1].faction > f) { qs->qafc[n] = qs->qafc[n - 1]; n--; }
            qs->qafc[n].faction = f;
            qs->qafc[n].slot = slot;
            qs->qafc[n].qi = (u32)qi;
        }
    }
    qs->alias_gen++; /* what is known of them is gathered again */
    if (dropped) OSK_LOGW("quest AI: %u alias factions over the %u cap ignored", dropped, OSK_Q_QAFC);
}
/* The alias factions that somebody has now: of more than a thousand a few dozen, gathered again when an alias changes. */
static struct { const OskQuestSys *qs; u32 gen, n; struct { u32 ref; u32 i; } e[OSK_Q_QAFC]; } s_held;
static u32 alias_factions(const OskQuestSys *qs) {
    if (s_held.qs != qs || s_held.gen != qs->alias_gen + 1u) {
        s_held.qs = qs;
        s_held.gen = qs->alias_gen + 1u;
        s_held.n = 0;
        for (u32 i = 0; i < qs->nqafc; i++) {
            const u32 ref = qs->alias_fill[qs->qafc[i].slot];
            if (!ref) continue;
            s_held.e[s_held.n].ref = ref;
            s_held.e[s_held.n++].i = i;
        }
    }
    return s_held.n;
}
/* The factions scripts put somebody in (AddToFaction, SetFactionRank): who, and which. Whether he still is: still_in. */
enum { GIVEN_MAX = 1024 };
static struct { const OskQuestSys *qs; u32 gen, alias_gen, n; struct { u32 ref, faction; } e[GIVEN_MAX]; } s_given;
static u32 given_factions(const OskQuestSys *qs) {
    if (s_given.qs != qs || s_given.gen != qs->fact_gen || s_given.alias_gen != qs->alias_gen) { /* (a load bumps the latter) */
        s_given.qs = qs, s_given.gen = qs->fact_gen, s_given.alias_gen = qs->alias_gen, s_given.n = 0;
        for (u32 i = osk_q_kv_next(qs, 0, KV_FACTION); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_FACTION)) {
            if (qs->kv[i].kind != KV_FACTION) continue;
            if (s_given.n == GIVEN_MAX) { OSK_LOGW("quest AI: more than %u memberships given by scripts", (u32)GIVEN_MAX); break; }
            s_given.e[s_given.n].ref = qs->kv[i].a, s_given.e[s_given.n++].faction = qs->kv[i].b;
        }
    }
    return s_given.n;
}
/* Somebody new fills the alias: its factions are his from now on, also one a script once took him out of. */
void osk_q_alias_joins(OskQuestSys *qs, u32 slot, u32 ref) {
    for (u32 i = 0; i < qs->nqafc; i++) {
        u32 *v = qs->qafc[i].slot == slot ? osk_q_kv(qs, KV_FACTION, ref, qs->qafc[i].faction, 0) : NULL;
        if (v && *v == 999u) *v = 0;
    }
}
void osk_q_alias_leaves_factions(OskQuestSys *qs, u32 ref) { /* RemoveFromAllFactions */
    for (u32 k = 0, held = alias_factions(qs); k < held; k++) {
        u32 *v = s_held.e[k].ref == ref ? osk_q_kv(qs, KV_FACTION, ref, qs->qafc[s_held.e[k].i].faction, 1) : NULL;
        if (v) *v = 999u;
    }
}
/* T-QSPIKE: every slot (the player, each tracked actor) is checked once per TRIG_PERIOD as before, but a share of the
 * slots per update (round robin) instead of all of them every 6th frame. */
static void triggers_update(OskQuestSys *qs, f32 dt) {
    if (!qs->ntrig_grid) return;
    /* Age out recently-crossed disabled stage triggers after 6 seconds so stale entries never misfire later. */
    for (u32 i = 0; i < qs->npending_trigs;) {
        qs->pending_trigs[i].age += dt;
        /* (Skyrim knows no such thing: it only makes up for a scene of ours a few seconds late. Kept for good, a walk through the
         * Brotherhood's dining room walled its stairs up a quest before the fire, DB10 stage 7) */
        if (qs->pending_trigs[i].age > (qs->pending_trigs[i].was_disabled ? 6.f : 20.f)) {
            qs->pending_trigs[i] = qs->pending_trigs[--qs->npending_trigs];
        } else i++;
    }
    const u32 slots = 1 + OSK_Q_AI_MAX;
    /* Player triggers: swept segment test every update (< 1.5 us) so fast sprinting never tunnels thin volumes. */
    if (dt > 0.f) trig_check_ref(qs, OSK_PLAYER_REF, NULL);
    qs->trig_acc += (f32)slots * dt / TRIG_PERIOD;
    u32 n = qs->trig_acc >= (f32)slots ? slots : (u32)qs->trig_acc;
    qs->trig_acc = n == slots ? 0.f : qs->trig_acc - (f32)n;
    for (u32 k = 0; k < n; k++) {
        u32 s = qs->trig_rr;
        qs->trig_rr = (s + 1) % slots;
        if (s == 0) {
            for (u32 i = 0; i < OSK_Q_SUMMONS; i++) if (qs->conjured[i].ref) trig_check_ref(qs, qs->conjured[i].ref, NULL);
            trig_left_behind(qs);
            continue;
        }
        AiActor *a = &qs->ai[s - 1];
        if (!a->ref || a->ref == OSK_PLAYER_REF) continue;
        trig_check_ref(qs, a->ref, a);
        if (a->mount && !ai_find(qs, a->mount)) trig_check_ref(qs, a->mount, NULL); /* untracked horse under a rider */
    }
}

void osk_quest_body_moves(OskQuestSys *qs, u32 ref) {
    if (qs && qs->ntrig_grid && osk_quest_ref_dead(qs, ref) && !ai_find(qs, ref)) trig_check_ref(qs, ref, NULL);
}
u32 osk_quest_triggers_at(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < qs->ntrig_in && n < cap; i++) if (qs->trig_in[i].ref == ref) out[n++] = qs->trig_in[i].trig;
    return n;
}

/* ---------------------------------------------------------------- poses at Helgen's chopping block */
/* The furniture's three marks (HeadChoppingBlock.nif, its own frame): headsman, the one who kneels, his guard. Each
 * stands on his own and what he does there is authored from it. The graph that plays these clips in the game is not
 * ours to run: its order and times are here (animationdatasinglefile.txt). */
#define POSE_HEADSMAN 0x000AA7D6u /* what the script makes the headsman of */
#define POSE_GUARD 0x000654F7u
#define POSE_AXE 11.839f /* Decapitate */
enum {
    PO_NONE, PO_DIES, PO_EE_ENTER, PO_EE_IDLE, PO_EE_CHOP, PO_EE_PLAYER, PO_EE_BLOCK, PO_EE_THROWN, PO_ER_ENTER, PO_ER_IDLE, PO_ER_CHOP,
    PO_ER_PLAYER, PO_ER_WAIT, PO_ER_RAISE, PO_ER_FALL, PO_GU_STAND, PO_GU_CHOP, PO_GU_PUSH,
    PO_WOLF, PO_WOLF_END = PO_WOLF + 10 /* a man becomes a werewolf, where he stands */
};
#define POSE_CLIP(n) "meshes/actors/character/animations/aoexecution" n ".hkx"
static const struct { const char *clip; f32 len; u8 next, loop; } kPose[] = { /* len 0: until something else */
    [PO_EE_ENTER] = {POSE_CLIP("eeenter"), 1.3f, PO_EE_IDLE, 0},
    [PO_EE_IDLE] = {POSE_CLIP("eeidle"), 0.f, 0, 1},
    /* the whole of it: the chop (11.84 s), the body drawn back off the block, the guard's kick and the fall beside it
     * (16.5-17.25 s); it lies still from there, and goes limp where the clip leaves it (no push of our own) */
    [PO_EE_CHOP] = {POSE_CLIP("eechop"), 17.5f, PO_DIES, 0},
    [PO_EE_PLAYER] = {POSE_CLIP("eechop"), 5.868f, PO_EE_BLOCK, 0},
    [PO_EE_BLOCK] = {POSE_CLIP("eeidleonblockplayer"), 0.f, 0, 1},
    [PO_EE_THROWN] = {POSE_CLIP("eealduinreaction"), 10.667f, PO_NONE, 0},
    [PO_ER_ENTER] = {POSE_CLIP("erenter"), 1.3f, PO_ER_IDLE, 0},
    [PO_ER_IDLE] = {POSE_CLIP("eridle"), 0.f, 0, 1},
    [PO_ER_CHOP] = {POSE_CLIP("erchop"), 19.5f, PO_ER_IDLE, 0},
    [PO_ER_PLAYER] = {POSE_CLIP("erchopplayer"), 11.f, PO_ER_WAIT, 0},
    [PO_ER_WAIT] = {POSE_CLIP("erchopplayerwait"), 0.f, 0, 1},
    [PO_ER_RAISE] = {POSE_CLIP("erchopplayerraiseaxe"), 0.f, 0, 0},
    [PO_ER_FALL] = {POSE_CLIP("erchopplayerfall"), 9.436f, PO_DIES, 0},
    [PO_GU_STAND] = {POSE_CLIP("guardenter"), 0.f, 0, 0},
    [PO_GU_PUSH] = {POSE_CLIP("guardchop"), 8.f, PO_GU_STAND, 0},
    [PO_GU_CHOP] = {POSE_CLIP("guardchop"), 19.5f, PO_GU_STAND, 0},
#define WOLF_CLIP(n) "meshes/actors/character/animations/ww_stage" n ".hkx"
    /* (app_beast.inc.h kChangeNext: the next one is laid over it after so long) */
    [PO_WOLF] = {WOLF_CLIP("2"), 0.5f, PO_WOLF + 1, 0},
    [PO_WOLF + 1] = {WOLF_CLIP("3"), 0.1f, PO_WOLF + 2, 0},
    [PO_WOLF + 2] = {WOLF_CLIP("3b"), 0.104f, PO_WOLF + 3, 0},
    [PO_WOLF + 3] = {WOLF_CLIP("4"), 0.4f, PO_WOLF + 4, 0},
    [PO_WOLF + 4] = {WOLF_CLIP("4b"), 0.5f, PO_WOLF + 5, 0},
    [PO_WOLF + 5] = {WOLF_CLIP("5"), 0.3f, PO_WOLF + 6, 0},
    [PO_WOLF + 6] = {WOLF_CLIP("5b"), 0.4f, PO_WOLF + 7, 0},
    [PO_WOLF + 7] = {WOLF_CLIP("6"), 0.2f, PO_WOLF + 8, 0},
    [PO_WOLF + 8] = {WOLF_CLIP("7"), 0.5f, PO_WOLF + 9, 0},
    [PO_WOLF + 9] = {WOLF_CLIP("8"), 1.002f, PO_WOLF_END, 0},
    [PO_WOLF_END] = {WOLF_CLIP("9"), 3.f, PO_NONE, 0},
};
#define WOLF_RACE_S 5.002f /* "SetRace", 0.996 into the last one */
static int pose_stands(u32 at) { return at == PO_EE_ENTER || at == PO_EE_IDLE || at == PO_ER_ENTER || at == PO_ER_IDLE || at == PO_GU_STAND; }
static u32 pose_find(const OskQuestSys *qs, u32 ref) {
    u32 k = 0;
    while (k < qs->npose && qs->pose[k].ref != ref) k++;
    return k;
}
static void pose_stop(OskQuestSys *qs, u32 ref) {
    u32 k = pose_find(qs, ref);
    if (k < qs->npose) qs->pose[k] = qs->pose[--qs->npose];
}
/* 0 the headsman's, 1 the one he is there for, 2 the guard's */
static int block_mark(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading) {
    static const f32 m[3][3] = {{0.f, 0.f, 0.f}, {68.77f, 87.66f, 4.71f}, {101.27f, 116.63f, 4.1f}}; /* x, y, turn */
    const int k = ref == POSE_GUARD ? 2 : osk_quest_dynamic_base(qs, ref) == POSE_HEADSMAN ? 0 : 1;
    f32 p[3], rot[3] = {0.f, 0.f, 0.f};
    u32 w, c;
    if (!osk_q_ref_loc(qs, POSE_BLOCK, p, rot, &w, &c)) return -1;
    const f32 sn = sinf(rot[2]), cs = cosf(rot[2]);
    pos[0] = p[0] + cs * m[k][0] + sn * m[k][1];
    pos[1] = p[1] - sn * m[k][0] + cs * m[k][1];
    pos[2] = p[2];
    *heading = rot[2] + m[k][2];
    return k;
}
static void pose_start(OskQuestSys *qs, u32 ref, u32 at) {
    f32 p[3] = {0.f, 0.f, 0.f}, turn = 0.f;
    u32 k = pose_find(qs, ref);
    if (!ref || (at < PO_WOLF && block_mark(qs, ref, p, &turn) < 0)) return;
    if (k == qs->npose) {
        if (k == OSK_ARRAY_COUNT(qs->pose)) return;
        qs->npose++;
    }
    memset(&qs->pose[k], 0, sizeof qs->pose[k]);
    qs->pose[k].ref = ref;
    qs->pose[k].at = (u8)at;
    memcpy(qs->pose[k].pos, p, sizeof p);
    qs->pose[k].rot[2] = turn;
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE pose %s on %08X", kPose[at].clip, (unsigned)ref);
}
/* he is at the block: his hands behind his back, his axe in front of him */
static void pose_enter(OskQuestSys *qs, u32 ref) {
    f32 p[3], turn;
    const int mark = block_mark(qs, ref, p, &turn);
    const u32 k = pose_find(qs, ref);
    if (mark >= 0 && k == qs->npose) pose_start(qs, ref, mark == 0 ? PO_ER_ENTER : mark == 1 ? PO_EE_ENTER : PO_GU_STAND);
}
static void pose_update(OskQuestSys *qs, f32 dt) {
    for (u32 k = 0; k < qs->npose; k++) {
        const u32 at = qs->pose[k].at, ref = qs->pose[k].ref;
        const AiActor *a = ai_find(qs, ref);
        if (ref_dead(qs, ref) || (pose_stands(at) && a && a->target != POSE_BLOCK)) { /* sent elsewhere */
            qs->pose[k--] = qs->pose[--qs->npose];
            continue;
        }
        qs->pose[k].t += dt;
        if (kPose[at].len <= 0.f || qs->pose[k].t < kPose[at].len) continue;
        qs->pose[k].t = 0.f;
        qs->pose[k].at = kPose[at].next;
        if (kPose[at].next > PO_DIES) continue;
        qs->pose[k--] = qs->pose[--qs->npose];
        if (kPose[at].next == PO_DIES) osk_q_actor_died(qs, ref, 0); /* no one's kill: no story event (people stopped to talk about it) */
    }
}
static void pose_idle(OskQuestSys *qs, u32 self, u32 idle) {
    const u32 made = osk_quest_dynamic_base(qs, self), k = pose_find(qs, self), at = k < qs->npose ? qs->pose[k].at : PO_NONE;
    const AiActor *g = ai_find(qs, POSE_GUARD);
    const int guarded = g && g->target == POSE_BLOCK;
    if (idle == 0x00074EC5u) { /* IdleHeadChop on the prisoner; the two he was given as dependents play theirs */
        pose_start(qs, self, PO_EE_CHOP);
        for (u32 i = 0; i < qs->ref_cap; i++)
            if ((qs->refs[i].flags & RS_DYNAMIC) && qs->refs[i].base == POSE_HEADSMAN) pose_start(qs, qs->refs[i].form, PO_ER_CHOP);
        pose_start(qs, POSE_GUARD, PO_GU_CHOP);
    } else if (idle == 0x000F95BEu) { /* IdleExecutionerChop_Player */
        if (self == OSK_PLAYER_REF) {
            pose_start(qs, self, PO_EE_PLAYER);
            if (guarded) pose_start(qs, POSE_GUARD, PO_GU_PUSH); /* her foot puts him on it */
        } else if (made == POSE_HEADSMAN) pose_start(qs, self, PO_ER_PLAYER);
    } else if (idle == 0x0010EB3Cu && made == POSE_HEADSMAN) { /* ExecutionNextClip: the axe goes up, he is thrown */
        if (at == PO_ER_PLAYER || at == PO_ER_WAIT) pose_start(qs, self, PO_ER_RAISE);
        else if (at == PO_ER_RAISE) pose_start(qs, self, PO_ER_FALL);
    } else if ((idle == 0x00106AE7u || idle == 0x00100F21u) && self == OSK_PLAYER_REF) { /* thrown off it by the dragon's voice */
        pose_start(qs, self, PO_EE_THROWN);
    } else if (idle == 0x0002A59Du && self != OSK_PLAYER_REF) { /* IdleWerewolfTransformation */
        pose_start(qs, self, PO_WOLF);
    } else pose_stop(qs, self);
}
void osk_q_pose_stop(OskQuestSys *qs, u32 ref) { pose_stop(qs, ref); }
int osk_quest_ref_pose(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u64 *clip, f32 *t, int *loop) {
    const u32 k = pose_find(qs, ref);
    if (k == qs->npose) return 0;
    memcpy(pos, qs->pose[k].pos, 12);
    memcpy(rot, qs->pose[k].rot, 12);
    *clip = osk_path_key(kPose[qs->pose[k].at].clip);
    if (t) *t = qs->pose[k].t;
    if (loop) *loop = kPose[qs->pose[k].at].loop;
    return qs->pose[k].at >= PO_WOLF ? 2 : 1;
}
u64 osk_quest_ref_pose_next(const OskQuestSys *qs, u32 ref) {
    const u32 k = pose_find(qs, ref), n = k < qs->npose ? kPose[qs->pose[k].at].next : 0;
    return n > PO_DIES ? osk_path_key(kPose[n].clip) : 0;
}
int osk_quest_ref_beheaded(const OskQuestSys *qs, u32 ref) {
    const u32 k = pose_find(qs, ref);
    return k != qs->npose && qs->pose[k].at == PO_EE_CHOP && qs->pose[k].t >= POSE_AXE;
}

/* ---------------------------------------------------------------- animation events (emulated) */
/* Paired kill animations the game raises on the victim: the event means the sender dies (MQ101: "Decapitate" on the
 * prisoner in the chopping block; no script calls Kill). Emulated once the victim sits in its furniture. */
static int anim_is_death(const char *name) { return !strcmp(name, "Decapitate"); }
static int anim_victim_ready(OskQuestSys *qs, u32 sender) {
    const AiActor *a = ai_find(qs, sender);
    return a && a->done && (a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_USE_IDLE_MARKER);
}
/* A dragon on its way down: its scripts hear of it when it is (Alduin on the tower at Helgen). 1 now, 0 not yet, -1 not that. */
#define ANIM_LANDS 25.f
static int anim_lands(OskQuestSys *qs, u32 sender, const char *name) {
    const int lands = !strcmp(name, "FlightLanding"), hits = !strcmp(name, "TowerLandImpact");
    AiActor *a = lands || hits ? ai_find(qs, sender) : NULL;
    if (!a || !ai_flies(qs, a)) return -1;
    if (!a->perch) return 0;
    /* Tie events directly to fly_step's clip-driven landing phase instead of coarse distance heuristics:
     * FlightLanding fires when the dragon enters its approach/landing descent (OSK_QAI_FLY_LANDS), and
     * TowerLandImpact fires on exact touchdown (OSK_QAI_FLY_SITS). */
    if (lands) return a->fly == OSK_QAI_FLY_LANDS || a->fly == OSK_QAI_FLY_SITS;
    return a->fly == OSK_QAI_FLY_SITS;
}
/* What somebody does in a fight, heard by scripts (a dragon's shakes and blows, Skybreaker drawn, a ghost that lights up as it
 * strikes): only when it does. The last three are asked for and in no animation of the game: they never come. */
int osk_quest_anim_of_fight(const char *name) {
    static const char *const kFight[] = {"DragonKnockbackEvent", "flightCrashLandStart", "weaponSwing", "weaponLeftSwing", "HitFrame", "preHitFrame",
        "weaponDraw", "weaponSheathe", "bowDraw", "bowDrawn", "bowDrawStart", "arrowRelease", "staggerStop", "GetUpEnd", "BeginCastRight", "BeginCastLeft",
        "BeginCastVoice", "MRh_SpellFire_Event", "MLh_SpellFire_Event", "Voice_SpellFire_Event", "giantStompEffect", "FrostShootSpell", "FrostImpactBurst",
        "bashRelease", "bashStop", "bashExit", "AttackPowerStanding_FXstart", "AttackPowerForward_FXstart", "AttackPowerBackward_FXstart",
        "AttackPowerLeft_FXstart", "AttackPowerRight_FXstart", "RitualSpellOut",
        /* the vampire lord (game/vlord.c) */
        "GroundStart", "LevitateStart", "LiftoffStart", "LandStart", "BiteStart", "TransformToHuman", "BatSprintOn", "BatSprintOff"};
    const size_t n = strlen(name);
    if (!strncmp(name, "Dragon", 6) && n > 12 && !strcmp(name + n - 6, "Effect")) return 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kFight); i++) if (!strcasecmp(name, kFight[i])) return 1;
    return 0;
}
/* Taken up to the sky (Septimus Signus, the two ghosts of the Book of Love): their scenes ask to hear of it when they begin, and
 * it comes at their end: of the idle that has them rise (anim_rise), or where the package that does is reached. Nothing else
 * they play sends it (he draws the blood in the middle of his). */
static int anim_rises(const char *name) { return !strcmp(name, "T02Ascend"); }
#define IDLE_RISE_M 0x000F3A9Au /* IdleT02AscendMale, -Female: mt_behavior.hkx has the event 0.3 s and 0.4 s before the end of five */
#define IDLE_RISE_F 0x000F3A99u
#define RISE_M_S 4.7f
#define RISE_F_S 4.6f
static f32 anim_rises_here(OskQuestSys *qs, u32 sender) {
    const AiActor *a = ai_find(qs, sender);
    if (!a || !a->done) return 0.f;
    return a->pkg == 0x0010DDCAu ? RISE_M_S : a->pkg == 0x0010DDCBu ? RISE_F_S : 0.f; /* T02FenrigAscend, T02RukiAscend */
}
static void anim_update(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        AiAnimReg *g = &qs->anim[i];
        if (!g->name) continue;
        if (anim_is_death(qs->anim_names[i])) {
            int posed = 0; /* dies when he has slid off it */
            if (ref_dead(qs, g->sender) || !anim_victim_ready(qs, g->sender)) { g->age = 0.f; continue; }
            {
                u32 k = pose_find(qs, g->sender); /* at the block: when the axe falls */
                posed = k < qs->npose;
                if (posed ? qs->pose[k].t < POSE_AXE || qs->pose[k].at != PO_EE_CHOP : g->age < ANIM_DELAY) { g->age += dt; continue; }
            }
            OskScriptValue args[2] = {osk_script_obj(g->sender, 0), osk_script_string(qs->vm, qs->anim_names[i])};
            OskScriptValue recv = g->recv;
            u32 victim = g->sender;
            memset(g, 0, sizeof *g); /* one kill */
            if (qs->n_onanimationevent != OSK_SCR_NONE) osk_script_send_event(qs->vm, recv, qs->n_onanimationevent, args, 2);
            if (!posed) osk_q_actor_died(qs, victim, 0); /* no one's kill, as above */
            qs->q3.kills++;
            qs->ai_st.anim_events_emulated++;
            if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE anim death %s on %08X", args[1].type ? "event" : "", victim);
            continue;
        }
        const int came = anim_lands(qs, g->sender, qs->anim_names[i]);
        if (!came && g->age < ANIM_LANDS) { g->age += dt; continue; } /* on the wing still */
        if (came > 0 && g->left <= 0.f && g->age < ANIM_LANDS) g->left = 0.01f, g->age = ANIM_LANDS;
        g->age += dt;
        if (osk_quest_anim_of_fight(qs->anim_names[i])) { if (g->left > 0.f && (g->left -= dt) <= 0.f) g->left = 0.f; continue; } /* no one plays it */
        if (g->sender == OSK_PLAYER_REF && qs->player_plays) continue; /* he plays the clip: its events come */
        if (anim_rises(qs->anim_names[i]) && g->left <= 0.f && g->age < ANIM_FALLBACK) {
            g->age = 0.f; /* not before he does, however long that takes */
            if ((g->left = anim_rises_here(qs, g->sender)) <= 0.f) continue;
        }
        /* (a thing's only when it was told to play, or a mill is sabotaged six seconds after it loads) */
        if (g->left <= 0.f && g->age >= ANIM_FALLBACK && g->age - dt < ANIM_FALLBACK && (is_actor(qs, g->sender) || g->plays)) g->left = 0.01f;
        if (g->left <= 0.f) continue;
        g->left -= dt;
        if (g->left > 0.f) continue;
        g->left = 0.f;
        g->age = ANIM_FALLBACK + 1.f; /* fallback used: only a new animation call re-arms it */
        if (!strcmp(qs->anim_names[i], "ExitCartEnd")) osk_q_set_vehicle(qs, g->sender, 0); /* off the cart */
        if (qs->n_onanimationevent == OSK_SCR_NONE) continue;
        OskScriptValue args[2] = {osk_script_obj(g->sender, 0), osk_script_string(qs->vm, qs->anim_names[i])};
        osk_script_send_event(qs->vm, g->recv, qs->n_onanimationevent, args, 2);
        qs->ai_st.anim_events_emulated++;
        if (getenv("OSK_QUEST_TRACE"))
            OSK_LOGI("TRACE anim event %s from %08X to %08X/%u", qs->anim_names[i], g->sender, g->recv.v.u, g->recv.aux);
    }
}
u32 osk_quest_anim_event(OskQuestSys *qs, u32 sender, const char *name) {
    u32 n = 0;
    if (!qs || !sender || !name) return 0;
    if (!strcmp(name, "ExitCartEnd")) osk_q_set_vehicle(qs, sender, 0); /* off the cart (matches anim_update) */
    osk_q_anim_waiters(qs, sender, name); /* WaitForAnimationEvent callers go on (true) */
    if (qs->n_onanimationevent == OSK_SCR_NONE) return 0;
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        AiAnimReg *g = &qs->anim[i];
        if (!g->name || g->sender != sender || strcasecmp(qs->anim_names[i], name)) continue;
        OskScriptValue args[2] = {osk_script_obj(sender, 0), osk_script_string(qs->vm, name)};
        osk_script_send_event(qs->vm, g->recv, qs->n_onanimationevent, args, 2);
        g->age = ANIM_FALLBACK + 1.f; /* real event: no emulated fallback for this registration */
        g->left = 0.f;
        n++;
    }
    if (n && getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE anim event %s from %08X (engine) to %u receivers", name, sender, n);
    return n;
}
void osk_q_ai_anim_sent(OskQuestSys *qs, u32 sender) {
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++)
        if (qs->anim[i].name && qs->anim[i].sender == sender && qs->anim[i].left <= 0.f && !anim_rises(qs->anim_names[i]))
            qs->anim[i].left = ANIM_DELAY;
}
static void anim_rise(OskQuestSys *qs, u32 sender, f32 in) {
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++)
        if (qs->anim[i].name && qs->anim[i].sender == sender && qs->anim[i].left <= 0.f && anim_rises(qs->anim_names[i])) qs->anim[i].left = in;
}
/* A thing is told to play: only what the script names comes of it, or the one thing that is listened for. (All four of a
 * sawmill's came of its saw starting, the one that it is broken among them.) Whoever asks to hear of it just after is served too
 * (the words the Greybeards leave on the floor begin to play, then ask for their end). */
#define ANIM_PLAYS_S 30.f
/* The stand of a lexicon goes round and round while it is open, and says so at the end of each round (its Behavior00.hkx: state
 * "Loop", Loop.hkx, 3.83 s), however long ago it was opened: the armillary of the Tower of Mzark taken off its place and back. */
#define ANIM_ROUND_S 3.8333f
static int thing_plays(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; i < 16; i++)
        if (qs->played[i].ref == ref && qs->fx_clock - qs->played[i].at < ANIM_PLAYS_S) return 1;
    return 0;
}
static void thing_played(OskQuestSys *qs, u32 ref, const char *event) {
    u32 names = 0, first = OSK_Q_ANIM_REGS;
    qs->played[qs->nplayed].ref = ref;
    qs->played[qs->nplayed].at = qs->fx_clock;
    qs->nplayed = (qs->nplayed + 1u) % 16u;
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        if (!qs->anim[i].name || qs->anim[i].sender != ref) continue;
        if (first == OSK_Q_ANIM_REGS) first = i, names = 1;
        else if (osk_rec_edid_hash(qs->anim_names[i]) != osk_rec_edid_hash(qs->anim_names[first])) names++;
    }
    for (u32 i = first; i < OSK_Q_ANIM_REGS; i++) {
        AiAnimReg *g = &qs->anim[i];
        if (!g->name || g->sender != ref || g->left > 0.f) continue;
        if (event && event[0] ? osk_rec_edid_hash(qs->anim_names[i]) == osk_rec_edid_hash(event) : names == 1u) g->left = ANIM_DELAY;
    }
}

/* ---------------------------------------------------------------- update */
/* OSK_AI_TRACE=ref,ref,... (hex): log those actors' AI state every 2 s of game time (debugging aid) */
static void ai_trace(OskQuestSys *qs, f32 dt) {
    static int init;
    static u32 refs[16], n;
    static f32 t;
    if (!init) {
        init = 1;
        const char *e = getenv("OSK_AI_TRACE");
        while (e && *e && n < 16) {
            char *end;
            u32 v = (u32)strtoul(e, &end, 16);
            if (end == e) break;
            refs[n++] = v;
            e = *end ? end + 1 : end;
        }
    }
    if (!n || (t -= dt) > 0.f) return;
    t = 2.f;
    char buf[320];
    for (u32 i = 0; i < n; i++) {
        osk_q_ai_debug(qs, refs[i], buf, sizeof buf);
        OSK_LOGI("AITRACE %08X %s", refs[i], buf);
    }
}
/* ---------------------------------------------------------------- vehicles (SetVehicle / TetherToHorse) */
/* Skyrim headings: 0 = +Y, clockwise. Rotate a vehicle-frame offset by the heading change d. */
static void rot_off(const f32 off[3], f32 d, f32 out[3]) {
    f32 c = cosf(d), s = sinf(d);
    out[0] = off[0] * c + off[1] * s;
    out[1] = -off[0] * s + off[1] * c;
    out[2] = off[2];
}
static int veh_loc(OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading, u32 *world, u32 *cell) {
    f32 rot[3] = {0, 0, 0};
    Spot sp;
    if (ref != OSK_PLAYER_REF && live_pos(qs, ref, &sp)) {
        memcpy(pos, sp.pos, 12);
        *world = sp.world;
        *cell = sp.cell;
    } else if (!osk_q_ref_loc(qs, ref, pos, rot, world, cell)) return 0;
    for (u32 i = 0; i < qs->ntethers; i++)
        if (qs->tethers[i].cart == ref) { *heading = qs->tethers[i].heading; return 1; }
    *heading = rot[2];
    return 1;
}
/* T-INTROVIS: the cart is a wagon pulled by its horse (Skyrim: a Havok cart on wheels, constrained to the horse).
 * Behaviour-level equivalent, without physics: both axles roll along the path the horse walked -- the front axle (the
 * cart mesh's origin) `tow` units back along that path, the rear axle CART_WHEELBASE further -- so the cart turns where
 * the horse turned. Height, pitch and roll come from ground probes under the four wheels; every channel then eases in
 * through a critically damped spring, so grade changes and bumps never jump between frames. Riders are children of the
 * cart transform (seat offsets in the cart frame). Before: the cart pivoted the tether offset about the horse each time
 * the horse's heading changed (up to 315 units / frame) and took the height of a path sample (up to 65 units / frame). */
#define CART_WHEELBASE 220.f /* prisonercarriage01.nif: axles at y 0 and y -220 */
#define CART_TRACK 140.f     /* wheels at x -70 / +70 */
#define CART_TOW_DIST 200.f  /* game setting fHorseOffsetY:Cart = 200 (Cart2 editor spawn is 415 u behind Horse2) */
/* Skyrim LE cart_physics_defaults.json verified constants */
#define CART_GRAV_MULT 3.5f       /* fGravMult:Cart */
#define CART_FRICTION 100.0f      /* fFriction:Cart */
#define CART_MASS 130.0f          /* fMass:Cart */
#define CART_WHEEL_ANG_DAMP 0.01f /* fWheelAngDamp:Cart */
#define CART_TIP_IMPULSE 500.0f   /* fTipImpulse:Cart */
#define CART_LIMIT_MAX 0.75f      /* fCartLimitMax:Cart (rad) */
#define CART_LIMIT_MIN -0.75f     /* fCartLimitMin:Cart (rad) */
#define CART_TETHER_OFF_X 50.0f   /* fTetherOffsetX:Cart */
#define CART_TETHER_OFF_Y 163.0f  /* fTetherOffsetY:Cart */
#define CART_TETHER_OFF_Z 13.0f   /* fTetherOffsetZ:Cart */
#define CART_POLE_Z_OFF -20.0f    /* fPoleZOffset:Cart */
#define CART_WHEEL_RADIUS 48.0f   /* prisonercarriage01.nif front/rear wheel radius (~0.68 m) */
#define CART_W_Z 18.f        /* responsive suspension stiffness (rad/s): height, pitch / roll, yaw */
#define CART_W_TILT 12.f
#define CART_W_YAW 32.f

typedef struct CartArticState {
    u32 cart_ref;
    f32 wheel_spin;        /* accumulated wheel rotation (rad) */
    f32 wheel_omega;       /* angular speed (rad/s), damped by CART_WHEEL_ANG_DAMP */
    f32 hitch_angle;       /* clamped to [CART_LIMIT_MIN, CART_LIMIT_MAX] */
    f32 harness_left[3];   /* sHarnessBoneLeft world position */
    f32 harness_right[3];  /* sHarnessBoneRight world position */
    f32 harness_cart[3];   /* sHarnessBoneCart world position */
} CartArticState;
static CartArticState s_cart_artic[OSK_Q_TETHERS];
static void cart_reset_trail(OskQuestSys *qs, u32 i, const f32 hp[3], const f32 cp[3]) {
    /* seed: the straight line from behind the cart to the horse (the cart stands on it at tether time) */
    f32 dx = hp[0] - cp[0], dy = hp[1] - cp[1], d = sqrtf(dx * dx + dy * dy);
    if (d < 1.f) dx = 0.f, dy = 1.f, d = 1.f;
    f32 nx = dx / d, ny = dy / d;
    f32 back = d + CART_WHEELBASE + 64.f;
    f32 *t0 = qs->tethers[i].trail[0], *t1 = qs->tethers[i].trail[1];
    t0[0] = hp[0] - nx * back, t0[1] = hp[1] - ny * back, t0[2] = cp[2];
    memcpy(t1, hp, 12);
    qs->tethers[i].rear[0] = cp[0] - nx * CART_WHEELBASE;
    qs->tethers[i].rear[1] = cp[1] - ny * CART_WHEELBASE;
    qs->tethers[i].rear[2] = cp[2];
    qs->tethers[i].trail_n = 2;
    qs->tethers[i].trail_head = 2;
    qs->tethers[i].settled = 0;
}
static void osk_q_cart_matrix(const OskQuestSys *qs, u32 i, f32 r[9]);
void osk_q_untether_horse(OskQuestSys *qs, u32 horse) {
    if (!qs || !horse) return;
    for (u32 i = 0; i < qs->ntethers; ) {
        if (qs->tethers[i].horse == horse) qs->tethers[i] = qs->tethers[--qs->ntethers];
        else i++;
    }
}
void osk_q_tether(OskQuestSys *qs, u32 cart, u32 horse) {
    if (!horse) {
        /* TESV.exe 0x00908060: TetherToHorse(None) logs a warning and returns without untethering an existing cart. */
        OSK_LOGW("quest: TetherToHorse(%08X, None): Cannot Tether to nothing", (unsigned)cart);
        return;
    }
    u32 i = 0;
    while (i < qs->ntethers && qs->tethers[i].cart != cart) i++;
    int is_new = (i == qs->ntethers);
    if (is_new && qs->ntethers >= OSK_Q_TETHERS) {
        OSK_LOGW("quest: tether table full (%u)", (unsigned)OSK_Q_TETHERS);
        return;
    }
    f32 cp[3], hp[3], ch, hh;
    u32 cw, cc, hw, hc;
    u32 saved_cart = is_new ? 0u : qs->tethers[i].cart;
    if (!is_new) qs->tethers[i].cart = 0; /* (veh_loc of the cart: its own heading) */
    if (!veh_loc(qs, cart, cp, &ch, &cw, &cc) || !veh_loc(qs, horse, hp, &hh, &hw, &hc)) {
        if (!is_new) qs->tethers[i].cart = saved_cart;
        return;
    }
    if (is_new) qs->ntethers++;
    qs->tethers[i].cart = cart;
    qs->tethers[i].horse = horse;
    qs->tethers[i].frozen = 0;
    qs->tethers[i].horse_moving = 0;
    /* TetherToHorse: the CART stays fixed at (cp, ch) and the HORSE is placed at cp.xy + rot(ch)*(0, fHorseOffsetY, 0),
     * keeping the horse's own Z and taking the cart's heading ch (observed in game). */
    qs->tethers[i].tow = CART_TOW_DIST;
    qs->tethers[i].heading = ch;
    qs->tethers[i].horse_heading = ch;
    hp[0] = cp[0] + sinf(ch) * CART_TOW_DIST;
    hp[1] = cp[1] + cosf(ch) * CART_TOW_DIST;
    set_logical(qs, horse, hp, cw, cc);
    RefState *hr = osk_q_ref(qs, horse, 0);
    if (hr) {
        hr->rot[0] = hr->rot[1] = 0.f;
        hr->rot[2] = ch;
        hr->flags = RS_PLACE_NEXT(hr->flags); /* warp live actor horse to exact harnessed position */
    }
    memcpy(qs->tethers[i].pos, cp, 12);
    qs->tethers[i].rot[0] = qs->tethers[i].rot[1] = 0.f, qs->tethers[i].rot[2] = ch;
    qs->tethers[i].wheel_z[0] = qs->tethers[i].wheel_z[1] = cp[2];
    memcpy(qs->tethers[i].last, hp, 12);
    cart_reset_trail(qs, i, hp, cp);
    set_logical(qs, cart, cp, cw, cc);
    RefState *cr = osk_q_ref(qs, cart, 0);
    if (cr) {
        f32 m[9];
        osk_q_cart_matrix(qs, i, m);
        osk_refr_rot_from3(m, cr->rot);
    }
}
/* T-QUEST2: a rider must sit on its vehicle. Skyrim seats them on the cart's furniture markers, which the engine
 * does not have: MQ101 moves three of the second cart's prisoners to Ralof's marker on the first cart and then
 * SetVehicle()s them to the second, so they all shared one point 800 units away from it (one body stacked three times,
 * half under the road). A rider more than SEAT_FAR from its vehicle, or within SEAT_NEAR of another rider of it,
 * takes the first free seat slot of the vehicle (vehicle frame: x right, y forward) and faces the cart's centre line.
 * A seat height outside -16..64 of the vehicle's origin (an actor caught mid-walk on the slope) becomes 0. */
#define SEAT_FAR 400.f
#define SEAT_NEAR 40.f
static const f32 SEAT_SLOTS[][2] = {{-70, -40}, {70, -40}, {-70, -140}, {70, -140}, {-70, -240}, {70, -240}, {0, -300}};
static int seat_taken(const OskQuestSys *qs, u32 self, const f32 off[3], f32 near_) {
    for (u32 j = 0; j < qs->nriders; j++) {
        if (j == self || qs->riders[j].vehicle != qs->riders[self].vehicle) continue;
        f32 dx = qs->riders[j].off[0] - off[0], dy = qs->riders[j].off[1] - off[1];
        if (dx * dx + dy * dy < near_ * near_) return 1;
    }
    return 0;
}
static void seat_rider(OskQuestSys *qs, u32 i, f32 vh) {
    f32 *off = qs->riders[i].off;
    if (off[2] < -16.f || off[2] > 64.f) off[2] = 0.f; /* a seat is on the cart bed, not under it (MQ101 drivers: -150) */
    if (off[0] * off[0] + off[1] * off[1] <= SEAT_FAR * SEAT_FAR && !seat_taken(qs, i, off, SEAT_NEAR)) return;
    f32 c = cosf(vh), s = sinf(vh);
    for (u32 k = 0; k < sizeof SEAT_SLOTS / sizeof SEAT_SLOTS[0]; k++) {
        f32 lx = SEAT_SLOTS[k][0], ly = SEAT_SLOTS[k][1];
        f32 o[3] = {lx * c + ly * s, -lx * s + ly * c, 0.f}; /* Skyrim heading: 0 = +Y, clockwise */
        if (seat_taken(qs, i, o, 60.f)) continue;
        memcpy(off, o, 12);
        qs->riders[i].rh0 = vh + (lx < 0.f ? 1.5707963f : lx > 0.f ? -1.5707963f : 0.f);
        return;
    }
}
void osk_q_set_vehicle(OskQuestSys *qs, u32 rider, u32 vehicle) {
    if (getenv("OSK_VEH_TRACE")) OSK_LOGI("VEH set %08x -> %08x", (unsigned)rider, (unsigned)vehicle);
    u32 i = 0;
    while (i < qs->nriders && qs->riders[i].rider != rider) i++;
    if (!vehicle || vehicle == rider) { /* TESV.exe 0x008dbe20: SetVehicle(self) detaches just like SetVehicle(None) */
        if (i < qs->nriders) qs->riders[i] = qs->riders[--qs->nriders];
        if (rider == OSK_PLAYER_REF) qs->player_vehicle = 0;
        for (u32 k = 0; k < qs->nidle_play; k++) /* T-INTROVIS: off the cart, the cart idle ends */
            if (qs->idle_play[k].ref == rider) { qs->idle_play[k] = qs->idle_play[--qs->nidle_play]; break; }
        return;
    }
    f32 rp[3], vp[3], rh, vh;
    u32 rw, rc, vw, vc;
    if (!veh_loc(qs, rider, rp, &rh, &rw, &rc) || !veh_loc(qs, vehicle, vp, &vh, &vw, &vc)) return;
    if (i == qs->nriders) { if (qs->nriders >= OSK_Q_RIDERS) return; qs->nriders++; }
    qs->riders[i].rider = rider;
    qs->riders[i].vehicle = vehicle;
    for (int k = 0; k < 3; k++) qs->riders[i].off[k] = rp[k] - vp[k];
    qs->riders[i].h0 = vh;
    qs->riders[i].rh0 = rh;
    if (rider != OSK_PLAYER_REF) seat_rider(qs, i, vh);
    if (getenv("OSK_VEH_TRACE"))
        OSK_LOGI("VEH %08x on %08x seat offset (%.0f %.0f %.0f) heading %.2f", (unsigned)rider, (unsigned)vehicle,
                 (double)qs->riders[i].off[0], (double)qs->riders[i].off[1], (double)qs->riders[i].off[2], (double)qs->riders[i].rh0);
    if (rider == OSK_PLAYER_REF) { qs->player_vehicle = vehicle; memcpy(qs->player_vehicle_pos, rp, 12); }
}
static int is_rider(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; i < qs->nriders; i++) if (qs->riders[i].rider == ref) return 1;
    return 0;
}
static void trail_push(u32 *n, u32 *head, f32 (*trail)[3], const f32 p[3]) {
    if (*n) {
        const f32 *l = trail[(*head + OSK_Q_TRAIL - 1) % OSK_Q_TRAIL];
        f32 dx = p[0] - l[0], dy = p[1] - l[1];
        if (dx * dx + dy * dy < 16.f * 16.f) return;
    }
    memcpy(trail[*head], p, 12);
    *head = (*head + 1) % OSK_Q_TRAIL;
    if (*n < OSK_Q_TRAIL) (*n)++;
}
/* The point `dist` back along the horse's path: from the horse's current position through the trail, newest first;
 * past the oldest point the last segment is extended. Continuous in the horse's position. */
static void trail_at(u32 n, u32 head, const f32 (*trail)[3], const f32 hp[3], f32 dist, f32 out[3]) {
    const f32 *b = hp;
    f32 acc = 0.f, dir[3] = {0.f, -1.f, 0.f};
    for (u32 k = 0; k < n; k++) {
        const f32 *a = trail[(head + OSK_Q_TRAIL - 1 - k) % OSK_Q_TRAIL];
        f32 dx = a[0] - b[0], dy = a[1] - b[1], seg = sqrtf(dx * dx + dy * dy);
        if (seg < 1e-3f) continue;
        if (acc + seg >= dist) {
            f32 t = (dist - acc) / seg;
            for (int j = 0; j < 3; j++) out[j] = b[j] + (a[j] - b[j]) * t;
            return;
        }
        acc += seg;
        dir[0] = dx / seg, dir[1] = dy / seg, dir[2] = (a[2] - b[2]) / seg;
        b = a;
    }
    f32 r = dist - acc; /* path shorter than asked: straight on from the oldest point */
    for (int j = 0; j < 3; j++) out[j] = b[j] + dir[j] * r;
}
static f32 wrap_pi_q(f32 a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}
/* critically damped spring towards `target` (semi-implicit Euler, sub-stepped so large frame times stay stable) */
static void spring(f32 *x, f32 *v, f32 target, f32 w, f32 dt) {
    for (; dt > 0.f; dt -= 1.f / 60.f) {
        f32 h = dt < 1.f / 60.f ? dt : 1.f / 60.f;
        *v += (w * w * (target - *x) - 2.f * w * *v) * h;
        *x += *v * h;
    }
}
/* Ground under a wheel relative to previous wheel height (or initial path height): pass ref_z + 32 u so q3_ground's
 * +48 u ray start stays at +80 u max (safely below Helgen gate arches/overhangs) and accept hits within ±96 u so
 * wheels track steep roads without snapping onto overheads. */
#define CART_PROBE_TOL 96.f
static f32 ground_at(OskQuestSys *qs, f32 x, f32 y, f32 ref_z, u32 world, u32 cell, int *ok) {
    f32 z = ref_z;
    *ok = qs->wf.ground && qs->wf.ground(qs->wf.user, x, y, ref_z + 32.f, world, cell, &z) && fabsf(z - ref_z) < CART_PROBE_TOL;
    return *ok ? z : ref_z;
}
static void osk_q_cart_matrix(const OskQuestSys *qs, u32 i, f32 r[9]);
static void cart_probe_ground(OskQuestSys *qs, u32 i, const f32 fa[3], const f32 ra_z, f32 yaw_t, u32 hw, u32 hc,
                              f32 *zf_out, f32 *pitch_out, f32 *roll_out) {
    const f32 sy = sinf(yaw_t), cy = cosf(yaw_t), rx = cy * CART_TRACK * 0.5f, ry = -sy * CART_TRACK * 0.5f;
    const f32 ax_y[2] = {0.f, CART_WHEELBASE};
    const f32 ref_z[2] = {qs->tethers[i].settled ? qs->tethers[i].wheel_z[0] : fa[2],
                          qs->tethers[i].settled ? qs->tethers[i].wheel_z[1] : ra_z};
    f32 zl[2], zr[2];
    for (int k = 0; k < 2; k++) {
        int okl, okr;
        const f32 cx = fa[0] - sy * ax_y[k], cy_w = fa[1] - cy * ax_y[k], rz = ref_z[k];
        zl[k] = ground_at(qs, cx - rx, cy_w - ry, rz, hw, hc, &okl);
        zr[k] = ground_at(qs, cx + rx, cy_w + ry, rz, hw, hc, &okr);
        if (!(okl && okr)) zl[k] = zr[k] = okl ? zl[k] : okr ? zr[k] : rz;
    }
    const f32 z_front = 0.5f * (zl[0] + zr[0]);
    const f32 z_rear = 0.5f * (zl[1] + zr[1]);
    qs->tethers[i].wheel_z[0] = z_front;
    qs->tethers[i].wheel_z[1] = z_rear;
    *zf_out = z_front;
    *pitch_out = atanf((z_front - z_rear) / CART_WHEELBASE);
    *roll_out = atan2f(0.5f * ((zr[0] - zl[0]) + (zr[1] - zl[1])), CART_TRACK);
}
void osk_q_set_motion_type(OskQuestSys *qs, u32 ref, s32 mode) {
    if (!qs || !ref) return;
    /* Motion_Dynamic (1), Sphere/Box/ThinBoxInertia (2/3/6), Character (7) -> dynamic;
     * Motion_Keyframed (4), Motion_Fixed (5) (or 0 if an uninitialised property was passed) -> frozen. */
    const u8 freeze = (mode == 1 || mode == 2 || mode == 3 || mode == 6 || mode == 7) ? 0u : 1u;
    int is_cart = 0;
    for (u32 i = 0; i < qs->ntethers; i++) {
        if (qs->tethers[i].cart != ref) continue;
        is_cart = 1;
        if (freeze) {
            /* Snap suspension springs solidly onto the ground before locking Motion_Keyframed so a cart never freezes
             * mid-bounce or floating above the Helgen courtyard ground. */
            f32 hp[3], hh;
            u32 hw = 0, hc = 0;
            if (veh_loc(qs, qs->tethers[i].cart, hp, &hh, &hw, &hc)) {
                f32 zf, pt, rl;
                cart_probe_ground(qs, i, qs->tethers[i].pos, qs->tethers[i].rear[2], qs->tethers[i].rot[2], hw, hc, &zf, &pt, &rl);
                qs->tethers[i].pos[2] = zf;
                qs->tethers[i].rot[0] = pt;
                qs->tethers[i].rot[1] = rl;
                set_logical(qs, qs->tethers[i].cart, qs->tethers[i].pos, hw, hc);
                RefState *cr = osk_q_ref(qs, qs->tethers[i].cart, 0);
                if (cr) {
                    f32 m[9];
                    osk_q_cart_matrix(qs, i, m);
                    osk_refr_rot_from3(m, cr->rot);
                }
            }
            qs->tethers[i].zv = 0.f;
            qs->tethers[i].rv[0] = qs->tethers[i].rv[1] = qs->tethers[i].rv[2] = 0.f;
            qs->tethers[i].horse_moving = 0;
            qs->tethers[i].settled = 1;
        } else {
            qs->tethers[i].settled = 0;
        }
        qs->tethers[i].frozen = freeze;
        if (getenv("OSK_CART_TRACE"))
            OSK_LOGI("CART %u %08x SetMotionType(%d) -> frozen=%u at (%.1f %.1f %.1f)", i, (unsigned)ref, (int)mode,
                     (unsigned)freeze, (double)qs->tethers[i].pos[0], (double)qs->tethers[i].pos[1], (double)qs->tethers[i].pos[2]);
    }
    if (!is_cart && qs->wf.set_motion_type) qs->wf.set_motion_type(qs->wf.user, ref, mode);
}
static void cart_update(OskQuestSys *qs, u32 i, f32 dt) {
    if (qs->tethers[i].frozen) {
        qs->tethers[i].horse_moving = 0;
        return; /* Motion_Keyframed / Motion_Fixed: cart stays locked where MQ101 stopped it */
    }
    f32 hp[3], hrot[3];
    u32 hw, hc;
    /* Always read the tethered horse's logical position (never live_pos) to prevent any feedback loop with
     * the smoothly tracked rendered actor horse during package transitions or after Patrol5 completes. */
    if (!osk_q_ref_loc(qs, qs->tethers[i].horse, hp, hrot, &hw, &hc)) return;
    f32 jx = hp[0] - qs->tethers[i].last[0], jy = hp[1] - qs->tethers[i].last[1];
    f32 step2 = jx * jx + jy * jy;
    if (step2 > 300.f * 300.f) cart_reset_trail(qs, i, hp, qs->tethers[i].pos); /* the horse was moved */
    if (step2 >= 0.0025f) {
        /* Smooth road-tangent heading over a 140 u trail chord + rate-limited turn (<= 1.2 rad/s) so the horse curves
         * naturally around Helgen switchbacks instead of snapping 30-50 deg on every discrete patrol/navmesh corner. */
        f32 back[3];
        trail_at(qs->tethers[i].trail_n, qs->tethers[i].trail_head, qs->tethers[i].trail, hp, 140.f, back);
        const f32 tx = hp[0] - back[0], ty = hp[1] - back[1];
        const f32 target_h = (tx * tx + ty * ty > 16.f) ? atan2f(tx, ty) : atan2f(jx, jy);
        if (!qs->tethers[i].settled) {
            qs->tethers[i].horse_heading = target_h;
        } else {
            const f32 dh = wrap_pi_q(target_h - qs->tethers[i].horse_heading);
            f32 turn = dh * (dt * 3.0f < 1.f ? dt * 3.0f : 1.f);
            const f32 max_t = 1.2f * dt;
            if (turn > max_t) turn = max_t;
            else if (turn < -max_t) turn = -max_t;
            f32 nh = wrap_pi_q(qs->tethers[i].horse_heading + turn);
            /* Keep horse aligned within ±0.50 rad (~29 deg) of cart shaft axis so it stays centered between shafts. */
            const f32 rel = wrap_pi_q(nh - qs->tethers[i].rot[2]);
            if (rel > 0.50f) nh = wrap_pi_q(qs->tethers[i].rot[2] + 0.50f);
            else if (rel < -0.50f) nh = wrap_pi_q(qs->tethers[i].rot[2] - 0.50f);
            qs->tethers[i].horse_heading = nh;
        }
        qs->tethers[i].horse_moving = 1;
    } else {
        qs->tethers[i].horse_moving = 0;
    }
    memcpy(qs->tethers[i].last, hp, 12);
    trail_push(&qs->tethers[i].trail_n, &qs->tethers[i].trail_head, qs->tethers[i].trail, hp);
    f32 *rot = qs->tethers[i].rot, *pos = qs->tethers[i].pos, *rear = qs->tethers[i].rear;
    /* Exact tractor-trailer hitch kinematics: the cart's forward shaft axis ALWAYS points from the trailing
     * rear axle through the front axle directly to the horse's harness, so the horse stays dead-center between
     * the wooden shafts on every turn and never gets impaled on sharp mountain curves. */
    f32 fa[3], ra_trail[3];
    trail_at(qs->tethers[i].trail_n, qs->tethers[i].trail_head, qs->tethers[i].trail, hp, qs->tethers[i].tow, fa);
    trail_at(qs->tethers[i].trail_n, qs->tethers[i].trail_head, qs->tethers[i].trail, hp, qs->tethers[i].tow + CART_WHEELBASE, ra_trail);
    f32 yaw_t = rot[2];
    if (!qs->tethers[i].settled || step2 >= 0.0025f) {
        f32 dx = hp[0] - rear[0], dy = hp[1] - rear[1];
        f32 d = sqrtf(dx * dx + dy * dy);
        if (d > 1.f) {
            f32 nx = dx / d, ny = dy / d;
            fa[0] = hp[0] - nx * qs->tethers[i].tow;
            fa[1] = hp[1] - ny * qs->tethers[i].tow;
            rear[0] = fa[0] - nx * CART_WHEELBASE;
            rear[1] = fa[1] - ny * CART_WHEELBASE;
            rear[2] = ra_trail[2];
            yaw_t = atan2f(nx, ny); /* heading: 0 = +Y, clockwise */
        }
    } else {
        /* Horse is parked: keep cart position and heading rock-steady with zero drift. */
        fa[0] = pos[0];
        fa[1] = pos[1];
    }
    /* Exact 4-wheel ground contact under prisonercarriage01.nif's front axle (y=0) and rear axle (y=-220) at x=±70,
     * probed whenever the cart moves or suspension springs are still settling (skip 4 raycasts/frame while parked!). */
    f32 zf, pitch_t, roll_t;
    const int parked = qs->tethers[i].settled && step2 < 0.0025f && fabsf(qs->tethers[i].zv) < 0.01f &&
                       fabsf(qs->tethers[i].rv[0]) < 1e-4f && fabsf(qs->tethers[i].rv[1]) < 1e-4f &&
                       fabsf(qs->tethers[i].rv[2]) < 1e-4f && fabsf(pos[2] - qs->tethers[i].wheel_z[0]) < 0.05f;
    if (parked && (qs->tethers[i].parked_div++ & 7u) != 0) {
        zf = qs->tethers[i].wheel_z[0];
        pitch_t = qs->tethers[i].rot[0];
        roll_t = qs->tethers[i].rot[1];
    } else {
        if (!parked) qs->tethers[i].parked_div = 0;
        cart_probe_ground(qs, i, fa, ra_trail[2], yaw_t, hw, hc, &zf, &pitch_t, &roll_t);
    }
    if (!qs->tethers[i].settled) {
        pos[2] = zf, rot[2] = yaw_t, qs->tethers[i].zv = 0.f;
        qs->tethers[i].rv[0] = qs->tethers[i].rv[1] = qs->tethers[i].rv[2] = 0.f;
        qs->tethers[i].rot[0] = pitch_t, qs->tethers[i].rot[1] = roll_t; /* (tilt angles; converted below) */
        qs->tethers[i].settled = 1;
    }
    /* springs on height, pitch, roll and stiff hitch-locked yaw (gravity-weighted response via fGravMult / fMass) */
    f32 tilt[2] = {qs->tethers[i].rot[0], qs->tethers[i].rot[1]};
    const f32 wz_eff = CART_W_Z * (0.85f + 0.15f * (CART_GRAV_MULT / 3.5f) * (130.0f / CART_MASS));
    spring(&pos[2], &qs->tethers[i].zv, zf, wz_eff, dt);
    spring(&tilt[0], &qs->tethers[i].rv[0], pitch_t, CART_W_TILT, dt);
    spring(&tilt[1], &qs->tethers[i].rv[1], roll_t, CART_W_TILT, dt);
    f32 yaw = rot[2];
    spring(&yaw, &qs->tethers[i].rv[2], rot[2] + wrap_pi_q(yaw_t - rot[2]), CART_W_YAW, dt);
    f32 dyaw = wrap_pi_q(yaw - yaw_t);
    if (dyaw > 0.01f) { yaw = yaw_t + 0.01f; qs->tethers[i].rv[2] = 0.f; }
    else if (dyaw < -0.01f) { yaw = yaw_t - 0.01f; qs->tethers[i].rv[2] = 0.f; }
    yaw = wrap_pi_q(yaw);
    qs->tethers[i].rot[0] = tilt[0], qs->tethers[i].rot[1] = tilt[1], rot[2] = yaw;
    const f32 move_dx = fa[0] - pos[0], move_dy = fa[1] - pos[1];
    pos[0] = fa[0], pos[1] = fa[1];
    qs->tethers[i].heading = yaw;
    set_logical(qs, qs->tethers[i].cart, pos, hw, hc);
    RefState *cr = osk_q_ref(qs, qs->tethers[i].cart, 0);
    f32 cm[9];
    osk_q_cart_matrix(qs, i, cm);
    if (cr) osk_refr_rot_from3(cm, cr->rot);
    /* Wheel spin & harness bone articulation (cart_physics_defaults.json: fWheelAngDamp, fTetherOffsetX/Y/Z, fCartLimitMin/Max). */
    if (i < OSK_Q_TETHERS) {
        CartArticState *ca = &s_cart_artic[i];
        ca->cart_ref = qs->tethers[i].cart;
        const f32 fwd_ds = move_dx * sinf(yaw) + move_dy * cosf(yaw);
        if (dt > 1e-5f && fabsf(fwd_ds) > 1e-4f) {
            ca->wheel_omega = (fwd_ds / dt) / CART_WHEEL_RADIUS;
        } else {
            const f32 damp = expf(-(CART_WHEEL_ANG_DAMP * 60.f + CART_FRICTION * 0.02f) * dt);
            ca->wheel_omega *= damp;
            if (fabsf(ca->wheel_omega) < 1e-4f) ca->wheel_omega = 0.f;
        }
        ca->wheel_spin += ca->wheel_omega * dt;
        f32 h_ang = wrap_pi_q(qs->tethers[i].horse_heading - yaw);
        if (h_ang > CART_LIMIT_MAX) h_ang = CART_LIMIT_MAX;
        else if (h_ang < CART_LIMIT_MIN) h_ang = CART_LIMIT_MIN;
        ca->hitch_angle = h_ang;
        /* Harness bone world coordinates from cart matrix + fTetherOffsetX/Y/Z & fPoleZOffset */
        const f32 lx[3] = {-CART_TETHER_OFF_X, CART_TETHER_OFF_Y, CART_TETHER_OFF_Z};
        const f32 rx[3] = { CART_TETHER_OFF_X, CART_TETHER_OFF_Y, CART_TETHER_OFF_Z};
        const f32 cx[3] = { 0.f, CART_TETHER_OFF_Y * 0.5f, CART_TETHER_OFF_Z + CART_POLE_Z_OFF };
        for (int k = 0; k < 3; k++) {
            ca->harness_left[k]  = pos[k] + cm[k * 3] * lx[0] + cm[k * 3 + 1] * lx[1] + cm[k * 3 + 2] * lx[2];
            ca->harness_right[k] = pos[k] + cm[k * 3] * rx[0] + cm[k * 3 + 1] * rx[1] + cm[k * 3 + 2] * rx[2];
            ca->harness_cart[k]  = pos[k] + cm[k * 3] * cx[0] + cm[k * 3 + 1] * cx[1] + cm[k * 3 + 2] * cx[2];
        }
    }
    if (cr && getenv("OSK_CART_TRACE"))
        OSK_LOGI("CART %u %08x pos %.1f %.1f %.1f rot %.4f %.4f %.4f horse %.1f %.1f %.1f", i, (unsigned)qs->tethers[i].cart,
                 (double)pos[0], (double)pos[1], (double)pos[2], (double)tilt[0], (double)tilt[1], (double)yaw,
                 (double)hp[0], (double)hp[1], (double)hp[2]);
}
/* Cart frame -> world rotation (REFR convention, osk_refr_rot3): local +Y forward pitched by rot[0] (nose up), local +X
 * right rolled by rot[1] (right side up), heading rot[2]. */
static void osk_q_cart_matrix(const OskQuestSys *qs, u32 i, f32 r[9]) {
    f32 p = qs->tethers[i].rot[0], q = qs->tethers[i].rot[1], y = qs->tethers[i].rot[2];
    f32 sy = sinf(y), cy = cosf(y);
    f32 f[3] = {sy * cosf(p), cy * cosf(p), sinf(p)};
    f32 rt[3] = {cy * cosf(q), -sy * cosf(q), sinf(q)};
    f32 d = rt[0] * f[0] + rt[1] * f[1] + rt[2] * f[2]; /* Gram-Schmidt: right orthogonal to forward */
    for (int k = 0; k < 3; k++) rt[k] -= d * f[k];
    f32 l = sqrtf(rt[0] * rt[0] + rt[1] * rt[1] + rt[2] * rt[2]);
    if (l > 1e-6f) {
        for (int k = 0; k < 3; k++) rt[k] /= l;
    } else {
        /* Degenerate collinear pitch/roll: fall back to yaw-based horizontal right vector */
        rt[0] = cy; rt[1] = -sy; rt[2] = 0.f;
        d = rt[0] * f[0] + rt[1] * f[1] + rt[2] * f[2];
        for (int k = 0; k < 3; k++) rt[k] -= d * f[k];
        l = sqrtf(rt[0] * rt[0] + rt[1] * rt[1] + rt[2] * rt[2]);
        if (l > 1e-6f) { for (int k = 0; k < 3; k++) rt[k] /= l; }
        else { rt[0] = 1.f; rt[1] = 0.f; rt[2] = 0.f; }
    }
    f32 up[3] = {rt[1] * f[2] - rt[2] * f[1], rt[2] * f[0] - rt[0] * f[2], rt[0] * f[1] - rt[1] * f[0]}; /* right x fwd */
    r[0] = rt[0], r[3] = rt[1], r[6] = rt[2];
    r[1] = f[0], r[4] = f[1], r[7] = f[2];
    r[2] = up[0], r[5] = up[1], r[8] = up[2];
}
static int cart_index(const OskQuestSys *qs, u32 ref) {
    for (u32 k = 0; k < qs->ntethers; k++)
        if (qs->tethers[k].cart == ref) return (int)k;
    return -1;
}
/* World rotation of a vehicle: a tethered cart's full matrix, else its heading */
static void vehicle_matrix(const OskQuestSys *qs, u32 vehicle, f32 vh, f32 r[9]) {
    int k = cart_index(qs, vehicle);
    if (k >= 0) { osk_q_cart_matrix(qs, (u32)k, r); return; }
    const f32 rot[3] = {0.f, 0.f, vh};
    osk_refr_rot3(rot, r);
}
static void vehicles_update(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < qs->ntethers; i++) cart_update(qs, i, dt);
    for (u32 i = 0; i < qs->nriders; i++) { /* riders: children of the vehicle transform */
        f32 vp[3], vh, r[9];
        u32 vw, vc;
        if (!veh_loc(qs, qs->riders[i].vehicle, vp, &vh, &vw, &vc)) continue;
        vehicle_matrix(qs, qs->riders[i].vehicle, vh, r);
        f32 l[3];
        rot_off(qs->riders[i].off, -qs->riders[i].h0, l); /* seat in the vehicle frame */
        f32 rp[3];
        for (int k = 0; k < 3; k++) rp[k] = vp[k] + r[k * 3] * l[0] + r[k * 3 + 1] * l[1] + r[k * 3 + 2] * l[2];
        if (qs->riders[i].rider == OSK_PLAYER_REF) memcpy(qs->player_vehicle_pos, rp, 12);
        else {
            set_logical(qs, qs->riders[i].rider, rp, vw, vc);
            RefState *rs = osk_q_ref(qs, qs->riders[i].rider, 0);
            if (rs) rs->rot[2] = qs->riders[i].rh0 + (vh - qs->riders[i].h0); /* T-QUEST2: seat heading turns with the cart */
        }
    }
}
/* T-QUEST2: an NPC riding a vehicle (Actor.SetVehicle): its seat position and heading, which follow the vehicle */
int osk_quest_rider_seat(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading) {
    if (ref == OSK_PLAYER_REF || !is_rider(qs, ref)) return 0;
    f32 rot[3];
    if (!osk_quest_ref_moved(qs, ref, pos, rot, NULL, NULL)) return 0;
    if (heading) *heading = rot[2];
    return 1;
}
/* It is off the cart, there: that is its place now, and what a package has stay "here" stays there. It was still that of its
 * seat, so each of Helgen's prisoners jumped down, turned round and ran back to where he had sat. */
void osk_quest_rider_down(OskQuestSys *qs, u32 ref, const f32 pos[3], f32 heading, u32 world, u32 cell) {
    if (!qs || !ref || ref == OSK_PLAYER_REF || is_rider(qs, ref)) return;
    RefState *r = osk_q_ref(qs, ref, 0);
    AiActor *a = ai_find(qs, ref);
    const int stays = a && (a->here || (r && (r->flags & RS_MOVED) && dist2d(a->goal, r->pos) < 16.f)); /* (or "where the package began": Ralof's, on the way down) */
    set_logical(qs, ref, pos, world, cell);
    if ((r = osk_q_ref(qs, ref, 0)) != NULL) r->rot[2] = heading;
    if (stays) {
        memcpy(a->goal, pos, 12);
        a->goal_world = cell ? 0 : world;
        a->goal_cell = cell;
    }
}
u32 osk_quest_riders(const OskQuestSys *qs, u32 *refs, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < qs->nriders && n < cap; i++)
        if (qs->riders[i].rider != OSK_PLAYER_REF) refs[n++] = qs->riders[i].rider;
    return n;
}
int osk_quest_tethered_horse(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 *heading,
                             f32 cart_pos[3], f32 cart_rot[3], int *moving) {
    if (!qs || !ref) return 0;
    for (u32 i = 0; i < qs->ntethers; i++) {
        if (qs->tethers[i].horse != ref) continue;
        if (pos) memcpy(pos, qs->tethers[i].last, 12);
        if (heading) *heading = qs->tethers[i].horse_heading;
        if (cart_pos) memcpy(cart_pos, qs->tethers[i].pos, 12);
        if (cart_rot) {
            f32 m[9];
            osk_q_cart_matrix(qs, i, m);
            osk_refr_rot_from3(m, cart_rot);
        }
        if (moving) *moving = !qs->tethers[i].frozen && qs->tethers[i].horse_moving;
        return 1;
    }
    return 0;
}
u32 osk_quest_tethered_horses(const OskQuestSys *qs, u32 *refs, u32 cap) {
    u32 n = 0;
    if (!qs || !refs) return 0;
    for (u32 i = 0; i < qs->ntethers && n < cap; i++)
        if (qs->tethers[i].horse) refs[n++] = qs->tethers[i].horse;
    return n;
}
void osk_q_velocity(OskQuestSys *qs, u32 ref, f32 v[3]) {
    memset(v, 0, 12);
    if (!qs || !ref) return;
    if (ref == OSK_PLAYER_REF) { memcpy(v, qs->player_vel, 12); return; }
    for (u32 i = 0; i < qs->nriders; i++) if (qs->riders[i].rider == ref) return; /* sits in a cart */
    const AiActor *a = ai_find(qs, ref);
    for (u32 i = 0; !a && i < OSK_Q_AI_MAX; i++) if (qs->ai_ref[i] && qs->ai[i].mount == ref) a = &qs->ai[i]; /* the horse goes where its rider does */
    if (!a) return;
    if (a->fly && a->fly != OSK_QAI_FLY_SITS) { memcpy(v, a->fly_v, 12); return; }
    Spot cur;
    if ((!a->moving && !a->walking) || !osk_q_ref_loc(qs, a->ref, cur.pos, NULL, &cur.world, &cur.cell)) return;
    const f32 *to = a->walking ? a->walk : !a->wp_none && a->iwp < a->nwp ? a->wp[a->iwp] : a->goal;
    const f32 dx = to[0] - cur.pos[0], dy = to[1] - cur.pos[1], d = sqrtf(dx * dx + dy * dy), sp = kSpeed[a->speed & 3];
    if (d < 1.f) return;
    v[0] = dx / d * sp;
    v[1] = dy / d * sp;
}
void osk_q_ai_cond_state(const OskQuestSys *qs, u32 ref, int *moving, int *sitting, int *flying_state) {
    int mv = 0, sit = 0, fly = 0;
    if (qs && ref) {
        if (ref == OSK_PLAYER_REF) {
            if (qs->player_vehicle || qs->player_seat || qs->pmount.ref) sit = 3; /* Sitting */
        } else {
            for (u32 i = 0; i < qs->nriders; i++)
                if (qs->riders[i].rider == ref) { sit = 3; break; }
            for (u32 i = 0; i < qs->ntethers; i++)
                if (qs->tethers[i].horse == ref && !qs->tethers[i].frozen && qs->tethers[i].horse_moving) mv = 1;
            const AiActor *a = ai_find((OskQuestSys *)qs, ref);
            if (a) {
                if (a->moving) mv = 1;
                if (!sit && (a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_USE_IDLE_MARKER || (a->proc == OSK_AIPROC_EAT && osk_q_furniture_of((OskQuestSys *)qs, ref))) && a->used) sit = 3;
                /* Skyrim GetFlyingState: 0 not flying, 1 takeoff, 2 cruising, 3 hovering, 4 landing, 5 perched */
                if (a->fly == OSK_QAI_FLY_LEAVES) fly = 1;
                else if (a->fly == OSK_QAI_FLY_FREE) fly = (a->proc == OSK_AIPROC_HOVER) ? 3 : 2;
                else if (a->fly == OSK_QAI_FLY_LANDS) fly = 4;
                else if (a->fly == OSK_QAI_FLY_SITS) fly = 5;
            }
            for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->dragon_ground); i++)
                if (qs->dragon_ground[i] == ref) fly = 0;
        }
    }
    if (moving) *moving = mv;
    if (sitting) *sitting = sit;
    if (flying_state) *flying_state = fly;
}
int osk_quest_rider_vehicle(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u32 *vehicle) {
    u32 i = 0;
    while (i < qs->nriders && qs->riders[i].rider != ref) i++;
    if (i == qs->nriders) return 0;
    u32 v = qs->riders[i].vehicle, w, c;
    f32 h, r[9];
    if (!veh_loc((OskQuestSys *)qs, v, pos, &h, &w, &c)) return 0;
    vehicle_matrix(qs, v, h, r);
    if (rot) osk_refr_rot_from3(r, rot);
    if (vehicle) *vehicle = v;
    return 1;
}
u64 osk_quest_actor_idle_clip(const OskQuestSys *qs, u32 ref) {
    if (!qs->t.idlc) return 0;
    for (u32 i = 0; i < qs->nidle_play; i++) {
        if (qs->idle_play[i].ref != ref) continue;
        const u32 *row = (const u32 *)osk_rec_find(qs->t.idlc, qs->idle_play[i].idle);
        u64 key = row ? ((u64)row[1] << 32) | row[0] : 0;
        if (key == osk_path_key("meshes/actors/character/animations/cartdriversway.hkx")) /* the one file not named after its event */
            key = osk_path_key("meshes/actors/character/animations/cartdriveridlesway.hkx");
        return key;
    }
    return 0;
}
/* Issue #4: furniture used on the floor (Skyrim.esm FURN, no seat the furniture clips know): the loop its idle tree
 * plays once the actor is in it (IdleWounded01FloorMarkerRoot -> IdleWounded_01 -> mt_wounded_01.hkx ...). The marker
 * is at the reference's origin, facing its way. */
static const struct { u32 furn; const char *clip; } kFloorIdle[] = {
    {0x000D8738u, "mt_wounded_01"}, {0x000D873Du, "mt_wounded_02"}, {0x00107EFAu, "mt_wounded_02"},
    {0x000D873Eu, "mt_wounded_03"}, {0x000E8E4Eu, "idlekneelidle"}, {0x000F11F1u, "idleblessingkneel_loop"},
    {0x000F9AA1u, "idleblessingkneel_loop"}, {0x000C4EFDu, "idlesit_crosslegged"}, {0x00108D3Cu, "idlesit_crosslegged"},
    {0x000C482Eu, "idlelaydown"}, {0x000E605Cu, "idlelaydown"},
    {0x00103442u, "carttraveldriveridle"}, /* CartFurnitureDriver: a carriage's driver, up on his seat */
    {0x000A19DFu, "aoboundkneesidle"}, {0x000C4820u, "idleshackled"}, /* captives: on their knees, tied; in a wall's shackles */
    {0x0010ACAAu, "idlewriteledgeridle"}, /* HadvarWriteLedger: the list at Helgen's block, book and quill in hand */
};
u64 osk_quest_furniture_floor_clip(const OskQuestSys *qs, u32 furn_ref) {
    const u32 base = furn_ref ? osk_q_ref_base(qs, furn_ref) : 0;
    for (u32 k = 0; base && k < OSK_ARRAY_COUNT(kFloorIdle); k++)
        if (kFloorIdle[k].furn == base) {
            char path[96];
            snprintf(path, sizeof path, "meshes/actors/character/animations/%s.hkx", kFloorIdle[k].clip);
            return osk_path_key(path);
        }
    return 0;
}
int osk_quest_actor_furniture_idle(const OskQuestSys *qs, u32 ref, f32 pos[3], f32 rot[3], u64 *clip) {
    const AiActor *a = qs ? ai_find((OskQuestSys *)qs, ref) : NULL;
    if (!a || !a->pkg || !a->target) return 0;
    /* in it while going there, and after: a sit / idle-marker package is complete once the actor is in the furniture
     * (package_done drops the directive to HOLD), but the actor stays in it until another package takes over, as in
     * the original (Helgen's wounded lay down for 1.5 s and stood up again) */
    const int in_it = a->done && a->used &&
                      (a->proc == OSK_AIPROC_SIT || a->proc == OSK_AIPROC_SLEEP || a->proc == OSK_AIPROC_EAT ||
                       a->proc == OSK_AIPROC_USE_IDLE_MARKER);
    if (a->kind != OSK_QAI_DIR_USE && !in_it) return 0;
    const u64 c = osk_quest_furniture_floor_clip(qs, a->target);
    if (!c || !osk_q_ref_loc(qs, a->target, pos, rot, NULL, NULL)) return 0;
    *clip = c;
    return 1;
}
f32 osk_quest_actor_idle_elapsed(const OskQuestSys *qs, u32 ref) {
    if (!qs) return -1.f;
    for (u32 i = 0; i < qs->nidle_play; i++)
        if (qs->idle_play[i].ref == ref) {
            f32 dt = qs->fx_clock - qs->idle_play[i].started;
            return dt > 0.f ? dt : 0.f;
        }
    return -1.f;
}
u32 osk_quest_moved_props(const OskQuestSys *qs, u32 *forms, u32 max) {
    u32 n = 0;
    for (u32 i = 0; i < qs->ntethers && n < max; i++) forms[n++] = qs->tethers[i].cart;
    for (u32 i = 0; i < qs->ref_cap && n < max; i++) {
        REFS_AHEAD(qs, i);
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & RS_MOVED) || (r->flags & (RS_DYNAMIC | RS_DELETED)) || r->form == OSK_PLAYER_REF) continue;
        /* (what is home_loaded and not elsewhere is in the player's space; asked first, as this costs nothing) */
        if (qs->player_cell ? r->cell != qs->player_cell : (r->cell || r->world != qs->player_world)) continue;
        const OskRecRefLoc *l = osk_q_refl(qs, r->form);
        if (!l || (l->flags & OSK_REFL_ACTOR) || osk_quest_ref_elsewhere(qs, r->form) || !home_loaded(qs, r->form)) continue;
        u32 k = 0;
        while (k < n && forms[k] != r->form) k++;
        if (k == n) forms[n++] = r->form;
    }
    return n;
}
/* Actors a script moved (MoveTo) that now stand in this space, with or without a package (MQ301 25: Arngeir, put in
 * High Hrothgar's courtyard by MQ206's end with no package of his own, was never there to talk to). */
u32 osk_quest_moved_actors_in(const OskQuestSys *qs, u32 world, u32 cell, const f32 at[3], f32 range, u32 *forms, u32 max) {
    u32 n = 0;
    for (u32 i = 0; qs && i < qs->ref_cap && n < max; i++) {
        REFS_AHEAD(qs, i);
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & RS_MOVED) || (r->flags & (RS_DYNAMIC | RS_DELETED)) || r->form == OSK_PLAYER_REF) continue;
        const f32 dx = r->pos[0] - at[0], dy = r->pos[1] - at[1];
        if (r->cell ? r->cell != cell : (cell || r->world != world)) continue;
        if (!r->cell && dx * dx + dy * dy > range * range) continue; /* (outdoors: near) */
        const OskRecRefLoc *l = osk_q_refl(qs, r->form);
        if (l && l->flags & OSK_REFL_ACTOR) forms[n++] = r->form;
    }
    return n;
}
int osk_quest_player_vehicle(const OskQuestSys *qs, f32 pos[3]) {
    if (!qs->player_vehicle) return 0;
    memcpy(pos, qs->player_vehicle_pos, 12);
    return 1;
}

/* T-QUEST2: the interior the player enters loads with its scripted references: their own scripts get OnCellLoad /
 * OnLoad / OnCellAttach (puzzle rings take their start position there and the keyhole counts the solved ones;
 * HallofStoriesDiskScript). Scripts attach on demand otherwise, so this pass walks the placed references for scripted
 * ones in that cell: CELL_PASS_ROWS of them and at most CELL_PASS_SENDS events per update (T-QSPIKE: no spike
 * on entering a big interior). Exteriors: refs are attached when touched (osk_quest_vm_attach_on_demand). */
#define CELL_PASS_FORMS 1024
#define CELL_PASS_ROWS 4096 /* REFL rows: one compare each, unless it is in the cell */
#define CELL_PASS_SENDS 6
int osk_q_ref_load(OskQuestSys *qs, u32 ref) {
    if (quest_trace_on()) OSK_LOGI("TRACE cell load %08X disabled %d", ref, osk_quest_ref_disabled(qs, ref));
    const RefState *r = osk_q_ref(qs, ref, 0);
    /* a fresh attach already queues OnLoad + OnCellLoad + OnCellAttach (osk_quest_vm_attach_on_demand) */
    if (!r || !(r->flags & (1u << 31))) return osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
    if ((r->flags & (RS_LOADED | RS_LOADED_SAVE)) == RS_LOADED) { /* told already, as something touched it */
        if (!(r->flags & RS_LOADED_OFF) || osk_quest_ref_disabled(qs, ref)) return 0;
        osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_onload, NULL, 0); /* enabled since, by its parent */
        osk_q_ref_told(qs, ref, 1);
        return 1;
    }
    /* Saved while it moved: its script waits for the end of that and only then writes down which way it stands. OnLoad before
     * it put a gate back the old way round, the script took it for the new one, and from then on its lever did the opposite
     * (the spikes of Saarthal stayed up for good). It hears that it loaded once it stands. */
    if (r->flags & RS_LOADED && qs->nload_late < OSK_ARRAY_COUNT(qs->load_late) && osk_script_latent_on(qs->vm, OSK_QL_ANIM, ref)) {
        qs->load_late[qs->nload_late++] = ref;
        return 0;
    }
    const u32 ev[3] = {qs->n_oncellload, osk_quest_ref_disabled(qs, ref) ? OSK_SCR_NONE : qs->n_onload, qs->n_oncellattach};
    for (u32 k = 0; k < 3; k++) {
        if (ev[k] == OSK_SCR_NONE) continue;
        if (r->flags & RS_LOADED) osk_script_send_event_again(qs->vm, osk_script_obj(ref, 0), ev[k]); /* a saved game made here */
        else osk_script_send_event(qs->vm, osk_script_obj(ref, 0), ev[k], NULL, 0);
    }
    osk_q_ref_told(qs, ref, 1);
    return 1;
}
/* Switched off while it was there: its model goes, and that is what OnUnload tells (TESV.exe 0x4e6850: the one place both events
 * come from). Windhelm's barricades leave the streets with the siege and open the way for everybody by it. */
int osk_q_ref_off(OskQuestSys *qs, u32 ref) {
    RefState *r = osk_q_ref(qs, ref, 0);
    if (!r || (r->flags & (RS_LOADED | RS_LOADED_OFF | 1u << 31)) != (RS_LOADED | 1u << 31) || ref == OSK_PLAYER_REF || qs->n_onunload == OSK_SCR_NONE) return 0;
    osk_script_send_event_handled(qs->vm, osk_script_obj(ref, 0), qs->n_onunload, NULL, 0);
    r->flags |= RS_LOADED_OFF;
    if (quest_trace_on()) OSK_LOGI("TRACE off %08X", ref);
    return 1;
}
/* What a script did when its thing loaded it undoes when the player is gone from there: OnUnload, OnCellDetach. The dust in
 * the caves, spears, spell traps and catapults loop until then, and every visit left one more thread of each behind until
 * none was free; some quests go on only once their place is out of sight (Valtheim Towers). Things in the cell the player
 * leaves hear it at once, all others as this comes round the references, UNLOAD_ROWS an update; those out of doors that no
 * list brings back (carriage_onload_step, fx_onload_step) hear here too that they load again. */
#define UNLOAD_ROWS 256
#define UNLOAD_SENDS 6
static int ref_near(const OskQuestSys *qs, u32 ref, s32 cells) {
    f32 p[3];
    u32 w = 0, c = 0;
    if (qs->cfg.assume_loaded || !osk_q_ref_loc(qs, ref, p, NULL, &w, &c)) return 1;
    if (c || qs->player_cell) return c == qs->player_cell;
    if (w != qs->player_world) return 0;
    const s32 dx = (s32)floorf(p[0] / 4096.f) - (s32)floorf(qs->player_pos[0] / 4096.f), dy = (s32)floorf(p[1] / 4096.f) - (s32)floorf(qs->player_pos[1] / 4096.f);
    return dx >= -cells && dx <= cells && dy >= -cells && dy <= cells;
}
static void unload_step(OskQuestSys *qs, int all);
/* scripts of its own, or of the thing it is made from (most gates: default2StateActivator is on the ACTI only, and closes
 * them on OnLoad; without the pass that came with the lever's OnActivate and raced with its "open") */
static int cell_pass_scripted(const OskQuestSys *qs, u32 ref, const OskRecRefLoc *l) {
    const OskScrBindForm *b = osk_script_bindings_find(qs->bind, ref);
    const OskScrBindAttach *at = b ? (const OskScrBindAttach *)((const u8 *)qs->bind + b->attach_off) : NULL;
    for (u32 k = 0; b && b->kind == OSK_SCR_BK_REFR && k < b->attach_count; k++) if (at[k].alias == 0) return 1;
    /* (people hear it as they appear; but who is switched off never appears, and it is his script that switches him on: the bard hired
     * for a Hearthfire home) */
    return l->base && (!(l->flags & OSK_REFL_ACTOR) || osk_quest_ref_disabled(qs, ref)) && osk_script_bindings_find(qs->bind, l->base) != NULL;
}
static void load_late_step(OskQuestSys *qs) {
    for (u32 i = 0; i < qs->nload_late;) {
        const u32 ref = qs->load_late[i];
        if (osk_script_latent_on(qs->vm, OSK_QL_ANIM, ref)) { i++; continue; }
        qs->load_late[i] = qs->load_late[--qs->nload_late];
        if (osk_q_ref_loaded(qs, ref)) osk_q_ref_load(qs, ref);
    }
}
/* A trap that a saved game of an older version holds the wrong way round (see load_late): its bars are up though the quest has
 * not sprung it yet, or has let the player go. The lever that works all of them is thrown once more. */
static void trap_right_step(OskQuestSys *qs, f32 dt) {
    enum { MG02 = 0x1F252, CELL = 0x15220, LEVER = 0xBC8B8 };
    static const u32 bars[2] = {0xB9759, 0xB9755}; /* one in each way into the room of Saarthal's amulet */
    int up = qs->player_cell == CELL && !qs->cl_active && !qs->nload_late && !qs->nxact;
    for (u32 i = 0; up && i < 2; i++) {
        const RefState *r = osk_q_ref(qs, bars[i], 0);
        up = r && (r->flags & (RS_LOADED | RS_OPEN_SET | RS_OPEN)) == (RS_LOADED | RS_OPEN_SET);
    }
    /* (he has the amulet, and has not used it on the wall: so it should be) */
    if (up && osk_quest_stage_done(qs, MG02, 40) && osk_quest_objective_state(qs, MG02, 40) <= 0) up = 0;
    if (!up) { qs->trap_t = 0.f; return; }
    if ((qs->trap_t += dt) < 6.f) return; /* (longer than they take, with what throws the lever) */
    qs->trap_t = 0.f;
    OSK_LOGI("quest: the bars of Saarthal were left up: down with them");
    osk_quest_activate(qs, LEVER, LEVER);
}
/* The vision of Saarthal begins as he and Tolfdir come to its place, and only if neither fights then: with the fight over nobody
 * steps into the triggers again (Tolfdir walks through the player's flames as the wall gives way, and takes it ill), and the quest
 * stood still for good. Begun again when it should run and does not; so do games saved like that. */
static s32 quest_var(OskQuestSys *qs, u32 quest, const char *name) {
    OskScriptValue v;
    const u32 id = osk_script_name(qs->vm, name);
    return id != OSK_SCR_NONE && osk_script_form_get_var(qs->vm, quest, 0, id, &v) == OSK_OK ? v.v.i : 0;
}
static void vision_right_step(OskQuestSys *qs, f32 dt) {
    enum { MG02 = 0x1F252, CELL = 0x15220, MONKS = 0xFBFDD, VISION = 0x25147, TOLFDIR = 0x1C1A1 };
    static const f32 place[3] = {-1143.f, 6269.f, -240.f};
    f32 p[3], *t = &qs->vision_t;
    u32 w, c;
    int due = qs->player_cell == CELL && !qs->cl_active && !qs->talking && osk_quest_is_running(qs, MG02) && osk_quest_stage_done(qs, MG02, 40) &&
              !osk_quest_stage_done(qs, MG02, 50) && !osk_quest_scene_playing(qs, VISION);
    if (due) { /* 1: Tolfdir is on his way, 2: he is there, 3: the vision has begun */
        const s32 at = quest_var(qs, MG02, "::TolfdirUpdate_var");
        due = (at == 3 || (at == 2 && quest_var(qs, MG02, "::PlayerVisionReady_var") == 1)) && !osk_quest_combat_target(qs, TOLFDIR) &&
              osk_q_cond_value(qs, OSK_CF_IS_IN_COMBAT, OSK_PLAYER_REF, 0, 0) == 0.f;
    }
    for (u32 i = 0; due && i < 2; i++) { /* both at the place */
        due = osk_quest_ref_position(qs, i ? TOLFDIR : OSK_PLAYER_REF, p, &w, &c) && c == CELL;
        const f32 dx = p[0] - place[0], dy = p[1] - place[1];
        due = due && dx * dx + dy * dy < 700.f * 700.f;
    }
    if (!due) { *t = 0.f; return; }
    if ((*t += dt) < 12.f) return; /* (longer than all that comes before its scene) */
    *t = 0.f;
    OSK_LOGI("quest: the vision of Saarthal did not begin: now");
    osk_script_send_event(qs->vm, osk_script_obj(MG02, 0), osk_script_name(qs->vm, "TriggerVision"), NULL, 0);
}
static void cell_pass_step(OskQuestSys *qs) {
    if (qs->player_cell != qs->cl_cell) {
        if (qs->place_unknown) qs->unload_due = 1;
        else unload_step(qs, 1);
        qs->cl_cell = qs->player_cell;
        qs->cl_next = qs->cl_mnext = 0;
        qs->cl_active = qs->player_cell && qs->bind && qs->t.refl;
    }
    if (!qs->cl_active) return;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)h + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)h + h->rows_offset);
    u32 end = qs->cl_next + CELL_PASS_ROWS < h->count ? qs->cl_next + CELL_PASS_ROWS : h->count, sent = 0;
    for (; qs->cl_next < end && sent < CELL_PASS_SENDS; qs->cl_next++) {
        if (rows[qs->cl_next].cell != qs->cl_cell) continue;
        const u32 ref = keys[qs->cl_next];
        const RefState *r = osk_q_ref(qs, ref, 0);
        if (r && (r->flags & RS_MOVED) && r->cell != qs->cl_cell) continue; /* T-QUEST8: it is not here any more */
        if (!cell_pass_scripted(qs, ref, &rows[qs->cl_next]) || !osk_q_ref_load(qs, ref)) continue;
        qs->ai_st.cell_load_refs++;
        sent++;
    }
    if (qs->cl_next < h->count) return;
    /* T-QUEST8: then the refs that were moved into the cell (CW03: the Legate in Dragonsreach; his OnLoad starts the
     * siege) */
    end = qs->cl_mnext + CELL_PASS_FORMS < qs->ref_cap ? qs->cl_mnext + CELL_PASS_FORMS : qs->ref_cap;
    for (; qs->cl_mnext < end && sent < CELL_PASS_SENDS; qs->cl_mnext++) {
        const RefState *r = &qs->refs[qs->cl_mnext];
        if (!r->form || (r->flags & (RS_MOVED | RS_DYNAMIC | RS_DELETED)) != RS_MOVED || r->cell != qs->cl_cell || r->form == OSK_PLAYER_REF) continue;
        const OskRecRefLoc *l = osk_q_refl(qs, r->form);
        if (!l || l->cell == qs->cl_cell || !osk_q_ref_load(qs, r->form)) continue;
        qs->ai_st.cell_load_refs++;
        sent++;
    }
    if (qs->cl_mnext >= qs->ref_cap) qs->cl_active = 0;
}

/* Exterior refs of FX* presentation scripts (REFL OSK_REFL_FX_ONLOAD; FXChargenFXScript lays the opening's fog,
 * needles, imagespace and weather on its OnLoad): OnLoad when the player comes within the loaded grid (about 2.5
 * cells), again after he went away and came back, as the game does when their 3D loads. Presentation only: these
 * scripts set no quest state, so this is on, unlike the general exterior pass below. */
#define FX_ONLOAD_MAX 1024
static struct { const OskQuestSys *qs; u32 n, tick; u32 ref[FX_ONLOAD_MAX], world[FX_ONLOAD_MAX]; f32 px[FX_ONLOAD_MAX], py[FX_ONLOAD_MAX]; u8 loaded[FX_ONLOAD_MAX]; } g_fx;
static void fx_onload_step(OskQuestSys *qs) {
    if (!qs->t.refl || !qs->bind) return;
    if (g_fx.qs != qs) {
        g_fx.qs = qs;
        g_fx.n = 0;
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        for (u32 i = 0; i < h->count && g_fx.n < FX_ONLOAD_MAX; i++)
            if (rows[i].flags & OSK_REFL_FX_ONLOAD) {
                const u32 k = g_fx.n++;
                g_fx.loaded[k] = 0;
                g_fx.ref[k] = keys[i];
                g_fx.world[k] = rows[i].world;
                g_fx.px[k] = rows[i].pos[0];
                g_fx.py[k] = rows[i].pos[1];
            }
    }
    if ((g_fx.tick++ % 10u) != 0 || qs->player_cell || !qs->player_world) return;
    const u32 pw = qs->player_world;
    const f32 ppx = qs->player_pos[0], ppy = qs->player_pos[1];
    for (u32 i = 0; i < g_fx.n; i++) {
        if (g_fx.world[i] != pw) { g_fx.loaded[i] = 0; continue; }
        const f32 dx = g_fx.px[i] - ppx, dy = g_fx.py[i] - ppy, d2 = dx * dx + dy * dy;
        if (g_fx.loaded[i]) { if (d2 > 14000.f * 14000.f) g_fx.loaded[i] = 0; continue; }
        if (d2 > 10240.f * 10240.f || osk_quest_ref_disabled(qs, g_fx.ref[i])) continue;
        g_fx.loaded[i] = 1;
        /* the grid here is the game's (5x5 loaded cells), not the drawn detail radius, which quality may lower:
         * a fresh attach sends OnLoad itself only inside the drawn radius */
        const RefState *r = osk_q_ref(qs, g_fx.ref[i], 0);
        const int fresh = !r || !(r->flags & (1u << 31));
        const int n = fresh ? osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, g_fx.ref[i], 0) : 1;
        const int had = r && r->flags & RS_LOADED; /* a saved game made here */
        osk_trace("fx", "onload %08X%s%s", (unsigned)g_fx.ref[i], fresh ? " attach" : "", n ? "" : " (no scripts)");
        if (n && (!fresh || !osk_q_ref_loaded(qs, g_fx.ref[i])) && qs->n_onload != OSK_SCR_NONE) {
            if (had && !fresh) osk_script_send_event_again(qs->vm, osk_script_obj(g_fx.ref[i], 0), qs->n_onload);
            else osk_script_send_event(qs->vm, osk_script_obj(g_fx.ref[i], 0), qs->n_onload, NULL, 0);
        }
        if (n) osk_q_ref_told(qs, g_fx.ref[i], 1);
    }
}

/* Hold carriages (CartAndHorseTether / CartDriverScript): time-sliced exterior OnCellLoad in the 5x5 cell window
 * (at most 2 scripts/frame, zero stutter) without requiring OSK_EXT_CELL_PASS=1. And what a load event out of doors
 * makes of a thing before anybody touches it: the parts of puzzles turn to their first symbol (Karthspire's cave is a world
 * of its own), doors are barred, locked or unlocked (one could walk into Mercer Frey's house by its front door). */
static const char *const kLoadAhead[] = {
    "cartandhorsetether", "cartdriverscript", "dunkarthspirepillarpuzzle", "defaultpuzzlepillarscript",
    "mq203puzzleringscript", "dunlabyrinthianmazetabletscript", "tg07bardoorscript", "barreddoor", "doorbar",
    "defaultunlockonload", "mq201embassyfrontdoorscript", "cwlockduringsiegescript", "defaultblockactivation",
    "defaultaoepushonactivatedoonce", "riftencasketdoorscript", "mg07labyrinthiandoorscript", "da02pillarscript",
    /* the rest of what is placed out of doors with a script of its own that acts on a load event (the war's missions are made
     * when a camp's cell comes near, CWMission03; roadside fights, forts that change hands, traps); not what only shows
     * something or is done by the engine itself (critters, birds, defaultDisableHavokOnLoad) */
    "wetriggerscript", "traptriggerbase", "dunkarthspireplatepuzzlescript", "defaultfireweaponscript",
    "cwarrowvolleyparentscript", "cwmissiongeneratortriggerscript", "trapbear", "duncgenabledisablescript",
    "magictrap", "trapsoulgemcontroller", "default2stateactivator", "cwdisableholdpositionmarkertrigger",
    "dunpoiraiders", "dunsetfortownership", "resourceobjectsawmillscript", "defaultaddbookscript",
    "sovngardestatuescript", "defaultblockfolloweractivation", "dunkilkreathcrystalnodescript", "tg02beehive",
    "defaultadditemnotetolinkonload", "defaultenableenclinkedref", "dunarcherpressureplatescript", "trapswingingwall",
    "mqresurrectloadtracker", "norlever01script", "defaultdisablelinkedrefonload", "trapdwethresher",
    "defaultcityendgatescenescript", "wrdrawbridge01script", "tripwire", "defaultaddtolinkonloadscript",
    "defaultdwegearscript", "mgr02pillarscript", "dunbardsleapsetstageoncelldetach", "duntreasmapscript",
    "duntreasmapdragonbridgescript", "dunclearpinepondeventmanager", "dunforelhostinitloadmarker", "dunpoilevelcheck",
    "dragontowerwallscript", "dunpoitrollbattleonstart", "mq106burialmoundscript", "defaultprisonerdoorscript",
    "dunpoisoldiersraidonstart", "wordwalltrigger02script", "wordwalltriggerbleakfallsscript", "dunpoiavalanche",
    "mqskyhavensparringtriggerscript", "dunfaldarstoothprisonerdoorscript", "coinbagscript",
    "dunpoienablerandomonload", "dbsanctuarydb10exteriorloadcheck", "defaultsetstageonload",
    "dunbloatedmansetstageonload", "tg00strongboxscript", "dunmarkarthwizardforcereferences",
    "dunposthelgenenablescript", "dunlabyrinthianelementaldoor", "dunbloatedmantogglebloodmoon",
    "dunkarthspireplatepuzzleleverscript", "festivalendscript", "skyhavensconcescript",
    "dunlabyrinthianmazestaffaltarscript",
    /* what waits for the player to leave (OnUnload, OnCellDetach only): the quest of Moss Mother Cavern is over then, Valtheim
     * Towers' too; all that is placed out of doors with such a script (they were never told they had loaded, so nor that they
     * were gone) */
    "dunmossmotherquestmanager", "dunvaltheimsetstageonunload", "dunwhiteriverwatchsetstageonunload", "dunrobbersgorgereset",
    "da06largashburhostileresetscript", "defaultdisableonresetiflocwascleared", "dunposthelgenfxdisablescript", "dunpoitundramarshdogscript",
    "defaultnofavoronload",
    /* the same of the three expansions: what a house's yard puts there once it is paid for or built (its animals switch
     * themselves on), the Forgotten Vale's statues and falling rocks, moon dial and pylons, the Soul Cairn's lightning, the
     * switched-off people of the All-Maker stones, Nchardak's water works, Miraak's altars */
    "byohhousechickenscript", "byohhousecowscript", "byohhousehorsescript", "byohhousecarriagescript", "byohhousehorkerscript",
    "byohhousemudcrabscript", "byohhousefishhatcheryscript", "byohhouseinteriorswaptrigger", "byohplantersoilscript",
    "dlchouseexteriorfinishroomscript", "dlc01soulhorseencounter", "dlc1_bf_fallingdebriscontrollerscript",
    "dlc1_bf_falmerstatuescript", "dlc1arkngthamzrumbletrigscript", "dlc1aurielsbowactivatetrigscript", "dlc1dunlevelcheck",
    "dlc1gargoyleambushscript", "dlc1ld_aetheriumpedestalref", "dlc1ld_towerrumbleshakemanager",
    "dlc1randomlightningstriketrigscript", "dlc1vcmoondialscript", "dlc1vcmoondialtilescript", "dlc1vq03barrierpylonscript",
    "norportcullisscript", "dlc2dunhaknirpoirieklingscript", "dlc2dunkarstaagthronescript", "dlc2dunnchardakdoorseal",
    "dlc2dunnchardakpedestalscript", "dlc2explodingspidereggscript", "dlc2hermaeusmorafacefxscript", "dlc2miraakaltarscript",
    "dlc2mq05hermaeusmorafxscript", "dlc2mq06dragonscript", "dlc2pillaractordisablerscript", "dlc2pillarmonsterscript",
    "dlc2rieklingbarrelambushscript", "dlc2startsvquests",
    "dlc1dunwaygatedoorscript", "dlc01soulcairntargetscript", "dlc1_2stateactivatorwithglobal", "dlc1vcembertogglescript",
    "dlc2standingstonefx", "dlc2dunstandingstonetreefx", "dlc2apofontactscript",
    /* Apocrypha's tentacles, the hours of Solstheim's traders, what is only heard */
    "dlc2trapapotentacle", "dlc2audiorepeateractivator01script", "dlc2merchmerchantschedule",
    "dlc2wordwalltriggerbendwillscript", "audiorepeateractivator01script", "dlc1trappoisonbloom",
    "dlc1vyrthurrefbossfightfxscript", "dlc1weatherchangetrigger", "dlc1wordwalltrigger02script", "dlcweatherswapzonescript"};
#define CARRIAGE_ONLOAD_MAX 1536u
#define CARRIAGE_ONLOAD_BUDGET 2u
static struct {
    const OskQuestSys *qs;
    const void *bind;
    u32 n, last_world, last_egen;
    s32 last_gx, last_gy;
    u8 valid_cell;
    u32 ref[CARRIAGE_ONLOAD_MAX], world[CARRIAGE_ONLOAD_MAX];
    s16 rx[CARRIAGE_ONLOAD_MAX], ry[CARRIAGE_ONLOAD_MAX];
    u8 loaded[CARRIAGE_ONLOAD_MAX], who[CARRIAGE_ONLOAD_MAX];
} g_carriage;
static int cx_in(s32 gx, s32 gy, u32 w, u32 cw, s32 cgx, s32 cgy);
static int load_ahead(const OskQuestSys *qs, const OskScrBindForm *f, const u32 *cls, u32 n) { /* has it one of these scripts? */
    const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + f->attach_off);
    for (u32 k = 0; k < f->attach_count; k++)
        for (u32 c = 0; at[k].alias == 0 && c < n; c++) if (cls[c] != OSK_SCR_NONE && at[k].class_name == cls[c]) return 1;
    return 0;
}
static void load_ahead_add(u32 ref, const OskRecRefLoc *l) {
    for (u32 i = 0; i < g_carriage.n; i++) if (g_carriage.ref[i] == ref) return;
    if (g_carriage.n >= CARRIAGE_ONLOAD_MAX) { OSK_LOGW("quest: no room for %08x among what loads ahead (%u)", (unsigned)ref, CARRIAGE_ONLOAD_MAX); return; }
    const u32 ci = g_carriage.n++;
    g_carriage.loaded[ci] = 0;
    g_carriage.who[ci] = (l->flags & OSK_REFL_ACTOR) != 0;
    g_carriage.ref[ci] = ref;
    g_carriage.world[ci] = l->world;
    g_carriage.rx[ci] = (s16)floorf(l->pos[0] / 4096.f);
    g_carriage.ry[ci] = (s16)floorf(l->pos[1] / 4096.f);
}
static void carriage_onload_step(OskQuestSys *qs) {
    if (!qs->t.refl || !qs->bind) return;
    if (g_carriage.qs != qs || g_carriage.bind != qs->bind) {
        g_carriage.qs = qs;
        g_carriage.bind = qs->bind;
        g_carriage.n = 0;
        g_carriage.valid_cell = 0;
        u32 cls[OSK_ARRAY_COUNT(kLoadAhead)], some = 0;
        for (u32 k = 0; k < OSK_ARRAY_COUNT(cls); k++) cls[k] = osk_script_name(qs->vm, kLoadAhead[k]), some |= cls[k] != OSK_SCR_NONE;
        if (some) {
            const OskScrBindHeader *h = (const OskScrBindHeader *)qs->bind;
            const OskScrBindForm *f = (const OskScrBindForm *)((const u8 *)h + h->form_off);
            u32 base[96], nbase = 0; /* things all of whose kind have it */
            for (u32 i = 0; i < h->form_count; i++) {
                if (!load_ahead(qs, &f[i], cls, OSK_ARRAY_COUNT(cls))) continue;
                if (f[i].kind != OSK_SCR_BK_REFR && f[i].kind != OSK_SCR_BK_ACHR) { if (nbase < OSK_ARRAY_COUNT(base)) base[nbase++] = f[i].form_id; continue; }
                const OskRecRefLoc *l = osk_q_refl(qs, f[i].form_id);
                if (l && !l->cell) load_ahead_add(f[i].form_id, l);
            }
            const OskRecTableHeader *rh = (const OskRecTableHeader *)qs->t.refl;
            const u32 *keys = (const u32 *)((const u8 *)rh + rh->keys_offset);
            const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)rh + rh->rows_offset);
            for (u32 i = 0; nbase && i < rh->count; i++)
                for (u32 b = 0; !rows[i].cell && b < nbase; b++) if (rows[i].base == base[b]) load_ahead_add(keys[i], &rows[i]);
            OSK_LOGI("quest: %u things out of doors get their load events when the player comes near", (unsigned)g_carriage.n);
        }
    }
    if (!g_carriage.n || qs->player_cell || !qs->player_world) return;
    const s32 gx = (s32)floorf(qs->player_pos[0] / 4096.f), gy = (s32)floorf(qs->player_pos[1] / 4096.f);
    if (g_carriage.valid_cell && g_carriage.last_world == qs->player_world && g_carriage.last_gx == gx &&
        g_carriage.last_gy == gy && g_carriage.last_egen == qs->enable_gen)
        return;
    u32 sent = 0, more = 0;
    for (u32 i = 0; i < g_carriage.n; i++) {
        const u32 ref = g_carriage.ref[i];
        if (g_carriage.world[i] != qs->player_world) { g_carriage.loaded[i] = 0; continue; }
        const s32 rx = g_carriage.rx[i], ry = g_carriage.ry[i];
        if (g_carriage.loaded[i]) {
            if (rx < gx - 3 || rx > gx + 3 || ry < gy - 3 || ry > gy + 3) g_carriage.loaded[i] = 0;
            continue;
        }
        if (g_carriage.who[i] && !osk_quest_ref_disabled(qs, ref)) continue; /* (somebody who is there hears it as his AI begins) */
        if (!cx_in(rx, ry, g_carriage.world[i], qs->player_world, gx, gy)) continue; /* (what is switched off hears of its cell too: it may switch itself on then) */
        if (sent >= CARRIAGE_ONLOAD_BUDGET) { more = 1; continue; }
        g_carriage.loaded[i] = 1;
        if (osk_q_ref_load(qs, ref)) {
            qs->ai_st.cell_load_refs++;
            sent++;
        }
    }
    if (!more) {
        g_carriage.valid_cell = 1;
        g_carriage.last_world = qs->player_world;
        g_carriage.last_gx = gx;
        g_carriage.last_gy = gy;
        g_carriage.last_egen = qs->enable_gen;
    }
}

void osk_quest_player_place_known(OskQuestSys *qs, int known) {
    if (!qs) return;
    if (known || !qs->place_unknown) qs->unknown_t = 0.f;
    qs->place_unknown = known ? 0 : 1;
}
static void unload_step(OskQuestSys *qs, int all) {
    if (qs->place_unknown && qs->unknown_t < 3.f) return;
    if (qs->unload_due) all = 1, qs->unload_due = 0;
    if (!qs->bind || (!qs->player_cell && !qs->player_world) || qs->player_move_pending) return;
    if (qs->un_next >= qs->ref_cap || all) qs->un_next = 0;
    const u32 end = !all && qs->un_next + UNLOAD_ROWS < qs->ref_cap ? qs->un_next + UNLOAD_ROWS : qs->ref_cap;
    /* (the lists first: they tell those in them, and only once) */
    const int back = !all && !qs->cl_active && (qs->player_cell || !g_carriage.n || g_carriage.valid_cell);
    u32 sent = 0;
    for (; qs->un_next < end && (all || sent < UNLOAD_SENDS); qs->un_next++) {
        const RefState *r = &qs->refs[qs->un_next];
        const u32 ref = r->form;
        if (!ref || !(r->flags & (RS_LOADED | RS_UNLOADED)) || ref == OSK_PLAYER_REF || (r->flags & RS_DELETED)) continue;
        if (r->flags & RS_LOADED) {
            if (ref_near(qs, ref, 3)) {
                if (!(r->flags & RS_LOADED_OFF) && osk_quest_ref_disabled(qs, ref) && osk_q_ref_off(qs, ref)) { sent++; continue; } /* (by its parent) */
                if (!(r->flags & RS_LOADED_OFF) || !osk_q_ref_loaded(qs, ref) || !osk_q_ref_load(qs, ref)) continue;
                sent++;
                continue;
            }
            const OskScriptValue self = osk_script_obj(ref, 0);
            if (!osk_quest_ref_disabled(qs, ref)) osk_script_send_event_handled(qs->vm, self, qs->n_onunload, NULL, 0);
            osk_script_send_event_handled(qs->vm, self, qs->n_oncelldetach, NULL, 0);
            osk_q_ref_told(qs, ref, 0);
            qs->ai_st.unload_events++;
            if (quest_trace_on()) OSK_LOGI("TRACE unload %08X", ref);
        } else {
            const OskRecRefLoc *l = back ? osk_q_refl(qs, ref) : NULL;
            if (!back || (l && l->flags & OSK_REFL_FX_ONLOAD) || !ref_near(qs, ref, 2) || !osk_q_ref_load(qs, ref)) continue;
        }
        sent++;
    }
}

/* T-QUEST4 experiment, off unless OSK_EXT_CELL_PASS=1: the exterior counterpart of cell_pass_step. When the player's
 * 4096-unit grid cell changes, refs with their own script that are in the new 5 x 5 window and were not in the old
 * one get OnCellLoad / OnLoad / OnCellAttach (same budget per update). Measured to make the census worse (T-QUEST3 and
 * T-QUEST4, BENCHMARK_RESULTS.md); kept for the investigation. */
static int cx_in(s32 gx, s32 gy, u32 w, u32 cw, s32 cgx, s32 cgy) { return w == cw && gx >= cgx - 2 && gx <= cgx + 2 && gy >= cgy - 2 && gy <= cgy + 2; }
static void ext_cell_pass_step(OskQuestSys *qs) {
    if (!qs->cx_on) { const char *e = getenv("OSK_EXT_CELL_PASS"); qs->cx_on = e && e[0] == '1' ? 1 : 2; }
    if (qs->cx_on != 1 || qs->player_cell || !qs->player_world || !qs->bind || !qs->t.refl) return;
    s32 gx = (s32)floorf(qs->player_pos[0] / 4096.f), gy = (s32)floorf(qs->player_pos[1] / 4096.f);
    if (gx != qs->cx_gx || gy != qs->cx_gy || qs->player_world != qs->cx_world) {
        if (!qs->cx_active) { qs->cx_ogx = qs->cx_gx; qs->cx_ogy = qs->cx_gy; qs->cx_oworld = qs->cx_world; }
        qs->cx_gx = gx; qs->cx_gy = gy; qs->cx_world = qs->player_world;
        qs->cx_next = 0;
        qs->cx_active = 1;
    }
    if (!qs->cx_active) return;
    const OskScrBindHeader *h = (const OskScrBindHeader *)qs->bind;
    const OskScrBindForm *f = (const OskScrBindForm *)((const u8 *)h + h->form_off);
    u32 end = qs->cx_next + CELL_PASS_FORMS < h->form_count ? qs->cx_next + CELL_PASS_FORMS : h->form_count, sent = 0;
    for (; qs->cx_next < end && sent < CELL_PASS_SENDS; qs->cx_next++) {
        const OskScrBindForm *b = &f[qs->cx_next];
        if (b->kind != OSK_SCR_BK_REFR) continue;
        const OskRecRefLoc *l = osk_q_refl(qs, b->form_id);
        if (!l || l->cell) continue;
        s32 rx = (s32)floorf(l->pos[0] / 4096.f), ry = (s32)floorf(l->pos[1] / 4096.f);
        if (!cx_in(rx, ry, l->world, qs->cx_world, qs->cx_gx, qs->cx_gy) || cx_in(rx, ry, l->world, qs->cx_oworld, qs->cx_ogx, qs->cx_ogy)) continue;
        const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + b->attach_off);
        int own = 0;
        for (u32 k = 0; k < b->attach_count && !own; k++) own = at[k].alias == 0;
        if (!own) continue;
        RefState *r = osk_q_ref(qs, b->form_id, 0);
        int fresh = !r || !(r->flags & (1u << 31));
        if (fresh) { if (!osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, b->form_id, 0)) continue; }
        else {
            OskScriptValue self = osk_script_obj(b->form_id, 0);
            if (qs->n_oncellload != OSK_SCR_NONE) osk_script_send_event(qs->vm, self, qs->n_oncellload, NULL, 0);
            if (qs->n_onload != OSK_SCR_NONE && !osk_quest_ref_disabled(qs, b->form_id)) osk_script_send_event(qs->vm, self, qs->n_onload, NULL, 0);
            if (qs->n_oncellattach != OSK_SCR_NONE) osk_script_send_event(qs->vm, self, qs->n_oncellattach, NULL, 0);
        }
        qs->ai_st.cell_load_refs++;
        if (getenv("OSK_EXT_CELL_TRACE")) OSK_LOGI("TRACE ext cell load %08x (%s)", (unsigned)b->form_id, fresh ? "fresh" : "attached");
        sent++;
    }
    if (qs->cx_next >= h->form_count) {
        qs->cx_active = 0;
        qs->cx_ogx = qs->cx_gx; qs->cx_ogy = qs->cx_gy; qs->cx_oworld = qs->cx_world;
    }
}

/* T-QUEST5: a tracked actor the game does not simulate (no live position: a quest-logical NPC, a dragon the app
 * cannot spawn) that is hostile to the player (osk_quest_actor_hostile) notices the player within AI_ENGAGE_RANGE in
 * the same space and enters combat with them: KV_COMBAT + OnCombatStateChanged(player, 1), once (MQ104 stage 65 waits
 * on Mirmulnir's OnCombatStateChanged). Only without a game around it (osk_quest_game_fights). Checked with the package
 * evaluation (every 0.5 s per actor). */
#define AI_ENGAGE_RANGE 6144.f
void osk_quest_game_fights(OskQuestSys *qs, int on) { if (qs) qs->game_fights = on != 0; }
static void engage_check(OskQuestSys *qs, AiActor *a) {
    /* In the game everybody is only for a moment without a body, while they load: Helgen's soldiers, just switched on, were
     * after the player from two rooms away. */
    if (qs->game_fights || a->live || a->ref == OSK_PLAYER_REF || ref_dead(qs, a->ref) || osk_quest_ref_disabled(qs, a->ref) ||
        (qs->nrestrained && osk_quest_actor_restrained(qs, a->ref)))
        return;
    const u32 *ct = osk_q_kv(qs, KV_COMBAT, a->ref, 0, 0);
    if (ct && *ct) return;
    Spot s;
    if (!osk_q_ref_loc(qs, a->ref, s.pos, NULL, &s.world, &s.cell)) return;
    if (qs->player_cell ? s.cell != qs->player_cell : (s.cell || s.world != qs->player_world)) return;
    const f32 dx = s.pos[0] - qs->player_pos[0], dy = s.pos[1] - qs->player_pos[1], dz = s.pos[2] - qs->player_pos[2], d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > AI_ENGAGE_RANGE * AI_ENGAGE_RANGE) return;
    OskRecAggro ring;
    f32 range = osk_quest_actor_aggro_range(qs, a->ref, 0, AI_ENGAGE_RANGE);
    if (osk_quest_actor_rings(qs, a->ref, 0, &ring)) range = (f32)(ring.attack ? ring.attack : ring.warn_attack); /* (nearer than that it attacks at once) */
    if (d2 > range * range || range <= 0.f) return;
    qs->ai_st.engages++;
    osk_quest_actor_combat_state(qs, a->ref, OSK_PLAYER_REF, 1);
}

static void fx_scripts_step(OskQuestSys *qs);
static void player_get_up(OskQuestSys *qs);
void osk_quest_player_sits(OskQuestSys *qs, u32 ref) {
    if (!qs || qs->player_seat == ref) return;
    player_get_up(qs);
    if (!ref) return;
    qs->player_seat = ref;
    memcpy(qs->player_seat_pos, qs->player_pos, 12);
    OskScriptValue f = osk_script_obj(ref, 0);
    if (qs->n_onsit != OSK_SCR_NONE) osk_q_ref_event(qs, OSK_PLAYER_REF, qs->n_onsit, &f, 1);
}
void osk_quest_player_plays(OskQuestSys *qs, int on) { if (qs) qs->player_plays = on != 0; }
static void player_seat_step(OskQuestSys *qs);
/* T-QUEST8: objects that break (DEST). A slot per damaged object; the stage is reached when the health falls to its
 * percentage, "cap damage" stops the damage there, a stage may eat the health itself (a burning beehive). */
static const OskRecDest *dest_of(const OskQuestSys *qs, u32 ref) {
    const u32 base = qs->t.dest && ref ? osk_q_ref_base(qs, ref) : 0;
    const OskRecDest *d = base ? (const OskRecDest *)osk_rec_find(qs->t.dest, base) : NULL;
    return d && d->n && d->n <= OSK_DEST_STAGES ? d : NULL;
}
static u32 dest_first(const OskRecDest *d) { return d->stage[0].pct >= 100 ? 0u : 0xFFu; } /* the whole object: no stage, or a first one at 100 % */
/* "Ignore external damage" (TESV.exe 0x449b40) stands on the stage that comes next, not on the one it is in: a blow, an arrow
 * or a spell does nothing to an ore vein, its own script's DamageObject does. */
static int dest_proof(const OskRecDest *d, u32 stage) {
    const u32 next = stage == 0xFF ? 0u : stage + 1u;
    return next < d->n && (d->stage[next].flags & OSK_DESTF_NO_EXTERNAL);
}
static void break_damage(OskQuestSys *qs, u32 k, const OskRecDest *d, f32 damage, int external) {
    const u32 ref = qs->breaks[k].ref;
    f32 hp = qs->breaks[k].hp - damage;
    u32 st = qs->breaks[k].stage;
    const u32 was = st;
    for (u32 n = st == 0xFF ? 0 : st + 1; n < d->n; n++) {
        const f32 at = (f32)d->health * (f32)d->stage[n].pct / 100.f;
        if (hp > at) break;
        st = n;
        if (d->stage[n].flags & OSK_DESTF_CAP || (external && dest_proof(d, n))) { if (hp < at) hp = at; break; }
    }
    qs->breaks[k].hp = hp > 0.f ? hp : 0.f;
    qs->breaks[k].stage = (u8)st;
    const u8 self = st != 0xFF && d->stage[st].dps > 0;
    qs->nbreak_self += self, qs->nbreak_self -= qs->breaks[k].self;
    qs->breaks[k].self = self;
    if (st == was) return;
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE %08X breaks: stage %d (health %.0f of %d)", (unsigned)ref, (int)d->stage[st].index, (double)hp, (int)d->health);
    if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_BREAKS, ref, osk_q_ref_base(qs, ref), (was == 0xFF ? 0u : was + 1u) | st << 8, NULL, 0, NULL); /* what goes off */
    if (d->stage[st].flags & OSK_DESTF_DISABLE) osk_q_set_disabled(qs, ref, 1);
    OskScriptValue a[2]; /* OnDestructionStageChanged(aiOldStage, aiCurrentStage) */
    memset(a, 0, sizeof a);
    a[0].type = a[1].type = OSK_SCR_T_INT;
    a[0].v.i = was == 0xFF ? 0 : (s32)was + 1; /* how many of its stages it has passed (0x448260): the pawnbroker's urn wants to hear 3 */
    a[1].v.i = (s32)st + 1;
    osk_q_ref_event(qs, ref, osk_script_name(qs->vm, "ondestructionstagechanged"), a, 2);
}
static u32 break_slot(OskQuestSys *qs, u32 ref) {
    for (u32 k = 0; k < OSK_Q_BREAK; k++) if (qs->breaks[k].ref == ref) return k;
    return OSK_Q_BREAK;
}
int osk_quest_damage_object(OskQuestSys *qs, u32 ref, f32 damage, int external) {
    const OskRecDest *d = ref == OSK_PLAYER_REF ? NULL : dest_of(qs, ref);
    if (!d) return 0;
    u32 k = break_slot(qs, ref);
    if (k == OSK_Q_BREAK) {
        k = break_slot(qs, 0);
        if (k == OSK_Q_BREAK) k = qs->break_rr++ % OSK_Q_BREAK;
        qs->nbreak_self -= qs->breaks[k].self;
        qs->breaks[k].ref = ref;
        qs->breaks[k].hp = (f32)d->health;
        qs->breaks[k].stage = (u8)dest_first(d);
        qs->breaks[k].self = 0;
    }
    if (!external || !dest_proof(d, qs->breaks[k].stage)) break_damage(qs, k, d, damage, external);
    return 1;
}
static void break_step(OskQuestSys *qs, f32 dt) {
    for (u32 k = 0; k < OSK_Q_BREAK; k++) {
        if (!qs->breaks[k].self) continue;
        const OskRecDest *d = dest_of(qs, qs->breaks[k].ref);
        if (d) break_damage(qs, k, d, (f32)d->stage[qs->breaks[k].stage].dps * dt, 0);
    }
}
/* ObjectReference.GetCurrentDestructionStage (0x448260: -1 untouched, else how many of its stages it has passed) / ClearDestruction */
int osk_q_destruction_stage(const OskQuestSys *qs, u32 ref) {
    const OskRecDest *d = dest_of(qs, ref);
    const u32 k = d ? break_slot((OskQuestSys *)qs, ref) : OSK_Q_BREAK;
    if (k == OSK_Q_BREAK) return -1;
    return qs->breaks[k].stage == 0xFF ? 0 : (int)qs->breaks[k].stage + 1;
}
int osk_q_destroyed(const OskQuestSys *qs, u32 ref) { /* its stage is one that destroys it, or a script said so (SetDestroyed) */
    const OskRecDest *d = dest_of(qs, ref);
    const u32 k = d ? break_slot((OskQuestSys *)qs, ref) : OSK_Q_BREAK;
    if (k < OSK_Q_BREAK && qs->breaks[k].stage != 0xFF && (d->stage[qs->breaks[k].stage].flags & OSK_DESTF_DESTROY)) return 1;
    return (osk_quest_actor_state(qs, ref) & OSK_QAS_DESTROYED) != 0;
}
int osk_quest_ref_destroyed(const OskQuestSys *qs, u32 ref) { return qs && ref ? osk_q_destroyed(qs, ref) : 0; }
void osk_q_clear_destruction(OskQuestSys *qs, u32 ref) {
    const u32 k = ref ? break_slot(qs, ref) : OSK_Q_BREAK;
    if (k == OSK_Q_BREAK) return;
    qs->nbreak_self -= qs->breaks[k].self;
    memset(&qs->breaks[k], 0, sizeof qs->breaks[k]);
}

static void near_step(OskQuestSys *qs);
static void wacti_step(OskQuestSys *qs);
/* A fight is over when the two are nowhere near each other any more. The game ends the fights it began as somebody leaves the loaded
 * cells, but a save made in the middle of one kept it for good: Esbern fought a man of the Ratway for the rest of the game, and every
 * scene he was to be in held still for it (the peace council never began). A part of the store each frame, all of it in half a
 * second; over once it has been so for ten seconds. Fights with the player are the game's to end. */
static void also_ends(OskQuestSys *qs, u32 actor, u32 whom);
#define APART_FAR 20000.f
#define APART_S 10.f
static struct { OskQuestSys *qs; u32 at, n; struct { u32 who, foe; f32 t; } e[8]; } s_apart;
static int fight_apart(OskQuestSys *qs, u32 who, u32 foe) {
    Spot a, b;
    if (!ref_spot(qs, who, &a)) return 0;
    if (!ref_spot(qs, foe, &b) || osk_quest_ref_disabled(qs, foe) > 0) return 1;
    return !same_space(a.world, a.cell, b.world, b.cell) || dist2d(a.pos, b.pos) > APART_FAR;
}
static void fights_apart(OskQuestSys *qs, f32 dt) {
    if (!qs->game_fights || !qs->kv_cap) return;
    if (s_apart.qs != qs) memset(&s_apart, 0, sizeof s_apart), s_apart.qs = qs;
    for (u32 i = 0; i < s_apart.n; i++) {
        const u32 who = s_apart.e[i].who, foe = s_apart.e[i].foe;
        const int still = osk_quest_combat_target(qs, who) == foe && fight_apart(qs, who, foe);
        if (still && (s_apart.e[i].t += dt) < APART_S) continue;
        s_apart.e[i] = s_apart.e[--s_apart.n];
        if (still) {
            OSK_LOGI("quest: %08X fights %08X no more: they are far from each other", (unsigned)who, (unsigned)foe);
            also_ends(qs, who, foe);
            osk_quest_actor_combat_state(qs, who, 0, 0);
        }
        return; /* (the rest next frame) */
    }
    for (u32 k = 0; k < 512u && k < qs->kv_cap; k++, s_apart.at++) {
        const KvSlot *kv = &qs->kv[s_apart.at %= qs->kv_cap];
        if (kv->kind != KV_COMBAT || kv->b || !kv->val || kv->val == OSK_PLAYER_REF || kv->a == OSK_PLAYER_REF || s_apart.n >= OSK_ARRAY_COUNT(s_apart.e)) continue;
        int has = 0;
        for (u32 i = 0; i < s_apart.n; i++) has |= s_apart.e[i].who == kv->a;
        if (has || !fight_apart(qs, kv->a, kv->val)) continue;
        s_apart.e[s_apart.n].who = kv->a, s_apart.e[s_apart.n].foe = kv->val, s_apart.e[s_apart.n].t = 0.f, s_apart.n++;
    }
}
static void alias_spells(OskQuestSys *qs);
void osk_quest_ai_update(OskQuestSys *qs, f32 dt) {
    if (qs->skipped_t > 0.f) qs->skipped_t -= dt;
    beside_step(qs, dt);
    player_seat_step(qs);
    if (qs->nxact) osk_q_activate_children_step(qs, dt);
    if (qs->nfx_scripted) fx_scripts_step(qs);
    alias_spells(qs);
    if (qs->nbreak_self) break_step(qs, dt);
    carriage_onload_step(qs);
    fights_apart(qs, dt);
    orders_step(qs, dt);
    if (!qs->t.pkai && !qs->t.trig && !qs->t.actv && !qs->ai_st.anim_regs && !qs->nriders && !qs->ntethers) return;
    u64 t0 = osk_time_us();
    if (qs->nload_late) load_late_step(qs);
    trap_right_step(qs, dt);
    vision_right_step(qs, dt);
    cell_pass_step(qs);
    fx_onload_step(qs);
    if (qs->place_unknown) qs->unknown_t += dt;
    unload_step(qs, 0);
    ext_cell_pass_step(qs);
    near_step(qs);
    wacti_step(qs);
    greeters_step(qs);
    if (qs->t.pkai) {
        u64 ts = osk_time_us();
        int ran = 1;
        if ((qs->ai_scan_t -= dt) <= 0.f) {
            qs->ai_scan_t = AI_SCAN_PERIOD;
            scan_begin(qs);
            scan_step(qs);
            if (!s_scan.active && !qs->load_active) load_pass_begin(qs);
        } else if (s_scan.active && s_scan.qs == qs) {
            scan_step(qs);
            if (!s_scan.active && !qs->load_active) load_pass_begin(qs);
        } else if (qs->load_active) load_pass_step(qs);
        else ran = 0;
        if (ran) {
            u32 sus = (u32)(osk_time_us() - ts);
            qs->ai_st.scan_runs++;
            qs->ai_st.scan_us_sum += sus;
            if (sus > qs->ai_st.scan_us_max) qs->ai_st.scan_us_max = sus;
        }
        u32 evals = 0;
        u64 teval0 = osk_time_us();
        for (u32 n = 0; n < OSK_Q_AI_MAX; n++) {
            const u32 slot = (qs->ai_rr + n) % OSK_Q_AI_MAX;
            if (!qs->ai_ref[slot]) continue;
            AiActor *a = &qs->ai[slot];
            a->eval_t -= dt;
            /* (not in the moment the player comes into another place: every force greet and what waits for one looks away then,
             * and Derkeethus, just out of his cave, was off back into it) */
            if (a->eval_t <= 0.f && !qs->player_new_space && evals < AI_EVALS_PER_UPDATE &&
                (evals == 0 || qs->repeatable || osk_time_us() - teval0 < 350u)) {
                evaluate_now(qs, a);
                evals++;
                engage_check(qs, a);
            }
            /* Fast dead check: cache static OSK_REFL_STARTS_DEAD on AiProcAux to avoid dead0_bits false-positive REFL misses. */
            int is_dead = 0;
            {
                const RefState *rs = osk_q_ref(qs, a->ref, 0);
                if (rs && (rs->flags & RS_DEAD)) is_dead = 1;
                else if (rs && (rs->flags & RS_ALIVE_SET)) is_dead = 0;
                else {
                    AiProcAux *ax = ai_aux(qs, a);
                    if (ax && ax->starts_dead) is_dead = (ax->starts_dead == 2u);
                    else {
                        is_dead = ref_dead(qs, a->ref);
                        if (ax) ax->starts_dead = (u8)(is_dead ? 2u : 1u);
                    }
                }
            }
            if (is_dead || a->mounted) continue; /* a ridden horse goes where its rider goes */
            if (qs->nriders && is_rider(qs, a->ref)) { /* in a cart: the cart moves it */
                Spot at;
                if (a->here && ref_spot(qs, a->ref, &at)) { memcpy(a->goal, at.pos, 12); a->goal_world = at.world; a->goal_cell = at.cell; }
                continue;
            }
            if (qs->nrestrained && a->ref != OSK_PLAYER_REF && osk_quest_actor_restrained(qs, a->ref)) {
                a->moving = 0;
                a->walking = 0;
                continue;
            }
            if (a->here) {
                const RefState *r = osk_q_ref(qs, a->ref, 0);
                Spot at;
                const u8 place = r ? (u8)RS_PLACE(r->flags) : 0;
                if (place != a->here_place && ref_spot(qs, a->ref, &at)) {
                    memcpy(a->goal, at.pos, 12);
                    a->goal_world = at.world;
                    a->goal_cell = at.cell;
                    a->here_place = place;
                }
            }
            if (a->fly && fly_ground_step(qs, a, dt)) continue;
            leaf_step(qs, a, dt);
        }
        qs->ai_rr = (qs->ai_rr + 7u) % OSK_Q_AI_MAX;
        turns_step(qs, dt);
        const u32 hour = (u32)(qs->game_days * 24.0);
        if (hour != qs->put_hour) qs->put_hour = hour, qs->put_i = qs->ref_cap;
        if (qs->put_i && qs->skipped_t < 2.f) put_step(qs);
    }
    if (qs->ntethers || qs->nriders) vehicles_update(qs, dt);
    if (qs->ntrig_grid) {
        u64 tt = osk_time_us();
        triggers_update(qs, dt);
        u32 tus = (u32)(osk_time_us() - tt);
        qs->ai_st.trig_runs++;
        qs->ai_st.trig_us_sum += tus;
        if (tus > qs->ai_st.trig_us_max) qs->ai_st.trig_us_max = tus;
    }
    pose_update(qs, dt);
    anim_update(qs, dt);
    ai_trace(qs, dt);
    u32 us = (u32)(osk_time_us() - t0);
    qs->ai_st.update_us_last = us;
    if (us > qs->ai_st.update_us_max) qs->ai_st.update_us_max = us;
}

/* T-QUEST8: 1 = the actor's running package is at its force greet. */
int osk_q_ai_greeting(OskQuestSys *qs, u32 ref) {
    const AiActor *a = ref ? ai_find(qs, ref) : NULL;
    return a && a->pkg && !a->done && a->proc == OSK_AIPROC_FORCE_GREET;
}

/* ---------------------------------------------------------------- scene integration */
int osk_q_ai_scene_action(OskQuestSys *qs, u32 scene, u32 row, const OskRecSceneAction *ac, int *blocking) {
    *blocking = 0;
    if (!qs->t.pkai || !qs->t.scap) return -1;
    const OskRecScen *s = qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, scene) : NULL;
    if (!s || ac->actor < 0) return 1;
    u32 actor = osk_quest_alias_ref(qs, s->quest, (u32)ac->actor);
    if (!actor || ref_dead(qs, actor)) return 1;
    AiActor *a = ai_find(qs, actor);
    if (!a) {
        a = ai_add(qs, actor);
        if (!a) return -1;
        a->seen = 1;
        evaluate(qs, a);
    }
    if (a->src != AI_SRC_SCENE || a->scene != scene || a->scene_act != (s16)row) {
        /* not running this action's package (yet): re-evaluate soon; none of its packages passes = complete */
        if (a->eval_t > 0.1f) a->eval_t = 0.f;
        const OskRecList *sl = (const OskRecList *)osk_rec_find(qs->t.scap, scene);
        if (!sl) return 1;
        const u32 *e = osk_rec_list(qs->t.scap, *sl, 2);
        for (u32 j = 0; j < sl->count; j++)
            if (e[2 * j] == ac->index && pkg_ok(qs, e[2 * j + 1], s->quest, actor, 0)) {
                *blocking = package_completes(qs, e[2 * j + 1]);
                if (*blocking) qs->ai_st.scene_pkg_blocking++;
                return 0;
            }
        return 1;
    }
    if (a->done) { qs->ai_st.scene_pkg_done++; return 1; }
    *blocking = package_completes(qs, a->pkg);
    return 0;
}
int osk_q_ai_quest_travelling(const OskQuestSys *qs, u32 quest) {
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        if (!qs->ai_ref[i]) continue;
        const AiActor *a = &qs->ai[i];
        if (a->quest != quest || !a->pkg || a->done) continue;
        if (a->proc == OSK_AIPROC_FOLLOW || a->proc == OSK_AIPROC_ORBIT || a->proc == OSK_AIPROC_HOVER ||
            (a->proc == OSK_AIPROC_FORCE_GREET && a->kind == OSK_QAI_DIR_GOTO)) continue; /* with / circling / waiting for someone */
        if (a->moving || a->kind == OSK_QAI_DIR_GOTO || a->proc == OSK_AIPROC_PATROL || a->proc == OSK_AIPROC_TRAVEL ||
            a->proc == OSK_AIPROC_ESCORT || a->proc == OSK_AIPROC_FOLLOW_TO)
            return 1;
    }
    return 0;
}
void osk_q_ai_scene_action_end(OskQuestSys *qs, u32 scene, u32 row) {
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++)
        if (qs->ai_ref[i] && qs->ai[i].src == AI_SRC_SCENE && qs->ai[i].scene == scene && qs->ai[i].scene_act == (s16)row)
            qs->ai[i].eval_t = 0.f;
}
void osk_q_ai_scene_end(OskQuestSys *qs, u32 scene) {
    if (!qs || !scene) return;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        if (!qs->ai_ref[i]) continue;
        AiActor *a = &qs->ai[i];
        if (a->src != AI_SRC_SCENE || a->scene != scene) continue;
        a->eval_t = 0.f;
        if (qs->t.pkai) evaluate(qs, a);
        else { a->pkg = 0; a->src = 0; a->scene = 0; a->scene_act = -1; }
    }
}

void osk_q_ai_debug(OskQuestSys *qs, u32 ref, char *buf, u32 cap) {
    AiActor *a = ref ? ai_find(qs, ref) : NULL;
    if (!a) {
        Spot cur;
        int ok = ref_spot(qs, ref, &cur);
        snprintf(buf, cap, "not tracked (actor %d disabled %d dead %d tracked %u) at (%.0f %.0f %.0f) w%X c%X ok %d", is_actor(qs, ref),
                 osk_quest_ref_disabled(qs, ref), ref_dead(qs, ref), qs->ai_st.tracked, (double)cur.pos[0], (double)cur.pos[1],
                 (double)cur.pos[2], cur.world, cur.cell, ok);
        return;
    }
    Spot cur;
    int ok = ref_spot(qs, ref, &cur);
    snprintf(buf, cap, "pkg %08X src %u scene %08X act %d leaf %u proc %u kind %u done %u t %.1f goal (%.0f %.0f %.0f) w%X c%X "
             "r %.0f | at (%.0f %.0f %.0f) w%X c%X d %.0f target %08X", a->pkg, a->src, a->scene, a->scene_act, a->leaf,
             a->proc, a->kind, a->done, (double)a->t, (double)a->goal[0], (double)a->goal[1], (double)a->goal[2],
             a->goal_world, a->goal_cell, (double)a->radius, (double)cur.pos[0], (double)cur.pos[1], (double)cur.pos[2],
             cur.world, cur.cell, ok ? (double)dist2d(cur.pos, a->goal) : -1.0, a->target);
}

static int is_tethered_horse(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; i < qs->ntethers; i++)
        if (qs->tethers[i].horse == ref) return 1;
    return 0;
}
static int ai_off(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    return r && (r->flags & RS_AI_OFF) != 0;
}
int osk_quest_actor_restrained(const OskQuestSys *qs, u32 actor) {
    if (!qs || !actor) return 0;
    const RefState *r = osk_q_ref((OskQuestSys *)qs, actor, 0);
    return r && (r->flags & RS_RESTRAINED) != 0;
}
void osk_q_set_restrained(OskQuestSys *qs, u32 ref, int on) {
    if (!qs || !ref) return;
    RefState *r = osk_q_ref(qs, ref, on != 0);
    if (r) r->flags = on ? (r->flags | RS_RESTRAINED) : (r->flags & ~(u32)RS_RESTRAINED);
    u32 idx = qs->nrestrained;
    for (u32 i = 0; i < qs->nrestrained; i++)
        if (qs->restrained[i] == ref) { idx = i; break; }
    if (on) {
        if (idx == qs->nrestrained && qs->nrestrained < OSK_ARRAY_COUNT(qs->restrained))
            qs->restrained[qs->nrestrained++] = ref;
        AiActor *a = ai_find(qs, ref);
        if (a) a->moving = 0, a->walking = 0;
    } else {
        if (idx < qs->nrestrained) qs->restrained[idx] = qs->restrained[--qs->nrestrained];
        AiActor *a = ai_find(qs, ref);
        if (a) a->eval_t = 0.f;
    }
}
/* An actor walking off-screen (no body: its logical position steps on): somewhere a scene waits for it, far off. */
int osk_q_ai_walking_offscreen(OskQuestSys *qs, u32 ref) {
    const AiActor *a = ai_find(qs, ref);
    return a && a->moving && !a->live;
}
/* One of a quest's scenes waits on an actor walking to it off-screen (public: the main-quest run waits, as a player would). */
int osk_quest_scene_walker_coming(const OskQuestSys *qs, const u32 *quests, u32 n) {
    if (!qs) return 0;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        const AiActor *a = &qs->ai[i];
        if (!qs->ai_ref[i] || a->src != AI_SRC_SCENE || !a->moving || a->live || a->done) continue;
        for (u32 k = 0; k < n; k++)
            if (a->quest == quests[k]) return 1;
    }
    return 0;
}
/* Whether an NPC is to sneak: its package's "Always Sneak" (PKDT 0x20000), or Actor.StartSneaking(). */
int osk_q_ai_sneaks(const OskQuestSys *qs, u32 ref) {
    if (osk_quest_actor_state(qs, ref) & OSK_QAS_SNEAK) return 1;
    const u32 pkg = osk_quest_ai_current_package(qs, ref);
    const OskRecPkai *p = pkg && qs->t.pkai ? (const OskRecPkai *)osk_rec_find(qs->t.pkai, pkg) : NULL;
    return p && (p->pkdt_flags & PKDT_ALWAYS_SNEAK) != 0;
}
/* ---------------------------------------------------------------- public API */
static void fill_dir(const OskQuestSys *qs, const AiActor *a, OskQuestAiDirective *d) {
    memset(d, 0, sizeof *d);
    d->ref = a->ref;
    d->package = a->pkg;
    d->target = a->target;
    d->kind = a->pkg ? a->kind : OSK_QAI_DIR_NONE;
    d->proc = a->proc;
    d->speed = a->speed;
    d->done = a->done;
    /* A horse harnessed to a cart must never wander/sandbox/flee once parked (prevents dragging shafts through NPCs). */
    if (is_tethered_horse(qs, a->ref) &&
        (d->proc == OSK_AIPROC_WANDER || d->proc == OSK_AIPROC_SANDBOX || d->proc == OSK_AIPROC_FLEE)) {
        d->kind = OSK_QAI_DIR_HOLD;
        d->proc = OSK_AIPROC_HOLD_POSITION;
    }
    const OskRecPkai *pk = a->pkg ? (const OskRecPkai *)osk_rec_find(qs->t.pkai, a->pkg) : NULL;
    d->unarmed = pk && (pk->pkdt_flags & 0x200000u);
    d->drawn = (pk && (pk->pkdt_flags & 0x800000u)) || (osk_quest_actor_state(qs, a->ref) & OSK_QAS_ALERT); /* (0x6dc790: Actor.SetAlert has him keep it in hand like the package's flag) */
    d->ignores = pk && (pk->pkdt_flags & 0x100000u) && !order_runs(qs, a->ref, a->pkg);
    /* issue #18: Alduin over Helgen fights from the air and never lands or perches for it (his packages there have a
     * combat style of their own, csDragonCharGenNoLandNoPerch): he keeps to the flight his package gives him. */
    d->fights = !d->ignores && a->ref != 0x00032DB7u;
    d->sneaks = pk && (pk->pkdt_flags & PKDT_ALWAYS_SNEAK) ? 1 : (osk_quest_actor_state(qs, a->ref) & OSK_QAS_SNEAK) != 0;
    if (a->ref != OSK_PLAYER_REF && osk_quest_is_teammate(qs, a->ref)) {
        /* TESV.exe 0x6c7690, 0x737520: a teammate on the player's heels (not one told to wait) goes crouched as long as the player does.
         * 0x71d2c0: with the player's weapon out a teammate has its own out as well, within fAIDistanceTeammateDrawWeapon (2000) */
        OskQuestSys *const q = (OskQuestSys *)qs;
        Spot s;
        if (!d->sneaks && a->pkg && a->proc == OSK_AIPROC_FOLLOW && a->target == OSK_PLAYER_REF) d->sneaks = osk_q_cond_value(q, OSK_CF_IS_SNEAKING, OSK_PLAYER_REF, 0, 0) != 0.f;
        if (!d->drawn && !d->unarmed && osk_q_cond_value(q, OSK_CF_IS_WEAPON_OUT, OSK_PLAYER_REF, 0, 0) != 0.f && ref_spot(q, a->ref, &s) &&
            same_space(s.world, s.cell, qs->player_world, qs->player_cell)) d->drawn = dist2d(s.pos, qs->player_pos) <= TEAMMATE_DRAWS;
    }
    if (a->pkg && a->proc == OSK_AIPROC_USE_WEAPON && a->target != a->ref) use_says(qs, a, d);
    /* A dragon whose package has it attack from a place (MQ206's first one, within 500 of its landing marker) fights there
     * on the ground. It used to take off into a fight of its own, and the heroes after it, up the cliff and off the navmesh. */
    d->stays_down = d->fires_at && a->flies == 2 && (a->fly == OSK_QAI_FLY_NONE || a->fly == OSK_QAI_FLY_SITS);
    for (u32 i = 0; i < qs->ntied && !d->tied; i++) d->tied = qs->tied[i] == ~a->ref || (qs->tied[i] == a->ref && osk_quest_get_stage(qs, 0x0003372Bu) < 145);
    { /* heading markers and idle markers say which way */
        f32 rot[3], mp[3];
        d->rides = a->mount || a->mounted;
        d->dragon = a->on_dragon ? a->mount : 0;
        const OskRecRefLoc *ml = a->mark ? osk_q_refl(qs, a->mark) : NULL;
        d->exact = ml && !(ml->flags & OSK_REFL_ACTOR) && a->proc != OSK_AIPROC_PATROL && a->proc != OSK_AIPROC_ESCORT && a->proc != OSK_AIPROC_SIT && a->proc != OSK_AIPROC_SLEEP && a->proc != OSK_AIPROC_EAT;
        /* who leads somebody ends up on the marker as well: Gianna, 28 units short of it, never stepped into the trigger
         * that begins the emperor's dinner (DB09 40) */
        if (a->proc == OSK_AIPROC_ESCORT && ml && !(ml->flags & OSK_REFL_ACTOR) && a->radius <= 128.f /* (what no radius reads as) */ && osk_q_ref_loc(qs, a->mark, mp, rot, NULL, NULL)) d->exact = dist2d(mp, a->goal) < 8.f;
        /* (but not while he waits for them on the way: Camilla walked on to the bridge whatever the player did, and ran once she
         * looked again, those behind her being so far off) */
        const AiProcAux *ax = a->proc == OSK_AIPROC_ESCORT ? ai_aux(qs, a) : NULL;
        if (ax && ax->esc_waits) d->exact = 0;
        const u32 base = a->mark && a->mark != OSK_PLAYER_REF ? (ml ? ml->base : osk_q_ref_base((OskQuestSys *)qs, a->mark)) : 0;
        if (base && (base == 0x34u || a->proc == OSK_AIPROC_USE_IDLE_MARKER) && osk_q_ref_loc(qs, a->mark, mp, rot, NULL, NULL) &&
            dist2d(mp, a->goal) < 8.f) {
            d->faces = 1;
            d->heading = rot[2];
        }
        if (a->proc == OSK_AIPROC_SIT && a->target == POSE_BLOCK && block_mark(qs, a->ref, mp, &d->heading) >= 0) d->exact = d->faces = 1;
    }
    memcpy(d->goal, a->goal, 12);
    d->act = a->act;
    d->act_n = a->act_n;
    d->act_form = a->act_form;
    if (a->act_at && osk_q_ref_loc(qs, a->act_at, d->act_pos, NULL, NULL, NULL)) d->act_at = a->act_at;
    if (a->perch && perch_spot(qs, a->perch, d->perch_pos, &d->heading)) d->perch = fly_perch_kind(qs, a->perch);
    d->fly = a->fly;
    d->fly_t = a->fly_t;
    d->world = a->fly_world ? a->fly_world : a->goal_world;
    d->cell = a->goal_cell;
    d->radius = a->radius;
    if (a->proc == OSK_AIPROC_SANDBOX || a->proc == OSK_AIPROC_WANDER) { /* on a stroll it is that spot, not anywhere about the place */
        const AiProcAux *ax = ai_aux(qs, a);
        if (ax && ax->sub_mode) d->radius = fminf(a->radius, 48.f);
        d->may = a->proc == OSK_AIPROC_SANDBOX ? osk_quest_package_may((OskQuestSys *)qs, a->pkg) : OSK_QMAY_WANDER;
    }
    if (d->kind == OSK_QAI_DIR_FOLLOW && a->target) {
        Spot s;
        if (ref_spot(qs, a->target, &s)) { memcpy(d->goal, s.pos, 12); d->world = s.world; d->cell = s.cell; }
    }
    if (a->walking) { /* where it walks now */
        const int there = fabsf(a->walk[0] - a->goal[0]) + fabsf(a->walk[1] - a->goal[1]) < 1.f;
        d->walking = 1;
        memcpy(d->goal, a->walk, 12);
        d->world = a->walk_cell ? 0 : a->walk_world;
        d->cell = a->walk_cell;
        if (!there) d->exact = d->faces = 0, d->radius = 48.f, d->leg = a->leg;
    }
    /* Actor.SetRestrained(true) / Actor.EnableAI(false): halt movement/package walking/combat in place. */
    if (qs->nrestrained && a->ref != OSK_PLAYER_REF && osk_quest_actor_restrained(qs, a->ref)) {
        Spot cur;
        if (ref_spot(qs, a->ref, &cur)) {
            memcpy(d->goal, cur.pos, 12);
            d->world = cur.world;
            d->cell = cur.cell;
        }
        d->kind = OSK_QAI_DIR_HOLD;
        d->proc = OSK_AIPROC_HOLD_POSITION;
        d->walking = 0;
        d->ignores = 1;
        d->fires_at = 0;
        d->frozen = (u32)ai_off(qs, a->ref);
        d->radius = 16.f;
    }
}
static int fill_restrained_dir(const OskQuestSys *qs, u32 ref, OskQuestAiDirective *d) {
    if (!ref || ref == OSK_PLAYER_REF || !osk_quest_actor_restrained(qs, ref) || is_rider(qs, ref) ||
        osk_quest_ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref))
        return 0;
    Spot cur;
    if (!ref_spot(qs, ref, &cur)) return 0;
    memset(d, 0, sizeof *d);
    d->ref = ref;
    d->kind = OSK_QAI_DIR_HOLD;
    d->proc = OSK_AIPROC_HOLD_POSITION;
    d->ignores = 1;
    d->frozen = (u32)ai_off(qs, ref);
    memcpy(d->goal, cur.pos, 12);
    d->world = cur.world;
    d->cell = cur.cell;
    d->radius = 16.f;
    return 1;
}
u32 osk_quest_ai_directives_space(const OskQuestSys *qs, u32 world, u32 cell, OskQuestAiDirective *out, u32 cap) {
    u32 n = 0;
    const int filter = (world || cell);
    /* Restrained / AI-disabled actors without an active quest package hold still at their current spot: first, a house full of
     * mannequins has no other way to say that they are none (the table of the packages may be full). */
    for (u32 r = 0; r < qs->nrestrained && n < cap; r++) {
        const int i = ai_slot_of(qs, qs->restrained[r]);
        if ((i < 0 || !qs->ai[i].pkg) && fill_restrained_dir(qs, qs->restrained[r], &out[n]) && (!filter || same_space(out[n].world, out[n].cell, world, cell))) n++;
    }
    for (u32 i = 0; i < OSK_Q_AI_MAX && n < cap; i++) {
        const u32 ref = qs->ai_ref[i];
        if (!ref) continue;
        const AiActor *a = &qs->ai[i];
        if (!a->pkg) continue;
        if (filter && ref != OSK_PLAYER_REF && !(qs->nrestrained && osk_quest_actor_restrained(qs, ref)) && a->kind != OSK_QAI_DIR_FOLLOW) {
            const u32 dw = a->walking ? (a->walk_cell ? 0u : a->walk_world) : a->fly_world ? a->fly_world : a->goal_world;
            const u32 dc = a->walking ? a->walk_cell : a->goal_cell;
            if (!same_space(dw, dc, world, cell)) continue;
        }
        fill_dir(qs, a, &out[n++]);
    }
    /* Harnessed cart horses with no active package hold in place instead of falling back to random wandering. */
    for (u32 t = 0; t < qs->ntethers && n < cap; t++) {
        u32 h = qs->tethers[t].horse;
        if (!h) continue;
        int found = 0;
        for (u32 k = 0; k < n && !found; k++) found = out[k].ref == h;
        if (found) continue;
        f32 hp[3], hh;
        u32 hw = 0, hc = 0;
        if (!veh_loc((OskQuestSys *)qs, h, hp, &hh, &hw, &hc)) continue;
        if (filter && !same_space(hw, hc, world, cell)) continue;
        OskQuestAiDirective *d = &out[n++];
        memset(d, 0, sizeof *d);
        d->ref = h;
        d->kind = OSK_QAI_DIR_HOLD;
        d->proc = OSK_AIPROC_HOLD_POSITION;
        d->faces = 1;
        d->heading = hh;
        memcpy(d->goal, hp, 12);
        d->world = hw;
        d->cell = hc;
        d->radius = 16.f;
    }
    return n;
}
u32 osk_quest_ai_directives(const OskQuestSys *qs, OskQuestAiDirective *out, u32 cap) {
    return osk_quest_ai_directives_space(qs, 0, 0, out, cap);
}
int osk_quest_ai_directive(const OskQuestSys *qs, u32 ref, OskQuestAiDirective *out) {
    const int i = ai_slot_of(qs, ref);
    if (i >= 0 && qs->ai[i].pkg) { fill_dir(qs, &qs->ai[i], out); return 1; }
    return fill_restrained_dir(qs, ref, out);
}
int osk_quest_package_quiet(const OskQuestSys *qs, u32 pkg, u32 bit) {
    const OskRecPkai *p = pkg ? pkai_of(qs, pkg) : NULL;
    return p && (p->keeps_quiet >> bit & 1u);
}
u32 osk_quest_ai_current_package(const OskQuestSys *qs, u32 ref) {
    const int i = ai_slot_of(qs, ref);
    return i >= 0 ? qs->ai[i].pkg : 0;
}
/* 1 = its package has it about a place (a sandbox, a stroll) and nothing moves it just now: where it really is, it chose itself */
int osk_quest_ai_about(const OskQuestSys *qs, u32 ref) {
    const int i = ai_slot_of(qs, ref);
    if (i < 0) return 0;
    const AiActor *a = &qs->ai[i];
    if (!a->pkg || a->moving || a->walking || (a->proc != OSK_AIPROC_SANDBOX && a->proc != OSK_AIPROC_WANDER)) return 0;
    /* (not yet about it: he was on his way there when the player came, and stayed where he was for good) */
    const AiProcAux *ax = ai_aux(qs, a);
    return !(a->kind == OSK_QAI_DIR_GOTO && ax && !ax->sub_mode && osk_quest_ref_moved(qs, ref, NULL, NULL, NULL, NULL));
}
int osk_quest_actor_has_task(void *user, u32 ref) {
    OskQuestSys *qs = (OskQuestSys *)user;
    if (!qs || !qs->t.pkai || !ref) return 0;
    const int i = ai_slot_of(qs, ref);
    if (i >= 0 && qs->ai[i].pkg) return qs->ai[i].src == AI_SRC_ALIAS || qs->ai[i].src == AI_SRC_SCENE;
    u32 k = 0; /* not followed (yet): only who fills an alias with packages is looked at */
    while (k < qs->nqapk && !(qs->alias_fill[qs->qapk[k].slot] == ref && (qs->qstate[qs->qapk[k].qi].flags & QS_RUNNING))) k++;
    if (k == qs->nqapk || ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref)) return 0;
    AiActor a;
    u32 quest, scene;
    s16 act;
    u8 src;
    memset(&a, 0, sizeof a);
    a.ref = ref;
    return pick(qs, &a, &quest, &scene, &act, &src) && (src == AI_SRC_ALIAS || src == AI_SRC_SCENE);
}
void osk_quest_ai_evaluate(OskQuestSys *qs, u32 ref) {
    if (!qs->t.pkai || !ref) return;
    AiActor *a = ai_find(qs, ref);
    if (!a && (ref != OSK_PLAYER_REF || qs->player_ai_driven)) { /* EvaluatePackage on an actor we do not track yet */
        a = ai_add(qs, ref);
        if (a) a->seen = 1;
    }
    if (a) evaluate(qs, a);
}
/* where the package the actor runs now has it stand */
int osk_q_ai_package_place(OskQuestSys *qs, u32 ref, f32 pos[3], u32 *world, u32 *cell) {
    osk_quest_ai_evaluate(qs, ref);
    const AiActor *a = ref ? ai_find(qs, ref) : NULL;
    if (!a || !a->pkg || a->here || a->kind == OSK_QAI_DIR_FOLLOW) return 0;
    memcpy(pos, a->goal, 12);
    *world = a->goal_world;
    *cell = a->goal_cell;
    return 1;
}
/* a bound script property of form's attached scripts (form itself, not aliases) */
static const OskScrBindProp *bind_prop(const OskQuestSys *qs, u32 form, u32 name) {
    const OskScrBindForm *bf = qs->bind && name != OSK_SCR_NONE ? osk_script_bindings_find(qs->bind, form) : NULL;
    if (!bf) return NULL;
    const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off);
    for (u32 k = 0; k < bf->attach_count; k++) {
        if (at[k].alias) continue;
        const OskScrBindProp *p = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
        for (u32 j = 0; j < at[k].prop_count; j++) if (p[j].name == name) return &p[j];
    }
    return NULL;
}
static u32 pending_trigger(OskQuestSys *qs, const u32 *quests, u32 nquests, s32 only_stage, u32 world, u32 cell,
                           const f32 pos[3], f32 max_dist, f32 out_pos[3]);
u32 osk_quest_pending_stage_trigger(OskQuestSys *qs, const u32 *quests, u32 nquests, u32 world, u32 cell,
                                    const f32 pos[3], f32 max_dist, f32 out_pos[3]) {
    return pending_trigger(qs, quests, nquests, -1, world, cell, pos, max_dist, out_pos);
}
u32 osk_quest_stage_trigger(OskQuestSys *qs, u32 quest, u32 stage, u32 world, u32 cell, const f32 pos[3], f32 max_dist,
                            f32 out_pos[3]) {
    return pending_trigger(qs, &quest, 1, (s32)stage, world, cell, pos, max_dist, out_pos);
}
/* defaultOnEnter's: it goes off for those it names (Sahrotaar's flight past Miraak's temple), 0 = the player is not one of them. */
static int trig_for_player(OskQuestSys *qs, u32 trig) {
    static const char *const kWho[] = {"triggeralias1", "triggeractor1", "triggeractor2", "triggeractor3", "triggeractor4"};
    int named = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kWho); i++) {
        const OskScrBindProp *p = bind_prop(qs, trig, osk_script_name(qs->vm, kWho[i]));
        if (!p || p->value.type != OSK_SCR_T_OBJECT || !p->value.v.u) continue;
        if (i ? p->value.v.u == 7u : p->value.aux && osk_quest_alias_ref(qs, p->value.v.u, (u32)p->value.aux - 1u) == OSK_PLAYER_REF) return 1;
        named = 1;
    }
    return !named;
}
/* The point of the volume nearest `from` (a quarter of the way in from its sides): a wide stage trigger's middle may be
 * over a drop (MQ304SetStage85 spans 6,700 units of Sovngarde's mist path; its centre has no ground under it). */
static void trig_near_point(const OskRecTrig *t, const f32 from[3], f32 out[3]) {
    f32 d[3] = {from[0] - t->pos[0], from[1] - t->pos[1], from[2] - t->pos[2]};
    if ((t->flags >> 16) == OSK_TRIG_SPHERE) {
        const f32 r = t->half[0] * 0.75f, len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const f32 k = len > r && len > 0.f ? r / len : 1.f;
        for (int i = 0; i < 3; i++) out[i] = t->pos[i] + d[i] * k;
        return;
    }
    f32 l[3];
    for (int j = 0; j < 3; j++) {
        l[j] = t->rot[0 * 3 + j] * d[0] + t->rot[1 * 3 + j] * d[1] + t->rot[2 * 3 + j] * d[2];
        const f32 h = t->half[j] * 0.75f;
        l[j] = l[j] > h ? h : l[j] < -h ? -h : l[j];
    }
    for (int i = 0; i < 3; i++) out[i] = t->pos[i] + t->rot[i * 3 + 0] * l[0] + t->rot[i * 3 + 1] * l[1] + t->rot[i * 3 + 2] * l[2];
}
/* Three or more of its objectives that he never saw lie before that stage: not the way on yet (Kolbjorn Barrow's last room
 * stands behind two more digs; its trigger, stepped into at stage 250, skips both). The main quest's are as they were. */
static int trig_too_early(const OskQuestSys *qs, u32 quest, s32 stage) {
    const int qi = osk_q_index(qs, quest);
    const OskRecQust *q = qi < 0 ? NULL : &qs->qrows[qi];
    const OskRecQuestObjective *o = q ? (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8) : NULL;
    const s32 now = (s32)osk_quest_get_stage(qs, quest);
    u32 n = 0;
    for (u32 i = 0; q && q->type != 1u && i < q->objectives.count; i++)
        n += !qs->obj_state[q->objectives.first + i] && (s32)o[i].index > now && (s32)o[i].index < stage;
    return n >= 3;
}
static u32 pending_trigger(OskQuestSys *qs, const u32 *quests, u32 nquests, s32 only_stage, u32 world, u32 cell,
                           const f32 pos[3], f32 max_dist, f32 out_pos[3]) {
    if (!qs->t.trig || !qs->bind || !qs->vm) return 0;
    u32 n_quest = osk_script_name(qs->vm, "myquest"), n_stage = osk_script_name(qs->vm, "stage");
    u32 n_pre = osk_script_name(qs->vm, "prereqstageopt"), n_actor = osk_script_name(qs->vm, "triggeractor");
    const OskRecTableHeader *h = th(qs->t.trig);
    u32 best = 0;
    s32 bs = 0x7FFFFFFF;
    f32 bd = 0, md = max_dist * max_dist;
    for (u32 i = 0; i < h->count; i++) {
        u32 form;
        const OskRecTrig *t = trig_at(qs, i, &form);
        if (cell ? t->cell != cell : (t->cell || t->world != world)) continue;
        f32 d[3] = {t->pos[0] - pos[0], t->pos[1] - pos[1], t->pos[2] - pos[2]};
        f32 d2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        if (d2 >= md) continue;
        const OskScrBindProp *pq = bind_prop(qs, form, n_quest), *ps = bind_prop(qs, form, n_stage);
        if (!pq || !ps || pq->value.type != OSK_SCR_T_OBJECT || ps->value.type != OSK_SCR_T_INT) continue;
        if (only_stage >= 0 && ps->value.v.i != only_stage) continue;
        int ours = 0;
        for (u32 k = 0; k < nquests && !ours; k++) ours = quests[k] == pq->value.v.u;
        if (!ours || !osk_quest_is_running(qs, pq->value.v.u) || osk_quest_stage_done(qs, pq->value.v.u, (u32)ps->value.v.i)) continue;
        const OskScrBindProp *pp = bind_prop(qs, form, n_pre), *pa = bind_prop(qs, form, n_actor);
        if (pp && pp->value.type == OSK_SCR_T_INT && pp->value.v.i > 0 && !osk_quest_stage_done(qs, pq->value.v.u, (u32)pp->value.v.i)) continue;
        if (pa && pa->value.type == OSK_SCR_T_OBJECT && pa->value.v.u && pa->value.v.u != OSK_PLAYER_REF) continue;
        if (trig_disabled(qs, form, t) || !trig_for_player(qs, form)) continue;
        if (only_stage < 0 && trig_too_early(qs, pq->value.v.u, ps->value.v.i)) continue;
        /* a stage the quest is past already: only close by, and last (MQ105 130, the Whirlwind Sprint gate: back down to
         * stage 12's trigger at the foot of the 7,000 steps, 27,000 units off) */
        const int past = only_stage < 0 && ps->value.v.i < osk_quest_get_stage(qs, pq->value.v.u);
        if (past && d2 > 5000.f * 5000.f) continue;
        const s32 rank = ps->value.v.i + (past ? 100000 : 0);
        /* lowest stage first (the order the level is laid out in), then nearest */
        if (rank > bs || (rank == bs && d2 >= bd)) continue;
        best = form;
        bs = rank;
        bd = d2;
        trig_near_point(t, pos, out_pos);
    }
    return best;
}

int osk_quest_trigger_spot(const OskQuestSys *qs, u32 trig, const f32 from[3], int (*ok)(void *user, f32 p[3]), void *user, f32 out[3]) {
    if (!qs->t.trig || !ok) return 0;
    const u32 n = th(qs->t.trig)->count;
    const OskRecTrig *t = NULL;
    for (u32 i = 0; i < n && !t; i++) {
        u32 form;
        const OskRecTrig *r = trig_at(qs, i, &form);
        if (form == trig) t = r;
    }
    if (!t) return 0;
    const int sphere = (t->flags >> 16) == OSK_TRIG_SPHERE;
    f32 bd = 0.f;
    int found = 0;
    for (int x = -4; x <= 4; x++)
        for (int y = -4; y <= 4; y++)
            for (int z = -3; z <= 3; z++) {
                const f32 l[3] = {t->half[0] * (f32)x / 4.5f, t->half[sphere ? 0 : 1] * (f32)y / 4.5f, t->half[sphere ? 0 : 2] * (f32)z / 3.5f};
                f32 p[3];
                for (int i = 0; i < 3; i++)
                    p[i] = t->pos[i] + (sphere ? l[i] : t->rot[i * 3 + 0] * l[0] + t->rot[i * 3 + 1] * l[1] + t->rot[i * 3 + 2] * l[2]);
                const f32 dx = p[0] - from[0], dy = p[1] - from[1], dz = p[2] - from[2], d = dx * dx + dy * dy + dz * dz;
                if ((found == 2 && d >= bd) || !trig_inside(t, p) || !ok(user, p) || !trig_inside(t, p)) continue;
                /* feet in the box itself before feet in the margin over it (a stair above Kolbjorn's shaft) */
                const f32 up = t->rot[2] * (p[0] - t->pos[0]) + t->rot[5] * (p[1] - t->pos[1]) + t->rot[8] * (p[2] - t->pos[2]);
                const int in = sphere || fabsf(up) <= t->half[2] ? 2 : 1;
                if (in < found || (in == found && d >= bd)) continue;
                found = in, bd = d, memcpy(out, p, 12);
            }
    return found != 0;
}

u32 osk_quest_door_near(const OskQuestSys *qs, u32 world, u32 cell, const f32 pos[3], f32 max_dist, f32 door_pos[3]) {
    if (!qs->t.door) return 0;
    const OskRecTableHeader *h = th(qs->t.door);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    u32 best = 0;
    f32 bd = max_dist;
    for (u32 i = 0; i < h->count; i++) {
        if (!same_space(rows[i].world, rows[i].cell, world, cell)) continue;
        if (osk_quest_ref_disabled((OskQuestSys *)qs, keys[i])) continue;
        f32 d = dist2d(rows[i].pos, pos);
        if (d >= bd) continue;
        bd = d;
        best = keys[i];
        memcpy(door_pos, rows[i].pos, 12);
    }
    return best;
}

int osk_quest_door_dest(OskQuestSys *qs, u32 door, f32 dest_pos[3], u32 *dest_world, u32 *dest_cell) {
    const OskRecDoor *d = qs->t.door ? (const OskRecDoor *)osk_rec_find(qs->t.door, door) : NULL;
    if (!d) return 0;
    const RefState *r = osk_q_ref(qs, door, 0);
    /* The people of the place: opening hours are for the player, they have the key. Nobody is locked in. */
    int locked = osk_q_door_hours(qs, door) >= 0 || (d->cell && !d->dest_cell) ? 0
               : r && (r->flags & RS_LOCKED_SET) ? (r->flags & RS_LOCKED) != 0 : (d->flags & 0x100) != 0;
    if (locked) return 0;
    memcpy(dest_pos, d->dest_pos, 12);
    *dest_world = d->dest_cell ? 0 : d->dest_world;
    *dest_cell = d->dest_cell;
    return 1;
}

u32 osk_quest_door_route(const OskQuestSys *qs, u32 world, u32 cell, const f32 pos[3], u32 to_world, u32 to_cell,
                         f32 door_pos[3], f32 dest_pos[3], u32 *dest_world, u32 *dest_cell) {
    u32 form = 0;
    const OskRecDoor *d = door_toward(qs, world, cell, pos, NULL, to_world, to_cell, &form, 1);
    if (!d) return 0;
    if (door_pos) memcpy(door_pos, d->pos, 12);
    if (dest_pos) memcpy(dest_pos, d->dest_pos, 12);
    if (dest_world) *dest_world = d->dest_world;
    if (dest_cell) *dest_cell = d->dest_cell;
    return form;
}
u32 osk_quest_player_controls(const OskQuestSys *qs) { return qs->player_controls; }
int osk_quest_player_ai_driven(const OskQuestSys *qs) { return qs->player_ai_driven; }
int osk_quest_race_menu_open(const OskQuestSys *qs) { return qs->race_menu_open; }
void osk_quest_race_menu_done(OskQuestSys *qs) { qs->race_menu_open = 0; osk_trace("ui", "race menu closed"); }
void osk_quest_ai_stats(const OskQuestSys *qs, OskQuestAiStats *out) { *out = qs->ai_st; }

/* An event to `ref`'s own scripts and to the alias scripts of every running quest holding it. */
void osk_q_ref_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc) {
    if (!ref || name == OSK_SCR_NONE) return;
    if (ref != OSK_PLAYER_REF) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
    osk_script_send_event(qs->vm, osk_script_obj(ref, 0), name, args, argc);
    osk_q_alias_event(qs, ref, name, args, argc);
    osk_q_effect_event(qs, ref, name, args, argc);
}
/* 1 while a running quest holds `ref` in a "Quest Object" alias (it cannot be dropped, sold or taken away) */
int osk_q_ref_is_quest_item(const OskQuestSys *qs, u32 ref) {
    if (!ref || !ref_in_running_alias(qs, ref)) return 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++)
            if (a[i].kind == OSK_QALIAS_REF && (a[i].flags & OSK_QALIAS_F_QUEST_OBJECT) && qs->alias_fill[q->aliases.first + i] == ref)
                return 1;
    }
    return 0;
}
/* A quest's item may be put into a container that the same quest holds as an object of its own (0x47d070): Klimmek's supplies go
 * into the chest on High Hrothgar, and into no other. */
int osk_quest_container_takes(const OskQuestSys *qs, u32 container, u32 base) {
    const u32 ref = qs && container && base ? osk_q_carried_ref(qs, OSK_PLAYER_REF, base) : 0;
    if (!ref || !ref_in_running_alias(qs, ref) || !ref_in_running_alias(qs, container)) return 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        u32 got = 0;
        for (u32 i = 0; i < q->aliases.count; i++) {
            const u32 fill = qs->alias_fill[q->aliases.first + i];
            if (a[i].kind == OSK_QALIAS_REF && a[i].flags & OSK_QALIAS_F_QUEST_OBJECT) got |= (fill == ref ? 1u : 0u) | (fill == container ? 2u : 0u);
        }
        if (got == 3u) return 1;
    }
    return 0;
}
int osk_quest_is_quest_item(const OskQuestSys *qs, u32 ref) { return qs && osk_q_ref_is_quest_item(qs, ref); }
void osk_q_alias_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc) {
    if (!ref || name == OSK_SCR_NONE || !ref_in_running_alias(qs, ref)) return;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++)
            if (a[i].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + i] == ref)
                osk_script_send_event(qs->vm, osk_script_obj(qs->qkeys[qi], (u16)(a[i].id + 1)), name, args, argc);
    }
}
void osk_quest_hit_damage(OskQuestSys *qs, f32 damage) { if (qs) qs->hit_damage = damage; }
void osk_quest_actor_hit(OskQuestSys *qs, u32 victim, u32 aggressor, u32 weapon) {
    osk_quest_actor_hit_ex(qs, victim, aggressor, weapon, 0, 0);
}
void osk_quest_actor_hit_ex(OskQuestSys *qs, u32 victim, u32 aggressor, u32 source, u32 projectile, u32 flags) {
    if (!projectile && source) { /* a spell's or a shout's: what flew is its effect's. Scripts ask for it (the wind of MQ204) */
        const OskQuestSpellRow *sr = spell_row(qs, source);
        if (sr) projectile = sr->projectile;
    }
    /* OnHit(akAggressor, akSource, akProjectile, abPowerAttack, abSneakAttack, abBashAttack, abHitBlocked) */
    OskScriptValue a[7];
    memset(a, 0, sizeof a);
    a[0] = osk_script_obj(aggressor, 0);
    a[1] = osk_script_obj(source, 0);
    a[2] = osk_script_obj(projectile, 0);
    for (int i = 3; i < 7; i++) a[i] = osk_script_bool((flags >> (i - 3)) & 1u);
    qs->ai_st.hits++;
    if (quest_trace_on()) OSK_LOGI("TRACE hit %08X by %08X with %08X, projectile %08X", (unsigned)victim, (unsigned)aggressor, (unsigned)source, (unsigned)projectile);
    osk_q_live_hit(qs, victim, aggressor, source, flags);
    osk_q_ref_event(qs, victim, qs->n_onhit, a, 7);
    if (qs->t.dest) osk_quest_damage_object(qs, victim, qs->hit_damage > 0.f ? qs->hit_damage : OSK_QUEST_OBJECT_HIT_DAMAGE, 1);
    qs->hit_damage = 0.f;
}
static u32 script_obj_range(const OskQuestSys *qs, u32 cell, u32 world, u32 *first_out) {
    const u32 w = cell ? 0u : world;
    u32 lo = 0, hi = qs->nscript_objs;
    while (lo < hi) {
        const u32 mid = lo + ((hi - lo) >> 1);
        const u32 mc = qs->script_objs[mid].cell, mw = qs->script_objs[mid].world;
        if (mc < cell || (mc == cell && mw < w)) lo = mid + 1;
        else hi = mid;
    }
    *first_out = lo;
    u32 end = lo;
    while (end < qs->nscript_objs && qs->script_objs[end].cell == cell && qs->script_objs[end].world == w) end++;
    return end - lo;
}
/* What flies out when somebody casts `spell`: Clear Skies' words are spells on the one who shouts, whose effect casts the one
 * that goes out at the fog (magicCastAnotherSpellScript). Its scripts ask which of those it was. */
static u32 spell_sent_out(OskQuestSys *qs, u32 spell) {
    const OskQuestSpellRow *r = spell_row(qs, spell);
    if (!r || r->delivery != OSK_DELIVERY_SELF) return spell;
    const OskQuestSpellFx *x = (const OskQuestSpellFx *)qs->t.sfx;
    const u32 *fx = (const u32 *)((const OskQuestSpellRow *)(x + 1) + x->count) + r->first;
    const u32 name = osk_script_name(qs->vm, "castspellname");
    for (u32 i = 0; i < r->n; i++) {
        const OskScrBindProp *p = bind_prop(qs, fx[i], name);
        if (p && p->value.type == OSK_SCR_T_OBJECT && p->value.v.u) return p->value.v.u;
    }
    return spell;
}
u32 osk_quest_shout_objects(OskQuestSys *qs, u32 shouter, u32 spell, const f32 pos[3], const f32 *dir, f32 range) {
    if (!qs || !spell || !qs->t.refl || !qs->bind) return 0;
    spell = spell_sent_out(qs, spell);
    const OskRecTableHeader *h = th(qs->t.refl);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    u32 first = 0;
    const u32 cnt = script_obj_range(qs, qs->player_cell, qs->player_world, &first);
    u32 hits = 0;
    for (u32 j = 0; j < cnt && hits < 32; j++) {
        const u32 i = qs->script_objs[first + j].row;
        const OskRecRefLoc *l = &rows[i];
        f32 dx = l->pos[0] - pos[0], dy = l->pos[1] - pos[1], dz = l->pos[2] - pos[2], d2 = dx * dx + dy * dy;
        if (d2 + dz * dz > range * range) continue;
        if (dir && d2 > 300.f * 300.f && dx * dir[0] + dy * dir[1] < 0.5f * sqrtf(d2 * (dir[0] * dir[0] + dir[1] * dir[1]))) continue;
        if (osk_quest_ref_disabled(qs, keys[i])) continue;
        osk_quest_actor_hit(qs, keys[i], shouter, spell);
        if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE shout spell %08X hits %08X", (unsigned)spell, (unsigned)keys[i]);
        hits++;
    }
    if (hits && getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE shout spell %08X hits %u objects", (unsigned)spell, (unsigned)hits);
    return hits;
}
u32 osk_quest_alias_book_near(OskQuestSys *qs, const f32 pos[3], f32 range, const u32 *skip, u32 nskip, f32 out_pos[3]) {
    if (!qs || !qs->bind) return 0;
    u32 best = 0;
    f32 bd = range * range;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, qs->qkeys[qi]);
        const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
        for (u32 i = 0; at && i < q->aliases.count; i++) {
            const u32 ref = a[i].kind == OSK_QALIAS_REF ? qs->alias_fill[q->aliases.first + i] : 0;
            if (!ref) continue;
            int scripted = 0;
            for (u32 k = 0; k < bf->attach_count && !scripted; k++) scripted = at[k].alias == (u16)(a[i].id + 1);
            if (!scripted || osk_quest_ref_kind(qs, ref) != OSK_FOURCC('B', 'O', 'O', 'K')) continue;
            int skipped = 0;
            for (u32 k = 0; k < nskip && !skipped; k++) skipped = skip[k] == ref;
            f32 p[3], r[3];
            u32 w = 0, c = 0;
            if (skipped || osk_quest_ref_disabled(qs, ref) || !osk_q_ref_loc(qs, ref, p, r, &w, &c)) continue;
            if (c != qs->player_cell || (!c && w != qs->player_world)) continue;
            const f32 dx = p[0] - pos[0], dy = p[1] - pos[1], dz = p[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
            if (d2 >= bd) continue;
            best = ref, bd = d2;
            memcpy(out_pos, p, 12);
        }
    }
    return best;
}
/* a script of form's (not its aliases') is a shout trigger: MQShoutTrigger and its children (MQ204ShoutTrigger,
 * MQSovngardeShoutTrigger), dunBlackreachDragonShoutTriggerScript */
static int shout_trigger_form(const OskQuestSys *qs, u32 form) {
    const OskScrBindForm *bf = form ? osk_script_bindings_find(qs->bind, form) : NULL;
    const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
    for (u32 k = 0; bf && k < bf->attach_count; k++) {
        const char *n = at[k].alias ? NULL : osk_script_name_str(qs->vm, at[k].class_name);
        for (const char *c = n; c && *c; c++) { /* (any case: "mqsovngardeshouttrigger") */
            static const char w[] = "shouttrigger";
            u32 j = 0;
            while (w[j] && c[j] && (c[j] | 0x20) == w[j]) j++;
            if (!w[j]) return 1;
        }
    }
    return 0;
}
u32 osk_quest_shout_object_near(OskQuestSys *qs, const f32 pos[3], f32 range, f32 out_pos[3]) {
    if (!qs || !qs->t.refl || !qs->bind) return 0;
    const OskRecTableHeader *h = th(qs->t.refl);
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    u32 best = 0;
    f32 bd = range * range;
    for (u32 i = 0; i < h->count; i++) { /* as osk_quest_shout_objects, without the cone */
        const OskRecRefLoc *l = &rows[i];
        if ((l->flags & OSK_REFL_ACTOR) || l->cell != qs->player_cell || (!l->cell && l->world != qs->player_world)) continue;
        const f32 dx = l->pos[0] - pos[0], dy = l->pos[1] - pos[1], dz = l->pos[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= bd) continue;
        if (!shout_trigger_form(qs, keys[i]) && !shout_trigger_form(qs, l->base)) continue;
        if (osk_quest_ref_disabled(qs, keys[i])) continue;
        best = keys[i], bd = d2;
        memcpy(out_pos, l->pos, 12);
    }
    return best;
}
int osk_q_spell_aimed(const OskQuestSys *qs, u32 spell) { /* it flies at something: no shout, and not at the caster */
    const OskQuestSpellRow *r = qs && spell ? spell_row(qs, spell) : NULL;
    return r && !(r->flags & OSK_QSPELL_SHOUT) && r->delivery != OSK_DELIVERY_SELF;
}
static u32 alias_things(const OskQuestSys *qs, const u32 **out);
u32 osk_quest_spell_objects(OskQuestSys *qs, u32 caster, u32 spell, const f32 pos[3], const f32 dir[2], f32 range) {
    const OskQuestSpellRow *sr = qs && qs->bind && qs->t.refl && spell ? spell_row(qs, spell) : NULL;
    if (spell ? !sr || (sr->flags & OSK_QSPELL_SHOUT) || sr->delivery == OSK_DELIVERY_SELF : !qs || !qs->bind || !qs->t.refl) return 0;
    const f32 dl = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]);
    u32 best = 0;
    f32 bs = range;
    u32 so_first = 0;
    const u32 so_cnt = script_obj_range(qs, qs->player_cell, qs->player_world, &so_first);
    for (u32 pass = 0; pass < 2; pass++) {
        /* scripted objects of the cell/world (pre-indexed at init), then objects quest aliases with scripts hold */
        const OskRecTableHeader *h = th(qs->t.refl);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        const u32 *held = NULL;
        const u32 nheld = pass ? alias_things(qs, &held) : 0;
        for (u32 i = 0;; i++) {
            u32 ref = 0;
            f32 p[3];
            if (!pass) {
                if (i >= so_cnt) break;
                const u32 ri = qs->script_objs[so_first + i].row;
                const OskRecRefLoc *l = &rows[ri];
                if (fabsf(l->pos[0] - pos[0]) > range || fabsf(l->pos[1] - pos[1]) > range) continue;
                ref = keys[ri];
                memcpy(p, l->pos, 12);
            } else {
                if (i >= nheld) break;
                ref = held[i];
                u32 w = 0, c = 0;
                if (!osk_quest_ref_position(qs, ref, p, &w, &c) || !same_space(w, c, qs->player_world, qs->player_cell)) continue;
            }
            const f32 dx = p[0] - pos[0], dy = p[1] - pos[1], d = sqrtf(dx * dx + dy * dy);
            if (d >= range || fabsf(p[2] - pos[2]) > range || osk_quest_ref_disabled(qs, ref)) continue;
            if (dx * dir[0] + dy * dir[1] < (d > 64.f ? 0.978f : 0.f) * d * dl) continue;
            /* the one nearest to the line of fire, then the nearest; a trigger box only when there is nothing else */
            f32 score = fabsf(dx * dir[1] - dy * dir[0]) / (dl > 1e-4f ? dl : 1.f) + 0.1f * d;
            if (osk_q_trig_row(qs, ref) >= 0) score += 0.5f * range;
            if (score >= bs) continue;
            best = ref;
            bs = score;
        }
    }
    if (best && !spell) osk_quest_actor_hit(qs, best, caster, 0); /* the weapon in hand */
    else if (best) osk_q_spell_lands(qs, caster, spell, best);
    return best;
}
/* Cached open-addressing set of all filled alias refs across running quests (rebuilt only on alias/running change):
 * turns use_matters()'s O(1815 quests * aliases) scan per nearby activator into an O(1) L1 hash probe! */
#define RUN_ALIAS_HASH 4096u
static struct {
    const OskQuestSys *qs;
    u32 gen, rgen, overflow;
    u32 tab[RUN_ALIAS_HASH];
    u8 keeps[RUN_ALIAS_HASH]; /* what an alias makes of its person: OSK_QACT_ESSENTIAL, OSK_QACT_PROTECTED */
} s_run_alias;
/* Where the set has it: its place + 1, 0: no running quest's alias holds it, ~0: the set is too small to say. */
static u32 run_alias_at(const OskQuestSys *qs, u32 ref) {
    if (s_run_alias.qs != qs || s_run_alias.gen != qs->alias_gen + 1u || s_run_alias.rgen != qs->run_gen + 1u) {
        s_run_alias.qs = qs;
        s_run_alias.gen = qs->alias_gen + 1u;
        s_run_alias.rgen = qs->run_gen + 1u;
        s_run_alias.overflow = 0;
        memset(s_run_alias.tab, 0, sizeof s_run_alias.tab);
        memset(s_run_alias.keeps, 0, sizeof s_run_alias.keeps);
        u32 count = 0;
        for (u32 qi = 0; qi < qs->nquest; qi++) {
            if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
            const OskRecList al = qs->qrows[qi].aliases;
            const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, al, 16);
            for (u32 i = 0; i < al.count; i++) {
                const u32 f = qs->alias_fill[al.first + i];
                if (!f) continue;
                if (count >= RUN_ALIAS_HASH * 3u / 4u) { s_run_alias.overflow = 1; break; }
                u32 slot = (f * 2654435761u) & (RUN_ALIAS_HASH - 1u);
                while (s_run_alias.tab[slot] && s_run_alias.tab[slot] != f) slot = (slot + 1u) & (RUN_ALIAS_HASH - 1u);
                if (!s_run_alias.tab[slot]) { s_run_alias.tab[slot] = f; count++; }
                if (a[i].kind != OSK_QALIAS_REF) continue;
                if (a[i].flags & OSK_QALIAS_F_ESSENTIAL) s_run_alias.keeps[slot] |= OSK_QACT_ESSENTIAL;
                if (a[i].flags & OSK_QALIAS_F_PROTECTED_RT) s_run_alias.keeps[slot] |= OSK_QACT_PROTECTED;
            }
            if (s_run_alias.overflow) break;
        }
    }
    if (s_run_alias.overflow) return ~0u;
    u32 slot = (ref * 2654435761u) & (RUN_ALIAS_HASH - 1u);
    while (s_run_alias.tab[slot]) {
        if (s_run_alias.tab[slot] == ref) return slot + 1u;
        slot = (slot + 1u) & (RUN_ALIAS_HASH - 1u);
    }
    return 0;
}
u32 osk_quest_actor_protection(const OskQuestSys *cqs, u32 actor) { /* (of everybody in sight, four times a second) */
    OskQuestSys *qs = (OskQuestSys *)cqs;
    if (!qs || !actor || actor == OSK_PLAYER_REF) return 0;
    u32 base = osk_q_ref_base(qs, actor), f = 0;
    u32 bf = osk_q_npc_part_form(qs, base, OSK_TPL_BASE_DATA);
    const OskRecNpc *n = qs->t.npc && bf ? (const OskRecNpc *)osk_rec_find(qs->t.npc, bf) : NULL;
    if (n) f = ((n->acbs_flags & 0x2u) ? OSK_QACT_ESSENTIAL : 0u) | ((n->acbs_flags & 0x800u) ? OSK_QACT_PROTECTED : 0u) |
               ((n->acbs_flags & 0x80000000u) ? OSK_QACT_INVULNERABLE : 0u) | ((n->acbs_flags & 0x20000000u) ? OSK_QACT_GHOST : 0u);
    const u32 *k = base ? osk_q_kv(qs, KV_BASEFLAG, base, 0, 0) : NULL;
    if (k) f = (f & ~(*k >> 8)) | (*k & (*k >> 8) & 0xFFu);
    if (f & OSK_QACT_INVULNERABLE) { /* scripts take it off the base the level lists gave him (GetLeveledActorBase): the ash spawn that attack Raven Rock */
        const u32 l = osk_q_leveled_base(qs, actor);
        const u32 *kl = l && l != base ? osk_q_kv(qs, KV_BASEFLAG, l, 0, 0) : NULL;
        if (kl && *kl & OSK_QACT_INVULNERABLE * OSK_Q_BF_SET && !(*kl & OSK_QACT_INVULNERABLE)) f &= ~OSK_QACT_INVULNERABLE;
    }
    const RefState *gr = osk_q_ref(qs, actor, 0);
    if (gr && (gr->flags & RS_GHOST_SET)) f = (f & ~OSK_QACT_GHOST) | ((gr->flags & RS_GHOST) ? OSK_QACT_GHOST : 0u);
    /* a running quest's alias makes its actor essential (FNAM 0x40) or protected (0x400) while it holds it */
    const u32 at = f & OSK_QACT_ESSENTIAL ? 0u : run_alias_at(qs, actor);
    if (at && at != ~0u) f |= s_run_alias.keeps[at - 1u];
    else if (at)
        for (u32 qi = 0; qi < qs->nquest && !(f & OSK_QACT_ESSENTIAL); qi++) {
            if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
            const OskRecQust *q = &qs->qrows[qi];
            const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
            for (u32 i = 0; i < q->aliases.count; i++) {
                if (a[i].kind != OSK_QALIAS_REF || !(a[i].flags & (OSK_QALIAS_F_ESSENTIAL | OSK_QALIAS_F_PROTECTED_RT))) continue;
                if (qs->alias_fill[q->aliases.first + i] != actor) continue;
                if (a[i].flags & OSK_QALIAS_F_ESSENTIAL) f |= OSK_QACT_ESSENTIAL;
                if (a[i].flags & OSK_QALIAS_F_PROTECTED_RT) f |= OSK_QACT_PROTECTED;
            }
        }
    return f;
}
int osk_quest_actor_bleeding(const OskQuestSys *qs, u32 actor) {
    const u32 *k = osk_q_kv((OskQuestSys *)qs, KV_BLEED, actor, 0, 0);
    return k && ((f32)*k > qs->fx_clock || (osk_quest_actor_state(qs, actor) & OSK_QAS_NO_BLEEDOUT_RECOVERY));
}
u32 osk_quest_bleeding_list(const OskQuestSys *qs, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_BLEED); qs && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_BLEED))
        if (qs->kv[i].kind == KV_BLEED && osk_quest_actor_bleeding(qs, qs->kv[i].a) && !osk_q_ref_dead(qs, qs->kv[i].a)) out[n++] = qs->kv[i].a;
    return n;
}
void osk_quest_dragon_grounded(OskQuestSys *qs, u32 actor, int grounded) {
    if (!qs || !actor) return;
    u32 *slot = NULL;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->dragon_ground); i++) {
        if (qs->dragon_ground[i] == actor) { slot = &qs->dragon_ground[i]; break; }
        if (!qs->dragon_ground[i] && !slot) slot = &qs->dragon_ground[i];
    }
    if (grounded && slot) *slot = actor;
    else if (!grounded && slot && *slot == actor) *slot = 0;
}
void osk_quest_actor_bleedout(OskQuestSys *qs, u32 actor) {
    if (!qs || !actor || osk_q_ref_dead(qs, actor) || osk_quest_actor_bleeding(qs, actor)) return;
    u32 *k = osk_q_kv(qs, KV_BLEED, actor, 0, 1);
    if (k) *k = (u32)qs->fx_clock + 1u + OSK_Q_BLEED_SECONDS;
    osk_q_ref_event(qs, actor, osk_script_name(qs->vm, "onenterbleedout"), NULL, 0);
}
/* T-QUEST5: magic events (osk_quest.h) */
int osk_quest_has_magic_effect(const OskQuestSys *qs, u32 target, u32 mgef, u32 keyword) {
    for (u32 i = 0; i < OSK_Q_FX_RECENT; i++) {
        if (qs->fx_recent[i].target != target || qs->fx_recent[i].until < qs->fx_clock || !qs->fx_recent[i].mgef) continue;
        if (mgef && qs->fx_recent[i].mgef == mgef) return 1;
        const u32 *k = NULL;
        u32 n = 0;
        if (keyword && osk_q_form_keywords_magic(qs, qs->fx_recent[i].mgef, &k, &n))
            for (u32 j = 0; j < n; j++) if (k[j] == keyword) return 1;
    }
    return 0;
}
static u32 ability_list(OskQuestSys *qs) {
    if (qs->abil_known) return qs->nabil;
    qs->abil_known = 1, qs->nabil = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_ABILITY); i < qs->kv_cap && qs->nabil < OSK_Q_ABILITIES; i = osk_q_kv_next(qs, i + 1, KV_ABILITY))
        if (qs->kv[i].kind == KV_ABILITY) qs->abil[qs->nabil].mgef = qs->kv[i].a, qs->abil[qs->nabil].n = (u16)qs->kv[i].b, qs->abil[qs->nabil++].actor = qs->kv[i].val;
    return qs->nabil;
}
/* An effect's script hears what happens to the actor it is on, as an alias does (OnDying, OnHit, OnObjectEquipped ...). */
void osk_q_effect_event(OskQuestSys *qs, u32 ref, u32 name, const OskScriptValue *args, u32 argc) {
    if (!ref || name == OSK_SCR_NONE) return;
    for (u32 i = 0; qs->nfx_scripted && i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].scripted && qs->fx_recent[i].target == ref) osk_script_send_event(qs->vm, osk_q_fx_object(qs, i), name, args, argc);
    for (u32 i = 0, n = ability_list(qs); i < n; i++) /* the effects of what it always has */
        if (qs->abil[i].actor == ref) osk_script_send_event(qs->vm, osk_script_obj(qs->abil[i].mgef, qs->abil[i].n), name, args, argc);
}
/* T-QUEST7: ActiveMagicEffect scripts (MGEF VMAD: Call Dragon's sends the story event that brings Odahviing, MQ301).
 * Each one it is on has scripts of its own, with their own variables and timers: object (effect, n), n counted from 0 among
 * those that run at once. (There was one for all: a storm called at two bandits struck the second only.) OnEffectStart when a
 * target gets the effect, OnEffectFinish when its fx_recent slot runs out or is reused. `scripted` is n + 1. */
OskScriptValue osk_q_fx_object(const OskQuestSys *qs, u32 slot) {
    return osk_script_obj(qs->fx_recent[slot].mgef, qs->fx_recent[slot].scripted ? (u16)(qs->fx_recent[slot].scripted - 1u) : 0);
}
static void fx_script_event(OskQuestSys *qs, OskScriptValue obj, const char *ev, u32 target, u32 caster) {
    const OskScriptValue a[2] = {osk_script_obj(target, 0), osk_script_obj(caster, 0)};
    osk_script_send_event(qs->vm, obj, osk_script_name(qs->vm, ev), a, 2);
}
/* The first n nobody has and nothing of an effect before it runs on, its scripts as they begin. */
static u16 fx_object_new(OskQuestSys *qs, u32 mgef) {
    u16 n = 0;
    for (int taken = 1; taken && n < 254u; n += (u16)taken) {
        taken = osk_q_kv(qs, KV_ABILITY, mgef, n, 0) != NULL || osk_script_object_busy(qs->vm, mgef, n);
        for (u32 i = 0; !taken && i < OSK_Q_FX_RECENT; i++) taken = qs->fx_recent[i].mgef == mgef && qs->fx_recent[i].scripted == n + 1u;
    }
    osk_script_attach_new(qs->vm, qs->bind, mgef, n);
    if (qs->n_oninit != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(mgef, n), qs->n_oninit, NULL, 0);
    return n;
}
/* It is off them: nothing comes to its scripts any more but the end just told them. */
static void fx_object_over(OskQuestSys *qs, OskScriptValue obj) {
    osk_script_object_unregister(qs->vm, obj.v.u, obj.aux);
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++)
        if (qs->anim[i].name && qs->anim[i].recv.v.u == obj.v.u && qs->anim[i].recv.aux == obj.aux) memset(&qs->anim[i], 0, sizeof qs->anim[i]);
}
/* Somebody is there to be seen: the scripts of his own and of what he is made from begin (most ghosts are made see-through by
 * defaultGhostScript's OnLoad), and hear that he loaded; again when he was gone meanwhile. */
void osk_quest_actor_here(OskQuestSys *qs, u32 ref) {
    if (!qs || !qs->bind || !qs->vm || !ref || ref == OSK_PLAYER_REF || osk_quest_ref_disabled(qs, ref)) return;
    const RefState *r = osk_q_ref(qs, ref, 0);
    if (r && r->flags & (RS_LOADED | RS_DELETED)) return;
    if (!r || !(r->flags & (1u << 31))) {
        const u32 base = osk_q_scripts_base(qs, ref);
        if (!osk_script_bindings_find(qs->bind, ref) && !(base && osk_script_bindings_find(qs->bind, base))) return;
        if (!osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0)) return;
        r = osk_q_ref(qs, ref, 0);
        if (!r || r->flags & RS_LOADED) return; /* (told as they began) */
    }
    osk_q_ref_load(qs, ref);
}
/* The number of the scripts an ability's effect runs on this actor; -1: none do. */
static s32 ability_object(OskQuestSys *qs, u32 mgef, u32 actor) {
    for (u32 i = 0, n = ability_list(qs); i < n; i++)
        if (qs->abil[i].mgef == mgef && qs->abil[i].actor == actor) return (s32)qs->abil[i].n;
    return -1;
}
static OskScriptValue ability_object_new(OskQuestSys *qs, u32 mgef, u32 actor) {
    const u16 n = fx_object_new(qs, mgef);
    u32 *k = osk_q_kv(qs, KV_ABILITY, mgef, n, 1);
    if (k) *k = actor;
    qs->abil_known = 0;
    return osk_script_obj(mgef, n);
}
/* An ability or a disease the player has from now on, or no longer: the scripts of an effect of it start anew, or end. One with
 * conditions comes and goes with them (the app says so). */
static int ability_effect(OskQuestSys *qs, u32 who, u32 mgef, int on) {
    if (!qs || !qs->bind || !mgef || !osk_script_bindings_find(qs->bind, mgef)) return 0;
    const s32 had = ability_object(qs, mgef, who);
    if ((had >= 0) == (on != 0)) return 0;
    const OskScriptValue obj = on ? ability_object_new(qs, mgef, who) : osk_script_obj(mgef, (u16)had);
    fx_script_event(qs, obj, on ? "oneffectstart" : "oneffectfinish", who, who);
    if (!on) {
        fx_object_over(qs, obj);
        osk_q_kv_remove(qs, KV_ABILITY, mgef, (u32)had);
        qs->abil_known = 0;
    }
    if (who == OSK_PLAYER_REF) OSK_LOGI("quest: effect %08x of an ability %s", (unsigned)mgef, on ? "starts" : "ends");
    else OSK_LOGI("quest: effect %08x of an ability of %08x %s", (unsigned)mgef, (unsigned)who, on ? "starts" : "ends");
    return 1;
}
int osk_quest_ability_effect(OskQuestSys *qs, u32 mgef, int on) { return ability_effect(qs, OSK_PLAYER_REF, mgef, on); }
void osk_q_ability_start(OskQuestSys *qs, u32 actor, u32 mgef) {
    if (ability_list(qs) < OSK_Q_ABILITIES) ability_effect(qs, actor, mgef, 1);
}
/* Skyrim keeps the effect on whoever left; here its scripts end (the mist, the glow, the armour of light they put on him go) and
 * begin again when he is back: osk_quest_actor_visual_abilities. */
void osk_quest_actor_gone(OskQuestSys *qs, u32 ref) {
    if (!qs || !ref || ref == OSK_PLAYER_REF) return;
    for (u32 i = 0; i < ability_list(qs);)
        if (qs->abil[i].actor != ref || !ability_effect(qs, ref, qs->abil[i].mgef, 0)) i++;
}
void osk_quest_abilities_died(OskQuestSys *qs, u32 ref, int (*outlasts)(u32 mgef)) {
    if (!qs || !ref || ref == OSK_PLAYER_REF) return;
    for (u32 i = 0; i < ability_list(qs);)
        if (qs->abil[i].actor != ref || outlasts(qs->abil[i].mgef) || !ability_effect(qs, ref, qs->abil[i].mgef, 0)) i++;
}
void osk_q_actor_ability(OskQuestSys *qs, u32 actor, u32 spell, int on) {
    OskRecSpel s;
    u32 e[4 * 8];
    if (!qs->cb.form_row || !qs->cb.form_list || !qs->cb.form_row(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), spell, &s, sizeof s) ||
        (s.type != OSK_SPEL_ABILITY && s.type != OSK_SPEL_DISEASE && s.type != OSK_SPEL_ADDICTION))
        return;
    const u32 n = qs->cb.form_list(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), s.effects, 4, e, 8);
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        const int asks = s.cond_mask >> i & 1u || (actor == OSK_PLAYER_REF &&
                         qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), e[4 * i], &m, sizeof m) && m.conditions);
        if (!on || !asks) ability_effect(qs, actor, e[4 * i], on);
        f32 by;
        if (on && actor != OSK_PLAYER_REF && qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), e[4 * i], &m, sizeof m) && m.actor_value == AV_NO_FLY)
            osk_quest_set_actor_state(qs, actor, OSK_QAS_GROUNDS, 1);
        if (actor == OSK_PLAYER_REF || s.type != OSK_SPEL_ABILITY || s.cond_mask >> i & 1u ||
            !qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), e[4 * i], &m, sizeof m) || m.conditions ||
            m.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD || m.actor_value < 24 || m.actor_value > 26)
            continue;
        memcpy(&by, &e[4 * i + 1], 4); /* more health, magicka or stamina for as long as he has it (the player's: app_magic_ability_bonus) */
        osk_q_av_mod_max(qs, actor, (int)m.actor_value, (m.flags & OSK_MGEF_F_DETRIMENTAL) != 0 ? on ? -by : by : on ? by : -by);
    }
    if (actor != OSK_PLAYER_REF) qs->looks[qs->nlooks++ % OSK_Q_LOOKS] = actor; /* (the game sees to his look and resistances) */
}
u32 osk_quest_looks_changed(OskQuestSys *qs) {
    for (u32 i = 0; qs && qs->nlooks && i < OSK_Q_LOOKS; i++) {
        const u32 ref = qs->looks[i];
        qs->looks[i] = 0;
        if (ref) return ref;
    }
    if (qs) qs->nlooks = 0;
    return 0;
}
u32 osk_quest_added_spells(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap) {
    u32 n = 0, sp = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_SPELL); qs && ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_SPELL))
        if (qs->kv[i].kind && qs->kv[i].val && osk_q_kv_slot_ab(&qs->kv[i], KV_SPELL, ref, &sp)) out[n++] = sp;
    return n;
}
static void fx_script_finish(OskQuestSys *qs, u32 slot) {
    if (!qs->fx_recent[slot].scripted) return;
    const OskScriptValue obj = osk_q_fx_object(qs, slot);
    qs->nfx_scripted--;
    fx_script_event(qs, obj, "oneffectfinish", qs->fx_recent[slot].target, qs->fx_recent[slot].caster);
    fx_object_over(qs, obj);
    qs->fx_over[qs->nfx_over++ % OSK_Q_FX_OVER] = (OskQFxOver){obj, qs->fx_recent[slot].target, qs->fx_recent[slot].caster};
    qs->fx_recent[slot].scripted = 0;
}
static void fx_scripts_step(OskQuestSys *qs) {
    for (u32 i = 0; qs->nfx_scripted && i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].scripted && qs->fx_recent[i].until < qs->fx_clock) fx_script_finish(qs, i);
}
void osk_quest_magic_effect_applied(OskQuestSys *qs, u32 target, u32 caster, u32 mgef) {
    osk_quest_magic_effect_applied_ex(qs, target, caster, mgef, 0.f, 0.f);
}
/* A bolt, a staff's shot, a blow: cast again it takes the place of the one before, whose scripts hear the end of it and the new
 * one's begin. (Pelagius, struck a second time within 10 s, never dreamt the next dream, DA15 100.) What came in this very
 * moment stays: a spell may have the effect twice. */
void osk_quest_magic_effect_anew(OskQuestSys *qs, u32 target, u32 mgef) {
    for (u32 i = 0; qs && target && mgef && i < OSK_Q_FX_RECENT; i++) {
        if (qs->fx_recent[i].target != target || qs->fx_recent[i].mgef != mgef || qs->fx_recent[i].until < qs->fx_clock) continue;
        const f32 lasts = qs->fx_recent[i].duration > 0.f ? qs->fx_recent[i].duration : OSK_Q_FX_SECONDS;
        if (qs->fx_recent[i].until - lasts < qs->fx_clock - 0.01f) qs->fx_recent[i].until = qs->fx_clock - 1.f;
    }
}
void osk_quest_magic_effect_applied_ex(OskQuestSys *qs, u32 target, u32 caster, u32 mgef, f32 duration, f32 magnitude) {
    if (!qs || !target || !mgef) return;
    OskScriptValue a[2] = {osk_script_obj(caster, 0), osk_script_obj(mgef, 0)};
    qs->ai_st.magic_events++;
    /* T-QUEST6: remembered for HasMagicEffect / HasMagicEffectWithKeyword (one slot per target + effect) */
    u32 slot = OSK_Q_FX_RECENT;
    for (u32 i = 0; i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].target == target && qs->fx_recent[i].mgef == mgef) { slot = i; break; }
    for (u32 pass = 0; pass < 2 && slot == OSK_Q_FX_RECENT; pass++) /* the next that is over; else one without scripts */
        for (u32 n = 0; n < OSK_Q_FX_RECENT && slot == OSK_Q_FX_RECENT; n++) {
            const u32 i = (qs->fx_next + n) % OSK_Q_FX_RECENT;
            if (!qs->fx_recent[i].mgef || qs->fx_recent[i].until < qs->fx_clock || (pass && !qs->fx_recent[i].scripted)) slot = i;
        }
    if (slot == OSK_Q_FX_RECENT) slot = qs->fx_next;
    if (slot == qs->fx_next) qs->fx_next = (qs->fx_next + 1) % OSK_Q_FX_RECENT;
    if (qs->fx_recent[slot].target != target || qs->fx_recent[slot].mgef != mgef || qs->fx_recent[slot].until < qs->fx_clock)
        fx_script_finish(qs, slot);
    qs->fx_recent[slot].target = target;
    qs->fx_recent[slot].mgef = mgef;
    qs->fx_recent[slot].caster = caster;
    /* the effect's own duration when the game gives it (0: OSK_Q_FX_SECONDS; an instant effect still counts a moment) */
    qs->fx_recent[slot].duration = duration > 0.f ? duration : 0.f;
    qs->fx_recent[slot].magnitude = magnitude;
    qs->fx_recent[slot].until = qs->fx_clock + (duration > 0.f ? duration : OSK_Q_FX_SECONDS);
    if (!qs->fx_recent[slot].scripted && qs->bind && osk_script_bindings_find(qs->bind, mgef)) {
        qs->fx_recent[slot].scripted = (u8)(fx_object_new(qs, mgef) + 1u); /* a concentration spell's next ticks only refresh it */
        qs->nfx_scripted++;
        fx_script_event(qs, osk_q_fx_object(qs, slot), "oneffectstart", target, caster);
    }
    osk_q_ref_event(qs, target, osk_script_name(qs->vm, "onmagiceffectapply"), a, 2);
}
/* Where the effect of the script that asks is in fx_recent; -1: an ability's, or over. */
static s32 fx_of(const OskQuestSys *qs, const OskScriptCall *c) {
    for (u32 i = 0; c->self.type == OSK_SCR_T_OBJECT && c->self.v.u && i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].mgef == c->self.v.u && qs->fx_recent[i].scripted == c->self.aux + 1u) return (s32)i;
    return -1;
}
/* ActiveMagicEffect.GetTargetActor / GetCasterActor (its end may still ask) */
static int fx_actor(OskQuestSys *qs, OskScriptCall *c, int caster) {
    const s32 i = fx_of(qs, c);
    u32 who = i < 0 ? 0 : caster ? qs->fx_recent[i].caster : qs->fx_recent[i].target;
    const u32 *k = i < 0 && c->self.type == OSK_SCR_T_OBJECT ? osk_q_kv(qs, KV_ABILITY, c->self.v.u, c->self.aux, 0) : NULL;
    if (k) who = *k;
    for (u32 n = 0; i < 0 && !k && !who && n < OSK_Q_FX_OVER && n < qs->nfx_over; n++) {
        const OskQFxOver *o = &qs->fx_over[(qs->nfx_over - 1u - n) % OSK_Q_FX_OVER];
        if (c->self.type == OSK_SCR_T_OBJECT && o->obj.v.u == c->self.v.u && o->obj.aux == c->self.aux) who = caster ? o->caster : o->target;
    }
    c->ret = osk_script_obj(who, 0);
    return OSK_SCRIPT_DONE;
}
void osk_quest_spell_cast(OskQuestSys *qs, u32 caster, u32 spell) {
    if (!qs || !caster || !spell) return;
    OskScriptValue a[1] = {osk_script_obj(spell, 0)};
    qs->ai_st.magic_events++;
    osk_q_ref_event(qs, caster, osk_script_name(qs->vm, "onspellcast"), a, 1);
}
/* More of the game's object events, each to the ref's own scripts and its alias scripts. */
static void ref_ev(OskQuestSys *qs, u32 ref, const char *ev, const OskScriptValue *a, u32 n) {
    if (qs && ref && qs->vm) osk_q_ref_event(qs, ref, osk_script_name(qs->vm, ev), a, n);
}
void osk_quest_object_unequipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref) {
    if (!qs || !actor || !base) return;
    if (!ref) ref = osk_q_own_ref(qs, actor, base); /* a quest's own piece: its scripts too (Hircine's Ring) */
    OskScriptValue a[2] = {osk_script_obj(base, 0), osk_script_obj(ref, 0)};
    ref_ev(qs, actor, "onobjectunequipped", a, 2);
    OskScriptValue w = osk_script_obj(actor, 0);
    if (ref) ref_ev(qs, ref, "onunequipped", &w, 1);
}
void osk_quest_ref_closed(OskQuestSys *qs, u32 ref, u32 actor) { OskScriptValue a = osk_script_obj(actor, 0); ref_ev(qs, ref, "onclose", &a, 1); }
void osk_quest_ref_lock_changed(OskQuestSys *qs, u32 ref) { ref_ev(qs, ref, "onlockstatechanged", NULL, 0); }
void osk_quest_ref_reset(OskQuestSys *qs, u32 ref) { ref_ev(qs, ref, "onreset", NULL, 0); }
void osk_quest_ref_grabbed(OskQuestSys *qs, u32 ref, int grabbed) { ref_ev(qs, ref, grabbed ? "ongrab" : "onrelease", NULL, 0); }
void osk_quest_player_bow_shot(OskQuestSys *qs, u32 weapon, u32 ammo, f32 power, int sun_gazing) {
    const OskScriptValue a[4] = {osk_script_obj(weapon, 0), osk_script_obj(ammo, 0), osk_script_float(power), osk_script_bool(sun_gazing)};
    ref_ev(qs, OSK_PLAYER_REF, "onplayerbowshot", a, 4);
}
void osk_quest_item_sold(OskQuestSys *qs, u32 item_ref, u32 seller) { OskScriptValue a = osk_script_obj(seller, 0); ref_ev(qs, item_ref, "onsell", &a, 1); }
void osk_quest_player_load_game(OskQuestSys *qs) { osk_quest_start_new_plugins(qs); ref_ev(qs, OSK_PLAYER_REF, "onplayerloadgame", NULL, 0); }
/* RegisterForTrackedStatsEvent receivers: KV_GLOBAL_EXTRA (form, OSK_Q_TRACKED_KEY) = alias id + 1 (saved with the game) */
#define OSK_Q_TRACKED_KEY 5u
void osk_q_tracked_register(OskQuestSys *qs, OskScriptValue self, int on) {
    if (!qs || self.type != OSK_SCR_T_OBJECT || !self.v.u) return;
    if (!on) { osk_q_kv_remove(qs, KV_GLOBAL_EXTRA, self.v.u, OSK_Q_TRACKED_KEY); return; }
    u32 *k = osk_q_kv(qs, KV_GLOBAL_EXTRA, self.v.u, OSK_Q_TRACKED_KEY, 1);
    if (k) *k = (u32)self.aux + 1u;
}
void osk_quest_tracked_stat(OskQuestSys *qs, const char *stat, s32 value) {
    if (!qs || !qs->vm || !stat) return;
    const u32 name = osk_script_name(qs->vm, "ontrackedstatsevent");
    if (name == OSK_SCR_NONE) return;
    OskScriptValue a[2] = {osk_script_string(qs->vm, stat), osk_script_int(value)};
    for (u32 i = osk_q_kv_next(qs, 0, KV_GLOBAL_EXTRA); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_GLOBAL_EXTRA)) {
        if (qs->kv[i].kind != KV_GLOBAL_EXTRA || qs->kv[i].b != OSK_Q_TRACKED_KEY || !qs->kv[i].val) continue;
        osk_script_send_event(qs->vm, osk_script_obj(qs->kv[i].a, (u16)(qs->kv[i].val - 1u)), name, a, 2);
    }
}
/* Whoever counted it (the game, a script's Game.IncrementStat): the registered scripts hear of every line that changed, of
 * those the journal does not list as well (a hold's bounty, what was made of stalhrim). Of a skill they hear how high it is
 * now, not how many increases there were (AchievementsScript waits for a 100): the game tells it, with the character's level. */
void osk_q_stats_step(OskQuestSys *qs) {
    const char *name = NULL;
    s32 v = 0;
    for (u32 i = 0; i < OSK_Q_STATS && osk_stat_line(i, &name, &v); i++) {
        if (qs->stats_seen && v != qs->stat_was[i] && strcmp(name, "Skill Increases")) osk_quest_tracked_stat(qs, name, v);
        qs->stat_was[i] = v;
    }
    qs->stats_seen = 1;
}
void osk_quest_object_equipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref, int is_shout) {
    if (!qs || !actor || !base) return;
    if (is_shout) {
        u32 *e = osk_q_kv(qs, KV_EQUIP, actor, 0, 1);
        if (e) {
            if (*e == base) return; /* already in the voice slot: no event (the game only reports changes) */
            *e = base;
        }
    }
    OskScriptValue a[2] = {osk_script_obj(base, 0), osk_script_obj(ref, 0)};
    qs->ai_st.magic_events++;
    osk_q_ref_event(qs, actor, osk_script_name(qs->vm, "onobjectequipped"), a, 2);
}
/* T-QUEST8: who is with the player joins the player's fights (StartCombat as the original's combat alarm): the tracked
 * actors that follow the player, or are teammates, in the player's space. Runs only when a fight with the player starts. */
static void combat_assist(OskQuestSys *qs, u32 enemy) {
    if (osk_quest_brawls(qs, enemy)) return;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        const AiActor *a = &qs->ai[i];
        if (!a->ref || a->ref == enemy || a->ref == OSK_PLAYER_REF || ref_dead(qs, a->ref) || osk_quest_ref_disabled(qs, a->ref)) continue;
        const int follows = a->pkg && a->proc == OSK_AIPROC_FOLLOW && a->target == OSK_PLAYER_REF;
        const u32 *k = follows ? NULL : osk_q_kv(qs, KV_TEAMMATE, a->ref, 0, 0);
        if (!follows && !(k && *k)) continue;
        const u32 *ct = osk_q_kv(qs, KV_COMBAT, a->ref, 0, 0);
        Spot s;
        if ((ct && *ct) || !ref_spot(qs, a->ref, &s) || !same_space(s.world, s.cell, qs->player_world, qs->player_cell) ||
            dist2d(s.pos, qs->player_pos) > FOLLOW_WITH || osk_quest_actor_hostile(qs, a->ref)) continue;
        osk_quest_actor_combat_state(qs, a->ref, enemy, 1);
    }
}
static void also_ends(OskQuestSys *qs, u32 actor, u32 whom);
/* T-QUEST8: `actor` is out of every fight: its own, and those of tracked actors against it (osk_q_combat_over: only the latter). */
void osk_q_stop_combat_alarm(OskQuestSys *qs, u32 actor) {
    if (!actor) return;
    const u32 *ct;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        if (!qs->ai[i].ref || qs->ai[i].ref == actor) continue;
        also_ends(qs, qs->ai[i].ref, actor);
        ct = osk_q_kv(qs, KV_COMBAT, qs->ai[i].ref, 0, 0);
        if (ct && *ct == actor) osk_quest_set_actor_state(qs, qs->ai[i].ref, OSK_QAS_FIGHT_STOPPED, 1);
    }
    also_ends(qs, actor, 0);
    ct = osk_q_kv(qs, KV_COMBAT, actor, 0, 0);
    if (!ct || !*ct) { osk_q_combat_over(qs, actor); return; }
    osk_quest_actor_combat_state(qs, actor, 0, 0);
    if (actor != OSK_PLAYER_REF) osk_quest_set_actor_state(qs, actor, OSK_QAS_FIGHT_STOPPED, 1);
}
void osk_q_combat_over(OskQuestSys *qs, u32 actor) {
    const u32 *ct;
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++) {
        if (!qs->ai[i].ref || qs->ai[i].ref == actor) continue;
        ct = osk_q_kv(qs, KV_COMBAT, qs->ai[i].ref, 0, 0);
        if (ct && *ct == actor) osk_quest_actor_combat_state(qs, qs->ai[i].ref, 0, 0);
    }
    if (!osk_q_ref_dead(qs, actor)) return;
    /* Dead: nobody fights it any more, whoever is far off or put away included (a soul Alduin had thrown out of the loaded cells
     * kept MQ305's last scene waiting for its fight to end). */
    for (int guard = 0; guard < 64; guard++) {
        u32 who = 0;
        for (u32 i = osk_q_kv_next(qs, 0, KV_COMBAT); i < qs->kv_cap && !who; i = osk_q_kv_next(qs, i + 1, KV_COMBAT))
            if (qs->kv[i].kind == KV_COMBAT && !qs->kv[i].b && qs->kv[i].val == actor && qs->kv[i].a != actor) who = qs->kv[i].a;
        if (!who) return;
        osk_quest_actor_combat_state(qs, who, 0, 0);
    }
}
/* Whom scripts set `actor` on besides the one it fights now (KV_COMBAT, slots 1..): StartCombat adds an enemy, it does not
 * take the last one back. CWFinale's Rikke is set on the player, then on Ulfric, then on Galmar, and must fight all three. */
enum { ALSO_FIGHTS = 4 };
static int also_fights(const OskQuestSys *qs, u32 actor, u32 whom) {
    for (u32 i = 1; i <= ALSO_FIGHTS; i++) {
        const u32 *k = osk_q_kv((OskQuestSys *)qs, KV_COMBAT, actor, i, 0);
        if (k && *k == whom && whom) return 1;
    }
    return 0;
}
static void also_ends(OskQuestSys *qs, u32 actor, u32 whom) { /* whom 0: all of them */
    for (u32 i = 1; i <= ALSO_FIGHTS; i++) {
        const u32 *k = osk_q_kv(qs, KV_COMBAT, actor, i, 0);
        if (k && (!whom || *k == whom)) osk_q_kv_remove(qs, KV_COMBAT, actor, i);
    }
}
void osk_quest_start_combat(OskQuestSys *qs, u32 actor, u32 target) {
    if (!qs || !actor || !target) return;
    const u32 *has = osk_q_kv(qs, KV_COMBAT, actor, 0, 0);
    const u32 was = has ? *has : 0;
    const int stopped = osk_quest_combat_stopped(qs, actor);
    /* (it fights them already: no change of state, or an OnCombatStateChanged that starts the fight again never ends) */
    if (was == target && !stopped) {
        u32 *sent = target == OSK_PLAYER_REF ? osk_q_kv(qs, KV_COMBAT, actor, OSK_Q_FIGHT_SENT, 1) : NULL;
        if (sent) *sent = 1;
        return;
    }
    if (stopped) also_ends(qs, actor, 0);
    else if (was && !also_fights(qs, actor, was))
        for (u32 i = 1; i <= ALSO_FIGHTS; i++) {
            u32 *k = osk_q_kv(qs, KV_COMBAT, actor, i, 1);
            if (k && !*k) { *k = was; break; }
        }
    also_ends(qs, actor, target);
    osk_quest_actor_combat_state(qs, actor, target, 1);
    u32 *sent = target == OSK_PLAYER_REF ? osk_q_kv(qs, KV_COMBAT, actor, OSK_Q_FIGHT_SENT, 1) : NULL;
    if (sent) *sent = 1;
}
void osk_quest_stop_combat(OskQuestSys *qs, u32 actor) {
    if (!qs || !actor) return;
    also_ends(qs, actor, 0);
    const u32 *t = osk_q_kv(qs, KV_COMBAT, actor, 0, 0);
    if (t && *t) osk_quest_actor_combat_state(qs, actor, 0, 0), osk_quest_set_actor_state(qs, actor, OSK_QAS_FIGHT_STOPPED, 1);
}
void osk_quest_actor_combat_state(OskQuestSys *qs, u32 actor, u32 target, int state) {
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE combat %08x target %08x state %d", (unsigned)actor, (unsigned)target, state);
    if (!state && osk_quest_combat_target(qs, actor) == OSK_PLAYER_REF) also_ends(qs, actor, 0); /* (it lost him, or gave up) */
    u32 *ct = osk_q_kv(qs, KV_COMBAT, actor, 0, state != 0);
    if (ct) *ct = state ? target : 0;
    if (!state && !also_fights(qs, actor, OSK_PLAYER_REF)) osk_q_kv_remove(qs, KV_COMBAT, actor, OSK_Q_FIGHT_SENT);
    if (state && osk_quest_combat_stopped(qs, actor)) osk_quest_set_actor_state(qs, actor, OSK_QAS_FIGHT_STOPPED, 0);
    OskScriptValue a[2];
    memset(a, 0, sizeof a);
    a[0] = osk_script_obj(target, 0);
    a[1].type = OSK_SCR_T_INT;
    a[1].v.i = state;
    osk_q_ref_event(qs, actor, qs->n_oncombatstatechanged, a, 2);
    if (!state) osk_q_live_combat_over(qs, actor);
    if (!state) osk_q_combat_over(qs, actor);
    else if (target == OSK_PLAYER_REF) combat_assist(qs, actor);
}

/* T-QUEST7: activate parents. Activating a ref also activates the refs that name it as their parent (XAPR), each after its
 * delay and with the parent as the activator: levers and buttons work their gates, bridges and puzzle pieces (the Tower of
 * Mzark's hub and armillary in MQ205 / DA04 react to four buttons and nothing else). Queued: never in the caller's frame,
 * so two refs that activate each other cannot recurse. */
void osk_q_activate_children(OskQuestSys *qs, u32 parent) {
    const void *const tabs[2] = {qs->t.xapr, qs->t.dxap};
    for (u32 t = 0; t < 2; t++) {
    const OskRecXapr *x = tabs[t] ? (const OskRecXapr *)osk_rec_find(tabs[t], parent) : NULL;
    if (!x) continue;
    const OskRecXaprChild *k = (const OskRecXaprChild *)osk_rec_list(tabs[t], x->children, 3);
    for (u32 i = 0; i < x->children.count; i++) {
        if (qs->nxact >= OSK_Q_XACT) { OSK_LOGW("quest: %08x: no room for %u of its activate children", (unsigned)parent, (unsigned)(x->children.count - i)); break; }
        qs->xact[qs->nxact].ref = k[i].ref;
        qs->xact[qs->nxact].base = k[i].base;
        qs->xact[qs->nxact].parent = parent;
        qs->xact[qs->nxact++].left = k[i].delay;
    }
    }
}
void osk_q_activate_children_step(OskQuestSys *qs, f32 dt) {
    const u32 n0 = qs->nxact; /* children activated here queue their own children for the next update */
    for (u32 i = 0; i < n0; i++) {
        if ((qs->xact[i].left -= dt) > 0.f) continue;
        const u32 ref = qs->xact[i].ref;
        const int gone = osk_quest_ref_disabled(qs, ref);
        RefState *r = osk_q_ref(qs, ref, 1);
        if (r && !osk_q_refl(qs, ref) && !(r->flags & (1u << 31))) {
            /* not a script-relevant ref in the tables: its base comes from the list, and it is loaded as its parent is */
            if (!r->base) r->base = qs->xact[i].base;
            if (osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0)) {
                if (qs->n_onload != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_onload, NULL, 0);
                if (qs->n_oncellload != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_oncellload, NULL, 0);
            }
        }
        if (gone) { /* nothing to use, but its script hears it (Alduin's mist, shouted away, comes back this way: MQ305) */
            const u32 base = osk_q_ref_base(qs, ref);
            if (qs->n_onactivate == OSK_SCR_NONE || !(osk_script_bindings_find(qs->bind, ref) || (base && osk_script_bindings_find(qs->bind, base)))) continue;
            osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
            OskScriptValue by = osk_script_obj(qs->xact[i].parent, 0);
            osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_onactivate, &by, 1);
            continue;
        }
        osk_quest_activate(qs, ref, qs->xact[i].parent);
    }
    u32 w = 0;
    for (u32 i = 0; i < qs->nxact; i++)
        if (i >= n0 || qs->xact[i].left > 0.f) qs->xact[w++] = qs->xact[i];
    qs->nxact = w;
}

const OskRecActv *osk_q_actv(const OskQuestSys *qs, u32 ref) {
    const u32 base = qs && ref && qs->t.actv ? osk_q_ref_base(qs, ref) : 0;
    return base ? (const OskRecActv *)osk_rec_find(qs->t.actv, base) : NULL;
}
int osk_quest_is_talking_activator(const OskQuestSys *qs, u32 ref) {
    const OskRecActv *a = osk_q_actv(qs, ref);
    return a && a->kind == OSK_FOURCC('T', 'A', 'C', 'T');
}
int osk_quest_is_furniture(const OskQuestSys *qs, u32 ref) {
    const u32 base = qs->t.furn && ref ? osk_q_ref_base(qs, ref) : 0;
    return base && osk_rec_find(qs->t.furn, base) != NULL;
}
static int ref_in_running_alias(const OskQuestSys *qs, u32 ref) {
    if (!ref) return 0;
    const u32 at = run_alias_at(qs, ref);
    if (at != ~0u) return at != 0;
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecList al = qs->qrows[qi].aliases;
        for (u32 i = 0; i < al.count; i++) if (qs->alias_fill[al.first + i] == ref) return 1;
    }
    return 0;
}
/* What the running quests' aliases hold besides people: gathered anew only when that changes. (Every cast and every blow asks, and
 * the aliases themselves are some 1800 rows all over the memory.) */
static u32 alias_things(const OskQuestSys *qs, const u32 **out) {
    static struct { const OskQuestSys *qs; u32 gen, rgen, n, ref[2u * RUN_ALIAS_HASH]; } h;
    *out = h.ref;
    if (h.qs == qs && h.gen == qs->alias_gen + 1u && h.rgen == qs->run_gen + 1u) return h.n;
    h.qs = qs, h.gen = qs->alias_gen + 1u, h.rgen = qs->run_gen + 1u, h.n = 0;
    ref_in_running_alias(qs, OSK_PLAYER_REF); /* brings the table up to date */
    if (!s_run_alias.overflow) {
        for (u32 i = 0; i < RUN_ALIAS_HASH; i++) if (s_run_alias.tab[i] && !is_actor(qs, s_run_alias.tab[i])) h.ref[h.n++] = s_run_alias.tab[i];
        return h.n;
    }
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecList al = qs->qrows[qi].aliases;
        for (u32 i = 0; i < al.count && h.n < OSK_ARRAY_COUNT(h.ref); i++) {
            const u32 f = qs->alias_fill[al.first + i];
            if (f && !is_actor(qs, f)) h.ref[h.n++] = f;
        }
    }
    return h.n;
}
/* The forms running quests reserve: the same table of its own */
static struct {
    const OskQuestSys *qs;
    u32 gen, rgen;
    int filling;
    u32 tab[RUN_ALIAS_HASH];
} s_reserved;
int osk_q_reserved(const OskQuestSys *qs, u32 form) {
    if (!qs->reserves || !form || form == OSK_PLAYER_REF) return 0;
    if (s_reserved.qs != qs || s_reserved.gen != qs->alias_gen + 1u || s_reserved.rgen != qs->run_gen + 1u || s_reserved.filling != qs->filling) {
        s_reserved.qs = qs, s_reserved.gen = qs->alias_gen + 1u, s_reserved.rgen = qs->run_gen + 1u, s_reserved.filling = qs->filling;
        memset(s_reserved.tab, 0, sizeof s_reserved.tab);
        u32 count = 0;
        for (u32 qi = 0; qi < qs->nquest; qi++) {
            if ((qs->qstate[qi].flags & (QS_RUNNING | QS_STARTING)) != QS_RUNNING || (int)qi + 1 == qs->filling) continue;
            const OskRecList al = qs->qrows[qi].aliases;
            const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, al, 16);
            for (u32 i = 0; i < al.count; i++) {
                const u32 f = qs->alias_fill[al.first + i];
                if (!f || !(a[i].flags & OSK_QALIAS_F_RESERVES_RT) || count >= RUN_ALIAS_HASH * 3u / 4u) continue;
                u32 slot = (f * 2654435761u) & (RUN_ALIAS_HASH - 1u);
                while (s_reserved.tab[slot] && s_reserved.tab[slot] != f) slot = (slot + 1u) & (RUN_ALIAS_HASH - 1u);
                if (!s_reserved.tab[slot]) s_reserved.tab[slot] = f, count++;
            }
        }
    }
    for (u32 slot = (form * 2654435761u) & (RUN_ALIAS_HASH - 1u); s_reserved.tab[slot]; slot = (slot + 1u) & (RUN_ALIAS_HASH - 1u))
        if (s_reserved.tab[slot] == form) return 1;
    return 0;
}
/* T-QUEST8: does using the ref do something: scripts on it, on its base, in an alias, or children it activates */
int osk_q_in_running_alias(const OskQuestSys *qs, u32 ref) { return ref_in_running_alias(qs, ref); }
int osk_quest_in_running_alias(const OskQuestSys *qs, u32 ref) { return qs && ref_in_running_alias(qs, ref); }
int osk_q_use_does(const OskQuestSys *qs, u32 ref, u32 base) {
    if (osk_script_bindings_find(qs->bind, ref) || osk_script_bindings_find(qs->bind, base)) return 1;
    if ((qs->t.xapr && osk_rec_find(qs->t.xapr, ref)) || (qs->t.dxap && osk_rec_find(qs->t.dxap, ref))) return 1;
    return ref_in_running_alias(qs, ref);
}
#define NEAR_ROWS 1024   /* 'REFL' rows looked at per update */
#define NEAR_REACH 6144.f
#define NEAR_AGAIN 10.f   /* seconds between two such looks for the sake of a quest */
#define NEAR_MOVE 2048.f /* exteriors: the list is built again after this much walking */
static void near_step(OskQuestSys *qs) {
    if (!qs->t.actv || !qs->t.refl || !qs->bind) return;
    const f32 dx = qs->player_pos[0] - qs->near_at[0], dy = qs->player_pos[1] - qs->near_at[1];
    const u32 world = qs->player_cell ? 0 : qs->player_world;
    if (qs->player_cell != qs->near_cell || world != qs->near_world || (!qs->player_cell && dx * dx + dy * dy > NEAR_MOVE * NEAR_MOVE)) {
        qs->near_cell = qs->player_cell;
        qs->near_world = world;
        qs->near_at[0] = qs->player_pos[0];
        qs->near_at[1] = qs->player_pos[1];
        qs->near_next = 0;
        qs->near_alias_gen = qs->alias_gen;
        qs->wacti_frame = 0; /* and the game is asked at once */
        u32 w = 0; /* what is still close stays while the list is built again */
        for (u32 i = 0; i < qs->nnear; i++) {
            f32 p[3];
            u32 rw = 0, rc = 0;
            if (!osk_q_ref_loc(qs, qs->near_use[i].ref, p, NULL, &rw, &rc) || rc != qs->near_cell || (!rc && rw != world)) continue;
            if (!rc && fabsf(p[0] - qs->near_at[0]) + fabsf(p[1] - qs->near_at[1]) > NEAR_REACH) continue;
            qs->near_use[w++] = qs->near_use[i];
        }
        qs->nnear = w;
    }
    const OskRecTableHeader *h = th(qs->t.refl);
    /* a quest that starts or ends makes other things usable (the scripts of its aliases): looked through once more */
    if (qs->near_next >= h->count && qs->near_alias_gen != qs->alias_gen && qs->fx_clock >= qs->near_again)
        qs->near_next = 0, qs->near_alias_gen = qs->alias_gen, qs->near_again = qs->fx_clock + NEAR_AGAIN;
    if (qs->near_next >= h->count || (!qs->near_cell && !world)) return;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    const u32 end = qs->near_next + NEAR_ROWS < h->count ? qs->near_next + NEAR_ROWS : h->count;
    for (u32 i = qs->near_next; i < end; i++) {
        const OskRecRefLoc *l = &rows[i];
        if (l->cell != qs->near_cell || l->flags & OSK_REFL_ACTOR) continue;
        if (!l->cell && (l->world != world || fabsf(l->pos[0] - qs->near_at[0]) > NEAR_REACH || fabsf(l->pos[1] - qs->near_at[1]) > NEAR_REACH)) continue;
        QNearUse is;
        const int good = osk_q_near_judge(qs, keys[i], l->base, &is);
        f32 p[3], rot[3];
        u32 w = 0, c = 0;
        if (good && !osk_q_ref_loc(qs, keys[i], p, rot, &w, &c)) continue;
        if (!good || c != qs->near_cell || (!c && w != world)) { /* (or a script took it elsewhere) */
            for (u32 k = 0; k < qs->nnear; k++) if (qs->near_use[k].ref == keys[i]) { qs->near_use[k] = qs->near_use[--qs->nnear]; break; }
            continue;
        }
        QNearUse *n = osk_q_near_slot(qs, keys[i], p);
        if (!n) continue;
        n->base = l->base, n->use = is.use, n->breaks = is.breaks;
        memcpy(n->pos, p, 12);
        memcpy(n->rot, rot, 12);
    }
    qs->near_next = end;
}
/* Issue #9: activators of the loaded cells the tables do not hold (non-persistent REFRs, script on the base):
 * the game reports them (world_acti_fn) a few times a second; the scripted ones join the use list. For those the tables
 * do hold it knows how big what is drawn there is. */
#define WACTI_PERIOD 15u     /* updates */
#define WACTI_RADIUS 3072.f
#define WACTI_MAX 192u
void osk_quest_set_world_acti_fn(OskQuestSys *qs, OskQuestWorldActiFn fn, void *user) {
    if (!qs) return;
    qs->world_acti_fn = fn;
    qs->world_acti_user = user;
    qs->wacti_frame = 0;
}
static void wacti_step(OskQuestSys *qs) {
    if (!qs->world_acti_fn || !qs->t.actv || !qs->bind) return;
    if ((qs->wacti_frame % WACTI_PERIOD) != 0) { qs->wacti_frame++; return; }
    if (qs->t.pkai && qs->ai_scan_t <= 0.02f) return; /* stagger 1 frame away from scan() */
    qs->wacti_frame++;
    const u32 world = qs->player_cell ? 0 : qs->player_world;
    if (qs->player_cell != qs->near_cell || world != qs->near_world) { /* near_step did not see this space yet */
        if (qs->t.refl) return;
        qs->near_cell = qs->player_cell, qs->near_world = world, qs->nnear = 0;
    }
    static OskQuestWorldActi wa[WACTI_MAX];
    memset(wa, 0, sizeof wa);
    u32 n = qs->world_acti_fn(qs->world_acti_user, world, qs->player_cell, qs->player_pos, WACTI_RADIUS, wa, WACTI_MAX);
    if (n > WACTI_MAX) n = WACTI_MAX;
    for (u32 i = 0; i < n; i++) {
        const u32 ref = wa[i].ref;
        if (!ref || !wa[i].base) continue;
        const OskRecRefLoc *l = osk_q_refl(qs, ref);
        if (l && l->cell == qs->near_cell && (l->cell || (l->world == world && fabsf(l->pos[0] - qs->near_at[0]) <= NEAR_REACH && fabsf(l->pos[1] - qs->near_at[1]) <= NEAR_REACH))) {
            for (u32 k = 0; k < qs->nnear; k++) /* the 'REFL' ones are near_step's */
                if (qs->near_use[k].ref == ref && qs->near_use[k].sphere[3] <= 0.f) memcpy(qs->near_use[k].sphere, wa[i].sphere, 16);
            continue;
        } /* (not those a script brought here from another place: the stone of Barenziah in the Thalmor Embassy) */
        QNearUse is;
        if (!osk_q_near_judge(qs, ref, wa[i].base, &is)) continue;
        RefState *r = osk_q_ref(qs, ref, 1); /* its base, for the scripts (bindings by base), the name and the verb */
        if (!r) break;
        if (!r->base) r->base = wa[i].base;
        const u32 had = qs->nnear;
        QNearUse *u = osk_q_near_slot(qs, ref, wa[i].pos);
        if (!u) continue;
        u->base = wa[i].base, u->use = is.use, u->breaks = is.breaks;
        memcpy(u->pos, wa[i].pos, 12);
        memcpy(u->rot, wa[i].rot, 12);
        memcpy(u->sphere, wa[i].sphere, 16);
        u->scale = wa[i].scale > 0.f ? wa[i].scale : 1.f;
        if (qs->nnear != had && quest_trace_on())
            OSK_LOGI("TRACE world activator %08X (base %08X) at (%.0f %.0f %.0f) usable", (unsigned)ref, (unsigned)wa[i].base,
                     (double)wa[i].pos[0], (double)wa[i].pos[1], (double)wa[i].pos[2]);
    }
}

/* T-QUEST8: the player leaves the furniture: OnGetUp */
void osk_quest_player_busy(OskQuestSys *qs, int on) { if (qs) qs->player_busy = on != 0; }
u32 osk_quest_player_seat(const OskQuestSys *qs) { return qs ? qs->player_seat : 0; }
static void player_get_up(OskQuestSys *qs) {
    const u32 seat = qs->player_seat;
    qs->player_seat = 0;
    OskScriptValue f = osk_script_obj(seat, 0);
    if (seat) osk_q_ref_event(qs, OSK_PLAYER_REF, qs->n_ongetup, &f, 1);
}
static void player_seat_step(OskQuestSys *qs) {
    if (qs->player_seat && dist2d(qs->player_pos, qs->player_seat_pos) > 200.f) player_get_up(qs);
}

static int activate_ref(OskQuestSys *qs, u32 target, u32 actor);
/* Somebody uses a dragon that lets itself be ridden: up on its back, as the player (Miraak at the end of the scene in Apocrypha). */
static void dragon_on(OskQuestSys *qs, u32 dragon, u32 actor) {
    AiActor *a = actor && actor != OSK_PLAYER_REF && actor != dragon ? ai_find(qs, actor) : NULL;
    if (!a || a->on_dragon || dragon == qs->pmount.ref || !is_actor(qs, dragon) || !osk_quest_dragon_mount(qs, dragon)) return;
    dismount(qs, a);
    a->mount = dragon, a->on_dragon = 1;
    OSK_LOGI("quest: %08x gets on the dragon %08x", (unsigned)actor, (unsigned)dragon);
    qs->ai_st.mounts++;
}
int osk_quest_activate_unseated(OskQuestSys *qs, u32 target) { return qs ? activate_ref(qs, target, OSK_PLAYER_REF) : 0; }
int osk_quest_activate(OskQuestSys *qs, u32 target, u32 actor) {
    const int ok = activate_ref(qs, target, actor);
    dragon_on(qs, target, actor);
    /* T-QUEST8: an actor that uses furniture sits (lies, leans...) in it: OnSit on its scripts and aliases (C04, MS12);
     * the player's OnGetUp when they walk away or use it again */
    if (!ok || !target || qs->n_onsit == OSK_SCR_NONE || !osk_quest_is_furniture(qs, target)) return ok;
    OskScriptValue f = osk_script_obj(target, 0);
    if (actor == OSK_PLAYER_REF) {
        const u32 was = qs->player_seat;
        player_get_up(qs);
        if (was == target) return ok;
        qs->player_seat = target;
        memcpy(qs->player_seat_pos, qs->player_pos, 12);
    } else if (!is_actor(qs, actor)) return ok;
    osk_q_ref_event(qs, actor, qs->n_onsit, &f, 1);
    return ok;
}
/* An activator whose model has "Open" and "Close" goes the other way each time it is used, as a door does (TESV.exe 0x44bf30,
 * at the end of TESObjectACTI::Activate): the crystals of Kilkreath, Valthume's jars. One still on its way stays on it. */
int osk_q_opens(OskQuestSys *qs, u32 ref, int open) {
    const u32 base = osk_q_ref_base(qs, ref);
    if (!base || osk_q_base_type(qs, base) != OSK_FOURCC('A', 'C', 'T', 'I') || !qs->cb.action || !osk_q_ref_loaded(qs, ref) || !qs->cb.action(qs->cb.user, OSK_QDO_OPENS, ref, (u32)open, 0, NULL, 0, NULL)) return 0;
    osk_quest_door_set_open(qs, ref, open);
    return 1;
}
/* A door that is used swings the other way. */
int osk_q_door_swing(OskQuestSys *qs, u32 ref) {
    const u32 base = qs->t.dran ? osk_q_ref_base(qs, ref) : 0;
    const OskRecDoorAnim *a = base ? (const OskRecDoorAnim *)osk_rec_find(qs->t.dran, base) : NULL;
    if (!a || a->flags & OSK_DOORF_SCRIPTED) return osk_q_opens(qs, ref, !osk_quest_door_open(qs, ref));
    if (qs->t.door && osk_rec_find(qs->t.door, ref)) return 0;
    if (a->flags & OSK_DOORF_WALL) { /* a dragon at the wall it breaks through (its furniture): that comes down, once */
        if (osk_quest_door_open(qs, ref)) return 0;
        osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
        if (qs->n_onanimationevent != OSK_SCR_NONE) { /* dragonTowerWallScript: the stage, the blow, the noise */
            OskScriptValue ev[2] = {osk_script_obj(ref, 0), osk_script_string(qs->vm, "Begin")};
            osk_script_send_event(qs->vm, ev[0], qs->n_onanimationevent, ev, 2);
        }
        osk_quest_door_set_open(qs, ref, 1);
        return 1;
    }
    osk_quest_door_set_open(qs, ref, !osk_quest_door_open(qs, ref));
    return 1;
}
void osk_quest_door_use(OskQuestSys *qs, u32 ref, u32 base, u32 actor) {
    RefState *r = osk_q_ref(qs, ref, 1);
    if (r && !r->base && !osk_q_ref_base(qs, ref)) r->base = base;
    osk_quest_activate(qs, ref, actor);
}
/* Whoever is on his way through a load door (4 at the original's process + 0xF0, set by TESObjectDOOR::Activate, 0x4a64c0) uses it
 * without another OnActivate (0x4e4230). A door whose script answers OnActivate with Activate of itself (the three lifts of
 * Blackreach, blackreachExitElevatorScript) would else send him back and forth for good (#274). By now he may be through and the
 * script hears of it only behind the loading screen: remembered for a while. begin: he sets out; else 1 = he was, once. */
#define DOOR_WAY_S 10.f
int osk_q_door_way(OskQuestSys *qs, u32 ref, int begin) {
    u32 at = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->door_way); i++) {
        const f32 left = qs->door_way[i].ref ? qs->door_way[i].t - (f32)qs->fx_clock : 0.f;
        if (left <= 0.f || left > DOOR_WAY_S) qs->door_way[i].ref = 0; /* (over; or of before a load) */
        if (qs->door_way[i].ref == ref) {
            if (begin) { at = i; break; }
            qs->door_way[i].ref = 0;
            return 1;
        }
        if (!qs->door_way[i].ref || (qs->door_way[at].ref && qs->door_way[i].t < qs->door_way[at].t)) at = i;
    }
    if (begin) qs->door_way[at].ref = ref, qs->door_way[at].t = (f32)qs->fx_clock + DOOR_WAY_S;
    return 0;
}
void osk_quest_door_through(OskQuestSys *qs, u32 ref) { if (qs && ref) osk_q_door_way(qs, ref, 1); }
static int activate_ref(OskQuestSys *qs, u32 target, u32 actor) {
    if (!target) return 0;
    RefState *r = osk_q_ref(qs, target, 0);
    int blocked = r && (r->flags & RS_BLOCK_ACT);
    qs->ai_st.activations++;
    if (!blocked && actor == OSK_PLAYER_REF && is_actor(qs, target) && !osk_q_ref_dead(qs, target)) osk_quest_story_activate_actor(qs, 0, target); /* 'AFAV' */
    const int was_open = osk_quest_door_open(qs, target), locked = osk_q_ref_is_locked(qs, target);
    if (actor == OSK_PLAYER_REF) osk_q_door_way(qs, target, 0); /* (used anew) */
    if (!blocked) osk_q_activate_children(qs, target);
    if (!blocked && !(locked && is_actor(qs, actor))) osk_q_door_swing(qs, target);
    if (qs->n_onactivate == OSK_SCR_NONE) return !blocked;
    OskScriptValue who = osk_script_obj(actor, 0);
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, target, 0);
    /* a container / door that the activation opens also gets OnOpen (defaultSetStageAliasScript TriggerType 9: MQ101
     * 257 when the player opens the equipment chest); actors and locked refs do not open */
    int opens = !blocked && qs->n_onopen != OSK_SCR_NONE && !is_actor(qs, target) && !locked && !was_open;
    osk_script_send_event(qs->vm, osk_script_obj(target, 0), qs->n_onactivate, &who, 1);
    if (opens) osk_script_send_event(qs->vm, osk_script_obj(target, 0), qs->n_onopen, &who, 1);
    if (ref_in_running_alias(qs, target))
        for (u32 qi = 0; qi < qs->nquest; qi++) {
            if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
            const OskRecQust *q = &qs->qrows[qi];
            const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
            for (u32 i = 0; i < q->aliases.count; i++)
                if (a[i].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + i] == target) {
                    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE activate %08X: alias %u of %s", (unsigned)target, (unsigned)a[i].id, osk_quest_edid(qs, qs->qkeys[qi]));
                    osk_script_send_event(qs->vm, osk_script_obj(qs->qkeys[qi], (u16)(a[i].id + 1)), qs->n_onactivate, &who, 1);
                    if (opens) osk_script_send_event(qs->vm, osk_script_obj(qs->qkeys[qi], (u16)(a[i].id + 1)), qs->n_onopen, &who, 1);
                }
        }
    return !blocked;
}

int osk_q_faction_reaction(OskQuestSys *qs, u32 a, u32 b) {
    u32 *v = osk_q_kv(qs, KV_REACTION, a, b, 0);
    if (v) return (s32)*v - 1;
    const OskRecFact *f = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, a) : NULL;
    if (f) {
        const u32 *e = osk_q_list(qs->t.fact, f->relations, 3);
        for (u32 i = 0; i < f->relations.count; i++) if (e[3 * i] == b) return (s32)e[3 * i + 2];
    }
    return 0;
}

/* In a faction its record has it in with `rank` (-1: named, not in it yet), unless a script moved it. */
static int still_in(OskQuestSys *qs, u32 actor, u32 f, s32 rank) {
    const u32 *v = osk_q_kv(qs, KV_FACTION, actor, f, 0); /* rank + 1000, 0 = no say (quest_natives.c faction_rank) */
    return v && *v ? *v >= 1000u : rank >= 0;
}
/* The factions of an actor: its record's, those of the aliases it fills (running quests), and those scripts put it in. */
static u32 actor_factions(OskQuestSys *qs, u32 actor, u32 npc, u32 *out, u32 cap) {
    u32 n = 0;
    const OskRecNpc *nf = osk_q_actor_npc_part_as(qs, actor, npc, OSK_TPL_FACTIONS);
    const u32 *fe = nf ? osk_q_list(qs->t.npc, nf->factions, 2) : NULL;
    for (u32 i = 0; nf && i < nf->factions.count && n < cap; i++)
        if (still_in(qs, actor, fe[2 * i], (s32)fe[2 * i + 1])) out[n++] = fe[2 * i];
    for (u32 k = 0, held = alias_factions(qs); k < held && n < cap; k++)
        if (s_held.e[k].ref == actor && (qs->qstate[qs->qafc[s_held.e[k].i].qi].flags & QS_RUNNING) &&
            still_in(qs, actor, qs->qafc[s_held.e[k].i].faction, 0)) /* (a script may take it out again: Korvanjund's draugr, CW02A 178) */
            out[n++] = qs->qafc[s_held.e[k].i].faction;
    for (u32 k = 0, given = given_factions(qs); k < given && n < cap; k++) {
        if (s_given.e[k].ref != actor || !still_in(qs, actor, s_given.e[k].faction, -1)) continue;
        u32 had = 0;
        while (had < n && out[had] != s_given.e[k].faction) had++;
        if (had == n) out[n++] = s_given.e[k].faction;
    }
    return n;
}
/* Faction f of `actor` against the player (member factions with a relation to one of the player's factions): *enemy, and
 * *friendly: 2 a faction that is his friend or ally, 1 he is in it himself. A friend or ally wins over an enemy, as between
 * any two actors: both armies of a siege are given CWSoldierPlayerEnemyFaction, and his own does not go for him. */
static void faction_vs_player(OskQuestSys *qs, u32 f, int *enemy, int *friendly) {
    if (osk_q_faction_rank(qs, OSK_PLAYER_REF, f) >= 0) *friendly |= 1; /* (in it himself: less than an enemy, see below) */
    const OskRecFact *fr = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, f) : NULL;
    const u32 *e = fr ? osk_q_list(qs->t.fact, fr->relations, 3) : NULL;
    for (u32 k = 0; fr && k < fr->relations.count; k++) {
        if (osk_q_faction_rank(qs, OSK_PLAYER_REF, e[3 * k]) < 0) continue;
        int re = osk_q_faction_reaction(qs, f, e[3 * k]);
        if (re == 1) *enemy = 1;
        else if (re >= 2) *friendly |= 2;
    }
    /* SetEnemy / SetAlly from a script on a pair the record does not list (MQ104DragonFaction vs PlayerFaction) */
    if (osk_q_faction_rank(qs, OSK_PLAYER_REF, OSK_PLAYER_FACTION) >= 0 && osk_q_kv(qs, KV_REACTION, f, OSK_PLAYER_FACTION, 0)) {
        int re = osk_q_faction_reaction(qs, f, OSK_PLAYER_FACTION);
        if (re == 1) *enemy = 1;
        else if (re >= 2) *friendly |= 2;
    }
}

/* Faction f's combat reaction to one of the player's factions is Ally (2; Faction.SetAlly without the friend flags: MQ105
 * stage 5 makes the Greybeards the player's allies), not merely Friend (3). */
static int faction_ally_player(OskQuestSys *qs, u32 f) {
    const OskRecFact *fr = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, f) : NULL;
    const u32 *e = fr ? osk_q_list(qs->t.fact, fr->relations, 3) : NULL;
    for (u32 k = 0; fr && k < fr->relations.count; k++)
        if (osk_q_faction_rank(qs, OSK_PLAYER_REF, e[3 * k]) >= 0 && osk_q_faction_reaction(qs, f, e[3 * k]) == 2) return 1;
    return osk_q_faction_rank(qs, OSK_PLAYER_REF, OSK_PLAYER_FACTION) >= 0 && osk_q_kv(qs, KV_REACTION, f, OSK_PLAYER_FACTION, 0) &&
           osk_q_faction_reaction(qs, f, OSK_PLAYER_FACTION) == 2;
}

/* T-QUEST5: Skyrim's aggression rule against the player. Aggression (AI data, through the "use AI data" template;
 * a script's SetAV Aggression wins): 0 unaggressive, 1 aggressive (attacks enemies), 2 very aggressive (also
 * neutrals), 3 frenzied. Enemy / friend from the actor's factions (its own, through the "use factions" template, and the
 * ALFC factions of the aliases it fills) against the player's factions, script reactions (SetEnemy) included. Before,
 * both template walks followed flag 0x2 ("use stats"), so a dragon such as Mirmulnir read its template's AI data
 * (aggression 0, no factions) and never fought. */
/* Commanded actors: what somebody conjured, raised or took command of fights on that one's side. Its own record says
 * nothing about it (EncSummonFamiliar is a wolf that goes for whoever comes near), so who is whose enemy is asked of the
 * one it obeys. */
void osk_quest_conjured(OskQuestSys *qs, u32 ref, u32 base) {
    if (!qs || !ref) return;
    u32 at = OSK_Q_SUMMONS;
    for (u32 i = 0; i < OSK_Q_SUMMONS; i++) {
        if (qs->conjured[i].ref == ref) { at = i; break; }
        if (at == OSK_Q_SUMMONS && !qs->conjured[i].ref) at = i;
    }
    if (at == OSK_Q_SUMMONS) return;
    qs->conjured[at].ref = base ? ref : 0;
    qs->conjured[at].base = base;
    osk_q_x_set(qs, ref, OSK_QX_ALPHA, 0u); /* (the number is used again) */
    RefState *r = osk_q_ref(qs, ref, 0);
    if (r) r->flags = base ? 0u : (u32)(RS_DYNAMIC | RS_DELETED); /* gone: its row goes back (osk_q_refs_reclaim) */
    for (u32 i = 0; !base && i < qs->ntrig_in;) /* it leaves what it stood in */
        if (qs->trig_in[i].ref == ref) {
            const u32 t = qs->trig_in[i].trig;
            qs->trig_in[i] = qs->trig_in[--qs->ntrig_in];
            trig_event(qs, t, ref, qs->n_ontriggerleave);
        } else i++;
}
void osk_quest_set_commander(OskQuestSys *qs, u32 actor, u32 commander) {
    if (!qs || !actor || actor == OSK_PLAYER_REF) return;
    for (u32 i = 0; !commander && i < OSK_Q_SUMMONS; i++) /* (command over somebody's summon ends: its conjurer's again) */
        if (qs->summons[i].ref == actor) commander = qs->summons[i].caster;
    for (u32 c = commander, hop = 0; c && hop < 8; c = osk_quest_commander(qs, c), hop++)
        if (c == actor) commander = 0; /* nobody obeys itself, round any corner */
    if (!commander) { osk_q_kv_remove(qs, KV_COMMANDER, actor, 0); return; }
    u32 *k = osk_q_kv(qs, KV_COMMANDER, actor, 0, 1);
    if (k) *k = commander;
    also_ends(qs, actor, 0);
    u32 *ct = osk_q_kv(qs, KV_COMBAT, actor, 0, 0); /* what it was fighting before is over */
    if (ct && *ct) osk_quest_actor_combat_state(qs, actor, 0, 0);
    osk_q_combat_over(qs, actor);
}
u32 osk_quest_commander(const OskQuestSys *qs, u32 actor) {
    const u32 *k = qs && actor ? osk_q_kv((OskQuestSys *)qs, KV_COMMANDER, actor, 0, 0) : NULL;
    return k ? *k : 0;
}
u32 osk_quest_release_commanded(OskQuestSys *qs, u32 commander) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_COMMANDER); qs && i < qs->kv_cap;) {
        const KvSlot *s = &qs->kv[i];
        if (s->kind != KV_COMMANDER || s->val != commander || osk_quest_actor_state(qs, s->a) & OSK_QAS_RAISED) { i = osk_q_kv_next(qs, i + 1, KV_COMMANDER); continue; }
        osk_q_kv_remove(qs, KV_COMMANDER, s->a, 0); /* another slot may move in here: looked at again */
        n++;
    }
    return n;
}
static u32 ashes_of(const OskQuestSys *qs, u32 actor) {
    for (u32 i = osk_q_kv_next(qs, 0, KV_ASHES); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_ASHES)) if (qs->kv[i].kind == KV_ASHES && qs->kv[i].val == actor) return qs->kv[i].a;
    return 0;
}
u32 osk_quest_make_ashes(OskQuestSys *qs, u32 actor, u32 base, const f32 pos[3], f32 heading) {
    u32 pile = qs && actor ? ashes_of(qs, actor) : 0;
    if (pile || !qs || !actor) return pile;
    pile = osk_quest_spawn(qs, base ? base : 0x1Bu /* DefaultAshPile1 */, pos, heading, 0);
    u32 *k = pile ? osk_q_kv(qs, KV_ASHES, pile, 0, 1) : NULL;
    if (k) *k = actor;
    return pile;
}
u32 osk_quest_ashes_of(const OskQuestSys *qs, u32 actor) {
    return qs && osk_quest_actor_state(qs, actor) & OSK_QAS_ASH_PILE ? ashes_of(qs, actor) : 0;
}
const char *osk_quest_use_verb(const OskQuestSys *qs, u32 ref) {
    const OskRecActv *a = osk_q_actv(qs, ref);
    return a && a->verb ? osk_q_aist(qs, a->verb) : "";
}
void osk_q_ashes_gone(OskQuestSys *qs, u32 actor) {
    const u32 pile = ashes_of(qs, actor);
    if (pile) osk_quest_ref_set_disabled(qs, pile, 1), osk_q_kv_remove(qs, KV_ASHES, pile, 0);
    osk_quest_set_actor_state(qs, actor, OSK_QAS_ASH_PILE, 0);
}
u32 osk_quest_raised(const OskQuestSys *qs, u32 *ref, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_COMMANDER); i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_COMMANDER))
        if (qs->kv[i].kind == KV_COMMANDER && qs->kv[i].val == OSK_PLAYER_REF && osk_quest_actor_state(qs, qs->kv[i].a) & OSK_QAS_RAISED) ref[n++] = qs->kv[i].a;
    return n;
}
/* Whose side `actor` is on: the living commander at the end of the chain, the player for a teammate nobody has turned
 * against the player, else itself. */
static u32 side_of(OskQuestSys *qs, u32 actor) {
    for (int hop = 0; hop < 8 && actor && actor != OSK_PLAYER_REF; hop++) {
        const u32 c = osk_quest_commander(qs, actor);
        if (c && !ref_dead(qs, c)) { actor = c; continue; }
        const u32 *mate = osk_q_kv(qs, KV_TEAMMATE, actor, 0, 0), *ct = osk_q_kv(qs, KV_COMBAT, actor, 0, 0);
        if (mate && *mate && !(ct && *ct == OSK_PLAYER_REF)) return OSK_PLAYER_REF;
        break;
    }
    return actor;
}
int osk_q_same_side(OskQuestSys *qs, u32 a, u32 b) { return a && b && side_of(qs, a) == side_of(qs, b); }
/* Its temper: Aggression or Confidence (OSK_AV_*), what a script or the console set before what its record says. */
static f32 temper_of(OskQuestSys *qs, u32 actor, const OskRecNpc *na, int av, f32 none) {
    const u32 *v = osk_q_kv(qs, KV_AV, actor, osk_rec_edid_hash(osk_av_names[av]), 0);
    f32 is = na ? (f32)na->ai[av] : none;
    if (v) memcpy(&is, v, 4);
    return is;
}
static f32 actor_aggression(OskQuestSys *qs, u32 actor, const OskRecNpc *na) { return temper_of(qs, actor, na, OSK_AV_AGGRESSION, 0.f); }
int osk_quest_ignores_combat(OskQuestSys *qs, u32 actor) {
    if (osk_quest_actor_restrained(qs, actor)) return 1;
    const AiActor *ai = qs ? ai_find(qs, actor) : NULL;
    const OskRecPkai *pk = ai && ai->pkg ? pkai_of(qs, ai->pkg) : NULL;
    return pk && pk->pkdt_flags & 0x100000u && !order_runs(qs, actor, ai->pkg); /* (what it does in a fight does not end it) */
}
int osk_quest_actor_hostile(OskQuestSys *qs, u32 actor) { return osk_quest_actor_hostile_as(qs, actor, 0); }
/* T-CHARS4: `npc` = the NPC_ the actor actually is (a levelled creature's pick; 0 = not known). Who attacks the player:
 *  - on sight (HOSTILE_SIGHT): a script's StartCombat; Aggressive and up against an enemy faction; Very Aggressive and up
 *    against anyone who is no friend.
 *  - who comes near (HOSTILE_NEAR): "aggro radius behaviour" (ai[6] bit 0) is for those who are neither friend nor enemy,
 *    whatever the aggression: Unaggressive wolves and bears, Aggressive skeevers, giants and the ...Aggro1024 bandits of
 *    the towers and camps.
 *  - deer, elk, hares, goats and foxes have the radius too (TESV.exe 0x6CFED0 does not ask how brave one is), with Cowardly
 *    confidence: who comes near makes them run (HOSTILE_SHY; osk_quest_actor_shies). */
enum { HOSTILE_NO, HOSTILE_NEAR, HOSTILE_SIGHT, HOSTILE_SHY };
/* The rings round one whose AI data `na` is (a row of the table; the form it belongs to is its key). */
static OskRecAggro rings_of(const OskQuestSys *qs, const OskRecNpc *na) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.npc;
    const u32 i = (u32)(((const u8 *)na - (const u8 *)h - h->rows_offset) / h->row_size);
    const OskRecAggro *r = qs->t.agro && i < h->count ? (const OskRecAggro *)osk_rec_find(qs->t.agro, ((const u32 *)((const u8 *)h + h->keys_offset))[i]) : NULL;
    const OskRecAggro one = {0, na->aggro_radius, na->aggro_radius, 0};
    return r ? *r : one;
}
static u32 rings_most(const OskRecAggro *r) {
    const u32 m = r->warn > r->warn_attack ? r->warn : r->warn_attack;
    return m > r->attack ? m : r->attack;
}
static int hostile_or_shy(OskQuestSys *qs, u32 actor, u32 npc, OskRecAggro *rings, int kv) {
    if (!actor || actor == OSK_PLAYER_REF || ref_dead(qs, actor) || osk_quest_ignores_combat(qs, actor)) return HOSTILE_NO;
    const u32 side = side_of(qs, actor);
    if (side == OSK_PLAYER_REF) return HOSTILE_NO;                /* the player's own */
    if (side != actor) return hostile_or_shy(qs, side, 0, rings, kv); /* as whom it fights for */
    const u32 *ct = osk_q_kv(qs, KV_COMBAT, actor, 0, 0);
    if (kv && ((ct && *ct == OSK_PLAYER_REF) || also_fights(qs, actor, OSK_PLAYER_REF))) return HOSTILE_SIGHT; /* StartCombat(player) from a script */
    const OskRecNpc *na = osk_q_actor_npc_part_as(qs, actor, npc, OSK_TPL_AI_DATA);
    if (!na) return HOSTILE_NO;
    const f32 ag = actor_aggression(qs, actor, na);
    const int territorial = na->ai[6] & 1;
    /* TESV.exe 0x6CFE30: who is not aggressive attacks an enemy too when he is to be attacked on sight (a werewolf) */
    const int outlaw = (osk_quest_actor_state(qs, OSK_PLAYER_REF) & OSK_QAS_ATTACK_ON_SIGHT) != 0;
    if (ag < 0.5f && !territorial && !outlaw) return HOSTILE_NO;
    int enemy = 0, friendly = 0;
    u32 fa[32];
    const u32 nfa = actor_factions(qs, actor, npc, fa, 32);
    for (u32 i = 0; i < nfa; i++) faction_vs_player(qs, fa[i], &enemy, &friendly);
    if (getenv("OSK_HOSTILE_TRACE") && (enemy || ag >= 1.5f)) {
        static u32 seen;
        if (seen != actor) {
            seen = actor;
            OSK_LOGI("hostile: %08x to the player: aggression %.1f enemy %d friendly %d", (unsigned)actor, (double)ag, enemy, friendly);
            for (u32 i = 0; i < nfa; i++) {
                int e = 0, f = 0;
                faction_vs_player(qs, fa[i], &e, &f);
                OSK_LOGI("hostile:   faction %08x: enemy %d friendly %d", (unsigned)fa[i], e, f);
            }
        }
    }
    /* TESV.exe 0x6cb9b0: whom SetPlayerEnemy has his enemy, by the law he keeps or any faction of his, over every friendship; a
     * guard minds it only with one to be attacked on sight (he arrests) */
    if (outlaw || !osk_quest_is_guard(qs, actor)) {
        int marked = osk_q_is_player_enemy(qs, osk_q_crime_faction(qs, actor));
        for (u32 i = 0; i < nfa && !marked; i++) marked = osk_q_is_player_enemy(qs, fa[i]);
        if (marked) enemy = 1, friendly = 0;
    }
    if (friendly > enemy) return HOSTILE_NO;
    if (ag >= 1.5f || (enemy && (outlaw || ag >= 0.5f))) return HOSTILE_SIGHT;
    if (!territorial) return HOSTILE_NO;
    *rings = rings_of(qs, na);
    return temper_of(qs, actor, na, OSK_AV_CONFIDENCE, 2.f) < 2.f ? HOSTILE_SHY : HOSTILE_NEAR;
}
static int hostile_how_kv(OskQuestSys *qs, u32 actor, u32 npc, OskRecAggro *rings, int kv) {
    const int how = hostile_or_shy(qs, actor, npc, rings, kv);
    return how == HOSTILE_SHY ? HOSTILE_NO : how;
}
static int hostile_how(OskQuestSys *qs, u32 actor, u32 npc, OskRecAggro *rings) { return hostile_how_kv(qs, actor, npc, rings, 1); }
/* Hostile by what it is (factions, aggression), not by the fight it is in now. */
int osk_quest_actor_hostile_by_nature(OskQuestSys *qs, u32 actor, u32 npc) {
    OskRecAggro r;
    return qs && hostile_how_kv(qs, actor, npc, &r, 0) != HOSTILE_NO;
}
int osk_quest_actor_hostile_as(OskQuestSys *qs, u32 actor, u32 npc) {
    OskRecAggro r;
    return hostile_how(qs, actor, npc, &r) != HOSTILE_NO;
}
f32 osk_quest_actor_aggro_range(OskQuestSys *qs, u32 actor, u32 npc, f32 sight) {
    OskRecAggro rings = {0};
    const int how = hostile_how(qs, actor, npc, &rings);
    const f32 r = (f32)rings_most(&rings);
    return how == HOSTILE_NO ? 0.f : how == HOSTILE_NEAR && r > 0.f && r < sight ? r : sight;
}
f32 osk_quest_actor_shies(OskQuestSys *qs, u32 actor, u32 npc) {
    OskRecAggro r = {0};
    return qs && hostile_or_shy(qs, actor, npc, &r, 1) == HOSTILE_SHY ? (f32)(r.attack ? r.attack : r.warn_attack) : 0.f;
}
/* The three above (range, rings, shies) from one look at its factions: each of them looked anew, 3 % of the frame in a city. */
f32 osk_quest_actor_aggro(OskQuestSys *qs, u32 actor, u32 npc, f32 sight, OskRecAggro *rings, f32 *shies) {
    OskRecAggro r = {0};
    const int how = qs ? hostile_or_shy(qs, actor, npc, &r, 1) : HOSTILE_NO;
    const u32 most = rings_most(&r);
    memset(rings, 0, sizeof *rings);
    if (how == HOSTILE_NEAR && most) *rings = r;
    *shies = how == HOSTILE_SHY ? (f32)(r.attack ? r.attack : r.warn_attack) : 0.f;
    if (how == HOSTILE_NO || how == HOSTILE_SHY) return 0.f;
    return how == HOSTILE_NEAR && most && (f32)most < sight ? (f32)most : sight;
}
int osk_quest_actor_rings(OskQuestSys *qs, u32 actor, u32 npc, OskRecAggro *rings) {
    return hostile_how(qs, actor, npc, rings) == HOSTILE_NEAR && rings_most(rings) > 0;
}

/* GetFactionRelation: what `a`'s factions make of `b`'s. 3 friend, 2 ally, 1 enemy, 0 neutral, the first of them that any
 * two factions give (a shared faction counts as allies where nothing else speaks); fighting it is 1 whatever they say. */
int osk_q_actor_relation(OskQuestSys *qs, u32 a, u32 b) {
    if (!qs || !a || !b || a == b) return 0;
    if ((osk_quest_commander(qs, a) || osk_quest_commander(qs, b)) && osk_q_same_side(qs, a, b)) return 2;
    const u32 *ct = osk_q_kv(qs, KV_COMBAT, a, 0, 0), *cb = osk_q_kv(qs, KV_COMBAT, b, 0, 0);
    if ((ct && *ct == b) || (cb && *cb == a) || also_fights(qs, a, b) || also_fights(qs, b, a)) return 1;
    if (b == OSK_PLAYER_REF && osk_quest_actor_hostile(qs, a)) return 1;
    u32 fa[32], fb[32];
    const u32 na = actor_factions(qs, a, 0, fa, 32), nb = actor_factions(qs, b, 0, fb, 32);
    int best = 0, shared = 0;
    for (u32 i = 0; i < na; i++)
        for (u32 k = 0; k < nb; k++) {
            const int re = osk_q_faction_reaction(qs, fa[i], fb[k]);
            shared |= fa[i] == fb[k];
            if (re > best) best = re;
        }
    return best || !shared ? best : 2;
}
int osk_quest_combat_stopped(OskQuestSys *qs, u32 actor) {
    return qs && actor && (osk_quest_actor_state(qs, actor) & OSK_QAS_FIGHT_STOPPED) != 0;
}
u32 osk_quest_combat_target(OskQuestSys *qs, u32 actor) {
    const u32 *ct = qs ? osk_q_kv(qs, KV_COMBAT, actor, 0, 0) : NULL;
    return ct ? *ct : 0;
}
int osk_quest_combat_sent(OskQuestSys *qs, u32 actor) {
    const u32 *k = qs && actor ? osk_q_kv(qs, KV_COMBAT, actor, OSK_Q_FIGHT_SENT, 0) : NULL;
    return k && *k && (osk_quest_combat_target(qs, actor) == OSK_PLAYER_REF || also_fights(qs, actor, OSK_PLAYER_REF));
}
u32 osk_quest_combat_provoked(OskQuestSys *qs, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_COMBAT); qs && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_COMBAT)) {
        const KvSlot *k = &qs->kv[i];
        if (k->kind == KV_COMBAT && !k->b && k->val == OSK_PLAYER_REF && !osk_quest_combat_sent(qs, k->a) && !osk_quest_brawls(qs, k->a) &&
            !osk_quest_actor_hostile_by_nature(qs, k->a, 0)) out[n++] = k->a;
    }
    return n;
}
void osk_quest_player_fights(OskQuestSys *qs, u32 whom) { if (qs) qs->player_foe = whom; }
u32 osk_q_fights(OskQuestSys *qs, u32 ref) {
    const u32 *k = ref ? osk_q_kv(qs, KV_COMBAT, ref, 0, 0) : NULL;
    const u32 whom = k && *k ? *k : ref == OSK_PLAYER_REF ? qs->player_foe : 0;
    return whom && !osk_q_ref_dead(qs, ref) && !osk_q_ref_dead(qs, whom) ? whom : 0;
}
int osk_quest_brawls(OskQuestSys *qs, u32 actor) {
    if (!qs || !actor || !qs->t.fact) return 0;
    for (u32 k = 0, held = alias_factions(qs); k < held; k++) {
        const u32 i = s_held.e[k].i;
        if (s_held.e[k].ref != actor || !(qs->qstate[qs->qafc[i].qi].flags & QS_RUNNING)) continue;
        const OskRecFact *f = (const OskRecFact *)osk_rec_find(qs->t.fact, qs->qafc[i].faction);
        if (f && f->flags & 0x2u /* special combat */ && still_in(qs, actor, qs->qafc[i].faction, 0)) return 1;
    }
    return 0;
}
int osk_quest_actors_hostile(OskQuestSys *qs, u32 a, u32 npc_a, u32 b, u32 npc_b) {
    if (!qs || !a || !b || a == b || ref_dead(qs, a) || ref_dead(qs, b)) return 0;
    if (osk_quest_ignores_combat(qs, a)) return 0;
    const u32 *ct = osk_q_kv(qs, KV_COMBAT, a, 0, 0);
    const u32 sa = side_of(qs, a), sb = side_of(qs, b);
    if (sa == sb) return ct && *ct == b && !osk_quest_commander(qs, a) && !osk_quest_commander(qs, b); /* (a script's brawl) */
    if ((ct && *ct == b) || also_fights(qs, a, b)) return 1;
    ct = osk_q_kv(qs, KV_COMBAT, b, 0, 0); /* ... and whoever a script set on it (Galmar on Tullius, who left the throne room when Ulfric was down) */
    if ((ct && *ct == a) || also_fights(qs, b, a)) return 1;
    if ((sa != a || sb != b) && !osk_quest_brawls(qs, a) && !osk_quest_brawls(qs, b)) { /* somebody's own: the quarrels of the one it fights for, whoever began them */
        if (sa == OSK_PLAYER_REF) { if (osk_quest_actor_hostile_as(qs, sb, sb == b ? npc_b : 0)) return 1; }
        else if (sb == OSK_PLAYER_REF) { if (osk_quest_actor_hostile_as(qs, sa, sa == a ? npc_a : 0)) return 1; }
        else if (osk_quest_actors_hostile(qs, sa, sa == a ? npc_a : 0, sb, sb == b ? npc_b : 0) ||
                 osk_quest_actors_hostile(qs, sb, sb == b ? npc_b : 0, sa, sa == a ? npc_a : 0)) return 1;
        if (osk_quest_commander(qs, a) || osk_quest_commander(qs, b)) return 0; /* a follower has its own enemies besides */
    }
    if (actor_aggression(qs, a, osk_q_actor_npc_part_as(qs, a, npc_a, OSK_TPL_AI_DATA)) < 0.5f) return 0;
    u32 fa[32], fb[32];
    const u32 na = actor_factions(qs, a, npc_a, fa, 32), nb = actor_factions(qs, b, npc_b, fb, 32);
    int enemy = 0, friendly = 0;
    for (u32 i = 0; i < na; i++)
        for (u32 j = 0; j < nb; j++) {
            const int re = osk_q_faction_reaction(qs, fa[i], fb[j]);
            if (re == 1) enemy = 1;
            else if (re >= 2) friendly = 1;
        }
    if (getenv("OSK_HOSTILE_TRACE")) { /* why a picks a fight with b (or not) */
        static u32 seen_a, seen_b;
        if (seen_a != a || seen_b != b) {
            seen_a = a, seen_b = b;
            OSK_LOGI("hostile: %08x (aggression %.1f, %u factions) vs %08x (%u factions): enemy %d friendly %d", (unsigned)a,
                     (double)actor_aggression(qs, a, osk_q_actor_npc_part_as(qs, a, npc_a, OSK_TPL_AI_DATA)), (unsigned)na,
                     (unsigned)b, (unsigned)nb, enemy, friendly);
            for (u32 i = 0; i < na; i++)
                for (u32 j = 0; j < nb; j++)
                    OSK_LOGI("hostile:   %08x vs %08x -> %d", (unsigned)fa[i], (unsigned)fb[j], osk_q_faction_reaction(qs, fa[i], fb[j]));
        }
    }
    if (friendly) return 0; /* MQ101TemporaryFriendsFaction keeps the two sides' soldiers at Helgen off each other */
    return enemy || actor_aggression(qs, a, osk_q_actor_npc_part_as(qs, a, npc_a, OSK_TPL_AI_DATA)) >= 1.5f;
}

f32 osk_quest_actors_near(OskQuestSys *qs, u32 a, u32 npc_a, u32 b, u32 npc_b) {
    if (!qs || !a || !b || a == b || b == OSK_PLAYER_REF || ref_dead(qs, a) || ref_dead(qs, b) || osk_quest_ignores_combat(qs, a)) return 0.f;
    if (side_of(qs, a) != a || side_of(qs, b) != b) return 0.f; /* (somebody's own: osk_quest_actors_hostile) */
    const OskRecNpc *na = osk_q_actor_npc_part_as(qs, a, npc_a, OSK_TPL_AI_DATA);
    if (!na || !(na->ai[6] & 1)) return 0.f;
    u32 fa[24], fb[24];
    const u32 ca = actor_factions(qs, a, npc_a, fa, 24), cb = actor_factions(qs, b, npc_b, fb, 24);
    for (u32 i = 0; i < ca; i++)
        for (u32 j = 0; j < cb; j++) {
            const int re = fa[i] == fb[j] ? 2 : osk_q_faction_reaction(qs, fa[i], fb[j]);
            if (re >= 2) return 0.f;
        }
    const OskRecAggro r = rings_of(qs, na);
    return (f32)(r.attack ? r.attack : r.warn_attack);
}
int osk_quest_confidence(OskQuestSys *qs, u32 actor, u32 npc) {
    const OskRecNpc *na = qs ? osk_q_actor_npc_part_as(qs, actor, npc, OSK_TPL_AI_DATA) : NULL;
    return qs ? (int)temper_of(qs, actor, na, OSK_AV_CONFIDENCE, 2.f) : 2;
}
int osk_quest_actor_friend(OskQuestSys *qs, u32 actor) {
    const RefState *r = osk_q_ref(qs, actor, 0);
    if (r && r->flags & RS_IGNORE_FRIEND) return 2;
    if (osk_quest_commander(qs, actor) && side_of(qs, actor) == OSK_PLAYER_REF) return 2; /* a summon never turns on its master */
    const u32 *rel = osk_q_kv(qs, KV_REL, actor, OSK_PLAYER_REF, 0), *mate = osk_q_kv(qs, KV_TEAMMATE, actor, 0, 0);
    if (rel && *rel >= 1003u) return 3; /* relationship rank 3+: Ally (a follower's too) */
    if (mate && *mate) return 1;
    if (rel && *rel != 1000u) return *rel > 1000u;
    int enemy = 0, friendly = 0, ally = 0;
    u32 fa[32];
    const u32 n = actor_factions(qs, actor, 0, fa, 32);
    for (u32 i = 0; i < n; i++) faction_vs_player(qs, fa[i], &enemy, &friendly), ally |= faction_ally_player(qs, fa[i]);
    return friendly > enemy ? (ally ? 3 : 1) : 0;
}

/* ---------------------------------------------------------------- natives */
#define QS(u) ((OskQuestSys *)(u))
static u32 self_ref(OskQuestSys *qs, const OskScriptCall *c) {
    u32 f = c->self.type == OSK_SCR_T_OBJECT ? c->self.v.u : 0;
    return c->self.aux ? osk_quest_alias_ref(qs, f, (u32)(c->self.aux - 1)) : f;
}
static u32 arg_ref(OskQuestSys *qs, const OskScriptCall *c, u32 i) {
    if (i >= c->argc || c->args[i].type != OSK_SCR_T_OBJECT) return 0;
    u32 f = c->args[i].v.u;
    return c->args[i].aux ? osk_quest_alias_ref(qs, f, (u32)(c->args[i].aux - 1)) : f;
}
static int arg_b(const OskScriptCall *c, u32 i, int def) { return i < c->argc ? c->args[i].v.i != 0 : def; }

static int n_evaluate(OskScriptCall *c, void *u) { osk_quest_ai_evaluate(QS(u), self_ref(QS(u), c)); return OSK_SCRIPT_DONE; }
static int n_current_package(OskScriptCall *c, void *u) {
    u32 p = osk_quest_ai_current_package(QS(u), self_ref(QS(u), c));
    c->ret = p ? osk_script_obj(p, 0) : osk_script_none();
    return OSK_SCRIPT_DONE;
}
static void controls_changed(OskQuestSys *qs) {
    if (qs->cfg.hooks.player_controls)
        qs->cfg.hooks.player_controls(qs->cfg.hooks.user, qs->player_controls, qs->player_ai_driven, qs->camera);
    osk_trace("controls", "disabled %08X ai %d camera %d", (unsigned)qs->player_controls, qs->player_ai_driven, qs->camera);
}
static void player_ai_track(OskQuestSys *qs) {
    AiActor *a = qs->player_ai_driven ? ai_add(qs, OSK_PLAYER_REF) : NULL;
    if (a) a->seen = 1, a->eval_t = 0.f;
}
static int n_ai_driven(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    qs->player_ai_driven = (u8)arg_b(c, 0, 1);
    if (!qs->player_ai_driven) pose_stop(qs, OSK_PLAYER_REF);
    player_ai_track(qs);
    controls_changed(qs);
    return OSK_SCRIPT_DONE;
}
/* Disable/EnablePlayerControls(abMovement, abFighting, abCamSwitch, abLooking, abSneaking, abMenu, abActivate,
 * abJournalTabs, aiDisablePOVType) */
static const int kDisableDef[8] = {1, 1, 0, 0, 0, 1, 1, 0};
static const int kEnableDef[8] = {1, 1, 1, 1, 1, 1, 1, 1};
static void trace_controls(const OskQuestSys *qs, const OskScriptCall *c) {
    if (!getenv("OSK_QUEST_TRACE")) return;
    const char *cn = "";
    const u32 f = osk_script_instance_form(c->vm, c->caller, &cn);
    OSK_LOGI("TRACE player controls off %02x by %s on %08X", (unsigned)qs->player_controls, cn, (unsigned)f);
}
static int n_disable_controls(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    for (u32 i = 0; i < 8; i++) if (arg_b(c, i, kDisableDef[i])) qs->player_controls |= 1u << i;
    trace_controls(qs, c);
    controls_changed(qs);
    return OSK_SCRIPT_DONE;
}
static int n_enable_controls(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    for (u32 i = 0; i < 8; i++) if (arg_b(c, i, kEnableDef[i])) qs->player_controls &= ~(1u << i);
    trace_controls(qs, c);
    controls_changed(qs);
    return OSK_SCRIPT_DONE;
}
static int n_third_person(OskScriptCall *c, void *u) { QS(u)->camera = 3; controls_changed(QS(u)); (void)c; return OSK_SCRIPT_DONE; }
static int n_first_person(OskScriptCall *c, void *u) { QS(u)->camera = 1; controls_changed(QS(u)); (void)c; return OSK_SCRIPT_DONE; }
static int n_race_menu(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    (void)c;
    OSK_LOGI("quest: Game.ShowRaceMenu (%s)", qs->cfg.hooks.race_menu ? "menu opened by the app" : "no menu hook: closed at once");
    osk_trace("ui", "race menu open");
    if (qs->cfg.hooks.race_menu) { qs->race_menu_open = 1; qs->cfg.hooks.race_menu(qs->cfg.hooks.user); }
    return OSK_SCRIPT_DONE;
}
static int actor_menu(OskScriptCall *c, OskQuestSys *qs, int menu, u32 actor) {
    (void)c;
    OSK_LOGI("quest: menu %d with %08x", menu, (unsigned)actor);
    if (qs->cfg.hooks.actor_menu) qs->cfg.hooks.actor_menu(qs->cfg.hooks.user, menu, actor);
    return OSK_SCRIPT_DONE;
}
static int n_barter(OskScriptCall *c, void *u) { return actor_menu(c, QS(u), OSK_QMENU_BARTER, self_ref(QS(u), c)); }
static int n_carry(OskScriptCall *c, void *u) { return actor_menu(c, QS(u), OSK_QMENU_CARRY, self_ref(QS(u), c)); }
static int n_train(OskScriptCall *c, void *u) { return actor_menu(c, QS(u), OSK_QMENU_TRAIN, arg_ref(QS(u), c, 0)); }
static int n_register_anim(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 sender = arg_ref(qs, c, 0);
    const char *name = c->argc > 1 ? osk_script_string_get(c->vm, c->args[1]) : "";
    u32 id = osk_script_name(qs->vm, name);
    if (!sender || !name[0]) { c->ret = osk_script_bool(0); return OSK_SCRIPT_DONE; }
    s32 slot = -1;
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        AiAnimReg *g = &qs->anim[i];
        if (g->name && g->sender == sender && !strcmp(qs->anim_names[i], name) && g->recv.v.u == c->self.v.u &&
            g->recv.aux == c->self.aux) { slot = (s32)i; break; }
        if (!g->name && slot < 0) slot = (s32)i;
    }
    /* T-QUEST7: scripts rarely unregister, so a long session filled the table and every later registration failed without
     * a word (MQ204: the Clear Skies words on the mountain never opened their triggers). Reuse a slot that can no longer
     * matter: a dead sender's first, else the one delivered longest ago. */
    if (slot < 0) {
        f32 best = 0.f;
        for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
            const AiAnimReg *o = &qs->anim[i];
            if (o->left > 0.f || anim_is_death(qs->anim_names[i])) continue;
            f32 score = ref_dead(qs, o->sender) ? 1e9f + o->age : o->age > ANIM_FALLBACK ? o->age : 0.f;
            if (score > best) best = score, slot = (s32)i;
        }
        if (slot < 0) {
            OSK_LOGW("quest: animation event table full: %s on %08X not registered", name, sender);
            c->ret = osk_script_bool(0);
            return OSK_SCRIPT_DONE;
        }
        qs->ai_st.anim_evicted++;
    }
    AiAnimReg *g = &qs->anim[slot];
    g->recv = c->self;
    g->sender = sender;
    g->name = id != OSK_SCR_NONE ? id : 1u;
    g->left = 0.f;
    g->age = 0.f;
    g->plays = !is_actor(qs, sender) && thing_plays(qs, sender);
    if (!strcmp(name, "LoopDone")) g->left = ANIM_ROUND_S;
    strncpy(qs->anim_names[slot], name, sizeof qs->anim_names[slot] - 1);
    qs->anim_names[slot][sizeof qs->anim_names[slot] - 1] = 0;
    qs->ai_st.anim_regs++;
    {   /* the player, thrown off the block: the script asks to hear of it right after it has begun */
        const u32 k = pose_find(qs, sender);
        if (sender == OSK_PLAYER_REF && k < qs->npose && qs->pose[k].at == PO_EE_THROWN)
            g->left = (!strcmp(name, "PlayImod") ? 1.589f : 10.667f) - qs->pose[k].t;
    }
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE anim register %s on %08X for %08X/%u", name, sender, g->recv.v.u, g->recv.aux);
    c->ret = osk_script_bool(1);
    return OSK_SCRIPT_DONE;
}
static int n_unregister_anim(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 sender = arg_ref(qs, c, 0);
    const char *name = c->argc > 1 ? osk_script_string_get(c->vm, c->args[1]) : "";
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        AiAnimReg *g = &qs->anim[i];
        if (g->name && g->sender == sender && !strcmp(qs->anim_names[i], name) && g->recv.v.u == c->self.v.u &&
            g->recv.aux == c->self.aux)
            memset(g, 0, sizeof *g);
    }
    return OSK_SCRIPT_DONE;
}
static int ref_tied(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; i < qs->ntied; i++) if (qs->tied[i] == ref) return 1;
    return 0;
}
/* The idles of bound hands, and the one that ends them: the prisoners who are led about the roads, Solitude's and the embassy's.
 * Helgen's own are untied by what happens there. */
static void hands_idle(OskQuestSys *qs, u32 ref, u32 idle) {
    const s32 helgen = osk_quest_get_stage(qs, 0x0003372Bu);
    if (!ref || ref == OSK_PLAYER_REF || (idle != 0x000B600Au && idle != 0x0008C0A0u) || (helgen > 0 && helgen < 145)) return;
    u32 i = 0;
    while (i < qs->ntied && qs->tied[i] != ~ref) i++;
    if (idle == 0x0008C0A0u) {
        if (i < qs->ntied) qs->tied[i] = qs->tied[--qs->ntied];
        return;
    }
    if (i < qs->ntied) return;
    for (i = 0; i < qs->ntied && qs->ntied == OSK_ARRAY_COUNT(qs->tied); i++) /* room: who is dead, or was Helgen's */
        if (qs->tied[i] < 0x00800000u || osk_quest_ref_dead(qs, ~qs->tied[i])) qs->tied[i--] = qs->tied[--qs->ntied];
    if (qs->ntied < OSK_ARRAY_COUNT(qs->tied)) qs->tied[qs->ntied++] = ~ref;
}
/* T-INTROVIS: Actor.PlayIdle(idle) on a vehicle rider: remembered (the game plays the cart idle clips, IDLC) */
static int n_play_idle(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 self = self_ref(qs, c), idle = arg_ref(qs, c, 0);
    if (getenv("OSK_QG_TRACE")) OSK_LOGI("QG idle %08x plays %08x", (unsigned)self, (unsigned)idle);
    QLive *last = self && idle ? osk_q_live_set(qs, self, OSK_QLIVE_IDLE, OSK_Q_LIVE_STAYS) : NULL; /* IsLastIdlePlayed */
    if (last) last->a = idle;
    hands_idle(qs, self, idle);
    if (self == OSK_PLAYER_REF && idle && qs->cb.player_idle) qs->cb.player_idle(qs->cb.user, idle);
    if (self && idle && is_rider(qs, self)) {
        u32 i = 0;
        while (i < qs->nidle_play && qs->idle_play[i].ref != self) i++;
        if (i == qs->nidle_play && qs->nidle_play < OSK_Q_RIDERS) qs->nidle_play++;
        if (i < qs->nidle_play) qs->idle_play[i].ref = self, qs->idle_play[i].idle = idle, qs->idle_play[i].started = qs->fx_clock;
    }
    if (idle == 0x00107A96u || idle == 0x00107B9Bu) { /* the dragon's bite through the tower wall */
        AiActor *a = ai_find(qs, self);
        if (a && a->perch && perch_kind(qs, a->perch) == OSK_QAI_PERCH_HOLE) {
            /* Return false while still flying/landing so MQ101AlduinScript retries cleanly via OnUpdate(1.0) once
             * Alduin is actually perched on dunCGTowerHole01REF. */
            if (a->live) {
                Spot cur;
                f32 ppos[3], ph;
                if (live_pos(qs, self, &cur) && perch_spot(qs, a->perch, ppos, &ph) && dist3d(cur.pos, ppos) > 256.f) {
                    c->ret = osk_script_bool(0);
                    return OSK_SCRIPT_DONE;
                }
            } else if (a->fly != OSK_QAI_FLY_SITS && a->fly_perch != a->perch) {
                c->ret = osk_script_bool(0);
                return OSK_SCRIPT_DONE;
            }
            if (a->act != OSK_QAI_ACT_BITE) {
                a->act = OSK_QAI_ACT_BITE;
                a->act_n++;
                a->act_at = 0;
            }
            /* Headless / replay fallback (no live actor firing 'Open' & 'End_Tower_Smash'): collapse wall and
             * deliver End_Tower_Smash at the exact 2.0s clip end; when live, actor delivers at t=1.998s (2.5s safety). */
            if (!a->live) osk_q_door_swing(qs, a->perch);
            for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++)
                if (qs->anim[i].name && qs->anim[i].sender == self && !strcmp(qs->anim_names[i], "End_Tower_Smash"))
                    qs->anim[i].left = a->live ? 2.5f : 2.0f;
            c->ret = osk_script_bool(1);
            return OSK_SCRIPT_DONE;
        }
        if (a) a->act = OSK_QAI_ACT_BITE, a->act_n++, a->act_at = 0;
    }
    pose_idle(qs, self, idle);
    osk_q_ai_anim_sent(qs, self);
    if (idle == IDLE_RISE_M || idle == IDLE_RISE_F) anim_rise(qs, self, idle == IDLE_RISE_M ? RISE_M_S : RISE_F_S);
    const u64 off_clip = is_rider(qs, self) ? osk_quest_actor_idle_clip(qs, self) : 0;
    { /* off a cart: each has his own way down, the event comes at the exact end of its .hkx clip */
        static const struct { const char *clip; f32 len; } down[] = {
            {"cartprisoneraexit", 8.500f}, {"cartprisonerbexit", 11.000f}, {"cartprisonercexit", 15.667f},
            {"cartprisonerdexit", 18.000f}, {"cartdriverexit", 5.667f}};
        for (u32 k = 0; k < OSK_ARRAY_COUNT(down); k++) {
            char path[96];
            snprintf(path, sizeof path, "meshes/actors/character/animations/%s.hkx", down[k].clip);
            if (!off_clip || off_clip != osk_path_key(path)) continue;
            if (qs->ntied < OSK_ARRAY_COUNT(qs->tied) && !ref_tied(qs, self)) qs->tied[qs->ntied++] = self;
            for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++)
                if (qs->anim[i].name && qs->anim[i].sender == self && qs->anim[i].left > 0.f) qs->anim[i].left = down[k].len;
        }
    }
    for (u32 i = 0; i < OSK_Q_ANIM_REGS && idle == 0x0002A59Du && self != OSK_PLAYER_REF; i++)
        if (qs->anim[i].name && qs->anim[i].sender == self && qs->anim[i].left > 0.f) qs->anim[i].left = WOLF_RACE_S;
    for (u32 i = 0; i < OSK_Q_ANIM_REGS && (idle == 0x000F95BEu || idle == 0x00106AE7u); i++) { /* the player at the block */
        if (!qs->anim[i].name || qs->anim[i].sender != self || qs->anim[i].left <= 0.f) continue;
        qs->anim[i].left = idle == 0x000F95BEu ? 9.f : !strcmp(qs->anim_names[i], "PlayImod") ? 1.589f : 10.667f;
    }
    c->ret = osk_script_bool(1);
    return OSK_SCRIPT_DONE;
}
/* A gate, a bridge or a lever goes where the animation a script plays on it takes it. */
static void anim_swing(OskQuestSys *qs, u32 ref, const char *name) {
    const u32 base = qs->t.dran && ref ? osk_q_ref_base(qs, ref) : 0;
    const OskRecDoorAnim *a = base ? (const OskRecDoorAnim *)osk_rec_find(qs->t.dran, base) : NULL;
    if (!a || !(a->flags & OSK_DOORF_SCRIPTED)) return;
    static const char *const there[] = {"open", "down", "lower", "break"}, *const back[] = {"close", "up", "raise", "reset"};
    char n[32];
    u32 k = 0;
    for (; name[k] && k < sizeof n - 1; k++) n[k] = name[k] >= 'A' && name[k] <= 'Z' ? (char)(name[k] + 32) : name[k];
    n[k] = 0;
    if (!strcmp(n, "setdown") || !strcmp(n, "startdown")) return; /* (the lexicon is set down in its stand, which opens later) */
    int to = a->flags & OSK_DOORF_PIECES ? (strstr(n, "anim02") ? 1 : strstr(n, "anim01") ? 0 : -1) : -1; /* a set piece: PlayAnim02, there; 01, back */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(there); i++) if (strstr(n, there[i])) to = 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(back); i++) if (strstr(n, back[i])) to = 0;
    if (to >= 0 && a->flags & OSK_DOORF_REVERSED) to = !to; /* "open" of the reference = away from how its model lies */
    if (to >= 0 && to != osk_quest_door_open(qs, ref)) osk_quest_door_set_open(qs, ref, to);
}
/* The game plays it on the loaded prop: how long that takes, 0 = it does not. event: what the script waits for (or NULL) */
f32 osk_q_prop_anim(OskQuestSys *qs, u32 ref, const char *anim, const char *event) {
    if (!qs->cb.action || !ref || (!anim[0] && !event) || (is_actor(qs, ref) && (ref != OSK_PLAYER_REF || anim[0])) || !osk_q_ref_loaded(qs, ref)) return 0.f;
    const u32 base = osk_q_ref_base(qs, ref);
    const OskRecDoorAnim *d = qs->t.dran && base ? (const OskRecDoorAnim *)osk_rec_find(qs->t.dran, base) : NULL;
    const f32 known = d ? fmaxf(d->open_s, d->close_s) : 0.f;
    char s[160];
    snprintf(s, sizeof s, event ? "%s\n%s" : "%s", anim, event ? event : "");
    const int ms = qs->cb.action(qs->cb.user, event ? OSK_QDO_ANIM_WAIT : OSK_QDO_ANIM, ref, 0, 0, &known, 1, s);
    const f32 len = ms > 0 ? (f32)ms * 0.001f : 0.f;
    /* the events a script listens for come when it is over; by themselves only if the game forgets to say so */
    for (u32 i = 0; i < OSK_Q_ANIM_REGS && len > 0.f; i++)
        if (qs->anim[i].name && qs->anim[i].sender == ref && qs->anim[i].left > 0.f) qs->anim[i].left = len + 0.5f;
    return len;
}
u32 osk_quest_prop_anim_end(OskQuestSys *qs, u32 ref, const char *event) {
    u32 n = 0;
    if (!qs || !ref) return 0;
    if (event && event[0]) n += osk_quest_anim_event(qs, ref, event);
    for (u32 i = 0; i < OSK_Q_ANIM_REGS; i++) {
        char name[sizeof qs->anim_names[0]];
        if (!qs->anim[i].name || qs->anim[i].sender != ref || qs->anim[i].left <= 0.f) continue;
        memcpy(name, qs->anim_names[i], sizeof name);
        n += osk_quest_anim_event(qs, ref, name);
        qs->anim[i].left = 0.f;
    }
    return n;
}
static int n_play_anim(OskScriptCall *c, void *u) { /* PlayIdle / PlayAnimation(AndWait) / PlayGamebryoAnimation */
    OskQuestSys *qs = QS(u);
    const u32 self = self_ref(qs, c);
    const char *name = c->argc ? osk_script_string_get(c->vm, c->args[0]) : "";
    const char *event = c->argc > 1 && c->args[1].type == OSK_SCR_T_STRING ? osk_script_string_get(c->vm, c->args[1]) : NULL;
    if (c->argc) anim_swing(qs, self, name);
    if (is_actor(qs, self)) osk_q_ai_anim_sent(qs, self);
    else thing_played(qs, self, event);
    qs->anim_s = name[0] ? osk_q_prop_anim(qs, self, name, event) : 0.f;
    c->ret = osk_script_bool(1);
    return OSK_SCRIPT_DONE;
}
#ifndef __vita__
void osk_quest_test_play_anim(OskQuestSys *qs, u32 ref, const char *name) { anim_swing(qs, ref, name), osk_q_prop_anim(qs, ref, name, NULL); } /* PlayAnimation, for the picture scripts */
#endif
static int n_send_anim_event(OskScriptCall *c, void *u) { /* Debug.SendAnimationEvent(ref, name) */
    if (getenv("OSK_QG_TRACE"))
        OSK_LOGI("QG idle %08x event %s", (unsigned)arg_ref(QS(u), c, 0), c->argc > 1 ? osk_script_string_get(c->vm, c->args[1]) : "");
    osk_q_ai_anim_sent(QS(u), arg_ref(QS(u), c, 0));
    return OSK_SCRIPT_DONE;
}
static int n_trigger_count(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 t = self_ref(qs, c), n = 0;
    for (u32 i = 0; i < qs->ntrig_in; i++) n += qs->trig_in[i].trig == t;
    c->ret = osk_script_int((s32)n);
    return OSK_SCRIPT_DONE;
}
static int n_ref_dim(OskScriptCall *c, void *u, int axis) {
    OskQuestSys *qs = QS(u);
    u32 ref = self_ref(qs, c);
    int row = ref && qs->t.trig ? osk_q_trig_row(qs, ref) : -1;
    f32 v = row >= 0 ? trig_at(qs, (u32)row, NULL)->half[axis] * 2.f : 0.f;
    const OskRecObnd *o = row < 0 && ref && qs->t.obnd ? (const OskRecObnd *)osk_rec_find(qs->t.obnd, osk_q_ref_base(qs, ref)) : NULL;
    if (o) v = (f32)(o->max[axis] - o->min[axis]) * osk_quest_ref_scale(qs, ref); /* as it was placed */
    else if (row < 0 && ref && !qs->t.obnd) v = 128.f; /* no bounds in this data */
    c->ret = osk_script_float(v);
    return OSK_SCRIPT_DONE;
}
static int n_ref_width(OskScriptCall *c, void *u) { return n_ref_dim(c, u, 0); }
static int n_ref_length(OskScriptCall *c, void *u) { return n_ref_dim(c, u, 1); }
static int n_ref_height(OskScriptCall *c, void *u) { return n_ref_dim(c, u, 2); }

static int n_fx_target(OskScriptCall *c, void *u) { return fx_actor(QS(u), c, 0); }
/* ActiveMagicEffect.Dispel / GetDuration / GetTimeElapsed / GetMagnitude */
static int n_fx_dispel(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const s32 i = fx_of(qs, c);
    if (i >= 0) {
        qs->fx_recent[i].until = qs->fx_clock - 1.f;
        fx_script_finish(qs, (u32)i);
    }
    return OSK_SCRIPT_DONE;
}
static int n_fx_duration(OskScriptCall *c, void *u) {
    const s32 i = fx_of(QS(u), c);
    c->ret = osk_script_float(i >= 0 ? QS(u)->fx_recent[i].duration : 0.f);
    return OSK_SCRIPT_DONE;
}
static int n_fx_elapsed(OskScriptCall *c, void *u) {
    const OskQuestSys *qs = QS(u);
    const s32 i = fx_of(qs, c);
    f32 t = 0.f;
    if (i >= 0) {
        const f32 len = qs->fx_recent[i].duration > 0.f ? qs->fx_recent[i].duration : OSK_Q_FX_SECONDS;
        t = qs->fx_clock - (qs->fx_recent[i].until - len);
    }
    c->ret = osk_script_float(t > 0.f ? t : 0.f);
    return OSK_SCRIPT_DONE;
}
static int n_fx_magnitude(OskScriptCall *c, void *u) {
    const s32 i = fx_of(QS(u), c);
    c->ret = osk_script_float(i >= 0 ? QS(u)->fx_recent[i].magnitude : 0.f);
    return OSK_SCRIPT_DONE;
}
static int n_fx_caster(OskScriptCall *c, void *u) { return fx_actor(QS(u), c, 1); }

typedef struct AiNative { const char *cls, *fn; OskScriptNativeFn f; } AiNative;
static const AiNative kAiNatives[] = {
    {"Actor", "EvaluatePackage", n_evaluate}, {"Actor", "GetCurrentPackage", n_current_package},
    {"Game", "SetPlayerAIDriven", n_ai_driven}, {"Game", "DisablePlayerControls", n_disable_controls},
    {"Game", "EnablePlayerControls", n_enable_controls}, {"Game", "ForceThirdPerson", n_third_person},
    {"Game", "ForceFirstPerson", n_first_person}, {"Game", "ShowRaceMenu", n_race_menu},
    {"Actor", "ShowBarterMenu", n_barter}, {"Actor", "OpenInventory", n_carry}, {"Game", "ShowTrainingMenu", n_train},
    {"Form", "RegisterForAnimationEvent", n_register_anim}, {"Form", "UnregisterForAnimationEvent", n_unregister_anim},
    {"Alias", "RegisterForAnimationEvent", n_register_anim}, {"Alias", "UnregisterForAnimationEvent", n_unregister_anim},
    {"ActiveMagicEffect", "RegisterForAnimationEvent", n_register_anim},
    {"ActiveMagicEffect", "UnregisterForAnimationEvent", n_unregister_anim},
    {"ActiveMagicEffect", "GetTargetActor", n_fx_target}, {"ActiveMagicEffect", "GetCasterActor", n_fx_caster},
    {"ActiveMagicEffect", "Dispel", n_fx_dispel}, {"ActiveMagicEffect", "GetDuration", n_fx_duration},
    {"ActiveMagicEffect", "GetTimeElapsed", n_fx_elapsed}, {"ActiveMagicEffect", "GetMagnitude", n_fx_magnitude},
    {"Actor", "PlayIdle", n_play_idle}, {"ObjectReference", "PlayAnimation", n_play_anim},
    {"ObjectReference", "PlayAnimationAndWait", n_play_anim}, {"ObjectReference", "PlayGamebryoAnimation", n_play_anim},
    {"Debug", "SendAnimationEvent", n_send_anim_event},
    {"ObjectReference", "GetTriggerObjectCount", n_trigger_count},
    {"ObjectReference", "GetWidth", n_ref_width}, {"ObjectReference", "GetLength", n_ref_length},
    {"ObjectReference", "GetHeight", n_ref_height},
};

void osk_q_ai_init(OskQuestSys *qs) {
    OskQuestTables *t = &qs->t;
    if (t->pkai && !tab_ok(t->pkai, OSK_FOURCC('P', 'K', 'A', 'I'), sizeof(OskRecPkai))) t->pkai = NULL;
    if (t->aicn && !tab_ok(t->aicn, OSK_FOURCC('A', 'I', 'C', 'N'), sizeof(OskRecCond))) t->aicn = NULL;
    if (t->furn && !tab_ok(t->furn, OSK_FOURCC('F', 'U', 'R', 'N'), 4)) t->furn = NULL;
    if (t->actv && !tab_ok(t->actv, OSK_FOURCC('A', 'C', 'T', 'V'), sizeof(OskRecActv))) t->actv = NULL;
    if (t->aist && !tab_ok(t->aist, OSK_FOURCC('A', 'I', 'S', 'T'), 1)) t->aist = NULL;
    if (t->smhr && !tab_ok(t->smhr, OSK_FOURCC('S', 'M', 'H', 'R'), sizeof(f32))) t->smhr = NULL;
    if (t->rakw && !tab_ok(t->rakw, OSK_FOURCC('R', 'A', 'K', 'W'), sizeof(OskRecList))) t->rakw = NULL;
    if (t->qafi && !tab_ok(t->qafi, OSK_FOURCC('Q', 'A', 'F', 'I'), sizeof(OskRecList))) t->qafi = NULL;
    if (t->npec && !tab_ok(t->npec, OSK_FOURCC('N', 'P', 'E', 'C'), sizeof(OskRecList))) t->npec = NULL;
    if (t->qaec && !tab_ok(t->qaec, OSK_FOURCC('Q', 'A', 'E', 'C'), sizeof(OskRecList))) t->qaec = NULL;
    if (t->ncut && !tab_ok(t->ncut, OSK_FOURCC('N', 'C', 'U', 'T'), sizeof(OskRecTrig))) t->ncut = NULL;
    if (t->trkw && !tab_ok(t->trkw, OSK_FOURCC('T', 'R', 'K', 'W'), 4)) t->trkw = NULL;
    if (t->dest && !tab_ok(t->dest, OSK_FOURCC('D', 'E', 'S', 'T'), sizeof(OskRecDest))) t->dest = NULL;
    if (t->qapk && !tab_ok(t->qapk, OSK_FOURCC('Q', 'A', 'P', 'K'), sizeof(OskRecList))) t->qapk = NULL;
    if (t->scap && !tab_ok(t->scap, OSK_FOURCC('S', 'C', 'A', 'P'), sizeof(OskRecList))) t->scap = NULL;
    if (t->npkg && !tab_ok(t->npkg, OSK_FOURCC('N', 'P', 'K', 'G'), sizeof(OskRecList))) t->npkg = NULL;
    if (t->trig && !tab_ok(t->trig, OSK_FOURCC('T', 'R', 'I', 'G'), sizeof(OskRecTrig))) t->trig = NULL;
    if (t->door && !tab_ok(t->door, OSK_FOURCC('D', 'O', 'O', 'R'), sizeof(OskRecDoor))) t->door = NULL;
    if (t->aref && !tab_ok(t->aref, OSK_FOURCC('A', 'R', 'E', 'F'), sizeof(OskRecAiRef))) t->aref = NULL;
    if (t->hrse && !tab_ok(t->hrse, OSK_FOURCC('H', 'R', 'S', 'E'), 4)) t->hrse = NULL;
    if (t->qafc && !tab_ok(t->qafc, OSK_FOURCC('Q', 'A', 'F', 'C'), sizeof(OskRecList))) t->qafc = NULL;
    if (t->idlc && !tab_ok(t->idlc, OSK_FOURCC('I', 'D', 'L', 'C'), 8)) t->idlc = NULL;
    qs->n_onpackagestart = osk_script_name(qs->vm, "onpackagestart");
    qs->n_onpackageend = osk_script_name(qs->vm, "onpackageend");
    qs->n_onpackagechange = osk_script_name(qs->vm, "onpackagechange");
    qs->n_ontriggerenter = osk_script_name(qs->vm, "ontriggerenter");
    qs->n_ontriggerleave = osk_script_name(qs->vm, "ontriggerleave");
    qs->n_ontrigger = osk_script_name(qs->vm, "ontrigger");
    qs->n_onanimationevent = osk_script_name(qs->vm, "onanimationevent");
    qs->n_oncombatstatechanged = osk_script_name(qs->vm, "oncombatstatechanged");
    qs->n_onhit = osk_script_name(qs->vm, "onhit");
    qs->n_ontraphit = osk_script_name(qs->vm, "ontraphit");
    qs->n_ontraphitstart = osk_script_name(qs->vm, "ontraphitstart");
    qs->n_ontraphitstop = osk_script_name(qs->vm, "ontraphitstop");
    qs->n_onload = osk_script_name(qs->vm, "onload");
    qs->n_onlocchange = osk_script_name(qs->vm, "onlocationchange");
    qs->n_onopen = osk_script_name(qs->vm, "onopen");
    qs->n_onsit = osk_script_name(qs->vm, "onsit");
    qs->n_ongetup = osk_script_name(qs->vm, "ongetup");
    qs->n_oncellload = osk_script_name(qs->vm, "oncellload");
    qs->n_oncellattach = osk_script_name(qs->vm, "oncellattach");
    qs->n_onunload = osk_script_name(qs->vm, "onunload");
    qs->n_oncelldetach = osk_script_name(qs->vm, "oncelldetach");
    trig_grid_build(qs);
    qafc_build(qs);
    qapk_build(qs);
    qnpk_build(qs);
    u32 bound = 0;
    for (u32 i = 0; i < sizeof kAiNatives / sizeof kAiNatives[0]; i++)
        bound += osk_script_bind_native(qs->vm, kAiNatives[i].cls, kAiNatives[i].fn, kAiNatives[i].f, qs) == OSK_OK;
    OSK_LOGI("quest AI: %u natives; trigger grid %u; tables PKAI %u, AICN %u, QAPK %u, SCAP %u, NPKG %u, TRIG %u, DOOR %u, AREF %u", bound, qs->ntrig_grid,
             t->pkai ? th(t->pkai)->count : 0u, t->aicn ? th(t->aicn)->count : 0u, t->qapk ? th(t->qapk)->count : 0u,
             t->scap ? th(t->scap)->count : 0u, t->npkg ? th(t->npkg)->count : 0u, t->trig ? th(t->trig)->count : 0u,
             t->door ? th(t->door)->count : 0u, t->aref ? th(t->aref)->count : 0u);
}

void osk_q_ai_reset(OskQuestSys *qs) {
    memset(qs->ai, 0, sizeof qs->ai);
    memset(qs->ai_ref, 0, sizeof qs->ai_ref);
    memset(qs->ai_hash, 0, sizeof qs->ai_hash);
    memset(qs->trig_in, 0, sizeof qs->trig_in);
    memset(qs->anim, 0, sizeof qs->anim);
    memset(qs->slides, 0, sizeof qs->slides);
    memset(qs->slide_way, 0, sizeof qs->slide_way);
    memset(qs->says, 0, sizeof qs->says);
    memset(qs->los, 0, sizeof qs->los);
    qs->talking = 0;
    qs->nload = 0;
    qs->ntrig_in = 0;
    qs->ai_scan_t = 0.f;
    qs->load_active = qs->load_backlog = 0;
    qs->trig_acc = 0.f;
    qs->trig_rr = 0;
    qs->player_controls = 0;
    qs->player_ai_driven = 0;
    qs->npose = qs->ntied = qs->nrestrained = 0;
    qs->race_menu_open = 0;
    qs->camera = 0;
    qs->ai_st.tracked = 0;
    qs->scene_gen++;
    qs->run_gen++;
    s_acting.valid = 0;
    s_run_alias.qs = NULL;
    if (g_carriage.qs == qs) memset(g_carriage.loaded, 0, sizeof g_carriage.loaded);
    /* every other cross-session table: a load must not inherit the replaced session's riders, carts, idles, recent
     * effects, summons, damaged objects, pending activations / triggers or seat (version 2 saves restore them) */
    memset(qs->anim_names, 0, sizeof qs->anim_names);
    memset(qs->riders, 0, sizeof qs->riders);
    memset(qs->tethers, 0, sizeof qs->tethers);
    memset(qs->idle_play, 0, sizeof qs->idle_play);
    memset(qs->pose, 0, sizeof qs->pose);
    memset(qs->tied, 0, sizeof qs->tied);
    memset(qs->fx_recent, 0, sizeof qs->fx_recent);
    qs->nfx_over = 0;
    memset(qs->summons, 0, sizeof qs->summons);
    memset(qs->breaks, 0, sizeof qs->breaks);
    memset(qs->xact, 0, sizeof qs->xact);
    memset(qs->pending_trigs, 0, sizeof qs->pending_trigs);
    memset(qs->near_use, 0, sizeof qs->near_use);
    qs->nriders = qs->ntethers = qs->nidle_play = qs->nxact = qs->npending_trigs = 0;
    qs->nfx_scripted = qs->fx_next = 0;
    qs->abil_known = 0;
    qs->summon_rr = qs->break_rr = qs->nbreak_self = 0;
    qs->fx_clock = 0.f;
    qs->los_t = 0.f;
    qs->stats_seen = 0;
    qs->player_seat = 0;
    memset(qs->player_seat_pos, 0, sizeof qs->player_seat_pos);
    qs->player_vehicle = 0;
    memset(qs->player_vehicle_pos, 0, sizeof qs->player_vehicle_pos);
    qs->player_move_pending = 0;
    qs->player_trig_valid = 0;
    qs->nnear = qs->near_next = qs->near_cell = qs->near_world = qs->near_alias_gen = 0;
    qs->near_again = 0.f;
    memset(s_hours, 0, sizeof s_hours);
    memset(s_ai_aux, 0, sizeof s_ai_aux);
    s_acting.valid = 0;
    s_run_alias.qs = NULL;
    s_fg_loc.qs = NULL;
    qs->scene_gen++;
    qs->run_gen++;
    qs->cl_active = qs->cx_active = 0;
    /* the place the save is in loads with its scripts, as after a start of the game: an autosave made at the door comes
     * before the pass is through, and dying in the same place left the rest of its gates and levers without it */
    qs->cl_cell = 0;
    qs->nload_late = 0, qs->trap_t = qs->vision_t = 0.f;
    memset(g_fx.loaded, 0, sizeof g_fx.loaded);
    memset(g_carriage.loaded, 0, sizeof g_carriage.loaded), g_carriage.valid_cell = 0;
    qs->sleep_stop = 0;
    qs->nlive = 0;
    qs->body_t = 0.f;
}

/* Saves up to 1.4 do not say which fights with the player a script began, and guards kept theirs for good (#262). Guards, and
 * whoever keeps a hold's law and has no part in a quest, forget it: who still has a reason has it again at once. Everybody else
 * may have been sent. SetPlayerEnemy was a reaction of the two factions, for good: now a mark that cools down. */
#define CRIME_FACTIONS_LIST 0x26953u /* CrimeFactionsList */
static void fights_heal(OskQuestSys *qs) {
    const int outlaw = (osk_quest_actor_state(qs, OSK_PLAYER_REF) & OSK_QAS_ATTACK_ON_SIGHT) != 0;
    u32 nf = 0;
    const u32 *f = osk_q_flst_entries(qs, CRIME_FACTIONS_LIST, &nf);
    for (u32 i = 0; f && i < nf; i++) {
        const u32 *r = osk_q_kv(qs, KV_REACTION, f[i], OSK_PLAYER_FACTION, 0);
        if (!r || *r > 2u) continue;
        const int enemy = *r == 2u;
        osk_q_kv_remove(qs, KV_REACTION, f[i], OSK_PLAYER_FACTION);
        osk_q_kv_remove(qs, KV_REACTION, OSK_PLAYER_FACTION, f[i]);
        if (enemy && outlaw) osk_q_player_enemy(qs, f[i], 1);
        OSK_LOGI("quest: crime faction %08x: the player %s", (unsigned)f[i], enemy && outlaw ? "is its enemy for now" : "is no enemy of it any more");
    }
    u32 sent[128], n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_COMBAT); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_COMBAT)) {
        KvSlot *k = &qs->kv[i];
        if (k->kind != KV_COMBAT || k->b || k->val != OSK_PLAYER_REF) continue;
        const int lawful = osk_quest_is_guard(qs, k->a) || (osk_q_crime_faction(qs, k->a) && !ref_in_running_alias(qs, k->a));
        if (lawful && !osk_quest_actor_hostile_by_nature(qs, k->a, 0)) {
            OSK_LOGI("quest: %08x no longer fights the player (a fight kept by an older save)", (unsigned)k->a);
            k->val = 0;
        } else if (n < OSK_ARRAY_COUNT(sent)) sent[n++] = k->a;
    }
    for (u32 i = 0; i < n; i++) { /* (after the walk: a new row may move the others) */
        u32 *k = osk_q_kv(qs, KV_COMBAT, sent[i], OSK_Q_FIGHT_SENT, 1);
        if (k) *k = 1;
    }
}
/* After a version 2 load restored the runtime tables: values that point into the replaced session are rebuilt. */
void osk_q_ai_after_load(OskQuestSys *qs) {
    qs->let_go_due = 1;
    qs->scene_gen++;
    qs->run_gen++;
    s_acting.valid = 0;
    s_run_alias.qs = NULL;
    for (u32 i = 0; i < qs->ntethers; i++) qs->tethers[i].settled = 0; /* snap the cart springs to the saved pose */
    for (u32 i = 0; i < OSK_Q_SUMMONS; i++) /* a save from before KV_COMMANDER */
        if (qs->summons[i].ref && qs->summons[i].caster && !osk_quest_commander(qs, qs->summons[i].ref)) {
            u32 *k = osk_q_kv(qs, KV_COMMANDER, qs->summons[i].ref, 0, 1);
            if (k) *k = qs->summons[i].caster;
        }
    u32 nfx = 0;
    for (u32 i = 0; i < OSK_Q_FX_RECENT; i++) nfx += qs->fx_recent[i].scripted && qs->fx_recent[i].until > qs->fx_clock;
    qs->nfx_scripted = nfx;
    qs->abil_known = 0;
    qs->nrestrained = 0;
    for (u32 i = 0; i < qs->ref_cap && qs->nrestrained < OSK_ARRAY_COUNT(qs->restrained); i++)
        if (qs->refs[i].form && (qs->refs[i].flags & RS_RESTRAINED)) qs->restrained[qs->nrestrained++] = qs->refs[i].form;
    /* Up to 1.1 whoever was hostile and near counted as fighting the player before having a body, and a save kept that: they
     * came for him from rooms away. They are to notice him themselves; whom only a script made his enemy stays that. */
    if (qs->game_fights && !qs->fights_real)
        for (u32 i = osk_q_kv_next(qs, 0, KV_COMBAT); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_COMBAT)) {
            KvSlot *k = &qs->kv[i];
            if (k->kind == KV_COMBAT && !k->b && k->val == OSK_PLAYER_REF && osk_quest_actor_hostile_by_nature(qs, k->a, 0)) k->val = 0;
        }
    if (qs->fights_real < 2) fights_heal(qs);
    for (u32 i = osk_q_kv_next(qs, 0, KV_COMBAT); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_COMBAT)) { /* and nobody fights the dead (saves from before 1.1.2) */
        KvSlot *k = &qs->kv[i];
        if (k->kind == KV_COMBAT && !k->b && k->val && k->val != OSK_PLAYER_REF && osk_q_ref_dead(qs, k->val)) k->val = 0;
    }
    player_ai_track(qs);
    if (qs->cfg.hooks.player_controls) /* what the loaded game locks, not what the one before it did; the camera stays */
        qs->cfg.hooks.player_controls(qs->cfg.hooks.user, qs->player_controls, qs->player_ai_driven, 0);
}

/* Keywords and spells of aliases. */
void osk_quest_alias_gifts(OskQuestSys *qs, const u32 *rows, u32 n) {
    if (!qs) return;
    qs->ngift_kw = qs->ngifts = 0;
    for (int spells = 0; spells < 2; spells++)
        for (u32 i = 0; i < n; i++) {
            const u32 *g = rows + 4 * i;
            const int qi = g[2] == (spells ? OSK_QALX_SPELL : OSK_QALX_KEYWORD) && g[3] ? osk_q_index(qs, g[0]) : -1;
            if (qi < 0) continue;
            const OskRecQust *q = &qs->qrows[qi];
            const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
            u32 j = 0;
            while (j < q->aliases.count && (a[j].id != g[1] || a[j].kind != OSK_QALIAS_REF)) j++;
            if (j == q->aliases.count) continue;
            if (qs->ngifts == OSK_Q_QGIFT) { OSK_LOGW("quest: more than %u alias keywords and spells", (u32)OSK_Q_QGIFT); return; }
            u32 at = qs->ngifts++;
            for (; !spells && at && qs->qgift[at - 1].form > g[3]; at--) qs->qgift[at] = qs->qgift[at - 1];
            qs->qgift[at].form = g[3], qs->qgift[at].slot = q->aliases.first + j, qs->qgift[at].qi = (u32)qi, qs->qgift[at].has = 0;
            if (!spells) qs->ngift_kw = qs->ngifts;
        }
    qs->gift_gen = 0;
}
int osk_q_alias_keyword(const OskQuestSys *qs, u32 ref, u32 keyword) {
    u32 lo = 0, hi = qs->ngift_kw;
    while (lo < hi) { const u32 m = (lo + hi) / 2; if (qs->qgift[m].form < keyword) lo = m + 1; else hi = m; }
    for (; lo < qs->ngift_kw && qs->qgift[lo].form == keyword; lo++)
        if (qs->alias_fill[qs->qgift[lo].slot] == ref && qs->qstate[qs->qgift[lo].qi].flags & QS_RUNNING) return 1;
    return 0;
}
#define SPELL_BY_ALIAS 2u /* KV_SPELL: an alias gave it, and takes it back; what a script gave (1) it leaves */
static void alias_spells(OskQuestSys *qs) {
    const u32 gen = osk_quest_alias_gen(qs) + 1u;
    if (qs->ngifts == qs->ngift_kw || qs->gift_gen == gen) return;
    qs->gift_gen = gen;
    for (int add = 0; add < 2; add++) /* (one alias may take what the next gives again) */
        for (u32 i = qs->ngift_kw; i < qs->ngifts; i++) {
            const u32 sp = qs->qgift[i].form, ref = qs->qstate[qs->qgift[i].qi].flags & QS_RUNNING ? qs->alias_fill[qs->qgift[i].slot] : 0;
            if (add ? !ref || qs->qgift[i].has == ref : !qs->qgift[i].has || qs->qgift[i].has == ref) continue;
            const u32 who = add ? ref : qs->qgift[i].has;
            u32 *v = osk_q_kv(qs, KV_SPELL, who, sp, 0);
            qs->qgift[i].has = add ? ref : 0;
            if (!add) { if (v && *v == SPELL_BY_ALIAS) osk_quest_add_spell(qs, who, sp, 0); continue; }
            if (osk_quest_has_spell(qs, who, sp)) continue; /* (also in a save: he has it from this alias already) */
            osk_quest_add_spell(qs, who, sp, 1);
            if ((v = osk_q_kv(qs, KV_SPELL, who, sp, 0)) != NULL) *v = SPELL_BY_ALIAS;
        }
}

/* Alias factions (QAFC): `actor` fills an alias of a running quest that lists `faction` (rank 0). */
int osk_q_alias_faction(OskQuestSys *qs, u32 actor, u32 faction) {
    if (!qs->nqafc || !actor) return 0;
    u32 lo = 0, hi = qs->nqafc;
    while (lo < hi) { u32 m = (lo + hi) / 2; if (qs->qafc[m].faction < faction) lo = m + 1; else hi = m; }
    for (; lo < qs->nqafc && qs->qafc[lo].faction == faction; lo++)
        if (qs->alias_fill[qs->qafc[lo].slot] == actor && (qs->qstate[qs->qafc[lo].qi].flags & QS_RUNNING)) return 1;
    return 0;
}
