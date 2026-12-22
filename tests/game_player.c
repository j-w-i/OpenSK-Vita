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
    const f32 deg[4] = { 20, 45, 60, 75 };
    for (int i = 0; i < 4; i++) {
        OskCollisionWorld *w = flat();
        f32 t = tanf(deg[i] * 3.14159265f / 180.0f);
        f32 a[3] = { -500, 200, 0 }, b[3] = { 500, 200, 0 }, c[3] = { 500, 700, 500 * t }, d[3] = { -500, 700, 500 * t };
        test_quad(w, a, b, c, d, 1);
        OskPlayer p = spawn(origin, w);
        OskInput in = test_forward(1);
        test_run(&p, &in, 90, 1.0f / 60, w); /* 1.5 s */
        if (deg[i] < 50) {
            CHECK(p.pos[1] > 420);
            CHECK(p.pos[2] > (p.pos[1] - 200) * t - 1);
            CHECK(p.grounded);
        } else {
            CHECK(p.pos[2] < 30);
            CHECK(p.pos[1] < 240);
        }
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
    CHECK(p.pos[1] > 250);

    /* landing on a 70 degree face slides down it to the floor */
    OskCollisionWorld *steep = flat();
    f32 e[3] = { -500, 0, 0 }, f[3] = { 500, 0, 0 }, g[3] = { 500, 200, 549.5f }, h[3] = { -500, 200, 549.5f };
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
    CHECK(sw.swimming && (sw.pos[1] - sy0) < 200.f); /* swim speed ~160 u/s, NOT land 370 u/s */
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

    /* 3. Unsupported-ground cast (fUnsupportCastLength = 70 u, fUnsupportedGravMult = 4.0):
     * walking off a cliff without jumping pulls down crisply (faster than 1.35x jump fall). */
    OskCollisionWorld *cliff = test_world();
    test_floor(cliff, -500, -500, 500, 100, 300); /* high ledge ending at y = 100 */
    test_floor(cliff, -500, -500, 500, 1000, 0);  /* lower ground 300 u below */
    OskPlayer step_off = spawn((const f32[3]){ 0, 80, 300.5f }, cliff);
    OskInput fwd = test_forward(1);
    int left_ledge = 0;
    f32 drop_after_10 = 0.f;
    int air_frames = 0;
    for (int i = 0; i < 60; i++) {
        osk_player_update(&step_off, &fwd, 1.0f / 60, cliff);
        if (!step_off.grounded) {
            if (!left_ledge) left_ledge = 1;
            air_frames++;
            if (air_frames == 10) {
                drop_after_10 = 300.5f - step_off.pos[2];
                break;
            }
        }
    }
    /* At 10 substeps (t = 10/60 s): 1.35*g gives 0.5*927*(1/6)^2 = 12.9 u; 4.0*g gives 0.5*2746.8*(1/6)^2 = 38.2 u */
    CHECK(left_ledge && drop_after_10 > 25.f);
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
    p.armor_weight = weight, p.weapon_drawn = (u8)drawn;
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
    test_encumbrance();
    test_kerb_no_jump_delay();
    test_terrain_hole_no_snap();
    test_speeds();
    test_jump();
    test_blockers();
    test_steps();
    test_slopes();
    test_walls_and_tunnelling();
    test_terrain_walk_and_water();
    test_wedge();
    test_blocked_cache();
    test_sneak();
    test_determinism();
    test_settings();
    test_parity_movement_survival();
    test_landing_vz_jump_delay_and_unsupported();
    TEST_REPORT();
}
