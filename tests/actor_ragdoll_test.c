/* engine/game/ragdoll: a synthetic 11-body human falls on a floor (a static shape and terrain) without sinking and
 * comes to rest by itself; a runner's momentum carries it forward onto its face; a blow in the back throws it forward;
 * friction holds it on a slope; a wall stops it; limbs do not pass through each other; and the cost of a fall. */
#include "game_test.h"

#include <math.h>

#include <osk/anim.h>

#include "game/ragdoll.h"
#include "core/profile.h"

enum { B_ROOT, B_PELVIS, B_SPINE, B_CHEST, B_HEAD, B_LTHIGH, B_LCALF, B_RTHIGH, B_RCALF, B_LUARM, B_LFARM, B_RUARM, B_RFARM, NB };
static const char *k_names[NB] = {"Root", "Pelvis", "Spine", "Chest", "Head", "LThigh", "LCalf", "RThigh", "RCalf", "LUpperArm", "LForearm", "RUpperArm", "RForearm"};
static const s16 k_parent[NB] = {-1, 0, 1, 2, 3, 1, 5, 1, 7, 3, 9, 3, 11};
static const f32 k_pos[NB][3] = {{0, 0, 0}, {0, 0, 70}, {0, 0, 85}, {0, 0, 105}, {0, 0, 120}, {-8, 0, 68}, {-8, 0, 38},
                                 {8, 0, 68}, {8, 0, 38}, {-17, 0, 112}, {-17, 0, 88}, {17, 0, 112}, {17, 0, 88}};

static OskSkelNameLookup g_lookup[NB];
static u32 g_hash[NB];
static OskAnimSkeleton g_skel;
static OskAnimMat34 g_model[NB];
static OskRagdollBody g_def[11];

