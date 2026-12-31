/* The head of the side-quest test player (side_brain.h): bench/script/replay.c, the player of the quest replay, knows from
 * the scripts who has the line, which lever and which body move a quest on. Here it only says so; the app goes and does it. */
#include "../../../bench/script/replay.c"

#include "app/host/side_craft.h"
#include "app/host/side_puzzle.h"
#include "app/host/side_thief.h"
#include "app/side_brain.h"
#include "game/stats.h"
#include "inventory/inventory.h"
#include "ui/ui_data.h"
#include "world/world.h"

static struct {
    u32 line[32], nline; /* the quests asked for */
    u32 tq, wq;          /* the first of them not over; the one played for it */
    s32 st, wst, want; /* want: the stage of `wq` the target waits on */
    u32 talked[64], times[64], ntalked; /* on this stage */
    u32 waits, sm_i;
    f32 waited_h;
    f32 busy_since;
    u32 busy_key;
} SP;

static void sp_new_stage(void) {
    g_bot.ntried = g_bot.nway = g_bot.napp = g_bot.nshout_tried = g_bot.ncast_tried = g_bot.nseen = g_bot.nbeaten = 0;
    g_bot.act_ref = g_bot.act_item = 0;
    SP.ntalked = SP.waits = SP.sm_i = 0;
    SP.waited_h = 0.f;
}
/* How it stands with a quest in the journal: objectives shown and still open; whether any of its stages says "completes the
 * quest" (hints and errands often have none: those are done when nothing is open and there is no stage after this one). */
typedef struct SpBook { u32 shown, open; int completes, last /* or nothing left to show */; } SpBook;
static SpBook sp_book(OskQuestSys *qs, u32 q) {
    SpBook b = {0, 0, 0, 1};
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, r->objectives, 8);
    for (u32 k = 0; o && k < r->objectives.count; k++) {
        const int st = osk_quest_objective_state(qs, q, o[k].index);
        if (st <= 0) continue;
        b.shown++, b.open += (st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED));
    }
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, r->stages, 4);
    const OskRecQuestLog *e = (const OskRecQuestLog *)osk_q_list(qs->t.qust, r->logs, 4);
    const s32 at = osk_quest_get_stage(qs, q);
    for (u32 k = 0; sg && k < r->stages.count; k++) {
        b.last &= (s32)sg[k].index <= at;
        const OskStageSetter *set[1];
        for (u32 l = 0; e && l < sg[k].log_count; l++) /* (a stage nothing sets, as MS13Intro's 20, completes nothing) */
            b.completes |= (e[sg[k].log_first + l].flags & OSK_QLOG_F_COMPLETE_QUEST) && osk_setters_find(q, sg[k].index, set, 1);
    }
    b.last |= r->objectives.count && b.shown == r->objectives.count;
    return b;
}
/* over: completed, or it ran and stopped (many have no stage that completes them) */
static int sp_special(OskQuestSys *qs, u32 q) { /* those whose end is written nowhere: 1 over, 0 not yet, -1 not one of them */
    if (side_house_built(q) >= 0) return osk_quest_get_stage(qs, q) >= 1010 && side_house_built(q); /* (Hearthfire: built on to the last chair) */
    if (q == 0x0401CDE1u) return osk_quest_stage_done(qs, q, 200); /* (Neloth's experiment: failed when he is met on the way in, and offered again) */
    if (q == 0xD1444u) return osk_quest_get_stage(qs, q) >= 400; /* (the end of the war has no objectives of its own: the speech) */
    if (q == 0x46EF3u) return osk_quest_get_stage(qs, q) >= 100; /* (MQ306: the talk with the dragons) */
    if (q == 0xB882Du || q == 0xB882Fu || q == 0xB8831u) return osk_quest_get_stage(qs, q) >= 10 && !osk_quest_is_running(qs, q); /* (TG00ArrestMonitor, TG01/TG04 kill monitors: they tell Brynjolf and stop) */
    if (q == 0x2AA57u) return osk_quest_stage_done(qs, q, 10) && (osk_quest_objective_state(qs, q, 10) & OSK_QOBJ_COMPLETED); /* (the Pale Lady let out a second time, and laid to rest) */
    if (q == 0xA3EBCu) return osk_quest_get_stage(qs, q) >= 200 && !osk_quest_is_running(qs, q); /* (Vilkas tries him out: nothing ever shows its objective) */
    if (q == 0x362ACu) return osk_quest_get_stage(qs, q) >= 45 && osk_stat_get("Days Jailed") > 0; /* (Cidhna Mine: the ore mined, the sentence served; the quest waits for the next one) */
    if (q == 0xAB3FAu || q == 0x167D3u || q == 0x4B869u || q == 0x040331C0u) return osk_quest_get_stage(qs, q) >= 255 && !osk_quest_is_running(qs, q); /* (the cultists on Solstheim's roads; WICastMagic02/03: words from who stood by; hide-and-seek: found or not; then it stops, and nothing says so) */
    return -1;
}
/* it never has an objective, and stands at the stage that shuts it down (what comes over a house) */
static int sp_shut_down(OskQuestSys *qs, u32 q) {
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, r->stages, 4);
    if (r->objectives.count) return 0;
    for (u32 k = 0; sg && k < r->stages.count; k++) if (sg[k].index && (s32)sg[k].index == osk_quest_get_stage(qs, q)) return (sg[k].flags & OSK_QSTAGE_F_SHUT_DOWN) != 0;
    return 0;
}
static int sp_over(OskQuestSys *qs, u32 q) {
    const int special = sp_special(qs, q);
    if (special >= 0) return special;
    if (osk_quest_is_completed(qs, q)) return 1;
    if (!osk_quest_is_running(qs, q)) /* (offered, never taken, and gone when he left the place: a favour. It comes again) */
        return osk_q_quest_ran(qs, q) && ((qs->qrows[osk_q_index(qs, q)].flags & OSK_QUST_F_RUN_ONCE) || sp_book(qs, q).shown || sp_shut_down(qs, q));
    if (osk_quest_get_stage(qs, q) <= 0) return 0;
    const SpBook k = sp_book(qs, q);
    return !k.open && !k.completes && k.last;
}
static void sp_log_over(OskQuestSys *qs, u32 q) {
    const SpBook b = sp_book(qs, q);
    OSK_LOGI("side: OVER %s stage %d completed %d shown %u open %u completes %d last %d failed %d", osk_quest_edid(qs, q), osk_quest_get_stage(qs, q), osk_quest_is_completed(qs, q) || sp_special(qs, q) == 1, (unsigned)b.shown,
             (unsigned)b.open, b.completes, b.last, (qs->qstate[osk_q_index(qs, q)].flags & QS_FAILED) != 0);
}
/* every quest with objectives as it begins and as it is over: the runner (scripts/side_quests.py) counts them all */
static u8 g_sp_was[8192]; /* 1 runs, 2 over, 4 it began in this run */
static u32 g_sp_round; /* the quest asked for was completed and has begun anew */
static void sp_watch(OskQuestSys *qs) {
    static int nth;
    static u32 again;
    if (!nth) again = qs->ndone_again;
    for (; again != qs->ndone_again; again++) {
        const u32 q = qs->done_again[again % 8];
        const int qi = osk_q_index(qs, q);
        if (q == g_sp_round || qi < 0 || (u32)qi >= sizeof g_sp_was || (g_sp_was[qi] & 2)) continue; /* (it was seen as over) */
        OSK_LOGI("side: OVER %s stage 0 completed 1 (and offered again)", osk_quest_edid(qs, q));
        g_sp_was[qi] &= ~1u;
        if (SP.nline == 1 && SP.line[0] == q) g_sp_round = q;
    }
    if (nth++ % 15) return;
    for (u32 i = 0; i < qs->nquest && i < sizeof g_sp_was; i++) {
        if (!qs->qrows[i].objectives.count) continue;
        const u32 q = qs->qkeys[i];
        const u8 now = (osk_quest_is_running(qs, q) ? 1 : 0) | (sp_over(qs, q) ? 2 : 0), was = g_sp_was[i] & 3;
        if (nth == 1) { g_sp_was[i] = now; continue; }
        if ((now & 1) && !(was & 1)) OSK_LOGI("side: BEGINS %s", osk_quest_edid(qs, q)), g_sp_was[i] |= 4;
        if ((now & 2) && !(was & 2)) sp_log_over(qs, q);
        g_sp_was[i] = (g_sp_was[i] & 4) | now;
    }
}
/* the job he was given instead (one of the Companions', whichever they had): begun in this run, an objective open */
static u32 sp_job(OskQuestSys *qs, u32 not) {
    for (u32 i = 0; i < qs->nquest && i < sizeof g_sp_was; i++) {
        const u32 q = qs->qkeys[i];
        if (g_sp_was[i] != 5 || q == not || dep_skipped(q)) continue;
        if (not >> 24 == 4u && q >> 24 != 4u) continue; /* (nothing on Solstheim waits for a job in Skyrim) */
        const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, qs->qrows[i].objectives, 8);
        for (u32 k = 0; o && k < qs->qrows[i].objectives.count; k++) {
            const int st = osk_quest_objective_state(qs, q, o[k].index);
            if (st > 0 && (st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) return q;
        }
    }
    return 0;
}
/* A job that comes again and again (a Companion's, a thief's) and was done or dropped before this run began: he does it anew */
static int g_sp_again = -1;
static int sp_shown(OskQuestSys *qs, u32 q) { return sp_book(qs, q).shown != 0; } /* one of its objectives is in the journal */
static int sp_one_over(OskQuestSys *qs, u32 q) {
    if (g_sp_round == q) return 1;
    if (sp_special(qs, q) >= 0) return sp_special(qs, q);
    const int again = !(qs->qrows[osk_q_index(qs, q)].flags & OSK_QUST_F_RUN_ONCE);
    if (g_sp_again < 0) g_sp_again = sp_over(qs, q) && again ? 2 : 0; /* 2: that was before this run */
    /* (offered, not taken, gone: a Companion's job when he comes back to Whiterun. That was none yet) */
    if (osk_quest_is_running(qs, q) && !osk_quest_is_completed(qs, q)) g_sp_again = again && !sp_shown(qs, q);
    return (!g_sp_again || (g_sp_again == 1 && (sp_shown(qs, q) || osk_quest_is_completed(qs, q)))) && sp_over(qs, q);
}
static int sp_line_over(OskQuestSys *qs, u32 q) { /* OSK_SIDE_ROUNDS=2: played twice (each of the twins is cured) */
    static int left = -1;
    if (left < 0) left = getenv("OSK_SIDE_ROUNDS") ? atoi(getenv("OSK_SIDE_ROUNDS")) : 1;
    if (!sp_one_over(qs, q)) return 0;
    if (left <= 1) return 1;
    left--, g_sp_round = 0, g_sp_again = 1;
    return 0;
}
/* OSK_SIDE_SKIP=1: the quests of the line are his errands in one hold: one he cannot do does not keep him from the next */
static u32 g_sp_left; /* bit per quest of the line: given up */
static int sp_left(u32 q) {
    for (u32 i = 0; i < SP.nline; i++) if (SP.line[i] == q) return (int)(g_sp_left >> i & 1u);
    return 0;
}
static int sp_give_up(OskQuestSys *qs) {
    if (!getenv("OSK_SIDE_SKIP")) return 0;
    int more = 0;
    for (u32 i = 0; i < SP.nline; i++) {
        if (SP.line[i] == SP.tq) g_sp_left |= 1u << i;
        else more |= !(g_sp_left >> i & 1u) && !sp_over(qs, SP.line[i]);
    }
    return more;
}
static int sp_done(OskQuestSys *qs, u32 q) { return SP.nline && !SP.tq /* its last words are heard out */ && (sp_left(q) || (SP.nline == 1 ? sp_line_over(qs, q) : sp_over(qs, q))); }
static struct { u32 job, n; int begun; } g_small; /* a small job on the way to a great one: Vex's and Delvin's, again and again */
/* Two quests of one node of the story manager: they come by chance, and one keeps the others back (Neloth's errands) */
static int sp_same_node(OskQuestSys *qs, u32 a, u32 b) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.smnd;
    for (u32 i = 0; h && i < h->count; i++) {
        const OskRecSmnd *r = (const OskRecSmnd *)((const u8 *)h + h->rows_offset) + i;
        const u32 *ql = r->type == OSK_SM_QUEST ? osk_rec_list(h, r->quests, 1) : NULL;
        int has = 0;
        for (u32 k = 0; ql && k < r->quests.count; k++) has |= ql[k] == a ? 1 : ql[k] == b ? 2 : 0;
        if (has == 3) return 1;
    }
    return 0;
}
static u32 sp_quest(OskQuestSys *qs, const u32 *line, u32 n) {
    sp_watch(qs);
    u32 tq = 0;
    for (u32 i = 0; i < n && !tq; i++) if (n == 1 ? !sp_line_over(qs, line[i]) : !sp_left(line[i]) && !sp_over(qs, line[i])) tq = line[i];
    if (tq && n > 1 && !osk_quest_is_running(qs, tq))
        for (u32 i = 0; i < n; i++)
            if (line[i] != tq && osk_quest_is_running(qs, line[i]) && !sp_left(line[i]) && !sp_over(qs, line[i]) && sp_same_node(qs, tq, line[i])) { tq = line[i]; break; }
    if (tq == 0xD1444u && osk_quest_is_running(qs, 0x96E71u) && !sp_over(qs, 0x96E71u)) tq = 0x96E71u; /* (the siege's objectives are shown for the war's last battle, too: that is the one to fight) */
    memcpy(SP.line, line, (SP.nline = n < 32 ? n : 32) * 4);
    { /* its last words are heard out first (they give the reward and end it, CWMission03 51): no save is made in a talk either */
        static f32 since, talk;
        const f32 now = qs->fx_clock;
        if (!SP.tq || tq == SP.tq || since > now) since = now, talk = now - 60.f;
        if (osk_dialogue_active()) talk = now;
        if (SP.tq && tq != SP.tq && !sp_left(SP.tq) && (now - since < 4.f || (now - talk < 4.f && now - since < 90.f))) return SP.wq;
    }
    const s32 st = tq ? osk_quest_get_stage(qs, tq) : -1;
    for (u32 i = 0; !tq && SP.tq && i < n; i++) if (n == 1 || !sp_left(line[i])) sp_log_over(qs, line[i]); /* (the run ends here) */
    static u32 run_q, run; /* (one that begins at stage 0 while he sees to another first: his orders are here) */
    const u32 runs = tq && osk_quest_is_running(qs, tq), begun = tq == run_q && runs && !run;
    run_q = tq, run = runs;
    if (tq != SP.tq || st != SP.st || (begun && SP.wq != tq)) SP.tq = SP.wq = tq, SP.st = st, SP.wst = st, g_ndep_skip = 0, sp_new_stage();
    const s32 wst = SP.wq ? osk_quest_get_stage(qs, SP.wq) : -1;
    /* (a job that is done begins anew at once with another place: its stage goes back) */
    if (g_small.job && !g_small.begun && SP.wq != SP.tq) { /* (he asks for it; it was done before, and comes again) */
        if (osk_quest_is_running(qs, g_small.job) && sp_shown(qs, g_small.job) && !sp_over(qs, g_small.job))
            g_small.begun = 1, SP.wq = g_small.job, SP.want = 0, SP.wst = osk_quest_get_stage(qs, SP.wq), sp_new_stage();
        else if (wst != SP.wst) SP.wst = wst, sp_new_stage();
    } else if (SP.wq != SP.tq && (wst < SP.wst || !osk_quest_is_running(qs, SP.wq) || sp_over(qs, SP.wq))) SP.wq = tq, SP.wst = st, sp_new_stage();
    else if (wst != SP.wst) SP.wst = wst, sp_new_stage();
    g_log.quest = SP.wq, g_log.qs = qs;
    side_puzzle_luck(qs, SP.wq);
    return SP.wq;
}
static int sp_busy(OskQuestSys *qs, u32 q) {
    if (q == 0x6F211u) return 0; /* (the lesson waits for the ward) */
    u32 key = 0;
    for (u32 k = 0; k < OSK_Q_MAX_SCENES && !key; k++) {
        if (!qs->scenes[k].scene) continue;
        const OskRecScen *s = qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, qs->scenes[k].scene) : NULL;
        if (s && s->quest == q) key = qs->scenes[k].scene * 31u + (u32)qs->scenes[k].phase + 1u;
    }
    return key ? (int)(key & 0x7FFFFFFFu) | 1 : osk_q_ai_quest_travelling(qs, q) ? 2 : 0;
}
static u32 sp_times(u32 who) {
    for (u32 i = 0; i < SP.ntalked; i++) if (SP.talked[i] == who) return SP.times[i];
    return 0;
}
static void sp_talked_out(u32 who) {
    u32 k = 0;
    while (k < SP.ntalked && SP.talked[k] != who) k++;
    if (k < 64) SP.talked[k] = who, SP.times[k] = 9, SP.ntalked += k == SP.ntalked;
}
static OskSideGoal *g_sp_goal;
static int sp_does(u32 how, u32 ref, u32 item) { /* what the replay's player would do by a call: the app's does it himself */
    u32 w = 0, c = 0;
    if (how == APP_IS_GATE && side_puzzle_leave(g_bot.cell, ref)) return 1;
    if (how == APP_IS_GATE) {
        /* a nameless thing with the two-state script (default2StateActivator): scripts and levers open it, no hand can */
        OskScriptValue v;
        const char *n = osk_quest_ref_name(g_log.qs, ref);
        const u32 id = osk_script_name(g_log.qs->vm, "::ballowinterrupt_var");
        const u32 base = osk_quest_ref_base(g_log.qs, ref);
        if (base == 0x79986u || base == 0x7C274u || base == 0x887F3u) return 1; /* (a trap's works: no one sees them) */
        if (ref == 0x51190u) return 1; /* (the stone of the College's gate: Faralda's, MG01) */
        return (!n || !*n) && id != OSK_SCR_NONE && osk_script_form_get_var(g_log.qs->vm, ref, 0, id, &v) == OSK_OK;
    }
    if (!g_sp_goal) return 0;
    g_sp_goal->how = how, g_sp_goal->ref = ref, g_sp_goal->item = item;
    if (ref && osk_quest_ref_position(g_log.qs, ref, g_sp_goal->pos, &w, &c)) g_sp_goal->world = c ? 0 : w, g_sp_goal->cell = c;
    return 1;
}
static void sp_result(OskQuestSys *qs, const OskSideGoal *g, int ok) {
    if (g->how == OSK_SIDE_TALK && !ok) sp_talked_out(g->ref);
    if ((g->how == OSK_SIDE_USE && ok) || g->how == OSK_SIDE_TAKE) side_puzzle_used(g->ref);
    /* used, and it wants something he has not got (Calcelmo's stone: paper and charcoal, TG06 40): he gets it and comes back */
    if (g->how == OSK_SIDE_USE && ok && bot_cast_ok(0xAC0000u ^ g->ref, 1) && bot_shop(qs, g->ref))
        for (u32 t = 0; t < g_bot.ntried; t++) if (g_bot.tried[t] == g->ref) g_bot.tried[t] = 0;
}
/* OSK_SIDE_VARS="C00.::StoryQuestIsRunning_var,CR05.::IsActive_var": the scripts' variables, each time he thinks (debug) */
static void sp_vars(OskQuestSys *qs) {
    const char *e = getenv("OSK_SIDE_VARS");
    char b[128];
    while (e && *e) {
        const size_t n = strcspn(e, ",");
        snprintf(b, sizeof b, "%.*s", (int)n, e);
        e += n + (e[n] == ',');
        char *dot = strchr(b, '.');
        if (!dot) continue;
        *dot = 0;
        OskScriptValue v = {0};
        const u32 q = osk_replay_find_quest(qs, b);
        const int ok = osk_script_form_get_var(qs->vm, q, 0, osk_script_name(qs->vm, dot + 1), &v) == OSK_OK;
        OSK_LOGI("side: var %s.%s = %s type %d %d (%08x) %g", b, dot + 1, ok ? "" : "none", (int)v.type, (int)v.v.i, (unsigned)v.v.i, (double)v.v.f);
    }
}
/* A line of the quest is for the player's friends only (the Jarl of Falkreath has "more work" for one who has done him a
 * favour, Favor154): the errand the same person has besides, which makes him one. 0 = none. */
