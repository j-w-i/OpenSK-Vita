/* Quest stage replay (host tool + Vita bench share this). Owner: Q1.
 *
 * Runs the real quest runtime over real data (records.osk + scripts.osk) frame by frame at 60 Hz with the app's
 * script budget. The target quest is started; whenever its stage has not advanced for `stall_frames` frames (the
 * scripts are waiting on things this engine does not simulate yet: AI packages, dialogue, combat, the player), the
 * replay sets the next defined stage, as a player/AI would. Reports which stages the scripts reached by
 * themselves, which were forced, all quests the cascade touched, and the per-frame cost. */
#include "replay.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>

#include "core/log.h"
#include "core/profile.h"
#include "dialogue/dialogue.h"
#include "quest/quest_internal.h"
#include "setters.h"
#include "navpath.h"
#include <osk/records_magic.h>

static int cmp_u32(const void *a, const void *b) {
    u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? -1 : x > y;
}

/* stage log: which stages of the target quest were set by scripts vs by the replay */
/* forced: 0 script (scenes, fragments, cascades), 1 forced by the replay, 2 during a simulated player topic choice */
/* related: quests whose stage a script set in the same frame as a natural stage of the target (its fragments drive
 * them: MQ101 -> MQ101DragonAttack). Their stage changes and scenes count as progress, not as a stall. */
static struct {
    u32 quest; int forcing; u32 n; u32 stage[512]; u8 forced[512]; u32 timeouts[512]; u32 other_stages; OskQuestSys *qs;
    u32 nside; /* T-QUEST6: the first nside entries were set while an earlier quest of the chain was measured */
    u32 frame, target_frame, related[16], nrelated, related_moved, timeout_base;
    int completed; /* W4B: it was completed once, whatever came after (a radiant quest is at once on offer again) */
    int dep_forced; /* T-QUEST2: a stage of the quest the target waits on was forced: later target stages count as forced (3) */
} g_log;
/* T-QUEST2: stages of the chained quests (--then) set while another quest is measured (MQ102 stages during MQ102A):
 * they become the start of that quest's own log when the chain reaches it */
static struct { u32 quest, n; u32 stage[128]; u8 forced[128], completed; } g_side[OSK_REPLAY_MAX_THEN];
static void side_log(u32 quest, u32 stage) {
    for (u32 i = 0; i < OSK_REPLAY_MAX_THEN; i++) {
        if (g_side[i].quest == quest) g_side[i].completed |= g_log.qs && osk_quest_is_completed(g_log.qs, quest);
        if (g_side[i].quest == quest && g_side[i].n < 128) {
            g_side[i].stage[g_side[i].n] = stage;
            g_side[i].forced[g_side[i].n++] = (u8)g_log.forcing;
        }
    }
}
static int log_related(u32 quest) {
    for (u32 i = 0; i < g_log.nrelated; i++) if (g_log.related[i] == quest) return 1;
    return 0;
}
/* T-QUEST6: where the measured quest really is: its own highest stage, when another quest set a higher one ahead of time
 * (MQ301 sets MQ302 310 before the council; GetStage only moves up, so the council's own stages 182..300 looked done
 * with and the replay forced 320 / 340 -- skipping stage 300, whose fragment gives the player the controls back) */
static s32 frontier_stage(OskQuestSys *qs, u32 q) {
    s32 st = osk_quest_get_stage(qs, q);
    if (q != g_log.quest || g_log.n <= g_log.nside) return st;
    s32 own = -1; /* the highest stage set since the quest is measured */
    for (u32 i = g_log.nside; i < g_log.n; i++) if ((s32)g_log.stage[i] > own) own = (s32)g_log.stage[i];
    /* ... and only past the stages set in order before the jump: a SetStage below the current one (MQ303: Odahviing's
     * "Take me to Skuldafn" sets 50 at stage 120, seeded 5..100 120) is not a frontier */
    s32 below = -1;
    for (u32 i = 0; i < g_log.nside; i++) if ((s32)g_log.stage[i] < st && (s32)g_log.stage[i] > below) below = (s32)g_log.stage[i];
    return own > below && own < st ? own : st;
}
static void bot_progress(void);
static void on_stage(void *user, u32 quest, u32 stage) {
    (void)user;
    if (quest == g_log.quest || log_related(quest)) bot_progress();
    if (quest != g_log.quest) {
        g_log.other_stages++;
        side_log(quest, stage);
        if (log_related(quest)) g_log.related_moved = 1;
        else if (g_log.frame == g_log.target_frame && g_log.nrelated < 16) {
            g_log.related[g_log.nrelated++] = quest;
            g_log.related_moved = 1;
        }
        return;
    }
    if (!g_log.forcing) g_log.target_frame = g_log.frame;
    if (g_log.completed && g_log.qs && !osk_quest_is_completed(g_log.qs, quest)) return; /* the next round */
    g_log.completed |= g_log.qs && osk_quest_is_completed(g_log.qs, quest);
    if (g_log.n < 512) {
        g_log.stage[g_log.n] = stage;
        g_log.forced[g_log.n] = (u8)(g_log.forcing ? g_log.forcing : g_log.dep_forced ? 3 : 0);
        g_log.timeouts[g_log.n] = g_log.qs ? g_log.qs->q2.scene_phase_timeouts - g_log.timeout_base : 0;
        g_log.n++;
    }
}

void osk_replay_default(OskReplayConfig *c) {
    memset(c, 0, sizeof *c);
    c->data_root = "";
    c->quest = 0x0003372Bu; /* MQ101 "Unbound" (Helgen) */
#ifdef __vita__
    c->budget_us = 1500;
#else
    c->budget_us = 0; /* no wall clock: the same run every time, however busy the machine is (--budget 1500: as the app) */
#endif
    c->stall_frames = 240;
    c->max_frames = 60 * 60 * 20;
    c->start_game_quests = 1;
    c->vm_mem_kb = 6144;
    c->scene_phase_timeout = 20.f;
    c->talk = 1;
    c->bot = 1;
    c->walk_cap = 60 * 60 * 10; /* T-QUEST2: 10 game minutes of travel without a stage change */
}

/* Simulated player: talk to the target quest's filled actor aliases and pick the first available topic that belongs
 * to the quest and was not picked before. Returns 1 if a line started. */
enum { PICKS = 16384 }; /* a whole main quest asks over a thousand things (full: nothing new was ever asked again, MQ301) */
static u32 g_picked[PICKS], g_npicked;
static u8 g_pickn[PICKS]; /* times each picked topic was chosen (a topic on the way to a target is chosen again) */

/* T-QUEST2: dialogue aimed at the next stage. g_tgt = topics of the INFOs whose fragments set the next undone stages of
 * the quest (setter index, set before each talk); g_tspk = the actors those INFOs are for (ANAM speaker or a GetIsID
 * condition). A player choice leads to a target when its topic is one or a line of it offers one (TCLT), depth <= 4:
 * the player follows the conversation tree towards the line that moves the quest on. */
static u32 g_tgt[32], g_ntgt, g_tspk[8], g_ntspk;
/* T-QUEST8: g_tgt2 = the same for the stages after that (the story may have gone another way: Cicero reported to the guard,
 * DB01Misc 40, not his wheel mended, 30) */
static u32 g_tgt2[64], g_ntgt2;
static int topic_depth_to(OskQuestSys *qs, u32 topic, const u32 *tgt, u32 ntgt) {
    u32 q[128], d[128], n = 0, h = 0;
    q[n] = topic;
    d[n++] = 0;
    while (h < n) {
        u32 t = q[h], dep = d[h++];
        for (u32 k = 0; k < ntgt; k++) if (tgt[k] == t) return (int)dep;
        if (dep >= 10) continue; /* T-QUEST8: was 4 (Kodlak's long talk in C04) */
        const OskRecDial *dl = (const OskRecDial *)osk_rec_find(qs->t.dial, t);
        const u32 *il = dl ? (const u32 *)osk_rec_list(qs->t.dial, dl->infos, 1) : NULL;
        for (u32 i = 0; dl && i < dl->infos.count; i++) {
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, il[i]);
            const u32 *ch = in ? (const u32 *)osk_rec_list(qs->t.info, in->choices, 1) : NULL;
            for (u32 c = 0; in && c < in->choices.count; c++) {
                int seen = 0;
                for (u32 j = 0; j < n && !seen; j++) seen = q[j] == ch[c];
                if (!seen && n < 128) { q[n] = ch[c]; d[n++] = dep + 1; }
            }
        }
    }
    return -1;
}
static int topic_depth(OskQuestSys *qs, u32 topic) { return topic_depth_to(qs, topic, g_tgt, g_ntgt); }
/* T-QUEST8: a topic is picked with a speaker: the same question to the next one is new ("Have you ever heard of the Augur
 * of Dunlain?", MG04) */
/* ... and so is one that gets another answer now (Balgruuf's "Are you ready to spring the trap", MQ301) */
static u32 pick_key(u32 topic, u32 who) {
    const u32 info = who ? osk_dialogue_pick_info(topic, who) : 0;
    return (info ? info : topic) ^ (who * 0x9E3779B1u);
}
static u32 pick_slot(u32 topic) {
    for (u32 k = 0; k < g_npicked; k++) if (g_picked[k] == topic) return k;
    if (g_npicked >= PICKS) return PICKS - 1;
    g_picked[g_npicked] = topic;
    g_pickn[g_npicked] = 0;
    return g_npicked++;
}
static u32 pick_count(u32 topic) {
    for (u32 k = 0; k < g_npicked; k++) if (g_picked[k] == topic) return g_pickn[k];
    return g_npicked >= PICKS ? 99 : 0;
}
/* The choice to make in view v: the one nearest a target topic (each at most 3 times), else the first unseen topic of
 * `quest` (the previous behaviour); -1 = none. */
static u32 g_talk_actor; /* T-QUEST3: the actor the simulated player chose to talk to (not a Force Greet) */
static int is_rumor_topic(OskQuestSys *qs, u32 topic) {
    const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, topic);
    return d && d->subtype == OSK_FOURCC('R', 'U', 'M', 'O');
}
/* T-QUEST6: `topic` has an answer that sets a stage of `quest` the quest went past without (a forced or script-set
 * stage skipped it). Picking it would replay an earlier part of the quest: MQ303 at stage 120 (Skuldafn reached through
 * the forced MQ301 230) still offered Odahviing's "Take me to Skuldafn", whose stage 50 takes the controls away and
 * stage 100, already done, never gives them back. */
static int stage_still_asked(OskQuestSys *qs, u32 quest, u32 stage) { /* T-QUEST8: an earlier objective is still open (one of three
                                                                        * pieces to bring, in any order: DA07) */
    for (u32 o = stage > 40 ? stage - 40 : 1; o <= stage; o++)
        if ((osk_quest_objective_state(qs, quest, o) & 7) == OSK_QOBJ_DISPLAYED) return osk_quest_objective_state(qs, quest, o) >= 0;
    return 0;
}
static int topic_sets_skipped_stage(OskQuestSys *qs, u32 quest, u32 topic) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0 || !qs->t.info) return 0;
    s32 st = osk_quest_get_stage(qs, quest);
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    for (u32 k = 0; k < qs->qrows[qi].stages.count; k++) {
        if ((s32)sg[k].index >= st || osk_quest_stage_done(qs, quest, sg[k].index) || stage_still_asked(qs, quest, sg[k].index)) continue;
        const OskStageSetter *set[32];
        u32 ns = osk_setters_find(quest, sg[k].index, set, 32);
        for (u32 j = 0; j < ns; j++) {
            if (set[j]->form_kind != OSK_SCR_BK_INFO) continue;
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, set[j]->form);
            if (in && in->topic == topic) return 1;
        }
    }
    return 0;
}
static int replay_choice(OskQuestSys *qs, u32 quest, const OskDialogueView *v) {
    int best = -1, bd = 99;
    /* T-QUEST4: the rumours choice answers with one rumour topic in turn: ask it while a target is a rumour */
    int want_rumor = 0;
    for (u32 k = 0; k < g_ntgt && !want_rumor; k++) want_rumor = is_rumor_topic(qs, g_tgt[k]);
    for (u32 c = 0; g_ntgt && c < v->nchoices; c++) {
        int seen = 0;
        for (u32 k = 0; k < g_npicked; k++) if (g_picked[k] == pick_key(v->choice_topic[c], v->speaker) && g_pickn[k] >= 5) seen = 1;
        if (seen || topic_sets_skipped_stage(qs, quest, v->choice_topic[c])) continue;
        int dd = want_rumor && is_rumor_topic(qs, v->choice_topic[c]) ? 1 : topic_depth(qs, v->choice_topic[c]);
        /* T-QUEST8: a line that led nowhere (a persuasion that failed, MQ301's Balgruuf): another way first */
        const int cost = dd < 0 ? 99 : dd + 3 * (int)pick_count(pick_key(v->choice_topic[c], v->speaker));
        if (dd >= 0 && cost < bd) { bd = cost; best = (int)c; }
    }
    if (getenv("OSK_TALK_LIST"))
        for (u32 c = 0; c < v->nchoices; c++)
            OSK_LOGI("choice %u/%u of %08x (quest %s): %08x depth %d picks %u skip %d", c, (unsigned)v->nchoices, (unsigned)v->info, osk_quest_edid(qs, quest),
                     (unsigned)v->choice_topic[c], topic_depth(qs, v->choice_topic[c]), (unsigned)pick_count(pick_key(v->choice_topic[c], v->speaker)),
                     topic_sets_skipped_stage(qs, quest, v->choice_topic[c]));
    /* ... and the answers of this very line not tried yet before one that was (it may lead there over a longer way) */
    const OskRecInfo *line = v->info && qs->t.info ? (const OskRecInfo *)osk_rec_find(qs->t.info, v->info) : NULL;
    if (best >= 0 && line && line->choices.count > 1 && pick_count(pick_key(v->choice_topic[best], v->speaker)) >= 1)
        for (u32 c = 0; c < v->nchoices; c++) {
            const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, v->choice_topic[c]);
            if (d && d->quest == quest && !pick_count(pick_key(v->choice_topic[c], v->speaker)) &&
                !topic_sets_skipped_stage(qs, quest, v->choice_topic[c])) return (int)c;
        }
    if (best >= 0) return best;
    bd = 99;
    for (u32 c = 0; g_ntgt2 && c < v->nchoices; c++) {
        if (pick_count(pick_key(v->choice_topic[c], v->speaker)) >= 5 || topic_sets_skipped_stage(qs, quest, v->choice_topic[c])) continue; /* asked again after a failed Persuade: the other answer then */
        const int dd = topic_depth_to(qs, v->choice_topic[c], g_tgt2, g_ntgt2);
        const int cost = dd < 0 ? 99 : dd + 3 * (int)pick_count(pick_key(v->choice_topic[c], v->speaker));
        if (dd >= 0 && cost < bd) { bd = cost; best = (int)c; }
    }
    if (best >= 0) return best;
    for (u32 c = 0; c < v->nchoices; c++) {
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, v->choice_topic[c]);
        if (!d || d->quest != quest || topic_sets_skipped_stage(qs, quest, v->choice_topic[c])) continue;
        int seen = 0;
        for (u32 k = 0; k < g_npicked; k++) seen |= g_picked[k] == v->choice_topic[c];
        if (!seen) return (int)c;
    }
    /* T-QUEST3: the conversation opened on another quest's blocking branch (Brunwulf's "Anyone who's not a Nord..."
     * before the Favor topics): a player answers it to get to the topic list; the first answer, once per topic */
    const OskRecDial *cur = v->topic ? (const OskRecDial *)osk_rec_find(qs->t.dial, v->topic) : NULL;
    if (!getenv("OSK_NO_BLOCK_ANSWER") && cur && (cur->branch_flags & 0x2) && v->nchoices && v->speaker && v->speaker == g_talk_actor) {
        u32 s = pick_slot(pick_key(v->choice_topic[0], v->speaker));
        if (s < PICKS - 1 && g_pickn[s] < 1) return 0; /* T-QUEST8: whatever stage it sets: there is no way past it (Astrid, DB04a) */
    }
    return -1;
}
static void tspk_add(u32 who) {
    for (u32 t = 0; t < g_ntspk; t++) if (g_tspk[t] == who) return;
    if (g_ntspk < 8) g_tspk[g_ntspk++] = who;
}
static void replay_find_speakers(OskQuestSys *qs, const OskRecInfo *in, u32 info);
static void replay_dialogue_targets(OskQuestSys *qs, u32 q, s32 st, int have_setters) {
    g_ntgt = g_ntgt2 = g_ntspk = 0;
    if (!have_setters) return;
    int qi = osk_q_index(qs, q);
    if (qi < 0) return;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    /* T-QUEST8: a quest that does not run yet: what starts it (OSK_SETTER_START), or sets a stage of it */
    for (s32 k = osk_quest_is_running(qs, q) ? 0 : -1; k < (s32)qs->qrows[qi].stages.count; k++) { /* the lowest undone stage with dialogue setters */
        if (k >= 0 && (osk_quest_stage_done(qs, q, sg[k].index) ||
                       (sg[k].index <= (u32)(st > 0 ? st : 0) && !(st > 0 && stage_still_asked(qs, q, sg[k].index))))) continue;
        const OskStageSetter *set[64];
        u32 ns = osk_setters_find(q, k < 0 ? OSK_SETTER_START : sg[k].index, set, 64);
        const int later = g_ntgt != 0;
        for (u32 j = 0; j < ns; j++) {
            if (set[j]->form_kind != OSK_SCR_BK_INFO) continue;
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, set[j]->form);
            if (!in) continue;
            int dup = 0;
            for (u32 t = 0; t < g_ntgt; t++) dup |= g_tgt[t] == in->topic;
            if (later) {
                if (!dup && g_ntgt2 < 64) g_tgt2[g_ntgt2++] = in->topic;
                continue;
            }
            if (!dup && g_ntgt < 32) g_tgt[g_ntgt++] = in->topic;
            u32 npc = 0, who = 0; /* T-QUEST8: the conditions first: ANAM may name the voice only (the Augur's NPC_, MG04) */
            for (u32 c = 0; !npc && !who && c < in->cond.count; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
                if (!cd || cd->run_on != 0 || (cd->flags & OSK_COND_F_OR)) continue;
                if (cd->func == 72) npc = cd->param1; /* GetIsID */
                else if (cd->func == 566) { /* GetIsAliasRef: the alias of the topic's quest */
                    const OskRecDial *dl = (const OskRecDial *)osk_rec_find(qs->t.dial, in->topic);
                    who = dl ? osk_quest_alias_ref(qs, dl->quest, cd->param1) : 0;
                }
            }
            if (!npc && !who) npc = in->speaker;
            if (who && g_ntspk < 8) {
                int have = 0;
                for (u32 t = 0; t < g_ntspk; t++) have |= g_tspk[t] == who;
                if (!have) g_tspk[g_ntspk++] = who;
            }
            if (!npc && !who) { replay_find_speakers(qs, in, set[j]->form); continue; }
            if (!npc || g_ntspk >= 8) continue;
            /* a placed actor of that NPC (first in form order); T-QUEST8: or a talking activator (the Augur, a shrine) */
            const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
            const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
            const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
            for (u32 r = 0; r < h->count; r++) {
                if (rows[r].base != npc) continue;
                int have = 0;
                for (u32 t = 0; t < g_ntspk; t++) have |= g_tspk[t] == keys[r];
                if (!have) g_tspk[g_ntspk++] = keys[r];
                break;
            }
        }
    }
}

static int g_bot_on, g_walk_all; /* --bot, --walk-speakers */
static int bot_gate(OskQuestSys *qs, u32 quest, u32 actor);
static int bot_cut_off(OskQuestSys *qs, u32 actor);
static int bot_approach(OskQuestSys *qs, u32 actor); /* T-QUEST4: walk to a far speaker before talking (bot runs) */
/* T-QUEST8: what the player would find to say to `actor`: 2 = a choice on the way to a target topic, 1 = an unseen topic of
 * the quest, 0 = nothing (no conversation is opened: the greeting alone can set a stage) */
static int talk_interest(OskQuestSys *qs, u32 quest, u32 actor) {
    u32 tp[64], n = osk_dialogue_list_topics(actor, tp, 64);
    int r = 0;
    for (u32 i = 0; i < n; i++) {
        u32 picks = 0, any = 0; /* this speaker; anybody */
        for (u32 k = 0; k < g_npicked; k++) {
            if (g_picked[k] == pick_key(tp[i], actor)) picks = g_pickn[k];
            if (g_picked[k] == tp[i]) any = g_pickn[k];
        }
        if (topic_sets_skipped_stage(qs, quest, tp[i])) continue;
        if (picks < 3 && g_ntgt && topic_depth(qs, tp[i]) >= 0) return 2;
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, tp[i]);
        if ((!any && d && d->quest == quest) || (picks < 4 && g_ntgt2 && topic_depth_to(qs, tp[i], g_tgt2, g_ntgt2) >= 0)) r = 1;
    }
    return r;
}
static int replay_talk(OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    /* the quest's actor aliases, then the actors the next stage's lines are for (T-QUEST2). The replay talks to them
     * wherever they are, except (T-QUEST4) that a bot first walks to a far speaker that has one of the target lines:
     * the triggers on the way and the scenes the game starts near the speaker (MQ105's Einarth scene) then run.
     * Returns 1 = talked, 2 = walking to the speaker first, 0 = nothing to say */
    const u32 people = q->aliases.count + g_ntspk;
    for (u32 it = g_walk_all ? 0 : 2 * people; it < 3 * people; it++) {
        /* T-QUEST8: those with a line towards the next stage first (--walk-speakers), then the rest. W4B: of those, the
         * ones in the town the player is in before the others (a bounty: its innkeeper, not the steward in the city) */
        const u32 i = it % people;
        const int pass = it >= 2 * people;
        if (i < q->aliases.count && a[i].kind != OSK_QALIAS_REF) continue;
        u32 actor = i < q->aliases.count ? qs->alias_fill[q->aliases.first + i] : g_tspk[i - q->aliases.count];
        const OskRecRefLoc *l = actor ? osk_q_refl(qs, actor) : NULL;
        if (!l || (!(l->flags & OSK_REFL_ACTOR) && !osk_quest_is_talking_activator(qs, actor)) || osk_q_ref_dead(qs, actor)) continue;
        if (it < people && !(qs->player_location && osk_quest_location_in(qs, osk_q_ref_location(qs, actor), qs->player_location))) continue;
        const RefState *drs = osk_q_ref(qs, actor, 0);
        if (drs && (drs->flags & RS_DISABLED_SET) && (drs->flags & RS_DISABLED)) continue; /* T-QUEST7: Disable()d: nobody there */
        if (bot_gate(qs, quest, actor)) return 2;
        if (g_walk_all && osk_quest_ref_disabled(qs, actor)) continue; /* T-QUEST8: not there (yet): MG08's Quaranir */
        const char *dbg = getenv("OSK_TALK_DEBUG"); /* INFO id: its conditions, one by one, for this speaker (debug) */
        const OskRecInfo *din = dbg && qs->t.info ? (const OskRecInfo *)osk_rec_find(qs->t.info, (u32)strtoul(dbg, NULL, 16)) : NULL;
        if (din) {
            const OskRecDial *dd = (const OskRecDial *)osk_rec_find(qs->t.dial, din->topic);
            OskCondCtx ctx = {dd ? dd->quest : 0, actor, OSK_PLAYER_REF, NULL, actor, 1};
            OSK_LOGI("talk debug %s info %s: quest running %d", osk_quest_ref_name(qs, actor), dbg, dd ? osk_quest_is_running(qs, dd->quest) : -1);
            for (u32 k = 0; k < din->cond.count; k++) {
                OskRecCondRef one = {din->cond.first + k, 1};
                const OskRecCond *dc = osk_quest_cond_at(qs, one.first);
                OSK_LOGI("   cond f%u p1 %08x (%s) p2 %08x str '%s' run %u op %u v %g fl %x -> %d", dc->func, (unsigned)dc->param1,
                         osk_quest_edid(qs, dc->param1), (unsigned)dc->param2, dc->str ? osk_quest_strd(qs, dc->str) : "", dc->run_on,
                         dc->op, (double)dc->value.f, dc->flags, osk_quest_cond_eval(qs, one, &ctx));
            }
        }
        {
            int has_target = 0;
            for (u32 t = 0; t < g_ntgt && !has_target; t++) has_target = osk_dialogue_pick_info(g_tgt[t], actor) != 0;
            if (g_walk_all) { /* T-QUEST8: whoever the player has something to say to, the player walks to */
                int want = has_target ? 2 : talk_interest(qs, quest, actor);
                if (!pass && want < 2) continue;
                if (want && bot_approach(qs, actor)) return 2;
            } else if (has_target && i < q->aliases.count && bot_approach(qs, actor)) return 2; /* the quest's own people */
        }
        if (g_walk_all && bot_cut_off(qs, actor)) continue; /* T-QUEST8: no way leads there (yet): the inside of the Star, DA01 */
        if (!osk_dialogue_begin(actor)) continue;
        g_talk_actor = actor;
        u32 greet = osk_dialogue_view()->info;
        /* skip the greeting */
        OskDialogueInput skip = {0, 0, 0, 0, 1};
        for (int k = 0; k < 64 && osk_dialogue_active() && osk_dialogue_view()->speaking; k++) osk_dialogue_update(0.1f, &skip);
        const OskDialogueView *v = osk_dialogue_view();
        int ci = osk_dialogue_active() ? replay_choice(qs, quest, v) : -1;
        if (ci >= 0) {
            u32 c = (u32)ci;
            g_pickn[pick_slot(pick_key(v->choice_topic[c], v->speaker))]++;
            g_pickn[pick_slot(v->choice_topic[c])]++;
            char said[96];
            snprintf(said, sizeof said, "%s", v->choices[c]);
            osk_dialogue_choose(c);
            OSK_LOGI("replay: player talks to %s (%08x, greeting %08x), picks \"%s\" (answer INFO %08x)", v->speaker_name,
                     (unsigned)actor, (unsigned)greet, said, (unsigned)osk_dialogue_view()->info);
            return 1;
        }
        if (getenv("OSK_TALK_LIST")) { /* T-QUEST3 debug: what the conversation offered */
            const OskRecDial *gd = osk_dialogue_active() && v->topic ? (const OskRecDial *)osk_rec_find(qs->t.dial, v->topic) : NULL;
            OSK_LOGI("talk list %s (greeting %08x, topic %08x quest %s branch %x, active %d): %u choices, targets %u", osk_quest_ref_name(qs, actor),
                     (unsigned)greet, osk_dialogue_active() ? (unsigned)v->topic : 0u, gd ? osk_quest_edid(qs, gd->quest) : "-",
                     gd ? (unsigned)gd->branch_flags : 0u, osk_dialogue_active(), osk_dialogue_active() ? v->nchoices : 0u, g_ntgt);
            for (u32 c = 0; osk_dialogue_active() && c < v->nchoices; c++)
                OSK_LOGI("   choice %u topic %08x \"%s\" depth %d", c, (unsigned)v->choice_topic[c], v->choices[c], topic_depth(qs, v->choice_topic[c]));
            for (u32 t = 0; t < g_ntgt; t++) {
                const OskRecDial *td = (const OskRecDial *)osk_rec_find(qs->t.dial, g_tgt[t]);
                OSK_LOGI("   target topic %08x branch %08x flags %x subtype %.4s pick %08x", (unsigned)g_tgt[t], td ? (unsigned)td->branch : 0u,
                         td ? (unsigned)td->branch_flags : 0u, td ? (const char *)&td->subtype : "----", (unsigned)osk_dialogue_pick_info(g_tgt[t], actor));
                /* parents: topics with an INFO that links to the target (TCLT) */
                const OskRecTableHeader *ih = (const OskRecTableHeader *)qs->t.info;
                const u32 *ik = (const u32 *)((const u8 *)qs->t.info + ih->keys_offset);
                const OskRecInfo *ir = (const OskRecInfo *)((const u8 *)qs->t.info + ih->rows_offset);
                for (u32 r = 0; r < ih->count; r++) {
                    const u32 *ch = (const u32 *)osk_rec_list(qs->t.info, ir[r].choices, 1);
                    for (u32 c = 0; c < ir[r].choices.count; c++) if (ch[c] == g_tgt[t]) {
                        const OskRecDial *pd = (const OskRecDial *)osk_rec_find(qs->t.dial, ir[r].topic);
                        OSK_LOGI("      parent INFO %08x topic %08x flags %x subtype %.4s quest %s pick %08x", (unsigned)ik[r], (unsigned)ir[r].topic,
                                 pd ? (unsigned)pd->branch_flags : 0u, pd ? (const char *)&pd->subtype : "----", pd ? osk_quest_edid(qs, pd->quest) : "-",
                                 (unsigned)osk_dialogue_pick_info(ir[r].topic, actor));
                    }
                }
            }
        }
        osk_dialogue_end();
    }
    return 0;
}

/* T-QUEST2: after a line of a conversation the replay opened, the player picks the next offered topic of the same
 * quest it has not picked yet (the dialogue tree: Alvor's "supplies" line offers the topic whose answer sets MQ102A 50).
 * Returns 1 if a choice was made. */
static int replay_continue(OskQuestSys *qs, u32 quest) {
    const OskDialogueView *v = osk_dialogue_view();
    int ci = replay_choice(qs, quest, v);
    /* a line that asks for an answer gets one, whatever quest the answer belongs to: what it sets may be a condition of the
     * quest's own topics (Nazir: "Astrid said you'd have some work" -> the contracts) */
    const OskRecInfo *line = ci < 0 && v->speaker == g_talk_actor && v->info ? (const OskRecInfo *)osk_rec_find(qs->t.info, v->info) : NULL;
    const u32 *links = line && line->choices.count ? (const u32 *)osk_rec_list(qs->t.info, line->choices, 1) : NULL;
    for (u32 k = 0; links && ci < 0 && k < line->choices.count; k++)
        for (u32 c = 0; ci < 0 && c < v->nchoices; c++)
            if (v->choice_topic[c] == links[k] && !pick_count(pick_key(links[k], v->speaker)) && !topic_sets_skipped_stage(qs, quest, links[k]))
                ci = (int)c;
    if (ci >= 0) {
        u32 c = (u32)ci;
        g_pickn[pick_slot(pick_key(v->choice_topic[c], v->speaker))]++;
            g_pickn[pick_slot(v->choice_topic[c])]++;
        char said[96];
        snprintf(said, sizeof said, "%s", v->choices[c]);
        osk_dialogue_choose(c);
        OSK_LOGI("replay: player goes on with %s, picks \"%s\" (answer INFO %08x)", v->speaker_name, said, (unsigned)osk_dialogue_view()->info);
        return 1;
    }
    return 0;
}

#include "asset/pak.h"
#include "audio/audio.h"
#include <osk/actors.h>

/* Same voice-type source as the app (osk_actors_traits_npc): ACHR.npc -> NPCA.traits_npc from actor_records.osk.
 * Used by the dialogue module and (Q3) by the quest conditions (GetIsVoiceType/GetIsRace/GetIsSex via the world fns). */
static void *g_achr, *g_npca;
static void *load_table(OskPak *p, u32 fourcc) {
    const OskPakEntry *e = p ? osk_pak_find(p, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0)) : NULL;
    void *m = e ? malloc(e->size) : NULL;
    if (m && osk_pak_read_sync(p, e, 0, m, e->size) != (s64)e->size) { free(m); m = NULL; }
    return m;
}
static u32 replay_traits_npc(void *user, u32 ref) {
    (void)user;
    const OskRecActorRef *r = g_achr ? (const OskRecActorRef *)osk_rec_find(g_achr, ref) : NULL;
    if (!r || !r->npc) return 0;
    const OskRecNpcLook *l = g_npca ? (const OskRecNpcLook *)osk_rec_find(g_npca, r->npc) : NULL;
    return l && l->traits_npc ? l->traits_npc : r->npc;
}
/* T-QUEST2: item record tables (records.osk), HOST only: the simulated player takes quest items it reaches */
static void *g_items[9];
static void *g_shou, *g_spel; /* T-QUEST5: shouts the bot can use (SHOU words / spells, SPEL effects), HOST only */
static int replay_is_item(u32 base) {
    for (u32 i = 0; base && i < 9; i++)
        if (g_items[i] && osk_rec_find(g_items[i], base)) return 1;
    return 0;
}
static int replay_is_worn(u32 base) { /* a weapon or a piece of armour (an amulet) */
    for (u32 i = 0; base && i < 2; i++)
        if (g_items[i] && osk_rec_find(g_items[i], base)) return 1;
    return 0;
}
static void replay_actor_tables(const char *data_root) {
    char ap[512];
    snprintf(ap, sizeof ap, "%sactor_records.osk", data_root);
    OskPak *arp = osk_pak_mount(ap);
    g_achr = load_table(arp, OSK_FOURCC('A', 'C', 'H', 'R'));
    g_npca = load_table(arp, OSK_FOURCC('N', 'P', 'C', 'A'));
    if (arp) osk_pak_unmount(arp);
#ifndef __vita__
    static const char k[9][5] = {"WEAP", "ARMO", "AMMO", "MISC", "KEYM", "BOOK", "ALCH", "INGR", "SLGM"};
    snprintf(ap, sizeof ap, "%srecords.osk", data_root);
    OskPak *rp = osk_pak_mount(ap);
    for (int i = 0; i < 9; i++) g_items[i] = load_table(rp, OSK_FOURCC(k[i][0], k[i][1], k[i][2], k[i][3]));
    g_shou = load_table(rp, OSK_FOURCC('S', 'H', 'O', 'U'));
    g_spel = load_table(rp, OSK_FOURCC('S', 'P', 'E', 'L'));
    if (rp) osk_pak_unmount(rp);
#endif
}
static void replay_actor_tables_free(void) {
    for (int i = 0; i < 9; i++) { free(g_items[i]); g_items[i] = NULL; }
    free(g_shou);
    free(g_spel);
    g_shou = g_spel = NULL;
    free(g_achr);
    free(g_npca);
    g_achr = g_npca = NULL;
}
static int g_navpath; /* T-QUEST2: whole-data navmesh loaded (navpath.c) */
static u64 g_hook_us;  /* time inside replay_path this frame: HOST tool work, not quest CPU (excluded from frame us) */
static u32 replay_path(void *user, u32 ref, const f32 from[3], const f32 to[3], u32 world, u32 cell, f32 (*pts)[3], u32 max) {
    (void)user; (void)ref;
    if (!g_navpath) return 0;
    u64 t = osk_time_us();
    u32 n = osk_navpath_find(from, to, world, cell, pts, max);
    g_hook_us += osk_time_us() - t;
    return n;
}

