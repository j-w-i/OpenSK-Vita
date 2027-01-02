/* Horse Riding, Furniture Sitting & Object Grab/Carry / Telekinesis (Skyrim LE). */
#include "game/mount.h"

#include <math.h>
#include <string.h>

#include "game/game_math.h"

#define MOUNT_RESUME_DIST 256.f /* the rider of a saved game is in the saddle, not further from the horse */
/* How the original's horse answers the stick, measured in it (docs/riding/README.md) */
#define TURN_EASE 20.0f    /* 1/s: at its full rate to within a few degrees */
#define TURN_ACCEL 20.0f   /* radians/s per second: 0.12 s until it turns at its full rate; it stops at once */
#define SPEED_UP 800.0f    /* units/s per second */
#define SPEED_DOWN 800.0f
#define STAMINA_REGEN 0.1f /* RACE HorseRace: 10 % a second */
#define STAMINA_WAIT_S 1.0f

static f32 wrap_pi(f32 a) {
    while (a > GM_PI) a -= 2.0f * GM_PI;
    while (a < -GM_PI) a += 2.0f * GM_PI;
    return a;
}

static int finite3(const f32 v[3]) {
    return v[0] == v[0] && v[1] == v[1] && v[2] == v[2] && isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

/* ============================================================================
 * 1. HORSE RIDING
 * ============================================================================ */

void osk_mount_set_settings(OskMountState *m, const OskGameSettings *s) {
    if (!m || !s) return;
    m->shape = *s;
    m->shape.radius = OSK_HORSE_RADIUS;
    m->shape.height = m->shape.sneak_height = OSK_HORSE_HEIGHT;
    m->shape.eye_height = m->shape.sneak_eye_height = 0.9f * OSK_HORSE_HEIGHT;
    m->shape.max_slope = GM_DEG(OSK_HORSE_MAX_SLOPE_DEG);
    m->shape.swim_depth = OSK_HORSE_SWIM_DEPTH;
    m->body.settings = &m->shape;
}

void osk_mount_init(OskMountState *m) {
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->stamina = m->max_stamina = OSK_HORSE_STAMINA_MAX;
    m->sprint_cost = 7.f;
    m->scale = 1.f;
    OskGameSettings s;
    osk_game_settings_defaults(&s);
    osk_mount_set_settings(m, &s);
}

static void put(OskMountState *m, const f32 pos[3], f32 heading) {
    m->heading = wrap_pi(heading);
    osk_player_init(&m->body, &m->shape, pos, m->heading);
    osk_player_set_height_scale(&m->body, m->scale);
    m->body.grounded = 1;
    gm_copy(m->pos, pos);
    gm_set(m->vel, 0.f, 0.f, 0.f);
    m->speed = m->turn = m->gather_t = m->rear_t = 0.f;
    m->rearing = m->sprinting = m->swimming = 0;
    m->grounded = 1;
    m->gait = OSK_HORSE_GAIT_IDLE;
}

int osk_mount_enter(OskMountState *m, u32 horse_ref, const f32 pos[3], f32 heading) {
    if (!m || !horse_ref || !pos || !finite3(pos) || !isfinite(heading)) return 0;
    if (m->horse_ref != horse_ref) {
        m->stamina = m->max_stamina = OSK_HORSE_STAMINA_MAX;
        m->tired = 0;
        m->stamina_wait = 0.f;
        m->scale = 1.f;
    }
    m->active = 1;
    m->phase = OSK_MOUNT_RIDES;
    m->phase_t = 0.f;
    m->events = m->stagger = 0;
    m->resume_ref = 0;
    m->horse_ref = horse_ref;
    put(m, pos, heading);
    osk_ride_begin(&m->anim, horse_ref);
    m->rev++;
    return 1;
}

void osk_mount_set_horse(OskMountState *m, f32 max_stamina, f32 sprint_cost, f32 scale) {
    if (max_stamina > 0.f && isfinite(max_stamina)) {
        m->stamina = m->max_stamina > 0.f ? m->stamina / m->max_stamina * max_stamina : max_stamina;
        m->max_stamina = max_stamina;
    }
    if (sprint_cost > 0.f) m->sprint_cost = sprint_cost;
    if (scale > 0.f) m->scale = scale, osk_player_set_height_scale(&m->body, scale);
}

void osk_mount_climb(OskMountState *m) {
    if (!m || !m->active) return;
    m->phase = OSK_MOUNT_GETS_ON;
    m->phase_t = 0.f;
}

int osk_mount_alight(OskMountState *m) {
    if (!m || !m->active || m->phase != OSK_MOUNT_RIDES || (!m->grounded && !m->swimming) || m->gather_t > 0.f) return 0;
    m->phase = OSK_MOUNT_GETS_OFF;
    m->phase_t = 0.f;
    m->rearing = 0;
    return 1;
}

/* x to its right, y ahead of it */
static void beside(const OskMountState *m, f32 x, f32 y, f32 out[3]) {
    const f32 c = cosf(m->heading), s = sinf(m->heading);
    out[0] = m->pos[0] + x * c + y * s;
    out[1] = m->pos[1] - x * s + y * c;
    out[2] = m->pos[2];
}

int osk_mount_exit(OskMountState *m, f32 out_dismount_pos[3]) {
    if (!m || !m->active) return 0;
    if (out_dismount_pos) beside(m, OSK_RIDE_OFF_X * m->scale, OSK_RIDE_OFF_Y * m->scale, out_dismount_pos);
    m->active = 0;
    m->phase = OSK_MOUNT_RIDES;
    m->sprinting = m->rearing = 0;
    m->gait = OSK_HORSE_GAIT_IDLE;
    gm_set(m->vel, 0.f, 0.f, 0.f);
    m->rev++;
    return 1;
}

void osk_mount_side(const OskMountState *m, const OskCollisionWorld *world, f32 radius, f32 height, f32 out[3]) {
    static const f32 kAt[5][2] = {{OSK_RIDE_OFF_X, OSK_RIDE_OFF_Y}, {-OSK_RIDE_OFF_X, OSK_RIDE_OFF_Y}, {-65.f, OSK_RIDE_OFF_Y}, {0.f, -120.f}, {0.f, 130.f}};
    beside(m, kAt[0][0] * m->scale, kAt[0][1] * m->scale, out);
    if (!world) return;
    const OskCapsule cap = {radius, height};
    for (u32 i = 0; i < 5; i++) {
        f32 to[3], from[3], move[3];
        beside(m, kAt[i][0] * m->scale, kAt[i][1] * m->scale, to);
        gm_copy(from, m->pos);
        from[2] += 40.f; /* over what a leg steps over, and up the slope the horse stands on */
        gm_sub(move, to, m->pos);
        OskSweepHit h;
        if (osk_collision_sweep_capsule(world, &cap, from, move, 0.5f, &h)) {
            const f32 l = sqrtf(gm_dot(move, move));
            if (l * h.t < m->shape.radius + 2.f * radius) continue;
            gm_madd(to, m->pos, move, h.t);
        }
        to[2] = m->pos[2] + 40.f;
        if (!m->swimming) {
            if (!osk_collision_ground_probe(world, &cap, to, 140.f, 0.5f, &h)) continue; /* a drop */
            to[2] -= 140.f * h.t;
        } else to[2] = m->pos[2] + OSK_HORSE_SWIM_DEPTH * m->scale - OSK_SWIM_SHARE * height; /* he floats beside it */
        gm_copy(out, to);
        return;
    }
    gm_copy(out, m->pos); /* boxed in: where the horse is */
}

int osk_mount_carry(OskMountState *m, const f32 pos[3], f32 heading) {
    if (!m) return 0;
    m->resume_ref = 0;
    if (!m->active || !pos || !finite3(pos) || !isfinite(heading)) return 0;
    osk_mount_exit(m, NULL);
    gm_copy(m->pos, pos);
    m->heading = wrap_pi(heading);
    m->resume_ref = m->horse_ref;
    return 1;
}

void osk_mount_stagger(OskMountState *m, int kind) {
    if (m && m->active && m->phase == OSK_MOUNT_RIDES) m->stagger = (u8)kind;
}

/* The body that is moved is as wide as the horse; it is longer. Its head and its hind quarters are kept out of walls too: moved
 * off the wall, so it slides along one it meets at a slant. */
static void nose_and_tail(OskMountState *m, const OskCollisionWorld *world) {
    OskPlayer *b = &m->body;
    const f32 reach = OSK_HORSE_HALF_LEN * m->scale;
    const OskCapsule cap = {m->shape.radius - 2.f, m->shape.height};
    for (int e = 1; e >= -1; e -= 2) {
        const f32 o[3] = {b->pos[0], b->pos[1], b->pos[2] + OSK_HORSE_CHEST * m->scale}, d[3] = {(f32)e * sinf(m->heading), (f32)e * cosf(m->heading), 0.f};
        OskRayHit h;
        OskSweepHit sh;
        if (!osk_collision_raycast(world, o, d, reach, &h) || fabsf(h.normal[2]) > cosf(GM_DEG(OSK_HORSE_MAX_SLOPE_DEG))) continue; /* (a slope: it climbs that) */
        const f32 l = sqrtf(h.normal[0] * h.normal[0] + h.normal[1] * h.normal[1]);
        if (l < 1e-3f) continue;
        const f32 in = (h.normal[0] * d[0] + h.normal[1] * d[1]) / l, deep = (reach - h.distance) * fabsf(in), k = (in > 0.f ? -deep : deep) / l;
        const f32 from[3] = {b->pos[0], b->pos[1], b->pos[2] + m->shape.step_height}, move[3] = {h.normal[0] * k, h.normal[1] * k, 0.f};
        gm_madd(b->pos, b->pos, move, osk_collision_sweep_capsule(world, &cap, from, move, 0.5f, &sh) ? sh.t : 1.f);
    }
}

static f32 toward(f32 v, f32 to, f32 step) { return v < to ? gm_minf(v + step, to) : gm_maxf(v - step, to); }

void osk_mount_update(OskMountState *m, const OskMountInput *in, f32 dt, const OskCollisionWorld *world, OskRideEventFn fn, void *user) {
    if (!m || !m->active || !(dt > 0.f) || !isfinite(dt)) return;
    if (dt > 0.1f) dt = 0.1f;
    OskPlayer *b = &m->body;
    b->settings = &m->shape; /* (the state may have been copied) */
    m->events = 0;
    m->phase_t += dt;
    if (m->phase == OSK_MOUNT_GETS_ON && m->phase_t >= OSK_RIDE_MOUNT_S) m->phase = OSK_MOUNT_RIDES, m->events |= OSK_MOUNT_EV_SEATED;
    else if (m->phase == OSK_MOUNT_GETS_OFF && m->phase_t >= OSK_RIDE_DISMOUNT_S) m->events |= OSK_MOUNT_EV_OFF;
    const int free_ = m->phase == OSK_MOUNT_RIDES && !m->rearing;

    f32 push = in && free_ ? sqrtf(in->right * in->right + in->forward * in->forward) : 0.f;
    push = push > m->shape.stick_deadzone ? gm_minf((push - m->shape.stick_deadzone) / (1.f - m->shape.stick_deadzone), 1.f) : 0.f;

    /* Turning: to where the stick points, less and less as it gets there */
    f32 want_turn = 0.f;
    const f32 most = m->sprinting || m->swimming ? OSK_HORSE_TURN_SLOW : OSK_HORSE_TURN;
    if (push > 0.f && (m->grounded || m->swimming)) {
        const f32 off = wrap_pi(in->aim_yaw + atan2f(in->right, in->forward) - m->heading);
        want_turn = gm_clampf(off * TURN_EASE, -most, most);
    }
    m->turn = want_turn == 0.f ? 0.f : toward(m->turn, want_turn, TURN_ACCEL * dt);
    m->heading = wrap_pi(m->heading + m->turn * dt);

    /* Speed */
    if (!in || !in->sprint) m->tired = 0;
    f32 want = 0.f;
    m->sprinting = 0;
    if (push > 0.f) {
        const int walk = in->walk || push < m->shape.walk_tilt;
        if (m->swimming) want = OSK_HORSE_SPEED_SWIM;
        else if (walk) want = OSK_HORSE_SPEED_WALK;
        else if (in->sprint && !m->tired && m->stamina > 0.f && m->grounded) want = OSK_HORSE_SPEED_SPRINT, m->sprinting = 1;
        else want = OSK_HORSE_SPEED_RUN;
    }
    if (m->grounded || m->swimming) m->speed = toward(m->speed, want, (want > m->speed ? SPEED_UP : SPEED_DOWN) * dt);
    if (m->sprinting) {
        m->stamina -= m->sprint_cost * dt;
        m->stamina_wait = STAMINA_WAIT_S;
        if (m->stamina <= 0.f) m->stamina = 0.f, m->tired = 1, m->sprinting = 0;
    } else if (m->stamina_wait > 0.f) m->stamina_wait -= dt;
    else m->stamina = gm_minf(m->max_stamina, m->stamina + STAMINA_REGEN * m->max_stamina * dt);

    /* Jumping: it gathers itself on the run; standing, it rears */
    if (in && in->jump && free_ && m->grounded && m->gather_t <= 0.f) {
        if (m->speed > OSK_HORSE_SPEED_WALK * 0.5f) m->gather_t = m->sprinting ? OSK_RIDE_JUMP_SPRINT_S : OSK_RIDE_JUMP_S;
        else m->rearing = 1, m->rear_t = OSK_RIDE_REAR_S, m->events |= OSK_MOUNT_EV_REAR;
    }
    if (m->rearing) {
        m->speed = 0.f;
        if ((m->rear_t -= dt) <= 0.f) m->rearing = 0;
    }
    int leaps = 0;
    if (m->gather_t > 0.f && (m->gather_t -= dt) <= 0.f) {
        m->gather_t = 0.f;
        if (m->grounded) leaps = 1;
    }

    b->heading = b->view_yaw = m->heading;
    b->lock_heading = 1;
    if (leaps) {
        b->vel[2] = sqrtf(2.f * m->shape.gravity * OSK_HORSE_JUMP_HEIGHT * m->scale);
        b->grounded = 0, b->in_jump = 1, b->wedged = 0;
        b->fall_peak_z = b->pos[2];
        m->events |= OSK_MOUNT_EV_JUMP;
    }
    osk_player_set_blockers(b, in ? in->blockers : NULL, in ? in->blocker_count : 0u);
    if (world) {
        osk_player_dash(b, m->heading, m->speed, 1.f);
        osk_player_update(b, NULL, dt, world);
        if (b->grounded) nose_and_tail(m, world);
        /* A wall ahead: it gets no further, so it does not gallop on the spot. (How far the last step took it, along the slope.) */
        const f32 sx = b->pos[0] - b->prev_pos[0], sy = b->pos[1] - b->prev_pos[1], sz = b->grounded ? b->pos[2] - b->prev_pos[2] : 0.f;
        const f32 went = sqrtf(sx * sx + sy * sy + sz * sz) / OSK_PLAYER_STEP_DT;
        if (went < m->speed - 1.f) {
            const f32 k = m->speed > 1.f ? went / m->speed : 0.f;
            b->vel[0] *= k, b->vel[1] *= k;
            if ((b->grounded || b->swimming) && k < 0.35f) m->speed = gm_maxf(went, m->speed - 4.f * SPEED_DOWN * dt); /* (along a wall it goes on) */
        }
        if (b->landed) m->fell = b->last_fall_height, m->events |= OSK_MOUNT_EV_LAND;
        osk_player_render_pos(b, m->pos);
        gm_copy(m->vel, b->vel);
        m->grounded = b->grounded, m->swimming = b->swimming;
    } else { /* level ground (tests) */
        m->vel[0] = sinf(m->heading) * m->speed, m->vel[1] = cosf(m->heading) * m->speed;
        m->pos[0] += m->vel[0] * dt, m->pos[1] += m->vel[1] * dt;
        gm_copy(b->pos, m->pos);
        m->grounded = b->grounded = 1;
    }
    osk_player_set_blockers(b, NULL, 0);
    const f32 over = sqrtf(m->vel[0] * m->vel[0] + m->vel[1] * m->vel[1]);
    m->gait = (u8)(m->sprinting ? OSK_HORSE_GAIT_SPRINT : over > 0.5f * (OSK_HORSE_SPEED_WALK + OSK_HORSE_SPEED_RUN) ? OSK_HORSE_GAIT_GALLOP
                   : over > OSK_HORSE_SPEED_WALK + 20.f ? OSK_HORSE_GAIT_TROT : over > 5.f ? OSK_HORSE_GAIT_WALK : OSK_HORSE_GAIT_IDLE);

    OskRideIn ri;
    memset(&ri, 0, sizeof ri);
    ri.speed = over;
    ri.turn = m->turn;
    ri.sprint = m->sprinting;
    ri.swim = m->swimming;
    ri.jump = m->gather_t > 0.f;
    ri.air = !m->grounded && !m->swimming;
    ri.fall = ri.air && !b->in_jump;
    ri.rear = (m->events & OSK_MOUNT_EV_REAR) != 0;
    ri.stagger = m->stagger;
    m->stagger = 0;
    ri.mount = (u8)(m->phase == OSK_MOUNT_GETS_ON ? 1 : m->phase == OSK_MOUNT_GETS_OFF ? 2 : 0);
    osk_ride_step(&m->anim, &ri, dt, fn, user);
    m->rev++;
}

void osk_mount_save_fill(const OskMountState *m, OskMountSave *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!m) return;
    out->version = OSK_MOUNT_SAVE_VERSION;
    out->ridden_ref = m->active ? m->horse_ref : m->resume_ref;
    if (out->ridden_ref) {
        gm_copy(out->ridden_pos, m->pos);
        out->ridden_heading = m->heading;
        out->stamina = m->stamina;
        out->max_stamina = m->max_stamina;
        out->stamina_exhausted = m->tired;
    }
}

