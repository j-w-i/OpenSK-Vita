/* Story manager: SMEN/SMBN/SMQN node tree ('SMND', osk/records_dialogue.h). Owner: Q2.
 * An event walks the tree below the SMEN node of its type: children in sibling order (SNAM = previous sibling),
 * node conditions evaluated with the event data, quest nodes start the first eligible quests (not running, run-once
 * respected, QUST event conditions true). Fill-from-event aliases take the event's refs/locations. The event is
 * consumed by the first quest node that started a quest unless that node "shares event" (quest flag 0x2).
 * T-QUEST3: a quest node starts one quest per event (the first eligible one), or up to MNAM with "num quests to run"
 * (quest flag 0x4, MNAM 0 = all). Node flag 0x1 "random": the quests are tried from a random one on. Quest flag 0x1
 * "do all before repeating": quests that already ran are skipped while some quest of the node has not run yet.
 * T-QUEST8: not before its hours until reset (SMHR) are over.
 * A quest whose required alias cannot be filled is put back as it was and the walk goes on with the next quest, then the
 * node's siblings (quest.c start_abort).
 * (Before, every eligible quest of the node started: one WE trigger started 44 world encounters in one update.) */
#include "game/stats.h"
#include "quest/quest_internal.h"

#include "core/log.h"

#include <osk/actor_values.h>

#include <stdlib.h>
#include <string.h>

static const OskRecTableHeader *hdr(const void *t) { return (const OskRecTableHeader *)t; }

typedef struct SmView { u32 n; const u32 *keys; const OskRecSmnd *rows; } SmView;

static SmView view(const OskQuestSys *qs) {
    SmView v = {0, 0, 0};
    if (!qs->t.smnd) return v;
    v.n = hdr(qs->t.smnd)->count;
    v.keys = (const u32 *)((const u8 *)qs->t.smnd + hdr(qs->t.smnd)->keys_offset);
    v.rows = (const OskRecSmnd *)((const u8 *)qs->t.smnd + hdr(qs->t.smnd)->rows_offset);
    return v;
}

/* Node index: for every row its first child and its next sibling (rows, -1 none). Several nodes can name the same previous
 * sibling, or none (eight of the dungeons'): the game puts each right after the one it names (which comes in first), in
 * front when it names none, and last when that one is under another parent. One of each was kept before, and 71 of the 571
 * nodes, with 47 of the 50 dungeons' quests, five of the nine bounties and the assaults, never got an event. The records are
 * in the file newest first, so the rows (by form id) are taken from the last. */
size_t osk_q_story_index_size(const OskQuestTables *t) {
    return t->smnd ? (((size_t)hdr(t->smnd)->count * 2u * sizeof(s16)) + 15u) & ~(size_t)15u : 0;
}
static int row_of(const SmView *v, u32 form) {
    u32 lo = 0, hi = v->n;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (v->keys[m] < form) lo = m + 1; else hi = m;
    }
    return lo < v->n && v->keys[lo] == form ? (int)lo : -1;
}
void osk_q_story_index(OskQuestSys *qs, s16 *mem) {
    SmView v = view(qs);
    if (v.n > 32767u) v.n = 0;
    qs->sm_first = mem;
    qs->sm_next = mem + v.n;
    qs->sm_quest_start = 0;
    for (u32 i = 0; i < v.n; i++) qs->sm_quest_start |= v.rows[i].type == OSK_SM_EVENT && v.rows[i].event == OSK_FOURCC('Q', 'S', 'T', 'R');
    enum { NOT_YET = -2 };
    for (u32 i = 0; i < v.n; i++) qs->sm_first[i] = -1, qs->sm_next[i] = NOT_YET;
    for (u32 i = v.n; i-- > 0;) {
        while (qs->sm_next[i] == NOT_YET) {
            int c = (int)i, k = -1;
            for (u32 steps = 0; steps < v.n; steps++) { /* the one it names first */
                k = v.rows[c].prev ? row_of(&v, v.rows[c].prev) : -1;
                if (k < 0 || qs->sm_next[k] != NOT_YET) break;
                c = k;
            }
            const int up = row_of(&v, v.rows[c].parent);
            if (up < 0) { qs->sm_next[c] = -1; continue; }
            if (!v.rows[c].prev) qs->sm_next[c] = qs->sm_first[up], qs->sm_first[up] = (s16)c;
            else if (k >= 0 && qs->sm_next[k] != NOT_YET && v.rows[k].parent == v.rows[c].parent) qs->sm_next[c] = qs->sm_next[k], qs->sm_next[k] = (s16)c;
            else {
                int last = qs->sm_first[up];
                while (last >= 0 && qs->sm_next[last] >= 0) last = qs->sm_next[last];
                qs->sm_next[c] = -1;
                if (last < 0) qs->sm_first[up] = (s16)c;
                else qs->sm_next[last] = (s16)c;
            }
        }
    }
}