/* T-QUEST2: the player's location, from the same cell -> location table the app falls back to (soundscape.osk OSSC
 * cells: XLCN of every exterior and interior cell). */
#include <osk/soundscape.h>
static void *g_ssc;
static const OskSscCell *g_ssc_cells;
static u32 g_ssc_n;
static void replay_locations_load(const char *data_root) {
    char p[512];
    snprintf(p, sizeof p, "%ssoundscape.osk", data_root);
    OskPak *pk = osk_pak_mount(p);
    const OskPakEntry *e = pk ? osk_pak_find(pk, OSK_SSC_KEY) : NULL;
    if (e && (g_ssc = malloc(e->size)) != NULL && osk_pak_read_sync(pk, e, 0, g_ssc, e->size) == (s64)e->size)
        g_ssc_cells = (const OskSscCell *)osk_ssc_section(g_ssc, OSK_SSC_SEC_CELLS, &g_ssc_n);
    if (pk) osk_pak_unmount(pk);
    OSK_LOGI("replay: %u cells with locations (soundscape.osk)", g_ssc_n);
}
static u32 replay_location(const f32 pos[3], u32 world, u32 cell) {
    /* binary search, as the app's soundscape lookup: cells sorted by (world, grid y, grid x), interiors (world 0) by form */
    s32 gx = (s32)floorf(pos[0] / 4096.f), gy = (s32)floorf(pos[1] / 4096.f);
    u32 lo = 0, hi = g_ssc_n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        const OskSscCell *c = &g_ssc_cells[mid];
        int less = cell ? (c->world != 0 ? 0 : c->form_id < cell)
                        : c->world != world ? c->world < world : c->grid_y != gy ? c->grid_y < gy : c->grid_x < gx;
        if (less) lo = mid + 1; else hi = mid;
    }
    u32 loc = 0;
    if (lo < g_ssc_n) {
        const OskSscCell *c = &g_ssc_cells[lo];
        loc = (cell ? (c->world == 0 && c->form_id == cell) : (c->world == world && c->grid_x == gx && c->grid_y == gy)) ? c->location : 0;
    }
    if (!loc && !cell) loc = osk_quest_exterior_location(osk_quest_app_sys(), world, gx, gy); /* T-QUEST7: as the app */
    return loc;
}
static u32 replay_ref_location(void *user, const f32 pos[3], u32 world, u32 cell) { (void)user; return replay_location(pos, world, cell); }
static s32 replay_level(void *user, u32 actor) {
    (void)user;
    return actor == OSK_PLAYER_REF ? atoi(getenv("OSK_REPLAY_LEVEL")) : -1;
}
static void replay_world_fns(OskQuestSys *qs) {
    OskQuestWorldFns wf;
    memset(&wf, 0, sizeof wf);
    wf.actor_traits_npc = replay_traits_npc;
    wf.path = replay_path;
    wf.location = replay_ref_location;
    osk_quest_sys_set_world_fns(qs, &wf);
    if (getenv("OSK_REPLAY_LEVEL")) { /* T-QUEST8: the player's level (the Daedric quests ask for 10..30); 1 without it */
        static OskQuestAvFns av;
        av.level = replay_level;
        osk_quest_sys_set_av_fns(qs, &av);
    }
}


/* ---------------------------------------------------------------- T-QUEST: simulated player
 * A deterministic stand-in for a player (HOST replays have no input): it follows the player's own AI package when
 * scripts made the player AI-driven or put it in a scene package action; else, with movement controls enabled, it walks
 * behind an actor escorting it, else to the active objective target of the replayed quest (doors between spaces taken
 * through the 'DOOR' table, activating what it arrives at), and it fights hostile actors of the replayed quest's
 * aliases near it (abstract: a hostile within 1200 units dies after 3 s, counted as a bot kill). Its position is what
 * trigger volumes, distance conditions and Is3DLoaded see. Speeds: run 300 units/s. */
typedef struct Bot {
    f32 pos[3];
    u32 world, cell;
    u32 fight, last_act;
    f32 fight_t, act_cool;
    u32 body; /* T-QUEST8: the quest's enemy that just died: the bot goes there (Sahloknir's soul, MQ106, wants it near) */
    f32 body_t;
    u32 fight_to_death; /* T-QUEST8: goes on although the target does not fight back */
    u32 kills, activations, door_hops, teleports, items;
    f32 walked;
    f32 idle_t, trig_t, trig_pos[3]; /* at the objective with nothing happening: walk through pending set-stage triggers */
    u32 trig, trig_walks, wait_trig;
    f32 via_t, via_pos[3];
    u32 via;
    u32 horse; /* W4B: the horse the player mounted: it comes along outside (MS03: Frost, to Louis Letrush) */
    u32 lead, follows; /* the last actor that talked to the player: followed while its package travels */
    f32 lead_t;
    /* T-QUEST2: navmesh waypoints of the current walk (navpath.c), travelling counts as progress */
    f32 wp[32][3], wp_goal[3];
    u32 nwp, iwp, wp_space, wp_none;
    u32 moved;          /* walked this frame */
    u32 loc;            /* current location (LCTN) */
    /* T-QUEST2: stalled, the player goes to what the next stage's setter is attached to (setters.c) and uses it */
    u32 act_ref, act_how, tried[64], ntried, acts, act_item;
    u32 waits; /* T-QUEST8: 6-hour waits in the current stage */
    u32 presses; /* T-QUEST7: buttons pressed in the Tower of Mzark */
    f32 act_t, act_pos[3];
    f32 np_goal[3], np_best; /* T-QUEST3: progress towards the current walk goal */
    u32 np_w, np_c, np_frames;
    /* T-QUEST4: walking to a speaker before the talk (once per actor and stage) */
    u32 approach, app_done[16], napp, talk_now;
    f32 app_t;
    /* T-QUEST5: shouts (equipped as soon as one is known; stalled, each known shout is used once per stage) */
    u32 shout_tried[64], nshout_tried, shouts, shout_hits;
    u32 seen_refs[128], nseen; /* T-QUEST8: things of the quest looked into in the current stage (bot_explore) */
    u32 cast_tried[64], ncast_tried; /* T-QUEST8: spells cast in the current stage */
    f32 wall_t; /* T-QUEST7: shouting at an invisible wall */
    u32 gate, gate_last; /* T-QUEST7: trigger to walk into before a speaker appears; the last one tried */
    f32 gate_pos[3], gate_t;
    u32 way_tried[8], nway; /* closed doors the bot went to open this stage (bot_open_way) */
    u32 beaten[16], nbeaten; /* T-QUEST7: essential actors beaten this stage */
    f32 equip_t;
} Bot;
static Bot g_bot;
static int a_kind_ref(u32 k) { return k == OSK_QALIAS_REF; }
/* T-QUEST8: the targets of the quest's own open objectives (the player follows this quest's markers; the HUD list holds
 * eight targets of every running quest, the tracked quest's first) */
static int bot_is_actor(OskQuestSys *qs, u32 f);
static f32 bot_d2(const f32 a[3], const f32 b[3]);
/* W4B: the player uses it; a horse is mounted */
static int bot_activate(OskQuestSys *qs, u32 ref, u32 who) {
    const u32 base = osk_q_ref_base(qs, ref);
    const int done = osk_quest_activate(qs, ref, who);
    if (who == OSK_PLAYER_REF && base && qs->t.hrse && osk_rec_find(qs->t.hrse, base) && !osk_q_ref_dead(qs, ref) && !osk_quest_ref_disabled(qs, ref)) {
        if (g_bot.horse != ref) OSK_LOGI("replay bot: rides %08x %s", (unsigned)ref, osk_quest_ref_name(qs, ref));
        g_bot.horse = ref;
        osk_quest_set_last_horse(qs, ref);
    }
    return done;
}
static void bot_ride(OskQuestSys *qs) {
    RefState *h = g_bot.horse && !g_bot.cell ? osk_q_ref(qs, g_bot.horse, 1) : NULL; /* inside: it waits where he got off */
    if (!h) return;
    if (osk_q_ref_dead(qs, g_bot.horse) || osk_quest_ref_disabled(qs, g_bot.horse)) { g_bot.horse = 0; return; }
    if (h->world == g_bot.world && !h->cell && bot_d2(h->pos, g_bot.pos) < 100.f) return;
    memcpy(h->pos, g_bot.pos, 12);
    h->world = g_bot.world;
    h->cell = 0;
    h->flags |= RS_MOVED;
}
static u32 bot_targets(OskQuestSys *qs, u32 quest, OskQuestTarget *out, u32 cap) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0 || !osk_quest_is_running(qs, quest)) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
    u32 n = 0;
    for (u32 alt = 0; alt < 2; alt++) /* T-QUEST8: the alternatives ("ORed with previous", optional ones) last */
        for (u32 i = 0; i < q->objectives.count && n < cap; i++) {
            u8 st = qs->obj_state[q->objectives.first + i];
            const char *text = osk_q_str(qs, o[i].text);
            const u32 is_alt = (o[i].flags & 1u) || (text && !strncmp(text, "(Opt", 4)); /* "(Optional) Talk to Esbern" */
            if (is_alt == alt && (st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)))
                n += osk_quest_objective_targets(qs, quest, o[i].index, out + n, cap - n);
        }
    /* an earlier objective that points at a dead body (the researcher of MG06) is over, whatever the quest says */
    u32 last = 0, m = 0;
    for (u32 i = 0; i < q->objectives.count; i++) {
        const u8 st = qs->obj_state[q->objectives.first + i];
        if ((st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) && o[i].index > last) last = o[i].index;
    }
    for (u32 i = 0; i < n; i++) {
        u32 nt = 0; /* several targets by conditions (DA07: the body, then the vault): it goes on */
        for (u32 k = 0; k < q->objectives.count && !nt; k++) if (o[k].index == out[i].objective) nt = o[k].target_count;
        if (nt > 1 || out[i].objective == last || !bot_is_actor(qs, out[i].alias_ref) || !osk_q_ref_dead(qs, out[i].alias_ref)) out[m++] = out[i];
    }
    n = m;
    return n;
}
static void bot_progress(void) { g_bot.idle_t = 0; g_bot.trig = 0; g_bot.trig_t = 0; g_bot.via = 0; g_bot.via_t = 0; }

static void bot_moved(void *user, const f32 pos[3], f32 rot_z, u32 world, u32 cell) {
    (void)user; (void)rot_z;
    memcpy(g_bot.pos, pos, 12);
    g_bot.world = cell ? 0 : world;
    g_bot.cell = cell;
    g_bot.teleports++;
}
static f32 bot_d2(const f32 a[3], const f32 b[3]) {
    f32 dx = a[0] - b[0], dy = a[1] - b[1];
    return sqrtf(dx * dx + dy * dy);
}
/* T-QUEST4: a line with no fixed speaker (no ANAM, no AND-level GetIsID / GetIsAliasRef): rumours for any innkeeper,
 * pointers for "a guard" or one of several NPCs (OR'd GetIsID). The player asks the people the line is for: the OR'd
 * GetIsID actors, else the nearest placed actors the line is available from (up to 4; HOST bot only, on a stall). */
static void replay_find_speakers(OskQuestSys *qs, const OskRecInfo *in, u32 info) {
    static u32 memo_info, memo_n, memo[4];
    if (memo_info == info) { for (u32 i = 0; i < memo_n; i++) tspk_add(memo[i]); return; }
    memo_info = info;
    memo_n = 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    for (u32 c = 0; c < in->cond.count && memo_n < 4; c++) {
        const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
        if (!cd || cd->run_on != 0 || cd->func != 72 || cd->op != OSK_COND_EQ) continue;
        for (u32 r = 0; r < h->count; r++)
            if (rows[r].base == cd->param1) {
                if (osk_dialogue_pick_info(in->topic, keys[r])) memo[memo_n++] = keys[r];
                break;
            }
    }
    if (!memo_n) {
        f32 best[4];
        for (u32 i = 0; i < qs->nactor_rows; i++) {
            const u32 r = qs->actor_rows[i];
            const u32 actor = keys[r];
            if (osk_quest_ref_disabled(qs, actor) || !osk_dialogue_pick_info(in->topic, actor)) continue;
            f32 p[3];
            u32 w = 0, c = 0;
            f32 d = osk_quest_ref_position(qs, actor, p, &w, &c) && (c ? c == g_bot.cell : (!g_bot.cell && w == g_bot.world)) ? bot_d2(p, g_bot.pos)
                                                                                                                         : 1e9f + (f32)i;
            u32 at = memo_n < 4 ? memo_n++ : 4;
            if (at == 4) { if (d >= best[3]) continue; at = 3; }
            while (at > 0 && best[at - 1] > d) { best[at] = best[at - 1]; memo[at] = memo[at - 1]; at--; }
            best[at] = d;
            memo[at] = actor;
        }
    }
    for (u32 i = 0; i < memo_n; i++) tspk_add(memo[i]);
    if (memo_n) OSK_LOGI("replay: INFO %08x has no fixed speaker: the player asks %u people (first %08x %s)", (unsigned)info, (unsigned)memo_n,
                         (unsigned)memo[0], osk_quest_ref_name(qs, memo[0]));
}
static int bot_same(u32 w1, u32 c1, u32 w2, u32 c2) { return c1 ? c1 == c2 : (!c2 && w1 == w2); }
static int bot_cut_off(OskQuestSys *qs, u32 actor) {
    f32 p[3], tp[3], dp[3];
    u32 w = 0, c = 0, dw = 0, dc = 0;
    if (!g_bot_on || !osk_quest_ref_position(qs, actor, p, &w, &c) || bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) return 0;
    f32 at[3];
    u32 aw = g_bot.world, ac = g_bot.cell;
    memcpy(at, g_bot.pos, 12);
    for (int hop = 0; hop < 8; hop++) {
        if (bot_same(aw, ac, c ? 0 : w, c)) return 0;
        if (!osk_quest_door_route(qs, aw, ac, at, c ? 0 : w, c, tp, dp, &dw, &dc)) return 1;
        memcpy(at, dp, 12);
        aw = dc ? 0 : dw;
        ac = dc;
    }
    return 1;
}
static int bot_approach(OskQuestSys *qs, u32 actor) {
    if (!g_bot_on || g_bot.approach) return 0;
    for (u32 i = 0; i < g_bot.napp; i++) if (g_bot.app_done[i] == actor) return 0;
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(qs, actor, p, &w, &c)) return 0;
    /* near (< 600): talk; far (another space, or over 4096 units: a trip the player would fast-travel and that eats
     * the census frame budget): talk from here, as before */
    if (g_walk_all) { /* T-QUEST5 (--walk-speakers, the main-quest chain): the player goes to whoever it talks to */
        if (bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) && bot_d2(p, g_bot.pos) < 600.f) return 0;
    } else {
        if (!bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) return 0;
        f32 d = bot_d2(p, g_bot.pos);
        if (d < 600.f || d > 4096.f) return 0;
    }
    if (g_bot.napp < 16) g_bot.app_done[g_bot.napp++] = actor;
    g_bot.approach = actor;
    g_bot.app_t = 0.f;
    g_bot.np_frames = 0; /* T-QUEST7: counted on the previous walk: it ended this one before its first step */
    OSK_LOGI("replay bot: walks to %s (%08x) to talk to them", osk_quest_ref_name(qs, actor), (unsigned)actor);
    return 1;
}
/* T-QUEST7 (bot only): the speaker is not there yet (disabled) and a set-stage trigger of the quest lies near it: the
 * path a player walks leads through it, and it brings the speaker (MQ204 95: the top of the mountain, Paarthurnax lands).
 * The bot flies straight at its goal and missed it. Once per trigger. 1 = walking into it */
static int bot_gate(OskQuestSys *qs, u32 quest, u32 actor) {
    f32 p[3], tp[3];
    u32 w = 0, c = 0;
    if (!g_bot_on || g_bot.gate || g_bot.approach || !osk_quest_ref_disabled(qs, actor) || !osk_quest_ref_position(qs, actor, p, &w, &c) ||
        !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c))
        return 0;
    u32 t = osk_quest_pending_stage_trigger(qs, &quest, 1, g_bot.world, g_bot.cell, p, 8000.f, tp);
    if (!t || t == g_bot.gate_last) return 0;
    g_bot.gate = g_bot.gate_last = t;
    g_bot.gate_t = 0.f;
    memcpy(g_bot.gate_pos, tp, 12);
    g_bot.np_frames = 0;
    g_bot.trig_walks++;
    OSK_LOGI("replay bot: %s (%08x) is not there yet: walking into trigger %08x", osk_quest_ref_name(qs, actor), (unsigned)actor, (unsigned)t);
    return 1;
}
static int bot_pick_door(OskQuestSys *qs, const f32 tp[3], u32 tw, u32 tc, u32 *door, f32 pos[3]);
static u32 bot_nearest_of(OskQuestSys *qs, u32 base);
/* No way into (gw, gc): its door is disabled and something in front of it has a script that names the door (the slab at
 * Labyrinthian that takes Savos' keystone, MG07). A player uses that thing: the bot goes and activates it, once a stage
 * for each door, then what it was going to use is worth another try. */
static int bot_open_way(OskQuestSys *qs, u32 gw, u32 gc) {
    if (!qs->t.door || !qs->bind) return 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    const OskScrBindHeader *bh = (const OskScrBindHeader *)qs->bind;
    const OskScrBindForm *bf = (const OskScrBindForm *)((const u8 *)qs->bind + bh->form_off);
    for (u32 i = 0; i < h->count && g_bot.nway < 8; i++) {
        if (!bot_same(gw, gc, rows[i].dest_cell ? 0 : rows[i].dest_world, rows[i].dest_cell) || !osk_quest_ref_disabled(qs, keys[i])) continue;
        int seen = 0;
        for (u32 k = 0; k < g_bot.nway && !seen; k++) seen = g_bot.way_tried[k] == keys[i];
        if (seen) continue;
        g_bot.way_tried[g_bot.nway++] = keys[i];
        for (u32 f = 0; f < bh->form_count; f++) {
            const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf[f].attach_off);
            int names = 0;
            for (u32 k = 0; k < bf[f].attach_count && !names; k++) {
                const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
                for (u32 j = 0; !at[k].alias && j < at[k].prop_count && !names; j++) names = pr[j].value.type == OSK_SCR_T_OBJECT && pr[j].value.v.u == keys[i];
            }
            if (!names) continue;
            const u32 ref = osk_q_refl(qs, bf[f].form_id) ? bf[f].form_id : bot_nearest_of(qs, bf[f].form_id);
            f32 p[3];
            u32 w = 0, c = 0;
            if (!ref || osk_quest_ref_disabled(qs, ref) || !osk_quest_ref_position(qs, ref, p, &w, &c)) continue;
            OSK_LOGI("replay bot: door %08x is closed, %08x opens it: going to use that", (unsigned)keys[i], (unsigned)ref);
            g_bot.act_ref = ref;
            g_bot.act_how = 2;
            g_bot.act_t = 0.f;
            g_bot.act_item = 0;
            g_bot.ntried = 0;
            memcpy(g_bot.act_pos, p, 12);
            return 1;
        }
    }
    return 0;
}
/* Walks towards (goal, space); returns 1 within radius. */
static int bot_walk(OskQuestSys *qs, const f32 goal[3], u32 gw, u32 gc, f32 radius, f32 speed, f32 dt) {
    f32 tgt[3];
    u32 door = 0;
    f32 dest[3] = {0, 0, 0};
    u32 dw = 0, dc = 0;
    { /* T-QUEST3: progress towards this goal (a walk that gets no closer for a game minute is no longer progress) */
        f32 d = bot_same(g_bot.world, g_bot.cell, gw, gc) ? bot_d2(g_bot.pos, goal) : -1.f;
        if (d < 0.f || gw != g_bot.np_w || gc != g_bot.np_c || bot_d2(goal, g_bot.np_goal) > 256.f) {
            memcpy(g_bot.np_goal, goal, 12);
            g_bot.np_w = gw;
            g_bot.np_c = gc;
            g_bot.np_best = d < 0.f ? 1e30f : d;
            g_bot.np_frames = 0;
        } else if (d < g_bot.np_best - 64.f) { g_bot.np_best = d; g_bot.np_frames = 0; }
        else g_bot.np_frames++;
    }
    if (bot_same(g_bot.world, g_bot.cell, gw, gc)) {
        if (bot_d2(g_bot.pos, goal) <= radius) return 1;
        memcpy(tgt, goal, 12);
        /* T-QUEST2: follow the navmesh (roads, corridors) like a player would, not a straight line */
        u32 space = gc ? gc : gw;
        if (g_navpath && bot_d2(g_bot.pos, goal) > 300.f) {
            if (g_bot.wp_space != space || bot_d2(g_bot.wp_goal, goal) > 64.f) {
                g_bot.nwp = g_bot.iwp = g_bot.wp_none = 0;
                g_bot.wp_space = space;
                memcpy(g_bot.wp_goal, goal, 12);
            }
            if (g_bot.iwp < g_bot.nwp && bot_d2(g_bot.pos, g_bot.wp[g_bot.iwp]) > 2048.f) g_bot.nwp = g_bot.iwp = 0;
            while (g_bot.iwp < g_bot.nwp && bot_d2(g_bot.pos, g_bot.wp[g_bot.iwp]) <= 24.f) {
                g_bot.iwp++;
                g_bot.np_frames = 0; /* T-QUEST4: a navmesh waypoint reached is progress (dungeon corridors lead away) */
            }
            if (!g_bot.wp_none && g_bot.iwp >= g_bot.nwp && !(g_bot.nwp && g_bot.nwp < 32)) {
                g_bot.nwp = osk_navpath_find(g_bot.pos, goal, gc ? 0 : gw, gc, g_bot.wp, 32);
                g_bot.iwp = 0;
                if (!g_bot.nwp) g_bot.wp_none = 1;
                while (g_bot.iwp < g_bot.nwp && bot_d2(g_bot.pos, g_bot.wp[g_bot.iwp]) <= 24.f) g_bot.iwp++;
            }
            if (g_bot.iwp < g_bot.nwp) memcpy(tgt, g_bot.wp[g_bot.iwp], 12);
        }
    } else {
        /* T-QUEST5: a door straight into the goal's space, by navmesh path cost (bot_pick_door), else the door route */
        if (bot_pick_door(qs, goal, gw, gc, &door, tgt) && osk_quest_door_dest(qs, door, dest, &dw, &dc)) {
        } else door = osk_quest_door_route(qs, g_bot.world, g_bot.cell, g_bot.pos, gw, gc, tgt, dest, &dw, &dc);
        if (!door) { bot_open_way(qs, gw, gc); return 0; }
    }
    f32 d = bot_d2(g_bot.pos, tgt), step = speed * dt;
    if (d <= step + (door ? 64.f : 1.f)) {
        if (door) {
            bot_activate(qs, door, 0x14);
            memcpy(g_bot.pos, dest, 12);
            g_bot.world = dc ? 0 : dw;
            g_bot.cell = dc;
            g_bot.door_hops++;
            return 0;
        }
        memcpy(g_bot.pos, tgt, 12);
    } else {
        f32 k = step / d;
        for (int i = 0; i < 3; i++) g_bot.pos[i] += (tgt[i] - g_bot.pos[i]) * k;
    }
    g_bot.walked += step < d ? step : d;
    g_bot.moved = 1;
    return !door && bot_d2(g_bot.pos, goal) <= radius;
}

static void bot_init(OskQuestSys *qs, u32 quest, u32 start_ref) {
    memset(&g_bot, 0, sizeof g_bot);
    g_bot.world = 0x3C;
    u32 ref = start_ref;
    if (!ref && quest == 0x0003372Bu) { /* MQ101: the prisoners' cart (alias Cart1), as the new game places the player */
        int qi = osk_q_index(qs, quest);
        const OskRecQust *q = qi >= 0 ? &qs->qrows[qi] : NULL;
        const OskRecQuestAlias *a = q ? (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16) : NULL;
        for (u32 i = 0; q && i < q->aliases.count && !ref; i++)
            if (!strcmp(osk_quest_strp(qs, a[i].name), "Cart1")) ref = osk_quest_alias_ref(qs, quest, a[i].id);
    }
    if (!ref) {
        ref = 0x00013806u; /* RiverwoodStartMarker (the app's debug start) */
        /* T-QUEST8: the game's beginning is behind the player: passing Helgen on the way does not start it (nor take the
         * controls away, as the first cart ride does) */
        static const u32 kIntro[] = {0x0003372Bu /* MQ101 */, 0x000D0593u /* MQ101DragonAttack */};
        for (u32 i = 0; i < 2 && quest != kIntro[0]; i++) {
            int qi = osk_q_index(qs, kIntro[i]);
            if (qi < 0 || (qs->qstate[qi].flags & QS_STARTED)) continue;
            qs->qstate[qi].flags |= QS_STARTED | QS_COMPLETED | QS_TOUCHED;
            for (u32 k = 0; k < qs->qrows[qi].stages.count; k++) {
                const u32 bit = qs->qrows[qi].stages.first + k;
                qs->stage_done[bit >> 3] |= (u8)(1u << (bit & 7));
            }
        }
    }
    u32 w = 0, c = 0;
    if (osk_quest_ref_position(qs, ref, g_bot.pos, &w, &c)) { g_bot.world = c ? 0 : w; g_bot.cell = c; }
    osk_q_item_add(qs, OSK_PLAYER_REF, 0xFu, 1000); /* T-QUEST8: some gold (a spell from the gatekeeper, a bribe) */
    OSK_LOGI("replay bot: start at %08x (%.0f %.0f %.0f) world %08x cell %08x", (unsigned)ref, (double)g_bot.pos[0],
             (double)g_bot.pos[1], (double)g_bot.pos[2], (unsigned)g_bot.world, (unsigned)g_bot.cell);
}

/* T-QUEST3: start the target quest the way the game does when a story-manager Change Location node lists it: the
 * player arrives in the location its node chain tests (GetEventData L2 == LCTN), at that location's world marker, and
 * the CLOC event runs the story manager (node conditions, quest event conditions, fill-from-event aliases such as the
 * Favor quests' Location -> QuestGiver). Returns 1 when the quest is running afterwards; 0 = no such node / not started
 * (the caller then starts it directly, as before). */
/* the quest runs once its alias fills are decided (a start can take more than one update: a failed one is undone) */
static int replay_sm_settled(OskQuestSys *qs, u32 quest) {
    osk_q_start_complete_all(qs);
    const int qi = osk_q_index(qs, quest);
    return qi >= 0 && osk_quest_is_running(qs, quest) && !qs->qstate[qi].start_aborted;
}
static int replay_sm_start(OskQuestSys *qs, u32 quest) {
    const OskRecTableHeader *h = qs->t.smnd ? (const OskRecTableHeader *)qs->t.smnd : NULL;
    if (!h || !g_ssc_n) return 0;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.smnd + h->keys_offset);
    const OskRecSmnd *rows = (const OskRecSmnd *)((const u8 *)qs->t.smnd + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        if (rows[i].type != OSK_SM_QUEST) continue;
        const u32 *ql = osk_rec_list(qs->t.smnd, rows[i].quests, 1);
        int listed = 0;
        for (u32 k = 0; k < rows[i].quests.count; k++) listed |= ql[k] == quest;
        if (!listed) continue;
        /* the L2 location tested on the way up to the event node; or, for nodes that test "a Habitation of this Hold"
         * (the bounty quests: GetEventData L2 HasKeyword LocTypeHabitation + GetInCurrentLoc Hold), a location with a
         * world marker that is within the Hold and has every keyword the chain asks of L2 (and none it rules out) */
        u32 loc = 0, evt = 0, node = keys[i], within = 0, kw_yes[4] = {0}, kw_no[4] = {0}, nyes = 0, nno = 0;
        for (int d = 0; d < 16 && node; d++) {
            const OskRecSmnd *n = (const OskRecSmnd *)osk_rec_find(qs->t.smnd, node);
            if (!n) break;
            for (u32 c = 0; c < n->cond.count; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, n->cond.first + c);
                if (!cd || (cd->flags & OSK_COND_F_OR)) continue;
                const int is_l2 = cd->func == OSK_CF_GET_EVENT_DATA && (cd->param1 >> 16) == ('L' | ('2' << 8));
                const int eq1 = cd->op == OSK_COND_EQ && cd->value.f == 1.f, eq0 = cd->op == OSK_COND_EQ && cd->value.f == 0.f;
                if (is_l2 && (cd->param1 & 0xFFFFu) == 0 && eq1 && osk_q_fdir(qs, cd->param2) == OSK_FOURCC('L', 'C', 'T', 'N') && !loc)
                    loc = cd->param2;
                else if (is_l2 && (cd->param1 & 0xFFFFu) == 3 && eq1 && nyes < 4) kw_yes[nyes++] = cd->param2;
                else if (is_l2 && (cd->param1 & 0xFFFFu) == 3 && eq0 && nno < 4) kw_no[nno++] = cd->param2;
                else if (cd->func == OSK_CF_GET_IN_CURRENT_LOC && eq1 && !within && osk_q_fdir(qs, cd->param1) == OSK_FOURCC('L', 'C', 'T', 'N'))
                    within = cd->param1;
            }
            if (n->type == OSK_SM_EVENT) { evt = n->event; break; }
            node = n->parent;
        }
        if (evt != OSK_FOURCC('C', 'L', 'O', 'C')) continue;
        u32 cand[8], ncand = 0;
        if (loc) cand[ncand++] = loc;
        else if (within && qs->t.lctn) {
            const OskRecTableHeader *lh = (const OskRecTableHeader *)qs->t.lctn;
            const u32 *lk = (const u32 *)((const u8 *)qs->t.lctn + lh->keys_offset);
            for (u32 k = 0; k < lh->count && ncand < 8; k++) {
                const OskRecLctn *c = (const OskRecLctn *)osk_rec_find(qs->t.lctn, lk[k]);
                if (!c || !c->marker || lk[k] == within || !osk_quest_location_in(qs, lk[k], within)) continue;
                const u32 *kw = osk_rec_list(qs->t.lctn, c->keywords, 1);
                int ok = 1;
                for (u32 y = 0; y < nyes + nno && ok; y++) {
                    int has = 0;
                    for (u32 m = 0; m < c->keywords.count; m++) has |= kw[m] == (y < nyes ? kw_yes[y] : kw_no[y - nyes]);
                    ok = y < nyes ? has : !has;
                }
                if (ok) cand[ncand++] = lk[k];
            }
        }
        for (u32 ci = 0; ci < ncand; ci++) { /* (a Habitation without what the quest needs, an inn: the next one) */
            loc = cand[ci];
            const OskRecLctn *l = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
            f32 p[3];
            u32 w = 0, c = 0;
            if (!l || !l->marker || !osk_quest_ref_position(qs, l->marker, p, &w, &c)) continue;
            /* frame 0 as the loop would do it: the player is in its start location first */
            u32 here = replay_location(g_bot.pos, g_bot.world, g_bot.cell);
            if (here != g_bot.loc) { osk_quest_player_changed_location(qs, g_bot.loc, here); g_bot.loc = here; }
            memcpy(g_bot.pos, p, 12);
            g_bot.world = c ? 0 : w;
            g_bot.cell = c;
            g_bot.teleports++;
            osk_quest_set_player_space(g_bot.world, g_bot.cell);
            OSK_LOGI("replay: story-manager start of %s: the player arrives in %s (%08x, marker %08x) -- node %08x", osk_quest_edid(qs, quest),
                     osk_quest_location_name(qs, loc), (unsigned)loc, (unsigned)l->marker, (unsigned)keys[i]);
            const u32 old = g_bot.loc;
            osk_quest_player_changed_location(qs, g_bot.loc, loc);
            g_bot.loc = loc;
            if (replay_sm_settled(qs, quest)) return 1;
            /* The node's quest list is tried from a random one on (node flag "random") and the first that starts takes
             * the event: an earlier quest of the list (BQ01 before BQ02..04) wins every time here. Start the target with
             * the same CLOC event, as the story manager does when its pick lands on it (event conditions, fill-from-event
             * aliases). */
            const OskStoryEvent ev = {OSK_FOURCC('C', 'L', 'O', 'C'), OSK_PLAYER_REF, 0, old, loc, 0, 0, 0};
            const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
            const OskCondCtx qctx = {.quest = quest, .subject = ev.ref1, .target = ev.ref2, .event = &ev};
            const int qi = osk_q_index(qs, quest);
            if (qi < 0 || (qc && !osk_quest_cond_eval(qs, qc->event, &qctx)) || !osk_q2_event_fits(qs, qi, &ev)) continue;
            if (osk_q_start_deferred(qs, quest, &ev) && replay_sm_settled(qs, quest)) return 1;
        }
    }
    return 0;
}

