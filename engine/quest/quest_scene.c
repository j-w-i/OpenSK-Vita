/* Minimal scene runtime ('SCEN', osk/records_dialogue.h). Owner: Q2.
 * Sequential phases. Entering a phase: start conditions (false = phase skipped), phase-begin fragment, start the
 * actions whose start phase it is. Dialogue actions pick the first INFO of their topic whose conditions pass for the
 * speaker (the actor alias), run its begin fragment (akSpeakerRef), last the line's duration (hook: voice clip length;
 * else a text-length estimate) and run its end fragment. Timer actions last their timer. Package actions (T-QUEST,
 * quest_ai.c) run the action's package on its actor and complete when the package completes; a package that can
 * complete (travel, patrol, sit, activate ...) blocks its end phase until then, an ongoing one (hold, sandbox, follow)
 * stops at its end phase. Without quest_ai.osk package actions do not block (Q2 behaviour). A phase ends when its completion conditions pass (if it has any) or when
 * every dialogue/timer action ending in it is done; cfg.scene_phase_timeout bounds the wait (counted in stats). */
#include "core/fidelity.h"
#include <stdio.h>
#include "quest/quest_internal.h"

#include "core/log.h"

#include <stdlib.h>
#include <string.h>

static int g_trace = -1;
static const OskRecScen *scen(const OskQuestSys *qs, u32 scene) {
    return qs->t.scen ? (const OskRecScen *)osk_rec_find(qs->t.scen, scene) : NULL;
}
static const char *strd(const OskQuestSys *qs, u32 off) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.strd;
    return h && off < h->count ? (const char *)qs->t.strd + h->rows_offset + off : "";
}

static SceneRun *run_of(const OskQuestSys *qs, u32 scene) {
    for (u32 i = 0; i < OSK_Q_MAX_SCENES; i++) if (qs->scenes[i].scene == scene) return (SceneRun *)&qs->scenes[i];
    return NULL;
}

int osk_quest_scene_playing(const OskQuestSys *qs, u32 scene) { return scene && run_of(qs, scene) != NULL; }

int osk_quest_scene_action_done(const OskQuestSys *qs, u32 scene, u32 action_index) {
    const OskRecScen *s = scen(qs, scene);
    SceneRun *r = run_of(qs, scene);
    if (!s) return 0;
    if (!r) return osk_q_kv((OskQuestSys *)qs, KV_SCENE_DONE, scene, 0, 0) != NULL; /* finished scene: all complete */
    const OskRecSceneAction *a = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
    for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++)
        if (a[i].index == action_index)
            return r->act[i] == SA_DONE || (r->act[i] == SA_RUNNING && a[i].type == OSK_SCEN_ACT_PACKAGE && r->act_left[i] < 0.f);
    return 0;
}

u32 osk_quest_scene_looks(const OskQuestSys *qs, OskSceneLook *out, u32 cap) {
    u32 n = 0;
    if (!qs->t.scax) return 0;
    for (u32 k = 0; k < OSK_Q_MAX_SCENES && n < cap; k++) {
        const SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? scen(qs, r->scene) : NULL;
        const OskRecScax *x = s ? (const OskRecScax *)osk_rec_find(qs->t.scax, r->scene) : NULL;
        if (!x || x->actions.count != s->actions.count || !r->phase_started) continue;
        const OskRecSceneAction *a = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
        const OskRecSceneActionX *ax = (const OskRecSceneActionX *)osk_rec_list(qs->t.scax, x->actions, 4);
        for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS && n < cap; i++) {
            /* active this phase: started and not past its end phase (topic-less dialogue actions are "done" at once
             * for phase completion but hold the actor's look until their end phase, as in the game) */
            if (a[i].type != OSK_SCEN_ACT_DIALOGUE || a[i].actor < 0 || (u32)r->phase < a[i].start_phase ||
                (u32)r->phase > a[i].end_phase || r->act[i] == SA_IDLE)
                continue;
            u32 target = (a[i].flags & OSK_SCEN_AF_HEADTRACK_PLAYER) ? OSK_PLAYER_REF
                       : ax[i].headtrack >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)ax[i].headtrack) : 0;
            u32 actor = osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor);
            if (!actor || !target || actor == target) continue;
            /* the latest action of an actor wins (a line over a standing look) */
            u32 j = 0;
            for (; j < n; j++) if (out[j].actor == actor) break;
            if (j == n) n++;
            out[j].actor = actor;
            out[j].target = target;
            out[j].face = (a[i].flags & OSK_SCEN_AF_FACE_TARGET) != 0;
            out[j].speaking = r->act[i] == SA_RUNNING && r->act_info[i] != 0;
        }
    }
    /* then the other actors of those scenes (target 0): directed by their scene, they do not glance about */
    for (u32 k = 0; k < OSK_Q_MAX_SCENES && n < cap; k++) {
        const SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? scen(qs, r->scene) : NULL;
        if (!s || !osk_rec_find(qs->t.scax, r->scene)) continue;
        const u32 *act = osk_rec_list(qs->t.scen, s->actors, 2);
        for (u32 i = 0; act && i < s->actors.count && n < cap; i++) {
            u32 ref = osk_quest_alias_ref(qs, s->quest, act[2 * i]), j = 0;
            if (!ref || ref == OSK_PLAYER_REF) continue;
            for (; j < n; j++) if (out[j].actor == ref) break;
            if (j < n) continue;
            out[n++] = (OskSceneLook){ref, 0, 0, 0, {0, 0}};
        }
    }
    return n;
}

int osk_quest_actor_in_scene(const OskQuestSys *qs, u32 ref) {
    if (!ref) return 0;
    for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
        const SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? scen(qs, r->scene) : NULL;
        if (!s) continue;
        const u32 *act = osk_rec_list(qs->t.scen, s->actors, 2);
        for (u32 i = 0; i < s->actors.count; i++)
            if (osk_quest_alias_ref(qs, s->quest, act[2 * i]) == ref) return 1;
    }
    return 0;
}

