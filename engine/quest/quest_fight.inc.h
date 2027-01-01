/* What somebody's record or quest has them do while they fight ("Combat Override Package List", ECOR). Two kinds of packages:
 *  - Hold Position (TESV.exe FUN_005c8ab0 -> FUN_007adec0, CombatAreaHoldPosition FUN_007ac150): the fight goes on, but only within
 *    a sphere about the package's place, looked at four times a second, at least fCombatAreaHoldPositionMinimumRadius wide. An archer
 *    stays on the tower, a follower with the player, a soldier behind the barricade.
 *  - anything else takes the fight's place for as long as its conditions hold: it runs to the lever, blows the horn, stays at the
 *    shrine under a shield (Harkon), runs away.
 * Included by quest_ai.c. */
#include "quest/fight_post.h"
#include "game/rec_lookup.h"
#include <osk/records_dobj.h>

#define ORDER_LOOKS_S 0.25f
#define ORDER_KEPT_S 1.f     /* nobody asked for it that long: the fight is over */
#define HOLD_LEAST 256.f     /* fCombatAreaHoldPositionMinimumRadius */
#define ORDERS_MAX 48
static struct FightOrder {
    OskQuestFightOrder o;    /* what the game sees */
    u32 ref, pkg, quest;
    f32 here[3], look_t, kept_t; /* here: where the fight found it ("near current location") */
    u8 src;
} s_orders[ORDERS_MAX];
static const OskQuestSys *s_orders_qs;

