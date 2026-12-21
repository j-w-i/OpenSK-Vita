/* Papyrus natives backed by the quest runtime (CENSUS.md priority 1 + presentation no-ops). Owner: Q1.
 * Receivers: quests are (quest form, 0); aliases are (quest form, alias id + 1); everything else is a form id. */
#include "game/stats.h"
#include "game/rec_lookup.h"
#include "core/fidelity.h"
#include "quest/quest_internal.h"

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#include <osk/actor_values.h>

const char *osk_q_objective_set(OskQuestSys *qs, u32 quest, u32 objective, u32 bit, int on);

#define QS(u) ((OskQuestSys *)(u))

static s32 ai(const OskScriptCall *c, u32 i, s32 def) {
    if (i >= c->argc) return def;
    OskScriptValue v = c->args[i];
    return v.type == OSK_SCR_T_FLOAT ? (s32)v.v.f : v.v.i;
}
static f32 af(const OskScriptCall *c, u32 i, f32 def) {
    if (i >= c->argc) return def;
    OskScriptValue v = c->args[i];
    return v.type == OSK_SCR_T_FLOAT ? v.v.f : (f32)v.v.i;
}
static int ab(const OskScriptCall *c, u32 i, int def) { return i < c->argc ? c->args[i].v.i != 0 : def; }
static u32 aform(const OskScriptCall *c, u32 i) {
    return i < c->argc && c->args[i].type == OSK_SCR_T_OBJECT ? c->args[i].v.u : 0;
}
static u16 aalias(const OskScriptCall *c, u32 i) {
    return i < c->argc && c->args[i].type == OSK_SCR_T_OBJECT ? c->args[i].aux : 0;
}
static u32 self_form(const OskScriptCall *c) { return c->self.type == OSK_SCR_T_OBJECT ? c->self.v.u : 0; }
static int ret_b(OskScriptCall *c, int b) { c->ret = osk_script_bool(b); return OSK_SCRIPT_DONE; }
static int ret_i(OskScriptCall *c, s32 i) { c->ret = osk_script_int(i); return OSK_SCRIPT_DONE; }
static int ret_f(OskScriptCall *c, f32 f) { c->ret = osk_script_float(f); return OSK_SCRIPT_DONE; }
static int ret_o(OskScriptCall *c, u32 f) { c->ret = osk_script_obj(f, 0); return OSK_SCRIPT_DONE; }
static int done(OskScriptCall *c) { (void)c; return OSK_SCRIPT_DONE; }

/* An argument that is an alias object resolves to its filled reference. */
static u32 aref(OskQuestSys *qs, const OskScriptCall *c, u32 i) {
    u32 f = aform(c, i);
    u16 al = aalias(c, i);
    return al ? osk_quest_alias_ref(qs, f, (u32)(al - 1)) : f;
}
static u32 sref(OskQuestSys *qs, const OskScriptCall *c) {
    u32 f = self_form(c);
    return c->self.aux ? osk_quest_alias_ref(qs, f, (u32)(c->self.aux - 1)) : f;
}

/* ---------------------------------------------------------------- FormList (T-QUEST3) */
/* Static entries come from the 'FLST' table; AddForm entries are kept in the value store (saved with the quest
 * state): (list, 0) count, (list, i + 1) i-th added form, (list, form) membership. Papyrus order: GetAt indexes the
 * static entries first, then the added ones. */
static u32 fl_added(OskQuestSys *qs, u32 list) { const u32 *k = osk_q_kv(qs, KV_FLSTIDX, list, 0, 0); return k ? *k : 0; }
static int fl_has(OskScriptCall *c, void *u) { return ret_b(c, osk_q_form_in_list(QS(u), self_form(c), aform(c, 0))); }
static int fl_size(OskScriptCall *c, void *u) {
    u32 n = 0;
    osk_q_flst_entries(QS(u), self_form(c), &n);
    u32 added = fl_added(QS(u), self_form(c)), live = 0;
    for (u32 i = 0; i < added; i++) {
        const u32 *f = osk_q_kv(QS(u), KV_FLSTIDX, self_form(c), i + 1, 0);
        live += f && *f;
    }
    return ret_i(c, (s32)(n + live));
}
static u32 fl_at(OskQuestSys *qs, u32 list, s32 idx) {
    u32 n = 0;
    const u32 *e = osk_q_flst_entries(qs, list, &n);
    if (idx < 0) return 0;
    if ((u32)idx < n) return e[idx];
    idx -= (s32)n;
    u32 added = fl_added(qs, list);
    for (u32 i = 0; i < added; i++) {
        const u32 *f = osk_q_kv(qs, KV_FLSTIDX, list, i + 1, 0);
        if (f && *f && idx-- == 0) return *f;
    }
    return 0;
}
static int fl_get_at(OskScriptCall *c, void *u) { return ret_o(c, fl_at(QS(u), self_form(c), ai(c, 0, 0))); }
static int fl_find(OskScriptCall *c, void *u) {
    u32 f = aform(c, 0);
    for (s32 i = 0; f && i < 4096; i++) {
        u32 at = fl_at(QS(u), self_form(c), i);
        if (!at) break;
        if (at == f) return ret_i(c, i);
    }
    return ret_i(c, -1);
}
static int fl_add(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 list = self_form(c), f = aform(c, 0);
    if (!list || !f || osk_q_form_in_list(qs, list, f)) return done(c);
    u32 *cnt = osk_q_kv(qs, KV_FLSTIDX, list, 0, 1);
    u32 *slot = cnt ? osk_q_kv(qs, KV_FLSTIDX, list, *cnt + 1, 1) : NULL;
    u32 *has = slot ? osk_q_kv(qs, KV_FLSTHAS, list, f, 1) : NULL;
    if (!has) return done(c);
    *slot = f;
    (*cnt)++;
    *has = 1;
    return done(c);
}
static int fl_remove(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 list = self_form(c), f = aform(c, 0), added = fl_added(qs, list);
    u32 *has = osk_q_kv(qs, KV_FLSTHAS, list, f, 0);
    if (has) *has = 0;
    for (u32 i = 0; i < added; i++) {
        u32 *s = osk_q_kv(qs, KV_FLSTIDX, list, i + 1, 0);
        if (s && *s == f) *s = 0;
    }
    return done(c);
}
static int fl_revert(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 list = self_form(c), added = fl_added(qs, list);
    for (u32 i = 0; i < added; i++) {
        u32 *s = osk_q_kv(qs, KV_FLSTIDX, list, i + 1, 0);
        if (!s || !*s) continue;
        u32 *has = osk_q_kv(qs, KV_FLSTHAS, list, *s, 0);
        if (has) *has = 0;
        *s = 0;
    }
    u32 *cnt = osk_q_kv(qs, KV_FLSTIDX, list, 0, 0);
    if (cnt) *cnt = 0;
    return done(c);
}

/* ---------------------------------------------------------------- Quest */
static int q_set_stage(OskScriptCall *c, void *u) {
    if (getenv("OSK_QUEST_TRACE")) { /* T-QUEST4: who sets the stage */
        const char *cn = "";
        u32 f = osk_script_instance_form(c->vm, c->caller, &cn);
        OSK_LOGI("TRACE Quest.SetStage %s %d by %s on %08X", osk_quest_edid(QS(u), self_form(c)), (int)ai(c, 0, 0), cn, (unsigned)f);
    }
    return ret_b(c, osk_quest_set_stage(QS(u), self_form(c), (u32)ai(c, 0, 0)));
}
static int q_get_stage(OskScriptCall *c, void *u) { return ret_i(c, osk_quest_get_stage(QS(u), self_form(c))); }
static int q_stage_done(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_stage_done(QS(u), self_form(c), (u32)ai(c, 0, 0))); }
/* Quest.Start() waits for the quest to start up (aliases filled): with start slices it is latent (T-QSPIKE). */
static int q_start(OskScriptCall *c, void *u) {
    int r = osk_q_start_script(QS(u), self_form(c), c->stack);
    return r < 0 ? OSK_SCRIPT_LATENT : ret_b(c, r);
}
static int q_stop(OskScriptCall *c, void *u) {
    if (getenv("OSK_QUEST_TRACE")) {
        const char *cn = "";
        u32 f = osk_script_instance_form(c->vm, c->caller, &cn);
        OSK_LOGI("TRACE Quest.Stop on %s by %s on %08X", osk_quest_edid(QS(u), self_form(c)), cn, (unsigned)f);
    }
    osk_quest_stop(QS(u), self_form(c));
    return done(c);
}
static int q_is_running(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_is_running(QS(u), self_form(c))); }
static int q_is_stopped(OskScriptCall *c, void *u) { return ret_b(c, !osk_quest_is_running(QS(u), self_form(c))); }
/* its aliases are still being filled (a start spread over frames); it stopped and its last fragments still have the aliases */
static int q_phase(OskScriptCall *c, OskQuestSys *qs, u32 flag) {
    const int qi = osk_q_index(qs, self_form(c));
    return ret_b(c, qi >= 0 && (qs->qstate[qi].flags & flag));
}
static int q_is_starting(OskScriptCall *c, void *u) { return q_phase(c, QS(u), QS_STARTING); }
static int q_is_stopping(OskScriptCall *c, void *u) { return q_phase(c, QS(u), QS_CLEARING); }
static int q_is_completed(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_is_completed(QS(u), self_form(c))); }
static int q_is_active(OskScriptCall *c, void *u) {
    int qi = osk_q_index(QS(u), self_form(c));
    return ret_b(c, qi >= 0 && (QS(u)->qstate[qi].flags & QS_ACTIVE));
}
static int q_set_active(OskScriptCall *c, void *u) {
    int qi = osk_q_index(QS(u), self_form(c));
    if (qi >= 0) {
        QS(u)->journal_gen++;
        if (ab(c, 0, 1)) QS(u)->qstate[qi].flags |= QS_ACTIVE;
        else QS(u)->qstate[qi].flags &= (u16)~QS_ACTIVE;
    }
    return done(c);
}
static int q_complete(OskScriptCall *c, void *u) {
    int qi = osk_q_index(QS(u), self_form(c));
    if (qi >= 0) QS(u)->qstate[qi].flags = (u16)((QS(u)->qstate[qi].flags | QS_COMPLETED | QS_TOUCHED) & ~QS_ACTIVE), QS(u)->journal_gen++;
    return done(c);
}
static int q_obj_displayed(OskScriptCall *c, void *u) {
    osk_q_objective_set(QS(u), self_form(c), (u32)ai(c, 0, 0), OSK_QOBJ_DISPLAYED, ab(c, 1, 1));
    return done(c);
}
static int q_obj_completed(OskScriptCall *c, void *u) {
    osk_q_objective_set(QS(u), self_form(c), (u32)ai(c, 0, 0), OSK_QOBJ_COMPLETED, ab(c, 1, 1));
    return done(c);
}
static int q_obj_failed(OskScriptCall *c, void *u) {
    osk_q_objective_set(QS(u), self_form(c), (u32)ai(c, 0, 0), OSK_QOBJ_FAILED, ab(c, 1, 1));
    return done(c);
}
static int q_is_obj(OskScriptCall *c, u32 bit, void *u) {
    int s = osk_quest_objective_state(QS(u), self_form(c), (u32)ai(c, 0, 0));
    return ret_b(c, s > 0 && (s & (int)bit));
}
static int q_is_obj_displayed(OskScriptCall *c, void *u) { return q_is_obj(c, OSK_QOBJ_DISPLAYED, u); }
static int q_is_obj_completed(OskScriptCall *c, void *u) { return q_is_obj(c, OSK_QOBJ_COMPLETED, u); }
static int q_is_obj_failed(OskScriptCall *c, void *u) { return q_is_obj(c, OSK_QOBJ_FAILED, u); }
static int q_all_objectives(OskScriptCall *c, void *u, u32 bit) {
    OskQuestSys *qs = QS(u);
    int qi = osk_q_index(qs, self_form(c));
    if (qi < 0) return done(c);
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
    for (u32 i = 0; i < q->objectives.count; i++)
        if (qs->obj_state[q->objectives.first + i] & OSK_QOBJ_DISPLAYED) osk_q_objective_set(qs, self_form(c), o[i].index, bit, 1);
    return done(c);
}
static int q_complete_all(OskScriptCall *c, void *u) { return q_all_objectives(c, u, OSK_QOBJ_COMPLETED); }
static int q_fail_all(OskScriptCall *c, void *u) { return q_all_objectives(c, u, OSK_QOBJ_FAILED); }
static int q_get_alias(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    int qi = osk_q_index(qs, self_form(c));
    if (qi >= 0 && (qs->qstate[qi].flags & QS_STARTING)) osk_q_start_complete(qs, qi); /* T-QSPIKE: filled first */
    c->ret = osk_script_obj(self_form(c), (u16)(ai(c, 0, 0) + 1));
    return OSK_SCRIPT_DONE;
}
static int q_reset(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    int qi = osk_q_index(qs, self_form(c));
    if (qi < 0) return done(c);
    const OskRecQust *q = &qs->qrows[qi];
    osk_quest_stop(qs, self_form(c));
    for (u32 i = 0; i < q->stages.count; i++) qs->stage_done[(q->stages.first + i) >> 3] &= (u8)~(1u << ((q->stages.first + i) & 7));
    memset(&qs->obj_state[q->objectives.first], 0, q->objectives.count);
    qs->journal_gen++;
    qs->qstate[qi].stage = 0;
    qs->qstate[qi].flags &= (u16)~(QS_COMPLETED | QS_FAILED);
    /* the quest's scripts (and its aliases') start over: initial variables, auto state, VMAD property values */
    if (qs->bind && (qs->qstate[qi].flags & QS_ATTACHED)) {
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        osk_script_reinit_object(qs->vm, qs->qkeys[qi], 0);
        for (u32 i = 0; i < q->aliases.count; i++) osk_script_reinit_object(qs->vm, qs->qkeys[qi], (u16)(a[i].id + 1));
        osk_script_reapply_bound(qs->vm, qs->bind, qs->qkeys[qi]);
    }
    const u32 *gl = osk_q_list(qs->t.qust, q->globals, 1);
    for (u32 i = 0; i < q->globals.count; i++) osk_q_kv_remove(qs, KV_INSTGLOB, qs->qkeys[qi], gl[i]);
    return done(c);
}
static int q_priority(OskScriptCall *c, void *u) {
    int qi = osk_q_index(QS(u), self_form(c));
    return ret_i(c, qi >= 0 ? QS(u)->qrows[qi].priority : 0);
}
/* the quest's texts show `glob` as it is now (<Global=...> in objectives); false when the quest does not list it (QTGL) */
static int q_update_instance_global(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 quest = self_form(c), g = aform(c, 0);
    int qi = osk_q_index(qs, quest);
    if (qi < 0 || !g) return ret_b(c, 0);
    const OskRecQust *q = &qs->qrows[qi];
    const u32 *gl = osk_q_list(qs->t.qust, q->globals, 1);
    int listed = 0;
    for (u32 i = 0; i < q->globals.count && !listed; i++) listed = gl[i] == g;
    if (!listed) return ret_b(c, 0);
    f32 v = osk_quest_global(qs, g);
    u32 *k = osk_q_kv(qs, KV_INSTGLOB, quest, g, 1);
    if (k) memcpy(k, &v, 4);
    qs->journal_gen++; /* objective texts change */
    return ret_b(c, 1);
}
/* Q2: scenes and topic infos belong to a quest (SCEN PNAM, INFO -> DIAL QNAM); quests/aliases are their own. */
static int owning_quest(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = self_form(c);
    if (qs->t.scen) { const OskRecScen *s = (const OskRecScen *)osk_rec_find(qs->t.scen, f); if (s) return ret_o(c, s->quest); }
    if (qs->t.info) {
        const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, f);
        const OskRecDial *d = in && qs->t.dial ? (const OskRecDial *)osk_rec_find(qs->t.dial, in->topic) : NULL;
        if (d) return ret_o(c, d->quest);
    }
    if (qs->t.pkai) { /* Package: QNAM (quest_ai.osk PKAI), else active scene/actor quest running this package */
        const OskRecPkai *p = (const OskRecPkai *)osk_rec_find(qs->t.pkai, f);
        if (p) return ret_o(c, p->quest ? p->quest : osk_q_ai_pkg_quest(qs, f));
    }
    return ret_o(c, f);
}

