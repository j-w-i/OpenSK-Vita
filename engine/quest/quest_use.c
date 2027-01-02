/* What the player can use or strike around them: which of the activators near the crosshair it is on, and what hears a
 * blow. The list of candidates (OskQuestSys.near_use) is kept by quest_ai.c (near_step: the placed ones of 'REFL';
 * wacti_step: the ones the game reports from its loaded cells). Nothing here knows any one dungeon: a thing is usable
 * because of its record (a name, a script, children it activates), and where it is hit because of its bounds. */
#include "core/say.h"
#include "quest/quest_internal.h"

#include <osk/records_subrec.h>
#include <osk/records_ui.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FCC(s) OSK_FOURCC((s)[0], (s)[1], (s)[2], (s)[3])
#define NEAR_SLACK 256.f     /* a ref may have been moved since the list was made: looked up again within this */
#define USE_TIGHT 4.f        /* the bounds and this much round them are the thing itself */
#define USE_ASSIST 12.f      /* fActivatePickRadius is 16: the pick is not a hair's breadth .. */
#define USE_ASSIST_DIST 0.1f /* .. and gives more further away */
#define USE_BEHIND 24.f      /* a lever is set into the wall it is on: so far behind what the ray hit is still it */
#define USE_SPHERE_MAX 128.f /* a mesh's sphere says little about a long thing */

/* REFR.XAPD bit 0, "Parent Activate Only": the player cannot use it, what it is the child of does. */
int osk_quest_parent_only(const OskQuestSys *qs, u32 ref) {
    const u32 *v = qs && qs->t.rsub && ref ? osk_rec_fsub(qs->t.rsub, ref, FCC("XAPD"), OSK_FSUB_NO_SCOPE, 0) : NULL;
    return v && (*v & 1u);
}

static void ref_axes(const f32 rot[3], f32 m[9]) { /* as tools/oskc/world_math.h skyrim_ref_matrix: object -> world, by rows */
    const f32 cx = cosf(rot[0]), sx = sinf(rot[0]), cy = cosf(rot[1]), sy = sinf(rot[1]), cz = cosf(rot[2]), sz = sinf(rot[2]);
    m[0] = cy * cz, m[1] = cy * sz, m[2] = -sy;
    m[3] = sx * sy * cz - cx * sz, m[4] = sx * sy * sz + cx * cz, m[5] = sx * cy;
    m[6] = cx * sy * cz + sx * sz, m[7] = cx * sy * sz - sx * cz, m[8] = cx * cy;
}
typedef struct Box { f32 lo[3], hi[3], m[9], pos[3]; } Box; /* lo, hi: at the ref's scale */

/* The XPRM volume it was drawn as, in place of a model: 1 = the crosshair stops on it, 2 = it only knows who walks in. */
static int trig_box_of(const OskQuestSys *qs, const QNearUse *n, Box *b) {
    const OskRecTrig *t = qs->t.trig ? (const OskRecTrig *)osk_rec_find(qs->t.trig, n->ref) : NULL;
    if (!t) return 0;
    for (int k = 0; k < 3; k++) b->lo[k] = -t->half[k], b->hi[k] = t->half[k];
    memcpy(b->m, t->rot, sizeof b->m);
    return (t->flags & OSK_TRIG_F_WALKED_INTO) ? 2 : 1;
}
/* 1 = the model's bounds, 2 = the volume (no model to go by). */
static int box_of(const OskQuestSys *qs, const QNearUse *n, Box *b) {
    const OskRecObnd *o = qs->t.obnd ? (const OskRecObnd *)osk_rec_find(qs->t.obnd, n->base) : NULL;
    memcpy(b->pos, n->pos, 12);
    if (o) {
        f32 s = osk_quest_ref_scale(qs, n->ref);
        if (s == 1.f && !osk_q_refl(qs, n->ref)) s = n->scale;
        for (int k = 0; k < 3; k++) b->lo[k] = (f32)o->min[k] * s, b->hi[k] = (f32)o->max[k] * s;
        ref_axes(n->rot, b->m);
        return 1;
    }
    return trig_box_of(qs, n, b) ? 2 : 0;
}
/* Where the ray (unit) goes into the box, `grow` larger on every side; -1 = past it. From inside: 0. */
static f32 ray_box(const Box *b, const f32 eye[3], const f32 fwd[3], f32 grow) {
    const f32 e[3] = {eye[0] - b->pos[0], eye[1] - b->pos[1], eye[2] - b->pos[2]};
    f32 t0 = 0.f, t1 = 1e9f;
    for (int k = 0; k < 3; k++) {
        const f32 o = b->m[k] * e[0] + b->m[3 + k] * e[1] + b->m[6 + k] * e[2];
        const f32 d = b->m[k] * fwd[0] + b->m[3 + k] * fwd[1] + b->m[6 + k] * fwd[2];
        const f32 lo = b->lo[k] - grow, hi = b->hi[k] + grow;
        if (fabsf(d) < 1e-6f) {
            if (o < lo || o > hi) return -1.f;
            continue;
        }
        f32 a = (lo - o) / d, c = (hi - o) / d;
        if (a > c) { const f32 x = a; a = c; c = x; }
        if (a > t0) t0 = a;
        if (c < t1) t1 = c;
        if (t0 > t1) return -1.f;
    }
    return t0;
}
/* How far from its position the thing can reach. */
static f32 extent_of(const QNearUse *n, const Box *b) {
    f32 r2 = 0.f;
    if (b)
        for (int k = 0; k < 3; k++) { const f32 v = fmaxf(fabsf(b->lo[k]), fabsf(b->hi[k])); r2 += v * v; }
    f32 r = sqrtf(r2);
    if (!b && n->sphere[3] > 0.f) {
        const f32 d[3] = {n->sphere[0] - n->pos[0], n->sphere[1] - n->pos[1], n->sphere[2] - n->pos[2]};
        r = n->sphere[3] + sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    }
    return r;
}
static void refresh(const OskQuestSys *qs, QNearUse *n) { /* a script may have moved or turned it */
    f32 p[3], r[3];
    u32 w = 0, c = 0;
    const RefState *rs = osk_q_ref((OskQuestSys *)qs, n->ref, 0);
    if (!rs || !(rs->flags & RS_MOVED) || !osk_q_ref_loc(qs, n->ref, p, r, &w, &c)) return;
    for (int k = 0; k < 3; k++) n->sphere[k] += p[k] - n->pos[k];
    memcpy(n->pos, p, 12);
    memcpy(n->rot, r, 12);
    n->gone = c != qs->player_cell || (!c && w != qs->player_world);
}

