/* Dialogue runtime. See dialogue.h. Owner: Q2. */
#include "core/fidelity.h"
#include "dialogue/dialogue.h"

#include <osk/hash.h>
#include <osk/records_dialogue.h>
#include <osk/records_subrec.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/audio.h"
#include "core/log.h"
#include "core/profile.h"
#include "script/script_vm.h"

#define PLAYER_REF 0x14u
#define MAX_TOPLEVEL 4096
#define MAX_HELLO 512
#define MAX_BLOCKING 2048

enum { ST_IDLE, ST_SAYING, ST_CHOOSING, ST_SETTLING };
#define SETTLE_MAX 0.4f /* T-QUEST8: the most the choices wait for the script of the line just said */

static struct {
    int ok;
    OskDialogueConfig cfg;
    OskQuestSys *qs;
    const OskQuestTables *t;
    OskQuestHooks prev_hooks;
    /* precomputed topic sets (DIAL row indices) */
    u32 *toplevel, ntop;
    u32 *hello, nhello, *idle, nidle;
    u32 *blocking, nblock; /* T-QUEST2: starting topics of blocking branches (DLBR flag 0x2) */
    u32 fgreet[64], nfgreet; /* the same of force greet topics ('PFGT'): what an NPC says as it walks up (osk_dialogue_force_greet) */
    u32 rumors[64], nrumor, rumor_next; /* T-QUEST4: top-level rumour topics (RUMO), offered as one "rumors" choice */
    u32 rumor_prompt;                   /* 'STRP' offset of the first named rumour topic's prompt */
    /* conversation */
    int state;
    u32 speaker, info, topic, resp, nresp;
    const OskRecInfoResponse *resps;
    f32 left, elapsed, wait;
    OskVoice voice;
    int voice_seen_playing;
    int leaving;                        /* T-QUEST8: saying the walk-away line: the conversation ends after it */
    u32 chain[24], nchain;              /* T-QUEST8: lines the speaker went on with without a choice ("invisible continue") */
    u32 frag;                           /* T-QUEST8: ST_SETTLING: the script stack of the line's end fragment */
    f32 settle;
    u32 textless;                       /* T-QUEST8: build_choices: the first topic left out for having no player line */
    OskDialogueView view;
    char name[OSK_NAME_LEN];
    char choice_text[OSK_DIALOGUE_MAX_CHOICES][256];
    u32 choice_info[OSK_DIALOGUE_MAX_CHOICES]; /* INFO picked when the choice was listed (fallback if re-pick fails) */
    char line_text[512];                /* the response with its text tags filled in (<Alias=...>, <Global=...>) */
    /* the subtitle outside a conversation (subtitle_update): whose line it is, and its text */
    char sub_speaker[OSK_NAME_LEN];
    char sub_text[512];
    u32 sub_ref, sub_info, sub_resp;
    struct { u32 speaker, info; f32 left; } far; /* a line told to show however far its speaker is */
    struct { u32 speaker; f32 seconds; } said[8]; /* T-CHARS3: scene lines spoken since the last drain (head tracking) */
    u32 said_n;
    OskDialogueStats st;
    /* lines heard outside a conversation: scenes, barks */
    struct Speech {
        u32 speaker, info;
        const OskRecInfoResponse *r;
        u32 n, i;
        f32 left, wait;
        OskVoice voice;
        u8 scene, started; /* started: the voice is playing (the line was retimed to its clip) */
        u8 talk, bye;      /* the conversation it belongs to was left in the middle of it; bye: a goodbye comes after it */
    } speech[8];
    struct Bark { u32 sub; u32 row; s32 prio; f32 dprio; } *barks; /* topics by subtype, the weightiest first */
    u32 nbarks;
    struct { u32 speaker, sub; u8 now; } ask[8];
    u32 nask;
    struct { int on; u32 at, info, cand[24], n; } look; /* for ask[0] */
    struct { u32 info; f32 hour; } lately[128];
    u32 nlately, rnd;
    /* issue #4: a shout's words (VoicePowers): the topics by OSK_SHOUT_* (DIAL rows, -1 none) and the shouts under way */
    s32 vp_row[4];
    struct { u32 speaker, shout; f32 left; u8 out; } shouting[4]; /* out: let out (kept for a moment: no second release) */
    struct { u32 speaker, info; f32 left; OskVoice voice; } called[4]; /* shouts to be read: they have subtitles like any line */
    struct { OskVoice voice; u32 speaker; f32 up; } heard[16]; /* voices under way: each stays with its speaker */
    /* Q3: listener for scene lines */
    int have_listener;
    f32 listener[3];
    u32 listener_world, listener_cell;
    u32 activated; /* who was activated just now, 'AFAV' and all: the conversation that follows does not send it again */
} D;

static const OskRecTableHeader *hdr(const void *t) { return (const OskRecTableHeader *)t; }
static const OskRecDial *dial_row(u32 i) { return (const OskRecDial *)((const u8 *)D.t->dial + hdr(D.t->dial)->rows_offset) + i; }
static u32 dial_key(u32 i) { return ((const u32 *)((const u8 *)D.t->dial + hdr(D.t->dial)->keys_offset))[i]; }
static const OskRecInfo *info_of(u32 f) { return D.t->info ? (const OskRecInfo *)osk_rec_find(D.t->info, f) : NULL; }
static const OskRecDial *dial_of(u32 f) { return D.t->dial ? (const OskRecDial *)osk_rec_find(D.t->dial, f) : NULL; }

void osk_dialogue_default_config(OskDialogueConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->use_audio = 1;
    cfg->chars_per_second = 14.f;
    cfg->min_line_seconds = 1.5f;
    cfg->voice_pad_seconds = 0.5f; /* Skyrim GMST fGameplayVoiceFilePadding */
    cfg->scene_hearing_radius = 2800.f;
    cfg->subtitle_distance = 1250.f; /* fMaxSubtitleDistance:Interface */
}

void osk_dialogue_set_listener(const f32 pos[3], u32 world, u32 cell) {
    D.have_listener = 1;
    memcpy(D.listener, pos, sizeof D.listener);
    D.listener_world = world;
    D.listener_cell = cell;
}

/* Q3: can the player hear `speaker`? A loaded actor's own position is where it sounds from (the actor pool follows the
 * player's location), but actor_position answers for one that is merely simulated off-screen as well
 * (osk_actors_position: loaded or scheduled), so the place decides in that case too. It has to: every interior starts
 * its coordinates afresh, so a speaker left behind in another cell stands a few feet from the listener by arithmetic
 * alone and is well inside the hearing radius. C00JorrvaskrFightCrowdScene goes on once it has begun (its FightOngoing
 * stays set while the fight scene itself never runs), and its sparring was heard in every house and barrow after one
 * visit to Jorrvaskr. The quest system reports the player's own place for an actor that really is loaded, so this
 * turns nobody away who is standing there. */
static f32 listener_dist2(u32 speaker) { /* -1: elsewhere, or not there at all */
    if (!D.have_listener || speaker == PLAYER_REF) return 0.f;
    f32 p[3], at[3];
    u32 w = 0, c = 0;
    if (!speaker) return -1.f;
    if (D.cfg.actor_position) {
        const int there = D.cfg.actor_position(D.cfg.user, speaker, p);
        if (!there && osk_quest_ref_is_actor(D.qs, speaker)) return -1.f; /* neither loaded nor scheduled */
        if (!osk_quest_ref_position(D.qs, speaker, at, &w, &c)) return -1.f;
        if (!there) memcpy(p, at, sizeof p); /* a voice out of a marker or a thing: Meridia's from her beacon */
    } else if (!osk_quest_ref_position(D.qs, speaker, p, &w, &c)) {
        return -1.f;
    }
    if (D.listener_cell ? c != D.listener_cell : (c || w != D.listener_world)) return -1.f;
    f32 dx = p[0] - D.listener[0], dy = p[1] - D.listener[1], dz = p[2] - D.listener[2];
    return dx * dx + dy * dy + dz * dz;
}
static int scene_audible(u32 speaker) {
    const f32 r = D.cfg.scene_hearing_radius > 0 ? D.cfg.scene_hearing_radius : 2800.f, d2 = listener_dist2(speaker);
    return d2 >= 0.f && d2 <= r * r;
}

static f32 scene_line_hook(void *user, u32 speaker, u32 topic, u32 info);
static int line_busy_hook(void *user, u32 speaker);
static int force_greet_hook(void *user, u32 actor, u32 topic);

static int bark_topic(const OskRecDial *d) {
    /* and the miscellaneous reactions: goodbye, bumped into, trespass, stealing, assault, murder, observing a corpse,
     * time to go; a follower given orders: what is it, yes, no, never, that was all */
    static const u32 kMisc[] = {OSK_FOURCC('G', 'B', 'Y', 'E'), OSK_FOURCC('B', 'U', 'M', 'P'), OSK_FOURCC('T', 'R', 'E', 'S'),
                                OSK_FOURCC('S', 'T', 'O', 'L'), OSK_FOURCC('A', 'S', 'S', 'A'), OSK_FOURCC('M', 'U', 'R', 'D'),
                                OSK_FOURCC('O', 'B', 'S', 'V'), OSK_FOURCC('T', 'I', 'M', 'E'), OSK_FOURCC('S', 'H', 'O', 'W'), OSK_FOURCC('A', 'G', 'R', 'E'),
                                OSK_FOURCC('R', 'E', 'F', 'U'), OSK_FOURCC('M', 'R', 'E', 'F'), OSK_FOURCC('F', 'E', 'X', 'T'),
                                /* breath: sprinting, out of it, the bow's zoom begun and over, out of the water */
                                OSK_FOURCC('B', 'R', 'E', 'A'), OSK_FOURCC('O', 'U', 'T', 'B'), OSK_FOURCC('E', 'N', 'B', 'Z'), OSK_FOURCC('E', 'X', 'B', 'Z'),
                                OSK_FOURCC('L', 'W', 'B', 'S')};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kMisc); i++) if (d->subtype == kMisc[i]) return 1;
    return d->category == OSK_DIAL_CAT_COMBAT || d->category == OSK_DIAL_CAT_DETECTION || d->subtype == OSK_FOURCC('H', 'E', 'L', 'O') ||
           d->subtype == OSK_FOURCC('I', 'D', 'L', 'E');
}
static int bark_cmp(const void *a, const void *b) {
    const struct Bark *x = (const struct Bark *)a, *y = (const struct Bark *)b;
    if (x->sub != y->sub) return x->sub < y->sub ? -1 : 1;
    if (x->prio != y->prio) return x->prio > y->prio ? -1 : 1;
    if (x->dprio != y->dprio) return x->dprio > y->dprio ? -1 : 1;
    return x->row < y->row ? -1 : 1;
}

