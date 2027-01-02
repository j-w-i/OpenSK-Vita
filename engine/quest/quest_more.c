/* Papyrus natives the quests need beyond quest_natives.c / quest_ai.c: bounties, teleports to a package's place, objects
 * that glide (TranslateTo), spoken lines, what scripts ask of actors, weather and math. Receivers as in quest_natives.c. */
#include "quest/quest_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/fidelity.h"
#include "core/log.h"

#include <osk/actor_values.h>
#include <osk/bodyfx.h>
#include <osk/records_door.h>
#include <osk/records_ext.h>
#include <osk/records_magic.h>
#include <osk/records_subrec.h>

#define QS(u) ((OskQuestSys *)(u))
#define DEG 57.29578f
#define BOUNTY(violent) (violent ? 2u : 1u) /* KV_GLOBAL_EXTRA second keys (0: the extra globals) */
#define WEATHER_KEY 3u
#define CRIME_FACTION 4u

static s32 ai(const OskScriptCall *c, u32 i, s32 def) {
    if (i >= c->argc) return def;
    const OskScriptValue v = c->args[i];
    return v.type == OSK_SCR_T_FLOAT ? (s32)v.v.f : v.v.i;
}
static f32 af(const OskScriptCall *c, u32 i, f32 def) {
    if (i >= c->argc) return def;
    const OskScriptValue v = c->args[i];
    return v.type == OSK_SCR_T_FLOAT ? v.v.f : (f32)v.v.i;
}
static int ab(const OskScriptCall *c, u32 i, int def) { return i < c->argc ? c->args[i].v.i != 0 : def; }
static u32 resolve(OskQuestSys *qs, OskScriptValue v) {
    if (v.type != OSK_SCR_T_OBJECT) return 0;
    return v.aux ? osk_quest_alias_ref(qs, v.v.u, (u32)v.aux - 1) : v.v.u;
}
static u32 self_of(OskQuestSys *qs, const OskScriptCall *c) { return resolve(qs, c->self); }
static u32 arg_of(OskQuestSys *qs, const OskScriptCall *c, u32 i) { return i < c->argc ? resolve(qs, c->args[i]) : 0; }
static int done(OskScriptCall *c) { (void)c; return OSK_SCRIPT_DONE; }
static int ret_b(OskScriptCall *c, int b) { c->ret = osk_script_bool(b); return OSK_SCRIPT_DONE; }
static int ret_i(OskScriptCall *c, s32 i) { c->ret = osk_script_int(i); return OSK_SCRIPT_DONE; }
static int ret_f(OskScriptCall *c, f32 f) { c->ret = osk_script_float(f); return OSK_SCRIPT_DONE; }
static int ret_o(OskScriptCall *c, u32 f) { c->ret = f ? osk_script_obj(f, 0) : osk_script_none(); return OSK_SCRIPT_DONE; }
static int nothing(OskScriptCall *c, void *u) { (void)u; return done(c); } /* shows or sounds like something we do not do */

/* ---- math ---- */
static int m_sin(OskScriptCall *c, void *u) { (void)u; return ret_f(c, sinf(af(c, 0, 0.f) / DEG)); }
static int m_cos(OskScriptCall *c, void *u) { (void)u; return ret_f(c, cosf(af(c, 0, 0.f) / DEG)); }
static int m_tan(OskScriptCall *c, void *u) { (void)u; return ret_f(c, tanf(af(c, 0, 0.f) / DEG)); }
static int m_asin(OskScriptCall *c, void *u) { (void)u; return ret_f(c, asinf(fmaxf(-1.f, fminf(1.f, af(c, 0, 0.f)))) * DEG); }
static int m_acos(OskScriptCall *c, void *u) { (void)u; return ret_f(c, acosf(fmaxf(-1.f, fminf(1.f, af(c, 0, 0.f)))) * DEG); }
static int m_atan(OskScriptCall *c, void *u) { (void)u; return ret_f(c, atanf(af(c, 0, 0.f)) * DEG); }

/* ---- bounties ---- */
static u32 *bounty(OskQuestSys *qs, u32 faction, int violent, int create) {
    return faction ? osk_q_kv(qs, KV_GLOBAL_EXTRA, faction, BOUNTY(violent), create) : NULL;
}
static s32 bounty_of(OskQuestSys *qs, u32 faction, int violent) {
    const u32 *v = bounty(qs, faction, violent, 0);
    return v ? (s32)*v : 0;
}
s32 osk_q_bounty(OskQuestSys *qs, u32 faction, int violent) { return bounty_of(qs, faction, violent); }
static void bounty_set(OskQuestSys *qs, u32 faction, int violent, s32 gold) {
    u32 *v = bounty(qs, faction, violent, 1);
    if (v) *v = gold > 0 ? (u32)gold : 0u;
}
static int fa_bounty(OskScriptCall *c, void *u) { const u32 f = self_of(QS(u), c); return ret_i(c, bounty_of(QS(u), f, 0) + bounty_of(QS(u), f, 1)); }
static int fa_bounty_quiet(OskScriptCall *c, void *u) { return ret_i(c, bounty_of(QS(u), self_of(QS(u), c), 0)); }
static int fa_bounty_violent(OskScriptCall *c, void *u) { return ret_i(c, bounty_of(QS(u), self_of(QS(u), c), 1)); }
static int fa_set_bounty(OskScriptCall *c, void *u) { bounty_set(QS(u), self_of(QS(u), c), 0, ai(c, 0, 0)); return done(c); }
static int fa_set_bounty_violent(OskScriptCall *c, void *u) { bounty_set(QS(u), self_of(QS(u), c), 1, ai(c, 0, 0)); return done(c); }
static int fa_mod_bounty(OskScriptCall *c, void *u) {
    const u32 f = self_of(QS(u), c);
    const int violent = ab(c, 1, 0);
    bounty_set(QS(u), f, violent, bounty_of(QS(u), f, violent) + ai(c, 0, 0));
    osk_q_crime_note(QS(u), f, ai(c, 0, 0), violent, 0);
    return done(c);
}
#define GOLD 0xFu
static void bounty_clear(OskQuestSys *qs, u32 faction) { /* paid or served: the murder and the attack are settled with it */
    bounty_set(qs, faction, 0, 0);
    bounty_set(qs, faction, 1, 0);
    osk_q_kv_remove(qs, KV_CRIME, faction, OSK_QC_MURDER);
    osk_q_kv_remove(qs, KV_CRIME, faction, OSK_QC_ATTACK);
}
u32 osk_quest_crime_gold(OskQuestSys *qs, u32 victim, u32 criminal, u32 faction, s32 gold, int violent, s32 crime) {
    if (!qs || !faction || gold <= 0) return 0;
    if (criminal == OSK_PLAYER_REF) {
        bounty_set(qs, faction, violent, bounty_of(qs, faction, violent) + gold);
        osk_q_crime_note(qs, faction, gold, violent, 0);
    }
    return osk_quest_story_crime_gold(qs, victim, criminal, faction, gold, crime);
}
void osk_quest_set_crime_gold(OskQuestSys *qs, u32 faction, int violent, s32 gold) {
    if (!qs || !faction) return;
    bounty_set(qs, faction, violent, gold);
    if (!bounty_of(qs, faction, 0) && !bounty_of(qs, faction, 1)) bounty_clear(qs, faction);
}
static int fa_pay_bounty(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 f = self_of(qs, c);
    const s32 have = osk_q_item_count(qs, OSK_PLAYER_REF, GOLD), owe = bounty_of(qs, f, 0) + bounty_of(qs, f, 1);
    if (owe > 0 && have > 0) osk_q_item_add(qs, OSK_PLAYER_REF, GOLD, owe < have ? -owe : -have);
    bounty_clear(qs, f);
    return done(c);
}
void osk_q_cell_crossed(OskQuestSys *qs, u32 ref, int was_loaded) {
    const int now = osk_q_ref_loaded(qs, ref);
    if (now != was_loaded) osk_q_ref_event(qs, ref, osk_script_name(qs->vm, now ? "onattachedtocell" : "ondetachedfromcell"), NULL, 0);
}
static void place(OskQuestSys *qs, u32 ref, const f32 pos[3], const f32 rot[3], u32 world, u32 cell) {
    if (!ref) return;
    if (ref == OSK_PLAYER_REF) {
        if (qs->cfg.hooks.player_moved) qs->cfg.hooks.player_moved(qs->cfg.hooks.user, pos, rot ? rot[2] : 0.f, world, cell);
        memcpy(qs->player_pos, pos, 12);
        qs->player_world = world;
        qs->player_cell = cell;
        qs->player_move_pending = 900;
        return;
    }
    const int was_loaded = osk_q_ref_loaded(qs, ref);
    RefState *r = osk_q_ref(qs, ref, 1);
    if (!r) return;
    if (!rot && !(r->flags & RS_MOVED)) osk_q_ref_loc(qs, ref, NULL, r->rot, NULL, NULL);
    memcpy(r->pos, pos, 12);
    if (rot) memcpy(r->rot, rot, 12);
    if (r->world != world || r->cell != cell || !(r->flags & RS_MOVED)) osk_q_ref_said(qs, ref); /* it may leave the place it stood in */
    r->world = world;
    r->cell = cell;
    r->flags = RS_PLACE_NEXT(r->flags | RS_MOVED);
    osk_q_cell_crossed(qs, ref, was_loaded);
}
static int place_at(OskQuestSys *qs, u32 ref, u32 at) {
    f32 p[3], rot[3];
    u32 w = 0, cl = 0;
    if (!at || !osk_q_ref_loc(qs, at, p, rot, &w, &cl)) return 0;
    place(qs, ref, p, rot, w, cl);
    return 1;
}
static int fa_jail(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 f = self_of(qs, c);
    const OskRecFact *r = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, f) : NULL;
    bounty_clear(qs, f);
    if (r) place_at(qs, OSK_PLAYER_REF, r->jail_marker);
    return done(c);
}
/* No reaction between the two factions but a mark with a time (TESV.exe 0x55cfb0, 0x55d010): it is over after
 * iCrimeEnemyCoolDownTimer (24) game hours. While he is one to be attacked on sight (a vampire who shows it) it goes on: the
 * scripts say it once. */
#define ENEMY_COOLS_H 24u
void osk_q_player_enemy(OskQuestSys *qs, u32 f, int on) {
    if (!f) return;
    if (!on) { osk_q_kv_remove(qs, KV_CRIME, f, OSK_QC_PLAYER_ENEMY); return; }
    for (int i = 0; i < 2; i++) {
        u32 *k = osk_q_kv(qs, KV_CRIME, i ? 0u : f, OSK_QC_PLAYER_ENEMY, 1);
        if (k) *k = (u32)(qs->game_days * 24.0) + 1u;
    }
}
int osk_q_is_player_enemy(OskQuestSys *qs, u32 f) {
    const u32 *k = f && osk_q_kv(qs, KV_CRIME, 0, OSK_QC_PLAYER_ENEMY, 0) ? osk_q_kv(qs, KV_CRIME, f, OSK_QC_PLAYER_ENEMY, 0) : NULL;
    if (!k || !*k) return 0;
    return (u32)(qs->game_days * 24.0) + 1u < *k + ENEMY_COOLS_H || (osk_quest_actor_state(qs, OSK_PLAYER_REF) & OSK_QAS_ATTACK_ON_SIGHT) != 0;
}
static int fa_player_enemy(OskScriptCall *c, void *u) {
    osk_q_player_enemy(QS(u), self_of(QS(u), c), ab(c, 0, 1));
    return done(c);
}

/* ---- actors ---- */
u32 osk_q_crime_faction(OskQuestSys *qs, u32 actor) {
    const u32 *k = osk_q_kv(qs, KV_GLOBAL_EXTRA, actor, CRIME_FACTION, 0);
    const OskRecNpc *n = k ? NULL : osk_q_actor_npc_part(qs, actor, OSK_TPL_FACTIONS);
    return k ? *k : n ? n->crime_faction : 0;
}
static int a_crime_faction(OskScriptCall *c, void *u) {
    const u32 a = self_of(QS(u), c);
    const u32 *k = osk_q_kv(QS(u), KV_GLOBAL_EXTRA, a, CRIME_FACTION, 0);
    const OskRecNpc *n = k ? NULL : osk_q_actor_npc_part(QS(u), a, OSK_TPL_FACTIONS);
    return ret_o(c, k ? *k : n ? n->crime_faction : 0);
}
static int a_set_crime_faction(OskScriptCall *c, void *u) {
    u32 *k = osk_q_kv(QS(u), KV_GLOBAL_EXTRA, self_of(QS(u), c), CRIME_FACTION, 1);
    if (k) *k = arg_of(QS(u), c, 0);
    return done(c);
}
static int a_leave_factions(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    if (!a) return done(c);
    /* Clear dynamically added KV_FACTION entries as well as base NPC_ factions */
    for (u32 i = osk_q_kv_next(qs, 0, KV_FACTION); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_FACTION)) {
        u32 fac = 0;
        if (qs->kv[i].kind && osk_q_kv_slot_ab(&qs->kv[i], KV_FACTION, a, &fac))
            qs->kv[i].val = 999u; /* rank -1: no member */
    }
    const OskRecNpc *n = osk_q_actor_npc_part(qs, a, OSK_TPL_FACTIONS);
    const u32 *e = n ? osk_q_list(qs->t.npc, n->factions, 2) : NULL;
    for (u32 i = 0; e && i < n->factions.count; i++) {
        u32 *v = osk_q_kv(qs, KV_FACTION, a, e[2 * i], 1);
        if (v) *v = 999u; /* rank -1: no member */
    }
    osk_q_alias_leaves_factions(qs, a);
    return done(c);
}
static int ab_sex(OskScriptCall *c, void *u) {
    const OskRecNpc *n = osk_q_npc_part(QS(u), self_of(QS(u), c), OSK_TPL_TRAITS);
    return ret_i(c, self_of(QS(u), c) == 7u ? QS(u)->cfg.player_female : n ? (s32)(n->acbs_flags & 1u) : -1);
}
static int ab_unique(OskScriptCall *c, void *u) {
    const OskRecNpc *n = osk_q_npc_part(QS(u), self_of(QS(u), c), OSK_TPL_BASE_DATA);
    return ret_b(c, n && (n->acbs_flags & 0x20u));
}
static int a_to_package(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    f32 p[3];
    u32 w = 0, cl = 0;
    if (osk_q_ai_package_place(qs, a, p, &w, &cl)) place(qs, a, p, NULL, w, cl);
    return done(c);
}
static int a_enable_ai(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    const int off = !ab(c, 0, 1);
    osk_q_set_restrained(qs, a, off);
    RefState *r = osk_q_ref(qs, a, 0);
    if (r) r->flags = off ? r->flags | RS_AI_OFF : r->flags & ~(u32)RS_AI_OFF;
    return done(c);
}
static int a_heal(OskScriptCall *c, void *u) {
    const u32 a = self_of(QS(u), c);
    f32 is = 0.f, full = 0.f;
    if (osk_quest_actor_value(QS(u), a, OSK_AV_IDX_HEALTH, 0, &is) && osk_quest_actor_value(QS(u), a, OSK_AV_IDX_HEALTH, 1, &full) && full > is)
        osk_q_av_mod(QS(u), a, OSK_AV_IDX_HEALTH, full - is);
    return done(c);
}
/* ProcessTrapHit(akTrap, afDamage, afPushback, velocity xyz, position xyz, aeMaterial, afStagger) */
static int r_trap_hit(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 who = self_of(qs, c);
    const f32 dmg = af(c, 1, 0.f), push = af(c, 2, 0.f), stagger = af(c, 10, 0.f);
    /* (57 of armour in two pieces take 12.84 % off it in the game, as off any blow) */
    if (dmg > 0.f) osk_q_av_mod(qs, who, OSK_AV_IDX_HEALTH, -dmg * (qs->wf.through_armor ? qs->wf.through_armor(qs->wf.user, who) : 1.f));
    if (who && (push > 0.f || stagger > 0.f) && qs->wf.push_actor_away) qs->wf.push_actor_away(qs->wf.user, arg_of(qs, c, 0), who, 0.f); /* (0: staggers) */
    return done(c);
}
int osk_q_detects(const OskQuestSys *qs, u32 who, u32 whom) { /* near enough to notice: how well anyone hides is not asked */
    f32 a[3], b[3];
    u32 wa = 0, wb = 0, ca = 0, cb = 0;
    if (!who || !whom || osk_q_ref_dead((OskQuestSys *)qs, who) || !osk_q_ref_loc(qs, whom, a, NULL, &wa, &ca) || !osk_q_ref_loc(qs, who, b, NULL, &wb, &cb) ||
        wa != wb || ca != cb)
        return 0;
    const f32 x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z < 1200.f * 1200.f;
}
static int a_detected(OskScriptCall *c, void *u) { /* IsDetectedBy */
    OskQuestSys *qs = QS(u);
    const u32 by = arg_of(qs, c, 0), who = self_of(qs, c);
    const f32 v = osk_q_cond_value(qs, OSK_CF_GET_DETECTED, by, who, 0);
    return ret_b(c, v != 0.f);
}
static int a_talks_to(OskScriptCall *c, void *u) {
    const u32 a = self_of(QS(u), c), t = QS(u)->talking;
    return ret_o(c, !t ? 0u : a == t ? OSK_PLAYER_REF : a == OSK_PLAYER_REF ? t : 0u);
}
static int r_in_dialogue(OskScriptCall *c, void *u) { const u32 a = self_of(QS(u), c); return ret_b(c, a && a == QS(u)->talking); }
static int r_current_scene(OskScriptCall *c, void *u) { return ret_o(c, osk_q_scene_of(QS(u), self_of(QS(u), c))); }
static int r_say(OskScriptCall *c, void *u) { /* Say(topic, speak as, in the player's head) */
    const u32 as = arg_of(QS(u), c, 1);
    osk_q_say(QS(u), as ? as : self_of(QS(u), c), arg_of(QS(u), c, 0));
    return done(c);
}

/* ---- objects ---- */
static int r_reset(OskScriptCall *c, void *u) { /* back where and how it was placed */
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c), to = arg_of(qs, c, 0);
    RefState *r = osk_q_ref(qs, ref, 0);
    if (r && !(r->flags & RS_DYNAMIC)) {
        if (r->flags & RS_OPEN_SET) qs->door_gen++;
        r->flags = RS_PLACE_NEXT(r->flags & ~(u32)(RS_MOVED | RS_OPEN | RS_OPEN_SET | RS_LOCKED | RS_LOCKED_SET));
    }
    osk_q_clear_destruction(qs, ref);
    /* one who fell lives again, with what they had: the war's reinforcements are the fallen themselves
     * (CWReinforcementControllerScript) */
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    const int body = l && l->flags & OSK_REFL_STARTS_DEAD; /* (one that was placed as a body stays one) */
    if (!body && osk_quest_ref_is_actor(qs, ref) && osk_q_ref_dead(qs, ref) && osk_quest_ref_resurrect(qs, ref)) {
        osk_q_x_set(qs, ref, OSK_QX_DEATH_MINUTE, 0);
        if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_RESPAWN, ref, 0, 0, NULL, 0, NULL);
    }
    if (to) place_at(qs, ref, to);
    return done(c);
}
static int r_heading(OskScriptCall *c, void *u) { return ret_f(c, osk_q_heading(QS(u), self_of(QS(u), c), arg_of(QS(u), c, 0))); } /* -180..180, right is more */
static int r_actor_owner(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 o = 0;
    osk_quest_owner(qs, self_of(qs, c), &o);
    return ret_o(c, o && !(qs->t.fact && osk_rec_find(qs->t.fact, o)) ? o : 0);
}
static int r_faction_owner(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    u32 o = 0;
    osk_quest_owner(qs, self_of(qs, c), &o);
    return ret_o(c, o && qs->t.fact && osk_rec_find(qs->t.fact, o) ? o : 0);
}
static int act(OskQuestSys *qs, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s);
static int r_drop(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), item = arg_of(qs, c, 0);
    const s32 n = ai(c, 1, 1), have = osk_q_item_count(qs, a, item);
    if (!item || n <= 0 || have <= 0) return ret_o(c, 0);
    if (osk_q_is_objref(qs, item)) {
        osk_q_item_add(qs, a, item, n < have ? -n : -have);
        return ret_o(c, (osk_q_set_disabled(qs, item, 0), place_at(qs, item, a), item));
    }
    const u32 made = osk_q_place(qs, item, a);
    if (n > 1 || a != OSK_PLAYER_REF || !made || !act(qs, OSK_QDO_DROPPED, made, item, 0, NULL, 0, NULL)) osk_q_item_add(qs, a, item, n < have ? -n : -have);
    return ret_o(c, made);
}
static int r_furniture_busy(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 f = self_of(qs, c);
    int busy = f && qs->player_seat == f;
    /* Who stands there, not whose package once led there: a miner who was killed or got up kept his vein "in use", and its script
     * then let the player dig for nothing (it listens for his blows only at a free one). */
    const int seen = f && !busy && qs->wf.furniture_used ? qs->wf.furniture_used(qs->wf.user, f) : -1;
    if (seen >= 0) return ret_b(c, seen);
    for (u32 i = 0; f && i < OSK_Q_AI_MAX && !busy; i++) busy = qs->ai[i].ref && qs->ai[i].target == f && qs->ai[i].used && !osk_quest_ref_dead(qs, qs->ai[i].ref);
    return ret_b(c, busy);
}
static int r_to_map(OskScriptCall *c, void *u) {
    if (QS(u)->cfg.hooks.map_marker) QS(u)->cfg.hooks.map_marker(QS(u)->cfg.hooks.user, self_of(QS(u), c), ab(c, 0, 0));
    return done(c);
}
static int c_public(OskScriptCall *c, void *u) {
    u32 *k = osk_q_kv(QS(u), KV_OWNER, self_of(QS(u), c), 0, 1);
    if (k) *k = 0;
    return done(c);
}
/* Where one arrives at a map marker: the heading marker it is linked to. The map leaves out those without a picture (the
 * ferry's by Castle Volkihar), so they are not in marker_arrival's list. */
static u32 marker_heading(OskQuestSys *qs, u32 marker) {
    const OskRecRefLoc *l = osk_q_ref_base(qs, marker) == 0x10u ? osk_q_refl(qs, marker) : NULL;
    const u32 *e = l && l->linked.count ? osk_q_list(qs->t.refl, l->linked, 2) : NULL;
    for (u32 i = 0; e && i < l->linked.count; i++) if (!e[2 * i] && e[2 * i + 1]) return e[2 * i + 1];
    return marker;
}
static int g_fast_travel(OskScriptCall *c, void *u) {
    QS(u)->fast_travelling = 1;
    const u32 to = arg_of(QS(u), c, 0);
    f32 pos[3], rot[3] = {0};
    u32 world = 0;
    /* the carriages name the towns' map markers, which the records know no place of */
    if (QS(u)->cfg.hooks.marker_arrival && QS(u)->cfg.hooks.marker_arrival(QS(u)->cfg.hooks.user, to, pos, &rot[2], &world))
        place(QS(u), OSK_PLAYER_REF, pos, rot, world, 0);
    else if (!place_at(QS(u), OSK_PLAYER_REF, marker_heading(QS(u), to))) OSK_LOGW("quest: FastTravel to %08x: it is nowhere", (unsigned)to);
    QS(u)->fast_travelling = 0;
    return done(c);
}
int osk_quest_fast_travelling(const OskQuestSys *qs) { return qs && qs->fast_travelling; }
static int g_controls(OskScriptCall *c, u32 bit, OskQuestSys *qs) { return ret_b(c, !(qs->player_controls & (1u << bit))); }
static int g_can_move(OskScriptCall *c, void *u) { return g_controls(c, 0, QS(u)); }
static int g_can_fight(OskScriptCall *c, void *u) { return g_controls(c, 1, QS(u)); }
static int loc_common_parent(OskScriptCall *c, void *u) { /* HasCommonParent(other, keyword) */
    OskQuestSys *qs = QS(u);
    const u32 other = arg_of(qs, c, 0), kw = arg_of(qs, c, 1);
    for (u32 l = self_of(qs, c), d = 0; l && d < 8; d++) {
        const OskRecLctn *r = qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, l) : NULL;
        if (!r) break;
        const u32 *k = osk_q_list(qs->t.lctn, r->keywords, 1);
        int has = !kw;
        for (u32 i = 0; i < r->keywords.count; i++) has |= k[i] == kw;
        if (has && osk_q_loc_within(qs, other, l)) return ret_b(c, 1);
        l = r->parent;
    }
    return ret_b(c, 0);
}

/* ---- things that glide: TranslateTo(x, y, z, turn x, y, z, speed, turn speed), SplineTranslateTo(.., bend, speed, turn speed):
 * OnTranslationAlmostComplete (time to send it on), OnTranslationComplete; OnTranslationFailed when it was stopped or is gone ---- */