static const char *use_name(const OskQuestSys *qs, u32 ref, u32 base) {
    const char *s = osk_quest_ref_name(qs, ref);
    if (s && s[0]) return s;
    OskRecUnam u; /* doors and what else has a name on screen (ui_records) */
    if (!base || !qs->cb.form_row || !qs->cb.form_row(qs->cb.user, FCC("UNAM"), base, &u, sizeof u) || !u.name) return "";
    s = osk_q_str(qs, u.name);
    return s ? s : "";
}

enum { HIT_RAY, HIT_BOUNDS, HIT_NEAR, HIT_CONE, HIT_VOLUME, HIT_NONE }; /* the best first */
/* Where one box the ray may be on is hit: d = its position less the eye, far2 = |d|^2. */
static int aim_box(const QNearUse *n, const OskQuestUseRay *r, const f32 fwd[3], f32 wall, const Box *b, const f32 d[3],
                   f32 far2, f32 *dist) {
    const f32 ext = extent_of(n, b) + r->reach + USE_ASSIST + USE_ASSIST_DIST * r->reach;
    if (far2 > ext * ext) return HIT_NONE;
    f32 t = ray_box(b, r->eye, fwd, USE_TIGHT), grow = 0.f;
    int how = HIT_BOUNDS;
    if (t < 0.f) {
        f32 c[3];
        for (int k = 0; k < 3; k++) {
            c[k] = d[k];
            for (int j = 0; j < 3; j++) c[k] += b->m[3 * k + j] * 0.5f * (b->lo[j] + b->hi[j]);
        }
        grow = USE_ASSIST + USE_ASSIST_DIST * fminf(r->reach, sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
        t = ray_box(b, r->eye, fwd, grow);
        how = HIT_NEAR;
    }
    if (t < 0.f || t > r->reach || t + grow > wall + USE_BEHIND) return HIT_NONE;
    if (t <= 0.f) { /* the eye is in it: only when it is looked at, and what is in front of its middle goes first */
        f32 c = 0.f;
        for (int k = 0; k < 3; k++) {
            f32 q = d[k];
            for (int j = 0; j < 3; j++) q += b->m[3 * k + j] * 0.5f * (b->lo[j] + b->hi[j]);
            c += q * fwd[k];
        }
        if (c < 0.f) return HIT_NONE;
        t = fminf(c, r->reach);
    }
    *dist = t;
    return how;
}
static int aimed_at(const OskQuestSys *qs, const QNearUse *n, const OskQuestUseRay *r, const f32 fwd[3], f32 wall, f32 *dist) {
    if (r->hit_ref == n->ref && r->hit_dist > 0.f && r->hit_dist <= r->reach) { *dist = r->hit_dist; return HIT_RAY; }
    Box b;
    const int boxed = box_of(qs, n, &b);
    const f32 d[3] = {n->pos[0] - r->eye[0], n->pos[1] - r->eye[1], n->pos[2] - r->eye[2]};
    const f32 far2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (boxed) {
        int how = aim_box(n, r, fwd, wall, &b, d, far2, dist);
        /* An activator's model can stand clear of where it is used from: dunVolunruudDoorActivator's bounds begin
         * 112 units off the floor, above the eye, so the ray passes under them while its volume is in the way. Where
         * the crosshair stops on the volume (XTRI 15), that is what is aimed at -- but behind everything else, because
         * nothing is drawn there to look at: it wins only where the crosshair is on nothing of its own. */
        if (how == HIT_NONE && boxed == 1) {
            Box v;
            if (trig_box_of(qs, n, &v) == 1) {
                memcpy(v.pos, n->pos, 12);
                if (aim_box(n, r, fwd, wall, &v, d, far2, dist) != HIT_NONE) how = HIT_VOLUME;
            }
        }
        return how;
    }
    const f32 ext = extent_of(n, NULL) + r->reach + USE_ASSIST + USE_ASSIST_DIST * r->reach;
    if (n->sphere[3] > 0.f) { /* no bounds in the records: the sphere of what is drawn there */
        if (far2 > ext * ext) return HIT_NONE;
        const f32 v[3] = {n->sphere[0] - r->eye[0], n->sphere[1] - r->eye[1], n->sphere[2] - r->eye[2]};
        const f32 rad = fminf(n->sphere[3], USE_SPHERE_MAX), t = v[0] * fwd[0] + v[1] * fwd[1] + v[2] * fwd[2];
        const f32 off = sqrtf(fmaxf(0.f, v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - t * t));
        if (t < 0.f || t - rad > r->reach || t - rad > wall + USE_BEHIND || off > rad + USE_ASSIST) return HIT_NONE;
        *dist = fmaxf(0.f, t - rad);
        return off <= 0.75f * rad ? HIT_BOUNDS : HIT_NEAR;
    }
    /* nothing but where it stands: what is ahead, whatever its height */
    if (fabsf(d[0]) > r->reach || fabsf(d[1]) > r->reach || fabsf(d[2]) > 220.f) return HIT_NONE;
    const f32 fl = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1]), dl = sqrtf(d[0] * d[0] + d[1] * d[1]);
    if (fl < 1e-3f || dl > r->reach || dl > wall + 64.f) return HIT_NONE;
    const f32 cs = dl > 30.f ? (d[0] * fwd[0] + d[1] * fwd[1]) / (dl * fl) : 1.f;
    if (cs < 0.82f) return HIT_NONE;
    *dist = dl * (2.f - cs) + 0.25f * fabsf(d[2]);
    return HIT_CONE;
}

