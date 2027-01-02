/* engine/game/ragdoll: see ragdoll.h. Rigid capsules, position based (small substeps, each joint and contact solved
 * once per substep by moving and turning the bodies; velocities follow from where they went).
 *
 * Contacts: once a frame the triangles about the body are gathered (osk_collision_gather: terrain and static shapes),
 * and for each capsule the nearest points of its axis to the near triangles become contact planes (speculative: found
 * a little beyond where the capsule is, so a fast limb meets them in the frame's substeps). Each substep pushes a
 * capsule out of its planes where it sinks in and holds the touching point against sliding (Coulomb friction: no more
 * than mu times the push). No more time-based slowing: bodies lose speed to friction and a little damping, and the body
 * is done once every part has been nearly still for a moment. */
#include "game/ragdoll.h"
#include "game/pull.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define SUBSTEP (1.f / 120.f)
#define MAX_SUBSTEPS 6
#define GRAVITY 686.7f    /* units / s^2 (9.81 m/s^2 at 70 units/m, unified with player/physics) */
#define MU 0.387f         /* friction against the world: havok mixes the bodies' 0.3 (every skeleton's; only a head has 0.8) with the world's 0.5 (sqrt) */
#define LIN_DAMP 0.1f     /* 1/s, the skeletons' bodies' own */
#define ANG_DAMP 0.05f    /* 1/s, theirs too */
#define JOINT_FRIC 12.f   /* 1/s relative angular damping across ragdoll joints (bhkRagdollConstraint MaxFriction) */
#define REST_V 30.f       /* touching and slower than this: it is coming to rest (more damping, as havok's deactivator) */
#define REST_DAMP 8.f     /* 1/s */
#define SPEC 4.f          /* contact planes are looked for this far beyond where a capsule will get to in the frame */
#define PUSH_MAX 10.f     /* units a contact pushes out per substep (OUT_V keeps it from flying off after) */
#define FLOOR_NZ 0.7f     /* a static face this upright is a floor: one-sided ... */
#define FLOOR_UNDER 0.9f  /* ... lying under it (the way from the face to the axis this near straight down), not beside it */
#define FLOOR_SINK 10.f   /* ... to a capsule whose axis is no deeper under it than its radius and this */
#define HOLD 0.04f        /* units per substep (5 units/s) that static friction always holds */
#define OUT_V 25.f        /* pushed out of something is not thrown off it */
#define MAX_V 1500.f
#define MAX_W 25.f
#define STILL_V 10.f      /* units/s, the fastest part, averaged */
#define STILL_W 0.8f      /* rad/s */
#define STILL_S 0.4f
#define MAX_T 20.f        /* in any case (a body wedged somewhere that never quite stops) */
#define CREEP_T 8.f       /* after this, slow creeping counts as still */
#define CREEP_V 30.f
#define TOUCH_K 2.5f      /* who lies on another is held by it once a step, not once a substep: what it falls in between is no moving */
#define TOUCH_MU 0.6f
/* Skyrim LE TESV.exe buoyancy GMSTs: fBuoyancyMultBody = 1.0, fBuoyancyMultExtremity = -0.3 */
#define BUOY_MULT_BODY 1.0f
#define BUOY_MULT_EXTREMITY -0.3f

static f32 s_rag_water_flow[3] = {0.f, 0.f, 0.f};

void osk_ragdoll_set_water_flow(const f32 flow_vel[3]) {
    if (flow_vel) memcpy(s_rag_water_flow, flow_vel, 12);
    else s_rag_water_flow[0] = s_rag_water_flow[1] = s_rag_water_flow[2] = 0.f;
}

static inline f32 dot3(const f32 *a, const f32 *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void cross3(const f32 *a, const f32 *b, f32 *o) {
    const f32 x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}
static inline f32 norm3(f32 *a) {
    const f32 l = sqrtf(dot3(a, a));
    if (l > 1e-8f) a[0] /= l, a[1] /= l, a[2] /= l;
    return l;
}
static void qrot(const f32 *q, const f32 *v, f32 *o) {
    f32 t[3], c[3];
    cross3(q, v, t);
    t[0] *= 2.f, t[1] *= 2.f, t[2] *= 2.f;
    cross3(q, t, c);
    const f32 x = v[0] + q[3] * t[0] + c[0], y = v[1] + q[3] * t[1] + c[1], z = v[2] + q[3] * t[2] + c[2];
    o[0] = x, o[1] = y, o[2] = z;
}
static void qnorm(f32 *q) {
    const f32 l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-8f) for (int k = 0; k < 4; k++) q[k] /= l;
    else q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
}
/* q turned by the small rotation d (axis * angle, world) */
static void qturn(f32 *q, f32 dx, f32 dy, f32 dz) {
    const f32 x = q[0], y = q[1], z = q[2], w = q[3];
    q[0] += 0.5f * (dx * w + dy * z - dz * y);
    q[1] += 0.5f * (dy * w + dz * x - dx * z);
    q[2] += 0.5f * (dz * w + dx * y - dy * x);
    q[3] += 0.5f * (-dx * x - dy * y - dz * z);
    qnorm(q);
}
static void mat_to_q(const f32 m[9], f32 *q) {
    const f32 t = m[0] + m[4] + m[8];
    if (t > 0.f) {
        const f32 s = sqrtf(t + 1.f) * 2.f;
        q[3] = 0.25f * s, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const f32 s = sqrtf(1.f + m[0] - m[4] - m[8]) * 2.f;
        q[3] = (m[7] - m[5]) / s, q[0] = 0.25f * s, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        const f32 s = sqrtf(1.f + m[4] - m[0] - m[8]) * 2.f;
        q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = 0.25f * s, q[2] = (m[5] + m[7]) / s;
    } else {
        const f32 s = sqrtf(1.f + m[8] - m[0] - m[4]) * 2.f;
        q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = 0.25f * s;
    }
    qnorm(q);
}
static void q_to_mat(const f32 *q, f32 m[9]) {
    const f32 x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - z * w), m[2] = 2 * (x * z + y * w);
    m[3] = 2 * (x * y + z * w), m[4] = 1 - 2 * (x * x + z * z), m[5] = 2 * (y * z - x * w);
    m[6] = 2 * (x * z - y * w), m[7] = 2 * (y * z + x * w), m[8] = 1 - 2 * (x * x + y * y);
}
static void mul34(const f32 *a, const f32 *b, f32 *o) {
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        o[r * 4 + 3] = a[r * 4] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}
/* inverse of a rotation * uniform scale + translation */
static void inv34(const f32 *m, f32 *o) {
    const f32 s2 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], k = s2 > 1e-12f ? 1.f / s2 : 0.f;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[r * 4 + c] = m[c * 4 + r] * k;
        o[r * 4 + 3] = -(o[r * 4] * m[3] + o[r * 4 + 1] * m[7] + o[r * 4 + 2] * m[11]);
    }
}

static inline void sub3(const f32 *a, const f32 *b, f32 *o) { o[0] = a[0] - b[0], o[1] = a[1] - b[1], o[2] = a[2] - b[2]; }
static inline void madd3(const f32 *a, const f32 *b, f32 s, f32 *o) { o[0] = a[0] + b[0] * s, o[1] = a[1] + b[1] * s, o[2] = a[2] + b[2] * s; }
static inline f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Ericson, Real-Time Collision Detection 5.1.5: the point of triangle abc nearest p */
static void closest_on_tri(const f32 *p, const f32 *a, const f32 *b, const f32 *c, f32 *out) {
    f32 ab[3], ac[3], ap[3], bp[3], cp[3];
    sub3(b, a, ab), sub3(c, a, ac), sub3(p, a, ap);
    const f32 d1 = dot3(ab, ap), d2 = dot3(ac, ap);
    if (d1 <= 0.f && d2 <= 0.f) { memcpy(out, a, 12); return; }
    sub3(p, b, bp);
    const f32 d3 = dot3(ab, bp), d4 = dot3(ac, bp);
    if (d3 >= 0.f && d4 <= d3) { memcpy(out, b, 12); return; }
    const f32 vc = d1 * d4 - d3 * d2;
    /* (degenerate triangles: a zero-length edge makes these denominators 0 -> the vertex itself, never NaN) */
    if (vc <= 0.f && d1 >= 0.f && d3 <= 0.f) {
        const f32 dd = d1 - d3;
        if (dd > 1e-12f) madd3(a, ab, d1 / dd, out);
        else memcpy(out, a, 12);
        return;
    }
    sub3(p, c, cp);
    const f32 d5 = dot3(ab, cp), d6 = dot3(ac, cp);
    if (d6 >= 0.f && d5 <= d6) { memcpy(out, c, 12); return; }
    const f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0.f && d2 >= 0.f && d6 <= 0.f) {
        const f32 dd = d2 - d6;
        if (dd > 1e-12f) madd3(a, ac, d2 / dd, out);
        else memcpy(out, a, 12);
        return;
    }
    const f32 va = d3 * d6 - d5 * d4;
    if (va <= 0.f && d4 - d3 >= 0.f && d5 - d6 >= 0.f) {
        f32 bc[3];
        sub3(c, b, bc);
        const f32 dd = (d4 - d3) + (d5 - d6);
        if (dd > 1e-12f) madd3(b, bc, (d4 - d3) / dd, out);
        else memcpy(out, b, 12);
        return;
    }
    const f32 sum = va + vb + vc;
    if (!(fabsf(sum) > 1e-20f)) { memcpy(out, a, 12); return; } /* zero-area (collinear) triangle */
    const f32 den = 1.f / sum;
    madd3(a, ab, vb * den, out);
    madd3(out, ac, vc * den, out);
}
/* Ericson 5.1.9: segments p1q1, p2q2; their nearest points and the parameter on the first. Returns the squared distance. */
static f32 closest_seg_seg(const f32 *p1, const f32 *q1, const f32 *p2, const f32 *q2, f32 *c1, f32 *c2, f32 *ps) {
    f32 d1[3], d2[3], rr[3], s = 0.f, t = 0.f;
    sub3(q1, p1, d1), sub3(q2, p2, d2), sub3(p1, p2, rr);
    const f32 a = dot3(d1, d1), e = dot3(d2, d2), f = dot3(d2, rr);
    if (a <= 1e-10f && e <= 1e-10f) {
    } else if (a <= 1e-10f) {
        t = clampf(f / e, 0.f, 1.f);
    } else {
        const f32 c = dot3(d1, rr);
        if (e <= 1e-10f) s = clampf(-c / a, 0.f, 1.f);
        else {
            const f32 b = dot3(d1, d2), den = a * e - b * b;
            s = den > 1e-10f ? clampf((b * f - c * e) / den, 0.f, 1.f) : 0.f;
            t = (b * s + f) / e;
            if (t < 0.f) t = 0.f, s = clampf(-c / a, 0.f, 1.f);
            else if (t > 1.f) t = 1.f, s = clampf((b - c) / a, 0.f, 1.f);
        }
    }
    madd3(p1, d1, s, c1);
    madd3(p2, d2, t, c2);
    *ps = s;
    f32 d[3];
    sub3(c1, c2, d);
    return dot3(d, d);
}