/* returns 1 when the event was consumed */
static u32 sm_rand(OskQuestSys *qs, u32 n) {
    qs->rng = qs->rng * 1664525u + 1013904223u;
    return n ? (qs->rng >> 8) % n : 0;
}

/* Goes down into a branch / event node: its children in sibling order; a "Random" one (flag 0x1) from a random child on. */
static void walk_push(OskQuestSys *qs, const SmView *v, SmWalk *w, u32 row) {
    if (w->depth >= OSK_Q_SM_DEPTH) return;
    u32 nk = 0;
    for (int c = qs->sm_first[row]; c >= 0 && nk < 1024; c = qs->sm_next[c]) nk++;
    int cur = qs->sm_first[row];
    if ((v->rows[row].flags & 0x1u) && nk > 1) for (u32 r = sm_rand(qs, nk); r; r--) cur = qs->sm_next[cur];
    w->lv[w->depth].node = (s16)row;
    w->lv[w->depth].cur = (s16)cur;
    w->lv[w->depth++].left = (u16)nk;
}
static void quest_started(OskQuestSys *qs, SmWalk *w, u32 quest) {
    w->n_here++;
    w->started++;
    qs->q2.story_quests_started++;
    /* T-QUEST8: hours until reset: the same two people do not have the same talk over and over */
    u32 *at = qs->t.smhr && osk_rec_find(qs->t.smhr, quest) ? osk_q_kv(qs, KV_SMSTART, quest, 0, 1) : NULL;
    if (at) *at = (u32)(qs->game_days * 1440.) + 1;
    OSK_LOGI("quest: story event %c%c%c%c started %s", (char)w->ev.type, (char)(w->ev.type >> 8),
             (char)(w->ev.type >> 16), (char)(w->ev.type >> 24), osk_quest_edid(qs, quest));
}
static int sm_trace(void) { /* OSK_SM_TRACE=1: the nodes an event comes to (logs) */
    static int on = -1;
    if (on < 0) on = getenv("OSK_SM_TRACE") != NULL;
    return on;
}
/* The quests of the node w->qnode, from w->k on. 1 = a start needs more frames: the walk stops here. */
static int walk_quests(OskQuestSys *qs, const SmView *v, SmWalk *w) {
    const OskRecSmnd *c = &v->rows[w->qnode];
    const u32 *q = osk_rec_list(qs->t.smnd, c->quests, 1);
    const u32 nq = c->quests.count, qf = c->flags >> 16;
    const u32 limit = (qf & 0x4) ? (c->max_quests ? c->max_quests : nq) : 1;
    const OskStoryEvent *ev = &w->ev;
    while (w->k < nq && w->n_here < limit) {
        const u32 quest = q[(w->first + w->k++) % nq];
        if (osk_quest_is_running(qs, quest)) continue;
        if (w->fresh && osk_q_quest_ran(qs, quest)) continue;
        const f32 *hours = qs->t.smhr ? (const f32 *)osk_rec_find(qs->t.smhr, quest) : NULL;
        if (hours) {
            const u32 now = (u32)(qs->game_days * 1440.) + 1, *was = osk_q_kv(qs, KV_SMSTART, quest, 0, 0);
            if (was && *was && now >= *was && (f32)(now - *was) < *hours * 60.f) continue;
        }
        const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
        OskCondCtx qctx = {.quest = quest, .subject = ev->ref1, .target = ev->ref2, .event = ev};
        if (qc && !osk_quest_cond_eval(qs, qc->event, &qctx)) continue;
        const int qi = osk_q_index(qs, quest);
        if (qi >= 0 && !osk_q2_event_fits(qs, qi, ev)) continue;
        /* A quest whose required alias stays empty does not start, and the event goes to the next one. The fills may take
         * more than this frame's share (OskQuestConfig.start_slice_us): then the walk goes on when they are decided. */
        const int r = osk_q_start_deferred(qs, quest, ev);
        if (sm_trace()) OSK_LOGI("SM   quest %s: start %d", osk_quest_edid(qs, quest), r);
        if (r == 1) quest_started(qs, w, quest);
        else if (r == 2) { osk_q_start_walk(qs, quest, w); return 1; }
    }
    return 0;
}
/* 1 = stopped at a start that needs more frames */
static int walk_run(OskQuestSys *qs, SmWalk *w) {
    SmView v = view(qs);
    if (v.n > 32767u) v.n = 0; /* no index (osk_q_story_index) */
    for (;;) {
        if (w->qnode >= 0) {
            if (walk_quests(qs, &v, w)) return 1;
            /* a node that started a quest takes the event, unless it shares it (quest flag 0x2) */
            if (w->n_here && !((v.rows[w->qnode].flags >> 16) & 0x2)) w->depth = 0;
            w->qnode = -1;
            continue;
        }
        const OskCondCtx ctx = {.subject = w->ev.ref1, .target = w->ev.ref2, .event = &w->ev};
        if (!w->depth) {
            u32 i = (u32)(w->root + 1);
            while (i < v.n && (v.rows[i].type != OSK_SM_EVENT || v.rows[i].event != w->ev.type || !osk_quest_cond_eval(qs, v.rows[i].cond, &ctx))) i++;
            if (i >= v.n) return 0;
            w->root = (s32)i;
            walk_push(qs, &v, w, i);
            continue;
        }
        const u32 l = w->depth - 1u;
        if (!w->lv[l].left) { w->depth--; continue; }
        const s16 row = w->lv[l].cur;
        w->lv[l].left--;
        w->lv[l].cur = qs->sm_next[row] >= 0 ? qs->sm_next[row] : qs->sm_first[w->lv[l].node];
        const OskRecSmnd *c = &v.rows[row];
        const int fits = osk_quest_cond_eval(qs, c->cond, &ctx);
        if (sm_trace()) OSK_LOGI("SM %c%c%c%c node %08x type %u: %s", (char)w->ev.type, (char)(w->ev.type >> 8), (char)(w->ev.type >> 16), (char)(w->ev.type >> 24),
                                 (unsigned)v.keys[row], (unsigned)c->type, fits ? "goes in" : "conditions fail");
        if (!fits) continue;
        if (c->type == OSK_SM_BRANCH) walk_push(qs, &v, w, (u32)row);
        else if (c->type == OSK_SM_QUEST) {
            const u32 *q = osk_rec_list(qs->t.smnd, c->quests, 1), nq = c->quests.count;
            w->qnode = row;
            w->k = w->n_here = 0;
            w->first = (c->flags & 0x1) && nq > 1 ? (u16)sm_rand(qs, nq) : 0;
            w->fresh = 0; /* do all before repeating: some quest of the node has not run yet */
            for (u32 i = 0; ((c->flags >> 16) & 0x1) && i < nq && !w->fresh; i++) w->fresh = !osk_q_quest_ran(qs, q[i]);
        }
    }
}
void osk_q_story_resume(OskQuestSys *qs, SmWalk *w, u32 quest, int started) {
    if (started) quest_started(qs, w, quest);
    walk_run(qs, w);
}

