/* The player as a werewolf (engine/game/beast.h): what it does next, what its clips say, how the two attack buttons are read. */
#include "game_test.h"
#include "game/beast.h"

#include <math.h>
#include <string.h>

#define DT (1.f / 60.f)
static struct { u32 swings, hits, bites, howls, feet, sounds; char last[40]; } H;
static void hear(void *user, u32 kind, const char *name) {
    (void)user;
    if (kind == OSK_BEAST_EV_SWING) H.swings++;
    if (kind == OSK_BEAST_EV_HIT) H.hits++;
    if (kind == OSK_BEAST_EV_BITE) H.bites++;
    if (kind == OSK_BEAST_EV_HOWL) H.howls++;
    if (kind == OSK_BEAST_EV_FOOT) H.feet++;
    if (kind == OSK_BEAST_EV_SOUND) H.sounds++;
    if (name) strncpy(H.last, name, sizeof H.last - 1);
}
/* Every pose is whole: the shares add up to 1, times are inside the clips, nothing is not a number. */
static int whole(const OskBeast *b) {
    f32 sum = 0.f;
    for (u32 i = 0; i < b->pose.n; i++) {
        const OskBeastLayer *l = &b->pose.l[i];
        if (l->clip >= OSK_BEAST_CLIPS || !(l->t >= 0.f) || l->t > osk_beast_clip_len[l->clip] + 0.05f || !(l->w >= 0.f) || l->w > 1.001f) return 0;
        if (!l->upper) sum += l->w;
    }
    return fabsf(sum - 1.f) < 0.01f;
}
static int run(OskBeast *b, OskBeastIn *in, f32 seconds) {
    int ok = 1;
    for (f32 t = 0.f; t < seconds; t += DT) {
        osk_beast_step(b, in, DT, hear, NULL);
        ok &= whole(b);
        in->wish = in->stagger = in->howl = in->feed = in->jumped = 0;
    }
    return ok;
}
static OskBeastIn on_ground(f32 right, f32 ahead) {
    OskBeastIn in;
    memset(&in, 0, sizeof in);
    in.vel[0] = right, in.vel[1] = ahead, in.grounded = in.ready = 1;
    return in;
}

static void test_moving(void) {
    OskBeast b;
    osk_beast_begin(&b, 7);
    OskBeastIn in = on_ground(0.f, 0.f);
    CHECK(run(&b, &in, 20.f)); /* the restless clips come and go */
    CHECK(b.state == OSK_BEAST_ST_STAND);
    memset(&H, 0, sizeof H);
    for (int k = 0; k < 16; k++) { /* all ways, walking and running */
        const f32 a = (f32)k * 0.3927f, v = k & 1 ? OSK_BEAST_WALK : OSK_BEAST_RUN;
        in = on_ground(sinf(a) * v, cosf(a) * v);
        CHECK(run(&b, &in, 1.5f));
        CHECK(b.state == OSK_BEAST_ST_MOVE);
    }
    CHECK(H.feet > 30);
    in = on_ground(0.f, OSK_BEAST_SPRINT_V);
    in.sprint = 1;
    memset(&H, 0, sizeof H);
    CHECK(run(&b, &in, 3.f));
    CHECK(b.state == OSK_BEAST_ST_SPRINT);
    CHECK(H.feet >= 8 && !strncmp(H.last, "Foot", 4));
    in = on_ground(0.f, 0.f);
    in.turn = 2.f;
    CHECK(run(&b, &in, 1.f));
    CHECK(b.state == OSK_BEAST_ST_TURN);
    in = on_ground(0.f, 0.f);
    CHECK(run(&b, &in, 1.f));
    CHECK(b.state == OSK_BEAST_ST_STAND);
}