/* ---------------------------------------------------------------- aliases */
static int ra_get_ref(OskScriptCall *c, void *u) { return ret_o(c, sref(QS(u), c)); }
static int ra_force(OskScriptCall *c, void *u) {
    osk_quest_alias_force(QS(u), self_form(c), (u32)(c->self.aux ? c->self.aux - 1 : 0), aref(QS(u), c, 0));
    return done(c);
}
static int ra_clear(OskScriptCall *c, void *u) {
    osk_quest_alias_force(QS(u), self_form(c), (u32)(c->self.aux ? c->self.aux - 1 : 0), 0);
    return done(c);
}

/* ---------------------------------------------------------------- Game / globals / forms */
static int g_player(OskScriptCall *c, void *u) { (void)u; return ret_o(c, OSK_PLAYER_REF); }
static int g_get_form(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = (u32)ai(c, 0, 0);
    int known = f == OSK_PLAYER_REF || osk_q_fdir(qs, f) || osk_q_refl(qs, f) || osk_q_index(qs, f) >= 0 || !qs->t.fdir;
    return ret_o(c, known ? f : 0);
}
static int g_get_form_from_file(OskScriptCall *c, void *u) {
    (void)u;
    const char *file = c->argc > 1 ? osk_script_string_get(c->vm, c->args[1]) : "";
    u32 id = (u32)ai(c, 0, 0) & 0x00FFFFFFu;
    OskQuestSys *qs = QS(u);
    /* load order: the game's own (world fns), else the standard one: Skyrim.esm 00, Update.esm 01, Dawnguard.esm 02,
     * HearthFires.esm 03, Dragonborn.esm 04. A plugin's form is returned only when the tables know it (a plugin that is
     * not loaded gives None, as in the game). */
    s32 idx = qs->wf.plugin_index ? qs->wf.plugin_index(qs->wf.user, file) : -2;
    if (idx == -2) {
        static const char *const order[] = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
        char lc[64];
        u32 n = 0;
        for (; file[n] && n + 1 < sizeof lc; n++) lc[n] = (char)(file[n] >= 'A' && file[n] <= 'Z' ? file[n] + 32 : file[n]);
        lc[n] = 0;
        idx = -1;
        for (u32 i = 0; i < 5; i++) if (!strcmp(lc, order[i])) idx = (s32)i;
    }
    if (idx < 0 || idx > 0xFE) return ret_o(c, 0);
    const u32 form = ((u32)idx << 24) | id;
    if (idx <= 1) return ret_o(c, form);
    return ret_o(c, osk_q_form_type(qs, form) ? form : 0);
}
static int glob_get(OskScriptCall *c, void *u) { return ret_f(c, osk_quest_global(QS(u), self_form(c))); }
static int glob_set(OskScriptCall *c, void *u) { osk_quest_set_global(QS(u), self_form(c), af(c, 0, 0)); return done(c); }
static int g_game_time(OskScriptCall *c, void *u) { return ret_f(c, (f32)QS(u)->game_days); }
static int g_wait_game_time(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    osk_script_set_game_hours(qs->vm, qs->game_days * 24.0);
    return osk_script_call_wait_game(c, af(c, 0, 0.f));
}
static int g_true(OskScriptCall *c, void *u) { (void)u; return ret_b(c, 1); }

/* Keywords of a form (base object tables that carry KWDA). */
static int form_keywords(const OskQuestSys *qs, u32 form, const u32 **out, u32 *n) {
    *n = 0;
    if (osk_q_form_keywords_magic(qs, form, out, n)) return 1; /* T-QUEST6: magic effects and spells */
    u32 t = osk_q_fdir(qs, form);
    if (!t) return 0;
    if (t == OSK_FOURCC('N', 'P', 'C', '_') && qs->t.npc) {
        const OskRecNpc *r = (const OskRecNpc *)osk_rec_find(qs->t.npc, form);
        if (r) { *out = osk_q_list(qs->t.npc, r->keywords, 1); *n = r->keywords.count; return 1; }
    }
    if (t == OSK_FOURCC('L', 'C', 'T', 'N') && qs->t.lctn) {
        const OskRecLctn *r = (const OskRecLctn *)osk_rec_find(qs->t.lctn, form);
        if (r) { *out = osk_q_list(qs->t.lctn, r->keywords, 1); *n = r->keywords.count; return 1; }
    }
    if (t == OSK_FOURCC('M', 'G', 'E', 'F') || t == OSK_FOURCC('S', 'P', 'E', 'L')) return 1; /* no keywords, no base */
    return 0;
}
/* Any form's keywords: its own, its base's, an actor's race keywords (Form.HasKeyword and condition HasKeyword). */
int osk_q_form_has_keyword(OskQuestSys *qs, u32 f, u32 kw) {
    if (!f || !kw) return 0;
    const u32 *k = NULL;
    u32 n = 0;
    if (!form_keywords(qs, f, &k, &n)) {
        u32 base = osk_q_ref_base(qs, f);
        if (base) form_keywords(qs, base, &k, &n);
    }
    for (u32 i = 0; i < n; i++) if (k[i] == kw) return 1;
    if (qs->t.rakw && osk_q_race_has_keyword(qs, f, kw)) return 1;
    if (qs->t.npc) {
        const OskRecNpc *np = (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, f));
        if (!np) np = (const OskRecNpc *)osk_rec_find(qs->t.npc, f);
        if (np && osk_q_npc_has_keyword(qs, np, kw)) return 1;
    }
    const u32 base = osk_q_fdir(qs, f) ? f : osk_q_ref_base(qs, f);
    return osk_q_item_has_keyword(qs, base, kw) > 0; /* weapons, armour, potions, books ... */
}
static int f_has_keyword(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    return ret_b(c, osk_q_form_has_keyword(qs, sref(qs, c), aform(c, 0)));
}

/* ---------------------------------------------------------------- ObjectReference */
static int set_disabled(OskQuestSys *qs, u32 ref, int dis);
void osk_q_set_disabled(OskQuestSys *qs, u32 ref, int dis) { set_disabled(qs, ref, dis); }
void osk_quest_ref_set_disabled(OskQuestSys *qs, u32 ref, int dis) { if (qs && ref) set_disabled(qs, ref, dis); }
void osk_quest_ref_set_lock_level(OskQuestSys *qs, u32 ref, s32 level) {
    RefState *r = qs && ref ? osk_q_ref(qs, ref, 1) : NULL;
    if (r) r->lock_level = level;
}
static int set_disabled(OskQuestSys *qs, u32 ref, int dis) {
    int was = osk_quest_ref_disabled(qs, ref);
    RefState *r = osk_q_ref(qs, ref, 1);
    if (!r) return 0;
    u32 prev = r->flags & (RS_DISABLED_SET | RS_DISABLED);
    r->flags |= RS_DISABLED_SET;
    if (dis) {
        r->flags |= RS_DISABLED;
        osk_q_untether_horse(qs, ref);
    } else r->flags &= ~RS_DISABLED;
    if ((r->flags & (RS_DISABLED_SET | RS_DISABLED)) != prev) osk_q_bump_enable_gen(qs);
    /* T-QUEST6: a ref enabled while its cell is loaded gets its 3D, and with it OnLoad. Scripts attached while the ref
     * was disabled (cell pass, a property touch) only got OnCellLoad, so a Trigger-derived script never set its
     * targetRef (Trigger.OnLoad): MQ106's inn room trigger (0003fb03, enabled by stage 10) ignored the player and
     * stage 20 was never set. Refs not attached yet get OnLoad from their first attach. */
    const int placed_ref = osk_q_refl(qs, ref) != NULL || osk_q_trig_row(qs, ref) >= 0;
    if (!dis && was && !(r->flags & (1u << 31)) && placed_ref && osk_q_ref_loaded(qs, ref)) {
        /* T-QUEST7: not attached yet and already loaded: no cell pass is coming, so attach now (OnInit, OnLoad). The
         * Clear Skies words (MQ204, 000b39c1) are enabled in front of the player and play their shout from OnLoad. */
        osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
        osk_q_ai_on_ref_enabled(qs, ref);
        return 1;
    }
    if (!dis && was && (r->flags & (1u << 31)) && qs->n_onload != OSK_SCR_NONE && placed_ref && osk_q_ref_loaded(qs, ref))
        osk_script_send_event(qs->vm, osk_script_obj(ref, 0), qs->n_onload, NULL, 0);
    if (!dis && was) osk_q_ai_on_ref_enabled(qs, ref);
    return 1;
}
static int r_enable(OskScriptCall *c, void *u) { set_disabled(QS(u), sref(QS(u), c), 0); return done(c); }
static int r_disable(OskScriptCall *c, void *u) { set_disabled(QS(u), sref(QS(u), c), 1); return done(c); }
static int r_is_disabled(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_ref_disabled(QS(u), sref(QS(u), c))); }
static int r_is_enabled(OskScriptCall *c, void *u) { return ret_b(c, !osk_quest_ref_disabled(QS(u), sref(QS(u), c))); }
static int r_is_3d_loaded(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    return ret_b(c, f && !osk_quest_ref_disabled(qs, f) && osk_q_ref_loaded(qs, f));
}
static int r_delete(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    RefState *r = osk_q_ref(qs, sref(qs, c), 1);
    if (r && !(r->flags & RS_DELETED)) {
        r->flags |= RS_DELETED;
        osk_q_bump_enable_gen(qs);
    }
    return done(c);
}
static void move_ref(OskQuestSys *qs, u32 ref, u32 target, const f32 off[3], int match_rot) {
    f32 p[3], rot[3];
    u32 w = 0, cl = 0;
    if (!ref || !osk_q_ref_loc(qs, target, p, rot, &w, &cl)) return;
    for (int i = 0; i < 3; i++) p[i] += off ? off[i] : 0.f;
    if (getenv("OSK_QUEST_TRACE"))
        OSK_LOGI("TRACE moveto %08X -> %08X (%.0f %.0f %.0f) world %08X cell %08X", (unsigned)ref, (unsigned)target, (double)p[0], (double)p[1],
                 (double)p[2], (unsigned)w, (unsigned)cl);
    if (ref == OSK_PLAYER_REF) {
        if (qs->cfg.hooks.player_moved) qs->cfg.hooks.player_moved(qs->cfg.hooks.user, p, match_rot ? rot[2] : 0.f, w, cl);
        memcpy(qs->player_pos, p, 12);
        qs->player_world = w;
        qs->player_cell = cl;
        qs->player_move_pending = 900; /* the game's teleport / load takes frames: keep the target until it lands */
        return;
    }
    const int was_loaded = osk_q_ref_loaded(qs, ref);
    RefState *r = osk_q_ref(qs, ref, 1);
    if (!r) return;
    f32 old_rot[3];
    if (!osk_q_ref_loc(qs, ref, NULL, old_rot, NULL, NULL)) memset(old_rot, 0, 12);
    r->flags |= RS_MOVED;
    memcpy(r->pos, p, 12);
    memcpy(r->rot, match_rot ? rot : old_rot, 12);
    r->world = w;
    r->cell = cl;
    r->flags = RS_PLACE_NEXT(r->flags);
    osk_q_cell_crossed(qs, ref, was_loaded);
}
static int r_move_to(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    f32 off[3] = {af(c, 1, 0), af(c, 2, 0), af(c, 3, 0)};
    move_ref(qs, sref(qs, c), aref(qs, c, 0), off, ab(c, 4, 1));
    return done(c);
}
static int r_move_to_editor(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = sref(qs, c);
    RefState *r = osk_q_ref(qs, ref, 0);
    if (r) {
        const int was_loaded = osk_q_ref_loaded(qs, ref);
        r->flags = RS_PLACE_NEXT(r->flags & ~RS_MOVED); /* (as Reset: the game puts him back) */
        osk_q_cell_crossed(qs, ref, was_loaded);
    }
    return done(c);
}
static int r_place_at_me(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 base = aform(c, 0);
    u32 f = base ? osk_q_place(qs, base, sref(qs, c)) : 0; /* nothing to place: None, as in the game */
    if (f && ab(c, 3, 0)) set_disabled(qs, f, 1);
    return ret_o(c, f);
}
/* T-QUEST6: PlaceActorAtMe(ActorBase, aiLevelMod, EncounterZone): a dynamic actor (the base's scripts attach on first
 * use, OnInit first) */
static int r_place_actor_at_me(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 f = osk_q_place(qs, aform(c, 0), sref(qs, c));
    const s32 mod = ai(c, 1, 4); /* 4 = none */
    u32 *k = f && mod >= 0 && mod < 4 ? osk_q_kv(qs, KV_XSTATE, f, OSK_QX_LEVEL_MOD, 1) : NULL;
    if (k) *k = (u32)mod + 1u;
    return ret_o(c, f);
}
static int r_get_distance(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    f32 a[3], b[3];
    u32 wa = 0, wb = 0, ca = 0, cb = 0;
    if (!osk_q_ref_loc(qs, sref(qs, c), a, NULL, &wa, &ca) || !osk_q_ref_loc(qs, aref(qs, c, 0), b, NULL, &wb, &cb) || wa != wb ||
        ca != cb)
        return ret_f(c, 1e9f);
    f32 dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return ret_f(c, sqrtf(dx * dx + dy * dy + dz * dz));
}
static int r_pos(OskScriptCall *c, void *u, int axis, int rot) {
    OskQuestSys *qs = QS(u);
    f32 p[3] = {0}, r[3] = {0};
    osk_q_ref_loc(qs, sref(qs, c), p, r, NULL, NULL);
    return ret_f(c, rot ? r[axis] * 57.29578f : p[axis]);
}
static int r_pos_x(OskScriptCall *c, void *u) { return r_pos(c, u, 0, 0); }
static int r_pos_y(OskScriptCall *c, void *u) { return r_pos(c, u, 1, 0); }
static int r_pos_z(OskScriptCall *c, void *u) { return r_pos(c, u, 2, 0); }
static int r_ang_x(OskScriptCall *c, void *u) { return r_pos(c, u, 0, 1); }
static int r_ang_y(OskScriptCall *c, void *u) { return r_pos(c, u, 1, 1); }
static int r_ang_z(OskScriptCall *c, void *u) { return r_pos(c, u, 2, 1); }
static int r_set_position(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    RefState *r = osk_q_ref(qs, f, 1);
    if (!r) return done(c);
    if (!(r->flags & RS_MOVED)) osk_q_ref_loc(qs, f, r->pos, r->rot, &r->world, &r->cell);
    r->flags |= RS_MOVED;
    for (int i = 0; i < 3; i++) r->pos[i] = af(c, (u32)i, 0);
    r->flags = RS_PLACE_NEXT(r->flags);
    return done(c);
}
static int r_set_angle(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    RefState *r = osk_q_ref(qs, f, 1);
    if (!r) return done(c);
    if (!(r->flags & RS_MOVED)) osk_q_ref_loc(qs, f, r->pos, r->rot, &r->world, &r->cell);
    r->flags |= RS_MOVED;
    for (int i = 0; i < 3; i++) r->rot[i] = af(c, (u32)i, 0) / 57.29578f;
    return done(c);
}
static int r_linked_ref(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 ref = sref(qs, c);
    u32 kw = aform(c, 0);
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    if (l && l->linked.count) {
        const u32 *e = osk_q_list(qs->t.refl, l->linked, 2);
        for (u32 i = 0; i < l->linked.count; i++) if (e[2 * i] == kw) return ret_o(c, e[2 * i + 1]);
    }
    const OskRecAiRef *a = qs->t.aref ? (const OskRecAiRef *)osk_rec_find(qs->t.aref, ref) : NULL;
    if (a && a->linked.count) {
        const u32 *e = osk_rec_list(qs->t.aref, a->linked, 2);
        for (u32 i = 0; i < a->linked.count; i++) if (e[2 * i] == kw) return ret_o(c, e[2 * i + 1]);
    }
    if (l) c->ret = osk_script_none_unlinked(); /* a placed reference the data gives no such link */
    else ret_o(c, 0);
    return OSK_SCRIPT_DONE;
}
static int r_base_object(OskScriptCall *c, void *u) { return ret_o(c, osk_q_ref_base(QS(u), sref(QS(u), c))); }
/* Outdoors: the exterior CELL there. Its form when that cell is loaded, else a stand-in unique to the world's grid square
 * (0xFE......): ObjectReference.IsNearPlayer compares the guest's GetParentCell with the player's, and with None for
 * every exterior a guest in Solitude was "near" a player outside High Hrothgar (MQ302 never moved the council in). */