static int act(OskQuestSys *qs, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s);
#define SLIDE_NEAR_S 0.25f /* [ASSUMED] how long before it is there it is "almost" there */
static void slide_event(OskQuestSys *qs, u32 ref, const char *event) {
    const u32 name = osk_script_name(qs->vm, event);
    if (name != OSK_SCR_NONE) osk_q_ref_event(qs, ref, name, NULL, 0);
}
static void ahead(const f32 rot[3], f32 out[3]) { out[0] = sinf(rot[2]) * cosf(rot[0]), out[1] = cosf(rot[2]) * cosf(rot[0]), out[2] = -sinf(rot[0]); }
static int slide_to(OskScriptCall *c, OskQuestSys *qs, u32 ref, const f32 to[3], const f32 turn[3], f32 bend, f32 speed, f32 turn_speed) {
    u32 w = 0, cl = 0, at = OSK_Q_SLIDES;
    f32 p[3], rot[3];
    for (u32 i = 0; i < OSK_Q_SLIDES; i++) {
        if (qs->slides[i].ref == ref) { at = i; break; }
        if (!qs->slides[i].ref && at == OSK_Q_SLIDES) at = i;
    }
    if (!osk_q_ref_loc(qs, ref, p, rot, &w, &cl)) return done(c);
    if (at == OSK_Q_SLIDES) { place(qs, ref, to, turn, w, cl); slide_event(qs, ref, "ontranslationcomplete"); return done(c); }
    memcpy(qs->slides[at].to, to, 12);
    memcpy(qs->slides[at].turn, turn, 12);
    qs->slides[at].ref = ref;
    qs->slides[at].speed = speed;
    memset(&qs->slide_way[at], 0, sizeof qs->slide_way[at]);
    memcpy(qs->slide_way[at].from, p, 12);
    ahead(rot, qs->slide_way[at].dir);
    qs->slide_way[at].bend = bend > 0.f ? bend : 0.f;
    qs->slide_way[at].turn_speed = turn_speed > 0.f ? turn_speed / DEG : 0.f;
    const f32 f[9] = {to[0], to[1], to[2], turn[0], turn[1], turn[2], speed, qs->slide_way[at].turn_speed, qs->slide_way[at].bend};
    act(qs, OSK_QDO_TRANSLATE, ref, 1, 0, f, 9, NULL);
    return done(c);
}
static int slide_start(OskScriptCall *c, void *u, f32 bend, f32 speed, f32 turn_speed) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c);
    f32 p[3], rot[3], to[3], turn[3];
    if (!ref || ref == OSK_PLAYER_REF || !osk_q_ref_loc(qs, ref, p, rot, NULL, NULL)) return done(c);
    for (u32 i = 0; i < 3; i++) {
        to[i] = af(c, i, p[i]);
        turn[i] = af(c, 3 + i, rot[i] * DEG) / DEG;
    }
    return slide_to(c, qs, ref, to, turn, bend, speed, turn_speed);
}
static int r_slide(OskScriptCall *c, void *u) { return slide_start(c, u, 0.f, af(c, 6, 100.f), af(c, 7, 0.f)); }
static int r_slide_bend(OskScriptCall *c, void *u) { return slide_start(c, u, af(c, 6, 0.f), af(c, 7, 100.f), af(c, 8, 0.f)); }
static int r_slide_stop(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c);
    for (u32 i = 0; ref && i < OSK_Q_SLIDES; i++)
        if (qs->slides[i].ref == ref) {
            qs->slides[i].ref = 0;
            act(qs, OSK_QDO_TRANSLATE, ref, 0, 0, NULL, 0, NULL);
            slide_event(qs, ref, "ontranslationfailed");
        }
    return done(c);
}
int osk_quest_ref_glides(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; qs && ref && i < OSK_Q_SLIDES; i++) if (qs->slides[i].ref == ref) return 1;
    return 0;
}
void osk_q_slides_step(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < OSK_Q_SLIDES; i++) {
        const u32 ref = qs->slides[i].ref;
        if (!ref) continue;
        f32 p[3], rot[3], left = 0.f;
        u32 w = 0, cl = 0;
        if (!osk_q_ref_loc(qs, ref, p, rot, &w, &cl)) { qs->slides[i].ref = 0; slide_event(qs, ref, "ontranslationfailed"); continue; }
        const f32 *to = qs->slides[i].to, *turn = qs->slides[i].turn, step = qs->slides[i].speed * dt;
        f32 part = 1.f; /* of the way that is left, this much now */
        if (qs->slide_way[i].bend > 0.f) { /* a curve that sets out the way it faces and comes in the way it will face */
            const f32 *a = qs->slide_way[i].from, b = qs->slide_way[i].bend, t0 = qs->slide_way[i].t;
            f32 d1[3], v = 0.f;
            ahead(turn, d1);
            for (u32 k = 0; k < 3; k++) {
                const f32 g = (6.f * t0 * t0 - 6.f * t0) * (a[k] - to[k]) + (3.f * t0 * t0 - 4.f * t0 + 1.f) * qs->slide_way[i].dir[k] * b + (3.f * t0 * t0 - 2.f * t0) * d1[k] * b;
                v += g * g;
            }
            v = sqrtf(v);
            f32 t = t0 + step / (v > 1.f ? v : 1.f);
            t = t < 1.f && step > 0.f ? t : 1.f;
            const f32 t2 = t * t, t3 = t2 * t;
            part = t >= 1.f ? 1.f : (t - t0) / (1.f - t0);
            for (u32 k = 0; k < 3; k++)
                p[k] = t >= 1.f ? to[k] : (2.f * t3 - 3.f * t2 + 1.f) * a[k] + (t3 - 2.f * t2 + t) * qs->slide_way[i].dir[k] * b + (3.f * t2 - 2.f * t3) * to[k] + (t3 - t2) * d1[k] * b;
            qs->slide_way[i].t = t;
            left = (1.f - t) * v;
        } else {
            f32 d[3], len = 0.f;
            for (u32 k = 0; k < 3; k++) { d[k] = to[k] - p[k]; len += d[k] * d[k]; }
            len = sqrtf(len);
            part = step <= 0.f || step >= len || len < 0.01f ? 1.f : step / len;
            for (u32 k = 0; k < 3; k++) p[k] = part >= 1.f ? to[k] : p[k] + d[k] * part;
            left = part >= 1.f ? 0.f : len - step;
        }
        int turned = 1;
        for (u32 k = 0; k < 3; k++) {
            f32 a = turn[k] - rot[k];
            a -= 6.2831853f * floorf((a + 3.14159265f) / 6.2831853f);
            const f32 most = qs->slide_way[i].turn_speed * dt;
            if (most > 0.f && fabsf(a) > most) { rot[k] += a > 0.f ? most : -most; turned = 0; } /* as fast as it may */
            else if (most > 0.f || part >= 1.f) rot[k] = turn[k];
            else rot[k] += a * part;
        }
        place(qs, ref, p, rot, w, cl);
        if (!qs->slide_way[i].near_told && left <= qs->slides[i].speed * SLIDE_NEAR_S) {
            qs->slide_way[i].near_told = 1;
            slide_event(qs, ref, "ontranslationalmostcomplete");
        }
        if (part < 1.f || !turned) continue;
        qs->slides[i].ref = 0;
        act(qs, OSK_QDO_TRANSLATE, ref, 2, 0, NULL, 0, NULL);
        slide_event(qs, ref, "ontranslationcomplete");
    }
}

/* ---- who sees what: RegisterForLOS(viewer, target): OnGainLOS / OnLostLOS ---- */
static int los_add(OskScriptCall *c, void *u, u8 once) {
    OskQuestSys *qs = QS(u);
    const u32 who = arg_of(qs, c, 0), what = arg_of(qs, c, 1);
    u32 at = OSK_Q_LOS;
    if (!who || !what) return done(c);
    for (u32 i = 0; i < OSK_Q_LOS; i++) {
        const int same = qs->los[i].self.v.u == c->self.v.u && qs->los[i].self.aux == c->self.aux && qs->los[i].what == what;
        if (qs->los[i].who && same) { at = i; break; }
        if (!qs->los[i].who && at == OSK_Q_LOS) at = i;
    }
    if (at == OSK_Q_LOS) return done(c);
    qs->los[at].self = c->self;
    qs->los[at].who = who;
    qs->los[at].what = what;
    qs->los[at].once = once; /* 1 gain, 2 loss */
    qs->los[at].sees = once == 2;
    return done(c);
}
static int n_los(OskScriptCall *c, void *u) { return los_add(c, u, 0); }
static int n_los_gain(OskScriptCall *c, void *u) { return los_add(c, u, 1); }
static int n_los_lost(OskScriptCall *c, void *u) { return los_add(c, u, 2); }
static int n_los_end(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 what = arg_of(qs, c, 1);
    for (u32 i = 0; i < OSK_Q_LOS; i++)
        if (qs->los[i].self.v.u == c->self.v.u && qs->los[i].self.aux == c->self.aux && qs->los[i].what == what) qs->los[i].who = 0;
    return done(c);
}
#define LOS_FAR 3000.f
void osk_q_los_step(OskQuestSys *qs, f32 dt) {
    if ((qs->los_t -= dt) > 0.f) return;
    qs->los_t = 0.5f;
    for (u32 i = 0; i < OSK_Q_LOS; i++) {
        if (!qs->los[i].who) continue;
        f32 a[3], b[3];
        u32 wa = 0, wb = 0, ca = 0, cb = 0;
        int sees = !osk_quest_ref_disabled(qs, qs->los[i].what);
        if (sees && qs->wf.has_los) {
            int r = qs->wf.has_los(qs->wf.user, qs->los[i].who, qs->los[i].what);
            if (r >= 0) sees = r;
            else sees = osk_q_ref_loc(qs, qs->los[i].who, a, NULL, &wa, &ca) &&
                        osk_q_ref_loc(qs, qs->los[i].what, b, NULL, &wb, &cb) && wa == wb && ca == cb &&
                        (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]) < LOS_FAR * LOS_FAR;
        } else if (sees) {
            sees = osk_q_ref_loc(qs, qs->los[i].who, a, NULL, &wa, &ca) &&
                   osk_q_ref_loc(qs, qs->los[i].what, b, NULL, &wb, &cb) && wa == wb && ca == cb &&
                   (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]) < LOS_FAR * LOS_FAR;
        }
        /* what the player goes on looking at is told again every 2 s: MQ105 (the one quest that asks) takes it only inside
         * the trigger and out of combat, and the tomb first seen from the far side of its hall was never "gained" again */
        const int again = sees && qs->los[i].sees && !qs->los[i].once && qs->los[i].who == 0x14u && ++qs->los[i].held >= 4;
        if (sees == qs->los[i].sees && !again) continue;
        qs->los[i].sees = (u8)sees;
        qs->los[i].held = 0;
        if (qs->los[i].once == (sees ? 2 : 1)) continue;
        const u32 name = osk_script_name(qs->vm, sees ? "ongainlos" : "onlostlos");
        const OskScriptValue v[2] = {osk_script_obj(qs->los[i].who, 0), osk_script_obj(qs->los[i].what, 0)};
        if (name != OSK_SCR_NONE) osk_script_send_event(qs->vm, qs->los[i].self, name, v, 2);
        if (qs->los[i].once) qs->los[i].who = 0;
    }
}

void osk_quest_set_talking(OskQuestSys *qs, u32 actor) { if (qs) qs->talking = actor; }

static const struct { const char *cls, *fn; OskScriptNativeFn f; } kMore[] = {
    {"Math", "sin", m_sin}, {"Math", "cos", m_cos}, {"Math", "tan", m_tan}, {"Math", "asin", m_asin}, {"Math", "acos", m_acos},
    {"Math", "atan", m_atan},
    {"Faction", "GetCrimeGold", fa_bounty}, {"Faction", "GetCrimeGoldNonViolent", fa_bounty_quiet},
    {"Faction", "GetCrimeGoldViolent", fa_bounty_violent}, {"Faction", "SetCrimeGold", fa_set_bounty},
    {"Faction", "SetCrimeGoldViolent", fa_set_bounty_violent}, {"Faction", "ModCrimeGold", fa_mod_bounty},
    {"Faction", "PlayerPayCrimeGold", fa_pay_bounty}, {"Faction", "SendPlayerToJail", fa_jail},
    {"Faction", "SetPlayerEnemy", fa_player_enemy},
    {"Actor", "GetCrimeFaction", a_crime_faction}, {"Actor", "SetCrimeFaction", a_set_crime_faction},
    {"Actor", "RemoveFromAllFactions", a_leave_factions}, {"ActorBase", "GetSex", ab_sex}, {"ActorBase", "IsUnique", ab_unique},
    {"Actor", "MoveToPackageLocation", a_to_package}, {"Actor", "EnableAI", a_enable_ai},
    {"Actor", "ResetHealthAndLimbs", a_heal}, {"ObjectReference", "ProcessTrapHit", r_trap_hit},
    {"Actor", "IsDetectedBy", a_detected}, {"Actor", "GetDialogueTarget", a_talks_to},
    {"ObjectReference", "IsInDialogueWithPlayer", r_in_dialogue}, {"ObjectReference", "GetCurrentScene", r_current_scene},
    {"ObjectReference", "Say", r_say},
    {"ObjectReference", "Reset", r_reset},
    {"ObjectReference", "GetHeadingAngle", r_heading},
    {"ObjectReference", "GetActorOwner", r_actor_owner}, {"ObjectReference", "GetFactionOwner", r_faction_owner},
    {"ObjectReference", "DropObject", r_drop}, {"ObjectReference", "IsFurnitureInUse", r_furniture_busy},
    {"ObjectReference", "AddToMap", r_to_map}, {"Cell", "SetPublic", c_public}, {"Game", "FastTravel", g_fast_travel},
    {"Game", "IsMovementControlsEnabled", g_can_move}, {"Game", "IsFightingControlsEnabled", g_can_fight},
    {"Location", "HasCommonParent", loc_common_parent},
    {"ObjectReference", "TranslateTo", r_slide}, {"ObjectReference", "SplineTranslateTo", r_slide_bend},
    {"ObjectReference", "StopTranslation", r_slide_stop},
    {"Form", "RegisterForLOS", n_los}, {"Form", "UnregisterForLOS", n_los_end}, {"Form", "RegisterForSingleLOSGain", n_los_gain},
    {"Form", "RegisterForSingleLOSLost", n_los_lost}, {"Alias", "RegisterForLOS", n_los}, {"Alias", "UnregisterForLOS", n_los_end},
    {"Alias", "RegisterForSingleLOSGain", n_los_gain}, {"Alias", "RegisterForSingleLOSLost", n_los_lost},
};

/* ---------------------------------------------------------------- Skyrim parity natives (bound after kMore) */
/* ---- math ---- */
static int m_d2r(OskScriptCall *c, void *u) { (void)u; return ret_f(c, af(c, 0, 0.f) / DEG); }
static int m_r2d(OskScriptCall *c, void *u) { (void)u; return ret_f(c, af(c, 0, 0.f) * DEG); }
static u32 au(const OskScriptCall *c, u32 i) { return (u32)ai(c, i, 0); }
static int m_lsh(OskScriptCall *c, void *u) { (void)u; const u32 n = au(c, 1); return ret_i(c, n >= 32 ? 0 : (s32)(au(c, 0) << n)); }
static int m_rsh(OskScriptCall *c, void *u) { (void)u; const u32 n = au(c, 1); return ret_i(c, n >= 32 ? 0 : (s32)(au(c, 0) >> n)); }
static int m_and(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)(au(c, 0) & au(c, 1))); }
static int m_or(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)(au(c, 0) | au(c, 1))); }
static int m_xor(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)(au(c, 0) ^ au(c, 1))); }
static int m_not(OskScriptCall *c, void *u) { (void)u; return ret_i(c, (s32)~au(c, 0)); }

/* ---- animation graph variables: what scripts set is what they read back, else what the game says of the actor ---- */
static const char *anim_name(OskScriptCall *c) { return c->argc ? osk_script_string_get(c->vm, c->args[0]) : ""; }
static u32 *anim_var(OskQuestSys *qs, OskScriptCall *c, int create) {
    const u32 ref = self_of(qs, c);
    const char *name = anim_name(c);
    return ref && name[0] ? osk_q_kv(qs, KV_ANIMVAR, ref, osk_rec_edid_hash(name), create) : NULL;
}
static f32 anim_get(OskScriptCall *c, void *u, int kind) { return osk_q_graph_variable(QS(u), self_of(QS(u), c), anim_name(c), kind); }
static int r_anim_get_f(OskScriptCall *c, void *u) { return ret_f(c, anim_get(c, u, 0)); }
static int r_anim_get_i(OskScriptCall *c, void *u) { return ret_i(c, (s32)anim_get(c, u, 1)); }
static int r_anim_get_b(OskScriptCall *c, void *u) { return ret_b(c, anim_get(c, u, 2) != 0.f); }
static int r_anim_set(OskScriptCall *c, void *u) {
    u32 *k = anim_var(QS(u), c, 1);
    if (k) {
        const OskScriptValue v = c->argc > 1 ? c->args[1] : osk_script_float(0.f);
        const f32 f = v.type == OSK_SCR_T_FLOAT ? v.v.f : (f32)v.v.i;
        memcpy(k, &f, 4);
    }
    return done(c);
}

/* ---- WaitForAnimationEvent: the caller waits for the event (true), across a save too. The game says how long what it plays
 * on a prop takes (OSK_QDO_ANIM_WAIT) and when it is over; should it never say so, the caller goes on a little later all the
 * same. Without a game to play it, what opens and shuts (doors.osk) takes the time its movement has. Anything else that never
 * sends the event gives up (false) after ANIM_WAIT_S: the game would wait until the object unloads. Without 3D: false. ---- */
#define ANIM_WAIT_S 5.f
#define ANIM_SLACK_S 1.f
static int anim_wait_on(OskScriptCall *c, OskQuestSys *qs, u32 ref, const char *name, f32 plays) {
    if (!ref || !name[0] || !osk_q_ref_loaded(qs, ref)) return ret_b(c, 0);
    const u32 base = osk_q_ref_base(qs, ref);
    const OskRecDoorAnim *d = qs->t.dran && base ? (const OskRecDoorAnim *)osk_rec_find(qs->t.dran, base) : NULL;
    const f32 move = plays > 0.f ? plays + ANIM_SLACK_S : d ? fmaxf(d->open_s, d->close_s) : 0.f;
    c->ret = osk_script_bool(move > 0.f);
    return osk_script_call_latent(c, OSK_QL_ANIM, ref, osk_rec_edid_hash(name), move > 0.f ? move : ANIM_WAIT_S, 0);
}
static int anim_wait_ev(OskScriptCall *c, void *u) {
    const char *name = c->argc ? osk_script_string_get(c->vm, c->args[0]) : "";
    const u32 ref = self_of(QS(u), c);
    return anim_wait_on(c, QS(u), ref, name, name[0] ? osk_q_prop_anim(QS(u), ref, "", name) : 0.f);
}
/* PlayAnimationAndWait: as long as the game says it takes; without one, gates, bridges and levers (doors.osk) take the time
 * their animation has, and the rest goes on at once, as if it were over. */
static int anim_play_wait(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    qs->anim_s = 0.f;
    const int r = qs->play_anim ? qs->play_anim(c, qs) : ret_b(c, 1);
    const f32 plays = qs->anim_s;
    const u32 ref = self_of(qs, c), base = ref && qs->t.dran ? osk_q_ref_base(qs, ref) : 0;
    if (c->argc < 2 || (plays <= 0.f && (!base || !osk_rec_find(qs->t.dran, base))) || !osk_q_ref_loaded(qs, ref)) return r;
    return anim_wait_on(c, qs, ref, osk_script_string_get(c->vm, c->args[1]), plays);
}
void osk_q_anim_waiters(OskQuestSys *qs, u32 sender, const char *name) {
    if (name && osk_script_latent_count(qs->vm, 0)) osk_script_latent_resume(qs->vm, OSK_QL_ANIM, sender, osk_rec_edid_hash(name), osk_script_bool(1));
}

/* ---- Game.FindClosest* / FindRandom*: references in the player's space (loaded area). Where a thing is comes first: that
 * leaves a handful of thousands, and what it is costs more (moths picking flowers took up to 62 ms of a frame on the Vita) ---- */
enum { FIND_ACTOR = 0, FIND_BASE = 1, FIND_LIST = 2 };
static int find_match(OskQuestSys *qs, u32 ref, int what, u32 form) {
    if (!ref || osk_quest_ref_disabled(qs, ref)) return 0;
    if (what == FIND_ACTOR) return ref == OSK_PLAYER_REF || osk_q_form_type(qs, ref) == OSK_FOURCC('A', 'C', 'H', 'R');
    const u32 base = osk_q_ref_base(qs, ref);
    return what == FIND_BASE ? base == form : osk_q_form_in_list(qs, form, base);
}
static int find_near(OskQuestSys *qs, u32 ref, const f32 at[3], f32 radius, f32 *d2) {
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_q_ref_loc(qs, ref, p, NULL, &w, &c) || c != qs->player_cell || (!c && w != qs->player_world)) return 0;
    const f32 dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2];
    *d2 = dx * dx + dy * dy + dz * dz;
    return *d2 <= radius * radius;
}
/* The rows of the table within FIND_BOX of a place, kept: a script asks about the same place again and again. NULL: too many
 * there, or too wide a search (the whole table then). */
#define FIND_BOX 2048.f
#define FIND_ROWS 1024u
static const u32 *find_rows(const OskQuestSys *qs, const f32 at[3], f32 radius, u32 *n) {
    static struct { const void *tab; u32 world, cell, n; f32 at[3]; u32 row[FIND_ROWS]; } k;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)h + h->rows_offset);
    const u32 world = qs->player_world, cell = qs->player_cell;
    if (radius > FIND_BOX) return NULL;
    int have = k.tab == h && k.world == world && k.cell == cell;
    for (int i = 0; i < 3 && have; i++) have = fabsf(at[i] - k.at[i]) + radius <= FIND_BOX;
    if (!have) {
        k.tab = h, k.world = world, k.cell = cell, k.n = 0;
        memcpy(k.at, at, 12);
        for (u32 i = 0; i < h->count && k.n <= FIND_ROWS; i++) {
            if (rows[i].cell != cell || (!cell && rows[i].world != world)) continue; /* placed elsewhere (moved refs: their RefState) */
            if (fabsf(rows[i].pos[0] - at[0]) > FIND_BOX || fabsf(rows[i].pos[1] - at[1]) > FIND_BOX || fabsf(rows[i].pos[2] - at[2]) > FIND_BOX) continue;
            if (k.n < FIND_ROWS) k.row[k.n] = i;
            k.n++;
        }
    }
    if (k.n > FIND_ROWS) return NULL;
    *n = k.n;
    return k.row;
}
/* The people the table has in the player's space, kept while he is there: whom to ask when only people are looked for, however far
 * (Solstheim's pillars ask for somebody within reach of the player every 5 s, wherever he walks: 22 ms each time on the Vita). */
static const u32 *find_people(const OskQuestSys *qs, u32 *n) {
    static struct { const void *tab; const u32 *of; u32 world, cell, n; u32 row[FIND_ROWS]; } k;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
    const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)h + h->rows_offset);
    const u32 world = qs->player_world, cell = qs->player_cell;
    if (k.tab != h || k.of != qs->actor_rows || k.world != world || k.cell != cell) {
        k.tab = h, k.of = qs->actor_rows, k.world = world, k.cell = cell, k.n = 0;
        for (u32 i = 0; i < qs->nactor_rows && k.n <= FIND_ROWS; i++) {
            const OskRecRefLoc *l = &rows[qs->actor_rows[i]];
            if (l->cell != cell || (!cell && l->world != world)) continue;
            if (k.n < FIND_ROWS) k.row[k.n] = qs->actor_rows[i];
            k.n++;
        }
    }
    *n = k.n > FIND_ROWS ? qs->nactor_rows : k.n;
    return k.n > FIND_ROWS ? qs->actor_rows : k.row;
}
/* what never moved and is nobody stands where the table has it */
static int find_in_table(const RefState *r, const OskRecRefLoc *l) { return l && !(r->flags & (RS_MOVED | RS_DYNAMIC)) && !(l->flags & OSK_REFL_ACTOR); }
/* A state with nothing to look at: a thing that never moved (the table has it), or one that was put into another space. That
 * is all but some hundred of thousands. People are always looked at, they walk; who is none is remembered by slot. */