static int cmp_lookup(const void *a, const void *b) {
    const u32 x = ((const OskSkelNameLookup *)a)->hash, y = ((const OskSkelNameLookup *)b)->hash;
    return x < y ? -1 : x > y;
}
static void body(int i, int bone, int parent, u8 joint, f32 ax, f32 ay, f32 az, f32 bx, f32 by, f32 bz, f32 r, f32 mass) {
    OskRagdollBody *d = &g_def[i];
    memset(d, 0, sizeof *d);
    d->bone = g_hash[bone], d->parent = (s16)parent, d->joint = joint;
    d->a[0] = ax, d->a[1] = ay, d->a[2] = az, d->b[0] = bx, d->b[1] = by, d->b[2] = bz, d->radius = r, d->mass = mass;
    for (int k = 0; k < 3; k++) d->com[k] = (d->a[k] + d->b[k]) * 0.5f;
    if (parent >= 0) { /* the joint at this bone's origin; in the parent's bone frame (no rotations here) */
        int pb = 0;
        for (int b = 0; b < NB; b++)
            if (g_hash[b] == g_def[parent].bone) pb = b;
        for (int k = 0; k < 3; k++) d->joint_parent[k] = k_pos[bone][k] - k_pos[pb][k];
    }
    if (joint == OSK_RAGJ_HINGE) { /* knees and elbows bend one way about x */
        d->axis_child[0] = d->axis_parent[0] = 1.f;
        d->perp_child[2] = d->perp_parent[2] = -1.f;
        d->limit[0] = bone == B_LCALF || bone == B_RCALF ? 0.f : -2.4f, d->limit[1] = bone == B_LCALF || bone == B_RCALF ? 2.4f : 0.f;
    }
}
static void setup(void) {
    for (int i = 0; i < NB; i++) {
        g_hash[i] = osk_anim_name_hash(k_names[i]);
        g_lookup[i].hash = g_hash[i], g_lookup[i].bone = (u16)i;
        const f32 m[12] = {1, 0, 0, k_pos[i][0], 0, 1, 0, k_pos[i][1], 0, 0, 1, k_pos[i][2]};
        memcpy(g_model[i], m, sizeof m);
    }
    qsort(g_lookup, NB, sizeof g_lookup[0], cmp_lookup);
    g_skel.parent = k_parent, g_skel.name_hash = g_hash, g_skel.lookup = g_lookup, g_skel.bone_count = NB, g_skel.bone_stride = 16;
    body(0, B_PELVIS, -1, 0, -9, 0, 0, 9, 0, 0, 10, 15);
    body(1, B_CHEST, 0, OSK_RAGJ_BALL, 0, 0, -14, 0, 0, 7, 11, 25);
    body(2, B_HEAD, 1, OSK_RAGJ_BALL, 0, 1, 4, 0, 1, 10, 8, 5);
    body(3, B_LTHIGH, 0, OSK_RAGJ_BALL, 0, 0, -3, 0, 0, -26, 6, 9);
    body(4, B_LCALF, 3, OSK_RAGJ_HINGE, 0, 0, -3, 0, 0, -32, 5, 5);
    body(5, B_RTHIGH, 0, OSK_RAGJ_BALL, 0, 0, -3, 0, 0, -26, 6, 9);
    body(6, B_RCALF, 5, OSK_RAGJ_HINGE, 0, 0, -3, 0, 0, -32, 5, 5);
    body(7, B_LUARM, 1, OSK_RAGJ_BALL, 0, 0, -2, 0, 0, -21, 4.5f, 3);
    body(8, B_LFARM, 7, OSK_RAGJ_HINGE, 0, 0, -2, 0, 0, -23, 4, 2);
    body(9, B_RUARM, 1, OSK_RAGJ_BALL, 0, 0, -2, 0, 0, -21, 4.5f, 3);
    body(10, B_RFARM, 9, OSK_RAGJ_HINGE, 0, 0, -2, 0, 0, -23, 4, 2);
}
static void place(f32 w[12], f32 x, f32 y, f32 z) {
    const f32 m[12] = {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z};
    memcpy(w, m, sizeof m);
}
/* the lowest point of any capsule */
static f32 lowest(const OskRagdoll *r) {
    f32 p[3];
    osk_ragdoll_place(r, p);
    return p[2];
}
/* runs until it rests (or `most` seconds); returns the seconds it took */
static f32 fall(OskRagdoll *r, const OskCollisionWorld *w, f32 most, f32 *low) {
    f32 t = 0.f;
    *low = 1e30f;
    while (t < most) {
        const int done = osk_ragdoll_step(r, w, 1.f / 60.f);
        t += 1.f / 60.f;
        const f32 l = lowest(r);
        if (t > 0.3f && l < *low) *low = l; /* (after the first moments: the pose may start a little in the floor) */
        if (done) break;
    }
    return t;
}
static f32 fall_peak_tris(OskRagdoll *r, const OskCollisionWorld *w, f32 most, f32 *low, u32 *peak_tris) {
    f32 t = 0.f;
    *low = 1e30f;
    *peak_tris = 0;
    while (t < most) {
        const int done = osk_ragdoll_step(r, w, 1.f / 60.f);
        if (r->st.tris > *peak_tris) *peak_tris = r->st.tris;
        t += 1.f / 60.f;
        const f32 l = lowest(r);
        if (t > 0.3f && l < *low) *low = l;
        if (done) break;
    }
    return t;
}
static f32 body_z(const OskRagdoll *r, int i) { return r->b[i].x[2]; }
static f32 body_y(const OskRagdoll *r, int i) { return r->b[i].x[1]; }