/* First INFO of `topic` whose conditions pass for speaker; handles OSK_INFO_F_RANDOM / RANDOM_END groups
 * and avoids repeating `avoid_info` back-to-back in looping scene dialogue when another candidate passes. */
static u32 pick_info(OskQuestSys *qs, u32 quest, u32 topic, u32 speaker, u32 avoid_info) {
    const OskRecDial *d = qs->t.dial ? (const OskRecDial *)osk_rec_find(qs->t.dial, topic) : NULL;
    if (!d || !qs->t.info) return 0;
    const u32 *infos = osk_rec_list(qs->t.dial, d->infos, 1);
    OskCondCtx ctx = {d->quest ? d->quest : quest, speaker, OSK_PLAYER_REF, NULL, 0, 1, 0, NULL};
    u32 cand[32], ncand = 0;
    for (u32 i = 0; i < d->infos.count; i++) {
        const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, infos[i]);
        if (!in) continue;
        const int is_rand = (in->flags & OSK_INFO_F_RANDOM) != 0;
        const int is_rand_end = (in->flags & OSK_INFO_F_RANDOM_END) != 0;
        if (ncand && !is_rand) break;
        if ((in->flags & OSK_INFO_F_SAY_ONCE) && osk_quest_info_said(qs, infos[i])) {
            if (ncand && is_rand_end) break;
            continue;
        }
        if (osk_quest_cond_eval(qs, in->cond, &ctx)) {
            if (!is_rand) return infos[i];
            if (ncand < OSK_ARRAY_COUNT(cand)) cand[ncand++] = infos[i];
            if (is_rand_end) break;
        } else if (ncand && is_rand_end) {
            break;
        }
    }
    if (!ncand) return 0;
    if (ncand == 1) return cand[0];
    qs->rng = qs->rng * 1664525u + 1013904223u;
    u32 idx = (qs->rng >> 8) % ncand;
    if (avoid_info && cand[idx] == avoid_info) idx = (idx + 1u) % ncand;
    return cand[idx];
}

u32 osk_q_scene_of(const OskQuestSys *qs, u32 ref) {
    for (u32 k = 0; ref && k < OSK_Q_MAX_SCENES; k++) {
        const OskRecScen *s = qs->scenes[k].scene ? scen(qs, qs->scenes[k].scene) : NULL;
        const u32 *act = s ? osk_rec_list(qs->t.scen, s->actors, 2) : NULL;
        for (u32 i = 0; act && i < s->actors.count; i++)
            if (osk_quest_alias_ref(qs, s->quest, act[2 * i]) == ref) return qs->scenes[k].scene;
    }
    return 0;
}

static f32 line_estimate(const OskQuestSys *qs, u32 info) {
    const OskRecInfo *in = (const OskRecInfo *)osk_rec_find(qs->t.info, info);
    if (in && in->shared) {
        const OskRecInfo *sh = (const OskRecInfo *)osk_rec_find(qs->t.info, in->shared);
        if (sh) in = sh;
    }
    if (!in) return 1.5f;
    u32 chars = 0;
    const OskRecInfoResponse *r = (const OskRecInfoResponse *)osk_rec_list(qs->t.info, in->responses, 4);
    for (u32 i = 0; i < in->responses.count; i++) chars += (u32)strlen(strd(qs, r[i].text));
    f32 t = 0.5f + 0.07f * (f32)chars;
    return t < 1.5f ? 1.5f : t;
}

/* One line of `topic`, outside of scenes and conversations (ObjectReference.Say, the Say procedure): its begin fragment with
 * the first word, its end fragment with the last. */
static void say_over(OskQuestSys *qs, u32 i) {
    const u32 info = qs->says[i].info;
    const OskScriptValue arg = osk_script_obj(qs->says[i].speaker, 0);
    qs->says[i].info = 0;
    if (qs->bind) osk_script_run_fragment_args(qs->vm, qs->bind, info, OSK_SCR_FK_END, 0, &arg, 1);
}
int osk_q_say(OskQuestSys *qs, u32 speaker, u32 topic) {
    const u32 info = speaker && topic ? pick_info(qs, 0, topic, speaker, 0) : 0;
    if (!info) return 0;
    f32 dur = 0.f;
    if (qs->cfg.hooks.scene_line) dur = qs->cfg.hooks.scene_line(qs->cfg.hooks.user, speaker, topic, info);
    if (dur <= 0.f) dur = line_estimate(qs, info);
    osk_quest_note_dialogue(qs, 0, info);
    const OskScriptValue arg = osk_script_obj(speaker, 0);
    if (qs->bind) osk_script_run_fragment_args(qs->vm, qs->bind, info, OSK_SCR_FK_BEGIN, 0, &arg, 1);
    u32 at = 0;
    for (u32 i = 0; i < OSK_Q_SAYS; i++) {
        if (qs->says[i].info && qs->says[i].speaker == speaker) { say_over(qs, i); at = i; break; } /* cuts in on themselves */
        if (qs->says[at].info && (!qs->says[i].info || qs->says[i].left < qs->says[at].left)) at = i;
    }
    if (qs->says[at].info) say_over(qs, at);
    qs->says[at].speaker = speaker, qs->says[at].info = info, qs->says[at].left = dur;
    return 1;
}
int osk_q_saying(const OskQuestSys *qs, u32 speaker) {
    for (u32 i = 0; speaker && i < OSK_Q_SAYS; i++) if (qs->says[i].info && qs->says[i].speaker == speaker) return 1;
    return 0;
}
static void says_step(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < OSK_Q_SAYS; i++) {
        if (!qs->says[i].info || (qs->says[i].left -= dt) > 0.f) continue;
        if (qs->cfg.hooks.line_busy && qs->says[i].left > -10.f && qs->cfg.hooks.line_busy(qs->cfg.hooks.user, qs->says[i].speaker)) continue; /* the voice goes on */
        say_over(qs, i);
    }
}