static int r_parent_cell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 cl = 0, w = 0;
    f32 p[3] = {0, 0, 0};
    if (!osk_q_ref_loc(qs, sref(qs, c), p, NULL, &w, &cl)) return ret_o(c, 0);
    if (cl || !w) return ret_o(c, cl);
    const u32 real = qs->wf.exterior_cell ? qs->wf.exterior_cell(qs->wf.user, w, p) : 0;
    if (real) return ret_o(c, real);
    const s32 gx = (s32)floorf(p[0] / 4096.f), gy = (s32)floorf(p[1] / 4096.f);
    return ret_o(c, 0xFE000000u | ((w * 2654435761u >> 24) << 16) | ((u32)(gx & 0xFF) << 8) | (u32)(gy & 0xFF));
}
/* T-QUEST2: the player's location is the one the game reports (set_player_location / CLOC); NPCs: where they are
 * (osk_q_ref_location: wf.location of their cell), else their editor location (XLCN) */
static u32 ref_location(OskQuestSys *qs, u32 ref) { return osk_q_ref_location(qs, ref); }
int osk_q_loc_within(const OskQuestSys *qs, u32 loc, u32 anc) {
    for (int d = 0; loc && d < 16; d++) {
        if (loc == anc) return 1;
        const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
        if (!l) break;
        loc = l->parent;
    }
    return 0;
}
static int r_current_location(OskScriptCall *c, void *u) { return ret_o(c, ref_location(QS(u), sref(QS(u), c))); }
/* where the reference was placed: its persistent location (XLCN), else the location of its editor cell / position */
static int r_editor_location(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = sref(qs, c);
    if (!osk_q_refl(qs, ref)) return ret_o(c, ref == OSK_PLAYER_REF ? 0 : ref_location(qs, ref));
    return ret_o(c, osk_q_editor_location(qs, ref));
}
static int r_is_in_location(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 anc = aform(c, 0);
    return ret_b(c, anc && osk_q_loc_within(qs, ref_location(qs, sref(qs, c)), anc));
}
static int r_flag_set(OskScriptCall *c, void *u, u32 flag, int on) {
    RefState *r = osk_q_ref(QS(u), sref(QS(u), c), 1);
    if (r) { if (on) r->flags |= flag; else r->flags &= ~flag; }
    return done(c);
}
static int r_block_activation(OskScriptCall *c, void *u) {
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE BlockActivation %08x %d", (unsigned)sref(QS(u), c), ab(c, 0, 1));
    return r_flag_set(c, u, RS_BLOCK_ACT, ab(c, 0, 1));
}
static int r_is_activation_blocked(OskScriptCall *c, void *u) {
    RefState *r = osk_q_ref(QS(u), sref(QS(u), c), 0);
    return ret_b(c, r && (r->flags & RS_BLOCK_ACT));
}
static int r_lock(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = sref(qs, c);
    const int was = osk_q_ref_is_locked(qs, ref), now = ab(c, 0, 1);
    osk_quest_ref_set_locked(qs, ref, now);
    if (!was != !now) osk_quest_ref_lock_changed(qs, ref);
    return done(c);
}
static int r_is_locked(OskScriptCall *c, void *u) {
    return ret_b(c, osk_q_ref_is_locked(QS(u), sref(QS(u), c)));
}
static int r_set_lock_level(OskScriptCall *c, void *u) {
    RefState *r = osk_q_ref(QS(u), sref(QS(u), c), 1);
    if (r) r->lock_level = ai(c, 0, 0);
    return done(c);
}
/* ObjectReference / Cell .SetActorOwner, SetFactionOwner: rented rooms, bought houses */
static int set_owner(OskScriptCall *c, void *u) {
    u32 *k = osk_q_kv(QS(u), KV_OWNER, sref(QS(u), c), 0, 1);
    if (k) *k = aform(c, 0);
    return done(c);
}
static int r_get_lock_level(OskScriptCall *c, void *u) {
    RefState *r = osk_q_ref(QS(u), sref(QS(u), c), 0);
    return ret_i(c, r ? r->lock_level : 0);
}
static int r_set_open(OskScriptCall *c, void *u) {
    osk_quest_door_set_open(QS(u), sref(QS(u), c), ab(c, 0, 1));
    return done(c);
}
static int r_open_state(OskScriptCall *c, void *u) { /* OSK_QDOOR_* */
    return ret_i(c, osk_quest_door_state(QS(u), sref(QS(u), c)));
}
static int r_activate(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    RefState *r = osk_q_ref(qs, f, 0);
    int blocked = r && (r->flags & RS_BLOCK_ACT);
    /* T-QUEST5: Activate(akActivator, abDefaultProcessingOnly = true) runs the default processing only, without
     * OnActivate. Sending it re-entered DefaultNoFollowDoorScript (OnActivate on a blocked door -> Activate(player,
     * true) -> OnActivate ...): 306M activations, the whole VM budget every frame (DA16) */
    if (qs->n_onactivate != OSK_SCR_NONE && !ab(c, 1, 0)) {
        OskScriptValue who = osk_script_obj(aref(qs, c, 0), 0);
        osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, f, 0);
        if (who.v.u == f) osk_script_send_event_handled(qs->vm, osk_script_obj(f, 0), qs->n_onactivate, &who, 1); /* itself */
        else osk_script_send_event(qs->vm, osk_script_obj(f, 0), qs->n_onactivate, &who, 1);
        osk_q_alias_event(qs, f, qs->n_onactivate, &who, 1); /* the scripts of aliases holding it hear it too */
    }
    if (f && ab(c, 1, 0) && qs->cb.default_activate) qs->cb.default_activate(qs->cb.user, f, aref(qs, c, 0));
    if (f && (!blocked || ab(c, 1, 0))) {
        osk_q_activate_children(qs, f); /* T-QUEST7 */
        osk_q_door_swing(qs, f);
    }
    return ret_b(c, !blocked || ab(c, 1, 0));
}
/* inventory: the app's real inventories for the refs it handles (I1: the player), else count deltas per (container, item) */
/* Inventory event filters: OnItemAdded / OnItemRemoved of a script object (a reference, an alias, an effect on somebody)
 * come for every item as long as it has none, then for those only. Rows (form, osk_q_invfilt_key(alias, filter)) = alias + 1;
 * (form, key of filter 0) = how many it has. */
static int inv_filter_add(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 obj = self_form(c), f = aform(c, 0), al = c->self.aux;
    u32 *k = obj && f ? osk_q_kv(qs, KV_INVFILT, obj, osk_q_invfilt_key(al, f), 1) : NULL;
    if (!k || *k) return done(c);
    *k = al + 1u;
    k = osk_q_kv(qs, KV_INVFILT, obj, osk_q_invfilt_key(al, 0), 1);
    if (k) (*k)++;
    if (qs->t.flst && !qs->invfilt_flst_dirty && !qs->invfilt_flst_full && osk_rec_find(qs->t.flst, f)) {
        u32 j = 0;
        while (j < qs->invfilt_flst_n && qs->invfilt_flst[j] != f) j++;
        if (j == qs->invfilt_flst_n) {
            if (qs->invfilt_flst_n < OSK_ARRAY_COUNT(qs->invfilt_flst)) qs->invfilt_flst[qs->invfilt_flst_n++] = f;
            else qs->invfilt_flst_full = 1;
        }
    }
    return done(c);
}
static int inv_filter_remove(OskScriptCall *c, void *u) {
    const u32 obj = self_form(c), f = aform(c, 0), al = c->self.aux;
    u32 *k = obj && f ? osk_q_kv(QS(u), KV_INVFILT, obj, osk_q_invfilt_key(al, f), 0) : NULL;
    if (!k || !*k) return done(c);
    *k = 0;
    k = osk_q_kv(QS(u), KV_INVFILT, obj, osk_q_invfilt_key(al, 0), 0);
    if (k && *k) (*k)--;
    return done(c);
}
static int inv_filter_clear(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 obj = self_form(c), al = c->self.aux, mark = osk_q_invfilt_key(al, 0);
    for (u32 i = 0; obj && i < qs->kv_cap; i++) {
        u32 f = 0;
        if (qs->kv[i].kind && osk_q_kv_slot_ab(&qs->kv[i], KV_INVFILT, obj, &f) && (f == mark || qs->kv[i].val == al + 1u)) qs->kv[i].val = 0;
    }
    qs->invfilt_flst_dirty = 1;
    return done(c);
}
static int r_add_item(OskScriptCall *c, void *u) {
    s32 n = ai(c, 1, 1);
    if (n > 0 && sref(QS(u), c) && aform(c, 0)) osk_q_item_move(QS(u), aform(c, 0), n, 0, sref(QS(u), c)); /* T-QUEST8: OnContainerChanged, OnItemAdded */
    return done(c);
}
static int r_remove_item(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 self = sref(qs, c), item = aform(c, 0);
    s32 n = ai(c, 1, 1), have = osk_q_item_count(qs, self, item);
    const u32 other_c = c->argc > 3 && c->args[3].type == OSK_SCR_T_OBJECT ? c->args[3].v.u : 0;
    u32 ln = 0;
    const u32 *e = osk_q_flst_entries(qs, item, &ln); /* a form list: each of its items */
    for (u32 i = 0; e && i < ln; i++) {
        const s32 has = osk_q_item_count(qs, self, e[i]), m = n < has ? n : has;
        if (m > 0 && other_c) osk_q_item_move(qs, e[i], m, self, other_c);
        else if (m > 0) osk_q_item_add(qs, self, e[i], -m);
    }
    if (e) return done(c);
    if (n > have && qs->itf.count && qs->itf.count(qs->itf.user, self, item) >= 0) n = have; /* real inventories never go negative */
    if (other_c && n > 0) osk_q_item_move(qs, item, n, self, other_c); /* akOtherContainer */
    else if (n > 0) {
        const int obj = osk_q_is_objref(qs, item);
        osk_q_item_add(qs, self, item, -n);
        if (self == OSK_PLAYER_REF && item) osk_quest_story_item_removed(qs, self, obj ? item : 0, 0, obj ? osk_q_ref_base(qs, item) : item, 0); /* 'REMP' */
    }
    return done(c);
}
/* T-INTROVIS: MQ101 strips the player (RemoveAllItems) and dresses them in the prisoner rags (EquipItem). */
static int a_equip_item(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 self = sref(qs, c), item = aform(c, 0);
    if (getenv("OSK_QG_TRACE")) OSK_LOGI("native EquipItem %08x on %08x", (unsigned)item, (unsigned)self);
    if (item && qs->itf.equip && !qs->itf.equip(qs->itf.user, self, item, 1) && osk_q_item_count(qs, self, item) <= 0)
        osk_q_item_add(qs, self, item, 1); /* not handled (NPC): at least the quest-side inventory has it */
    u32 *k = item && self ? osk_q_kv(qs, KV_EQUIP, self, item, 1) : NULL;
    if (k) *k = 1u;
    return done(c);
}
static int a_unequip_item(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 item = aform(c, 0);
    if (item && qs->itf.equip) qs->itf.equip(qs->itf.user, sref(qs, c), item, 0);
    u32 *k = item ? osk_q_kv(qs, KV_EQUIP, sref(qs, c), item, 0) : NULL;
    if (k) *k = 0;
    return done(c);
}
/* T-CHARS3: head tracking (the actor module turns the NPC's head / neck). */
static int a_set_look_at(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 t = aref(qs, c, 0);
    if (qs->wf.look_at && t) qs->wf.look_at(qs->wf.user, sref(qs, c), t, 1);
    return done(c);
}
static int a_clear_look_at(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    if (qs->wf.look_at) qs->wf.look_at(qs->wf.user, sref(qs, c), 0, 0);
    return done(c);
}
static int a_set_head_tracking(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    if (qs->wf.look_at) qs->wf.look_at(qs->wf.user, sref(qs, c), 0, ab(c, 0, 1) ? 3 : 2);
    return done(c);
}
static int r_remove_all_items(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 to = c->argc > 0 && c->args[0].type == OSK_SCR_T_OBJECT ? c->args[0].v.u : 0; /* akTransferTo */
    if (getenv("OSK_QG_TRACE")) OSK_LOGI("native RemoveAllItems %08x -> %08x", (unsigned)sref(qs, c), (unsigned)to);
    const u32 self = sref(qs, c);
    if (!self || (qs->itf.remove_all && qs->itf.remove_all(qs->itf.user, self, to, ab(c, 2, 0)))) return done(c);
    /* not the game's inventory (an NPC, a container): the quest-side items move (or go), with their events */
    u32 items[64];
    s32 counts[64];
    const u32 n = osk_quest_held_items(qs, self, items, counts, 64);
    for (u32 i = 0; i < n; i++) {
        if (counts[i] <= 0) continue;
        if (to) osk_q_item_move(qs, items[i], counts[i], self, to);
        else osk_q_item_add(qs, self, items[i], -counts[i]);
    }
    /* object references inside (quest items only with abRemoveQuestItems) */
    for (u32 i = 0; i < qs->kv_cap; i++) {
        u32 r;
        if (!qs->kv[i].kind || qs->kv[i].val != self || !osk_q_kv_slot_a0(&qs->kv[i], KV_INCONT, &r)) continue;
        if (!ab(c, 2, 0) && osk_q_ref_is_quest_item(qs, r)) continue;
        if (to) osk_q_ref_set_container(qs, r, to);
        else osk_q_ref_set_container(qs, r, 0);
    }
    return done(c);
}
static int r_item_count(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 item = aform(c, 0), n = 0;
    const u32 *e = osk_q_flst_entries(qs, item, &n); /* T-QUEST3: GetItemCount(FormList) sums its items */
    if (e) {
        s32 sum = 0;
        for (u32 i = 0; i < n; i++) sum += osk_q_item_count(qs, sref(qs, c), e[i]);
        return ret_i(c, sum);
    }
    return ret_i(c, osk_q_item_count(qs, sref(qs, c), item));
}

/* ---------------------------------------------------------------- Actor */
/* T-SKILLS: actor values by index (osk/actor_values.h). The store is keyed by the hash of the canonical name, so
 * "Archery" / "Marksman" and the CTDA index of either reach the same value; names the table does not know keep their
 * own hash (av = -1). Values the game owns (player skills, level) go through qs->avf first. */