static int find_skips(OskQuestSys *qs, u32 slot) {
    static u32 thing[8192];
    const RefState *r = &qs->refs[slot];
    const u32 is = r->form ^ (r->base * 2654435761u);
    if (slot >= OSK_ARRAY_COUNT(thing) || thing[slot] != is) {
        const OskRecRefLoc *l = osk_q_refl(qs, r->form);
        if (l ? l->flags & OSK_REFL_ACTOR : !(r->flags & RS_DYNAMIC) || (qs->t.npc && osk_rec_find(qs->t.npc, r->base))) return 0;
        if (slot < OSK_ARRAY_COUNT(thing)) thing[slot] = is;
    }
    if (!(r->flags & (RS_MOVED | RS_DYNAMIC))) return 1;
    return r->cell != qs->player_cell || (!r->cell && r->world != qs->player_world);
}
static u32 find_ref(OskQuestSys *qs, int what, u32 form, const f32 at[3], f32 radius, int random) {
    if (what == FIND_LIST && !osk_q_is_flst(qs, form)) return 0;
    u32 best = 0, seen = 0;
    f32 best_d2 = radius * radius;
    const u32 world = qs->player_world, cell = qs->player_cell;
#define FIND_TRY(ref)                                                                                              \
    do {                                                                                                           \
        f32 d2_;                                                                                                   \
        if (!find_near(qs, (ref), at, radius, &d2_) || !find_match(qs, (ref), what, form)) break;                  \
        if (random) { /* reservoir: each one found as likely */                                                    \
            qs->rng = qs->rng * 1664525u + 1013904223u;                                                            \
            if ((qs->rng >> 8) % ++seen == 0) best = (ref);                                                        \
        } else if (d2_ <= best_d2) { best = (ref); best_d2 = d2_; }                                                \
    } while (0)
    FIND_TRY(OSK_PLAYER_REF);
    for (u32 i = 0; i < OSK_Q_AI_MAX; i++)
        if (qs->ai_ref[i] && qs->ai_ref[i] != OSK_PLAYER_REF) FIND_TRY(qs->ai_ref[i]);
    for (u32 i = 0; i < qs->ref_cap; i++) {
        u32 rf = qs->refs[i].form;
        if (!rf || rf == OSK_PLAYER_REF || find_skips(qs, i)) continue;
        f32 d2;
        if (!find_near(qs, rf, at, radius, &d2)) continue;
        int tracked = 0;
        for (u32 k = 0; k < OSK_Q_AI_MAX && !tracked; k++) tracked = qs->ai_ref[k] == rf;
        if (!tracked) FIND_TRY(rf);
    }
    if (qs->t.refl) {
        const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.refl;
        const u32 *keys = (const u32 *)((const u8 *)qs->t.refl + h->keys_offset);
        const OskRecRefLoc *rows = (const OskRecRefLoc *)((const u8 *)qs->t.refl + h->rows_offset);
        u32 n = h->count;
        const u32 *near_ = what == FIND_ACTOR ? find_people(qs, &n) : find_rows(qs, at, radius, &n);
        for (u32 j = 0; j < n; j++) {
            const u32 i = near_ ? near_[j] : j;
            if (rows[i].cell != cell || (!cell && rows[i].world != world)) continue; /* placed elsewhere (moved refs: their RefState) */
            if (what == FIND_ACTOR && !(rows[i].flags & OSK_REFL_ACTOR)) continue;
            if (fabsf(rows[i].pos[0] - at[0]) > radius || fabsf(rows[i].pos[1] - at[1]) > radius ||
                fabsf(rows[i].pos[2] - at[2]) > radius) continue; /* cheap AABB reject before hash lookup */
            const RefState *r = osk_q_ref(qs, keys[i], 0);
            if (keys[i] == OSK_PLAYER_REF || (r && !find_in_table(r, &rows[i]))) continue; /* already scanned above */
            int tracked = 0;
            for (u32 k = 0; what == FIND_ACTOR && k < OSK_Q_AI_MAX && !tracked; k++) tracked = qs->ai_ref[k] == keys[i];
            if (!tracked) FIND_TRY(keys[i]);
        }
    }
#undef FIND_TRY
    return best;
}
static int find_at(OskScriptCall *c, OskQuestSys *qs, int what, u32 first, int random, u32 form) {
    const f32 at[3] = {af(c, first, 0.f), af(c, first + 1, 0.f), af(c, first + 2, 0.f)};
    return ret_o(c, find_ref(qs, what, form, at, af(c, first + 3, 0.f), random));
}
static int find_from(OskScriptCall *c, OskQuestSys *qs, int what, u32 ref_arg, int random, u32 form) {
    f32 at[3];
    const u32 from = arg_of(qs, c, ref_arg);
    if (!from || !osk_q_ref_loc(qs, from, at, NULL, NULL, NULL)) return ret_o(c, 0);
    return ret_o(c, find_ref(qs, what, form, at, af(c, ref_arg + 1, 0.f), random));
}
static int g_closest_actor(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_ACTOR, 0, 0, 0); }
static int g_random_actor(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_ACTOR, 0, 1, 0); }
static int g_closest_actor_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_ACTOR, 0, 0, 0); }
static int g_random_actor_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_ACTOR, 0, 1, 0); }
static int g_closest_type(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_BASE, 1, 0, arg_of(QS(u), c, 0)); }
static int g_random_type(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_BASE, 1, 1, arg_of(QS(u), c, 0)); }
static int g_closest_type_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_BASE, 1, 0, arg_of(QS(u), c, 0)); }
static int g_random_type_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_BASE, 1, 1, arg_of(QS(u), c, 0)); }
static int g_closest_list(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_LIST, 1, 0, arg_of(QS(u), c, 0)); }
static int g_random_list(OskScriptCall *c, void *u) { return find_at(c, QS(u), FIND_LIST, 1, 1, arg_of(QS(u), c, 0)); }
static int g_closest_list_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_LIST, 1, 0, arg_of(QS(u), c, 0)); }
static int g_random_list_ref(OskScriptCall *c, void *u) { return find_from(c, QS(u), FIND_LIST, 1, 1, arg_of(QS(u), c, 0)); }

/* ---- actors ---- */
static int a_sneaking(OskScriptCall *c, void *u) { return ret_b(c, osk_q_cond_value(QS(u), OSK_CF_IS_SNEAKING, self_of(QS(u), c), 0, 0) != 0.f); }
static int a_hostile_to(OskScriptCall *c, void *u) { return ret_b(c, osk_q_hostile_to(QS(u), self_of(QS(u), c), arg_of(QS(u), c, 0))); }
static int a_is_guard(OskScriptCall *c, void *u) { return ret_b(c, osk_quest_is_guard(QS(u), self_of(QS(u), c))); }
static u32 equipped_of_type(OskQuestSys *qs, u32 actor, u32 type, int left_hand) {
    if (!actor) return 0;
    if (type == OSK_FOURCC('W', 'E', 'A', 'P') && qs->itf.equipped_weapon) {
        u32 w = qs->itf.equipped_weapon(qs->itf.user, actor, left_hand);
        if (w) return w;
    }
    for (u32 i = osk_q_kv_next(qs, 0, KV_EQUIP); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_EQUIP)) {
        u32 item = 0;
        if (!qs->kv[i].kind || !osk_q_kv_slot_ab(&qs->kv[i], KV_EQUIP, actor, &item) || !item || !qs->kv[i].val) continue;
        if (osk_q_form_type(qs, item) != type) continue;
        if (qs->itf.equipped && qs->itf.equipped(qs->itf.user, actor, item) == 0) continue;
        return item;
    }
    /* Player (or hook-backed actor): check real equipped inventory when equipped via UI (not in KV_EQUIP) */
    if (qs->itf.equipped) {
        if (type == OSK_FOURCC('W', 'E', 'A', 'P') && qs->itf.equipped_type) {
            int et = qs->itf.equipped_type(qs->itf.user, actor, left_hand ? 0 : 1);
            if (et == 0 || et == 9 || et == 10 || et == 11) return 0; /* fists / spell / shield / torch */
        }
        if (qs->t.fdir) {
            const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.fdir;
            const u32 *keys = (const u32 *)((const u8 *)qs->t.fdir + h->keys_offset);
            const u32 *rows = (const u32 *)((const u8 *)qs->t.fdir + h->rows_offset);
            for (u32 i = 0; i < h->count; i++) {
                if (rows[i] != type) continue;
                if (qs->itf.equipped(qs->itf.user, actor, keys[i]) > 0) return keys[i];
            }
        }
        for (u32 i = osk_q_kv_next(qs, 0, KV_ITEM); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_ITEM)) {
            u32 item = 0;
            if (!qs->kv[i].kind || !osk_q_kv_slot_ab(&qs->kv[i], KV_ITEM, actor, &item) || !item) continue;
            if ((!qs->t.fdir || osk_q_form_type(qs, item) == type) && qs->itf.equipped(qs->itf.user, actor, item) > 0)
                return item;
        }
    }
    return 0;
}
static int a_eq_weapon(OskScriptCall *c, void *u) {
    return ret_o(c, equipped_of_type(QS(u), self_of(QS(u), c), OSK_FOURCC('W', 'E', 'A', 'P'), ab(c, 0, 0)));
}
static int a_eq_spell(OskScriptCall *c, void *u) { /* GetEquippedSpell(source 0 left, 1 right, 2 other, 3 instant) */
    const u32 a = self_of(QS(u), c), sp = a ? osk_q_hand_spell(QS(u), a, (u32)ai(c, 0, 0)) : 0;
    return ret_o(c, sp && osk_q_magic_form_type(QS(u), sp) != OSK_FOURCC('S', 'H', 'O', 'U') ? sp : 0); /* (a shout is none) */
}
static int a_equip_spell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), sp = arg_of(qs, c, 0);
    u32 *k = a ? osk_q_kv(qs, KV_EQSPELL, a, (u32)ai(c, 1, 0) + 1u, 1) : NULL;
    if (k) *k = sp;
    if (a == OSK_PLAYER_REF && sp) act(qs, OSK_QDO_EQUIP_SPELL, a, sp, ai(c, 1, 0), NULL, 0, NULL);
    return done(c);
}
static int a_unequip_spell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), sp = arg_of(qs, c, 0), src = (u32)ai(c, 1, 0) + 1u;
    const u32 *k = a ? osk_q_kv(qs, KV_EQSPELL, a, src, 0) : NULL;
    if (k && (!sp || *k == sp)) osk_q_kv_remove(qs, KV_EQSPELL, a, src);
    if (a == OSK_PLAYER_REF) act(qs, OSK_QDO_UNEQUIP_SPELL, a, sp, ai(c, 1, 0), NULL, 0, NULL);
    return done(c);
}
static int a_set_race(OskScriptCall *c, void *u) { /* SetRace(race): None = back to its own; OnRaceSwitchComplete */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), race = arg_of(qs, c, 0);
    if (!a) return done(c);
    if (race) {
        u32 *k = osk_q_kv(qs, KV_RACE, a, 0, 1);
        if (k) *k = race;
    } else osk_q_kv_remove(qs, KV_RACE, a, 0);
    if (a != OSK_PLAYER_REF) { osk_q_pose_stop(qs, a); act(qs, OSK_QDO_SET_RACE, a, race, 0, NULL, 0, NULL); }
    const u32 name = osk_script_name(qs->vm, "onraceswitchcomplete");
    if (name != OSK_SCR_NONE) osk_q_ref_event(qs, a, name, NULL, 0);
    return done(c);
}
/* ---- what the Special Edition's scripts use as well (Survival Mode: docs/survival/README.md) ---- */
static void send_ref_event(OskQuestSys *qs, u32 ref, const char *event, const OskScriptValue *arg) {
    const u32 name = osk_script_name(qs->vm, event);
    if (ref && name != OSK_SCR_NONE) osk_q_ref_event(qs, ref, name, arg, 1);
}
static int a_send_vampire(OskScriptCall *c, void *u) {
    const OskScriptValue v = osk_script_bool(ab(c, 0, 0));
    send_ref_event(QS(u), self_of(QS(u), c), "onvampirismstatechanged", &v);
    return done(c);
}
static int a_send_werewolf(OskScriptCall *c, void *u) {
    const OskScriptValue v = osk_script_bool(ab(c, 0, 0));
    send_ref_event(QS(u), self_of(QS(u), c), "onlycanthropystatechanged", &v);
    return done(c);
}
void osk_quest_fast_travelled(OskQuestSys *qs, f32 hours) {
    const OskScriptValue v = osk_script_float(hours);
    if (qs) send_ref_event(qs, OSK_PLAYER_REF, "onplayerfasttravelend", &v);
}
static int sc_action_done(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 sc = c->self.type == OSK_SCR_T_OBJECT ? c->self.v.u : 0;
    return ret_b(c, sc && osk_quest_scene_action_done(qs, sc, (u32)ai(c, 0, 0)));
}
static int fa_pay_bounty_ex(OskScriptCall *c, void *u) { /* PlayerPayCrimeGold(abRemoveStolenItems = true, abGoToJail = true) */
    OskQuestSys *qs = QS(u);
    const u32 f = self_of(qs, c);
    fa_pay_bounty(c, u);
    /* stolen items are not told apart from the rest here: abRemoveStolenItems takes nothing */
    if (ab(c, 1, 1)) {
        const OskRecFact *r = qs->t.fact ? (const OskRecFact *)osk_rec_find(qs->t.fact, f) : NULL;
        if (r) place_at(qs, OSK_PLAYER_REF, r->jail_marker);
    }
    return done(c);
}
/* ---- weather: what scripts forced (the sky itself is the game's) ---- */
static int w_current(OskScriptCall *c, void *u) {
    const u32 *k = osk_q_kv(QS(u), KV_GLOBAL_EXTRA, 0, WEATHER_KEY, 0);
    return ret_o(c, k ? *k : 0);
}
static int w_note(OskScriptCall *c, void *u, int on) {
    OskQuestSys *qs = QS(u);
    const u32 w = c->self.type == OSK_SCR_T_OBJECT ? c->self.v.u : 0;
    if (on && w) {
        u32 *k = osk_q_kv(qs, KV_GLOBAL_EXTRA, 0, WEATHER_KEY, 1);
        if (k) *k = w;
    } else if (!on) osk_q_kv_remove(qs, KV_GLOBAL_EXTRA, 0, WEATHER_KEY);
    return OSK_SCRIPT_DONE;
}
static int n_tracked_on(OskScriptCall *c, void *u) { osk_q_tracked_register(QS(u), c->self, 1); return done(c); }
static int n_tracked_off(OskScriptCall *c, void *u) { osk_q_tracked_register(QS(u), c->self, 0); return done(c); }

/* ================================================================ Skyrim parity: callbacks, kept state, natives */
#define SHIELD_SLOT (1u << 9) /* biped slot 39 */
void osk_quest_sys_set_callbacks(OskQuestSys *qs, const OskQuestCallbacks *cb) {
    if (!qs) return;
    const OskQuestCallbacks old = qs->cb;
    if (cb) qs->cb = *cb;
    else memset(&qs->cb, 0, sizeof qs->cb);
    if (!cb) return;
    if (!cb->form_row) qs->cb.form_row = old.form_row;
    if (!cb->form_list) qs->cb.form_list = old.form_list;
    if (!cb->game_setting) qs->cb.game_setting = old.game_setting;
}
void osk_quest_sys_get_callbacks(const OskQuestSys *qs, OskQuestCallbacks *out) { *out = qs->cb; }

static f32 bits_f(u32 b) { f32 f; memcpy(&f, &b, 4); return f; }
static u32 f_bits(f32 f) { u32 b; memcpy(&b, &f, 4); return b; }
u32 osk_q_x(const OskQuestSys *qs, u32 ref, u32 key) {
    const u32 *k = osk_q_kv((OskQuestSys *)qs, KV_XSTATE, ref, key, 0);
    return k ? *k : 0;
}
void osk_q_x_set(OskQuestSys *qs, u32 ref, u32 key, u32 val) {
    if (!val) { osk_q_kv_remove(qs, KV_XSTATE, ref, key); return; }
    u32 *k = osk_q_kv(qs, KV_XSTATE, ref, key, 1);
    if (k) *k = val;
}
u32 osk_quest_actor_state(const OskQuestSys *qs, u32 ref) { return qs && ref ? osk_q_x(qs, ref, OSK_QX_FLAGS) : 0; }
void osk_quest_set_actor_state(OskQuestSys *qs, u32 ref, u32 bits, int on) {
    if (!qs || !ref) return;
    const u32 f = osk_q_x(qs, ref, OSK_QX_FLAGS), n = on ? f | bits : f & ~bits;
    if (n != f) osk_q_x_set(qs, ref, OSK_QX_FLAGS, n);
}
f32 osk_quest_ref_scale(const OskQuestSys *qs, u32 ref) {
    const u32 s = osk_q_x(qs, ref, OSK_QX_SCALE);
    if (s) return bits_f(s);
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    return l && l->scale > 0.f ? l->scale : 1.f;
}
int osk_quest_expression(const OskQuestSys *qs, u32 actor, s32 *mood, s32 *strength) {
    const u32 e = osk_q_x(qs, actor, OSK_QX_EXPR);
    if (mood) *mood = e ? (s32)(e & 0xFFu) - 1 : 0;
    if (strength) *strength = (s32)(e >> 8);
    return e != 0;
}
f32 osk_quest_actor_alpha(const OskQuestSys *qs, u32 ref) {
    const u32 a = qs && ref ? osk_q_x(qs, ref, OSK_QX_ALPHA) : 0;
    return a ? bits_f(a) - 1.f : 1.f;
}
/* The abilities an actor always has (its own and its race's spell lists): their scripts start (the ghosts' SetAlpha, the mist, steam
 * and light of creatures), and the shader of the first with one is returned. Effects with conditions are left out, as everywhere in
 * the game's magic. */
u32 osk_quest_actor_visual_abilities(OskQuestSys *qs, u32 ref, u32 npc) {
    if (!qs || !ref || ref == OSK_PLAYER_REF || !qs->cb.form_row || !qs->cb.form_list) return 0;
    const u32 own = osk_q_ref_base(qs, ref);
    const OskRecNpc *n = npc ? osk_q_npc_part(qs, npc, OSK_TPL_SPELL_LIST) : NULL;
    if (!n && own) n = osk_q_npc_part(qs, own, OSK_TPL_SPELL_LIST);
    const u32 *sp = n ? osk_q_list(qs->t.npc, n->spells, 1) : NULL;
    const u32 nown = sp ? n->spells.count : 0;
    const int dead = osk_q_ref_dead(qs, ref);
    u32 shader = 0, added[8], race = osk_q_race_of(qs, ref);
    const u32 nadd = osk_quest_added_spells(qs, ref, added, 8);
    if (!race) {
        const OskRecNpc *t = osk_q_npc_part(qs, npc ? npc : own, OSK_TPL_TRAITS);
        race = t ? t->race : 0;
    }
    const OskRecRace *r = race && qs->t.race && !dead ? (const OskRecRace *)osk_rec_find(qs->t.race, race) : NULL;
    const u32 *rs = r ? osk_q_list(qs->t.race, r->spells, 1) : NULL;
    const u32 nrace = rs ? r->spells.count : 0;
    for (u32 i = 0; i < nown + nadd + nrace; i++) {
        OskRecSpel s;
        u32 e[4 * 8];
        const u32 spell = i < nown ? sp[i] : i < nown + nadd ? added[i - nown] : rs[i - nown - nadd];
        if (!qs->cb.form_row(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), spell, &s, sizeof s) || s.type != OSK_SPEL_ABILITY) continue;
        const u32 ne = qs->cb.form_list(qs->cb.user, OSK_FOURCC('S', 'P', 'E', 'L'), s.effects, 4, e, 8);
        for (u32 k = 0; k < ne; k++) {
            OskRecMgef m;
            if (s.cond_mask >> k & 1u || !qs->cb.form_row(qs->cb.user, OSK_FOURCC('M', 'G', 'E', 'F'), e[4 * k], &m, sizeof m) ||
                m.conditions || (dead && !(m.flags & OSK_MGEF_F_NO_DEATH_DISPEL)))
                continue;
            if (!shader && i < nown + nadd) shader = m.hit_shader;
            osk_q_ability_start(qs, ref, e[4 * k]); /* (unless AddSpell or a save has them running) */
        }
    }
    return shader;
}
u32 osk_quest_landing_marker(const OskQuestSys *qs, u32 actor) { return osk_q_x(qs, actor, OSK_QX_LANDING); }
u32 osk_quest_effect_shaders(const OskQuestSys *qs, u32 ref, u32 *efsh, f32 *left, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_SHADER); ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_SHADER)) {
        u32 f = 0;
        if (!qs->kv[i].kind || !osk_q_kv_slot_ab(&qs->kv[i], KV_SHADER, ref, &f)) continue;
        const f32 end = bits_f(qs->kv[i].val);
        if (end >= 0.f && end <= qs->fx_clock) continue;
        if (efsh) efsh[n] = f;
        if (left) left[n] = end < 0.f ? -1.f : end - qs->fx_clock;
        n++;
    }
    return n;
}
u32 osk_quest_shaders(const OskQuestSys *qs, u32 *ref, u32 *efsh, f32 *ago, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_SHADER); i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_SHADER)) {
        if (qs->kv[i].kind != KV_SHADER) continue;
        const f32 end = bits_f(qs->kv[i].val);
        if (end >= 0.f && end <= qs->fx_clock) continue;
        const u32 *at = osk_q_kv((OskQuestSys *)qs, KV_SHADERAT, qs->kv[i].a, qs->kv[i].b, 0);
        ago[n] = at && qs->fx_clock > bits_f(*at) ? qs->fx_clock - bits_f(*at) : 0.f;
        ref[n] = qs->kv[i].a, efsh[n++] = qs->kv[i].b;
    }
    return n;
}
u32 osk_quest_visuals(const OskQuestSys *qs, u32 *ref, u32 *rfct, u32 *target, f32 *left, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_VISUAL); i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_VISUAL)) {
        if (qs->kv[i].kind != KV_VISUAL) continue;
        const f32 end = bits_f(qs->kv[i].val);
        if (end >= 0.f && end <= qs->fx_clock) continue;
        const u32 *to = osk_q_kv((OskQuestSys *)qs, KV_VISUALTO, qs->kv[i].a, qs->kv[i].b, 0);
        ref[n] = qs->kv[i].a, rfct[n] = qs->kv[i].b, target[n] = to ? *to : 0;
        left[n++] = end < 0.f ? -1.f : end - qs->fx_clock;
    }
    return n;
}
void osk_q_visual(OskQuestSys *qs, u32 rfct, u32 ref, u32 target, f32 seconds) { /* seconds 0: stop */
    if (!rfct || !ref) return;
    u32 *k = seconds != 0.f ? osk_q_kv(qs, KV_VISUAL, ref, rfct, 1) : NULL;
    if (k) *k = f_bits(seconds < 0.f ? -1.f : qs->fx_clock + seconds), qs->shader_next = 0.f;
    else osk_q_kv_remove(qs, KV_VISUAL, ref, rfct);
    if (!k || !target) osk_q_kv_remove(qs, KV_VISUALTO, ref, rfct);
    else if ((k = osk_q_kv(qs, KV_VISUALTO, ref, rfct, 1)) != NULL) *k = target;
}
u32 osk_quest_body_events(const OskQuestSys *qs, u32 ref, u32 *name, f32 *ago, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_BODYANIM); ref && i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_BODYANIM)) {
        if (qs->kv[i].kind != KV_BODYANIM || qs->kv[i].a != ref) continue;
        const f32 t = qs->fx_clock - bits_f(qs->kv[i].val);
        u32 at = 0;
        while (at < n && ago[at] >= t) at++; /* the oldest first */
        if (n == cap) { /* the oldest goes */
            if (!at) continue;
            at--;
            memmove(name, name + 1, at * sizeof *name), memmove(ago, ago + 1, at * sizeof *ago);
        } else {
            memmove(name + at + 1, name + at, (n - at) * sizeof *name), memmove(ago + at + 1, ago + at, (n - at) * sizeof *ago);
            n++;
        }
        name[at] = qs->kv[i].b, ago[at] = t;
    }
    return n;
}
void osk_quest_body_whole(OskQuestSys *qs, u32 ref) {
    u32 name[32], n;
    f32 ago[32];
    int any = 0;
    while ((n = osk_quest_body_events(qs, ref, name, ago, 32)) != 0)
        for (any = 1; n; n--) osk_q_kv_remove(qs, KV_BODYANIM, ref, name[n - 1]);
    while (any && (n = osk_quest_script_worn(qs, ref, name, 32)) != 0)
        for (; n; n--) osk_q_kv_remove(qs, KV_EQUIP, ref, name[n - 1]);
    if (any) osk_q_scripts_anew(qs, ref);
}
u32 osk_quest_script_worn(const OskQuestSys *qs, u32 ref, u32 *item, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_EQUIP); ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_EQUIP))
        if (qs->kv[i].kind == KV_EQUIP && qs->kv[i].a == ref && qs->kv[i].b && qs->kv[i].val) item[n++] = qs->kv[i].b;
    return n;
}
u32 osk_quest_script_off(const OskQuestSys *qs, u32 ref, u32 *item, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_EQUIP); ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_EQUIP))
        if (qs->kv[i].kind == KV_EQUIP && qs->kv[i].a == ref && qs->kv[i].b && !qs->kv[i].val) item[n++] = qs->kv[i].b;
    return n;
}
u32 osk_quest_dependent_refs(const OskQuestSys *qs, u32 ref, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_DEPANIM); ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_DEPANIM)) {
        u32 f = 0;
        if (qs->kv[i].kind && osk_q_kv_slot_ab(&qs->kv[i], KV_DEPANIM, ref, &f) && qs->kv[i].val) out[n++] = f;
    }
    return n;
}
int osk_quest_take_save_request(OskQuestSys *qs) {
    const int r = qs ? qs->save_request : 0;
    if (qs) qs->save_request = 0;
    return r;
}
int osk_quest_in_chargen(const OskQuestSys *qs, int *no_save, int *no_wait, int *show_message) {
    const u32 c = osk_q_x(qs, 0, OSK_QX_CHARGEN);
    if (no_save) *no_save = (c & 1u) != 0;
    if (no_wait) *no_wait = (c & 2u) != 0;
    if (show_message) *show_message = (c & 4u) != 0;
    return c != 0;
}
u32 osk_quest_leveled_added(const OskQuestSys *qs, u32 list, u32 i, u32 *form, s32 *level, s32 *count) {
    const u32 *n = osk_q_kv((OskQuestSys *)qs, KV_LVLADD, list, 0, 0);
    if (!n || i >= *n) return n ? *n : 0;
    const u32 *f = osk_q_kv((OskQuestSys *)qs, KV_LVLADD, list, 1 + 3 * i, 0), *l = osk_q_kv((OskQuestSys *)qs, KV_LVLADD, list, 2 + 3 * i, 0),
              *c = osk_q_kv((OskQuestSys *)qs, KV_LVLADD, list, 3 + 3 * i, 0);
    if (form) *form = f ? *f : 0;
    if (level) *level = l ? (s32)*l : 1;
    if (count) *count = c ? (s32)*c : 1;
    return *n;
}
void osk_quest_set_line_emotion(OskQuestSys *qs, u32 actor, int type, int value) {
    if (!qs || !actor) return;
    u32 at = 8;
    for (u32 i = 0; i < 8; i++) {
        if (qs->emotion[i].actor == actor) { at = i; break; }
        if (!qs->emotion[i].actor && at == 8) at = i;
    }
    if (type < 0) { if (at < 8 && qs->emotion[at].actor == actor) qs->emotion[at].actor = 0; return; }
    if (at == 8) at = actor & 7u; /* more than eight talk at once: one is forgotten */
    qs->emotion[at].actor = actor;
    qs->emotion[at].type = (s16)type;
    qs->emotion[at].value = (s16)value;
}
int osk_quest_line_emotion(const OskQuestSys *qs, u32 actor, int *type, int *value) {
    for (u32 i = 0; qs && actor && i < 8; i++) {
        if (qs->emotion[i].actor != actor) continue;
        if (type) *type = qs->emotion[i].type;
        if (value) *value = qs->emotion[i].value;
        return 1;
    }
    if (type) *type = -1;
    if (value) *value = 0;
    return 0;
}
s32 osk_q_faction_stat(const OskQuestSys *qs, u32 faction, u32 what) {
    const u32 *k = faction ? osk_q_kv((OskQuestSys *)qs, KV_CRIME, faction, what, 0) : NULL;
    return k ? (s32)*k : 0;
}
static void faction_stat_set(OskQuestSys *qs, u32 faction, u32 what, s32 v) {
    u32 *k = faction ? osk_q_kv(qs, KV_CRIME, faction, what, 1) : NULL;
    if (k) *k = (u32)v;
}
/* Infamy is the crime gold ever run up; murder and attack mark the player at that faction until the bounty is settled. */
void osk_q_crime_note(OskQuestSys *qs, u32 faction, s32 gold, int violent, u32 what) {
    if (!faction) return;
    if (gold > 0) faction_stat_set(qs, faction, violent ? OSK_QC_INFAMY_VIOLENT : OSK_QC_INFAMY,
                                   osk_q_faction_stat(qs, faction, violent ? OSK_QC_INFAMY_VIOLENT : OSK_QC_INFAMY) + gold);
    if (what == OSK_QC_MURDER || what == OSK_QC_ATTACK) faction_stat_set(qs, faction, what, 1);
}
void osk_quest_add_stolen_value(OskQuestSys *qs, u32 faction, s32 value, int crime) {
    const u32 w = crime ? OSK_QC_STOLEN : OSK_QC_STOLEN_NOCRIME;
    if (qs && faction) faction_stat_set(qs, faction, w, osk_q_faction_stat(qs, faction, w) + value);
}