static f32 loop_delay(OskQuestSys *qs, const SceneRun *r, const OskRecScen *s, u32 i) {
    f32 dmin = 3.f, dmax = 6.f;
    const OskRecScax *x = qs->t.scax ? (const OskRecScax *)osk_rec_find(qs->t.scax, r->scene) : NULL;
    if (x && x->actions.count == s->actions.count && i < x->actions.count) {
        const OskRecSceneActionX *ax = (const OskRecSceneActionX *)osk_rec_list(qs->t.scax, x->actions, 4);
        if (ax && ax[i].delay_min > 0.f) dmin = ax[i].delay_min;
        if (ax && ax[i].delay_max >= dmin) dmax = ax[i].delay_max;
        else dmax = dmin;
    }
    if (dmin < 0.5f) dmin = 0.5f;
    if (dmax < dmin) dmax = dmin;
    qs->rng = qs->rng * 1664525u + 1013904223u;
    const f32 frac = (f32)((qs->rng >> 8) & 0xFFFFu) / 65535.f;
    return dmin + frac * (dmax - dmin);
}

static int scene_dialogue_any_speaking(const SceneRun *r, const OskRecScen *s) {
    for (u32 j = 0; j < s->actions.count && j < OSK_Q_SCENE_ACTIONS; j++)
        if (r->act[j] == SA_RUNNING && r->act_info[j] != 0 && r->act_left[j] > 0.f) return 1;
    return 0;
}
static int scene_dialogue_speaking(const SceneRun *r, const OskRecScen *s, const OskRecSceneAction *a, u32 except) {
    for (u32 j = 0; j < s->actions.count && j < OSK_Q_SCENE_ACTIONS; j++)
        if (j != except && r->act[j] == SA_RUNNING && a[j].type == OSK_SCEN_ACT_DIALOGUE && r->act_info[j] != 0)
            return 1;
    return 0;
}

static int scene_dialogue_any_speaking(const SceneRun *r, const OskRecScen *s);
static void start_dialogue_line(OskQuestSys *qs, SceneRun *r, const OskRecScen *s, u32 i, const OskRecSceneAction *a, u32 avoid_info) {
    u32 speaker = a->actor >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)a->actor) : 0;
    u32 info = a->topic ? pick_info(qs, s->quest, a->topic, speaker, avoid_info) : 0;
    if (!info) { r->act[i] = SA_DONE; r->act_info[i] = 0; return; }
    f32 dur = 0;
    if (qs->cfg.hooks.scene_line) dur = qs->cfg.hooks.scene_line(qs->cfg.hooks.user, speaker, a->topic, info);
    if (dur <= 0) { dur = line_estimate(qs, info); OSK_APPROX("scene.line_estimate"); }
    r->act[i] = SA_RUNNING;
    r->act_left[i] = dur;
    osk_trace("line", "scene %08X act %u speaker %08X info %08X %.2fs", (unsigned)r->scene, (unsigned)a->index, (unsigned)speaker,
              (unsigned)info, (double)dur);
    r->act_info[i] = info;
    qs->q2.scene_lines++;
    osk_quest_note_dialogue(qs, 0, info);
    if (qs->bind) {
        OskScriptValue arg = osk_script_obj(speaker, 0);
        osk_script_run_fragment_args(qs->vm, qs->bind, info, OSK_SCR_FK_BEGIN, 0, &arg, 1);
    }
}

static void start_action(OskQuestSys *qs, SceneRun *r, const OskRecScen *s, u32 i, const OskRecSceneAction *a,
                         const OskRecSceneAction *all, u32 *loop_n) {
    r->act[i] = SA_RUNNING;
    r->act_left[i] = 0;
    r->act_info[i] = 0;
    if (a->type == OSK_SCEN_ACT_PACKAGE) qs->scene_gen++;
    if (a->type == OSK_SCEN_ACT_TIMER) { r->act_left[i] = a->timer > 0 ? a->timer : 1.f; return; }
    if (a->type != OSK_SCEN_ACT_DIALOGUE) return; /* package: runs until its end phase */
    if ((a->flags & OSK_SCEN_AF_LOOPING) && a->topic) {
        const u32 ord = loop_n ? (*loop_n)++ : 0;
        if (ord > 0 || scene_dialogue_speaking(r, s, all, i)) {
            /* Stagger concurrent looping speakers in the same phase (e.g. Hadvar & Ralof outside Helgen Keep) */
            const f32 d = loop_delay(qs, r, s, i);
            r->act[i] = SA_LOOP_WAIT;
            r->act_left[i] = d * 0.5f + (f32)ord * 2.f;
            return;
        }
    }
    start_dialogue_line(qs, r, s, i, a, 0);
}

static void finish_action(OskQuestSys *qs, SceneRun *r, const OskRecScen *s, u32 i, const OskRecSceneAction *a) {
    const int was_running = r->act[i] == SA_RUNNING;
    r->act[i] = SA_DONE;
    if (!was_running) return;
    if (a->type == OSK_SCEN_ACT_PACKAGE) { qs->scene_gen++; osk_q_ai_scene_action_end(qs, r->scene, i); }
    if (r->act_info[i] && qs->bind) {
        u32 speaker = a->actor >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)a->actor) : 0;
        OskScriptValue arg = osk_script_obj(speaker, 0);
        osk_script_run_fragment_args(qs->vm, qs->bind, r->act_info[i], OSK_SCR_FK_END, 0, &arg, 1);
    }
}

/* The current phase is over (or skipped): so are the actions that end in it. MQ101KeepScene5A skips its phase 15 once the
 * player went ahead; the walk of phases 12-15 then ran for ever, and kept Hadvar from every later one (the bear's). */