static u32 av_hash(int av, const char *name) {
    return osk_rec_edid_hash(av >= 0 && av < OSK_AV_NAMED_COUNT ? osk_av_names[av] : (name ? name : ""));
}
static const char *av_name_arg(OskScriptCall *c) { return c->argc ? osk_script_string_get(c->vm, c->args[0]) : ""; }

int osk_q_av_record_default(const OskRecNpc *n, int av, f32 *out) {
    *out = 0.f;
    switch (av) {
    case OSK_AV_IDX_HEALTH: *out = n ? (f32)n->health + 50.f : 100.f; return 1;
    case OSK_AV_IDX_MAGICKA: *out = n ? (f32)n->magicka + 50.f : 100.f; return 1;
    case OSK_AV_IDX_STAMINA: *out = n ? (f32)n->stamina + 50.f : 100.f; return 1;
    default: break;
    }
    if (!n) return 0;
    if (av >= OSK_AV_AGGRESSION && av <= OSK_AV_MOOD) { *out = (f32)n->ai[av]; return 1; }
    if (osk_av_is_skill(av)) { *out = (f32)n->skill_values[av - OSK_AV_FIRST_SKILL]; return 1; }
    return 0;
}

void osk_q_av_of_record(OskQuestSys *qs, u32 actor, int av, f32 *out) {
    const OskQuestActorStats *s = actor == OSK_PLAYER_REF ? NULL : osk_q_stats(qs, actor);
    if (s && osk_q_stats_av(s, av, out)) return;
    osk_q_av_record_default(osk_q_actor_npc_part(qs, actor, av >= OSK_AV_AGGRESSION && av <= OSK_AV_MOOD ? OSK_TPL_AI_DATA : OSK_TPL_STATS), av, out);
}
#define av_of_record osk_q_av_of_record
static f32 av_get(OskQuestSys *qs, u32 actor, int av, const char *name, int base) {
    f32 f;
    if (av == OSK_Q_AV_WARD && osk_quest_ward_up(qs, actor)) return 40.f; /* T-QUEST8: WardPower */
    if (qs->avf.get && qs->avf.get(qs->avf.user, actor, av, base, &f)) return f;
    u32 *v = base ? osk_q_kv(qs, KV_AVBASE, actor, av_hash(av, name), 0) : NULL;
    if (v) { memcpy(&f, v, 4); return f; }
    v = base ? NULL : osk_q_kv(qs, KV_AV, actor, av_hash(av, name), 0);
    if (v) { memcpy(&f, v, 4); return f; }
    if (!base) { /* no current value stored: the base (SetActorValue, else the record) */
        v = osk_q_kv(qs, KV_AVBASE, actor, av_hash(av, name), 0);
        if (v) { memcpy(&f, v, 4); return f; }
    }
    /* T-QUEST5: AI values come from the "use AI data" template, stats and skills from "use stats" */
    av_of_record(qs, actor, av, &f);
    return f;
}
f32 osk_q_av_get(OskQuestSys *qs, u32 actor, int av) { return av_get(qs, actor, av, NULL, 0); }
static int av_has_bar(int av) { return av >= OSK_AV_IDX_HEALTH && av <= OSK_AV_IDX_STAMINA; }
static void av_set(OskQuestSys *qs, u32 actor, int av, const char *name, int op, f32 f) {
    if (qs->avf.set && qs->avf.set(qs->avf.user, actor, av, op, f)) {
        /* the game has an NPC's live numbers only while it is about: the maximum a script gave it is kept here */
        if (av_has_bar(av) && op != OSK_QAV_MOD && actor != OSK_PLAYER_REF && qs->avf.get && qs->avf.get(qs->avf.user, actor, av, 1, &f)) {
            u32 *b = osk_q_kv(qs, KV_AVBASE, actor, av_hash(av, name), 1), *v = osk_q_kv(qs, KV_AV, actor, av_hash(av, name), 0);
            if (b) memcpy(b, &f, 4);
            if (v) memcpy(v, &f, 4);
        }
        return;
    }
    if (op == OSK_QAV_MOD_MAX) { /* the maximum and what is left of it move together */
        f += av_get(qs, actor, av, name, 1);
        op = OSK_QAV_SET;
    }
    if (op == OSK_QAV_SET) { /* SetActorValue sets the base: the current value moves with it (damage / buffs stay) */
        f32 old_base = av_get(qs, actor, av, name, 1), cur = av_get(qs, actor, av, name, 0);
        u32 *b = osk_q_kv(qs, KV_AVBASE, actor, av_hash(av, name), 1);
        if (b) memcpy(b, &f, 4);
        f = cur + (f - old_base);
    } else if (op == OSK_QAV_MOD) f += av_get(qs, actor, av, name, 0);
    u32 *v = osk_q_kv(qs, KV_AV, actor, av_hash(av, name), 1);
    if (v) memcpy(v, &f, 4);
}
/* RestoreActorValue: heals damage only, never above the base / maximum */
static void av_restore(OskQuestSys *qs, u32 actor, int av, const char *name, f32 amount) {
    if (amount <= 0.f || !actor) return;
    f32 cur = av_get(qs, actor, av, name, 0), base = av_get(qs, actor, av, name, 1);
    f32 room = base - cur;
    if (room <= 0.f) return;
    av_set(qs, actor, av, name, OSK_QAV_MOD, amount < room ? amount : room);
}
/* ForceActorValue: the current value becomes `value` through the modifier; the base stays */
static void av_force(OskQuestSys *qs, u32 actor, int av, const char *name, f32 value) {
    if (!actor) return;
    f32 cur = av_get(qs, actor, av, name, 0);
    if (av_has_bar(av)) { av_set(qs, actor, av, name, OSK_QAV_MOD_MAX, value - cur); return; }
    if (qs->avf.set && qs->avf.set(qs->avf.user, actor, av, OSK_QAV_MOD, value - cur)) return;
    u32 *v = osk_q_kv(qs, KV_AV, actor, av_hash(av, name), 1);
    if (v) memcpy(v, &value, 4);
}

void osk_q_av_mod(OskQuestSys *qs, u32 actor, int av, f32 by) { if (actor) av_set(qs, actor, av, NULL, OSK_QAV_MOD, by); }

void osk_quest_actor_value_take(OskQuestSys *qs, u32 actor, int av, f32 *base, f32 *damage) {
    *damage = 0.f;
    if (!qs || !actor || !av_has_bar(av)) return;
    const u32 h = av_hash(av, NULL);
    const u32 *b = osk_q_kv(qs, KV_AVBASE, actor, h, 0);
    f32 full, is;
    if (b) memcpy(base, b, 4);
    if (b) full = *base;
    else av_of_record(qs, actor, av, &full);
    u32 *v = osk_q_kv(qs, KV_AV, actor, h, 0);
    if (!v) return;
    memcpy(&is, v, 4);
    *damage = full - is;
    memcpy(v, &full, 4);
}

int osk_quest_actor_value(OskQuestSys *qs, u32 actor, int av, int base, f32 *out) {
    *out = 0.f;
    if (!qs || !actor) return 0;
    if (qs->avf.get && qs->avf.get(qs->avf.user, actor, av, base, out)) return 1;
    if (av < 0 || av >= OSK_AV_NAMED_COUNT) return 0;
    u32 h = av_hash(av, NULL);
    u32 *v = base ? osk_q_kv(qs, KV_AVBASE, actor, h, 0) : osk_q_kv(qs, KV_AV, actor, h, 0);
    if (!v && !base) v = osk_q_kv(qs, KV_AVBASE, actor, h, 0);
    if (v) { memcpy(out, v, 4); return 1; }
    av_of_record(qs, actor, av, out);
    return 1; /* named and not stored: the engine default (0 unless the record says otherwise) */
}

static int a_get_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    return ret_f(c, av_get(QS(u), sref(QS(u), c), osk_av_index(nm), nm, 0));
}
static int a_get_base_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    return ret_f(c, av_get(QS(u), sref(QS(u), c), osk_av_index(nm), nm, 1));
}
static int a_set_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    av_set(QS(u), sref(QS(u), c), osk_av_index(nm), nm, OSK_QAV_SET, af(c, 1, 0));
    return done(c);
}
static int a_mod_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    av_set(QS(u), sref(QS(u), c), osk_av_index(nm), nm, av_has_bar(osk_av_index(nm)) ? OSK_QAV_MOD_MAX : OSK_QAV_MOD, af(c, 1, 0));
    return done(c);
}
static int a_restore_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    av_restore(QS(u), sref(QS(u), c), osk_av_index(nm), nm, af(c, 1, 0));
    return done(c);
}
static int a_force_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    av_force(QS(u), sref(QS(u), c), osk_av_index(nm), nm, af(c, 1, 0));
    return done(c);
}
static int a_damage_av(OskScriptCall *c, void *u) {
    const char *nm = av_name_arg(c);
    av_set(QS(u), sref(QS(u), c), osk_av_index(nm), nm, OSK_QAV_MOD, -af(c, 1, 0));
    return done(c);
}
static int a_get_level(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    return ret_i(c, osk_q_actor_level(qs, sref(qs, c)));
}
s32 osk_q_actor_level(OskQuestSys *qs, u32 a) {
    s32 l = qs->avf.level ? qs->avf.level(qs->avf.user, a) : -1;
    const OskQuestActorStats *s = l < 0 && a != OSK_PLAYER_REF ? osk_q_stats(qs, a) : NULL;
    if (s) return s->level;
    if (l < 0) {
        u32 b = osk_q_ref_base(qs, a);
        const OskRecNpc *n = b && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, b) : NULL;
        l = n && n->level > 0 && !(n->acbs_flags & 0x80u) ? n->level : 1;
    }
    return l;
}
static int a_bribe_amount(OskScriptCall *c, void *u) { return ret_i(c, osk_q_bribe_amount(QS(u), sref(QS(u), c))); }

/* T-QUEST8: perks by script (no perk tree yet: what AddPerk gave) */
int osk_q_has_perk(OskQuestSys *qs, u32 actor, u32 perk) {
    const u32 *v = actor && perk ? osk_q_kv(qs, KV_PERK, actor, perk, 0) : NULL;
    if (v) return *v != 0;
    const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, actor)) : NULL;
    const u32 *p = n ? osk_rec_list(qs->t.npc, n->perks, 2) : NULL;
    for (u32 i = 0; n && i < n->perks.count; i++) if (p[2 * i] == perk) return 1;
    return 0;
}
int osk_quest_player_perk(OskQuestSys *qs, u32 perk, int give) {
    u32 *v = qs && perk && give ? osk_q_kv(qs, KV_PERK, OSK_PLAYER_REF, perk, 1) : NULL;
    if (v) *v = give > 0, qs->perk_rev++;
    if (v && give > 0) osk_q_perk_quests(qs, perk);
    return qs && osk_q_has_perk(qs, OSK_PLAYER_REF, perk);
}
u32 osk_quest_player_perks(const OskQuestSys *qs, u32 *out, u32 cap) {
    u32 n = 0, b;
    if (!qs) return 0;
    const OskRecNpc *pc = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, OSK_PLAYER_REF)) : NULL;
    const u32 *p = pc ? osk_rec_list(qs->t.npc, pc->perks, 2) : NULL;
    for (u32 i = 0; p && i < pc->perks.count; i++) /* what the player starts with, unless a script took it away */
        if (osk_q_has_perk((OskQuestSys *)qs, OSK_PLAYER_REF, p[2 * i]) && n < cap) out[n++] = p[2 * i];
    for (u32 i = 0; i < qs->kv_cap; i++) {
        if (!osk_q_kv_slot_ab(&qs->kv[i], KV_PERK, OSK_PLAYER_REF, &b) || !b || !qs->kv[i].val) continue;
        u32 k = 0;
        while (k < n && out[k] != b) k++;
        if (k == n && n < cap) out[n++] = b;
    }
    return n;
}
u32 osk_quest_perk_rev(const OskQuestSys *qs) { return qs ? qs->perk_rev : 0; }
static int a_perk(OskScriptCall *c, void *u, u32 on) {
    u32 *v = aform(c, 0) ? osk_q_kv(QS(u), KV_PERK, sref(QS(u), c), aform(c, 0), 1) : NULL;
    if (v) *v = on;
    if (v && sref(QS(u), c) == OSK_PLAYER_REF) QS(u)->perk_rev++;
    if (v && on && sref(QS(u), c) == OSK_PLAYER_REF) osk_q_perk_quests(QS(u), aform(c, 0));
    return done(c);
}
static int a_add_perk(OskScriptCall *c, void *u) { return a_perk(c, u, 1); }
static int a_remove_perk(OskScriptCall *c, void *u) { return a_perk(c, u, 0); }
static int a_has_perk(OskScriptCall *c, void *u) { return ret_b(c, osk_q_has_perk(QS(u), sref(QS(u), c), aform(c, 0))); }
/* Game.AdvanceSkill(asSkill, afMagnitude) / IncrementSkill(asSkill) / IncrementSkillBy(asSkill, aiCount): player only */
static int g_advance_skill(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    int av = osk_av_index(av_name_arg(c));
    if (qs->avf.skill && osk_av_is_skill(av)) qs->avf.skill(qs->avf.user, av, OSK_QAV_ADVANCE, af(c, 1, 0));
    return done(c);
}
static int g_increment_skill(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    int av = osk_av_index(av_name_arg(c));
    if (qs->avf.skill && osk_av_is_skill(av)) qs->avf.skill(qs->avf.user, av, OSK_QAV_INCREMENT, 1.f);
    return done(c);
}
static int g_increment_skill_by(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    int av = osk_av_index(av_name_arg(c));
    if (qs->avf.skill && osk_av_is_skill(av)) qs->avf.skill(qs->avf.user, av, OSK_QAV_INCREMENT, (f32)ai(c, 1, 1));
    return done(c);
}
static int a_is_dead(OskScriptCall *c, void *u) { return ret_b(c, osk_q_ref_dead(QS(u), sref(QS(u), c))); }
static int a_kill(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    /* Q3: shared with combat kills (OnDeath on the ref + alias scripts); T-QUEST: + the story manager 'KILL' event */
    osk_quest_actor_killed(qs, f, aref(qs, c, 0));
    return done(c);
}
int osk_quest_ref_resurrect(OskQuestSys *qs, u32 f) {
    if (!qs || f == OSK_PLAYER_REF) return 0;
    RefState *r = f ? osk_q_ref(qs, f, 1) : NULL;
    if (r) {
        r->flags = (r->flags & ~(u32)RS_DEAD) | RS_ALIVE_SET; /* T-QUEST4: also undoes "Starts Dead" */
        /* Sync runtime vitals (Health / Magicka / Stamina) back to base, clear bleedout/combat, re-evaluate AI */
        const int avs[3] = {OSK_AV_IDX_HEALTH, OSK_AV_IDX_MAGICKA, OSK_AV_IDX_STAMINA};
        for (int k = 0; k < 3; k++) {
            f32 cur = 0.f, full = 0.f;
            if (osk_quest_actor_value(qs, f, avs[k], 0, &cur) && osk_quest_actor_value(qs, f, avs[k], 1, &full) && full > cur)
                osk_q_av_mod(qs, f, avs[k], full - cur);
        }
        osk_q_kv_remove(qs, KV_BLEED, f, 0);
        osk_q_combat_over(qs, f);
        osk_quest_ai_evaluate(qs, f);
        osk_q_bump_enable_gen(qs);
    }
    return r != NULL;
}
static int a_resurrect(OskScriptCall *c, void *u) {
    osk_quest_ref_resurrect(QS(u), sref(QS(u), c));
    return done(c);
}
/* T-QUEST7: ActorBase.SetEssential / SetProtected / SetInvulnerable: the app spares those actors (a base a script made
 * mortal can be killed: the quest targets freed right before their fight) */