/* the capsule's axis in the world now */
static void ends(const OskRagBody *b, f32 *a, f32 *c) {
    f32 t[3];
    qrot(b->q, b->ball[0], t);
    for (int k = 0; k < 3; k++) a[k] = b->x[k] + t[k];
    if (b->balls < 2) { memcpy(c, a, 12); return; }
    qrot(b->q, b->ball[1], t);
    for (int k = 0; k < 3; k++) c[k] = b->x[k] + t[k];
}

/* an impulse J at world point p on b */
static void impulse(OskRagBody *b, const f32 *p, const f32 *J) {
    f32 rr[3], L[3];
    sub3(p, b->x, rr);
    cross3(rr, J, L);
    for (int k = 0; k < 3; k++) b->v[k] += J[k] * b->im, b->w[k] += L[k] * b->ii;
}

int osk_ragdoll_nearest(const OskRagdoll *r, const f32 at[3]) {
    int best = -1;
    f32 bd = 1e30f;
    for (u32 i = 0; i < r->n; i++) {
        f32 a[3], c[3], p[3], q[3], s;
        ends(&r->b[i], a, c);
        const f32 d = sqrtf(closest_seg_seg(a, c, at, at, p, q, &s)) - r->b[i].r;
        if (d < bd) bd = d, best = (int)i;
    }
    return best;
}
void osk_ragdoll_blow(OskRagdoll *r, const f32 at[3], const f32 J[3]) {
    const int i = osk_ragdoll_nearest(r, at);
    if (i < 0) return;
    OskRagBody *b = &r->b[i];
    f32 a[3], c[3], p[3], q[3], s;
    ends(b, a, c);
    closest_seg_seg(a, c, at, at, p, q, &s); /* on its axis: a blow through the middle does not spin it wildly */
    for (int k = 0; k < 3; k++) p[k] = p[k] * 0.5f + at[k] * 0.5f;
    if (i > 0) {
        /* Split impact 50% hit limb + 50% pelvis COM so light arms/heads don't launch bodies at unrealistic speeds. */
        const f32 Jh[3] = {J[0] * 0.5f, J[1] * 0.5f, J[2] * 0.5f};
        impulse(b, p, Jh);
        impulse(&r->b[0], r->b[0].x, Jh);
    } else {
        impulse(b, p, J);
    }
}

/* A solid capsule's moment of inertia across its axis, for a mass of 1: what the game's own ragdolls have (skeleton.hkx: a thigh
 * 96, the chest 81). Without the caps out at its ends the limbs weighed half of that against a turn. */