static int bot_can_loot(OskQuestSys *qs, u32 cont);
static int bot_objective_target(OskQuestSys *qs, u32 quest, u32 ref);
static int bot_can_kill_for(OskQuestSys *qs, u32 actor, u32 quest);
/* a set-stage trigger of the quest (or a related one) near the way to a goal in the bot's space: walk through it first.
 * Returns 1 while walking to it */
static int bot_via_trigger(OskQuestSys *qs, u32 quest, u32 gw, u32 gc, f32 dt) {
    if (bot_same(g_bot.world, g_bot.cell, gw, gc) && (g_bot.via_t -= dt) <= 0.f) {
        u32 qq[17];
        u32 nq = 0;
        qq[nq++] = quest;
        for (u32 k = 0; k < g_log.nrelated && nq < 17; k++) qq[nq++] = g_log.related[k];
        u32 t = osk_quest_pending_stage_trigger(qs, qq, nq, g_bot.world, g_bot.cell, g_bot.pos, g_bot.cell ? 1500.f : 2000.f, g_bot.via_pos);
        if (t) { /* T-QUEST8: walked into a few times and nothing came of it (its script waits for something else) */
            u32 k = 0;
            static u32 vt[32], vq;
            static u8 vn[32];
            static s32 vs;
            const s32 st = osk_quest_get_stage(qs, quest);
            if (vq != quest || vs != st) vq = quest, vs = st, memset(vt, 0, sizeof vt);
            while (k < 31 && vt[k] && vt[k] != t) k++;
            if (vt[k] != t) vt[k] = t, vn[k] = 0;
            if (vn[k] >= 4) t = 0;
            else if (t != g_bot.via) vn[k]++;
        }
        if (t && t != g_bot.via) {
            g_bot.trig_walks++;
            OSK_LOGI("replay bot: trigger %08x near the way to the objective (%.0f %.0f %.0f)", (unsigned)t,
                     (double)g_bot.via_pos[0], (double)g_bot.via_pos[1], (double)g_bot.via_pos[2]);
        }
        g_bot.via = t;
        g_bot.via_t = 1.f;
    }
    if (g_bot.via && bot_same(g_bot.world, g_bot.cell, gw, gc)) {
        if (bot_walk(qs, g_bot.via_pos, g_bot.world, g_bot.cell, 8.f, 300.f, dt)) g_bot.via_t = 0.f;
        return 1;
    }
    return 0;
}
/* T-QUEST5: the marker door (engine door_marker: the door whose far side is nearest the target) can be one a walker
 * cannot reach from here: High Hrothgar's back door opens next to Arngeir, but it is in the courtyard behind the
 * monastery; the mountain path ends at the front doors, past trigger 000649bc that starts MQ105's Einarth scene.
 * The bot takes, among the doors in its space that lead into the target's space, the one with the least navmesh
 * path length from here (no path: straight line x 4 + 1e5) plus the far side's distance to the target. Chosen once
 * per (target, bot space); the HOST navmesh only (bot fix: a player sees the marker and walks the mountain path). */
static struct { f32 tp[3]; u32 tw, tc, space, door; f32 pos[3]; } g_door_pick;
/* door in the bot's space into space (tw, tc) towards tp: 1 with its form and position (cached per target / space) */
static int bot_pick_door(OskQuestSys *qs, const f32 tp[3], u32 tw, u32 tc, u32 *door, f32 pos[3]) {
    if (!g_navpath || !qs->t.door) return 0;
    u32 space = g_bot.cell ? g_bot.cell : g_bot.world;
    if (g_door_pick.tw == tw && g_door_pick.tc == tc && g_door_pick.space == space && bot_d2(g_door_pick.tp, tp) < 256.f) {
        if (!g_door_pick.door) return 0;
        *door = g_door_pick.door;
        memcpy(pos, g_door_pick.pos, 12);
        return 1;
    }
    memcpy(g_door_pick.tp, tp, 12);
    g_door_pick.tw = tw;
    g_door_pick.tc = tc;
    g_door_pick.space = space;
    g_door_pick.door = 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    f32 best = 0.f;
    u32 nc = 0;
    for (u32 i = 0; i < h->count; i++) {
        const OskRecDoor *d = &rows[i];
        if (!bot_same(g_bot.world, g_bot.cell, d->cell ? 0 : d->world, d->cell)) continue;
        if (tc ? d->dest_cell != tc : (d->dest_cell || d->dest_world != tw)) continue;
        if (osk_quest_ref_disabled(qs, keys[i])) continue;
        f32 len = osk_navpath_length(g_bot.pos, d->pos, g_bot.cell ? 0 : g_bot.world, g_bot.cell);
        f32 dz = d->dest_pos[2] - tp[2], dxy = bot_d2(d->dest_pos, tp);
        f32 c = (len >= 0.f ? len : bot_d2(g_bot.pos, d->pos) * 4.f + 1e5f) + sqrtf(dxy * dxy + dz * dz);
        nc++;
        if (!g_door_pick.door || c < best) { best = c; g_door_pick.door = keys[i]; memcpy(g_door_pick.pos, d->pos, 12); }
    }
    if (nc > 1)
        OSK_LOGI("replay bot: door %08x of %u into %08x (navmesh path cost %.0f)", (unsigned)g_door_pick.door, nc, (unsigned)(tc ? tc : tw), (double)best);
    if (!g_door_pick.door) return 0;
    *door = g_door_pick.door;
    memcpy(pos, g_door_pick.pos, 12);
    return 1;
}
/* T-QUEST5: the marker door (engine door_marker: the door whose far side is nearest the target) can be one a walker
 * cannot reach from here: High Hrothgar's back door opens next to Arngeir, but it is in the courtyard behind the
 * monastery; the mountain path ends at the front doors, past trigger 000649bc that starts MQ105's Einarth scene.
 * The bot takes, among the doors in its space that lead into the target's space, the one with the least navmesh
 * path length from here (no path: straight line x 4 + 1e5) plus the far side's distance to the target. HOST navmesh
 * only: a bot fix (a player sees the marker and walks the mountain path). */
static void bot_better_door(OskQuestSys *qs, OskQuestTarget *t) {
    u32 ref = t->container ? t->container : t->alias_ref;
    f32 tp[3], dp[3];
    u32 tw = 0, tc = 0, door = 0;
    if (!ref || !osk_quest_ref_position(qs, ref, tp, &tw, &tc)) return;
    if (bot_pick_door(qs, tp, tc ? 0 : tw, tc, &door, dp)) { t->door = door; memcpy(t->pos, dp, 12); }
}

/* T-QUEST5: shouts. A shout is the player's once its first word is learned (or AddShout); its usable level is the
 * number of unlocked words from the first (Game.UnlockWord: dragon souls, the Greybeards). */
static u32 shou_count(void) { return g_shou ? ((const OskRecTableHeader *)g_shou)->count : 0u; }
static const OskRecShou *shou_at(u32 i, u32 *form) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)g_shou;
    *form = ((const u32 *)((const u8 *)g_shou + h->keys_offset))[i];
    return (const OskRecShou *)((const u8 *)g_shou + h->rows_offset) + i;
}
static u32 bot_shout_level(OskQuestSys *qs, u32 form, const OskRecShou *sh) {
    if (!sh->words[0] || !sh->spells[0]) return 0;
    if (!osk_quest_has_spell(qs, 0x14, form) && !(osk_quest_word_state(qs, sh->words[0]) & OSK_QWORD_LEARNED)) return 0;
    u32 n = 0;
    while (n < 3 && sh->words[n] && sh->spells[n] && (osk_quest_word_state(qs, sh->words[n]) & OSK_QWORD_UNLOCKED)) n++;
    return n;
}
static void bot_shop(OskQuestSys *qs, u32 ref);
static int bot_cast_ok(u32 key, u32 limit);
static int bot_is_actor(OskQuestSys *qs, u32 f) {
    const OskRecRefLoc *l = osk_q_refl(qs, f);
    if (l) return (l->flags & OSK_REFL_ACTOR) != 0;
    const RefState *r = osk_q_ref(qs, f, 0);
    return r && (r->flags & RS_DYNAMIC) && r->base && osk_q_fdir(qs, r->base) == OSK_FOURCC('N', 'P', 'C', '_');
}
/* Actors a shout reaches: quest aliases and placed (PlaceAtMe) actors within `range` of the bot, in its space. */
static u32 bot_shout_targets(OskQuestSys *qs, f32 range, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        u32 lim = pass == 0 ? qs->nquest : qs->ref_cap;
        for (u32 i = 0; i < lim; i++) {
            u32 cand[64], nc = 0;
            if (pass == 0) {
                if (!osk_quest_is_running(qs, qs->qkeys[i])) continue;
                const OskRecQust *q = &qs->qrows[i];
                const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
                for (u32 k = 0; k < q->aliases.count && nc < 64; k++)
                    if (a[k].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + k]) cand[nc++] = qs->alias_fill[q->aliases.first + k];
            } else if (qs->refs[i].form && (qs->refs[i].flags & RS_DYNAMIC)) cand[nc++] = qs->refs[i].form;
            for (u32 k = 0; k < nc && n < cap; k++) {
                u32 f = cand[k], dup = 0;
                if (f == 0x14 || osk_q_ref_dead(qs, f) || osk_quest_ref_disabled(qs, f) || !bot_is_actor(qs, f)) continue;
                for (u32 j = 0; j < n; j++) dup |= out[j] == f;
                f32 p[3];
                u32 w = 0, c = 0;
                if (dup || !osk_quest_ref_position(qs, f, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
                if (bot_d2(p, g_bot.pos) <= range) out[n++] = f;
            }
        }
    }
    return n;
}
/* A player equips the shout they just learned: the first usable one while the voice slot is empty. */
static void bot_equip_shout(OskQuestSys *qs, f32 dt) {
    if ((g_bot.equip_t += dt) < 1.f) return;
    g_bot.equip_t = 0.f;
    u32 eq = osk_quest_equipped_shout(qs, 0x14);
    for (u32 i = 0; !eq && i < shou_count(); i++) {
        u32 form;
        const OskRecShou *sh = shou_at(i, &form);
        if (!bot_shout_level(qs, form, sh)) continue;
        osk_quest_object_equipped(qs, 0x14, form, 0, 1);
        OSK_LOGI("replay bot: equips shout %08x %s", (unsigned)form, osk_quest_strp(qs, sh->name));
        return;
    }
}
/* Stalled: use a known shout (each at most 6 times a stage, 4 s apart through the stall wait) on the actors around:
 * OnSpellCast on the player, OnMagicEffectApply of each of the spell's effects on each target. 0 = nothing to use. */
static int bot_shout(OskQuestSys *qs) {
    if (!g_spel || g_bot.nshout_tried >= 64) return 0;
    u32 best = 0, best_uses = 14, best_lv = 0;
    const OskRecShou *sh = NULL;
    for (u32 i = 0; i < shou_count(); i++) { /* T-QUEST7: the least used one first, so every known shout gets its turn */
        u32 form;
        const OskRecShou *s = shou_at(i, &form);
        u32 lv = bot_shout_level(qs, form, s), uses = 0;
        if (!lv) continue;
        for (u32 j = 0; j < g_bot.nshout_tried; j++) uses += g_bot.shout_tried[j] == form;
        if (uses < best_uses) best = form, best_uses = uses, best_lv = lv, sh = s;
    }
    if (!sh) return 0;
    g_bot.shout_tried[g_bot.nshout_tried++] = best;
    osk_quest_object_equipped(qs, 0x14, best, 0, 1);
    u32 spell = sh->spells[best_lv - 1];
    osk_quest_spell_cast(qs, 0x14, spell);
    const OskRecSpel *sp = (const OskRecSpel *)osk_rec_find(g_spel, spell);
    u32 tg[32], nt = 0;
    if (sp && sp->delivery == 0) tg[nt++] = 0x14; /* T-QUEST7: Self (Call Dragon, MQ301); and the actors around, as the
                                                   * app does (a Whirlwind Sprint past the Greybeards, MQ105) */
    nt += bot_shout_targets(qs, 1500.f, tg + nt, 31);
    const u32 *ef = sp ? osk_q_list(g_spel, sp->effects, 4) : NULL;
    for (u32 t = 0; t < nt; t++)
        for (u32 e = 0; ef && e < sp->effects.count; e++) osk_quest_magic_effect_applied(qs, tg[t], 0x14, ef[4 * e]);
    u32 nobj = osk_quest_shout_objects(qs, 0x14, spell, qs->player_pos, NULL, 2048.f); /* T-QUEST7: as the app does (facing it) */
    g_bot.shouts++;
    g_bot.shout_hits += nt;
    char who[160] = "";
    for (u32 t = 0; t < nt && t < 4; t++) {
        size_t o = strlen(who);
        snprintf(who + o, sizeof who - o, " %08x %s", (unsigned)tg[t], osk_quest_ref_name(qs, tg[t]));
    }
    OSK_LOGI("replay bot: shouts %s (%08x, %u words, spell %08x) at %u actors, %u objects:%s", osk_quest_strp(qs, sh->name),
             (unsigned)best, (unsigned)best_lv, (unsigned)spell, (unsigned)nt, (unsigned)nobj, who);
    return 1;
}
/* T-QUEST8: stalled: magic. An object of the quest whose script names spells (the College's seal: "cast it on the
 * symbol") gets those cast at it; then the spells the player knows on themselves (a ward). Each at most twice a stage. */
static int bot_cast_ok(u32 key, u32 limit) {
    u32 uses = 0;
    for (u32 j = 0; j < g_bot.ncast_tried; j++) uses += g_bot.cast_tried[j] == key;
    if (uses >= limit || g_bot.ncast_tried >= 64) return 0;
    g_bot.cast_tried[g_bot.ncast_tried++] = key;
    return 1;
}
/* T-QUEST8: a line that moves the quest on wants the player to wear something (a chef's hat, DB09; GetEquipped on the
 * player): finds one and puts it on */
static int bot_wear(OskQuestSys *qs) {
    for (u32 t = 0; t < g_ntgt; t++) {
        const OskRecDial *d = (const OskRecDial *)osk_rec_find(qs->t.dial, g_tgt[t]);
        const u32 *il = d ? (const u32 *)osk_rec_list(qs->t.dial, d->infos, 1) : NULL;
        for (u32 i = 0; d && i < d->infos.count; i++) {
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, il[i]);
            for (u32 c = 0; in && c < in->cond.count; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
                if (!cd || cd->func != 182 || !cd->run_on || cd->op != 0 || cd->value.f != 1.f || !replay_is_worn(cd->param1)) continue;
                if (osk_q_is_equipped(qs, OSK_PLAYER_REF, cd->param1) || !bot_cast_ok(cd->param1, 1)) continue;
                if (osk_q_item_count(qs, OSK_PLAYER_REF, cd->param1) < 1) osk_q_item_add(qs, OSK_PLAYER_REF, cd->param1, 1);
                osk_quest_item_equipped(qs, OSK_PLAYER_REF, cd->param1, 0);
                OSK_LOGI("replay bot: puts on %08x %s", (unsigned)cd->param1, osk_quest_ref_name(qs, cd->param1));
                return 1;
            }
        }
    }
    return 0;
}
static int bot_cast(OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    if (!g_spel || qi < 0 || !qs->bind) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, quest);
    for (u32 i = 0; i < q->aliases.count; i++) { /* the quest's weapons and amulets the player carries: worn */
        const u32 ref = a[i].kind == OSK_QALIAS_REF ? qs->alias_fill[q->aliases.first + i] : 0;
        if (!ref || osk_q_ref_container(qs, ref) != OSK_PLAYER_REF || !replay_is_worn(osk_q_ref_base(qs, ref)) || !bot_cast_ok(ref, 1)) continue;
        OSK_LOGI("replay bot: equips %08x %s", (unsigned)ref, osk_quest_ref_name(qs, ref));
        osk_quest_item_equipped(qs, OSK_PLAYER_REF, osk_q_ref_base(qs, ref), ref);
        return 1;
    }
    for (u32 i = 0; bf && i < q->aliases.count; i++) {
        const u32 ref = a[i].kind == OSK_QALIAS_REF ? qs->alias_fill[q->aliases.first + i] : 0;
        f32 p[3];
        u32 w = 0, c = 0;
        if (!ref || ref == OSK_PLAYER_REF || !osk_quest_ref_position(qs, ref, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
        if (qs->t.npc && osk_rec_find(qs->t.npc, osk_q_ref_base(qs, ref))) continue; /* not at people */
        f32 d[2] = {p[0] - g_bot.pos[0], p[1] - g_bot.pos[1]};
        if (d[0] * d[0] + d[1] * d[1] > 3000.f * 3000.f) continue;
        const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off);
        for (u32 k = 0; k < bf->attach_count; k++) {
            if (at[k].alias != a[i].id + 1) continue;
            const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
            for (u32 j = 0; j < at[k].prop_count; j++) {
                const u32 sp = pr[j].value.type == OSK_SCR_T_OBJECT ? pr[j].value.v.u : 0;
                const OskRecSpel *r = sp ? (const OskRecSpel *)osk_rec_find(g_spel, sp) : NULL;
                if (!r || !r->delivery || !bot_cast_ok(sp ^ ref, 2)) continue;
                osk_quest_spell_cast(qs, OSK_PLAYER_REF, sp);
                const u32 hit = osk_quest_spell_objects(qs, OSK_PLAYER_REF, sp, g_bot.pos, d, 3072.f);
                OSK_LOGI("replay bot: casts %08x %s at %08x (%s): hits %08x", (unsigned)sp, osk_quest_strp(qs, r->name), (unsigned)ref,
                         osk_quest_has_spell(qs, OSK_PLAYER_REF, sp) ? "known" : "not learnt", (unsigned)hit);
                return 1;
            }
        }
    }
    /* a staff the player carries (the Staff of Magnus on the barrier and the Eye, MG08): at the quest's objects */
    const OskRecTableHeader *wh = (const OskRecTableHeader *)g_items[0];
    const u32 *wk = wh ? (const u32 *)((const u8 *)wh + wh->keys_offset) : NULL;
    const OskRecWeap *wr = wh ? (const OskRecWeap *)((const u8 *)wh + wh->rows_offset) : NULL;
    for (u32 k = 0; wh && k < wh->count; k++) {
        const OskRecWeap *w8 = &wr[k];
        if (w8->anim_type != 8 || !w8->enchantment || osk_q_item_count(qs, OSK_PLAYER_REF, wk[k]) <= 0) continue;
        const u32 st = wk[k];
        for (u32 i = 0; bf && i < q->aliases.count; i++) {
            const u32 ref = a[i].kind == OSK_QALIAS_REF ? qs->alias_fill[q->aliases.first + i] : 0;
            f32 p[3];
            u32 w = 0, c = 0;
            if (!ref || ref == OSK_PLAYER_REF || !osk_quest_ref_position(qs, ref, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
            f32 d[2] = {p[0] - g_bot.pos[0], p[1] - g_bot.pos[1]};
            if ((qs->t.npc && osk_rec_find(qs->t.npc, osk_q_ref_base(qs, ref))) || d[0] * d[0] + d[1] * d[1] > 3000.f * 3000.f || osk_quest_ref_disabled(qs, ref) ||
                !bot_cast_ok(w8->enchantment ^ ref, 3)) continue;
            osk_quest_actor_cast(qs, OSK_PLAYER_REF, w8->enchantment, ref);
            OSK_LOGI("replay bot: uses staff %08x at %08x %s", (unsigned)st, (unsigned)ref, osk_quest_strp(qs, a[i].name));
            return 1;
        }
    }
    /* a quest object with a script and no spell of its own: Flames at it, with the quest items the player carries worn */
    for (u32 i = 0; bf && i < q->aliases.count; i++) {
        const u32 ref = a[i].kind == OSK_QALIAS_REF ? qs->alias_fill[q->aliases.first + i] : 0;
        f32 p[3];
        u32 w = 0, c = 0, scripted = 0;
        if (!ref || ref == OSK_PLAYER_REF) continue;
        if (!osk_quest_ref_position(qs, ref, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
        if (qs->t.npc && osk_rec_find(qs->t.npc, osk_q_ref_base(qs, ref))) continue;
        const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off);
        for (u32 k = 0; k < bf->attach_count; k++) scripted |= at[k].alias == a[i].id + 1;
        f32 d[2] = {p[0] - g_bot.pos[0], p[1] - g_bot.pos[1]};
        if (!scripted || d[0] * d[0] + d[1] * d[1] > 2000.f * 2000.f || osk_quest_ref_disabled(qs, ref) || !bot_cast_ok(0x00012FCDu ^ ref, 1)) continue;
        osk_quest_spell_cast(qs, OSK_PLAYER_REF, 0x00012FCDu); /* Flames, known from the start */
        OSK_LOGI("replay bot: casts Flames at %08x %s: hits %08x", (unsigned)ref, osk_quest_strp(qs, a[i].name),
                 (unsigned)osk_quest_spell_objects(qs, OSK_PLAYER_REF, 0x00012FCDu, g_bot.pos, d, 3072.f));
        return 1;
    }
    const OskRecTableHeader *h = (const OskRecTableHeader *)g_spel;
    const u32 *keys = (const u32 *)((const u8 *)g_spel + h->keys_offset);
    for (u32 i = 0; i < h->count; i++) {
        const OskRecSpel *r = (const OskRecSpel *)osk_rec_find(g_spel, keys[i]);
        if (!r || r->delivery || !osk_quest_has_spell(qs, OSK_PLAYER_REF, keys[i]) || !bot_cast_ok(keys[i], 2)) continue;
        osk_quest_actor_cast(qs, OSK_PLAYER_REF, keys[i], 0);
        OSK_LOGI("replay bot: casts %08x %s", (unsigned)keys[i], osk_quest_strp(qs, r->name));
        return 1;
    }
    return 0;
}
/* T-QUEST8: a scene of the quest waits for the player to hold up a ward (Tolfdir's lesson, MG01) */
/* T-QUEST8: the script of `ref` did nothing when used: it may want something common the player can buy (a roll of paper
 * and charcoal for Calcelmo's stone, TG06): the ordinary things it names that the player lacks. */
static void bot_shop(OskQuestSys *qs, u32 ref) {
    const u32 forms[2] = {ref, osk_q_ref_base(qs, ref)};
    for (u32 f = 0; f < 2; f++) {
        const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, forms[f]);
        const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
        for (u32 k = 0; bf && k < bf->attach_count; k++) {
            const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
            for (u32 j = 0; j < at[k].prop_count; j++) {
                const u32 it = pr[j].value.type == OSK_SCR_T_OBJECT ? pr[j].value.v.u : 0;
                if (!it || it == 0xF || osk_q_fdir(qs, it) != OSK_FOURCC('M', 'I', 'S', 'C') || osk_q_item_count(qs, OSK_PLAYER_REF, it) > 0) continue;
                osk_q_item_add(qs, OSK_PLAYER_REF, it, 1);
                osk_quest_item_taken(qs, 0, it, 1, 0, 0);
                OSK_LOGI("replay bot: buys %08x, which %08x wants", (unsigned)it, (unsigned)ref);
            }
        }
    }
}
/* T-QUEST8: a line of the next stages asks for ordinary things ("bring me a Daedra heart and troll fat", DA06): what any
 * player can buy or gather (ingredients, misc, potions, soul gems that no script moves); the line's own quest conditions hold */
/* An enemy nothing hurts yet while the bot has picked what sets the next stage (replay_interact_pick): that first. Arvel
 * cannot be hurt until his web is cut (MS13 35); hitting him for two minutes was all the bot did. */
static int bot_setter_first(OskQuestSys *qs, u32 enemy) {
    return enemy && g_bot.act_ref && g_bot.act_ref != enemy && (osk_quest_actor_protection(qs, enemy) & OSK_QACT_GHOST);
}
static int bot_fetch(OskQuestSys *qs, u32 q, s32 st) {
    const int qi = osk_q_index(qs, q);
    int got = 0;
    u32 ahead = 0;
    if (qi < 0) return 0;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    for (u32 k = 0; k < qs->qrows[qi].stages.count && ahead < 2; k++) {
        const OskStageSetter *set[32];
        if ((s32)sg[k].index <= st || osk_quest_stage_done(qs, q, sg[k].index)) continue;
        ahead++;
        const u32 ns = osk_setters_find(q, sg[k].index, set, 32);
        for (u32 j = 0; j < ns && j < 32; j++) {
            const OskRecInfo *in = set[j]->form_kind == OSK_SCR_BK_INFO && qs->t.info ? (const OskRecInfo *)osk_rec_find(qs->t.info, set[j]->form) : NULL;
            int ok = in != NULL;
            OskCondCtx ctx = {q, 0, OSK_PLAYER_REF, NULL, 0, 1};
            for (u32 c = 0; ok && c < in->cond.count; c++) { /* stage / quest conditions first */
                const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
                OskRecCondRef one = {in->cond.first + c, 1};
                if (cd && (cd->func == 58 || cd->func == 59 || cd->func == 56) && !osk_quest_cond_eval(qs, one, &ctx)) ok = 0;
            }
            for (u32 c = 0; ok && c < in->cond.count; c++) {
                const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
                if (!cd || cd->func != 47 || !(cd->run_on == 1 || cd->run_on == 2) || (cd->op != OSK_COND_EQ && cd->op != 2 && cd->op != 3)) continue;
                /* a form list ("any gift of these", Favor110GiftList): GetItemCount counts all of them; the bot gets the first
                 * one it could pick up somewhere */
                u32 it = cd->param1, t = osk_q_fdir(qs, it), nl = 0;
                const u32 *list = osk_q_flst_entries(qs, it, &nl);
                s32 have = 0;
                for (u32 e = 0; list && e < nl; e++) have += osk_q_item_count(qs, OSK_PLAYER_REF, list[e]);
                for (u32 e = 0; list && e < nl; e++) {
                    const u32 te = osk_q_fdir(qs, list[e]);
                    if (te == OSK_FOURCC('I', 'N', 'G', 'R') || te == OSK_FOURCC('A', 'L', 'C', 'H') || te == OSK_FOURCC('M', 'I', 'S', 'C') || te == OSK_FOURCC('S', 'L', 'G', 'M')) {
                        it = list[e], t = te;
                        break;
                    }
                }
                if (!list) have = osk_q_item_count(qs, OSK_PLAYER_REF, it);
                const s32 need = (s32)cd->value.f + (cd->op == 2);
                if (it == 0xF || need <= 0 || have >= need || need > 20 || (t != OSK_FOURCC('I', 'N', 'G', 'R') && t != OSK_FOURCC('A', 'L', 'C', 'H') &&
                    t != OSK_FOURCC('M', 'I', 'S', 'C') && t != OSK_FOURCC('S', 'L', 'G', 'M')) || osk_script_bindings_find(qs->bind, it)) continue;
                osk_q_item_add(qs, OSK_PLAYER_REF, it, need - have);
                osk_quest_item_taken(qs, 0, it, (u32)(need - have), 0, 0);
                OSK_LOGI("replay bot: gathers %d x %08x, which INFO %08x asks for", (int)(need - have), (unsigned)it, (unsigned)set[j]->form);
                got = 1;
                memset(g_pickn, 0, sizeof g_pickn); /* what was refused before may be asked again */
            }
        }
    }
    return got;
}
/* W4B: an open objective points at a body or a container next to the player, who carries an item of the quest: puts it
 * in ("Plant the Incriminating Letter on Gaius Maro's body", DB06) */
static int bot_plant(OskQuestSys *qs, u32 quest) {
    OskQuestTarget tg[8];
    const u32 n = bot_targets(qs, quest, tg, 8);
    const int qi = osk_q_index(qs, quest);
    for (u32 i = 0; qi >= 0 && i < n; i++) {
        const u32 into = tg[i].alias_ref;
        f32 p[3];
        u32 w = 0, c = 0;
        if (!into || tg[i].quest != quest || !(bot_is_actor(qs, into) ? osk_q_ref_dead(qs, into) : osk_q_fdir(qs, osk_q_ref_base(qs, into)) == OSK_FOURCC('C', 'O', 'N', 'T')) ||
            !osk_quest_ref_position(qs, into, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) || bot_d2(p, g_bot.pos) > 400.f) continue;
        for (u32 k = 0; k < qs->qrows[qi].aliases.count; k++) {
            const u32 it = qs->alias_fill[qs->qrows[qi].aliases.first + k];
            if (!it || it == into || osk_q_ref_container(qs, it) != OSK_PLAYER_REF || !bot_cast_ok(it ^ into, 1)) continue;
            OSK_LOGI("replay bot: puts %08x %s into %08x %s", (unsigned)it, osk_quest_ref_name(qs, it), (unsigned)into, osk_quest_ref_name(qs, into));
            osk_q_item_move(qs, it, 1, OSK_PLAYER_REF, into);
            return 1;
        }
    }
    return 0;
}
static void bot_ward(OskQuestSys *qs, u32 quest, f32 dt) {
    static f32 cool;
    if ((cool -= dt) > 0.f || !g_spel || osk_quest_ward_up(qs, OSK_PLAYER_REF)) return;
    cool = 2.f;
    for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
        const SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene && qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, r->scene) : NULL;
        if (!s || s->quest != quest) continue;
        const OskRecScenePhase *p = (const OskRecScenePhase *)osk_rec_list(qs->t.scen, s->phases, 6);
        int wants = 0;
        for (u32 j = 0; j < s->phases.count && !wants; j++) {
            const OskRecCond *c = p[j].done.count ? osk_quest_cond_at(qs, p[j].done.first) : NULL;
            for (u32 i = 0; c && i < p[j].done.count; i++) wants |= c[i].func == OSK_CF_GET_ACTOR_VALUE && c[i].param1 == OSK_Q_AV_WARD;
        }
        if (!wants) continue;
        const OskRecTableHeader *h = (const OskRecTableHeader *)g_spel;
        const u32 *keys = (const u32 *)((const u8 *)g_spel + h->keys_offset);
        for (u32 i = 0; i < h->count && !osk_quest_ward_up(qs, OSK_PLAYER_REF); i++) {
            const OskRecSpel *r2 = (const OskRecSpel *)osk_rec_find(g_spel, keys[i]);
            if (r2 && !r2->delivery && osk_quest_has_spell(qs, OSK_PLAYER_REF, keys[i])) osk_quest_actor_cast(qs, OSK_PLAYER_REF, keys[i], 0);
        }
        static int said;
        if (osk_quest_ward_up(qs, OSK_PLAYER_REF) && !said++) OSK_LOGI("replay bot: holds a ward up");
        return;
    }
}
/* T-QUEST7 (bot only): the newest objective is displayed but has no target where the player is ("Call Odahviing to
 * Dragonsreach": its marker goes away on the porch): a player reads it and tries the shouts it knows there, instead of
 * leaving for an older optional objective ("Talk to Arngeir") */
static int bot_use_shout_here(OskQuestSys *qs, u32 quest, f32 dt) {
    static f32 wait;
    int qi = osk_q_index(qs, quest);
    if (qi < 0 || g_bot.nshout_tried >= 18 || !g_spel) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8), *top = NULL;
    for (u32 i = 0; i < q->objectives.count; i++) {
        u8 s = qs->obj_state[q->objectives.first + i];
        if ((s & OSK_QOBJ_DISPLAYED) && !(s & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED)) && (!top || o[i].index > top->index)) top = &o[i];
    }
    OskQuestTarget tg[2];
    if (!top || !top->target_count || osk_quest_objective_targets(qs, quest, top->index, tg, 2)) return 0;
    for (u32 i = 0; i < shou_count(); i++) {
        u32 form;
        const OskRecShou *s = shou_at(i, &form);
        if (!bot_shout_level(qs, form, s)) continue;
        if ((wait += dt) >= 6.f) { wait = 0.f; bot_shout(qs); }
        return 1;
    }
    return 0;
}
/* T-QUEST7: an actor the player cannot kill (the app spares essentials): beaten once a stage, not fought again */
static int replay_var_int(OskQuestSys *qs, u32 form, const char *var);
static int bot_spares(OskQuestSys *qs, u32 f) { return (osk_quest_actor_protection(qs, f) & (OSK_QACT_ESSENTIAL | OSK_QACT_INVULNERABLE)) != 0; }
static int bot_beaten(u32 f) {
    for (u32 i = 0; i < g_bot.nbeaten; i++) if (g_bot.beaten[i] == f) return 1;
    return 0;
}

/* T-QUEST7 (bot only): MQ301, the landed Odahviing chases the player into Dragonsreach and under the trap (the replay has
 * no combat movement): once beaten, he is put into the trap's trigger */