static void test_air_and_water(void) {
    OskBeast b;
    osk_beast_begin(&b, 7);
    OskBeastIn in = on_ground(0.f, 300.f);
    (void)run(&b, &in, 0.5f);
    in.jumped = 1, in.grounded = 0, in.vz = 300.f;
    CHECK(run(&b, &in, 0.1f));
    CHECK(b.state == OSK_BEAST_ST_JUMP);
    in.vz = -200.f;
    CHECK(run(&b, &in, 0.5f));
    CHECK(b.state == OSK_BEAST_ST_FALL);
    in.wish = OSK_BEAST_W_LEFT; /* no blows in the air */
    CHECK(run(&b, &in, 0.1f));
    CHECK(b.state == OSK_BEAST_ST_FALL);
    in = on_ground(0.f, 0.f);
    CHECK(run(&b, &in, 0.05f));
    CHECK(b.state == OSK_BEAST_ST_LAND);
    CHECK(run(&b, &in, 1.f));
    CHECK(b.state == OSK_BEAST_ST_STAND);
    in.grounded = 0, in.vz = -100.f; /* a step down */
    CHECK(run(&b, &in, 0.2f));
    CHECK(b.state == OSK_BEAST_ST_STAND);
    in.vz = -500.f;
    CHECK(run(&b, &in, 0.1f));
    CHECK(b.state == OSK_BEAST_ST_FALL);
    in.swim = 1, in.vel[1] = 100.f;
    CHECK(run(&b, &in, 9.f));
    CHECK(b.state == OSK_BEAST_ST_SWIM);
}

