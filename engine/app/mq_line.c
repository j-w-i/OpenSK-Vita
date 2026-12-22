#include "app/mq_line.h"
#include "dialogue/dialogue.h"
#include "osk/records.h"
#include "osk/records_ai.h"
#include "osk/records_dialogue.h"
#include "osk/records_quest.h"
#include "osk/script.h"
#include "quest/quest_internal.h"
#include "script/script_vm.h"
#include <string.h>

enum { LINES = 512, PEOPLE = 16 };
static struct { u32 quest, n; struct { u32 info, topic; } l[LINES]; } L; /* the lines of the quest asked for last */
static struct { u32 quest, n; struct { u32 row; s32 stage; } v[LINES]; } V; /* ... and the volumes that know it */

static u32 row_count(const void *t) { return t ? ((const OskRecTableHeader *)t)->count : 0; }
static u32 row_key(const void *t, u32 i) { return ((const u32 *)((const u8 *)t + ((const OskRecTableHeader *)t)->keys_offset))[i]; }
static const void *row_at(const void *t, u32 i, u32 size) { return (const u8 *)t + ((const OskRecTableHeader *)t)->rows_offset + (size_t)i * size; }

static int script_knows(const void *bind, const OskScrBindForm *f, u32 quest) {
    const OskScrBindAttach *a = (const OskScrBindAttach *)((const u8 *)bind + f->attach_off);
    for (u32 i = 0; i < f->attach_count; i++) {
        const OskScrBindProp *p = (const OskScrBindProp *)((const u8 *)bind + a[i].prop_off);
        for (u32 k = 0; k < a[i].prop_count; k++)
            if (p[k].value.type == OSK_SCR_T_OBJECT && p[k].value.v.u == quest) return 1;
    }
    return 0;
}
static void collect(OskQuestSys *qs, u32 quest) {
    const OskQuestTables *t = osk_quest_tables(qs);
    const void *bind = osk_quest_bindings(qs);
    L.quest = quest, L.n = 0;
    for (u32 i = 0; bind && t->info && i < row_count(t->dial); i++) {
        const OskRecDial *d = (const OskRecDial *)row_at(t->dial, i, sizeof *d);
        const u32 *in = osk_rec_list(t->dial, d->infos, 1);
        for (u32 k = 0; k < d->infos.count && L.n < LINES; k++) {
            const OskScrBindForm *f = osk_script_bindings_find(bind, in[k]);
            if (f && (d->quest == quest || script_knows(bind, f, quest))) L.l[L.n].info = in[k], L.l[L.n++].topic = row_key(t->dial, i);
        }
    }
}

static u32 people(OskQuestSys *qs, u32 quest, const OskRecInfo *in, const OskRecCond *c, u32 *out, u32 cap) {
    const OskQuestTables *t = osk_quest_tables(qs);
    u32 n = 0, base[8], nb = 0;
    if (in->speaker) base[nb++] = in->speaker;
    for (u32 i = 0; i < in->cond.count; i++) {
        if (c[i].run_on != OSK_COND_RUN_SUBJECT || (c[i].flags & (OSK_COND_F_SWAP | OSK_COND_F_USE_GLOBAL)) || c[i].op != OSK_COND_EQ || c[i].value.f != 1.f) continue;
        if (c[i].func == OSK_CF_GET_IS_ID && nb < 8) base[nb++] = c[i].param1;
        if (c[i].func == OSK_CF_GET_IS_ALIAS_REF && n < cap) {
            const u32 r = osk_quest_alias_ref(qs, quest, c[i].param1);
            if (r && r != 0x14u) out[n++] = r;
        }
    }
    for (u32 i = 0; nb && i < row_count(t->refl) && n < cap; i++) {
        const OskRecRefLoc *l = (const OskRecRefLoc *)row_at(t->refl, i, sizeof *l);
        if (!(l->flags & OSK_REFL_ACTOR)) continue;
        for (u32 k = 0; k < nb; k++) if (l->base == base[k]) { out[n++] = row_key(t->refl, i); break; }
    }
    return n;
}