int osk_mount_save_apply(OskMountState *m, const void *chunk, u32 size) {
    if (!m || !chunk || size < OSK_MOUNT_SAVE_V1) return 0;
    OskMountSave v;
    u32 ver;
    memcpy(&ver, chunk, sizeof ver);
    if (ver >= 2u && size < sizeof v) return 0;
    memset(&v, 0, sizeof v);
    memcpy(&v, chunk, ver >= 2u ? sizeof v : OSK_MOUNT_SAVE_V1);
    if (v.ridden_ref && (!finite3(v.ridden_pos) || !isfinite(v.ridden_heading) || !isfinite(v.max_stamina) || v.max_stamina <= 0.f ||
                         !(v.stamina >= 0.f && v.stamina <= v.max_stamina)))
        return 0;
    if (v.version < 1u) return 0;
    m->active = 0;
    m->resume_ref = v.ridden_ref;
    if (v.ridden_ref) {
        m->horse_ref = v.ridden_ref; /* osk_mount_enter keeps the stamina of the same horse */
        gm_copy(m->pos, v.ridden_pos);
        m->heading = wrap_pi(v.ridden_heading);
        m->stamina = v.stamina;
        m->max_stamina = v.max_stamina;
        m->tired = (u8)(v.stamina_exhausted != 0);
    }
    m->rev++;
    return 1;
}

