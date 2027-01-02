/* The horse under the player (engine/game/mount.c) and what horse and rider play (engine/game/ride.c). Speeds, turning and
 * times are the original's (docs/riding/README.md). */
#include "game_test.h"

#include "game/mount.h"
#include "game/ride.h"

#define DT (1.f / 60.f)
#define HORSE 0x68D74u

static u32 run(OskMountState *m, const OskMountInput *in, f32 seconds, const OskCollisionWorld *w) {
    u32 ev = 0;
    for (int i = (int)(seconds / DT + 0.5f); i > 0; i--) osk_mount_update(m, in, DT, w, NULL, NULL), ev |= m->events;
    return ev;
}
static OskMountInput stick(f32 right, f32 forward, f32 yaw) {
    OskMountInput in;
    memset(&in, 0, sizeof in);
    in.right = right, in.forward = forward, in.aim_yaw = yaw;
    return in;
}
static void on(OskMountState *m, f32 x, f32 y, f32 z, f32 heading) {
    const f32 p[3] = {x, y, z};
    osk_mount_init(m);
    CHECK(osk_mount_enter(m, HORSE, p, heading) == 1);
}
static f32 over(const OskMountState *m) { return sqrtf(m->vel[0] * m->vel[0] + m->vel[1] * m->vel[1]); }

static void test_speeds(void) {
    OskMountState m;
    on(&m, 0.f, 0.f, 0.f, 0.f);
    OskMountInput in = stick(0.f, 0.45f, 0.f), none = stick(0.f, 0.f, 0.f);
    run(&m, &in, 1.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_WALK);
    CHECK_NEAR(over(&m), 125.11f, 0.5);
    in.forward = 1.f;
    run(&m, &in, 1.f, NULL);
    CHECK(m.gait == OSK_HORSE_GAIT_GALLOP);
    CHECK_NEAR(over(&m), 450.f, 0.5);
    /* W held for a half, for one and a half seconds: 215 and 643 units in the original */
    on(&m, 0.f, 0.f, 0.f, 0.f);
    run(&m, &in, 0.5f, NULL), run(&m, &none, 1.5f, NULL);
    CHECK_NEAR(m.pos[1], 215.f, 20.);
    on(&m, 0.f, 0.f, 0.f, 0.f);
    run(&m, &in, 1.5f, NULL), run(&m, &none, 1.5f, NULL);
    CHECK_NEAR(m.pos[1], 660.f, 25.);
    CHECK(over(&m) == 0.f && m.gait == OSK_HORSE_GAIT_IDLE);

    /* it sprints as long as its stamina lasts, then runs until the button is let go */
    on(&m, 0.f, 0.f, 0.f, 0.f);
    osk_mount_set_horse(&m, 106.f, 10.f, 1.f);
    in.sprint = 1;
    run(&m, &in, 2.f, NULL);
    CHECK(m.sprinting && m.gait == OSK_HORSE_GAIT_SPRINT);
    CHECK_NEAR(over(&m), 600.f, 0.5);
    CHECK_NEAR(m.stamina, 86.f, 0.5);
    run(&m, &in, 10.f, NULL);
    CHECK(!m.sprinting && m.tired && over(&m) < 451.f);
    in.sprint = 0;
    run(&m, &in, 3.f, NULL);
    CHECK(!m.tired && m.stamina > 15.f);
    in.sprint = 1;
    run(&m, &in, 0.1f, NULL);
    CHECK(m.sprinting);
}