static u32 g_sp_asked[32], g_sp_nasked; /* the errands tried for that; anew once he thinks better of the player */
static f32 g_sp_rank;
static u32 sp_friend(OskQuestSys *qs, u32 q, u32 *of) {
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.info;
    const OskRecInfo *in = (const OskRecInfo *)((const u8 *)h + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        const OskRecDial *dl = (const OskRecDial *)osk_rec_find(qs->t.dial, in[i].topic);
        if (!dl || dl->quest != q) continue;
        for (u32 k = 0; k < r->aliases.count; k++) {
            const u32 who = qs->alias_fill[r->aliases.first + k];
            int rank = 0, other = 0;
            if (!who || who == OSK_PLAYER_REF || !bot_is_actor(qs, who) || osk_q_ref_dead(qs, who)) continue;
            const OskCondCtx ctx = {q, who, OSK_PLAYER_REF, NULL, who, 1};
            for (u32 c = 0; c < in[i].cond.count && !other; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, in[i].cond.first + c);
                if (!cd || osk_quest_cond_eval(qs, (OskRecCondRef){in[i].cond.first + c, 1}, &ctx)) continue;
                if (cd->func == OSK_CF_GET_RELATIONSHIP_RANK && cd->value.f > 0.f) rank = 1;
                else other = 1;
            }
            for (u32 j = 0; rank && !other && j < qs->nquest; j++) {
                const u32 f = qs->qkeys[j];
                const u32 *now = osk_q_kv(qs, KV_REL, who, OSK_PLAYER_REF, 0);
                u32 t = 0;
                if ((now ? (f32)*now : 0.f) != g_sp_rank) g_sp_rank = now ? (f32)*now : 0.f, g_sp_nasked = 0;
                while (t < g_sp_nasked && g_sp_asked[t] != f) t++;
                if (f == q || f == SP.tq || !qs->qrows[j].objectives.count || !osk_quest_is_running(qs, f) || t < g_sp_nasked || t >= OSK_ARRAY_COUNT(g_sp_asked)) continue;
                for (u32 a = 0; a < qs->qrows[j].aliases.count; a++)
                    if (qs->alias_fill[qs->qrows[j].aliases.first + a] == who) { g_sp_asked[g_sp_nasked++] = f, *of = who; return f; }
            }
        }
    }
    return 0;
}
/* A Jarl makes nobody his Thane who has not helped people of his hold (FavorJarlsMakeFriends counts them, five in a large
 * one, three in a small one): an errand of one of them who is no friend yet, each person once. 0 = none here now. */
#define SP_HELP_QUEST 0x00087E24u
static u32 g_sp_helped[64], g_sp_nhelped;
static u32 sp_help(OskQuestSys *qs, u32 q, u32 *of) {
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    u32 hold = 0;
    for (u32 k = 0; k < r->aliases.count && !hold; k++) {
        const u32 who = qs->alias_fill[r->aliases.first + k];
        if (who && who != OSK_PLAYER_REF && bot_is_actor(qs, who)) hold = osk_q_crime_faction(qs, who);
    }
    if (getenv("OSK_SIDE_DEBUG")) OSK_LOGI("side: helps in the hold of %08x", (unsigned)hold);
    for (u32 j = 0; hold && j < qs->nquest; j++) {
        const u32 f = qs->qkeys[j];
        const char *n = osk_quest_edid(qs, f);
        if (f == q || f == SP_HELP_QUEST || (strncmp(n, "Favor", 5) && strncmp(n, "Freeform", 8)) || !qs->qrows[j].objectives.count || !osk_quest_is_running(qs, f) || osk_quest_is_completed(qs, f)) continue;
        for (u32 a = 0; a < qs->qrows[j].aliases.count; a++) {
            const u32 who = qs->alias_fill[qs->qrows[j].aliases.first + a];
            const u32 *rank = who ? osk_q_kv(qs, KV_REL, who, OSK_PLAYER_REF, 0) : NULL;
            u32 k = 0;
            if (!who || who == OSK_PLAYER_REF || (rank && (s32)*rank - 1000 > 0) || !bot_is_actor(qs, who) || osk_q_ref_dead(qs, who) || osk_quest_ref_disabled(qs, who) ||
                osk_quest_actor_hostile(qs, who) || osk_q_crime_faction(qs, who) != hold) continue;
            while (k < g_sp_nhelped && g_sp_helped[k] != who) k++;
            if (k < g_sp_nhelped || k >= OSK_ARRAY_COUNT(g_sp_helped)) continue;
            g_sp_helped[g_sp_nhelped++] = *of = who;
            return f;
        }
    }
    return 0;
}
/* who to talk to: one with a line towards the next stage, then one with a line of the quest not heard yet */
static u32 sp_person(OskQuestSys *qs, u32 q) {
    const int qi = osk_q_index(qs, q);
    const OskRecQust *r = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, r->aliases, 16);
    const u32 people = r->aliases.count + g_ntspk;
    u32 best = 0;
    f32 bs = 1e30f;
    for (u32 i = 0; i < people; i++) {
        if (i < r->aliases.count && a[i].kind != OSK_QALIAS_REF) continue;
        const u32 who = i < r->aliases.count ? qs->alias_fill[r->aliases.first + i] : g_tspk[i - r->aliases.count];
        if (!who || who == OSK_PLAYER_REF || (!bot_is_actor(qs, who) && !osk_quest_is_talking_activator(qs, who))) continue;
        if (getenv("OSK_SIDE_DEBUG")) OSK_LOGI("side: %08x dead %d disabled %d hostile %d asked %d", (unsigned)who, osk_q_ref_dead(qs, who), osk_quest_ref_disabled(qs, who), osk_quest_actor_hostile(qs, who), sp_times(who));
        if (osk_q_ref_dead(qs, who) || osk_quest_ref_disabled(qs, who) || osk_quest_actor_hostile(qs, who) || sp_times(who) >= 3) continue;
        if (i >= r->aliases.count && qs->t.npc && osk_q_npc_has_keyword(qs, (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, who)), 0x13798u)) continue; /* (a chicken of Morthal, MS14) */
        if ((who == 0x1B131u && !strcmp(osk_quest_edid(qs, q), "CW02A")) || (who == 0x198BAu && !strcmp(osk_quest_edid(qs, q), "CW02B"))) continue; /* (the crown is not for the other side) */
        int want = 0;
        for (u32 t = 0; t < g_ntgt && !want; t++) want = osk_dialogue_pick_info(g_tgt[t], who) ? 2 : 0;
        if (!want) want = talk_interest(qs, q, who);
        talk_debug(qs, who);
        if (getenv("OSK_STALL_DEBUG")) OSK_LOGI("STALL %s %d: %08x %s wants %d", osk_quest_edid(qs, q), osk_quest_get_stage(qs, q), (unsigned)who, osk_quest_ref_name(qs, who), want);
        f32 p[3];
        u32 w = 0, c = 0;
        if (!want || !osk_quest_ref_position(qs, who, p, &w, &c)) continue;
        const int here = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c);
        const int near = qs->player_location && osk_quest_location_in(qs, osk_q_ref_location(qs, who), qs->player_location);
        const f32 s = (want == 2 ? 0.f : 4e6f) + 8e6f * (f32)sp_times(who) + (here ? fminf(bot_d2(p, g_bot.pos), 1e6f) : near ? 1.5e6f : 2e6f);
        if (s < bs) best = who, bs = s;
    }
    if (!best) return 0;
    u32 k = 0;
    while (k < SP.ntalked && SP.talked[k] != best) k++;
    if (k < 64) SP.talked[k] = best, SP.times[k] = k == SP.ntalked ? 1 : SP.times[k] + 1, SP.ntalked += k == SP.ntalked;
    return best;
}
/* Where a location is: its marker, or somebody placed there (Falkreath has none) */
static u32 sp_place(OskQuestSys *qs, u32 loc) {
    const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc);
    if (!l || l->marker) return l ? l->marker : 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)h + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)h + h->rows_offset);
    for (int out = 1; out >= 0; out--) /* out of doors first */
        for (u32 r = 0; r < h->count; r++) {
            f32 p[3];
            u32 w = 0, c = 0;
            if (rows[r].location != loc || !osk_quest_ref_position(qs, keys[r], p, &w, &c) || (out && c)) continue;
            return keys[r];
        }
    return 0;
}
static u32 s_arrival_loc;
/* The story manager starts the quest when the player comes to a place: the `at_n`-th place that its node `i` asks for */
static int sp_arrival_at(OskQuestSys *qs, u32 q, u32 i, u32 at_n, OskSideGoal *g) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.smnd;
    const u32 *keys = h ? (const u32 *)((const u8 *)h + h->keys_offset) : NULL;
    const OskRecSmnd *rows = h ? (const OskRecSmnd *)((const u8 *)h + h->rows_offset) : NULL;
    u32 nth = 0;
    if (h && i < h->count) {
        const u32 *ql = rows[i].type == OSK_SM_QUEST ? osk_rec_list(h, rows[i].quests, 1) : NULL;
        int listed = 0;
        for (u32 k = 0; ql && k < rows[i].quests.count; k++) listed |= ql[k] == q;
        if (!listed) return 0;
        u32 loc[8], nloc = 0, here[4], nhere = 0, within = 0, yes[4], no[4], ny = 0, nn = 0, evt = 0, node = keys[i];
        const OskRecQcnd *qc = osk_q2_qcnd(qs, q);
        for (int d = 0; d < 17 && (node || !d); d++) { /* the quest's own event conditions, then the nodes up to the event */
            const OskRecSmnd *s = d ? (const OskRecSmnd *)osk_rec_find(h, node) : NULL;
            const OskRecCondRef cr = d ? (s ? s->cond : (OskRecCondRef){0, 0}) : qc ? qc->event : (OskRecCondRef){0, 0};
            if (d && !s) break;
            for (u32 c = 0; c < cr.count; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, cr.first + c);
                if (!cd) continue;
                const int l2 = cd->func == OSK_CF_GET_EVENT_DATA && (cd->param1 >> 16) == ('L' | ('2' << 8)), on = cd->op == OSK_COND_EQ && cd->value.f == 1.f;
                const int off = cd->op == OSK_COND_EQ && cd->value.f == 0.f, lctn = osk_q_fdir(qs, cd->param2) == OSK_FOURCC('L', 'C', 'T', 'N');
                if (l2 && !(cd->param1 & 0xFFFFu) && on && lctn && nloc < 4) loc[nloc++] = cd->param2;
                else if (l2 && (cd->param1 & 0xFFFFu) == 3 && on && ny < 4) yes[ny++] = cd->param2;
                else if (l2 && (cd->param1 & 0xFFFFu) == 3 && off && nn < 4) no[nn++] = cd->param2;
                else if (cd->func == OSK_CF_GET_IN_CURRENT_LOC && on && osk_q_fdir(qs, cd->param1) == OSK_FOURCC('L', 'C', 'T', 'N') && nhere < 4) here[nhere++] = cd->param1;
            }
            if (s && s->type == OSK_SM_EVENT) { evt = s->event; break; }
            node = d ? s->parent : keys[i];
        }
        if (evt != OSK_FOURCC('C', 'L', 'O', 'C') || !qs->t.lctn) return 0;
        if (ny && nhere) within = here[0]; /* (some place of a kind in that region) */
        else for (u32 k = 0; k < nhere; k++) loc[nloc++] = here[k];
        const OskRecTableHeader *lh = (const OskRecTableHeader *)qs->t.lctn;
        const u32 *lk = (const u32 *)((const u8 *)lh + lh->keys_offset);
        for (u32 k = 0; k < lh->count; k++) {
            const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, lk[k]);
            int ok = l && l->marker != 0;
            if (nloc) for (u32 j = ok = 0; j < nloc; j++) ok |= loc[j] == lk[k] && l;
            else {
                if (!ny && !within) ok = 0;
                if (ok && within) ok = lk[k] != within && osk_quest_location_in(qs, lk[k], within);
                const u32 *kw = l ? osk_rec_list(qs->t.lctn, l->keywords, 1) : NULL;
                for (u32 y = 0; ok && y < ny + nn; y++) {
                    int has = 0;
                    for (u32 m = 0; m < l->keywords.count; m++) has |= kw[m] == (y < ny ? yes[y] : no[y - ny]);
                    ok = y < ny ? has : !has;
                }
            }
            u32 w = 0, c = 0;
            const u32 at = ok ? sp_place(qs, lk[k]) : 0;
            if (!at || !osk_quest_ref_position(qs, at, g->pos, &w, &c) || nth++ < at_n) continue;
            g->how = OSK_SIDE_VISIT, g->ref = at, g->world = c ? 0 : w, g->cell = c;
            s_arrival_loc = lk[k];
            return 1;
        }
    }
    return 0;
}
/* The first place of each of its nodes (a bounty has one for each hold), then their second ones ... */
static int sp_arrival(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    const u32 n = qs->t.smnd ? ((const OskRecTableHeader *)qs->t.smnd)->count : 0;
    u32 nth = 0, nodes = 0;
    for (u32 i = 0; i < n; i++) nodes += (u32)sp_arrival_at(qs, q, i, 0, g);
    for (u32 round = 0; round < 6u && SP.sm_i < (nodes > 3u ? 5u * nodes : 6u); round++) {
        int any = 0;
        for (u32 i = 0; i < n; i++) {
            if (!sp_arrival_at(qs, q, i, round, g)) continue;
            any = 1;
            if (nth++ < SP.sm_i) continue;
            SP.sm_i++;
            OSK_LOGI("side: %s begins on arrival: to %s (%08x)", osk_quest_edid(qs, q), osk_quest_location_name(qs, s_arrival_loc), (unsigned)s_arrival_loc);
            return 1;
        }
        if (!any) break;
    }
    return 0;
}
/* ... or another quest does, that begins on arrival (Geirmund's sons: a quest of the place starts the one in the journal) */
static int sp_arrival_of(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    if (sp_arrival(qs, q, g)) return 1;
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, r->stages, 4);
    for (s32 k = -1; sg && k < (s32)r->stages.count; k++) {
        const OskStageSetter *set[32];
        const u32 n = osk_setters_find(q, k < 0 ? OSK_SETTER_START : sg[k].index, set, 32);
        for (u32 i = 0; i < n; i++)
            if (set[i]->form_kind == OSK_SCR_BK_QUST && set[i]->form != q && !osk_quest_is_running(qs, set[i]->form) && sp_arrival(qs, set[i]->form, g)) return 1;
    }
    return 0;
}
/* The place that starts it has seen him and nothing came of it (MS11 counts his visits to Windhelm, and wants the fourth or a
 * later one at night): away and back, five times more, the later ones after dark */