/* The first group of conditions that fails for him (its last one); 0: all hold. `only`: no other group fails. */
static const OskRecCond *failing(OskQuestSys *qs, OskRecCondRef r, const OskCondCtx *ctx, int *only) {
    const OskRecCond *c = r.count ? osk_quest_cond_at(qs, r.first) : NULL, *bad = NULL;
    *only = 1;
    for (u32 i = 0, from = 0; c && i < r.count; i++) {
        if ((c[i].flags & OSK_COND_F_OR) && i + 1 < r.count) continue;
        if (!osk_quest_cond_eval_list(qs, c + from, i + 1 - from, ctx)) {
            if (bad) { *only = 0; return bad; }
            bad = c + i;
        }
        from = i + 1;
    }
    return bad;
}
static void why(OskQuestSys *qs, const OskRecCond *c, int only, OskMqGiver *g) {
    g->func = c->func, g->p1 = c->param1, g->p2 = c->param2, g->run_on = c->run_on, g->op = c->op;
    g->want = (c->flags & OSK_COND_F_USE_GLOBAL) ? osk_quest_global(qs, c->value.glob) : c->value.f;
    const u32 on = c->run_on == OSK_COND_RUN_SUBJECT ? ((c->flags & OSK_COND_F_SWAP) ? 0x14u : g->ref)
                 : c->run_on == OSK_COND_RUN_TARGET ? 0x14u : c->run_on == OSK_COND_RUN_REFERENCE ? c->reference : 0u;
    g->value = on ? osk_q_cond_value(qs, c->func, on, c->param1, c->param2) : -1.f;
    if (only && !(c->flags & OSK_COND_F_USE_ALIASES) && c->func == OSK_CF_GET_ITEM_COUNT && on == 0x14u && (c->op == OSK_COND_GE || c->op == OSK_COND_GT || c->op == OSK_COND_EQ) && g->want >= 0.f)
        g->item = c->param1, g->count = (s32)g->want + (c->op == OSK_COND_GT) - (s32)g->value;
    if (g->count <= 0) g->item = 0;
}

static u32 s_asleep;
u32 osk_mq_givers_left(void) { return s_asleep; }
u32 osk_mq_givers(OskQuestSys *qs, u32 quest, int (*skip)(void *user, u32 ref), void *user, OskMqGiver *out, u32 cap) {
    if (!qs || !quest || !cap) return 0;
    const OskQuestTables *t = osk_quest_tables(qs);
    if (L.quest != quest) collect(qs, quest);
    u32 n = 0, ready = 0;
    s_asleep = 0;
    for (u32 i = 0; i < L.n; i++) {
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(t->dial, L.l[i].topic);
        const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(t->info, L.l[i].info);
        if (!d || !in || osk_quest_info_said(qs, L.l[i].info)) continue;
        u32 who[PEOPLE];
        const u32 np = people(qs, d->quest, in, in->cond.count ? osk_quest_cond_at(qs, in->cond.first) : NULL, who, PEOPLE);
        for (u32 p = 0; p < np; p++) {
            const int out_of_talk = skip && skip(user, who[p]); /* (what holds the next line is worth knowing all the same) */
            if (osk_quest_ref_dead(qs, who[p]) || osk_quest_ref_disabled(qs, who[p]) > 0) continue;
            OskMqGiver g;
            memset(&g, 0, sizeof g);
            g.ref = who[p], g.info = L.l[i].info, g.topic = L.l[i].topic;
            /* a line a talk can begin with, or one behind such a line of the same quest */
            const int start = (d->branch_flags & OSK_DIAL_BRANCH_START) && (d->branch_flags & 1u);
            if (start && osk_dialogue_pick_info(g.topic, g.ref) == g.info) g.ready = 1;
            else if (d->quest == quest) {
                const u32 top = osk_dialogue_quest_topic(g.ref, quest);
                if (top) g.ready = 1, g.topic = top;
            }
            if (g.ready && out_of_talk) { s_asleep++; continue; }
            if (!g.ready) {
                const OskCondCtx ctx = {d->quest, g.ref, 0x14u, NULL, g.ref, 1, 0, NULL};
                const OskRecQcnd *qc = t->qcnd ? (const OskRecQcnd *)osk_rec_find(t->qcnd, d->quest) : NULL;
                int only = 1, qonly = 1;
                const OskRecCond *qbad = qc ? failing(qs, qc->dialogue, &ctx, &qonly) : NULL, *bad = failing(qs, in->cond, &ctx, &only);
                if (!osk_quest_is_running(qs, d->quest)) g.func = 0xFFFFu, g.p1 = d->quest; /* its quest does not run */
                else if (qbad) why(qs, qbad, 0, &g);
                else if (bad) why(qs, bad, only, &g);
                else if (!start) g.func = 0xFFFEu; /* it follows on another line, and none leads there */
            }
            u32 at = g.ready ? ready : n, k = 0;
            while (k < n && !(out[k].ref == g.ref && (out[k].ready ? g.ready : !g.ready && out[k].func == g.func && out[k].p1 == g.p1))) k++;
            if (k < n) continue;
            if (n == cap && at >= cap) continue;
            if (n == cap) n--;
            memmove(out + at + 1, out + at, (n - at) * sizeof *out);
            out[at] = g, n++, ready += (u32)g.ready;
        }
    }
    return n;
}

