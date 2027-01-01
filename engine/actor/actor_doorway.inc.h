/* Included from actor.c. A route across an arch may be fine for the navmesh
 * centreline yet be narrower than a creature. Measure progress separately
 * from chase_stuck, which is reset on every replan and even tiny steps. */
enum { DOOR_APPROACH, DOOR_WITHDRAW, DOOR_WATCH };

static void doorway_lost(Actor *a) {
    Doorway *r = &a->doorway;
    if (r->phase == DOOR_WATCH) {
        if (a->cnav_ticket) osk_nav_cancel(a->cnav_ticket);
        a->cnav_ticket = 0;
        a->cpath_retry = 0.f;
    }
    if (r->phase && a->searching) a->search_there = 1; /* search on the reachable side */
    r->phase = DOOR_APPROACH;
    r->age = 0.f;
}

static void doorway_route_reset(Actor *a) {
    if (a->cnav_ticket) osk_nav_cancel(a->cnav_ticket);
    a->cnav_ticket = 0;
    a->cpath_n = a->cpath_i = a->chase_lost = a->chase_direct = a->chase_wall = 0;
    a->local_t = a->local_retry = a->stall_age = 0.f;
    a->chase_hold = a->chase_side_retry = a->chase_stuck = a->chase_look = 0.f;
    a->chase_blind = a->chase_blinds = a->chase_idle = a->cpath_retry = 0.f;
}

/* Probe only the relevant stretch of ground. A ray through an open
 * doorway alone is insufficient. The check is periodic during withdrawal. */
static int doorway_blocked(const Actor *a, const OskCollisionWorld *col, f32 d, f32 limit) {
    const f32 k = d > limit ? limit / d : 1.f;
    const f32 x = a->pos[0] + (a->combat_target[0] - a->pos[0]) * k;
    const f32 y = a->pos[1] + (a->combat_target[1] - a->pos[1]) * k;
    return actor_wall(a, col, x, y, NULL);
}

/* While watching, the ordinary chase loop is suspended. Ask the same
 * navigation queue for a way around the obstruction. A direct path back
 * into the same gap will only repeat the failed approach. */
static int doorway_detour(Actor *a, const OskCollisionWorld *col, f32 d, f32 dt) {
    if (!G.nav_ok || !G.pick_fn || a->searching || !ground_mover(a)) return 0;
    a->cpath_retry -= dt;
    if (!a->cnav_ticket) {
        if (a->cpath_retry > 0.f) return 0;
        a->cnav_ticket = osk_nav_request_hunt(a->pos, a->combat_target, !a->chase_no_doors);
        a->cpath_retry = 2.f + .5f * rng_f(&a->rng);
        if (a->cnav_ticket) {
            G.stats.nav_requests++;
            memcpy(a->cpath_to, a->combat_target, sizeof a->cpath_to);
        }
        return 0;
    }
    u32 n = 0;
    const int result = osk_nav_poll(a->cnav_ticket, a->cpath, CPATH_MAX, &n);
    if (!result && a->cpath_retry > 0.f) return 0;
    if (!result) osk_nav_cancel(a->cnav_ticket);
    a->cnav_ticket = 0;
    if (result <= 0 || !n) { G.stats.nav_failed++; return 0; }
    G.stats.nav_paths++;
    const f32 *to = a->combat_target, *p = a->pos;
    if (hypotf(to[0]-a->cpath_to[0],to[1]-a->cpath_to[1]) > 128.f ||
        fabsf(to[2]-a->cpath_to[2]) > 64.f) return 0;
    const f32 dx = to[0]-p[0], dy = to[1]-p[1];
    int first = 1, turns = 0;
    for (u32 i=0; i<n; i++) {
        const f32 *q = a->cpath[i];
        const f32 x = q[0]-p[0], y = q[1]-p[1], dist = hypotf(x,y);
        if (dist <= 32.f) continue;
        if (first) {
            /* Only commit an opening stride. The normal body sweep, step
             * and ledge tests still run on every tick along this route. */
            const f32 k = fminf(1.f, 48.f/dist);
            if (actor_wall(a,col,p[0]+x*k,p[1]+y*k,NULL) || osk_nav_blocked(q)) return 0;
            first = 0;
        }
        if (d < 1.f || fabsf(x*dy-y*dx) > d*fmaxf(32.f,body_of(a)->radius*a->scale) ||
            x*dx+y*dy < -32.f*d) turns = 1;
    }
    if (first || !turns) return 0;
    doorway_lost(a);
    doorway_route_reset(a);
    a->cpath_n = (u8)n;
    a->cpath_age = 0.f;
    a->chase_look = .65f;
    a->chase_wall = (u8)(d <= a->combat_reach && melee_obstructed(a,col));
    return 1;
}

static void doorway_rest(Actor *a, const AnimSet *S, f32 dt) {
    a->walk_w = approach(a->walk_w, 0.f, 6.f * dt);
    a->run_w = approach(a->run_w, 0.f, 5.f * dt);
    a->speed = 0.f;
    a->t_idle = osk_anim_time(&S->clip[CLIP_IDLE], a->t_idle + dt, 1);
}