static void finish_phase_actions(OskQuestSys *qs, SceneRun *r, const OskRecScen *s, const OskRecSceneAction *a) {
    for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++)
        if ((r->act[i] == SA_RUNNING || r->act[i] == SA_LOOP_WAIT) && a[i].end_phase <= (u32)r->phase) finish_action(qs, r, s, i, &a[i]);
}

static void enter_phase(OskQuestSys *qs, SceneRun *r, const OskRecScen *s) {
    r->phase_time = 0;
    r->phase_started = 1;
    if (qs->bind) osk_script_run_fragment(qs->vm, qs->bind, r->scene, OSK_SCR_FK_PHASE_BEGIN, (u16)r->phase);
    const OskRecSceneAction *a = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
    u32 loop_n = 0;
    for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++) {
        if (r->act[i] != SA_IDLE) continue;
        const int starts_here = a[i].start_phase == (u32)r->phase;
        /* When earlier phases were skipped by start conditions (e.g. MQ101DragonAttackSceneDToKeep phases 0..2
         * skipped when stage 190 is already done), any package / looping dialogue / standing headtrack action whose
         * [start_phase, end_phase] spans into this phase must still start so actors receive their scene packages. */
        const int spans_from_skipped = a[i].start_phase < (u32)r->phase && a[i].end_phase >= (u32)r->phase &&
            (a[i].type == OSK_SCEN_ACT_PACKAGE ||
             (a[i].type == OSK_SCEN_ACT_DIALOGUE && ((a[i].flags & OSK_SCEN_AF_LOOPING) || !a[i].topic)));
        if (starts_here || spans_from_skipped) start_action(qs, r, s, i, &a[i], a, &loop_n);
    }
}

#define SCEN_F_REPEAT 0x8u          /* "Repeat Conditions While True" */
#define SCEN_F_INTERRUPTIBLE 0x10u   /* "Interruptible": pauses while the player talks to one of its actors */
#define SR_PAUSED(r) ((r)->pad[0])
static int scene_conditions(OskQuestSys *qs, const OskRecScen *s) {
    OskCondCtx ctx = {s->quest, OSK_PLAYER_REF, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
    return !s->cond.count || osk_quest_cond_eval(qs, s->cond, &ctx);
}
static void finish_scene_ex(OskQuestSys *qs, SceneRun *r, int stopped);
static void finish_scene(OskQuestSys *qs, SceneRun *r) { finish_scene_ex(qs, r, 0); }
static void finish_scene_ex(OskQuestSys *qs, SceneRun *r, int stopped) {
    u32 sc = r->scene;
    const u32 end = qs->bind ? osk_script_run_fragment(qs->vm, qs->bind, sc, OSK_SCR_FK_END, 0) : 0;
    osk_q_kv(qs, KV_SCENE_DONE, sc, 0, 1);
    OSK_LOGI("quest: scene %08X done", (unsigned)sc);
    osk_trace("scene", "%08X done", (unsigned)sc);
    memset(r, 0, sizeof *r);
    qs->scene_gen++;
    osk_q_ai_scene_end(qs, sc);
    qs->q2.scenes_finished++;
    /* T-QUEST8: "Stop Quest on End": the quest is there for this scene only (720 of the game's quests: the talk between
     * two people of a town, a warning, the distress at a killing). They never ended: hundreds were running after a few
     * hours, their actors kept in them (a blocking greeting that never went away, DA11) */
    const OskRecScen *s = scen(qs, sc);
    /* "Repeat While True": the scene plays again while its conditions hold (not after Scene.Stop) */
    if (s && !stopped && (s->flags & SCEN_F_REPEAT) && !(s->flags & 0x2) && osk_quest_is_running(qs, s->quest) &&
        s->cond.count && scene_conditions(qs, s)) {
        osk_quest_scene_start(qs, sc);
        return;
    }
    if (!s || !(s->flags & 0x2) || !osk_quest_is_running(qs, s->quest)) return;
    /* not before its end fragment ran: a SetStage in it (MQSkyHavenSparring) started the stopped quest again, and its
     * scene with it, over and over */
    const u32 cap = sizeof qs->scene_stop / sizeof qs->scene_stop[0];
    if (!end || qs->nscene_stop == cap) { osk_quest_stop(qs, s->quest); return; }
    qs->scene_stop[qs->nscene_stop].quest = s->quest;
    qs->scene_stop[qs->nscene_stop].stack = end;
    qs->scene_stop[qs->nscene_stop++].left = end == OSK_SCRIPT_STACK_DEFERRED ? 1.f : 20.f;
}
static void scene_stop_step(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < qs->nscene_stop;) {
        const u32 quest = qs->scene_stop[i].quest, st = qs->scene_stop[i].stack;
        if ((qs->scene_stop[i].left -= dt) > 0.f && (st == OSK_SCRIPT_STACK_DEFERRED || osk_script_stack_alive(qs->vm, st))) {
            i++;
            continue;
        }
        qs->scene_stop[i] = qs->scene_stop[--qs->nscene_stop];
        osk_quest_stop(qs, quest);
    }
}