/* One blow from its button to its end. */
static void blow(f32 v, int sprint, u32 wish, u32 want, u32 hits) {
    for (u32 seed = 1; seed < 40; seed += 5) {
        OskBeast b;
        osk_beast_begin(&b, seed * 7919u);
        OskBeastIn in = on_ground(0.f, v);
        in.sprint = (u8)sprint;
        (void)run(&b, &in, 1.f);
        memset(&H, 0, sizeof H);
        in.wish = (u8)wish;
        CHECK(run(&b, &in, 0.03f));
        CHECK(b.state == OSK_BEAST_ST_ATTACK && b.attack == want);
        CHECK(run(&b, &in, 4.f));
        CHECK(b.state != OSK_BEAST_ST_ATTACK);
        CHECK(H.swings >= 1);
        CHECK(hits ? H.hits == hits : H.hits >= 1);
    }
}
static void test_blows(void) {
    const f32 run_v = OSK_BEAST_RUN, sprint_v = OSK_BEAST_SPRINT_V;
    blow(0.f, 0, OSK_BEAST_W_LEFT, OSK_BEAST_ATK_LEFT, 1);
    blow(0.f, 0, OSK_BEAST_W_RIGHT, OSK_BEAST_ATK_RIGHT, 1);
    blow(run_v, 0, OSK_BEAST_W_LEFT, OSK_BEAST_ATK_LEFT, 1);
    blow(run_v, 0, OSK_BEAST_W_RIGHT, OSK_BEAST_ATK_RIGHT, 1);
    blow(0.f, 0, OSK_BEAST_W_LEFT_POWER, OSK_BEAST_ATK_LEFT_POWER, 0);
    blow(0.f, 0, OSK_BEAST_W_RIGHT_POWER, OSK_BEAST_ATK_RIGHT_POWER, 0);
    blow(run_v, 0, OSK_BEAST_W_LEFT_POWER, OSK_BEAST_ATK_LEFT_RUN_POWER, 0);
    blow(run_v, 0, OSK_BEAST_W_RIGHT_POWER, OSK_BEAST_ATK_RIGHT_RUN_POWER, 0);
    blow(0.f, 0, OSK_BEAST_W_BOTH, OSK_BEAST_ATK_BACKHAND, 0);
    blow(run_v, 0, OSK_BEAST_W_BOTH, OSK_BEAST_ATK_BACKHAND, 0);
    blow(sprint_v, 1, OSK_BEAST_W_LEFT, OSK_BEAST_ATK_LEFT_SPRINT, 0);
    blow(sprint_v, 1, OSK_BEAST_W_RIGHT, OSK_BEAST_ATK_RIGHT_SPRINT, 0);
    blow(sprint_v, 1, OSK_BEAST_W_BOTH, OSK_BEAST_ATK_DUAL_SPRINT, 0);
    CHECK_NEAR(osk_beast_blow(OSK_BEAST_ATK_LEFT_SPRINT)->damage, 2.f, 0.001f);
    CHECK(osk_beast_blow(OSK_BEAST_ATK_LEFT_SPRINT)->knocks && !osk_beast_blow(OSK_BEAST_ATK_DUAL_SPRINT)->knocks);
    CHECK_NEAR(osk_beast_blow(OSK_BEAST_ATK_BACKHAND)->stamina, 3.f, 0.001f);
}
static void test_chain(void) { /* the other claw follows before the first one's clip is over; the same claw does not at once */
    OskBeast b;
    osk_beast_begin(&b, 3);
    OskBeastIn in = on_ground(0.f, 0.f);
    (void)run(&b, &in, 0.5f);
    in.wish = OSK_BEAST_W_LEFT;
    (void)run(&b, &in, 0.1f);
    CHECK(!osk_beast_can(&b, OSK_BEAST_W_RIGHT));
    f32 t = 0.1f;
    while (b.state == OSK_BEAST_ST_ATTACK && !osk_beast_can(&b, OSK_BEAST_W_RIGHT)) (void)run(&b, &in, DT * 0.5f), t += DT;
    CHECK(b.state == OSK_BEAST_ST_ATTACK && t < 1.f);
    in.wish = OSK_BEAST_W_RIGHT;
    (void)run(&b, &in, DT * 0.5f);
    CHECK(b.attack == OSK_BEAST_ATK_RIGHT);
}
static void test_others(void) {
    OskBeast b;
    f32 ahead;
    osk_beast_begin(&b, 3);
    OskBeastIn in = on_ground(0.f, 0.f);
    (void)run(&b, &in, 0.5f);
    memset(&H, 0, sizeof H);
    in.howl = 1;
    CHECK(run(&b, &in, 0.5f));
    CHECK(b.state == OSK_BEAST_ST_HOWL && !H.howls && H.sounds == 1);
    CHECK(run(&b, &in, 0.4f));
    CHECK(H.howls == 1);
    CHECK(run(&b, &in, 3.f));
    CHECK(H.howls == 1 && b.state == OSK_BEAST_ST_STAND);
    memset(&H, 0, sizeof H);
    in.feed = 1;
    CHECK(run(&b, &in, 1.f));
    CHECK(b.state == OSK_BEAST_ST_FEED && osk_beast_rooted(&b, &ahead));
    in.stagger = 2; /* it does not leave its meal for a blow */
    CHECK(run(&b, &in, 1.f));
    CHECK(b.state == OSK_BEAST_ST_FEED);
    CHECK(run(&b, &in, 12.f));
    CHECK(b.state == OSK_BEAST_ST_STAND && H.bites >= 3 && H.sounds >= 1);
    in.wish = OSK_BEAST_W_LEFT;
    (void)run(&b, &in, 0.1f);
    in.stagger = 1;
    CHECK(run(&b, &in, 0.1f));
    CHECK(b.state == OSK_BEAST_ST_STAGGER && osk_beast_rooted(&b, &ahead));
    CHECK(run(&b, &in, 2.f));
    CHECK(b.state == OSK_BEAST_ST_STAND && !osk_beast_rooted(&b, &ahead));
}
static void test_hands(void) {
    OskBeastHands h;
    memset(&h, 0, sizeof h);
    CHECK(osk_beast_hands(&h, 1, 0, 0.3f, DT) == OSK_BEAST_W_NONE);
    CHECK(osk_beast_hands(&h, 0, 0, 0.3f, DT) == OSK_BEAST_W_LEFT);
    CHECK(osk_beast_hands(&h, 0, 0, 0.3f, DT) == OSK_BEAST_W_NONE);
    u32 n = 0, what = 0, seen[4] = {0}, at[4] = {0};
    for (int i = 0; i < 180; i++) { /* the press strikes, the button held on is a power attack, and two seconds later one more */
        const u32 w = osk_beast_hands(&h, 0, 1, 0.3f, DT);
        if (w && n < 4) seen[n] = w, at[n++] = (u32)i;
    }
    CHECK(n == 3 && seen[0] == OSK_BEAST_W_RIGHT && seen[1] == OSK_BEAST_W_RIGHT_POWER && seen[2] == OSK_BEAST_W_RIGHT_POWER);
    CHECK(at[0] <= 4 && at[1] >= 17 && at[1] <= 20 && at[2] - at[1] >= 118 && at[2] - at[1] <= 122);
    CHECK(osk_beast_hands(&h, 0, 0, 0.3f, DT) == OSK_BEAST_W_NONE); /* let go: it was that already */
    n = 0;
    for (int i = 0; i < 60; i++) {
        const u32 w = osk_beast_hands(&h, i > 1, 1, 0.3f, DT);
        if (w) n++, what = w;
    }
    CHECK(n == 1 && what == OSK_BEAST_W_BOTH);
}

int main(void) {
    test_moving();
    test_air_and_water();
    test_blows();
    test_chain();
    test_others();
    test_hands();
    TEST_REPORT();
}