int osk_mount_resume(OskMountState *m, const f32 player_pos[3]) {
    const u32 ref = osk_mount_pending(m);
    if (!ref || !player_pos) return 0;
    m->resume_ref = 0;
    const f32 dx = player_pos[0] - m->pos[0], dy = player_pos[1] - m->pos[1], dz = player_pos[2] - m->pos[2];
    if (!(dx * dx + dy * dy + dz * dz < MOUNT_RESUME_DIST * MOUNT_RESUME_DIST)) return 0; /* walked off since */
    const f32 pos[3] = {m->pos[0], m->pos[1], m->pos[2]};
    return osk_mount_enter(m, ref, pos, m->heading);
}

/* ============================================================================
 * 2. FURNITURE SITTING
 * ============================================================================ */

void osk_sit_init(OskSitState *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
}

int osk_sit_enter(OskSitState *s, u32 furn_ref, const f32 seat_pos[3], f32 seat_yaw, OskFurnKind kind) {
    if (!s || !furn_ref || !seat_pos || !finite3(seat_pos) || !isfinite(seat_yaw)) return 0;
    if (kind <= OSK_SIT_FURN_NONE || kind > OSK_SIT_FURN_BED) return 0;
    memset(s, 0, sizeof *s);
    s->active = 1;
    s->kind = (u8)kind;
    s->furn_ref = furn_ref;
    gm_copy(s->seat_pos, seat_pos);
    s->seat_yaw = wrap_pi(seat_yaw);
    /* Default stand-up point: 48 units in front of seat along seat_yaw (0 = +Y cw). */
    s->entry_pos[0] = seat_pos[0] + sinf(s->seat_yaw) * 48.0f;
    s->entry_pos[1] = seat_pos[1] + cosf(s->seat_yaw) * 48.0f;
    s->entry_pos[2] = seat_pos[2];
    s->rev++;
    return 1;
}