int osk_quest_scene_start(OskQuestSys *qs, u32 scene) {
    const OskRecScen *s = scen(qs, scene);
    if (!s || run_of(qs, scene)) return s != NULL;
    if (!osk_quest_is_running(qs, s->quest)) return 0; /* T-QUEST8: WIDragonKilled's end fragment starts its scene again, for ever */
    /* the scene's own conditions decide whether it may start */
    if (!scene_conditions(qs, s)) return 0;
    SceneRun *r = NULL;
    for (u32 i = 0; i < OSK_Q_MAX_SCENES && !r; i++) if (!qs->scenes[i].scene) r = &qs->scenes[i];
    if (!r) { OSK_LOGW("quest: no free scene slot for %08X", scene); return 0; }
    memset(r, 0, sizeof *r);
    for (u32 i = 0; i < OSK_Q_MAX_SCENES; i++) /* (starts again at 1 whenever no scene runs: 16 bits last) */
        if (qs->scenes[i].scene && qs->scenes[i].order >= r->order) r->order = (u16)(qs->scenes[i].order + (qs->scenes[i].order < 0xFFFFu));
    if (!r->order) r->order = 1;
    r->scene = scene;
    r->phase = 0;
    qs->scene_gen++;
    qs->q2.scenes_started++;
    OSK_LOGI("quest: scene %08X start (quest %s, %u phases, %u actions)", (unsigned)scene, osk_quest_edid(qs, s->quest),
             (unsigned)s->phases.count, (unsigned)s->actions.count);
    osk_trace("scene", "%08X start %s", (unsigned)scene, osk_quest_edid(qs, s->quest));
    if (s->actions.count > OSK_Q_SCENE_ACTIONS)
        OSK_LOGW("quest: scene %08X has %u actions, only the first %u run", (unsigned)scene, (unsigned)s->actions.count,
                 (unsigned)OSK_Q_SCENE_ACTIONS);
    if (qs->bind) osk_script_run_fragment(qs->vm, qs->bind, scene, OSK_SCR_FK_BEGIN, 0);
    return 1;
}

void osk_quest_scene_stop(OskQuestSys *qs, u32 scene) {
    SceneRun *r = run_of(qs, scene);
    if (r) finish_scene_ex(qs, r, 1);
}

/* Interruptible scenes hold still (timers, lines, phase clocks) while paused; others never pause. */
int osk_quest_scene_pause(OskQuestSys *qs, u32 scene, int paused) {
    SceneRun *r = run_of(qs, scene);
    const OskRecScen *s = r ? scen(qs, scene) : NULL;
    if (!s || !(s->flags & SCEN_F_INTERRUPTIBLE)) return 0;
    SR_PAUSED(r) = (u8)(paused != 0);
    return 1;
}
int osk_quest_scene_paused(const OskQuestSys *qs, u32 scene) {
    const SceneRun *r = run_of(qs, scene);
    return r && SR_PAUSED(r);
}
/* the player talks to an actor of the scene (osk_quest_set_talking) */
static int scene_actor_talking(const OskQuestSys *qs, const OskRecScen *s) {
    if (!qs->talking) return 0;
    const u32 *act = osk_rec_list(qs->t.scen, s->actors, 2);
    for (u32 i = 0; act && i < s->actors.count; i++)
        if (osk_quest_alias_ref(qs, s->quest, act[2 * i]) == qs->talking) return 1;
    return 0;
}

/* What only the player or the clock brings about: a stage or a script's variable of a running quest, where he is, what he
 * has and does, the hour of a lecture. */
static int cond_on_player(OskQuestSys *qs, u32 quest, const OskRecCond *c) {
    const int of_him = c->run_on == OSK_COND_RUN_REFERENCE && c->reference == OSK_PLAYER_REF;
    switch (c->func) {
    case OSK_CF_GET_STAGE: case OSK_CF_GET_STAGE_DONE: case OSK_CF_GET_VM_QUEST_VARIABLE: return osk_quest_is_running(qs, c->param1);
    case OSK_CF_GET_CURRENT_TIME: return 1;
    case OSK_CF_GET_GLOBAL_VALUE: return c->param1 >= 0x35u && c->param1 <= 0x39u; /* GameYear .. GameDaysPassed */
    case OSK_CF_GET_DISTANCE: case OSK_CF_GET_IN_SAME_CELL:
        if (!(c->flags & OSK_COND_F_USE_ALIASES) && c->param1 == OSK_PLAYER_REF) { /* somebody who is there to be come to */
            const u32 who = c->run_on == OSK_COND_RUN_ALIAS ? (c->param3 >= 0 ? osk_quest_alias_ref(qs, quest, (u32)c->param3) : 0)
                            : c->run_on == OSK_COND_RUN_REFERENCE ? c->reference : 0;
            return who && osk_quest_ref_disabled(qs, who) <= 0;
        }
        return of_him || c->run_on == OSK_COND_RUN_SUBJECT;
    case OSK_CF_GET_IN_CELL: case OSK_CF_GET_IN_CURRENT_LOC: case OSK_CF_GET_IN_CURRENT_LOC_ALIAS: case OSK_CF_IS_IN_INTERIOR:
    case OSK_CF_GET_ITEM_COUNT: case OSK_CF_GET_EQUIPPED: return of_him || c->run_on == OSK_COND_RUN_SUBJECT; /* (a phase asks about the player) */
    default: /* anything else asked about him, if we can answer it at all (one odd condition marks its function unknown) */
        for (u32 k = 0; of_him && k < OSK_ARRAY_COUNT(qs->unknown_funcs); k++)
            if (qs->unknown_funcs[k] == c->func) return 0;
        return of_him;
    }
}
/* T-QUEST7: something the phase still lacks can only come from the player or the clock. Then it waits as long as he takes,
 * as in Skyrim, whatever else it lacks and wherever he is: Rikke holds her speech at Whiterun's gate, and the Augur of
 * Dunlain speaks, when he comes, not to nobody after 20 s. A phase with another way on (GetStageDone OR its action is
 * over) keeps the safety net: that action may never end here. */
static int phase_waits_on_player_deed(OskQuestSys *qs, u32 quest, const OskRecScenePhase *p, const OskCondCtx *ctx) {
    const OskRecCond *c = p->done.count ? osk_quest_cond_at(qs, p->done.first) : NULL;
    for (u32 i = 0, k; c && i < p->done.count; i = k) { /* i .. k: conditions of which one is enough (OR) */
        int his = 1;
        for (k = i; k < p->done.count; k++) {
            his &= cond_on_player(qs, quest, &c[k]);
            if (!(c[k].flags & OSK_COND_F_OR)) { k++; break; }
        }
        if (his && !osk_quest_cond_eval_list(qs, c + i, k - i, ctx)) return 1;
    }
    return 0;
}