/* A claw door's rings and keyhole have gone into the ground; their bounds are where they were placed. */
static int used_up(const OskQuestSys *qs, u32 ref) {
    f32 v = 0.f;
    return qs->cb.query && qs->cb.query(qs->cb.user, OSK_QASK_PROP_LAST, ref, 0, 0, NULL, &v) && v != 0.f;
}

u32 osk_quest_use_pick(OskQuestSys *qs, const OskQuestUseRay *ray, OskQuestUse *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!qs || !ray || qs->player_cell != qs->near_cell) return 0;
    const f32 l = sqrtf(ray->fwd[0] * ray->fwd[0] + ray->fwd[1] * ray->fwd[1] + ray->fwd[2] * ray->fwd[2]);
    if (l < 1e-6f) return 0;
    const f32 fwd[3] = {ray->fwd[0] / l, ray->fwd[1] / l, ray->fwd[2] / l}, wall = ray->hit_dist > 0.f ? ray->hit_dist : 1e9f;
    const QNearUse *best = NULL;
    int best_how = HIT_NONE;
    f32 best_d = 1e9f;
    for (u32 i = 0; i < qs->nnear; i++) {
        QNearUse *n = &qs->near_use[i];
        if (!n->use) continue;
        refresh(qs, n);
        if (n->gone) continue;
        f32 d = 0.f;
        const int how = aimed_at(qs, n, ray, fwd, wall, &d);
        if (how == HIT_NONE || how > best_how || (how == best_how && d >= best_d)) continue;
        if (osk_quest_ref_disabled(qs, n->ref) || osk_q_destroyed(qs, n->ref) || used_up(qs, n->ref)) continue;
        best = n, best_how = how, best_d = d;
    }
    if (!best) return 0;
    if (out) {
        const OskRecActv *a = osk_q_actv(qs, best->ref);
        const char *verb = a && a->verb && osk_q_aist(qs, a->verb)[0] ? osk_q_aist(qs, a->verb)
                           : a && a->kind == FCC("TACT") ? "Talk" : a && a->kind == FCC("FURN") ? "Use" : "Activate";
        const char *name = use_name(qs, best->ref, best->base);
        out->ref = best->ref;
        out->base = best->base;
        out->dist = best_d;
        snprintf(out->prompt, sizeof out->prompt, "%s%s%s", osk_say(verb), name[0] ? " " : "", name);
    }
    return best->ref;
}
int osk_quest_activates(const OskQuestSys *qs, u32 parent, u32 child) {
    const void *const tabs[2] = {qs ? qs->t.xapr : NULL, qs ? qs->t.dxap : NULL};
    for (u32 t = 0; t < 2; t++) {
        const OskRecXapr *x = tabs[t] ? (const OskRecXapr *)osk_rec_find(tabs[t], parent) : NULL;
        const OskRecXaprChild *k = x ? (const OskRecXaprChild *)osk_rec_list(tabs[t], x->children, 3) : NULL;
        for (u32 i = 0; k && i < x->children.count; i++) if (k[i].ref == child) return 1;
    }
    return 0;
}
int osk_quest_usable(const OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; qs && ref && i < qs->nnear; i++)
        if (qs->near_use[i].ref == ref) return qs->near_use[i].use && !qs->near_use[i].gone && !osk_quest_ref_disabled(qs, ref) && !osk_q_destroyed(qs, ref) && !used_up(qs, ref);
    return 0;
}
u32 osk_quest_use_target(OskQuestSys *qs, const f32 eye[3], const f32 fwd[3], f32 reach, char *prompt, u32 cap) {
    OskQuestUseRay r;
    OskQuestUse u;
    memset(&r, 0, sizeof r);
    memcpy(r.eye, eye, 12);
    memcpy(r.fwd, fwd, 12);
    r.reach = reach;
    const u32 ref = osk_quest_use_pick(qs, &r, &u);
    if (ref && prompt && cap) snprintf(prompt, cap, "%s", u.prompt);
    return ref;
}