static int base_flag(OskScriptCall *c, void *u, u32 bit) {
    u32 b = self_form(c), *k = b ? osk_q_kv(QS(u), KV_BASEFLAG, b, 0, 1) : NULL;
    if (k) *k = (*k & ~bit) | (bit * OSK_Q_BF_SET) | (ab(c, 0, 1) ? bit : 0u);
    return done(c);
}
static int ab_set_essential(OskScriptCall *c, void *u) { return base_flag(c, u, OSK_QACT_ESSENTIAL); }
static int ab_set_protected(OskScriptCall *c, void *u) { return base_flag(c, u, OSK_QACT_PROTECTED); }
static int ab_set_invulnerable(OskScriptCall *c, void *u) { return base_flag(c, u, OSK_QACT_INVULNERABLE); }
static int a_is_essential(OskScriptCall *c, void *u) {
    return ret_b(c, (osk_quest_actor_protection(QS(u), sref(QS(u), c)) & OSK_QACT_ESSENTIAL) != 0);
}
static int a_is_bleeding(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_actor_bleeding(QS(u), sref(QS(u), c))); }
static int a_race(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 ref = sref(qs, c);
    const u32 *sr = ref ? osk_q_kv(qs, KV_RACE, ref, 0, 0) : NULL; /* Actor.SetRace */
    if (sr && *sr) return ret_o(c, *sr);
    if (ref == OSK_PLAYER_REF && qs->cfg.player_race) return ret_o(c, qs->cfg.player_race);
    const OskRecNpc *n = osk_q_traits_npc(qs, ref);
    return ret_o(c, n ? n->race : 0);
}
static int ab_race(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 sf = self_form(c);
    if (sf == 7u && qs->cfg.player_race) return ret_o(c, qs->cfg.player_race);
    u32 b = osk_q_npc_part_form(qs, sf, OSK_TPL_TRAITS);
    const OskRecNpc *n = qs->t.npc && b ? (const OskRecNpc *)osk_rec_find(qs->t.npc, b) : NULL;
    return ret_o(c, n ? n->race : 0);
}
static int a_set_teammate(OskScriptCall *c, void *u) {
    u32 *k = osk_q_kv(QS(u), KV_TEAMMATE, sref(QS(u), c), 0, 1);
    if (k) *k = (u32)ab(c, 0, 1);
    return done(c);
}
static int a_is_teammate(OskScriptCall *c, void *u) {
    const u32 *k = osk_q_kv(QS(u), KV_TEAMMATE, sref(QS(u), c), 0, 0);
    return ret_b(c, k && *k);
}
int osk_q_cell_is_interior(const OskQuestSys *qs, u32 cell);
/* an interior is attached while the player is in it; an exterior cell while the player is outside (the loaded grid
 * around them: exterior cell coordinates are not in the tables) */
static int c_is_attached(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 cell = self_form(c);
    if (!cell) return ret_b(c, 0);
    if (qs->player_cell == cell) return ret_b(c, 1);
    return ret_b(c, !qs->player_cell && !osk_q_cell_is_interior(qs, cell));
}
static int a_actor_base(OskScriptCall *c, void *u) { return ret_o(c, osk_q_ref_base(QS(u), sref(QS(u), c))); }
/* faction rank: override store (rank + 1000, 0 = no override; 999 = removed), else NPC_ SNAM */
static int faction_rank(OskQuestSys *qs, u32 actor, u32 faction) {
    u32 *v = osk_q_kv(qs, KV_FACTION, actor, faction, 0);
    if (v && *v) return (s32)*v - 1000;
    if (osk_q_alias_faction(qs, actor, faction)) { /* ALFC applies to actors only (a marker alias has none) */
        const OskRecRefLoc *l = actor == OSK_PLAYER_REF ? NULL : osk_q_refl(qs, actor);
        if (!l || (l->flags & OSK_REFL_ACTOR)) return 0;
    }
    const OskRecNpc *n = osk_q_actor_npc_part(qs, actor, OSK_TPL_FACTIONS); /* T-QUEST5: "use factions" */
    if (n) {
        const u32 *e = osk_q_list(qs->t.npc, n->factions, 2);
        for (u32 i = 0; i < n->factions.count; i++) if (e[2 * i] == faction) return (s32)e[2 * i + 1];
    }
    return -2; /* not a member */
}
int osk_q_faction_rank(OskQuestSys *qs, u32 actor, u32 faction) { return faction_rank(qs, actor, faction); }
int osk_quest_is_guard(const OskQuestSys *qs, u32 actor_ref) {
    return qs && actor_ref && faction_rank((OskQuestSys *)qs, actor_ref, osk_rec_dobj(OSK_DOBJ_GUARD_FACTION)) >= 0;
}
u32 osk_q_npc_part_form(const OskQuestSys *qs, u32 base, u32 tpl_flag) {
    const OskRecNpc *n = base && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
    for (int d = 0; n && d < 8 && n->template_form && (n->template_flags & tpl_flag); d++) {
        const OskRecNpc *t = (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form);
        if (!t) break; /* a levelled list: its entries differ, keep this one */
        base = n->template_form;
        n = t;
    }
    return base;
}
const OskRecNpc *osk_q_npc_part(const OskQuestSys *qs, u32 base, u32 tpl_flag) {
    base = osk_q_npc_part_form(qs, base, tpl_flag);
    return base && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
}
/* The NPC_ with the part, from `form` on. *list = the levelled list the walk ends on (its entries hold the part, not the NPC_
 * before it, whose own data is the editor's filler), 0 when the NPC_ returned holds it. */
static const OskRecNpc *part_walk(const OskQuestSys *qs, u32 form, u32 tpl_flag, u32 *list) {
    const OskRecNpc *n = osk_q_npc_part(qs, form, tpl_flag);
    *list = !n ? form : n->template_form && (n->template_flags & tpl_flag) ? n->template_form : 0;
    return n;
}
static u32 lvl_mix(u32 h) { /* the converter's (actor_records.cpp mix): the same actor gets the same entry */
    h ^= h >> 16, h *= 0x7feb352du, h ^= h >> 15, h *= 0x846ca68bu;
    return h ^ h >> 16;
}
/* An entry of a levelled list that has the part, the same one each time for an actor. The player's level is not asked:
 * the entries of a list differ in their stats, not in whose side they are on. */
static const OskRecNpc *part_from_list(const OskQuestSys *qs, u32 list, u32 actor, u32 tpl_flag) {
    for (u32 d = 0; list && qs->t.lvln && d < 12; d++) {
        const OskRecLvl *l = (const OskRecLvl *)osk_rec_find(qs->t.lvln, list);
        const u32 *e = l && l->entries.count ? (const u32 *)osk_rec_list(qs->t.lvln, l->entries, 3) : NULL;
        if (!e) return NULL;
        const OskRecNpc *n = part_walk(qs, e[3 * (lvl_mix(actor + d * 977u) % l->entries.count) + 1], tpl_flag, &list);
        if (n && !list) return n;
    }
    return NULL;
}
const OskRecNpc *osk_q_actor_npc_part_as(const OskQuestSys *qs, u32 actor, u32 npc, u32 tpl_flag) {
    u32 base = osk_q_ref_base(qs, actor), list, l;
    if (!base && qs->wf.actor_base) base = qs->wf.actor_base(qs->wf.user, actor); /* most placed actors are in no quest table */
    const OskRecNpc *own = part_walk(qs, base ? base : npc, tpl_flag, &list), *n;
    if ((own && !list) || actor == OSK_PLAYER_REF) return own;
    if (qs->people && (l = osk_q_entry(qs, actor, base ? base : npc)) != 0) return osk_q_npc_part(qs, l, tpl_flag);
    if (npc && (n = part_walk(qs, npc, tpl_flag, &l)) && !l) return n;
    if (qs->wf.actor_traits_npc && (n = part_walk(qs, qs->wf.actor_traits_npc(qs->wf.user, actor), tpl_flag, &l)) && !l) return n;
    n = part_from_list(qs, list, actor, tpl_flag);
    return n ? n : own;
}
const OskRecNpc *osk_q_actor_npc_part(const OskQuestSys *qs, u32 actor, u32 tpl_flag) { return osk_q_actor_npc_part_as(qs, actor, 0, tpl_flag); }
static void faction_set(OskQuestSys *qs, u32 actor, u32 faction, s32 rank) {
    u32 *v = osk_q_kv(qs, KV_FACTION, actor, faction, 1);
    if (v) *v = (u32)(rank + 1000);
}
static int a_in_faction(OskScriptCall *c, void *u) { return ret_b(c, faction_rank(QS(u), sref(QS(u), c), aform(c, 0)) >= 0); }
static int a_faction_rank(OskScriptCall *c, void *u) {
    s32 r = faction_rank(QS(u), sref(QS(u), c), aform(c, 0));
    return ret_i(c, r < -1 ? -2 : r);
}
static int a_add_faction(OskScriptCall *c, void *u) {
    if (faction_rank(QS(u), sref(QS(u), c), aform(c, 0)) < 0) faction_set(QS(u), sref(QS(u), c), aform(c, 0), 0);
    return done(c);
}
static int a_remove_faction(OskScriptCall *c, void *u) { faction_set(QS(u), sref(QS(u), c), aform(c, 0), -1); return done(c); }
static int a_set_faction_rank(OskScriptCall *c, void *u) { faction_set(QS(u), sref(QS(u), c), aform(c, 0), ai(c, 1, 0)); return done(c); }
static int a_mod_faction_rank(OskScriptCall *c, void *u) {
    s32 r = faction_rank(QS(u), sref(QS(u), c), aform(c, 0));
    if (r >= 0) faction_set(QS(u), sref(QS(u), c), aform(c, 0), r + ai(c, 1, 0));
    return done(c);
}
static int a_restrained(OskScriptCall *c, void *u) {
    osk_q_set_restrained(QS(u), sref(QS(u), c), ab(c, 0, 1));
    return done(c);
}
static int a_ignore_friend(OskScriptCall *c, void *u) { return r_flag_set(c, u, RS_IGNORE_FRIEND, ab(c, 0, 1)); }
static int a_ghost(OskScriptCall *c, void *u) {
    RefState *r = osk_q_ref(QS(u), sref(QS(u), c), 1);
    if (r) r->flags = (r->flags & ~RS_GHOST) | RS_GHOST_SET | (ab(c, 0, 1) ? RS_GHOST : 0u);
    return done(c);
}
static int r_damage_object(OskScriptCall *c, void *u) {
    osk_quest_damage_object(QS(u), sref(QS(u), c), af(c, 0, 0.f));
    return done(c);
}
static int r_destruction_stage(OskScriptCall *c, void *u) { return ret_i(c, osk_q_destruction_stage(QS(u), sref(QS(u), c))); }
static int r_clear_destruction(OskScriptCall *c, void *u) {
    osk_q_clear_destruction(QS(u), sref(QS(u), c));
    return done(c);
}
static int ab_dead_count(OskScriptCall *c, void *u) { /* ActorBase.GetDeadCount */
    const u32 *k = osk_q_kv(QS(u), KV_ITEM, 0xDEADu, self_form(c), 0);
    return ret_i(c, k ? (s32)*k : 0);
}
static int a_is_ghost(OskScriptCall *c, void *u) {
    return ret_b(c, (osk_quest_actor_protection(QS(u), sref(QS(u), c)) & OSK_QACT_GHOST) != 0);
}
static int a_combat_target(OskScriptCall *c, void *u) {
    const u32 *t = osk_q_kv(QS(u), KV_COMBAT, sref(QS(u), c), 0, 0);
    return ret_o(c, t ? *t : 0);
}
/* StartCombat / StopCombat: the combat target is quest state (the replay bot and the app's combat read it through
 * osk_quest_actor_hostile); OnCombatStateChanged reaches the actor and its alias scripts (MQ101EnemyScript) */
static int a_set_vehicle(OskScriptCall *c, void *u) {
    u32 f = sref(QS(u), c);
    if (f) osk_q_set_vehicle(QS(u), f, aref(QS(u), c, 0));
    return done(c);
}
static int r_tether(OskScriptCall *c, void *u) {
    u32 f = sref(QS(u), c);
    if (f) osk_q_tether(QS(u), f, aref(QS(u), c, 0));
    return done(c);
}
static int r_set_motion_type(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 f = sref(qs, c);
    /* Skyrim ObjectReference motion types: 1 = Dynamic, 4 = Keyframed, 5 = Fixed. */
    if (f) osk_q_set_motion_type(qs, f, ai(c, 0, 4));
    return done(c);
}
static int a_start_combat(OskScriptCall *c, void *u) {
    u32 f = sref(QS(u), c), t = aref(QS(u), c, 0);
    if (f && t) osk_quest_actor_combat_state(QS(u), f, t, 1);
    return done(c);
}
static int a_stop_combat(OskScriptCall *c, void *u) {
    u32 f = sref(QS(u), c);
    const u32 *t = osk_q_kv(QS(u), KV_COMBAT, f, 0, 0);
    if (f && t && *t) osk_quest_actor_combat_state(QS(u), f, 0, 0);
    return done(c);
}
/* T-QUEST8: StopCombatAlarm: nobody fights the actor any more, nor does it fight (MG02's Tolfdir) */
static int a_stop_combat_alarm(OskScriptCall *c, void *u) {
    osk_q_stop_combat_alarm(QS(u), sref(QS(u), c));
    return done(c);
}
/* T-QUEST8: 3 = sitting (player seat/vehicle, cart riders, and NPCs running a Sit/UseIdleMarker package; matches GetSitting) */
static int a_sit_state(OskScriptCall *c, void *u) {
    int sit = 0;
    osk_q_ai_cond_state(QS(u), sref(QS(u), c), NULL, &sit, NULL);
    return ret_i(c, sit);
}
/* T-QUEST8: Register / UnregisterForSleep (OnSleepStart / OnSleepStop: osk_quest_sleep). Kept in the value table, so saved. */
static int n_reg_sleep(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 form = self_form(c), aux = c->self.aux;
    u32 *slot = NULL;
    for (u32 i = 0; form && i < OSK_Q_SLEEP_REG; i++) {
        u32 *f = osk_q_kv(qs, KV_SLEEP, i, 0, 0), *a = osk_q_kv(qs, KV_SLEEP, i, 1, 0);
        if (f && *f == form && a && *a == aux) return done(c); /* registered */
        if (!slot && !(f && *f)) {
            slot = osk_q_kv(qs, KV_SLEEP, i, 0, 1);
            a = osk_q_kv(qs, KV_SLEEP, i, 1, 1);
            if (!slot || !a) return done(c);
            *slot = form; /* a later slot of the same object stays: both removed by unregister */
            *a = aux;
            return done(c);
        }
    }
    return done(c);
}
static int n_unreg_sleep(OskScriptCall *c, void *u) {
    for (u32 i = 0; i < OSK_Q_SLEEP_REG; i++) {
        u32 *f = osk_q_kv(QS(u), KV_SLEEP, i, 0, 0), *a = osk_q_kv(QS(u), KV_SLEEP, i, 1, 0);
        if (f && a && *f == self_form(c) && *a == c->self.aux) *f = 0;
    }
    return done(c);
}
/* T-QUEST8: the player sleeps. OnSleepStart(start, desired end) now, the hours pass, OnSleepStop(interrupted) in the
 * next update (the start handlers run in between). */