static int bot_odahviing(OskQuestSys *qs, u32 quest) {
    enum { MQ301 = 0x44C56, WORLD = 0x46033, ODAHVIING = 0x45921 };
    static const f32 kTrap[3] = {30589.f, 4135.f, -80.f};
    s32 st = quest == MQ301 ? osk_quest_get_stage(qs, quest) : 0;
    if (st < 150 || st >= 180 || g_bot.world != WORLD || !bot_beaten(ODAHVIING)) return 0;
    if (replay_var_int(qs, MQ301, "::dragonattackstage_var") < 4) return 0; /* down first: the trap's trigger only counts him then */
    RefState *r = osk_q_ref(qs, ODAHVIING, 1);
    if (!r || bot_d2(r->pos, kTrap) < 1.f) return 0;
    memcpy(r->pos, kTrap, 12);
    r->world = WORLD;
    r->cell = 0;
    r->flags |= RS_MOVED;
    OSK_LOGI("replay bot: Odahviing follows the player into the trap (stage var %d)", replay_var_int(qs, MQ301, "::dragonattackstage_var"));
    return 1;
}
/* T-QUEST8: the actor's factions come from a levelled list (not in the tables: the app picks one) */
static int bot_levelled(OskQuestSys *qs, u32 f) {
    const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, f)) : NULL;
    for (int d = 0; n && d < 8 && n->template_form && (n->template_flags & OSK_TPL_FACTIONS); d++) {
        n = (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form);
        if (!n) return 1;
    }
    return 0;
}
/* T-QUEST8: the race has ActorTypeAnimal */
static int bot_is_animal(OskQuestSys *qs, u32 f) {
    const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, osk_q_ref_base(qs, f)) : NULL;
    return n && osk_q_npc_has_keyword(qs, n, 0x13798);
}
/* the quest has the actor in an alias with a script (a boss, not some guard) */
static int bot_objective_dead(OskQuestSys *qs, u32 q, u32 f) {
    const int qi = osk_q_index(qs, q);
    const OskRecQust *r = qi >= 0 ? &qs->qrows[qi] : NULL;
    for (u32 i = 0; r && i < r->aliases.count; i++) if (qs->alias_fill[r->aliases.first + i] == f) return 1;
    return 0;
}
/* ... and the death of the actor in quest `q`'s alias leads to a stage that is still to come */
static int bot_death_counts(OskQuestSys *qs, u32 q, u32 alias) {
    const int qi = osk_q_index(qs, q);
    if (qi < 0) return 0;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    for (u32 k = 0; k < qs->qrows[qi].stages.count; k++) {
        const OskStageSetter *set[64];
        if (osk_quest_stage_done(qs, q, sg[k].index)) continue;
        const u32 ns = osk_setters_find(q, sg[k].index, set, 64);
        for (u32 j = 0; j < ns && j < 64; j++)
            if (set[j]->form == q && set[j]->alias == alias + 1 && !strcmp(osk_setter_cause(set[j]), "death")) return 1;
    }
    return 0;
}
/* T-QUEST8: the objective's door is locked: picked, as the app's CROSS does (not a script's key-only lock) */
static void bot_unlock(OskQuestSys *qs, u32 door) {
    const OskRecDoor *d = door && qs->t.door ? (const OskRecDoor *)osk_rec_find(qs->t.door, door) : NULL;
    s32 lv = 0;
    const int ls = d ? osk_quest_ref_lock(qs, door, &lv) : 0;
    if (!d || ls == 0 || (ls < 0 && !(d->flags & 0x100)) || (ls == 1 && lv > 100)) return;
    osk_quest_ref_set_locked(qs, door, 0);
    OSK_LOGI("replay bot: picks the lock of door %08x", (unsigned)door);
}
/* W4B: somebody locked in (Fjotra, T01: she only talks once her door is open): the doors next to them are picked */
static void bot_free(OskQuestSys *qs, u32 actor) {
    f32 a[3], p[3];
    u32 w = 0, c = 0;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    if (!h || !osk_quest_ref_position(qs, actor, a, &w, &c) || !c) return;
    const u32 *keys = (const u32 *)((const u8 *)h + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)h + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        if (rows[i].cell != c || (rows[i].flags & OSK_REFL_ACTOR)) continue;
        const OskRecDoor *d = qs->t.door ? (const OskRecDoor *)osk_rec_find(qs->t.door, keys[i]) : NULL;
        if (d && (d->dest_cell || d->dest_world)) continue; /* leads away */
        memcpy(p, rows[i].pos, 12);
        if (bot_d2(a, p) > 400.f) continue;
        s32 lv = 0;
        osk_quest_ref_lock(qs, keys[i], &lv);
        if (!osk_q_ref_is_locked(qs, keys[i]) || lv > 100) continue; /* above 100: only with the key */
        osk_quest_ref_set_locked(qs, keys[i], 0);
        OSK_LOGI("replay bot: picks the lock of door %08x by %s", (unsigned)keys[i], osk_quest_ref_name(qs, actor));
    }
}
static void bot_free_people(OskQuestSys *qs, u32 quest) {
    const int qi = g_bot.cell ? osk_q_index(qs, quest) : -1;
    for (u32 i = 0; qi >= 0 && i < qs->qrows[qi].aliases.count; i++) {
        const u32 f = qs->alias_fill[qs->qrows[qi].aliases.first + i];
        f32 p[3];
        u32 w = 0, c = 0;
        if (f && f != OSK_PLAYER_REF && bot_is_actor(qs, f) && !osk_q_ref_dead(qs, f) && osk_quest_ref_position(qs, f, p, &w, &c) && c == g_bot.cell &&
            bot_d2(p, g_bot.pos) < 600.f)
            bot_free(qs, f);
    }
}
static void bot_step(OskQuestSys *qs, u32 quest, f32 dt) {
    static f32 trace_t;
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_BOT_TRACE") != NULL;
    if (trace && (trace_t += dt) >= 2.f) {
        trace_t = 0;
        OskQuestTarget tg[8];
        u32 nt = bot_targets(qs, quest, tg, 8);
        for (u32 i = 0; i < nt; i++) if (tg[i].quest == quest) { tg[0] = tg[i]; break; } /* the one the bot walks to */
        f32 vseat[3];
        OSK_LOGI("TRACE bot at (%.0f %.0f %.0f) w%08X c%08X | driven %d vehicle %d controls %x | target %08X (%.0f %.0f %.0f) c%08X in %08X last %08X fight %08X",
                 (double)g_bot.pos[0], (double)g_bot.pos[1], (double)g_bot.pos[2], (unsigned)g_bot.world, (unsigned)g_bot.cell,
                 osk_quest_player_ai_driven(qs), osk_quest_player_vehicle(qs, vseat), (unsigned)osk_quest_player_controls(qs), nt ? (unsigned)tg[0].alias_ref : 0u,
                 nt ? (double)tg[0].pos[0] : 0., nt ? (double)tg[0].pos[1] : 0., nt ? (double)tg[0].pos[2] : 0., nt ? (unsigned)tg[0].cell : 0u,
                 nt ? (unsigned)tg[0].container : 0u, (unsigned)g_bot.last_act, (unsigned)g_bot.fight);
    }
    f32 seat[3];
    /* T-QUEST6: no walk to a speaker while scripts keep the player's movement off (seated at the MQ302 council, or a
     * scene that never handed the controls back): the player talks from where it is, or the stall check (which waits
     * on the approach) never runs again */
    if (g_bot.approach && (osk_quest_player_controls(qs) & OSK_QCTL_MOVEMENT) && !osk_quest_player_ai_driven(qs) &&
        (g_bot.app_t += dt) > 5.f) {
        OSK_LOGI("replay bot: does not get to %08x (%.0f s, movement disabled); talks from here", (unsigned)g_bot.approach,
                 (double)g_bot.app_t);
        g_bot.approach = 0;
        g_bot.talk_now = 1;
    }
    if (osk_quest_player_vehicle(qs, seat)) { /* riding a cart (Actor.SetVehicle): sit where the cart is */
        memcpy(g_bot.pos, seat, 12);
        return;
    }
    if (g_bot.act_ref && g_bot.act_how == 5 && getenv("OSK_STALL_DEBUG")) {
        static u32 nn;
        if (nn++ < 100) OSK_LOGI("STALL step act %08x driven %d controls %x race %d", g_bot.act_ref, osk_quest_player_ai_driven(qs), (unsigned)osk_quest_player_controls(qs), osk_quest_race_menu_open(qs));
    }
    if (osk_dialogue_active()) return;
    OskQuestAiDirective d;
    if (osk_quest_ai_directive(qs, 0x14, &d) && (osk_quest_player_ai_driven(qs) || (osk_quest_player_controls(qs) & OSK_QCTL_MOVEMENT))) {
        static const f32 kSp[4] = {95.f, 220.f, 380.f, 140.f};
        if (d.kind == OSK_QAI_DIR_GOTO || d.kind == OSK_QAI_DIR_USE || d.kind == OSK_QAI_DIR_FOLLOW || d.kind == OSK_QAI_DIR_HOLD)
            bot_walk(qs, d.goal, d.world, d.cell, d.kind == OSK_QAI_DIR_FOLLOW ? 200.f : d.radius * 0.5f, kSp[d.speed & 3], dt);
        return;
    }
    if ((osk_quest_player_controls(qs) & OSK_QCTL_MOVEMENT) || osk_quest_player_ai_driven(qs)) return;
    if (osk_quest_race_menu_open(qs)) return;
    bot_equip_shout(qs, dt);
    bot_ward(qs, quest, dt);
    /* fight: hostile aliases of the quest near the player */
    if (g_bot.fight) {
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, g_bot.fight, p, &w, &c) || osk_quest_ref_disabled(qs, g_bot.fight) ||
            osk_q_ref_dead(qs, g_bot.fight) || (!g_bot.fight_to_death && !osk_quest_actor_hostile(qs, g_bot.fight))) g_bot.fight = 0;
        else if (bot_setter_first(qs, g_bot.fight)) {
            /* on to the setter below */
        }
        else if ((osk_quest_actor_protection(qs, g_bot.fight) & OSK_QACT_GHOST) && g_bot.fight_t < 120.f) {
            /* T-QUEST8: nothing hurts it yet (MG02's Jyrik until Tolfdir breaks the Eye's hold on him): keep at it */
            if (g_bot.fight_t <= 0.f) OSK_LOGI("replay bot: fights %08x %s, who cannot be hurt", (unsigned)g_bot.fight, osk_quest_ref_name(qs, g_bot.fight));
            g_bot.fight_t += dt;
            bot_walk(qs, p, w, c, 400.f, 300.f, dt);
            return;
        } else if ((g_bot.fight_t += dt) >= 3.f) {
            osk_quest_actor_hit(qs, g_bot.fight, 0x14, 0);
            if (bot_spares(qs, g_bot.fight)) { /* T-QUEST7: MQ206's Alduin, MQ301's Odahviing: goes down, gets up */
                OSK_LOGI("replay bot: beats %08x %s (essential)", (unsigned)g_bot.fight, osk_quest_ref_name(qs, g_bot.fight));
                osk_quest_actor_bleedout(qs, g_bot.fight);
                if (g_bot.nbeaten < 16) g_bot.beaten[g_bot.nbeaten++] = g_bot.fight;
                g_bot.fight = 0;
                bot_progress();
                return;
            }
            osk_quest_actor_combat_state(qs, g_bot.fight, 0, 0);
            osk_quest_actor_killed(qs, g_bot.fight, 0x14);
            OSK_LOGI("replay bot: killed hostile %08x %s", (unsigned)g_bot.fight, osk_quest_ref_name(qs, g_bot.fight));
            g_bot.kills++;
            g_bot.body = bot_objective_dead(qs, quest, g_bot.fight) ? g_bot.fight : 0;
            g_bot.body_t = 0.f;
            { /* T-QUEST8: one that died in the air falls (Sahloknir, MQ106: his soul wants the player within 1024 units) */
                f32 fp[3];
                u32 fw = 0, fc = 0;
                RefState *fr = osk_quest_ref_position(qs, g_bot.fight, fp, &fw, &fc) && bot_same(g_bot.world, g_bot.cell, fc ? 0 : fw, fc) &&
                               fp[2] > g_bot.pos[2] + 300.f ? osk_q_ref(qs, g_bot.fight, 1) : NULL;
                if (fr) {
                    fr->flags |= RS_MOVED;
                    memcpy(fr->pos, fp, 12);
                    fr->pos[2] = g_bot.pos[2];
                    fr->world = fw;
                    fr->cell = fc;
                }
            }
            if (g_bot.last_act && osk_q_ref_container(qs, g_bot.last_act) == g_bot.fight) { g_bot.last_act = 0; g_bot.act_cool = 0.f; } /* loot it now */
            g_bot.fight = 0;
            bot_progress();
        } else {
            bot_walk(qs, p, w, c, 150.f, 300.f, dt);
            return;
        }
    }
    if (g_bot.body) {
        f32 p[3];
        u32 w = 0, c = 0;
        g_bot.body_t += dt;
        if (g_bot.body_t > 30.f || !osk_quest_ref_position(qs, g_bot.body, p, &w, &c)) g_bot.body = 0;
        else if (!bot_walk(qs, p, w, c, 250.f, 300.f, dt)) return;
        else if (g_bot.body_t > 5.f) g_bot.body = 0;
        else return;
    }
    if (g_bot.approach) { /* T-QUEST4: to a speaker, then the talk (replay_talk) */
        f32 p[3];
        u32 w = 0, c = 0;
        g_bot.app_t += dt;
        if (!osk_quest_ref_position(qs, g_bot.approach, p, &w, &c) || osk_q_ref_dead(qs, g_bot.approach) ||
            g_bot.app_t > (g_walk_all ? 1800.f : 600.f) || g_bot.np_frames >= (g_walk_all ? 3600u : 600u)) {
            OSK_LOGI("replay bot: does not get to %08x (%.0f s); talks from here", (unsigned)g_bot.approach, (double)g_bot.app_t);
            g_bot.approach = 0;
            g_bot.talk_now = 1;
        } else if (bot_via_trigger(qs, quest, c ? 0 : w, c, dt)) {
            return;
        } else if (bot_walk(qs, p, c ? 0 : w, c, 250.f, 300.f, dt)) {
            OSK_LOGI("replay bot: at %s (%08x) after %.0f s", osk_quest_ref_name(qs, g_bot.approach), (unsigned)g_bot.approach, (double)g_bot.app_t);
            g_bot.approach = 0;
            g_bot.talk_now = 1;
            bot_progress();
        } else return;
    }
    {
        int qi = osk_q_index(qs, quest);
        const OskRecQust *q = qi >= 0 ? &qs->qrows[qi] : NULL;
        const OskRecQuestAlias *a = q ? (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16) : NULL;
        for (u32 i = 0; q && i < q->aliases.count; i++) {
            if (a[i].kind != OSK_QALIAS_REF) continue;
            u32 f = qs->alias_fill[q->aliases.first + i];
            if (!f || f == 0x14 || osk_quest_ref_disabled(qs, f) || bot_beaten(f)) continue;
            /* T-QUEST8: of a levelled list (the app's pick, not here) with a death the quest waits for: one of the enemies */
            const int levelled = !osk_q_ref_dead(qs, f) && !osk_quest_actor_hostile(qs, f) && bot_is_actor(qs, f) && bot_levelled(qs, f) && bot_death_counts(qs, quest, a[i].id);
            if ((!levelled && !osk_quest_actor_hostile(qs, f)) || bot_setter_first(qs, f)) continue;
            f32 p[3];
            u32 w = 0, c = 0;
            if (!osk_quest_ref_position(qs, f, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
            /* T-QUEST6: the objective's own target ("Kill the dragon Sahloknir", MQ106 at the burial mound the navmesh
             * path does not climb) comes to the player: fought from further away */
            f32 reach = 1200.f;
            {
                OskQuestTarget tg[8];
                u32 nt = bot_targets(qs, quest, tg, 8);
                for (u32 t = 0; t < nt; t++) if (tg[t].quest == quest && tg[t].alias_ref == f) reach = 4096.f;
            }
            if (bot_d2(p, g_bot.pos) > reach) continue;
            g_bot.fight_to_death = levelled;
            if (reach > 1200.f) OSK_LOGI("replay bot: fights objective target %08x %s", (unsigned)f, osk_quest_ref_name(qs, f));
            g_bot.fight = f;
            g_bot.fight_t = 0;
            /* abstract fight: both enter combat and trade a hit */
            osk_quest_actor_combat_state(qs, f, 0x14, 1);
            osk_quest_actor_hit(qs, f, 0x14, 0);
            osk_quest_actor_hit(qs, 0x14, f, 0);
            return;
        }
        /* T-QUEST5: an actor that entered combat with the player (the quest AI's engage: Mirmulnir lands 5000 units
         * off at the Western Watchtower) is fought where it is, in the bot's space */
        OskQuestAiDirective cd[96];
        u32 ncd = osk_quest_ai_directives(qs, cd, 96);
        for (u32 i = 0; i < ncd; i++) {
            const u32 *ct = osk_q_kv(qs, KV_COMBAT, cd[i].ref, 0, 0);
            if (!ct || *ct != 0x14 || osk_quest_ref_disabled(qs, cd[i].ref) || bot_beaten(cd[i].ref) || !osk_quest_actor_hostile(qs, cd[i].ref) ||
                bot_setter_first(qs, cd[i].ref)) continue;
            f32 p[3];
            u32 w = 0, c = 0;
            if (!osk_quest_ref_position(qs, cd[i].ref, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
            if (bot_d2(p, g_bot.pos) > 6144.f) continue;
            g_bot.fight = cd[i].ref;
            g_bot.fight_to_death = 0;
            g_bot.fight_t = 0;
            osk_quest_actor_hit(qs, cd[i].ref, 0x14, 0);
            osk_quest_actor_hit(qs, 0x14, cd[i].ref, 0);
            OSK_LOGI("replay bot: fights %08x %s (in combat with the player)", (unsigned)cd[i].ref, osk_quest_ref_name(qs, cd[i].ref));
            return;
        }
    }
    /* a scene of the quest waits on a stage a set-stage trigger close by sets ("go on, through there": MQ101 267 in the
     * keep): walk into it */
    {
        u32 wq = 0, ws = 0;
        f32 tp[3];
        if (osk_quest_scene_waiting_stage(qs, quest, &wq, &ws)) {
            u32 t = osk_quest_stage_trigger(qs, wq, ws, g_bot.world, g_bot.cell, g_bot.pos, 6000.f, tp);
            if (t) {
                if (t != g_bot.wait_trig) {
                    g_bot.wait_trig = t;
                    g_bot.trig_walks++;
                    OSK_LOGI("replay bot: a scene waits on %s %u: walking into trigger %08x", osk_quest_name(qs, wq),
                             (unsigned)ws, (unsigned)t);
                }
                bot_walk(qs, tp, g_bot.world, g_bot.cell, 8.f, 300.f, dt);
                return;
            }
        }
    }
    if (g_bot.gate) { /* T-QUEST7: bot_gate */
        g_bot.gate_t += dt;
        if (bot_walk(qs, g_bot.gate_pos, g_bot.world, g_bot.cell, 8.f, 300.f, dt) || g_bot.gate_t > 600.f) g_bot.gate = 0;
        return;
    }
    /* a scene of the quest waits for the player to come over ("come here, let me get those bonds off") */
    {
        f32 within = 0, p[3];
        u32 w = 0, c = 0, who = osk_quest_scene_player_goal(qs, quest, &within);
        if (who && osk_quest_ref_position(qs, who, p, &w, &c)) {
            f32 r = within > 32.f ? within * 0.5f : 16.f;
            bot_walk(qs, p, c ? 0 : w, c, r, 300.f, dt);
            return;
        }
    }
    /* the actor that just talked to the player ("follow me!") walks off: go with it */
    if (g_bot.lead) {
        OskQuestAiDirective ld;
        f32 p[3];
        u32 w = 0, c = 0;
        g_bot.lead_t += dt;
        if (g_bot.lead_t < 180.f && osk_quest_ai_directive(qs, g_bot.lead, &ld) && !ld.done && ld.kind == OSK_QAI_DIR_GOTO &&
            osk_quest_ref_position(qs, g_bot.lead, p, &w, &c)) {
            bot_walk(qs, p, c ? 0 : w, c, 200.f, 300.f, dt);
            return;
        }
        if (g_bot.lead_t > 3.f) g_bot.lead = 0; /* arrived / not leading anywhere */
    }
    /* an actor escorting the player: keep up behind it */
    OskQuestAiDirective dirs[96];
    u32 nd = osk_quest_ai_directives(qs, dirs, 96);
    for (u32 i = 0; i < nd; i++) {
        if (dirs[i].proc != OSK_AIPROC_ESCORT || dirs[i].target != 0x14 || dirs[i].done) continue;
        if (g_bot.act_ref && getenv("OSK_STALL_DEBUG")) OSK_LOGI("STALL: %08x escorts (pkg %08x)", (unsigned)dirs[i].ref, (unsigned)dirs[i].package);
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, dirs[i].ref, p, &w, &c)) continue;
        bot_walk(qs, p, c ? 0 : w, c, 200.f, 300.f, dt);
        return;
    }
    /* T-QUEST2: stalled with a setter target picked (replay_interact_pick): walk to it, then use it like a player --
     * stand in a trigger, activate an activator / door / book, take an item; arriving is enough for a location */
    if (g_bot.act_ref) {
        f32 p[3];
        u32 w = 0, c = 0;
        g_bot.act_t += dt;
        if (g_bot.act_how < 6) g_bot.act_item = 0;
        u32 act_cont = osk_q_ref_container(qs, g_bot.act_ref);
        if ((g_bot.act_t > 180.f && (g_bot.np_frames >= 600 || g_bot.act_t > 900.f)) || act_cont == OSK_PLAYER_REF || (!act_cont && osk_quest_ref_disabled(qs, g_bot.act_ref)) ||
            !osk_quest_ref_position(qs, g_bot.act_ref, p, &w, &c)) {
            if (getenv("OSK_STALL_DEBUG"))
                OSK_LOGI("STALL gives up %08x after %.0f s (np %u), in %08x, disabled %d, at (%.0f %.0f) w %x c %x, bot (%.0f %.0f) w %x c %x", (unsigned)g_bot.act_ref, (double)g_bot.act_t, (unsigned)g_bot.np_frames,
                         (unsigned)act_cont, osk_quest_ref_disabled(qs, g_bot.act_ref), (double)p[0], (double)p[1], (unsigned)w, (unsigned)c, (double)g_bot.pos[0], (double)g_bot.pos[1], (unsigned)g_bot.world, (unsigned)g_bot.cell);
            g_bot.act_ref = 0;
        } else if (bot_walk(qs, p, c ? 0 : w, c, g_bot.act_how == 1 ? 8.f : 120.f, 300.f, dt)) {
            u32 ref = g_bot.act_ref, base = osk_q_ref_base(qs, ref);
            if (g_bot.act_how == 7) { /* T-QUEST8: plant / hand over */
                OSK_LOGI("replay bot: puts %08x into the pockets of %08x %s", (unsigned)g_bot.act_item, (unsigned)ref, osk_quest_ref_name(qs, ref));
                osk_quest_item_given(qs, osk_q_ref_base(qs, g_bot.act_item), 1, ref);
            } else if (g_bot.act_how == 9) { /* T-QUEST8: through the door */
                const OskRecDoor *dr = (const OskRecDoor *)osk_rec_find(qs->t.door, ref);
                if (dr) bot_moved(NULL, dr->dest_pos, dr->dest_rot_z, dr->dest_world, dr->dest_cell);
            } else if (g_bot.act_how == 8) { /* T-QUEST8: breaks it: burns it, hits it */
                for (int k = 0; k < 8 && !osk_quest_ref_disabled(qs, ref); k++)
                    osk_quest_actor_cast(qs, OSK_PLAYER_REF, 0x00012FCDu /* Flames */, ref);
                for (int k = 0; k < 8; k++) osk_quest_actor_hit(qs, ref, OSK_PLAYER_REF, 0);
                OSK_LOGI("replay bot: breaks %08x (stage %d)", (unsigned)ref, osk_q_destruction_stage(qs, ref));
            } else if (g_bot.act_how == 2) { /* activate */
                if (!bot_cast_ok(0xAC0000u ^ ref, 1)) bot_shop(qs, ref); /* it did nothing the last time */
                bot_activate(qs, ref, 0x14);
                g_bot.activations++;
                OSK_LOGI("replay bot: activates %08x %s (sets the next stage)", (unsigned)ref, osk_quest_ref_name(qs, ref));
            } else if (g_bot.act_how == 6 && !bot_can_loot(qs, ref)) {
                g_bot.fight = ref;
                g_bot.fight_t = 0;
                g_bot.fight_to_death = 1;
                osk_quest_actor_combat_state(qs, ref, 0x14, 1);
                osk_quest_actor_hit(qs, ref, 0x14, 0);
                g_bot.ntried = g_bot.ntried ? g_bot.ntried - 1 : 0; /* loot it next time */
            } else if (g_bot.act_how == 6) {
                osk_q_item_add(qs, 0x14, g_bot.act_item, 1);
                osk_quest_item_taken(qs, 0, g_bot.act_item, 1, ref, 0);
                g_bot.items++;
                OSK_LOGI("replay bot: loots %08x from %08x %s", (unsigned)g_bot.act_item, (unsigned)ref, osk_quest_ref_name(qs, ref));
            } else if (g_bot.act_how == 5) { /* T-QUEST8: the abstract fight above (bot_step's g_bot.fight) */
                OSK_LOGI("replay bot: attacks %08x %s", (unsigned)ref, osk_quest_ref_name(qs, ref));
                g_bot.fight = ref;
                g_bot.fight_t = 0;
                g_bot.fight_to_death = 1;
                osk_quest_actor_combat_state(qs, ref, 0x14, 1);
                osk_quest_actor_hit(qs, ref, 0x14, 0);
            } else if (g_bot.act_how == 3 && act_cont && !bot_can_loot(qs, act_cont)) {
                /* T-QUEST4: the carrier is alive: fight it (abstract, as the bot's fights), loot it next time */
                osk_quest_actor_combat_state(qs, act_cont, 0x14, 1);
                osk_quest_actor_hit(qs, act_cont, 0x14, 0);
                osk_quest_actor_combat_state(qs, act_cont, 0, 0);
                osk_quest_actor_killed(qs, act_cont, 0x14);
                g_bot.kills++;
                OSK_LOGI("replay bot: kills %08x %s, who carries %08x", (unsigned)act_cont, osk_quest_ref_name(qs, act_cont), (unsigned)ref);
                g_bot.ntried = g_bot.ntried ? g_bot.ntried - 1 : 0; /* come back for the item */
            } else if (g_bot.act_how == 3 && act_cont) { /* T-QUEST4: take it out of the container */
                osk_q_item_add(qs, 0x14, ref, 1);
                osk_quest_item_taken(qs, ref, base, 1, act_cont, 4);
                g_bot.items++;
                OSK_LOGI("replay bot: takes %08x (base %08x) from container %08x (sets the next stage)", (unsigned)ref, (unsigned)base, (unsigned)act_cont);
            } else if (g_bot.act_how == 3 && replay_is_item(base) && !bot_activate(qs, ref, 0x14)) {
                OSK_LOGI("replay bot: cannot take %08x (blocked)", (unsigned)ref);
            } else if (g_bot.act_how == 3 && replay_is_item(base)) { /* take */
                osk_q_item_add(qs, 0x14, base, 1);
                osk_quest_item_taken(qs, ref, base, 1, 0, 4);
                g_bot.items++;
                OSK_LOGI("replay bot: takes %08x (base %08x; sets the next stage)", (unsigned)ref, (unsigned)base);
            } else if (g_bot.act_how == 3) {
                bot_activate(qs, ref, 0x14);
                g_bot.activations++;
                if (osk_q_fdir(qs, base) == OSK_FOURCC('C', 'O', 'N', 'T')) { /* T-QUEST8: opens it, takes the gold out (the payment, DB11) */
                    osk_quest_item_taken(qs, 0, 0xFu, 1, ref, 0);
                    OSK_LOGI("replay bot: empties %08x %s", (unsigned)ref, osk_quest_ref_name(qs, ref));
                }
            }
            if (g_bot.act_how == 1 && g_bot.act_t < 2.f) return; /* stand in the trigger for a moment */
            g_bot.act_ref = 0;
            bot_progress();
        }
        if (!g_bot.act_ref) g_bot.act_item = 0;
        if (g_bot.act_ref) return;
    }
    /* waited at the objective: a player looks around; walk into the nearest set-stage trigger of the replayed quest
     * (or a quest its fragments drive) that would fire now -- the level's own path (MQ101: tower -> inn -> street) */
    /* exteriors only: interiors are corridors behind gates the replay cannot see (no collision): there the bot
     * keeps to the objectives, which the scripts move as the gates open */
    if (g_bot.idle_t >= 3.f && !g_bot.cell) {
        if ((g_bot.trig_t -= dt) <= 0.f) {
            u32 qq[17];
            u32 nq = 0;
            qq[nq++] = quest;
            for (u32 i = 0; i < g_log.nrelated; i++) qq[nq++] = g_log.related[i];
            u32 t = osk_quest_pending_stage_trigger(qs, qq, nq, g_bot.world, g_bot.cell, g_bot.pos, 6000.f, g_bot.trig_pos);
            if (t && t != g_bot.trig) {
                g_bot.trig_walks++;
                OSK_LOGI("replay bot: walking into trigger %08x (%.0f %.0f %.0f)", (unsigned)t, (double)g_bot.trig_pos[0],
                         (double)g_bot.trig_pos[1], (double)g_bot.trig_pos[2]);
            }
            g_bot.trig = t;
            g_bot.trig_t = 1.f;
        }
        if (g_bot.trig) {
            bot_walk(qs, g_bot.trig_pos, g_bot.world, g_bot.cell, 8.f, 300.f, dt);
            return;
        }
        /* nothing to walk into: the door next to the objective marker ("Enter the Keep": the marker stands at it) */
        int greeter = 0; /* someone is on the way to talk to the player (Force Greet): wait for them */
        {
            OskQuestAiDirective dd[96];
            u32 n = osk_quest_ai_directives(qs, dd, 96);
            for (u32 k = 0; k < n && !greeter; k++) greeter = dd[k].proc == OSK_AIPROC_FORCE_GREET && !dd[k].done;
        }
        if (!greeter && g_bot.idle_t >= 10.f && !osk_q_ai_quest_travelling(qs, quest) && (g_bot.act_cool -= dt) <= 0.f) {
            f32 dp[3], dest[3];
            u32 dw = 0, dc = 0;
            u32 door = osk_quest_door_near(qs, g_bot.world, g_bot.cell, g_bot.pos, 512.f, dp);
            g_bot.act_cool = 2.f;
            if (door && bot_activate(qs, door, 0x14) && osk_quest_door_dest(qs, door, dest, &dw, &dc)) {
                g_bot.activations++;
                memcpy(g_bot.pos, dest, 12);
                g_bot.world = dw;
                g_bot.cell = dc;
                g_bot.door_hops++;
                bot_progress();
                OSK_LOGI("replay bot: through door %08x next to the objective -> cell %08x world %08x", (unsigned)door,
                         (unsigned)dc, (unsigned)dw);
                return;
            }
        }
    }
    if (bot_odahviing(qs, quest)) return;
    /* the active objective of the replayed quest */
    if (bot_use_shout_here(qs, quest, dt)) return;
    OskQuestTarget tg[8];
    u32 nt = bot_targets(qs, quest, tg, 8);
    if (!nt) { g_bot.idle_t += dt; return; }
    /* T-QUEST7 (bot only): the newest objective first when it is here ("Defeat and trap Odahviing"), rather than an older
     * optional one that is still open elsewhere */
    for (u32 i = 1, f = nt; i < nt; i++) {
        for (u32 k = 0; k < nt && f == nt; k++) if (tg[k].quest == quest) f = k;
        if (f < i && tg[i].quest == quest && tg[i].in_player_space && !tg[f].in_player_space && tg[i].objective > tg[f].objective) {
            OskQuestTarget t = tg[f];
            tg[f] = tg[i];
            tg[i] = t;
        }
    }
    for (u32 i = 0; i < nt; i++) {
        if (tg[i].quest != quest) continue;
        /* T-QUEST7 (bot only): the marker is an invisible wall ("Use the Clear Skies shout to open the path", MQ204):
         * a player shouts at it */
        if (osk_q_ref_base(qs, tg[i].alias_ref) == 0x21 && g_spel && g_bot.nshout_tried < 18 && tg[i].in_player_space) {
            f32 wx = tg[i].pos[0] - qs->player_pos[0], wy = tg[i].pos[1] - qs->player_pos[1];
            if (wx * wx + wy * wy < 450.f * 450.f) {
                if ((g_bot.wall_t += dt) >= 6.f) { g_bot.wall_t = 0.f; bot_shout(qs); }
                return;
            }
        }
        if (tg[i].door) bot_better_door(qs, &tg[i]); /* T-QUEST5: the door a walker reaches, by navmesh path length */
        /* a set-stage trigger near the way to the objective: the street the level leads through (MQ101DragonAttack 164
         * enables Ralof outside the keep) -- straight lines would cut past it */
        if (bot_via_trigger(qs, quest, tg[i].cell ? 0 : tg[i].world, tg[i].cell, dt)) return;
        if (bot_walk(qs, tg[i].pos, tg[i].cell ? 0 : tg[i].world, tg[i].cell, 160.f, 300.f, dt)) {
            g_bot.idle_t += dt;
            f32 dp[3];
            u32 dw = 0, dc = 0;
            if (tg[i].door && getenv("OSK_BOT_TRACE") && g_bot.act_cool <= 0.f)
            {
                f32 tp[3]; u32 tw = 0, tc = 0;
                int dd = osk_quest_door_dest(qs, tg[i].door, tp, &tw, &tc);
                OSK_LOGI("TRACE bot at the door marker %08x (disabled %d, dest %d -> c %08x w %08x)", (unsigned)tg[i].door,
                         osk_quest_ref_disabled(qs, tg[i].door), dd, (unsigned)tc, (unsigned)tw);
            }
            if (g_bot.idle_t > 3.f) bot_unlock(qs, tg[i].door ? tg[i].door : tg[i].alias_ref);
            if (tg[i].door && (g_bot.act_cool -= dt) <= 0.f && bot_activate(qs, tg[i].door, 0x14) &&
                osk_quest_door_dest(qs, tg[i].door, dp, &dw, &dc)) {
                /* T-QUEST2: the objective is in another space and its marker is the door on the way: go through */
                g_bot.act_cool = 2.f;
                g_bot.activations++;
                memcpy(g_bot.pos, dp, 12);
                g_bot.world = dw;
                g_bot.cell = dc;
                g_bot.door_hops++;
                bot_progress();
                OSK_LOGI("replay bot: through door %08x (objective %u marker, to %08x) -> cell %08x world %08x", (unsigned)tg[i].door,
                         (unsigned)tg[i].objective, (unsigned)tg[i].alias_ref, (unsigned)dc, (unsigned)dw);
                return;
            }
            f32 rp[3];
            u32 rw = 0, rc_ = 0;
            /* T-QUEST4: only what is here (in the bot's space): at a marker door the objective's ref is behind that
             * door (FreeformHeartwoodMill: Leifnarr's body in Broken Helm Hollow, activated from inside the mill) */
            int here = tg[i].container || !osk_quest_ref_position(qs, tg[i].alias_ref, rp, &rw, &rc_) ||
                       bot_same(g_bot.world, g_bot.cell, rc_ ? 0 : rw, rc_);
            if (here && (g_bot.act_cool -= dt) <= 0.f && tg[i].alias_ref && tg[i].alias_ref != g_bot.last_act) {
                int ok = bot_activate(qs, tg[i].alias_ref, 0x14);
                g_bot.activations++;
                g_bot.act_cool = 2.f;
                f32 dp[3];
                u32 dw = 0, dc = 0;
                if (ok && osk_quest_door_dest(qs, tg[i].alias_ref, dp, &dw, &dc)) {
                    /* a door objective: go through it (the game loads the other side) */
                    memcpy(g_bot.pos, dp, 12);
                    g_bot.world = dw;
                    g_bot.cell = dc;
                    g_bot.door_hops++;
                    OSK_LOGI("replay bot: through door %08x -> cell %08x world %08x", (unsigned)tg[i].alias_ref, (unsigned)dc, (unsigned)dw);
                } else if (!tg[i].door && tg[i].container) {
                    /* T-QUEST4: the quest item is in a container (a chest, a body): the player loots it; not from a
                     * living actor (that would be pickpocketing: the quest's own way gets it out of them) */
                    u32 item = tg[i].alias_ref;
                    if (item && !bot_can_loot(qs, tg[i].container) && bot_can_kill_for(qs, tg[i].container, quest) && !g_bot.fight) {
                        g_bot.fight_to_death = 1;
                        g_bot.fight = tg[i].container; /* fight the carrier first (abstract fight above), loot after */
                        g_bot.fight_t = 0;
                        osk_quest_actor_combat_state(qs, g_bot.fight, 0x14, 1);
                        osk_quest_actor_hit(qs, g_bot.fight, 0x14, 0);
                    } else if (item && bot_can_loot(qs, tg[i].container)) {
                        u32 base = osk_q_ref_base(qs, item);
                        osk_q_item_add(qs, OSK_PLAYER_REF, item, 1);
                        osk_quest_item_taken(qs, item, base, 1, tg[i].container, 4);
                        g_bot.items++;
                        OSK_LOGI("replay bot: takes %08x (base %08x) from container %08x", (unsigned)item, (unsigned)base, (unsigned)tg[i].container);
                    }
                    g_bot.last_act = tg[i].alias_ref;
                } else if (ok && !tg[i].door && replay_is_item(osk_q_ref_base(qs, tg[i].alias_ref)) &&
                           !osk_quest_ref_disabled(qs, tg[i].alias_ref)) {
                    /* T-QUEST2: a quest item: the player takes it (inventory, OnContainerChanged, OnItemAdded, AIPL) */
                    u32 base = osk_q_ref_base(qs, tg[i].alias_ref);
                    osk_q_item_add(qs, OSK_PLAYER_REF, base, 1);
                    osk_quest_item_taken(qs, tg[i].alias_ref, base, 1, 0, 4);
                    g_bot.items++;
                    g_bot.last_act = tg[i].alias_ref;
                    OSK_LOGI("replay bot: takes %08x (base %08x)", (unsigned)tg[i].alias_ref, (unsigned)base);
                } else if (ok) g_bot.last_act = tg[i].alias_ref; /* blocked / locked doors: try again */
            }
        }
        return;
    }
}

static void dump_conds(OskQuestSys *qs, const char *what, OskRecCondRef r);

/* T-QUEST3 (census diagnostics): why the dialogue setters of a stage the replay forces were not available. One line per
 * setter INFO: its topic (owning quest running, branch flags, subtype), the speaker the line is for, and each condition
 * that fails for that speaker (strict, as in dialogue selection): f<func>[p1] run<on>. */
/* OSK_DIAG: why a dialogue setter INFO of the stage to force is not available. Topics that are not a branch's starting
 * topic are reached through the INFOs that link to them (TCLT): those are checked too ("viaN"), up to 4 levels. */
static u32 g_diag_seen[64], g_ndiag_seen;
static void diag_info(OskQuestSys *qs, u32 q, u32 stage, u32 info, int depth) {
    const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, info);
    if (!in) { OSK_LOGI("diag: %s stage %u INFO %08x not in the table", osk_quest_edid(qs, q), (unsigned)stage, (unsigned)info); return; }
    const OskRecDial *dl = (const OskRecDial *)osk_rec_find(qs->t.dial, in->topic);
    u32 owner = dl ? dl->quest : 0;
    u32 npc = in->speaker, who = 0, alias = ~0u;
    for (u32 c = 0; !npc && !who && c < in->cond.count; c++) {
        const OskRecCond *cd = osk_quest_cond_at(qs, in->cond.first + c);
        if (!cd || cd->run_on != 0 || (cd->flags & OSK_COND_F_OR)) continue;
        if (cd->func == 72) npc = cd->param1;
        else if (cd->func == 566) { alias = cd->param1; who = osk_quest_alias_ref(qs, owner, cd->param1); if (!who) break; }
    }
    if (!who && npc) {
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        for (u32 r = 0; r < h->count && !who; r++)
            if (rows[r].base == npc && (rows[r].flags & OSK_REFL_ACTOR)) who = keys[r];
    }
    if (!who && depth > 0 && g_ntspk) who = g_tspk[0];
    char fails[768] = "";
    OskCondCtx ctx = {owner, who, OSK_PLAYER_REF, NULL, who, 1};
    for (u32 c = 0; in->cond.count && c < in->cond.count; c++) {
        OskRecCondRef one = {in->cond.first + c, 1};
        const OskRecCond *cd = osk_quest_cond_at(qs, one.first);
        if (!cd || osk_quest_cond_eval(qs, one, &ctx)) continue;
        size_t o = strlen(fails);
        snprintf(fails + o, sizeof fails - o, " f%u[%08x%s%s r%u]%s%g%s", cd->func, (unsigned)cd->param1, cd->str ? " " : "",
                 cd->str ? osk_quest_strd(qs, cd->str) : "", cd->run_on,
                 (const char *[]){"==", "!=", ">", ">=", "<", "<="}[cd->op < 6 ? cd->op : 0], (double)cd->value.f,
                 (cd->flags & OSK_COND_F_OR) ? "|OR" : "");
    }
    { /* the topic quest's own dialogue conditions (QCND dialogue), as dialogue.c quest_ok */
        const OskRecQcnd *qc = owner ? osk_q2_qcnd(qs, owner) : NULL;
        for (u32 c = 0; qc && c < qc->dialogue.count; c++) {
            OskRecCondRef one = {qc->dialogue.first + c, 1};
            const OskRecCond *cd = osk_quest_cond_at(qs, one.first);
            if (!cd || osk_quest_cond_eval(qs, one, &ctx)) continue;
            size_t o = strlen(fails);
            snprintf(fails + o, sizeof fails - o, " QDLG:f%u[%08x%s%s r%u]%s%g%s", cd->func, (unsigned)cd->param1, cd->str ? " " : "",
                     cd->str ? osk_quest_strd(qs, cd->str) : "", cd->run_on,
                     (const char *[]){"==", "!=", ">", ">=", "<", "<="}[cd->op < 6 ? cd->op : 0], (double)cd->value.f,
                     (cd->flags & OSK_COND_F_OR) ? "|OR" : "");
        }
        if (qc && qc->dialogue.count && !osk_quest_cond_eval(qs, qc->dialogue, &ctx)) {
            size_t o = strlen(fails);
            snprintf(fails + o, sizeof fails - o, " QDLG-all-fail");
        }
        if ((in->flags & OSK_INFO_F_SAY_ONCE) && osk_quest_info_said(qs, info)) { size_t o = strlen(fails); snprintf(fails + o, sizeof fails - o, " SAID-ONCE"); }
    }
    OSK_LOGI("diag: %s stage %u %sINFO %08x topic %08x (quest %s running %d, branch %08x, %c%c%c%c) speaker %08x%s all %d fails:%s",
             osk_quest_edid(qs, q), (unsigned)stage, (const char *[]){"", "via1 ", "via2 ", "via3 ", "via4 "}[depth], (unsigned)info, (unsigned)in->topic,
             owner ? osk_quest_edid(qs, owner) : "-", owner ? osk_quest_is_running(qs, owner) : -1, dl ? (unsigned)dl->branch_flags : 0u,
             dl ? (char)dl->subtype : '?', dl ? (char)(dl->subtype >> 8) : '?', dl ? (char)(dl->subtype >> 16) : '?',
             dl ? (char)(dl->subtype >> 24) : '?', (unsigned)who, alias != ~0u && !who ? " (alias empty)" : "",
             osk_quest_cond_eval(qs, in->cond, &ctx), fails);
    if (!dl || (dl->branch_flags & OSK_DIAL_BRANCH_START) || depth >= 4) return;
    for (u32 k = 0; k < g_ndiag_seen; k++) if (g_diag_seen[k] == in->topic) return;
    if (g_ndiag_seen < 64) g_diag_seen[g_ndiag_seen++] = in->topic;
    /* not a starting topic: the lines that offer it */
    const OskRecTableHeader *ih = (const OskRecTableHeader *)qs->t.info;
    const u32 *ik = (const u32 *)((const u8 *)qs->t.info + ih->keys_offset);
    const OskRecInfo *ir = (const OskRecInfo *)((const u8 *)qs->t.info + ih->rows_offset);
    u32 shown = 0;
    for (u32 r = 0; r < ih->count && shown < 4; r++) {
        const u32 *ch = (const u32 *)osk_rec_list(qs->t.info, ir[r].choices, 1);
        for (u32 c = 0; c < ir[r].choices.count; c++)
            if (ch[c] == in->topic && ir[r].topic != in->topic) { diag_info(qs, q, stage, ik[r], depth + 1); shown++; break; }
    }
}
static void diag_dialogue_stage(OskQuestSys *qs, u32 q, u32 stage) {
    const OskStageSetter *set[32];
    u32 ns = osk_setters_find(q, stage, set, 32);
    g_ndiag_seen = 0;
    for (u32 j = 0; j < ns; j++)
        if (set[j]->form_kind == OSK_SCR_BK_INFO) diag_info(qs, q, stage, set[j]->form, 0);
}