static int sp_come_again(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static u32 of, n, home;
    const u32 sm = SP.sm_i;
    if (of != q) {
        of = q, n = 0, home = 0;
        SP.sm_i = 0;
        const int one = sp_arrival_of(qs, q, g);
        const OskSideGoal first = *g;
        if (one && !sp_arrival_of(qs, q, g)) home = first.ref; /* (one place alone starts it) */
        SP.sm_i = sm;
        memset(g, 0, sizeof *g);
    }
    if (!home || n >= 11) return 0;
    const f32 now = osk_quest_global(qs, 0x38u);
    if (n >= 5 && (n & 1u) && now >= 6.f && now < 19.5f) {
        g->how = OSK_SIDE_WAIT, g->hours = 20.f - now;
        return 1;
    }
    u32 at = home, w = 0, c = 0;
    if (!(n & 1u)) { /* away: Whiterun, or Riverwood */
        const u32 there = qs->player_location;
        at = sp_place(qs, there && osk_quest_location_in(qs, there, 0x18A56u) ? 0x13163u : 0x18A56u);
        if (at == home) at = sp_place(qs, 0x13163u);
    }
    n++;
    if (!at || !osk_quest_ref_position(qs, at, g->pos, &w, &c)) return 0;
    g->how = OSK_SIDE_VISIT, g->ref = at, g->world = c ? 0 : w, g->cell = c;
    OSK_LOGI("side: %s has not begun: %s (%u)", osk_quest_edid(qs, q), at == home ? "to the place again" : "away for a while", (unsigned)n);
    return 1;
}
static int sp_unique(OskQuestSys *qs, u32 ref) { /* somebody by name (and not one of the spriggans that lie in wait) */
    const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, ref)) : NULL;
    return n && (n->acbs_flags & 0x20u);
}
/* The journal says whom to kill: that, and no talk first (DB06: he chatted with Gaius Maro for a minute, then went home). */
/* On his knees for good, and his script waits for a hand instead of a blow (Ildari's heart stone, DLC2TT2). */
static int sp_knees(OskQuestSys *qs, u32 ref) {
    return qs && ref && osk_quest_actor_bleeding(qs, ref) && (osk_quest_actor_state(qs, ref) & OSK_QAS_NO_BLEEDOUT_RECOVERY) &&
           osk_script_handles(qs->vm, osk_script_obj(ref, 0), osk_script_name(qs->vm, "onactivate"));
}
static u32 sp_kill(OskQuestSys *qs, u32 q) {
    static const char *const kill[] = {"Kill ", "Assassinate ", "Slay ", "Murder ", "Execute ", "Defeat ", "Eliminate ", "Destroy ", "Clear "};
    OskQuestTarget tg[8];
    const u32 n = bot_targets(qs, q, tg, 8);
    for (u32 i = 0; i < n; i++) {
        char say[128] = "";
        if (!tg[i].alias_ref || !bot_is_actor(qs, tg[i].alias_ref) || osk_quest_ref_dead(qs, tg[i].alias_ref) || osk_quest_ref_disabled(qs, tg[i].alias_ref)) continue;
        osk_quest_objective_text(qs, tg[i].quest, tg[i].objective, say, sizeof say);
        for (u32 k = 0; k < OSK_ARRAY_COUNT(kill); k++)
            if ((!strncmp(say, kill[k], strlen(kill[k])) || (osk_quest_actor_hostile(qs, tg[i].alias_ref) && !bot_spares(qs, tg[i].alias_ref) /* (Paratus, singed by the flames: he can't be killed and comes round) */)) && bot_cast_ok(tg[i].alias_ref ^ 0x4B1Cu, 2)) return tg[i].alias_ref;
    }
    /* "Clear out Moss Mother Cavern." and no marker: those of the quest who are against him */
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, r->objectives, 8);
    int hunt = 0;
    for (u32 i = 0; o && osk_quest_is_running(qs, q) && i < r->objectives.count; i++) {
        const int st = osk_quest_objective_state(qs, q, o[i].index);
        char say[128] = "";
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        osk_quest_objective_text(qs, q, o[i].index, say, sizeof say);
        for (u32 k = 0; k < OSK_ARRAY_COUNT(kill); k++) hunt |= !strncmp(say, kill[k], strlen(kill[k]));
    }
    for (u32 i = 0; hunt && i < r->aliases.count; i++) {
        const u32 f = qs->alias_fill[r->aliases.first + i];
        if (f && f != OSK_PLAYER_REF && bot_is_actor(qs, f) && !osk_quest_ref_dead(qs, f) && !osk_quest_ref_disabled(qs, f) && (osk_quest_actor_hostile(qs, f) || !sp_unique(qs, f)) && bot_cast_ok(f ^ 0x4B1Cu, 2)) return f;
    }
    return 0;
}
/* ... when he is a level up (Potema stirs after Wolfskull Cave, but not while he is in Solitude, MS06): he practises, elsewhere */
static int sp_level(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static u32 of, n;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.smnd;
    const u32 *keys = h ? (const u32 *)((const u8 *)h + h->keys_offset) : NULL;
    const OskRecSmnd *s = NULL;
    for (u32 i = 0; keys && i < h->count && !s; i++) {
        const OskRecSmnd *r = (const OskRecSmnd *)((const u8 *)h + h->rows_offset) + i;
        const u32 *ql = r->type == OSK_SM_QUEST ? osk_rec_list(h, r->quests, 1) : NULL;
        for (u32 k = 0; ql && k < r->quests.count; k++) if (ql[k] == q) s = r;
    }
    u32 at = 0, w = 0, c = 0;
    for (int d = 0; s && s->type != OSK_SM_EVENT && d < 17; d++) {
        for (u32 i = 0; i < s->cond.count; i++) {
            const OskRecCond *cd = osk_quest_cond_at(qs, s->cond.first + i);
            if (cd && cd->func == OSK_CF_GET_IN_CURRENT_LOC && cd->op == OSK_COND_NE && cd->value.f == 1.f && qs->player_location &&
                (qs->player_location == cd->param1 || osk_quest_location_in(qs, qs->player_location, cd->param1))) at = sp_place(qs, 0x18A56u); /* Whiterun */
        }
        s = (const OskRecSmnd *)osk_rec_find(h, s->parent);
    }
    if (!s || s->type != OSK_SM_EVENT || s->event != OSK_FOURCC('L', 'E', 'V', 'L')) return 0;
    if (of != q) of = q, n = 0;
    if (n++ >= 6) return 0;
    if (at && osk_quest_ref_position(qs, at, g->pos, &w, &c)) g->how = OSK_SIDE_VISIT, g->ref = at, g->world = c ? 0 : w, g->cell = c;
    else g->how = OSK_SIDE_PRACTISE;
    OSK_LOGI("side: %s begins with a new level: %s", osk_quest_edid(qs, q), at ? "away from here first" : "NOTE: practises until he has one");
    return 1;
}
/* The story manager starts the quest when the player has made something (the smiths' lessons): what, and the nearest bench
 * for it. Potions: two things that go together are bought first (he trades nowhere). */
static char g_sp_root[512];
static int sp_craft_at(u32 furniture, u32 item) { return side_craft(g_sp_root, furniture, item); }
static int sp_craft(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.smnd;
    const OskRecQcnd *qc = osk_q2_qcnd(qs, q);
    const OskRecSmnd *s = NULL;
    for (u32 i = 0; h && qc && i < h->count && !s; i++) { /* its node's event */
        const OskRecSmnd *r = (const OskRecSmnd *)((const u8 *)h + h->rows_offset) + i;
        const u32 *ql = r->type == OSK_SM_QUEST ? osk_rec_list(h, r->quests, 1) : NULL;
        for (u32 k = 0; ql && k < r->quests.count; k++) if (ql[k] == q) s = r;
    }
    for (int d = 0; s && s->type != OSK_SM_EVENT && d < 17; d++) s = (const OskRecSmnd *)osk_rec_find(h, s->parent);
    if (!s || s->type != OSK_SM_EVENT || s->event != OSK_FOURCC('C', 'R', 'F', 'T')) return 0;
    u32 kw = 0, item = 0;
    for (u32 c = 0; c < qc->event.count; c++) {
        const OskRecCond *cd = osk_quest_cond_at(qs, qc->event.first + c);
        if (!cd) continue;
        if (cd->func == OSK_CF_HAS_KEYWORD && cd->run_on == OSK_COND_RUN_EVENT_DATA) kw = cd->param1;
        if (cd->func == OSK_CF_GET_EVENT_DATA) item = cd->param2;
    }
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    f32 best = 1e30f;
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const u32 ref = cells[c]->refs[i].form_id, base = cells[c]->refs[i].base_form_id;
            OskRecFurn f;
            const f32 *p = cells[c]->refs[i].pos;
            if (!ui_row("UFRN", base, &f, sizeof f) || f.sleep || (kw && !osk_q_form_has_keyword(qs, base, kw)) || osk_quest_ref_disabled(qs, ref)) continue;
            int makes = !item && (f.bench == OSK_BENCH_ALCHEMY || f.bench == OSK_BENCH_ALCHEMY2);
            u32 all[64];
            const u32 nall = osk_rec_lookup_list(ui_tab("UFRN"), f.keywords, 1, all, 64);
            const OskRecLookup *t = ui_tab("COBJ");
            for (u32 k = 0; item && t && k < t->hdr.count && !makes; k++) {
                OskRecCobj r;
                if (!osk_rec_lookup_row_at(t, k, &r, sizeof r) || r.created != item) continue;
                for (u32 b = 0; b < nall; b++) makes |= r.bench == all[b];
            }
            if (!makes || bot_d2(p, g_bot.pos) >= best) continue;
            best = bot_d2(p, g_bot.pos);
            g->how = OSK_SIDE_CRAFT, g->ref = ref, g->item = item, g->world = g_bot.world, g->cell = g_bot.cell;
            const f32 *mid = cells[c]->refs[i].sphere; /* (the crosshair goes 20 units over it: the middle of what is drawn) */
            g->pos[0] = mid[0], g->pos[1] = mid[1], g->pos[2] = fminf(mid[2], p[2] + 80.f) - 20.f;
        }
    if (best > 1e29f || !bot_cast_ok(g->ref ^ item, 2)) { memset(g, 0, sizeof *g); return 0; }
    if (!item && osk_inv_count(osk_inv_player(), 0x4B0BAu) + osk_inv_count(osk_inv_player(), 0x4DA25u) < 2) {
        OSK_LOGI("side: NOTE: buys wheat and blisterwort");
        osk_inv_add(osk_inv_player(), 0x4B0BAu, 1, 0), osk_inv_add(osk_inv_player(), 0x4DA25u, 1, 0);
    }
    return 1;
}
/* He stands before a door that opens only with its key (the Oculory, mg06 30): where the key is. One a quest put into a chest
 * or on somebody first, then what lies about and what is in the chests and on the bodies of the cells that are loaded. */
