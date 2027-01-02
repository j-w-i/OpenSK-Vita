#include "game_test.h"

static OskGameSettings s;
static const f32 origin[3] = { 0, 0, 0.5f };

static OskPlayer spawn(const f32 pos[3], const OskCollisionWorld *w) {
    OskPlayer p;
    osk_player_init(&p, &s, pos, 0);
    test_run(&p, NULL, 20, 1.0f / 60, w);
    return p;
}

static OskCollisionWorld *flat(void) {
    OskCollisionWorld *w = test_world();
    test_floor(w, -3000, -3000, 3000, 6000, 0);
    return w;
}

static void test_dash(void) { /* Whirlwind Sprint: the whole way, then a stop */
    OskCollisionWorld *w = flat();
    for (int k = 0; k < 3; k++)
        for (int hz = 30; hz <= 60; hz += 30) {
            OskPlayer p = spawn(origin, w);
            const OskInput none = {0};
            const f32 want = 1000.f + 500.f * (f32)k;
            osk_player_dash(&p, 0.f, want / (17.f / 30.f), 17.f / 30.f);
            test_run(&p, &none, 2 * hz, 1.f / (f32)hz, w);
            CHECK_NEAR(p.pos[1], want, 0.01f * want);
            CHECK(fabsf(p.vel[1]) < 1.f);
        }
}
static void test_speeds(void) {
    OskCollisionWorld *w = flat();
    struct { f32 stick; u32 buttons; f32 lx, ly, speed; } cases[] = {
        { 1.0f, 0, 0, -1, 370 },     /* run forward */
        { 0.5f, 0, 0, -0.5f, 80.1f },/* walk forward */
        { 1.0f, 0x0100, 0, -1, 500 },/* sprint */
        { 1.0f, 0, 0, 1, 205.25f },  /* run backward */
        { 1.0f, 0, 1, 0, 370 },      /* strafe */
    };
    for (u32 i = 0; i < 5; i++) {
        OskPlayer p = spawn(origin, w);
        CHECK(p.grounded);
        OskInput in = test_forward(0);
        in.lx = cases[i].lx;
        in.ly = cases[i].ly;
        in.buttons = cases[i].buttons;
        test_run(&p, &in, 60, 1.0f / 60, w);
        f32 x0 = p.pos[0], y0 = p.pos[1];
        test_run(&p, &in, 60, 1.0f / 60, w);
        f32 d = sqrtf((p.pos[0] - x0) * (p.pos[0] - x0) + (p.pos[1] - y0) * (p.pos[1] - y0));
        CHECK_NEAR(d, cases[i].speed, cases[i].speed * 0.01);
        CHECK(p.grounded);
        CHECK_NEAR(p.pos[2], 0.5, 0.3);
    }
    /* movement is relative to the view yaw: yaw +90 degrees runs towards +X */
    OskPlayer p = spawn(origin, w);
    p.view_yaw = 1.57079633f;
    OskInput in = test_forward(1);
    test_run(&p, &in, 60, 1.0f / 60, w);
    CHECK(p.pos[0] > 300 && fabsf(p.pos[1]) < 1);
}

static void test_jump(void) {
    OskCollisionWorld *w = flat();
    const f32 rates[2] = { 1.0f / 60, 1.0f / 30 };
    for (int r = 0; r < 2; r++) {
        OskPlayer p = spawn(origin, w);
        f32 z0 = p.pos[2], peak = z0, air = 0;
        OskInput in = test_forward(0);
        in.pressed = in.buttons = 0x1000;
        osk_player_update(&p, &in, rates[r], w);
        CHECK(p.jumped && !p.grounded);
        in.pressed = 0;
        int landed = 0;
        for (int i = 0; i < 300 && !landed; i++) {
            osk_player_update(&p, &in, rates[r], w);
            peak = fmaxf(peak, p.pos[2]);
            air += rates[r];
            landed = p.landed;
        }
        CHECK(landed);
        CHECK_NEAR(peak - z0, 76.0, 1.5); /* fJumpHeightMin */
        /* Asymmetric jump arc: ascent at g, descent at 1.35 * g (fInAirFallingCharGravityMult) */
        f32 t_up = sqrtf(2.0f * 76.0f / 686.7f);
        f32 t_dn = sqrtf(2.0f * 76.0f / (686.7f * 1.35f));
        CHECK_NEAR(air, t_up + t_dn, 0.05);
        CHECK_NEAR(p.last_fall_height, 76.0, 2.0);
        CHECK_NEAR(p.pos[2], 0.5, 0.3);
    }
    /* a jump press on a frame with no substep is not lost */
    OskPlayer p = spawn(origin, w);
    OskInput in = test_forward(0);
    in.pressed = 0x1000;
    osk_player_update(&p, &in, 0.004f, w);
    in.pressed = 0;
    test_run(&p, &in, 4, 0.005f, w);
    CHECK(!p.grounded && p.pos[2] > 1);
}

static void test_steps(void) {
    const f32 heights[4] = { 8, 30, 45, 100 };
    for (int h = 0; h < 4; h++) {
        for (int walk = 0; walk < 2; walk++) {
            OskCollisionWorld *w = flat();
            test_wall_y(w, 200, -500, 500, 0, heights[h]);
            test_floor(w, -500, 200, 500, 5000, heights[h]);
            OskPlayer p = spawn(origin, w);
            OskInput in = test_forward(walk ? 0.4f : 1.0f);
            test_run(&p, &in, walk ? 400 : 90, 1.0f / 60, w);
            if (heights[h] <= s.step_height) {
                CHECK(p.pos[1] > 260);
                CHECK_NEAR(p.pos[2], heights[h] + 0.5, 0.5);
                CHECK(p.grounded);
            } else {
                CHECK(p.pos[1] < 200 - 20);
                CHECK(p.pos[2] < s.step_height);
            }
        }
    }
    /* a step of 24 in a stair placed 1.43 times as large as made (Bthardamz's workshop: 34 units): he climbs it. One of
     * 34 made that high stops him, and so does one of 45 on that stair. */
    for (int k = 0; k < 3; k++) {
        const f32 scale = k == 1 ? 1.f : 1.43f, z = (k == 2 ? 45.f : 34.3f) / scale;
        const f32 v[18] = { -200, 0, 0, 200, 0, 0, 200, 0, z, -200, 0, z, 200, 400, z, -200, 400, z };
        const u16 idx[12] = { 0, 1, 2, 0, 2, 3, 3, 2, 4, 3, 4, 5 };
        const f32 m[12] = { scale, 0, 0, 0, 0, scale, 0, 200, 0, 0, scale, 0 };
        OskCollisionWorld *w = flat();
        osk_collision_add_instance(w, test_shape(v, 6, idx, 4), m, 1, 7);
        OskPlayer p = spawn(origin, w);
        OskInput in = test_forward(1);
        test_run(&p, &in, 90, 1.0f / 60, w);
        if (k == 0) {
            CHECK(p.pos[1] > 260);
            CHECK_NEAR(p.pos[2], 34.8, 0.5);
            CHECK(p.grounded);
        } else
            CHECK(p.pos[1] < 200 - 20);
    }
    /* staircase: 8 steps of 24 up, 30 deep, then back down */
    OskCollisionWorld *w = flat();
    for (int i = 0; i < 8; i++) {
        f32 y = 100 + 30.0f * (f32)i, z = 24.0f * (f32)(i + 1);
        test_wall_y(w, y, -500, 500, z - 24, z);
        test_floor(w, -500, y, 500, i == 7 ? 600 : y + 30, z);
    }
    OskPlayer p = spawn(origin, w);
    OskInput in = test_forward(1);
    test_run(&p, &in, 80, 1.0f / 60, w);
    CHECK(p.pos[1] > 330);
    CHECK_NEAR(p.pos[2], 192.5, 1);
    OskInput back = test_forward(1);
    back.ly = 1;
    test_run(&p, &back, 200, 1.0f / 60, w);
    CHECK(p.pos[1] < 50);
    CHECK_NEAR(p.pos[2], 0.5, 1);
    CHECK(p.grounded);
}