static f32 capsule_inertia(f32 r, f32 len) {
    const f32 vc = len, vs = 4.f / 3.f * r; /* volumes over pi r^2 */
    return (vc * (len * len / 12.f + r * r / 4.f) + vs * (0.4f * r * r + len * len / 4.f + 0.375f * len * r)) / (vc + vs);
}
int osk_ragdoll_start(OskRagdoll *r, const OskRagdollBody *def, u32 count, const OskAnimSkeleton *skel,
                      const OskAnimMat34 *model, const f32 world[12], const OskRagdollMotion *mo) {
    memset(r, 0, offsetof(OskRagdoll, local));
    if (!count || count > OSK_RAGDOLL_MAX_BODIES || skel->bone_count > OSK_RAGDOLL_BONES) return 0;
    r->def = def;
    r->n = count;
    r->bones = skel->bone_count;
    memset(r->body_of, -1, sizeof r->body_of);
    const f32 ws = sqrtf(world[0] * world[0] + world[4] * world[4] + world[8] * world[8]);
    const int hist = mo && mo->prev && mo->dt > 0.004f && mo->dt < 0.25f;
    for (u32 i = 0; i < count; i++) {
        const OskRagdollBody *d = &def[i];
        OskRagBody *b = &r->b[i];
        const int bone = osk_anim_skeleton_find(skel, d->bone);
        if (bone < 0 || d->parent >= (s16)i) return 0;
        b->bone = (s16)bone;
        b->parent = d->parent;
        r->body_of[bone] = (s8)i;
        f32 m[12], R[9], c[3];
        mul34(world, model[bone], m);
        const f32 s = sqrtf(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
        if (!(s > 1e-4f) || !(ws > 1e-4f)) return 0;
        for (int k = 0; k < 9; k++) R[k] = m[(k / 3) * 4 + k % 3] / s;
        mat_to_q(R, b->q);
        b->scale = s / ws;
        for (int k = 0; k < 3; k++) {
            b->com[k] = d->com[k] * s;
            b->ball[0][k] = (d->a[k] - d->com[k]) * s;
            b->ball[1][k] = (d->b[k] - d->com[k]) * s;
            b->jc[k] = (d->joint_child[k] - d->com[k]) * s;
        }
        b->r = d->radius * s;
        qrot(b->q, b->com, c);
        for (int k = 0; k < 3; k++) b->x[k] = m[k * 4 + 3] + c[k], b->v[k] = mo ? mo->vel[k] : 0.f;
        if (hist) { /* the speed it had in the animation: where its bone was a moment ago */
            f32 pm[12], pR[9], pq[4], pc[3];
            mul34(mo->prev_world, mo->prev[i], pm);
            const f32 ps = sqrtf(pm[0] * pm[0] + pm[4] * pm[4] + pm[8] * pm[8]);
            if (ps > 1e-4f) {
                for (int k = 0; k < 9; k++) pR[k] = pm[(k / 3) * 4 + k % 3] / ps;
                mat_to_q(pR, pq);
                qrot(pq, b->com, pc);
                for (int k = 0; k < 3; k++) b->v[k] += (b->x[k] - pm[k * 4 + 3] - pc[k]) / mo->dt;
                /* q * conj(pq) */
                const f32 *q = b->q, *p = pq;
                const f32 dw = q[3] * p[3] + q[0] * p[0] + q[1] * p[1] + q[2] * p[2];
                const f32 dq[3] = {-q[3] * p[0] + q[0] * p[3] - q[1] * p[2] + q[2] * p[1], -q[3] * p[1] + q[1] * p[3] - q[2] * p[0] + q[0] * p[2],
                                   -q[3] * p[2] + q[2] * p[3] - q[0] * p[1] + q[1] * p[0]};
                const f32 k2 = (dw < 0.f ? -2.f : 2.f) / mo->dt;
                for (int k = 0; k < 3; k++) b->w[k] = dq[k] * k2;
            }
        }
        if (b->parent >= 0) {
            const f32 ps = r->b[b->parent].scale * ws;
            for (int k = 0; k < 3; k++) b->jp[k] = (d->joint_parent[k] - def[b->parent].com[k]) * ps;
        }
        f32 ab[3] = {b->ball[1][0] - b->ball[0][0], b->ball[1][1] - b->ball[0][1], b->ball[1][2] - b->ball[0][2]};
        const f32 len = sqrtf(dot3(ab, ab));
        b->balls = len > b->r ? 2 : 1;
        if (b->balls == 1) for (int k = 0; k < 3; k++) b->ball[0][k] += ab[k] * 0.5f;
        {   /* the centre of mass may sit off the capsule's middle: half the length from it to the farther end */
            const f32 e0 = sqrtf(dot3(b->ball[0], b->ball[0])), e1 = b->balls == 2 ? sqrtf(dot3(b->ball[1], b->ball[1])) : e0;
            b->half = (e0 > e1 ? e0 : e1) + b->r;
        }
        const f32 mass = d->mass > 0.5f ? d->mass : 0.5f, jl = sqrtf(dot3(b->jc, b->jc));
        b->im = 1.f / mass;
        /* about the middle, from its size; a light body on a long arm would spin wild */
        const f32 R2 = capsule_inertia(b->r, len);
        b->ii = 1.f / (mass * (R2 > jl * jl * 0.25f ? R2 : jl * jl * 0.25f));
    }
    if (hist) { /* the limbs keep what they did, within reason (a blend's jump is no throw) */
        const f32 *v0 = r->b[0].v;
        for (u32 i = 0; i < count; i++) {
            OskRagBody *b = &r->b[i];
            f32 dv[3] = {b->v[0] - v0[0], b->v[1] - v0[1], b->v[2] - v0[2]};
            const f32 l = sqrtf(dot3(dv, dv)), w = sqrtf(dot3(b->w, b->w));
            if (i && l > 500.f) for (int k = 0; k < 3; k++) b->v[k] = v0[k] + dv[k] * 500.f / l;
            if (w > 12.f) for (int k = 0; k < 3; k++) b->w[k] *= 12.f / w;
        }
        f32 sp = sqrtf(dot3(r->b[0].v, r->b[0].v));
        if (sp > 1200.f) for (u32 i = 0; i < count; i++) for (int k = 0; k < 3; k++) r->b[i].v[k] *= 1200.f / sp;
    }
    if (mo && dot3(mo->blow, mo->blow) > 1e-6f) osk_ragdoll_blow(r, mo->blow_at, mo->blow);
    memcpy(r->safe, r->b[0].x, sizeof r->safe);
    /* limbs that may meet: not joined, not touching in the pose it died in (a hand on a hip stays where it is) */
    for (u32 i = 0; i < count; i++)
        for (u32 j = i + 1; j < count && r->npair < OSK_RAG_PAIRS; j++) {
            const OskRagBody *a = &r->b[i], *b = &r->b[j];
            if (b->parent == (s16)i || a->parent == (s16)j || (a->parent >= 0 && a->parent == b->parent)) continue;
            if (b->parent >= 0 && r->b[b->parent].parent == (s16)i) continue; /* two joints apart: they always touch */
            f32 a0[3], a1[3], b0[3], b1[3], p[3], q[3], s;
            ends(a, a0, a1);
            ends(b, b0, b1);
            const f32 rs = a->r + b->r + 2.f;
            if (closest_seg_seg(a0, a1, b0, b1, p, q, &s) < rs * rs) continue;
            r->pair[r->npair][0] = (u8)i, r->pair[r->npair][1] = (u8)j;
            r->npair++;
        }
    for (u32 i = 0; i < skel->bone_count; i++) {
        const s16 p = skel->parent[i];
        if (p < 0) memcpy(r->local[i], model[i], sizeof r->local[i]);
        else {
            f32 inv[12];
            inv34(model[p], inv);
            mul34(inv, model[i], r->local[i]);
        }
    }
    return 1;
}

int osk_ragdoll_poses_ok(const void *poses, u32 size) {
    const OskRagdollPosesHeader *h = (const OskRagdollPosesHeader *)poses;
    if (!h || size < sizeof *h || h->magic != OSK_RAGDOLL_POSES_MAGIC || h->version != OSK_RAGDOLL_POSES_VERSION) return 0;
    if (sizeof *h + (u64)h->skel_count * sizeof(OskRagdollPoseSkel) + (u64)h->bone_count * 4u + (u64)h->pose_count * sizeof(OskRagdollPose) +
        (u64)h->rot_count * 6u > size) return 0;
    const OskRagdollPoseSkel *sk = (const OskRagdollPoseSkel *)(h + 1);
    const OskRagdollPose *p = (const OskRagdollPose *)((const u32 *)(sk + h->skel_count) + h->bone_count);
    for (u32 i = 0; i < h->skel_count; i++)
        if (!sk[i].bone_count || (u32)sk[i].bone_first + sk[i].bone_count > h->bone_count) return 0;
    for (u32 i = 0; i < h->pose_count; i++)
        if ((u64)p[i].rot_first + p[i].rot_count > h->rot_count || (p[i].skel != OSK_RAGDOLL_POSE_OWN && p[i].skel >= h->skel_count)) return 0;
    return 1;
}
int osk_ragdoll_lay(const void *poses, u32 ref, u64 skel_key, const OskAnimSkeleton *skel, const f32 at[3], OskAnimMat34 *model) {
    const OskRagdollPosesHeader *h = (const OskRagdollPosesHeader *)poses;
    if (!h || !skel->bone_count || skel->bone_count > OSK_RAGDOLL_BONES) return 0;
    const OskRagdollPoseSkel *sk = (const OskRagdollPoseSkel *)(h + 1);
    const u32 *bones = (const u32 *)(sk + h->skel_count);
    const OskRagdollPose *ps = (const OskRagdollPose *)(bones + h->bone_count);
    const s16 *rot = (const s16 *)(ps + h->pose_count);
    u32 lo = 0, hi = h->pose_count;
    while (lo < hi) {
        const u32 m = (lo + hi) / 2;
        if (ps[m].ref < ref) lo = m + 1;
        else hi = m;
    }
    if (lo >= h->pose_count || ps[lo].ref != ref) return 0;
    const OskRagdollPose *p = &ps[lo];
    const OskRagdollPoseSkel *of = NULL;
    if (p->skel != OSK_RAGDOLL_POSE_OWN) of = &sk[p->skel];
    else
        for (u32 i = 0; i < h->skel_count && !of; i++)
            if (sk[i].skel_key == skel_key && sk[i].plain) of = &sk[i];
    /* (one row more: what the creature is moved about with) */
    if (!of || p->rot_count < of->bone_count || p->rot_count > of->bone_count + 1u) return 0;
    s16 row[OSK_RAGDOLL_BONES]; /* bone -> its turn in the pose */
    u8 above[OSK_RAGDOLL_BONES] = {0}; /* bones with a turned one under them: in their rest place, as the pose was made */
    memset(row, -1, sizeof row);
    s16 root = -1;
    for (u32 i = 0; i < of->bone_count; i++) {
        const int b = osk_anim_skeleton_find(skel, bones[of->bone_first + i]);
        if (b < 0) {
            if (!i) return 0;
            continue; /* (a tail this one has not) */
        }
        row[b] = (s16)i;
        if (!i) root = (s16)b;
        for (int k = b, n = 0; k >= 0 && n < OSK_RAGDOLL_BONES; k = skel->parent[k], n++) above[k] = 1;
    }
    f32 was_inv[12] = {0}, was[OSK_RAGDOLL_BONES][12];
    for (u32 i = 0; i < skel->bone_count; i++) memcpy(was[i], model[i], sizeof was[i]);
    const u32 st = skel->bone_stride;
    for (u32 i = 0; i < skel->bone_count; i++) {
        const s16 pa = skel->parent[i];
        f32 l[12];
        if (!above[i] && pa >= 0) {
            inv34(was[pa], was_inv);
            mul34(was_inv, was[i], l);
        } else if (!above[i]) {
            memcpy(l, was[i], sizeof l);
        } else {
            const f32 *b = skel->bind;
            f32 q[4] = {b[i], b[st + i], b[2 * st + i], b[3 * st + i]}, m[9];
            const f32 t[3] = {b[4 * st + i], b[5 * st + i], b[6 * st + i]}, s = b[7 * st + i];
            if (row[i] >= 0) {
                const s16 *r = &rot[(p->rot_first + (u32)row[i]) * 3u];
                for (int k = 0; k < 3; k++) q[k] = (f32)r[k] / 32767.f;
                const f32 w2 = 1.f - dot3(q, q);
                q[3] = w2 > 0.f ? sqrtf(w2) : 0.f;
            }
            q_to_mat(q, m);
            for (int k = 0; k < 3; k++) l[k * 4] = m[k * 3] * s, l[k * 4 + 1] = m[k * 3 + 1] * s, l[k * 4 + 2] = m[k * 3 + 2] * s, l[k * 4 + 3] = t[k];
        }
        if (pa >= 0 && (s16)i != root) mul34(model[pa], l, model[i]);
        else memcpy(model[i], l, sizeof l);
        if ((s16)i == root) for (int k = 0; k < 3; k++) model[i][k * 4 + 3] = at[k];
    }
    return 1;
}

/* Two bodies (either NULL) meet at x + ra / rb: moved so that the gap d (from a's point to b's) closes. */
static void pull(OskRagBody *a, const f32 *ra, OskRagBody *b, const f32 *rb, const f32 *d) {
    f32 n[3] = {d[0], d[1], d[2]}, ca[3] = {0}, cb[3] = {0};
    const f32 c = norm3(n);
    if (c < 1e-5f) return;
    f32 w = 0.f;
    if (a) cross3(ra, n, ca), w += a->im + dot3(ca, ca) * a->ii;
    if (b) cross3(rb, n, cb), w += b->im + dot3(cb, cb) * b->ii;
    if (w <= 0.f) return;
    const f32 l = c / w;
    if (a) {
        for (int k = 0; k < 3; k++) a->x[k] += n[k] * l * a->im;
        qturn(a->q, ca[0] * l * a->ii, ca[1] * l * a->ii, ca[2] * l * a->ii);
    }
    if (b) {
        for (int k = 0; k < 3; k++) b->x[k] -= n[k] * l * b->im;
        qturn(b->q, -cb[0] * l * b->ii, -cb[1] * l * b->ii, -cb[2] * l * b->ii);
    }
}
/* a turned towards d, b away from it (d: axis * angle that would line a up with b) */
static void twist(OskRagBody *a, OskRagBody *b, const f32 *d) {
    const f32 w = a->ii + b->ii;
    if (w <= 0.f) return;
    const f32 ka = a->ii / w, kb = -b->ii / w;
    qturn(a->q, d[0] * ka, d[1] * ka, d[2] * ka);
    qturn(b->q, d[0] * kb, d[1] * kb, d[2] * kb);
}
/* The angle from na (on a) to nb (on b) about n stays within lo..hi. */
static void limit(OskRagBody *a, OskRagBody *b, const f32 *n, const f32 *na, const f32 *nb, f32 lo, f32 hi) {
    f32 c[3];
    cross3(na, nb, c);
    const f32 phi = atan2f(dot3(c, n), dot3(na, nb));
    f32 over = phi < lo ? phi - lo : phi > hi ? phi - hi : 0.f;
    if (over == 0.f) return;
    /* the nearer way round */
    if (over < 0.f && phi + 6.28319f - hi < -over) over = phi + 6.28319f - hi;
    else if (over > 0.f && lo - (phi - 6.28319f) < over) over = phi - 6.28319f - lo;
    over = over > 0.3f ? 0.3f : over < -0.3f ? -0.3f : over; /* no faster than a limb can be thrown */
    const f32 d[3] = {n[0] * over, n[1] * over, n[2] * over};
    twist(a, b, d);
}

static void joint(OskRagdoll *r, u32 i) {
    const OskRagdollBody *d = &r->def[i];
    OskRagBody *c = &r->b[i], *p = &r->b[c->parent];
    f32 rp[3], rc[3], g[3];
    if (d->joint == OSK_RAGJ_HINGE || d->joint == OSK_RAGJ_LIMITED) {
        f32 ap[3], ac[3], pp[3], pc[3];
        qrot(p->q, d->axis_parent, ap);
        qrot(c->q, d->axis_child, ac);
        if (d->joint == OSK_RAGJ_HINGE) {
            f32 e[3];
            cross3(ap, ac, e);
            if (dot3(ap, ac) < 0.f) norm3(e);
            twist(p, c, e);
            qrot(p->q, d->axis_parent, ap);
            qrot(p->q, d->perp_parent, pp);
            qrot(c->q, d->perp_child, pc);
            const f32 k = dot3(pc, ap);
            for (int j = 0; j < 3; j++) pc[j] -= ap[j] * k;
            limit(p, c, ap, pp, pc, d->limit[0], d->limit[1]);
        } else {
            f32 e[3];
            cross3(ap, ac, e); /* the cone */
            if (norm3(e) > 1e-5f) limit(p, c, e, ap, ac, -d->limit[0], d->limit[0]);
            qrot(c->q, d->axis_child, ac); /* the plane */
            qrot(p->q, d->perp_parent, pp);
            f32 s = dot3(ac, pp);
            s = s < -1.f ? -1.f : s > 1.f ? 1.f : s;
            const f32 phi = asinf(s), want = phi < d->limit[1] ? d->limit[1] : phi > d->limit[2] ? d->limit[2] : phi;
            if (want != phi) {
                cross3(pp, ac, e);
                if (norm3(e) > 1e-5f) {
                    f32 k = want - phi;
                    k = k > 0.3f ? 0.3f : k < -0.3f ? -0.3f : k; /* the angle between pp and ac is 90 deg - phi */
                    const f32 dd[3] = {e[0] * k, e[1] * k, e[2] * k};
                    twist(c, p, (const f32[3]){-dd[0], -dd[1], -dd[2]});
                }
            }
            qrot(p->q, d->axis_parent, ap); /* round its own axis */
            qrot(c->q, d->axis_child, ac);
            f32 n[3] = {ap[0] + ac[0], ap[1] + ac[1], ap[2] + ac[2]};
            if (norm3(n) > 0.2f) {
                qrot(p->q, d->perp_parent, pp);
                qrot(c->q, d->perp_child, pc);
                const f32 kp = dot3(pp, n), kc = dot3(pc, n);
                for (int j = 0; j < 3; j++) pp[j] -= n[j] * kp, pc[j] -= n[j] * kc;
                if (norm3(pp) > 0.1f && norm3(pc) > 0.1f) limit(p, c, n, pp, pc, d->limit[3] - 0.2f, d->limit[4] + 0.2f);
            }
        }
    }
    qrot(p->q, c->jp, rp);
    qrot(c->q, c->jc, rc);
    for (int k = 0; k < 3; k++) g[k] = c->x[k] + rc[k] - p->x[k] - rp[k];
    pull(p, rp, c, rc, g);
}

/* ---------------------------------------------------------------- the world */
/* One contact plane on b: its axis point P (world) is nearest C on a triangle (face normal fn, terrain or not). */
static void add_contact(OskRagBody *b, const f32 *P, const f32 *C, const f32 *fn, int terrain, f32 dist) {
    f32 n[3];
    sub3(P, C, n);
    const f32 l = sqrtf(dot3(n, n));
    if (l > 1e-3f) for (int k = 0; k < 3; k++) n[k] /= l;
    else { /* on the triangle (sunk to its axis): out the way the centre of mass is */
        f32 to[3];
        sub3(b->x, C, to);
        const f32 s = dot3(to, fn) < 0.f ? -1.f : 1.f;
        for (int k = 0; k < 3; k++) n[k] = fn[k] * s;
    }
    /* the land is one-sided: what is under it came through and goes back up; so is a floor (a face up, by its winding) a
     * little under which the capsule lies (a deep one is a ceiling over it). Under it: the nearest point of the face is
     * straight above, not on its edge (beside a block, below its top's plane, is not under its top: Helgen's beheaded
     * body, propped on the block's end, went up onto it) */
    if (dot3(n, fn) < 0.f && (terrain || (fn[2] > FLOOR_NZ && dot3(n, fn) < -FLOOR_UNDER &&
                                          dot3(P, fn) - dot3(C, fn) > -(b->r + FLOOR_SINK))))
        memcpy(n, fn, 12), dist = -dist;
    OskRagContact c;
    memcpy(c.n, n, 12);
    c.d = dot3(n, C);
    f32 rel[3], iq[4] = {-b->q[0], -b->q[1], -b->q[2], b->q[3]};
    sub3(P, b->x, rel);
    qrot(iq, rel, c.l);
    for (u32 k = 0; k < b->nc; k++) { /* the same plane again (a neighbouring triangle) */
        const OskRagContact *o = &b->c[k];
        f32 dl[3];
        sub3(o->l, c.l, dl);
        if (dot3(o->n, n) > 0.98f && fabsf(o->d - c.d) < 0.5f && dot3(dl, dl) < 4.f) return;
    }
    if (b->nc < OSK_RAG_CONTACTS) { b->c[b->nc++] = c; return; }
    /* full: it replaces the one farthest off */
    u32 worst = 0;
    f32 wd = -1e30f;
    for (u32 k = 0; k < b->nc; k++) {
        f32 p[3];
        qrot(b->q, b->c[k].l, p);
        for (int j = 0; j < 3; j++) p[j] += b->x[j];
        const f32 sep = dot3(b->c[k].n, p) - b->c[k].d;
        if (sep > wd) wd = sep, worst = k;
    }
    if (dist < wd) b->c[worst] = c;
}

/* Once a frame: the triangles about the body, and each capsule's contact planes with them. */
static void find_contacts(OskRagdoll *r, const OskCollisionWorld *col, f32 frame_dt) {
    OskColTri tri[OSK_RAG_TRIS];
    f32 tn[OSK_RAG_TRIS][3], td[OSK_RAG_TRIS], tmn[OSK_RAG_TRIS][3], tmx[OSK_RAG_TRIS][3];
    f32 e[OSK_RAGDOLL_MAX_BODIES][2][3], bmn[OSK_RAGDOLL_MAX_BODIES][3], bmx[OSK_RAGDOLL_MAX_BODIES][3], reach[OSK_RAGDOLL_MAX_BODIES];
    f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 i = 0; i < r->n; i++) {
        OskRagBody *b = &r->b[i];
        b->nc = 0;
        ends(b, e[i][0], e[i][1]);
        reach[i] = b->r + SPEC + sqrtf(dot3(b->v, b->v)) * frame_dt + sqrtf(dot3(b->w, b->w)) * frame_dt * b->half;
        for (int k = 0; k < 3; k++) {
            const f32 lo = e[i][0][k] < e[i][1][k] ? e[i][0][k] : e[i][1][k], hi = e[i][0][k] < e[i][1][k] ? e[i][1][k] : e[i][0][k];
            bmn[i][k] = lo - reach[i], bmx[i][k] = hi + reach[i];
            if (bmn[i][k] < mn[k]) mn[k] = bmn[i][k];
            if (bmx[i][k] > mx[k]) mx[k] = bmx[i][k];
        }
    }
    u32 nt = osk_collision_gather(col, mn, mx, tri, OSK_RAG_TRIS);
    /* more about the whole body than it holds (a big body, a cluttered place): each capsule gathers its own */
    const int each = nt == OSK_RAG_TRIS;
    r->st.tris = nt;
    u32 total = 0;
    for (u32 i = 0; i < r->n; i++) {
        OskRagBody *b = &r->b[i];
        if (each || i == 0) {
            if (each) nt = osk_collision_gather(col, bmn[i], bmx[i], tri, OSK_RAG_TRIS), r->st.tris += nt;
            for (u32 t = 0; t < nt; t++) {
                const f32 *a = tri[t].v[0], *bb = tri[t].v[1], *c = tri[t].v[2];
                f32 ab[3], ac[3];
                sub3(bb, a, ab), sub3(c, a, ac);
                cross3(ab, ac, tn[t]);
                norm3(tn[t]);
                if (tri[t].owner == OSK_COL_OWNER_NONE && !tri[t].shape && tn[t][2] < 0.f) for (int k = 0; k < 3; k++) tn[t][k] = -tn[t][k];
                td[t] = dot3(a, tn[t]);
                for (int k = 0; k < 3; k++) {
                    tmn[t][k] = a[k] < bb[k] ? (a[k] < c[k] ? a[k] : c[k]) : (bb[k] < c[k] ? bb[k] : c[k]);
                    tmx[t][k] = a[k] > bb[k] ? (a[k] > c[k] ? a[k] : c[k]) : (bb[k] > c[k] ? bb[k] : c[k]);
                }
            }
        }
        const f32 *A = e[i][0], *B = e[i][1];
        const f32 ri = reach[i];
        for (u32 t = 0; t < nt; t++) {
            if (tmn[t][0] > bmx[i][0] || tmx[t][0] < bmn[i][0] || tmn[t][1] > bmx[i][1] || tmx[t][1] < bmn[i][1] ||
                tmn[t][2] > bmx[i][2] || tmx[t][2] < bmn[i][2])
                continue;
            /* Exact signed-plane distance reject: if the entire segment lies strictly farther than reach from the
             * triangle's supporting plane, no point on the segment can be within reach of the triangle (0 false rejects). */
            const f32 sa = dot3(A, tn[t]) - td[t];
            const f32 sb = b->balls == 2 ? dot3(B, tn[t]) - td[t] : sa;
            if ((sa >= ri && sb >= ri) || (sa <= -ri && sb <= -ri)) continue;
            const f32 *ta = tri[t].v[0], *tb = tri[t].v[1], *tc = tri[t].v[2];
            const int terrain = tri[t].owner == OSK_COL_OWNER_NONE && !tri[t].shape;
            f32 cA[3], d[3];
            closest_on_tri(A, ta, tb, tc, cA);
            sub3(A, cA, d);
            const f32 dA = sqrtf(dot3(d, d));
            f32 dB = dA, cB[3];
            if (b->balls == 2) {
                if (fabsf(sb) >= ri) dB = fabsf(sb); /* (it is no nearer than the plane) */
                else {
                    closest_on_tri(B, ta, tb, tc, cB);
                    sub3(B, cB, d);
                    dB = sqrtf(dot3(d, d));
                }
            }
            /* the axis crossing the face, or passing nearer an edge than either end */
            f32 best = 1e30f, P[3], C[3];
            /* (all of it is at least as far as the plane from its nearer end: when that end is over the face, no edge is nearer) */
            const int crosses = (sa < 0.f) != (sb < 0.f);
            if (b->balls == 2 && (crosses || fminf(fabsf(sa), fabsf(sb)) < fminf(ri, (dA < dB ? dA : dB) - 0.5f))) {
                if (crosses) {
                    const f32 k = sa / (sa - sb);
                    f32 X[3], cX[3];
                    for (int j = 0; j < 3; j++) X[j] = A[j] + (B[j] - A[j]) * k;
                    closest_on_tri(X, ta, tb, tc, cX);
                    sub3(X, cX, d);
                    if (dot3(d, d) < 1e-4f) best = 0.f, memcpy(P, X, 12), memcpy(C, cX, 12);
                }
                const f32 *edge[3][2] = {{ta, tb}, {tb, tc}, {tc, ta}};
                for (int k = 0; k < 3 && best > 0.f; k++) {
                    f32 p[3], q[3], s;
                    const f32 d2 = closest_seg_seg(A, B, edge[k][0], edge[k][1], p, q, &s);
                    if (s > 0.01f && s < 0.99f && d2 < best * best) best = sqrtf(d2), memcpy(P, p, 12), memcpy(C, q, 12);
                }
            }
            if (dA < ri) add_contact(b, A, cA, tn[t], terrain, dA);
            if (b->balls == 2 && dB < ri) add_contact(b, B, cB, tn[t], terrain, dB);
            if (best < ri && best < (dA < dB ? dA : dB) - 0.5f) add_contact(b, P, C, tn[t], terrain, best);
        }
        total += b->nc;
    }
    r->st.contacts = total;
}