/* Returns the quests started; one whose aliases are still being filled counts (it runs; when it fails after all the event
 * goes on to the next quest by itself). */
u32 osk_quest_story_event(OskQuestSys *qs, const OskStoryEvent *ev) {
    if (!qs || !ev) return 0;
    qs->q2.story_events++;
    if (!qs->t.smnd) return 0;
    SmWalk w;
    memset(&w, 0, sizeof w);
    w.ev = *ev;
    w.root = w.qnode = -1;
    const int more = walk_run(qs, &w);
    return (u32)w.started + (u32)more;
}

u32 osk_quest_player_changed_location(OskQuestSys *qs, u32 old_loc, u32 new_loc) {
    qs->player_location = new_loc;
    /* T-QUEST2: Actor.OnLocationChange(akOldLoc, akNewLoc) on the player's scripts and the alias scripts holding the
     * player (MQ102PlayerScript: arriving in Riverwood sets MQ102A 35) */
    if (old_loc != new_loc) {
        OskScriptValue a[2] = {osk_script_obj(old_loc, 0), osk_script_obj(new_loc, 0)};
        osk_q_ref_event(qs, OSK_PLAYER_REF, osk_script_name(qs->vm, "onlocationchange"), a, 2);
    }
    /* 'CLOC' event data (CK "Change Location Event"): R1 actor, L1 old location, L2 new location */
    OskStoryEvent ev = {OSK_FOURCC('C', 'L', 'O', 'C'), OSK_PLAYER_REF, 0, old_loc, new_loc, 0, 0, 0};
    u32 n = osk_quest_story_event(qs, &ev);
    qs->q3.loc_changes++;
    qs->q3.loc_quests_started += n;
    OSK_LOGI("quest: player location %08x -> %08x: CLOC event started %u quests", (unsigned)old_loc, (unsigned)new_loc, (unsigned)n);
    return n;
}