void osk_sit_set_entry_pos(OskSitState *s, const f32 player_pos[3]) {
    if (!s || !s->active || !player_pos || !finite3(player_pos)) return;
    gm_copy(s->entry_pos, player_pos);
    s->has_entry_pos = 1;
    s->rev++;
}

int osk_sit_exit(OskSitState *s, f32 out_stand_pos[3]) {
    if (!s || !s->active) return 0;
    if (out_stand_pos) gm_copy(out_stand_pos, s->entry_pos);
    s->active = 0;
    s->settled = 0;
    s->kind = OSK_SIT_FURN_NONE;
    s->furn_ref = 0u;
    s->rev++;
    return 1;
}

int osk_sit_update(OskSitState *s, f32 look_dyaw, f32 look_dpitch, f32 move_mag, int jump_or_cancel, f32 dt,
                   f32 out_player_pos[3]) {
    if (!s || !s->active) return 0;
    if (dt > 0.f && isfinite(dt)) {
        s->enter_t += dt;
        if (s->enter_t >= 0.35f) s->settled = 1;
    }

    /* Exit immediately on jump/cancel, or on sustained move stick once seated. */
    if (jump_or_cancel || (s->settled && isfinite(move_mag) && move_mag > 0.35f)) {
        osk_sit_exit(s, out_player_pos);
        return 0;
    }

    /* Free-look camera unlocked while feet stay locked to seat_pos. */
    const f32 yaw_limit = (s->kind == OSK_SIT_FURN_BED) ? GM_DEG(75.0f) : GM_DEG(110.0f);
    const f32 pitch_limit = GM_DEG(70.0f);
    if (isfinite(look_dyaw)) s->look_yaw_offset = gm_clampf(s->look_yaw_offset + look_dyaw, -yaw_limit, yaw_limit);
    if (isfinite(look_dpitch)) s->look_pitch = gm_clampf(s->look_pitch + look_dpitch, -pitch_limit, pitch_limit);

    if (out_player_pos) gm_copy(out_player_pos, s->seat_pos);
    s->rev++;
    return 1;
}