/* ---- records the module does not keep: items, effects, settings ---- */
#define FCC4(a, b, c, d) OSK_FOURCC(a, b, c, d)
int osk_q_item_row(const OskQuestSys *qs, u32 form, OskRecItem *out, u32 *fourcc) {
    if (!form) return 0;
    const u32 t = osk_q_fdir(qs, form);
    switch (t) {
    case FCC4('W', 'E', 'A', 'P'): case FCC4('A', 'R', 'M', 'O'): case FCC4('A', 'M', 'M', 'O'): case FCC4('M', 'I', 'S', 'C'):
    case FCC4('K', 'E', 'Y', 'M'): case FCC4('B', 'O', 'O', 'K'): case FCC4('A', 'L', 'C', 'H'): case FCC4('I', 'N', 'G', 'R'):
    case FCC4('S', 'L', 'G', 'M'): case FCC4('S', 'C', 'R', 'L'): break;
    default: return 0;
    }
    if (fourcc) *fourcc = t;
    if (!out) return 1;
    memset(out, 0, sizeof *out);
    return qs->cb.form_row && qs->cb.form_row(qs->cb.user, t, form, out, sizeof *out);
}
int osk_q_item_has_keyword(const OskQuestSys *qs, u32 item, u32 kw) {
    OskRecItem it;
    u32 t = 0, k[32];
    if (!qs->cb.form_list || !osk_q_item_row(qs, item, &it, &t)) return -1;
    const u32 n = it.keywords.count ? qs->cb.form_list(qs->cb.user, t, it.keywords, 1, k, 32) : 0;
    for (u32 i = 0; i < n; i++) if (k[i] == kw) return 1;
    return 0;
}
/* The magic effects of a spell, enchantment, potion, ingredient or scroll. */
u32 osk_q_magic_list(OskQuestSys *qs, u32 form, u32 e[4 * 16]) {
    union { OskRecSpel sp; OskRecEnch en; OskRecAlch al; OskRecIngr in; OskRecScrl sc; } r;
    const u32 t = osk_q_form_type(qs, form);
    OskRecList l = {0, 0};
    if (!form || !qs->cb.form_row || !qs->cb.form_list || !qs->cb.form_row(qs->cb.user, t, form, &r, sizeof r)) return 0;
    switch (t) {
    case FCC4('S', 'P', 'E', 'L'): l = r.sp.effects; break;
    case FCC4('E', 'N', 'C', 'H'): l = r.en.effects; break;
    case FCC4('A', 'L', 'C', 'H'): l = r.al.effects; break;
    case FCC4('I', 'N', 'G', 'R'): l = r.in.effects; break;
    case FCC4('S', 'C', 'R', 'L'): l = r.sc.effects; break;
    default: return 0;
    }
    return qs->cb.form_list(qs->cb.user, t, l, 4, e, 16);
}
u32 osk_q_magic_effects(OskQuestSys *qs, u32 form, u32 *out, u32 cap) {
    u32 e[4 * 16], k = 0;
    const u32 n = osk_q_magic_list(qs, form, e);
    for (; k < n && k < cap; k++) out[k] = e[4 * k];
    return k;
}
u32 osk_q_magic_school(OskQuestSys *qs, u32 form) { /* the actor value of its costliest effect's school (the cost: 0x59bd10), 0 none */
    u32 e[4 * 16], school = 0;
    const u32 n = osk_q_magic_list(qs, form, e);
    f32 most = -1.f;
    for (u32 i = 0; i < n; i++) {
        OskRecMgef m;
        f32 mag;
        if (!qs->cb.form_row(qs->cb.user, FCC4('M', 'G', 'E', 'F'), e[4 * i], &m, sizeof m)) continue;
        memcpy(&mag, &e[4 * i + 1], 4);
        if (m.flags & OSK_MGEF_F_NO_MAGNITUDE || !(mag >= 1.f)) mag = 1.f;
        if (e[4 * i + 3] && !(m.flags & OSK_MGEF_F_NO_DURATION) && m.cast_type != 2) mag *= (f32)e[4 * i + 3] * 0.1f;
        const f32 c = m.base_cost * powf(mag, 1.1f);
        if (c > most) most = c, school = m.skill > 0 ? (u32)m.skill : 0u;
    }
    return school;
}
f32 osk_quest_game_setting_f(const OskQuestSys *qs, const char *name, f32 def) {
    f32 f = def;
    s32 i = 0;
    const char *s = NULL;
    if (!qs->cb.game_setting || !qs->cb.game_setting(qs->cb.user, name, &f, &i, &s)) return def;
    return name[0] == 'f' ? f : (f32)i;
}

/* ---- speechcraft (TESV.exe 0x6af030 the bribe, 0x6af180 the threat, 0x6af2f0 can the player pay) ---- */
#define PERK_INTIMIDATION 0x00105F29u
static f32 gmst_memo(OskQuestSys *qs, u32 i) { /* the settings of the two formulas, with TESV.exe's own values */
    static const struct { const char *name; f32 def; } k[] = {
        {"fBribeNPCLevelMult", 0.1f}, {"fBribeSpeechcraftMult", 0.1f}, {"fBribeScale", 0.5f}, {"fBribeMoralityMult", 1.f}, {"fBribeCostCurve", 1.4f},
        {"fIntimidateSpeechcraftCurve", 1.5f}, {"fIntimidateConfidenceMultCowardly", 0.f}, {"fIntimidateConfidenceMultCautious", 0.5f},
        {"fIntimidateConfidenceMultAverage", 1.f}, {"fIntimidateConfidenceMultBrave", 1.5f}, {"fIntimidateConfidenceMultFoolhardy", 100.f}};
    return osk_quest_game_setting_f(qs, k[i].name, k[i].def);
}
static f32 av_of(OskQuestSys *qs, u32 actor, int av, f32 def) {
    f32 v = def;
    return osk_quest_actor_value(qs, actor, av, 0, &v) ? v : def;
}
#define AV_SPEECH 17
#define PEP_INTIMIDATION 43
#define PEP_BRIBE 46
static f32 perk_mod(OskQuestSys *qs, int entry, u32 target, f32 v) {
    if (qs->cb.perk_entry) return qs->cb.perk_entry(qs->cb.user, OSK_PLAYER_REF, entry, target, v);
    /* no perk entry points: the one vanilla perk with either (Intimidation: twice as convincing) */
    return entry == PEP_INTIMIDATION && osk_q_has_perk(qs, OSK_PLAYER_REF, PERK_INTIMIDATION) ? v * 2.f : v;
}
s32 osk_quest_bribe_cost(const OskQuestSys *cqs, u32 actor) {
    OskQuestSys *qs = (OskQuestSys *)cqs;
    if (!qs || !actor) return 0;
    const f32 pl = (f32)osk_q_actor_level(qs, OSK_PLAYER_REF), nl = (f32)osk_q_actor_level(qs, actor);
    const f32 sp = av_of(qs, OSK_PLAYER_REF, AV_SPEECH, 15.f) - av_of(qs, actor, AV_SPEECH, 15.f), morality = av_of(qs, actor, OSK_AV_MORALITY, 0.f);
    const f32 base = pl + nl * gmst_memo(qs, 0) + (100.f - sp) * gmst_memo(qs, 1);
    const f32 cost = gmst_memo(qs, 2) * (1.f + morality * gmst_memo(qs, 3)) * powf(base > 0.f ? base : 0.f, gmst_memo(qs, 4));
    return (s32)perk_mod(qs, PEP_BRIBE, actor, cost);
}
int osk_quest_bribe_succeeds(const OskQuestSys *qs, u32 actor) {
    return actor && osk_q_item_count((OskQuestSys *)qs, OSK_PLAYER_REF, GOLD) >= osk_quest_bribe_cost(qs, actor);
}
int osk_quest_intimidate_succeeds(OskQuestSys *qs, u32 actor) {
    if (!qs || !actor) return 0;
    f32 x = (av_of(qs, OSK_PLAYER_REF, AV_SPEECH, 15.f) - av_of(qs, actor, AV_SPEECH, 15.f)) / 100.f;
    if (x < -1.f) x = -1.f;
    const f32 power = perk_mod(qs, PEP_INTIMIDATION, actor, (f32)osk_q_actor_level(qs, OSK_PLAYER_REF) * powf(1.f + x, gmst_memo(qs, 5)));
    int conf = (int)av_of(qs, actor, OSK_AV_CONFIDENCE, 2.f);
    conf = conf < 0 ? 0 : conf > 4 ? 4 : conf;
    return (f32)osk_q_actor_level(qs, actor) * gmst_memo(qs, 6u + (u32)conf) <= power;
}
f32 osk_quest_persuade_skill(const OskQuestSys *qs, int level) {
    /* globals SpeechVeryEasy, SpeechEasy, SpeechAverage, SpeechHard, SpeechVeryHard */
    static const f32 def[5] = {10.f, 25.f, 50.f, 75.f, 100.f};
    static const u32 glob[5] = {0xD16A3u, 0xD16A4u, 0xD16A5u, 0xD1953u, 0xD1954u}; /* the Persuasion perk lowers the last four */
    level = level < 0 ? 0 : level > 4 ? 4 : level;
    const f32 v = qs ? osk_quest_global(qs, glob[level]) : 0.f;
    return v > 0.f ? v : def[level];
}
void osk_q_service(OskQuestSys *qs, int service, u32 actor, s32 amount) {
    if (qs->cb.service && actor) qs->cb.service(qs->cb.user, service, actor, amount);
}
void osk_q_perk_quests(OskQuestSys *qs, u32 perk) {
    const u32 t = FCC4('P', 'R', 'K', 'E');
    OskRecPerkEntries p;
    OskRecPerkEntry e[8];
    if (!perk || !qs->cb.form_row || !qs->cb.form_list || !qs->cb.form_row(qs->cb.user, t, perk, &p, sizeof p)) return;
    const u32 n = qs->cb.form_list(qs->cb.user, t, p.entries, sizeof e[0] / 4u, (u32 *)e, 8);
    for (u32 i = 0; i < n; i++)
        if (e[i].type == OSK_PERK_ENTRY_QUEST && !osk_quest_stage_done(qs, e[i].form, e[i].stage_or_flags)) osk_quest_set_stage(qs, e[i].form, e[i].stage_or_flags);
    if (perk == 0x1090A5u) osk_q_service(qs, OSK_QSVC_MASTER_TRADER, OSK_PLAYER_REF, 1000); /* PerkMasterTraderGold */
}
/* Actor.SetBribed / SetIntimidated last iAINumberDaysToStayBribed / ..Intimidated (1) game days. */
int osk_q_speech_state(const OskQuestSys *qs, u32 actor, u32 bit) {
    const u32 *v = actor ? osk_q_kv((OskQuestSys *)qs, KV_SPEECH, actor, 1, 0) : NULL;
    if (!v || !(*v & bit)) return 0;
    const u32 m = osk_q_x(qs, actor, OSK_QX_SPEECH_DAY + (bit == 2 ? 32u : 0u)); /* game minute + 1; a save from before has none */
    const f32 days = osk_quest_game_setting_f(qs, bit == 2 ? "iAINumberDaysToStayIntimidated" : "iAINumberDaysToStayBribed", 1.f);
    return !m || qs->game_days * 1440.0 < (double)(m - 1) + (double)days * 1440.0;
}
void osk_q_speech_set(OskQuestSys *qs, u32 actor, u32 bit, int on) {
    u32 *v = actor ? osk_q_kv(qs, KV_SPEECH, actor, 1, 1) : NULL;
    if (!v) return;
    *v = on ? *v | bit : *v & ~bit;
    osk_q_x_set(qs, actor, OSK_QX_SPEECH_DAY + (bit == 2 ? 32u : 0u), on ? (u32)(qs->game_days * 1440.0) + 1u : 0u);
    if (!on) return;
    const s32 gold = bit == 1 ? osk_quest_bribe_cost(qs, actor) : 0;
    osk_q_service(qs, bit == 1 ? OSK_QSVC_BRIBED : OSK_QSVC_INTIMIDATED, actor, gold);
    if (bit == 1) osk_quest_story_bribe(qs, actor, gold);
    else osk_quest_story_intimidate(qs, actor);
}

/* ---- who wears what ---- */
int osk_q_relation(const OskQuestSys *qs, u32 ref_a, u32 ref_b, u32 i, OskQuestRelation *out) {
    if (!qs->cb.relationship || !ref_a) return 0;
    const u32 a = ref_a == OSK_PLAYER_REF ? 7u : osk_q_ref_base(qs, ref_a), b = !ref_b ? 0 : ref_b == OSK_PLAYER_REF ? 7u : osk_q_ref_base(qs, ref_b);
    memset(out, 0, sizeof *out);
    return a && (b || !ref_b) && qs->cb.relationship(qs->cb.user, a, b, i, out);
}
u32 osk_q_worn_item(OskQuestSys *qs, u32 actor, int left_hand, u32 type) { return equipped_of_type(qs, actor, type, left_hand); }
static int armor_row(const OskQuestSys *qs, u32 form, OskRecArmo *r) {
    return form && qs->cb.form_row && osk_q_fdir(qs, form) == FCC4('A', 'R', 'M', 'O') && qs->cb.form_row(qs->cb.user, FCC4('A', 'R', 'M', 'O'), form, r, sizeof *r);
}
/* The items an NPC is dressed in: its outfit's, and what scripts put on (KV_EQUIP) and took off it. */
static u32 worn_list(OskQuestSys *qs, u32 actor, u32 *out, u32 cap) {
    u32 n = 0, slots = 0;
    int known = 0; /* who has a look of its own wears what that has on, or nothing (robbed): its outfit says no more */
    for (u32 s = 30; qs->cb.query && s < 62 && n < cap; s++) {
        f32 v = 0.f;
        const int got = qs->cb.query(qs->cb.user, OSK_QASK_WORN_IN_SLOT, actor, s, 0, NULL, &v);
        const u32 a = got ? f_bits(v) : 0;
        known |= got;
        u32 k = 0;
        while (a && k < n && out[k] != a) k++;
        const u32 *off = a ? osk_q_kv(qs, KV_EQUIP, actor, a, 0) : NULL;
        if (a && k == n && (actor == OSK_PLAYER_REF || !off || *off)) out[n++] = a;
        slots += a != 0;
    }
    if ((slots || known) && actor != OSK_PLAYER_REF) /* and what scripts put on it besides */
        for (u32 i = osk_q_kv_next(qs, 0, KV_EQUIP); i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_EQUIP)) {
            u32 item = 0, k = 0;
            if (!qs->kv[i].kind || !osk_q_kv_slot_ab(&qs->kv[i], KV_EQUIP, actor, &item) || !item || !qs->kv[i].val) continue;
            while (k < n && out[k] != item) k++;
            if (k == n && (slots || osk_q_is_equipped(qs, actor, item))) out[n++] = item;
        }
    if (!slots && !known) {
        for (u32 i = osk_q_kv_next(qs, 0, KV_EQUIP); i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_EQUIP)) {
            u32 item = 0;
            if (qs->kv[i].kind && osk_q_kv_slot_ab(&qs->kv[i], KV_EQUIP, actor, &item) && item && qs->kv[i].val && osk_q_is_equipped(qs, actor, item))
                out[n++] = item;
        }
        const OskRecNpc *np = actor == OSK_PLAYER_REF ? NULL : osk_q_actor_npc_part(qs, actor, 0x100u /* use inventory */);
        const u32 scripted = osk_quest_actor_outfit(qs, actor, 0), of = scripted ? scripted : np ? np->outfit : 0;
        OskRecOtft o;
        u32 e[24], ne = 0;
        if (of && qs->cb.form_row && qs->cb.form_list && qs->cb.form_row(qs->cb.user, FCC4('O', 'T', 'F', 'T'), of, &o, sizeof o))
            ne = qs->cb.form_list(qs->cb.user, FCC4('O', 'T', 'F', 'T'), o.items, 1, e, 24);
        for (u32 i = 0; i < ne && n < cap; i++) {
            const u32 *off = osk_q_kv(qs, KV_EQUIP, actor, e[i], 0);
            u32 k = 0;
            while (k < n && out[k] != e[i]) k++;
            if (k == n && !(off && !*off)) out[n++] = e[i];
        }
    }
    if (n < cap) {
        const u32 w = equipped_of_type(qs, actor, FCC4('W', 'E', 'A', 'P'), 0);
        u32 k = 0;
        while (w && k < n && out[k] != w) k++;
        if (w && k == n) out[n++] = w;
    }
    return n;
}
int osk_q_worn_keyword(OskQuestSys *qs, u32 actor, u32 kw, int armor_only) {
    /* one greeting asks this of one actor for many lines: what it wears is worked out once an update */
    static struct { const OskQuestSys *qs; u32 actor, n, used, item[32]; double at; } m;
    if (!actor || !kw) return 0;
    if (m.qs != qs || m.actor != actor || m.at != qs->fx_clock || m.used != qs->kv_used || !m.n) {
        m.qs = qs, m.actor = actor, m.at = qs->fx_clock, m.used = qs->kv_used;
        m.n = worn_list(qs, actor, m.item, 32);
    }
    int n = 0;
    for (u32 i = 0; i < m.n; i++)
        if ((!armor_only || osk_q_fdir(qs, m.item[i]) == FCC4('A', 'R', 'M', 'O')) && osk_q_item_has_keyword(qs, m.item[i], kw) > 0) n++;
    return n;
}
static u32 equipped_shield(OskQuestSys *qs, u32 actor) {
    f32 v = 0.f;
    OskRecArmo r;
    if (!actor) return 0;
    if (qs->cb.query && qs->cb.query(qs->cb.user, OSK_QASK_SHIELD, actor, 0, 0, NULL, &v)) return f_bits(v);
    u32 w[32];
    const u32 n = worn_list(qs, actor, w, 32);
    for (u32 i = 0; i < n; i++) if (armor_row(qs, w[i], &r) && (r.biped_flags & SHIELD_SLOT)) return w[i];
    return 0;
}
/* GetEquippedItemType: 0 nothing, 1 sword, 2 dagger, 3 axe, 4 mace, 5 greatsword, 6 battleaxe or warhammer, 7 bow, 8 staff, 9 spell,
 * 10 shield, 11 torch, 12 crossbow. hand 0 left, 1 right, 2 voice, 3 instant. */
s32 osk_q_equipped_type(OskQuestSys *qs, u32 actor, int hand) {
    if (!actor) return 0;
    const u32 *sp = osk_q_kv(qs, KV_EQSPELL, actor, (u32)hand + 1u, 0);
    if (sp && *sp && actor != OSK_PLAYER_REF) return 9; /* (what scripts gave it to cast) */
    s32 t = qs->cb.equipped_type ? qs->cb.equipped_type(qs->cb.user, actor, hand) : -1;
    if (t < 0 && (hand == 0 || hand == 1) && qs->itf.equipped_type) t = qs->itf.equipped_type(qs->itf.user, actor, hand);
    if (t >= 0) return t;
    if (sp && *sp) return 9;
    if (hand != 0 && hand != 1) return 0;
    OskRecWeap w;
    u32 f = hand == 1 || qs->itf.equipped_weapon ? equipped_of_type(qs, actor, FCC4('W', 'E', 'A', 'P'), hand == 0) : 0;
    if (!f && hand == 1 && actor != OSK_PLAYER_REF) { /* an NPC holds the first weapon its record carries */
        const OskRecNpc *n = osk_q_actor_npc_part(qs, actor, 0x100u);
        const u32 *e = n ? osk_q_list(qs->t.npc, n->inventory, 2) : NULL;
        for (u32 i = 0; e && i < n->inventory.count && !f; i++) {
            const u32 *off = osk_q_kv(qs, KV_EQUIP, actor, e[2 * i], 0);
            if (osk_q_fdir(qs, e[2 * i]) == FCC4('W', 'E', 'A', 'P') && !(off && !*off)) f = e[2 * i];
        }
    }
    if (f && qs->cb.form_row && qs->cb.form_row(qs->cb.user, FCC4('W', 'E', 'A', 'P'), f, &w, sizeof w)) {
        const int both = w.anim_type == 5 || w.anim_type == 6 || w.anim_type == 7 || w.anim_type == 9;
        if (hand == 1 || both || qs->itf.equipped_weapon) return w.anim_type == 9 ? 12 : w.anim_type;
    }
    return hand == 0 && equipped_shield(qs, actor) ? 10 : 0;
}
int osk_q_effect_on(OskQuestSys *qs, u32 ref, u32 mgef, u32 keyword) {
    const int r = qs->cb.active_effect ? qs->cb.active_effect(qs->cb.user, ref, mgef, keyword) : -1;
    return r >= 0 ? r : osk_quest_has_magic_effect(qs, ref, mgef, keyword);
}
int osk_q_hostile_to(OskQuestSys *qs, u32 a, u32 b) {
    if (!a || !b || a == b) return 0;
    if (b == OSK_PLAYER_REF) return osk_quest_actor_hostile(qs, a);
    if (a == OSK_PLAYER_REF) return osk_quest_actor_hostile(qs, b);
    if (osk_quest_actors_hostile(qs, a, 0, b, 0)) return 1;
    return !osk_q_same_side(qs, a, b) && osk_q_actor_relation(qs, a, b) == 1;
}
f32 osk_q_graph_variable(OskQuestSys *qs, u32 ref, const char *name, int kind) {
    if (!ref || !name || !name[0]) return 0.f;
    const u32 *k = osk_q_kv(qs, KV_ANIMVAR, ref, osk_rec_edid_hash(name), 0);
    if (k) return bits_f(*k);
    f32 f = 0.f;
    return qs->cb.query && qs->cb.query(qs->cb.user, OSK_QASK_GRAPH_VARIABLE, ref, (u32)kind, 0, name, &f) ? f : 0.f;
}
f32 osk_quest_graph_variable(OskQuestSys *qs, u32 ref, const char *name) {
    const u32 *k = qs ? osk_q_kv(qs, KV_ANIMVAR, ref, osk_rec_edid_hash(name), 0) : NULL;
    return k ? bits_f(*k) : 0.f;
}