/* ---- OnStory* events: a quest the story manager started hears the event that started it (after OnInit) ----
 * Argument layout per event type: r = R1, R = R2, l = L1, L = L2, k = the event's form (K1 / item / spell), v = V1,
 * V = V2, s = the name of the actor value V1 (Papyrus Quest event signatures). */
static const struct { u32 type; const char *event, *args; } kStoryEvents[] = {
    {OSK_FOURCC('K', 'I', 'L', 'L'), "onstorykillactor", "rRlvV"},
    {OSK_FOURCC('C', 'L', 'O', 'C'), "onstorychangelocation", "rlL"},
    {OSK_FOURCC('S', 'C', 'P', 'T'), "onstoryscript", "klrRvV"},
    {OSK_FOURCC('A', 'D', 'I', 'A'), "onstorydialogue", "lrR"},
    {OSK_FOURCC('A', 'I', 'P', 'L'), "onstoryaddtoplayer", "rRlkv"},
    {OSK_FOURCC('R', 'E', 'M', 'P'), "onstoryremovefromplayer", "rRlkv"},
    {OSK_FOURCC('L', 'E', 'V', 'L'), "onstoryincreaselevel", "v"},
    {OSK_FOURCC('C', 'A', 'S', 'T'), "onstorycastmagic", "rRlk"},
    {OSK_FOURCC('C', 'R', 'F', 'T'), "onstorycraftitem", "rlk"},
    {OSK_FOURCC('J', 'A', 'I', 'L'), "onstoryjail", "rklv"},
    {OSK_FOURCC('A', 'S', 'S', 'U'), "onstoryassaultactor", "rRlv"},
    {OSK_FOURCC('A', 'R', 'R', 'T'), "onstoryarrest", "rRlv"},
    {OSK_FOURCC('T', 'R', 'E', 'S'), "onstorytrespass", "rRlv"},
    {OSK_FOURCC('P', 'F', 'I', 'N'), "onstorypayfine", "rRkv"},
    {OSK_FOURCC('B', 'R', 'I', 'B'), "onstorybribenpc", "r"},
    {OSK_FOURCC('I', 'N', 'T', 'M'), "onstoryintimidatenpc", "r"},
    {OSK_FOURCC('F', 'L', 'A', 'T'), "onstoryflatternpc", "r"},
    {OSK_FOURCC('P', 'R', 'F', 'V'), "onstoryplayergetsfavor", "r"},
    {OSK_FOURCC('N', 'V', 'P', 'E'), "onstorynewvoicepower", "rk"},
    {OSK_FOURCC('D', 'E', 'A', 'D'), "onstorydiscoverdeadbody", "rRl"},
    {OSK_FOURCC('E', 'S', 'J', 'A'), "onstoryescapejail", "lk"},
    {OSK_FOURCC('S', 'T', 'I', 'J'), "onstoryservedtime", "lkvV"},
    {OSK_FOURCC('C', 'H', 'R', 'R'), "onstoryrelationshipchange", "rRvV"},
    {OSK_FOURCC('L', 'O', 'C', 'K'), "onstorypicklock", "rR"},
    {OSK_FOURCC('A', 'F', 'A', 'V'), "onstoryactivateactor", "lr"},
    {OSK_FOURCC('A', 'H', 'E', 'L'), "onstoryhello", "lrR"},
    {OSK_FOURCC('I', 'N', 'F', 'C'), "onstoryinfection", "rk"},
    {OSK_FOURCC('C', 'U', 'R', 'E'), "onstorycure", "k"},
    {OSK_FOURCC('S', 'K', 'I', 'L'), "onstoryincreaseskill", "s"},
    {OSK_FOURCC('A', 'D', 'C', 'R'), "onstorycrimegold", "rRkvV"},
    {OSK_FOURCC('Q', 'S', 'T', 'R'), NULL, ""}, /* a quest starts: the Quest script has no event for it */
};