/* D held for so many frames, in the original: so many degrees. */
static void test_turning(void) {
    static const struct { int frames; f32 deg; } kSeen[] = {{6, 5.24f}, {12, 19.99f}, {18, 33.22f}, {24, 46.6f}, {36, 73.5f}};
    OskMountState m;
    const OskMountInput right = stick(1.f, 0.f, 0.f), back = stick(0.f, -1.f, 0.f), none = stick(0.f, 0.f, 0.f);
    for (u32 i = 0; i < sizeof kSeen / sizeof kSeen[0]; i++) {
        on(&m, 0.f, 0.f, 0.f, 0.f);
        run(&m, &right, (f32)kSeen[i].frames * DT, NULL), run(&m, &none, 1.f, NULL);
        CHECK_NEAR(m.heading * 57.29578f, kSeen[i].deg, 2.);
    }
    run(&m, &right, 2.f, NULL); /* to where the stick points, not past it */
    CHECK_NEAR(m.heading, 1.5708f, 0.01);
    run(&m, &back, 2.f, NULL); /* there is no way back: it turns round */
    CHECK_NEAR(fabsf(m.heading), 3.14159f, 0.01);
}

static void test_jump_and_fall(void) {
    OskMountState m;
    OskCollisionWorld *w = test_world();
    test_floor(w, -4000.f, -400.f, 4000.f, 1500.f, 0.f);
    on(&m, 0.f, 0.f, 0.f, 0.f);
    OskMountInput in = stick(0.f, 0.f, 0.f);
    in.jump = 1; /* standing: it rears, and goes nowhere */
    CHECK(run(&m, &in, DT, w) & OSK_MOUNT_EV_REAR);
    in.jump = 0, in.forward = 1.f;
    CHECK(!(run(&m, &in, 1.f, w) & OSK_MOUNT_EV_JUMP) && fabsf(m.pos[1]) < 1.f);
    run(&m, &in, 1.5f, w); /* down again: off it goes, and jumps */
    in.jump = 1;
    u32 ev = run(&m, &in, DT, w);
    in.jump = 0;
    CHECK(!osk_mount_alight(&m)); /* nobody gets off now */
    f32 top = 0.f;
    for (int i = 0; i < 90; i++) ev |= run(&m, &in, DT, w), top = m.pos[2] > top ? m.pos[2] : top;
    CHECK((ev & OSK_MOUNT_EV_JUMP) && (ev & OSK_MOUNT_EV_LAND) && m.grounded);
    CHECK_NEAR(top, OSK_HORSE_JUMP_HEIGHT, 6.);

    /* over the edge */
    test_floor(w, -4000.f, 1500.f, 4000.f, 8000.f, -900.f);
    ev = 0;
    for (int i = 0; i < 300 && !(ev & OSK_MOUNT_EV_LAND); i++) ev = run(&m, &in, DT, w);
    CHECK(ev & OSK_MOUNT_EV_LAND);
    CHECK_NEAR(m.fell, 900.f, 15.);
}