static int doorway_behave(Actor *a, const AnimSet *S, const OskCollisionWorld *col, f32 d, f32 dt) {
    Doorway *r = &a->doorway;
    if (!col || !S->have[CLIP_WALK] || a->combat_dead || a->combat_soft || a->fol_owned ||
        a->q_still || a->flees || a->hover > 0.f || a->combat_reach <= 0.f || a->combat_reach > OSK_ACTOR_REACH_FAR ||
        (SHOOTS(a->arm_kind) && !a->by_hand) || (S->set_flags & OSK_ASET_DRAGON) ||
        (a->keep_max > 0.f && d <= a->keep_max && body_of(a)->cls != OSK_BODY_SPIDER)) {
        doorway_lost(a);
        return 0;
    }
    if (a->cast_t > 0.f || dt <= 0.f) return 0;
    const f32 *target = a->combat_target;
    const f32 dx = target[0] - a->pos[0], dy = target[1] - a->pos[1];
    const f32 radius = body_of(a)->radius * a->scale;
    if (r->phase == DOOR_APPROACH) {
        /* Allow turns, ordinary door opening, local steering and another
         * route first. A stationary ranged attacker is not a failed chase. */
        const f32 mx = a->pos[0] - r->start[0], my = a->pos[1] - r->start[1];
        if (r->age == 0.f || mx * mx + my * my > 48.f * 48.f) {
            r->start[0] = a->pos[0], r->start[1] = a->pos[1];
            r->age = 0.f;
        }
        if (d <= a->combat_reach && !a->chase_wall) { r->age = 0.f; return 0; }
        if ((r->age += dt) < 3.f) return 0;
        if (!doorway_blocked(a, col, d, radius + 112.f)) {
            r->age = 2.5f;
            return 0;
        }
        /* Prefer the way back home when it also leads away from the door.
         * An arbitrary spawn marker across a wall is never a destination. */
        f32 hx = a->home[0] - a->pos[0], hy = a->home[1] - a->pos[1];
        const f32 home = hypotf(hx, hy);
        const int towards_home = home > 110.f && hx * dx + hy * dy < -0.65f * home * d;
        r->walk = r->away = towards_home ? atan2f(hx, hy) : atan2f(-dx, -dy);
        r->goal = fminf(310.f, 176.f + 1.5f * radius);
        if (towards_home) r->goal = fminf(r->goal, home);
        r->start[0] = a->pos[0], r->start[1] = a->pos[1];
        memcpy(r->target, target, sizeof r->target);
        r->age = 0.f, r->next_test = 0.35f, r->phase = DOOR_WITHDRAW;
        doorway_route_reset(a);
    }
    if ((r->next_test -= dt) <= 0.f) {
        r->next_test = 0.45f;
        const f32 tx = target[0] - r->target[0], ty = target[1] - r->target[1];
        /* A changed approach can warrant a new detour. Stepping further
         * away behind the same arch must not send it straight back. */
        const f32 across = tx * cosf(r->away) - ty * sinf(r->away);
        const int close = d <= a->combat_reach && chase_level(a) && !melee_obstructed(a,col);
        if (close || fabsf(across) > 180.f || fabsf(target[2]-r->target[2]) > 64.f ||
            (!doorway_blocked(a, col, d, CHASE_LOOK) && chase_clear(a, col, d))) {
            doorway_lost(a);
            doorway_route_reset(a);
            return 0;
        }
    }
    a->mode = MODE_FACE;
    r->age += dt;
    if (r->phase == DOOR_WITHDRAW) {
        const f32 moved = (a->pos[0] - r->start[0]) * sinf(r->away) + (a->pos[1] - r->start[1]) * cosf(r->away);
        if (moved + 0.5f < r->goal && r->age < 6.f) {
            if (cs_face(a, a->pos[0] + sinf(r->walk), a->pos[1] + cosf(r->walk), CHASE_TURN, dt) > 0.45f) {
                doorway_rest(a, S, dt);
                return 1;
            }
            cs_walk_anim(a, S, 0.f, dt);
            const f32 v = fminf(S->walk_speed * a->scale * a->walk_w, (r->goal - moved) / (speed_k(a) * dt));
            /* Keep whichever side works. Every move uses the same swept body,
             * step, ledge and closed-door checks as combat locomotion. */
            static const f32 offsets[] = {0.f, 0.65f, -0.65f, 1.15f, -1.15f};
            if (v <= 0.f) return 1;
            for (int i = -1; i < (int)OSK_ARRAY_COUNT(offsets); ++i) {
                const f32 h = i < 0 ? r->walk : wrap_pi(r->away + offsets[i]);
                if (i >= 0 && fabsf(wrap_pi(h - r->walk)) < 0.01f) continue;
                if (cs_step(a, col, sinf(h), cosf(h), v, dt)) { r->walk = h; return 1; }
            }
        }
        r->phase = DOOR_WATCH;
        r->age = 0.f;
        a->cpath_retry = .5f;
    }
    if (doorway_detour(a,col,d,dt)) return 0;
    /* Remain alert while the normal detection and search timers run. */
    const f32 h = atan2f(dx, dy) + 0.45f * sinf(r->age * 1.25f);
    cs_face(a, a->pos[0] + sinf(h), a->pos[1] + cosf(h), 3.f, dt);
    doorway_rest(a, S, dt);
    return 1;
}