static u32 s_sp_barred; /* the door he has just stood before in vain */
static void sp_barred(u32 door) { s_sp_barred = door; }
static int sp_key_at(OskQuestSys *qs, OskSideGoal *g, u32 key, u32 from, const f32 *pos) {
    u32 w = g_bot.world, c = g_bot.cell;
    f32 p[3];
    if (osk_quest_ref_disabled(qs, from) || (bot_is_actor(qs, from) && !osk_quest_ref_dead(qs, from) && !osk_quest_actor_hostile(qs, from))) return 0; /* (no friend's pocket) */
    if (!osk_quest_ref_position(qs, from, p, &w, &c)) {
        if (!pos) return 0;
        memcpy(p, pos, 12), w = g_bot.world, c = g_bot.cell;
    }
    g->how = OSK_SIDE_LOOT, g->ref = from, g->item = key, g->world = c ? 0 : w, g->cell = c, memcpy(g->pos, p, 12);
    return 1;
}
/* In a cell no door leads to, and he is not there: nobody but the makers gets in. */
static int sp_store_room(OskQuestSys *qs, u32 ref) {
    f32 p[3];
    u32 w = 0, c = 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
    if (!h || !osk_quest_ref_position(qs, ref, p, &w, &c) || !c || c == g_bot.cell) return 0;
    const OskRecDoor *d = (const OskRecDoor *)((const u8 *)h + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) if (d[i].dest_cell == c) return 0;
    return 1;
}
/* A door no key opens, shut by a quest (Riften's gates, until the guard at the north one has had his say): that quest first */
static u32 sp_gate_prop(OskQuestSys *qs, u32 form, u32 want) { /* the quest in a property of the form's scripts; with `want`: 1 if one holds that */
    const void *bind = osk_quest_bindings(qs);
    const OskScrBindForm *bf = bind ? osk_script_bindings_find(bind, form) : NULL;
    const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)bind + bf->attach_off) : NULL;
    for (u32 k = 0; bf && k < bf->attach_count; k++) {
        const OskScrBindProp *p = (const OskScrBindProp *)((const u8 *)bind + at[k].prop_off);
        for (u32 i = 0; i < at[k].prop_count; i++) {
            if (p[i].value.type != OSK_SCR_T_OBJECT) continue;
            if (want ? p[i].value.v.u == want : osk_q_index(qs, p[i].value.v.u) >= 0) return want ? 1u : p[i].value.v.u;
        }
    }
    return 0;
}
static u32 sp_gate_quest(OskQuestSys *qs, u32 door) { /* 0: none that runs, or he has been to it for this one before */
    static u32 of, q;
    if (of != door) {
        const u32 other = osk_quest_door_partner(qs, door);
        of = door, q = sp_gate_prop(qs, door, 0);
        if (!q && other) q = sp_gate_prop(qs, other, 0);
        for (u32 i = 0; !q && i < qs->nquest; i++)
            if (osk_quest_is_running(qs, qs->qkeys[i]) && sp_gate_prop(qs, qs->qkeys[i], door)) q = qs->qkeys[i];
    }
    return q && q != SP.tq && q != SP.wq && osk_quest_is_running(qs, q) && !dep_skipped(q) ? q : 0;
}
static int sp_gate(OskQuestSys *qs, OskSideGoal *g) {
    const u32 door = s_sp_barred, q = door ? sp_gate_quest(qs, door) : 0;
    s_sp_barred = 0;
    if (!q) return 0;
    OSK_LOGI("side: door %08x is shut by %s: that first", (unsigned)door, osk_quest_edid(qs, q));
    SP.wq = q, SP.wst = osk_quest_get_stage(qs, q), SP.want = 0;
    if (g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = q;
    sp_new_stage();
    g->how = OSK_SIDE_DID;
    return 1;
}
static u32 sp_targets(OskQuestSys *qs, u32 q, OskQuestTarget *t, u32 cap);
/* The Greybeards send him to a word in any of the old places, each with a story of its own that opens the way to it: that first */
static int sp_tale(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    const int hunt = g_bot.cell == 0xA9194u && !strncmp(osk_quest_edid(qs, q), "WE100Obj", 8); /* (the treasure of Rebel's Cairn lies in Red Eagle's tomb, which his sword opens) */
    static const u32 scrolls[] = {0x0200284Fu, 0x02002850u, 0x2D512u}; /* DLC1VQElder: the scroll in the Soul Cairn (DLC1VQ04, 05), the one Septimus knows of (DA04) */
    for (u32 i = 0; q == 0x02005DA9u && SP.wq == SP.tq && osk_quest_get_stage(qs, q) >= 10 && osk_quest_get_stage(qs, q) < 40 && i < OSK_ARRAY_COUNT(scrolls); i++) {
        const u32 o = scrolls[i];
        if (sp_over(qs, o) || (o == 0x2D512u && osk_inv_count(osk_inv_player(), 0x2D513u))) continue;
        OSK_LOGI("side: a scroll is still wanted: %s first", osk_quest_edid(qs, o));
        SP.wq = o, SP.wst = osk_quest_get_stage(qs, o), SP.want = 0;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return 1;
    }
    if ((q != 0xE76DEu && !hunt) || !g_bot.cell || SP.wq != SP.tq) return 0;
    for (u32 i = 0; i < qs->nquest; i++) {
        const u32 o = qs->qkeys[i];
        if (hunt ? o != 0xC1ACCu || sp_over(qs, o) || dep_skipped(o) : o == q || strncmp(osk_quest_edid(qs, o), "dun", 3) || !osk_quest_is_running(qs, o) || dep_skipped(o)) continue;
        OskQuestTarget t[8];
        u32 n = hunt ? 0 : sp_targets(qs, o, t, 8), here = (u32)hunt;
        for (u32 k = 0; k < n; k++) here |= t[k].cell == g_bot.cell;
        if (!here) continue;
        OSK_LOGI("side: this place has a story of its own, %s: that first", osk_quest_edid(qs, o));
        SP.wq = o, SP.wst = osk_quest_get_stage(qs, o), SP.want = 0;
        if (g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = o;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return 1;
    }
    return 0;
}
static int sp_key(OskQuestSys *qs, OskSideGoal *g) {
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    u32 key = 0, door = 0;
    f32 best = 450.f * 450.f;
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const u32 ref = cells[c]->refs[i].form_id;
            const f32 d = bot_d2(cells[c]->refs[i].pos, g_bot.pos);
            OskRecLock l;
            s32 lv = 0;
            if (d * d >= best || !ui_row("ULCK", ref, &l, sizeof l) || !l.key || !osk_quest_ref_lock(qs, ref, &lv) || (lv > 0 ? lv : (s32)l.level) <= 100 || osk_inv_count(osk_inv_player(), l.key) > 0) continue;
            best = d * d, key = l.key, door = ref;
        }
    if (!key || !bot_cast_ok(door ^ key, 3)) return 0;
    for (u32 q = 0; q < qs->nquest; q++) for (u32 a = 0; a < qs->qrows[q].aliases.count; a++) {
        const u32 it = qs->alias_fill[qs->qrows[q].aliases.first + a], in = it && osk_q_ref_base(qs, it) == key ? osk_q_ref_container(qs, it) : 0;
        if (in && in != OSK_PLAYER_REF && sp_key_at(qs, g, key, in, NULL)) goto found;
    }
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i < cells[c]->ref_count; i++) {
            const OskCellRef *r = &cells[c]->refs[i];
            if (r->base_form_id == key && !osk_witems_is_taken(r->form_id)) {
                g->how = OSK_SIDE_TAKE, g->ref = r->form_id, g->world = g_bot.world, g->cell = g_bot.cell, memcpy(g->pos, r->pos, 12);
                goto found;
            }
            if (((r->flags & OSK_REFF_CONTAINER) || bot_is_actor(qs, r->form_id)) && osk_q_item_count(qs, r->form_id, key) > 0 && sp_key_at(qs, g, key, r->form_id, r->pos)) goto found;
        }
    OSK_LOGI("side: NOTE: door %08x wants key %08x, nowhere near", (unsigned)door, (unsigned)key);
    return 0;
found:
    OSK_LOGI("side: door %08x wants key %08x: from %08x", (unsigned)door, (unsigned)key, (unsigned)g->ref);
    return 1;
}
/* Can that setter start quest q? What the quest itself says and does it does only while it runs. */
static int sp_from_outside(OskQuestSys *qs, u32 q, const OskStageSetter *s) {
    if (s->form == q) return 0;
    const OskRecInfo *in = qs->t.info ? (const OskRecInfo *)osk_rec_find(qs->t.info, s->form) : NULL;
    const OskRecDial *d = in && qs->t.dial ? (const OskRecDial *)osk_rec_find(qs->t.dial, in->topic) : NULL;
    return !d || d->quest != q;
}
/* Does anything in the records or scripts start it, or set a stage after this one? */
static int sp_reachable(OskQuestSys *qs, u32 q) {
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, r->stages, 4);
    const int on = osk_quest_is_running(qs, q);
    const OskStageSetter *set[24];
    if (osk_setters_find(q, on ? OSK_SETTER_END : OSK_SETTER_START, set, 1)) return 1;
    for (u32 k = 0; sg && !on && k < r->stages.count; k++) {
        const u32 n = osk_setters_find(q, sg[k].index, set, OSK_ARRAY_COUNT(set));
        for (u32 i = 0; i < n && i < OSK_ARRAY_COUNT(set); i++) if (sp_from_outside(qs, q, set[i])) return 1;
    }
    for (u32 k = 0; on && sg && k < r->stages.count; k++)
        if ((s32)sg[k].index > osk_quest_get_stage(qs, q) && osk_setters_find(q, sg[k].index, set, 1) && !(set[0]->form == q && !strncmp(osk_setters_name(set[0]->func), "fragment_", 9))) return 1;
    if (on) return 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.smnd;
    const OskRecSmnd *rows = h ? (const OskRecSmnd *)((const u8 *)h + h->rows_offset) : NULL;
    for (u32 i = 0; h && i < h->count; i++) {
        const u32 *ql = rows[i].type == OSK_SM_QUEST ? osk_rec_list(h, rows[i].quests, 1) : NULL;
        for (u32 k = 0; ql && k < rows[i].quests.count; k++) if (ql[k] == q) return 1;
    }
    return 0;
}
static int sp_companions_job(OskQuestSys *qs, u32 q) {
    OskScriptValue v = {0};
    return osk_script_form_get_var(qs->vm, q, 0, osk_script_name(qs->vm, "::IsRegistered_var"), &v) == OSK_OK;
}
/* He won a fist fight: the one on the ground gets up and gives in to him, and whoever has walked off by then has not won */
static int sp_beaten(OskQuestSys *qs, OskSideGoal *g) {
    static u32 n;
    const s32 st = osk_quest_is_running(qs, 0x47AE6u) ? osk_quest_get_stage(qs, 0x47AE6u) : 0; /* DGIntimidateQuest */
    if (st < 15 || st >= 100) return n = 0;
    if (++n > 10u) return 0;
    g->how = OSK_SIDE_WAIT, g->secs = 5.f;
    return 1;
}
/* Whoever has taken a job of the Companions gets no other from any of them until it is done (their script shuts the rest): that first */
static int sp_job_taken(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    OskScriptValue v = {0};
    if (SP.wq != SP.tq || !sp_companions_job(qs, q) || sp_shown(qs, q)) return 0;
    for (u32 i = 0; i < qs->nquest; i++) {
        const u32 o = qs->qkeys[i];
        if (o == q || !osk_quest_is_running(qs, o) || !sp_companions_job(qs, o) || !sp_shown(qs, o) || dep_skipped(o)) continue;
        if (osk_script_form_get_var(qs->vm, o, 0, osk_script_name(qs->vm, "::IsAccepted_var"), &v) != OSK_OK || !v.v.i) continue;
        OSK_LOGI("side: %s: he has taken %s: that first", osk_quest_edid(qs, q), osk_quest_edid(qs, o));
        if (g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = o;
        SP.wq = o, SP.wst = osk_quest_get_stage(qs, o), SP.want = 0, sp_new_stage(), g->how = OSK_SIDE_DID;
        return 1;
    }
    return 0;
}
/* The Companions have two jobs each at a time, the one they offer and the one after that; each time the player comes to Whiterun
 * (after their third quest: to any place) the first goes and the next is drawn. He goes to Dawnstar and back, or in at Jorrvaskr's
 * door and out again, until somebody there has the one he wants. */
static int sp_job_draw(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static u32 n;
    OskScriptValue v = {0};
    if (!sp_companions_job(qs, q)) return 0;
    /* Aela's against the Silver Hand: the one she has now, then the next */
    if (q == 0x25252u && !sp_shown(qs, q) && osk_quest_get_stage(qs, 0x1CEF5u) > 0) return 0; /* (two others were hers to give, and the story goes on: another game) */
    if (SP.wq == SP.tq && !sp_shown(qs, q) && (q == 0x25252u || q == 0x9D6FCu || q == 0x9D700u) && osk_script_form_get_var(qs->vm, 0x4B2D9u, 0, osk_script_name(qs->vm, "::AelaCurrentQuest_var"), &v) == OSK_OK) {
        const u32 o = v.type == OSK_SCR_T_OBJECT ? v.v.u : 0;
        if (o == q || o == 0x25252u || o == 0x9D6FCu || o == 0x9D700u) {
            if (o != q) OSK_LOGI("side: %s: Aela has %s: that first", osk_quest_edid(qs, q), osk_quest_edid(qs, o));
            if (o != q) SP.wq = o, SP.wst = osk_quest_get_stage(qs, o), SP.want = 0, sp_new_stage(), g->how = OSK_SIDE_DID;
            else {
                u32 w = 0, c = 0;
                if (!osk_quest_ref_position(qs, 0x1A697u, g->pos, &w, &c)) return 0;
                g->how = OSK_SIDE_TALK, g->ref = 0x1A697u, g->item = 1, g->world = c ? 0 : w, g->cell = c;
            }
            return 1;
        }
    }
    const int off = osk_script_form_get_var(qs->vm, q, 0, osk_script_name(qs->vm, "::IsActive_var"), &v) != OSK_OK || !v.v.i, on = osk_quest_is_running(qs, q);
    const u32 giver = on ? osk_quest_alias_ref(qs, q, 0) : 0;
    const int any = osk_quest_is_completed(qs, 0x1CEF4u) && !osk_quest_is_running(qs, 0x1CEF5u);
    if (getenv("OSK_SIDE_DEBUG")) OSK_LOGI("side: job on %d off %d any %d giver %08x in %08x, he in %08x, times %u", on, off, any, (unsigned)giver, giver ? (unsigned)osk_q_ref_location(qs, giver) : 0u, (unsigned)qs->player_location, (unsigned)n);
    if ((on && (sp_shown(qs, q) || (!off && (!any || osk_q_ref_location(qs, giver) == qs->player_location)))) || n >= 80) return 0;
    if (!any) {
        const int in = qs->player_location && osk_quest_location_in(qs, qs->player_location, 0x18A56u);
        const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, in ? 0x18A50u : 0x18A56u);
        u32 w = 0, c = 0;
        if (!l || !l->marker || !osk_quest_ref_position(qs, l->marker, g->pos, &w, &c)) return 0;
        n++, g->how = OSK_SIDE_VISIT, g->ref = l->marker, g->world = c ? 0 : w, g->cell = c;
        return 1;
    }
    const OskRecDoor *hall = qs->t.door ? (const OskRecDoor *)osk_rec_find(qs->t.door, 0x41248u) : NULL; /* Jorrvaskr's */
    u32 door = 0x41248u, w = 0, c = 0;
    if (hall && osk_quest_ref_position(qs, hall->dest_door, g->pos, &w, &c) && c && c == g_bot.cell) door = hall->dest_door;
    if (!osk_quest_ref_position(qs, door, g->pos, &w, &c)) return 0;
    n++;
    g->how = OSK_SIDE_LEAVE, g->ref = door, g->world = c ? 0 : w, g->cell = c;
    return 1;
}
/* Five small jobs in a town, then its great one; all four of those make him the guild's master */
static int sp_small(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static const u32 kGreat[] = {0x799DFu, 0x799E0u, 0x799E1u, 0x799E2u, 0xD8E40u, 0xD7D69u}, kJob[] = {0x60990u, 0x6098Eu, 0x15D24u, 0x2893Eu, 0x2893Bu, 0x28936u, 0x28922u},
        kAsk[] = {0x2C05Eu, 0x61822u, 0x61374u, 0x2D894u, 0x60965u, 0x1CCFEu, 0x618C9u}; /* "Do you have any bedlam jobs?" ... */
    int great = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kGreat); i++) great |= q == kGreat[i];
    if (!great || SP.wq != SP.tq || osk_quest_is_running(qs, q) || osk_q_quest_ran(qs, q) || g_small.n >= 240u) return 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kGreat); i++) /* (another town's came first) */
        if (kGreat[i] != q && osk_quest_is_running(qs, kGreat[i]) && sp_shown(qs, kGreat[i]) && !sp_over(qs, kGreat[i])) {
            OSK_LOGI("side: %s: first %s", osk_quest_edid(qs, q), osk_quest_edid(qs, kGreat[i]));
            g_small.job = SP.wq = kGreat[i], g_small.begun = 0, SP.wst = osk_quest_get_stage(qs, SP.wq), SP.want = 0;
            sp_new_stage();
            g->how = OSK_SIDE_DID;
            return 1;
        }
    u32 job = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kJob) && !job; i++) if (osk_quest_is_running(qs, kJob[i]) && sp_shown(qs, kJob[i]) && !sp_over(qs, kJob[i])) job = kJob[i]; /* (one he has) */
    if (!job) job = g_small.n % 9u == 8u ? kJob[g_small.n / 9u % OSK_ARRAY_COUNT(kJob)] : kJob[g_small.n & 1u ? 1 : 4]; /* (numbers and burglary are the short ones; each kind has a run of its own too) */
    g_small.job = job, g_small.begun = 0, g_small.n++;
    side_puzzle_anew();
    OSK_LOGI("side: %s: small job %u, %s", osk_quest_edid(qs, q), (unsigned)g_small.n, osk_quest_edid(qs, job));
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kJob); i++)
        if (osk_quest_is_running(qs, kJob[i])) OSK_LOGI("side: ... %s runs, stage %d, shown %d, over %d", osk_quest_edid(qs, kJob[i]), osk_quest_get_stage(qs, kJob[i]), sp_shown(qs, kJob[i]), sp_over(qs, kJob[i]));
    if (osk_quest_is_running(qs, job)) {
        SP.wq = job, SP.wst = osk_quest_get_stage(qs, SP.wq), SP.want = 0;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return 1;
    }
    u32 k = 0;
    while (kJob[k] != job) k++;
    g->how = OSK_SIDE_TALK, g->ref = k == 0 || k == 1 || k == 6 ? 0x1DA41u : 0x28938u, g->item = kAsk[k], g->hours = 0.f; /* Delvin, Vex */
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(qs, g->ref, g->pos, &w, &c)) return 0;
    g->world = c ? 0 : w, g->cell = c;
    return 1;
}
/* The war's next mission is made when he comes (back) to the camp the journal sends him to ("Regain the Pale": its Legate). He
 * goes there, hears what there is, and when that was no order goes to Whiterun and comes again. */