f32 osk_quest_sleep(OskQuestSys *qs, f32 hours) {
    if (hours <= 0.f) return 0.f;
    osk_quest_sleep_event(qs, 1, (f32)qs->game_days, (f32)(qs->game_days + hours / 24.0));
    qs->sleep_stop = 2;
    return osk_quest_wait(qs, hours);
}
void osk_quest_sleep_event(OskQuestSys *qs, int start, f32 a0, f32 a1) {
    OskScriptValue v[2] = {osk_script_float(a0), osk_script_float(a1)}, no = osk_script_bool(0);
    const u32 name = osk_script_name(qs->vm, start ? "onsleepstart" : "onsleepstop");
    if (name == OSK_SCR_NONE) return;
    for (u32 i = 0; i < OSK_Q_SLEEP_REG; i++) {
        const u32 *f = osk_q_kv(qs, KV_SLEEP, i, 0, 0), *a = osk_q_kv(qs, KV_SLEEP, i, 1, 0);
        if (!f || !*f || !a) continue;
        osk_script_send_event(qs->vm, osk_script_obj(*f, (u16)*a), name, start ? v : &no, start ? 2 : 1);
    }
}
/* T-QUEST2: IsInCombat / GetCombatState from the combat target above (0 none, 1 in combat) */
static int a_in_combat(OskScriptCall *c, void *u) {
    const u32 *t = osk_q_kv(QS(u), KV_COMBAT, sref(QS(u), c), 0, 0);
    return ret_b(c, t && *t);
}
static int a_combat_state(OskScriptCall *c, void *u) {
    const u32 *t = osk_q_kv(QS(u), KV_COMBAT, sref(QS(u), c), 0, 0);
    return ret_i(c, t && *t ? 1 : 0);
}
/* Actor.HasLOS: use live FOV + collision raycast via wf.has_los when available (fixes MQ101 Stage 190
 * Hadvar failsafe teleport when the player zooms past Hadvar behind walls/corners!). */
static int a_has_los(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 from = sref(qs, c), to = aref(qs, c, 0);
    if (!from || !to) return ret_b(c, 0);
    if (qs->wf.has_los) {
        int r = qs->wf.has_los(qs->wf.user, from, to);
        if (r >= 0) return ret_b(c, r);
    }
    f32 a[3], b[3];
    u32 wa = 0, wb = 0, ca = 0, cb = 0;
    if (!osk_q_ref_loc(qs, from, a, NULL, &wa, &ca) || !osk_q_ref_loc(qs, to, b, NULL, &wb, &cb) || wa != wb ||
        ca != cb)
        return ret_b(c, 0);
    f32 dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    const f32 lim = (from == OSK_PLAYER_REF && osk_q_fdir(qs, osk_q_ref_base(qs, to)) == OSK_FOURCC('N','P','C','_')) ? 1024.f : 4096.f;
    return ret_b(c, dx * dx + dy * dy + dz * dz <= lim * lim);
}

/* Faction reactions: 0 neutral, 1 enemy, 2 ally, 3 friend */
static int fa_set_reaction(OskQuestSys *qs, u32 a, u32 b, u32 r) {
    u32 *v = osk_q_kv(qs, KV_REACTION, a, b, 1);
    if (v) *v = r + 1;
    return 0;
}
static int fa_set_enemy(OskScriptCall *c, void *u) {
    u32 a = self_form(c), b = aform(c, 0);
    fa_set_reaction(QS(u), a, b, ab(c, 1, 0) ? 0 : 1);
    fa_set_reaction(QS(u), b, a, ab(c, 2, 0) ? 0 : 1);
    return done(c);
}
static int fa_set_ally(OskScriptCall *c, void *u) {
    u32 a = self_form(c), b = aform(c, 0);
    fa_set_reaction(QS(u), a, b, ab(c, 1, 0) ? 3 : 2);
    fa_set_reaction(QS(u), b, a, ab(c, 2, 0) ? 3 : 2);
    return done(c);
}
static int fa_get_reaction(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 a = self_form(c), b = aform(c, 0);
    u32 *v = osk_q_kv(qs, KV_REACTION, a, b, 0);
    if (v) return ret_i(c, (s32)*v - 1);
    const OskRecFact *f = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, a) : NULL;
    if (f) {
        const u32 *e = osk_q_list(qs->t.fact, f->relations, 3);
        for (u32 i = 0; i < f->relations.count; i++) if (e[3 * i] == b) return ret_i(c, (s32)e[3 * i + 2]);
    }
    return ret_i(c, 0);
}

/* ---------------------------------------------------------------- Location */
static int loc_get_kwdata(OskScriptCall *c, void *u) {
    u32 *v = osk_q_kv(QS(u), KV_LOCKW, self_form(c), aform(c, 0), 0);
    f32 f = 0;
    if (v) memcpy(&f, v, 4);
    return ret_f(c, f);
}
static int loc_set_kwdata(OskScriptCall *c, void *u) {
    u32 *v = osk_q_kv(QS(u), KV_LOCKW, self_form(c), aform(c, 0), 1);
    f32 f = af(c, 1, 0);
    if (v) memcpy(v, &f, 4);
    return done(c);
}
static int loc_alive_count(OskScriptCall *c, void *u) { return ret_i(c, (s32)osk_q_reftype_count(QS(u), self_form(c), aform(c, 0), 0)); }
static int loc_dead_count(OskScriptCall *c, void *u) { return ret_i(c, (s32)osk_q_reftype_count(QS(u), self_form(c), aform(c, 0), 1)); }
static int loc_is_loaded(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, self_form(c)) : NULL;
    return ret_b(c, qs->cfg.assume_loaded || (l && l->marker && osk_q_ref_loaded(qs, l->marker)));
}
/* T-QUEST8: self.IsChild(other) is "other lies inside self" - ObjectReference.IsInLocation asks akLocation.IsChild(currLoc), CWScript
 * asks HoldLocation.IsChild(EditorLocation). It was the other way round, so IsInLocation was only true for the very same location. */
static int loc_is_child(OskScriptCall *c, void *u) {
    u32 self = self_form(c), other = aform(c, 0);
    return ret_b(c, self && other && other != self && osk_q_loc_within(QS(u), other, self));
}
static int loc_is_cleared(OskScriptCall *c, void *u) { return ret_b(c, osk_q_kv(QS(u), KV_CLEARED, self_form(c), 0, 0) != NULL); }
static int loc_set_cleared(OskScriptCall *c, void *u) {
    u32 loc = self_form(c);
    if (!loc) return done(c);
    if (ab(c, 0, 1)) {
        u32 *k = osk_q_kv(QS(u), KV_CLEARED, loc, 0, 1);
        if (k) *k = 1u;
    } else {
        osk_q_kv_remove(QS(u), KV_CLEARED, loc, 0);
    }
    return done(c);
}

/* ---------------------------------------------------------------- Scene (instant mode) */
static int sc_is_playing(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_scene_playing(QS(u), self_form(c))); }
static int sc_stop(OskScriptCall *c, void *u) { osk_quest_scene_stop(QS(u), self_form(c)); return done(c); }
static int sc_start(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 sc = self_form(c);
    if (!qs->cfg.instant_scenes) { osk_quest_scene_start(qs, sc); return done(c); }
    if (!qs->bind) return done(c);
    qs->st.scenes_instant++;
    osk_script_run_fragment(qs->vm, qs->bind, sc, OSK_SCR_FK_BEGIN, 0);
    const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, sc);
    if (bf) {
        const OskScrBindFrag *fr = (const OskScrBindFrag *)((const u8 *)qs->bind + bf->frag_off);
        for (u32 ph = 0; ph < 64; ph++) {
            int any = 0;
            for (u32 i = 0; i < bf->frag_count; i++) {
                if (fr[i].index != ph) continue;
                if (fr[i].kind == OSK_SCR_FK_PHASE_BEGIN || fr[i].kind == OSK_SCR_FK_PHASE_END) any = 1;
            }
            if (!any) continue;
            osk_script_run_fragment(qs->vm, qs->bind, sc, OSK_SCR_FK_PHASE_BEGIN, (u16)ph);
            osk_script_run_fragment(qs->vm, qs->bind, sc, OSK_SCR_FK_PHASE_END, (u16)ph);
        }
    }
    osk_script_run_fragment(qs->vm, qs->bind, sc, OSK_SCR_FK_END, 0);
    return done(c);
}

/* ---------------------------------------------------------------- story manager (Q2) */
/* Keyword.SendStoryEvent(Location akLoc = None, ObjectReference akRef1 = None, ObjectReference akRef2 = None,
 *                        int aiValue1 = 0, int aiValue2 = 0) */
static u32 story_from_call(OskScriptCall *c, OskQuestSys *qs) {
    OskStoryEvent ev = {OSK_FOURCC('S', 'C', 'P', 'T'), 0, 0, 0, 0, self_form(c), 0, 0};
    ev.loc1 = aform(c, 0);
    ev.ref1 = aref(qs, c, 1);
    ev.ref2 = aref(qs, c, 2);
    ev.value1 = ai(c, 3, 0);
    ev.value2 = ai(c, 4, 0);
    if (ev.keyword == 0x47AE2u) osk_q_service(qs, OSK_QSVC_BRAWL, ev.ref1, (s32)ev.ref2); /* FavorBrawlEvent: FavorDialogueScript.Brawl */
    u32 n = osk_quest_story_event(qs, &ev);
    if (getenv("OSK_QUEST_TRACE")) OSK_LOGI("TRACE story event keyword %08x loc %08x ref %08x: %u quests", (unsigned)ev.keyword, (unsigned)ev.loc1, (unsigned)ev.ref1, (unsigned)n);
    if (n) { /* T-QUEST3: who sent it (radiant controllers start quests at new game: worth seeing in logs) */
        const char *cls = "";
        u32 from = c->caller ? osk_script_instance_form(c->vm, c->caller, &cls) : 0;
        OSK_LOGI("quest: SCPT keyword %08x from %08x %s started %u quests", (unsigned)ev.keyword, (unsigned)from, cls ? cls : "", (unsigned)n);
    }
    return n;
}
static int kw_send_story_event(OskScriptCall *c, void *u) { story_from_call(c, QS(u)); return done(c); }
/* SendStoryEventAndWait is latent in the game: it returns once the started quests are up (aliases filled). */
static int kw_send_story_event_wait(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 def0 = qs->q2.starts_deferred;
    u32 n = story_from_call(c, qs);
    u32 def_added = qs->q2.starts_deferred - def0;
    int sync_ok = n > def_added;
    if (n && osk_q_start_wait_ex(qs, c->stack, sync_ok)) return OSK_SCRIPT_LATENT;
    return ret_b(c, n != 0);
}

/* ---------------------------------------------------------------- presentation (hooks, logged once) */
enum { PK_MESSAGE, PK_FADE, PK_SOUND, PK_MUSIC, PK_IMOD, PK_WEATHER, PK_SHAKE, PK_UI, PK_FX, PK_ANIM, PK_COUNT };
static void present_log(OskQuestSys *qs, int kind, OskScriptCall *c) {
    qs->st.presentation_calls++;
    { /* every presentation call is an event of the trace (rare: scripted moments) */
        char b[96], a[200] = "";
        u32 n = 0;
        for (u32 i = 0; i < c->argc && n < sizeof a - 40; i++) {
            const OskScriptValue *v = &c->args[i];
            n += (u32)(v->type == OSK_SCR_T_OBJECT ? snprintf(a + n, sizeof a - n, " %08x", (unsigned)v->v.u)
                       : v->type == OSK_SCR_T_FLOAT ? snprintf(a + n, sizeof a - n, " %.2f", (double)v->v.f)
                       : v->type == OSK_SCR_T_STRING ? snprintf(a + n, sizeof a - n, " \"%.30s\"", osk_script_string_get(c->vm, *v))
                                                     : snprintf(a + n, sizeof a - n, " %d", (int)v->v.i));
        }
        osk_trace("present", "%08x.%s%s", (unsigned)self_form(c), osk_script_native_label(c->vm, c->native_id, b, sizeof b), a);
    }
    if (qs->logged_present & (1u << kind)) return;
    qs->logged_present |= 1u << kind;
    char b[96];
    OSK_LOGI("quest: presentation native %s (first call of this kind; unhandled ones are in the fidelity ledger)",
             osk_script_native_label(c->vm, c->native_id, b, sizeof b));
}
/* A presentation native without its app hook does nothing: counted in the fidelity ledger (native.nohook). */
static void fid_native(OskScriptCall *c, const char *cat) {
    char b[96];
    osk_fid_note(cat, osk_script_native_label(c->vm, c->native_id, b, sizeof b));
}
#define HOOK(qs, name) ((qs)->cfg.hooks.name ? (qs)->cfg.hooks.name : (fid_native(c, "native.nohook"), (qs)->cfg.hooks.name))
static int p_notification(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MESSAGE, c);
    if (HOOK(qs, message)) HOOK(qs, message)(qs->cfg.hooks.user, 0, c->argc ? osk_script_string_get(c->vm, c->args[0]) : "", 0);
    return done(c);
}
static int p_messagebox(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MESSAGE, c);
    if (HOOK(qs, message)) HOOK(qs, message)(qs->cfg.hooks.user, 0, c->argc ? osk_script_string_get(c->vm, c->args[0]) : "", 2);
    return done(c);
}
static int p_message_show(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MESSAGE, c);
    if (HOOK(qs, message_show)) {
        f32 a[9];
        u32 n = 0;
        for (; n < 9 && n < c->argc; n++) a[n] = af(c, n, 0);
        if (HOOK(qs, message_show)(qs->cfg.hooks.user, self_form(c), a, n, c->stack)) /* a save while it is open: shown again */
            return osk_script_call_latent(c, OSK_QL_MESSAGE, self_form(c), 0, 0.f, OSK_SCRIPT_LATENT_RERUN);
    }
    return ret_i(c, 0); /* first button */
}
void osk_quest_message_done(OskQuestSys *qs, u32 stack, int button) { osk_script_resume(qs->vm, stack, osk_script_int(button)); }
void osk_quest_sound_done(OskQuestSys *qs, u32 stack) { osk_script_resume(qs->vm, stack, osk_script_bool(1)); }
static int p_sound_play_wait(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_SOUND, c);
    c->ret = osk_script_bool(1); /* what a thread saved while it waits gets after the load: the sound is over */
    if (qs->cfg.hooks.sound_wait && qs->cfg.hooks.sound_wait(qs->cfg.hooks.user, self_form(c), aref(qs, c, 0), c->stack))
        return OSK_SCRIPT_LATENT;
    if (HOOK(qs, sound)) HOOK(qs, sound)(qs->cfg.hooks.user, self_form(c), aref(qs, c, 0));
    return ret_b(c, 1);
}
static int p_message_help(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MESSAGE, c);
    const char *ev = c->argc && c->args[0].type == OSK_SCR_T_STRING ? osk_script_string_get(c->vm, c->args[0]) : "";
    if (qs->cfg.hooks.help) qs->cfg.hooks.help(qs->cfg.hooks.user, self_form(c), ev, af(c, 1, 3.f), af(c, 2, 0.f), ai(c, 3, 1));
    else if (HOOK(qs, message)) HOOK(qs, message)(qs->cfg.hooks.user, self_form(c), "", 1);
    return done(c);
}
static int p_message_help_reset(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MESSAGE, c);
    const char *ev = c->argc && c->args[0].type == OSK_SCR_T_STRING ? osk_script_string_get(c->vm, c->args[0]) : "";
    if (HOOK(qs, help)) HOOK(qs, help)(qs->cfg.hooks.user, 0, ev, 0.f, 0.f, -1);
    return done(c);
}
static int p_fade(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_FADE, c);
    /* FadeOutGame(abFadingOut, abBlackFade, afSecsBeforeFade, afFadeDuration): a white fade (abBlackFade false) is
     * drawn black here (the overlay has one colour) */
    if (!ab(c, 1, 1)) OSK_APPROX("fade.white_drawn_black");
    if (HOOK(qs, fade)) HOOK(qs, fade)(qs->cfg.hooks.user, ab(c, 0, 1), af(c, 2, 0.f), af(c, 3, 1.f));
    return done(c);
}
static int p_sound_play(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_SOUND, c);
    const u32 form = self_form(c), ref = aref(qs, c, 0);
    s32 inst = 1;
    if (qs->wf.sound_play) inst = qs->wf.sound_play(qs->wf.user, form, ref);
    else if (HOOK(qs, sound)) HOOK(qs, sound)(qs->cfg.hooks.user, form, ref);
    return ret_i(c, inst);
}
static int p_sound_stop(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_SOUND, c);
    const s32 inst = ai(c, 0, 0);
    if (inst > 0 && qs->wf.sound_stop) qs->wf.sound_stop(qs->wf.user, inst);
    return done(c);
}
static int r_push_actor_away(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_FX, c);
    const u32 src = sref(qs, c), actor = aref(qs, c, 0);
    const f32 force = af(c, 1, 0.f);
    if (actor && force > 0.f && !osk_q_ref_dead(qs, actor)) osk_quest_actor_knocked(qs, actor, OSK_QKNOCK_EXPLODE, 0.f);
    if (actor && qs->wf.push_actor_away) qs->wf.push_actor_away(qs->wf.user, src, actor, force);
    return done(c);
}
u32 osk_quest_actor_outfit(const OskQuestSys *qs, u32 actor, int sleep_outfit) {
    if (!qs || !actor) return 0;
    const u32 *v = osk_q_kv((OskQuestSys *)qs, KV_OUTFIT, actor, sleep_outfit ? 1u : 0u, 0);
    if (!v && actor != OSK_PLAYER_REF) { /* ActorBase.SetOutfit: every actor of that base */
        const u32 b = osk_q_ref_base(qs, actor);
        v = b ? osk_q_kv((OskQuestSys *)qs, KV_OUTFIT, b, sleep_outfit ? 1u : 0u, 0) : NULL;
    }
    return v ? *v : 0;
}
static int a_set_outfit(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 actor = sref(qs, c), outfit = aform(c, 0);
    const int sleep = ab(c, 1, 0);
    if (actor) {
        u32 *v = osk_q_kv(qs, KV_OUTFIT, actor, sleep ? 1u : 0u, 1);
        if (v) *v = outfit;
        if (qs->wf.set_outfit) qs->wf.set_outfit(qs->wf.user, actor, outfit, sleep);
    }
    return done(c);
}
static int p_music_add(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MUSIC, c);
    if (HOOK(qs, music)) HOOK(qs, music)(qs->cfg.hooks.user, self_form(c), 1);
    return done(c);
}
static int p_music_remove(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_MUSIC, c);
    if (HOOK(qs, music)) HOOK(qs, music)(qs->cfg.hooks.user, self_form(c), 0);
    return done(c);
}
static int p_imod(OskScriptCall *c, void *u, int op, u32 other, f32 value) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_IMOD, c);
    if (HOOK(qs, imagespace)) HOOK(qs, imagespace)(qs->cfg.hooks.user, op, self_form(c), other, value);
    return done(c);
}
static int p_imod_apply(OskScriptCall *c, void *u) { return p_imod(c, u, 1, 0, af(c, 0, 1.f)); }
static int p_imod_remove(OskScriptCall *c, void *u) { return p_imod(c, u, 2, 0, 0.f); }
static int p_imod_popto(OskScriptCall *c, void *u) { return p_imod(c, u, 3, aform(c, 0), af(c, 1, 1.f)); }
static int p_imod_xfade(OskScriptCall *c, void *u) { return p_imod(c, u, 4, 0, af(c, 0, 1.f)); }
static int p_imod_xfade_remove(OskScriptCall *c, void *u) { return p_imod(c, u, 5, 0, af(c, 0, 1.f)); }
static int p_weather(OskScriptCall *c, void *u, int mode) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_WEATHER, c);
    if (HOOK(qs, weather)) HOOK(qs, weather)(qs->cfg.hooks.user, self_form(c), mode);
    osk_q_weather_note(qs, c, mode);
    return done(c);
}
static int p_weather_force(OskScriptCall *c, void *u) { return p_weather(c, u, 1); }
static int p_weather_set(OskScriptCall *c, void *u) { return p_weather(c, u, 2); }
static int p_weather_release(OskScriptCall *c, void *u) { return p_weather(c, u, 0); }
static int p_shake(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_SHAKE, c);
    if (HOOK(qs, camera_shake)) HOOK(qs, camera_shake)(qs->cfg.hooks.user, af(c, 1, 0.5f), af(c, 2, 0.f));
    return done(c);
}
static int p_visual(OskScriptCall *c, void *u, f32 seconds) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_FX, c);
    if (HOOK(qs, visual)) HOOK(qs, visual)(qs->cfg.hooks.user, self_form(c), aform(c, 0), seconds);
    return done(c);
}
static int p_visual_play(OskScriptCall *c, void *u) { return p_visual(c, u, af(c, 1, -1.f)); }
static int p_visual_stop(OskScriptCall *c, void *u) { return p_visual(c, u, 0.f); }