/* ============================================================================
 * 3. HOLD-ACTIVATE OBJECT GRAB / CARRY & TELEKINESIS
 * ============================================================================ */

void osk_grab_init(OskGrabState *g) {
    if (!g) return;
    memset(g, 0, sizeof *g);
}

static int grab_start_common(OskGrabState *g, OskGrabMode mode, u32 ref_id, const f32 pos[3], f32 mass,
                             f32 hold_dist, f32 max_mass, f32 break_dist, f32 max_speed, f32 base_omega) {
    if (!g || !ref_id || !pos || !finite3(pos) || !isfinite(mass) || mass <= 0.f || mass > max_mass) return 0;
    memset(g, 0, sizeof *g);
    g->active = 1;
    g->mode = (u8)mode;
    g->ref_id = ref_id;
    g->mass = mass;
    g->hold_dist = hold_dist;
    g->break_dist = break_dist;
    g->max_speed = max_speed;
    /* Heavier items feel slightly weightier while staying critically damped (zeta = 1.0). */
    g->spring_omega = base_omega / sqrtf(1.0f + mass * 0.06f);
    gm_copy(g->obj_pos, pos);
    gm_copy(g->target_pos, pos);
    gm_set(g->obj_vel, 0.f, 0.f, 0.f);
    gm_set(g->last_fwd, 0.f, 1.f, 0.f);
    g->rev++;
    return 1;
}

int osk_grab_start(OskGrabState *g, u32 ref_id, const f32 pos[3], f32 mass) {
    return grab_start_common(g, OSK_GRAB_MODE_HAND, ref_id, pos, mass, OSK_GRAB_HAND_HOLD_DIST,
                             OSK_GRAB_HAND_MAX_MASS, OSK_GRAB_HAND_BREAK_DIST, OSK_GRAB_HAND_MAX_SPEED, 14.0f);
}

int osk_grab_start_telekinesis(OskGrabState *g, u32 ref_id, const f32 pos[3], f32 mass, f32 hold_dist) {
    const f32 dist = (isfinite(hold_dist) && hold_dist > 40.f) ? hold_dist : OSK_GRAB_TK_HOLD_DIST;
    return grab_start_common(g, OSK_GRAB_MODE_TELEKINESIS, ref_id, pos, mass, dist,
                             OSK_GRAB_TK_MAX_MASS, OSK_GRAB_TK_BREAK_DIST, OSK_GRAB_TK_MAX_SPEED, 16.0f);
}