u32 osk_replay_find_quest(const OskQuestSys *qs, const char *edid) {
    for (u32 i = 0; i < qs->nquest; i++)
        if (!strcasecmp(osk_quest_edid(qs, qs->qkeys[i]), edid)) return qs->qkeys[i];
    return 0;
}

/* f = forced by the replay, d = during a simulated topic choice, F = after a forced stage of the quest it waited on */
static const char *stage_mark(u8 f) { return f == 1 ? "f" : f == 2 ? "d" : f == 3 ? "F" : ""; }

/* T-QUEST2: the quest whose stage fragment sets the next reachable stage of `q` (MQ102A 200 <- MQ102 stage 160): the
 * simulated player works on that quest instead of the replay forcing `q`. Skipped: stages without a static setter (dead
 * in the game data: MQ102A 90) and stages whose only setters cannot run any more in normal play -- a stage of a quest
 * that is not running, or one below that quest's current stage (MQ102A 100 <- MQ102 stage 1, the quickstart path);
 * a setter that is a later stage of `q` itself chains from it. Returns 0 when the next stage has a setter of another
 * kind (dialogue, trigger, item...): the bot / forcing as before. */
/* T-QUEST2: the next stage of q is set by a script on a reference (trigger volume, activator, item, journal...) -- not
 * by dialogue, a scene or a stage fragment: pick the nearest such reference not tried yet for the bot to go and use.
 * how: 1 stand in it (trigger), 2 activate, 3 take (item events), 4 go there (location / cell load). HOST only. */
/* T-QUEST4: a living actor carrying a quest item the player has to take by force: hostile (Drascua, DA07), or a
 * levelled or templated actor without a name of its own (draugr, bandit chief, dunSouthfringeBoss), which never
 * hands an item over in dialogue */
static int bot_can_kill_for(OskQuestSys *qs, u32 actor, u32 quest) {
    if (osk_q_ref_dead(qs, actor)) return 0;
    const OskRecRefLoc *l = osk_q_refl(qs, actor);
    if (!l || !(l->flags & OSK_REFL_ACTOR)) return 0;
    if (osk_quest_actor_hostile(qs, actor) || osk_q_fdir(qs, l->base) != OSK_FOURCC('N', 'P', 'C', '_') || !osk_quest_ref_name(qs, actor)[0])
        return 1;
    /* a neutral actor that is one of the quest's own aliases and carries its item (DA06's giant with Shagrol's Hammer,
     * MS13's Arvel with the claw): the quest's way is to defeat it -- unless it is essential / protected */
    const OskRecNpc *n = qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, l->base) : NULL;
    if (n && (n->acbs_flags & (2u | 0x800u))) return 0;
    int qi = osk_q_index(qs, quest);
    if (qi < 0) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    for (u32 i = 0; i < q->aliases.count; i++) if (qs->alias_fill[q->aliases.first + i] == actor) return 1;
    return 0;
}
/* T-QUEST4: a container the player can take from: not a living actor */
static int bot_can_loot(OskQuestSys *qs, u32 cont) {
    const OskRecRefLoc *l = osk_q_refl(qs, cont);
    const RefState *r = osk_q_ref(qs, cont, 0);
    if (osk_q_ref_dead(qs, cont)) return 1;
    return !(l && (l->flags & OSK_REFL_ACTOR)) && !(r && r->base && osk_q_fdir(qs, r->base) == OSK_FOURCC('N', 'P', 'C', '_'));
}
/* T-QUEST8: an open objective of the quest points at `ref` */
static int bot_objective_target(OskQuestSys *qs, u32 quest, u32 ref) {
    OskQuestTarget tg[8];
    u32 nt = bot_targets(qs, quest, tg, 8);
    for (u32 t = 0; t < nt; t++) if (tg[t].quest == quest && tg[t].alias_ref == ref) return 1;
    return 0;
}
/* T-QUEST8: the nearest actor / container whose own inventory (CNTO) has `item` and that the player may take it from:
 * looted before: not again this stage (tried list) */
static u32 bot_find_holder(OskQuestSys *qs, u32 quest, u32 item, f32 pos[3]) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    u32 best = 0;
    f32 bd = 0.f;
    for (u32 i = 0; i < h->count; i++) { /* a reference of it in a container / on a body (a script put it there) */
        const u32 cont = rows[i].base == item ? osk_q_ref_container(qs, keys[i]) : 0;
        u32 w = 0, c = 0;
        f32 p[3];
        if (!cont || cont == OSK_PLAYER_REF || !bot_can_loot(qs, cont) || !osk_quest_ref_position(qs, cont, p, &w, &c)) continue;
        f32 d = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) ? bot_d2(p, g_bot.pos) : 1e9f;
        if (!best || d < bd) { best = cont; bd = d; memcpy(pos, p, 12); }
    }
    if (best) return best;
    for (u32 i = 0; i < qs->nactor_rows; i++) {
        const u32 r = qs->actor_rows[i], actor = keys[r];
        const OskRecNpc *n = osk_q_npc_part(qs, rows[r].base, 0x100u /* use inventory */);
        const u32 *inv = n ? osk_q_list(qs->t.npc, n->inventory, 2) : NULL;
        int has = 0;
        for (u32 k = 0; n && k < n->inventory.count && !has; k++) has = inv[2 * k] == item;
        if (!has || osk_quest_ref_disabled(qs, actor) || (!bot_can_loot(qs, actor) && !bot_can_kill_for(qs, actor, quest))) continue;
        f32 p[3];
        u32 w = 0, c = 0;
        if (!osk_quest_ref_position(qs, actor, p, &w, &c)) continue;
        f32 d = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) ? bot_d2(p, g_bot.pos) : 1e9f;
        if (!best || d < bd) { best = actor; bd = d; memcpy(pos, p, 12); }
    }
    return best;
}
/* T-QUEST8: the enabled placed reference of `base` nearest to the bot, one in its space first; 0 = none */
static u32 bot_nearest_of(OskQuestSys *qs, u32 base) {
    u32 best = 0;
    f32 bd = 0.f;
    for (u32 pass = 0; pass < 2; pass++) { /* placed refs the scripts name, then the trigger volumes */
        const OskRecTableHeader *h = (const OskRecTableHeader *)(pass ? qs->t.trig : qs->t.refl);
        const u32 *keys = h ? (const u32 *)((const u8 *)h + h->keys_offset) : NULL;
        for (u32 i = 0; h && i < h->count; i++) {
            const u32 b = pass ? ((const OskRecTrig *)((const u8 *)h + h->rows_offset))[i].base : ((const OskRecRefLoc *)((const u8 *)h + h->rows_offset))[i].base;
            if (b != base || osk_quest_ref_disabled(qs, keys[i])) continue;
            int tried = 0;
            for (u32 t = 0; t < g_bot.ntried && !tried; t++) tried = g_bot.tried[t] == keys[i];
            f32 p[3];
            u32 w = 0, c = 0;
            if (tried || !osk_quest_ref_position(qs, keys[i], p, &w, &c)) continue;
            const f32 d = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) ? bot_d2(p, g_bot.pos) : 1e9f;
            if (!best || d < bd) best = keys[i], bd = d;
        }
    }
    for (u32 i = 0; i < qs->ref_cap; i++) { /* and what scripts placed here (the shade of DA09) */
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & RS_DYNAMIC) || r->base != base || osk_quest_ref_disabled(qs, r->form) ||
            !bot_same(g_bot.world, g_bot.cell, r->cell ? 0 : r->world, r->cell)) continue;
        const f32 d = bot_d2(r->pos, g_bot.pos);
        if (!best || d < bd) best = r->form, bd = d;
    }
    return best;
}
/* T-QUEST8: the actor (or chest) an alias script of quest `q` (alias id + 1) has as a property */
static u32 bot_script_actor(OskQuestSys *qs, u32 q, u32 alias1, int chests) {
    const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, q);
    const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
    for (u32 k = 0; bf && k < bf->attach_count; k++) {
        const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
        for (u32 j = 0; at[k].alias == alias1 && j < at[k].prop_count; j++) {
            if (pr[j].value.type != OSK_SCR_T_OBJECT) continue;
            const u32 f = pr[j].value.aux ? osk_quest_alias_ref(qs, pr[j].value.v.u, (u32)pr[j].value.aux - 1) : pr[j].value.v.u;
            if (f && f != OSK_PLAYER_REF && (bot_is_actor(qs, f) || (chests && osk_q_fdir(qs, osk_q_ref_base(qs, f)) == OSK_FOURCC('C', 'O', 'N', 'T')))) return f;
        }
    }
    return 0;
}
/* W4B: the quest has told the player something (an objective was shown), or never does. Until then nobody asked for the
 * death of a radiant job's target: killed early, the job waits for it for ever once it is accepted (CR05) */
static int bot_hired(OskQuestSys *qs, u32 q) {
    const int qi = osk_q_index(qs, q);
    if (qi < 0 || !qs->qrows[qi].objectives.count) return 1;
    for (u32 i = 0; i < qs->qrows[qi].objectives.count; i++)
        if (qs->obj_state[qs->qrows[qi].objectives.first + i]) return 1;
    return 0;
}
static u32 replay_interact_pick(OskQuestSys *qs, u32 q, s32 st) {
    int qi = osk_q_index(qs, q);
    if (qi < 0) return 0;
    /* T-QUEST8: the objective points at an animal (the white stag, "Kill the great beast", DA05): hunted */
    {
        OskQuestTarget tg[8];
        const u32 nt = bot_targets(qs, q, tg, 8);
        for (u32 i = 0; i < nt; i++) {
            const u32 ref = tg[i].alias_ref;
            f32 p[3];
            u32 w = 0, c = 0;
            int seen = 0;
            if (tg[i].quest != q || !ref || tg[i].container || !bot_is_animal(qs, ref) || osk_q_ref_dead(qs, ref) || osk_quest_ref_disabled(qs, ref) ||
                bot_spares(qs, ref) || !osk_quest_ref_position(qs, ref, p, &w, &c)) continue;
            for (u32 t = 0; t < g_bot.ntried && !seen; t++) seen = g_bot.tried[t] == ref;
            if (seen) continue;
            g_bot.act_ref = ref;
            g_bot.act_how = 5;
            g_bot.act_t = 0.f;
            g_bot.act_item = 0;
            memcpy(g_bot.act_pos, p, 12);
            if (g_bot.ntried < 64) g_bot.tried[g_bot.ntried++] = ref;
            OSK_LOGI("replay bot: %s: goes to hunt %08x %s", osk_quest_edid(qs, q), (unsigned)ref, osk_quest_ref_name(qs, ref));
            return ref;
        }
    }
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    u32 n = qs->qrows[qi].stages.count, ahead = 0;
    for (s32 k = osk_quest_is_running(qs, q) ? 0 : -1; k < (s32)n; k++) {
        if (k >= 0 && (sg[k].index <= (u32)(st > 0 ? st : 0) || osk_quest_stage_done(qs, q, sg[k].index))) continue;
        /* T-QUEST5: setters in another space only for the next few stages. Since doors route over several hops the
         * bot really travels to a far stage's setter (MQ105 at stage 30 went to Ustengrav for stage 180 and back, 710k
         * units, frame cap). Past those, a setter where the bot is, when the next stages gave none (MS04 walks into stage
         * 190's trigger at 100); not before them (MQ203 walked to a later activator instead of travelling for 180) */
        int far_ok = ++ahead <= 3;
        const u32 stage = k < 0 ? OSK_SETTER_START : sg[k].index;
        const OskStageSetter *set[64];
        u32 ns = osk_setters_find(q, stage, set, 64);
        u32 best = 0, best_how = 0, loot = 0;
        f32 best_d = 0.f;
        for (u32 j = 0; j < ns; j++) {
            const char *cause = osk_setter_cause(set[j]);
            u32 how = !strcmp(cause, "trigger") ? 1 : !strcmp(cause, "activate") || !strcmp(cause, "script function") ? 2 :
                      !strcmp(cause, "item") ? 3 : !strcmp(cause, "location") ? 4 : !strcmp(cause, "death") ? 5 : 0;
            if (!how && !strcmp(cause, "animation") && set[j]->form_kind == OSK_SCR_BK_REFR) how = 2; /* T-QUEST8: used, it waits for its animation (DA07) */
            if (!how && !strcmp(osk_setters_name(set[j]->func), "ondestructionstagechanged") && set[j]->form_kind != OSK_SCR_BK_OTHER)
                how = 8; /* something to break (Arvel's web, MS13 35): hit it */
            if (!how) continue;
            if (how == 3 && set[j]->form_kind == OSK_SCR_BK_OTHER && far_ok) {
                /* T-QUEST6: an OnEquipped / OnRead script on an item the player carries (MQ206 20: read the Elder
                 * Scroll at the Time-Wound): use it from the inventory, where the quest's objective put the bot */
                const char *fn = osk_setters_name(set[j]->func);
                int tried = 0;
                for (u32 t = 0; t < g_bot.ntried && !tried; t++) tried = g_bot.tried[t] == set[j]->form;
                if (!tried && (!strcmp(fn, "onequipped") || !strcmp(fn, "onread"))) {
                    u32 used = osk_quest_item_equipped(qs, OSK_PLAYER_REF, set[j]->form, 0);
                    if (used) {
                        if (g_bot.ntried < 64) g_bot.tried[g_bot.ntried++] = set[j]->form;
                        g_bot.acts++;
                        OSK_LOGI("replay bot: %s stage %u is set by %s on %08x %s: uses it from the inventory", osk_quest_edid(qs, q),
                                 (unsigned)stage, fn, (unsigned)used, osk_quest_ref_name(qs, used));
                        return used;
                    }
                }
                /* T-QUEST8: an item script (OnContainerChanged) on an item someone carries by base form (the Glenmoril
                 * witches' heads): kill the carrier if it fights, loot it */
                if (!strcmp(fn, "oncontainerchanged") && !tried && !g_bot.act_item) {
                    f32 hp[3];
                    u32 holder = bot_find_holder(qs, q, set[j]->form, hp);
                    const u32 lies = holder ? 0 : bot_nearest_of(qs, set[j]->form); /* or it lies somewhere (the plans in Mercer's house, TG07) */
                    if (holder && !best) { best = holder; best_how = 6; loot = set[j]->form; memcpy(g_bot.act_pos, hp, 12); }
                    else if (lies && !best) {
                        u32 hw = 0, hc = 0;
                        if (osk_quest_ref_position(qs, lies, g_bot.act_pos, &hw, &hc)) best = lies, best_how = 3;
                    }
                }
                continue;
            }
            u32 ref = 0;
            if (set[j]->form_kind == OSK_SCR_BK_QUST && set[j]->alias) ref = osk_quest_alias_ref(qs, set[j]->form, set[j]->alias - 1);
            else if (set[j]->form_kind == OSK_SCR_BK_REFR || set[j]->form_kind == OSK_SCR_BK_ACHR) ref = set[j]->form;
            else if ((set[j]->form_kind == OSK_SCR_BK_OTHER || set[j]->form_kind == OSK_SCR_BK_ACTI) && how <= 2) ref = bot_nearest_of(qs, set[j]->form); /* T-QUEST8: the script is on the base form (TG04's way out of the warehouse) */
            else if (set[j]->form_kind == OSK_SCR_BK_NPC_ && how == 5) ref = bot_nearest_of(qs, set[j]->form); /* OnDeath on the base (Grelod, DB01) */
            if (getenv("OSK_STALL_DEBUG"))
                OSK_LOGI("STALL pick %s %d: %s ref %08x disabled %d act_ref %08x", osk_quest_edid(qs, q), (int)stage, cause, (unsigned)ref,
                         ref ? osk_quest_ref_disabled(qs, ref) : 0, (unsigned)g_bot.act_ref);
            u32 cont = ref ? osk_q_ref_container(qs, ref) : 0; /* T-QUEST4: an item in a chest / on a body: loot it */
            /* T-QUEST8: the item is the player's already, its script waits for it to get to somebody (Madesi's ring in
             * Brand-Shei's pocket, TG00): the actor the script names */
            if (how == 3 && cont == OSK_PLAYER_REF && far_ok && set[j]->form_kind == OSK_SCR_BK_QUST && set[j]->alias &&
                (!strcmp(osk_setters_name(set[j]->func), "onequipped") || !strcmp(osk_setters_name(set[j]->func), "onread"))) {
                /* worn / read (the Nightingale armour, TG08A) */
                int tried = 0;
                for (u32 t = 0; t < g_bot.ntried && !tried; t++) tried = g_bot.tried[t] == ref;
                if (!tried && osk_quest_item_equipped(qs, OSK_PLAYER_REF, osk_q_ref_base(qs, ref), ref)) {
                    if (g_bot.ntried < 64) g_bot.tried[g_bot.ntried++] = ref;
                    g_bot.acts++;
                    OSK_LOGI("replay bot: %s stage %u: equips %08x %s", osk_quest_edid(qs, q), (unsigned)stage, (unsigned)ref, osk_quest_ref_name(qs, ref));
                    return ref;
                }
            } else if (how == 3 && cont == OSK_PLAYER_REF && far_ok && set[j]->form_kind == OSK_SCR_BK_QUST && set[j]->alias) {
                const u32 who = bot_script_actor(qs, set[j]->form, set[j]->alias, 0);
                int tried = 0;
                for (u32 t = 0; t < g_bot.ntried && !tried; t++) tried = g_bot.tried[t] == (ref ^ who);
                f32 hp[3];
                u32 hw = 0, hc = 0;
                if (who && !tried && !osk_q_ref_dead(qs, who) && osk_quest_ref_position(qs, who, hp, &hw, &hc) && !best)
                    best = who, best_how = 7, loot = ref, memcpy(g_bot.act_pos, hp, 12);
            }
            if (!ref || ref == 0x14 || cont == OSK_PLAYER_REF || (!cont && osk_quest_ref_disabled(qs, ref)) ||
                (cont && !bot_can_loot(qs, cont) && !bot_can_kill_for(qs, cont, q)))
                continue;
            if (how == 5) { /* T-QUEST8: someone has to die: a hostile actor, or the one the objective points at */
                if (cont || !far_ok || k < 0 || (ahead > 1 && !bot_hired(qs, q)) || osk_q_ref_dead(qs, ref) || !bot_is_actor(qs, ref) ||
                    !(osk_quest_actor_hostile(qs, ref) || bot_objective_target(qs, q, ref)))
                    continue;
            }
            if (how == 2 && set[j]->form_kind == OSK_SCR_BK_ACHR) continue; /* an actor's script function: not a use */
            if (how == 2 && replay_is_item(osk_q_ref_base(qs, ref))) how = 3; /* an item's script (alias TriggerType): take it */
            int seen = 0;
            for (u32 t = 0; t < g_bot.ntried && !seen; t++) seen = g_bot.tried[t] == ref;
            f32 p[3];
            u32 w = 0, c = 0;
            if (seen || !osk_quest_ref_position(qs, ref, p, &w, &c)) continue;
            f32 d = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) ? bot_d2(p, g_bot.pos) : 1e9f;
            if ((!far_ok && (d >= 1e9f || best)) || (k < 0 && d >= 1e9f)) continue; /* past the window: only when the window gave nothing */
            if (!best || d < best_d) { best = ref; best_how = how; best_d = d; memcpy(g_bot.act_pos, p, 12); }
        }
        if (best) {
            g_bot.act_ref = best;
            g_bot.act_how = best_how;
            g_bot.act_t = 0.f;
            g_bot.act_item = best_how >= 6 ? loot : 0;
            if (g_bot.ntried < 64) g_bot.tried[g_bot.ntried++] = best_how == 6 ? loot : best_how == 7 ? (loot ^ best) : best;
            g_bot.acts++;
            OSK_LOGI("replay bot: %s stage %u is set by a script on %08x %s: going to %s it", osk_quest_edid(qs, q),
                     (unsigned)stage, (unsigned)best, osk_quest_ref_name(qs, best),
                     best_how == 1 ? "walk into" : best_how == 2 ? "activate" : best_how == 3 ? "take" : best_how == 5 ? "kill" : best_how == 6 ? "loot" : best_how == 7 ? "give it to" : "visit");
            return best;
        }
    }
    /* T-QUEST8: furniture the quest names (the chair Kodlak wants the player to sit in): use it where the bot is */
    const OskRecQuestAlias *qa = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, qs->qrows[qi].aliases, 16);
    for (u32 i = 0; osk_quest_is_running(qs, q) && i < qs->qrows[qi].aliases.count; i++) {
        const u32 ref = qs->alias_fill[qs->qrows[qi].aliases.first + i];
        f32 p[3];
        u32 w = 0, c = 0, seen = 0;
        if (!ref || !a_kind_ref(qa[i].kind) || !osk_quest_is_furniture(qs, ref)) continue;
        for (u32 t = 0; t < g_bot.ntried && !seen; t++) seen = g_bot.tried[t] == ref;
        if (seen || osk_quest_ref_disabled(qs, ref) || !osk_quest_ref_position(qs, ref, p, &w, &c) || !bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c)) continue;
        g_bot.act_ref = ref;
        g_bot.act_how = 2;
        g_bot.act_t = 0.f;
        g_bot.act_item = 0;
        memcpy(g_bot.act_pos, p, 12);
        if (g_bot.ntried < 64) g_bot.tried[g_bot.ntried++] = ref;
        OSK_LOGI("replay bot: %s names furniture %08x: going to use it", osk_quest_edid(qs, q), (unsigned)ref);
        return ref;
    }
    return 0;
}

/* T-QUEST8: the same for the quests the target's fragments drive (a dungeon's own quest: DA05's grotto enables Sinding) */
static int bot_related_pick(OskQuestSys *qs, u32 q) {
    for (u32 r = 0; r < qs->nquest; r++) {
        const u32 rq = qs->qkeys[r];
        if (rq == q || !osk_quest_is_running(qs, rq)) continue;
        const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[r].stages, 4);
        int rel = 0;
        for (u32 k = 0; k < qs->qrows[r].stages.count && !rel; k++) {
            const OskStageSetter *set[64];
            const u32 ns = osk_setters_find(rq, sg[k].index, set, 64);
            for (u32 j = 0; j < ns && j < 64 && !rel; j++) rel = set[j]->form == q && set[j]->form_kind == OSK_SCR_BK_QUST && !strcmp(osk_setter_cause(set[j]), "stage");
        }
        if (rel && replay_interact_pick(qs, rq, osk_quest_get_stage(qs, rq))) return 1;
    }
    return 0;
}
/* T-QUEST8: the form (a reference or its base) has a script with a property that names quest `q` */
static int bot_names_quest(OskQuestSys *qs, u32 form, u32 q) {
    const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, form);
    if (!bf) return 0;
    const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off);
    for (u32 k = 0; k < bf->attach_count; k++) {
        const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
        for (u32 j = 0; j < at[k].prop_count; j++) if (pr[j].value.type == OSK_SCR_T_OBJECT && pr[j].value.v.u == q) return 1;
    }
    return 0;
}
/* T-QUEST8: stalled with nothing else to do: look around like a player in a dungeon. What belongs to the quest (scripts
 * that name it) where the bot is, then behind the doors of this place: step into the trigger, pull the lever, kill the
 * hostile one; then the levers here that work something (activate parents), and who is hostile here. One thing a call,
 * each once a stage. */