/* Each substep: out of the planes it sank into, and held where it touches (then out once more: holding one point turns
 * the body, which may press another into its plane). */
static void contact(OskRagBody *b, f32 mu) { /* mu 0: pushed out only */
    for (u32 k = 0; k < b->nc; k++) {
        const OskRagContact *c = &b->c[k];
        f32 rl[3];
        qrot(b->q, c->l, rl);
        const f32 p[3] = {b->x[0] + rl[0], b->x[1] + rl[1], b->x[2] + rl[2]};
        f32 in = c->d + b->r - dot3(c->n, p);
        if (in <= 0.f) continue;
        if (in > PUSH_MAX) in = PUSH_MAX;
        b->touch |= (u8)(1u << k);
        const f32 up[3] = {c->n[0] * in, c->n[1] * in, c->n[2] * in};
        f32 arm[3] = {rl[0] - c->n[0] * b->r, rl[1] - c->n[1] * b->r, rl[2] - c->n[2] * b->r};
        pull(b, arm, NULL, NULL, up);
        if (mu <= 0.f) continue;
        /* friction: where the touching point has slid since the substep began, held back by no more than mu * push */
        f32 la[3], was[3], iq[4] = {-b->q[0], -b->q[1], -b->q[2], b->q[3]}, sl[3];
        qrot(b->q, c->l, rl);
        for (int j = 0; j < 3; j++) arm[j] = rl[j] - c->n[j] * b->r;
        qrot(iq, arm, la);
        qrot(b->pq, la, was);
        for (int j = 0; j < 3; j++) sl[j] = b->px[j] + was[j] - b->x[j] - arm[j];
        const f32 nn = dot3(sl, c->n);
        for (int j = 0; j < 3; j++) sl[j] -= c->n[j] * nn;
        /* (a body at rest is held: the joints' small tugs do not make it creep) */
        const f32 l = sqrtf(dot3(sl, sl)), most = mu * in > HOLD ? mu * in : HOLD;
        if (l < 1e-6f) continue;
        if (l > most) for (int j = 0; j < 3; j++) sl[j] *= most / l;
        pull(b, arm, NULL, NULL, sl);
    }
}

