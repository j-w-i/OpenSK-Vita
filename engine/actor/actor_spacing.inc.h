/* Ground spacing between blows. Use the ordinary collision / step path
 * and the actor's own gait clips. Do not run path searches in this code. */
static int spacing_active(const Actor *a) {
    return a->tactic == OSK_TACTIC_STRAFE || a->tactic == OSK_TACTIC_FLANK;
}
static void spacing_end(Actor *a, f32 cooldown) {
    a->back_t = a->tac_t = 0.f;
    if (spacing_active(a)) a->tactic = OSK_TACTIC_CLOSE;
    a->tac_cool = fmaxf(a->tac_cool, cooldown);
}
static int combat_spacing(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 d, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const int bow = SHOOTS(a->arm_kind) && !a->by_hand;
    const int cast = a->keep_max > 0.f && cs->magic > .5f;
    const int ranged = bow || cast;
    const f32 reach = cast && !bow ? a->keep_max : a->combat_reach;
    const f32 *t = a->combat_target;
    /* First get through the door, round the corner or onto the landing.
     * Let a ready shot/cast or a retreat to minimum range take priority. */
    if (!col || !ground_mover(a) || d <= 1.f || reach <= 1.f || a->chase_wall || a->chase_stuck > 0.f ||
        a->doorway.phase || a->cnav_ticket || a->cpath_n || a->chase_hold > 0.f ||
        fabsf(t[2] - a->pos[2]) > (ranged ? 96.f : 24.f) ||
        (ranged ? (d < fmaxf(160.f, a->keep_min) || d > reach || (bow ? a->combat_cool : a->cast_cool) <= .35f)
                : (d > 1.6f * reach || (!G.pick_fn && a->combat_cool <= .35f)))) {
        spacing_end(a, 0.f);
        return 0;
    }
    if (a->back_t <= 0.f && !spacing_active(a)) {
        if (a->tac_cool > 0.f) return 0;
        a->tac_cool = .25f;
        const int flank = !ranged && cs->flank && d > .8f * reach && (a->foe.others > 1 || a->foe.faces);
        const f32 circle = ranged ? cs->long_range_strafe_mult : cs->strafe;
        if (!ranged && d < .75f * reach && !a->foe.staggered && cs->fallback_mult > 0.f &&
            rng_f(&a->rng) < cs->fallback_mult) {
            a->back_t = .85f;
        } else {
            const f32 chance = circle * .5f + (flank ? .2f : 0.f);
            if (chance <= 0.f || rng_f(&a->rng) >= chance) return 0;
            a->tactic = flank ? OSK_TACTIC_FLANK : OSK_TACTIC_STRAFE;
            a->tac_t = ranged ? .35f + .5f * circle : flank ? cs->stalk_time : .55f + rng_f(&a->rng);
            a->strafe_dir = rng_f(&a->rng) < .5f ? -1.f : 1.f;
        }
    }
    const f32 x = (a->pos[0] - t[0]) / d, y = (a->pos[1] - t[1]) / d;
    const int back = a->back_t > 0.f;
    f32 ux = x, uy = y;
    if (back) {
        if (ranged || d >= reach || a->foe.staggered) { spacing_end(a, .5f); return 0; }
        a->back_t -= dt;
    } else {
        const int flank = a->tactic == OSK_TACTIC_FLANK;
        const f32 keep = flank ? fminf(1.15f * reach, fmaxf(.8f * reach, cs->flank_distance)) : .93f * reach;
        /* A bow's maximum range is not its preferred fighting distance. */
        const f32 pull = ranged ? 0.f : 3.f * (keep - d) / keep;
        const f32 norm = 1.f / sqrtf(1.f + pull * pull);
        ux = (-y * a->strafe_dir + x * pull) * norm;
        uy = ( x * a->strafe_dir + y * pull) * norm;
        a->tac_t -= dt;
    }
    int went = gait_go(a, S, col, ux, uy, dt);
    if (went < 0 && S->have[CLIP_WALK]) {
        /* No matching directional clip. Keep facing the threat as gait_go
         * requested. Turning away here would defeat the next guard check. */
        cs_walk_anim(a, S, 0.f, dt);
        went = cs_step(a, col, ux, uy, S->walk_speed * a->walk_w * a->scale * (back ? .65f : .85f), dt);
    }
    if (went <= 0) { spacing_end(a, .8f); return 0; }
    if ((back ? a->back_t : a->tac_t) <= 0.f)
        spacing_end(a, ranged || back ? .65f : 1.f + 1.5f * cs->offensive);
    return 1;
}