static void test_ground(void) {
    OskMountState m;
    const OskMountInput in = stick(0.f, 1.f, 0.f), none = stick(0.f, 0.f, 0.f);
    OskCollisionWorld *w = test_world();
    test_floor(w, -400.f, -400.f, 400.f, 100.f, 0.f);
    { /* 50 degrees: it stands before that, whoever rides it, and does not climb it (the original: not at 48 to 51 degrees) */
        const f32 a[3] = {-200.f, 50.f, 0.f}, b[3] = {200.f, 50.f, 0.f}, c[3] = {200.f, 350.f, 357.5f}, d[3] = {-200.f, 350.f, 357.5f};
        test_quad(w, a, b, c, d, 300);
    }
    on(&m, 0.f, 0.f, 0.f, 0.f);
    run(&m, &in, 2.f, w);
    CHECK(m.pos[2] < 25.f && m.pos[1] < 90.f);

    /* up and down a hillside of 44 degrees it gallops as on the level, as fast along the slope */
    w = test_world();
    {
        const f32 a[3] = {-3000.f, -3000.f, -2897.f}, b[3] = {3000.f, -3000.f, -2897.f}, c[3] = {3000.f, 3000.f, 2897.f}, d[3] = {-3000.f, 3000.f, 2897.f};
        test_quad(w, a, b, c, d, 1);
    }
    for (int down = 0; down < 2; down++) {
        const OskMountInput to = stick(0.f, 1.f, down ? 3.14159265f : 0.f);
        on(&m, 0.f, 0.f, 20.f, to.aim_yaw);
        run(&m, &to, 1.5f, w);
        const f32 y = m.pos[1], z = m.pos[2];
        run(&m, &to, 1.f, w);
        CHECK_NEAR(hypotf(m.pos[1] - y, m.pos[2] - z), 450.f, 8.);
        CHECK_NEAR(over(&m), 450.f, 5.);
        CHECK(m.gait == OSK_HORSE_GAIT_GALLOP && m.grounded);
    }

    /* a wall ahead: the whole horse stays before it and does not gallop on the spot */
    w = test_world();
    test_floor(w, -2000.f, -400.f, 2000.f, 2000.f, 0.f);
    test_wall_y(w, 600.f, -2000.f, 2000.f, 0.f, 400.f);
    on(&m, 0.f, 0.f, 0.f, 0.f);
    run(&m, &in, 2.5f, w);
    CHECK(m.pos[1] < 600.f - OSK_HORSE_HALF_LEN + 4.f && m.pos[1] > 600.f - OSK_HORSE_HALF_LEN - 20.f);
    CHECK(m.gait == OSK_HORSE_GAIT_IDLE || m.gait == OSK_HORSE_GAIT_WALK);
    const OskMountInput slant = stick(1.f, 1.f, 0.f); /* along it, met at a slant */
    const f32 x = m.pos[0];
    run(&m, &slant, 2.f, w);
    CHECK(m.pos[0] > x + 250.f && m.pos[1] + OSK_HORSE_HALF_LEN * cosf(m.heading) < 606.f);

    /* somebody in the way */
    w = test_world();
    test_floor(w, -2000.f, -400.f, 2000.f, 2000.f, 0.f);
    const OskBlocker man = {{0.f, 500.f, 0.f}, 24.f, 128.f};
    OskMountInput at = in;
    at.blockers = &man, at.blocker_count = 1;
    on(&m, 0.f, 0.f, 0.f, 0.f);
    run(&m, &at, 2.f, w);
    CHECK(m.pos[1] < 500.f || fabsf(m.pos[0]) > 40.f);

    /* deep water: it floats with 0.7 of its height under and swims at its own speed; there he can get off as well */
    w = test_world();
    test_floor(w, -2000.f, -4000.f, 2000.f, 4000.f, -500.f);
    osk_collision_set_default_water(w, 1, 0.f);
    on(&m, 0.f, 0.f, -OSK_HORSE_SWIM_DEPTH, 0.f);
    run(&m, &in, 3.f, w);
    CHECK(m.swimming);
    CHECK_NEAR(m.pos[2], -OSK_HORSE_SWIM_DEPTH, 6.);
    CHECK_NEAR(over(&m), 210.f, 2.);
    run(&m, &none, 1.f, w);
    CHECK(osk_mount_alight(&m) == 1);
    f32 p[3];
    osk_mount_side(&m, w, 24.f, 128.f, p);
    CHECK_NEAR(p[2], -0.7f * 128.f, 6.); /* he floats as well */
}