/* Limbs do not pass through each other. */
static void self_collide(OskRagdoll *r) {
    f32 e[OSK_RAGDOLL_MAX_BODIES][2][3];
    for (u32 i = 0; i < r->n; i++) ends(&r->b[i], e[i][0], e[i][1]);
    for (u32 k = 0; k < r->npair; k++) {
        const u32 i = r->pair[k][0], j = r->pair[k][1];
        OskRagBody *a = &r->b[i], *b = &r->b[j];
        f32 d[3];
        sub3(a->x, b->x, d);
        const f32 far = a->half + b->half;
        if (dot3(d, d) > far * far) continue;
        f32 p[3], q[3], s;
        const f32 rs = a->r + b->r, d2 = closest_seg_seg(e[i][0], e[i][1], e[j][0], e[j][1], p, q, &s);
        if (d2 >= rs * rs || d2 < 1e-8f) continue;
        const f32 l = sqrtf(d2), in = (rs - l) * 0.5f;
        f32 n[3], ra[3], rb[3];
        sub3(p, q, n);
        for (int c = 0; c < 3; c++) n[c] /= l;
        for (int c = 0; c < 3; c++) ra[c] = p[c] - n[c] * a->r - a->x[c], rb[c] = q[c] + n[c] * b->r - b->x[c];
        const f32 g[3] = {n[0] * in, n[1] * in, n[2] * in};
        pull(a, ra, b, rb, g);
        r->st.pairs++;
    }
}