/* A battle of the war: it is won when enough of the other side have fallen. The nearest of them; none about: the next lot
 * comes in a moment. (Left to itself it waits for the trigger of the last barricade.) */
static struct { u32 ref; f32 at; } g_sp_rest[64]; /* (the same soldier comes back again and again: one he went for is let be for a while) */
static int sp_rested(u32 who, f32 now) {
    for (u32 k = 0; k < 64; k++) if (g_sp_rest[k].ref == who && now >= g_sp_rest[k].at && now - g_sp_rest[k].at < 60.f) return 0;
    return 1;
}
static void sp_rest(u32 who, f32 now) {
    u32 old = 0;
    for (u32 k = 0; k < 64; k++) {
        if (g_sp_rest[k].ref == who) { old = k; break; }
        if (g_sp_rest[k].at < g_sp_rest[old].at) old = k;
    }
    g_sp_rest[old].ref = who, g_sp_rest[old].at = now;
}
static int sp_battle(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static f32 waited;
    const char *e = osk_quest_edid(qs, q);
    const int hall = q == 0xD1444u && (osk_quest_get_stage(qs, q) == 150 || osk_quest_get_stage(qs, q) == 305); /* (Ulfric and Galmar, or Tullius and Rikke, at the throne) */
    if ((!hall && strncmp(e, "CWFortSiege", 11) && strcmp(e, "CWSiege") && strcmp(e, "CWSiegeObj") && strcmp(e, "CWAttackCity")) || !osk_quest_is_running(qs, q) || sp_over(qs, q)) return 0;
    if (!strcmp(e, "CWSiegeObj")) q = osk_quest_is_running(qs, 0x87C21u) ? 0x87C21u : 0x954E1u; /* (the soldiers are its battle's) */
    if (!osk_quest_is_running(qs, q)) return 0;
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const u32 own = osk_q_cond_value(qs, OSK_CF_GET_IN_FACTION, OSK_PLAYER_REF, 0x2BF9Au, 0) > 0.f ? 0x2BF9Au : 0x2BF9Bu; /* the Legion, or the Stormcloaks */
    const f32 reach = !strcmp(e, "CWSiegeObj") && q == 0x954E1u ? 4000.f : 9000.f; /* (Whiterun held: those who come up to the walls, not the crew of a far catapult) */
    f32 best = reach, p[3];
    u32 foe = 0;
    for (u32 i = 0; i < r->aliases.count; i++) {
        const u32 who = qs->alias_fill[r->aliases.first + i];
        u32 w = 0, c = 0;
        if (!who || !bot_is_actor(qs, who) || osk_quest_ref_dead(qs, who) || osk_quest_ref_disabled(qs, who) || !osk_quest_ref_position(qs, who, p, &w, &c)) continue;
        if (osk_q_cond_value(qs, OSK_CF_GET_IN_FACTION, who, own, 0) > 0.f) continue; /* (one of his own he has hit in the crowd) */
        if (c != g_bot.cell || (!c && w != g_bot.world) || (hall ? who != osk_quest_alias_ref(qs, q, 14) && who != osk_quest_alias_ref(qs, q, 15) : !osk_quest_actor_hostile(qs, who)) ||
            !sp_rested(who, qs->fx_clock)) continue;
        const f32 d = sqrtf(bot_d2(p, g_bot.pos));
        if (d < best) best = d, foe = who, memcpy(g->pos, p, 12), g->world = c ? 0 : w, g->cell = c;
    }
    if (foe) { sp_rest(foe, qs->fx_clock); g->how = OSK_SIDE_KILL, g->ref = foe, waited = 0.f; return 1; }
    if (best < reach || waited > 60.f) return 0;
    g->how = OSK_SIDE_WAIT, g->secs = 10.f, waited += 10.f;
    return 1;
}
/* Whiterun taken: its Jarl in his hall (CWAttackCity). In to where they stand face to face, then he is beaten to his knees;
 * the words after that are theirs. */