void osk_q_story_script_event(OskQuestSys *qs, u32 quest, const OskStoryEvent *ev) {
    if (!qs || !ev || !quest) return;
    for (u32 i = 0; i < sizeof kStoryEvents / sizeof kStoryEvents[0]; i++) {
        if (kStoryEvents[i].type != ev->type) continue;
        if (!kStoryEvents[i].event) return;
        const u32 name = osk_script_name(qs->vm, kStoryEvents[i].event);
        if (name == OSK_SCR_NONE) return; /* no script handles it */
        OskScriptValue a[OSK_SCRIPT_MAX_EVENT_ARGS];
        u32 n = 0;
        for (const char *p = kStoryEvents[i].args; *p && n < OSK_SCRIPT_MAX_EVENT_ARGS; p++) {
            switch (*p) {
            case 'r': a[n++] = osk_script_obj(ev->ref1, 0); break;
            case 'R': a[n++] = osk_script_obj(ev->ref2, 0); break;
            case 'l': a[n++] = osk_script_obj(ev->loc1, 0); break;
            case 'L': a[n++] = osk_script_obj(ev->loc2, 0); break;
            case 'k': a[n++] = osk_script_obj(ev->keyword, 0); break;
            case 'v': a[n++] = osk_script_int(ev->value1); break;
            case 's': a[n++] = osk_script_string(qs->vm, ev->value1 >= 0 && ev->value1 < OSK_AV_NAMED_COUNT ? osk_av_names[ev->value1] : ""); break;
            case 'V': a[n++] = osk_script_int(ev->value2); break;
            default: break;
            }
        }
        osk_script_send_event(qs->vm, osk_script_obj(quest, 0), name, a, n);
        return;
    }
}