OskResult osk_dialogue_init(OskQuestSys *qs, const OskDialogueConfig *cfg) {
    osk_dialogue_shutdown();
    if (!qs) return OSK_ERR_GENERIC;
    D.qs = qs;
    D.t = osk_quest_tables(qs);
    if (cfg) D.cfg = *cfg;
    else osk_dialogue_default_config(&D.cfg);
    if (!D.t->dial || !D.t->info) { OSK_LOGW("dialogue: records.osk has no DIAL/INFO tables (re-run osk-records)"); return OSK_ERR_FORMAT; }
    u64 t0 = osk_time_us();
    u32 n = hdr(D.t->dial)->count;
    D.toplevel = (u32 *)malloc(sizeof(u32) * MAX_TOPLEVEL);
    D.hello = (u32 *)malloc(sizeof(u32) * MAX_HELLO);
    D.idle = (u32 *)malloc(sizeof(u32) * MAX_HELLO);
    D.blocking = (u32 *)malloc(sizeof(u32) * MAX_BLOCKING);
    if (!D.toplevel || !D.hello || !D.idle || !D.blocking) { osk_dialogue_shutdown(); return OSK_ERR_NOMEM; }
    for (int k = 0; k < 4; k++) D.vp_row[k] = -1;
    for (u32 i = 0; i < n; i++) {
        const OskRecDial *d = dial_row(i);
        static const u32 kVp[4] = {OSK_FOURCC('V', 'P', 'S', 'S'), OSK_FOURCC('V', 'P', 'S', 'L'), OSK_FOURCC('V', 'P', 'E', 'S'),
                                   OSK_FOURCC('V', 'P', 'E', 'L')};
        for (int k = 0; k < 4; k++)
            if (d->subtype == kVp[k] && D.vp_row[k] < 0) D.vp_row[k] = (s32)i;
        if (d->subtype == OSK_FOURCC('H', 'E', 'L', 'O') && D.nhello < MAX_HELLO) D.hello[D.nhello++] = i;
        else if (d->subtype == OSK_FOURCC('I', 'D', 'L', 'E') && D.nidle < MAX_HELLO) D.idle[D.nidle++] = i;
        else if (d->subtype == OSK_FOURCC('C', 'U', 'S', 'T') && (d->branch_flags & OSK_DIAL_BRANCH_START) && (d->branch_flags & 0x1) &&
                 D.ntop < MAX_TOPLEVEL)
            D.toplevel[D.ntop++] = i;
        /* T-QUEST2: a blocking branch's start topic takes over the conversation when it has a line for the speaker
         * (DA01: Aranea's "the Lady has sent you" before her normal topics) */
        if (d->subtype == OSK_FOURCC('C', 'U', 'S', 'T') && (d->branch_flags & OSK_DIAL_BRANCH_START) && (d->branch_flags & 0x2) &&
            D.nblock < MAX_BLOCKING)
            D.blocking[D.nblock++] = i;
        if (d->subtype == OSK_FOURCC('P', 'F', 'G', 'T') && (d->branch_flags & OSK_DIAL_BRANCH_START) && (d->branch_flags & 0x2) &&
            D.nfgreet < OSK_ARRAY_COUNT(D.fgreet))
            D.fgreet[D.nfgreet++] = i;
        /* T-QUEST4: rumour topics (RUMO top-level starts, 20 in Skyrim.esm: MS05Rumor, DA08RumorPointer, the innkeepers'
         * rumours). The player asks once ("Heard any rumors lately?"); the speaker answers with one of them. */
        if (d->subtype == OSK_FOURCC('R', 'U', 'M', 'O') && (d->branch_flags & OSK_DIAL_BRANCH_START) && (d->branch_flags & 0x1) &&
            D.nrumor < 64) {
            D.rumors[D.nrumor++] = i;
            if (!D.rumor_prompt && d->name && osk_quest_strp(qs, d->name)[0]) D.rumor_prompt = d->name;
        }
    }
    for (u32 pass = 0; pass < 2; pass++) {
        u32 k = 0;
        for (u32 i = 0; i < n; i++) {
            const OskRecDial *d = dial_row(i);
            if (!bark_topic(d) || !d->infos.count) continue;
            if (D.barks) D.barks[k] = (struct Bark){d->subtype, i, (s32)osk_quest_priority(qs, d->quest), d->priority};
            k++;
        }
        D.nbarks = k;
        if (pass == 0) D.barks = (struct Bark *)malloc(sizeof *D.barks * (k ? k : 1));
        if (!D.barks) D.nbarks = 0;
    }
    if (D.nbarks) qsort(D.barks, D.nbarks, sizeof *D.barks, bark_cmp);
    D.rnd = 0x9e3779b9u;
    /* keep the quest hooks, add ours */
    OskQuestHooks hk;
    osk_quest_sys_get_hooks(qs, &hk);
    D.prev_hooks = hk;
    hk.scene_line = scene_line_hook;
    hk.line_busy = line_busy_hook;
    hk.force_greet = force_greet_hook;
    osk_quest_sys_set_hooks(qs, &hk);
    D.ok = 1;
    OSK_LOGI("dialogue: %u topics, %u top-level, %u blocking, %u hello, %u idle (%.2f ms)", n, D.ntop, D.nblock, D.nhello, D.nidle,
             (double)(osk_time_us() - t0) / 1000.0);
    return OSK_OK;
}

void osk_dialogue_shutdown(void) {
    if (D.voice) osk_audio_stop(D.voice, 0.1f);
    free(D.toplevel);
    free(D.hello);
    free(D.idle);
    free(D.blocking);
    free(D.barks);
    memset(&D, 0, sizeof D);
}

/* ---------------------------------------------------------------- selection */
static int quest_ok(u32 quest, u32 speaker) {
    if (!quest) return 1;
    if (!osk_quest_is_running(D.qs, quest)) return 0;
    const OskRecQcnd *qc = D.t->qcnd ? (const OskRecQcnd *)osk_rec_find(D.t->qcnd, quest) : NULL;
    if (!qc || !qc->dialogue.count) return 1;
    OskCondCtx ctx = {quest, speaker, PLAYER_REF, NULL, speaker, 1, 0, NULL};
    return osk_quest_cond_eval(D.qs, qc->dialogue, &ctx);
}

static int info_ok(u32 info_form, const OskRecInfo *in, u32 quest, u32 speaker) {
    if ((in->flags & OSK_INFO_F_SAY_ONCE) && osk_quest_info_said(D.qs, info_form)) return 0;
    OskCondCtx ctx = {quest, speaker, PLAYER_REF, NULL, speaker, 1, 0, NULL};
    return osk_quest_cond_eval(D.qs, in->cond, &ctx);
}

static int said_lately(u32 info, f32 within);
static f32 game_hour(void);
static void subst(u32 info, u32 speaker, const char *text, char *out, u32 cap);
static void note_lately(u32 info);
static u32 rnd_next(void) { D.rnd = D.rnd * 1664525u + 1013904223u; return D.rnd >> 8; }
/* The first line of the topic that fits, as the game does: a line said within its reset hours is left out; when the first
 * that fits is marked Random, it and the Random lines after it that fit (up to and with the one marked Random End) are
 * drawn from by chance. */
static u32 pick_info(u32 topic, u32 speaker, const u32 *skip, u32 nskip) {
    if (!D.ok) return 0;
    const OskRecDial *d = dial_of(topic);
    if (!d || !quest_ok(d->quest, speaker)) return 0;
    const u32 *infos = osk_rec_list(D.t->dial, d->infos, 1);
    u32 cand[32], n = 0;
    for (u32 i = 0; i < d->infos.count; i++) {
        const OskRecInfo *in = info_of(infos[i]);
        if (!in) continue;
        if (n && !(in->flags & OSK_INFO_F_RANDOM)) break; /* the random group is over */
        int skipped = 0;
        for (u32 k = 0; k < nskip && !skipped; k++) skipped = skip[k] == infos[i];
        int ok = !skipped && !(in->reset_hours && said_lately(infos[i], (f32)in->reset_hours)) && info_ok(infos[i], in, d->quest, speaker);
        if (ok && !n && !(in->flags & OSK_INFO_F_RANDOM)) return infos[i];
        if (ok && n < OSK_ARRAY_COUNT(cand)) cand[n++] = infos[i];
        if (n && (in->flags & OSK_INFO_F_RANDOM_END)) break;
    }
    if (!n) return 0;
    if (n == 1) return cand[0];
    const u32 k = rnd_next() % n; /* not the one said a moment ago, if there is another */
    for (u32 i = 0; i < n; i++) if (!said_lately(cand[(k + i) % n], 0.f)) return cand[(k + i) % n];
    return cand[k];
}
u32 osk_dialogue_pick_info(u32 topic, u32 speaker) { return pick_info(topic, speaker, NULL, 0); }

static u32 pick_from_set(const u32 *set, u32 n, u32 speaker, u32 *topic_out) {
    u32 best = 0, best_topic = 0;
    s32 best_prio = -1;
    f32 best_dprio = -1e9f;
    for (u32 i = 0; i < n; i++) {
        const OskRecDial *d = dial_row(set[i]);
        s32 prio = (s32)osk_quest_priority(D.qs, d->quest);
        if (prio < best_prio || (prio == best_prio && d->priority <= best_dprio)) continue;
        u32 info = osk_dialogue_pick_info(dial_key(set[i]), speaker);
        if (!info) continue;
        best = info;
        best_topic = dial_key(set[i]);
        best_prio = prio;
        best_dprio = d->priority;
    }
    if (topic_out) *topic_out = best_topic;
    return best;
}

/* The game lists topics by their quest's priority, then the topic's own priority (PNAM), highest first; stable. */
static void sort_topics(u32 *topics, u32 n) {
    for (u32 i = 1; i < n; i++) {
        const u32 t = topics[i];
        const OskRecDial *d = dial_of(t);
        const s32 qp = d ? (s32)osk_quest_priority(D.qs, d->quest) : 0;
        const f32 dp = d ? d->priority : 0.f;
        u32 j = i;
        while (j > 0) {
            const OskRecDial *e = dial_of(topics[j - 1]);
            const s32 eq = e ? (s32)osk_quest_priority(D.qs, e->quest) : 0;
            if (eq > qp || (eq == qp && (e ? e->priority : 0.f) >= dp)) break;
            topics[j] = topics[j - 1];
            j--;
        }
        topics[j] = t;
    }
}
u32 osk_dialogue_list_topics(u32 speaker, u32 *topics, u32 cap) {
    u64 t0 = osk_time_us();
    if (!topics || !cap) return 0;
    /* Collect all matching topics and sort by quest/topic priority BEFORE truncating to cap. */
    u32 all[512];
    u32 total = 0;
    for (u32 i = 0; i < D.ntop && total < 512u; i++) {
        u32 f = dial_key(D.toplevel[i]);
        if (osk_dialogue_pick_info(f, speaker)) all[total++] = f;
    }
    sort_topics(all, total);
    u32 n = total < cap ? total : cap;
    if (n) memcpy(topics, all, n * sizeof(u32));
    /* T-QUEST4: one rumours choice: the next rumour topic (in turn, an unheard line first) with a line for the speaker */
    u32 rumor = 0, rumor_heard = 0;
    for (u32 k = 0; k < D.nrumor && n < cap && !rumor; k++) {
        u32 f = dial_key(D.rumors[(D.rumor_next + k) % D.nrumor]);
        u32 info = osk_dialogue_pick_info(f, speaker);
        if (!info) continue;
        if (!osk_quest_info_said(D.qs, info)) rumor = f;
        else if (!rumor_heard) rumor_heard = f;
    }
    if (!rumor) rumor = rumor_heard;
    if (rumor && n < cap) topics[n++] = rumor;
    u32 us = (u32)(osk_time_us() - t0);
    if (us > D.st.list_us_max) D.st.list_us_max = us;
    return n;
}

