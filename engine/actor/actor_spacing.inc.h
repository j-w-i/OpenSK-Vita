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
#define FM_STRAFE_CHANCE 0.75f    /* fCombatStrafeChanceMax, Min 0 */
#define FM_STRAFE_MIN 96.f        /* fCombatStrafeDistanceMin, Max */
#define FM_STRAFE_MAX 256.f
enum { FM_NONE, FM_CIRCLE, FM_BACK, FM_WAIT, FM_NEAR_BACK, FM_STRAFE };

static int fm_over(Actor *a) {
    a->fm = FM_NONE, a->fm_think = FM_THINK, a->tactic = OSK_TACTIC_CLOSE;
    return 0;
}
/* Its next move, if it makes one: thought of every quarter of a second, in the middle of a blow too, when it begins once that is over
 * (the two trees run beside each other. Measured in the original: a sabre cat falls back after every third blow, a wolf after every
 * fifth; here they hardly did, and struck twice as often). */
static int fm_thinks(Actor *a, f32 d, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const f32 *T = a->combat_target, reach = a->combat_reach;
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
    int went = gait_go(a, S, col, ux, uy, dt);
    if (went < 0 && a->fm == FM_CIRCLE) { /* it has no steps to the side: it turns and walks */
        cs_face(a, a->pos[0] + ux, a->pos[1] + uy, 5.f, dt);
        cs_walk_anim(a, S, 0.f, dt);
        went = cs_step(a, col, ux, uy, S->walk_speed * a->walk_w * a->scale, dt);
    }
    if (went < 0 && a->fm != FM_STRAFE) { /* nor any backwards: it turns and runs off, to turn on its target again there (the original's wolf and sabre cat do) */
        const f32 left = cs_face(a, a->pos[0] + ux, a->pos[1] + uy, 6.f, dt);
        cs_walk_anim(a, S, a->fm == FM_BACK ? 1.f : 0.f, dt);
        went = left > 1.2f ? 1 : cs_step(a, col, sinf(a->heading), cosf(a->heading), (S->walk_speed + (S->run_speed - S->walk_speed) * a->run_w) * a->walk_w * a->scale, dt);
    }
    if (went <= 0) return fm_over(a);
    if (a->fm == FM_BACK || a->fm == FM_NEAR_BACK) {
        if (d < a->fm_left) return 1;
        if (a->fm == FM_NEAR_BACK) return fm_over(a);
        a->fm = FM_WAIT, a->fm_t = ft_lerp(rng_f(&a->rng), FM_WAIT_MIN, FM_WAIT_MAX);
    } else if ((a->fm_left -= hypotf(a->pos[0] - from[0], a->pos[1] - from[1])) <= 0.f) return fm_over(a), 1;
    return 1;
}