/* Story manager events the game raises (convenience: one call with the event's data). */
u32 osk_quest_story_send(OskQuestSys *qs, u32 type, u32 ref1, u32 ref2, u32 loc1, u32 loc2, u32 form, s32 v1, s32 v2) {
    if (!qs) return 0;
    OskStoryEvent ev = {type, ref1, ref2, loc1, loc2, form, v1, v2};
    /* what happens somewhere happens where the player is when the caller does not know better */
    switch (type) {
    case OSK_FOURCC('C', 'A', 'S', 'T'): case OSK_FOURCC('C', 'R', 'F', 'T'): case OSK_FOURCC('A', 'S', 'S', 'U'): case OSK_FOURCC('T', 'R', 'E', 'S'):
    case OSK_FOURCC('A', 'R', 'R', 'T'): case OSK_FOURCC('D', 'E', 'A', 'D'): case OSK_FOURCC('J', 'A', 'I', 'L'): case OSK_FOURCC('E', 'S', 'J', 'A'):
    case OSK_FOURCC('S', 'T', 'I', 'J'): case OSK_FOURCC('A', 'F', 'A', 'V'): case OSK_FOURCC('A', 'D', 'I', 'A'): case OSK_FOURCC('A', 'H', 'E', 'L'):
    case OSK_FOURCC('R', 'E', 'M', 'P'):
        if (!ev.loc1) ev.loc1 = qs->player_location;
        break;
    default: break;
    }
    return osk_quest_story_event(qs, &ev);
}
u32 osk_quest_story_level_up(OskQuestSys *qs, s32 new_level) {
    return osk_quest_story_send(qs, OSK_FOURCC('L', 'E', 'V', 'L'), OSK_PLAYER_REF, 0, 0, 0, 0, new_level, 0);
}
u32 osk_quest_story_cast(OskQuestSys *qs, u32 caster, u32 target, u32 spell) {
    return osk_quest_story_send(qs, OSK_FOURCC('C', 'A', 'S', 'T'), caster, target, 0, 0, spell, 0, 0);
}
u32 osk_quest_story_craft(OskQuestSys *qs, u32 bench, u32 item) {
    return osk_quest_story_send(qs, OSK_FOURCC('C', 'R', 'F', 'T'), bench, 0, 0, 0, item, 0, 0);
}
u32 osk_quest_story_assault(OskQuestSys *qs, u32 victim, u32 attacker, int crime) {
    QLive *l = qs && crime ? osk_q_live_set(qs, victim, OSK_QLIVE_VICTIM, 120.f) : NULL; /* [ASSUMED] as long as they go on about it (IsActorAVictim) */
    if (l) { l->a = attacker; l->b = (u32)crime; } /* GetCrime: who, and which crime (quest.h crime types) */
    if (qs && crime) osk_q_live_alarm(qs, victim, attacker);
    if (qs && crime && attacker == OSK_PLAYER_REF) osk_q_crime_note(qs, osk_q_crime_faction(qs, victim), 0, 1, OSK_QC_ATTACK);
    return osk_quest_story_send(qs, OSK_FOURCC('A', 'S', 'S', 'U'), victim, attacker, 0, 0, 0, crime, 0);
}
u32 osk_quest_story_dead_body(OskQuestSys *qs, u32 finder, u32 body) {
    return osk_quest_story_send(qs, OSK_FOURCC('D', 'E', 'A', 'D'), finder, body, 0, 0, 0, 0, 0);
}
/* the members of each event as TESV.exe registers them (quest.h) */
u32 osk_quest_story_jail(OskQuestSys *qs, u32 guard, u32 crime_faction, u32 loc, s32 crime_gold) { if (qs) { osk_q_live_arrest_over(qs, guard); osk_stat_add("Times Jailed", 1); } return osk_quest_story_send(qs, OSK_FOURCC('J', 'A', 'I', 'L'), guard, 0, loc, 0, crime_faction, crime_gold, 0); }
u32 osk_quest_story_arrest(OskQuestSys *qs, u32 guard, u32 criminal, u32 loc, s32 crime) {
    QLive *l = osk_q_live_set(qs, guard, OSK_QLIVE_ARRESTING, OSK_Q_LIVE_STAYS); /* GetArrestingActor, until it is settled */
    if (l) l->a = criminal;
    return osk_quest_story_send(qs, OSK_FOURCC('A', 'R', 'R', 'T'), guard, criminal, loc, 0, 0, crime, 0);
}
u32 osk_quest_story_trespass(OskQuestSys *qs, u32 victim, u32 trespasser, u32 loc, s32 crime) {
    if (qs) osk_q_live_reported(qs, victim, trespasser);
    return osk_quest_story_send(qs, OSK_FOURCC('T', 'R', 'E', 'S'), victim, trespasser, loc, 0, 0, crime, 0);
}
u32 osk_quest_story_pay_fine(OskQuestSys *qs, u32 criminal, u32 guard, u32 crime_faction, s32 crime_gold) { if (qs) osk_q_live_arrest_over(qs, criminal); return osk_quest_story_send(qs, OSK_FOURCC('P', 'F', 'I', 'N'), criminal, guard, 0, 0, crime_faction, crime_gold, 0); }
u32 osk_quest_story_crime_gold(OskQuestSys *qs, u32 victim, u32 criminal, u32 faction, s32 gold, s32 crime) { return osk_quest_story_send(qs, OSK_FOURCC('A', 'D', 'C', 'R'), victim, criminal, 0, 0, faction, gold, crime); }
u32 osk_quest_story_bribe(OskQuestSys *qs, u32 actor, s32 gold) { return osk_quest_story_send(qs, OSK_FOURCC('B', 'R', 'I', 'B'), actor, 0, 0, 0, 0, gold, 0); }
u32 osk_quest_story_intimidate(OskQuestSys *qs, u32 actor) { return osk_quest_story_send(qs, OSK_FOURCC('I', 'N', 'T', 'M'), actor, 0, 0, 0, 0, 0, 0); }
u32 osk_quest_story_flatter(OskQuestSys *qs, u32 actor) { return osk_quest_story_send(qs, OSK_FOURCC('F', 'L', 'A', 'T'), actor, 0, 0, 0, 0, 0, 0); }
u32 osk_quest_story_player_favor(OskQuestSys *qs, u32 actor) { return osk_quest_story_send(qs, OSK_FOURCC('P', 'R', 'F', 'V'), actor, 0, 0, 0, 0, 0, 0); }
u32 osk_quest_story_voice_power(OskQuestSys *qs, u32 actor, u32 voice_power) { return osk_quest_story_send(qs, OSK_FOURCC('N', 'V', 'P', 'E'), actor, 0, 0, 0, voice_power, 0, 0); }
u32 osk_quest_story_escape_jail(OskQuestSys *qs, u32 loc, u32 crime_faction) { return osk_quest_story_send(qs, OSK_FOURCC('E', 'S', 'J', 'A'), 0, 0, loc, 0, crime_faction, 0, 0); }
u32 osk_quest_story_served_time(OskQuestSys *qs, u32 loc, u32 crime_faction, s32 crime_gold, s32 days) { if (qs) osk_stat_add("Days Jailed", days); return osk_quest_story_send(qs, OSK_FOURCC('S', 'T', 'I', 'J'), 0, 0, loc, 0, crime_faction, crime_gold, days); }
u32 osk_quest_story_relationship(OskQuestSys *qs, u32 npc1, u32 npc2, s32 old_rank, s32 new_rank) { return osk_quest_story_send(qs, OSK_FOURCC('C', 'H', 'R', 'R'), npc1, npc2, 0, 0, 0, old_rank, new_rank); }
u32 osk_quest_story_pick_lock(OskQuestSys *qs, u32 actor, u32 lock_ref) { return osk_quest_story_send(qs, OSK_FOURCC('L', 'O', 'C', 'K'), actor, lock_ref, 0, 0, 0, 0, 0); }
u32 osk_quest_story_activate_actor(OskQuestSys *qs, u32 loc, u32 actor) { return osk_quest_story_send(qs, OSK_FOURCC('A', 'F', 'A', 'V'), actor, 0, loc, 0, 0, 0, 0); }
u32 osk_quest_story_dialogue(OskQuestSys *qs, u32 loc, u32 actor1, u32 actor2) { return osk_quest_story_send(qs, OSK_FOURCC('A', 'D', 'I', 'A'), actor1, actor2, loc, 0, 0, 0, 0); }
u32 osk_quest_story_hello(OskQuestSys *qs, u32 loc, u32 actor1, u32 actor2) { return osk_quest_story_send(qs, OSK_FOURCC('A', 'H', 'E', 'L'), actor1, actor2, loc, 0, 0, 0, 0); }
u32 osk_quest_story_item_removed(OskQuestSys *qs, u32 owner, u32 item_ref, u32 loc, u32 item, s32 remove_type) { return osk_quest_story_send(qs, OSK_FOURCC('R', 'E', 'M', 'P'), owner, item_ref, loc, 0, item, remove_type, 0); }
u32 osk_quest_story_infection(OskQuestSys *qs, u32 from_actor, u32 disease) { return osk_quest_story_send(qs, OSK_FOURCC('I', 'N', 'F', 'C'), from_actor, 0, 0, 0, disease, 0, 0); }
u32 osk_quest_story_cure(OskQuestSys *qs, u32 disease) { return osk_quest_story_send(qs, OSK_FOURCC('C', 'U', 'R', 'E'), 0, 0, 0, 0, disease, 0, 0); }
u32 osk_quest_story_skill_up(OskQuestSys *qs, int skill_av) { return osk_quest_story_send(qs, OSK_FOURCC('S', 'K', 'I', 'L'), 0, 0, 0, 0, 0, skill_av, 0); }
/* 'QSTR' (Q1 = the quest): only when the tree listens for it, as quests start all the time. One that such an event starts
 * does not raise the next one inside this one. */
u32 osk_quest_story_quest_start(OskQuestSys *qs, u32 quest) { return osk_quest_story_send(qs, OSK_FOURCC('Q', 'S', 'T', 'R'), 0, 0, 0, 0, quest, 0, 0); }
void osk_q_story_quest_started(OskQuestSys *qs, u32 quest) {
    if (!qs->sm_quest_start || qs->sm_quest_busy) return;
    qs->sm_quest_busy = 1;
    osk_quest_story_quest_start(qs, quest);
    qs->sm_quest_busy = 0;
}