static int p_show(OskScriptCall *c, void *u, int what, f32 value) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_UI, c);
    if (HOOK(qs, show))
        HOOK(qs, show)(qs->cfg.hooks.user, what, value, what == OSK_QSHOW_TITLE && c->argc ? osk_script_string_get(c->vm, c->args[0]) : "");
    return done(c);
}
static int p_titles_show(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_TITLES, 1.f); }
static int p_titles_hide(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_TITLES, 0.f); }
static int p_title(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_TITLE, 0.f); }
static int p_cart_hud(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_CART, ab(c, 0, 1) ? 1.f : 0.f); }
static int p_sit_turn(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_SIT_TURN, af(c, 0, 0.f)); }
static int p_fp_geometry(OskScriptCall *c, void *u) { return p_show(c, u, OSK_QSHOW_FP_GEOMETRY, ab(c, 0, 1) ? 1.f : 0.f); }



/* ---------------------------------------------------------------- T-QUEST5: words of power, spells, shouts */
/* Game.TeachWord / UnlockWord / IsWordUnlocked: per-WOOP bits in the value store (saved). The game reads them to
 * decide how many words of a shout the player can use (osk_quest_word_state). */
u32 osk_quest_word_state(OskQuestSys *qs, u32 word) {
    const u32 *v = qs && word ? osk_q_kv(qs, KV_WORD, word, 0, 0) : NULL;
    return v ? *v : 0;
}
void osk_quest_set_word_state(OskQuestSys *qs, u32 word, u32 bits) {
    u32 *v = qs && word ? osk_q_kv(qs, KV_WORD, word, 0, 1) : NULL;
    if (v) *v |= bits;
}
static int g_inc_stat(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const char *name = av_name_arg(c);
    osk_stat_add(name, ai(c, 1, 1));
    if (qs->talking) { /* FavorDialogueScript.Persuade, PerkInvestorQuestScript.GoldTransfer */
        if (!strcmp(name, "Persuasions")) {
            osk_q_service(qs, OSK_QSVC_PERSUADED, qs->talking, 0);
            osk_quest_story_flatter(qs, qs->talking); /* 'FLAT': talked round */
        }
        else if (!strcmp(name, "Stores Invested In")) osk_q_service(qs, OSK_QSVC_INVEST, qs->talking, (s32)osk_quest_global(qs, 0xF7CB2u)); /* InvestAmount */
    }
    return done(c);
}
static int g_query_stat(OskScriptCall *c, void *u) { (void)u; return ret_i(c, osk_stat_get(av_name_arg(c))); }
static int g_teach_word(OskScriptCall *c, void *u) { osk_quest_set_word_state(QS(u), aform(c, 0), OSK_QWORD_LEARNED); return done(c); }
static int g_unlock_word(OskScriptCall *c, void *u) {
    osk_quest_set_word_state(QS(u), aform(c, 0), OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED);
    return done(c);
}
static int g_is_word_unlocked(OskScriptCall *c, void *u) {
    return ret_b(c, (osk_quest_word_state(QS(u), aform(c, 0)) & OSK_QWORD_UNLOCKED) != 0);
}
int osk_quest_has_spell(OskQuestSys *qs, u32 actor, u32 spell) {
    if (!qs || !actor || !spell) return 0;
    const u32 *v = osk_q_kv(qs, KV_SPELL, actor, spell, 0);
    if (v) return *v != 0;
    if (qs->t.npc) { /* T-QUEST8: starting / base spells (player's NPC_ record or actor's NPC_ spell list) */
        const OskRecNpc *n = actor == OSK_PLAYER_REF
            ? (const OskRecNpc *)osk_rec_find(qs->t.npc, 0x7u /* Player */)
            : osk_q_actor_npc_part(qs, actor, OSK_TPL_SPELL_LIST);
        const u32 *sp = n ? osk_rec_list(qs->t.npc, n->spells, 1) : NULL;
        for (u32 i = 0; sp && i < n->spells.count; i++) if (sp[i] == spell) return 1;
    }
    return 0;
}
void osk_quest_add_spell(OskQuestSys *qs, u32 actor, u32 spell, int add) {
    if (!qs || !actor || !spell) return;
    int create = add != 0 || osk_quest_has_spell(qs, actor, spell);
    u32 *v = osk_q_kv(qs, KV_SPELL, actor, spell, create);
    if (v) *v = add ? 1u : 0u;
    if (v && actor == OSK_PLAYER_REF && qs->cfg.hooks.player_spell) qs->cfg.hooks.player_spell(qs->cfg.hooks.user, spell, add);
}
u32 osk_quest_equipped_shout(OskQuestSys *qs, u32 actor) {
    const u32 *v = qs && actor ? osk_q_kv(qs, KV_EQUIP, actor, 0, 0) : NULL;
    return v ? *v : 0;
}
static int a_add_spell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 a = sref(qs, c), sp = aform(c, 0);
    int had = osk_quest_has_spell(qs, a, sp);
    osk_quest_add_spell(qs, a, sp, 1);
    return ret_b(c, sp && !had);
}
static int a_remove_spell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 a = sref(qs, c), sp = aform(c, 0);
    int had = osk_quest_has_spell(qs, a, sp);
    osk_quest_add_spell(qs, a, sp, 0);
    if (had && osk_quest_equipped_shout(qs, a) == sp) { u32 *e = osk_q_kv(qs, KV_EQUIP, a, 0, 0); if (e) *e = 0; }
    return ret_b(c, had);
}
static int a_has_spell(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_has_spell(QS(u), sref(QS(u), c), aform(c, 0))); }
static int a_equip_shout(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    osk_quest_object_equipped(qs, sref(qs, c), aform(c, 0), 0, 1);
    return done(c);
}
static int a_equipped_shout(OskScriptCall *c, void *u) { return ret_o(c, osk_quest_equipped_shout(QS(u), sref(QS(u), c))); }
/* IsEquipped: the voice slot, the game's inventory (T-QUEST8), else what scripts equipped */
static int a_is_equipped(OskScriptCall *c, void *u) {
    u32 f = aform(c, 0);
    return ret_b(c, osk_q_is_equipped(QS(u), sref(QS(u), c), f));
}
/* Spell.Cast(akSource, akTarget): OnSpellCast on the source. Effects on the target need the spell's records (the
 * game applies them through osk_quest_magic_effect_applied). */
static int sp_cast(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    present_log(qs, PK_FX, c);
    u32 src = aref(qs, c, 0);
    if (src) osk_quest_spell_cast(qs, src, self_form(c)), osk_q_spell_lands(qs, src, self_form(c), aref(qs, c, 1));
    return done(c);
}
static int a_av_percentage(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const char *nm = av_name_arg(c);
    u32 a = sref(qs, c);
    int av = osk_av_index(nm);
    f32 cur = av_get(qs, a, av, nm, 0), base = av_get(qs, a, av, nm, 1);
    /* the value store holds current values; the record default is the base */
    if (!qs->avf.get) av_of_record(qs, a, av, &base);
    return ret_f(c, base > 0.f ? cur / base : 1.f);
}
static int a_flying_state(OskScriptCall *c, void *u) { /* the quest AI's flight (dragons): 0 not flying .. 5 perched */
    int fly = 0;
    osk_q_ai_cond_state(QS(u), sref(QS(u), c), NULL, NULL, &fly);
    return ret_i(c, fly);
}
/* An interior cell: placed references name it (exterior placements keep cell 0), or the player is in it. */
int osk_q_cell_is_interior(const OskQuestSys *qs, u32 cell) {
    static struct { u32 cell; u8 in; } memo[8];
    static u32 memo_next;
    if (!cell) return 0;
    if (cell == qs->player_cell) return 1;
    for (u32 i = 0; i < 8; i++) if (memo[i].cell == cell) return memo[i].in;
    int in = 0;
    if (qs->t.refl) {
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        for (u32 i = 0; i < h->count && !in; i++) in = rows[i].cell == cell;
    }
    for (u32 i = 0; i < qs->ref_cap && !in; i++) in = qs->refs[i].form && qs->refs[i].cell == cell;
    memo[memo_next].cell = cell, memo[memo_next].in = (u8)in;
    memo_next = (memo_next + 1) & 7u;
    return in;
}
static int c_is_interior(OskScriptCall *c, void *u) { return ret_b(c, osk_q_cell_is_interior(QS(u), self_form(c))); }
static int r_world_space(OskScriptCall *c, void *u) {
    u32 cl = 0, w = 0;
    osk_q_ref_loc(QS(u), sref(QS(u), c), NULL, NULL, &w, &cl);
    return ret_o(c, cl ? 0 : w);
}
static int r_nth_linked_ref(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 r = sref(qs, c);
    s32 n = ai(c, 0, 1);
    for (s32 i = 0; i < n && r; i++) {
        const OskRecRefLoc *l = osk_q_refl(qs, r);
        u32 next = 0;
        if (l) {
            const u32 *e = osk_q_list(qs->t.refl, l->linked, 2);
            for (u32 k = 0; k < l->linked.count; k++) if (!e[2 * k]) { next = e[2 * k + 1]; break; }
        }
        r = next;
    }
    return ret_o(c, n > 0 ? r : 0);
}
/* Quest.ModObjectiveGlobal(afModValue, aModGlobal, aiObjective, afTargetValue = -1, abCountingUp = true,
 * abCompleteObjective = true, abRedisplayObjective = true): true when the global reached the target (and then the
 * objective completes). It returned true on every call before T-QUEST5: "collect N" steps finished at the first one. */
static int q_mod_objective_global(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 g = aform(c, 1), q = self_form(c);
    s32 obj = ai(c, 2, -1);
    f32 target = af(c, 3, -1.f), v = osk_quest_global(qs, g) + af(c, 0, 0.f);
    int up = ab(c, 4, 1), complete = ab(c, 5, 1), redisplay = ab(c, 6, 1);
    if (g) osk_quest_set_global(qs, g, v);
    int reached = target >= 0.f && (up ? v >= target : v <= target);
    if (obj >= 0) {
        if (reached && complete) osk_q_objective_set(qs, q, (u32)obj, OSK_QOBJ_COMPLETED, 1);
        else if (redisplay) osk_q_objective_set(qs, q, (u32)obj, OSK_QOBJ_DISPLAYED, 1);
    }
    return ret_b(c, reached);
}
static int m_abs(OskScriptCall *c, void *u) {
    (void)u;
    if (c->argc && c->args[0].type == OSK_SCR_T_INT) return ret_i(c, c->args[0].v.i < 0 ? -c->args[0].v.i : c->args[0].v.i);
    return ret_f(c, fabsf(af(c, 0, 0)));
}
static int m_floor(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)floorf(af(c, 0, 0))); }
static int m_ceiling(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)ceilf(af(c, 0, 0))); }
static int m_sqrt(OskScriptCall *c, void *u) { (void)u; f32 x = af(c, 0, 0); return ret_f(c, x > 0.f ? sqrtf(x) : 0.f); }
static int m_pow(OskScriptCall *c, void *u) { (void)u; return ret_f(c, powf(af(c, 0, 0), af(c, 1, 1))); }