/* ---- natives ---- */
static const char *str_of(OskScriptCall *c, u32 i) { return i < c->argc && c->args[i].type == OSK_SCR_T_STRING ? osk_script_string_get(c->vm, c->args[i]) : ""; }
static int ret_s(OskScriptCall *c, const char *s) { c->ret = osk_script_string(c->vm, s); return OSK_SCRIPT_DONE; }
static int act(OskQuestSys *qs, int what, u32 ref, u32 a, u32 b, const f32 *f, u32 nf, const char *s) {
    if (qs->cb.action) return qs->cb.action(qs->cb.user, what, ref, a, b, f, nf, s);
    char n[24]; /* the fidelity ledger: what a script asked for and nobody did */
    snprintf(n, sizeof n, "OSK_QDO %d", what);
    osk_fid_note("native.nohook", n);
    return 0;
}
static int query(OskQuestSys *qs, int what, u32 ref, u32 a, u32 b, const char *s, f32 *v) {
    return qs->cb.query && qs->cb.query(qs->cb.user, what, ref, a, b, s, v);
}
static int ret_query_f(OskScriptCall *c, OskQuestSys *qs, int what, u32 ref, u32 a, f32 def) {
    f32 v = def;
    query(qs, what, ref, a, 0, NULL, &v);
    return ret_f(c, v);
}
static int ret_query_o(OskScriptCall *c, OskQuestSys *qs, int what, u32 ref, u32 a) {
    f32 v = 0.f;
    return ret_o(c, query(qs, what, ref, a, 0, NULL, &v) ? f_bits(v) : 0);
}
/* Natives that only hand the game a request: OSK_QDO_* with the receiver and the first object argument. */
static int plain(OskScriptCall *c, void *u, int what, u32 a) { act(QS(u), what, self_of(QS(u), c), a, 0, NULL, 0, NULL); return done(c); }
static int plain_b(OskScriptCall *c, void *u, int what, u32 a) { return ret_b(c, act(QS(u), what, self_of(QS(u), c), a, 0, NULL, 0, NULL)); }
static int flag_native(OskScriptCall *c, void *u, u32 bit, int on, int what) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c);
    osk_quest_set_actor_state(qs, ref, bit, on);
    if (what && ref) act(qs, what, ref, (u32)on, 0, NULL, 0, NULL);
    return done(c);
}