void osk_grab_sync_body(OskGrabState *g, const f32 pos[3], const f32 vel[3]) {
    if (!g || !g->active) return;
    if (pos && finite3(pos)) gm_copy(g->obj_pos, pos);
    if (vel && finite3(vel)) gm_copy(g->obj_vel, vel);
}

int osk_grab_update(OskGrabState *g, const f32 eye[3], const f32 fwd[3], f32 dt, f32 out_vel[3]) {
    if (!g || !g->active || !eye || !fwd || !finite3(eye) || !finite3(fwd) || !(dt > 0.f) || !isfinite(dt)) {
        if (out_vel) gm_set(out_vel, 0.f, 0.f, 0.f);
        return 0;
    }

    f32 dir[3];
    if (gm_normalize(dir, fwd) < 1e-6f) gm_copy(dir, g->last_fwd);
    else gm_copy(g->last_fwd, dir);

    gm_madd(g->target_pos, eye, dir, g->hold_dist);

    f32 x0[3];
    gm_sub(x0, g->obj_pos, g->target_pos);
    const f32 dist = gm_len(x0);
    if (dist > g->break_dist) {
        osk_grab_release(g, 0.f, out_vel);
        return 0;
    }

    /* Exact analytical critically-damped spring-damper (x'' + 2*w*x' + w^2*x = 0):
     *   B = v0 + w * x0
     *   x(dt) = (x0 + B * dt) * exp(-w * dt)
     *   v(dt) = (v0 - w * B * dt) * exp(-w * dt)
     * Unconditionally stable for any dt > 0 with zero oscillation or blowup. */
    const f32 w = g->spring_omega;
    const f32 e = expf(-w * dt);
    f32 new_pos[3], new_vel[3];
    for (int i = 0; i < 3; i++) {
        const f32 b = g->obj_vel[i] + w * x0[i];
        const f32 xi = (x0[i] + b * dt) * e;
        const f32 vi = (g->obj_vel[i] - w * b * dt) * e;
        new_pos[i] = g->target_pos[i] + xi;
        new_vel[i] = vi;
    }

    /* Clamp speed to max_speed so long Telekinesis pulls never tunnel through walls. */
    const f32 spd = gm_len(new_vel);
    if (spd > g->max_speed && spd > 1e-6f) {
        const f32 s = g->max_speed / spd;
        gm_scale(new_vel, new_vel, s);
        gm_madd(new_pos, g->obj_pos, new_vel, dt);
    }

    gm_copy(g->obj_pos, new_pos);
    gm_copy(g->obj_vel, new_vel);
    if (out_vel) gm_copy(out_vel, new_vel);
    g->rev++;
    return 1;
}

u32 osk_grab_release(OskGrabState *g, f32 throw_speed, f32 out_vel[3]) {
    if (!g || !g->active) {
        if (out_vel) gm_set(out_vel, 0.f, 0.f, 0.f);
        return 0u;
    }
    const u32 ref = g->ref_id;
    f32 rel_vel[3];
    if (isfinite(throw_speed) && throw_speed > 0.f) {
        gm_scale(rel_vel, g->last_fwd, throw_speed);
    } else {
        gm_copy(rel_vel, g->obj_vel);
    }
    if (out_vel) gm_copy(out_vel, rel_vel);
    g->active = 0;
    g->mode = OSK_GRAB_MODE_NONE;
    g->ref_id = 0u;
    gm_set(g->obj_vel, 0.f, 0.f, 0.f);
    g->rev++;
    return ref;
}

int osk_grab_start_at(OskGrabState *g, u32 ref_id, const f32 body_com[3], const f32 grab_point[3], f32 mass) {
    if (!body_com || !grab_point || !finite3(body_com) || !finite3(grab_point)) return 0;
    if (!osk_grab_start(g, ref_id, body_com, mass)) return 0;
    for (int i = 0; i < 3; i++) g->grab_offset[i] = grab_point[i] - body_com[i];
    g->ragdoll_body_idx = -1;
    return 1;
}

int osk_grab_start_ragdoll(OskGrabState *g, u32 actor_ref, int body_idx, const f32 limb_pos[3], f32 mass) {
    const f32 eff_mass = (isfinite(mass) && mass > 0.f) ? gm_clampf(mass, 1.f, OSK_GRAB_HAND_MAX_MASS) : 25.f;
    if (!grab_start_common(g, OSK_GRAB_MODE_HAND, actor_ref, limb_pos, eff_mass, OSK_GRAB_HAND_HOLD_DIST * 0.9f,
                           OSK_GRAB_HAND_MAX_MASS, OSK_GRAB_HAND_BREAK_DIST, OSK_GRAB_HAND_MAX_SPEED * 0.65f, 11.0f))
        return 0;
    g->is_ragdoll = 1;
    g->ragdoll_body_idx = (s8)body_idx;
    return 1;
}