static void test_slopes(void) {
    const f32 deg[6] = { 20, 45, 46.7f, 47.6f, 60, 75 }; /* (the original: 46.8 up at full speed, 47.6 not at all) */
    for (int i = 0; i < 6; i++) {
        OskCollisionWorld *w = flat();
        f32 t = tanf(deg[i] * 3.14159265f / 180.0f);
        f32 a[3] = { -500, 200, 0 }, b[3] = { 500, 200, 0 }, c[3] = { 500, 700, 500 * t }, d[3] = { -500, 700, 500 * t };
        test_quad(w, a, b, c, d, 1);
        OskPlayer p = spawn(origin, w);
        OskInput in = test_forward(1);
        test_run(&p, &in, 90, 1.0f / 60, w); /* 1.5 s */
        if (deg[i] < 47) {
            CHECK(p.pos[1] > 410);
            CHECK(p.pos[2] > (p.pos[1] - 200) * t - 1);
            CHECK(p.grounded);
        } else {
            CHECK(p.pos[2] < 30);
            CHECK(p.pos[1] < 240);
        }
    }
    { /* a worn ramp (Kilkreath, NorPitWallFrontStairs01): 42 degrees with short faces of 52 in it is walked up and down */
        OskCollisionWorld *w = flat();
        f32 y = 200, z = 0;
        for (int i = 0; i < 16; i++) {
            const f32 dy = i & 1 ? 18.f : 46.f, dz = dy * tanf((i & 1 ? 52.f : 42.f) * 3.14159265f / 180.f);
            f32 a[3] = { -500, y, z }, b[3] = { 500, y, z }, c[3] = { 500, y + dy, z + dz }, d[3] = { -500, y + dy, z + dz };
            test_quad(w, a, b, c, d, 1);
            y += dy, z += dz;
        }
        OskPlayer p = spawn(origin, w);
        OskInput in = test_forward(1);
        int airborne = 0;
        for (int i = 0; i < 90; i++) osk_player_update(&p, &in, 1.0f / 60, w), airborne += !p.grounded;
        CHECK(p.pos[1] > 420 && p.pos[2] > 180);
        CHECK(airborne == 0);
    }
    /* a face of 55 degrees 48 units long, as measured in the original: between 40 and 31 degrees it is walked up (Hob's
     * Fall Cave, the only way out), between 35 and 42 it stops him (Blind Cliff Cave) */
    for (int k = 0; k < 2; k++) {
        const f32 deg3[3] = { k ? 35.f : 40.f, 55.f, k ? 42.f : 31.f }, len[3] = { 60.f, 48.f, 160.f };
        OskCollisionWorld *w = flat();
        f32 y = 200, z = 0;
        for (int i = 0; i < 3; i++) {
            const f32 dz = len[i] * tanf(deg3[i] * 3.14159265f / 180.f);
            f32 a[3] = { -500, y, z }, b[3] = { 500, y, z }, c[3] = { 500, y + len[i], z + dz }, d[3] = { -500, y + len[i], z + dz };
            test_quad(w, a, b, c, d, 1);
            y += len[i], z += dz;
        }
        OskPlayer p = spawn(origin, w);
        OskInput in = test_forward(1);
        test_run(&p, &in, 80, 1.0f / 60, w);
        if (k) CHECK(p.pos[1] < 280);
        else CHECK(p.pos[1] > 330);
        /* set down in the middle of it he stays there; down the other he creeps */
        const f32 mid[3] = { 0, 284, 60.f * tanf(deg3[0] * 3.14159265f / 180.f) + 60.f };
        p = spawn(mid, w);
        test_run(&p, NULL, 60, 1.0f / 60, w);
        CHECK(p.grounded);
        if (k) CHECK(p.pos[1] < 280 && p.pos[1] > 262);
        else CHECK(fabsf(p.pos[1] - 284) < 6);
    }
    /* walking down a 45 degree ramp stays glued to it (no hopping) */
    OskCollisionWorld *w = test_world();
    f32 a[3] = { -500, -100, 100 }, b[3] = { 500, -100, 100 }, c[3] = { 500, 900, -900 }, d[3] = { -500, 900, -900 };
    test_quad(w, a, b, c, d, 1);
    const f32 start[3] = { 0, 0, 11 };
    OskPlayer p = spawn(start, w);
    OskInput in = test_forward(1);
    int airborne = 0;
    for (int i = 0; i < 60; i++) {
        osk_player_update(&p, &in, 1.0f / 60, w);
        airborne += !p.grounded;
    }
    CHECK(airborne == 0);
    CHECK(p.pos[1] > 235);

    /* landing on an 80 degree face slides down it to the floor */
    OskCollisionWorld *steep = flat();
    f32 e[3] = { -500, 0, 0 }, f[3] = { 500, 0, 0 }, g[3] = { 500, 200, 1134.3f }, h[3] = { -500, 200, 1134.3f };
    test_quad(steep, e, f, g, h, 1);
    const f32 high[3] = { 0, 60, 400 };
    OskPlayer q;
    osk_player_init(&q, &s, high, 0);
    test_run(&q, NULL, 180, 1.0f / 60, steep);
    CHECK(q.grounded);
    CHECK_NEAR(q.pos[2], 0.5, 1);
}

static void test_walls_and_tunnelling(void) {
    OskCollisionWorld *w = flat();
    test_wall_y(w, 300, -3000, 3000, 0, 400);
    /* diagonal into the wall slides along it */
    OskPlayer p = spawn(origin, w);
    OskInput in = test_forward(0);
    in.lx = 0.7071f;
    in.ly = -0.7071f;
    test_run(&p, &in, 120, 1.0f / 30, w);
    CHECK_NEAR(p.pos[1], 300 - 24.5, 1);
    CHECK(p.pos[0] > 700);

    /* absurd speed at 30 Hz: never through the wall */
    OskGameSettings fast = s;
    fast.speed_mult = 40.0f; /* ~15000 u/s */
    fast.ground_accel = 1e7f;
    OskPlayer f;
    osk_player_init(&f, &fast, origin, 0);
    OskInput run = test_forward(1);
    for (int i = 0; i < 60; i++) {
        osk_player_update(&f, &run, 1.0f / 30, w);
        CHECK(f.pos[1] <= 300 - 23.9f);
    }

    /* long fall onto a floor with no thickness */
    const f32 sky[3] = { 0, 0, 20000 };
    OskPlayer d;
    osk_player_init(&d, &s, sky, 0);
    f32 lowest = sky[2];
    for (int i = 0; i < 400; i++) {
        osk_player_update(&d, NULL, 1.0f / 30, w);
        lowest = fminf(lowest, d.pos[2]);
    }
    CHECK(lowest > -0.5f && d.grounded);
    CHECK(d.last_fall_height > 19000);

    /* wedge: two walls meeting at an acute angle never let the player through */
    OskCollisionWorld *v = flat();
    f32 a[3] = { -200, 0, 0 }, b[3] = { 0, 400, 0 }, c[3] = { 0, 400, 300 }, e[3] = { -200, 0, 300 };
    f32 g[3] = { 200, 0, 0 }, h[3] = { 200, 0, 300 };
    test_quad(v, a, b, c, e, 1);
    test_quad(v, g, b, c, h, 1);
    OskPlayer wp = spawn(origin, v);
    test_run(&wp, &run, 200, 1.0f / 30, v);
    CHECK(wp.pos[1] < 400);
    CHECK(fabsf(wp.pos[0]) < (400 - wp.pos[1]) * 0.5f);
    CHECK_NEAR(wp.pos[2], 0.5, 1);
}