/* The quest a topic (DIAL) belongs to (0: none / unknown). */
u32 osk_dialogue_topic_quest(u32 topic) {
    const OskRecDial *d = D.ok ? dial_of(topic) : NULL;
    return d ? d->quest : 0;
}

/* A top-level topic of QUEST the speaker has a line for that has not been heard yet (0: none). */
u32 osk_dialogue_quest_topic(u32 speaker, u32 quest) {
    if (!D.ok || !speaker || !quest) return 0;
    for (u32 i = 0; i < D.ntop; i++) {
        const u32 f = dial_key(D.toplevel[i]);
        const OskRecDial *d = dial_of(f);
        if (!d || d->quest != quest) continue;
        const u32 info = osk_dialogue_pick_info(f, speaker);
        if (info && !osk_quest_info_said(D.qs, info)) return f;
    }
    return 0;
}

/* ---------------------------------------------------------------- voice */
u32 osk_dialogue_voice_type(u32 speaker) {
    if (!D.ok) return 0;
    if (speaker == PLAYER_REF) { /* issue #4: the race's voice for the player's sex (the Player NPC_ says MaleEvenToned) */
        const u32 vt = osk_quest_voice_type(D.qs, speaker);
        if (vt) return vt;
    }
    if (D.cfg.actor_traits_npc && D.t->npc) {
        u32 n = D.cfg.actor_traits_npc(D.cfg.user, speaker);
        const OskRecNpc *r = n ? (const OskRecNpc *)osk_rec_find(D.t->npc, n) : NULL;
        if (r && r->voice) return r->voice;
    }
    return osk_quest_voice_type(D.qs, speaker);
}

u64 osk_dialogue_voice_key(u32 info, u32 response_number, u32 speaker, char *path_out, u32 cap) {
    const OskRecInfo *in = info_of(info);
    if (in && !in->voice && in->shared) { info = in->shared; in = info_of(info); } /* shared info: its files */
    if (!in || !in->voice) return 0;
    /* ANAM names whose voice it is, not who may say it: Boethiah out of the mouth of the one slain for her (DA02), the Augur */
    const OskRecNpc *whose = in->speaker && D.t->npc ? (const OskRecNpc *)osk_rec_find(D.t->npc, in->speaker) : NULL;
    u32 vt = whose && whose->voice ? whose->voice : osk_dialogue_voice_type(speaker);
    const OskRecVtyp *v = vt && D.t->vtyp ? (const OskRecVtyp *)osk_rec_find(D.t->vtyp, vt) : NULL;
    if (!v) return 0;
    const char *stem = osk_quest_strd(D.qs, in->voice);
    const char *colon = strchr(stem, ':');
    if (!colon) return 0;
    char path[256];
    snprintf(path, sizeof path, "sound/voice/%.*s/%s/%s_%u.fuz", (int)(colon - stem), stem, osk_quest_strd(D.qs, v->edid), colon + 1,
             (unsigned)response_number);
    if (path_out && cap) snprintf(path_out, cap, "%s", path);
    return osk_path_key(path);
}

static void speaker_pos(u32 ref, f32 pos[3]) {
    pos[0] = pos[1] = pos[2] = 0;
    if (D.cfg.actor_position && D.cfg.actor_position(D.cfg.user, ref, pos)) return;
    u32 w, c;
    osk_quest_ref_position(D.qs, ref, pos, &w, &c);
}

static int actor_voice_pos(u32 ref, f32 up, f32 pos[3]) {
    if (D.cfg.actor_head && D.cfg.actor_head(D.cfg.user, ref, pos)) return 1;
    if (!D.cfg.actor_position || !D.cfg.actor_position(D.cfg.user, ref, pos)) return 0;
    pos[2] += up;
    return 1;
}
static void voice_pos(u32 ref, f32 up, f32 pos[3]) {
    if (actor_voice_pos(ref, up, pos)) return;
    speaker_pos(ref, pos);
    pos[2] += up;
}
/* A voice is started where its speaker stands; from then on it has to go with them. Left behind, somebody who speaks while
 * walking, or on a moving cart beside the player, was heard from where the line had begun. */
static void voice_follow(OskVoice v, u32 speaker, f32 up) {
    u32 at = 0;
    if (!v || !speaker) return;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.heard); i++)
        if (!D.heard[i].voice) { at = i; break; }
    D.heard[at].voice = v, D.heard[at].speaker = speaker, D.heard[at].up = up;
}
static void voices_update(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.heard); i++) {
        if (!D.heard[i].voice) continue;
        const int vs = osk_audio_voice_state(D.heard[i].voice);
        if (vs != OSK_VOICE_PENDING && vs != OSK_VOICE_PLAYING) { D.heard[i].voice = 0; continue; }
        f32 pos[3]; /* (one that is unloaded in mid-line keeps its last place) */
        if (actor_voice_pos(D.heard[i].speaker, D.heard[i].up, pos)) osk_audio_set_position(D.heard[i].voice, pos);
    }
}

static f32 text_seconds(const char *t) {
    f32 s = (f32)strlen(t) / (D.cfg.chars_per_second > 0 ? D.cfg.chars_per_second : 14.f);
    return s < D.cfg.min_line_seconds ? D.cfg.min_line_seconds : s;
}

/* Planned length of one response: the voice clip's real length when its key is in a mounted pack, else the text
 * estimate. */
static f32 response_seconds(u32 info, const OskRecInfoResponse *r, u32 speaker, int *by_clip, int heard) {
    u64 key = osk_dialogue_voice_key(info, r->number, speaker, NULL, 0);
    /* Never a synchronous header read on the game thread: a clip that is not resident yet is planned by its text, and
     * the line is retimed to the clip when its voice starts (speech_update). */
    (void)heard;
    f32 clip = !key ? -1.f : osk_audio_clip_duration_cached(key);
    if (by_clip) *by_clip = clip > 0;
    if (clip > 0) return clip + D.cfg.voice_pad_seconds;
    return text_seconds(osk_quest_strd(D.qs, r->text));
}

/* A response with a sound of its own (creatures: a wolf's snarl when struck) plays that in place of a voice file. */
static OskVoice play_sound(u32 sound, u32 speaker) {
    const OskSoundDesc *d = D.cfg.use_audio ? osk_audio_find_desc(sound) : NULL;
    if (!d) return 0;
    f32 pos[3] = {0, 0, 0};
    voice_pos(speaker, 60.f, pos);
    const OskVoice v = osk_audio_play_desc_once(d, pos, 1.f);
    voice_follow(v, speaker, 60.f);
    if (v) D.st.voiced_lines++;
    return v;
}
/* `scene` = a scene line: start-game scenes run all over Skyrim, so their misses outside the slice are not logged */
/* How a line sounds: its own output model, or the one of its kind of line (`p` holds that already). */
static void own_model(u32 info, OskPlayParams *p) {
    const OskRecInfoSound *s = D.t->inso ? (const OskRecInfoSound *)osk_rec_find(D.t->inso, info) : NULL;
    if (!s) return;
    p->positional = s->positional;
    p->reverb_send_enc = (u8)(s->send + 1u);
    p->atten.min_distance = s->min_distance, p->atten.max_distance = s->max_distance;
    memcpy(p->atten.curve, s->curve, sizeof p->atten.curve);
}
static OskVoice play_voice(u32 info, u32 number, u32 speaker, u64 *key_out, int scene) {
    char path[256];
    u64 key = osk_dialogue_voice_key(info, number, speaker, path, sizeof path);
    if (key_out) *key_out = key;
    if (!key) {
        D.st.voice_missing++;
        if (!scene) OSK_LOGI("dialogue: INFO %08x response %u has no voice file for speaker %08x", (unsigned)info, (unsigned)number,
                 (unsigned)speaker);
        return 0;
    }
    if (!D.cfg.use_audio) return 0;
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.category = OSK_SCAT_VOICE;
    p.priority = 200;
    p.loop = 0;
    p.positional = 1;
    /* SOMDialogue3DDefault (the default object DOP2) */
    static const u8 kSpeech[5] = {100, 50, 20, 5, 0};
    p.atten.min_distance = 70.f, p.atten.max_distance = 3000.f;
    memcpy(p.atten.curve, kSpeech, sizeof kSpeech);
    p.reverb_send_enc = 20 + 1;
    own_model(info, &p);
    voice_pos(speaker, 110.f, p.pos);
    OskVoice v = osk_audio_play(key, &p);
    voice_follow(v, speaker, 110.f);
    if (v) D.st.voiced_lines++;
    else D.st.voice_missing++;
    f32 clip = osk_audio_clip_duration_cached(key);
    if (!v && scene) return 0;
    if (speaker != PLAYER_REF)
    OSK_LOGI("dialogue: voice start %s (%.2f s) at (%.0f %.0f %.0f) -> %s", path, (double)clip, (double)p.pos[0], (double)p.pos[1],
             (double)p.pos[2], v ? "queued" : !osk_audio_clip_exists(key) ? "not in a mounted voice pack" : "rejected (out of earshot or no voice slot)");
    return v;
}

/* ---------------------------------------------------------------- a shout's words (issue #4) */
/* The VoicePowers line of topic `k` (OSK_SHOUT_*) for `speaker` shouting `shout` (GetIsVoiceType, GetEquippedShout),
 * 0 none. */
static u32 shout_line(int k, u32 speaker, u32 shout) {
    if (D.vp_row[k] < 0 || !shout) return 0;
    const OskRecDial *d = dial_row((u32)D.vp_row[k]);
    const u32 *infos = osk_rec_list(D.t->dial, d->infos, 1);
    for (u32 i = 0; i < d->infos.count; i++) {
        const OskRecInfo *in = info_of(infos[i]);
        OskCondCtx ctx = {d->quest, speaker, PLAYER_REF, NULL, speaker, 1, shout, NULL};
        if (in && in->responses.count && osk_quest_cond_eval(D.qs, in->cond, &ctx)) return infos[i];
    }
    return 0;
}
/* The shout `speaker` knows that it has words for: its NPC_'s spell list in order (a dragon: its breath first). */
static u32 known_shout(u32 speaker) {
    const u32 n = D.cfg.actor_traits_npc && D.t->npc ? D.cfg.actor_traits_npc(D.cfg.user, speaker) : 0;
    const OskRecNpc *r = n ? (const OskRecNpc *)osk_rec_find(D.t->npc, n) : NULL;
    if (r && !r->spells.count && r->template_form) r = (const OskRecNpc *)osk_rec_find(D.t->npc, r->template_form);
    const u32 *sp = r ? osk_rec_list(D.t->npc, r->spells, 1) : NULL;
    for (u32 i = 0; sp && i < r->spells.count; i++)
        if (shout_line(OSK_SHOUT_BEGIN, speaker, sp[i]) || shout_line(OSK_SHOUT_BEGIN_LONG, speaker, sp[i])) return sp[i];
    return 0;
}
/* Says the line at once, over anything (a dragon is heard across a scene), as loud as the original's dragon shouts
 * (VOCShoutDragon*: SOMStereoRad09000Linear, 800 .. 9000 units). */