int osk_grab_update_ex(OskGrabState *g, const f32 eye[3], const f32 fwd[3], f32 dt, f32 out_vel[3], f32 out_ang_vel[3]) {
    if (out_ang_vel) gm_set(out_ang_vel, 0.f, 0.f, 0.f);
    if (!g || !g->active) {
        if (out_vel) gm_set(out_vel, 0.f, 0.f, 0.f);
        return 0;
    }
    const f32 prev_vel[3] = {g->obj_vel[0], g->obj_vel[1], g->obj_vel[2]};
    if (!osk_grab_update(g, eye, fwd, dt, out_vel)) return 0;
    /* Off-center grab torque: tau = r x (F_spring + gravity_sag) -> realistic pendulum swing! */
    const f32 r2 = g->grab_offset[0] * g->grab_offset[0] + g->grab_offset[1] * g->grab_offset[1] +
                   g->grab_offset[2] * g->grab_offset[2];
    if (r2 > 1e-3f && dt > 1e-5f) {
        const f32 acc[3] = {
            (g->obj_vel[0] - prev_vel[0]) / dt,
            (g->obj_vel[1] - prev_vel[1]) / dt,
            (g->obj_vel[2] - prev_vel[2]) / dt + 686.7f /* gravity pull on hanging COM */
        };
        const f32 tau[3] = {
            g->grab_offset[1] * acc[2] - g->grab_offset[2] * acc[1],
            g->grab_offset[2] * acc[0] - g->grab_offset[0] * acc[2],
            g->grab_offset[0] * acc[1] - g->grab_offset[1] * acc[0]
        };
        const f32 inv_I = 1.0f / (r2 + 64.0f);
        const f32 damp = expf(-4.0f * dt);
        for (int i = 0; i < 3; i++) {
            g->obj_ang_vel[i] = (g->obj_ang_vel[i] + tau[i] * inv_I * dt) * damp;
            g->obj_ang_vel[i] = gm_clampf(g->obj_ang_vel[i], -12.0f, 12.0f);
        }
    } else {
        for (int i = 0; i < 3; i++) g->obj_ang_vel[i] *= expf(-6.0f * dt);
    }
    if (out_ang_vel) gm_copy(out_ang_vel, g->obj_ang_vel);
    return 1;
}

/* ============================================================================
 * 4. DRAGON RIDING (BEND WILL FLIGHT / ORBIT / TARGET / LAND / FAST-TRAVEL)
 * ============================================================================ */

void osk_dragon_ride_init(OskDragonRideState *d) {
    if (!d) return;
    memset(d, 0, sizeof *d);
}

int osk_dragon_ride_mount(OskDragonRideState *d, u32 dragon_ref, const f32 pos[3], f32 heading) {
    if (!d || !dragon_ref || !pos || !finite3(pos)) return 0;
    memset(d, 0, sizeof *d);
    d->active = 1;
    d->phase = OSK_DRIDE_MOUNTING;
    d->dragon_ref = dragon_ref;
    gm_copy(d->pos, pos);
    gm_copy(d->orbit_center, pos);
    d->heading = wrap_pi(isfinite(heading) ? heading : 0.f);
    d->orbit_angle = d->heading;
    d->rev++;
    return 1;
}

void osk_dragon_ride_lock_target(OskDragonRideState *d, u32 target_ref, const f32 target_pos[3]) {
    if (!d || !d->active) return;
    d->target_ref = target_ref;
    if (target_pos && finite3(target_pos)) {
        gm_copy(d->target_pos, target_pos);
        gm_copy(d->orbit_center, target_pos);
    }
    d->rev++;
}

int osk_dragon_ride_command_attack(OskDragonRideState *d) {
    if (!d || !d->active || !d->target_ref) return 0;
    if (d->phase == OSK_DRIDE_ORBIT || d->phase == OSK_DRIDE_ATTACK_TARGET) {
        d->phase = OSK_DRIDE_ATTACK_TARGET;
        d->attack_ordered = 1;
        d->phase_t = 0.f;
        d->rev++;
        return 1;
    }
    return 0;
}

int osk_dragon_ride_request_land(OskDragonRideState *d, const f32 land_pos[3], f32 nav_area) {
    if (!d || !d->active || !land_pos || !finite3(land_pos)) return 0;
    if (nav_area < OSK_DRIDE_LAND_NAVMESH_MIN) return 0; /* fDragonLandingForPlayerNavMeshSize = 250 */
    const f32 dx = land_pos[0] - d->pos[0], dy = land_pos[1] - d->pos[1];
    if (dx * dx + dy * dy > OSK_DRIDE_LAND_SEARCH_DIST * OSK_DRIDE_LAND_SEARCH_DIST) return 0; /* 3000 u */
    gm_copy(d->land_pos, land_pos);
    d->land_requested = 1;
    d->land_req_timer = OSK_DRIDE_LAND_REQ_TIMER; /* fFlyingMountLandingRequestTimer = 3.0 s */
    d->phase = OSK_DRIDE_LANDING;
    d->phase_t = 0.f;
    d->rev++;
    return 1;
}