static u32 s_pool_open;
static u32 test_pool(void *user, f32 x, f32 y, f32 z[OSK_COL_WATER_MAX], u32 *open) {
    (void)user, (void)x, (void)y;
    *open = s_pool_open, z[0] = 0.f;
    return 1;
}
static void test_terrain_walk_and_water(void) {
    static f32 h[33 * 33];
    for (int j = 0; j < 33; j++)
        for (int i = 0; i < 33; i++) h[j * 33 + i] = 200.0f * sinf((f32)i * 0.5f) * cosf((f32)j * 0.4f);
    OskCollisionWorld *w = test_world();
    osk_collision_set_exterior(w, 1);
    CHECK(osk_collision_add_terrain_heights(w, 0, 0, h, NULL) == OSK_OK);
    f32 start[3] = { 2000, 200, 0 };
    osk_collision_terrain_height(w, start[0], start[1], &start[2], NULL);
    start[2] += 5;
    OskPlayer p = spawn(start, w);
    OskInput in = test_forward(1);
    int below = 0, air = 0;
    for (int i = 0; i < 600; i++) {
        osk_player_update(&p, &in, 1.0f / 30, w);
        f32 g;
        if (!osk_collision_terrain_height(w, p.pos[0], p.pos[1], &g, NULL)) below++;
        else if (p.pos[2] < g - 0.5f) below++;
        air += !p.grounded;
    }
    CHECK(below == 0);
    CHECK(air < 30);
    /* 600 frames would reach far past the cell: the unloaded neighbour stops the player */
    CHECK(p.pos[1] < 4096 && p.pos[1] > 3900);

    /* a cell without land, a slab in it: he is held till that is known, then walks on the slab, and is held again without it */
    OskCollisionWorld *r = test_world();
    osk_collision_set_exterior(r, 1);
    f32 r0[3] = {500, 500, 100}, r1[3] = {3500, 500, 100}, r2[3] = {3500, 3500, 100}, r3[3] = {500, 3500, 100};
    test_quad(r, r0, r1, r2, r3, 1);
    const f32 ledge[3] = {2000, 1000, 101};
    OskPlayer lp = spawn(ledge, r);
    test_run(&lp, &in, 60, 1.0f / 30, r);
    CHECK_NEAR(lp.pos[1], 1000, 0.1);
    CHECK(osk_collision_set_landless(r, 0, 0) == OSK_OK && !osk_collision_is_blocked_unloaded(r, 2000, 1000) && osk_collision_is_blocked_unloaded(r, 2000, 5000));
    test_run(&lp, &in, 60, 1.0f / 30, r);
    CHECK(lp.pos[1] > 1200 && lp.grounded);
    CHECK_NEAR(lp.pos[2], 100.5, 1);
    osk_collision_remove_cell(r, 0, 0);
    CHECK(osk_collision_is_blocked_unloaded(r, 2000, 1000));

    /* water: the player floats at swim depth and can leave the state when it drains */
    static f32 bed[33 * 33];
    for (int i = 0; i < 33 * 33; i++) bed[i] = -1000;
    OskCollisionWorld *sea = test_world();
    osk_collision_add_terrain_heights(sea, 0, 0, bed, NULL);
    osk_collision_set_water(sea, 0, 0, 0);
    const f32 drop[3] = { 1000, 1000, 50 };
    OskPlayer q;
    osk_player_init(&q, &s, drop, 0);
    test_run(&q, NULL, 600, 1.0f / 60, sea);
    CHECK(q.swimming);
    CHECK_NEAR(q.pos[2], -s.swim_depth, 1);

    /* he climbs out over an edge a step above the water, and stays in before a higher one or without room on it */
    for (int k = 0; k < 3; k++) {
        const f32 top = k == 1 ? 60.f : 5.f;
        OskCollisionWorld *quay = test_world();
        osk_collision_add_terrain_heights(quay, 0, 0, bed, NULL);
        osk_collision_set_water(quay, 0, 0, 0);
        f32 q0[3] = {500, 1300, top}, q1[3] = {1500, 1300, top}, q2[3] = {1500, 3000, top}, q3[3] = {500, 3000, top}, l0[3] = {500, 1300, -400}, l1[3] = {1500, 1300, -400};
        test_quad(quay, q0, q1, q2, q3, 1);
        test_quad(quay, l0, l1, q1, q0, 2);
        if (k == 2) {
            f32 c0[3] = {500, 1250, 70}, c1[3] = {1500, 1250, 70}, c2[3] = {1500, 3000, 70}, c3[3] = {500, 3000, 70};
            test_quad(quay, c0, c1, c2, c3, 3);
        }
        OskPlayer c;
        osk_player_init(&c, &s, drop, 0);
        test_run(&c, NULL, 300, 1.0f / 60, quay);
        CHECK(c.swimming);
        OskInput fwd = test_forward(0);
        fwd.ly = -1.f;
        test_run(&c, &fwd, 240, 1.0f / 60, quay);
        printf("quay %d: at %.0f %.0f, swims %d stands %d\n", k, (double)c.pos[1], (double)c.pos[2], c.swimming, c.grounded);
        if (k == 0) CHECK(c.grounded && !c.swimming && c.pos[1] > 1300);
        else CHECK(c.swimming && c.pos[1] < 1300);
    }
    /* a rim under the water he would step over on foot stops no swimmer; one too high to climb out over does */
    for (int high = 0; high < 2; high++) {
        OskCollisionWorld *rim = test_world();
        const f32 top = high ? s.step_height + 30.f : -s.swim_depth + 27.f;
        const f32 r0[3] = {0, 1200, -1000}, r1[3] = {3000, 1200, -1000}, r2[3] = {3000, 1200, top}, r3[3] = {0, 1200, top},
                  r4[3] = {3000, 3000, top}, r5[3] = {0, 3000, top};
        osk_collision_add_terrain_heights(rim, 0, 0, bed, NULL);
        osk_collision_set_water(rim, 0, 0, 0);
        test_quad(rim, r0, r1, r2, r3, 1);
        test_quad(rim, r3, r2, r4, r5, 1);
        OskPlayer sw;
        const f32 in_pool[3] = {1000, 1000, -s.swim_depth};
        osk_player_init(&sw, &s, in_pool, 0);
        test_run(&sw, NULL, 60, 1.0f / 60, rim);
        CHECK(sw.swimming);
        const OskInput on = test_forward(1);
        test_run(&sw, &on, 120, 1.0f / 60, rim);
        CHECK(high ? sw.pos[1] < 1200.f && sw.swimming : sw.pos[1] > 1300.f && !sw.swimming && sw.grounded);
    }

    /* a placed water is no deeper than the first solid thing under it: dry below a ledge, but not for who swims there */
    OskCollisionWorld *pool = test_world();
    osk_collision_add_terrain_heights(pool, 0, 0, bed, NULL);
    osk_collision_set_water_fn(pool, test_pool, NULL);
    f32 u0[3] = {1100, 0, -200}, u1[3] = {3000, 0, -200}, u2[3] = {3000, 3000, -200}, u3[3] = {1100, 3000, -200}, z;
    test_quad(pool, u0, u1, u2, u3, 1);
    const f32 dry[3] = {2000, 1000, -500}, wet[3] = {500, 1000, -500};
    CHECK(!osk_collision_water_height(pool, dry, &z) && osk_collision_water_height(pool, wet, &z) && z == 0.f);
    CHECK(osk_collision_water_height_in(pool, dry, 5.f, &z) && z == 0.f && !osk_collision_water_height_in(pool, dry, 400.f, &z));
    s_pool_open = 1; /* a flood is under the ledge as well */
    CHECK(osk_collision_water_height(pool, dry, &z) && z == 0.f);
}