static int sp_hall(OskQuestSys *qs, OskSideGoal *g) {
    enum { HALL = 0x4F8BF };
    if (!osk_quest_is_running(qs, HALL)) return 0;
    const s32 st = osk_quest_get_stage(qs, HALL);
    if (st < 10 || st >= 200) return 0;
    static s32 at;
    static f32 waited;
    if (at != st) at = st, waited = 0.f;
    const u32 jarl = osk_quest_alias_ref(qs, HALL, 45);
    u32 to = 0, w = 0, c = 0;
    if (st < 30) {
        static const u32 trig[] = {129, 175};
        for (u32 i = 0; i < 2 && !to; i++) to = osk_quest_alias_ref(qs, HALL, trig[i]);
        if (!to) to = jarl;
    } else if (st < 35) to = jarl;
    OSK_LOGI("side: the war: the Jarl in his hall, CWAttackCity %d: %08x", st, (unsigned)to);
    if (to && osk_quest_ref_position(qs, to, g->pos, &w, &c) && bot_cast_ok(to ^ 0xA77ACu ^ (u32)st, 6)) {
        g->how = st < 30 ? OSK_SIDE_VISIT : OSK_SIDE_KILL, g->ref = to, g->world = c ? 0 : w, g->cell = c;
        return 1;
    }
    if (waited > 180.f) return 0;
    g->how = OSK_SIDE_WAIT, g->secs = 10.f, waited += 10.f;
    return 1;
}
static int sp_war(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static u32 of, n;
    if (sp_battle(qs, q, g)) return 1;
    if (!strcmp(osk_quest_edid(qs, q), "CWSiegeObj") && osk_quest_get_stage(qs, 0x954E1u) >= 9 && osk_quest_get_stage(qs, 0x954E1u) < 60 &&
        sp_book(qs, q).open == 0) { /* the streets are his: the door of the palace (Ulfric's, Elisif's) */
        const u32 door = osk_quest_alias_ref(qs, 0x954E1u, 111);
        u32 w = 0, c = 0;
        if (door && bot_cast_ok(door ^ 0xD00Bu, 6) && osk_quest_ref_position(qs, door, g->pos, &w, &c)) {
            g->how = OSK_SIDE_USE, g->ref = door, g->world = c ? 0 : w, g->cell = c;
            return 1;
        }
    }
    if (!strcmp(osk_quest_edid(qs, q), "CWSiegeObj") && sp_hall(qs, g)) return 1;
    if (!strcmp(osk_quest_edid(qs, q), "CWFortSiegeFort") && osk_quest_is_running(qs, q) && osk_quest_get_stage(qs, q) == 0) { /* (its orders first: at the fort without them it is off) */
        OskQuestTarget co[8];
        const u32 nco = bot_targets(qs, 0x29940u, co, 8);
        for (u32 i = 0; i < nco; i++) {
            const u32 who = co[i].alias_ref;
            u32 w1 = 0, c1 = 0;
            if (!who || !bot_is_actor(qs, who) || osk_quest_ref_dead(qs, who) || !bot_cast_ok(who ^ 0x0D3Du, 4) || !osk_quest_ref_position(qs, who, g->pos, &w1, &c1)) continue;
            g->how = OSK_SIDE_TALK, g->ref = who, g->world = c1 ? 0 : w1, g->cell = c1;
            return 1;
        }
    }
    if (osk_quest_is_running(qs, 0xD1444u) && osk_quest_get_stage(qs, 0xD1444u) >= 10) return 0; /* (the end, in the hall) */
    if (strncmp(osk_quest_edid(qs, q), "CW", 2) || !osk_quest_is_running(qs, 0x29940u)) return 0;
    for (u32 i = 0; q == SP.tq && i < qs->nquest; i++) { /* the errand he has: the fort's battle comes once in each hold */
        const u32 job = qs->qkeys[i];
        if (job == q || dep_skipped(job) || !osk_quest_is_running(qs, job) || sp_over(qs, job)) continue;
        if (strncmp(osk_quest_edid(qs, job), "CWMission0", 10) && strcmp(osk_quest_edid(qs, job), "CWFortSiegeFort") && strcmp(osk_quest_edid(qs, job), "CWSiegeObj")) continue;
        OSK_LOGI("side: the war: first %s", osk_quest_edid(qs, job));
        SP.wq = job, SP.wst = osk_quest_get_stage(qs, job), SP.want = 0;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return 1;
    }
    if (osk_quest_is_running(qs, q) && q != 0x29940u) return 0;
    if (of != q) of = q, n = 0;
    if (n >= 12) return 0;
    OskQuestTarget tg[8];
    const u32 k = bot_targets(qs, 0x29940u, tg, 8);
    u32 w = 0, c = 0;
    if (n++ % 2 == 0) {
        const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, 0x18A56u);
        if (!l || !l->marker || !osk_quest_ref_position(qs, l->marker, g->pos, &w, &c)) return 0;
        g->how = OSK_SIDE_VISIT, g->ref = l->marker, g->world = c ? 0 : w, g->cell = c;
        return 1;
    }
    for (u32 i = 0; i < k; i++) {
        const u32 who = tg[i].alias_ref;
        OSK_LOGI("side: the war: objective %u at %08x %s", tg[i].objective, (unsigned)who, osk_quest_ref_name(qs, who));
        if (!who || osk_quest_ref_dead(qs, who) || osk_quest_ref_disabled(qs, who) || !osk_quest_ref_position(qs, who, g->pos, &w, &c)) continue;
        g->how = bot_is_actor(qs, who) ? OSK_SIDE_TALK : OSK_SIDE_VISIT, g->ref = who, g->world = c ? 0 : w, g->cell = c;
        return 1;
    }
    OSK_LOGI("side: the war: no objective points anywhere (%u)", (unsigned)k);
    return 0;
}
/* Gabriella pays more for Gaius Maro killed in one of the cities on his round, and Olava's reading comes of nothing else */
static int sp_gaius(OskQuestSys *qs, u32 q) {
    int olava = 0;
    for (u32 i = 0; i < SP.nline; i++) olava |= SP.line[i] == 0x2E655u;
    if (!olava || q != 0x1EA55u || osk_quest_ref_dead(qs, 0x44051u) || osk_quest_objective_state(qs, q, 10) != OSK_QOBJ_DISPLAYED) return 0;
    const u32 at = osk_q_ref_location(qs, 0x44051u);
    for (u32 c = 0x18A56u; at && c <= 0x18A5Au; c++) if (osk_quest_location_in(qs, at, c)) return 0;
    return 1;
}
/* An open objective names the hour ("Find Helgi after dark", "Meet Falion at dawn"): he waits for it */
static int sp_hour(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    if (sp_gaius(qs, q)) { /* (he takes leave of his Faida at Dragon Bridge first, before the player's eyes) */
        static u32 n;
        OskScriptValue v = {0};
        u32 w = 0, c = 0;
        if (osk_script_form_get_var(qs->vm, q, 0, osk_script_name(qs->vm, "::pScene01_var"), &v) == OSK_OK && !v.v.i && n < 12 && osk_quest_ref_position(qs, 0x44051u, g->pos, &w, &c)) {
            if (n++ & 1) g->how = OSK_SIDE_WAIT, g->secs = 40.f;
            else g->how = OSK_SIDE_VISIT, g->ref = 0x44051u, g->item = 200, g->world = c ? 0 : w, g->cell = c;
        } else g->how = OSK_SIDE_WAIT, g->hours = 3.f;
        return 1;
    }
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, r->objectives, 8);
    const f32 now = osk_quest_global(qs, 0x38u);
    for (u32 k = 0; o && k < r->objectives.count && osk_quest_is_running(qs, q); k++) {
        char say[128] = "";
        const int st = osk_quest_objective_state(qs, q, o[k].index);
        if (st <= 0 || !(st & OSK_QOBJ_DISPLAYED) || (st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        osk_quest_objective_text(qs, q, o[k].index, say, sizeof say);
        const int dawn = strstr(say, "at dawn") != NULL, night = strstr(say, "after dark") || strstr(say, "after dusk") || strstr(say, "at night");
        if ((!dawn && !night) || (dawn ? now >= 4.5f && now < 6.5f : now >= 20.9f || now < 4.f)) continue;
        g->how = OSK_SIDE_WAIT, g->hours = fmodf((dawn ? 5.f : 21.f) - now + 24.f, 24.f);
        OSK_LOGI("side: \"%s\": %.1f h", say, (double)g->hours);
        return 1;
    }
    return 0;
}
/* A letter the courier has for him lies in the courier's own chest (cell 39F67, no door leads there): he goes from town to town
 * until the courier finds him, as he does in Skyrim (Falk's letter, MS06 5). */
static u32 g_letter, g_letter_n;
static int sp_courier(OskQuestSys *qs, u32 ref, OskSideGoal *g) {
    f32 p[3];
    u32 w = 0, c = 0;
    if (ref != g_letter) g_letter = ref, g_letter_n = 0;
    if (!ref || g_letter_n >= 16 || !osk_quest_ref_position(qs, ref, p, &w, &c) || c != 0x39F67u) return g_letter = 0;
    const u32 k = g_letter_n++;
    if (k & 1) { g->how = OSK_SIDE_WAIT, g->secs = 45.f; return 1; }
    g->how = OSK_SIDE_VISIT, g->ref = (k / 2 & 1) ^ (g_bot.world == 0x37EDFu) ? 0x1A704u : 0x37F60u, g->item = 700; /* before Dragonsreach, before the Blue Palace */
    osk_quest_ref_position(qs, g->ref, g->pos, &w, &c), g->world = c ? 0 : w, g->cell = c;
    if (!k) OSK_LOGI("side: %08x comes with the courier: he goes to town", (unsigned)ref);
    return 1;
}
/* "Wait for a message from Ralis": the days until it is written, then to a town where the courier can find him, and nowhere else before */
static int sp_message(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static u32 of, st, n;
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, r->objectives, 8);
    int waits = 0;
    for (u32 k = 0; o && k < r->objectives.count && osk_quest_is_running(qs, q); k++) {
        char say[128] = "";
        const int is = osk_quest_objective_state(qs, q, o[k].index);
        if (is <= 0 || !(is & OSK_QOBJ_DISPLAYED) || (is & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) continue;
        osk_quest_objective_text(qs, q, o[k].index, say, sizeof say);
        waits |= !strncmp(say, "Wait for a message", 18);
    }
    if (!waits) return 0;
    const f32 due = osk_quest_next_game_timer_hours(qs, q);
    if (due >= 0.f) { g->how = OSK_SIDE_WAIT, g->hours = fminf(due + 0.05f, 24.f), g->sleeping = 1; return 1; }
    if (osk_quest_global(qs, 0x39FBBu) < 1.f) return 0; /* (WICourierItemCount: nothing for him) */
    if (of != q || st != (u32)osk_quest_get_stage(qs, q)) of = q, st = (u32)osk_quest_get_stage(qs, q), n = 0;
    if (n >= 16) return 0;
    const u32 k = n++;
    if (k & 1) { g->how = OSK_SIDE_WAIT, g->secs = 45.f; return 1; }
    const int over = qs->player_cell ? qs->player_cell >> 24 == 4u : qs->player_world == 0x04000800u;
    u32 w = 0, c = 0;
    g->how = OSK_SIDE_VISIT, g->item = 700;
    g->ref = over ? (k / 2 & 1 ? 0x040143E2u : 0x04019AC9u) : k / 2 & 1 ? 0x37F60u : 0x1A704u; /* Raven Rock and the Skaal's village; before Dragonsreach, before the Blue Palace */
    if (!osk_quest_ref_position(qs, g->ref, g->pos, &w, &c)) return 0;
    g->world = c ? 0 : w, g->cell = c;
    if (!k) OSK_LOGI("side: the courier has something for him: he goes to town");
    return 1;
}
static void sp_next(OskQuestSys *qs, u32 q, const f32 pos[3], u32 world, u32 cell, OskSideGoal *g) {
    sp_vars(qs);
    if (getenv("OSK_SIDE_DEBUG") && osk_q_index(qs, q) >= 0) { /* whom and what its aliases hold */
        const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, r->aliases, 16);
        for (u32 i = 0; a && i < r->aliases.count; i++) OSK_LOGI("side: alias %d = %08x", (int)a[i].id, (unsigned)qs->alias_fill[r->aliases.first + i]);
    }
    memset(g, 0, sizeof *g);
    g_sp_goal = g, g_app_does = sp_does;
    memcpy(g_bot.pos, pos, 12), g_bot.world = cell ? 0 : world, g_bot.cell = cell, g_bot.loc = qs->player_location;
    g_bot.act_ref = g_bot.act_item = 0;
    g_cast_range = 700.f;
    if (osk_q_index(qs, q) < 0) return;
    const s32 st = osk_quest_get_stage(qs, q);
    g_want_stage = SP.wq != SP.tq && osk_quest_is_running(qs, q) ? SP.want : 0;
    replay_dialogue_targets(qs, q, st, 1);
    if (osk_quest_player_race(qs) == 0x0200283Au && q != 0x0201909Fu) { /* a Vampire Lord uses no levers and springs: himself again (Revert Form) */
        static f32 since = -100.f;
        if (qs->fx_clock - since > 30.f || qs->fx_clock < since) { since = qs->fx_clock, g->how = OSK_SIDE_SHOUT, g->item = 0x0200CD5Cu; return; }
    }
    if (g_letter && sp_courier(qs, g_letter, g)) return;
    if (sp_hour(qs, q, g) || sp_message(qs, q, g) || sp_key(qs, g) || sp_gate(qs, g) || sp_tale(qs, q, g) || sp_beaten(qs, g) || sp_job_taken(qs, q, g) || sp_small(qs, q, g) || side_puzzle(qs, q, st, g) || side_steal(qs, q, st, g) || sp_job_draw(qs, q, g) || sp_war(qs, q, g)) return;
    const u32 foe = sp_kill(qs, q);
    if (foe) {
        u32 w = 0, c = 0;
        g->how = sp_knees(qs, foe) ? OSK_SIDE_USE : OSK_SIDE_KILL, g->ref = foe;
        osk_quest_ref_position(qs, foe, g->pos, &w, &c), g->world = c ? 0 : w, g->cell = c;
        return;
    }
    { /* he stands by the thing the quest points at: what can be done with it, before he goes off to ask somebody */
        OskQuestTarget tg[8];
        const u32 n = bot_targets(qs, q, tg, 8);
        int by = 0;
        for (u32 i = 0; i < n; i++)
            by |= tg[i].alias_ref && (!bot_is_actor(qs, tg[i].alias_ref) || osk_quest_ref_dead(qs, tg[i].alias_ref)) && bot_same(g_bot.world, g_bot.cell, tg[i].world, tg[i].cell) && !tg[i].door && bot_d2(tg[i].pos, g_bot.pos) < 500.f;
        if (by && (bot_plant(qs, q) || bot_wear(qs)) && g->how) return;
        if (by && replay_interact_pick(qs, q, st)) goto act; /* (first what takes a hand: the amulet on Saarthal's wall) */
        if (by && bot_cast(qs, q) && g->how) return;
    }
    g_cast_range = 1e9f;
    /* the quest's amulet: put on, then a spell with it (Saarthal's wall, MG02 40), before he asks anybody */
    static int wore;
    if (bot_wear_own(qs, q, 1) && g->how) { wore = 1; return; }
    if (wore && bot_cast(qs, q) && g->how) { wore = 0; return; }
    wore = 0;
    /* what belongs to the quest close by (the lever before Saarthal's grate, MG02 60), then whom he could ask */
    g_near_only = 1500.f;
    const int near_thing = osk_quest_is_running(qs, q) && bot_explore(qs, q);
    g_near_only = 0.f;
    if (near_thing) {
        if (g->how) return;
        goto act;
    }
    if (osk_quest_is_running(qs, q)) { /* something to make: a quest that begins with it sets the next stage */
        const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
        const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, r->stages, 4);
        for (u32 k = 0; sg && k < r->stages.count; k++) {
            const OskStageSetter *set[32];
            if ((s32)sg[k].index <= st || osk_quest_stage_done(qs, q, sg[k].index)) continue;
            const u32 n = osk_setters_find(q, sg[k].index, set, 32);
            for (u32 i = 0; i < n; i++)
                if (set[i]->form_kind == OSK_SCR_BK_QUST && set[i]->form != q && !osk_quest_is_running(qs, set[i]->form) && sp_craft(qs, set[i]->form, g)) return;
            if (n) break;
        }
    }
    const u32 who = sp_person(qs, q);
    if (who) {
        u32 w = 0, c = 0;
        g->how = OSK_SIDE_TALK, g->ref = who;
        osk_quest_ref_position(qs, who, g->pos, &w, &c), g->world = c ? 0 : w, g->cell = c;
        return;
    }
    u32 ds = 0, fs = 0;
    u32 of = 0;
    u32 dep = SP.wq == SP.tq ? replay_dependency(qs, q, st, &ds, &fs) : 0;
    const u32 help = dep == SP_HELP_QUEST ? sp_help(qs, q, &of) : 0;
    if (help) {
        OSK_LOGI("side: %s wants people of the hold helped: %08x %s, %s", osk_quest_edid(qs, q), (unsigned)of, osk_quest_ref_name(qs, of), osk_quest_edid(qs, help));
        SP.wq = help, SP.wst = osk_quest_get_stage(qs, help), SP.want = 0;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return;
    }
    if (dep == SP_HELP_QUEST && getenv("OSK_SIDE_DEBUG")) OSK_LOGI("side: %s: nobody of the hold to help", osk_quest_edid(qs, q));
    if (dep == SP_HELP_QUEST) dep = 0; /* (nothing in it to be done by itself) */
    if (dep && !sp_shown(qs, dep) && sp_companions_job(qs, dep)) /* one of the Companions' small jobs is wanted, any: the one he has been given already */
        for (u32 i = 0; i < qs->nquest; i++)
            if (osk_quest_is_running(qs, qs->qkeys[i]) && sp_companions_job(qs, qs->qkeys[i]) && sp_shown(qs, qs->qkeys[i]) && !dep_skipped(qs->qkeys[i])) { dep = qs->qkeys[i]; break; }
    if (dep && dep != q && !dep_skipped(dep)) {
        OSK_LOGI("side: %s stage %u waits on %s stage %u: that first", osk_quest_edid(qs, q), (unsigned)fs, osk_quest_edid(qs, dep), (unsigned)ds);
        SP.wq = dep, SP.wst = osk_quest_get_stage(qs, dep), SP.want = (s32)ds;
        if (g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = dep; /* (once a stage) */
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return;
    }
    const u32 job = SP.wq == SP.tq && !osk_quest_is_running(qs, q) ? sp_job(qs, q) : 0;
    if (job) {
        OSK_LOGI("side: %s has not begun: the job he has first, %s", osk_quest_edid(qs, q), osk_quest_edid(qs, job));
        SP.wq = job, SP.wst = osk_quest_get_stage(qs, job), SP.want = 0;
        if (g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = job;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return;
    }
    const u32 favour = SP.wq == SP.tq && osk_quest_is_running(qs, q) ? sp_friend(qs, q, &of) : 0;
    if (favour) {
        OSK_LOGI("side: %s is for friends of %08x %s: %s first", osk_quest_edid(qs, q), (unsigned)of, osk_quest_ref_name(qs, of), osk_quest_edid(qs, favour));
        SP.wq = favour, SP.wst = osk_quest_get_stage(qs, favour), SP.want = 0;
        sp_new_stage();
        g->how = OSK_SIDE_DID;
        return;
    }
    const f32 due = osk_quest_next_game_timer_hours(qs, q);
    if (due >= 0.f && due <= 72.f && SP.waited_h + due <= 30.f) {
        g->how = OSK_SIDE_WAIT, g->hours = due + 0.05f, SP.waited_h += g->hours;
        return;
    }
    if (!osk_quest_is_running(qs, q) && (sp_arrival_of(qs, q, g) || sp_level(qs, q, g))) return;
    if (replay_interact_pick(qs, q, st) || (osk_quest_is_running(qs, q) && bot_related_pick(qs, q))) goto act;
    if (bot_plant(qs, q) || bot_wear(qs) || bot_fetch(qs, q, st)) { SP.ntalked = 0; if (!g->how) g->how = OSK_SIDE_DID; return; }
    if (bot_cast(qs, q)) { if (!g->how) g->how = OSK_SIDE_DID; return; }
    static u32 stood; /* (the Companions' farewell to Kodlak ends by itself, after ten minutes) */
    if (osk_quest_is_running(qs, q) && !sp_shown(qs, q) && osk_script_has_timer(qs->vm, q) && stood != q) {
        stood = q, g->how = OSK_SIDE_WAIT, g->secs = 700.f;
        return;
    }
    if (osk_quest_is_running(qs, q) ? bot_explore(qs, q) : 0) {
        if (g->how) return;
        goto act;
    }
    if (side_rob(qs, q, g)) return;
    if (SP.wq != SP.tq) { /* no way on in the other: back */
        OSK_LOGI("side: no way on in %s: back to %s", osk_quest_edid(qs, SP.wq), osk_quest_edid(qs, SP.tq));
        SP.wq = SP.tq, SP.wst = SP.st, sp_new_stage();
        g->how = OSK_SIDE_DID;
        return;
    }
    if (!osk_quest_is_running(qs, q) && sp_come_again(qs, q, g)) return;
    if (!sp_reachable(qs, q)) { /* (cut from the game: Trius' Trinket has six stages and nothing that sets them) */
        OSK_LOGI("side: CUT %s stage %d: nothing in the game's data %s", osk_quest_edid(qs, q), osk_quest_get_stage(qs, q), osk_quest_is_running(qs, q) ? "sets another stage of it" : "starts it");
        return;
    }
    static u32 again_q, again_n; /* what he gave up for the moment (Aela was still fighting when he wanted her next job) is tried again later, twice */
    if (again_q != q) again_q = q, again_n = 0;
    if (!osk_quest_is_running(qs, q) && g_ndep_skip && again_n < 2) {
        g_ndep_skip = 0, again_n++;
        OSK_LOGI("side: %s: later once more what comes before it", osk_quest_edid(qs, q));
        g->how = OSK_SIDE_WAIT, g->hours = 6.f;
        return;
    }
    if (SP.waits < 6) { /* people move with their day: six hours on, every second time asleep */
        const u32 w = SP.waits + 1, sm = SP.sm_i;
        sp_new_stage();
        SP.waits = w, SP.sm_i = sm;
        g->how = OSK_SIDE_WAIT, g->hours = 6.f, g->sleeping = !(w & 1u);
    }
    return;
act: {
    if (g->how) return; /* (a thing to put on) */
    if (g_bot.act_how == OSK_SIDE_TAKE && sp_store_room(qs, g_bot.act_ref)) {
        g->how = OSK_SIDE_WAIT, g->secs = 1.f; /* (a quest keeps it there until its time: Served Cold's letter) */
        return;
    }
    if ((g_bot.act_how == OSK_SIDE_TAKE && side_puzzle_shut_away(qs, g_bot.act_ref)) || (g_bot.act_how == OSK_SIDE_USE && side_puzzle_leave(g_bot.cell, g_bot.act_ref))) {
        g->how = OSK_SIDE_WAIT, g->secs = 1.f; /* (that is not for him: something else next) */
        return;
    }
    f32 p[3];
    u32 w = 0, c = 0;
    g->how = g_bot.act_how, g->ref = g_bot.act_ref, g->item = g_bot.act_item;
    memcpy(g->pos, g_bot.act_pos, 12);
    if (osk_quest_ref_position(qs, g->ref, p, &w, &c)) memcpy(g->pos, p, 12);
    if (c == 0x39F67u) {
        const u32 letter = g->ref;
        memset(g, 0, sizeof *g);
        if (sp_courier(qs, letter, g)) return;
    }
    g->world = c ? 0 : w, g->cell = c;
    if (g->how == OSK_SIDE_USE && osk_quest_door_partner(qs, g->ref)) g->how = OSK_SIDE_LEAVE; /* (used is: through it) */
    if (osk_quest_ref_base(qs, g->ref) == 0x5095Eu) { /* a word wall fills half the hall with its trigger: the word is learnt right before it */
        static const char *const kAt[] = {"::lookTarget_var", "::lookTargetWord01_var", "::lookTargetWord02_var", "::lookTargetWord03_var"};
        OskScriptValue v;
        for (u32 i = 0; i < 4; i++) {
            if (osk_script_form_get_var(qs->vm, g->ref, 0, osk_script_name(qs->vm, kAt[i]), &v) != OSK_OK || v.type != OSK_SCR_T_OBJECT || !v.v.u || !osk_quest_ref_position(qs, v.v.u, p, &w, &c)) continue;
            g->how = OSK_SIDE_VISIT, g->ref = v.v.u, g->item = 110, memcpy(g->pos, p, 12);
            break;
        }
    }
    const u32 has = g->how == OSK_SIDE_TAKE ? osk_q_ref_container(qs, g->ref) : 0; /* somebody has it on them: out of the pocket, before it comes to blows */
    if (has && osk_quest_ref_is_actor(qs, has) && !osk_quest_ref_dead(qs, has) && !osk_quest_actor_hostile(qs, has)) side_rob(qs, q, g);
}
}
/* MS11b and MS12b go on with the people of MS11 and MS12 (their aliases are those quests'), who have their words from there */
/* Between Skyrim and Solstheim there is only the ship: who has something to do on the other side goes to its captain. */
#define SOLSTHEIM 0x04000800u
#define SAILOR_WINDHELM 0x040182AFu
#define SAILOR_RAVEN_ROCK 0x0402582Cu
static int sp_shore(u32 world, u32 cell) { /* 1 Solstheim, 0 Skyrim, -1 neither (Apocrypha, a place of its own) */
    return cell ? cell >> 24 == 4u : world == SOLSTHEIM ? 1 : world >> 24 ? -1 : 0;
}
static int sp_sail(OskQuestSys *qs, u32 world, u32 cell, OskSideGoal *g) {
    const int to = sp_shore(world, cell), at = sp_shore(qs->player_world, qs->player_cell);
    if ((!world && !cell) || to < 0 || at < 0 || to == at) return 0;
    const u32 who = at ? SAILOR_RAVEN_ROCK : SAILOR_WINDHELM;
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(qs, who, g->pos, &w, &c)) return 0;
    g->how = OSK_SIDE_TALK, g->ref = who, g->item = 0, g->world = c ? 0 : w, g->cell = c;
    OSK_LOGI("side: to the ship for %s", to ? "Solstheim" : "Windhelm");
    return 1;
}
static int sp_lies_over_sea(OskQuestSys *qs, const OskQuestTarget *t) { /* the thing itself, not the door the marker shows on the way to it */
    const u32 at = t->container ? t->container : t->alias_ref;
    f32 p[3];
    u32 w = t->world, c = t->cell;
    if (t->alias_ref == 0x04016FE6u) return sp_shore(qs->player_world, qs->player_cell) == 1; /* Solstheim's marker for "in Skyrim" */
    if (at && !osk_quest_ref_position(qs, at, p, &w, &c)) w = t->world, c = t->cell;
    return sp_shore(w, c) + sp_shore(qs->player_world, qs->player_cell) == 1;
}
static int sp_overseas(OskQuestSys *qs, u32 q) { /* all its markers are on the other side of the sea */
    OskQuestTarget t[8];
    const u32 n = osk_q_index(qs, q) >= 0 ? bot_targets(qs, q, t, 8) : 0;
    u32 over = 0;
    static u32 shore;
    static double since; /* (just ashore: his location, and with it the marker, follows a moment after him) */
    if (shore != qs->player_world) shore = qs->player_world, since = qs->fx_clock;
    if (qs->fx_clock >= since && qs->fx_clock - since < 5.0) return 0;
    for (u32 i = 0; i < n; i++) over += (u32)sp_lies_over_sea(qs, &t[i]);
    return n && over == n;
}
/* Neloth's tower is two floors 2000 units apart: up and down goes who uses what floats in the shaft between them. */
static int sp_floats(OskQuestSys *qs, u32 q, const f32 pos[3], OskSideGoal *g) {
    const u32 tower = 0x04017787u;
    const int in = qs->player_cell == tower;
    f32 p[3];
    u32 w = 0, c = 0;
    if (g->how && g->ref) memcpy(p, g->pos, 12), w = g->world, c = g->cell;
    else {
        OskQuestTarget t[8];
        if (g->how || osk_q_index(qs, q) < 0 || !bot_targets(qs, q, t, 8)) return 0;
        const u32 at = t[0].container ? t[0].container : t[0].alias_ref;
        if (!at || !osk_quest_ref_position(qs, at, p, &w, &c)) return 0;
    }
    const int up = in && pos[2] > -1000.f, to = c == tower && p[2] > -1000.f; /* (its only door is below) */
    const u32 ref = up ? 0x0403BD7Eu : 0x0403BD7Du;
    if (up == to || !osk_quest_ref_position(qs, ref, p, NULL, NULL)) return 0;
    memset(g, 0, sizeof *g);
    g->how = OSK_SIDE_USE, g->ref = ref, g->cell = tower;
    memcpy(g->pos, p, 12);
    OSK_LOGI("side: %s the shaft of Tel Mithryn", up ? "down" : "up");
    return 1;
}
static int sp_other_floor(OskQuestSys *qs, u32 q) { /* what its marker is on */
    OskSideGoal g = {0};
    f32 p[3];
    return osk_quest_ref_position(qs, 0x14u, p, NULL, NULL) && sp_floats(qs, q, p, &g);
}
/* In a Black Book, with something to do outside it: he reads his copy of it again, which takes him home (three times at most, when
 * it does not). A book is only read there; nobody walks out of one. */
