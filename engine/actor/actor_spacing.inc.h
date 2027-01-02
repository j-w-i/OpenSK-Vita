/* Part of actor.c. What somebody in a fight does between blows, as TESV.exe's behaviour trees "CloseMovement" (0x7f83e0) and
 * "RangedMovement" (0x81d020) have it: a quarter of a second after the last move it thinks of the next one. Within its range it goes
 * round its target, or else falls back, or else gives ground when it stands too near; an archer steps aside. How often is its
 * combat style's (CSCR, CSLR) and the exe's settings, Skyrim.esm changes none of these. It strikes and bashes meanwhile. */
#define FM_THINK 0.25f
#define FM_CIRCLE_CHANCE 0.75f    /* fCombatCircleChanceMax, Min 0 */
#define FM_CIRCLE_MIN 30.f        /* fCombatCircleAngleMin, Max: degrees round its target */
#define FM_CIRCLE_MAX 90.f
#define FM_CIRCLE_PLAYER 0.75f    /* fCombatCircleAnglePlayerMult */
#define FM_BACK_CHANCE 0.5f       /* fCombatFallbackChanceMax, Min 0 */
#define FM_BACK_MIN 96.f          /* fCombatFallbackDistanceMin, Max: beyond its range */
#define FM_BACK_MAX 256.f
#define FM_WAIT_MIN 0.75f         /* fCombatFallbackWaitTimeMin, Max */
#define FM_WAIT_MAX 1.5f
#define FM_NEAR 0.75f             /* fCombatBackoffMinDistanceMult */
#define FM_NEAR_CHANCE 0.25f      /* fCombatBackoffChance */
#define FM_FLANK_THERE 0.6f       /* of that way left it begins to come about (measured: a wolf is 470 to 600 units off at most, its style says 768; a sabre cat 300 to 360 of 614) */
#define FM_FLANK_TURN 2.5f        /* rad/s it turns with on the run */
#define FM_STALK 1.1f             /* so many times its style's time it stays at its target, and ends its blow (measured: a wolf 6 to 8 s, its style says 4; a sabre cat 3 to 4.5 of 2) */
#define FM_STRAFE_CHANCE 0.75f    /* fCombatStrafeChanceMax, Min 0 */
#define FM_STRAFE_MIN 96.f        /* fCombatStrafeDistanceMin, Max */
#define FM_STRAFE_MAX 256.f
enum { FM_NONE, FM_CIRCLE, FM_BACK, FM_WAIT, FM_NEAR_BACK, FM_STRAFE, FM_FLANK };

static int fm_over(Actor *a) {
    a->fm = FM_NONE, a->fm_think = FM_THINK, a->tactic = OSK_TACTIC_CLOSE;
    return 0;
}
/* Its next move, if it makes one: thought of every quarter of a second, in the middle of a blow too, when it begins once that is over
 * (the two trees run beside each other). */