static OskVoice shout_say(int k, u32 speaker, u32 shout) {
    u32 info = shout_line(k, speaker, shout);
    if (!info && speaker == PLAYER_REF) info = shout_line(k ^ 1, speaker, shout); /* the short / long one */
    const OskRecInfo *in = info ? info_of(info) : NULL;
    if (!in || !in->responses.count) return 0;
    u32 row = 0;
    if (speaker != PLAYER_REF) {
        for (u32 i = 0; i < OSK_ARRAY_COUNT(D.called); i++) {
            if (D.called[i].speaker == speaker) { row = i; break; }
            if (!D.called[i].speaker || D.called[i].left < D.called[row].left) row = i;
        }
        D.called[row].speaker = speaker, D.called[row].info = info, D.called[row].left = 2.f, D.called[row].voice = 0;
    }
    if (!D.cfg.use_audio) return 0;
    const OskRecInfoResponse *r = (const OskRecInfoResponse *)osk_rec_list(D.t->info, in->responses, 4);
    char path[256];
    const u64 key = osk_dialogue_voice_key(info, r->number, speaker, path, sizeof path);
    if (!key) return 0;
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.category = OSK_SCAT_VOICE;
    p.priority = 220;
    p.loop = 0;
    p.positional = 1;
    p.atten.min_distance = 800.f, p.atten.max_distance = 9000.f;
    static const u8 kLinear[5] = {100, 75, 50, 25, 0};
    memcpy(p.atten.curve, kLinear, sizeof kLinear);
    p.reverb_send_enc = 0 + 1; /* (that model has no NAM1: nothing goes to the room) */
    own_model(info, &p);
    voice_pos(speaker, 110.f, p.pos);
    const OskVoice v = osk_audio_play(key, &p);
    voice_follow(v, speaker, 110.f);
    if (speaker != PLAYER_REF) D.called[row].voice = v;
    if (v) D.st.voiced_lines++;
    else D.st.voice_missing++;
    static u64 missed[8]; /* a missing one once (a dragon shouts every few seconds: 87 lines a fight) */
    int seen = 0;
    if (!v) {
        for (u32 i = 0; i < 8 && !seen; i++) seen = missed[i] == key;
        if (!seen) memmove(missed + 1, missed, sizeof missed - sizeof missed[0]), missed[0] = key;
    }
    if (!seen)
        OSK_LOGI("dialogue: %s shouts %08x: %s -> %s", osk_quest_ref_name(D.qs, speaker), (unsigned)shout, path,
                 v ? "queued" : !osk_audio_clip_exists(key) ? "not in a mounted voice pack" : "rejected (out of earshot or no voice slot)");
    return v;
}
int osk_dialogue_shout_begin(u32 speaker, u32 shout) {
    if (!D.ok || !speaker) return 0;
    if (!shout || !shout_line(OSK_SHOUT_BEGIN_LONG, speaker, shout)) shout = known_shout(speaker);
    if (!shout) return 0;
    u32 at = 0;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.shouting); i++) {
        if (D.shouting[i].speaker == speaker) { at = i; break; }
        if (!D.shouting[i].speaker || D.shouting[i].left < D.shouting[at].left) at = i;
    }
    D.shouting[at].speaker = speaker, D.shouting[at].shout = shout, D.shouting[at].left = OSK_SHOUT_RELEASE_S, D.shouting[at].out = 0;
    return shout_say(OSK_SHOUT_BEGIN_LONG, speaker, shout) != 0;
}
int osk_dialogue_shout_release(u32 speaker) {
    if (!D.ok || !speaker) return 0;
    u32 shout = 0, i = 0;
    for (; i < OSK_ARRAY_COUNT(D.shouting) && D.shouting[i].speaker != speaker; i++) {}
    if (i < OSK_ARRAY_COUNT(D.shouting)) {
        if (D.shouting[i].out) return 0; /* let out a moment ago (the clip's event after the timer) */
        shout = D.shouting[i].shout, D.shouting[i].out = 1, D.shouting[i].left = 6.f; /* (longer than any breath drawn) */
    } else {
        shout = known_shout(speaker); /* let out with no beginning heard (out of reach then) */
    }
    return shout && shout_say(OSK_SHOUT_RELEASE_LONG, speaker, shout) != 0;
}
int osk_dialogue_shout_say(u32 speaker, u32 shout, int topic) {
    if (!D.ok || !speaker || !shout || topic < OSK_SHOUT_BEGIN || topic > OSK_SHOUT_RELEASE_LONG) return 0;
    return shout_say(topic, speaker, shout) != 0;
}
static void shouts_update(f32 dt) { /* a shout whose clip has no release event is let out after a moment */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.called); i++) {
        const int vs = D.called[i].speaker && D.called[i].voice ? osk_audio_voice_state(D.called[i].voice) : OSK_VOICE_NONE;
        if (vs == OSK_VOICE_PLAYING) D.called[i].left = 0.1f;
        else if ((D.called[i].left -= dt) <= 0.f) D.called[i].speaker = 0;
    }
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.shouting); i++) {
        if (!D.shouting[i].speaker || (D.shouting[i].left -= dt) > 0.f) continue;
        if (D.shouting[i].out) D.shouting[i].speaker = 0;
        else osk_dialogue_shout_release(D.shouting[i].speaker);
    }
}

/* ---------------------------------------------------------------- lines outside a conversation */
static struct Speech *speech_of(u32 speaker) {
    for (u32 i = 0; speaker && i < OSK_ARRAY_COUNT(D.speech); i++)
        if (D.speech[i].speaker == speaker) return &D.speech[i];
    return NULL;
}
static void line_emotion(u32 speaker, const OskRecInfoResponse *r) {
    osk_quest_set_line_emotion(D.qs, speaker, r ? (int)(r->emotion & 0xFFu) : -1, r ? (int)(r->emotion >> 8 & 0xFFu) : 0);
}
static u32 fragment(u32 info, u32 speaker, int kind) {
    const void *bind = osk_quest_bindings(D.qs);
    OskScriptValue arg = osk_script_obj(speaker, 0);
    const u32 f = bind ? osk_script_run_fragment_args(osk_quest_vm(D.qs), bind, info, kind, 0, &arg, 1) : 0;
    if (f) D.st.fragments++;
    return f;
}
/* The line is broken off: what its end sets off comes all the same. */
static void speech_cut(struct Speech *s) {
    const u32 speaker = s->speaker, info = s->info;
    if (!speaker) return;
    if (s->voice) osk_audio_stop(s->voice, 0.1f);
    s->speaker = 0, s->voice = 0;
    line_emotion(speaker, NULL);
    if (!s->scene) fragment(info, speaker, OSK_SCR_FK_END);
}
/* The player leaves in the middle of a line (or the game ends the conversation there). The speaker finishes the sentence
 * and the line's script runs then, as in the original: Tolfdir's last words after the vision under Saarthal set the
 * quest's next stage, and who left on them had a quest that did not go on. */
static void speech_take_line(void) {
    struct Speech *s = speech_of(D.speaker);
    for (u32 i = 0; !s && i < OSK_ARRAY_COUNT(D.speech); i++)
        if (!D.speech[i].speaker) s = &D.speech[i];
    if (!s) s = &D.speech[0];
    speech_cut(s);
    *s = (struct Speech){.speaker = D.speaker, .info = D.info, .r = D.resps, .n = D.resp + 1u, .i = D.resp, .left = D.left, .wait = D.wait,
                         .voice = D.voice, .started = (u8)D.voice_seen_playing, .talk = 1};
    D.voice = 0;
}
void osk_dialogue_settle(void) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.speech); i++)
        if (D.speech[i].talk) speech_cut(&D.speech[i]);
}
/* One person, one voice: what they can be heard saying by themselves (the greeting as the player came near, a goodbye, a line
 * of a scene) breaks off where their part in a conversation, line `info`, begins. It went on under it, and Saadia, who opens
 * with the line she also greets with, asked for news of the Alik'r twice, like an echo. That very line just goes on: broken
 * off and begun again, its first words were still heard twice. 1: it does, `on` is how far it is. */
static int speech_give_way(u32 speaker, u32 info, struct Speech *on) {
    struct Speech *s = speech_of(speaker);
    if (!s || !s->voice) return 0;
    if (s->info == info && !s->scene) {
        *on = *s;
        s->speaker = 0, s->voice = 0;
        return 1;
    }
    osk_audio_stop(s->voice, 0.05f); /* (as short as for a line that is skipped: the next one starts now) */
    s->voice = 0;
    speech_cut(s);
    return 0;
}
static void speech_say(struct Speech *s) {
    const OskRecInfoResponse *r = &s->r[s->i];
    line_emotion(s->speaker, r);
    s->left = response_seconds(s->info, r, s->speaker, NULL, 1);
    s->wait = 0.f;
    s->started = 0;
    s->voice = D.state != ST_IDLE ? 0
             : r->sound ? play_sound(r->sound, s->speaker) : play_voice(s->info, r->number, s->speaker, NULL, 1);
}
static void speech_start(u32 speaker, u32 info, const OskRecInfoResponse *r, u32 n, int scene) {
    struct Speech *s = speech_of(speaker);
    for (u32 i = 0; !s && i < OSK_ARRAY_COUNT(D.speech); i++)
        if (!D.speech[i].speaker) s = &D.speech[i];
    if (!s) s = &D.speech[0];
    speech_cut(s);
    *s = (struct Speech){.speaker = speaker, .info = info, .r = r, .n = n, .scene = (u8)scene};
    speech_say(s);
}
static void speech_update(f32 dt) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.speech); i++) {
        struct Speech *s = &D.speech[i];
        if (!s->speaker) continue;
        const int vs = s->voice ? osk_audio_voice_state(s->voice) : OSK_VOICE_NONE;
        if (vs == OSK_VOICE_PLAYING && !s->started) { /* the voice began: the line lasts its clip (+ padding) from now */
            s->started = 1;
            const f32 clip = osk_audio_clip_duration_cached(osk_dialogue_voice_key(s->info, s->r[s->i].number, s->speaker, NULL, 0));
            if (clip > 0.f) {
                s->left = clip + D.cfg.voice_pad_seconds;
                osk_trace("voice", "%08X info %08X response %u clip %.2fs", (unsigned)s->speaker, (unsigned)s->info, s->i, (double)clip);
            } else osk_fid_note("fallback", "dialogue.line_text_estimate");
        }
        /* the clip is still loading: the line starts when its voice does (scene actions wait on osk_dialogue_speaking) */
        if (vs == OSK_VOICE_PENDING && s->wait < (s->scene ? 2.f : 1.f)) s->wait += dt;
        else s->left -= dt;
        if (s->left > 0.f) continue;
        if (!s->started) osk_fid_note("fallback", s->voice ? "dialogue.voice_never_started" : "dialogue.line_unvoiced");
        const int gone = !s->scene && osk_quest_ref_disabled(D.qs, s->speaker) == 1; /* (sent away by the line's own script: the rest stays unsaid) */
        if (++s->i < s->n && !gone) { speech_say(s); continue; }
        const u32 speaker = s->speaker, info = s->info;
        const int bye = s->bye;
        s->speaker = 0;
        if (D.state == ST_IDLE || D.speaker != speaker) line_emotion(speaker, NULL);
        if (!s->scene) fragment(info, speaker, OSK_SCR_FK_END);
        if (bye && !gone) osk_dialogue_bark(speaker, OSK_FOURCC('G', 'B', 'Y', 'E'), 1);
    }
}
/* The original's rule for general subtitles (0x892ab0, 0x893220): of everybody being heard, whatever makes them speak, one
 * line shows: one that is told to show (Force Subtitle) before the others, then the nearest speaker's, and that one only
 * within fMaxSubtitleDistance. The player's own voice has none. */