#define APOCRYPHA 0x04016E2Bu
static int sp_leaves_book(OskQuestSys *qs, u32 q, OskSideGoal *g) {
    static const u32 kBook[] = {0x04016E22u, 0x04016E2Cu, 0x04016E2Du, 0x0401E99Cu, 0x0401E99Du, 0x0401E99Eu, 0x0401E99Fu};
    static u32 cell, tries;
    static double at;
    if (!osk_q_loc_within(qs, osk_q_ref_location(qs, 0x14u), APOCRYPHA)) { cell = 0; return 0; }
    u32 to = g->ref;
    if (!to) {
        OskQuestTarget t[8];
        if (g->how || osk_q_index(qs, q) < 0 || !bot_targets(qs, q, t, 8)) return 0;
        to = t[0].container ? t[0].container : t[0].alias_ref;
    }
    f32 p[3];
    u32 w = 0, c = 0;
    if (!to || !osk_quest_ref_position(qs, to, p, &w, &c) || w == 0x0401C0B2u || (c && c == qs->player_cell) || osk_q_loc_within(qs, osk_q_editor_location(qs, to), APOCRYPHA)) return 0;
    if (cell != qs->player_cell) cell = qs->player_cell, tries = 0, at = -1e9;
    if (qs->fx_clock >= at && qs->fx_clock - at < 20.0) {
        memset(g, 0, sizeof *g);
        g->how = OSK_SIDE_WAIT, g->secs = 10.f;
        return 1;
    }
    for (u32 i = 0; tries < 3 && i < OSK_ARRAY_COUNT(kBook); i++) {
        if (osk_q_item_count(qs, 0x14u, kBook[i]) <= 0) continue;
        memset(g, 0, sizeof *g);
        g->how = OSK_SIDE_WEAR, g->item = kBook[i];
        tries++, at = qs->fx_clock;
        OSK_LOGI("side: out of the Black Book, the way he came: he reads it");
        return 1;
    }
    return 0;
}
static int sp_book_shut(OskQuestSys *qs, u32 q) { /* his marker is outside the book he is in */
    OskQuestTarget t[8];
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_q_loc_within(qs, osk_q_ref_location(qs, 0x14u), APOCRYPHA) || osk_q_index(qs, q) < 0 || !bot_targets(qs, q, t, 8)) return 0;
    const u32 to = t[0].container ? t[0].container : t[0].alias_ref;
    return to && osk_quest_ref_position(qs, to, p, &w, &c) && w != 0x0401C0B2u && c != qs->player_cell && !osk_q_loc_within(qs, osk_q_editor_location(qs, to), APOCRYPHA);
}
static int sp_at_once(OskQuestSys *qs, u32 q) { return side_puzzle_at_once(qs, q) || sp_overseas(qs, q) || sp_other_floor(qs, q) || sp_book_shut(qs, q); }
static void sp_go(OskQuestSys *qs, u32 q, const f32 pos[3], u32 world, u32 cell, OskSideGoal *g) {
    if (sp_overseas(qs, q)) {
        OskQuestTarget t[8];
        bot_targets(qs, q, t, 8);
        memset(g, 0, sizeof *g);
        g_sp_goal = g;
        if (sp_sail(qs, sp_shore(qs->player_world, qs->player_cell) ? 0x3Cu : SOLSTHEIM, 0, g)) return;
    }
    memset(g, 0, sizeof *g);
    if (sp_leaves_book(qs, q, g) || sp_floats(qs, q, pos, g)) { g_sp_goal = g; return; }
    sp_next(qs, q, pos, world, cell, g);
    if (g->how != OSK_SIDE_DID && sp_leaves_book(qs, q, g)) return;
    if (g->how && g->how != OSK_SIDE_WAIT && g->how != OSK_SIDE_DID && g->ref) {
        const OskSideGoal was = *g;
        if (sp_sail(qs, g->world, g->cell, g)) { g->hours = g->secs = g->from = 0.f, g->pass = 0, g->more = 0; return; }
        *g = was;
    }
    (void)sp_floats(qs, q, pos, g);
}
static int sp_sailor(const OskDialogueView *v) { /* his fare first, then whatever brings the talk to it */
    static const u32 kWord[] = {0x04018FD3u, 0x0402ADC9u, 0x04039DC0u, 0x04018FD4u, 0x0403A135u, 0x04039DC2u, 0x04039DC5u, 0x04039DC3u, 0x04039DC4u, 0x04039DC6u, 0x0402ADCCu, 0x0402ADCDu};
    if (v->speaker != SAILOR_WINDHELM && v->speaker != SAILOR_RAVEN_ROCK) return -1;
    for (u32 k = 0; k < OSK_ARRAY_COUNT(kWord); k++) for (u32 i = 0; i < v->nchoices; i++) if (v->choice_topic[i] == kWord[k]) return (int)i;
    return -1;
}
static u32 sp_twin(OskQuestSys *qs, u32 q) {
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, r->aliases, 16);
    for (u32 i = 0; a && i < r->aliases.count; i++) {
        const char *of = a[i].ext_quest && a[i].ext_quest != q ? osk_quest_edid(qs, a[i].ext_quest) : "";
        size_t same = 0; /* ("DLC2dunKolbjornMiscQST" points to who tells of "DLC2dunKolbjornQST") */
        for (const char *me = osk_quest_edid(qs, q); of[same] && of[same] == me[same];) same++;
        if (of[0] && same * 4u >= strlen(of) * 3u) return a[i].ext_quest;
    }
    return 0;
}
static int sp_in_line(u32 q) {
    for (u32 i = 0; i < SP.nline; i++) if (SP.line[i] == q) return 1;
    return 0;
}
static int sp_leads_to(OskQuestSys *qs, u32 topic, u32 to) { /* one of its lines offers that topic next */
    const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, topic);
    const u32 *in = d ? (const u32 *)osk_rec_list(qs->t.dial, d->infos, 1) : NULL;
    for (u32 k = 0; in && k < d->infos.count; k++) {
        const OskRecInfo *l = (const OskRecInfo *)osk_rec_find(qs->t.info, in[k]);
        const u32 *next = l && l->choices.count ? (const u32 *)osk_rec_list(qs->t.info, l->choices, 1) : NULL;
        for (u32 c = 0; next && c < l->choices.count; c++) if (next[c] == to) return 1;
    }
    return 0;
}
static int sp_choice(OskQuestSys *qs, u32 q, const OskDialogueView *v) {
    replay_dialogue_targets(qs, q, osk_quest_get_stage(qs, q), 1);
    g_talk_actor = v->speaker;
    const int fare = sp_sailor(v);
    if (fare >= 0) return fare;
    if (g_sp_goal && g_sp_goal->how == OSK_SIDE_TALK && g_sp_goal->ref == v->speaker && g_sp_goal->item >= 0x100u) /* (this very topic) */
        for (u32 i = 0; i < v->nchoices; i++) if (v->choice_topic[i] == g_sp_goal->item && g_sp_goal->hours <= 0.f) return g_sp_goal->hours = 1.f, (int)i; /* (once) */
    if (g_sp_goal && g_sp_goal->how == OSK_SIDE_TALK && g_sp_goal->ref == v->speaker && g_sp_goal->item >= 0x100u && g_sp_goal->hours <= 0.f) /* (or what leads to it: "I'd like you to make some improvements to the house.") */
        for (u32 i = 0; i < v->nchoices; i++) if (sp_leads_to(qs, v->choice_topic[i], g_sp_goal->item)) return (int)i;
    for (u32 i = 0; g_sp_goal && (g_sp_goal->item == 0x4BB57u || g_sp_goal->item == 0x4BB56u) && i < v->nchoices; i++) if (v->choice_topic[i] == 0x4BC38u) return (int)i; /* a game? "Sure." */
    static u32 extra_n, extra;
    if (extra_n != g_small.n) extra_n = g_small.n, extra = 0;
    if (g_sp_goal && g_sp_goal->how == OSK_SIDE_TALK && g_small.job && g_small.job != q && g_sp_goal->hours <= 0.f && extra < 4u)
        for (u32 i = 0; i < v->nchoices; i++) if (v->choice_topic[i] == 0x2E2D1u) return extra++, (int)i; /* "I'm ready for some extra work." first (he may have none: a town's great one came of it) */
    for (u32 i = 0; g_sp_goal && i < v->nchoices; i++) {
        if (g_sp_goal->how == OSK_SIDE_ARREST && v->choice_topic[i] == 0x267DDu) return (int)i; /* "I submit. Take me to jail." */
        if (v->choice_topic[i] == 0xE38BBu || v->choice_topic[i] == 0x6F206u || v->choice_topic[i] == 0x75C9Du) return (int)i; /* "I'm sure. The Blades need new members." (three times); "Sure, I can teach you."; "I do. Now and forever." */
    }
    for (u32 i = 0; i < v->nchoices; i++) if (v->choice_topic[i] == 0x47AC5u) return (int)i; /* the beaten brawler's: what the fight was for, not the threat again */
    for (u32 i = 0; i < v->nchoices; i++) /* Lord Harkon's gift: taken by who goes on with the vampires (DLC1VQ03Vampire), else refused */
        if ((v->choice_topic[i] == 0x02003B9Bu && sp_in_line(0x02004C3Du)) || (v->choice_topic[i] == 0x02003B9Au && !sp_in_line(0x02004C3Du))) return (int)i;
    if (sp_in_line(0x04027E15u)) /* Ancarion's offers: he is to be a customer, so nobody sends him off (DLC2SV02AncarionMerchant) */
        for (u32 i = 0; i < v->nchoices; i++) if (v->choice_topic[i] == 0x0402455Au || v->choice_topic[i] == 0x04024559u || v->choice_topic[i] == 0x04024558u) return (int)i;
    for (u32 i = 0; i < v->nchoices; i++) /* into the Soul Cairn with a part of his soul in a gem: Isran shuts the door on a vampire (DLC1VQ08) */
        if (v->choice_topic[i] == 0x0200E870u || v->choice_topic[i] == 0x0200E86Au) return (int)i;
    int c = replay_choice(qs, q, v);
    const OskRecInfo *line = c < 0 && v->info ? (const OskRecInfo *)osk_rec_find(qs->t.info, v->info) : NULL;
    const u32 *links = line && line->choices.count ? (const u32 *)osk_rec_list(qs->t.info, line->choices, 1) : NULL;
    for (u32 k = 0; links && c < 0 && k < line->choices.count; k++) /* a line that asks for an answer gets one */
        for (u32 i = 0; c < 0 && i < v->nchoices; i++)
            if (v->choice_topic[i] == links[k] && !pick_count(pick_key(links[k], v->speaker)) && !topic_sets_skipped_stage(qs, q, links[k])) c = (int)i;
    /* one who has a job for him that he has not come out with (Ondolemar's comes after "You're not from Markarth, I take it?"):
     * he asks him about everything once */
    const int ask = g_sp_goal && g_sp_goal->how == OSK_SIDE_TALK && g_sp_goal->ref == v->speaker && g_sp_goal->item && g_sp_goal->item < 0x100u; /* (a step of side_puzzle.c says so) */
    for (u32 i = 0; ask && c < 0 && i < v->nchoices; i++) {
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, v->choice_topic[i]);
        if (d && d->quest == q && !pick_count(pick_key(v->choice_topic[i], v->speaker))) c = (int)i;
    }
    const u32 twin = c < 0 && osk_q_index(qs, q) >= 0 ? sp_twin(qs, q) : 0;
    for (u32 i = 0; twin && c < 0 && i < v->nchoices; i++) {
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, v->choice_topic[i]);
        if (d && d->quest == twin && !pick_count(pick_key(v->choice_topic[i], v->speaker)) && !topic_sets_skipped_stage(qs, q, v->choice_topic[i])) c = (int)i;
    }
    if (c < 0 && g_sp_goal && v->nchoices && osk_quest_get_stage(qs, q) <= 0)
        for (u32 i = 0; c < 0 && i < v->nchoices; i++)
            if (!pick_count(pick_key(v->choice_topic[i], v->speaker)) && !topic_sets_skipped_stage(qs, q, v->choice_topic[i])) {
                c = (int)i;
                OSK_LOGI("side: asks %08x about everything: \"%s\"", (unsigned)v->speaker, v->choices[i]);
            }
    return c >= 0 && v->choice_topic[c] == 0xB0EE6u ? -1 : c; /* ("Follow me. I need your help." only where a step says so: a companion on his heels has no job for him) */
}
static void sp_said(OskQuestSys *qs, const OskDialogueView *v, u32 pick) {
    (void)qs;
    g_pickn[pick_slot(pick_key(v->choice_topic[pick], v->speaker))]++;
    g_pickn[pick_slot(v->choice_topic[pick])]++;
}
/* Riften's cemetery door is barred while TG07 has the guild meet, and the marker shows it all the same (it ignores locks): he
 * takes the way an unlocked door leads */