f32 osk_ragdoll_mass(const OskRagdoll *r) {
    f32 m = 0.f;
    for (u32 i = 0; i < r->n; i++) m += r->b[i].im > 0.f ? 1.f / r->b[i].im : 0.f;
    return m;
}
void osk_ragdoll_hold(OskRagdoll *r, const f32 at[3], const f32 to[3]) {
    if (!to) { r->pull_body = 0; return; }
    if (at) {
        const int i = osk_ragdoll_nearest(r, at);
        if (i < 0) return;
        const OskRagBody *b = &r->b[i];
        const f32 iq[4] = {-b->q[0], -b->q[1], -b->q[2], b->q[3]};
        f32 a[3], c[3], p[3], q[3], s, d[3];
        ends(b, a, c);
        closest_seg_seg(a, c, at, at, p, q, &s); /* on the limb, not in the air beside it */
        sub3(p, b->x, d);
        qrot(iq, d, r->pull_at);
        r->pull_body = (u8)(i + 1);
        /* the hand has the whole body's weight to move, by the limb it holds: with the limb's own share alone the ground's
         * friction on the rest won, and the body stayed */
        const f32 m = osk_ragdoll_mass(r);
        r->pull_most = OSK_PULL_FORCE * osk_pull_scale(m) * m * b->im;
    }
    memcpy(r->pull_to, to, sizeof r->pull_to);
    r->still = 0.f;
    if (r->t > 1.f) r->t = 1.f; /* (as if it had just fallen: it does not come to rest in a hand) */
}
int osk_ragdoll_held(const OskRagdoll *r, f32 at[3]) {
    if (!r->pull_body) return 0;
    const OskRagBody *b = &r->b[r->pull_body - 1];
    qrot(b->q, r->pull_at, at);
    for (int k = 0; k < 3; k++) at[k] += b->x[k];
    return 1;
}
static void pull_step(const OskRagdoll *r, OskRagBody *b, f32 h) {
    f32 p[3], v[3], d[3], dv[3], J[3], rr[3];
    const f32 k = osk_pull_damp(h);
    qrot(b->q, r->pull_at, rr);
    for (int i = 0; i < 3; i++) b->v[i] *= k, b->w[i] *= k, p[i] = b->x[i] + rr[i], d[i] = r->pull_to[i] - p[i];
    cross3(b->w, rr, v);
    for (int i = 0; i < 3; i++) v[i] += b->v[i];
    osk_pull_step(d, v, r->pull_most, h, dv);
    const f32 l2 = dot3(rr, rr), along = l2 > 1e-4f ? dot3(dv, rr) / l2 : 0.f, m = 1.f / b->im, ma = 1.f / (b->im + b->ii * l2);
    for (int i = 0; i < 3; i++) J[i] = rr[i] * along * m + (dv[i] - rr[i] * along) * ma;
    impulse(b, p, J);
}
int osk_ragdoll_step(OskRagdoll *r, const OskCollisionWorld *col, f32 dt) {
    if (!col) return 0;
    { /* nothing under it (its cell is not loaded, or gone again): it stays where it is until there is */
        const f32 dn[3] = {0.f, 0.f, -1.f}, o[3] = {r->b[0].x[0], r->b[0].x[1], r->b[0].x[2] + 32.f};
        f32 z, n[3];
        OskRayHit h;
        if (!osk_collision_raycast(col, o, dn, 8000.f, &h) && !osk_collision_terrain_height(col, o[0], o[1], &z, n)) {
            r->t += dt;
            return r->t > 8.f;
        }
    }
    if (!(dt > 0.f) || !isfinite(dt)) dt = 0.f; /* (a negative / NaN dt must not reach the u32 cast below) */
    r->carry += dt;
    if (!(r->carry > -SUBSTEP) || !isfinite(r->carry)) r->carry = 0.f; /* (rounding leaves it down to -SUBSTEP / 2) */
    const f32 nsub = r->carry / SUBSTEP + 0.5f;
    u32 n = !(nsub > 0.f) ? 0u : nsub >= (f32)(MAX_SUBSTEPS + 1u) ? (MAX_SUBSTEPS + 1u) : (u32)nsub;
    if (n > MAX_SUBSTEPS) n = MAX_SUBSTEPS, r->carry = 0.f;
    else r->carry -= (f32)n * SUBSTEP;
    r->st.substeps = n, r->st.pairs = 0, r->st.touching = 0;
    if (n) { /* the root first: the way it came must be free (a body thrown through a wall comes back) */
        OskRayHit h;
        OskRagBody *b = &r->b[0];
        f32 d[3] = {b->x[0] - r->safe[0], b->x[1] - r->safe[1], b->x[2] - r->safe[2]};
        const f32 l = norm3(d);
        if (l > 0.01f && osk_collision_raycast(col, r->safe, d, l + 1.f, &h))
            for (int k = 0; k < 3; k++) b->x[k] = h.point[k] + h.normal[k] * (b->r > 4.f ? b->r * 0.5f : 2.f);
        memcpy(r->safe, b->x, sizeof r->safe);
        find_contacts(r, col, (f32)n * SUBSTEP);
    }
    const f32 h = SUBSTEP;
    /* Single water check per step: 0 extra cost outdoors on dry land! */
    f32 water_z = 0.f;
    const int has_water = osk_collision_water_height(col, r->b[0].x, &water_z);
    for (u32 s = 0; s < n; s++) {
        for (u32 i = 0; i < r->n; i++) {
            OskRagBody *b = &r->b[i];
            memcpy(b->px, b->x, sizeof b->px);
            memcpy(b->pq, b->q, sizeof b->pq);
            b->v[2] -= GRAVITY * h;
            if (has_water && b->x[2] - b->r < water_z) {
                const f32 diam = b->r > 0.5f ? 2.f * b->r : 1.f;
                f32 sub = (water_z - (b->x[2] - b->r)) / diam;
                if (sub > 1.f) sub = 1.f;
                /* Torso/pelvis (bodies 0..2) float gently (fBuoyancyMultBody = 1.0); extremities trail slightly (fBuoyancyMultExtremity = -0.3). */
                const f32 bmult = (i <= 2u) ? (1.15f * BUOY_MULT_BODY) : (0.95f + BUOY_MULT_EXTREMITY * 0.5f);
                b->v[2] += GRAVITY * bmult * sub * h;
                const f32 wdrag = fminf(1.f, 4.0f * sub * h);
                const f32 adrag = fminf(1.f, 3.5f * sub * h);
                for (int k = 0; k < 3; k++) {
                    b->v[k] += (s_rag_water_flow[k] - b->v[k]) * wdrag;
                    b->w[k] *= (1.f - adrag);
                }
            }
            if (r->pull_body == i + 1) pull_step(r, b, h);
            for (int k = 0; k < 3; k++) b->x[k] += b->v[k] * h;
            qturn(b->q, b->w[0] * h, b->w[1] * h, b->w[2] * h);
        }
        for (u32 i = 1; i < r->n; i++) joint(r, i);
        for (u32 i = r->n - 1; i > 0; i--) joint(r, i);
        if (r->npair) self_collide(r);
        for (u32 i = 0; i < r->n; i++) contact(&r->b[i], MU + r->grip), contact(&r->b[i], 0.f);
        for (u32 i = 0; i < r->n; i++) {
            OskRagBody *b = &r->b[i];
            const f32 *q = b->q, *p = b->pq;
            for (int k = 0; k < 3; k++) b->v[k] = (b->x[k] - b->px[k]) / h;
            for (u32 t = 0; t < b->nc; t++) { /* pushed out of something is not thrown off it */
                if (!(b->touch & (1u << t))) continue;
                const f32 *pl = b->c[t].n, off = dot3(b->v, pl) - OUT_V;
                if (off > 0.f) for (int k = 0; k < 3; k++) b->v[k] -= pl[k] * off;
            }
            /* q * conj(p) */
            const f32 dw = q[3] * p[3] + q[0] * p[0] + q[1] * p[1] + q[2] * p[2];
            const f32 dq[3] = {-q[3] * p[0] + q[0] * p[3] - q[1] * p[2] + q[2] * p[1], -q[3] * p[1] + q[1] * p[3] - q[2] * p[0] + q[0] * p[2],
                               -q[3] * p[2] + q[2] * p[3] - q[0] * p[1] + q[1] * p[0]};
            const f32 k2 = (dw < 0.f ? -2.f : 2.f) / h;
            for (int k = 0; k < 3; k++) b->w[k] = dq[k] * k2;
            f32 lin = 1.f - LIN_DAMP * h, ang = 1.f - ANG_DAMP * h;
            const f32 sp = dot3(b->v, b->v), ws = dot3(b->w, b->w);
            if (b->touch && sp < REST_V * REST_V) lin -= REST_DAMP * h, ang -= REST_DAMP * h; /* coming to rest on something */
            if (b->touch) r->st.touching++;
            b->touch = 0;
            for (int k = 0; k < 3; k++) b->v[k] *= lin, b->w[k] *= ang;
            if (sp > MAX_V * MAX_V) for (int k = 0; k < 3; k++) b->v[k] *= MAX_V / sqrtf(sp);
            if (ws > MAX_W * MAX_W) for (int k = 0; k < 3; k++) b->w[k] *= MAX_W / sqrtf(ws);
        }
        /* Joint angular friction (Skyrim bhkRagdollConstraint MaxFriction): damp relative parent-child spin. */
        for (u32 i = 1; i < r->n; i++) {
            OskRagBody *c = &r->b[i], *p = &r->b[c->parent];
            const f32 wsum = p->ii + c->ii;
            if (wsum <= 0.f) continue;
            const f32 fk = JOINT_FRIC * h;
            const f32 kp = fk * (p->ii / wsum), kc = fk * (c->ii / wsum);
            for (int j = 0; j < 3; j++) {
                const f32 dw = c->w[j] - p->w[j];
                c->w[j] -= dw * kc;
                p->w[j] += dw * kp;
            }
        }
    }
    r->t += dt;
    f32 v, w;
    osk_ragdoll_speed(r, &v, &w);
    { /* judged on the speeds over the last moments: one twitch of a resting limb does not wake it */
        const f32 k = dt / (dt + 0.15f);
        r->avg_v += (v - r->avg_v) * k, r->avg_w += (w - r->avg_w) * k;
    }
    const f32 k = r->touch ? TOUCH_K : 1.f;
    r->touch = 0;
    r->still = r->avg_v < STILL_V * k && r->avg_w < STILL_W * k ? r->still + dt : 0.f;
    return r->still > STILL_S || r->t > MAX_T || (r->t > CREEP_T && r->avg_v < CREEP_V && r->avg_w < 3.f * STILL_W);
}
int osk_ragdoll_creeps(const OskRagdoll *r) { return r->t > 0.5f && r->avg_v < CREEP_V && r->avg_w < 3.f * STILL_W; }