/* ---- what is struck ---- */
int osk_quest_hears_hit_static(const OskQuestSys *qs, u32 ref, u32 base) {
    if (!qs || !ref || ref == OSK_PLAYER_REF) return 0;
    if (!base) base = osk_q_ref_base(qs, ref);
    if (qs->bind && (osk_script_bindings_find(qs->bind, ref) || (base && osk_script_bindings_find(qs->bind, base)))) return 1;
    if (qs->t.dest && base && osk_rec_find(qs->t.dest, base)) return 1;
    return 0;
}
int osk_quest_hears_hit(const OskQuestSys *qs, u32 ref, u32 base) {
    if (osk_quest_hears_hit_static(qs, ref, base)) return 1;
    return qs && ref && ref != OSK_PLAYER_REF ? osk_q_in_running_alias(qs, ref) : 0;
}
static int struck(OskQuestSys *qs, u32 ref, u32 base) {
    if (!osk_quest_hears_hit(qs, ref, base) || osk_quest_ref_disabled(qs, ref) || osk_q_destroyed(qs, ref)) return 0;
    if (base && !osk_q_ref_base(qs, ref)) { /* placed in a cell, in no table: its base is what its scripts hang on */
        RefState *r = osk_q_ref(qs, ref, 1);
        if (!r) return 0;
        r->base = base;
    }
    return 1;
}
int osk_quest_object_hit(OskQuestSys *qs, u32 ref, u32 base, u32 aggressor, u32 source, u32 projectile, u32 flags) {
    if (!struck(qs, ref, base)) return 0;
    osk_quest_actor_hit_ex(qs, ref, aggressor, source, projectile, flags);
    return 1;
}
int osk_quest_trap_hit(OskQuestSys *qs, u32 trap, u32 trap_base, u32 victim, int phase, const f32 vel[3], const f32 pos[3], s32 material) {
    if (!qs || !victim || !osk_quest_hears_hit(qs, trap, trap_base) || osk_quest_ref_disabled(qs, trap)) return 0;
    if (trap_base && !osk_q_ref_base(qs, trap)) {
        RefState *r = osk_q_ref(qs, trap, 1);
        if (!r) return 0;
        r->base = trap_base;
    }
    /* (akTarget, velocity xyz, position xyz, aeMaterial, abInitialHit, aeMotionType) */
    OskScriptValue a[10];
    a[0] = osk_script_obj(victim, 0);
    for (int k = 0; k < 3; k++) a[1 + k] = osk_script_float(vel ? vel[k] : 0.f), a[4 + k] = osk_script_float(pos ? pos[k] : 0.f);
    a[7] = osk_script_int(material);
    a[8] = osk_script_bool(phase == OSK_QTRAP_START);
    a[9] = osk_script_int(4); /* Motion_Keyframed: what an animation moves */
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, trap, 0);
    if (phase == OSK_QTRAP_STOP) osk_q_ref_event(qs, trap, qs->n_ontraphitstop, a, 1);
    else {
        if (phase == OSK_QTRAP_START) osk_q_ref_event(qs, trap, qs->n_ontraphitstart, a, 10);
        osk_q_ref_event(qs, trap, qs->n_ontraphit, a, 10);
    }
    return 1;
}
int osk_quest_spell_object(OskQuestSys *qs, u32 caster, u32 spell, u32 ref, u32 base) {
    if (!osk_q_spell_aimed(qs, spell) || !struck(qs, ref, base)) return 0;
    osk_q_spell_lands(qs, caster, spell, ref);
    return 1;
}
u32 osk_quest_swing_pick(OskQuestSys *qs, const f32 pos[3], const f32 dir[2], f32 reach) {
    if (!qs || qs->player_cell != qs->near_cell) return 0;
    u32 best = 0;
    f32 bd = reach;
    for (u32 i = 0; i < qs->nnear; i++) {
        QNearUse *n = &qs->near_use[i];
        if (!n->breaks) continue;
        const f32 lo = fabsf(n->pos[0] - pos[0]) + fabsf(n->pos[1] - pos[1]);
        if (lo > 2.f * reach + NEAR_SLACK + USE_SPHERE_MAX) continue;
        refresh(qs, n);
        if (n->gone) continue;
        Box b;
        const f32 wide = box_of(qs, n, &b) ? fminf(USE_SPHERE_MAX, 0.5f * fmaxf(b.hi[0] - b.lo[0], b.hi[1] - b.lo[1])) : 0.f;
        const f32 dx = n->pos[0] - pos[0], dy = n->pos[1] - pos[1], c = sqrtf(dx * dx + dy * dy), d = fmaxf(0.f, c - wide);
        if (d >= bd || fabsf(n->pos[2] - pos[2]) > 220.f || dx * dir[0] + dy * dir[1] < 0.7f * c) continue;
        if (osk_quest_ref_disabled(qs, n->ref)) continue;
        best = n->ref;
        bd = d;
    }
    return best;
}
u32 osk_quest_swing_object(OskQuestSys *qs, const f32 pos[3], const f32 dir[2], f32 reach) {
    const u32 ref = osk_quest_swing_pick(qs, pos, dir, reach);
    if (ref) osk_quest_actor_hit(qs, ref, OSK_PLAYER_REF, 0);
    return ref;
}