static int sp_key_lock(OskQuestSys *qs, u32 door) {
    s32 lv = 0;
    OskRecLock rec;
    if (!door || !osk_q_ref_is_locked(qs, door)) return 0;
    if (osk_quest_ref_lock(qs, door, &lv) < 0 || lv <= 0) lv = ui_row("ULCK", door, &rec, sizeof rec) ? (s32)rec.level : 0; /* (no script has touched it) */
    return lv > 100 && !sp_gate_quest(qs, door);
}
static void sp_around(OskQuestSys *qs, OskQuestTarget *t) {
    if (!t->door) return;
    OskQuestTarget o = *t;
    const u32 at = t->container ? t->container : t->alias_ref;
    u32 w = 0, c = 0, door[32];
    if (!at || !osk_quest_ref_position(qs, at, o.pos, &w, &c)) return;
    o.world = c ? 0 : w, o.cell = c, o.door = 0, o.approx = 0;
    int shut = 0;
    const u32 n = osk_q_route_doors(qs, &o, door, 32);
    for (u32 i = 0; i < n && !shut; i++) shut = sp_key_lock(qs, door[i]); /* (the Arch-Mage's rooms are no way through the College) */
    if (!shut) return;
    osk_q_route(qs, 0, &o);
    if (getenv("OSK_SIDE_DEBUG")) OSK_LOGI("side: around %08x: %08x", (unsigned)t->door, (unsigned)o.door);
    if (!o.door || o.door == t->door) return;
    o.in_player_space = (u8)(qs->player_cell ? o.cell == qs->player_cell : !o.cell && o.world == qs->player_world);
    *t = o;
}
/* Whiterun held against the Stormcloaks, or its Jarl to be confronted in his hall: what sp_battle and the setters say, not the markers */
static int sp_in_battle(OskQuestSys *qs, u32 q) {
    if (q != 0x96E71u || !osk_quest_is_running(qs, 0x954E1u)) return q == 0x4F8BFu;
    const s32 hall = osk_quest_is_running(qs, 0x4F8BFu) ? osk_quest_get_stage(qs, 0x4F8BFu) : 0;
    if (hall >= 10 && hall < 200) return 1;
    return osk_quest_get_stage(qs, 0x954E1u) >= 9 && osk_quest_in_faction(qs, OSK_PLAYER_REF, 0x2BF9Au) && osk_quest_objective_state(qs, q, 2000) > 0;
}
/* the markers; one on a load door means: through it (the Katariah's anchor chain, DB11 15) */
static u32 sp_targets(OskQuestSys *qs, u32 q, OskQuestTarget *t, u32 cap) {
    if (sp_gaius(qs, q)) return 0; /* (not here) */
    if (sp_in_battle(qs, q)) return 0; /* (its markers are the levers of the drawbridge he is to keep them from, or the Jarl he may not hit yet) */
    if (q == 0x0200352Au && osk_quest_get_stage(qs, q) == 19) return 0; /* (the tomb's braziers, not the mark over it) */
    if (q == 0x6F211u && osk_quest_get_stage(qs, q) >= 100) return 0; /* (WIChangeLocation04: he stands before the student with his ward up, nothing more to talk about) */
    u32 n = bot_targets(qs, q, t, cap);
    /* One of several marks of an objective is a companion's, who shows as soon as he is some steps ahead (Illia while the
     * hagraven with the key waits above): once he has been with them, the other one counts, if there is a way to it. */
    static u32 with[8], nwith, of, st;
    f32 me[3];
    u32 mw, mc;
    const u32 now = (u32)osk_quest_get_stage(qs, q);
    if (of != q || st != now) of = q, st = now, nwith = 0;
    for (u32 i = 0; i < n; i++) {
        const u32 r = t[i].alias_ref;
        int met = 0;
        if (!r || !bot_is_actor(qs, r) || osk_quest_ref_dead(qs, r) || osk_quest_actor_hostile(qs, r)) continue;
        for (u32 k = 0; k < nwith; k++) met |= with[k] == r;
        if (!met && nwith < 8 && t[i].in_player_space && !t[i].door && osk_quest_ref_position(qs, OSK_PLAYER_REF, me, &mw, &mc) && bot_d2(t[i].pos, me) < 600.f) with[nwith++] = r, met = 1;
        for (u32 k = 0; k < n && met; k++) if (t[k].objective == t[i].objective && t[k].alias_ref != r && t[k].in_player_space) { memmove(&t[i], &t[i + 1], (--n - i) * sizeof *t), i--; break; }
    }
    /* A marker that hangs somewhere he can only look at (the crystal of Mzulft's Oculory, MG06 50): forty seconds near it
     * without a step closer, and what is to be done there is found some other way. */
    static struct { u32 ref, stage; f32 best, at; } hang;
    for (u32 i = 0; i < n; i++) {
        const u32 base = t[i].alias_ref ? osk_q_ref_base(qs, t[i].alias_ref) : 0;
        if ((base != 0x3Bu && base != 0x34u) || !t[i].in_player_space || t[i].door || !osk_quest_ref_position(qs, OSK_PLAYER_REF, me, &mw, &mc)) continue;
        const f32 d = sqrtf(bot_d2(t[i].pos, me));
        if (d > 900.f || t[i].pos[2] - me[2] < 220.f || (n > 1 && hang.ref != t[i].alias_ref)) continue;
        if (hang.ref != t[i].alias_ref || hang.stage != now) hang.ref = t[i].alias_ref, hang.stage = now, hang.best = 1e9f;
        if (d < hang.best - 60.f) hang.best = d, hang.at = qs->fx_clock;
        if (qs->fx_clock - hang.at > 40.f) { memmove(&t[i], &t[i + 1], (--n - i) * sizeof *t), i--; }
    }
    for (u32 i = 0; i < n; i++) if (sp_lies_over_sea(qs, &t[i])) t[i--] = t[--n]; /* (over the sea: sp_go) */
    for (u32 i = 0; i < n; i++) sp_around(qs, &t[i]);
    for (u32 i = 0; i < n; i++)
        if (!t[i].door && t[i].alias_ref && t[i].in_player_space && osk_rec_find(qs->t.door, t[i].alias_ref)) t[i].door = t[i].alias_ref;
    return n;
}
static u32 sp_progress(OskQuestSys *qs, u32 q) {
    static u32 of, was;
    const OskRecQust *r = &qs->qrows[osk_q_index(qs, q)];
    u32 h = 2166136261u;
    for (u32 i = 0; i < r->stages.count; i++) h = (h ^ (qs->stage_done[(r->stages.first + i) >> 3] >> ((r->stages.first + i) & 7) & 1)) * 16777619u;
    for (u32 i = 0; i < r->objectives.count; i++) h = (h ^ qs->obj_state[r->objectives.first + i]) * 16777619u;
    if (r->flags & OSK_QUST_F_ALLOW_REPEATED_STAGES) { /* (one of many people said his line: the pamphlets of Riften) */
        const OskStageSetter *set[64];
        const u32 n = osk_setters_find(q, osk_quest_get_stage(qs, q), set, 64);
        for (u32 i = 0; i < n; i++) h = (h ^ (u32)(set[i]->form_kind == OSK_SCR_BK_INFO && osk_quest_info_said(qs, set[i]->form))) * 16777619u;
    }
    h = (h ^ side_puzzle_begun(qs, q)) * 16777619u;
    if (of == q && was != h) sp_new_stage(); /* (what he tried in vain may work now) */
    of = q;
    return was = h;
}
/* The Pale Lady is laid to rest with the sword back in its place, when the quest that comes of taking it again is wanted too */
static int sp_spares(u32 ref) {
    if (sp_knees(osk_quest_app_sys(), ref)) return 1;
    const OskQuestSys *qs = osk_quest_app_sys(); /* the Jarl has surrendered (CWAttackCity 35): one blow more and he fights on as one who was wronged */
    if (qs && osk_quest_is_running(qs, 0x4F8BFu) && osk_quest_get_stage(qs, 0x4F8BFu) >= 35 && osk_quest_get_stage(qs, 0x4F8BFu) < 200) return 1;
    for (u32 i = 0; ref == 0xD37D5u && i < SP.nline; i++) if (SP.line[i] == 0x2AA57u) return 1;
    return 0;
}
/* The stones of Barenziah, for who is after them all: he takes the one in the room he is in (the Embassy he sees once) */
static int sp_wayside(OskQuestSys *qs, u32 cell, OskSideGoal *g) {
    static u32 been[24], nbeen;
    int wanted = 0;
    for (u32 i = 0; i < SP.nline; i++) wanted |= SP.line[i] == 0x9DD77u;
    if (!wanted || !cell) return 0;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    for (u32 c = 0; c < nc; c++)
        for (u32 i = 0; i <= cells[c]->ref_count; i++) {
            const int moved = i == cells[c]->ref_count; /* (the Embassy's was moved there by a script: in no cell's list) */
            const u32 ref = moved ? 0x7FB54u : cells[c]->refs[i].form_id;
            u32 w = 0, at = 0, k = 0;
            if ((!moved && cells[c]->refs[i].base_form_id != 0x7F8E1u) || osk_quest_ref_disabled(qs, ref)) continue;
            while (k < nbeen && been[k] != ref) k++;
            if (k < nbeen || nbeen == 24 || !osk_quest_ref_position(qs, ref, g->pos, &w, &at) || at != cell) continue;
            const f32 to[3] = {g->pos[0], g->pos[1], g->pos[2]};
            memset(g, 0, sizeof *g), memcpy(g->pos, to, 12);
            g->how = OSK_SIDE_USE, g->ref = been[nbeen++] = ref, g->cell = cell;
            return 1;
        }
    return 0;
}
static const OskSideBrain k_brain = {sp_quest, sp_done, sp_targets, osk_q_route_avoid, sp_around, sp_busy, sp_go, sp_choice, sp_said, sp_result, sp_progress, sp_give_up, sp_craft_at, side_puzzle_step, sp_barred, sp_wayside, sp_spares, side_puzzle_first, sp_at_once, side_puzzle_slab};
void side_player_init(const char *data) { /* after the app is up, for OSK_BOT=mq:... */
    OskQuestSys *qs = osk_quest_app_sys();
    const char *b = getenv("OSK_BOT");
    if (!qs || !b || strncmp(b, "mq:", 3) || getenv("OSK_SIDE_OFF")) return;
    if (osk_setters_build(qs, data) != 0) { OSK_LOGW("side: no index of the stage setters"); return; }
    replay_actor_tables(data);
    snprintf(g_sp_root, sizeof g_sp_root, "%s", data);
    g_bot_on = g_walk_all = 1;
    SP.st = SP.wst = -2;
    osk_side_brain = &k_brain;
}