void osk_ragdoll_speed(const OskRagdoll *r, f32 *v, f32 *w) {
    f32 a = 0.f, c = 0.f;
    for (u32 i = 0; i < r->n; i++) {
        const f32 x = dot3(r->b[i].v, r->b[i].v), y = dot3(r->b[i].w, r->b[i].w);
        if (x > a) a = x;
        if (y > c) c = y;
    }
    *v = sqrtf(a), *w = sqrtf(c);
}

void osk_ragdoll_push(OskRagdoll *r, const f32 vel[3]) {
    for (u32 i = 0; i < r->n; i++)
        for (int k = 0; k < 3; k++) r->b[i].v[k] += vel[k];
    r->still = 0.f;
}

void osk_ragdoll_push_from(OskRagdoll *r, const f32 from[3], f32 speed) {
    for (u32 i = 0; i < r->n; i++) {
        f32 d[3];
        sub3(r->b[i].x, from, d);
        const f32 l = sqrtf(dot3(d, d));
        for (int k = 0; k < 3 && l > 1e-3f; k++) r->b[i].v[k] += d[k] / l * speed;
    }
    r->still = 0.f;
}

void osk_ragdoll_place(const OskRagdoll *r, f32 pos[3]) {
    f32 z = 1e30f;
    for (u32 i = 0; i < r->n; i++) {
        const OskRagBody *b = &r->b[i];
        for (u32 e = 0; e < b->balls; e++) {
            f32 c[3];
            qrot(b->q, b->ball[e], c);
            if (b->x[2] + c[2] - b->r < z) z = b->x[2] + c[2] - b->r;
        }
    }
    pos[0] = r->b[0].x[0], pos[1] = r->b[0].x[1], pos[2] = z;
}

void osk_ragdoll_pose(const OskRagdoll *r, const OskAnimSkeleton *skel, const f32 world[12], OskAnimMat34 *model) {
    f32 inv[12];
    inv34(world, inv);
    const f32 ws = sqrtf(world[0] * world[0] + world[4] * world[4] + world[8] * world[8]);
    /* the root's bones above it (they carry nothing that is seen) go with it */
    for (u32 i = 0; i < r->bones; i++) {
        const s16 p = skel->parent[i];
        const int k = r->body_of[i];
        if (p < 0) memcpy(model[i], r->local[i], sizeof model[i]);
        else mul34(model[p], r->local[i], model[i]);
        if (k < 0) continue;
        const OskRagBody *b = &r->b[k];
        f32 R[9], m[12], c[3], o[12];
        q_to_mat(b->q, R);
        qrot(b->q, b->com, c);
        const f32 s = b->scale * ws;
        for (int j = 0; j < 3; j++) m[j * 4] = R[j * 3] * s, m[j * 4 + 1] = R[j * 3 + 1] * s, m[j * 4 + 2] = R[j * 3 + 2] * s, m[j * 4 + 3] = b->x[j] - c[j];
        mul34(inv, m, o);
        for (int j = 0; j < 3; j++) {
            model[i][j * 4] = o[j * 4], model[i][j * 4 + 1] = o[j * 4 + 1], model[i][j * 4 + 2] = o[j * 4 + 2];
            if (k == 0) model[i][j * 4 + 3] = o[j * 4 + 3];
        }
    }
}

/* ------------------------------------------------------------------ Powered Ragdoll: Flinch, Get-Up & Contacts */

void osk_ragdoll_flinch_trigger(OskRagFlinch *f, s16 bone, const f32 impulse[3], f32 duration) {
    if (!f || !impulse || bone < 0) return;
    f->active = 1;
    f->bone = bone;
    f->t = 0.f;
    f->dur = duration > 0.05f ? duration : 0.28f;
    /* Cap initial impulse velocity so flinch feels snappy (max ~12 units displacement) without detaching limbs. */
    f32 v[3] = {impulse[0], impulse[1], impulse[2]};
    f32 mag = sqrtf(dot3(v, v));
    if (mag > 140.f) {
        const f32 s = 140.f / mag;
        v[0] *= s; v[1] *= s; v[2] *= s;
    }
    for (int k = 0; k < 3; k++) {
        f->vel[k] += v[k];
        if (f->vel[k] > 160.f) f->vel[k] = 160.f;
        else if (f->vel[k] < -160.f) f->vel[k] = -160.f;
    }
}

int osk_ragdoll_flinch_step(OskRagFlinch *f, f32 dt) {
    if (!f || !f->active) return 0;
    if (!(dt > 0.f) || !isfinite(dt)) return 1;
    if (dt > 0.05f) dt = 0.05f;
    /* Critically damped spring back to zero displacement (omega = 22 rad/s). */
    const f32 w = 22.f;
    for (int k = 0; k < 3; k++) {
        const f32 a = -w * w * f->disp[k] - 2.f * w * f->vel[k];
        f->vel[k] += a * dt;
        f->disp[k] += f->vel[k] * dt;
        if (f->disp[k] > 14.f) f->disp[k] = 14.f;
        else if (f->disp[k] < -14.f) f->disp[k] = -14.f;
    }
    f->t += dt;
    const f32 d2 = dot3(f->disp, f->disp), v2 = dot3(f->vel, f->vel);
    if (f->t >= f->dur && d2 < 0.01f && v2 < 1.f) {
        memset(f, 0, sizeof *f);
        return 0;
    }
    return 1;
}

void osk_ragdoll_flinch_apply(const OskRagFlinch *f, const OskAnimSkeleton *skel, OskAnimMat34 *model) {
    if (!f || !f->active || !skel || !model || f->bone < 0 || (u32)f->bone >= skel->bone_count) return;
    u8 mark[OSK_RAGDOLL_BONES];
    const u32 n = skel->bone_count < OSK_RAGDOLL_BONES ? skel->bone_count : OSK_RAGDOLL_BONES;
    memset(mark, 0, n);
    mark[f->bone] = 1;
    for (u32 i = (u32)f->bone; i < n; i++) {
        const s16 p = skel->parent[i];
        if (p >= 0 && (u32)p < n && mark[p]) mark[i] = 1;
        if (!mark[i]) continue;
        model[i][3] += f->disp[0];
        model[i][7] += f->disp[1];
        model[i][11] += f->disp[2];
    }
}

int osk_ragdoll_is_face_up(const OskRagdoll *r) {
    if (!r || !r->n) return 1;
    /* In Skyrim skeleton space, pelvis/chest local +Y is forward (belly/face); transform by body 0 orientation. */
    f32 R[9];
    q_to_mat(r->b[0].q, R);
    /* World Z component of local +Y axis (column 1 = R[1], R[4], R[7]): > 0 means facing up (GetUpFromBack). */
    return R[7] >= 0.f ? 1 : 0;
}

void osk_ragdoll_begin_getup(const OskRagdoll *r, const OskAnimSkeleton *skel, const f32 world[12],
                             f32 blend_duration, OskRagGetUp *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!r || !r->n || !skel || !world) return;
    out->active = 1;
    out->face_up = (u8)osk_ragdoll_is_face_up(r);
    out->t = 0.f;
    out->duration = blend_duration > 0.05f ? blend_duration : 0.75f;
    out->bones = r->bones < OSK_RAGDOLL_BONES ? r->bones : OSK_RAGDOLL_BONES;
    osk_ragdoll_pose(r, skel, world, out->from);
}