int osk_dragon_ride_fast_travel(OskDragonRideState *d, const f32 dest_pos[3], f32 dest_heading) {
    if (!d || !d->active || !dest_pos || !finite3(dest_pos)) return 0;
    d->phase = OSK_DRIDE_FAST_TRAVEL;
    gm_copy(d->orbit_center, dest_pos);
    d->pos[0] = dest_pos[0];
    d->pos[1] = dest_pos[1];
    d->pos[2] = dest_pos[2] + OSK_DRIDE_ORBIT_ALT;
    d->heading = wrap_pi(isfinite(dest_heading) ? dest_heading : 0.f);
    d->orbit_angle = d->heading;
    d->phase = OSK_DRIDE_ORBIT;
    d->phase_t = 0.f;
    d->rev++;
    return 1;
}

void osk_dragon_ride_update(OskDragonRideState *d, f32 dt, f32 out_rider_pos[3]) {
    if (!d || !d->active || !(dt > 0.f) || !isfinite(dt)) return;
    if (dt > 0.1f) dt = 0.1f;
    d->phase_t += dt;
    switch ((OskDragonRidePhase)d->phase) {
    case OSK_DRIDE_MOUNTING:
        if (d->phase_t >= 1.0f) {
            d->phase = OSK_DRIDE_TAKEOFF;
            d->phase_t = 0.f;
        }
        break;
    case OSK_DRIDE_TAKEOFF: {
        const f32 target_z = d->orbit_center[2] + OSK_DRIDE_ORBIT_ALT;
        d->pos[2] += 450.f * dt;
        d->pos[0] += sinf(d->heading) * 320.f * dt;
        d->pos[1] += cosf(d->heading) * 320.f * dt;
        if (d->pos[2] >= target_z) {
            d->pos[2] = target_z;
            d->phase = OSK_DRIDE_ORBIT;
            d->phase_t = 0.f;
        }
        break;
    }
    case OSK_DRIDE_ORBIT: {
        d->orbit_angle = wrap_pi(d->orbit_angle + 0.45f * dt);
        d->pos[0] = d->orbit_center[0] + sinf(d->orbit_angle) * OSK_DRIDE_ORBIT_RADIUS;
        d->pos[1] = d->orbit_center[1] + cosf(d->orbit_angle) * OSK_DRIDE_ORBIT_RADIUS;
        d->pos[2] = d->orbit_center[2] + OSK_DRIDE_ORBIT_ALT;
        d->heading = wrap_pi(d->orbit_angle + 1.5707963f);
        break;
    }
    case OSK_DRIDE_ATTACK_TARGET: {
        /* Dive/strafe pass toward locked target, then return to orbit */
        const f32 dx = d->target_pos[0] - d->pos[0], dy = d->target_pos[1] - d->pos[1];
        const f32 dz = (d->target_pos[2] + 320.f) - d->pos[2];
        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > 280.f && d->phase_t < 4.5f) {
            const f32 spd = 650.f * dt;
            d->pos[0] += (dx / dist) * spd;
            d->pos[1] += (dy / dist) * spd;
            d->pos[2] += (dz / dist) * spd;
            d->heading = atan2f(dx, dy);
        } else {
            d->attack_ordered = 0;
            d->phase = OSK_DRIDE_ORBIT;
            d->phase_t = 0.f;
        }
        break;
    }
    case OSK_DRIDE_LANDING: {
        if (d->land_req_timer > 0.f) {
            d->land_req_timer -= dt;
            if (d->land_req_timer < 0.f) d->land_req_timer = 0.f;
        }
        const f32 dx = d->land_pos[0] - d->pos[0], dy = d->land_pos[1] - d->pos[1], dz = d->land_pos[2] - d->pos[2];
        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > 32.f) {
            const f32 step = gm_minf(dist, 550.f * dt);
            d->pos[0] += (dx / dist) * step;
            d->pos[1] += (dy / dist) * step;
            d->pos[2] += (dz / dist) * step;
            if (dx * dx + dy * dy > 16.f) d->heading = atan2f(dx, dy);
        } else {
            gm_copy(d->pos, d->land_pos);
            d->land_requested = 0;
        }
        break;
    }
    default:
        break;
    }
    if (out_rider_pos) {
        out_rider_pos[0] = d->pos[0];
        out_rider_pos[1] = d->pos[1];
        out_rider_pos[2] = d->pos[2] + 128.f; /* neck saddle height */
    }
    d->rev++;
}

int osk_dragon_ride_dismount(OskDragonRideState *d, f32 out_pos[3]) {
    if (!d || !d->active) return 0;
    /* Allow dismount once landed (or during mounting) */
    if (d->phase != OSK_DRIDE_LANDING && d->phase != OSK_DRIDE_MOUNTING) return 0;
    if (d->phase == OSK_DRIDE_LANDING && d->land_requested) return 0;
    if (out_pos) {
        out_pos[0] = d->pos[0] - cosf(d->heading) * 96.f;
        out_pos[1] = d->pos[1] + sinf(d->heading) * 96.f;
        out_pos[2] = d->pos[2];
    }
    d->active = 0;
    d->phase = OSK_DRIDE_NONE;
    d->dragon_ref = 0u;
    d->rev++;
    return 1;
}