static struct FightOrder *order_of(const OskQuestSys *qs, u32 ref) {
    if (s_orders_qs != qs) return NULL;
    for (u32 i = 0; i < ORDERS_MAX; i++) if (s_orders[i].ref == ref) return &s_orders[i];
    return NULL;
}
/* The first that may run now: of its quests' roles, the most important quest first, then its own. */
static u32 order_pick(OskQuestSys *qs, u32 ref, u32 *quest, u8 *src, u32 *alias) {
    u32 best = 0;
    int prio = -1;
    if (qs->t.qaec) {
        const OskRecTableHeader *h = th(qs->t.qaec);
        const u32 *keys = (const u32 *)((const u8 *)qs->t.qaec + h->keys_offset);
        const OskRecList *rows = (const OskRecList *)((const u8 *)qs->t.qaec + h->rows_offset);
        for (u32 i = 0; i < h->count; i++) {
            const int qi = osk_q_index(qs, keys[i]);
            if (qi < 0 || !(qs->qstate[qi].flags & QS_RUNNING) || qs->qrows[qi].priority <= prio) continue;
            const u32 *e = osk_rec_list(qs->t.qaec, rows[i], 2);
            u32 is = ~0u, isnt = ~0u;
            for (u32 k = 0; k < rows[i].count; k++) {
                if (e[2 * k] == isnt) continue;
                if (e[2 * k] != is) {
                    if (osk_quest_alias_ref(qs, keys[i], e[2 * k]) != ref) { isnt = e[2 * k]; continue; }
                    is = e[2 * k];
                }
                if (done_today(qs, ref, e[2 * k + 1]) || !pkg_ok(qs, e[2 * k + 1], keys[i], ref, 1)) continue;
                *alias = e[2 * k];
                best = e[2 * k + 1], *quest = keys[i], *src = AI_SRC_ALIAS, prio = qs->qrows[qi].priority;
                break;
            }
        }
    }
    if (best) return best;
    const u32 base = qs->t.npec ? osk_q_ref_base(qs, ref) : 0;
    const OskRecList *l = base ? (const OskRecList *)osk_rec_find(qs->t.npec, base) : NULL;
    const u32 *e = l ? osk_rec_list(qs->t.npec, *l, 1) : NULL;
    for (u32 k = 0; l && k < l->count; k++)
        if (!done_today(qs, ref, e[k]) && pkg_ok(qs, e[k], 0, ref, 1)) { *quest = 0, *src = AI_SRC_NPC; return e[k]; }
    return 0;
}
static void order_look(OskQuestSys *qs, struct FightOrder *f, u32 target) {
    const u32 was = f->pkg;
    f->quest = 0, f->src = 0;
    u32 alias = 0;
    f->pkg = order_pick(qs, f->ref, &f->quest, &f->src, &alias);
    const int kind = f->o.kind;
    f->o.kind = OSK_QFO_NONE, f->o.package = f->pkg;
    const OskRecPkai *p = f->pkg ? pkai_of(qs, f->pkg) : NULL;
    if (was != f->pkg) f->o.pursues = 0;
    if (!p) { if (was) f->o.back = 0; return; }
    f->o.local_post = f->src == AI_SRC_NPC && !p->quest &&
        !(p->flags & (OSK_PKAI_F_QUEST | OSK_PKAI_F_HAS_FRAGMENTS)) && p->leaves.count == 1;
    const OskRecPkaiLeaf *l = leaves_of(qs, p);
    AiActor a = {0}; /* (it need not be one the quests look after) */
    a.ref = f->ref, a.pkg = f->pkg, a.quest = f->quest;
    const OskRecPkaiLeaf *hold = NULL;
    for (u32 i = 0; i < p->leaves.count && !hold; i++) {
        if (!leaf_runnable(qs, &a, &l[i])) continue;
        if (l[i].proc == OSK_AIPROC_HOLD_POSITION) hold = &l[i];
        else if (l[i].proc != OSK_AIPROC_TRAVEL) break; /* (Hold Position with Travel: goes there first, as it does anyway) */
    }
    if (!hold) f->o.kind = OSK_QFO_INSTEAD;
    else {
        const OskRecPkaiInput *in = inputs_of(qs, p) + hold->input_first;
        for (u32 i = 0; i < hold->input_count; i++) {
            Spot at;
            u32 r;
            f32 rad;
            if (in[i].role || in[i].kind != OSK_AIIN_LOCATION || !input_spot(qs, &a, &in[i], &at, &r, &rad)) continue;
            if (!r && in[i].sub != OSK_PLOC_IN_CELL && in[i].sub != OSK_PLOC_NEAR_EDITOR) memcpy(at.pos, f->here, sizeof at.pos);
            if (!r || r != target || kind != OSK_QFO_HOLDS || was != f->pkg) memcpy(f->o.pos, at.pos, sizeof f->o.pos); /* (not after the one it fights) */
            f->o.radius = rad > HOLD_LEAST ? rad : HOLD_LEAST;
            f->o.kind = OSK_QFO_HOLDS;
            /* Only the winning combat alias matters. Keep the package, centre,
             * radius and quest state intact when the player leaves the fight. */
            if (f->src == AI_SRC_ALIAS && !r && in[i].sub == OSK_PLOC_NEAR_CURRENT) {
                u32 slot;
                if (osk_q_alias_filled_index(qs, f->quest, alias, &slot)) {
                    const OskRecList one = {slot, 1};
                    const OskRecQuestAlias *role = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, one, 16);
                    if (osk_boss_melee_post(role, osk_rec_dobj(OSK_DOBJ_LOCREFTYPE_BOSS), p, hold, &in[i]) &&
                        !osk_quest_actor_in_scene(qs, f->ref) && !osk_quest_actor_restrained(qs, f->ref))
                        f->o.local_post = OSK_POST_BOSS_MELEE;
                }
            }
            break;
        }
    }
    if (was != f->pkg) {
        AiActor *t = ai_find(qs, f->ref);
        f->o.back = 0;
        if (t) t->eval_t = 0.f; /* its packages are looked at now */
        if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE in its fight %08X does %08X: %s %.0f about (%.0f %.0f %.0f)", (unsigned)f->ref, (unsigned)f->pkg,
                                                f->o.kind == OSK_QFO_HOLDS ? "holds" : f->o.kind ? "instead" : "nothing", (double)f->o.radius, (double)f->o.pos[0], (double)f->o.pos[1], (double)f->o.pos[2]);
    }
}
OskQuestFightOrder *osk_quest_fight_order(OskQuestSys *qs, u32 ref, u32 target) {
    if (!qs || !ref || !qs->t.pkai || (!qs->t.npec && !qs->t.qaec)) return NULL;
    if (s_orders_qs != qs) memset(s_orders, 0, sizeof s_orders), s_orders_qs = qs;
    struct FightOrder *f = order_of(qs, ref);
    if (!f) {
        Spot at;
        if (!(f = order_of(qs, 0)) || !ref_spot(qs, ref, &at)) return NULL;
        memset(f, 0, sizeof *f);
        f->ref = ref;
        memcpy(f->here, at.pos, sizeof f->here);
    }
    f->kept_t = ORDER_KEPT_S;
    if (f->look_t <= 0.f) f->look_t = ORDER_LOOKS_S, order_look(qs, f, target);
    if (f->o.kind != OSK_QFO_INSTEAD) return f->o.kind ? &f->o : NULL;
    const AiActor *a = ai_find(qs, ref); /* (until somebody walks it there it fights on) */
    return a && a->pkg == f->pkg && a->kind != OSK_QAI_DIR_NONE ? &f->o : NULL;
}
static void orders_step(OskQuestSys *qs, f32 dt) {
    if (s_orders_qs != qs) return;
    for (u32 i = 0; i < ORDERS_MAX; i++) {
        struct FightOrder *f = &s_orders[i];
        if (!f->ref) continue;
        f->look_t -= dt;
        if ((f->kept_t -= dt) > 0.f) continue;
        AiActor *a = f->o.kind == OSK_QFO_INSTEAD ? ai_find(qs, f->ref) : NULL;
        f->ref = 0;
        if (a) a->eval_t = 0.f;
    }
}
static int order_runs(const OskQuestSys *qs, u32 ref, u32 pkg) {
    const struct FightOrder *f = order_of(qs, ref);
    return f && ref && f->o.kind == OSK_QFO_INSTEAD && f->pkg == pkg;
}
/* pick, before everything else: what takes its fight's place. */
static u32 order_package(const OskQuestSys *qs, u32 ref, u32 *quest, u8 *src) {
    const struct FightOrder *f = order_of(qs, ref);
    if (!ref || !f || f->o.kind != OSK_QFO_INSTEAD) return 0;
    *quest = f->quest, *src = f->src;
    return f->pkg;
}