/* -- actors: state flags -- */
static int a_allow_flying(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), ex = (ab(c, 1, 1) ? 1u : 0u) | (ab(c, 2, 1) ? 2u : 0u);
    const int on = ab(c, 0, 1);
    osk_quest_set_actor_state(qs, a, OSK_QAS_NO_FLY, !on);
    if (a) osk_q_x_set(qs, a, OSK_QX_FLY_EX, c->argc > 1 ? 4u | ex : 0u);
    act(qs, OSK_QDO_ALLOW_FLYING, a, (u32)on, ex, NULL, 0, NULL);
    return done(c);
}
static int r_set_destroyed(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_DESTROYED, ab(c, 0, 1), OSK_QDO_DESTROYED); }
static int a_set_alert(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_ALERT, ab(c, 0, 1), OSK_QDO_ALERT); }
static int a_dont_move(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_DONT_MOVE, ab(c, 0, 1), OSK_QDO_DONT_MOVE); }
static int a_unconscious(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_UNCONSCIOUS, ab(c, 0, 1), OSK_QDO_UNCONSCIOUS); }
static int a_doing_favor(OskScriptCall *c, void *u) {
    const u32 a = self_of(QS(u), c);
    osk_q_service(QS(u), OSK_QSVC_FAVOR, a, ab(c, 0, 1) != 0);
    if (a && ab(c, 0, 1) && !(osk_quest_actor_state(QS(u), a) & OSK_QAS_DOING_FAVOR)) osk_quest_story_player_favor(QS(u), a); /* 'PRFV' */
    return flag_native(c, u, OSK_QAS_DOING_FAVOR, ab(c, 0, 1), 0);
}
static int r_no_favor(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_NO_FAVOR, ab(c, 0, 1), 0); }
static int a_no_bleed_recovery(OskScriptCall *c, void *u) { /* who is down stays down; who stands is not sent down by an old bleedout */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    if (a && !osk_quest_actor_bleeding(qs, a)) osk_q_kv_remove(qs, KV_BLEED, a, 0);
    return flag_native(c, u, OSK_QAS_NO_BLEEDOUT_RECOVERY, ab(c, 0, 1), 0);
}
static int a_attack_on_sight(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_ATTACK_ON_SIGHT, ab(c, 0, 1), 0); }
static int a_not_on_meter(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_NOT_ON_STEALTH_METER, ab(c, 0, 1), 0); }
static int a_bleed_dialogue(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_BLEEDOUT_DIALOGUE, ab(c, 0, 1), 0); }
static int a_resisting(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_RESISTING_ARREST, 1, 0); }
static int a_pc_dialogue(OskScriptCall *c, void *u) {
    const int on = ab(c, 0, 1);
    osk_quest_set_actor_state(QS(u), self_of(QS(u), c), OSK_QAS_PC_DIALOGUE_ON | OSK_QAS_PC_DIALOGUE_OFF, 0);
    return flag_native(c, u, on ? OSK_QAS_PC_DIALOGUE_ON : OSK_QAS_PC_DIALOGUE_OFF, 1, 0);
}
static int a_clear_arrested(OskScriptCall *c, void *u) { osk_q_live_arrest_over(QS(u), self_of(QS(u), c)); return flag_native(c, u, OSK_QAS_ARRESTED, 0, OSK_QDO_ARREST); }
static int a_set_controls(OskScriptCall *c, void *u) {
    const int on = ab(c, 0, 1);
    act(QS(u), OSK_QDO_PLAYER_CONTROLS, self_of(QS(u), c), (u32)on, 0, NULL, 0, NULL);
    return flag_native(c, u, OSK_QAS_NO_PLAYER_CONTROLS, self_of(QS(u), c) == OSK_PLAYER_REF ? !on : on, 0);
}
static int a_get_controls(OskScriptCall *c, void *u) {
    const u32 a = self_of(QS(u), c);
    return ret_b(c, (a == OSK_PLAYER_REF) != ((osk_quest_actor_state(QS(u), a) & OSK_QAS_NO_PLAYER_CONTROLS) != 0)); /* (the bit: not as it usually is) */
}
/* StartDeferredKill: what would kill it waits for EndDeferredKill (osk_quest_actor_killed keeps it). */
static int a_defer_kill(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_DEFERRED_KILL, 1, 0); }
static int a_end_defer_kill(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), st = osk_quest_actor_state(qs, a), killer = osk_quest_ref_killer(a);
    osk_quest_set_actor_state(qs, a, OSK_QAS_DEFERRED_KILL | OSK_QAS_DEFERRED_DEAD, 0);
    if (st & OSK_QAS_DEFERRED_DEAD) osk_quest_actor_killed(qs, a, killer);
    return done(c);
}
static int a_kill_silent(OskScriptCall *c, void *u) { /* OnDying / OnDeath without the story manager's kill event */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    const u32 by = arg_of(qs, c, 0);
    if (a && !osk_q_ref_dead(qs, a) && !osk_q_kill_spares(qs, a, by)) osk_q_actor_died(qs, a, by);
    return done(c);
}
static int a_killer(OskScriptCall *c, void *u) { const u32 a = self_of(QS(u), c); return ret_o(c, osk_q_ref_dead(QS(u), a) ? osk_quest_ref_killer(a) : 0); }
static int a_gold(OskScriptCall *c, void *u) { const u32 a = self_of(QS(u), c); return ret_i(c, a ? osk_q_item_count(QS(u), a, GOLD) : 0); }
static int a_expression(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    const s32 mood = ai(c, 0, 0), strength = ai(c, 1, 100);
    if (!a || mood < 0 || mood > 16) return done(c);
    osk_q_x_set(qs, a, OSK_QX_EXPR, (u32)(mood + 1) | (u32)(strength < 0 ? 0 : strength > 100 ? 100 : strength) << 8);
    act(qs, OSK_QDO_EXPRESSION, a, (u32)mood, (u32)strength, NULL, 0, NULL);
    return done(c);
}
static int a_expression_clear(OskScriptCall *c, void *u) {
    osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_EXPR, 0);
    return plain(c, u, OSK_QDO_EXPRESSION, 0xFFFFFFFFu);
}
static int a_eyes(OskScriptCall *c, void *u) {
    const u32 t = arg_of(QS(u), c, 0);
    osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_EYES, t);
    return plain(c, u, OSK_QDO_EYE_TEXTURE, t);
}
static int a_shield(OskScriptCall *c, void *u) { return ret_o(c, equipped_shield(QS(u), self_of(QS(u), c))); }
static int a_set_marker(OskScriptCall *c, void *u) {
    const u32 m = arg_of(QS(u), c, 0);
    osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_LANDING, m);
    return plain(c, u, OSK_QDO_LANDING_MARKER, m);
}
static int a_get_marker(OskScriptCall *c, void *u) { return ret_o(c, osk_quest_landing_marker(QS(u), self_of(QS(u), c))); }
static int a_dismount(OskScriptCall *c, void *u) { return plain_b(c, u, OSK_QDO_DISMOUNT, 0); }
/* (the states only answer where the game does not: conditions IsWeaponOut, IsSneaking) */
static int a_draw(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_WEAPON_DRAWN, 1, OSK_QDO_DRAW_WEAPON); }
static int a_start_sneak(OskScriptCall *c, void *u) { return flag_native(c, u, OSK_QAS_SNEAK, 1, OSK_QDO_START_SNEAKING); }
static int a_clear_arrows(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_CLEAR_ARROWS, 0); }
static int a_unlock_doors(OskScriptCall *c, void *u) { /* the locked doors of its cell that are its own */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    if (act(qs, OSK_QDO_UNLOCK_OWNED_DOORS, a, 0, 0, NULL, 0, NULL) || !qs->t.door) return done(c);
    u32 cell = 0;
    osk_q_ref_loc(qs, a, NULL, NULL, NULL, &cell);
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.door;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.door + h->keys_offset);
    const OskRecDoor *rows = (const OskRecDoor *)((const u8 *)qs->t.door + h->rows_offset);
    for (u32 i = 0; cell && i < h->count; i++) {
        u32 o = 0;
        if (rows[i].cell != cell || !osk_q_ref_is_locked(qs, keys[i])) continue;
        if (!osk_quest_owner(qs, keys[i], &o) && !osk_quest_owner(qs, cell, &o)) continue;
        if (o == osk_q_ref_base(qs, a) || osk_q_faction_rank(qs, a, o) >= 0) osk_quest_ref_set_locked(qs, keys[i], 0);
    }
    return done(c);
}
static void feeds(OskQuestSys *qs, u32 who, u32 on, u32 how) { /* GetVampireFeed / GetCannibal while the paired animation runs */
    QLive *l = osk_q_live_set(qs, who, OSK_QLIVE_FEEDS, 5.f); /* [ASSUMED] its length */
    if (l) { l->a = on; l->b = how; }
}
static int a_feed(OskScriptCall *c, void *u) {
    const u32 v = arg_of(QS(u), c, 0), who = self_of(QS(u), c);
    const OskScriptValue victim = osk_script_obj(v, 0);
    feeds(QS(u), who, v, 1);
    send_ref_event(QS(u), who, "onvampirefeed", &victim);
    return plain(c, u, OSK_QDO_VAMPIRE_FEED, v);
}
static int a_cannibal(OskScriptCall *c, void *u) {
    const u32 v = arg_of(QS(u), c, 0);
    osk_quest_set_actor_state(QS(u), v, OSK_QAS_EATEN, 1);
    feeds(QS(u), self_of(QS(u), c), v, 2);
    return plain(c, u, OSK_QDO_CANNIBAL, v);
}
static int a_trap_soul(OskScriptCall *c, void *u) { return plain_b(c, u, OSK_QDO_TRAP_SOUL, arg_of(QS(u), c, 0)); }
static int a_unequip_all(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    u32 w[32];
    const u32 n = a ? worn_list(qs, a, w, 32) : 0;
    for (u32 i = 0; i < n; i++) {
        if (qs->itf.equip) qs->itf.equip(qs->itf.user, a, w[i], 0);
        u32 *k = osk_q_kv(qs, KV_EQUIP, a, w[i], 1); /* 0 = taken off (its outfit's too) */
        if (k) *k = 0;
    }
    for (u32 s = 1; a && s <= 3; s++) osk_q_kv_remove(qs, KV_EQSPELL, a, s);
    return plain(c, u, OSK_QDO_UNEQUIP_ALL, 0);
}
static int a_unequip_slot(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), slot = (u32)ai(c, 0, 0);
    u32 w[32];
    OskRecArmo r;
    const u32 n = a && slot >= 30 && slot < 62 ? worn_list(qs, a, w, 32) : 0;
    for (u32 i = 0; i < n; i++) {
        if (!armor_row(qs, w[i], &r) || !(r.biped_flags & (1u << (slot - 30)))) continue;
        if (qs->itf.equip) qs->itf.equip(qs->itf.user, a, w[i], 0);
        u32 *k = osk_q_kv(qs, KV_EQUIP, a, w[i], 1);
        if (k) *k = 0;
    }
    return plain(c, u, OSK_QDO_UNEQUIP_SLOT, slot);
}
static int a_unequip_shout(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), sh = arg_of(qs, c, 0);
    u32 *k = a ? osk_q_kv(qs, KV_EQUIP, a, 0, 0) : NULL;
    if (k && (!sh || *k == sh)) *k = 0;
    return plain(c, u, OSK_QDO_UNEQUIP_SHOUT, sh);
}
static int a_idle_target(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), idle = arg_of(qs, c, 0);
    if (!a || !idle) return ret_b(c, 0);
    const int did = act(qs, OSK_QDO_PLAY_IDLE_TARGET, a, idle, arg_of(qs, c, 1), NULL, 0, NULL);
    osk_q_ai_anim_sent(qs, a);
    return ret_b(c, did); /* (MS11: Calixto's victim is killed by hand if they cannot) */
}
static int a_keep_offset(OskScriptCall *c, void *u) { /* (actor, offset xyz, angle xyz, catch-up radius = 20, follow radius = 5) */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), t = arg_of(qs, c, 0);
    f32 f[8];
    for (u32 i = 0; i < 8; i++) f[i] = af(c, i + 1, i == 6 ? 20.f : i == 7 ? 5.f : 0.f);
    if (a) osk_q_x_set(qs, a, OSK_QX_KEEP_OFFSET, t);
    act(qs, OSK_QDO_KEEP_OFFSET, a, t, 0, f, 8, NULL);
    return done(c);
}
static int a_clear_offset(OskScriptCall *c, void *u) { osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_KEEP_OFFSET, 0); return plain(c, u, OSK_QDO_CLEAR_OFFSET, 0); }
static int a_force(OskScriptCall *c, void *u, u32 kind, u32 n, int ramp) {
    f32 f[4];
    for (u32 i = 0; i < n; i++) f[i] = af(c, i, 0.f);
    f[n] = ramp ? af(c, n, 0.1f) : 0.f;
    act(QS(u), OSK_QDO_FORCE_MOVE, self_of(QS(u), c), kind, 0, f, n + 1, NULL);
    return done(c);
}
static int a_fm_dir(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_DIRECTION, 3, 0); }
static int a_fm_dir_r(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_DIRECTION, 3, 1); }
static int a_fm_speed(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_SPEED, 1, 0); }
static int a_fm_speed_r(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_SPEED, 1, 1); }
static int a_fm_rot(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_ROTATION_SPEED, 3, 0); }
static int a_fm_rot_r(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_ROTATION_SPEED, 3, 1); }
static int a_fm_tangle(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_TARGET_ANGLE, 3, 0); }
static int a_fm_tdir(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_TARGET_DIRECTION, 3, 0); }
static int a_fm_tspeed(OskScriptCall *c, void *u) { return a_force(c, u, OSK_QMOVE_TARGET_SPEED, 1, 0); }
static int a_fm_clear(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_CLEAR_FORCED_MOVE, 0); }
static int a_voice_set(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const f32 s = af(c, 0, 0.f);
    const u32 a = self_of(qs, c);
    osk_q_x_set(qs, a, OSK_QX_VOICE_RECOVERY, s > 0.f ? f_bits(qs->fx_clock + s) : 0);
    act(qs, OSK_QDO_VOICE_RECOVERY, a, 0, 0, &s, 1, NULL);
    return done(c);
}
static int a_voice_get(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 k = osk_q_x(qs, self_of(qs, c), OSK_QX_VOICE_RECOVERY);
    const f32 left = k ? bits_f(k) - qs->fx_clock : 0.f;
    return ret_f(c, left > 0.f ? left : 0.f);
}
static int a_gift_menu(OskScriptCall *c, void *u) { /* ShowGiftMenu(giving, filter = None, show stolen = false, use favour points = true): latent */
    OskQuestSys *qs = QS(u);
    const u32 b = (ab(c, 0, 1) ? 1u : 0u) | (ab(c, 2, 0) ? 2u : 0u) | (ab(c, 3, 1) ? 4u : 0u);
    const f32 st = bits_f(c->stack);
    osk_q_service(qs, OSK_QSVC_GIFT, self_of(qs, c), (s32)(b & 1u));
    if (act(qs, OSK_QDO_GIFT_MENU, self_of(qs, c), arg_of(qs, c, 1), b, &st, 1, NULL))
        return osk_script_call_latent(c, OSK_QL_GIFT, self_of(qs, c), 0, 0.f, OSK_SCRIPT_LATENT_RERUN);
    return ret_i(c, 0);
}
void osk_quest_gift_menu_done(OskQuestSys *qs, u32 stack, s32 points) { if (qs && stack) osk_script_resume(qs->vm, stack, osk_script_int(points)); }
void osk_quest_path_done(OskQuestSys *qs, u32 stack, int arrived) { if (qs && stack) osk_script_resume(qs->vm, stack, osk_script_bool(arrived)); }
static int a_path_to(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), t = arg_of(qs, c, 0);
    if (!a || !t || osk_q_ref_dead(qs, a)) return ret_b(c, 0);
    if (qs->cb.path_to && qs->cb.path_to(qs->cb.user, a, t, af(c, 1, 1.f), c->stack))
        return osk_script_call_latent(c, OSK_QL_PATH, a, t, 0.f, OSK_SCRIPT_LATENT_RERUN);
    /* nobody walks it: it is there after the time the walk takes (across a load it sets out again from where it is) */
    f32 p[3], q[3];
    u32 wa = 0, wb = 0, ca = 0, cb = 0;
    if (!osk_q_ref_loc(qs, a, p, NULL, &wa, &ca) || !osk_q_ref_loc(qs, t, q, NULL, &wb, &cb) || ca != cb || (!ca && wa != wb)) return ret_b(c, 0);
    const f32 d = sqrtf((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
    for (u32 i = 0; d >= 64.f && i < OSK_Q_PATHS; i++) {
        if (qs->paths[i].stack) continue;
        qs->paths[i].stack = c->stack, qs->paths[i].actor = a, qs->paths[i].target = t;
        qs->paths[i].left = d / (af(c, 1, 1.f) > 0.5f ? 370.f : 100.f);
        return osk_script_call_latent(c, OSK_QL_PATH, a, t, 0.f, OSK_SCRIPT_LATENT_RERUN);
    }
    if (d >= 64.f) place_at(qs, a, t);
    return ret_b(c, 1);
}
static void paths_step(OskQuestSys *qs, f32 dt) {
    for (u32 i = 0; i < OSK_Q_PATHS; i++) {
        if (!qs->paths[i].stack || (qs->paths[i].left -= dt) > 0.f) continue;
        const u32 st = qs->paths[i].stack, a = qs->paths[i].actor;
        qs->paths[i].stack = 0;
        const int there = !osk_q_ref_dead(qs, a) && place_at(qs, a, qs->paths[i].target);
        osk_quest_path_done(qs, st, there);
    }
}
static int a_combat_spell(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), sp = arg_of(qs, c, 0), t = arg_of(qs, c, 1);
    if (a && sp && !act(qs, OSK_QDO_COMBAT_SPELL, a, sp, t, NULL, 0, NULL)) osk_q_spell_lands(qs, a, sp, t);
    return done(c);
}
static int a_graph_var(OskScriptCall *c, void *u) { /* SetSubGraphFloatVariable(name, value) */
    const f32 f = af(c, 1, 0.f);
    act(QS(u), OSK_QDO_SUBGRAPH_VARIABLE, self_of(QS(u), c), 0, 0, &f, 1, str_of(c, 0));
    return r_anim_set(c, u);
}
static int a_sub_anim(OskScriptCall *c, void *u) { /* 2: its model stays in the sequence the event starts */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    const char *s = str_of(c, 0);
    if (act(qs, OSK_QDO_SUBGRAPH_ANIM, a, 0, 0, NULL, 0, s) == 2 && a && s) {
        u32 *k = osk_q_kv(qs, KV_BODYANIM, a, osk_bodyfx_name(s), 1);
        if (k) *k = f_bits(qs->fx_clock);
        act(qs, OSK_QDO_BODY, a, 0, 0, NULL, 0, NULL);
    }
    return done(c);
}
static int a_alpha(OskScriptCall *c, void *u) {
    f32 f = af(c, 0, 1.f);
    const u32 a = self_of(QS(u), c);
    f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
    if (a) osk_q_x_set(QS(u), a, OSK_QX_ALPHA, f < 1.f ? f_bits(1.f + f) : 0u); /* it stays so when it is out of sight, or saved */
    act(QS(u), OSK_QDO_ALPHA, a, (u32)ab(c, 1, 0), 0, &f, 1, NULL);
    return done(c);
}
static int a_critical(OskScriptCall *c, void *u) {
    const u32 s = (u32)ai(c, 0, 0);
    osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_CRITICAL, s);
    return plain(c, u, OSK_QDO_CRITICAL_STAGE, s);
}
static int a_ash_pile(OskScriptCall *c, void *u) {
    osk_quest_set_actor_state(QS(u), self_of(QS(u), c), OSK_QAS_ASH_PILE, 1);
    return plain(c, u, OSK_QDO_ASH_PILE, arg_of(QS(u), c, 0));
}
void osk_quest_magic_effect_over(OskQuestSys *qs, u32 a, u32 mgef) {
    for (u32 i = 0; a && mgef && i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].target == a && qs->fx_recent[i].mgef == mgef && qs->fx_recent[i].until >= qs->fx_clock) qs->fx_recent[i].until = qs->fx_clock - 1.f;
}
void osk_quest_magic_effects_died(OskQuestSys *qs, u32 a, int (*outlasts)(u32 mgef)) {
    for (u32 i = 0; a && i < OSK_Q_FX_RECENT; i++) /* (what struck but once is left: scripts ask what somebody died of) */
        if (qs->fx_recent[i].target == a && qs->fx_recent[i].duration > 0.f && !outlasts(qs->fx_recent[i].mgef)) osk_quest_magic_effect_over(qs, a, qs->fx_recent[i].mgef);
}
int osk_quest_magic_effects_over(OskQuestSys *qs, u32 a, u32 spell) {
    u32 fx[16];
    const u32 n = spell ? osk_q_magic_effects(qs, spell, fx, 16) : 0;
    int had = 0;
    for (u32 i = 0; a && i < OSK_Q_FX_RECENT; i++) {
        if (qs->fx_recent[i].target != a || qs->fx_recent[i].until < qs->fx_clock) continue;
        u32 k = 0;
        while (spell && k < n && fx[k] != qs->fx_recent[i].mgef) k++;
        if (spell && k == n) continue;
        qs->fx_recent[i].until = qs->fx_clock - 1.f; /* off it now; its OnEffectFinish comes with the next update */
        had = 1;
    }
    return had;
}
static int a_dispel(OskScriptCall *c, void *u, u32 spell) {
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c);
    const int had = osk_quest_magic_effects_over(qs, a, spell);
    const int did = act(qs, spell ? OSK_QDO_DISPEL_SPELL : OSK_QDO_DISPEL_ALL, a, spell, 0, NULL, 0, NULL);
    return ret_b(c, had || did);
}
static int a_dispel_spell(OskScriptCall *c, void *u) { const u32 sp = arg_of(QS(u), c, 0); return sp ? a_dispel(c, u, sp) : ret_b(c, 0); }
static int a_dispel_all(OskScriptCall *c, void *u) { return a_dispel(c, u, 0); }
static int a_trespass_alarm(OskScriptCall *c, void *u) {
    const u32 who = arg_of(QS(u), c, 0);
    osk_q_live_reported(QS(u), self_of(QS(u), c), who);
    return plain(c, u, OSK_QDO_TRESPASS_ALARM, who);
}
static int a_assault_alarm(OskScriptCall *c, void *u) { osk_q_live_alarm(QS(u), self_of(QS(u), c), OSK_PLAYER_REF); return plain(c, u, OSK_QDO_ASSAULT_ALARM, 0); }
static int r_steal_alarm(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_STEAL_ALARM, arg_of(QS(u), c, 0)); }
static int a_faction_relation(OskScriptCall *c, void *u) { return ret_i(c, osk_q_actor_relation(QS(u), self_of(QS(u), c), arg_of(QS(u), c, 0))); }
static int a_association(OskScriptCall *c, void *u) { /* HasAssociation(type, other = None: with anyone) */
    OskQuestSys *qs = QS(u);
    const u32 t = arg_of(qs, c, 0), o = arg_of(qs, c, 1);
    return ret_b(c, osk_q_cond_value(qs, o ? 258u : 617u, self_of(qs, c), o ? o : t, o ? t : 0) != 0.f);
}
static int a_warmth(OskScriptCall *c, void *u) { f32 v = 0.f; return ret_f(c, query(QS(u), OSK_QASK_WARMTH, self_of(QS(u), c), 0, 0, NULL, &v) ? v : 0.f); }
static int a_overencumbered(OskScriptCall *c, void *u) {
    f32 v = 0.f;
    return ret_b(c, query(QS(u), OSK_QASK_OVERENCUMBERED, self_of(QS(u), c), 0, 0, NULL, &v) && v != 0.f);
}
static int a_av_max(OskScriptCall *c, void *u) { /* GetActorValueMax: with what is added for good, without damage */
    f32 v = 0.f;
    return ret_f(c, osk_quest_actor_value(QS(u), self_of(QS(u), c), osk_av_index(str_of(c, 0)), 1, &v) ? v : 0.f);
}
static int a_kill_move(OskScriptCall *c, void *u) { f32 v = 0.f; query(QS(u), OSK_QASK_IN_KILL_MOVE, self_of(QS(u), c), 0, 0, NULL, &v); return ret_b(c, v != 0.f); }
static int a_mgef(OskScriptCall *c, void *u) { return ret_b(c, osk_q_effect_on(QS(u), self_of(QS(u), c), arg_of(QS(u), c, 0), 0)); }
static int a_mgef_kw(OskScriptCall *c, void *u) { return ret_b(c, osk_q_effect_on(QS(u), self_of(QS(u), c), 0, arg_of(QS(u), c, 0))); }
static int a_eq_type(OskScriptCall *c, void *u) { return ret_i(c, osk_q_equipped_type(QS(u), self_of(QS(u), c), ai(c, 0, 0))); }
static int a_bribed(OskScriptCall *c, void *u) { return ret_b(c, osk_q_speech_state(QS(u), self_of(QS(u), c), 1)); }
static int a_intimidated(OskScriptCall *c, void *u) { return ret_b(c, osk_q_speech_state(QS(u), self_of(QS(u), c), 2)); }
static int a_set_bribed(OskScriptCall *c, void *u) { osk_q_speech_set(QS(u), self_of(QS(u), c), 1, ab(c, 0, 1)); return done(c); }
static int a_set_intimidated(OskScriptCall *c, void *u) { osk_q_speech_set(QS(u), self_of(QS(u), c), 2, ab(c, 0, 1)); return done(c); }
static s32 relation_rank(OskQuestSys *qs, u32 a, u32 b) {
    const u32 *k = a && b ? osk_q_kv(qs, KV_REL, a, b, 0) : NULL;
    OskQuestRelation r;
    return k ? (s32)*k - 1000 : a && b && osk_q_relation(qs, a, b, 0, &r) ? r.rank : 0;
}
int osk_quest_player_rank(OskQuestSys *qs, u32 actor) { return relation_rank(qs, actor, OSK_PLAYER_REF); }
int osk_quest_reaction(OskQuestSys *qs, u32 a, u32 b) { return osk_q_faction_reaction(qs, a, b); }
static int a_rel_get(OskScriptCall *c, void *u) { return ret_i(c, relation_rank(QS(u), self_of(QS(u), c), arg_of(QS(u), c, 0))); }
static int a_rel_set(OskScriptCall *c, void *u) { /* one record for the two of them: both see the new rank; a change tells the story manager */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), b = arg_of(qs, c, 0);
    if (!a || !b) return done(c);
    s32 now = ai(c, 1, 0);
    now = now < -4 ? -4 : now > 4 ? 4 : now;
    const s32 was = relation_rank(qs, a, b);
    u32 *k = osk_q_kv(qs, KV_REL, a, b, 1);
    if (k) *k = (u32)(now + 1000);
    k = osk_q_kv(qs, KV_REL, b, a, 1);
    if (k) *k = (u32)(now + 1000);
    if (was != now) osk_quest_story_relationship(qs, a, b, was, now);
    return done(c);
}
/* -- actor bases -- */
static int ab_flag(OskScriptCall *c, void *u, u32 bit, u32 acbs) {
    OskQuestSys *qs = QS(u);
    const u32 b = self_of(qs, c), *k = b ? osk_q_kv(qs, KV_BASEFLAG, b, 0, 0) : NULL;
    if (k && (*k & bit * OSK_Q_BF_SET)) return ret_b(c, (*k & bit) != 0);
    const OskRecNpc *n = osk_q_npc_part(qs, b, OSK_TPL_BASE_DATA);
    return ret_b(c, n && (n->acbs_flags & acbs));
}
static int ab_essential(OskScriptCall *c, void *u) { return ab_flag(c, u, OSK_QACT_ESSENTIAL, 0x2u); }
static int ab_protected(OskScriptCall *c, void *u) { return ab_flag(c, u, OSK_QACT_PROTECTED, 0x800u); }
static int ab_invulnerable(OskScriptCall *c, void *u) { return ab_flag(c, u, OSK_QACT_INVULNERABLE, 0x80000000u); }
static int ab_class(OskScriptCall *c, void *u) { const OskRecNpc *n = osk_q_npc_part(QS(u), self_of(QS(u), c), OSK_TPL_TRAITS); return ret_o(c, n ? n->klass : 0); }
static int ab_gift_filter(OskScriptCall *c, void *u) { return ret_query_o(c, QS(u), OSK_QASK_GIFT_FILTER, self_of(QS(u), c), 0); }
static int ab_outfit(OskScriptCall *c, void *u) { /* for every actor of this base: osk_quest_actor_outfit looks here after the actor's own */
    OskQuestSys *qs = QS(u);
    const u32 b = self_of(qs, c), o = arg_of(qs, c, 0);
    u32 *k = b ? osk_q_kv(qs, KV_OUTFIT, b, ab(c, 1, 0) ? 1u : 0u, 1) : NULL;
    if (k) *k = o;
    return done(c);
}
/* -- cells -- */
static int c_fog(OskScriptCall *c, void *u, u32 kind, u32 n) {
    f32 f[6];
    for (u32 i = 0; i < n; i++) f[i] = kind == OSK_QFOG_COLOR ? (f32)ai(c, i, 0) / 255.f : af(c, i, 0.f);
    act(QS(u), OSK_QDO_FOG, self_of(QS(u), c), kind, 0, f, n, NULL);
    return done(c);
}
static int c_fog_planes(OskScriptCall *c, void *u) { return c_fog(c, u, OSK_QFOG_PLANES, 2); }
static int c_fog_power(OskScriptCall *c, void *u) { return c_fog(c, u, OSK_QFOG_POWER, 1); }
static int c_fog_color(OskScriptCall *c, void *u) { return c_fog(c, u, OSK_QFOG_COLOR, 6); }
static int c_reset(OskScriptCall *c, void *u) { osk_q_cell_reset(QS(u), self_of(QS(u), c)); return plain(c, u, OSK_QDO_CELL_RESET, 0); }
/* -- factions -- */
static int fa_expel(OskScriptCall *c, void *u) { faction_stat_set(QS(u), self_of(QS(u), c), OSK_QC_EXPELLED, ab(c, 0, 1)); return done(c); }
static int fa_reaction_to(OskScriptCall *c, void *u, int mod) { /* combat reaction: 0 neutral, 1 enemy, 2 ally, 3 friend */
    OskQuestSys *qs = QS(u);
    const u32 a = self_of(qs, c), b = arg_of(qs, c, 0);
    if (!a || !b) return done(c);
    s32 r = ai(c, 1, 0) + (mod ? osk_q_faction_reaction(qs, a, b) : 0);
    r = r < 0 ? 0 : r > 3 ? 3 : r;
    u32 *k = osk_q_kv(qs, KV_REACTION, a, b, 1);
    if (k) *k = (u32)r + 1u;
    return done(c);
}
static int fa_set_reaction(OskScriptCall *c, void *u) { return fa_reaction_to(c, u, 0); }
static int fa_mod_reaction(OskScriptCall *c, void *u) { return fa_reaction_to(c, u, 1); }
static int fa_crime_group(OskScriptCall *c, void *u) { f32 v = 0.f; query(QS(u), OSK_QASK_CRIME_GROUP, self_of(QS(u), c), arg_of(QS(u), c, 0), 0, NULL, &v); return ret_b(c, v != 0.f); }
static int fa_assault_alarm(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_ASSAULT_ALARM, 0); }
/* -- forms, magic -- */
static int f_gold(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 f = self_of(qs, c), b = osk_q_is_objref(qs, f) ? osk_q_ref_base(qs, f) : f;
    OskRecItem it;
    return ret_i(c, osk_q_item_row(qs, b, &it, NULL) ? it.value : 0);
}
static int f_hostile(OskScriptCall *c, void *u) { /* 0x8f9bd0: it has hostile effects */
    OskQuestSys *qs = QS(u);
    u32 fx[16];
    OskRecMgef m;
    const u32 n = osk_q_magic_effects(qs, self_of(qs, c), fx, 16);
    for (u32 i = 0; i < n; i++) if (qs->cb.form_row(qs->cb.user, FCC4('M', 'G', 'E', 'F'), fx[i], &m, sizeof m) && (m.flags & OSK_MGEF_F_HOSTILE)) return ret_b(c, 1);
    return ret_b(c, 0);
}
static int m_skill(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    OskRecMgef m;
    const int ok = qs->cb.form_row && qs->cb.form_row(qs->cb.user, FCC4('M', 'G', 'E', 'F'), self_of(qs, c), &m, sizeof m);
    return ret_s(c, ok && m.skill >= 0 && m.skill < OSK_AV_NAMED_COUNT ? osk_av_names[m.skill] : "");
}
static int e_base(OskScriptCall *c, void *u) { (void)u; c->ret = osk_script_obj(c->self.v.u, 0); return OSK_SCRIPT_DONE; } /* an effect's scripts run on its MGEF */
static int i_learn_bits(OskQuestSys *qs, u32 ingr, u32 bits) { /* bits newly known */
    u32 *k = ingr ? osk_q_kv(qs, KV_INGR, ingr, 0, 1) : NULL;
    const u32 fresh = k ? bits & ~*k : 0;
    if (k) *k |= bits;
    for (u32 i = 0; i < 4; i++) if (fresh & (1u << i)) act(qs, OSK_QDO_LEARN_EFFECT, 0, ingr, i, NULL, 0, NULL);
    return (int)fresh;
}
static int i_learn(OskScriptCall *c, void *u) { const s32 i = ai(c, 0, 0); if (i >= 0 && i < 4) i_learn_bits(QS(u), self_of(QS(u), c), 1u << i); return done(c); }
static int i_learn_all(OskScriptCall *c, void *u) { i_learn_bits(QS(u), self_of(QS(u), c), 15u); return done(c); }
static int i_learn_next(OskScriptCall *c, void *u) { /* the index of the effect learned, -1 when all are known */
    const u32 f = self_of(QS(u), c), *k = osk_q_kv(QS(u), KV_INGR, f, 0, 0), known = k ? *k : 0;
    for (u32 i = 0; f && i < 4; i++) if (!(known & (1u << i))) { i_learn_bits(QS(u), f, 1u << i); return ret_i(c, (s32)i); }
    return ret_i(c, -1);
}
u32 osk_quest_ingredient_known(const OskQuestSys *qs, u32 ingr) { const u32 *k = osk_q_kv((OskQuestSys *)qs, KV_INGR, ingr, 0, 0); return k ? *k : 0; }
static int l_add(OskScriptCall *c, void *u) { /* LeveledItem (form, level, count); LeveledActor / LeveledSpell (form, level) */
    OskQuestSys *qs = QS(u);
    const u32 l = self_of(qs, c), f = arg_of(qs, c, 0);
    u32 *n = l && f ? osk_q_kv(qs, KV_LVLADD, l, 0, 1) : NULL;
    if (!n) return done(c);
    const u32 i = *n;
    *n = i + 1;
    const u32 v[3] = {f, (u32)ai(c, 1, 1), (u32)ai(c, 2, 1)};
    for (u32 k = 0; k < 3; k++) { u32 *s = osk_q_kv(qs, KV_LVLADD, l, 1 + 3 * i + k, 1); if (s) *s = v[k]; }
    return done(c);
}
static int l_revert(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 l = self_of(qs, c), *k = osk_q_kv(qs, KV_LVLADD, l, 0, 0), n = k ? *k : 0;
    for (u32 i = 0; i < 3 * n + 1 && n; i++) osk_q_kv_remove(qs, KV_LVLADD, l, i);
    return done(c);
}
/* A script casts: the game does what the spell does to bodies, and says whether it will tell the scripts of its hits. */
void osk_q_script_cast(OskQuestSys *qs, u32 src, u32 sp, u32 t, u32 who) {
    if (!src || !sp) return;
    if (!who) who = src;
    const OskQuestSpellRow *r = osk_q_spell_row(qs, sp);
    const f32 b = bits_f(who);
    osk_quest_spell_cast(qs, src, sp);
    if (!act(qs, OSK_QDO_REMOTE_CAST, src, sp, r && r->delivery == OSK_DELIVERY_SELF ? who : t, &b, 1, NULL)) osk_q_spell_lands(qs, who, sp, t);
}
static int sp_remote(OskScriptCall *c, void *u) { /* RemoteCast(source, blame, target) */
    osk_q_script_cast(QS(u), arg_of(QS(u), c, 0), self_of(QS(u), c), arg_of(QS(u), c, 2), arg_of(QS(u), c, 1));
    return done(c);
}
static int sc_cast(OskScriptCall *c, void *u) {
    osk_q_script_cast(QS(u), arg_of(QS(u), c, 0), self_of(QS(u), c), arg_of(QS(u), c, 1), 0);
    return done(c);
}
static int sp_load(OskScriptCall *c, void *u) { act(QS(u), OSK_QDO_PRELOAD_SPELL, 0, self_of(QS(u), c), 1, NULL, 0, NULL); return done(c); }
static int sp_unload(OskScriptCall *c, void *u) { act(QS(u), OSK_QDO_PRELOAD_SPELL, 0, self_of(QS(u), c), 0, NULL, 0, NULL); return done(c); }
static int w_fire(OskScriptCall *c, void *u) { act(QS(u), OSK_QDO_FIRE_WEAPON, arg_of(QS(u), c, 0), self_of(QS(u), c), arg_of(QS(u), c, 1), NULL, 0, NULL); return done(c); }
static int fx_shader(OskScriptCall *c, void *u, int play) {
    OskQuestSys *qs = QS(u);
    const u32 e = self_of(qs, c), ref = arg_of(qs, c, 0);
    if (!e || !ref) return done(c);
    const f32 s = play ? af(c, 1, -1.f) : 0.f;
    if (play) {
        u32 *k = osk_q_kv(qs, KV_SHADER, ref, e, 1);
        if (k) *k = f_bits(s < 0.f ? -1.f : qs->fx_clock + s);
        if (k && (k = osk_q_kv(qs, KV_SHADERAT, ref, e, 1)) != NULL) *k = f_bits(qs->fx_clock);
        qs->shader_next = 0.f;
    } else osk_q_kv_remove(qs, KV_SHADER, ref, e), osk_q_kv_remove(qs, KV_SHADERAT, ref, e);
    act(qs, OSK_QDO_SHADER, ref, e, (u32)play, &s, 1, NULL);
    return done(c);
}
static int fx_shader_play(OskScriptCall *c, void *u) { return fx_shader(c, u, 1); }
static int fx_shader_stop(OskScriptCall *c, void *u) { return fx_shader(c, u, 0); }
static int fx_particles(OskScriptCall *c, void *u, u32 on) { const f32 f = af(c, 0, 0.f); act(QS(u), OSK_QDO_SHADER_PARTICLES, 0, self_of(QS(u), c), on, &f, 1, NULL); return done(c); }
static int fx_particles_on(OskScriptCall *c, void *u) { return fx_particles(c, u, 1); }
static int fx_particles_off(OskScriptCall *c, void *u) { return fx_particles(c, u, 0); }
/* -- references -- */
void osk_quest_ref_set_scale(OskQuestSys *qs, u32 ref, f32 s) {
    if (!qs || !ref) return;
    s = s < 0.f ? 0.f : s > 10.f ? 10.f : s;
    osk_q_x_set(qs, ref, OSK_QX_SCALE, f_bits(s > 0.f ? s : 1e-6f));
    act(qs, OSK_QDO_SCALE, ref, 0, 0, &s, 1, NULL);
}
static int r_set_scale(OskScriptCall *c, void *u) {
    osk_quest_ref_set_scale(QS(u), self_of(QS(u), c), af(c, 0, 1.f));
    return done(c);
}
static int r_get_scale(OskScriptCall *c, void *u) { return ret_f(c, osk_quest_ref_scale(QS(u), self_of(QS(u), c))); }
static int r_fast_travel(OskScriptCall *c, void *u) {
    const int on = ab(c, 0, 1);
    osk_quest_set_actor_state(QS(u), self_of(QS(u), c), OSK_QAS_NO_FAST_TRAVEL, !on);
    if (QS(u)->cfg.hooks.map_marker) QS(u)->cfg.hooks.map_marker(QS(u)->cfg.hooks.user, self_of(QS(u), c), 2 + on);
    return plain(c, u, OSK_QDO_FAST_TRAVEL_ENABLE, (u32)on);
}
static int r_spline_node(OskScriptCall *c, void *u) { /* SplineTranslateToRefNode(target, node, bend, speed, turn speed) */
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c), t = arg_of(qs, c, 0);
    f32 p[3], rot[3];
    if (!ref || !t || !osk_q_ref_loc(qs, t, p, rot, NULL, NULL)) return done(c);
    return slide_to(c, qs, ref, p, rot, af(c, 2, 0.f), af(c, 3, 100.f), af(c, 4, 0.f));
}
static int r_interrupt(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_INTERRUPT_CAST, 0); }
static int r_deleted(OskScriptCall *c, void *u) { return ret_b(c, osk_q_ref_gone(QS(u), self_of(QS(u), c))); }
static int r_voice(OskScriptCall *c, void *u) { return ret_o(c, osk_quest_voice_type(QS(u), self_of(QS(u), c))); }
static int r_ragdoll_on(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_RAGDOLL, 1); }
static int r_ragdoll_off(OskScriptCall *c, void *u) { return plain(c, u, OSK_QDO_RAGDOLL, 0); }
static int synced(OskScriptCall *c, OskQuestSys *qs, const char *a, u32 other, const char *b) {
    char s[128];
    snprintf(s, sizeof s, "%s\n%s", a, b);
    const u32 ref = self_of(qs, c);
    if (!ref || !other) return 0;
    act(qs, OSK_QDO_SYNCED_ANIM, ref, other, 0, NULL, 0, s);
    osk_q_ai_anim_sent(qs, ref);
    osk_q_ai_anim_sent(qs, other);
    return 1;
}
static int r_synced(OskScriptCall *c, void *u) { return ret_b(c, synced(c, QS(u), str_of(c, 0), arg_of(QS(u), c, 1), str_of(c, 2))); }
static int r_synced_wait(OskScriptCall *c, void *u) { /* (anim, event, other ref, other anim, other event): until this one's event comes */
    if (!synced(c, QS(u), str_of(c, 0), arg_of(QS(u), c, 2), str_of(c, 3))) return ret_b(c, 0);
    return anim_wait_on(c, QS(u), self_of(QS(u), c), str_of(c, 1), 0.f);
}
static int r_marker_busy(OskScriptCall *c, void *u) { /* IsFurnitureMarkerInUse(marker, ignore reserved) */
    f32 v = 0.f;
    if (query(QS(u), OSK_QASK_MARKER_IN_USE, self_of(QS(u), c), (u32)ai(c, 0, 0), (u32)ab(c, 1, 0), NULL, &v)) return ret_b(c, v != 0.f);
    return ai(c, 0, 0) == 0 ? r_furniture_busy(c, u) : ret_b(c, 0);
}
static int r_activate_child(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 parent = self_of(qs, c), child = arg_of(qs, c, 0);
    const void *const tabs[2] = {qs->t.xapr, qs->t.dxap};
    for (u32 t = 0; t < 2 && child; t++) {
        const OskRecXapr *x = tabs[t] ? (const OskRecXapr *)osk_rec_find(tabs[t], parent) : NULL;
        const OskRecXaprChild *k = x ? (const OskRecXaprChild *)osk_rec_list(tabs[t], x->children, 3) : NULL;
        for (u32 i = 0; x && i < x->children.count; i++) if (k[i].ref == child) return ret_b(c, 1);
    }
    return ret_b(c, 0);
}
static int r_mass(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    OskRecItem it;
    f32 v = 0.f;
    if (!query(qs, OSK_QASK_MASS, self_of(qs, c), 0, 0, NULL, &v) && osk_q_item_row(qs, osk_q_ref_base(qs, self_of(qs, c)), &it, NULL)) v = it.weight;
    return ret_f(c, v);
}
static int r_key(OskScriptCall *c, void *u) { return ret_query_o(c, QS(u), OSK_QASK_KEY, self_of(QS(u), c), 0); }
static int r_can_travel(OskScriptCall *c, void *u) {
    f32 v = 0.f;
    if (!query(QS(u), OSK_QASK_CAN_FAST_TRAVEL, self_of(QS(u), c), 0, 0, NULL, &v)) v = osk_q_cond_value(QS(u), 491, self_of(QS(u), c), 0, 0) == 2.f;
    return ret_b(c, v != 0.f);
}
static int r_interaction(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c), t = arg_of(qs, c, 0);
    if (ref && t && !act(qs, OSK_QDO_INTERACTION_LOCATION, ref, t, 0, NULL, 0, NULL)) place_at(qs, ref, t);
    return done(c);
}
static int r_move_node(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c), t = arg_of(qs, c, 0);
    if (ref && t && !act(qs, OSK_QDO_MOVE_TO_NODE, ref, t, 0, NULL, 0, str_of(c, 1))) place_at(qs, ref, t);
    return done(c);
}
static int r_terrain(OskScriptCall *c, void *u) {
    char s[192];
    snprintf(s, sizeof s, "%s\n%s", str_of(c, 0), str_of(c, 1));
    act(QS(u), OSK_QDO_TERRAIN_EFFECT, self_of(QS(u), c), 0, 0, NULL, 0, s);
    return done(c);
}
static int r_has_node(OskScriptCall *c, void *u) {
    f32 v = 0.f;
    const u32 ref = self_of(QS(u), c);
    if (!ref || !str_of(c, 0)[0]) return ret_b(c, 0);
    /* not asked: a thing that is there has the nodes its scripts name */
    return ret_b(c, query(QS(u), OSK_QASK_HAS_NODE, ref, 0, 0, str_of(c, 0), &v) ? v != 0.f : osk_q_ref_loaded(QS(u), ref));
}
static int r_impact(OskScriptCall *c, void *u) { /* PlayImpactEffect(data set, node, pick direction xyz, length, apply rotation, local rotation) */
    const f32 f[4] = {af(c, 2, 0.f), af(c, 3, 0.f), af(c, 4, -1.f), af(c, 5, 512.f)};
    const u32 ref = self_of(QS(u), c), set = arg_of(QS(u), c, 0);
    if (!ref || !set || !osk_q_ref_loaded(QS(u), ref)) return ret_b(c, 0);
    if (!QS(u)->cb.action) return ret_b(c, 1);
    return ret_b(c, act(QS(u), OSK_QDO_IMPACT, ref, set, (ab(c, 6, 0) ? 1u : 0u) | (ab(c, 7, 0) ? 2u : 0u), f, 4, str_of(c, 1)));
}
static int r_impulse(OskScriptCall *c, void *u) { const f32 f[4] = {af(c, 0, 0.f), af(c, 1, 0.f), af(c, 2, 0.f), af(c, 3, 0.f)}; act(QS(u), OSK_QDO_HAVOK_IMPULSE, self_of(QS(u), c), 0, 0, f, 4, NULL); return done(c); }
static int r_knock(OskScriptCall *c, void *u) { const f32 f[2] = {af(c, 0, 0.f), af(c, 1, 0.f)}; osk_q_live_knock_area(QS(u), self_of(QS(u), c), f[0] > 0.f ? f[1] : 0.f); act(QS(u), OSK_QDO_KNOCK_AREA, self_of(QS(u), c), 0, 0, f, 2, NULL); return done(c); }
static int r_detection(OskScriptCall *c, void *u) { act(QS(u), OSK_QDO_DETECTION, self_of(QS(u), c), arg_of(QS(u), c, 0), (u32)ai(c, 1, 0), NULL, 0, NULL); return done(c); }
static int r_cause(OskScriptCall *c, void *u) {
    const u32 a = arg_of(QS(u), c, 0);
    osk_q_x_set(QS(u), self_of(QS(u), c), OSK_QX_CAUSE, a);
    return plain(c, u, OSK_QDO_ACTOR_CAUSE, a);
}
static int dep_anim(OskScriptCall *c, void *u, int add) {
    OskQuestSys *qs = QS(u);
    const u32 ref = self_of(qs, c), o = arg_of(qs, c, 0);
    if (!ref || !o) return ret_b(c, 0);
    const u32 *had = osk_q_kv(qs, KV_DEPANIM, ref, o, 0);
    const int was = had && *had;
    if (add) { u32 *k = osk_q_kv(qs, KV_DEPANIM, ref, o, 1); if (k) *k = 1; }
    else osk_q_kv_remove(qs, KV_DEPANIM, ref, o);
    act(qs, OSK_QDO_DEPENDENT_ANIM, ref, o, (u32)add, NULL, 0, NULL);
    return ret_b(c, add || was);
}
static int r_dep_add(OskScriptCall *c, void *u) { return dep_anim(c, u, 1); }
static int r_dep_remove(OskScriptCall *c, void *u) { return dep_anim(c, u, 0); }
static int r_encounter(OskScriptCall *c, void *u) { /* CalculateEncounterLevel(difficulty 0 easy .. 3 very hard, 4 none = the level itself) */
    OskQuestSys *qs = QS(u);
    f32 v = 0.f;
    const s32 d = ai(c, 0, 4);
    if (query(qs, OSK_QASK_ENCOUNTER_LEVEL, self_of(qs, c), (u32)d, 0, NULL, &v)) return ret_i(c, (s32)v);
    static const char *const gm[4] = {"fLeveledActorMultEasy", "fLeveledActorMultMedium", "fLeveledActorMultHard", "fLeveledActorMultVeryHard"};
    static const f32 def[4] = {0.33f, 0.67f, 1.f, 1.25f};
    const f32 l = (f32)osk_q_actor_level(qs, OSK_PLAYER_REF), m = d >= 0 && d < 4 ? osk_quest_game_setting_f(qs, gm[d], def[d]) : 1.f;
    return ret_i(c, l * m < 1.f ? 1 : (s32)(l * m));
}
/* -- the game -- */
static int g_flag(OskScriptCall *c, void *u, u32 bit, int on, int what, int arg) {
    OskQuestSys *qs = QS(u);
    const u32 f = osk_q_x(qs, 0, OSK_QX_GAMEFLAGS);
    osk_q_x_set(qs, 0, OSK_QX_GAMEFLAGS, on ? f | bit : f & ~bit);
    act(qs, what, 0, (u32)arg, 0, NULL, 0, NULL);
    return done(c);
}
static int g_travel_on(OskScriptCall *c, void *u) { const int on = ab(c, 0, 1); return g_flag(c, u, OSK_QG_NO_FAST_TRAVEL, !on, OSK_QDO_FAST_TRAVEL_ENABLE, on); }
static int g_report(OskScriptCall *c, void *u) { const int on = ab(c, 0, 1); return g_flag(c, u, OSK_QG_NO_REPORT, !on, OSK_QDO_REPORT_CRIME, on); }
static int g_beast(OskScriptCall *c, void *u) { const int on = ab(c, 0, 0); return g_flag(c, u, OSK_QG_BEAST, on, OSK_QDO_BEAST_FORM, on); }
static int g_landing(OskScriptCall *c, void *u) { const int on = ab(c, 0, 1); return g_flag(c, u, OSK_QG_NO_LANDING, !on, OSK_QDO_FLYING_MOUNT_LANDING, on); }
static int d_god(OskScriptCall *c, void *u) { const int on = ab(c, 0, 1); return g_flag(c, u, OSK_QG_GOD, on, OSK_QDO_GOD_MODE, on); }
static int g_travel_is(OskScriptCall *c, void *u) { return ret_b(c, !(osk_q_x(QS(u), 0, OSK_QX_GAMEFLAGS) & OSK_QG_NO_FAST_TRAVEL)); }
static int g_travel_controls(OskScriptCall *c, void *u) { return ret_b(c, !(osk_q_x(QS(u), 0, OSK_QX_GAMEFLAGS) & OSK_QG_NO_FAST_TRAVEL) && !(QS(u)->player_controls & OSK_QCTL_MENU)); }
static int g_look(OskScriptCall *c, void *u) { return g_controls(c, 3, QS(u)); }
static int g_cam(OskScriptCall *c, void *u) { return g_controls(c, 2, QS(u)); }
static int g_sneak(OskScriptCall *c, void *u) { return g_controls(c, 4, QS(u)); }
static int g_menu(OskScriptCall *c, void *u) { return g_controls(c, 5, QS(u)); }
static int g_activate(OskScriptCall *c, void *u) { return g_controls(c, 6, QS(u)); }
static int g_journal(OskScriptCall *c, void *u) { return g_controls(c, 7, QS(u)); }
static int g_do(OskScriptCall *c, void *u, int what, u32 a, const char *s) { act(QS(u), what, 0, a, 0, NULL, 0, s); return done(c); }
static int g_save(OskScriptCall *c, OskQuestSys *qs, int autosave) {
    if (!qs->cb.save_request || !qs->cb.save_request(qs->cb.user, autosave)) qs->save_request = autosave ? 2 : 1;
    return done(c);
}
static int g_request_save(OskScriptCall *c, void *u) { return g_save(c, QS(u), 0); }
static int g_request_auto(OskScriptCall *c, void *u) { return g_save(c, QS(u), 1); }
static int g_achievement(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_ACHIEVEMENT, (u32)ai(c, 0, 0), NULL); }
static int g_chargen_on(OskScriptCall *c, void *u) {
    osk_q_x_set(QS(u), 0, OSK_QX_CHARGEN, osk_q_x(QS(u), 0, OSK_QX_CHARGEN) | 8u); /* 8: its data is wanted */
    return g_do(c, u, OSK_QDO_CHARGEN_PRECACHE, 1, NULL);
}
static int g_chargen_off(OskScriptCall *c, void *u) {
    osk_q_x_set(QS(u), 0, OSK_QX_CHARGEN, osk_q_x(QS(u), 0, OSK_QX_CHARGEN) & ~8u);
    return g_do(c, u, OSK_QDO_CHARGEN_PRECACHE, 0, NULL);
}
static int g_in_chargen(OskScriptCall *c, void *u) { /* SetInChargen(disable saving, disable waiting, show the message) */
    const u32 b = (ab(c, 0, 0) ? 1u : 0u) | (ab(c, 1, 0) ? 2u : 0u) | (ab(c, 2, 0) ? 4u : 0u);
    osk_q_x_set(QS(u), 0, OSK_QX_CHARGEN, (osk_q_x(QS(u), 0, OSK_QX_CHARGEN) & 8u) | b);
    return g_do(c, u, OSK_QDO_IN_CHARGEN, b, NULL);
}
static int g_perk_points(OskScriptCall *c, void *u) {
    const s32 n = ai(c, 0, 0);
    if (!act(QS(u), OSK_QDO_PERK_POINTS, 0, (u32)n, 0, NULL, 0, NULL)) osk_q_x_set(QS(u), 0, OSK_QX_PERK_POINTS, osk_q_x(QS(u), 0, OSK_QX_PERK_POINTS) + (u32)n);
    return done(c);
}
static int g_last_horse(OskScriptCall *c, void *u) { return ret_o(c, osk_q_x(QS(u), 0, OSK_QX_LAST_HORSE)); }
static int g_set_last_horse(OskScriptCall *c, void *u) { const u32 h = arg_of(QS(u), c, 0); osk_q_x_set(QS(u), 0, OSK_QX_LAST_HORSE, h); return g_do(c, u, OSK_QDO_LAST_HORSE, h, NULL); }
int osk_quest_ref_has_keyword(OskQuestSys *qs, u32 ref, u32 keyword) { return qs && osk_q_form_has_keyword(qs, ref, keyword); }
int osk_quest_is_person(OskQuestSys *qs, u32 actor) { return qs && osk_q_form_has_keyword(qs, actor, 0x00013794u); }
u32 osk_quest_last_horse(const OskQuestSys *qs) { return qs ? osk_q_x(qs, 0, OSK_QX_LAST_HORSE) : 0; }
void osk_quest_ref_hang(OskQuestSys *qs, u32 ref, u32 on) { if (qs && ref) osk_q_x_set(qs, ref, OSK_QX_HUNG, on); }
u32 osk_quest_ref_hung(const OskQuestSys *qs, u32 ref) { return qs && ref ? osk_q_x(qs, ref, OSK_QX_HUNG) : 0; }
void osk_quest_ref_put(OskQuestSys *qs, u32 ref, const f32 pos[3], const f32 rot[3], u32 world, u32 cell) { if (qs) place(qs, ref, pos, rot, world, cell); }
void osk_quest_ref_place(OskQuestSys *qs, u32 ref, const f32 pos[3], f32 heading, u32 world, u32 cell) {
    const f32 rot[3] = {0.f, 0.f, heading};
    if (qs) place(qs, ref, pos, rot, world, cell);
}
int osk_quest_to_horse_marker(OskQuestSys *qs, u32 horse, u32 location) {
    const u32 *at = qs && horse && location && qs->t.horse_marker ? osk_rec_fsub(qs->t.horse_marker, location, OSK_FOURCC('N', 'A', 'M', '0'), OSK_FSUB_NO_SCOPE, 0) : NULL;
    return at && place_at(qs, horse, *at);
}
void osk_quest_set_last_horse(OskQuestSys *qs, u32 horse) { if (qs && osk_q_x(qs, 0, OSK_QX_LAST_HORSE) != horse) osk_q_x_set(qs, 0, OSK_QX_LAST_HORSE, horse); }
void osk_quest_horse_ridden(OskQuestSys *qs, u32 horse) { if (qs && horse) osk_q_x_set(qs, horse, OSK_QX_RIDDEN, 1u); }
u32 osk_quest_horses_astray(const OskQuestSys *qs, u32 *out, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_XSTATE); qs && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_XSTATE))
        if (qs->kv[i].kind == KV_XSTATE && qs->kv[i].b == OSK_QX_RIDDEN && qs->kv[i].a != osk_quest_last_horse(qs) && !osk_quest_ref_dead(qs, qs->kv[i].a)) out[n++] = qs->kv[i].a;
    return n;
}
int osk_quest_horse_goes_home(OskQuestSys *qs, u32 horse, const f32 player[3], u32 world, f32 near) {
    const OskRecRefLoc *l = qs ? osk_q_refl(qs, horse) : NULL;
    if (!l || (player && !l->cell && l->world == world && hypotf(l->pos[0] - player[0], l->pos[1] - player[1]) < near)) return 0;
    place(qs, horse, l->pos, l->rot, l->world, l->cell);
    osk_q_x_set(qs, horse, OSK_QX_RIDDEN, 0);
    return 1;
}
static int g_camera_target(OskScriptCall *c, void *u) { const u32 t = arg_of(QS(u), c, 0); osk_q_x_set(QS(u), 0, OSK_QX_CAMERA_TARGET, t); return g_do(c, u, OSK_QDO_CAMERA_TARGET, t, NULL); }
static int g_grabbed(OskScriptCall *c, void *u) { return ret_query_o(c, QS(u), OSK_QASK_GRABBED_REF, 0, 0); }
static int g_crosshair(OskScriptCall *c, void *u) { return ret_query_o(c, QS(u), OSK_QASK_CROSSHAIR_REF, 0, 0); }
static int g_gmst_f(OskScriptCall *c, void *u) { return ret_f(c, osk_quest_game_setting_f(QS(u), str_of(c, 0), 0.f)); }
static int g_gmst_i(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    f32 f = 0.f;
    s32 i = 0;
    const char *s = NULL;
    if (qs->cb.game_setting) qs->cb.game_setting(qs->cb.user, str_of(c, 0), &f, &i, &s);
    return ret_i(c, i);
}
static int g_gmst_s(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    f32 f = 0.f;
    s32 i = 0;
    const char *s = NULL;
    if (qs->cb.game_setting) qs->cb.game_setting(qs->cb.user, str_of(c, 0), &f, &i, &s);
    return ret_s(c, s ? s : "");
}
static int g_real_hours(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_REAL_HOURS, 0, 0, 0.f); }
static int g_sun_x(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_SUN_X, 0, 0, 0.f); }
static int g_sun_y(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_SUN_Y, 0, 0, 0.f); }
static int g_sun_z(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_SUN_Z, 0, 0, 0.f); }
static int g_sun_gaze(OskScriptCall *c, void *u) { f32 v = 0.f; query(QS(u), OSK_QASK_SUN_GAZING, OSK_PLAYER_REF, 0, 0, NULL, &v); return ret_b(c, v != 0.f); }
static int g_sun_imod(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_SUN_GAZE, arg_of(QS(u), c, 0), NULL); }
static int g_werewolf(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_WEREWOLF, 0, NULL); }
static int g_serve(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_SERVE_TIME, 0, NULL); }
static int g_clear_temp(OskScriptCall *c, void *u) {
    OskQuestSys *qs = QS(u);
    for (u32 i = 0; i < OSK_Q_FX_RECENT; i++)
        if (qs->fx_recent[i].target == OSK_PLAYER_REF && qs->fx_recent[i].until >= qs->fx_clock) qs->fx_recent[i].until = qs->fx_clock - 1.f;
    return g_do(c, u, OSK_QDO_CLEAR_TEMP_EFFECTS, 0, NULL);
}
static int g_limited_race(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_LIMITED_RACE_MENU, 0, NULL); }
static int g_clear_prison(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_CLEAR_PRISON, 0, NULL); }
static int g_joint(OskScriptCall *c, void *u, u32 add) { /* (ref, node, other, other node[, offsets]) */
    OskQuestSys *qs = QS(u);
    char s[128];
    f32 f[6];
    for (u32 i = 0; i < 6; i++) f[i] = add ? af(c, 4 + i, 0.f) : 0.f;
    snprintf(s, sizeof s, "%s\n%s", str_of(c, 1), str_of(c, 3));
    const u32 a = arg_of(qs, c, 0), b = arg_of(qs, c, 2);
    return ret_b(c, a && b && act(qs, OSK_QDO_HAVOK_JOINT, a, b, add, f, 6, s));
}
static int g_joint_add(OskScriptCall *c, void *u) { return g_joint(c, u, 1); }
static int g_joint_remove(OskScriptCall *c, void *u) { return g_joint(c, u, 0); }
static int g_blood(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_SCREEN_BLOOD, (u32)ai(c, 0, 0), NULL); }
static int g_model(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_REQUEST_MODEL, 0, str_of(c, 0)); }
static int g_favor_cost(OskScriptCall *c, void *u) { /* 0x599120: the cost, from all of it down to half as the Speech skill grows */
    const f32 mn = osk_quest_game_setting_f(QS(u), "fSpeechcraftFavorMin", 0.5f), mx = osk_quest_game_setting_f(QS(u), "fSpeechcraftFavorMax", 1.f);
    return ret_i(c, (s32)((mx + (mn - mx) * av_of(QS(u), OSK_PLAYER_REF, AV_SPEECH, 15.f) / 100.f) * (f32)ai(c, 0, 0)));
}
static int g_bink(OskScriptCall *c, void *u) { /* PlayBink(file, interruptible, mute audio, mute music, letterbox) */
    const u32 b = (ab(c, 1, 0) ? 1u : 0u) | (ab(c, 2, 1) ? 2u : 0u) | (ab(c, 3, 1) ? 4u : 0u) | (ab(c, 4, 1) ? 8u : 0u);
    return g_do(c, u, OSK_QDO_BINK, b, str_of(c, 0));
}
static int g_main_menu(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_MAIN_MENU, 0, NULL); }
/* -- debug, utility -- */
static int d_quit(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_QUIT, 0, NULL); }
static int d_ai(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_TOGGLE_AI, 0, NULL); }
static int d_collisions(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_TOGGLE_COLLISIONS, 0, NULL); }
static int d_menus(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_TOGGLE_MENUS, 0, NULL); }
static int d_foot_ik(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_FOOT_IK, (u32)ab(c, 0, 1), NULL); }
static int d_center(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_CENTER_ON_CELL, 0, str_of(c, 0)); }
static int d_center_wait(OskScriptCall *c, void *u) { act(QS(u), OSK_QDO_CENTER_ON_CELL, 0, 1, 0, NULL, 0, str_of(c, 0)); return ret_f(c, 0.f); } /* seconds it took */
static int d_shot(OskScriptCall *c, void *u) { return g_do(c, u, OSK_QDO_SCREENSHOT, 0, str_of(c, 0)); }
static int d_platform(OskScriptCall *c, void *u) { (void)u; return ret_s(c, "Win32"); } /* 0xc2bc20: what scripts written for it compare with */
static int d_version(OskScriptCall *c, void *u) { (void)u; return ret_s(c, "1.9.32.0"); }
static int d_config(OskScriptCall *c, void *u) { (void)u; return ret_s(c, "Release"); }
static int d_trace_user(OskScriptCall *c, void *u) { (void)u; OSK_LOGD("papyrus user log %s: %s", str_of(c, 0), str_of(c, 1)); return ret_b(c, 1); }
static int d_trace_stack(OskScriptCall *c, void *u) { (void)u; OSK_LOGD("papyrus stack %u: %s", (unsigned)c->stack, str_of(c, 0)); return done(c); }
static int d_where(OskScriptCall *c, void *u) {
    const u32 ref = c->argc ? arg_of(QS(u), c, 0) : OSK_PLAYER_REF;
    f32 p[3] = {0.f, 0.f, 0.f};
    osk_q_ref_loc(QS(u), ref, p, NULL, NULL, NULL);
    OSK_LOGI("papyrus: %08x at %.1f %.1f %.1f", (unsigned)ref, (double)p[0], (double)p[1], (double)p[2]);
    return done(c);
}
static int u_ini(OskScriptCall *c, void *u, u32 kind) {
    const f32 f = kind == OSK_QINI_FLOAT ? af(c, 1, 0.f) : (f32)ai(c, 1, 0);
    act(QS(u), OSK_QDO_INI, 0, kind, (u32)ai(c, 1, 0), &f, 1, str_of(c, 0));
    return done(c);
}
static int u_ini_f(OskScriptCall *c, void *u) { return u_ini(c, u, OSK_QINI_FLOAT); }
static int u_ini_b(OskScriptCall *c, void *u) { return u_ini(c, u, OSK_QINI_BOOL); }
static int u_ini_i(OskScriptCall *c, void *u) { return u_ini(c, u, OSK_QINI_INT); }
static int u_ini_s(OskScriptCall *c, void *u) {
    char s[160];
    snprintf(s, sizeof s, "%s\n%s", str_of(c, 0), str_of(c, 1));
    act(QS(u), OSK_QDO_INI, 0, OSK_QINI_STRING, 0, NULL, 0, s);
    return done(c);
}
static int u_fps_avg(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_FRAME_RATE, 0, 0, 0.f); }
static int u_fps_min(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_FRAME_RATE, 0, 1, 0.f); }
static int u_fps_max(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_FRAME_RATE, 0, 2, 0.f); }
static int ret_zero_i(OskScriptCall *c, void *u) { (void)u; return ret_i(c, 0); }
static int ret_zero_b(OskScriptCall *c, void *u) { (void)u; return ret_b(c, 0); }
static int ret_empty(OskScriptCall *c, void *u) { (void)u; return ret_s(c, ""); }
static int u_time_string(OskScriptCall *c, void *u) { /* 0x918db0: "%02u/%02hu/%04hu %02u:%02u"; game time 0 = 17 Last Seed 201, 0:00 */
    (void)u;
    static const u8 mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const f32 t = af(c, 0, 0.f);
    const f32 days = floorf(t > 0.f ? t : 0.f), frac = (t > 0.f ? t : 0.f) - days;
    u32 d = 16u + (u32)days, m = 7u, y = 201u;
    while (d >= mdays[m]) { d -= mdays[m]; if (++m == 12u) m = 0, y++; }
    const f32 h = frac * 24.f;
    char s[48];
    snprintf(s, sizeof s, "%02u/%02u/%04u %02u:%02u", (unsigned)(m + 1), (unsigned)(d + 1), (unsigned)y, (unsigned)h, (unsigned)((h - floorf(h)) * 60.f));
    return ret_s(c, s);
}
static int p_template(OskScriptCall *c, void *u) {
    const u32 f = self_of(QS(u), c);
    const OskRecPkai *p = QS(u)->t.pkai ? (const OskRecPkai *)osk_rec_find(QS(u)->t.pkai, f) : NULL;
    return ret_o(c, p && p->root_template != f ? p->root_template : 0);
}
/* -- sound, weather -- */
static int sn_cat(OskScriptCall *c, void *u, u32 op, f32 v) { act(QS(u), OSK_QDO_SOUND_CATEGORY, self_of(QS(u), c), op, 0, &v, 1, NULL); return done(c); }
static int sn_pause(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_PAUSE, 0.f); }
static int sn_unpause(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_UNPAUSE, 0.f); }
static int sn_mute(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_MUTE, 0.f); }
static int sn_unmute(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_UNMUTE, 0.f); }
static int sn_volume(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_VOLUME, af(c, 0, 1.f)); }
static int sn_freq(OskScriptCall *c, void *u) { return sn_cat(c, u, OSK_QSND_FREQUENCY, af(c, 0, 1.f)); }
static int s_volume(OskScriptCall *c, void *u) { const f32 v = af(c, 1, 1.f); act(QS(u), OSK_QDO_SOUND_VOLUME, 0, (u32)ai(c, 0, 0), 0, &v, 1, NULL); return done(c); }
static int w_class(OskScriptCall *c, void *u) { /* 0 pleasant, 1 cloudy, 2 rainy, 3 snow, -1 none */
    const u32 w = c->self.type == OSK_SCR_T_OBJECT ? c->self.v.u : 0;
    return ret_i(c, w && QS(u)->cb.weather_class ? QS(u)->cb.weather_class(QS(u)->cb.user, w) : -1);
}
static int w_now(OskScriptCall *c, void *u) {
    f32 v = 0.f;
    return query(QS(u), OSK_QASK_WEATHER, 0, 0, 0, NULL, &v) ? ret_o(c, f_bits(v)) : w_current(c, u);
}
static int w_out(OskScriptCall *c, void *u) { return ret_query_o(c, QS(u), OSK_QASK_WEATHER_OUT, 0, 0); }
static int w_transition(OskScriptCall *c, void *u) { return ret_query_f(c, QS(u), OSK_QASK_WEATHER_TRANSITION, 0, 0, 1.f); }
static int w_sky(OskScriptCall *c, void *u) { /* 0 no sky (SM_NONE), 1 interior, 2 skydome only, 3 full sky */
    f32 v = 0.f;
    if (!query(QS(u), OSK_QASK_SKY_MODE, 0, 0, 0, NULL, &v)) v = QS(u)->player_cell ? 1.f : 3.f;
    return ret_i(c, (s32)v);
}
static int w_find(OskScriptCall *c, void *u) { return ret_o(c, QS(u)->cb.find_weather ? QS(u)->cb.find_weather(QS(u)->cb.user, ai(c, 0, 0)) : 0); }