/* Player-driven phase wait (GetDistance, GetInCell, GetInCurrentLoc, IsInInterior, GetItemCount, GetEquipped, GetLocked,
 * or mixed with stage checks): extend timeout to OSK_Q_SCENE_TRAVEL_CAP when the player is near a scene actor so
 * exploring Helgen Tower / Keep / courtyard never prematurely skips a scene phase and softlocks the quest. */
static int phase_waits_on_player(const OskQuestSys *qs, const OskRecScen *s, const OskRecScenePhase *p) {
    const OskRecCond *c = p->done.count ? osk_quest_cond_at(qs, p->done.first) : NULL;
    if (!c) return 0;
    int has_player_cond = 0;
    for (u32 i = 0; i < p->done.count; i++) {
        switch (c[i].func) {
        case OSK_CF_GET_STAGE:
        case OSK_CF_GET_STAGE_DONE:
        case OSK_CF_GET_VM_QUEST_VARIABLE:
            if (!osk_quest_is_running(qs, c[i].param1)) return 0;
            break;
        case OSK_CF_GET_DISTANCE:
        case OSK_CF_GET_IN_SAME_CELL:
        case OSK_CF_GET_IN_CELL:
        case OSK_CF_GET_IN_CURRENT_LOC:
        case OSK_CF_GET_IN_CURRENT_LOC_ALIAS:
        case OSK_CF_IS_IN_INTERIOR:
        case OSK_CF_GET_ITEM_COUNT:
        case OSK_CF_GET_EQUIPPED:
        case OSK_CF_GET_LOCKED:
        case OSK_CF_GET_OPEN_STATE:
            has_player_cond = 1;
            break;
        default:
            return 0;
        }
    }
    if (!has_player_cond) return 0;
    /* Only extend when this is a primary/MQ101 scene or an actor of the scene is in the player's space. */
    if (s->quest == 0x0003372Bu || s->quest == 0x000D0593u) return 1;
    f32 pp[3], ap[3];
    u32 pw = 0, pc = 0, aw = 0, ac = 0;
    if (!osk_quest_ref_position(qs, OSK_PLAYER_REF, pp, &pw, &pc)) return 0;
    const u32 *act = osk_rec_list(qs->t.scen, s->actors, 2);
    for (u32 i = 0; act && i < s->actors.count; i++) {
        u32 ref = osk_quest_alias_ref(qs, s->quest, act[2 * i]);
        if (!ref || !osk_quest_ref_position(qs, ref, ap, &aw, &ac)) continue;
        if (pc ? ac == pc : (!ac && aw == pw)) {
            f32 dx = ap[0] - pp[0], dy = ap[1] - pp[1];
            if (dx * dx + dy * dy <= 8192.f * 8192.f) return 1;
        }
    }
    return 0;
}