struct Sub { u32 who, info, resp; const OskRecInfoResponse *r; f32 d2; int forced; };
static void subtitle_try(struct Sub *b, u32 who, u32 info, const OskRecInfoResponse *r, u32 resp, int called) {
    const char *text = who && who != PLAYER_REF ? osk_quest_strd(D.qs, r[resp].text) : "";
    if (!text[strspn(text, " ")]) return; /* nobody, or a cough, a sigh */
    const OskRecInfo *in = info_of(info);
    const int forced = in && (in->flags & OSK_INFO_F_FORCE_SUBTITLE);
    const f32 d2 = listener_dist2(who), reach = D.cfg.subtitle_distance > 0 ? D.cfg.subtitle_distance : 1250.f;
    if (!forced && (d2 < 0.f || d2 > reach * reach)) return;
    /* (a shout goes over what its speaker was saying) */
    if (b->who && !(called && b->who == who) && (forced < b->forced || (forced == b->forced && d2 >= b->d2))) return;
    *b = (struct Sub){who, info, resp, r + resp, d2, forced};
}
static void subtitle_update(void) {
    struct Sub b = {0};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.speech); i++)
        if (D.speech[i].speaker) subtitle_try(&b, D.speech[i].speaker, D.speech[i].info, D.speech[i].r, D.speech[i].i, 0);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.called); i++)
        if (D.called[i].speaker) subtitle_try(&b, D.called[i].speaker, D.called[i].info, (const OskRecInfoResponse *)osk_rec_list(D.t->info, info_of(D.called[i].info)->responses, 4), 0, 1);
    if (D.far.speaker && !b.forced) {
        const OskRecInfo *in = info_of(D.far.info);
        if (in && !in->responses.count && in->shared) in = info_of(in->shared);
        if (in && in->responses.count) b.who = D.far.speaker, b.info = D.far.info, b.resp = 0, b.r = (const OskRecInfoResponse *)osk_rec_list(D.t->info, in->responses, 4);
    }
    if (b.who == D.sub_ref && b.info == D.sub_info && b.resp == D.sub_resp) return;
    D.sub_ref = b.who, D.sub_info = b.info, D.sub_resp = b.resp;
    D.sub_text[0] = 0, D.sub_speaker[0] = 0;
    if (!b.who) return;
    subst(b.info, b.who, osk_quest_strd(D.qs, b.r->text), D.sub_text, sizeof D.sub_text);
    snprintf(D.sub_speaker, sizeof D.sub_speaker, "%s", osk_quest_ref_short_name(D.qs, b.who));
}
u32 osk_dialogue_line(u32 ref, u32 *subtype) {
    const struct Speech *s = ref ? speech_of(ref) : NULL;
    const OskRecInfo *in = s ? info_of(s->info) : NULL;
    const OskRecDial *d = in ? dial_of(in->topic) : NULL;
    if (subtype) *subtype = d ? d->subtype : 0;
    return in ? s->info : 0;
}
int osk_dialogue_speaking(u32 ref) { return speech_of(ref) != NULL; }
int osk_dialogue_emotion(u32 ref, int *type, int *value) { return D.ok && ref && osk_quest_line_emotion(D.qs, ref, type, value); }

static f32 game_hour(void) { return osk_quest_global(D.qs, 0x00000039u) * 24.f; } /* GameDaysPassed */
static int said_lately(u32 info, f32 within) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.lately); i++)
        if (D.lately[i].info == info && (within <= 0.f || game_hour() - D.lately[i].hour < within)) return 1;
    return 0;
}

int osk_dialogue_bark(u32 speaker, u32 subtype, int now) {
    /* the game has them complain about being bumped into: a small bump, unless it said more (osk_quest_actor_bumped) */
    if (D.ok && subtype == OSK_FOURCC('B', 'U', 'M', 'P')) osk_quest_actor_bump_noted(D.qs, speaker, PLAYER_REF);
    if (!D.ok || !D.nbarks || !speaker || D.state != ST_IDLE || !scene_audible(speaker)) return 0;
    const struct Speech *s = speech_of(speaker);
    if (s && (!now || s->scene)) return 0;
    for (u32 i = 0; i < D.nask; i++)
        if (D.ask[i].speaker == speaker) {
            if (!now || (i == 0 && speaker != PLAYER_REF)) return 0;
            if (i == 0) D.look.on = 0;
            D.ask[i].sub = subtype, D.ask[i].now = 1;
            return 1;
        }
    u32 at = D.nask;
    if (speaker == PLAYER_REF && at > 1) { /* the player's own cry goes with the blow: before all that wait */
        at = 1;
        if (D.nask == OSK_ARRAY_COUNT(D.ask)) D.nask--;
        memmove(&D.ask[2], &D.ask[1], sizeof D.ask[0] * (D.nask - 1u));
    } else if (at == OSK_ARRAY_COUNT(D.ask)) return 0;
    D.ask[at].speaker = speaker, D.ask[at].sub = subtype, D.ask[at].now = (u8)now;
    D.nask++;
    return 1;
}
static void bark_done(void) {
    D.look.on = 0;
    if (D.nask) memmove(&D.ask[0], &D.ask[1], sizeof D.ask[0] * --D.nask);
}
static void bark_say(u32 speaker, u32 info) {
    const OskRecInfo *in = info_of(info), *src = in;
    if (!in->responses.count && in->shared && info_of(in->shared)) src = info_of(in->shared);
    const struct Speech *s = speech_of(speaker);
    if (D.state != ST_IDLE || !scene_audible(speaker) || !src->responses.count || (s && s->scene)) return;
    note_lately(info);
    if (in->flags & OSK_INFO_F_SAY_ONCE) osk_quest_note_dialogue(D.qs, 0, info);
    const OskRecInfoResponse *r = (const OskRecInfoResponse *)osk_rec_list(D.t->info, src->responses, 4);
    fragment(info, speaker, OSK_SCR_FK_BEGIN);
    if (D.nask && D.ask[0].sub == OSK_FOURCC('H', 'E', 'L', 'O')) D.st.hellos++, osk_quest_story_hello(D.qs, 0, speaker, PLAYER_REF); /* 'AHEL' */
    speech_start(speaker, info, r, src->responses.count, 0);
    D.st.barks++;
    if (speaker == PLAYER_REF) return; /* (a breath a second while sprinting: no heads turn, no line in the log) */
    const u32 w = D.said_n < 8 ? D.said_n++ : 7;
    D.said[w].speaker = speaker, D.said[w].seconds = speech_of(speaker)->left;
    OSK_LOGI("dialogue: %s says \"%s\" (%08x, sound %08x -> voice %08x)", osk_quest_ref_name(D.qs, speaker), osk_quest_strd(D.qs, r->text), (unsigned)info,
             (unsigned)r->sound, (unsigned)speech_of(speaker)->voice);
}
/* Looks on for the line asked for first, for a moment. The weightiest topic with a line that fits has it; of lines that
 * are marked so, one of those that fit by chance. */
static void bark_look(void) {
    if (!D.nask) return;
    if (D.state != ST_IDLE) { D.nask = 0, D.look.on = 0; return; }
    const u64 until = osk_quest_sys_repeatable(D.qs) ? ~0ull : osk_time_us() + OSK_DIALOGUE_BARK_US;
    const u32 speaker = D.ask[0].speaker, sub = D.ask[0].sub;
    if (!D.look.on) {
        u32 lo = 0, hi = D.nbarks;
        while (lo < hi) {
            const u32 m = (lo + hi) / 2;
            if (D.barks[m].sub < sub) lo = m + 1;
            else hi = m;
        }
        D.look.on = 1, D.look.at = lo, D.look.info = 0, D.look.n = 0;
    }
    while (D.look.at < D.nbarks && D.barks[D.look.at].sub == sub) {
        const OskRecDial *d = dial_row(D.barks[D.look.at].row);
        const u32 *infos = osk_rec_list(D.t->dial, d->infos, 1);
        int end = D.look.info == 0 && !quest_ok(d->quest, speaker);
        while (!end && D.look.info < d->infos.count) {
            const u32 f = infos[D.look.info++];
            const OskRecInfo *in = info_of(f);
            if (in && !(in->reset_hours && said_lately(f, (f32)in->reset_hours)) && info_ok(f, in, d->quest, speaker)) {
                D.look.cand[D.look.n++] = f;
                end = !(in->flags & OSK_INFO_F_RANDOM) || D.look.n == OSK_ARRAY_COUNT(D.look.cand);
            }
            if (in && D.look.n && (in->flags & OSK_INFO_F_RANDOM_END)) end = 1;
            if (osk_time_us() > until) { if (end) break; return; }
        }
        if (D.look.n) break;
        D.look.at++, D.look.info = 0;
        if (osk_time_us() > until) return;
    }
    if (D.look.n) { /* not the one that was said a moment ago, if there is another */
        D.rnd = D.rnd * 1664525u + 1013904223u;
        u32 k = (D.rnd >> 8) % D.look.n, at = k;
        for (u32 i = 0; i < D.look.n; i++)
            if (!said_lately(D.look.cand[(k + i) % D.look.n], 0.f)) { at = (k + i) % D.look.n; break; }
        bark_say(speaker, D.look.cand[at]);
    } else {
        D.st.barks_none++;
#ifdef OSK_HOST
        if (getenv("OSK_HELLO_TEST")) OSK_LOGI("dialogue: %s has no %.4s", osk_quest_ref_name(D.qs, speaker), (const char *)&sub);
#endif
    }
    bark_done();
}