int main(void) {
    setup();
    OskCollisionWorld *w = test_world();
    test_floor(w, -3000, -3000, 3000, 3000, 0.f);
    static OskRagdoll r;
    f32 world[12], low;

    { /* 1. it goes limp standing on a floor: it crumples, does not sink, and rests by itself */
        place(world, 0, 0, 0);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        const f32 t = fall(&r, w, 20.f, &low);
        f32 v, s;
        osk_ragdoll_speed(&r, &v, &s);
        printf("ragdoll: limp on a floor: rests after %.2f s, lowest point %.2f (radius under it), chest at %.1f, pairs %u\n", (double)t,
               (double)low, (double)body_z(&r, 1), (unsigned)r.npair);
        CHECK(t < 8.f);           /* by its speed, not the 20 s cap */
        CHECK(low > -1.0f);       /* no sinking */
        CHECK(lowest(&r) < 3.f);  /* on the floor, not floating */
        CHECK(body_z(&r, 1) < 30.f); /* the chest came down */
        CHECK(r.npair > 10);
    }
    { /* 1a. five who fall over each other come to rest as one does: lying against each other is no push */
        static OskRagdoll h[5];
        int lies[5] = {0}, left = 5;
        f32 t = 0.f, last[5] = {0.f}, sunk = 1e9f;
        u32 touched = 0;
        for (int i = 0; i < 5; i++) {
            place(world, (f32)(i % 3) * 22.f, (f32)(i / 3) * 24.f, (f32)i * 12.f);
            CHECK(osk_ragdoll_start(&h[i], g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        }
        for (; left && t < 20.f; t += 1.f / 60.f) {
            for (int i = 0; i < 5; i++)
                if (!lies[i] && osk_ragdoll_step(&h[i], w, 1.f / 60.f)) lies[i] = 1, last[i] = t, left--;
            for (int i = 0; i < 5; i++)
                for (int k = i + 1; k < 5; k++)
                    if (!lies[i] && !lies[k]) touched += osk_ragdoll_collide_ragdoll(&h[i], &h[k]);
        }
        for (int i = 0; i < 5; i++) sunk = fminf(sunk, lowest(&h[i]));
        printf("ragdoll: five in a heap: rest after %.2f %.2f %.2f %.2f %.2f s, %u touches, lowest %.2f\n", (double)last[0], (double)last[1], (double)last[2],
               (double)last[3], (double)last[4], touched, (double)sunk);
        CHECK(!left && t < 7.f);
        CHECK(touched > 50);
        CHECK(sunk > -1.f);
    }
    { /* 1b. a bad dt (negative, NaN, huge) neither explodes nor spins forever: bodies stay finite */
        place(world, 0, 0, 0);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        osk_ragdoll_step(&r, w, -1.f);
        osk_ragdoll_step(&r, w, NAN);
        osk_ragdoll_step(&r, w, 1e9f);
        osk_ragdoll_step(&r, w, 1.f / 60.f);
        int finite = 1;
        for (int i = 0; i < 11; i++)
            for (int k = 0; k < 3; k++) finite &= isfinite(r.b[i].x[k]) && fabsf(r.b[i].x[k]) < 1e5f;
        CHECK(finite);
    }
    { /* 2. the same on terrain (heightfield triangles) */
        OskCollisionWorld *tw = test_world();
        f32 hts[33 * 33];
        for (int i = 0; i < 33 * 33; i++) hts[i] = 100.f;
        osk_collision_add_terrain_heights(tw, 0, 0, hts, NULL);
        place(world, 2048, 2048, 100);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        const f32 t = fall(&r, tw, 20.f, &low);
        printf("ragdoll: limp on terrain: rests after %.2f s, lowest point %.2f above it, %u triangles, %u contacts\n", (double)t,
               (double)(low - 100.f), r.st.tris, r.st.contacts);
        CHECK(t < 8.f);
        CHECK(low > 99.f);
        CHECK(lowest(&r) < 103.f);
    }
    { /* 2b. the bodies turn as the game's own do (skeleton.hkx, for a mass of 1: a thigh 96, the chest 81), and nothing in the air
       * stops them (their damping is 0.05 a second; with 2.4 a limb had lost two thirds of its swing after half a second) */
        const struct { f32 r, len, i; } real[2] = {{6.9f, 22.3f, 96.f}, {12.2f, 6.1f, 81.f}};
        place(world, 0, 0, 2000);
        for (int k = 0; k < 2; k++) {
            OskRagdollBody one = g_def[0];
            one.radius = real[k].r, one.mass = 1.f;
            one.a[0] = -0.5f * real[k].len, one.b[0] = 0.5f * real[k].len, one.a[1] = one.a[2] = one.b[1] = one.b[2] = 0.f;
            CHECK(osk_ragdoll_start(&r, &one, 1, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
            CHECK_NEAR(1.f / r.b[0].ii, real[k].i, 2.f);
            r.b[0].w[2] = 4.f;
            for (int f = 0; f < 30; f++) osk_ragdoll_step(&r, w, 1.f / 60.f);
            CHECK_NEAR(r.b[0].w[2], 3.9f, 0.1f);
        }
    }
    f32 still_y;
    { /* 3. momentum: standing still it falls where it stands; running at 400 units/s (+y) it carries forward and
       * pitches onto its face (the feet catch, the chest goes on) */
        place(world, 0, 0, 0);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        fall(&r, w, 20.f, &low);
        still_y = body_y(&r, 0);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        mo.prev = (const OskAnimMat34 *)g_model; /* the same pose (bodies in order: their bones' matrices) */
        static OskAnimMat34 prev[11];
        for (int i = 0; i < 11; i++) {
            int bone = 0;
            for (int b = 0; b < NB; b++)
                if (g_hash[b] == g_def[i].bone) bone = b;
            memcpy(prev[i], g_model[bone], sizeof prev[i]);
        }
        mo.prev = (const OskAnimMat34 *)prev;
        mo.dt = 1.f / 60.f;
        place(mo.prev_world, 0, -400.f / 60.f, 0);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo));
        CHECK_NEAR(r.b[0].v[1], 400.f, 1.f);
        const f32 t = fall(&r, w, 20.f, &low);
        const f32 pel = body_y(&r, 0), chest = body_y(&r, 1), head = body_y(&r, 2);
        printf("ragdoll: running at 400: pelvis %.0f forward (standing: %.0f), chest %.0f head %.0f ahead of it, chest %.1f up; "
               "rests after %.2f s, lowest %.2f\n", (double)pel, (double)still_y, (double)(chest - pel), (double)(head - pel), (double)body_z(&r, 1),
               (double)t, (double)low);
        CHECK(pel > 80.f && pel < 500.f);  /* carried on, and friction stopped it */
        CHECK(head - pel > 15.f);          /* on its face: head ahead of the hips */
        CHECK(low > -1.0f);
        CHECK(t < 10.f);
    }
    { /* 4. a blow in the back (an arrow at the chest from behind) throws it forward */
        place(world, 0, 0, 0);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        mo.blow_at[0] = 0, mo.blow_at[1] = -10, mo.blow_at[2] = 100;
        mo.blow[1] = 3000.f;
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo));
        CHECK(r.b[1].v[1] > 50.f); /* the chest was struck */
        fall(&r, w, 20.f, &low);
        printf("ragdoll: struck in the back: head %.0f forward, pelvis %.0f\n", (double)body_y(&r, 2), (double)body_y(&r, 0));
        CHECK(body_y(&r, 2) > 30.f);
        CHECK(low > -1.0f);
    }
    { /* 5. friction: on a 20 degree slope it stays about where it falls (tan 20 = 0.36 < mu) */
        OskCollisionWorld *sw = test_world();
        const f32 t20 = tanf(20.f * 3.14159265f / 180.f);
        const f32 a[3] = {-1000, -1000, -1000 * t20}, b[3] = {1000, -1000, -1000 * t20}, c[3] = {1000, 1000, 1000 * t20}, d[3] = {-1000, 1000, 1000 * t20};
        test_quad(sw, a, b, c, d, 7);
        place(world, 0, 0, 1);
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, NULL));
        const f32 t = fall(&r, sw, 20.f, &low);
        f32 under = 1e30f; /* how far any capsule is below the slope */
        for (u32 i = 0; i < r.n; i++) {
            const f32 s = (r.b[i].x[2] - r.b[i].x[1] * t20) * cosf(20.f * 3.14159265f / 180.f) - r.b[i].r;
            if (s < under) under = s;
        }
        printf("ragdoll: on a 20 degree slope: slid %.0f down it, rests after %.2f s, deepest centre %.1f off the slope\n",
               (double)-body_y(&r, 0), (double)t, (double)under);
        CHECK(body_y(&r, 0) > -120.f);
        CHECK(t < 10.f);
        CHECK(under > -6.f); /* (a capsule centre minus its radius: the end caps go below that measure) */
    }
    { /* 6. a wall: thrown at it fast, nothing goes through */
        OskCollisionWorld *ww = test_world();
        test_floor(ww, -3000, -3000, 3000, 3000, 0.f);
        test_wall_y(ww, 60.f, -500, 500, -10, 400);
        place(world, 0, 0, 0);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        mo.vel[1] = 900.f;
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo));
        f32 most = -1e30f;
        for (int f = 0; f < 240; f++) {
            osk_ragdoll_step(&r, ww, 1.f / 60.f);
            for (u32 i = 0; i < r.n; i++)
                if (r.b[i].x[1] + r.b[i].r > most) most = r.b[i].x[1] + r.b[i].r;
        }
        printf("ragdoll: thrown at a wall at 900: farthest reach %.1f (wall at 60)\n", (double)most);
        CHECK(most < 63.f);
    }
    { /* 7. limbs: the arms folded over the chest stay out of it after it lands on its back */
        place(world, 0, 0, 0);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        mo.blow_at[2] = 105, mo.blow_at[1] = 10, mo.blow[1] = -2500.f;
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo));
        fall(&r, w, 20.f, &low);
        f32 worst = 0.f;
        for (u32 k = 0; k < r.npair; k++) {
            const OskRagBody *a = &r.b[r.pair[k][0]], *b = &r.b[r.pair[k][1]];
            f32 d[3] = {a->x[0] - b->x[0], a->x[1] - b->x[1], a->x[2] - b->x[2]};
            const f32 in = a->r + b->r - sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (in > worst) worst = in;
        }
        printf("ragdoll: on its back: centres of colliding limbs at most %.1f inside each other\n", (double)worst);
        CHECK(worst < 6.f);
    }
    { /* 9. a floor of many small faces a little over the land (a paved square), the feet starting just under it: more
       * faces about the body than one gather holds, and none of it ends up under the floor */
        OskCollisionWorld *pw = test_world();
        f32 hts[33 * 33];
        for (int i = 0; i < 33 * 33; i++) hts[i] = 100.f;
        osk_collision_add_terrain_heights(pw, 0, 0, hts, NULL);
        for (int y = 0; y < 20; y++)
            for (int x = 0; x < 20; x++) {
                const f32 x0 = 1888.f + 16.f * (f32)x, y0 = 1888.f + 16.f * (f32)y;
                test_floor(pw, x0, y0, x0 + 16.f, y0 + 16.f, 106.f);
            }
        place(world, 2048, 2048, 103);
        OskRagdollMotion mo;
        memset(&mo, 0, sizeof mo);
        mo.vel[0] = 100.f;
        CHECK(osk_ragdoll_start(&r, g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo));
        u32 peak_tris = 0;
        const f32 t = fall_peak_tris(&r, pw, 20.f, &low, &peak_tris);
        printf("ragdoll: on a paved floor of 800 faces 6 over the land, feet starting 3 under it: rests after %.2f s, lowest %.2f over "
               "the floor, %u faces gathered in the last frame (peak %u)\n",
               (double)t, (double)(lowest(&r) - 106.f), r.st.tris, peak_tris);
        CHECK(peak_tris > OSK_RAG_TRIS); /* (it gathered per capsule) */
        CHECK(lowest(&r) > 105.f);
        CHECK(t < 8.f);
    }
    { /* 8. cost: 8 bodies falling at once (a battle), each its own fall; host us per body per 60 Hz frame */
        static OskRagdoll rs[8];
        for (int i = 0; i < 8; i++) {
            place(world, -1500.f + 400.f * (f32)i, 500.f, 0);
            OskRagdollMotion mo;
            memset(&mo, 0, sizeof mo);
            mo.vel[0] = 50.f * (f32)(i - 4), mo.vel[1] = 300.f;
            osk_ragdoll_start(&rs[i], g_def, 11, &g_skel, (const OskAnimMat34 *)g_model, world, &mo);
        }
        u64 total = 0, worst = 0;
        u32 frames = 0, live = 8;
        u8 done[8] = {0};
        while (live && frames < 1200) {
            u64 f0 = osk_time_us();
            for (int i = 0; i < 8; i++) {
                if (done[i]) continue;
                const u64 t0 = osk_time_us();
                if (osk_ragdoll_step(&rs[i], w, 1.f / 60.f)) done[i] = 1, live--;
                const u64 us = osk_time_us() - t0;
                total += us;
                if (us > worst) worst = us;
            }
            (void)f0;
            frames++;
        }
        u32 body_frames = 0;
        for (int i = 0; i < 8; i++) body_frames += (u32)(rs[i].t * 60.f + 0.5f);
        printf("ragdoll: cost HOST: 8 falling at once, all at rest after %.2f s; %.1f us per body per frame (worst %llu us), "
               "%u bytes each\n", (double)frames / 60.0, (double)total / (double)(body_frames ? body_frames : 1), (unsigned long long)worst,
               (unsigned)sizeof(OskRagdoll));
        CHECK(live == 0);
    }
    { /* a placed body as it was left: the root where the reference is, every bone turned in its parent, what is no body goes along */
        static struct {
            OskRagdollPosesHeader h;
            OskRagdollPoseSkel sk[2];
            u32 bone[7];
            OskRagdollPose p[3];
            s16 rot[8][3];
        } P;
        memset(&P, 0, sizeof P);
        P.h = (OskRagdollPosesHeader){OSK_RAGDOLL_POSES_MAGIC, OSK_RAGDOLL_POSES_VERSION, 2, 7, 3, 8, {0, 0}};
        P.sk[0] = (OskRagdollPoseSkel){111, 0, 0, 4}, P.sk[1] = (OskRagdollPoseSkel){222, 1, 4, 3};
        const int bn[7] = {B_PELVIS, B_CHEST, B_LUARM, -1, B_PELVIS, B_CHEST, B_HEAD};
        for (int i = 0; i < 7; i++) P.bone[i] = bn[i] < 0 ? osk_anim_name_hash("Tail") : g_hash[bn[i]]; /* (this skeleton has no tail) */
        P.p[0] = (OskRagdollPose){0x10, 0, 0, 4}, P.p[1] = (OskRagdollPose){0x20, OSK_RAGDOLL_POSE_OWN, 4, 4}, P.p[2] = (OskRagdollPose){0x30, OSK_RAGDOLL_POSE_OWN, 4, 2};
        const s16 half = 23170; /* 90 degrees */
        P.rot[0][0] = half;     /* the pelvis about x: its z is the actor's -y */
        P.rot[2][1] = half;     /* the upper arm about y: its -z is the chest's -x */
        P.rot[4][0] = half;
        CHECK(osk_ragdoll_poses_ok(&P, sizeof P));
        CHECK(!osk_ragdoll_poses_ok(&P, sizeof P - 8));
        static f32 bind[8 * 16];
        for (int i = 0; i < NB; i++) {
            const int pa = k_parent[i];
            bind[3 * 16 + i] = bind[7 * 16 + i] = 1.f;
            for (int k = 0; k < 3; k++) bind[(4 + k) * 16 + i] = k_pos[i][k] - (pa >= 0 ? k_pos[pa][k] : 0.f);
        }
        g_skel.bind = bind;
        const f32 at[3] = {1, 2, 13};
        static OskAnimMat34 m[NB];
#define AT(b, x, y, z) do { CHECK_NEAR(((f32 *)m[b])[3], x, 0.1f); CHECK_NEAR(((f32 *)m[b])[7], y, 0.1f); CHECK_NEAR(((f32 *)m[b])[11], z, 0.1f); } while (0)
        memcpy(m, g_model, sizeof m);
        ((f32 *)m[B_LFARM])[3] += 5.f; /* (it is no body here: as it hangs on the arm now) */
        CHECK(osk_ragdoll_lay(&P, 0x10, 999, &g_skel, at, m));
        AT(B_PELVIS, 1, 2, 13);
        AT(B_CHEST, 1, 2 - 35, 13);
        AT(B_LUARM, 1 - 17, 2 - 42, 13);
        AT(B_LFARM, 1 - 17 - 24, 2 - 42 + 5, 13); /* 24 down and 5 aside in the arm */
        AT(B_LCALF, 1 - 8, 2 + 32, 13);
        CHECK(!osk_ragdoll_lay(&P, 0x11, 222, &g_skel, at, m)); /* nobody */
        CHECK(osk_ragdoll_lay(&P, 0x20, 222, &g_skel, at, m));  /* an animal's own, a row to spare */
        CHECK(!osk_ragdoll_lay(&P, 0x20, 111, &g_skel, at, m)); /* not on another's bones */
        CHECK(!osk_ragdoll_lay(&P, 0x30, 222, &g_skel, at, m)); /* too few */
        P.p[1].rot_count = 5;
        CHECK(!osk_ragdoll_poses_ok(&P, sizeof P));
    }
    TEST_REPORT();
}