static void step_scene(OskQuestSys *qs, SceneRun *r, f32 dt) {
    const OskRecScen *s = scen(qs, r->scene);
    if (!s) { memset(r, 0, sizeof *r); return; }
    if (s->flags & SCEN_F_INTERRUPTIBLE) { /* paused by script / while the player talks to one of its actors */
        if (SR_PAUSED(r) == 2 && !scene_actor_talking(qs, s)) SR_PAUSED(r) = 0;
        else if (!SR_PAUSED(r) && scene_actor_talking(qs, s) && !scene_dialogue_any_speaking(r, s)) SR_PAUSED(r) = 2;
        if (SR_PAUSED(r)) return;
    }
    const OskRecScenePhase *ph = (const OskRecScenePhase *)osk_rec_list(qs->t.scen, s->phases, 6);
    const OskRecSceneAction *a = (const OskRecSceneAction *)osk_rec_list(qs->t.scen, s->actions, 8);
    OskCondCtx ctx = {s->quest, OSK_PLAYER_REF, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
    for (int guard = 0; guard < 8; guard++) {
        if (r->phase >= (s32)s->phases.count) { finish_scene(qs, r); return; }
        const OskRecScenePhase *p = &ph[r->phase];
        if (!r->phase_started) {
            /* the phase-end fragment still running (a latent call): the next phase reads what it sets. Deferred
             * fragments (no stack yet) get a short fixed wait. */
            if (r->settle > 0.f) {
                if (r->settle_stack && !osk_script_stack_alive(qs->vm, r->settle_stack)) r->settle = 0.f;
                else { r->settle -= dt; return; }
            }
            if (!osk_quest_cond_eval(qs, p->start, &ctx)) { /* skipped: what was to end in it ends all the same */
                osk_trace("phase", "scene %08X phase %d skipped", (unsigned)r->scene, r->phase);
                finish_phase_actions(qs, r, s, a);
                if (!r->scene) return;
                r->phase++;
                continue;
            }
            osk_trace("phase", "scene %08X phase %d enter", (unsigned)r->scene, r->phase);
            enter_phase(qs, r, s);
            if (!r->scene) return;
        }
        r->phase_time += dt;
        int busy = 0, busy_timed = 0, greeting = 0, busy_line = 0; /* busy_timed: a timer / line still running (finishes by itself: no timeout) */
        int busy_pkg = 0; /* a blocking package of this phase still working (no wall-clock kill while it is) */
        int walking_far = 0; /* ...whose actor walks there off-screen, from far (Esbern from Riverwood to Karthspire's
                              * seal, MQ203 140: Skyrim's scene waits for him; 300 s went on without him) */
        for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++) {
            if (r->act[i] == SA_LOOP_WAIT) {
                r->act_left[i] -= dt;
                if (r->act_left[i] <= 0.f) {
                    if (scene_dialogue_speaking(r, s, a, i)) r->act_left[i] = 1.f;
                    else start_dialogue_line(qs, r, s, i, &a[i], r->act_info[i]);
                }
                continue;
            }
            if (r->act[i] != SA_RUNNING) continue;
            if (a[i].type == OSK_SCEN_ACT_PACKAGE) {
                int blocking = 0, st = osk_q_ai_scene_action(qs, r->scene, i, &a[i], &blocking);
                /* complete: the actor keeps its (finished) package until the action's end phase, as in Skyrim */
                if (st == 1) r->act_left[i] = -1.f;
                else if (st == 0 && blocking && a[i].end_phase == (u32)r->phase) {
                    busy = busy_pkg = 1;
                    if (a[i].actor >= 0 && osk_q_ai_walking_offscreen(qs, osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor))) walking_far = 1;
                    /* T-QUEST8: a force greet waits for the player to come */
                    if (a[i].actor >= 0 && osk_q_ai_greeting(qs, osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor))) greeting = 1;
                }
                continue;
            }
            const int looping = a[i].type == OSK_SCEN_ACT_DIALOGUE && (a[i].flags & OSK_SCEN_AF_LOOPING) != 0;
            r->act_left[i] -= dt;
            /* a line ends when its speaker stops talking (voice file + padding), at most 15 s past its plan */
            if (r->act_left[i] <= 0 && a[i].type == OSK_SCEN_ACT_DIALOGUE && r->act_info[i] && r->act_left[i] > -15.f &&
                qs->cfg.hooks.line_busy && a[i].actor >= 0 &&
                qs->cfg.hooks.line_busy(qs->cfg.hooks.user, osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor))) {
                if (!looping && a[i].end_phase == (u32)r->phase) busy = busy_timed = busy_line = 1;
                continue;
            }
            if (r->act_left[i] <= 0) {
                if (looping && a[i].topic) {
                    if (r->act_info[i] && qs->bind) {
                        u32 speaker = a[i].actor >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor) : 0;
                        OskScriptValue arg = osk_script_obj(speaker, 0);
                        osk_script_run_fragment_args(qs->vm, qs->bind, r->act_info[i], OSK_SCR_FK_END, 0, &arg, 1);
                    }
                    r->act[i] = SA_LOOP_WAIT;
                    r->act_left[i] = loop_delay(qs, r, s, i);
                } else {
                    finish_action(qs, r, s, i, &a[i]);
                }
            } else if (!looping && a[i].end_phase == (u32)r->phase) {
                busy = busy_timed = 1;
                if (a[i].type == OSK_SCEN_ACT_DIALOGUE && r->act_info[i]) busy_line = 1;
            }
        }
        const f32 dt0 = dt;
        dt = 0;
        int done;
        /* completion conditions end the phase, but a line ending in it is said to the end first (never cut off) */
        if (p->done.count) done = !busy_line && osk_quest_cond_eval(qs, p->done, &ctx);
        else done = !busy;
        /* the quest's actors still travelling (the cart ride waits on its horses reaching road triggers): no timeout,
         * up to OSK_Q_SCENE_TRAVEL_CAP x the timeout */
        const int late = !done && !busy_timed && qs->cfg.scene_phase_timeout > 0 && r->phase_time >= qs->cfg.scene_phase_timeout;
        const int deed = late && phase_waits_on_player_deed(qs, s->quest, p, &ctx);
        int travelling = late &&
                         (deed ||
                          (r->phase_time < qs->cfg.scene_phase_timeout * OSK_Q_SCENE_TRAVEL_CAP &&
                           (greeting || busy_pkg || phase_waits_on_player(qs, s, p) || osk_q_ai_quest_travelling(qs, s->quest))) ||
                          (walking_far && r->phase_time < qs->cfg.scene_phase_timeout * OSK_Q_SCENE_WALK_CAP));
        if (travelling && !deed && (int)(r->phase_time / 120.f) != (int)((r->phase_time - dt0) / 120.f)) { /* what a long phase waits on (logs) */
            OSK_LOGI("quest: scene %08X phase %d waits %.0f s: pkg %d greet %d player %d travel %d far %d",
                     (unsigned)r->scene, (int)r->phase, (double)r->phase_time, busy_pkg, greeting,
                     phase_waits_on_player(qs, s, p), osk_q_ai_quest_travelling(qs, s->quest), walking_far);
            for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++)
                if (r->act[i] == SA_RUNNING && a[i].end_phase == (u32)r->phase)
                    OSK_LOGI("quest:   act %u type %u alias %d ref %08x", (unsigned)i, (unsigned)a[i].type, (int)a[i].actor,
                             (unsigned)(a[i].actor >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor) : 0));
        }
        if (!done && !busy_timed && !travelling && qs->cfg.scene_phase_timeout > 0 && r->phase_time >= qs->cfg.scene_phase_timeout) {
            done = 1;
            qs->q2.scene_phase_timeouts++;
            { char nm[64]; snprintf(nm, sizeof nm, "scene.phase_timeout %08X/%d", (unsigned)r->scene, (int)r->phase); osk_fid_note("fallback", nm); }
            osk_trace("phase", "scene %08X phase %d TIMEOUT %.1fs", (unsigned)r->scene, (int)r->phase, (double)r->phase_time);
            OSK_LOGI("quest: scene %08X phase %d timed out (%.1f s)", (unsigned)r->scene, (int)r->phase, (double)r->phase_time);
            if (g_trace) {
                if (p->done.count) {
                    const OskRecCond *c = osk_quest_cond_at(qs, p->done.first);
                    for (u32 k = 0; c && k < p->done.count; k++)
                        OSK_LOGI("TRACE   done cond func %u p1 %08X p2 %08X run %u ref %08X p3 %d op %u value %g", c[k].func,
                                 c[k].param1, c[k].param2, c[k].run_on, c[k].reference, c[k].param3, c[k].op, (double)c[k].value.f);
                }
                for (u32 i = 0; i < s->actions.count && i < OSK_Q_SCENE_ACTIONS; i++) {
                    if (r->act[i] != SA_RUNNING || a[i].end_phase != (u32)r->phase) continue;
                    char buf[256];
                    u32 actor = a[i].actor >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)a[i].actor) : 0;
                    osk_q_ai_debug(qs, actor, buf, sizeof buf);
                    OSK_LOGI("TRACE   busy action %u type %u alias %d actor %08X left %.1f | %s", a[i].index, a[i].type,
                             a[i].actor, actor, (double)r->act_left[i], buf);
                }
            }
        }
        if (!done) return;
        finish_phase_actions(qs, r, s, a);
        const u32 stack = qs->bind ? osk_script_run_fragment(qs->vm, qs->bind, r->scene, OSK_SCR_FK_PHASE_END, (u16)r->phase) : 0;
        if (!r->scene) return; /* the fragment stopped the scene */
        /* (MQ101: "the key is Ralof's" is set at the end of one phase, and the next two go by it) */
        r->settle = !stack ? 0.f : stack == OSK_SCRIPT_STACK_DEFERRED ? 0.6f : 0.1f;
        r->settle_stack = stack == OSK_SCRIPT_STACK_DEFERRED ? 0 : stack;
        if (stack == OSK_SCRIPT_STACK_DEFERRED) OSK_APPROX("scene.settle_deferred");
        r->phase++;
        r->phase_started = 0;
    }
}