/* ---------------------------------------------------------------- conversation */
static u32 info_quest(u32 info) {
    const OskRecInfo *in = info_of(info);
    const OskRecDial *d = in ? dial_of(in->topic) : NULL;
    return d ? d->quest : 0;
}
static void subst(u32 info, u32 speaker, const char *text, char *out, u32 cap) {
    osk_quest_subst_text(D.qs, info_quest(info), speaker, text ? text : "", out, cap);
    static const char tag[] = "<CrimeGold>";
    char *at = D.cfg.crime_gold && cap ? strstr(out, tag) : NULL;
    if (!at) return;
    char rest[512], num[16];
    snprintf(rest, sizeof rest, "%s", at + sizeof tag - 1u);
    snprintf(num, sizeof num, "%d", (int)D.cfg.crime_gold(D.cfg.user, speaker));
    snprintf(at, cap - (u32)(at - out), "%s%s", num, rest);
}
static void note_lately(u32 info) {
    D.lately[D.nlately % OSK_ARRAY_COUNT(D.lately)].info = info;
    D.lately[D.nlately++ % OSK_ARRAY_COUNT(D.lately)].hour = game_hour();
}
/* ---- speech checks ---- */
static int has_tag(const char *s, const char *tag) { /* tag in lower case */
    for (; *s; s++) {
        u32 i = 0;
        while (tag[i] && (s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]) == tag[i]) i++;
        if (!tag[i]) return 1;
    }
    return 0;
}
/* What the conditions of an INFO ask of the player's speech: a kind (0 none), and the skill */
static int info_check(const OskRecInfo *in, s32 *skill) {
    const OskRecTableHeader *h = hdr(D.t->cndp);
    if (!h || !in || (u64)in->cond.first + in->cond.count > h->count) return OSK_QSPEECH_NONE;
    const OskRecCond *c = (const OskRecCond *)((const u8 *)h + h->rows_offset) + in->cond.first;
    int kind = OSK_QSPEECH_NONE;
    for (u32 i = 0; i < in->cond.count; i++) {
        const f32 v = c[i].flags & OSK_COND_F_USE_GLOBAL ? osk_quest_global(D.qs, c[i].value.glob) : c[i].value.f;
        const int least = c[i].op == OSK_COND_GE || c[i].op == OSK_COND_GT, is1 = c[i].op == OSK_COND_EQ && v == 1.f;
        if (c[i].func == OSK_CF_GET_BRIBE_SUCCESS && is1) return OSK_QSPEECH_BRIBE;
        if (c[i].func == OSK_CF_GET_INTIMIDATE_SUCCESS && is1) return OSK_QSPEECH_INTIMIDATE;
        if (c[i].func == OSK_CF_GET_ACTOR_VALUE && c[i].param1 == 17u && least) kind = OSK_QSPEECH_PERSUADE, *skill = (s32)(v + 0.5f);
        if (c[i].func == OSK_CF_GET_EQUIPPED && c[i].param1 == 0xF759Cu && is1) kind = OSK_QSPEECH_PERSUADE; /* TGAmuletofArticulationList */
    }
    return kind;
}
int osk_dialogue_check(u32 topic, u32 info, u32 speaker, OskDialogueCheck *out) {
    OskDialogueCheck k;
    memset(&k, 0, sizeof k);
    const OskRecDial *d = D.ok ? dial_of(topic) : NULL;
    const OskRecInfo *in = d ? info_of(info) : NULL;
    if (in) {
        /* the player's line says so ("(Persuade)"); in a translation the conditions still tell, but for a brawl */
        const char *p = osk_quest_strp(D.qs, in->prompt ? in->prompt : d->name);
        k.kind = !strchr(p, '(') ? 0 : has_tag(p, "(persuade") ? OSK_QSPEECH_PERSUADE : has_tag(p, "(intimidate") ? OSK_QSPEECH_INTIMIDATE
               : has_tag(p, "(brawl") ? OSK_QSPEECH_BRAWL : has_tag(p, "<bribecost>") || has_tag(p, "(bribe") ? OSK_QSPEECH_BRIBE : OSK_QSPEECH_NONE;
        if (!k.kind) { /* the intimidation and bribe topics of the favour dialogue */
            if (d->subtype == OSK_FOURCC('I', 'N', 'T', 'I')) k.kind = OSK_QSPEECH_INTIMIDATE;
            if (d->subtype == OSK_FOURCC('B', 'R', 'I', 'B')) k.kind = OSK_QSPEECH_BRIBE;
        }
        const u32 *infos = osk_rec_list(D.t->dial, d->infos, 1);
        s32 skill = 0;
        const int mine = info_check(in, &skill);
        k.tested = mine && (!k.kind || mine == k.kind);
        if (!k.kind) k.kind = (u8)mine;
        for (u32 i = 0; i < d->infos.count && !k.tested; i++) { /* the answer to a failed try has no test of its own */
            const int other = infos[i] == info ? 0 : info_check(info_of(infos[i]), &skill);
            if (!other || (k.kind && other != k.kind)) continue;
            k.kind = (u8)other, k.tested = 1;
        }
        if (k.kind == OSK_QSPEECH_PERSUADE) k.need = skill, k.passes = !k.tested || mine == OSK_QSPEECH_PERSUADE;
        if (k.kind == OSK_QSPEECH_BRIBE) k.need = osk_quest_bribe_cost(D.qs, speaker), k.passes = (u8)osk_quest_bribe_succeeds(D.qs, speaker);
        if (k.kind == OSK_QSPEECH_INTIMIDATE) k.passes = !k.tested || osk_quest_intimidate_succeeds(D.qs, speaker);
        if (k.kind == OSK_QSPEECH_BRAWL) k.passes = 1;
    }
    if (out) *out = k;
    return k.kind;
}

static void start_response(const struct Speech *on) { /* on: it is being said already (speech_give_way) */
    const OskRecInfoResponse *r = &D.resps[D.resp];
    line_emotion(D.speaker, r);
    D.view.emotion = (int)(r->emotion & 0xFFu);
    D.view.emotion_value = (int)(r->emotion >> 8 & 0xFFu);
    subst(D.info, D.speaker, osk_quest_strd(D.qs, r->text), D.line_text, sizeof D.line_text);
    D.view.line = D.line_text;
    D.left = response_seconds(D.info, r, D.speaker, &D.view.line_timed_by_clip, 1);
    D.view.line_seconds = D.left;
    if (D.view.line_timed_by_clip) D.st.timed_by_clip++;
    else D.st.timed_by_text++;
    D.elapsed = 0;
    D.wait = 0;
    if (D.voice) osk_audio_stop(D.voice, 0.05f);
    D.view.turn++;
    if (on) {
        D.voice = on->voice, D.left = on->left, D.wait = on->wait;
        D.view.voice_key = osk_dialogue_voice_key(D.info, r->number, D.speaker, NULL, 0);
    } else {
        D.voice = play_voice(D.info, r->number, D.speaker, &D.view.voice_key, r->sound != 0);
        if (!D.voice && r->sound) D.voice = play_sound(r->sound, D.speaker);
    }
    D.voice_seen_playing = on && on->started;
    D.view.voice_playing = D.voice != 0;
    D.view.voice_state = on ? osk_audio_voice_state(D.voice) : D.voice ? OSK_VOICE_PENDING : OSK_VOICE_NONE;
    D.st.lines++;
}

/* T-QUEST8: a topic without a line for the player (no FULL, no RNAM prompt) is never a choice: the speaker goes on to it
 * by itself ("invisible continue") or it is what happens when the player walks away. 1000 INFOs of Skyrim.esm link to
 * one; they used to be listed under their editor ids. */
static u32 s_heard[512]; /* the last INFOs said */
static u32 s_heard_at;
static int heard(u32 info) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_heard); i++)
        if (s_heard[i] == info) return 1;
    return 0;
}
static void build_choices(const u32 *topics, u32 n) {
    D.view.nchoices = 0;
    D.textless = 0;
    for (u32 i = 0; i < n && D.view.nchoices < OSK_DIALOGUE_MAX_CHOICES; i++) {
        u32 info = osk_dialogue_pick_info(topics[i], D.speaker);
        if (!info) continue;
        const OskRecInfo *in = info_of(info);
        const OskRecDial *d = dial_of(topics[i]);
        const char *p = in && in->prompt ? osk_quest_strp(D.qs, in->prompt) : d ? osk_quest_strp(D.qs, d->name) : "";
        if (!p[0] && d && d->subtype == OSK_FOURCC('R', 'U', 'M', 'O') && D.rumor_prompt) p = osk_quest_strp(D.qs, D.rumor_prompt);
        if (!p[0]) { if (!D.textless) D.textless = topics[i]; continue; }
        u32 dup = 0;
        for (u32 j = 0; j < D.view.nchoices && !dup; j++) dup = D.view.choice_topic[j] == topics[i];
        if (dup) continue;
        u32 k = D.view.nchoices++;
        subst(info, D.speaker, p, D.choice_text[k], sizeof D.choice_text[k]);
        D.view.choices[k] = D.choice_text[k];
        D.view.choice_topic[k] = topics[i];
        D.choice_info[k] = info;
        D.view.choice_new[k] = (u8)!heard(info);
        D.view.choice_script[k] = (u8)(osk_quest_bindings(D.qs) && osk_script_bindings_find(osk_quest_bindings(D.qs), info));
        osk_dialogue_check(topics[i], info, D.speaker, &D.view.choice_check[k]);
    }
    D.view.selected = 0;
    D.st.topics_listed += D.view.nchoices;
}

static int say(u32 topic, u32 info);
/* The topic that is said when the player walks away from line `info` (INFO TWAT), 0 if it has none. */
static u32 walk_away_topic(u32 info) {
    const u32 *v = D.t->fsub ? osk_rec_fsub(D.t->fsub, info, OSK_FOURCC('T', 'W', 'A', 'T'), OSK_FSUB_NO_SCOPE, 0) : NULL;
    return v ? *v : 0;
}
static void enter_choosing(const OskRecInfo *last) {
    u32 topics[OSK_DIALOGUE_MAX_CHOICES];
    u32 n = 0;
    if (last) {
        const u32 *c = osk_rec_list(D.t->info, last->choices, 1);
        /* ("walk away invisible in menu": Boethiah's cultist offered an "(Invisible Walk Away)" to choose) */
        const u32 hidden = last->flags & OSK_INFO_F_WALK_AWAY_INVIS ? walk_away_topic(D.info) : 0;
        for (u32 i = 0; i < last->choices.count && n < OSK_DIALOGUE_MAX_CHOICES; i++)
            if (!hidden || c[i] != hidden) topics[n++] = c[i];
    }
    build_choices(topics, n);
    if (!D.view.nchoices && D.textless) { /* only topics the player has no line for: the speaker goes on */
        u32 info = osk_dialogue_pick_info(D.textless, D.speaker);
        if (info && say(D.textless, info)) return;
    }
    /* a line that has choices of its own offers those and nothing else; the top-level topics come back after a line without
     * any (TESV.exe 6752b0: the INFO's linked topics, else all of them). With everything listed, Serana's "Hey, so... before
     * we go in there..." could be left for small talk, and the gate of Castle Volkihar stayed shut for good */
    if (!D.view.nchoices) {
        u32 all[OSK_DIALOGUE_MAX_CHOICES];
        build_choices(all, osk_dialogue_list_topics(D.speaker, all, OSK_DIALOGUE_MAX_CHOICES));
    }
    if (!D.view.nchoices) { osk_dialogue_end(); return; }
    D.state = ST_CHOOSING;
    line_emotion(D.speaker, NULL);
    D.view.emotion = -1, D.view.emotion_value = 0;
    D.view.speaking = 0;
    D.view.line = "";
    D.view.turn++;
}