/* ---------------------------------------------------------------- bind table */
typedef struct NativeDef { const char *cls, *fn; OskScriptNativeFn f; } NativeDef;

static const NativeDef kNatives[] = {
    {"Quest", "SetCurrentStageID", q_set_stage}, {"Quest", "GetCurrentStageID", q_get_stage},
    {"Quest", "IsStageDone", q_stage_done}, {"Quest", "GetStageDone", q_stage_done},
    {"Quest", "Start", q_start}, {"Quest", "Stop", q_stop}, {"Quest", "IsRunning", q_is_running},
    {"Quest", "IsStopped", q_is_stopped}, {"Quest", "IsStarting", q_is_starting}, {"Quest", "IsStopping", q_is_stopping},
    {"Quest", "IsCompleted", q_is_completed}, {"Quest", "IsActive", q_is_active}, {"Quest", "SetActive", q_set_active},
    {"Quest", "CompleteQuest", q_complete}, {"Quest", "SetObjectiveDisplayed", q_obj_displayed},
    {"Quest", "SetObjectiveCompleted", q_obj_completed}, {"Quest", "SetObjectiveFailed", q_obj_failed},
    {"Quest", "IsObjectiveDisplayed", q_is_obj_displayed}, {"Quest", "IsObjectiveCompleted", q_is_obj_completed},
    {"Quest", "IsObjectiveFailed", q_is_obj_failed}, {"Quest", "CompleteAllObjectives", q_complete_all},
    {"Quest", "FailAllObjectives", q_fail_all}, {"Quest", "GetAlias", q_get_alias}, {"Quest", "Reset", q_reset},
    {"Quest", "GetPriority", q_priority}, {"Quest", "UpdateCurrentInstanceGlobal", q_update_instance_global},
    {"Quest", "ModObjectiveGlobal", q_mod_objective_global},
    /* T-QUEST5 */
    {"Game", "IncrementStat", g_inc_stat}, {"Game", "QueryStat", g_query_stat},
    {"Game", "TeachWord", g_teach_word}, {"Game", "UnlockWord", g_unlock_word}, {"Game", "IsWordUnlocked", g_is_word_unlocked},
    {"Actor", "GetBribeAmount", a_bribe_amount}, /* SetBribed, SetIntimidated and the rest of the parity set: quest_more.c */
    {"Actor", "AddPerk", a_add_perk}, {"Actor", "RemovePerk", a_remove_perk}, {"Actor", "HasPerk", a_has_perk},
    {"Actor", "AddSpell", a_add_spell}, {"Actor", "RemoveSpell", a_remove_spell}, {"Actor", "HasSpell", a_has_spell},
    {"Actor", "AddShout", a_add_spell}, {"Actor", "RemoveShout", a_remove_spell}, {"Actor", "EquipShout", a_equip_shout},
    {"Actor", "GetEquippedShout", a_equipped_shout}, {"Actor", "IsEquipped", a_is_equipped}, {"Spell", "Cast", sp_cast},
    {"Actor", "GetActorValuePercentage", a_av_percentage}, {"Actor", "GetFlyingState", a_flying_state},
    {"Cell", "IsInterior", c_is_interior},
    {"Cell", "IsAttached", c_is_attached}, {"ActorBase", "SetEssential", ab_set_essential},
    {"ActorBase", "SetProtected", ab_set_protected}, {"ActorBase", "SetInvulnerable", ab_set_invulnerable},
    {"ActorBase", "GetRace", ab_race}, {"Actor", "GetRace", a_race}, {"Actor", "IsEssential", a_is_essential},
    {"Actor", "IsBleedingOut", a_is_bleeding}, {"Actor", "SetPlayerTeammate", a_set_teammate},
    {"Actor", "IsPlayerTeammate", a_is_teammate},
    {"ObjectReference", "GetWorldSpace", r_world_space}, {"ObjectReference", "GetNthLinkedRef", r_nth_linked_ref},
    {"Math", "Abs", m_abs}, {"Math", "Floor", m_floor}, {"Math", "Ceiling", m_ceiling}, {"Math", "Sqrt", m_sqrt},
    {"Math", "Pow", m_pow},
    {"Alias", "GetOwningQuest", owning_quest}, {"TopicInfo", "GetOwningQuest", owning_quest},
    {"Scene", "GetOwningQuest", owning_quest}, {"Package", "GetOwningQuest", owning_quest},
    {"ReferenceAlias", "GetReference", ra_get_ref}, {"ReferenceAlias", "ForceRefTo", ra_force},
    {"ReferenceAlias", "Clear", ra_clear}, {"LocationAlias", "GetLocation", ra_get_ref},
    {"LocationAlias", "ForceLocationTo", ra_force}, {"LocationAlias", "Clear", ra_clear},
    {"Game", "GetPlayer", g_player}, {"Game", "GetForm", g_get_form}, {"Game", "GetFormFromFile", g_get_form_from_file},
    {"GlobalVariable", "GetValue", glob_get}, {"GlobalVariable", "SetValue", glob_set},
    {"Utility", "GetCurrentGameTime", g_game_time}, {"Utility", "WaitGameTime", g_wait_game_time},
    {"Game", "UsingGamepad", g_true},
    {"Form", "HasKeyword", f_has_keyword}, {"Location", "HasKeyword", f_has_keyword},
    {"ObjectReference", "Enable", r_enable}, {"ObjectReference", "Disable", r_disable},
    {"ObjectReference", "EnableNoWait", r_enable}, {"ObjectReference", "DisableNoWait", r_disable},
    {"ObjectReference", "IsDisabled", r_is_disabled}, {"ObjectReference", "IsEnabled", r_is_enabled},
    {"ObjectReference", "Is3DLoaded", r_is_3d_loaded}, {"ObjectReference", "Delete", r_delete},
    {"ObjectReference", "MoveTo", r_move_to}, {"ObjectReference", "MoveToMyEditorLocation", r_move_to_editor},
    {"ObjectReference", "PlaceAtMe", r_place_at_me},
    {"ObjectReference", "PlaceActorAtMe", r_place_actor_at_me}, {"ObjectReference", "GetDistance", r_get_distance},
    {"ObjectReference", "GetPositionX", r_pos_x}, {"ObjectReference", "GetPositionY", r_pos_y},
    {"ObjectReference", "GetPositionZ", r_pos_z}, {"ObjectReference", "GetAngleX", r_ang_x},
    {"ObjectReference", "GetAngleY", r_ang_y}, {"ObjectReference", "GetAngleZ", r_ang_z},
    {"ObjectReference", "SetPosition", r_set_position}, {"ObjectReference", "SetAngle", r_set_angle},
    {"ObjectReference", "GetLinkedRef", r_linked_ref}, {"ObjectReference", "GetBaseObject", r_base_object},
    {"ObjectReference", "GetParentCell", r_parent_cell}, {"ObjectReference", "GetCurrentLocation", r_current_location},
    {"ObjectReference", "IsInLocation", r_is_in_location},
    {"ObjectReference", "BlockActivation", r_block_activation}, {"ObjectReference", "IsActivationBlocked", r_is_activation_blocked},
    {"ObjectReference", "Lock", r_lock}, {"ObjectReference", "IsLocked", r_is_locked},
    {"ObjectReference", "SetActorOwner", set_owner}, {"ObjectReference", "SetFactionOwner", set_owner},
    {"Cell", "SetActorOwner", set_owner}, {"Cell", "SetFactionOwner", set_owner},
    {"ObjectReference", "SetLockLevel", r_set_lock_level}, {"ObjectReference", "GetLockLevel", r_get_lock_level},
    {"ObjectReference", "DamageObject", r_damage_object}, {"ObjectReference", "GetCurrentDestructionStage", r_destruction_stage},
    {"ObjectReference", "ClearDestruction", r_clear_destruction},
    {"ObjectReference", "SetOpen", r_set_open}, {"ObjectReference", "GetOpenState", r_open_state},
    {"FormList", "HasForm", fl_has}, {"FormList", "GetSize", fl_size}, {"FormList", "GetAt", fl_get_at},
    {"FormList", "Find", fl_find}, {"FormList", "AddForm", fl_add}, {"FormList", "RemoveAddedForm", fl_remove},
    {"FormList", "Revert", fl_revert},
    {"ObjectReference", "AddInventoryEventFilter", inv_filter_add}, {"ObjectReference", "RemoveInventoryEventFilter", inv_filter_remove},
    {"ObjectReference", "RemoveAllInventoryEventFilters", inv_filter_clear}, {"ReferenceAlias", "AddInventoryEventFilter", inv_filter_add},
    {"ReferenceAlias", "RemoveInventoryEventFilter", inv_filter_remove}, {"ReferenceAlias", "RemoveAllInventoryEventFilters", inv_filter_clear},
    {"ActiveMagicEffect", "AddInventoryEventFilter", inv_filter_add}, {"ActiveMagicEffect", "RemoveInventoryEventFilter", inv_filter_remove},
    {"ActiveMagicEffect", "RemoveAllInventoryEventFilters", inv_filter_clear},
    {"ObjectReference", "Activate", r_activate}, {"ObjectReference", "AddItem", r_add_item},
    {"ObjectReference", "RemoveItem", r_remove_item}, {"ObjectReference", "GetItemCount", r_item_count},
    {"ObjectReference", "RemoveAllItems", r_remove_all_items}, {"Actor", "EquipItem", a_equip_item},
    {"Actor", "UnequipItem", a_unequip_item}, {"Actor", "SetLookAt", a_set_look_at},
    {"Actor", "ClearLookAt", a_clear_look_at}, {"Actor", "SetHeadTracking", a_set_head_tracking},
    {"Actor", "GetActorValue", a_get_av}, {"Actor", "SetActorValue", a_set_av}, {"Actor", "ModActorValue", a_mod_av},
    {"Actor", "DamageActorValue", a_damage_av}, {"Actor", "RestoreActorValue", a_restore_av},
    {"Actor", "GetBaseActorValue", a_get_base_av}, {"Actor", "ForceActorValue", a_force_av},
    {"Actor", "GetLevel", a_get_level}, {"Game", "AdvanceSkill", g_advance_skill},
    {"Game", "IncrementSkill", g_increment_skill}, {"Game", "IncrementSkillBy", g_increment_skill_by}, {"Actor", "IsDead", a_is_dead}, {"Actor", "Kill", a_kill},
    {"Actor", "KillEssential", a_kill}, {"Actor", "Resurrect", a_resurrect}, {"Actor", "GetActorBase", a_actor_base},
    {"Actor", "GetLeveledActorBase", a_actor_base}, {"Actor", "IsInFaction", a_in_faction},
    {"Actor", "GetFactionRank", a_faction_rank}, {"Actor", "AddToFaction", a_add_faction},
    {"Actor", "RemoveFromFaction", a_remove_faction}, {"Actor", "SetFactionRank", a_set_faction_rank},
    {"Actor", "ModFactionRank", a_mod_faction_rank}, {"Actor", "SetRestrained", a_restrained}, {"Actor", "SetGhost", a_ghost}, {"ObjectReference", "IgnoreFriendlyHits", a_ignore_friend},
    {"Actor", "GetCombatTarget", a_combat_target},
    {"Actor", "IsInCombat", a_in_combat}, {"Actor", "GetCombatState", a_combat_state}, {"Actor", "HasLOS", a_has_los},
    {"Actor", "StartCombat", a_start_combat}, {"Actor", "StopCombat", a_stop_combat},
    {"Actor", "StopCombatAlarm", a_stop_combat_alarm}, {"Actor", "IsGhost", a_is_ghost}, {"ActorBase", "GetDeadCount", ab_dead_count},
    {"Actor", "SetVehicle", a_set_vehicle}, {"ObjectReference", "TetherToHorse", r_tether}, {"Actor", "GetSitState", a_sit_state},
    {"Form", "RegisterForSleep", n_reg_sleep}, {"Form", "UnregisterForSleep", n_unreg_sleep},
    {"Alias", "RegisterForSleep", n_reg_sleep}, {"Alias", "UnregisterForSleep", n_unreg_sleep},
    {"ActiveMagicEffect", "RegisterForSleep", n_reg_sleep}, {"ActiveMagicEffect", "UnregisterForSleep", n_unreg_sleep},
    {"Faction", "SetEnemy", fa_set_enemy}, {"Faction", "SetAlly", fa_set_ally}, {"Faction", "GetReaction", fa_get_reaction},
    {"Location", "GetKeywordData", loc_get_kwdata}, {"Location", "SetKeywordData", loc_set_kwdata},
    {"Location", "IsLoaded", loc_is_loaded}, {"Location", "IsChild", loc_is_child},
    {"Location", "GetRefTypeAliveCount", loc_alive_count}, {"Location", "GetRefTypeDeadCount", loc_dead_count},
    {"Location", "IsCleared", loc_is_cleared}, {"Location", "SetCleared", loc_set_cleared},
    {"Scene", "Start", sc_start}, {"Scene", "ForceStart", sc_start}, {"Scene", "IsPlaying", sc_is_playing}, {"Scene", "Stop", sc_stop},
    {"Keyword", "SendStoryEvent", kw_send_story_event}, {"Keyword", "SendStoryEventAndWait", kw_send_story_event_wait},
    {"Debug", "Notification", p_notification}, {"Debug", "MessageBox", p_messagebox},
    {"Message", "Show", p_message_show}, {"Message", "ShowAsHelpMessage", p_message_help},
    {"Message", "ResetHelpMessage", p_message_help_reset}, {"Game", "FadeOutGame", p_fade},
    {"Sound", "Play", p_sound_play}, {"Sound", "PlayAndWait", p_sound_play_wait}, {"Sound", "StopInstance", p_sound_stop},
    {"MusicType", "Add", p_music_add}, {"MusicType", "Remove", p_music_remove},
    {"ImageSpaceModifier", "Apply", p_imod_apply}, {"ImageSpaceModifier", "ApplyCrossFade", p_imod_xfade},
    {"ImageSpaceModifier", "PopTo", p_imod_popto}, {"ImageSpaceModifier", "Remove", p_imod_remove},
    {"ImageSpaceModifier", "RemoveCrossFade", p_imod_xfade_remove},
    {"Weather", "ForceActive", p_weather_force}, {"Weather", "SetActive", p_weather_set},
    {"Weather", "ReleaseOverride", p_weather_release},
    {"Game", "ShakeCamera", p_shake}, {"Game", "ShakeController", p_shake},
    {"Game", "ShowTitleSequenceMenu", p_titles_show}, {"Game", "HideTitleSequenceMenu", p_titles_hide}, {"Game", "StartTitleSequence", p_title},
    {"Game", "SetHudCartMode", p_cart_hud}, {"Game", "ShowFirstPersonGeometry", p_fp_geometry},
    {"VisualEffect", "Play", p_visual_play},
    {"VisualEffect", "Stop", p_visual_stop},
    {"Game", "SetSittingRotation", p_sit_turn}, {"Debug", "OpenUserLog", g_true},
    {"ObjectReference", "SetMotionType", r_set_motion_type},
    {"ObjectReference", "PushActorAway", r_push_actor_away}, {"Actor", "SetOutfit", a_set_outfit},
    {"ObjectReference", "GetEditorLocation", r_editor_location},
};

void osk_q_bind_natives(OskQuestSys *qs) {
    u32 bound = 0, missing = 0;
    for (u32 i = 0; i < sizeof kNatives / sizeof kNatives[0]; i++) {
        if (osk_script_bind_native(qs->vm, kNatives[i].cls, kNatives[i].fn, kNatives[i].f, qs) == OSK_OK) bound++;
        else missing++;
    }
    OSK_LOGI("quest: %u natives bound (%u not declared by the converted scripts)", bound, missing);
}