/* Natives that are a condition function: one answer for both (osk_q_cond_value). ret: b, i, f; arg: 0 none, 1 the first argument is
 * the first parameter, 2 the receiver is (factions, forms) and there is no subject. */
static const struct { const char *cls, *fn; u16 func; char ret; u8 arg; } kCondNatives[] = {
    {"Actor", "IsPlayersLastRiddenHorse", OSK_CF_IS_PLAYERS_LAST_RIDDEN_MOUNT, 'b', 0}, {"Actor", "IsArrested", OSK_CF_GET_ARRESTED_STATE, 'b', 0},
    {"Actor", "GetSleepState", OSK_CF_GET_SLEEPING, 'i', 0}, {"Actor", "HasFamilyRelationship", 259, 'b', 1}, {"Actor", "IsAlarmed", OSK_CF_GET_ALARMED, 'b', 0},
    {"Actor", "HasParentRelationship", 261, 'b', 1}, {"Actor", "IsSprinting", 568, 'b', 0}, {"Actor", "IsBeingRidden", 714, 'b', 0},
    {"Actor", "WillIntimidateSucceed", OSK_CF_GET_INTIMIDATE_SUCCESS, 'b', 0}, {"Actor", "IsRunning", 287, 'b', 0}, {"Actor", "IsChild", OSK_CF_IS_CHILD, 'b', 0},
    {"Actor", "IsArrestingTarget", OSK_CF_GET_ARRESTING_ACTOR, 'b', 0}, {"Actor", "IsWeaponDrawn", OSK_CF_IS_WEAPON_OUT, 'b', 0},
    {"Actor", "GetNoBleedoutRecovery", 694, 'b', 0}, {"Actor", "GetHighestRelationshipRank", 615, 'i', 0}, {"Actor", "GetLowestRelationshipRank", 616, 'i', 0},
    {"Actor", "IsUnconscious", 242, 'b', 0}, {"Actor", "WornHasKeyword", 682, 'b', 1}, {"Actor", "IsTrespassing", OSK_CF_IS_TRESPASSING, 'b', 0},
    {"Actor", "GetLightLevel", 711, 'f', 0}, {"Actor", "IsOnMount", OSK_CF_IS_RIDING_MOUNT, 'b', 0}, {"Actor", "CanFlyHere", 731, 'b', 0},
    {"Actor", "IsAlerted", 91, 'b', 0}, {"Actor", "IsDoingFavor", OSK_CF_IS_IN_FAVOR_STATE, 'b', 0}, {"Actor", "IsFlying", OSK_CF_GET_IS_FLYING, 'b', 0},
    {"Actor", "IsCommandedActor", OSK_CF_IS_COMMANDED_ACTOR, 'b', 0}, {"Actor", "IsAllowedToFly", OSK_CF_IS_ALLOWED_TO_FLY, 'b', 0},
    {"ObjectReference", "HasRefType", OSK_CF_HAS_REF_TYPE, 'b', 1}, {"Location", "HasRefType", OSK_CF_LOCATION_HAS_REF_TYPE, 'b', 1},
    {"ObjectReference", "IsMapMarkerVisible", 491, 'b', 0}, {"ObjectReference", "HasEffectKeyword", OSK_CF_HAS_MAGIC_EFFECT_KEYWORD, 'b', 1},
    {"ObjectReference", "IsLockBroken", 519, 'b', 0}, {"ObjectReference", "GetItemHealthPercent", 723, 'f', 0}, {"ObjectReference", "IsIgnoringFriendlyHits", 338, 'b', 0},
    {"Faction", "IsPlayerExpelled", 193, 'b', 2}, {"Faction", "GetInfamy", 533, 'i', 2}, {"Faction", "GetInfamyViolent", 534, 'i', 2},
    {"Faction", "GetInfamyNonViolent", 535, 'i', 2}, {"Faction", "GetStolenItemValueNoCrime", 366, 'i', 2}, {"Faction", "GetStolenItemValueCrime", 373, 'i', 2},
    {"Faction", "CanPayCrimeGold", OSK_CF_CAN_PAY_CRIME_GOLD, 'b', 2}, {"Form", "PlayerKnows", 493, 'b', 2},
};
OSK_STATIC_ASSERT(OSK_ARRAY_COUNT(kCondNatives) <= OSK_Q_COND_NATIVES, "cond_native");
static int cond_native(OskScriptCall *c, void *u) {
    const OskQCondNative *n = (const OskQCondNative *)u;
    OskQuestSys *qs = n->qs;
    const u32 self = self_of(qs, c), how = kCondNatives[n->row].arg;
    const char ret = kCondNatives[n->row].ret;
    const f32 v = osk_q_cond_value(qs, kCondNatives[n->row].func, how == 2 ? 0 : self, how == 2 ? self : how == 1 ? arg_of(qs, c, 0) : 0, 0);
    return ret == 'b' ? ret_b(c, v != 0.f) : ret == 'i' ? ret_i(c, (s32)v) : ret_f(c, v);
}