static int say(u32 topic, u32 info) {
    const OskRecInfo *in = info_of(info);
    if (!in) return 0;
    struct Speech so_far = {0};
    const int on = speech_give_way(D.speaker, info, &so_far);
    for (u32 k = 0; k < D.nrumor; k++) /* T-QUEST4: the next ask starts after this rumour */
        if (dial_key(D.rumors[k]) == topic) { D.rumor_next = (k + 1) % D.nrumor; break; }
    const OskRecInfo *src = in;
    if (!in->responses.count && in->shared) { const OskRecInfo *sh = info_of(in->shared); if (sh) src = sh; }
    if (!heard(info)) s_heard[s_heard_at++ % OSK_ARRAY_COUNT(s_heard)] = info;
    note_lately(info);
    D.view.line_flags = in->flags;
    D.info = info;
    D.topic = topic;
    D.resps = (const OskRecInfoResponse *)osk_rec_list(D.t->info, src->responses, 4);
    D.nresp = src->responses.count;
    D.resp = on ? so_far.i : 0;
    D.state = ST_SAYING;
    D.view.speaking = 1;
    OSK_LOGI("dialogue: %s (%08x) to the player: %08x of %08x%s", D.name, (unsigned)D.speaker, (unsigned)info, (unsigned)topic, on ? ", said already: it goes on" : "");
    D.view.info = info;
    D.view.topic = topic;
    D.view.nchoices = 0;
    osk_quest_note_dialogue(D.qs, D.speaker, info);
    const void *bind = osk_quest_bindings(D.qs);
    if (bind && !on) {
        OskScriptValue arg = osk_script_obj(D.speaker, 0);
        if (osk_script_run_fragment_args(osk_quest_vm(D.qs), bind, info, OSK_SCR_FK_BEGIN, 0, &arg, 1)) D.st.fragments++;
    }
    if (!D.nresp) { D.view.line = ""; D.view.emotion = -1; line_emotion(D.speaker, NULL); D.left = 0.1f; D.view.turn++; return 1; }
    start_response(on ? &so_far : NULL);
    return 1;
}

/* the line is over and its script has run: the next line, the end, or the player's choices */
static void go_on(const OskRecInfo *in) {
    /* T-QUEST8: "invisible continue": the speaker goes on with the linked topic without a choice -- goodbye lines too
     * (Skjor: "Farkas will be your Shield-Sibling", then the line whose fragment sends the player off) */
    if (in && (in->flags & OSK_INFO_F_INVIS_CONTINUE)) {
        /* each line once: a topic that goes on with itself is said from top to bottom (the courier's deliveries) */
        const u32 *c = osk_rec_list(D.t->info, in->choices, 1);
        if (D.nchain < sizeof D.chain / sizeof D.chain[0]) D.chain[D.nchain++] = D.info;
        for (u32 i = 0; i < in->choices.count && D.nchain < sizeof D.chain / sizeof D.chain[0]; i++) {
            u32 next = pick_info(c[i], D.speaker, D.chain, D.nchain);
            if (next && say(c[i], next)) return;
        }
    }
    D.nchain = 0;
    if (in && (in->flags & OSK_INFO_F_GOODBYE)) { osk_dialogue_end(); return; }
    enter_choosing(in);
}
static void line_finished(void) {
    const OskRecInfo *in = info_of(D.info);
    D.state = ST_SETTLING; /* (said to its end: nothing is left for osk_dialogue_end to finish) */
    D.frag = 0;
    const void *bind = osk_quest_bindings(D.qs);
    if (bind) {
        OskScriptValue arg = osk_script_obj(D.speaker, 0);
        D.frag = osk_script_run_fragment_args(osk_quest_vm(D.qs), bind, D.info, OSK_SCR_FK_END, 0, &arg, 1);
        if (D.frag) D.st.fragments++;
    }
    if (D.leaving || (in && (in->flags & OSK_INFO_F_GOODBYE) && !(in->flags & OSK_INFO_F_INVIS_CONTINUE))) { osk_dialogue_end(); return; }
    /* T-QUEST8: the script runs first: what the player can say next depends on the stage it sets ("Narfi is dead" was
     * offered again, and paid twice, in Nazir's contracts) */
    if (D.frag) { D.settle = SETTLE_MAX; return; }
    go_on(in);
}

/* T-QUEST8: the player leaves (Cancel). A line with a walk-away topic (INFO flag 0x80) gets that topic's answer, and its
 * fragments run, before the conversation ends (Vilkas outside Jorrvaskr: ignoring him still starts the next stage). */
void osk_dialogue_leave(void) {
    const OskRecInfo *in = D.state != ST_IDLE && !D.leaving ? info_of(D.info) : NULL;
    if (in && (in->flags & OSK_INFO_F_WALK_AWAY)) {
        const u32 away = walk_away_topic(D.info), said = away ? osk_dialogue_pick_info(away, D.speaker) : 0;
        if (said) {
            if (D.voice) { osk_audio_stop(D.voice, 0.05f); D.voice = 0; }
            if (D.state == ST_SAYING) fragment(D.info, D.speaker, OSK_SCR_FK_END);
            D.leaving = 1;
            if (say(away, said)) return;
        }
        const u32 *c = osk_rec_list(D.t->info, in->choices, 1);
        for (u32 i = away ? 0 : in->choices.count; i-- > 0;) { /* (data without TWAT: the one without a line for the player) */
            const OskRecDial *d = dial_of(c[i]);
            u32 next = d && !osk_quest_strp(D.qs, d->name)[0] ? osk_dialogue_pick_info(c[i], D.speaker) : 0;
            const OskRecInfo *ni = next ? info_of(next) : NULL;
            if (!ni || (ni->prompt && osk_quest_strp(D.qs, ni->prompt)[0])) continue;
            if (D.voice) { osk_audio_stop(D.voice, 0.05f); D.voice = 0; }
            if (D.state == ST_SAYING) fragment(D.info, D.speaker, OSK_SCR_FK_END);
            D.leaving = 1;
            if (say(c[i], next)) return;
        }
    }
    const u32 who = D.state != ST_IDLE ? D.speaker : 0;
    osk_dialogue_end();
    struct Speech *s = speech_of(who);
    if (s && s->talk) s->bye = !(in && in->flags & OSK_INFO_F_GOODBYE); /* once the sentence is over */
    else if (who) osk_dialogue_bark(who, OSK_FOURCC('G', 'B', 'Y', 'E'), 1); /* "Farewell." as the player turns away */
}

void osk_dialogue_activated(u32 actor) { D.activated = actor; }
int osk_dialogue_begin(u32 actor) {
    if (!D.ok || !actor) return 0;
    if (D.state != ST_IDLE) osk_dialogue_end();
    osk_dialogue_settle(); /* what the line left in the middle sets off comes before the next conversation */
    if (D.activated != actor && !osk_quest_is_talking_activator(D.qs, actor)) osk_quest_story_activate_actor(D.qs, 0, actor); /* 'AFAV': the player came up to them */
    D.activated = 0;
    memset(&D.view, 0, sizeof D.view);
    D.view.emotion = -1;
    D.speaker = actor;
    osk_quest_set_talking(D.qs, actor);
    snprintf(D.name, sizeof D.name, "%s", osk_quest_ref_name(D.qs, actor));
    D.view.active = 1;
    D.view.speaker = actor;
    D.view.speaker_name = D.name;
    D.view.line = "";
    D.st.conversations++;
    OskStoryEvent ev = {OSK_FOURCC('A', 'D', 'I', 'A'), PLAYER_REF, actor, osk_quest_player_location(D.qs), 0, 0, 0, 0};
    osk_quest_story_event(D.qs, &ev);
    u64 t0 = osk_time_us();
    u32 topic = 0;
    u32 info = pick_from_set(D.blocking, D.nblock, actor, &topic); /* T-QUEST2: a blocking topic replaces the greeting */
    if (!info) info = pick_from_set(D.hello, D.nhello, actor, &topic);
    if (!info) info = pick_from_set(D.idle, D.nidle, actor, &topic);
    u32 us = (u32)(osk_time_us() - t0);
    if (us > D.st.pick_us_max) D.st.pick_us_max = us;
    if (info && say(topic, info)) return 1;
    D.st.greetings_missing++;
    enter_choosing(NULL);
    if (D.state == ST_IDLE) OSK_LOGI("dialogue: %08x has nothing to say", (unsigned)actor);
    return D.state != ST_IDLE;
}

int osk_dialogue_begin_topic(u32 actor, u32 topic) {
    u32 info = D.ok && topic ? osk_dialogue_pick_info(topic, actor) : 0;
    if (!info) return osk_dialogue_begin(actor);
    if (D.state != ST_IDLE) osk_dialogue_end();
    osk_dialogue_settle();
    memset(&D.view, 0, sizeof D.view);
    D.view.emotion = -1;
    D.speaker = actor;
    osk_quest_set_talking(D.qs, actor);
    snprintf(D.name, sizeof D.name, "%s", osk_quest_ref_name(D.qs, actor));
    D.view.active = 1;
    D.view.speaker = actor;
    D.view.speaker_name = D.name;
    D.view.line = "";
    D.st.conversations++;
    OskStoryEvent ev = {OSK_FOURCC('A', 'D', 'I', 'A'), PLAYER_REF, actor, osk_quest_player_location(D.qs), 0, 0, 0, 0};
    osk_quest_story_event(D.qs, &ev);
    return say(topic, info);
}
int osk_dialogue_force_greet(u32 actor) {
    u32 topic = 0;
    if (!D.ok || !actor || !pick_from_set(D.fgreet, D.nfgreet, actor, &topic) || !topic) return 0;
    return osk_dialogue_begin_topic(actor, topic);
}
static int force_greet_hook(void *user, u32 actor, u32 topic) {
    (void)user;
    if (D.state != ST_IDLE) return 0; /* the player is talking already: the greeter waits its turn */
    return osk_dialogue_begin_topic(actor, topic);
}

void osk_dialogue_end(void) {
    if (D.state == ST_SAYING) speech_take_line();
    if (D.voice) { osk_audio_stop(D.voice, 0.2f); D.voice = 0; }
    if (D.state != ST_IDLE) line_emotion(D.speaker, NULL);
    D.state = ST_IDLE;
    osk_quest_set_talking(D.qs, 0);
    D.leaving = 0;
    D.nchain = 0;
    memset(&D.view, 0, sizeof D.view);
    D.view.emotion = -1;
}