void osk_quest_scenes_update(OskQuestSys *qs, f32 dt) {
    if (g_trace < 0) { const char *e = getenv("OSK_QUEST_TRACE"); g_trace = e && e[0] == '1'; }
    if (qs->nscene_stop) scene_stop_step(qs, dt);
    says_step(qs, dt);
    for (u32 i = 0; i < OSK_Q_MAX_SCENES; i++)
        if (qs->scenes[i].scene) step_scene(qs, &qs->scenes[i], dt);
}

/* Scenes flagged "begin on quest start" (FNAM 0x1) of a quest that just started. */
void osk_q2_quest_started(OskQuestSys *qs, u32 quest) {
    if (!qs->t.scen || qs->cfg.instant_scenes) return;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.scen;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.scen + h->keys_offset);
    const OskRecScen *rows = (const OskRecScen *)((const u8 *)qs->t.scen + h->rows_offset);
    for (u32 i = 0; i < h->count; i++)
        if (rows[i].quest == quest && (rows[i].flags & 0x1)) osk_quest_scene_start(qs, keys[i]);
}

/* Simulated player (replay bot): a running scene of `quest` (0 = any) whose current phase waits on GetDistance between
 * the player and an actor ("come here": MQ101 KeepIntroScene, Hadvar cuts the bonds). Returns that actor (0 = none)
 * and the distance the condition wants. */
u32 osk_quest_scene_player_goal(OskQuestSys *qs, u32 quest, f32 *within) {
    for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
        SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? scen(qs, r->scene) : NULL;
        if (!s || (quest && s->quest != quest) || r->phase < 0 || r->phase >= (s32)s->phases.count || !r->phase_started) continue;
        const OskRecScenePhase *p = (const OskRecScenePhase *)osk_rec_list(qs->t.scen, s->phases, 6) + r->phase;
        const OskRecCond *c = p->done.count ? osk_quest_cond_at(qs, p->done.first) : NULL;
        for (u32 i = 0; c && i < p->done.count; i++) {
            if (c[i].func != 1 /* GetDistance */ || (c[i].op != OSK_COND_LT && c[i].op != OSK_COND_LE)) continue;
            u32 subj = c[i].run_on == OSK_COND_RUN_ALIAS && c[i].param3 >= 0 ? osk_quest_alias_ref(qs, s->quest, (u32)c[i].param3)
                     : c[i].run_on == OSK_COND_RUN_REFERENCE ? c[i].reference
                     : c[i].run_on == OSK_COND_RUN_SUBJECT ? OSK_PLAYER_REF : 0;
            u32 other = subj == OSK_PLAYER_REF ? c[i].param1 : c[i].param1 == OSK_PLAYER_REF ? subj : 0;
            if (!other || other == OSK_PLAYER_REF) continue;
            if (within) *within = (c[i].flags & OSK_COND_F_USE_GLOBAL) ? 128.f : c[i].value.f;
            return other;
        }
    }
    return 0;
}


int osk_quest_scene_waiting_stage(OskQuestSys *qs, u32 quest, u32 *wait_quest, u32 *wait_stage) {
    for (u32 k = 0; k < OSK_Q_MAX_SCENES; k++) {
        SceneRun *r = &qs->scenes[k];
        const OskRecScen *s = r->scene ? scen(qs, r->scene) : NULL;
        if (!s || (quest && s->quest != quest) || r->phase < 0 || r->phase >= (s32)s->phases.count || !r->phase_started) continue;
        const OskRecScenePhase *p = (const OskRecScenePhase *)osk_rec_list(qs->t.scen, s->phases, 6) + r->phase;
        const OskRecCond *c = p->done.count ? osk_quest_cond_at(qs, p->done.first) : NULL;
        for (u32 i = 0; c && i < p->done.count; i++) {
            /* GetStageDone(quest, stage) == 1, or GetStage >= stage */
            if (c[i].func == OSK_CF_GET_STAGE_DONE && c[i].op == OSK_COND_EQ && c[i].value.f == 1.f && !osk_quest_stage_done(qs, c[i].param1, c[i].param2)) {
                *wait_quest = c[i].param1;
                *wait_stage = c[i].param2;
                return 1;
            }
            if (c[i].func == OSK_CF_GET_STAGE && c[i].op == OSK_COND_GE && !(c[i].flags & OSK_COND_F_USE_GLOBAL) &&
                c[i].run_on == OSK_COND_RUN_SUBJECT && c[i].param1 &&
                osk_quest_stage_done(qs, c[i].param1, (u32)c[i].value.f) == 0) {
                *wait_quest = c[i].param1;
                *wait_stage = (u32)c[i].value.f;
                return 1;
            }
        }
    }
    return 0;
}