static void test_on_and_off(void) {
    OskMountState m;
    const f32 at[3] = {0.f, 0.f, 0.f};
    f32 p[3];
    const OskMountInput in = stick(0.f, 1.f, 0.f);
    on(&m, 0.f, 0.f, 0.f, 0.f);
    osk_mount_climb(&m);
    CHECK(!osk_mount_in_saddle(&m) && !osk_mount_can_cast_magic(&m) && !osk_mount_alight(&m));
    CHECK(!(run(&m, &in, OSK_RIDE_MOUNT_S - 0.1f, NULL) & OSK_MOUNT_EV_SEATED) && m.pos[1] == 0.f); /* it waits for him */
    CHECK((run(&m, &in, 0.2f, NULL) & OSK_MOUNT_EV_SEATED) && osk_mount_in_saddle(&m));
    CHECK(osk_mount_alight(&m) == 1 && !osk_mount_alight(&m));
    const OskMountInput none = stick(0.f, 0.f, 0.f);
    CHECK(run(&m, &none, OSK_RIDE_DISMOUNT_S + 0.05f, NULL) & OSK_MOUNT_EV_OFF);
    CHECK(osk_mount_exit(&m, p) == 1 && !m.active && osk_mount_can_cast_magic(&m) && !osk_mount_exit(&m, p));
    CHECK_NEAR(p[0], m.pos[0] - 111.6f, 0.5); /* at its left */

    /* a wall there: at its right */
    OskCollisionWorld *w = test_world();
    test_floor(w, -2000.f, -2000.f, 2000.f, 2000.f, 0.f);
    const f32 a[3] = {-60.f, -500.f, 0.f}, b[3] = {-60.f, 500.f, 0.f}, c[3] = {-60.f, 500.f, 400.f}, d[3] = {-60.f, -500.f, 400.f};
    test_quad(w, a, b, c, d, 200);
    CHECK(osk_mount_enter(&m, HORSE, at, 0.f));
    osk_mount_side(&m, w, 24.f, 128.f, p);
    CHECK(p[0] > 60.f);

    /* fast travel in the saddle: the horse comes along, with the stamina it has left; a save made on the way knows it */
    const f32 dest[3] = {1000.f, 2000.f, 50.f};
    osk_mount_set_horse(&m, 200.f, 7.f, 1.f);
    m.stamina = 40.f;
    CHECK(osk_mount_carry(&m, dest, 1.2f) && !m.active && osk_mount_pending(&m) == HORSE);
    OskMountSave sv;
    osk_mount_save_fill(&m, &sv);
    OskMountState n;
    osk_mount_init(&n);
    CHECK(osk_mount_save_apply(&n, &sv, sizeof sv) && osk_mount_pending(&n) == HORSE);
    CHECK(osk_mount_resume(&m, dest) && m.active && m.pos[1] == 2000.f && m.stamina == 40.f);
    CHECK(osk_mount_resume(&n, dest) && n.pos[1] == 2000.f && n.stamina == 40.f);
    osk_mount_exit(&m, p);
    CHECK(!osk_mount_carry(&m, dest, 0.f) && !osk_mount_pending(&m));
}

static u32 s_steps;
static void hoof(void *user, const char *e) { (void)user; if (!strncmp(e, "Foot", 4)) s_steps++; }
static f32 share(const OskRidePose *p, u32 clip) {
    f32 w = 0.f;
    for (u32 i = 0; i < p->n; i++) if (p->l[i].clip == clip) w += p->l[i].w;
    return w;
}
static void test_clips(void) {
    OskMountState m;
    OskMountInput in = stick(0.f, 1.f, 0.f);
    on(&m, 0.f, 0.f, 0.f, 0.f);
    for (int i = 0; i < 180; i++) {
        osk_mount_update(&m, &in, DT, NULL, hoof, NULL);
        f32 sum = 0.f;
        for (u32 k = 0; k < m.anim.pose.n; k++) sum += m.anim.pose.l[k].w;
        CHECK_NEAR(sum, 1.f, 1e-3);
    }
    CHECK(share(&m.anim.pose, OSK_RIDE_RUN) > 0.95f);
    CHECK(s_steps > 12 && s_steps < 60);
    in.sprint = 1;
    run(&m, &in, 1.f, NULL);
    CHECK(share(&m.anim.pose, OSK_RIDE_SPRINT) > 0.95f);
    in = stick(0.f, 0.f, 0.f);
    run(&m, &in, 2.f, NULL);
    CHECK(share(&m.anim.pose, OSK_RIDE_RUN) == 0.f && share(&m.anim.pose, OSK_RIDE_SPRINT) == 0.f);
    osk_mount_climb(&m);
    run(&m, &in, 0.8f, NULL);
    CHECK(share(&m.anim.pose, OSK_RIDE_MOUNT) > 0.95f);
}

int main(void) {
    test_speeds();
    test_turning();
    test_jump_and_fall();
    test_ground();
    test_on_and_off();
    test_clips();
    TEST_REPORT();
}