/* ---- the candidates ---- */
QNearUse *osk_q_near_slot(OskQuestSys *qs, u32 ref, const f32 pos[3]) {
    QNearUse *far_ = NULL;
    f32 fd = 0.f;
    for (u32 i = 0; i < qs->nnear; i++) if (qs->near_use[i].ref == ref) return &qs->near_use[i];
    QNearUse *n = NULL;
    if (qs->nnear < OSK_Q_NEAR_USE) n = &qs->near_use[qs->nnear++];
    else { /* full: the furthest one goes, when this one is nearer */
        const f32 dx = pos[0] - qs->player_pos[0], dy = pos[1] - qs->player_pos[1], dz = pos[2] - qs->player_pos[2];
        for (u32 i = 0; i < qs->nnear; i++) {
            const f32 *p = qs->near_use[i].pos;
            const f32 x = p[0] - qs->player_pos[0], y = p[1] - qs->player_pos[1], z = p[2] - qs->player_pos[2], d = x * x + y * y + z * z;
            if (d > fd) fd = d, far_ = &qs->near_use[i];
        }
        if (!far_ || dx * dx + dy * dy + dz * dz >= fd) return NULL;
        n = far_;
    }
    memset(n, 0, sizeof *n);
    n->ref = ref;
    n->scale = 1.f;
    memcpy(n->pos, pos, 12);
    return n;
}
/* Where a miner or a water carrier stands (1352 markers at the ore veins, named "This should not be visible"; 8 at the wells,
 * "test"): the vein or a package puts somebody there. The crosshair offered them wherever it was just off the ore. */
static int workers_only(const OskQuestSys *qs, u32 base) {
    const OskScrBindForm *b = osk_script_bindings_find(qs->bind, base);
    const OskScrBindAttach *at = b ? (const OskScrBindAttach *)((const u8 *)qs->bind + b->attach_off) : NULL;
    for (u32 k = 0; at && k < b->attach_count; k++) {
        const u32 c = at[k].class_name;
        if (c != OSK_SCR_NONE && (c == osk_script_name(qs->vm, "mineorefurniturescript") || c == osk_script_name(qs->vm, "carryfurniturescript"))) return 1;
    }
    return 0;
}
/* What the thing is good for, from its records: 0 = nothing of interest. Only named activators are the player's to use (no
 * static, movable or not, has a name in Skyrim.esm): the 316 of those with scripts are worked by their activate parents. */
int osk_q_near_judge(OskQuestSys *qs, u32 ref, u32 base, QNearUse *n) {
    const OskRecActv *a = (const OskRecActv *)osk_rec_find(qs->t.actv, base);
    const int breaks = qs->t.dest && osk_rec_find(qs->t.dest, base) != NULL;
    const OskRecTrig *box = a && qs->t.trig ? (const OskRecTrig *)osk_rec_find(qs->t.trig, ref) : NULL;
    const int use = a && !(box && box->flags & OSK_TRIG_F_WALKED_INTO) && (a->kind == FCC("TACT") || osk_q_use_does(qs, ref, base)) && !osk_quest_parent_only(qs, ref) &&
                    !(a->kind == FCC("FURN") && workers_only(qs, base));
    if (n) n->base = base, n->use = (u8)use, n->breaks = (u8)breaks;
    return use || breaks;
}

/* ---- puzzles in the way (the main-quest test player) ---- */
static int var_of(const OskQuestSys *qs, u32 ref, const char *name, s32 *out) {
    OskScriptValue v;
    u32 id = osk_script_name(qs->vm, name);
    if (id == OSK_SCR_NONE || osk_script_form_get_var(qs->vm, ref, 0, id, &v) != OSK_OK) {
        /* an auto property keeps its value as "::name_var": without it no claw door's keyhole and no pillar room's control
         * was ever seen as part of its puzzle (MQ103 100, MQ303 160) */
        char prop[64];
        snprintf(prop, sizeof prop, "::%s_var", name);
        id = osk_script_name(qs->vm, prop);
        if (id == OSK_SCR_NONE || osk_script_form_get_var(qs->vm, ref, 0, id, &v) != OSK_OK) return 0;
    }
    if (v.type != OSK_SCR_T_INT && v.type != OSK_SCR_T_BOOL) return 0;
    *out = v.v.i;
    return 1;
}
static u32 obj_of(const OskQuestSys *qs, u32 ref, const char *name) {
    OskScriptValue v;
    const u32 id = osk_script_name(qs->vm, name);
    if (id == OSK_SCR_NONE || osk_script_form_get_var(qs->vm, ref, 0, id, &v) != OSK_OK || v.type != OSK_SCR_T_OBJECT) return 0;
    return v.v.u;
}
static QNearUse *near_of(OskQuestSys *qs, u32 ref) {
    for (u32 i = 0; ref && i < qs->nnear; i++)
        if (qs->near_use[i].ref == ref && qs->near_use[i].use) {
            refresh(qs, &qs->near_use[i]);
            return qs->near_use[i].gone || osk_quest_ref_disabled(qs, ref) ? NULL : &qs->near_use[i];
        }
    return NULL;
}
/* The Tower of Mzark's astrolabe (MQ205 / DA04, Skyrim.esm 000A0334, DA04HubScript): the armillary to position 5 by its
 * forward lever, the hub to 3 by its rotate lever (1..4, round), then its open lever lowers the Elder Scroll; and the scroll
 * itself. Its buttons and the armillary are its script's properties. */