int osk_dialogue_active(void) { return D.state != ST_IDLE; }

u32 osk_dialogue_voices(u32 *speakers, u32 *voices, u32 cap) { /* issue 4: lip sync */
    u32 n = 0;
    /* lines marked No LIP File move no lips */
    const OskRecInfo *ci = D.state != ST_IDLE ? info_of(D.info) : NULL;
    if (D.state != ST_IDLE && D.voice && D.speaker && n < cap && !(ci && (ci->flags & OSK_INFO_F_NO_LIP)))
        speakers[n] = D.speaker, voices[n++] = D.voice;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.speech) && n < cap; i++) {
        const OskRecInfo *si = D.speech[i].speaker ? info_of(D.speech[i].info) : NULL;
        if (D.speech[i].speaker && D.speech[i].voice && !(si && (si->flags & OSK_INFO_F_NO_LIP)))
            speakers[n] = D.speech[i].speaker, voices[n++] = D.speech[i].voice;
    }
    return n;
}

int osk_dialogue_choose(u32 index) {
    if (D.state != ST_CHOOSING || index >= D.view.nchoices) return 0;
    u32 topic = D.view.choice_topic[index];
    u32 info = osk_dialogue_pick_info(topic, D.speaker);
    if (!info) info = D.choice_info[index];
    if (!info) return 0;
    OskDialogueCheck k;
    if (osk_dialogue_check(topic, info, D.speaker, &k)) {
        D.st.checks++;
        D.st.checks_passed += k.passes;
        OSK_LOGI("dialogue: speech check %d with %s: %s (needs %d)", k.kind, osk_quest_ref_name(D.qs, D.speaker), k.passes ? "works" : "fails", (int)k.need);
        if (D.cfg.speech_check) D.cfg.speech_check(D.cfg.user, k.kind, k.passes, D.speaker, info);
    }
    D.view.check = k;
    return say(topic, info);
}

void osk_dialogue_skip(void) {
    const OskDialogueInput in = {.skip = 1};
    if (D.state == ST_SAYING) osk_dialogue_update(0, &in);
}

void osk_dialogue_update(f32 dt, const OskDialogueInput *in) {
    if (D.far.speaker && (D.far.left -= dt) <= 0.f) D.far.speaker = 0;
    speech_update(dt);
    shouts_update(dt);
    voices_update();
    bark_look();
    if (D.ok) subtitle_update();
    if (D.state == ST_SAYING) {
        int vs = D.voice ? osk_audio_voice_state(D.voice) : OSK_VOICE_NONE;
        D.view.voice_state = vs;
        if (vs == OSK_VOICE_PLAYING && !D.voice_seen_playing) {
            D.voice_seen_playing = 1;
            D.st.voices_started++;
            /* Retime to the real clip length once the audio header is resident (start_response had to fall back to a
             * text estimate before the async load completed, matching speech_update). */
            f32 clip = D.view.voice_key ? osk_audio_clip_duration_cached(D.view.voice_key) : -1.f;
            if (clip > 0.f) {
                if (!D.view.line_timed_by_clip) {
                    D.view.line_timed_by_clip = 1;
                    D.st.timed_by_clip++;
                    if (D.st.timed_by_text) D.st.timed_by_text--;
                }
                D.left = clip + D.cfg.voice_pad_seconds;
                D.view.line_seconds = D.left;
            }
            OSK_LOGI("dialogue: voice playing after %.0f ms (line %.2f s, %s)", (double)(D.wait * 1000.f), (double)D.view.line_seconds,
                     D.view.line_timed_by_clip ? "clip length" : "text estimate");
        }
        /* the line clock starts with the audio: hold while the voice data is still loading (at most 2 s) */
        int hold = vs == OSK_VOICE_PENDING && D.wait < 2.f;
        if (hold) D.wait += dt;
        else D.left -= dt;
        D.elapsed += dt;
        int voice_on = vs == OSK_VOICE_PENDING || vs == OSK_VOICE_PLAYING;
        /* never cut an audible voice (pitch/latency); give up 3 s past a clip-timed plan (15 s past a text estimate)
         * in case a voice never ends */
        f32 overrun = D.view.line_timed_by_clip ? -3.f : -15.f;
        int next = (in && (in->skip || in->confirm)) || (D.left <= 0 && !voice_on) || D.left < overrun;
        if (in && in->cancel) { osk_dialogue_leave(); return; }
        if (next) {
            if (D.voice && voice_on) osk_audio_stop(D.voice, 0.05f);
            D.voice = 0;
            if (++D.resp < D.nresp) start_response(NULL);
            else line_finished();
        }
    } else if (D.state == ST_SETTLING) {
        if (in && in->cancel) { osk_dialogue_leave(); return; }
        D.settle -= dt;
        if (D.settle <= 0 || (D.frag != OSK_SCRIPT_STACK_DEFERRED && !osk_script_stack_alive(osk_quest_vm(D.qs), D.frag))) go_on(info_of(D.info));
    } else if (D.state == ST_CHOOSING && in) {
        if (in->cancel) { osk_dialogue_leave(); return; }
        if (in->up && D.view.selected > 0) D.view.selected--;
        if (in->down && D.view.selected + 1 < (int)D.view.nchoices) D.view.selected++;
        if (in->confirm) osk_dialogue_choose((u32)D.view.selected);
    }
}

const OskDialogueView *osk_dialogue_view(void) {
    D.view.subtitle = D.sub_text[0] ? D.sub_text : NULL;
    D.view.subtitle_speaker = D.sub_speaker;
    return &D.view;
}

void osk_dialogue_stats(OskDialogueStats *out) { *out = D.st; }

u32 osk_dialogue_drain_scene_lines(u32 *speakers, f32 *seconds, u32 cap) {
    u32 n = D.said_n < cap ? D.said_n : cap;
    for (u32 i = 0; i < n; i++) { speakers[i] = D.said[i].speaker; seconds[i] = D.said[i].seconds; }
    D.said_n = 0;
    return n;
}

/* Scene dialogue action: subtitle + voice of the first response; duration = sum of the responses' clip lengths (text
 * estimate for responses without a clip). */
static int line_busy_hook(void *user, u32 speaker) { (void)user; return osk_dialogue_speaking(speaker); }
static f32 scene_line_hook(void *user, u32 speaker, u32 topic, u32 info) {
    (void)user;
    (void)topic;
    if (!D.ok) return 0;
    const OskRecInfo *in = info_of(info);
    const u16 iflags = in ? in->flags : 0;
    if (in && !in->responses.count && in->shared) in = info_of(in->shared);
    if (!in || !in->responses.count) return 0;
    const OskRecInfoResponse *r = (const OskRecInfoResponse *)osk_rec_list(D.t->info, in->responses, 4);
    f32 total = 0;
    int heard = scene_audible(speaker);
    for (u32 i = 0; i < in->responses.count; i++) total += response_seconds(info, &r[i], speaker, NULL, heard);
    D.st.lines++;
    if (D.said_n < 8) { D.said[D.said_n].speaker = speaker; D.said[D.said_n].seconds = total; D.said_n++; }
    /* Q3: scenes run everywhere (start-game scenes of other holds); only lines the player can hear are shown and
     * voiced. */
    if (!heard) {
        D.st.scene_unheard++;
        if (iflags & OSK_INFO_F_FORCE_SUBTITLE) D.far.speaker = speaker, D.far.info = info, D.far.left = total; /* shown however far the speaker is */
        return total;
    }
    D.st.scene_heard++;
    speech_start(speaker, info, r, in->responses.count, 1);
    /* voiced: the scene action lasts while the speaker talks (osk_dialogue_speaking via the line_busy hook), so the
     * text estimate of a clip not resident yet does not hold the scene */
    if (D.cfg.use_audio && speech_of(speaker) && speech_of(speaker)->voice) return 0.25f;
    return total;
}

/* ---------------------------------------------------------------- save / load */
/* What the conversation layer remembers across a save: the lines heard (new-topic marks), the lines said lately (reset
 * hours, barks not repeated) and the rumour turn. Versioned, little endian, fixed size. */
#define DLG_SAVE_MAGIC 0x31474C44u /* "DLG1" */
typedef struct DlgSave {
    u32 magic, nheard, heard_at, nlately_total, rumor_next, rnd;
    u32 heard[512];
    struct { u32 info; f32 hour; } lately[128];
} DlgSave;
u32 osk_dialogue_save(void *user, void *out, u32 cap) {
    (void)user;
    if (!out) return (u32)sizeof(DlgSave);
    if (cap < sizeof(DlgSave)) return 0;
    DlgSave sv;
    memset(&sv, 0, sizeof sv);
    sv.magic = DLG_SAVE_MAGIC;
    sv.nheard = OSK_ARRAY_COUNT(s_heard);
    sv.heard_at = s_heard_at;
    sv.nlately_total = D.nlately;
    sv.rumor_next = D.rumor_next;
    sv.rnd = D.rnd;
    memcpy(sv.heard, s_heard, sizeof sv.heard);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.lately); i++) sv.lately[i].info = D.lately[i].info, sv.lately[i].hour = D.lately[i].hour;
    memcpy(out, &sv, sizeof sv);
    return (u32)sizeof(DlgSave);
}
void osk_dialogue_load(void *user, const void *data, u32 size) {
    (void)user;
    osk_dialogue_reset_memory();
    if (!data || size < sizeof(DlgSave)) return;
    DlgSave sv;
    memcpy(&sv, data, sizeof sv);
    if (sv.magic != DLG_SAVE_MAGIC) return;
    memcpy(s_heard, sv.heard, sizeof s_heard);
    s_heard_at = sv.heard_at;
    D.nlately = sv.nlately_total;
    D.rumor_next = D.nrumor ? sv.rumor_next % D.nrumor : 0;
    if (sv.rnd) D.rnd = sv.rnd;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.lately); i++) D.lately[i].info = sv.lately[i].info, D.lately[i].hour = sv.lately[i].hour;
}
void osk_dialogue_reset_memory(void) {
    D.state = D.state == ST_SAYING ? ST_SETTLING : D.state; /* the loaded game knows nothing of the line */
    if (D.state != ST_IDLE) osk_dialogue_end();
    for (u32 i = 0; i < OSK_ARRAY_COUNT(D.speech); i++) {
        if (D.speech[i].voice) osk_audio_stop(D.speech[i].voice, 0.05f);
        if (D.ok && D.speech[i].speaker) line_emotion(D.speech[i].speaker, NULL);
        D.speech[i].speaker = 0;
        D.speech[i].voice = 0;
    }
    memset(s_heard, 0, sizeof s_heard);
    s_heard_at = 0;
    memset(D.lately, 0, sizeof D.lately);
    D.nlately = 0;
    D.rumor_next = 0;
    D.nask = 0;
    D.look.on = 0;
    D.sub_text[0] = 0, D.sub_speaker[0] = 0, D.sub_ref = 0, D.far.speaker = 0;
    memset(D.called, 0, sizeof D.called);
}