static void test_wedge(void) {
    /* a V of two 70 degree faces: no walkable ground, but the player must be able to jump out */
    OskCollisionWorld *w = test_world();
    f32 a[3] = { -500, 0, 0 }, b[3] = { 500, 0, 0 }, c[3] = { 500, 200, 549.5f }, d[3] = { -500, 200, 549.5f };
    f32 e[3] = { 500, -200, 549.5f }, f[3] = { -500, -200, 549.5f };
    test_quad(w, a, b, c, d, 1);
    test_quad(w, a, b, e, f, 1);
    const f32 start[3] = { 0, 0, 300 };
    OskPlayer p;
    osk_player_init(&p, &s, start, 0);
    test_run(&p, NULL, 240, 1.0f / 60, w);
    int grounded = 0;
    for (int i = 0; i < 60; i++) {
        osk_player_update(&p, NULL, 1.0f / 60, w);
        grounded += p.grounded;
    }
    CHECK(grounded == 60);
    OskInput in = test_forward(0);
    in.pressed = 0x1000;
    osk_player_update(&p, &in, 1.0f / 60, w);
    CHECK(p.jumped);
}

/* Shut in between four things too high to leap over: the game sees it and sets him down beside them; with one side open, or
 * against a mere wall, it leaves him alone. */
static void test_held(void) {
    for (int sides = 1; sides <= 4; sides++) {
        OskCollisionWorld *w = flat();
        const f32 r = 32.f, z = 105.f, c[4][2] = {{-r, -r}, {r, -r}, {r, r}, {-r, r}};
        for (int k = 0; k < sides; k++) {
            const f32 *a = c[k], *b = c[(k + 1) & 3];
            const f32 p0[3] = {a[0], a[1], 0}, p1[3] = {b[0], b[1], 0}, p2[3] = {b[0], b[1], z}, p3[3] = {a[0], a[1], z};
            test_quad(w, p0, p1, p2, p3, 1);
            test_quad(w, p1, p0, p3, p2, 1);
        }
        OskPlayer p = spawn(origin, w);
        const int held = osk_player_held(&p, w, 0.f);
        CHECK(held == (sides == 4));
        if (!held) continue;
        CHECK(osk_player_free(&p, w, 0.f, cosf(s.max_slope)));
        CHECK(fabsf(p.pos[0]) > r || fabsf(p.pos[1]) > r);
        CHECK(fabsf(p.pos[0]) < 160.f && fabsf(p.pos[1]) < 160.f && fabsf(p.pos[2]) < 2.f);
        CHECK(!osk_player_held(&p, w, 0.f));
    }
}

/* A hole he can walk about in but not leave: no way leads out; with one side open some way does (app.c's player_trapped). */
static void test_trapped(void) {
    for (int sides = 3; sides <= 4; sides++) {
        OskCollisionWorld *w = flat();
        const f32 r = 70.f, z = 220.f, c[4][2] = {{-r, -r}, {r, -r}, {r, r}, {-r, r}};
        for (int k = 0; k < sides; k++) {
            const f32 *a = c[k], *b = c[(k + 1) & 3];
            const f32 p0[3] = {a[0], a[1], 0}, p1[3] = {b[0], b[1], 0}, p2[3] = {b[0], b[1], z}, p3[3] = {a[0], a[1], z};
            test_quad(w, p0, p1, p2, p3, 1);
            test_quad(w, p1, p0, p3, p2, 1);
        }
        OskPlayer p = spawn(origin, w);
        CHECK(!osk_player_held(&p, w, 0.f)); /* (he moves: that one sees nothing) */
        OskWayOut o = {0};
        int out, calls = 1;
        for (; (out = osk_player_way_out(&o, &p, w, 3, 160.f)) < 0; calls++) {}
        CHECK(out == (sides == 3) && calls <= 240);
    }
}

static void test_blocked_cache(void) {
    /* pushing into a V corner: the blocked-move cache gives bit-identical results to recomputing */
    OskCollisionWorld *w = flat();
    f32 a[3] = { -200, 0, 0 }, b[3] = { 0, 400, 0 }, c[3] = { 0, 400, 300 }, e[3] = { -200, 0, 300 };
    f32 g[3] = { 200, 0, 0 }, h[3] = { 200, 0, 300 };
    u32 left = test_quad(w, a, b, c, e, 1);
    test_quad(w, g, b, c, h, 1);
    OskInput run = test_forward(1);
    OskPlayer cached = spawn(origin, w), fresh = spawn(origin, w);
    int hits = 0, same = 1;
    for (int i = 0; i < 300; i++) {
        osk_player_update(&cached, &run, 1.0f / 30, w);
        hits += cached.blk_valid;
        for (int k = 0; k < 2; k++) { /* one substep per call, cache cleared: always recomputed */
            fresh.blk_valid = 0;
            osk_player_update(&fresh, &run, 1.0f / 60, w);
        }
        same &= memcmp(cached.pos, fresh.pos, sizeof(cached.pos)) == 0 && cached.grounded == fresh.grounded;
    }
    CHECK(same);
    CHECK(hits > 200);
    CHECK(cached.pos[1] < 400 && cached.pos[1] > 300);

    /* stick jitter still reuses the answer for a few substeps, then re-checks */
    OskPlayer j = cached;
    for (int i = 0; i < 60; i++) {
        OskInput in = run;
        in.lx = (i & 1) ? 0.002f : -0.002f;
        osk_player_update(&j, &in, 1.0f / 30, w);
    }
    CHECK(fabsf(j.pos[0] - cached.pos[0]) < 1 && fabsf(j.pos[1] - cached.pos[1]) < 1);

    /* the world changes (a wall streams out): the cache is dropped and the player moves on */
    osk_collision_remove_instance(w, left);
    f32 before = cached.pos[1];
    test_run(&cached, &run, 30, 1.0f / 30, w);
    CHECK(cached.pos[1] > before + 100 || cached.pos[0] < -100);
}

static void test_sneak(void) {
    OskCollisionWorld *w = flat();
    test_floor(w, -200, 150, 200, 350, 100); /* low ceiling: under standing height */
    OskPlayer p = spawn(origin, w);
    OskInput in = test_forward(1);
    in.pressed = 0x0040;
    osk_player_update(&p, &in, 1.0f / 60, w);
    CHECK(p.sneaking);
    in.pressed = 0;
    for (int i = 0; i < 300 && p.pos[1] < 250; i++) osk_player_update(&p, &in, 1.0f / 60, w);
    CHECK(p.pos[1] >= 250);
    OskInput stand = test_forward(0);
    stand.pressed = 0x0040;
    osk_player_update(&p, &stand, 1.0f / 60, w);
    CHECK(p.sneaking); /* no headroom */
}

static void record(OskPlayer *p, const OskCollisionWorld *w) {
    osk_player_init(p, &s, origin, 0);
    for (int i = 0; i < 900; i++) {
        OskInput in = test_forward(0);
        in.lx = sinf((f32)i * 0.031f);
        in.ly = -cosf((f32)i * 0.017f);
        in.buttons = (i / 90) & 1 ? 0x0100 : 0;
        in.pressed = i % 77 == 0 ? 0x1000 : 0;
        p->view_yaw = (f32)i * 0.01f;
        osk_player_update(p, &in, (i % 3) ? 1.0f / 30 : 1.0f / 47, w);
    }
}