static int bot_explore(OskQuestSys *qs, u32 q) {
    if (getenv("OSK_STALL_DEBUG"))
        OSK_LOGI("STALL explore %s: %u seen, act_ref %08x, bot at (%.0f %.0f) w %08x c %08x", osk_quest_edid(qs, q), (unsigned)g_bot.nseen,
                 (unsigned)g_bot.act_ref, (double)g_bot.pos[0], (double)g_bot.pos[1], (unsigned)g_bot.world, (unsigned)g_bot.cell);
    if (!qs->t.refl || !qs->bind || g_bot.nseen >= 128 || g_bot.act_ref) return 0;
    const int qi = osk_q_index(qs, q);
    const OskRecQust *qr = qi >= 0 ? &qs->qrows[qi] : NULL;
    u32 als[128], nal = 0;
    {
        const OskRecQuestAlias *qa = qr ? (const OskRecQuestAlias *)osk_q_list(qs->t.qust, qr->aliases, 16) : NULL;
        const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, q);
        const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
        for (u32 k = 0; qa && k < qr->aliases.count && nal < 128; k++) {
            const u32 f = qa[k].kind == OSK_QALIAS_REF ? qs->alias_fill[qr->aliases.first + k] : 0;
            if (!f || f == OSK_PLAYER_REF) continue;
            int scripted = bot_is_actor(qs, f);
            for (u32 j = 0; at && j < bf->attach_count && !scripted; j++) scripted = at[j].alias == qa[k].id + 1;
            if (scripted) als[nal++] = f;
        }
    }
    u32 cells[24], nc = 0;
    if (g_bot.cell && qs->t.door) {
        const OskRecTableHeader *dh = (const OskRecTableHeader *)qs->t.door;
        const OskRecDoor *dr = (const OskRecDoor *)((const u8 *)qs->t.door + dh->rows_offset);
        for (u32 i = 0; i < dh->count && nc < 24; i++)
            if (dr[i].cell == g_bot.cell && dr[i].dest_cell && dr[i].dest_cell != g_bot.cell) cells[nc++] = dr[i].dest_cell;
    }
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    u32 best = 0, how = 0, give = 0;
    f32 bs = 0.f, bp[3] = {0, 0, 0};
    for (u32 i = 0; i < h->count; i++) {
        const u32 ref = keys[i];
        const int actor = (rows[i].flags & OSK_REFL_ACTOR) != 0;
        /* of the quest's own aliases: an actor (the anomalies in Winterhold, MG05), a thing with a script (the gate of the
         * Hall of the Elements, MG08) */
        int al = 0;
        for (u32 k = 0; k < nal && !al; k++) al = als[k] == ref;
        const int ours = al || bot_names_quest(qs, ref, q) || bot_names_quest(qs, rows[i].base, q);
        u32 hw = osk_q_trig_row(qs, ref) >= 0 ? 1 : 2;
        const int lever = !ours && !actor && g_bot.cell && qs->t.xapr && osk_rec_find(qs->t.xapr, ref);
        if (!ours && !lever && !(actor && g_bot.cell && rows[i].cell == g_bot.cell)) continue;
        f32 p[3];
        u32 w = 0, c = 0, seen = 0;
        if (!osk_quest_ref_position(qs, ref, p, &w, &c) || osk_quest_ref_disabled(qs, ref)) continue;
        const int here = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c);
        int next = 0;
        for (u32 k = 0; k < nc && !here && ours; k++) next |= c && cells[k] == c;
        next |= !here && al && actor; /* the quest's own enemies: wherever they are */
        const f32 d = here ? bot_d2(p, g_bot.pos) : 0.f;
        if ((!here && !next) || (!g_bot.cell && d > (al ? 20000.f : 6000.f)) || (!ours && d > 16000.f)) continue;
        for (u32 k = 0; k < g_bot.nseen && !seen; k++) seen = g_bot.seen_refs[k] == ref;
        if (seen) continue;
        if (actor) {
            if (osk_q_ref_dead(qs, ref) || !osk_quest_actor_hostile(qs, ref) || bot_spares(qs, ref) || (al && !bot_hired(qs, q))) continue;
            hw = 5;
        } else if (hw == 2 && replay_is_item(rows[i].base)) hw = 3;
        else if (hw == 2 && qs->t.dest && osk_rec_find(qs->t.dest, rows[i].base)) hw = 8;
        const f32 s = d + (next ? 90000.f : 0.f) + (ours ? 0.f : lever ? 20000.f : 40000.f);
        if (best && s >= bs) continue;
        best = ref, how = hw, bs = s;
        memcpy(bp, p, 12);
    }
    if (!best && g_bot.cell && qs->t.door) { /* nothing here: out of the place by each of its doors (Mercer leaves when nobody looks, TG05) */
        const OskRecTableHeader *dh = (const OskRecTableHeader *)qs->t.door;
        const u32 *dk = (const u32 *)((const u8 *)qs->t.door + dh->keys_offset);
        const OskRecDoor *dr = (const OskRecDoor *)((const u8 *)qs->t.door + dh->rows_offset);
        for (u32 i = 0; i < dh->count; i++) {
            if (dr[i].cell != g_bot.cell || (dr[i].flags & 0x100u) || osk_quest_ref_disabled(qs, dk[i])) continue;
            u32 seen = 0;
            for (u32 k = 0; k < g_bot.nseen && !seen; k++) seen = g_bot.seen_refs[k] == dk[i];
            const f32 d = bot_d2(dr[i].pos, g_bot.pos);
            if (seen || (best && d >= bs)) continue;
            best = dk[i], how = 9, bs = d;
            memcpy(bp, dr[i].pos, 12);
        }
        bs = 200000.f;
    }
    for (u32 k = 0; qr && k < qr->aliases.count; k++) { /* the quest's things in a chest or on a body (a safe's contents, TG02) */
        const u32 ref = qs->alias_fill[qr->aliases.first + k];
        const u32 cont = ref && ref != OSK_PLAYER_REF ? osk_q_ref_container(qs, ref) : 0;
        u32 w = 0, c = 0, seen = 0;
        f32 p[3];
        if (cont == OSK_PLAYER_REF && !best && replay_is_item(osk_q_ref_base(qs, ref))) {
            /* the player's already: into the chest (the hands) its script names (the Balmora Blue, TGTQ02) */
            const u32 who = bot_script_actor(qs, q, ((const OskRecQuestAlias *)osk_q_list(qs->t.qust, qr->aliases, 16))[k].id + 1, 1);
            for (u32 j = 0; j < g_bot.nseen && !seen; j++) seen = g_bot.seen_refs[j] == (ref ^ who);
            if (who && !seen && osk_quest_ref_position(qs, who, p, &w, &c) && !osk_quest_ref_disabled(qs, who) && !osk_q_ref_dead(qs, who)) {
                give = ref, best = who, how = 7, bs = 0.f;
                memcpy(bp, p, 12);
            }
            continue;
        }
        if (!cont || cont == OSK_PLAYER_REF || !replay_is_item(osk_q_ref_base(qs, ref)) || !bot_can_loot(qs, cont) || !osk_quest_ref_position(qs, cont, p, &w, &c)) continue;
        for (u32 j = 0; j < g_bot.nseen && !seen; j++) seen = g_bot.seen_refs[j] == ref;
        if (seen) continue;
        const f32 s = bot_same(g_bot.world, g_bot.cell, c ? 0 : w, c) ? bot_d2(p, g_bot.pos) : 100000.f;
        if (best && s >= bs) continue;
        best = ref, how = 3, bs = s;
        memcpy(bp, p, 12);
    }
    if (!best) return 0;
    g_bot.seen_refs[g_bot.nseen++] = give ? give ^ best : best;
    g_bot.act_ref = best;
    g_bot.act_how = how;
    g_bot.act_t = 0.f;
    g_bot.act_item = give;
    memcpy(g_bot.act_pos, bp, 12);
    OSK_LOGI("replay bot: looks around (%s): %s %08x %s", osk_quest_edid(qs, q), how == 1 ? "walks into" : how == 2 ? "activates" : how == 3 ? "takes" : how == 8 ? "breaks" : how == 9 ? "leaves by" : how == 7 ? "puts something into" : "kills",
             (unsigned)best, osk_quest_ref_name(qs, best));
    return 1;
}
/* T-QUEST7 (bot only): the Tower of Mzark (MQ205 / DA04). A player puts the lexicon on its stand and presses the buttons
 * on the platform until the rings line up, then takes the Elder Scroll. The bot cannot see the rings: it reads their
 * positions from the scripts and presses the same four buttons. One press per stall. Returns 1 when it did something. */
static int replay_var_int(OskQuestSys *qs, u32 form, const char *name) {
    OskScriptValue v;
    u32 id = osk_script_name(osk_quest_vm(qs), name);
    return id != OSK_SCR_NONE && osk_script_form_get_var(osk_quest_vm(qs), form, 0, id, &v) == OSK_OK ? v.v.i : -1;
}
static int replay_mzark(OskQuestSys *qs) {
    enum { DA04 = 0x2D512, CELL = 0x2D4E3, ARM = 0xA0332, HUB = 0xA0334, B_ROTATE = 0x1BA5C, B_FORWARD = 0x1BA5D, B_OPEN = 0x1BA5E, SCROLL = 0x88268 };
    if (g_bot.cell != CELL || !osk_quest_is_running(qs, DA04) || g_bot.presses >= 40 || osk_q_item_count(qs, OSK_PLAYER_REF, 0x2D513) > 0) return 0;
    u32 ref = 0, stand = osk_quest_alias_ref(qs, DA04, 8), cube = osk_quest_alias_ref(qs, DA04, 9);
    int hub = replay_var_int(qs, HUB, "currentpos");
    if (!osk_quest_ref_disabled(qs, SCROLL)) ref = SCROLL;
    else if (!g_bot.presses && stand) ref = stand;
    else if (replay_var_int(qs, ARM, "::currentpos_var") != 5) ref = B_FORWARD;
    else if (hub != 3) ref = B_ROTATE;
    else ref = B_OPEN;
    int ok = bot_activate(qs, ref, 0x14);
    g_bot.presses++;
    g_bot.activations++;
    OSK_LOGI("replay bot: Tower of Mzark: uses %08x (%s; rings %d / %d, stand %08x cube %08x)", (unsigned)ref, ok ? "ok" : "blocked",
             replay_var_int(qs, ARM, "::currentpos_var"), hub, (unsigned)stand, (unsigned)cube);
    return 1;
}

/* T-QUEST8 (bot only): the Oculory of Mzulft (MG06). A player warms or cools the armillary with flames and frostbite until
 * the beams meet the domes, then turns each dome with its button until the light falls through. One act a stall. */
static int replay_oculory(OskQuestSys *qs) {
    enum { MG06 = 0x1F256, ARM = 0x94ABD, BUTTON1 = 0x9BC57, FLAMES = 0x12FCD, FROSTBITE = 0x2B96B };
    static const char *const ready[3] = {"::dome01ready_var", "::dome02ready_var", "::dome03ready_var"};
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_quest_is_running(qs, MG06) || osk_quest_get_stage(qs, MG06) != 50 || g_bot.presses >= 60) return 0;
    if (!osk_quest_ref_position(qs, ARM, p, &w, &c) || !c || c != g_bot.cell) return 0;
    const int pos = replay_var_int(qs, ARM, "::positionvar_var");
    g_bot.presses++;
    if (pos != 4 || replay_var_int(qs, MG06, "::beamsready_var") != 1) {
        const u32 sp = pos > 4 ? FLAMES : FROSTBITE;
        osk_quest_actor_cast(qs, OSK_PLAYER_REF, sp, ARM); /* the player steps up to it and aims */
        OSK_LOGI("replay bot: oculory: casts %s at the armillary (position %d)", sp == FLAMES ? "Flames" : "Frostbite", pos);
        return 1;
    }
    for (u32 k = 0; k < 3; k++) {
        if (replay_var_int(qs, MG06, ready[k]) == 1) continue;
        const int ok = bot_activate(qs, BUTTON1 + k, OSK_PLAYER_REF);
        g_bot.activations++;
        OSK_LOGI("replay bot: oculory: presses button %u (%s)", (unsigned)k + 1, ok ? "ok" : "blocked");
        return 1;
    }
    return 0;
}

/* T-QUEST7: the first stage above `st` not done yet, when all its setters are dialogue lines; else -1 */
static s32 replay_dialogue_only_stage(OskQuestSys *qs, u32 q, s32 st) {
    int qi = osk_q_index(qs, q);
    const OskRecQuestStage *sg = qi >= 0 ? (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4) : NULL;
    for (u32 k = 0; sg && k < qs->qrows[qi].stages.count; k++) {
        if ((s32)sg[k].index <= st || osk_quest_stage_done(qs, q, sg[k].index)) continue;
        const OskStageSetter *set[16];
        u32 n = osk_setters_find(q, sg[k].index, set, 16);
        if (!n) continue;
        for (u32 i = 0; i < n; i++) if (set[i]->form_kind != OSK_SCR_BK_INFO) return -1;
        return (s32)sg[k].index;
    }
    return -1;
}
/* T-QUEST8: the running quest (not `q`) whose undone stage fragment is the setter `set`; 0 = none. *stage = that stage */
static u32 setter_quest(OskQuestSys *qs, u32 q, const OskStageSetter *set, u32 *stage) {
    if (set->form_kind != OSK_SCR_BK_QUST || set->form == q || !osk_quest_is_running(qs, set->form) ||
        strncmp(osk_setters_name(set->func), "fragment_", 9))
        return 0;
    const void *bind = osk_quest_bindings(qs);
    const OskScrBindForm *bf = osk_script_bindings_find(bind, set->form);
    const OskScrBindFrag *fg = bf ? (const OskScrBindFrag *)((const u8 *)bind + bf->frag_off) : NULL;
    s32 xs = osk_quest_get_stage(qs, set->form);
    for (u32 j = 0; bf && j < bf->frag_count; j++)
        if (fg[j].kind == OSK_SCR_FK_STAGE && !strcasecmp(osk_script_name_str(osk_quest_vm(qs), fg[j].func_name), osk_setters_name(set->func)) &&
            (s32)fg[j].index > xs && !osk_quest_stage_done(qs, set->form, fg[j].index)) {
            *stage = fg[j].index;
            return set->form;
        }
    return 0;
}
static u32 g_dep_skip[32], g_ndep_skip; /* quests worked on in vain for the current target */
static int dep_skipped(u32 form) {
    for (u32 i = 0; i < g_ndep_skip; i++) if (g_dep_skip[i] == form) return 1;
    return 0;
}
/* T-QUEST8: quest `q` does not run yet: a running quest whose stage fragment starts it */
static u32 replay_starter(OskQuestSys *qs, u32 q, u32 *dep_stage) {
    const OskStageSetter *set[64];
    u32 n = osk_setters_find(q, OSK_SETTER_START, set, 64);
    for (u32 i = 0; i < n; i++) {
        u32 dep = dep_skipped(set[i]->form) ? 0 : setter_quest(qs, q, set[i], dep_stage);
        if (dep) return dep;
    }
    int qi = osk_q_index(qs, q);
    const OskRecQuestStage *sg = qi >= 0 ? (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4) : NULL;
    for (u32 k = 0; sg && k < qs->qrows[qi].stages.count; k++) {
        n = osk_setters_find(q, sg[k].index, set, 64);
        for (u32 i = 0; i < n; i++) {
            u32 dep = dep_skipped(set[i]->form) ? 0 : setter_quest(qs, q, set[i], dep_stage);
            if (dep) return dep;
        }
    }
    return 0;
}
static u32 replay_dependency(OskQuestSys *qs, u32 q, s32 st, u32 *dep_stage, u32 *for_stage) {
    int qi = osk_q_index(qs, q);
    if (qi < 0) return 0;
    if (!osk_quest_is_running(qs, q)) { *for_stage = 0; return replay_starter(qs, q, dep_stage); }
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[qi].stages, 4);
    for (u32 k = 0; k < qs->qrows[qi].stages.count; k++) {
        if ((s32)sg[k].index <= st || osk_quest_stage_done(qs, q, sg[k].index)) continue;
        const OskStageSetter *set[32];
        u32 n = osk_setters_find(q, sg[k].index, set, 32);
        if (!n) continue; /* dead stage */
        u32 dep = 0, ds = 0, other = 0, stopped[8], nstopped = 0;
        for (u32 i = 0; i < n; i++) {
            /* T-QUEST7 (bot only): a stage that a topic or an event script sets too is still a dependency when another
             * running quest's fragment sets it (MQ301 40: the council of MQ302, or a topic whose conditions fail) */
            if (set[i]->form_kind != OSK_SCR_BK_QUST || strncmp(osk_setters_name(set[i]->func), "fragment_", 9)) {
                if (strcmp(osk_setter_cause(set[i]), "script function")) other = 1; /* T-QUEST8: its callers are listed too */
                continue;
            }
            if (!dep && !dep_skipped(set[i]->form)) dep = setter_quest(qs, q, set[i], &ds);
            if (set[i]->form != q && !osk_quest_is_running(qs, set[i]->form) && !osk_q_quest_ran(qs, set[i]->form) && nstopped < 8) stopped[nstopped++] = set[i]->form;
        }
        if (dep) { *dep_stage = ds; *for_stage = sg[k].index; return dep; }
        if (other) return 0;
        /* T-QUEST8: the quest that sets it has not started yet: the quest that starts that one (the Companions' jobs
         * between two story quests) */
        for (u32 i = 0; i < nstopped; i++)
            if ((dep = replay_starter(qs, stopped[i], dep_stage)) != 0 && dep != q) { *for_stage = sg[k].index; return dep; }
        /* only setters that cannot run any more, or later stages of q itself: look at the next stage */
    }
    return 0;
}

/* --then: one line per finished quest of the chain (same counting as the final report) */
/* T-QUEST5: an objective of the quest is displayed and neither completed nor failed */
static int quest_open_objective(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    if (qi < 0) return 0;
    const OskRecQust *q = &qs->qrows[qi];
    for (u32 i = 0; i < q->objectives.count; i++) {
        u8 st = qs->obj_state[q->objectives.first + i];
        if ((st & OSK_QOBJ_DISPLAYED) && !(st & (OSK_QOBJ_COMPLETED | OSK_QOBJ_FAILED))) return 1;
    }
    return 0;
}
/* T-QUEST8: another quest to get on with while `tq` (at stage `st`) has no way on: one of the chain's, or one `tq` moved,
 * that runs with an open objective. Each (tq stage, quest stage) once. */
static u32 replay_side_quest(OskQuestSys *qs, u32 tq, s32 st, const u32 *chain, u32 n, u32 *keys, u32 *nkeys) {
    for (u32 i = 0; i < n + g_log.nrelated; i++) {
        const u32 q = i < n ? chain[i] : g_log.related[i - n];
        if (!q || q == tq || !osk_quest_is_running(qs, q) || !quest_open_objective(qs, q)) continue;
        const u32 key = (q * 2654435761u) ^ (tq * 40503u) ^ ((u32)(st + 1) << 20) ^ ((u32)frontier_stage(qs, q) << 8);
        u32 tried = *nkeys >= 128;
        for (u32 k = 0; k < *nkeys && !tried; k++) tried = keys[k] == key;
        if (tried) continue;
        keys[(*nkeys)++] = key;
        return q;
    }
    return 0;
}
/* T-QUEST8: the quest had objectives and all shown are done (CW00A at 20 never gets a "complete quest" stage: the next one runs) */
static int quest_objectives_done(const OskQuestSys *qs, u32 quest) {
    int qi = osk_q_index(qs, quest);
    const OskRecQust *q = qi >= 0 ? &qs->qrows[qi] : NULL;
    u32 done = 0;
    for (u32 i = 0; q && i < q->objectives.count; i++) done += (qs->obj_state[q->objectives.first + i] & OSK_QOBJ_COMPLETED) != 0;
    return done && !quest_open_objective(qs, quest);
}
/* ... or in a quest the target drives (its fragments set the other's stages: MQ105 -> MQ105Ustengrav, the horn) */
static int related_open_objective(const OskQuestSys *qs, u32 next) {
    for (u32 i = 0; i < g_log.nrelated; i++)
        if (g_log.related[i] != next && osk_quest_is_running(qs, g_log.related[i]) && quest_open_objective(qs, g_log.related[i])) return 1;
    return 0;
}
static void log_segment(OskQuestSys *qs, u32 quest, u32 frame, int completed) {
    u32 nat = 0, strict = 0, dlg = 0, forced = 0;
    int clean = 1;
    char line[2048];
    u32 o = 0;
    for (u32 i = 0; i < g_log.n; i++) {
        if (g_log.forced[i] == 1 || g_log.forced[i] == 3 || g_log.timeouts[i] > 0) clean = 0;
        nat += g_log.forced[i] == 0;
        strict += clean && g_log.forced[i] == 0;
        dlg += g_log.forced[i] == 2;
        forced += g_log.forced[i] == 1 || g_log.forced[i] == 3;
        if (o + 16 < sizeof line)
            o += (u32)snprintf(line + o, sizeof line - o, " %u%s", g_log.stage[i], stage_mark(g_log.forced[i]));
    }
    line[o] = 0;
    OSK_LOGI("HOST chain %08x %s: natural %u (strict %u), during simulated topic choice %u, forced %u, final %d completed %d, "
             "ended at frame %u (%.1f s game) | order:%s",
             (unsigned)quest, osk_quest_edid(qs, quest), nat, strict, dlg, forced, osk_quest_get_stage(qs, quest),
             completed, (unsigned)frame, (double)frame / 60.0, line);
}