#define ASTRO_HUB 0x000A0334u
static u32 state_of(const OskQuestSys *qs, u32 form, u32 aux, const char *script) {
    const OskScriptInst si = osk_script_instance_find(qs->vm, form, aux, osk_script_name(qs->vm, script));
    return si ? osk_script_instance_state(qs->vm, si) : OSK_SCR_NONE;
}
static int state_is(const OskQuestSys *qs, u32 st, const char *name) {
    return st != OSK_SCR_NONE && st == osk_script_name(qs->vm, name);
}
typedef struct {
    u32 stand, stand_st, hub_st, arm, arm_st;
    s32 hp, ap;
} Astro;
static int astro_read(OskQuestSys *qs, Astro *o) {
    memset(o, 0, sizeof *o);
    o->stand_st = o->hub_st = o->arm_st = OSK_SCR_NONE;
    if (!var_of(qs, ASTRO_HUB, "currentpos", &o->hp)) return 0;
    o->hub_st = state_of(qs, ASTRO_HUB, 0, "da04hubscript");
    OskScriptValue sv;
    const u32 sid = osk_script_name(qs->vm, "::lexiconstand_var");
    if (sid != OSK_SCR_NONE && osk_script_form_get_var(qs->vm, ASTRO_HUB, 0, sid, &sv) == OSK_OK && sv.type == OSK_SCR_T_OBJECT && sv.aux) {
        o->stand = osk_quest_alias_ref(qs, sv.v.u, (u32)sv.aux - 1u);
        o->stand_st = state_of(qs, sv.v.u, sv.aux, "da04lexiconstand");
    }
    o->arm = obj_of(qs, ASTRO_HUB, "::armillary_var");
    if (o->arm && !var_of(qs, o->arm, "::currentpos_var", &o->ap)) o->arm = 0;
    if (o->arm) o->arm_st = state_of(qs, o->arm, 0, "da04armillaryscript");
    return 1;
}
/* a button still down (DA04ButtonScript "Closed": its activation blocked) */
static int button_shut(const OskQuestSys *qs, u32 b) { return b && state_is(qs, state_of(qs, b, 0, "da04buttonscript"), "closed"); }
static u32 astrolabe_want(OskQuestSys *qs, const Astro *x) {
    if (state_is(qs, x->hub_st, "opened")) return obj_of(qs, ASTRO_HUB, "::elderscroll_var");
    /* first the blank lexicon into its stand (a DA04 alias): only then do the armillary's buttons come up */
    if (x->stand && state_is(qs, x->stand_st, "empty")) return x->stand;
    if (!x->arm) return 0;
    const u32 fwd = obj_of(qs, x->arm, "::forwardlever_var"), rev = obj_of(qs, x->arm, "::reverselever_var");
    if (x->ap < 5) return fwd;
    if (x->ap > 5) return rev;
    const u32 rot = obj_of(qs, ASTRO_HUB, "::rotatelever_var"), open = obj_of(qs, ASTRO_HUB, "::openlever_var");
    /* the armillary opens the rotate lever only as it comes to 5: one that went past and back while the stand was still
     * busy left it shut (a press in a turn's animation counted after it, MQ205 80): off 5 and back, as a player would */
    if (button_shut(qs, rot) && state_is(qs, x->stand_st, "loadedclosed")) return fwd;
    if (x->hp != 3) return rot;
    /* the open lever comes up only as the hub turns onto 3 with the armillary at 5: round once more */
    if (button_shut(qs, open)) return rot;
    return open;
}
static u32 astrolabe_next(OskQuestSys *qs, const f32 pos[3], f32 range, f32 out_pos[3]) {
    Astro x;
    if (!astro_read(qs, &x)) return 0;
    const u32 want = astrolabe_want(qs, &x);
    const QNearUse *n = near_of(qs, want);
    if (!n) return 0;
    const f32 dx = n->pos[0] - pos[0], dy = n->pos[1] - pos[1], dz = n->pos[2] - pos[2];
    if (dx * dx + dy * dy + dz * dz >= range * range) return 0;
    if (out_pos) memcpy(out_pos, n->pos, 12);
    return want;
}
/* Kolbjorn Barrow's two pillars have two answers: both on their first open the way he came by, once, and both on their
 * second the way on. What they have to show now, 0: nothing more. */