static void test_determinism(void) {
    OskCollisionWorld *w = flat();
    for (int i = 0; i < 40; i++) {
        f32 x = (f32)((i * 263) % 900) - 450, y = (f32)((i * 617) % 900) - 450;
        test_wall_y(w, y, x, x + 80, 0, (f32)(10 + (i * 11) % 90));
    }
    OskPlayer a, b;
    record(&a, w);
    record(&b, w);
    CHECK(memcmp(a.pos, b.pos, sizeof(a.pos)) == 0);
    CHECK(memcmp(a.vel, b.vel, sizeof(a.vel)) == 0);
    CHECK(a.pos[0] == a.pos[0] && a.pos[2] > -1);

    /* 30 Hz and 60 Hz frame pacing reach the same simulation state */
    OskPlayer c, d;
    osk_player_init(&c, &s, origin, 0);
    osk_player_init(&d, &s, origin, 0);
    OskInput in = test_forward(1);
    test_run(&c, &in, 120, 1.0f / 30, w);
    test_run(&d, &in, 240, 1.0f / 60, w);
    CHECK(memcmp(c.pos, d.pos, sizeof(c.pos)) == 0);
}

static void test_settings(void) {
    OskGameSettings g;
    osk_game_settings_defaults(&g);
    CHECK(osk_game_settings_set_gmst(&g, "fJumpHeightMin", 152) == 1);
    CHECK(g.jump_height == 152);
    CHECK(osk_game_settings_set_gmst(&g, "fUnrelated", 1) == 0);
    CHECK(osk_game_settings_set_gmst(&g, "fJumpHeightMin", 0) == 0 && g.jump_height == 152);
    u32 names = 0;
    for (const char *n; (n = osk_game_settings_gmst_name(names)); names++) {
        OskGameSettings t;
        osk_game_settings_defaults(&t);
        CHECK(osk_game_settings_set_gmst(&t, n, 3.f) == 1 && memcmp(&t, &g, sizeof t) != 0);
    }
    CHECK(names == 11);
    /* breath: base + 50 x mult seconds */
    osk_game_settings_defaults(&g);
    CHECK_NEAR(g.breath_max, 20.f, 1e-4);
    osk_game_settings_set_gmst(&g, "fActorSwimBreathBase", 4.f);
    CHECK_NEAR(g.breath_max, 14.f, 1e-4);
    osk_game_settings_set_gmst(&g, "fActorSwimBreathMult", .5f);
    CHECK_NEAR(g.breath_max, 29.f, 1e-4);
    osk_game_settings_set_gmst(&g, "fActorSwimBreathDamage", .3f);
    CHECK_NEAR(g.swim_breath_damage, .3f, 1e-6);
    const f32 sped[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    osk_game_settings_set_movt(&g, OSK_MOVE_SNEAK, sped);
    CHECK(g.move[OSK_MOVE_SNEAK].forward_run == 6 && g.move[OSK_MOVE_SNEAK].back_walk == 7);
}

/* Issue #4: NPC capsules: the player stops at one and slides round it; one that overlaps him pushes him aside, never
 * through a wall. */
static void test_blockers(void) {
    OskCollisionWorld *w = flat();
    OskBlocker b = { { 0, 300, 0.5f }, 24, 128 };
    OskPlayer p = spawn(origin, w);
    osk_player_set_blockers(&p, &b, 1);
    OskInput in = test_forward(1);
    test_run(&p, &in, 120, 1.0f / 60, w);
    CHECK_NEAR(p.pos[1], 300 - 24 - 24, 1.5);  /* stopped at it */
    CHECK(fabsf(p.pos[0]) < 1);
    /* off centre: slides round it and goes on */
    OskPlayer q = spawn((const f32[3]){ 10, 0, 0.5f }, w);
    osk_player_set_blockers(&q, &b, 1);
    test_run(&q, &in, 180, 1.0f / 30, w);
    CHECK(q.pos[1] > 400);
    /* overlapping (it walked into him): pushed out */
    OskBlocker o = { { 10, 0, 0.5f }, 24, 128 };
    OskPlayer r = spawn(origin, w);
    osk_player_set_blockers(&r, &o, 1);
    test_run(&r, NULL, 60, 1.0f / 60, w);
    CHECK(sqrtf((r.pos[0] - 10) * (r.pos[0] - 10) + r.pos[1] * r.pos[1]) >= 47.5f);
    /* pushed towards a wall: stops at the wall */
    test_wall_y(w, 300, -3000, 3000, 0, 400);
    OskPlayer t = spawn((const f32[3]){ 1000, 300 - 25, 0.5f }, w);
    OskBlocker c = { { 1000, 300 - 40, 0.5f }, 24, 128 };
    osk_player_set_blockers(&t, &c, 1);
    test_run(&t, NULL, 120, 1.0f / 60, w);
    CHECK(t.pos[1] <= 300 - 23.9f);
    /* nobody there: nothing changes (other tests run without) */
    osk_player_set_blockers(&t, NULL, 0);
    CHECK(t.blocker_count == 0);
}

static void test_parity_movement_survival(void) {
    OskCollisionWorld *w = flat();
    /* 1. Turning in place updates player->heading even when stick mag == 0 */
    OskPlayer p = spawn(origin, w);
    p.view_yaw = 1.23f;
    osk_player_update(&p, NULL, 1.0f / 60, w);
    CHECK_NEAR(p.heading, 1.23f, 1e-5);

    /* 2. Overencumbrance forces walk speed, disables sprint, and blocks fast travel */
    OskPlayer enc = spawn(origin, w);
    enc.overencumbered = 1;
    CHECK(!osk_player_can_fast_travel(&enc));
    OskInput sp = test_forward(1);
    sp.buttons = s.btn_sprint;
    test_run(&enc, &sp, 60, 1.0f / 60, w);
    f32 y0 = enc.pos[1];
    test_run(&enc, &sp, 60, 1.0f / 60, w);
    CHECK(!enc.sprinting);
    CHECK_NEAR(enc.pos[1] - y0, 80.1f, 3.0); /* forced walk speed */

    /* 3. Jumping while sneaking keeps sneaking (does NOT force un-sneak) */
    OskPlayer sn = spawn(origin, w);
    sn.sneaking = 1;
    OskInput jmp = test_forward(0);
    jmp.pressed = s.btn_jump;
    osk_player_update(&sn, &jmp, 1.0f / 60, w);
    CHECK(sn.jumped && sn.sneaking);

    /* 4. Blocking / heavy armor slow movement; Block Runner & Conditioning remove penalties */
    OskPlayer blk = spawn(origin, w);
    blk.blocking = 1;
    OskInput run = test_forward(1);
    test_run(&blk, &run, 60, 1.0f / 60, w);
    f32 by0 = blk.pos[1];
    test_run(&blk, &run, 60, 1.0f / 60, w);
    CHECK(blk.pos[1] - by0 < 230.f); /* slowed while blocking */
    blk.perk_block_runner = 1;
    test_run(&blk, &run, 60, 1.0f / 60, w);
    by0 = blk.pos[1];
    test_run(&blk, &run, 60, 1.0f / 60, w);
    CHECK_NEAR(blk.pos[1] - by0, 370.f, 5.0); /* Block Runner restores full speed */

    /* 5. Swimming speed distinct from land run, diving, underwater breath & drowning, Waterbreathing bypass */
    static f32 bed[33 * 33];
    for (int i = 0; i < 33 * 33; i++) bed[i] = -1000;
    OskCollisionWorld *sea = test_world();
    osk_collision_add_terrain_heights(sea, 0, 0, bed, NULL);
    osk_collision_set_water(sea, 0, 0, 0);
    const f32 start[3] = { 1000, 1000, -100 };
    OskPlayer sw;
    osk_player_init(&sw, &s, start, 0);
    test_run(&sw, &run, 60, 1.0f / 60, sea);
    f32 sy0 = sw.pos[1];
    test_run(&sw, &run, 60, 1.0f / 60, sea);
    CHECK(sw.swimming);
    CHECK_NEAR(sw.pos[1] - sy0, 370.f, 6.0); /* NPC_Swimming_MT: as fast as he runs */
    /* dive down with negative pitch */
    sw.view_pitch = -0.8f;
    test_run(&sw, &run, 90, 1.0f / 60, sea);
    CHECK(sw.underwater && sw.breath < s.breath_max);
    /* exhaust breath -> drowning damage */
    f32 dmg = 0.f;
    for (int i = 0; i < 1500; i++) {
        osk_player_update(&sw, NULL, 1.0f / 60, sea);
        dmg += sw.drown_damage;
    }
    CHECK(sw.breath == 0.f && dmg > 10.f);
    /* Waterbreathing recovers breath & stops drowning */
    sw.waterbreathing = 1;
    osk_player_update(&sw, NULL, 0.5f, sea);
    CHECK(sw.drown_damage == 0.f && sw.breath > 0.f);
}

static void test_landing_vz_jump_delay_and_unsupported(void) {
    /* 1. Landing captures last_land_vz before vel[2] is zeroed, and resets on the next update */
    OskCollisionWorld *w = flat();
    const f32 high[3] = { 0, 0, 350.f };
    OskPlayer p;
    osk_player_init(&p, &s, high, 0);
    f32 impact_vz = 0.f;
    for (int i = 0; i < 300; i++) {
        osk_player_update(&p, NULL, 1.0f / 60, w);
        if (p.landed) {
            impact_vz = p.last_land_vz;
            CHECK(p.vel[2] == 0.f);
            break;
        }
    }
    CHECK(impact_vz < -500.f); /* hard landing threshold exceeded */
    osk_player_update(&p, NULL, 1.0f / 60, w);
    CHECK(!p.landed && p.last_land_vz == 0.f);

    /* 2. fJumpAnimDelay (0.75s): immediate jump after spawn works, immediate re-jump on landing is delayed */
    OskPlayer jp = spawn(origin, w);
    CHECK(jp.jump_cd == 0.f);
    OskInput j_in = test_forward(0);
    j_in.pressed = s.btn_jump;
    osk_player_update(&jp, &j_in, 1.0f / 60, w);
    CHECK(jp.jumped);
    j_in.pressed = 0;
    f32 jump_land_vz = 0.f;
    for (int i = 0; i < 120; i++) {
        osk_player_update(&jp, &j_in, 1.0f / 60, w);
        if (jp.landed) { jump_land_vz = jp.last_land_vz; break; }
    }
    CHECK(jump_land_vz < -150.f && jp.jump_cd > 0.5f);
    /* Re-jump immediately after landing is blocked by fJumpAnimDelay */
    j_in.pressed = s.btn_jump;
    osk_player_update(&jp, &j_in, 1.0f / 60, w);
    CHECK(!jp.jumped && jp.grounded);
    /* After waiting >= 0.75s grounded, jump_cd expires and re-jump succeeds */
    j_in.pressed = 0;
    test_run(&jp, &j_in, 50, 1.0f / 60, w);
    CHECK(jp.jump_cd == 0.f);
    j_in.pressed = s.btn_jump;
    osk_player_update(&jp, &j_in, 1.0f / 60, w);
    CHECK(jp.jumped);

    /* 3. Off a high edge he falls as after a jump, with 1.35 times gravity (issue #223: 4 times, he plummeted); measured in the
     * original from Valtheim's bridge: 927 u/s2 from the first moment, and the speed he ran at kept. */
    OskCollisionWorld *cliff = test_world();
    test_floor(cliff, -500, -500, 500, 100, 5000); /* high ledge ending at y = 100 */
    test_floor(cliff, -500, -500, 500, 4000, 0);
    OskPlayer step_off = spawn((const f32[3]){ 0, 80, 5000.5f }, cliff);
    OskInput fwd = test_forward(1);
    f32 z0 = 0.f, y0 = 0.f, vz0 = 0.f;
    int air = 0;
    for (int i = 0; i < 400 && air < 121; i++) {
        osk_player_update(&step_off, &fwd, 1.0f / 60, cliff);
        if (step_off.grounded) continue;
        if (!air++) z0 = step_off.pos[2], y0 = step_off.pos[1], vz0 = step_off.vel[2];
        const f32 t = (f32)(air - 1) / 60.f, z = z0 + vz0 * t - 0.5f * 1.35f * 686.7f * t * t;
        if (fabsf(step_off.pos[2] - z) > 6.f + 0.01f * (z0 - z)) { printf("falls: %d frames, %.1f, should be %.1f\n", air, (double)step_off.pos[2], (double)z); CHECK(0); break; }
    }
    CHECK(air == 121 && step_off.vel[2] < -1800.f && step_off.pos[1] - y0 > 2.f * 300.f);
    /* no top speed that shows: 3.5 s make 3,240 u/s and more */
    OskPlayer deep = spawn((const f32[3]){ 0, 80, 5000.5f }, cliff);
    deep.pos[1] = 2000.f, deep.pos[2] = 12000.f, deep.grounded = 0;
    test_run(&deep, NULL, 210, 1.0f / 60, cliff);
    CHECK(deep.vel[2] < -3200.f);
    /* 4. With ground just below, a step down, he is held down to it */
    OskCollisionWorld *curb = test_world();
    test_floor(curb, -500, -500, 500, 100, 60);
    test_floor(curb, -500, -500, 500, 4000, 0);
    OskPlayer down = spawn((const f32[3]){ 0, 80, 60.5f }, curb);
    int off = 0;
    for (int i = 0; i < 120; i++) {
        osk_player_update(&down, &fwd, 1.0f / 60, curb);
        off += !down.grounded;
    }
    CHECK(down.grounded && off <= 16); /* sqrt(2 * 60 / 2747) = 0.21 s */
    /* 5. In the air he goes where the stick points, as fast as he runs, within 0.2 s, and hangs still when it is let go */
    OskPlayer st = spawn(origin, flat());
    OskInput up = {0};
    up.pressed = s.btn_jump;
    osk_player_update(&st, &up, 1.0f / 60, flat());
    CHECK(st.jumped);
    for (int i = 0; i < 12; i++) osk_player_update(&st, &fwd, 1.0f / 60, flat());
    CHECK(!st.grounded && st.vel[1] > 330.f);
    up.pressed = 0;
    for (int i = 0; i < 12; i++) osk_player_update(&st, &up, 1.0f / 60, flat());
    CHECK(!st.grounded && fabsf(st.vel[1]) < 8.f);
}

/* Skyrim LE drowning: 20 s of breath, then fActorSwimBreathDamage 0.08 x maximum health per second */
static void test_drowning_formula(void) {
    static f32 bed[33 * 33];
    for (int i = 0; i < 33 * 33; i++) bed[i] = -1000;
    OskCollisionWorld *sea = test_world();
    osk_collision_add_terrain_heights(sea, 0, 0, bed, NULL);
    osk_collision_set_water(sea, 0, 0, 0);
    const f32 deep[3] = { 1000, 1000, -400 };
    OskPlayer p;
    osk_player_init(&p, &s, deep, 0);
    p.health_max = 250.f;
    f32 dmg = 0.f;
    int t_first = -1;
    for (int i = 0; i < 60 * 25; i++) {
        osk_player_update(&p, NULL, 1.0f / 60, sea);
        if (p.drown_damage > 0.f && t_first < 0) t_first = i;
        if (t_first >= 0) dmg += p.drown_damage;
    }
    CHECK(p.underwater);
    CHECK(t_first >= 60 * 19 && t_first <= 60 * 21); /* 10 + 50 x 0.2 s */
    const f32 secs = (f32)(60 * 25 - t_first) / 60.f;
    CHECK_NEAR(dmg / secs, 0.08f * 250.f, 1.0); /* 20 HP/s for a 250 HP character */
    /* without a maximum the flat OskGameSettings.drown_dps fallback stays */
    OskPlayer q;
    osk_player_init(&q, &s, deep, 0);
    q.breath = 0.f;
    osk_player_update(&q, NULL, 1.0f / 30, sea);
    osk_player_update(&q, NULL, 1.0f / 30, sea);
    CHECK_NEAR(q.drown_damage, s.drown_dps / 30.f, 0.5);
}

/* Worn armour: 1 - effect x (weight between min and max), the effect by whether a weapon is out */
static f32 armor_speed(const OskGameSettings *g, f32 weight, int drawn) {
    static OskCollisionWorld *w;
    if (!w) w = flat();
    OskPlayer p;
    osk_player_init(&p, g, origin, 0);
    p.equip_weight = weight, p.weapon_drawn = (u8)drawn;
    const OskInput in = test_forward(1);
    test_run(&p, &in, 60, 1.0f / 60, w);
    const f32 y = p.pos[1];
    test_run(&p, &in, 60, 1.0f / 60, w);
    return (p.pos[1] - y) / 370.f;
}
static void test_encumbrance(void) {
    CHECK_NEAR(armor_speed(&s, 0.f, 1), 1.0, 0.005);
    CHECK_NEAR(armor_speed(&s, 57.5f, 0), 0.925, 0.005);
    CHECK_NEAR(armor_speed(&s, 57.5f, 1), 0.85, 0.005);
    CHECK_NEAR(armor_speed(&s, 115.f, 1), 0.70, 0.005);
    CHECK_NEAR(armor_speed(&s, 400.f, 0), 0.85, 0.005);
    OskGameSettings g = s;
    osk_game_settings_set_gmst(&g, "fMoveEncumEffect", .6f), osk_game_settings_set_gmst(&g, "fMoveEncumEffectNoWeapon", .4f);
    osk_game_settings_set_gmst(&g, "fMoveWeightMin", 20.f), osk_game_settings_set_gmst(&g, "fMoveWeightMax", 60.f);
    CHECK_NEAR(armor_speed(&g, 20.f, 1), 1.0, 0.005);
    CHECK_NEAR(armor_speed(&g, 40.f, 1), 0.70, 0.005);
    CHECK_NEAR(armor_speed(&g, 40.f, 0), 0.80, 0.005);
    CHECK_NEAR(armor_speed(&g, 60.f, 1), 0.40, 0.005);
    osk_game_settings_set_gmst(&g, "fMoveEncumEffect", 0.f);
    CHECK_NEAR(armor_speed(&g, 60.f, 1), 1.0, 0.005);
}

/* A plain face, rising to the north, of `deg` degrees; he is put down on its middle. */
static OskPlayer on_face(OskCollisionWorld **w, f32 deg) {
    const f32 t = tanf(deg * 3.14159265f / 180.f);
    f32 a[3] = { -3000, -1000, -1000 * t }, b[3] = { 3000, -1000, -1000 * t }, c[3] = { 3000, 1000, 1000 * t }, d[3] = { -3000, 1000, 1000 * t };
    *w = test_world();
    test_quad(*w, a, b, c, d, 1);
    const f32 at[3] = { 0, 0, 24.f / cosf(deg * 3.14159265f / 180.f) - 20.f };
    return spawn(at, *w);
}

/* Measured in the original on faces of the Throat of the World (speeds as shares of the run on the level) */
static void test_steep_ground(void) {
    OskCollisionWorld *w;
    OskInput fwd = test_forward(1), none = test_forward(0);
    const f32 run = s.move[OSK_MOVE_DEFAULT].forward_run, step = 1.f / 60;
    for (int way = 0; way < 2; way++) /* as fast along the slope as on the level, up and down: 44 degrees */
        for (int k = 0; k < 2; k++) {
            OskPlayer p = on_face(&w, k ? 30.f : 44.f);
            p.view_yaw = way ? 3.14159265f : 0.f;
            test_run(&p, &fwd, 20, step, w);
            const f32 y = p.pos[1], z = p.pos[2];
            test_run(&p, &fwd, 30, step, w);
            CHECK_NEAR(hypotf(p.pos[1] - y, p.pos[2] - z), 0.5f * run, 0.02f * run);
            CHECK(p.grounded && !p.steep);
        }
    for (int k = 0; k < 4; k++) { /* too steep to walk up: he stands there all the same */
        const f32 deg = (const f32[4]){ 50.f, 59.f, 66.f, 71.f }[k], c = cosf(deg * 3.14159265f / 180.f), sn = sinf(deg * 3.14159265f / 180.f);
        OskPlayer p = on_face(&w, deg);
        CHECK(p.grounded && p.steep);
        f32 y = p.pos[1], z = p.pos[2];
        test_run(&p, &none, 60, step, w); /* and sinks down it slowly: 6 units a second level and 7 down at 50 degrees */
        CHECK(p.grounded);
        CHECK_NEAR(y - p.pos[1], s.gravity / 60.f * sn * c, 0.6);
        CHECK_NEAR(z - p.pos[2], s.gravity / 60.f * sn * sn, 0.8);
        y = p.pos[1], z = p.pos[2];
        int jumped = 0, air = 0;
        for (int i = 0; i < 90; i++) { /* up it he gets not at all, neither running nor jumping, and keeps still */
            fwd.pressed = fwd.buttons = i % 30 == 10 ? s.btn_jump : 0u;
            osk_player_update(&p, &fwd, step, w);
            jumped += p.jumped, air += !p.grounded;
        }
        fwd.pressed = fwd.buttons = 0;
        CHECK(!jumped && !air);
        CHECK_NEAR(p.pos[1], y, 0.5);
        CHECK_NEAR(p.pos[2], z, 0.5);
        p.view_yaw = 1.5707963f; /* along it he runs as on the level */
        test_run(&p, &fwd, 20, step, w);
        const f32 x = p.pos[0];
        test_run(&p, &fwd, 30, step, w);
        CHECK_NEAR(p.pos[0] - x, 0.5f * run, 0.02f * run);
        p.view_yaw = 3.14159265f; /* and down it, without a hop */
        test_run(&p, &none, 1, step, w);
        y = p.pos[1];
        for (int i = 0; i < 30; i++) osk_player_update(&p, &fwd, step, w), air += !p.grounded;
        CHECK(!air && y - p.pos[1] > 0.3f * run * c);
    }
    /* his feet are drawn on the slope, not at the height of the capsule's round end above it: no gap of 10 and 14 units */
    for (int k = 0; k < 3; k++) {
        const f32 deg = (const f32[3]){ 30.f, 44.f, 50.f }[k], t = tanf(deg * 3.14159265f / 180.f);
        OskPlayer p = on_face(&w, deg);
        f32 at[3], was = 0, jump = 0;
        fwd.pressed = fwd.buttons = 0;
        for (int i = 0; i < 90; i++) {
            osk_player_update(&p, i < 30 || deg > 47.f ? &none : &fwd, step, w);
            osk_player_render_pos(&p, at);
            if (i > 30) jump = fmaxf(jump, fabsf(at[2] - was)); /* without a leap on the way either */
            was = at[2];
            if (i > 28) CHECK(at[2] - at[1] * t > -0.5f && at[2] - at[1] * t < 6.f);
        }
        CHECK(jump < run * step * sinf(deg * 3.14159265f / 180.f) + 1.5f);
    }
    /* the stick let go: he stands, the next step */
    OskPlayer p = spawn(origin, w = flat());
    test_run(&p, &fwd, 40, step, w);
    const f32 y = p.pos[1];
    test_run(&p, &none, 10, step, w);
    CHECK_NEAR(p.pos[1], y, 0.5);
    /* against a wall that leans, with the floor going on below it, he does not climb */
    for (int deg = 65; deg < 86; deg += 5) {
        const f32 t = tanf((f32)deg * 3.14159265f / 180.f);
        f32 a[3] = { -500, 200, 0 }, b[3] = { 500, 200, 0 }, c[3] = { 500, 700, 500 * t }, d[3] = { -500, 700, 500 * t };
        test_quad(w = flat(), a, b, c, d, 1);
        p = spawn(origin, w);
        test_run(&p, &fwd, 120, step, w);
        CHECK(p.pos[2] < 2.f);
    }
}

/* Rubble with a level top and a sloping rim (62 degrees here): as high as a step goes he runs up it, higher it stops him (Bleak Falls Barrow: 31 units and 38). */
static void test_sloping_rim(void) {
    for (int k = 0; k < 2; k++) {
        const f32 h = k ? 38.f : 30.5f, r = h / 1.88f;
        OskCollisionWorld *w = flat();
        f32 a[3] = { -500, 200, 0 }, b[3] = { 500, 200, 0 }, c[3] = { 500, 200 + r, h }, d[3] = { -500, 200 + r, h }, e[3] = { 500, 900, h }, g[3] = { -500, 900, h }, at[3] = { 0, 0, 0 };
        test_quad(w, a, b, c, d, 1);
        test_quad(w, d, c, e, g, 1);
        OskPlayer p = spawn(at, w);
        OskInput in = test_forward(1);
        test_run(&p, &in, 90, 1.f / 60, w);
        if (k) CHECK(p.pos[1] < 200.f && p.pos[2] < 2.f);
        else CHECK(p.pos[1] > 400.f && p.pos[2] > h - 1.f);
    }
}

/* Beside a wall on uneven ground that falls away he runs on: the many triangles under him use up none of the turns the slide has. */
static void test_downhill_beside_a_wall(void) {
    static f32 h[33 * 33];
    u32 r = 5;
    int stuck = 0;
    for (int go = 0; go < 24; go++) {
        for (int i = 0; i < 33 * 33; i++) r = r * 1664525u + 1013904223u, h[i] = -12.f * (f32)(i / 33) + 8.f * (f32)((r >> 16) % 5u); /* (heights are in eights) */
        OskCollisionWorld *w = test_world();
        osk_collision_set_exterior(w, 1);
        CHECK(osk_collision_add_terrain_heights(w, 0, 0, h, NULL) == OSK_OK);
        for (int k = 0; k < 12; k++) { /* a rock's side, of faces that lean and turn a little */
            const f32 y = 300.f + 250.f * (f32)k, x0 = 2000.f + 20.f * (f32)(k & 1), x1 = 2000.f + 20.f * (f32)(~k & 1);
            f32 a[3] = { x0, y, -900 }, b[3] = { x1, y + 250.f, -900 }, c[3] = { x1 + 60.f, y + 250.f, 400 }, d[3] = { x0 + 60.f, y, 400 };
            test_quad(w, a, b, c, d, 1);
        }
        f32 at[3] = { 1960.f, 420.f + 20.f * (f32)go, 0 };
        osk_collision_terrain_height(w, at[0], at[1], &at[2], NULL);
        at[2] += 5.f;
        OskPlayer p = spawn(at, w);
        OskInput in = test_forward(1);
        p.view_yaw = 0.15f + 0.02f * (f32)go; /* down along it and a little into it */
        for (int i = 0; i < 240; i++) {
            const f32 y = p.pos[1];
            osk_player_update(&p, &in, 1.f / 60, w);
            stuck += i > 20 && p.pos[1] - y < 1.f;
        }
    }
    CHECK(stuck == 0);
    if (stuck) printf("stuck %d steps\n", stuck);
}

/* Stepping off a kerb (no jump, a drop well under two step heights) must not start fJumpAnimDelay */
static void test_kerb_no_jump_delay(void) {
    OskCollisionWorld *w = test_world();
    test_floor(w, -500, -500, 500, 100, 48); /* 48 u ledge (over a 32 u step, under two) ending at y = 100 */
    test_floor(w, -500, -500, 500, 1000, 0);
    OskPlayer p = spawn((const f32[3]){ 0, 80, 48.5f }, w);
    OskInput fwd = test_forward(1);
    int landed = 0;
    for (int i = 0; i < 120 && !landed; i++) {
        osk_player_update(&p, &fwd, 1.0f / 60, w);
        landed = p.landed;
    }
    CHECK(landed); /* it fell (more than the step-down snap) */
    CHECK(p.jump_cd == 0.f);
    CHECK(p.pos[1] > 100.f && p.pos[2] < 5.f); /* walked off and is down */
    OskInput j = test_forward(0);
    j.pressed = s.btn_jump;
    osk_player_update(&p, &j, 1.0f / 60, w);
    CHECK(p.jumped); /* can jump straight away */
}

static int hole_everywhere(void *user, f32 x, f32 y) {
    (void)user; (void)x; (void)y;
    return 1;
}

/* landhide.osk quadrants / cave mouths: the heightfield safety net must not lift the player out of them */
static void test_terrain_hole_no_snap(void) {
    static f32 hill[33 * 33];
    for (int i = 0; i < 33 * 33; i++) hill[i] = 0.f;
    OskCollisionWorld *w = test_world();
    osk_collision_add_terrain_heights(w, 0, 0, hill, NULL);
    osk_collision_set_exterior(w, 1);
    test_floor(w, 0, 0, 4096, 4096, -300); /* the cave floor below the land */
    const f32 in_cave[3] = { 2000, 2000, -299.5f };
    OskPlayer p;
    osk_player_init(&p, &s, in_cave, 0);
    osk_collision_set_hole_fn(w, hole_everywhere, NULL);
    CHECK(osk_collision_terrain_hole(w, 2000, 2000));
    test_run(&p, NULL, 30, 1.0f / 60, w);
    CHECK(p.pos[2] < -250.f); /* stays on the cave floor */
    osk_collision_set_hole_fn(w, NULL, NULL);
    CHECK(!osk_collision_terrain_hole(w, 2000, 2000));
    test_run(&p, NULL, 2, 1.0f / 60, w);
    CHECK(p.pos[2] > -5.f); /* no hole: the safety net lifts it onto the heightfield, as before */
}

int main(void) {
    osk_game_settings_defaults(&s);
    test_drowning_formula();
    test_dash();
    test_encumbrance();
    test_kerb_no_jump_delay();
    test_terrain_hole_no_snap();
    test_speeds();
    test_jump();
    test_blockers();
    test_steps();
    test_slopes();
    test_steep_ground();
    test_downhill_beside_a_wall();
    test_sloping_rim();
    test_walls_and_tunnelling();
    test_terrain_walk_and_water();
    test_wedge();
    test_held();
    test_trapped();
    test_blocked_cache();
    test_sneak();
    test_determinism();
    test_settings();
    test_parity_movement_survival();
    test_landing_vz_jump_delay_and_unsupported();
    TEST_REPORT();
}