static int fm_thinks(Actor *a, f32 d, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const f32 *T = a->combat_target, reach = a->combat_reach;
    if (cs->flank && !SHOOTS(a->arm_kind)) { /* "FlankingMovement" (0x800f30): at its target for a while, then past it and at it again from there */
        if ((a->fm_stalk += dt) < FM_STALK * cs->stalk_time) return 0;
        a->fm_stalk = 0.f, a->fm = FM_FLANK, a->fm_back = 0, a->fm_t = 5.f;
        a->fm_way = atan2f(a->pos[0] - T[0], a->pos[1] - T[1]) + (1.f + 2.f * rng_f(&a->rng)) * (rng_f(&a->rng) < 0.5f ? -1.f : 1.f);
        return 1;
    }
    if ((a->fm_think -= dt) > 0.f) return 0;
    a->fm_think = FM_THINK;
    if (SHOOTS(a->arm_kind) && !a->by_hand) {
        if (rng_f(&a->rng) >= FM_STRAFE_CHANCE * cs->long_range_strafe_mult) return 0;
        a->fm = FM_STRAFE, a->fm_left = ft_lerp(rng_f(&a->rng), FM_STRAFE_MIN, FM_STRAFE_MAX);
        a->fm_way = atan2f(T[0] - a->pos[0], T[1] - a->pos[1]) + 1.5707963f;
    } else if (rng_f(&a->rng) < FM_CIRCLE_CHANCE * cs->strafe) { /* 0x836cf0 */
        a->fm = FM_CIRCLE;
        a->fm_left = ft_lerp(rng_f(&a->rng), FM_CIRCLE_MIN, ft_lerp(cs->strafe, FM_CIRCLE_MIN, FM_CIRCLE_MAX)) / 57.29578f * (a->foe.others ? FM_CIRCLE_PLAYER : 1.f) * d;
    } else if (a->foe.faces == 2 && rng_f(&a->rng) < FM_BACK_CHANCE * cs->fallback_mult) { /* 0x7f6370 */
        a->fm = FM_BACK, a->fm_left = reach + ft_lerp(cs->fallback_mult, FM_BACK_MIN, FM_BACK_MAX);
    } else if (d < FM_NEAR * reach && rng_f(&a->rng) < FM_NEAR_CHANCE) { /* 0x7f7380 */
        a->fm = FM_NEAR_BACK, a->fm_left = reach;
    } else return 0;
    a->strafe_dir = rng_f(&a->rng) < 0.5f ? -1.f : 1.f;
    a->fm_t = 3.f; /* (something holds it up: no longer than that) */
    return 1;
}
/* Who flanks runs past its target (round the body of it), and strikes nothing meanwhile; then it comes about in an arc. */
static int fm_flanks(const Actor *a) { return a->fm == FM_FLANK; }
static int fm_flank(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 x, f32 y, f32 d, f32 dt) {
    const f32 out = style_of(a)->flank_distance, near = fmaxf(body_clear(a, 1) + 22.f, 0.8f * a->combat_reach);
    f32 gx = a->combat_target[0] - a->pos[0], gy = a->combat_target[1] - a->pos[1];
    if (!a->fm_back) {
        const f32 wx = gx + sinf(a->fm_way) * out, wy = gy + cosf(a->fm_way) * out;
        if (wx * wx + wy * wy < FM_FLANK_THERE * FM_FLANK_THERE * out * out) a->fm_back = 1;
        else gx = wx, gy = wy;
    }
    if (a->fm_back && (d <= a->combat_reach || fabsf(wrap_pi(atan2f(gx, gy) - a->heading)) < 0.3f)) return 0; /* (the chase takes it from here) */
    const f32 l = fmaxf(sqrtf(gx * gx + gy * gy), 1.f);
    gx /= l, gy /= l;
    const f32 in = gx * x + gy * y;
    if (!a->fm_back && d < near && in < 0.f) gx -= in * x, gy -= in * y; /* (along it, not through it) */
    const f32 left = cs_face(a, a->pos[0] + gx, a->pos[1] + gy, d < 1.5f * a->combat_reach ? 6.f : FM_FLANK_TURN, dt);
    cs_walk_anim(a, S, 1.f, dt);
    a->tactic = OSK_TACTIC_FLANK;
    if (left > 1.2f && d < a->combat_reach) return 1;
    f32 ux = sinf(a->heading), uy = cosf(a->heading), v = (S->walk_speed + (S->run_speed - S->walk_speed) * a->run_w) * a->walk_w * a->scale;
    const f32 into = ux * x + uy * y;
    if (d < near && into < 0.f) { /* (it has not turned far enough yet: no nearer, whatever way it looks) */
        ux -= into * x, uy -= into * y;
        const f32 n = sqrtf(ux * ux + uy * uy);
        if (n < 0.2f) return 1;
        ux /= n, uy /= n, v *= n;
    }
    return cs_step(a, col, ux, uy, v, dt);
}
/* 1: it moved (or waits), this frame is dealt with. */
static int fight_moves(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 d, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const f32 *T = a->combat_target, reach = a->combat_reach;
    const int bow = SHOOTS(a->arm_kind) && !a->by_hand;
    /* (who looses arrows, or swings without a choice of attacks, moves while it cannot) */
    const int idle = G.pick_fn && !bow ? 1 : a->combat_cool > 0.35f;
    if (d <= 1.f || !idle || fabsf(T[2] - a->pos[2]) > CHASE_LEVEL || a->chase_wall) return fm_over(a);
    if (!a->fm) {
        a->tactic = OSK_TACTIC_CLOSE;
        if (d > reach || !fm_thinks(a, d, dt)) return 0;
    }
    if ((a->fm_t -= dt) <= 0.f) return fm_over(a);
    if (a->fm == FM_WAIT) {
        cs_face(a, T[0], T[1], 5.f, dt);
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f), a->run_w = approach(a->run_w, 0.f, dt * 4.f), a->speed = 0.f;
        return 1;
    }
    const f32 x = (a->pos[0] - T[0]) / d, y = (a->pos[1] - T[1]) / d, from[2] = {a->pos[0], a->pos[1]};
    f32 ux = x, uy = y;
    if (a->fm == FM_CIRCLE) { /* round the target at about its reach: the tangent, pulled in or out to keep the distance */
        const f32 keep = 0.95f * reach, pull = 3.f * (keep - d) / keep; /* (firm enough that it does not wind its way into the target) */
        ux = -y * a->strafe_dir + x * pull, uy = x * a->strafe_dir + y * pull;
        const f32 l = sqrtf(ux * ux + uy * uy);
        ux /= l, uy /= l;
        a->tactic = cs->flank ? OSK_TACTIC_FLANK : OSK_TACTIC_STRAFE;
    } else if (a->fm == FM_STRAFE) ux = sinf(a->fm_way) * a->strafe_dir, uy = cosf(a->fm_way) * a->strafe_dir, a->tactic = OSK_TACTIC_STRAFE;
    if (a->fm == FM_FLANK) return fm_flank(a, S, col, x, y, d, dt) > 0 ? 1 : fm_over(a);
    int went = gait_go(a, S, col, ux, uy, dt);
    if (went < 0 && a->fm == FM_CIRCLE) { /* it has no steps to the side: it turns and walks */
        cs_face(a, a->pos[0] + ux, a->pos[1] + uy, 5.f, dt);
        cs_walk_anim(a, S, 0.f, dt);
        went = cs_step(a, col, ux, uy, S->walk_speed * a->walk_w * a->scale, dt);
    }
    if (went <= 0) return fm_over(a);
    if (a->fm == FM_BACK || a->fm == FM_NEAR_BACK) {
        if (d < a->fm_left) return 1;
        if (a->fm == FM_NEAR_BACK) return fm_over(a);
        a->fm = FM_WAIT, a->fm_t = ft_lerp(rng_f(&a->rng), FM_WAIT_MIN, FM_WAIT_MAX);
    } else if ((a->fm_left -= hypotf(a->pos[0] - from[0], a->pos[1] - from[1])) <= 0.f) return fm_over(a), 1;
    return 1;
}