static s32 two_answers(OskQuestSys *qs, u32 *lever) {
    for (u32 i = 0; i < qs->nnear; i++) {
        s32 out = 0;
        if (!qs->near_use[i].use || !var_of(qs, qs->near_use[i].ref, "hasdisabledentrycollision", &out)) continue;
        *lever = qs->near_use[i].ref;
        return !out ? 1 : osk_quest_door_open(qs, obj_of(qs, *lever, "::refactonsuccess02_var")) ? 0 : 2;
    }
    return 0;
}
/* A part a press would undo or that would not take it now: the astrolabe's lexicon stand once the lexicon is in it
 * (pressing it again hands the lexicon back and the armillary's buttons go down: the run's own "use the quest target"
 * press did that, MQ205 80); any other astrolabe part while it, the hub, the armillary or the stand is mid-turn (a press
 * then counts after the turn: the armillary went past 5); a pillar already turned to its answer. */
int osk_quest_puzzle_hold(OskQuestSys *qs, u32 ref) {
    if (!qs || !qs->vm || !ref) return 0;
    Astro x;
    if (astro_read(qs, &x)) {
        if (ref == x.stand) return x.stand_st != OSK_SCR_NONE && !state_is(qs, x.stand_st, "empty");
        const u32 parts[] = {obj_of(qs, ASTRO_HUB, "::rotatelever_var"), obj_of(qs, ASTRO_HUB, "::openlever_var"),
                             x.arm ? obj_of(qs, x.arm, "::forwardlever_var") : 0, x.arm ? obj_of(qs, x.arm, "::reverselever_var") : 0};
        for (u32 i = 0; i < sizeof parts / sizeof parts[0]; i++)
            if (parts[i] && parts[i] == ref)
                return state_is(qs, x.hub_st, "busy") || state_is(qs, x.arm_st, "busy") || state_is(qs, x.stand_st, "busy") ||
                       state_is(qs, state_of(qs, ref, 0, "da04buttonscript"), "busy");
    }
    s32 a = 0, b = 0, c = 0;
    if (var_of(qs, ref, "localstate", &a) && var_of(qs, ref, "solvestate1", &b))
        return a == b || (var_of(qs, ref, "solvestate2", &c) && a == c);
    u32 lever = 0;
    if (var_of(qs, ref, "pillarstate", &a) && var_of(qs, ref, "solution1", &b)) return (c = two_answers(qs, &lever)) == 0 || a == c;
    return 0;
}

/* the astrolabe's state, for the run's log: "hub 3 ready arm 5 busy stand loadedopened" */
/* The lever of a pillar puzzle, not one of its parts (nor a claw door's keyhole, which is tried again with the claw). */
int osk_quest_puzzle_control(const OskQuestSys *qs, u32 ref) {
    s32 a;
    return qs && qs->vm && ref && (var_of(qs, ref, "numpillarssolved", &a) || var_of(qs, ref, "hasdisabledentrycollision", &a));
}
void osk_quest_puzzle_why(OskQuestSys *qs, char *buf, u32 n) {
    Astro x;
    if (!buf || !n) return;
    buf[0] = 0;
    if (!qs || !qs->vm || !astro_read(qs, &x)) return;
#define ST_(v) ((v) != OSK_SCR_NONE ? osk_script_name_str(qs->vm, (v)) : "-")
    const u32 rot = obj_of(qs, ASTRO_HUB, "::rotatelever_var"), open = obj_of(qs, ASTRO_HUB, "::openlever_var");
    snprintf(buf, n, "hub %d %s arm %d %s stand %s rotate %s open %s", (int)x.hp, ST_(x.hub_st), (int)x.ap, ST_(x.arm_st), ST_(x.stand_st),
             ST_(state_of(qs, rot, 0, "da04buttonscript")), ST_(state_of(qs, open, 0, "da04buttonscript")));
#undef ST_
}

static int works_ref(const void *const tabs[2], u32 parent, u32 ref, int through) { /* itself, or by a linker between them (Blackreach's bars) */
    int works = 0;
    for (u32 t = 0; t < 2 && !works; t++) {
        const OskRecXapr *x = tabs[t] ? (const OskRecXapr *)osk_rec_find(tabs[t], parent) : NULL;
        const OskRecXaprChild *k = x ? (const OskRecXaprChild *)osk_rec_list(tabs[t], x->children, 3) : NULL;
        for (u32 c = 0; k && c < x->children.count && !works; c++) works = k[c].ref == ref || (through && works_ref(tabs, k[c].ref, ref, through - 1));
    }
    return works;
}
u32 osk_quest_opener_of(OskQuestSys *qs, u32 ref, u32 skip, const f32 pos[3], f32 range, f32 out_pos[3]) {
    if (!qs || !ref || !pos) return 0;
    s32 shut = 0;
    const u32 bar = qs->vm && var_of(qs, ref, "::barred_var", &shut) && shut ? obj_of(qs, ref, "mylink") : 0; /* (a door with a bar across it, barredDoor) */
    const void *const tabs[2] = {qs->t.xapr, qs->t.dxap};
    u32 best = 0;
    f32 bd = range * range;
    for (u32 i = 0; i < qs->nnear; i++) {
        QNearUse *n = &qs->near_use[i];
        if (!n->use || (skip && n->ref == skip)) continue;
        if (!(bar && n->ref == bar) && !works_ref(tabs, n->ref, ref, 1)) continue;
        refresh(qs, n);
        const f32 dx = n->pos[0] - pos[0], dy = n->pos[1] - pos[1], dz = n->pos[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= bd || n->gone || osk_quest_ref_disabled(qs, n->ref)) continue;
        best = n->ref, bd = d2;
        if (out_pos) memcpy(out_pos, n->pos, 12);
    }
    return best;
}