int osk_replay_run(const OskReplayConfig *rc, OskReplayResult *res) {
    memset(res, 0, sizeof *res);
    OskQuestAppConfig ac;
    osk_quest_app_default_config(&ac);
    ac.data_root = rc->data_root;
    ac.start_game_quests = rc->start_game_quests;
    ac.assume_loaded = !rc->bot || getenv("OSK_REPLAY_ASSUME_LOADED"); /* T-QUEST8: the bot walks: cells load as in the app */
    ac.vm_mem_kb = rc->vm_mem_kb;
    ac.instant_scenes = rc->instant_scenes;
    ac.scene_phase_timeout = rc->scene_phase_timeout;
#ifndef __vita__
    if (!rc->budget_us) setenv("OSK_SCRIPT_SEED", "1", 0); /* Utility.Random*: the same every run */
#endif
    u64 t_init = osk_time_us();
    if (osk_quest_init(&ac) != OSK_OK) { OSK_LOGE("replay: quest init failed (data root '%s')", rc->data_root); return -1; }
    res->init_ms = (f32)(osk_time_us() - t_init) / 1000.f;
    OskQuestSys *qs = osk_quest_app_sys();
    OskScriptVM *vm = osk_quest_app_vm();
    if (!rc->budget_us) osk_quest_sys_set_repeatable(qs, 1);
    u32 tq = rc->quest; /* the quest being measured (--then switches to the next one when it ends) */
    u32 then_q[OSK_REPLAY_MAX_THEN];
    for (u32 i = 0; i < OSK_REPLAY_MAX_THEN; i++) then_q[i] = rc->then_edid[i] ? osk_replay_find_quest(qs, rc->then_edid[i]) : rc->then[i];
    if (rc->quest_edid) {
        tq = osk_replay_find_quest(qs, rc->quest_edid);
        if (!tq) { OSK_LOGE("replay: no quest with editor id %s", rc->quest_edid); osk_quest_shutdown(); return -1; }
    }
    u32 then_i = 0;
    int qi = osk_q_index(qs, tq);
    if (qi < 0) { OSK_LOGE("replay: quest %08x not in QUST", (unsigned)tq); osk_quest_shutdown(); return -1; }
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    u32 nst = q->stages.count;
    (void)q;
    OskScriptStats s0;
    osk_script_stats(vm, &s0);
    memset(&g_log, 0, sizeof g_log);
    g_log.quest = tq;
    g_log.qs = qs;
    g_log.target_frame = ~0u;
    memset(g_side, 0, sizeof g_side);
    for (u32 i = 0; i < rc->nthen && i < OSK_REPLAY_MAX_THEN; i++) g_side[i].quest = then_q[i];
    /* T-QUEST2: the stage setter index (HOST tool, init only) for the quest-dependency hand-off */
#ifdef __vita__
    int have_setters = 0;
#else
    int have_setters = rc->bot && osk_setters_build(qs, rc->data_root) == 0;
#endif
    OskQuestHooks hk;
    memset(&hk, 0, sizeof hk);
    hk.stage = on_stage;
    g_bot_on = rc->bot;
    g_walk_all = rc->walk_speakers;
    memset(&g_door_pick, 0, sizeof g_door_pick);
    if (rc->bot) hk.player_moved = bot_moved;
    osk_quest_sys_set_hooks(qs, &hk);
    replay_actor_tables(rc->data_root);
#ifdef __vita__
    g_navpath = 0; /* T-QUEST2 HOST tools: the whole-data navmesh graph and the setter index are not built on the device */
#else
    g_navpath = rc->bot && !getenv("OSK_REPLAY_NO_NAVPATH") && osk_navpath_init(rc->data_root) == 0;
#endif
    if (rc->bot && !g_ssc) replay_locations_load(rc->data_root);
    replay_world_fns(qs);
    OskDialogueConfig dc;
    osk_dialogue_default_config(&dc);
    dc.use_audio = 0;
    dc.actor_traits_npc = replay_traits_npc;
    osk_dialogue_init(qs, &dc);
    g_npicked = 0;
    /* frame 0: start-game quests already queued their OnInit; start the target. T-QUEST3: a quest a story-manager
     * Change Location node starts is started by the player arriving there (OSK_REPLAY_DIRECT_START=1: as before) */
    int sm_started = 0;
    if (rc->bot && !rc->start_ref && !getenv("OSK_REPLAY_DIRECT_START")) {
        bot_init(qs, tq, rc->start_ref);
        sm_started = replay_sm_start(qs, tq);
    }
    if (!sm_started) osk_quest_start(qs, tq);
    OSK_LOGI("replay: %s started %s", osk_quest_edid(qs, tq), sm_started ? "by the story manager (CLOC)" : "by the replay");
    for (const char *ps = getenv("OSK_REPLAY_PRESET"); ps && *ps;) { /* debug: "<stage>[,...]" set on the target after its start */
        char *e = NULL;
        u32 stg = (u32)strtoul(ps, &e, 10);
        if (e == ps) break;
        OSK_LOGI("replay: preset %s stage %u", osk_quest_edid(qs, tq), (unsigned)stg);
        osk_quest_set_stage(qs, tq, (u16)stg);
        ps = *e == ',' ? e + 1 : e;
    }
    const f32 dt = 1.f / 60.f;
    f32 pos[3] = {0, 0, 0};
    if (rc->bot && !sm_started) bot_init(qs, tq, rc->start_ref);
    s32 last_stage = -1, last_wstage = -1;
    u32 still = 0, next_forced = 0, walk_frames = 0, travel_frames = 0;
    int talk_r = 0;
    u32 hops_seen = 0;
    s32 act_stage = -2;
    u32 acts_seen = 0, act_frame = 0, act_n = 0, act_wait = 0; /* T-QUEST7 (bot only): a player waits for what they activated to finish moving */
    int react = 0;                    /* T-QUEST7 (bot only): the objective's ref was activated a second time */
    u32 wq = tq; /* T-QUEST2: the quest the simulated player works on (tq, or the quest tq waits on) */
    /* T-QUEST7 (bot only): what the waited-on quest itself waits on (MQ204 on MQ205 on DA04, the Elder Scroll) */
    u32 scene_frames = 0, seen[64], nseen = 0;
    s32 seen_wst = -1;
    u32 side_key[128], nside_key = 0, side_q = 0, side_next = 0; /* T-QUEST8: side work (below) */
    u32 dep_q[3], ndep = 0;
    s32 dep_at[3];
    f32 waited_h = 0.f; /* T-QUEST2: game hours waited since the last stage change (a polling timer is no reason to wait on) */
    int sim_talk = 0, talk_tail = 0;
    u32 dep = 0, dep_stage = 0, for_stage = 0;
    s32 alt = -1;
    u32 *frame_us = (u32 *)malloc(sizeof(u32) * rc->max_frames);
    u64 busy_us = 0, instr = 0, active_us = 0;
    u32 active_frames = 0;
    u32 f = 0;
    int prestart = 0; /* T-QUEST8: the chain's next quest is not running yet: the player does what starts it */
    u32 prestart_f = 0, prestart_idle = 0;
    g_ndep_skip = 0;
    int seg_end = 0; /* T-QUEST5: the chain moves on although the quest still runs */
    int next_ran = rc->nthen && osk_quest_is_running(qs, then_q[0]); /* W4B: ... not started by this one (jobs on offer) */
    for (; f < rc->max_frames; f++) {
        g_log.frame = f + 1;
        u64 t0 = osk_time_us();
        OskScriptStats a, b;
        osk_script_stats(vm, &a);
        if (rc->bot) {
            g_bot.moved = 0;
            bot_step(qs, wq, dt);
            bot_ride(qs);
            memcpy(pos, g_bot.pos, 12);
            osk_quest_set_player_space(g_bot.world, g_bot.cell);
            /* T-QUEST2: location changes as the app reports them (every 10 frames): OnLocationChange + CLOC */
            if ((f % 10u) == 0 && g_ssc_n) {
                u32 loc = replay_location(g_bot.pos, g_bot.world, g_bot.cell);
                if (loc != g_bot.loc) {
                    u32 old = g_bot.loc;
                    g_bot.loc = loc;
                    osk_quest_player_changed_location(qs, old, loc);
                }
            }
        }
        t0 = osk_time_us(); /* quest CPU only: the bot (and its navmesh searches) is the HOST tool */
        g_hook_us = 0;
        osk_quest_update(dt, pos, rc->budget_us ? rc->budget_us : 1000000000u);
        {
            static u32 watch = 0;
            static int wi = -1;
            if (wi < 0) { const char *w = getenv("OSK_REPLAY_WATCH"); watch = w ? (u32)strtoul(w, NULL, 16) : 0; wi = 0; }
            if (watch && (f % 300) == 0) {
                OskQuestAiDirective wd;
                f32 wp[3] = {0};
                u32 ww = 0, wc = 0;
                int tr = osk_quest_ai_directive(qs, watch, &wd);
                osk_quest_ref_position(qs, watch, wp, &ww, &wc);
                const OskRecRefLoc *wl = osk_q_refl(qs, watch);
                const OskRecLctn *lc = wl && qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, wl->location) : NULL;
                const OskRecRefLoc *mk = lc && lc->marker ? osk_q_refl(qs, lc->marker) : NULL;
                if (f == 0 && wl && qs->t.npc) { /* T-QUEST5: AI data + factions of the base */
                    const OskRecNpc *wn = (const OskRecNpc *)osk_rec_find(qs->t.npc, wl->base);
                    if (wn) OSK_LOGI("WATCH base npc template %08x flags %04x aggression %u", (unsigned)wn->template_form, (unsigned)wn->template_flags, wn->ai[0]);
                    wn = osk_q_npc_part(qs, wl->base, OSK_TPL_FACTIONS);
                    if (wn) {
                        const u32 *fe = osk_q_list(qs->t.npc, wn->factions, 2);
                        OSK_LOGI("WATCH aggression %.0f, %u factions (template-resolved)", (double)osk_q_av_get(qs, watch, 0), wn->factions.count);
                        for (u32 i = 0; i < wn->factions.count; i++) {
                            const OskRecFact *fr = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, fe[2 * i]) : NULL;
                            const u32 *e = fr ? osk_q_list(qs->t.fact, fr->relations, 3) : NULL;
                            for (u32 k = 0; fr && k < fr->relations.count; k++)
                                OSK_LOGI("WATCH   faction %08x rel %08x reaction %d player in it %d", fe[2 * i], e[3 * k], osk_q_faction_reaction(qs, fe[2 * i], e[3 * k]),
                                         osk_q_faction_rank(qs, OSK_PLAYER_REF, e[3 * k]) >= 0);
                        }
                    }
                }
                if (f == 0 && wl) OSK_LOGI("WATCH %08x base %08x flags %08x name '%s' dead %d hostile %d", (unsigned)watch, (unsigned)wl->base, (unsigned)wl->flags,
                                           osk_quest_ref_name(qs, watch), osk_q_ref_dead(qs, watch), osk_quest_actor_hostile(qs, watch));
                if (f == 0) OSK_LOGI("WATCH %08x editor location %08x (parent %08x) marker %08x at (%.0f %.0f %.0f) w %08x c %08x", (unsigned)watch,
                                     wl ? (unsigned)wl->location : 0u, lc ? (unsigned)lc->parent : 0u, lc ? (unsigned)lc->marker : 0u,
                                     mk ? (double)mk->pos[0] : 0., mk ? (double)mk->pos[1] : 0., mk ? (double)mk->pos[2] : 0.,
                                     mk ? (unsigned)mk->world : 0u, mk ? (unsigned)mk->cell : 0u);
                OSK_LOGI("WATCH %08x f %u tracked %d pkg %08x proc %u done %d at (%.0f %.0f %.0f) w %08x c %08x | bot (%.0f %.0f) dead %d disabled %d flags %08x hostile %d fights %08x",
                         (unsigned)watch, (unsigned)f, tr, tr ? (unsigned)wd.package : 0u, tr ? (unsigned)wd.proc : 0u,
                         tr ? wd.done : -1, (double)wp[0], (double)wp[1], (double)wp[2], (unsigned)ww, (unsigned)wc,
                         (double)g_bot.pos[0], (double)g_bot.pos[1], osk_q_ref_dead(qs, watch), osk_quest_ref_disabled(qs, watch),
                         osk_q_ref(qs, watch, 0) ? (unsigned)osk_q_ref(qs, watch, 0)->flags : 0u, osk_quest_actor_hostile(qs, watch), (unsigned)osk_quest_combat_target(qs, watch));
            }
        }
        if (osk_dialogue_active()) {
            OskDialogueInput none = {0, 0, 0, 0, 0};
            if (rc->bot && osk_dialogue_view()->speaker && osk_dialogue_view()->speaker != g_bot.lead) {
                g_bot.lead = osk_dialogue_view()->speaker;
                g_bot.lead_t = 0;
                g_bot.follows++;
            }
            osk_dialogue_update(dt, &none);
            if (getenv("OSK_STALL_DEBUG") && (f % 6000) == 0)
                OSK_LOGI("STALL dialogue: speaker %08x info %08x speaking %d choices %u line %.2f s", (unsigned)osk_dialogue_view()->speaker,
                         (unsigned)osk_dialogue_view()->info, osk_dialogue_view()->speaking, (unsigned)osk_dialogue_view()->nchoices, (double)osk_dialogue_view()->line_seconds);
            /* the simulated player leaves once the line is over (in its own conversations it first takes the quest's
             * follow-up topics, T-QUEST2) */
            if (!osk_dialogue_view()->speaking) {
                /* a Force Greet (Irileth: "Stop right there") is answered too: the choice is the player's */
                if (replay_continue(qs, wq) || (wq != tq && replay_continue(qs, tq))) sim_talk = 1;
                else osk_dialogue_leave();
            }
            /* 'd' only for conversations the replay opened (replay_talk); a Force Greet is the game's own. The last
             * line's end fragment (a goodbye line: "I have the golden claw" -> MS13 100) runs in the VM after the
             * conversation closed: 'd' holds for a few more updates */
            g_log.forcing = sim_talk ? 2 : 0;
            if (!osk_dialogue_active()) { talk_tail = sim_talk ? 3 : 0; sim_talk = 0; }
            still = 0; /* a conversation is going on: not stalled */
        } else {
            if (g_log.forcing == 2 && !talk_tail) g_log.forcing = 0;
            if (talk_tail) talk_tail--;
            sim_talk = 0;
        }
        osk_script_stats(vm, &b);
        u64 el = osk_time_us() - t0;
        u32 us = (u32)(el > g_hook_us ? el - g_hook_us : 0);
        if (frame_us) frame_us[f] = us;
        {
            static s32 slow_us = -2; /* OSK_REPLAY_SLOW=<us>: log every frame at least that long */
            if (slow_us == -2) { const char *e = getenv("OSK_REPLAY_SLOW"); slow_us = e && *e ? atoi(e) : -1; }
            if (slow_us >= 0 && us >= (u32)slow_us) OSK_LOGI("SLOW frame %u: %u us", (unsigned)f, (unsigned)us);
        }
        busy_us += us;
        instr += b.instructions - a.instructions;
        if (b.instructions != a.instructions) { active_us += us; active_frames++; }
        if (b.instructions - a.instructions > res->max_frame_instr) res->max_frame_instr = (u32)(b.instructions - a.instructions);
        g_log.completed |= osk_quest_is_completed(qs, tq) != 0;
        if (g_log.completed && !osk_quest_is_completed(qs, tq) && !osk_dialogue_active()) seg_end = 1; /* offered again */
        s32 st = frontier_stage(qs, tq);
        if (prestart && osk_quest_is_running(qs, tq)) {
            OSK_LOGI("replay: %s started by the game after %u frames (stage %d)", osk_quest_edid(qs, tq), (unsigned)(f - prestart_f), st);
            prestart = 0;
            g_ndep_skip = 0;
            last_stage = st - 1;
        }
        if (wq != tq && (st != last_stage || !osk_quest_is_running(qs, wq))) {
            OSK_LOGI("replay: back to %s (stage %d; %s stage %d)", osk_quest_edid(qs, tq), st, osk_quest_edid(qs, wq), osk_quest_get_stage(qs, wq));
            wq = tq;
            last_wstage = -1;
        }
        if (wq == tq) ndep = 0, side_q = 0;
        for (u32 k = 0; k < ndep; k++) /* T-QUEST7: a quest further up the stack moved on: back to it */
            if (frontier_stage(qs, dep_q[k]) != dep_at[k] || (k + 1 == ndep && !osk_quest_is_running(qs, wq))) {
                OSK_LOGI("replay: back to %s (stage %d)", osk_quest_edid(qs, dep_q[k]), frontier_stage(qs, dep_q[k]));
                wq = dep_q[k];
                ndep = k;
                last_wstage = -1;
                break;
            }
        {   /* T-QUEST8: another quest to work on: its own patience */
            static u32 last_wq;
            if (wq != last_wq) { last_wq = wq; g_bot.waits = 0; g_bot.napp = 0; g_bot.ntried = g_bot.nway = 0; g_bot.act_ref = 0; g_bot.act_item = 0; }
        }
        s32 wst = frontier_stage(qs, wq);
        if (wq != tq && wst != last_wstage) { last_wstage = wst; still = 0; walk_frames = 0; waited_h = 0.f; g_bot.ntried = g_bot.nway = 0; g_bot.waits = 0; g_bot.napp = 0; }
        /* a scene of the target quest is playing: the game is busy, not stalled */
        int busy_scene = 0;
        static struct { u32 scene; s32 top; } ph_top[32];
        int new_top = 0;
        for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
            const OskRecScen *sc = qs->scenes[k].scene && qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, qs->scenes[k].scene) : NULL;
            if (sc && (sc->quest == tq || sc->quest == wq || log_related(sc->quest))) {
                u32 m = 0;
                busy_scene = 1;
                u32 e = 0;
                while (e < 32 && ph_top[e].scene && ph_top[e].scene != qs->scenes[k].scene) e++;
                if (e < 32 && !ph_top[e].scene) ph_top[e].scene = qs->scenes[k].scene, ph_top[e].top = -1;
                if (e < 32 && qs->scenes[k].phase > ph_top[e].top) ph_top[e].top = qs->scenes[k].phase, new_top = 1;
                while (m < nseen && seen[m] != qs->scenes[k].scene) m++;
                if (m == nseen && nseen < 64) seen[nseen++] = qs->scenes[k].scene, scene_frames = 0; /* not the one before again: it goes on */
            }
        }
        /* T-QUEST8: a scene that plays over and over (the wedding in Solitude, DB05) is no reason to wait any longer */
        if (st != last_stage || (wq != tq && still == 0 && wst != seen_wst)) scene_frames = 0, nseen = 0, seen_wst = wst;
        /* (a scene that gets further than it ever got is not one playing over and over: C02's ceremony waits long in its
         * first phases, then still has fifteen to go; a looping scene only climbs to the same phases again) */
        if (new_top) scene_frames = 0;
        if (busy_scene && ++scene_frames > 60000u) busy_scene = 0;
        /* an actor of the quest is still walking a package (escort into the keep...): busy, not stalled */
        if (!busy_scene && (osk_q_ai_quest_travelling(qs, tq) || (wq != tq && osk_q_ai_quest_travelling(qs, wq)))) busy_scene = 2;
        for (u32 k = 0; k < g_log.nrelated && !busy_scene; k++) busy_scene = osk_q_ai_quest_travelling(qs, g_log.related[k]) ? 2 : 0;
        /* T-QUEST3: a package that "travels" for over walk_cap frames without a stage change (an alias patrolling
         * forever) is no reason to wait any longer */
        if (busy_scene == 2 && ++travel_frames > rc->walk_cap) busy_scene = 0;
        /* T-QUEST2: the simulated player travelling (to the objective, behind an escort) is progress, not a stall;
         * capped at walk_cap frames without a stage change so a bot walking in circles still ends */
        /* W4B: --walk-speakers goes all the way on foot: Kynesgrove to Riverwood (MQ201) takes longer than walk_cap */
        /* T-QUEST4: through a door into another space (a dungeon at the end of a long trip) the walk budget restarts */
        if (rc->bot && g_bot.door_hops != hops_seen) { hops_seen = g_bot.door_hops; walk_frames = 0; }
        if (rc->bot && (g_bot.moved || g_bot.fight) && walk_frames < (g_walk_all ? 3u : 1u) * rc->walk_cap && g_bot.np_frames < 3600) { busy_scene = 1; walk_frames++; }
        if (getenv("OSK_STALL_DEBUG") && (f % 6000) == 0)
            OSK_LOGI("STALL f %u still %u busy %d related_moved %d moved %u walk %u np %u travel %u dlg %d talking %08x", (unsigned)f, (unsigned)still, busy_scene,
                     g_log.related_moved, (unsigned)g_bot.moved, (unsigned)walk_frames, (unsigned)g_bot.np_frames, (unsigned)travel_frames, osk_dialogue_active(),
                     (unsigned)qs->talking);
        if (st != act_stage) act_stage = st, act_n = 0;
        if (rc->bot && g_bot.activations - g_bot.door_hops != acts_seen) { /* doors walked through do not count (MS01: to and fro for ever) */
            acts_seen = g_bot.activations - g_bot.door_hops;
            if (act_n < 8) act_n++, act_frame = f, act_wait = 1;
        }
        if (act_wait && f - act_frame < 900u) still = still < rc->stall_frames / 2 ? still : rc->stall_frames / 2;
        if (busy_scene || g_log.related_moved || g_bot.approach) still = 0;
        if (g_bot.talk_now) { still = rc->stall_frames; g_bot.talk_now = 0; } /* T-QUEST4: at the speaker: talk now */
        if (rc->bot && g_walk_all && still + 1 >= rc->stall_frames) bot_free_people(qs, wq);
        g_log.related_moved = 0;
        if (st != last_stage && getenv("OSK_ALIASES")) { /* T-QUEST5 debug: the target's ref aliases at each stage */
            int aqi = osk_q_index(qs, tq);
            const OskRecQust *aq = &qs->qrows[aqi];
            const OskRecQuestAlias *aa = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, aq->aliases, 16);
            for (u32 i = 0; i < aq->aliases.count; i++) {
                u32 fl = qs->alias_fill[aq->aliases.first + i];
                f32 ap[3] = {0, 0, 0};
                u32 aw = 0, ac = 0;
                if (fl && a_kind_ref(aa[i].kind)) osk_quest_ref_position(qs, fl, ap, &aw, &ac);
                OSK_LOGI("ALIAS %s@%d %u %s = %08x %s%s%s at (%.0f %.0f %.0f) w %08x c %08x | bot (%.0f %.0f %.0f) w %08x c %08x", osk_quest_edid(qs, tq), st,
                         (unsigned)aa[i].id, osk_quest_strp(qs, aa[i].name), (unsigned)fl, fl ? osk_quest_ref_name(qs, fl) : "",
                         fl && osk_quest_actor_hostile(qs, fl) ? " HOSTILE" : "", fl && osk_quest_ref_disabled(qs, fl) ? " disabled" : "",
                         (double)ap[0], (double)ap[1], (double)ap[2], (unsigned)aw, (unsigned)ac, (double)g_bot.pos[0], (double)g_bot.pos[1],
                         (double)g_bot.pos[2], (unsigned)g_bot.world, (unsigned)g_bot.cell);
            }
        }
        if (st != last_stage) {
            if (st < last_stage) next_forced = 0; /* started anew */
            last_stage = st;
            travel_frames = 0;
            g_bot.ntried = g_bot.nway = 0;
            g_bot.napp = 0;
            g_bot.waits = 0;
            g_bot.act_ref = 0; /* it was for the stage before */
            g_bot.act_item = 0;
            g_bot.nshout_tried = 0;
            g_bot.ncast_tried = 0;
            g_bot.nseen = 0;
            g_bot.nbeaten = 0;
            react = 0;
            still = 0;
            walk_frames = 0;
            waited_h = 0.f;
        } else if (then_i < rc->nthen && wq == tq && (osk_quest_is_completed(qs, tq) || (quest_objectives_done(qs, tq) && !next_ran)) && still + 1 >= rc->stall_frames &&
                   osk_quest_is_running(qs, then_q[then_i]) && !quest_open_objective(qs, tq) &&
                   (!related_open_objective(qs, then_q[then_i]) || (osk_quest_is_completed(qs, tq) && nst && st >= (s32)sg[nst - 1].index))) {
            /* T-QUEST5: a completed quest that stays running (MQ104 at 200) and stalls ends its chain segment once it
             * started the next one (MQ105 completes at 160 and goes on with the horn: it ends when MQ106 runs) */
            seg_end = 1; /* (MQ105 has the horn's objectives open until 300: it goes on) */
        } else if (++still >= rc->stall_frames && rc->talk && !osk_dialogue_active() &&
                   (replay_dialogue_targets(qs, wq, frontier_stage(qs, wq), have_setters), (talk_r = replay_talk(qs, wq)) != 0)) {
            if (talk_r == 1) {
                res->talks++;
                sim_talk = 1;
                g_log.forcing = 2;
            }
            still = 0;
        } else if (still >= rc->stall_frames && have_setters && !osk_dialogue_active() && (wq == tq || ndep < 3) &&
                   (dep = replay_dependency(qs, wq, wq == tq ? st : wst, &dep_stage, &for_stage)) != 0 && dep != tq && dep != wq &&
                   !(ndep > 0 && dep == dep_q[0]) && !(ndep > 1 && dep == dep_q[1])) {
            if (wq != tq) { dep_q[ndep] = wq; dep_at[ndep++] = frontier_stage(qs, wq); }
            /* T-QUEST2: the next stage is set by another running quest's stage: the player works on that quest */
            OSK_LOGI("replay: %s stage %u is set by %s stage %u: the player works on %s", osk_quest_edid(qs, wq), (unsigned)for_stage,
                     osk_quest_edid(qs, dep), (unsigned)dep_stage, osk_quest_edid(qs, dep));
            wq = dep;
            last_wstage = osk_quest_get_stage(qs, wq);
            res->waits_on++;
            still = 0;
            walk_frames = 0;
            if (rc->bot) bot_progress();
        } else if (still >= rc->stall_frames && rc->bot && !osk_dialogue_active() && osk_quest_next_game_timer_hours(qs, wq) >= 0.f &&
                   osk_quest_next_game_timer_hours(qs, wq) <= 72.f && waited_h + osk_quest_next_game_timer_hours(qs, wq) <= 30.f) {
            /* T-QUEST2: nothing to do but a script of the quest waits on game time ("come back tomorrow"): the player
             * waits (timers of other quests' scripts -- radiant / background updates -- are no reason to) */
            f32 h = osk_quest_next_game_timer_hours(qs, wq) + 0.05f;
            osk_quest_wait(qs, h);
            waited_h += h;
            res->waits++;
            OSK_LOGI("replay bot: waits %.1f game hours (a script timer is due)", (double)h);
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && have_setters && !osk_dialogue_active() && !g_bot.act_ref &&
                   replay_interact_pick(qs, wq, wst)) {
            /* T-QUEST2: go and use what sets the next stage (a trigger, the claw, the word wall...) before forcing */
            res->interacts++;
            still = 0;
            walk_frames = 0;
        } else if (still >= rc->stall_frames && rc->bot && g_walk_all && have_setters && !osk_dialogue_active() && !g_bot.act_ref &&
                   !osk_quest_is_completed(qs, wq) && bot_related_pick(qs, wq)) {
            res->interacts++;
            still = 0;
            walk_frames = 0;
        } else if (still >= rc->stall_frames && rc->bot && have_setters && !osk_dialogue_active() && bot_fetch(qs, wq, wst)) {
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && g_walk_all && !osk_dialogue_active() && bot_plant(qs, wq)) {
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && !osk_dialogue_active() && bot_shout(qs)) {
            /* T-QUEST5: use the shouts the player knows on the actors around (the Greybeards' trials, Paarthurnax) */
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && !osk_dialogue_active() && (bot_wear(qs) || bot_cast(qs, wq))) {
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && !osk_dialogue_active() && (replay_mzark(qs) || replay_oculory(qs))) {
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && g_walk_all && !osk_dialogue_active() && osk_quest_is_running(qs, wq) && bot_explore(qs, wq)) {
            still = 0;
            walk_frames = 0;
        } else if (still >= rc->stall_frames && rc->bot && !osk_dialogue_active() && g_bot.last_act && !react) {
            /* T-QUEST7 (bot only): used before its script was ready for it (MQ203's blood seal): use it again */
            g_bot.last_act = 0;
            react = 1;
            still = 0;
        } else if (still >= rc->stall_frames && have_setters && !osk_dialogue_active() && wq == tq &&
                   (alt = replay_dialogue_only_stage(qs, tq, st)) >= 0 &&
                   (dep = replay_dependency(qs, tq, alt, &dep_stage, &for_stage)) != 0 && dep != tq) {
            /* T-QUEST7 (bot only): the next stage is only a line the player did not pick (MQ301 230, one of three answers):
             * the stage after it comes from another running quest (MQ303): go on there */
            OSK_LOGI("replay: %s stage %d is an answer not given; stage %u is set by %s stage %u: the player works on %s", osk_quest_edid(qs, tq),
                     alt, (unsigned)for_stage, osk_quest_edid(qs, dep), (unsigned)dep_stage, osk_quest_edid(qs, dep));
            wq = dep;
            last_wstage = osk_quest_get_stage(qs, wq);
            res->waits_on++;
            still = 0;
            walk_frames = 0;
            if (rc->bot) bot_progress();
        } else if (still >= rc->stall_frames && side_q && wq != tq && !osk_dialogue_active() && g_bot.waits >= 2) {
            OSK_LOGI("replay: no way on in %s (stage %d): back to %s", osk_quest_edid(qs, wq), wst, osk_quest_edid(qs, tq));
            wq = tq;
            ndep = side_q = 0;
            last_wstage = -1;
            still = 0;
            walk_frames = 0;
        } else if (still >= rc->stall_frames && rc->bot && g_walk_all && !osk_dialogue_active() && g_bot.waits < 8) {
            /* T-QUEST8: nothing to do now: the player waits six hours (up to two days in one stage): people move with
             * their day ("The Underforge. Tonight.") */
            const int sleeps = g_bot.waits & 1; /* every second time in a bed */
            if (sleeps) osk_quest_sleep(qs, 6.f);
            else osk_quest_wait(qs, 6.f);
            g_bot.waits++;
            g_bot.napp = 0;
            g_bot.ntried = 0; /* everybody and everything is worth another try */
            react = 0;
            res->waits++;
            OSK_LOGI("replay bot: %s 6 game hours (%.1f o'clock now)", sleeps ? "sleeps" : "waits", fmod(qs->game_days * 24.0, 24.0));
            still = 0;
        } else if (still >= rc->stall_frames && rc->bot && g_walk_all && !osk_dialogue_active() && wq == tq &&
                   (side_next = replay_side_quest(qs, tq, st, then_q, rc->nthen, side_key, &nside_key)) != 0) {
            /* T-QUEST8: no way on here: a player gets on with another open quest of the line meanwhile (Nazir's contracts
             * before Cicero arrives and Astrid has work, DB03) */
            wq = side_q = side_next;
            OSK_LOGI("replay: no way on in %s (stage %d): the player works on %s (stage %d)", osk_quest_edid(qs, tq), st, osk_quest_edid(qs, wq), frontier_stage(qs, wq));
            last_wstage = frontier_stage(qs, wq);
            still = 0;
            walk_frames = 0;
            bot_progress();
        } else if (still >= rc->stall_frames && !osk_dialogue_active() && prestart && (wq != tq || ++prestart_idle < 2)) {
            /* T-QUEST8: nothing is forced to get the next quest started: the next quest that may start it, then (below) tq itself */
            if (wq != tq && g_ndep_skip < 32) g_dep_skip[g_ndep_skip++] = wq;
            if (wq != tq) OSK_LOGI("replay: no way on in %s (stage %d) to start %s", osk_quest_edid(qs, wq), wst, osk_quest_edid(qs, tq));
            if (wq != tq) prestart_idle = 0;
            wq = tq;
            ndep = 0;
            still = 0;
        } else if (still >= rc->stall_frames && !osk_dialogue_active() && prestart) {
            OSK_LOGI("replay: %s started by the replay (after %u frames of trying)", osk_quest_edid(qs, tq), (unsigned)(f - prestart_f));
            prestart = 0;
            g_ndep_skip = 0;
            osk_quest_start(qs, tq);
            last_stage = -1;
            still = 0;
        } else if (still >= rc->stall_frames && !osk_dialogue_active() && wq != tq) {
            /* the quest tq waits on stalls: force its next stage (tq's later stages then count as forced, 'F') */
            int wqi = osk_q_index(qs, wq);
            const OskRecQuestStage *wsg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[wqi].stages, 4);
            u32 k = 0, wn = qs->qrows[wqi].stages.count;
            while (k < wn && (wsg[k].index <= (u32)(wst > 0 ? wst : 0) || osk_quest_stage_done(qs, wq, wsg[k].index))) k++;
            if (k >= wn) { wq = tq; still = 0; continue; }
            OSK_LOGI("replay: forcing %s stage %u (waited on by %s)", osk_quest_edid(qs, wq), (unsigned)wsg[k].index, osk_quest_edid(qs, tq));
            g_log.forcing = 1;
            g_log.dep_forced = 1;
            osk_quest_set_stage(qs, wq, wsg[k].index);
            g_log.forcing = 0;
            res->dep_forced++;
            still = 0;
        } else if (still >= rc->stall_frames && !osk_dialogue_active()) {
            /* force the first defined stage above the current one that is not done yet */
            u32 k = next_forced;
            while (k < nst && (sg[k].index <= (u32)(st > 0 ? st : 0) || osk_quest_stage_done(qs, tq, sg[k].index))) k++;
            const OskStageSetter *one[1];
            if (k >= nst || (osk_quest_is_completed(qs, tq) &&
                             (!quest_open_objective(qs, tq) || (have_setters && !osk_setters_find(tq, sg[k].index, one, 1))))) { /* T-QUEST8: complete, nothing asked of the player: not forced on (DB11's 255) */
                /* T-QUEST5: nothing left to force. In a chain the next quest is measured (a completed quest that keeps
                 * running: MQ104 at 200); otherwise the run ends */
                if (then_i >= rc->nthen) break;
                seg_end = 1;
                k = nst - 1;
            }
            if (!seg_end) {
            next_forced = k;
            {
                /* census: why the player could not get there -- the causes of the stage's static setters */
                char why[160] = "";
                const OskStageSetter *ss[16];
                u32 ns = have_setters ? osk_setters_find(tq, sg[k].index, ss, 16) : 0;
                for (u32 j = 0; j < ns; j++) {
                    const char *c = osk_setter_cause(ss[j]);
                    if (strstr(why, c)) continue;
                    size_t o = strlen(why);
                    snprintf(why + o, sizeof why - o, "%s%s", o ? "," : "", c);
                }
                if (getenv("OSK_STALL_DEBUG"))
                    OSK_LOGI("STALL force: moved %u fight %08x walk %u np %u act %08x approach %08x", (unsigned)g_bot.moved, (unsigned)g_bot.fight,
                             (unsigned)walk_frames, (unsigned)g_bot.np_frames, (unsigned)g_bot.act_ref, (unsigned)g_bot.approach);
                OSK_LOGI("replay: forcing %s stage %u (stalled at %d; setters: %s)", osk_quest_edid(qs, tq), (unsigned)sg[k].index, st,
                         !have_setters ? "?" : ns ? why : "none");
            }
            if (have_setters && getenv("OSK_DIAG")) diag_dialogue_stage(qs, tq, sg[k].index);
            g_log.forcing = 1;
            osk_quest_set_stage(qs, tq, sg[k].index);
            g_log.forcing = 0;
            res->stages_forced++;
            still = 0;
            }
        }
        if (osk_quest_is_running(qs, tq)) res->started = 1; /* the chain's last quest: set again after an advance */
        if ((!osk_quest_is_running(qs, tq) || seg_end) && f > 10 && !prestart) {
            seg_end = 0;
            if (then_i >= rc->nthen) break;
            /* chain: report this quest, then measure the next one in the same world state (MQ101 -> MQ102) */
            log_segment(qs, tq, f, g_log.completed || osk_quest_is_completed(qs, tq));
            u32 nq = then_q[then_i++];
            next_ran = then_i < rc->nthen && osk_quest_is_running(qs, then_q[then_i]);
            int nqi = osk_q_index(qs, nq);
            if (nqi < 0) break;
            tq = nq;
            sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, qs->qrows[nqi].stages, 4);
            nst = qs->qrows[nqi].stages.count;
            u32 keep_rel[16], nkeep = g_log.nrelated;
            memcpy(keep_rel, g_log.related, sizeof keep_rel);
            u32 base_timeouts = qs->q2.scene_phase_timeouts;
            memset(&g_log, 0, sizeof g_log);
            g_log.quest = tq;
            g_log.qs = qs;
            g_log.target_frame = ~0u;
            g_log.timeout_base = base_timeouts;
            memcpy(g_log.related, keep_rel, sizeof keep_rel); /* the previous quest's helpers still run */
            g_log.nrelated = nkeep;
            for (u32 i = 0; i < OSK_REPLAY_MAX_THEN; i++) /* its stages set while the previous quest was measured */
                if (g_side[i].quest == tq) {
                    for (u32 j = 0; j < g_side[i].n; j++) { g_log.stage[g_log.n] = g_side[i].stage[j]; g_log.forced[g_log.n++] = g_side[i].forced[j]; }
                    g_log.completed = g_side[i].completed;
                    g_side[i].quest = 0;
                }
            g_log.nside = g_log.n;
            wq = tq;
            last_wstage = -1;
            int already = osk_quest_is_running(qs, tq);
            g_ndep_skip = 0;
            const int over = (g_log.completed || osk_quest_is_completed(qs, tq)) && (!already || !osk_quest_is_completed(qs, tq)); /* T-QUEST8: it ran, and ended, on the side */
            prestart = !already && !over && rc->bot && have_setters && !getenv("OSK_REPLAY_DIRECT_START");
            prestart_f = f;
            prestart_idle = 0;
            if (!already && !prestart && !over) osk_quest_start(qs, tq);
            res->started = 0;
            OSK_LOGI("replay: next quest %08x %s (%s), stage %d", (unsigned)tq, osk_quest_edid(qs, tq),
                     over ? "over already" : already ? "started by the previous quest" : prestart ? "not started yet" : "started by the replay", osk_quest_get_stage(qs, tq));
            last_stage = -1;
            still = 0;
            next_forced = 0;
            if (rc->bot) bot_progress();
        }
    }
    res->frames = f;
    res->quest = tq;
    /* stages reached */
    for (u32 k = 0; k < nst; k++) res->stages_done += osk_quest_stage_done(qs, tq, sg[k].index);
    res->stages_total = nst;
    res->final_stage = osk_quest_get_stage(qs, tq);
    res->completed = g_log.completed || osk_quest_is_completed(qs, tq);
    OskScriptStats s1;
    osk_script_stats(vm, &s1);
    res->instructions = s1.instructions - s0.instructions;
    res->native_calls = s1.native_calls - s0.native_calls;
    res->errors = s1.errors - s0.errors;
    res->events_dropped = (u32)s1.events_dropped;
    res->busy_ms = (f32)busy_us / 1000.f;
    res->minstr_per_s = active_us ? (f32)((double)instr / (double)active_us) : 0.f; /* over frames that ran code */
    res->active_frames = active_frames;
    res->active_ms = (f32)active_us / 1000.f;
    int clean = 1; /* no forcing and no scene phase timeout so far */
    u32 forced_logged = 0; /* forced stages of the measured (last) quest, incl. ones forced while another chain quest
                            * was measured (side log); the forcing counter counted every forcing of the chain */
    for (u32 i = 0; i < g_log.n; i++) {
        if (g_log.forced[i] == 1 || g_log.forced[i] == 3 || g_log.timeouts[i] > 0) clean = 0;
        res->stages_by_script += g_log.forced[i] != 1;
        res->stages_forced_dep += g_log.forced[i] == 3;
        forced_logged += g_log.forced[i] == 1;
        res->stages_by_dialogue += g_log.forced[i] == 2;
        res->stages_natural += g_log.forced[i] == 0;
        res->stages_natural_strict += clean && g_log.forced[i] == 0;
    }
    res->stages_forced = forced_logged;
    {
        OskQuestQ2Stats q2;
        osk_quest_q2_stats(qs, &q2);
        OskDialogueStats ds;
        osk_dialogue_stats(&ds);
        res->scenes_started = q2.scenes_started;
        res->scenes_finished = q2.scenes_finished;
        res->scene_lines = q2.scene_lines;
        res->scene_timeouts = q2.scene_phase_timeouts;
        res->alias_cond_filled = q2.alias_cond_filled;
        res->alias_cond_failed = q2.alias_cond_failed;
        res->alias_event_filled = q2.alias_event_filled;
        res->cond_evals = q2.cond_evals;
        res->cond_unknown = q2.cond_unknown;
        res->story_events = q2.story_events;
        res->story_started = q2.story_quests_started;
        res->alias_fill_us_max = q2.alias_fill_us_max;
        res->dialogue_list_us_max = ds.list_us_max;
        OSK_LOGI("replay Q2: stages natural %u (%u before the first forcing / scene phase timeout), during simulated topic choice %u (%u talks), forced %u | scenes %u started %u "
                 "finished, %u lines, %u phase timeouts | condition aliases %u filled %u failed (max %u us), event aliases %u | "
                 "conditions %u evaluated, %u unknown | story events %u, quests started by them %u",
                 res->stages_natural, res->stages_natural_strict, res->stages_by_dialogue, res->talks, res->stages_forced, res->scenes_started,
                 res->scenes_finished, res->scene_lines, res->scene_timeouts, res->alias_cond_filled, res->alias_cond_failed,
                 res->alias_fill_us_max, res->alias_event_filled, res->cond_evals, res->cond_unknown, res->story_events,
                 res->story_started);
        OSK_LOGI("replay starts (T-QSPIKE): deferred %u, most updates for one start %u, longest start %u us of fills, longest "
                 "start slice %u us", q2.starts_deferred, q2.start_updates_max, q2.start_us_max, q2.start_run_us_max);
        OskQuestQ3Stats q3;
        osk_quest_q3_stats(qs, &q3);
        res->scene_heard = ds.scene_heard;
        res->scene_unheard = ds.scene_unheard;
        OSK_LOGI("replay Q3: scene lines heard %u, silent %u (no listener in the replay: every line counts as heard) | kills %u "
                 "(KILL events %u, quests started %u) | location changes %u (quests started %u) | clock syncs %u",
                 ds.scene_heard, ds.scene_unheard, q3.kills, q3.kill_events, q3.kill_quests_started, q3.loc_changes,
                 q3.loc_quests_started, q3.clock_syncs);
    }
    {
        OskQuestAiStats as;
        osk_quest_ai_stats(qs, &as);
        res->ai = as;
        OSK_LOGI("replay AI: tracked %u (peak %u) | packages started %u completed %u changes %u, fragments %u | evals %u, "
                 "conditions %u | moves logical %u live %u, door hops %u | triggers enter %u leave %u (checks %u) | anim "
                 "regs %u emulated events %u | abstract kills %u, activations %u | scene pkg blocking %u done %u | update "
                 "us max %u | load events %u unload %u",
                 as.tracked, as.tracked_peak, as.packages_started, as.packages_completed, as.package_changes,
                 as.fragments_run, as.evals, as.cond_evals, as.moves_logical, as.moves_live, as.door_hops, as.trig_enter,
                 as.trig_leave, as.trig_checks, as.anim_regs, as.anim_events_emulated, as.abstract_kills, as.activations,
                 as.scene_pkg_blocking, as.scene_pkg_done, as.update_us_max, as.load_events, as.unload_events);
        OSK_LOGI("replay AI passes (T-QSPIKE): triggers %u runs avg %.1f us max %u | alias scan + load scan %u runs avg %.1f us max %u",
                 as.trig_runs, as.trig_runs ? (double)as.trig_us_sum / as.trig_runs : 0.0, as.trig_us_max, as.scan_runs,
                 as.scan_runs ? (double)as.scan_us_sum / as.scan_runs : 0.0, as.scan_us_max);
    }
    if (getenv("OSK_NATIVE_TOP")) { /* T-QUEST5 debug: the most called natives (a script loop shows up here) */
        OskScriptVM *nvm = osk_quest_vm(qs);
        u32 nn = osk_script_native_count(nvm), top[8] = {0}, topc[8] = {0};
        for (u32 i = 0; i < nn; i++) {
            u32 cnt = osk_script_native_calls(nvm, i);
            for (u32 k = 0; k < 8; k++)
                if (cnt > topc[k]) {
                    memmove(top + k + 1, top + k, (7 - k) * 4);
                    memmove(topc + k + 1, topc + k, (7 - k) * 4);
                    top[k] = i, topc[k] = cnt;
                    break;
                }
        }
        for (u32 k = 0; k < 8 && topc[k]; k++) {
            char b[96];
            OSK_LOGI("replay native calls: %s %u", osk_script_native_label(nvm, top[k], b, sizeof b), (unsigned)topc[k]);
        }
    }
    res->bot_kills = g_bot.kills;
    res->bot_activations = g_bot.activations;
    res->bot_door_hops = g_bot.door_hops;
    if (rc->bot)
        OSK_LOGI("replay bot: walked %.0f units, %u door hops, %u script teleports, %u activations, %u kills, %u trigger "
                 "walks, %u follows; ends at (%.0f %.0f %.0f) world %08x cell %08x", (double)g_bot.walked, g_bot.door_hops, g_bot.teleports,
                 g_bot.activations, g_bot.kills, g_bot.trig_walks, g_bot.follows, (double)g_bot.pos[0], (double)g_bot.pos[1], (double)g_bot.pos[2],
                 (unsigned)g_bot.world, (unsigned)g_bot.cell);
    res->other_quest_stages = g_log.other_stages;
    if (frame_us && f) {
        const char *dump = getenv("OSK_REPLAY_FRAMES"); /* T-QSPIKE: raw per-frame us (u32 LE) for cross-run analysis */
        if (dump && *dump) {
            FILE *fp = fopen(dump, "ab");
            if (fp) { fwrite(&f, 4, 1, fp); fwrite(frame_us, 4, f, fp); fclose(fp); }
        }
        qsort(frame_us, f, sizeof(u32), cmp_u32);
        res->frame_us_p50 = frame_us[f / 2];
        res->frame_us_p99 = frame_us[(u32)((u64)f * 99 / 100)];
        res->frame_us_max = frame_us[f - 1];
        res->frame_us_avg = (f32)busy_us / (f32)f;
    }
    free(frame_us);
    OskQuestStats qst;
    osk_quest_sys_stats(qs, &qst);
    res->quests_started = qst.quests_started;
    res->objectives_shown = qst.objectives_shown;
    res->scenes_instant = qst.scenes_instant;
    res->classes_loaded = s1.classes_loaded;
    res->instances = s1.instances;
    res->heap_used = (u32)s1.heap_used;

    OSK_LOGI("replay %s (%08x): %u frames (%.1f s game), stages done %u/%u (forced %u), final stage %d, completed %d",
             osk_quest_edid(qs, tq), (unsigned)tq, res->frames, (double)res->frames / 60.0, res->stages_done,
             res->stages_total, res->stages_forced, res->final_stage, res->completed);
    for (u32 i = 0; i < g_log.nrelated; i++)
        OSK_LOGI("replay: related quest %08x %s (stages set by the target's fragments; its scenes are not a stall)",
                 (unsigned)g_log.related[i], osk_quest_name(qs, g_log.related[i]));
    OSK_LOGI("replay: stages set by scripts %u (incl. cascades from forced ones), stages set in other quests %u",
             res->stages_by_script, res->other_quest_stages);
    OSK_LOGI("replay: waits on another quest %u, stages forced in a quest waited on %u (target stages after them %u, 'F'), game-time waits %u",
             res->waits_on, res->dep_forced, res->stages_forced_dep, res->waits);
    OSK_LOGI("replay: %llu instructions, %llu native calls, %u VM errors, busy %.1f ms (%u frames ran code, %.1f ms) => %.2f M "
             "instr/s; frame us avg %.1f p50 %u p99 %u max %u (budget %u); max instr/frame %u",
             (unsigned long long)res->instructions, (unsigned long long)res->native_calls, res->errors, (double)res->busy_ms,
             res->active_frames, (double)res->active_ms, (double)res->minstr_per_s, (double)res->frame_us_avg, res->frame_us_p50, res->frame_us_p99, res->frame_us_max,
             rc->budget_us, res->max_frame_instr);
    OSK_LOGI("replay: quests started %u, objectives shown %u, instant scenes %u, classes %u, instances %u, VM heap %u B, "
             "events dropped %u, init %.1f ms",
             res->quests_started, res->objectives_shown, res->scenes_instant, res->classes_loaded, res->instances, res->heap_used,
             res->events_dropped, (double)res->init_ms);
    if (rc->verbose) {
        char line[2048];
        u32 o = 0;
        for (u32 i = 0; i < g_log.n && o + 16 < sizeof line; i++)
            o += (u32)snprintf(line + o, sizeof line - o, " %u%s", g_log.stage[i], stage_mark(g_log.forced[i]));
        line[o] = 0;
        OSK_LOGI("  stage order (f = forced by the replay, d = during a simulated topic choice, F = after a forced stage of the quest waited on):%s", line);
        if (g_log.n > 8) {
            o = 0;
            for (u32 i = g_log.n - 8; i < g_log.n; i++)
                o += (u32)snprintf(line + o, sizeof line - o, " %u%s", g_log.stage[i], stage_mark(g_log.forced[i]));
            OSK_LOGI("  last 8 of %u stage sets:%s", g_log.n, line);
        }
        u32 forms[256];
        u32 n = osk_quest_list_touched(qs, forms, 256);
        for (u32 i = 0; i < n; i++)
            OSK_LOGI("  touched %08x %-28s stage %4d %s%s", (unsigned)forms[i], osk_quest_edid(qs, forms[i]),
                     osk_quest_get_stage(qs, forms[i]), osk_quest_is_running(qs, forms[i]) ? "running" : "stopped",
                     osk_quest_is_completed(qs, forms[i]) ? " completed" : "");
        const char *what[16];
        u32 cnt[16];
        u32 nk = osk_script_error_kinds(vm, what, cnt, 16);
        for (u32 i = 0; i < nk; i++) OSK_LOGI("  VM error kind: %u x %s", cnt[i], what[i]);
        char obj[160];
        u32 oq = 0;
        if (osk_quest_active_objective(qs, obj, sizeof obj, &oq)) OSK_LOGI("  active objective (%s): %s", osk_quest_edid(qs, oq), obj);
        OskQuestTarget tg[8];
        u32 nt = osk_quest_active_targets(qs, tg, 8);
        for (u32 i = 0; i < nt; i++)
            OSK_LOGI("  target %s obj %u: ref %08x at (%.0f %.0f %.0f) world %08x cell %08x%s", osk_quest_edid(qs, tg[i].quest),
                     (unsigned)tg[i].objective, (unsigned)tg[i].alias_ref, (double)tg[i].pos[0], (double)tg[i].pos[1],
                     (double)tg[i].pos[2], (unsigned)tg[i].world, (unsigned)tg[i].cell, tg[i].approx ? " (location marker)" : "");
    }
    /* save/load round trip (correctness): the blob must load back into the same system */
    if (rc->save_check) {
        u32 cap = 4u << 20;
        void *buf = malloc(cap);
        u32 n = buf ? osk_quest_save(qs, buf, cap) : 0;
        int stage_before = osk_quest_get_stage(qs, tq);
        OskResult lr = n ? osk_quest_load(qs, buf, n) : OSK_ERR_NOMEM;
        res->save_bytes = n;
        res->save_ok = n && lr == OSK_OK && osk_quest_get_stage(qs, tq) == stage_before;
        OSK_LOGI("replay: save %u bytes, load %s", n, res->save_ok ? "ok" : "FAILED");
        free(buf);
    }
    if (g_navpath) {
        OskNavPathStats ns;
        osk_navpath_stats(&ns);
        OSK_LOGI("replay navpath (T-QUEST2): %u searches (%u failed), %u cache hits, %llu expansions, %u AI path queries",
                 ns.searches, ns.failed, ns.cache_hits, (unsigned long long)ns.expansions, res->ai.path_queries);
        osk_navpath_shutdown();
        g_navpath = 0;
    }
    if (have_setters) osk_setters_free();
    osk_dialogue_shutdown();
    osk_quest_shutdown();
    replay_actor_tables_free();
    return 0;
}