static const struct { const char *cls, *fn; OskScriptNativeFn f; } kVanilla[] = {
    /* stateful or handed to the game where they used to do nothing */
    {"EffectShader", "Play", fx_shader_play}, {"EffectShader", "Stop", fx_shader_stop}, {"Actor", "SetAllowFlying", a_allow_flying},
    {"Actor", "SetAllowFlyingEx", a_allow_flying}, {"ObjectReference", "SetDestroyed", r_set_destroyed}, {"Game", "RequestAutoSave", g_request_auto},
    {"Game", "RequestSave", g_request_save}, {"Game", "PrecacheCharGen", g_chargen_on}, {"Game", "PrecacheCharGenClear", g_chargen_off},
    {"Game", "SetInChargen", g_in_chargen}, {"Game", "AddAchievement", g_achievement},
    {"ObjectReference", "AddDependentAnimatedObjectReference", r_dep_add}, {"ObjectReference", "RemoveDependentAnimatedObjectReference", r_dep_remove},
    {"ObjectReference", "HasNode", r_has_node}, {"ObjectReference", "PlayImpactEffect", r_impact}, {"Actor", "PathToReference", a_path_to},
    {"Weather", "GetClassification", w_class}, {"Weather", "GetCurrentWeather", w_now}, {"Actor", "GetEquippedItemType", a_eq_type},
    {"Actor", "HasMagicEffect", a_mgef}, {"Actor", "HasMagicEffectWithKeyword", a_mgef_kw}, {"Actor", "PlaySubGraphAnimation", a_sub_anim},
    {"Actor", "SetAlpha", a_alpha}, {"ObjectReference", "CreateDetectionEvent", r_detection}, {"Actor", "SetAlert", a_set_alert},
    {"ObjectReference", "SetNoFavorAllowed", r_no_favor}, {"Actor", "SetDoingFavor", a_doing_favor}, {"ObjectReference", "ApplyHavokImpulse", r_impulse},
    {"Game", "EnableFastTravel", g_travel_on}, {"ObjectReference", "KnockAreaEffect", r_knock}, {"Cell", "Reset", c_reset},
    {"Actor", "SetCriticalStage", a_critical}, {"Actor", "SetNotShowOnStealthMeter", a_not_on_meter}, {"Actor", "SetVoiceRecoveryTime", a_voice_set},
    {"Actor", "AttachAshPile", a_ash_pile}, {"Actor", "SetPlayerResistingArrest", a_resisting}, {"Actor", "SetNoBleedoutRecovery", a_no_bleed_recovery},
    {"ObjectReference", "SendStealAlarm", r_steal_alarm}, {"Actor", "SendAssaultAlarm", a_assault_alarm}, {"Actor", "AllowPCDialogue", a_pc_dialogue},
    {"Actor", "AllowBleedoutDialogue", a_bleed_dialogue}, {"Actor", "SetAttackActorOnSight", a_attack_on_sight},
    {"ShaderParticleGeometry", "Apply", fx_particles_on}, {"ShaderParticleGeometry", "Remove", fx_particles_off},
    {"Actor", "DispelAllSpells", a_dispel_all}, {"Actor", "DispelSpell", a_dispel_spell}, {"ObjectReference", "SetActorCause", r_cause},
    {"Game", "SetPlayerReportCrime", g_report}, {"Sound", "SetInstanceVolume", s_volume}, {"ObjectReference", "MoveToNode", r_move_node},
    {"ObjectReference", "GetScale", r_get_scale}, {"ObjectReference", "CalculateEncounterLevel", r_encounter},
    {"Actor", "IsBribed", a_bribed}, {"Actor", "IsIntimidated", a_intimidated}, {"Actor", "SetBribed", a_set_bribed}, {"Actor", "SetIntimidated", a_set_intimidated},
    {"Actor", "GetRelationshipRank", a_rel_get}, {"Actor", "SetRelationshipRank", a_rel_set},
    /* Actor */
    {"Actor", "ClearExpressionOverride", a_expression_clear}, {"Actor", "SetExpressionOverride", a_expression}, {"Actor", "GetEquippedShield", a_shield},
    {"Actor", "KillSilent", a_kill_silent}, {"Actor", "GetGoldAmount", a_gold}, {"Actor", "ClearArrested", a_clear_arrested},
    {"Actor", "ForceMovementDirection", a_fm_dir}, {"Actor", "ForceMovementDirectionRamp", a_fm_dir_r}, {"Actor", "ForceMovementSpeed", a_fm_speed},
    {"Actor", "ForceMovementSpeedRamp", a_fm_speed_r}, {"Actor", "ForceMovementRotationSpeed", a_fm_rot},
    {"Actor", "ForceMovementRotationSpeedRamp", a_fm_rot_r}, {"Actor", "ForceTargetAngle", a_fm_tangle}, {"Actor", "ForceTargetDirection", a_fm_tdir},
    {"Actor", "ForceTargetSpeed", a_fm_tspeed}, {"Actor", "ClearForcedMovement", a_fm_clear}, {"Actor", "PlayIdleWithTarget", a_idle_target},
    {"Actor", "SetForcedLandingMarker", a_set_marker}, {"Actor", "GetForcedLandingMarker", a_get_marker}, {"Actor", "Dismount", a_dismount},
    {"Actor", "SetPlayerControls", a_set_controls}, {"Actor", "GetPlayerControls", a_get_controls}, {"Actor", "SetUnconscious", a_unconscious},
    {"Actor", "KeepOffsetFromActor", a_keep_offset}, {"Actor", "ClearKeepOffsetFromActor", a_clear_offset}, {"Actor", "GetVoiceRecoveryTime", a_voice_get},
    {"Actor", "GetFactionReaction", a_faction_relation}, {"Actor", "StartDeferredKill", a_defer_kill}, {"Actor", "EndDeferredKill", a_end_defer_kill},
    {"Actor", "UnequipAll", a_unequip_all}, {"Actor", "UnequipItemSlot", a_unequip_slot}, {"Actor", "UnequipShout", a_unequip_shout},
    {"Actor", "TrapSoul", a_trap_soul}, {"Actor", "StartSneaking", a_start_sneak}, {"Actor", "SendTrespassAlarm", a_trespass_alarm},
    {"Actor", "UnLockOwnedDoorsInCell", a_unlock_doors}, {"Actor", "DrawWeapon", a_draw}, {"Actor", "StartVampireFeed", a_feed}, {"Actor", "StartCannibal", a_cannibal},
    {"Actor", "SetEyeTexture", a_eyes}, {"Actor", "ShowGiftMenu", a_gift_menu}, {"Actor", "SetSubGraphFloatVariable", a_graph_var},
    {"Actor", "DoCombatSpellApply", a_combat_spell}, {"Actor", "ClearExtraArrows", a_clear_arrows}, {"Actor", "GetKiller", a_killer},
    {"Actor", "HasAssociation", a_association}, {"Actor", "IsInKillMove", a_kill_move}, {"Actor", "SetDontMove", a_dont_move},
    {"ActorBase", "SetOutfit", ab_outfit}, {"ActorBase", "IsEssential", ab_essential}, {"ActorBase", "IsInvulnerable", ab_invulnerable},
    {"ActorBase", "IsProtected", ab_protected}, {"ActorBase", "GetGiftFilter", ab_gift_filter}, {"ActorBase", "GetClass", ab_class},
    /* ActiveMagicEffect: the receivers Form has */
    {"ActiveMagicEffect", "GetBaseObject", e_base}, {"ActiveMagicEffect", "RegisterForLOS", n_los}, {"ActiveMagicEffect", "UnregisterForLOS", n_los_end},
    {"ActiveMagicEffect", "RegisterForSingleLOSGain", n_los_gain}, {"ActiveMagicEffect", "RegisterForSingleLOSLost", n_los_lost},
    /* the script profiler: a release build of the game has none either */
    {"ActiveMagicEffect", "StartObjectProfiling", nothing}, {"ActiveMagicEffect", "StopObjectProfiling", nothing}, {"Alias", "StartObjectProfiling", nothing},
    {"Alias", "StopObjectProfiling", nothing}, {"Form", "StartObjectProfiling", nothing}, {"Form", "StopObjectProfiling", nothing},
    {"Debug", "StartStackProfiling", nothing}, {"Debug", "StopStackProfiling", nothing}, {"Debug", "StartScriptProfiling", nothing}, {"Debug", "StopScriptProfiling", nothing},
    /* Cell, Faction, Form, magic */
    {"Cell", "GetActorOwner", r_actor_owner}, {"Cell", "GetFactionOwner", r_faction_owner}, {"Cell", "SetFogPower", c_fog_power},
    {"Cell", "SetFogColor", c_fog_color}, {"Cell", "SetFogPlanes", c_fog_planes},
    {"Faction", "SendAssaultAlarm", fa_assault_alarm}, {"Faction", "SetReaction", fa_set_reaction}, {"Faction", "ModReaction", fa_mod_reaction},
    {"Faction", "SetPlayerExpelled", fa_expel}, {"Faction", "IsFactionInCrimeGroup", fa_crime_group},
    {"Form", "GetGoldValue", f_gold}, {"Enchantment", "IsHostile", f_hostile}, {"Ingredient", "IsHostile", f_hostile}, {"Potion", "IsHostile", f_hostile},
    {"Spell", "IsHostile", f_hostile}, {"MagicEffect", "GetAssociatedSkill", m_skill}, {"Ingredient", "LearnEffect", i_learn},
    {"Ingredient", "LearnNextEffect", i_learn_next}, {"Ingredient", "LearnAllEffects", i_learn_all}, {"LeveledItem", "AddForm", l_add},
    {"LeveledItem", "Revert", l_revert}, {"LeveledActor", "AddForm", l_add}, {"LeveledActor", "Revert", l_revert}, {"LeveledSpell", "AddForm", l_add},
    {"LeveledSpell", "Revert", l_revert}, {"Spell", "RemoteCast", sp_remote}, {"Spell", "Preload", sp_load}, {"Spell", "Unload", sp_unload},
    {"Scroll", "Cast", sc_cast}, {"Weapon", "Fire", w_fire}, {"Package", "GetTemplate", p_template}, {"Topic", "Add", nothing /* topics known to the player: not a thing of this game's data */},
    /* ObjectReference */
    {"ObjectReference", "EnableFastTravel", r_fast_travel}, {"ObjectReference", "SplineTranslateToRefNode", r_spline_node},
    {"ObjectReference", "InterruptCast", r_interrupt}, {"ObjectReference", "IsDeleted", r_deleted}, {"ObjectReference", "SetScale", r_set_scale},
    {"ObjectReference", "GetVoiceType", r_voice}, {"ObjectReference", "ForceAddRagdollToWorld", r_ragdoll_on},
    {"ObjectReference", "ForceRemoveRagdollFromWorld", r_ragdoll_off}, {"ObjectReference", "PlaySyncedAnimationSS", r_synced},
    {"ObjectReference", "PlaySyncedAnimationAndWaitSS", r_synced_wait}, {"ObjectReference", "IsFurnitureMarkerInUse", r_marker_busy},
    {"ObjectReference", "CanFastTravelToMarker", r_can_travel}, {"ObjectReference", "IsActivateChild", r_activate_child}, {"ObjectReference", "GetMass", r_mass},
    {"ObjectReference", "GetKey", r_key}, {"ObjectReference", "MoveToInteractionLocation", r_interaction}, {"ObjectReference", "PlayTerrainEffect", r_terrain},
    /* Game */
    {"Game", "GetSunPositionX", g_sun_x}, {"Game", "GetSunPositionY", g_sun_y}, {"Game", "GetSunPositionZ", g_sun_z}, {"Game", "IsPlayerSungazing", g_sun_gaze},
    {"Game", "SetSunGazeImageSpaceModifier", g_sun_imod}, {"Game", "GetPlayersLastRiddenHorse", g_last_horse},
    {"Game", "IsJournalControlsEnabled", g_journal}, {"Game", "IsMenuControlsEnabled", g_menu}, {"Game", "IsActivateControlsEnabled", g_activate},
    {"Game", "IsLookingControlsEnabled", g_look}, {"Game", "IsCamSwitchControlsEnabled", g_cam}, {"Game", "IsSneakingControlsEnabled", g_sneak},
    {"Game", "IsFastTravelControlsEnabled", g_travel_controls}, {"Game", "IsFastTravelEnabled", g_travel_is},
    {"Game", "GetGameSettingFloat", g_gmst_f}, {"Game", "GetGameSettingInt", g_gmst_i}, {"Game", "GetGameSettingString", g_gmst_s},
    {"Game", "SendWereWolfTransformation", g_werewolf}, {"Game", "ServeTime", g_serve}, {"Game", "ClearTempEffects", g_clear_temp},
    {"Game", "ShowLimitedRaceMenu", g_limited_race}, {"Game", "ClearPrison", g_clear_prison}, {"Game", "AddHavokBallAndSocketConstraint", g_joint_add},
    {"Game", "RemoveHavokConstraints", g_joint_remove}, {"Game", "GetPlayerGrabbedRef", g_grabbed}, {"Game", "TriggerScreenBlood", g_blood},
    {"Game", "RequestModel", g_model}, {"Game", "CalculateFavorCost", g_favor_cost}, {"Game", "PlayBink", g_bink},
    {"Game", "SetAllowFlyingMountLandingRequests", g_landing}, {"Game", "AddPerkPoints", g_perk_points}, {"Game", "SetCameraTarget", g_camera_target},
    {"Game", "SetBeastForm", g_beast}, {"Game", "GetRealHoursPassed", g_real_hours}, {"Game", "QuitToMainMenu", g_main_menu},
    /* (not in the game's own scripts: SKSE has them; cheap to answer) */
    {"Game", "GetCurrentCrosshairRef", g_crosshair}, {"Game", "SetPlayersLastRiddenHorse", g_set_last_horse},
    /* Debug, Utility */
    {"Debug", "ToggleMenus", d_menus}, {"Debug", "DBSendPlayerPosition", d_where}, {"Debug", "ShowRefPosition", d_where}, {"Debug", "QuitGame", d_quit},
    {"Debug", "DebugChannelNotify", nothing}, {"Debug", "CenterOnCell", d_center}, {"Debug", "CenterOnCellAndWait", d_center_wait},
    {"Debug", "PlayerMoveToAndWait", d_center_wait}, {"Debug", "GetPlatformName", d_platform}, {"Debug", "GetConfigName", d_config},
    {"Debug", "GetVersionNumber", d_version}, {"Debug", "TraceStack", d_trace_stack}, {"Debug", "TraceUser", d_trace_user}, {"Debug", "ToggleAI", d_ai},
    {"Debug", "TakeScreenshot", d_shot}, {"Debug", "DumpAliasData", nothing}, {"Debug", "ToggleCollisions", d_collisions}, {"Debug", "SetFootIK", d_foot_ik},
    {"Debug", "SetGodMode", d_god}, {"Debug", "CloseUserLog", nothing},
    {"Utility", "SetINIFloat", u_ini_f}, {"Utility", "SetINIBool", u_ini_b}, {"Utility", "SetINIInt", u_ini_i}, {"Utility", "SetINIString", u_ini_s},
    {"Utility", "GameTimeToString", u_time_string}, {"Utility", "GetAverageFrameRate", u_fps_avg}, {"Utility", "GetMinFrameRate", u_fps_min},
    {"Utility", "GetMaxFrameRate", u_fps_max}, {"Utility", "StartFrameRateCapture", nothing}, {"Utility", "EndFrameRateCapture", nothing},
    {"Utility", "CaptureFrameRate", ret_empty}, {"Utility", "GetBudgetCount", ret_zero_i}, {"Utility", "GetBudgetName", ret_empty},
    {"Utility", "GetCurrentBudget", ret_zero_i}, {"Utility", "GetCurrentMemory", ret_zero_i}, {"Utility", "OverBudget", ret_zero_b},
    /* SoundCategory, Weather */
    {"SoundCategory", "Pause", sn_pause}, {"SoundCategory", "UnPause", sn_unpause}, {"SoundCategory", "Mute", sn_mute}, {"SoundCategory", "UnMute", sn_unmute},
    {"SoundCategory", "SetVolume", sn_volume}, {"SoundCategory", "SetFrequency", sn_freq},
    {"Weather", "GetCurrentWeatherTransition", w_transition}, {"Weather", "GetSkyMode", w_sky}, {"Weather", "FindWeather", w_find},
    {"Weather", "GetOutgoingWeather", w_out},
};
/* Effect shaders and visual effects that ran out: the game ends them itself; the entry goes (a look at the store every second while any is timed). */
static void shaders_step(OskQuestSys *qs, f32 dt) {
    if (qs->shader_next < 0.f || (qs->shader_next -= dt) > 0.f) return;
    f32 timed = -1.f;
    for (u32 i = 0;; i++) {
        const u32 sh = osk_q_kv_next(qs, i, KV_SHADER), vi = osk_q_kv_next(qs, i, KV_VISUAL);
        if ((i = sh < vi ? sh : vi) >= qs->kv_cap) break;
        const int visual = qs->kv[i].kind == KV_VISUAL;
        if (qs->kv[i].kind != KV_SHADER && !visual) continue;
        const f32 end = bits_f(qs->kv[i].val);
        if (end < 0.f) continue;
        if (end > qs->fx_clock) { timed = 1.f; continue; }
        const u32 ref = qs->kv[i].a, e = qs->kv[i].b;
        if (visual) osk_q_visual(qs, e, ref, 0, 0.f);
        else osk_q_kv_remove(qs, KV_SHADER, ref, e), osk_q_kv_remove(qs, KV_SHADERAT, ref, e);
        timed = 0.1f; /* slots moved: look again soon */
        break;
    }
    qs->shader_next = timed;
}

static const struct { const char *cls, *fn; OskScriptNativeFn f; } kParity[] = {
    {"Math", "DegreesToRadians", m_d2r}, {"Math", "RadiansToDegrees", m_r2d}, {"Math", "LeftShift", m_lsh},
    {"Math", "RightShift", m_rsh}, {"Math", "LogicalAnd", m_and}, {"Math", "LogicalOr", m_or}, {"Math", "LogicalXor", m_xor},
    {"Math", "LogicalNot", m_not},
    {"ObjectReference", "GetAnimationVariableFloat", r_anim_get_f}, {"ObjectReference", "GetAnimationVariableInt", r_anim_get_i},
    {"ObjectReference", "GetAnimationVariableBool", r_anim_get_b}, {"ObjectReference", "SetAnimationVariableFloat", r_anim_set},
    {"ObjectReference", "SetAnimationVariableInt", r_anim_set}, {"ObjectReference", "SetAnimationVariableBool", r_anim_set},
    {"ObjectReference", "WaitForAnimationEvent", anim_wait_ev}, {"ObjectReference", "PlayAnimationAndWait", anim_play_wait},
    {"Game", "FindClosestActor", g_closest_actor}, {"Game", "FindRandomActor", g_random_actor},
    {"Game", "FindClosestActorFromRef", g_closest_actor_ref}, {"Game", "FindRandomActorFromRef", g_random_actor_ref},
    {"Game", "FindClosestReferenceOfType", g_closest_type}, {"Game", "FindRandomReferenceOfType", g_random_type},
    {"Game", "FindClosestReferenceOfTypeFromRef", g_closest_type_ref}, {"Game", "FindRandomReferenceOfTypeFromRef", g_random_type_ref},
    {"Game", "FindClosestReferenceOfAnyTypeInList", g_closest_list}, {"Game", "FindRandomReferenceOfAnyTypeInList", g_random_list},
    {"Game", "FindClosestReferenceOfAnyTypeInListFromRef", g_closest_list_ref},
    {"Game", "FindRandomReferenceOfAnyTypeInListFromRef", g_random_list_ref},
    {"Actor", "IsSneaking", a_sneaking}, {"Actor", "IsHostileToActor", a_hostile_to}, {"Actor", "IsGuard", a_is_guard},
    {"Actor", "GetEquippedWeapon", a_eq_weapon}, {"Actor", "GetEquippedSpell", a_eq_spell}, {"Actor", "EquipSpell", a_equip_spell},
    {"Actor", "UnequipSpell", a_unequip_spell}, {"Actor", "SetRace", a_set_race},
    {"Actor", "GetWarmthRating", a_warmth}, {"Actor", "IsOverEncumbered", a_overencumbered}, {"Actor", "GetActorValueMax", a_av_max},
    {"Actor", "SendVampirismStateChanged", a_send_vampire}, {"Actor", "SendLycanthropyStateChanged", a_send_werewolf},
    {"Scene", "IsActionComplete", sc_action_done}, {"Faction", "PlayerPayCrimeGold", fa_pay_bounty_ex},
    {"Form", "RegisterForTrackedStatsEvent", n_tracked_on}, {"Form", "UnregisterForTrackedStatsEvent", n_tracked_off},
    {"Alias", "RegisterForTrackedStatsEvent", n_tracked_on}, {"Alias", "UnregisterForTrackedStatsEvent", n_tracked_off},
    {"ActiveMagicEffect", "RegisterForTrackedStatsEvent", n_tracked_on},
    {"ActiveMagicEffect", "UnregisterForTrackedStatsEvent", n_tracked_off},
};
/* Weather.ForceActive / SetActive / ReleaseOverride also remember the weather for GetCurrentWeather */
void osk_q_weather_note(OskQuestSys *qs, OskScriptCall *c, int mode) { (void)w_note(c, qs, mode != 0); }
void osk_q_more_step(OskQuestSys *qs, f32 dt) { paths_step(qs, dt); shaders_step(qs, dt); }

void osk_q_more_natives(OskQuestSys *qs) {
    u32 bound = 0;
    qs->play_anim = osk_script_native_fn(qs->vm, "ObjectReference", "PlayAnimationAndWait", NULL);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kMore); i++)
        bound += osk_script_bind_native(qs->vm, kMore[i].cls, kMore[i].fn, kMore[i].f, qs) == OSK_OK;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kParity); i++)
        bound += osk_script_bind_native(qs->vm, kParity[i].cls, kParity[i].fn, kParity[i].f, qs) == OSK_OK;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kVanilla); i++)
        bound += osk_script_bind_native(qs->vm, kVanilla[i].cls, kVanilla[i].fn, kVanilla[i].f, qs) == OSK_OK;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kCondNatives); i++) {
        qs->cond_native[i].qs = qs;
        qs->cond_native[i].row = i;
        bound += osk_script_bind_native(qs->vm, kCondNatives[i].cls, kCondNatives[i].fn, cond_native, &qs->cond_native[i]) == OSK_OK;
    }
    OSK_LOGI("quest: %u more natives", bound);
}