/* One whose script is told of the gate (the statue's two chains in the Twilight Sepulcher, TG09 30), not `skip`. */
u32 osk_quest_opener_by_script(OskQuestSys *qs, u32 ref, u32 skip, const f32 pos[3], f32 range, f32 out_pos[3]) {
    if (!qs || !qs->bind || !ref || !pos) return 0;
    u32 best = 0;
    f32 bd = range * range;
    for (u32 i = 0; i < qs->nnear; i++) {
        QNearUse *n = &qs->near_use[i];
        const OskScrBindForm *bf = n->use && n->ref != ref && n->ref != skip ? osk_script_bindings_find(qs->bind, n->ref) : NULL;
        const OskScrBindAttach *at = bf ? (const OskScrBindAttach *)((const u8 *)qs->bind + bf->attach_off) : NULL;
        int named = 0;
        for (u32 k = 0; at && k < bf->attach_count && !named; k++) {
            const OskScrBindProp *pr = (const OskScrBindProp *)((const u8 *)qs->bind + at[k].prop_off);
            for (u32 j = 0; j < at[k].prop_count && !named; j++) named = pr[j].value.type == OSK_SCR_T_OBJECT && pr[j].value.v.u == ref;
        }
        if (!named) continue;
        refresh(qs, n);
        const f32 dx = n->pos[0] - pos[0], dy = n->pos[1] - pos[1], dz = n->pos[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= bd || n->gone || osk_quest_ref_disabled(qs, n->ref)) continue;
        best = n->ref, bd = d2;
        if (out_pos) memcpy(out_pos, n->pos, 12);
    }
    return best;
}

u32 osk_quest_puzzle_next(OskQuestSys *qs, const f32 pos[3], f32 range, f32 out_pos[3]) {
    if (!qs || !qs->vm || !pos) return 0;
    const u32 astro = astrolabe_next(qs, pos, range, out_pos);
    if (astro) return astro;
    const void *const tabs[2] = {qs->t.xapr, qs->t.dxap};
    u32 part = 0, ctl = 0;
    f32 pd = range * range, cd = range * range, pp[3] = {0}, cp[3] = {0};
    u32 two = 0;
    const s32 want = two_answers(qs, &two);
    u32 turn = 0, pull = 0; /* its own two pillars and lever, before any other puzzle (the helm's room is below it) */
    f32 tp[3] = {0}, lp[3] = {0};
    for (u32 i = 0; i < qs->nnear; i++) {
        QNearUse *n = &qs->near_use[i];
        if (!n->use) continue;
        refresh(qs, n);
        if (n->gone || osk_quest_ref_disabled(qs, n->ref)) continue;
        const f32 dx = n->pos[0] - pos[0], dy = n->pos[1] - pos[1], dz = n->pos[2] - pos[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= range * range) continue;
        s32 a = 0, b = 0, c = 0;
        int solved = -1; /* -1: no part of a puzzle */
        if (var_of(qs, n->ref, "localstate", &a) && var_of(qs, n->ref, "solvestate1", &b)) /* a pillar with two answers */
            solved = a == b || (var_of(qs, n->ref, "solvestate2", &c) && a == c);
        else if (var_of(qs, n->ref, "pillarsolved", &a) || var_of(qs, n->ref, "ringsolved", &a))
            solved = a != 0;
        else if (var_of(qs, n->ref, "pillarstate", &a) && var_of(qs, n->ref, "solution1", &b))
            { if (want && a != want) turn = n->ref, memcpy(tp, n->pos, 12); }
        /* (one whose turn turns others with it comes before those: Saarthal's second four) */
        if (solved == 0 && (works_ref(tabs, n->ref, part, 8) || (d2 < pd && !works_ref(tabs, part, n->ref, 8)))) part = n->ref, pd = d2, memcpy(pp, n->pos, 12);
        if (solved < 0 && (var_of(qs, n->ref, "numpillarssolved", &a) || var_of(qs, n->ref, "numringssolved", &a)) &&
            !(var_of(qs, n->ref, "dooropened", &b) && b) && !(var_of(qs, n->ref, "puzzlesolved", &b) && b) && d2 < cd)
            ctl = n->ref, cd = d2, memcpy(cp, n->pos, 12);
        if (want && n->ref == two) pull = n->ref, memcpy(lp, n->pos, 12);
    }
    if (turn || pull) {
        if (out_pos) memcpy(out_pos, turn ? tp : lp, 12);
        return turn ? turn : pull;
    }
    if (out_pos) memcpy(out_pos, part ? pp : cp, 12);
    return part ? part : ctl;
}