/* Stage storm: every quest's stage fragments in ascending order, unbudgeted, real natives (instant scenes,
 * Is3DLoaded = true). Waits advance 0.25 s of VM time per step (at most 8 steps per stage). Interpreter throughput
 * over real vanilla fragments including native calls. */
int osk_replay_storm(const char *data_root, u32 max_quests, OskStormResult *res) {
    memset(res, 0, sizeof *res);
    OskQuestAppConfig ac;
    osk_quest_app_default_config(&ac);
    ac.data_root = data_root;
    ac.start_game_quests = 0;
    ac.assume_loaded = 1;
    ac.vm_mem_kb = 8192;
    if (osk_quest_init(&ac) != OSK_OK) return -1;
    OskQuestSys *qs = osk_quest_app_sys();
    OskScriptVM *vm = osk_quest_app_vm();
    OskScriptStats s0, s1;
    osk_script_stats(vm, &s0);
    u64 busy = 0;
    for (u32 qi = 0; qi < qs->nquest && res->quests < max_quests; qi++) {
        const OskRecQust *q = &qs->qrows[qi];
        u32 quest = qs->qkeys[qi];
        const OskScrBindForm *bf = osk_script_bindings_find(qs->bind, quest);
        if (!bf || !bf->frag_count) continue;
        res->quests++;
        const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
        u64 t0 = osk_time_us();
        osk_quest_start(qs, quest);
        for (u32 k = 0; k < q->stages.count; k++) {
            if (osk_quest_set_stage(qs, quest, sg[k].index)) res->stages++;
            for (int step = 0; step < 8; step++) {
                osk_script_run(vm, step ? 0.25f : 0.f, 0, 200000);
                OskScriptStats st;
                osk_script_stats(vm, &st);
                if (st.stacks_live == st.stacks_waiting && step) break;
                if (!st.stacks_live) break;
            }
        }
        busy += osk_time_us() - t0;
    }
    osk_script_stats(vm, &s1);
    res->instructions = s1.instructions - s0.instructions;
    res->native_calls = s1.native_calls - s0.native_calls;
    res->errors = s1.errors - s0.errors;
    res->busy_ms = (f32)busy / 1000.f;
    res->minstr_per_s = busy ? (f32)((double)res->instructions / (double)busy) : 0.f;
    res->classes = s1.classes_loaded;
    OSK_LOGI("storm: %u quests, %u stages set, %llu instructions, %llu native calls, %u VM errors, %.1f ms => %.2f M instr/s "
             "(incl. native calls, class loads and quest bookkeeping), classes %u",
             res->quests, res->stages, (unsigned long long)res->instructions, (unsigned long long)res->native_calls, res->errors,
             (double)res->busy_ms, (double)res->minstr_per_s, res->classes);
    osk_quest_shutdown();
    return 0;
}

/* Dialogue demo over real data: starts the start-game quests, finds the actor named `name` (REFL actor with that NPC_
 * FULL name), greets, lists topics and says the first `steps` topics. Prints text, voice path, which voice pak holds it
 * and the line length (clip duration from the audio module, H3). The audio module runs unthreaded (no device) with
 * voices.osk + voices_generic.osk mounted, so durations are the runtime's own lookup. */
/* case-insensitive substring test (strcasestr is not in the Vita newlib) */
static int ci_contains(const char *h, const char *w) {
    if (!h || !w) return 0;
    size_t n = strlen(w);
    for (; *h; h++) {
        size_t k = 0;
        while (k < n && h[k] && tolower((unsigned char)h[k]) == tolower((unsigned char)w[k])) k++;
        if (k == n) return 1;
    }
    return !n;
}

/* T-QUEST4 debug: topics whose prompt or editor id contains a word (OSK_TOPIC_FIND=word) */
static void topic_find(OskQuestSys *qs, const char *w) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.dial;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.dial + h->keys_offset);
    const OskRecDial *rows = (const OskRecDial *)((const u8 *)qs->t.dial + h->rows_offset);
    for (u32 i = 0; i < h->count; i++) {
        const char *n = osk_quest_strp(qs, rows[i].name), *e = osk_quest_strp(qs, rows[i].edid);
        if (!ci_contains(n, w) && !ci_contains(e, w)) continue;
        OSK_LOGI("topic %08x '%s' (%s) quest %s subtype %.4s cat %u branch %08x flags %x infos %u", (unsigned)keys[i], n, e,
                 osk_quest_edid(qs, rows[i].quest), (const char *)&rows[i].subtype, rows[i].category, (unsigned)rows[i].branch,
                 (unsigned)rows[i].branch_flags, (unsigned)rows[i].infos.count);
    }
}
/* Plays the clip through the mixer into a buffer (nothing is heard) and gives its loudest sample; 0 = silent. */
static int clip_peak(u64 key) {
    OskPlayParams pp;
    osk_audio_default_params(&pp);
    pp.category = OSK_SCAT_VOICE;
    const OskVoice voice = osk_audio_play(key, &pp);
    const f32 sec = osk_audio_clip_duration(key);
    int peak = 0;
    for (int g = 0; voice && g < (int)(sec * 48000.f / 512.f) + 8; g++) {
        s16 out[2 * 512];
        while (osk_audio_pump_io()) {}
        osk_audio_render(out, 512);
        for (int i = 0; i < 2 * 512; i++) peak = abs(out[i]) > peak ? abs(out[i]) : peak;
    }
    return peak;
}
int osk_replay_talk(const char *data_root, const char *name, u32 steps) {
    OskQuestAppConfig ac;
    osk_quest_app_default_config(&ac);
    ac.data_root = data_root;
    ac.assume_loaded = 1;
    if (osk_quest_init(&ac) != OSK_OK) return -1;
    OskQuestSys *qs = osk_quest_app_sys();
    if (getenv("OSK_TOPIC_FIND")) topic_find(qs, getenv("OSK_TOPIC_FIND"));
    for (int i = 0; i < 30; i++) osk_quest_update(1.f / 60.f, (const f32[3]){0, 0, 0}, 0);
    enum { VPAKS = 3 };
    static const char *const vpaks[VPAKS] = {"voices.osk", "voices_quests.osk", "voices_generic.osk"};
    OskPak *voices[VPAKS] = {NULL};
    OskAudioConfig acfg = {0};
    acfg.threaded = 0;
    int audio = osk_audio_init(&acfg) == OSK_OK;
    for (int i = 0; i < VPAKS; i++) {
        char vp[512];
        snprintf(vp, sizeof vp, "%s%s", data_root, vpaks[i]);
        voices[i] = osk_pak_mount(vp);
        if (voices[i] && audio) osk_audio_mount(vp);
    }
    replay_actor_tables(data_root);
    replay_world_fns(qs);
    OskDialogueConfig dc;
    osk_dialogue_default_config(&dc);
    dc.use_audio = 0;
    dc.actor_traits_npc = replay_traits_npc;
    if (osk_dialogue_init(qs, &dc) != OSK_OK) { osk_quest_shutdown(); return -1; }
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
    u32 actor = 0;
    for (u32 i = 0; i < h->count && !actor; i++)
        if ((rows[i].flags & OSK_REFL_ACTOR) && !strcmp(osk_quest_ref_name(qs, keys[i]), name)) actor = keys[i];
    if (!actor) { printf("no actor named %s\n", name); osk_dialogue_shutdown(); osk_quest_shutdown(); return -1; }
    printf("talk: %s = ACHR %08x, voice type %08x (quest REFL walk %08x)\n", name, (unsigned)actor,
           (unsigned)osk_dialogue_voice_type(actor), (unsigned)osk_quest_voice_type(qs, actor));
    {   /* Q3: the player stands next to the actor (scene lines within hearing range are voiced) */
        f32 lp[3];
        u32 lw = 0, lc = 0;
        if (osk_quest_ref_position(qs, actor, lp, &lw, &lc)) osk_dialogue_set_listener(lp, lw, lc);
    }
    u64 t0 = osk_time_us();
    int ok = osk_dialogue_begin(actor);
    printf("talk: begin %d in %u us (HOST)\n", ok, (unsigned)(osk_time_us() - t0));
    OskDialogueInput skip = {0, 0, 0, 0, 1};
    u32 found = 0, missing = 0;
    for (u32 step = 0; step <= steps && osk_dialogue_active(); step++) {
        const OskDialogueView *v = osk_dialogue_view();
        u32 last_info = 0, resp = 0;
        for (int k = 0; k < 16 && osk_dialogue_active() && v->speaking; k++) {
            char path[256] = "";
            u64 key = 0;
            resp = v->info == last_info ? resp + 1 : 0;
            last_info = v->info;
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, v->info);
            if (in) {
                const OskRecInfo *src = (!in->responses.count && in->shared) ? (const OskRecInfo *)osk_rec_find(qs->t.info, in->shared) : in;
                const OskRecInfoResponse *r = src ? (const OskRecInfoResponse *)osk_rec_list(qs->t.info, src->responses, 4) : NULL;
                if (r && resp < src->responses.count) key = osk_dialogue_voice_key(v->info, r[resp].number, actor, path, sizeof path);
            }
            const char *where = "(not in a voice pak)";
            for (int i = 0; i < VPAKS && key; i++)
                if (voices[i] && osk_pak_find(voices[i], key)) { where = vpaks[i]; break; }
            if (key && strcmp(where, "(not in a voice pak)")) found++;
            else if (key) missing++;
            printf("  %s [INFO %08x]: \"%s\"\n      voice %s %s%s | clip %.2f s, line %.2f s (%s), played: peak %d\n", v->speaker_name,
                   (unsigned)v->info, v->line, path[0] ? path : "(none)", key ? "in " : "", key ? where : "",
                   (double)(key ? osk_audio_clip_duration(key) : -1.f), (double)v->line_seconds,
                   v->line_timed_by_clip ? "clip" : "text estimate", audio && key ? clip_peak(key) : 0);
            osk_dialogue_update(0.1f, &skip);
        }
        if (!osk_dialogue_active()) break;
        printf("  choices (%u):", v->nchoices);
        for (u32 c = 0; c < v->nchoices; c++) printf(" [%u] %s;", c, v->choices[c]);
        printf("\n");
        if (step == steps || !v->nchoices) break;
        osk_dialogue_choose(step % v->nchoices);
        for (int i = 0; i < 4; i++) osk_quest_update(1.f / 60.f, (const f32[3]){0, 0, 0}, 0); /* fragments run on the VM */
    }
    printf("talk: voice files found %u, missing %u\n", found, missing);
    for (int i = 0; i < 30; i++) osk_quest_update(1.f / 60.f, (const f32[3]){0, 0, 0}, 0);
    OskDialogueStats ds;
    osk_dialogue_stats(&ds);
    OskQuestStats qst;
    osk_quest_sys_stats(qs, &qst);
    u32 forms[512];
    u32 nt = osk_quest_list_touched(qs, forms, 512);
    for (u32 i = 0; i < nt; i++)
        if (osk_quest_is_running(qs, forms[i]) && osk_quest_get_stage(qs, forms[i]) > 0 && !strncmp(osk_quest_edid(qs, forms[i]), "MS", 2))
            printf("talk: running %s stage %d\n", osk_quest_edid(qs, forms[i]), osk_quest_get_stage(qs, forms[i]));
    printf("talk: lines %u (timed by clip %u, by text %u), topic list max %u us, greeting pick max %u us (HOST)\n", ds.lines,
           ds.timed_by_clip, ds.timed_by_text, ds.list_us_max, ds.pick_us_max);
    printf("talk: scene lines heard %u, silent %u (listener at the actor)\n", ds.scene_heard, ds.scene_unheard);
    for (int i = 0; i < VPAKS; i++)
        if (voices[i]) osk_pak_unmount(voices[i]);
    if (audio) osk_audio_shutdown();
    replay_actor_tables_free();
    osk_dialogue_shutdown();
    osk_quest_shutdown();
    return 0;
}

/* T-QUEST2: --setters EDID: every stage of the quest with the mechanisms that set it (setters.c). */
static const char *const k_bind_kind[] = {"other", "QUST", "REFR", "ACHR", "ACTI", "NPC_", "PACK", "INFO", "SCEN", "PERK"};
static void print_setter(const OskStageSetter *st) {
    printf("    %s%-15s %s %08x %s.%s", st->derived ? "via " : "", osk_setter_cause(st), st->form_kind < 10 ? k_bind_kind[st->form_kind] : "?",
           (unsigned)st->form, osk_setters_name(st->cls), osk_setters_name(st->func));
    if (st->alias) printf(" alias %u", (unsigned)st->alias - 1);
    printf("\n");
}
int osk_replay_setters(const char *data_root, const char *edid) {
    OskQuestAppConfig ac;
    osk_quest_app_default_config(&ac);
    ac.data_root = data_root;
    ac.start_game_quests = 0;
    ac.assume_loaded = 1;
    if (osk_quest_init(&ac) != OSK_OK) return -1;
    OskQuestSys *qs = osk_quest_app_sys();
    if (osk_setters_build(qs, data_root) != 0) { osk_quest_shutdown(); return -1; }
    if (!strncmp(edid, "list:", 5)) {
        /* census list (T-QUEST2): quests whose EDID starts with one of the comma-separated prefixes and that have
         * stages: form, EDID, stage count, stages without a static setter (other than the start stage) */
        for (u32 qi = 0; qi < qs->nquest; qi++) {
            const char *e = osk_quest_edid(qs, qs->qkeys[qi]);
            int match = 0;
            for (const char *p = edid + 5; *p && !match;) {
                const char *c = strchr(p, ',');
                size_t n = c ? (size_t)(c - p) : strlen(p);
                match = n && !strncmp(e, p, n);
                p += n + (c ? 1 : 0);
            }
            const OskRecQust *q = &qs->qrows[qi];
            if (!match || !q->stages.count) continue;
            const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
            u32 dead = 0;
            for (u32 k = 1; k < q->stages.count; k++) {
                const OskStageSetter *st[1];
                dead += osk_setters_find(qs->qkeys[qi], sg[k].index, st, 1) == 0;
            }
            printf("quest %08x %s stages %u nosetter %u flags %x\n", (unsigned)qs->qkeys[qi], e, q->stages.count, dead, (unsigned)q->flags);
        }
        osk_setters_free();
        osk_quest_shutdown();
        return 0;
    }
    u32 quest = edid[0] >= '0' && edid[0] <= '9' ? (u32)strtoul(edid, NULL, 0) : osk_replay_find_quest(qs, edid);
    int qi = osk_q_index(qs, quest);
    if (qi < 0) { printf("no quest %s\n", edid); osk_setters_free(); osk_quest_shutdown(); return -1; }
    const OskRecQust *q = &qs->qrows[qi];
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_q_list(qs->t.qust, q->stages, 4);
    printf("%s (%08x) %s: %u stages, priority %u, flags %x\n", osk_quest_edid(qs, quest), (unsigned)quest, osk_quest_name(qs, quest), q->stages.count, (unsigned)q->priority, (unsigned)q->flags);
    for (u32 k = 0; k < q->stages.count; k++) {
        const OskStageSetter *st[32];
        u32 n = osk_setters_find(quest, sg[k].index, st, 32);
        char fr[160] = "";
        {
            const OskScrBindForm *bf = osk_script_bindings_find(osk_quest_bindings(qs), quest);
            const OskScrBindFrag *fg = bf ? (const OskScrBindFrag *)((const u8 *)osk_quest_bindings(qs) + bf->frag_off) : NULL;
            for (u32 j = 0; bf && j < bf->frag_count; j++)
                if (fg[j].kind == OSK_SCR_FK_STAGE && fg[j].index == sg[k].index) {
                    size_t o = strlen(fr);
                    snprintf(fr + o, sizeof fr - o, " runs %s", osk_script_name_str(osk_quest_vm(qs), fg[j].func_name));
                }
        }
        printf("  stage %u:%s%s\n", (unsigned)sg[k].index, fr, n ? "" : " (no static setter)");
        if (getenv("OSK_SETTERS_LOGS")) { /* log entries: flags + conditions */
            const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
            const OskRecQuestLogCond *lc = qc ? (const OskRecQuestLogCond *)osk_rec_list(qs->t.qcnd, qc->logs, 4) : NULL;
            for (u32 lg = 0; lg < sg[k].log_count; lg++) {
                const OskRecQuestLog *e = (const OskRecQuestLog *)osk_q_list(qs->t.qust, q->logs, 4) + sg[k].log_first + lg;
                printf("    log %u flags %x\n", lg, (unsigned)e->flags);
                for (u32 c = 0; lc && c < qc->logs.count; c++)
                    if (lc[c].stage == sg[k].index && lc[c].log == lg) dump_conds(qs, "log", lc[c].cond);
            }
        }
        for (u32 i = 0; i < n; i++) print_setter(st[i]);
    }
    const OskStageSetter *st[32];
    u32 n = osk_setters_find(quest, OSK_SETTER_START, st, 32);
    printf("  start:%s\n", n ? "" : " (no static starter)");
    for (u32 i = 0; i < n; i++) print_setter(st[i]);
    osk_setters_free();
    osk_quest_shutdown();
    return 0;
}

/* T-QUEST2: --scene ID: phases (start / completion conditions) and actions of one scene (debug). */
static void dump_conds(OskQuestSys *qs, const char *what, OskRecCondRef r) {
    for (u32 i = 0; i < r.count; i++) {
        const OskRecCond *c = osk_quest_cond_at(qs, r.first + i);
        if (!c) continue;
        printf("      %s cond f%u op%u %s%g p1 %08x p2 %08x run %u ref %08x alias %d%s\n", what, c->func, c->op,
               (c->flags & OSK_COND_F_USE_GLOBAL) ? "glob " : "", (c->flags & OSK_COND_F_USE_GLOBAL) ? (double)c->value.glob : (double)c->value.f,
               (unsigned)c->param1, (unsigned)c->param2, c->run_on, (unsigned)c->reference, (int)c->param3, (c->flags & OSK_COND_F_OR) ? " OR" : "");
    }
}
int osk_replay_scene(const char *data_root, u32 scene) {
    OskQuestAppConfig ac;
    osk_quest_app_default_config(&ac);
    ac.data_root = data_root;
    ac.start_game_quests = 0;
    ac.assume_loaded = 1;
    if (osk_quest_init(&ac) != OSK_OK) return -1;
    OskQuestSys *qs = osk_quest_app_sys();
    const char *tc = getenv("OSK_LIST_TRIG"); /* class name: trigger volumes running it (debug) */
    if (tc && qs->t.trig) {
        OskScriptVM *vm = osk_quest_vm(qs);
        u32 cn = osk_script_name(vm, tc);
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.trig;
        const u32 *keys = (const u32 *)((const u8 *)qs->t.trig + h->keys_offset);
        const OskRecTrig *rows = (const OskRecTrig *)((const u8 *)qs->t.trig + h->rows_offset);
        for (u32 i = 0; i < h->count; i++) {
            u32 forms[2] = {keys[i], rows[i].base};
            for (int k = 0; k < 2; k++) {
                const OskScrBindForm *bf = osk_script_bindings_find(osk_quest_bindings(qs), forms[k]);
                if (!bf) continue;
                const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)osk_quest_bindings(qs) + bf->attach_off);
                for (u32 j = 0; j < bf->attach_count; j++)
                    if (at[j].class_name == cn)
                        printf("trig %08x base %08x (%s) at (%.0f %.0f %.0f) half (%.0f %.0f %.0f) w %08x c %08x flags %x parent %08x\n", (unsigned)keys[i], (unsigned)rows[i].base,
                               k ? "base" : "ref", (double)rows[i].pos[0], (double)rows[i].pos[1], (double)rows[i].pos[2], (double)rows[i].half[0],
                               (double)rows[i].half[1], (double)rows[i].half[2], (unsigned)rows[i].world, (unsigned)rows[i].cell,
                               (unsigned)rows[i].flags, (unsigned)rows[i].enable_parent);
            }
        }
    }
    const char *ld = getenv("OSK_LIST_DOORS"); /* space (interior cell or world): DOOR rows in it or into it (debug) */
    if (ld && qs->t.door) {
        u32 sp = (u32)strtoul(ld, NULL, 16);
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
        const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
        const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
        for (u32 i = 0; i < h->count; i++)
            if (rows[i].cell == sp || rows[i].dest_cell == sp || (!rows[i].cell && rows[i].world == sp) || (!rows[i].dest_cell && rows[i].dest_world == sp))
                printf("door %08x in w %08x c %08x at (%.0f %.0f %.0f) -> door %08x w %08x c %08x flags %x\n", (unsigned)keys[i], (unsigned)rows[i].world,
                       (unsigned)rows[i].cell, (double)rows[i].pos[0], (double)rows[i].pos[1], (double)rows[i].pos[2], (unsigned)rows[i].dest_door,
                       (unsigned)rows[i].dest_world, (unsigned)rows[i].dest_cell, (unsigned)rows[i].flags);
    }
    const char *bd = getenv("OSK_DUMP_BIND"); /* form id: its script bindings (debug) */
    if (bd) {
        OskScriptVM *vm = osk_quest_vm(qs);
        const void *bind = osk_quest_bindings(qs);
        const OskScrBindForm *bf = osk_script_bindings_find(bind, (u32)strtoul(bd, NULL, 16));
        if (bf) {
            const OskScrBindAttach *at = (const OskScrBindAttach *)((const u8 *)bind + bf->attach_off);
            for (u32 j = 0; j < bf->attach_count; j++) {
                printf("attach %s alias %u\n", osk_script_name_str(vm, at[j].class_name), at[j].alias);
                const OskScrBindProp *pp = (const OskScrBindProp *)((const u8 *)bind + at[j].prop_off);
                for (u32 k = 0; k < at[j].prop_count; k++)
                    printf("   %s = type %u %08x\n", osk_script_name_str(vm, pp[k].name), pp[k].value.type, (unsigned)pp[k].value.v.u);
            }
            const OskScrBindFrag *fg = (const OskScrBindFrag *)((const u8 *)bind + bf->frag_off);
            for (u32 j = 0; j < bf->frag_count; j++)
                printf("frag kind %u index %u log %d %s.%s\n", fg[j].kind, fg[j].index, (int)fg[j].log,
                       osk_script_name_str(vm, fg[j].class_name), osk_script_name_str(vm, fg[j].func_name));
        }
    }
    /* an INFO or DIAL id: its topic, owner quest and conditions (debug) */
    const OskRecInfo *inf = qs->t.info ? (const OskRecInfo *)osk_rec_find(qs->t.info, scene) : NULL;
    const OskRecDial *dl = qs->t.dial ? (const OskRecDial *)osk_rec_find(qs->t.dial, inf ? inf->topic : scene) : NULL;
    if (inf || dl) {
        if (dl) printf("topic %08x quest %s subtype %.4s cat %u prio %g branch %08x flags %x infos %u\n", (unsigned)(inf ? inf->topic : scene),
                       osk_quest_edid(qs, dl->quest), (const char *)&dl->subtype, dl->category, (double)dl->priority, (unsigned)dl->branch,
                       (unsigned)dl->branch_flags, dl->infos.count);
        const u32 *il = dl ? osk_rec_list(qs->t.dial, dl->infos, 1) : NULL;
        for (u32 i = 0; i < (dl ? dl->infos.count : 0); i++) {
            if (inf && il[i] != scene) continue;
            const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, il[i]);
            if (!in) continue;
            printf("  info %08x flags %x speaker %08x choices %u\n", (unsigned)il[i], in->flags, (unsigned)in->speaker, in->choices.count);
            dump_conds(qs, "info", in->cond);
        }
        if (dl && !inf) { /* INFOs that offer this topic after their line (TCLT) */
            const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.info;
            const u32 *keys = (const u32 *)((const u8 *)qs->t.info + h->keys_offset);
            for (u32 r = 0; r < h->count; r++) {
                const OskRecInfo *in = (const OskRecInfo *)((const u8 *)qs->t.info + h->rows_offset + (size_t)r * h->row_size);
                const u32 *ch = (const u32 *)osk_rec_list(qs->t.info, in->choices, 1);
                for (u32 c = 0; c < in->choices.count; c++)
                    if (ch[c] == scene) printf("  offered after info %08x (topic %08x)\n", (unsigned)keys[r], (unsigned)in->topic);
            }
        }
        osk_quest_shutdown();
        return 0;
    }
    const OskRecScen *sc = qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, scene) : NULL;
    if (!sc) { printf("no scene %08x\n", (unsigned)scene); osk_quest_shutdown(); return -1; }
    int qi = osk_q_index(qs, sc->quest);
    const OskRecQuestAlias *al = qi >= 0 ? (const OskRecQuestAlias *)osk_q_list(qs->t.qust, qs->qrows[qi].aliases, 16) : NULL;
    u32 nal = qi >= 0 ? qs->qrows[qi].aliases.count : 0;
    printf("scene %08x quest %s flags %x\n", (unsigned)scene, osk_quest_edid(qs, sc->quest), (unsigned)sc->flags);
    dump_conds(qs, "scene", sc->cond);
    const OskRecScenePhase *ph = (const OskRecScenePhase *)osk_rec_list(qs->t.scen, sc->phases, 6);
    const OskRecSceneAction *a = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, sc->actions, 8);
    const OskRecList *sl = qs->t.scap ? (const OskRecList *)osk_rec_find(qs->t.scap, scene) : NULL;
    const u32 *sp = sl ? osk_rec_list(qs->t.scap, *sl, 2) : NULL;
    for (u32 p = 0; p < sc->phases.count; p++) {
        printf("  phase %u %s\n", p, osk_quest_strp(qs, ph[p].name));
        dump_conds(qs, "start", ph[p].start);
        dump_conds(qs, "done", ph[p].done);
        for (u32 k = 0; k < sc->actions.count; k++) {
            if (a[k].start_phase != p) continue;
            const char *an = "?";
            for (u32 j = 0; j < nal; j++) if ((s32)al[j].id == a[k].actor) an = osk_quest_strp(qs, al[j].name);
            printf("    action %u type %u actor %d %s phases %u-%u topic %08x flags %x timer %.1f", (unsigned)a[k].index, a[k].type, a[k].actor, an,
                   a[k].start_phase, a[k].end_phase, (unsigned)a[k].topic, (unsigned)a[k].flags, (double)a[k].timer);
            for (u32 j = 0; sp && j < sl->count; j++) if (sp[2 * j] == a[k].index) printf(" pkg %08x", (unsigned)sp[2 * j + 1]);
            printf("\n");
        }
    }
    osk_quest_shutdown();
    return 0;
}