int osk_ragdoll_blend_getup(OskRagGetUp *g, OskAnimMat34 *anim_model, u32 bone_count, f32 dt) {
    if (!g || !g->active || !anim_model) return 0;
    if (dt > 0.f && isfinite(dt)) g->t += dt;
    f32 u = g->duration > 1e-4f ? g->t / g->duration : 1.f;
    if (u >= 1.f) {
        g->active = 0;
        return 0;
    }
    if (u < 0.f) u = 0.f;
    /* Smoothstep blend (3u^2 - 2u^3) matching hkbGetUpModifier recovery ease-in/out. */
    const f32 s = u * u * (3.f - 2.f * u);
    const f32 inv_s = 1.f - s;
    const u32 n = bone_count < g->bones ? bone_count : g->bones;
    for (u32 i = 0; i < n; i++) {
        const f32 *a = g->from[i];
        f32 *b = anim_model[i];
        /* Interpolate translation */
        b[3]  = a[3]  * inv_s + b[3]  * s;
        b[7]  = a[7]  * inv_s + b[7]  * s;
        b[11] = a[11] * inv_s + b[11] * s;
        /* Blend 3x3 rotation basis and Gram-Schmidt re-orthonormalize columns so zero shear occurs */
        f32 c0[3] = {a[0] * inv_s + b[0] * s, a[4] * inv_s + b[4] * s, a[8]  * inv_s + b[8]  * s};
        f32 c1[3] = {a[1] * inv_s + b[1] * s, a[5] * inv_s + b[5] * s, a[9]  * inv_s + b[9]  * s};
        f32 c2[3];
        if (norm3(c0) > 1e-5f) {
            const f32 d01 = dot3(c0, c1);
            c1[0] -= c0[0] * d01; c1[1] -= c0[1] * d01; c1[2] -= c0[2] * d01;
            if (norm3(c1) > 1e-5f) {
                cross3(c0, c1, c2);
                b[0] = c0[0]; b[4] = c0[1]; b[8]  = c0[2];
                b[1] = c1[0]; b[5] = c1[1]; b[9]  = c1[2];
                b[2] = c2[0]; b[6] = c2[1]; b[10] = c2[2];
            }
        }
    }
    return 1;
}

static void rag_aabb(const OskRagdoll *r, f32 mn[3], f32 mx[3]) {
    mn[0] = mn[1] = mn[2] = 1e30f;
    mx[0] = mx[1] = mx[2] = -1e30f;
    for (u32 i = 0; i < r->n; i++) {
        const OskRagBody *b = &r->b[i];
        const f32 ext = b->half;
        for (int k = 0; k < 3; k++) {
            if (b->x[k] - ext < mn[k]) mn[k] = b->x[k] - ext;
            if (b->x[k] + ext > mx[k]) mx[k] = b->x[k] + ext;
        }
    }
}

/* Two parts that meet do not go on into each other, and rub (n: from b to a). Put apart alone they kept the speed they fell with
 * and came back every step: a heap of dead twitched for 8 to 20 s, each of them worked out all that time. */
static void part_speeds(OskRagBody *a, const f32 *ra, OskRagBody *b, const f32 *rb, const f32 *n) {
    f32 va[3], vb[3], v[3], t[3], ca[3], cb[3];
    cross3(a->w, ra, va), cross3(b->w, rb, vb);
    for (int k = 0; k < 3; k++) v[k] = a->v[k] + va[k] - b->v[k] - vb[k];
    const f32 vn = dot3(v, n);
    if (vn >= 0.f) return;
    for (int k = 0; k < 3; k++) t[k] = -(v[k] - n[k] * vn);
    const f32 vt = norm3(t);
    f32 j = 0.f;
    for (int way = 0; way < 2; way++) {
        const f32 *d = way ? t : n;
        cross3(ra, d, ca), cross3(rb, d, cb);
        const f32 w = a->im + b->im + dot3(ca, ca) * a->ii + dot3(cb, cb) * b->ii;
        if (w <= 0.f || (way && vt < 1e-3f)) return;
        const f32 l = way ? fminf(vt / w, TOUCH_MU * j) : -vn / w;
        j = l;
        for (int k = 0; k < 3; k++) {
            a->v[k] += d[k] * l * a->im, a->w[k] += ca[k] * l * a->ii;
            b->v[k] -= d[k] * l * b->im, b->w[k] -= cb[k] * l * b->ii;
        }
    }
}

u32 osk_ragdoll_collide_ragdoll(OskRagdoll *a, OskRagdoll *b) {
    if (!a || !b || a == b || !a->n || !b->n) return 0u;
    /* Broadphase AABB reject (O(1) skip when ragdolls are separated) */
    f32 amn[3], amx[3], bmn[3], bmx[3];
    rag_aabb(a, amn, amx);
    rag_aabb(b, bmn, bmx);
    if (amx[0] < bmn[0] || amn[0] > bmx[0] || amx[1] < bmn[1] || amn[1] > bmx[1] || amx[2] < bmn[2] || amn[2] > bmx[2])
        return 0u;

    f32 ea[OSK_RAGDOLL_MAX_BODIES][2][3], eb[OSK_RAGDOLL_MAX_BODIES][2][3];
    for (u32 i = 0; i < a->n; i++) ends(&a->b[i], ea[i][0], ea[i][1]);
    for (u32 j = 0; j < b->n; j++) ends(&b->b[j], eb[j][0], eb[j][1]);

    u32 hits = 0u;
    for (u32 i = 0; i < a->n; i++) {
        OskRagBody *ba = &a->b[i];
        for (u32 j = 0; j < b->n; j++) {
            OskRagBody *bb = &b->b[j];
            f32 d[3];
            sub3(ba->x, bb->x, d);
            const f32 far = ba->half + bb->half;
            if (dot3(d, d) > far * far) continue;
            f32 p[3], q[3], s;
            const f32 rs = ba->r + bb->r;
            const f32 d2 = closest_seg_seg(ea[i][0], ea[i][1], eb[j][0], eb[j][1], p, q, &s);
            if (d2 >= rs * rs || d2 < 1e-8f) continue;
            const f32 l = sqrtf(d2), in = (rs - l) * 0.5f;
            f32 n[3], ra[3], rb[3];
            sub3(p, q, n);
            for (int c = 0; c < 3; c++) n[c] /= l;
            for (int c = 0; c < 3; c++) ra[c] = p[c] - n[c] * ba->r - ba->x[c], rb[c] = q[c] + n[c] * bb->r - bb->x[c];
            const f32 g[3] = {n[0] * in, n[1] * in, n[2] * in};
            pull(ba, ra, bb, rb, g);
            part_speeds(ba, ra, bb, rb, n);
            hits++;
        }
    }
    if (hits) a->touch = b->touch = 1;
    return hits;
}

int osk_ragdoll_collide_sphere(OskRagdoll *r, const f32 center[3], f32 radius, f32 inv_mass, f32 out_push[3]) {
    if (out_push) out_push[0] = out_push[1] = out_push[2] = 0.f;
    if (!r || !r->n || !center || radius <= 0.f) return 0;
    int hit = 0;
    for (u32 i = 0; i < r->n; i++) {
        OskRagBody *b = &r->b[i];
        const f32 dx = center[0] - b->x[0], dy = center[1] - b->x[1], dz = center[2] - b->x[2];
        const f32 far = b->half + radius;
        if (dx * dx + dy * dy + dz * dz > far * far) continue;
        f32 e0[3], e1[3], seg[3], rel[3];
        ends(b, e0, e1);
        sub3(e1, e0, seg);
        sub3(center, e0, rel);
        const f32 sl2 = dot3(seg, seg);
        f32 t = sl2 > 1e-6f ? dot3(rel, seg) / sl2 : 0.f;
        if (t < 0.f) t = 0.f; else if (t > 1.f) t = 1.f;
        f32 closest[3] = {e0[0] + seg[0] * t, e0[1] + seg[1] * t, e0[2] + seg[2] * t};
        f32 n[3];
        sub3(center, closest, n);
        const f32 d2 = dot3(n, n), rs = b->r + radius;
        if (d2 >= rs * rs) continue;
        f32 l;
        if (d2 < 1e-8f) {
            n[0] = 0.f; n[1] = 0.f; n[2] = 1.f;
            l = 0.f;
        } else {
            l = sqrtf(d2);
            n[0] /= l; n[1] /= l; n[2] /= l;
        }
        const f32 pen = rs - l;
        const f32 wtot = b->im + (inv_mass > 0.f ? inv_mass : 0.f);
        if (wtot <= 0.f) continue;
        const f32 wb = b->im / wtot, ws = (inv_mass > 0.f ? inv_mass : 0.f) / wtot;
        f32 rb[3] = {closest[0] + n[0] * b->r - b->x[0], closest[1] + n[1] * b->r - b->x[1], closest[2] + n[2] * b->r - b->x[2]};
        const f32 g[3] = {-n[0] * pen * wb, -n[1] * pen * wb, -n[2] * pen * wb};
        pull(b, rb, NULL, NULL, g);
        if (out_push) {
            out_push[0] += n[0] * pen * ws;
            out_push[1] += n[1] * pen * ws;
            out_push[2] += n[2] * pen * ws;
        }
        hit = 1;
    }
    if (hit) r->still = 0.f;
    return hit;
}
