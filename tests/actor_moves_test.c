/* engine/actor/actor_moves.inc.h (through actor.c, included here to reach its static parts): a clip kept for one side only
 * is played mirrored for the other, an attack reaches only who stands in its arc, a long beast at a fight gets as near as
 * it bites. */
#include "../engine/actor/actor.c"

#include "core_check.h"

enum { ROOT, HIP, L_LEG, L_FOOT, R_LEG, R_FOOT, TAIL, BONES };

static f32 s_seed = 0.37f;
static f32 rnd1(void) { /* -1..1 */
    s_seed = fmodf(s_seed * 997.13f + 0.1234f, 1.f);
    return s_seed * 2.f - 1.f;
}
static void unit(f32 q[4]) {
    f32 l = 0.f;
    for (int i = 0; i < 4; i++) q[i] = rnd1(), l += q[i] * q[i];
    for (int i = 0; i < 4; i++) q[i] /= sqrtf(l);
}
static void turn(const f32 q[4], const f32 v[3], f32 out[3]) {
    const f32 inv[4] = {-q[0], -q[1], -q[2], q[3]}, p[4] = {v[0], v[1], v[2], 0.f};
    f32 h[4];
    qmul(q, p, h);
    qmul(h, inv, h);
    memcpy(out, h, 12);
}
static void model_of(const OskAnimPose *p, const s16 *parent, f32 q[BONES][4], f32 t[BONES][3]) {
    for (u32 b = 0; b < BONES; b++) {
        const f32 lq[4] = {p->qx[b], p->qy[b], p->qz[b], p->qw[b]}, lt[3] = {p->tx[b], p->ty[b], p->tz[b]};
        if (parent[b] < 0) { memcpy(q[b], lq, 16), memcpy(t[b], lt, 12); continue; }
        f32 r[3];
        qmul(q[parent[b]], lq, q[b]);
        turn(q[parent[b]], lt, r);
        for (int i = 0; i < 3; i++) t[b][i] = t[parent[b]][i] + r[i];
    }
}
/* The mirrored pose: every bone stands where its partner's mirror image does, whatever way the bones' own axes point; the
 * rest pose of a skeleton that is the same on both sides stays the rest pose. */
static void test_mirror(void) {
    static AnimSet S;
    static MoveSet M;
    static const u8 pair[] = {L_LEG, R_LEG, L_FOOT, R_FOOT};
    static OskAnimMirror k; /* (filled below) */
    static f32 bind[8 * 8];
    static s16 parent[8] = {-1, ROOT, HIP, L_LEG, HIP, R_LEG, HIP};
    k.bones = BONES, k.pairs = 2, k.pair = pair;
    S.skel.bone_count = BONES, S.skel.bone_stride = 8, S.skel.parent = parent, S.skel.bind = bind;
    for (u32 b = 0; b < BONES; b++) {
        f32 q[4];
        unit(q);
        for (int i = 0; i < 4; i++) bind[i * 8 + b] = q[i];
    }
    M.m = &k, S.mv = &M;
    mirror_make(&S, &M);
    CHECK(M.mirrored == BONES && M.swap[L_FOOT] == R_FOOT && M.swap[TAIL] == TAIL);
    for (int round = 0; round < 20; round++) {
        static OskAnimPose p;
        f32 q0[BONES][4], t0[BONES][3], q1[BONES][4], t1[BONES][3];
        for (u32 b = 0; b < BONES; b++) {
            f32 q[4];
            unit(q);
            p.qx[b] = q[0], p.qy[b] = q[1], p.qz[b] = q[2], p.qw[b] = q[3];
            p.tx[b] = 30.f * rnd1(), p.ty[b] = 30.f * rnd1(), p.tz[b] = 30.f * rnd1(), p.s[b] = 1.f;
        }
        model_of(&p, parent, q0, t0);
        mirror_pose(&S, &p);
        model_of(&p, parent, q1, t1);
        for (u32 b = 0; b < BONES; b++) {
            const f32 *o = t0[M.swap[b]];
            CHECK(fabsf(t1[b][0] + o[0]) < 0.01f && fabsf(t1[b][1] - o[1]) < 0.01f && fabsf(t1[b][2] - o[2]) < 0.01f);
        }
    }
}
static void test_reach(void) {
    static OskRecAttack k;
    Actor *a = &G.actors[0];
    G.ok = 1, G.cfg.max_actors = 1, G.actor_refs[0] = a->ref_id = 0x99;
    a->active = 1;
    a->combat = 3, a->mv_row = 1, a->atk = &k, a->heading = 0.f; /* faces +y */
    const f32 ahead[3] = {0.f, 80.f, 0.f}, right[3] = {80.f, 0.f, 0.f}, left[3] = {-80.f, 0.f, 0.f}, behind[3] = {0.f, -80.f, 0.f};
    k.attack_angle = 0.f, k.strike_angle = 35.f; /* a bite */
    CHECK(osk_actors_attack_reaches(0x99, ahead) && !osk_actors_attack_reaches(0x99, right) && !osk_actors_attack_reaches(0x99, behind));
    k.attack_angle = 90.f; /* at who stands on its right */
    CHECK(osk_actors_attack_reaches(0x99, right) && !osk_actors_attack_reaches(0x99, left) && !osk_actors_attack_reaches(0x99, ahead));
    k.attack_angle = 180.f, k.strike_angle = 30.f; /* a tail */
    CHECK(osk_actors_attack_reaches(0x99, behind) && !osk_actors_attack_reaches(0x99, ahead));
    k.attack_angle = 0.f, k.strike_angle = 180.f; /* a stomp: all round */
    CHECK(osk_actors_attack_reaches(0x99, behind));
    a->combat = 0; /* no attack known: its weapon alone counts */
    k.strike_angle = 35.f;
    CHECK(osk_actors_attack_reaches(0x99, behind));
}
static void test_body(void) {
    static Actor a;
    CHECK(fight_half_len(&a, 20.f, 60.f) == 60.f); /* peaceful: as long as it is */
    a.combat_reach = 108.f;
    CHECK(20.f + 24.f + fight_half_len(&a, 20.f, 60.f) <= 0.8f * 108.f + 0.01f); /* its head stops where it bites from */
    CHECK(fight_half_len(&a, 200.f, 60.f) == 0.f);
}
int main(void) {
    test_mirror();
    test_reach();
    test_body();
    puts("actor_moves_test: ok");
    return 0;
}