static s32 script_stage(OskQuestSys *qs, const OskScrBindForm *f, u32 quest) { /* the stage its script sets, -1 not of the quest */
    const void *bind = osk_quest_bindings(qs);
    const OskScrBindAttach *a = (const OskScrBindAttach *)((const u8 *)bind + f->attach_off);
    if (!script_knows(bind, f, quest)) return -1;
    const u32 n_stage = osk_script_name(osk_quest_vm(qs), "stage");
    for (u32 i = 0; i < f->attach_count; i++) {
        const OskScrBindProp *p = (const OskScrBindProp *)((const u8 *)bind + a[i].prop_off);
        for (u32 k = 0; k < a[i].prop_count; k++) if (p[k].name == n_stage && p[k].value.type == OSK_SCR_T_INT) return p[k].value.v.i;
    }
    return 0;
}
static int seen(const u32 *been, u32 n, u32 ref) {
    for (u32 i = 0; i < n; i++) if (been[i] == ref) return 1;
    return 0;
}
int osk_mq_lead(OskQuestSys *qs, u32 quest, const u32 *been, u32 nbeen, OskMqLead *out) {
    const OskQuestTables *t = osk_quest_tables(qs);
    const void *bind = osk_quest_bindings(qs);
    s32 best = 0x7FFFFFFF;
    memset(out, 0, sizeof *out);
    if (V.quest != quest) {
        V.quest = quest, V.n = 0;
        for (u32 i = 0; bind && i < row_count(t->trig) && V.n < LINES; i++) {
            const OskScrBindForm *f = osk_script_bindings_find(bind, row_key(t->trig, i));
            const s32 st = f ? script_stage(qs, f, quest) : -1;
            if (st >= 0) V.v[V.n].row = i, V.v[V.n++].stage = st;
        }
    }
    for (u32 i = 0; i < V.n; i++) {
        const u32 ref = row_key(t->trig, V.v[i].row);
        const s32 st = V.v[i].stage;
        if (st >= best || seen(been, nbeen, ref) || osk_quest_ref_disabled(qs, ref) > 0 || (st > 0 && osk_quest_stage_done(qs, quest, (u32)st))) continue;
        const OskRecTrig *g = (const OskRecTrig *)row_at(t->trig, V.v[i].row, sizeof *g);
        best = st, out->ref = ref, out->volume = 1, out->world = g->cell ? 0 : g->world, out->cell = g->cell;
        memcpy(out->pos, g->pos, 12);
    }
    if (out->ref) return 1;
    const OskRecQust *q = (const OskRecQust *)osk_rec_find(t->qust, quest);
    const OskRecQuestAlias *a = q ? (const OskRecQuestAlias *)osk_rec_list(t->qust, q->aliases, 16) : NULL;
    for (u32 i = 0; a && i < q->aliases.count; i++) {
        if (a[i].kind == OSK_QALIAS_LOC) continue;
        const u32 ref = osk_quest_is_running(qs, quest) ? osk_quest_alias_ref(qs, quest, a[i].id) : a[i].resolved;
        if (!ref || ref == 0x14u || seen(been, nbeen, ref) || osk_quest_ref_disabled(qs, ref) > 0) continue;
        if (!osk_quest_ref_position(qs, ref, out->pos, &out->world, &out->cell)) continue;
        out->ref = ref;
        return 1;
    }
    return 0;
}
