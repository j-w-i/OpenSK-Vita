#include "game/player.h"

#include <math.h>
#include <string.h>

#include "game/game_math.h"

void osk_player_init(OskPlayer *p, const OskGameSettings *s, const f32 pos[3], f32 heading) {
    memset(p, 0, sizeof(*p));
    p->settings = s;
    p->height_scale = 1.0f;
    p->breath = (s && s->breath_max > 0.f) ? s->breath_max : 20.0f;
    osk_player_place(p, pos, heading);
}

void osk_player_set_height_scale(OskPlayer *p, f32 scale) {
    if (!p || !isfinite(scale)) return;
    p->height_scale = gm_clampf(scale, 0.5f, 2.0f);
    p->blk_valid = 0;
}

void osk_player_place(OskPlayer *p, const f32 pos[3], f32 heading) {
    gm_copy(p->pos, pos);
    gm_copy(p->prev_pos, pos);
    gm_set(p->vel, 0, 0, 0);
    p->heading = p->view_yaw = heading;
    p->accumulator = 0;
    p->fall_peak_z = pos[2];
    p->air_steps = p->stuck_steps = 0;
    p->grounded = 0;
    p->in_jump = p->falling = p->flung = 0;
    p->last_land_vz = 0.f;
    p->jump_cd = 0.f;
    p->swimming = 0;
    p->underwater = 0;
    p->water_depth = 0.f;
    p->submersion = 0.f;
    p->drown_damage = 0.f;
    p->breath = (p->settings && p->settings->breath_max > 0.f) ? p->settings->breath_max : 20.0f;
    p->wedged = p->steep = p->steep_short = 0;
    gm_set(p->ground_n, 0, 0, 1.f);
    p->sink = p->prev_sink = 0.f;
    p->blk_valid = 0;
    p->ground_owner = OSK_COL_OWNER_NONE;
    gm_set(p->platform_delta, 0, 0, 0);
    p->dash_t = 0.f; /* T-QUEST6: a teleport ends a dash */
}

OskCapsule osk_player_capsule(const OskPlayer *p) {
    const OskGameSettings *s = p->settings;
    OskCapsule c = { s->radius, (p->sneaking ? s->sneak_height : s->height) * p->height_scale };
    c.height = gm_maxf(c.height, 2.0f * c.radius);
    return c;
}

f32 osk_player_eye_height(const OskPlayer *p) {
    const OskGameSettings *s = p->settings;
    if (p->seat_eye[2] > 0.f) return p->seat_eye[2];
    return (p->sneaking ? s->sneak_eye_height : s->eye_height) * p->height_scale;
}

void osk_player_render_pos(const OskPlayer *p, f32 out[3]) {
    f32 a = gm_clampf(p->accumulator / OSK_PLAYER_STEP_DT, 0, 1), d[3];
    gm_sub(d, p->pos, p->prev_pos);
    gm_madd(out, p->prev_pos, d, a);
    out[2] -= p->prev_sink + (p->sink - p->prev_sink) * a;
}

static void blockers_clip(OskPlayer *p, const OskCapsule *cap, f32 move[3]);

/* Stick as (right, forward), deadzone removed; returns magnitude 0..1. */
static f32 move_stick(const OskGameSettings *s, const OskInput *in, f32 *right, f32 *fwd) {
    f32 x = in->lx, y = s->stick_y_down_positive ? -in->ly : in->ly;
    f32 m = sqrtf(x * x + y * y);
    if (!(m > s->stick_deadzone)) { /* also rejects NaN */
        *right = *fwd = 0;
        return 0;
    }
    *right = x / m;
    *fwd = y / m;
    return gm_minf((m - s->stick_deadzone) / (1.0f - s->stick_deadzone), 1.0f);
}

static f32 directional_speed(const OskMoveSpeeds *m, f32 right, f32 fwd, int run) {
    f32 sx = right >= 0 ? (run ? m->right_run : m->right_walk) : (run ? m->left_run : m->left_walk);
    f32 sy = fwd >= 0 ? (run ? m->forward_run : m->forward_walk) : (run ? m->back_run : m->back_walk);
    if (sx <= 0) return sy * fabsf(fwd);
    if (sy <= 0) return sx * fabsf(right);
    f32 a = right / sx, b = fwd / sy; /* elliptical blend between the two axis speeds */
    return 1.0f / sqrtf(a * a + b * b);
}

/* Which movement type counts when several hold: the graphs' iState priorities (block 15, bow with Ranger 14, bow 13,
 * sneaking 12, attack 8 and 9, what is held 2 to 5), but Ranger's while sneaking is sneaking (22). */
OskMoveType osk_player_move_type(const OskPlayer *p) {
    if (p->swimming) return OSK_MOVE_SWIM;
    if (p->blocking) return p->perk_block_runner ? OSK_MOVE_BLOCK_RUNNER : OSK_MOVE_BLOCK;
    if (p->bow_drawn) return !p->perk_ranger ? OSK_MOVE_BOW : p->sneaking ? OSK_MOVE_SNEAK : OSK_MOVE_BOW_RANGER;
    if (p->sneaking) return OSK_MOVE_SNEAK;
    if (p->attacking) return p->attacking == 2 ? OSK_MOVE_ATTACK_2H : OSK_MOVE_ATTACK;
    return p->weapon_drawn && p->holds ? (OskMoveType)p->holds : OSK_MOVE_DEFAULT;
}

static void desired_velocity(OskPlayer *p, const OskInput *in, f32 out[2]) {
    const OskGameSettings *s = p->settings;
    out[0] = out[1] = 0;
    p->sprinting = 0;
    /* Keep body facing synchronized with view yaw even when standing still (1st person / turning in place),
     * so blocking facing checks, melee swings, and arrow spawns match where the player looks. */
    if (!p->lock_heading && !p->free_look) p->heading = p->view_yaw;
    if (!in) return;
    if (p->driven && !p->swimming) {
        if (!p->lock_heading) p->heading = p->view_yaw;
        const f32 cy = cosf(p->view_yaw), sy = sinf(p->view_yaw);
        out[0] = sy * p->drive[1] + cy * p->drive[0], out[1] = cy * p->drive[1] - sy * p->drive[0];
        return;
    }
    f32 right, fwd;
    f32 mag = move_stick(s, in, &right, &fwd);
    if (mag <= 0) return;
    int walk = p->overencumbered || p->dragging || mag < s->walk_tilt || (in->buttons & s->btn_walk);
    OskMoveType type = osk_player_move_type(p);
    int can_sprint = !p->overencumbered && !walk && !p->attacking && !p->bow_drawn &&
                     (!p->blocking || p->perk_shield_charge);
    if (!p->swimming && !p->sneaking && can_sprint && (in->buttons & s->btn_sprint) && fwd > 0.7f) {
        type = OSK_MOVE_SPRINT;
        p->sprinting = 1;
    }
    f32 mult = s->speed_mult * (p->move_mult > 0.f ? p->move_mult : 1.0f);
    if (p->equip_weight > 0.f) { /* 0x59afb0 */
        const f32 lo = s->encum_weight_min, hi = s->encum_weight_max, e = p->weapon_drawn ? s->encum_effect : s->encum_effect_no_weapon;
        if (hi > lo) mult *= gm_maxf(0.f, 1.0f - e * gm_clampf((p->equip_weight - lo) / (hi - lo), 0.f, 1.f));
    }
    const OskMoveSpeeds *m = p->form && !p->swimming ? &p->form[p->sprinting] : &s->move[type];
    f32 speed = directional_speed(m, right, fwd, !walk) * mult;
    f32 cy = cosf(p->view_yaw), sy = sinf(p->view_yaw);
    /* yaw 0 faces +Y, positive turns towards +X */
    out[0] = (sy * fwd + cy * right) * speed;
    out[1] = (cy * fwd - sy * right) * speed;
    if (!p->lock_heading) p->heading = p->view_yaw;
}

static void approach_velocity(f32 vel[3], const f32 target[2], f32 rate, f32 dt) {
    f32 dx = target[0] - vel[0], dy = target[1] - vel[1];
    f32 d = sqrtf(dx * dx + dy * dy), step = rate * dt;
    if (d <= step) {
        vel[0] = target[0];
        vel[1] = target[1];
    } else {
        vel[0] += dx / d * step;
        vel[1] += dy / d * step;
    }
}

static int walkable_hit(const OskSweepHit *h, f32 walk_cos) {
    return h->normal[2] >= walk_cos || (h->face_normal[2] >= walk_cos && h->normal[2] > 0.01f);
}

/* A short face steeper than one can walk, in ground that is not. The original stops at a hillside of 47.6 degrees, but
 * walks up the worn ramps of the Nordic ruins (Kilkreath's NorPitWallFrontStairs01: faces of up to 52 degrees, a hand's
 * length each) and out of Hob's Fall Cave by a face of 55 degrees that is 48 units long, between 40 degrees below and 31
 * above it; a rock in Blind Cliff Cave with 55 degrees over the same length, but 35 below and 42 above, stops it. What
 * tells them apart is the ground over 96 units with the face in its middle: 46 degrees there, 50 here. So that has to be
 * no steeper than can be walked (and a hair), and walkable where the face ends. */
#define BUMP_REACH 48.f
#define BUMP_STEP 12.f
/* How far the face goes on from its point p along (ux, uy), and the height there; below 0 = further than BUMP_REACH, or it ends in a wall or a drop */
static f32 bump_end(const OskCollisionWorld *w, const f32 p[3], f32 ux, f32 uy, f32 walk_cos, f32 *z) {
    const f32 dn[3] = { 0, 0, -1.f }, slack = 2.f * BUMP_STEP;
    *z = p[2];
    for (f32 d = BUMP_STEP; d <= BUMP_REACH; d += BUMP_STEP) {
        const f32 o[3] = { p[0] + ux * d, p[1] + uy * d, *z + slack };
        OskRayHit h;
        if (!osk_collision_raycast(w, o, dn, 2.f * slack, &h)) return -1.f;
        *z = h.point[2];
        if (h.normal[2] >= walk_cos) return d;
        if (h.normal[2] < 0.5f) return -1.f;
    }
    return -1.f;
}
static int bump_hit(const OskCollisionWorld *w, const OskSweepHit *h, f32 walk_cos) {
    const f32 fx = h->face_normal[0], fy = h->face_normal[1], l = sqrtf(fx * fx + fy * fy), dn[3] = { 0, 0, -1.f }, up[3] = { 0, 0, 1.f };
    if (h->normal[2] <= 0.01f || h->face_normal[2] < 0.5f || l < 0.1f) return 0;
    const f32 ux = -fx / l, uy = -fy / l, tan_walk = sqrtf(1.f - walk_cos * walk_cos) / walk_cos;
    f32 za, zb;
    const f32 a = bump_end(w, h->point, ux, uy, walk_cos, &za), b = a > 0.f ? bump_end(w, h->point, -ux, -uy, walk_cos, &zb) : -1.f;
    if (b < 0.f) return 0;
    const f32 mid = 0.5f * (a - b), oa[3] = { h->point[0] + ux * a, h->point[1] + uy * a, za + 2.f };
    OskRayHit r;
    if (osk_collision_raycast(w, oa, up, 64.f, &r)) return 0; /* (no room up there) */
    /* the ground at both ends of the 96 units */
    const f32 fa = mid + BUMP_REACH, fb = mid - BUMP_REACH;
    const f32 ta[3] = { h->point[0] + ux * fa, h->point[1] + uy * fa, za + (fa - a) * tan_walk + 24.f }, tb[3] = { h->point[0] + ux * fb, h->point[1] + uy * fb, zb + 24.f };
    if (osk_collision_raycast(w, ta, dn, 120.f, &r)) za = r.point[2]; /* (a hole, a drop: the end of the face stands for it) */
    if (osk_collision_raycast(w, tb, dn, 120.f, &r)) zb = r.point[2];
    return za - zb <= 2.f * BUMP_REACH * tan_walk * 1.025f;
}

/* A capsule coming down on the lip of a step touches the edge its tread and riser share, and the sweep names either face.
 * When it names the riser, look at what lies just past it: a tread is ground like any other (the spiral stairs of Helgen's
 * tower, whose risers lean, could not be climbed at all). */
static int ground_hit(const OskCollisionWorld *w, const OskSweepHit *h, f32 walk_cos) {
    if (walkable_hit(h, walk_cos)) return 1;
    const f32 fx = h->face_normal[0], fy = h->face_normal[1], l = sqrtf(fx * fx + fy * fy);
    if (h->normal[2] <= 0.01f || l < 0.1f) return 0;
    if (bump_hit(w, h, walk_cos)) return 1;
    const f32 o[3] = { h->point[0] - fx / l * 2.f, h->point[1] - fy / l * 2.f, h->point[2] + 4.f }, dn[3] = { 0, 0, -1.f };
    OskRayHit r;
    return osk_collision_raycast(w, o, dn, 8.f, &r) && r.normal[2] >= walk_cos && r.point[2] > h->point[2] - 2.5f;
}

/* What bears him, as in the original (TESV.exe 0xd632e0): a face too steep to walk up, as far as 78 degrees, is ground he
 * stands on all the same: he doesn't fall down it, he can go down it or along it. Going up it is a wall, and there is no jump from it. */
#define BEAR_COS 0.2f

/* What the probe met bears him: 1 = ground to walk on, 2 = a steep face, 0 = nothing. Its slope is what he goes along next. */
static int stand_on(OskPlayer *p, const OskCollisionWorld *w, const OskSweepHit *h, f32 walk_cos) {
    int walk = walkable_hit(h, walk_cos);
    if (!walk && h->normal[2] > 0.01f) { /* (the edge of a step: see ground_hit) */
        const f32 fx = h->face_normal[0], fy = h->face_normal[1], l = sqrtf(fx * fx + fy * fy);
        const f32 o[3] = { h->point[0] - fx / gm_maxf(l, 0.1f) * 2.f, h->point[1] - fy / gm_maxf(l, 0.1f) * 2.f, h->point[2] + 4.f }, dn[3] = { 0, 0, -1.f };
        OskRayHit r;
        walk = l >= 0.1f && osk_collision_raycast(w, o, dn, 8.f, &r) && r.normal[2] >= walk_cos && r.point[2] > h->point[2] - 2.5f; /* (not the floor below the face) */
    }
    if (!walk && h->normal[2] < BEAR_COS) return 0;
    if (!walk) gm_copy(p->ground_n, h->normal);
    else if (h->face_normal[2] >= walk_cos) gm_copy(p->ground_n, h->face_normal);
    else gm_set(p->ground_n, 0.f, 0.f, 1.f); /* (on a step's edge: its tread) */
    p->ground_owner = h->owner;
    return walk ? 1 : 2;
}

/* The way along the ground: as fast along its slope as on the level, up and down (0xdb8530), so the steeper the less far. Up a
 * steep face as slowly, but level: the face is a wall, along which he goes. */
static void along_ground(const OskPlayer *p, const f32 move[3], f32 out[3]) {
    const f32 *n = p->ground_n, l2 = move[0] * move[0] + move[1] * move[1];
    gm_set(out, move[0], move[1], 0.f);
    if (n[2] < BEAR_COS || l2 <= 0.f) return;
    const f32 dz = -(n[0] * move[0] + n[1] * move[1]) / n[2];
    const f32 k = 1.f / sqrtf(1.f + dz * dz / l2);
    gm_set(out, move[0] * k, move[1] * k, p->steep && dz > 0.f ? 0.f : dz * k);
}

/* A step up whose landing names the top edge of a riser with no tread behind it (a thin sill or a fence-like lip:
 * the one-sided threshold of Solitude's gate under the windmill, 21 units), a ridge too steep to stand on (the roofed
 * top of a Dwemer wall 15 units over Blackreach's stair landing, MQ205 80), or a bevelled edge (a Dwemer bridge's deck,
 * 18 units over the landing before the Tower of Mzark, its rim cut at 54 degrees): what lies past it, just behind the
 * edge or a body's width on, is floor, no lower than `floor_min_z`. Walkable ground there makes it a step like any
 * other. */
static int lip_hit(const OskCollisionWorld *w, const OskSweepHit *h, const f32 at[3], f32 walk_cos, f32 floor_min_z, f32 top_z, f32 step_z, f32 radius) {
    const f32 fx = h->face_normal[0], fy = h->face_normal[1], l = sqrtf(fx * fx + fy * fy), dn[3] = { 0, 0, -1.f }, up[3] = { 0, 0, 1.f };
    if (h->normal[2] <= 0.01f || l < 0.5f || h->point[2] - floor_min_z < 1.f) return 0;
    OskRayHit r;
    if (l >= 0.9f) { /* a riser near upright: just behind its top edge */
        const f32 o[3] = { h->point[0] - fx / l * 2.f, h->point[1] - fy / l * 2.f, h->point[2] + 4.f };
        const f32 c[3] = { h->point[0] + fx / l * 2.f, h->point[1] + fy / l * 2.f, o[2] }, in[3] = { -fx / l, -fy / l, 0.f };
        if (osk_collision_raycast(w, o, dn, o[2] - floor_min_z, &r) && r.normal[2] >= walk_cos &&
            !osk_collision_raycast(w, c, in, 4.f, &r)) return 1; /* (it does end there: a wall that leans has the floor below it too) */
    }
    /* a body's width on, from as high as a step goes: a level floor there (a deck, a landing: not a rock's next
     * facet, which took him up a boulder by the road to Ivarstead he never came down from, MQ105 10), no higher than
     * `step_z` (rubble of 31 units in Bleak Falls Barrow, its rim at 67 degrees: the original goes up it, and stops where it is 38), and nothing just
     * over that spot (from under a slope too steep to walk, rising on past the step's height, the floor beneath it would
     * answer), nor between it and him (the floor goes on under a wall that leans) */
    const f32 o[3] = { h->point[0] - fx / l * radius, h->point[1] - fy / l * radius, top_z + 4.f };
    if (osk_collision_raycast(w, o, up, 64.f, &r) || !osk_collision_raycast(w, o, dn, o[2] - floor_min_z, &r) ||
        r.normal[2] < 0.97f || r.terrain || r.point[2] > step_z) return 0;
    const f32 c[3] = { at[0], at[1], o[2] };
    f32 d[3];
    gm_sub(d, o, c);
    const f32 far = gm_normalize(d, d);
    return far < 1e-3f || !osk_collision_raycast(w, c, d, far, &r);
}

static void set_grounded(OskPlayer *p) {
    if (!p->grounded && p->air_steps > 2) {
        p->landed = 1;
        p->last_fall_height = gm_maxf(0, p->fall_peak_z - p->pos[2]);
        p->last_land_vz = p->vel[2];
        /* fJumpAnimDelay follows a jump's landing (or a real fall: higher than a stair step can take), not every
         * step off a kerb or a stair edge, which used to lock the jump button for 0.75 s after walking down stairs */
        const f32 step = p->settings && p->settings->step_height > 0.f ? p->settings->step_height : 40.f;
        if ((p->in_jump || p->last_fall_height > 2.f * step) && p->settings && p->settings->jump_delay > 0.f &&
            p->jump_cd < p->settings->jump_delay)
            p->jump_cd = p->settings->jump_delay;
    }
    if (!p->grounded) p->steep_short = 0;
    p->grounded = 1;
    p->in_jump = p->falling = p->flung = 0;
    p->wedged = p->steep = 0;
    p->vel[2] = 0;
    p->air_steps = p->stuck_steps = 0;
    p->fall_peak_z = p->pos[2];
}

/* No jump from a face too steep to walk up (JumpHandler, 0x7718d7, asks for the mark that only ground to walk on and steps set);
 * but from a short one that he walks over, and out of a cleft that holds him. */
static int can_jump(const OskPlayer *p, const OskCollisionWorld *w, f32 walk_cos) {
    if (!p->steep || p->wedged) return 1;
    const OskCapsule cap = osk_player_capsule(p);
    OskSweepHit h;
    return osk_collision_ground_probe(w, &cap, p->pos, 2.f, p->settings->skin, &h) && ground_hit(w, &h, walk_cos);
}

static f32 horizontal_dist2(const f32 a[3], const f32 b[3]) {
    f32 dx = a[0] - b[0], dy = a[1] - b[1];
    return dx * dx + dy * dy;
}

/* Up by at most `step`, on by `move`, down again: taken when that gets further than the flat slide did (to `flat`).
 * `large`: only onto the level top of a thing placed larger than made. */
static int step_up(OskPlayer *p, const OskCollisionWorld *w, const OskCapsule *cap, const f32 start[3], const f32 flat[3],
                   const f32 move[3], f32 walk_cos, f32 step, int large) {
    const OskGameSettings *s = p->settings;
    OskSweepHit h;
    f32 q[3], up[3] = { 0, 0, step }, lift = step;
    gm_copy(q, start);
    if (osk_collision_sweep_capsule(w, cap, q, up, s->skin, &h)) lift *= h.t;
    q[2] += lift;
    osk_collision_move_slide(w, cap, q, move, s->skin, walk_cos, 1, NULL);
    const f32 down = lift + s->step_height;
    if (!(horizontal_dist2(q, start) > horizontal_dist2(flat, start) + 1e-4f) ||
        !osk_collision_ground_probe(w, cap, q, down, s->skin, &h) ||
        !(ground_hit(w, &h, walk_cos) || lip_hit(w, &h, q, walk_cos, start[2] - s->step_height, start[2] + step + s->skin, start[2] + s->step_height, s->radius)) ||
        h.point[2] - start[2] > step + s->skin)
        return 0;
    if (large) {
        const f32 mn[3] = { h.point[0] - 1.f, h.point[1] - 1.f, h.point[2] - 1.f }, mx[3] = { h.point[0] + 1.f, h.point[1] + 1.f, h.point[2] + 1.f };
        if (h.terrain || s->step_height * osk_collision_scale_in(w, mn, mx, h.shape, h.owner) + s->skin < h.point[2] - start[2]) return 0;
        const f32 k = 2.f / sqrtf(gm_maxf(move[0] * move[0] + move[1] * move[1], 1e-6f)), dn[3] = { 0, 0, -1.f },
                  o[3] = { h.point[0] + move[0] * k, h.point[1] + move[1] * k, h.point[2] + 4.f };
        OskRayHit r;
        if (!osk_collision_raycast(w, o, dn, 8.f, &r) || r.normal[2] < 0.97f) return 0;
    }
    q[2] -= down * h.t;
    gm_copy(p->pos, q);
    set_grounded(p);
    p->steep = stand_on(p, w, &h, walk_cos) == 2;
    p->ground_owner = h.owner;
    return 1;
}

/* Stairs placed larger than they were made have steps as much higher (123 of them, up to 1.5 times: the Dwemer ones of
 * Bthardamz's workshop, 34 units, stopped the player for good), so what he steps over grows with the thing's scale. */
#define LARGE_STEP_MAX 38.f

static int large_step_up(OskPlayer *p, const OskCollisionWorld *w, const OskCapsule *cap, const f32 start[3], const f32 flat[3],
                         const f32 move[3], f32 walk_cos) {
    const f32 r = cap->radius + 4.f, step = p->settings->step_height;
    const f32 mn[3] = { start[0] - r, start[1] - r, start[2] + step - 4.f }, mx[3] = { start[0] + r, start[1] + r, start[2] + LARGE_STEP_MAX };
    const f32 large = step * osk_collision_scale_in(w, mn, mx, NULL, 0);
    return large > step * 1.02f && step_up(p, w, cap, start, flat, move, walk_cos, gm_minf(large, gm_maxf(step, LARGE_STEP_MAX)), 1);
}

/* Move on the ground by `move` (horizontal): along its slope, and when something stands in the way (a step, a wall) also try
 * step-up / forward / step-down, keeping whichever gets further.
 * Returns 1 when it ended by snapping to the ground (set_grounded) without a step-up. */
static int ground_move_full(OskPlayer *p, const OskCollisionWorld *w, const f32 move[3], f32 walk_cos) {
    const OskGameSettings *s = p->settings;
    OskCapsule cap = osk_player_capsule(p);
    OskSweepHit h;
    OskSlideResult sl = { 0 };
    f32 start[3], flat[3], along[3];
    int held = 0; /* in a cleft: not even his weight draws him down */
    gm_copy(start, p->pos);
    gm_copy(flat, p->pos);
    along_ground(p, move, along);
    const f32 level[3] = { along[0], along[1], 0.f }, want2 = level[0] * level[0] + level[1] * level[1];
    /* (downhill he goes level and is set down below: along the ground itself every triangle under him stops the slide at once, and
     *  beside a rock its few turns were used up before he had moved at all) */
    const f32 go[3] = { along[0], along[1], gm_maxf(along[2], 0.f) };
    if (want2 > 0) osk_collision_move_slide(w, &cap, flat, go, s->skin, walk_cos, 1, &sl);

    if (want2 > 0 && horizontal_dist2(flat, start) < want2 * (sl.hit_wall ? 0.999f : 0.95f) && /* (bevelled stairs: a slope a hand long) */
        (step_up(p, w, &cap, start, flat, level, walk_cos, s->step_height, 0) || large_step_up(p, w, &cap, start, flat, level, walk_cos)))
        return 0;

    gm_copy(p->pos, flat);
    if (want2 > 0.f) p->steep_short = 0;
    else if (p->steep && !p->steep_short) { /* (a short face he could walk over holds him too: asked once, when he comes to a stand) */
        p->steep_short = 1 + !(osk_collision_ground_probe(w, &cap, p->pos, 2.f, s->skin, &h) && bump_hit(w, &h, walk_cos));
    }
    if (p->steep && (want2 > 0.f ? along[2] < 0.f : p->steep_short == 2)) {
        /* His weight draws him down a steep face, as far as one step's gravity does: a slow creep while he stands */
        const f32 *n = p->ground_n, g = s->gravity * OSK_PLAYER_STEP_DT * OSK_PLAYER_STEP_DT;
        const f32 creep[3] = { g * n[0] * n[2], g * n[1] * n[2], -g * (1.f - n[2] * n[2]) };
        f32 q[3];
        gm_copy(q, p->pos);
        osk_collision_move_slide(w, &cap, q, creep, s->skin, walk_cos, 0, &sl);
        held = gm_minf(q[2] - flat[2] - 0.3f * creep[2], 0.f) == 0.f;
        if (!sl.hit_ground) gm_copy(p->pos, q); /* (else there is ground at its foot, which holds him) */
    }
    /* ground snapping: follow slopes and steps downwards */
    int hit = osk_collision_ground_probe(w, &cap, p->pos, s->step_height, s->skin, &h);
    if (hit) {
        const f32 z = p->pos[2];
        const int on = stand_on(p, w, &h, walk_cos);
        if (on) {
            const u32 stuck = on == 2 && held ? p->stuck_steps + 1u : 0u;
            p->pos[2] = z - s->step_height * h.t;
            set_grounded(p);
            p->steep = on == 2;
            p->stuck_steps = stuck, p->wedged = stuck > 10;
            return 1;
        }
    }
    if (hit && h.t * s->step_height < 1.0f && h.normal[2] < 0.3f) {
        /* It is the wall he touches that the probe met, not what is under him (between a brazier and a bench in Whiterun he
         * stood on the street and fell at once, for ever): down past it, as osk_player's fall goes. */
        OskSlideResult res;
        f32 q[3];
        const f32 down[3] = { 0, 0, -s->step_height };
        gm_copy(q, p->pos);
        osk_collision_move_slide(w, &cap, q, down, s->skin, walk_cos, 0, &res);
        if (res.hit_ground && horizontal_dist2(q, p->pos) < 4.0f) {
            gm_copy(p->pos, q);
            set_grounded(p);
            return 0;
        }
    }
    if (!(p->wedged && hit && s->step_height * h.t < 1.0f && horizontal_dist2(p->pos, start) < 0.01f)) {
        p->wedged = 0;
        p->grounded = 0;
        p->vel[2] = 0;
        p->fall_peak_z = p->pos[2];
    }
    return 0;
}

/* A wedged player (pushing into a prop every substep) repeats the same flat slide, step-up sweep,
 * second slide and ground probe with the same inputs and gets the same "no progress" answer: ~4x
 * the sweeps of free running over the prop's dense triangles (T-A1: HARDWARE game zone 1.65 ->
 * 5.35 ms in the old walk route's wedge). Bit-identical inputs reuse the answer (the queries are
 * deterministic and the world revision catches streaming); near-identical inputs (analogue stick
 * jitter, depenetration noise) reuse it for at most BLK_MAX_AGE substeps before re-checking. */
#define BLK_MAX_AGE 4

static int blk_match(const OskPlayer *p, const OskCollisionWorld *w, const f32 move[3], OskCapsule cap,
                     int *exact) {
    if (!p->blk_valid || p->blk_world != w || p->blk_rev != osk_collision_revision(w) ||
        p->blk_cap[0] != cap.radius || p->blk_cap[1] != cap.height)
        return 0;
    *exact = memcmp(p->pos, p->blk_pos, sizeof(p->pos)) == 0 && memcmp(move, p->blk_move, sizeof(p->blk_move)) == 0;
    if (*exact) return 1;
    f32 dp[3], dm[3];
    gm_sub(dp, p->pos, p->blk_pos);
    gm_sub(dm, move, p->blk_move);
    f32 m2 = p->blk_move[0] * p->blk_move[0] + p->blk_move[1] * p->blk_move[1];
    return p->blk_age < BLK_MAX_AGE && gm_dot(dp, dp) < 1e-4f && gm_dot(dm, dm) < 4e-4f * m2;
}

static void ground_move(OskPlayer *p, const OskCollisionWorld *w, const f32 move[3], f32 walk_cos) {
    OskCapsule cap = osk_player_capsule(p);
    int exact = 0;
    if (move[0] * move[0] + move[1] * move[1] > 0 && blk_match(p, w, move, cap, &exact)) {
        if (exact) gm_copy(p->pos, p->blk_out);
        else p->blk_age++;
        const u8 steep = p->steep;
        set_grounded(p);
        p->steep = steep;
        return;
    }
    f32 start[3];
    gm_copy(start, p->pos);
    int snapped = ground_move_full(p, w, move, walk_cos);
    f32 want2 = move[0] * move[0] + move[1] * move[1];
    p->blk_valid = (u8)(snapped && want2 > 0 && horizontal_dist2(p->pos, start) < 1e-6f &&
                        fabsf(p->pos[2] - start[2]) < 1e-3f);
    if (p->blk_valid) {
        p->blk_age = 0;
        p->blk_world = w;
        p->blk_rev = osk_collision_revision(w);
        p->blk_cap[0] = cap.radius;
        p->blk_cap[1] = cap.height;
        gm_copy(p->blk_pos, start);
        gm_copy(p->blk_move, move);
        gm_copy(p->blk_out, p->pos);
    }
}

/* He is caught: whichever way he steps he stays where he is (in the corner of the Sleeping Giant's bar, against its barrel). */
int osk_player_caught(const OskPlayer *p, const OskCollisionWorld *w, f32 walk_cos) {
    if (!w || !p->grounded || p->swimming) return 0;
    for (int k = 0; k < 8; k++) {
        OskPlayer q = *p;
        const f32 a = 0.7853982f * (f32)k, move[3] = {8.f * sinf(a), 8.f * cosf(a), 0.f};
        ground_move_full(&q, w, move, walk_cos);
        if (horizontal_dist2(q.pos, p->pos) > 1.f) return 0;
    }
    return 1;
}
/* He is held: whichever way he runs, or leaps, he is back within a pace of here (between two urns and the wall behind Namira's
 * table he only rocked up and down). away = the way tried first (radians): against a wall that one says no at once. */
int osk_player_held(const OskPlayer *p, const OskCollisionWorld *w, f32 away) {
    if (!w || p->swimming) return 0;
    for (int jump = 0; jump < 2; jump++)
        for (int k = 0; k < 8; k++) {
            OskPlayer q = *p;
            OskInput in = {0};
            q.view_yaw = q.heading = away + 0.7853982f * (f32)k;
            in.ly = 1.f;
            q.vel[0] = q.vel[1] = 0.f;
            for (int i = 0; i < 24; i++) {
                in.pressed = in.buttons = jump ? p->settings->btn_jump : 0u;
                osk_player_update(&q, &in, 1.f / 30.f, w);
                if (horizontal_dist2(q.pos, p->pos) > 24.f * 24.f) return 0;
            }
        }
    return 1;
}
int osk_player_way_out(OskWayOut *o, const OskPlayer *p, const OskCollisionWorld *w, int steps, f32 far) {
    if (!o->way && !o->step) o->from = *p;
    for (; steps > 0; steps--) {
        if (!o->step) {
            o->q = o->from;
            o->q.view_yaw = o->q.heading = 0.7853982f * (f32)(o->way % 8);
            o->q.vel[0] = o->q.vel[1] = 0.f;
        }
        OskInput in = {0};
        in.ly = 1.f;
        in.pressed = in.buttons = o->way >= 8 ? p->settings->btn_jump : 0u;
        osk_player_update(&o->q, &in, 1.f / 30.f, w);
        if (horizontal_dist2(o->q.pos, o->from.pos) > far * far) return 1;
        if (++o->step < 45) continue;
        o->step = 0;
        if (++o->way == 16) return 0;
    }
    return -1;
}
/* Out of there: to the nearest spot he fits in, on a floor about as high, from which he can go on, and with nothing between.
 * toward = the way the stick points (radians), tried first at each distance. 1 = he stands there now. */
int osk_player_free(OskPlayer *p, const OskCollisionWorld *w, f32 toward, f32 walk_cos) {
    const OskCapsule cap = osk_player_capsule(p);
    for (int ring = 1; w && ring <= 26; ring++)
        for (int k = 0; k < 16; k++) {
            const f32 a = toward + 0.3926991f * (f32)((k + 1) / 2) * (k & 1 ? 1.f : -1.f), r = 6.f * (f32)ring;
            f32 at[3] = {p->pos[0] + r * sinf(a), p->pos[1] + r * cosf(a), p->pos[2] + 10.f};
            f32 fit[3];
            gm_copy(fit, at);
            osk_collision_depenetrate(w, &cap, fit, 0.1f);
            if (horizontal_dist2(fit, at) > 9.f || fabsf(fit[2] - at[2]) > 12.f) continue;
            gm_copy(at, fit);
            if (osk_collision_depenetrate(w, &cap, fit, 0.1f)) continue;
            OskSweepHit h;
            if (!osk_collision_ground_probe(w, &cap, at, 80.f, 0.1f, &h) || h.normal[2] < walk_cos) continue;
            at[2] -= 80.f * h.t;
            int seen = 0;
            for (int e = 0; e < 2; e++) {
                const f32 up = cap.height * (e ? 0.85f : 0.5f), o[3] = {p->pos[0], p->pos[1], p->pos[2] + up};
                f32 d[3] = {at[0] - o[0], at[1] - o[1], at[2] + up - o[2]};
                const f32 l = sqrtf(gm_dot(d, d));
                OskRayHit hit;
                gm_scale(d, d, 1.f / l);
                seen |= !osk_collision_raycast(w, o, d, l, &hit);
            }
            if (!seen) continue;
            OskPlayer q = *p;
            gm_copy(q.pos, at);
            q.blk_valid = 0;
            if (osk_player_caught(&q, w, walk_cos) || osk_player_held(&q, w, a)) continue;
            osk_player_place(p, at, p->heading);
            return 1;
        }
    return 0;
}

static void air_move(OskPlayer *p, const OskCollisionWorld *w, f32 dt, f32 walk_cos) {
    const OskGameSettings *s = p->settings;
    OskCapsule cap = osk_player_capsule(p);
    f32 start_z = p->pos[2];
    f32 horiz[3] = { p->vel[0] * dt, p->vel[1] * dt, 0 };
    if (p->blocker_count) blockers_clip(p, &cap, horiz);
    osk_collision_move_slide(w, &cap, p->pos, horiz, s->skin, walk_cos, 1, NULL);

    /* Rising with gravity itself, so that a jump gets fJumpHeightMin high, and down with 1.35 of it (TESV.exe 0xdb7c00), from the
     * first moment on. Whoever walks off something still has the ground's state while there is ground within 70 units (steps,
     * steep slopes) and is held down to it with 4 times gravity (0xdb8530); with nothing there he falls as after a jump. That was
     * the wrong way round, and one plummeted from Valtheim's bridge (issue #223). */
    f32 grav = s->gravity;
    if (p->vel[2] <= 0.f && s->fall_gravity_mult > 0.f) grav *= s->fall_gravity_mult;
    if (!p->in_jump && !p->falling && s->unsupported_grav_mult > 1.0f) {
        OskSweepHit uh;
        if (osk_collision_ground_probe(w, &cap, p->pos, s->unsupport_cast_length > 0.f ? s->unsupport_cast_length : 70.0f, s->skin, &uh)) grav = s->gravity * s->unsupported_grav_mult;
        else p->falling = 1;
    }
    f32 dz = p->vel[2] * dt - 0.5f * grav * dt * dt;
    p->vel[2] = gm_maxf(p->vel[2] - grav * dt, -s->max_fall_speed);
    dz = gm_maxf(dz, -s->max_fall_speed * dt);
    f32 vert[3] = { 0, 0, dz };
    OskSlideResult res;
    osk_collision_move_slide(w, &cap, p->pos, vert, s->skin, walk_cos, 0, &res);

    p->air_steps++;
    p->fall_peak_z = gm_maxf(p->fall_peak_z, p->pos[2]);
    if (res.hit_ceiling && p->vel[2] > 0) p->vel[2] = 0;
    if (res.hit_ground && dz <= 0) {
        set_grounded(p);
        gm_set(p->ground_n, 0.f, 0.f, 1.f); /* (the next step looks) */
        return;
    }
    if (dz < 0 && res.hit_wall) {
        /* (come down on a steep face: he stands there, as when he walks onto it) */
        OskSweepHit h;
        if (osk_collision_ground_probe(w, &cap, p->pos, 2.f, s->skin, &h)) {
            const int on = stand_on(p, w, &h, walk_cos);
            if (on) {
                p->pos[2] -= 2.f * h.t;
                set_grounded(p);
                p->steep = on == 2;
                return;
            }
        }
        /* sliding down a steep face keeps accelerating; the projection limits the motion.
         * wedged between steep faces: treat as standing so the player can jump out */
        if (fabsf(p->pos[2] - start_z) < 0.05f) {
            if (++p->stuck_steps > 10) {
                set_grounded(p);
                p->wedged = 1;
            }
        } else {
            p->stuck_steps = 0;
        }
    }
}

void osk_player_set_blockers(OskPlayer *p, const OskBlocker *b, u32 n) {
    p->blockers = n ? b : NULL;
    p->blocker_count = b ? n : 0;
}

/* Blocker k overlaps the capsule's height and is within `reach` of contact: its unit direction from the player (n)
 * and the gap left before the two touch (negative: they overlap). */
static int blocker_near(const OskPlayer *p, const OskCapsule *cap, u32 k, f32 reach, f32 n[2], f32 *gap) {
    const OskBlocker *b = &p->blockers[k];
    if (b->pos[2] > p->pos[2] + cap->height || b->pos[2] + b->height < p->pos[2]) return 0;
    const f32 dx = b->pos[0] - p->pos[0], dy = b->pos[1] - p->pos[1], r = b->radius + cap->radius;
    const f32 d2 = dx * dx + dy * dy;
    if (d2 >= (r + reach) * (r + reach)) return 0;
    const f32 d = sqrtf(d2);
    if (d > 1e-3f) n[0] = dx / d, n[1] = dy / d;
    else n[0] = sinf(p->heading), n[1] = cosf(p->heading); /* on top of each other: he goes back the way he faces */
    *gap = d - r;
    return 1;
}

/* A move stops where it would touch a blocker and keeps the part that goes round it; the velocity into it is gone. */
static void blockers_clip(OskPlayer *p, const OskCapsule *cap, f32 move[3]) {
    for (int pass = 0; pass < 2; pass++) /* (between two of them, the second pass catches what the first slid into) */
        for (u32 k = 0; k < p->blocker_count; k++) {
            const f32 len = sqrtf(move[0] * move[0] + move[1] * move[1]);
            f32 n[2], gap;
            if (!blocker_near(p, cap, k, len + 1.f, n, &gap)) continue;
            const f32 along = move[0] * n[0] + move[1] * n[1], allow = gap > 0.f ? gap : 0.f;
            if (along <= allow) continue;
            move[0] -= n[0] * (along - allow), move[1] -= n[1] * (along - allow);
            const f32 v = p->vel[0] * n[0] + p->vel[1] * n[1];
            if (v > 0.f) p->vel[0] -= n[0] * v, p->vel[1] -= n[1] * v;
        }
}

/* Overlapping a blocker (it walked into him, or both were placed so): pushed out sideways, at most BLOCK_PUSH a
 * substep, through the world's collision. */
#define BLOCK_PUSH 3.0f
static void blockers_push(OskPlayer *p, const OskCollisionWorld *w, const OskCapsule *cap, f32 walk_cos) {
    f32 push[3] = {0.f, 0.f, 0.f};
    for (u32 k = 0; k < p->blocker_count; k++) {
        f32 n[2], gap;
        if (!blocker_near(p, cap, k, 0.f, n, &gap) || gap >= 0.f) continue;
        push[0] += n[0] * gap, push[1] += n[1] * gap; /* (gap < 0: away from it) */
    }
    const f32 l = sqrtf(push[0] * push[0] + push[1] * push[1]);
    if (l < 0.05f) return;
    if (l > BLOCK_PUSH) push[0] *= BLOCK_PUSH / l, push[1] *= BLOCK_PUSH / l;
    osk_collision_move_slide(w, cap, p->pos, push, p->settings->skin, walk_cos, 1, NULL);
}

static int has_headroom(const OskPlayer *p, const OskCollisionWorld *w) {
    const OskGameSettings *s = p->settings;
    OskCapsule low = osk_player_capsule(p); /* currently sneaking */
    f32 rise = s->height * p->height_scale - low.height;
    f32 up[3] = { 0, 0, rise };
    return rise <= 0 || !osk_collision_sweep_capsule(w, &low, p->pos, up, s->skin, NULL);
}

void osk_player_apply_platform_delta(OskPlayer *p, const f32 delta[3]) {
    if (!p || !delta) return;
    if (!isfinite(delta[0]) || !isfinite(delta[1]) || !isfinite(delta[2])) return;
    gm_add(p->platform_delta, p->platform_delta, delta);
}

/* Goes along with the ground: up first (its surface has come up into the feet already: only the head is swept), level, then
 * down. A wall or a ceiling stops him. */
static void platform_carry(OskPlayer *p, const OskCollisionWorld *w, f32 walk_cos) {
    f32 d[3];
    gm_copy(d, p->platform_delta);
    gm_set(p->platform_delta, 0, 0, 0);
    if (!p->grounded || p->swimming || gm_dot(d, d) < 1e-10f) return;
    const f32 skin = p->settings->skin;
    const OskCapsule cap = osk_player_capsule(p);
    OskSweepHit h;
    if (d[2] > 0.f) {
        const OskCapsule head = { cap.radius, 2.f * cap.radius };
        const f32 at[3] = { p->pos[0], p->pos[1], p->pos[2] + cap.height - head.height }, up[3] = { 0, 0, d[2] };
        p->pos[2] += osk_collision_sweep_capsule(w, &head, at, up, skin, &h) ? d[2] * h.t : d[2];
    }
    const f32 level[3] = { d[0], d[1], 0 };
    osk_collision_move_slide(w, &cap, p->pos, level, skin, walk_cos, 1, NULL);
    if (d[2] < 0.f) {
        const f32 down[3] = { 0, 0, d[2] };
        p->pos[2] += osk_collision_sweep_capsule(w, &cap, p->pos, down, skin, &h) ? d[2] * h.t : d[2];
    }
    p->fall_peak_z = p->pos[2];
    p->blk_valid = 0;
}

/* Out of the water: who swims against an edge that ends a step above the surface at most, with room to stand on it, climbs onto
 * it (in the original a swimmer gets onto the ice floes so). Where his feet will stand, or 0. */
#define CLIMB_SPEED 280.f
static int swim_ledge(const OskPlayer *p, const OskCollisionWorld *w, const OskCapsule *cap, f32 water, f32 walk_cos, f32 *z) {
    const OskGameSettings *s = p->settings;
    const f32 v = sqrtf(p->vel[0] * p->vel[0] + p->vel[1] * p->vel[1]), top = water + s->step_height - p->pos[2];
    if (v < 1.f || top <= 0.f) return 0;
    const f32 up[3] = { 0, 0, top + 2.f }, on[3] = { p->vel[0] / v * 16.f, p->vel[1] / v * 16.f, 0 };
    f32 q[3];
    OskSweepHit h;
    gm_copy(q, p->pos);
    if (osk_collision_sweep_capsule(w, cap, q, up, s->skin, &h)) return 0;
    q[2] += up[2];
    osk_collision_move_slide(w, cap, q, on, s->skin, walk_cos, 1, NULL);
    if (horizontal_dist2(q, p->pos) < 8.f * 8.f || !osk_collision_ground_probe(w, cap, q, up[2], s->skin, &h) ||
        !(ground_hit(w, &h, walk_cos) || lip_hit(w, &h, q, walk_cos, p->pos[2], water + s->step_height + s->skin, p->pos[2] + 52.f, s->radius))) return 0;
    *z = h.point[2] + 1.f;
    return h.point[2] > p->pos[2] + s->step_height * 0.5f;
}

/* The original's body ends in a blunt point (0xd1aa60), which comes to within 4 units of a slope right under him; the round end
 * of the capsule stays 10 above one of 44 degrees and 14 above one of 50. So much lower he is drawn. */
#define SINK_MAX 24.f
#define SINK_SPEED 90.f /* units a second */
static void feet_down(OskPlayer *p, const OskCollisionWorld *w) {
    const f32 *n = p->ground_n, r = p->settings->radius;
    f32 want = 0.f;
    p->prev_sink = p->sink;
    if (p->grounded && !p->swimming && n[2] < 0.985f && n[2] >= BEAR_COS) {
        const f32 rest = gm_minf(4.f, 0.5f + 3.5f * sqrtf(1.f - n[2] * n[2]) / n[2]), most = gm_minf(r * (1.f / n[2] - 1.f), SINK_MAX);
        const f32 o[3] = { p->pos[0], p->pos[1], p->pos[2] + r }, dn[3] = { 0, 0, -1.f };
        OskRayHit h;
        if (most > rest && osk_collision_raycast(w, o, dn, r + most + 1.f, &h)) want = gm_clampf(h.distance - r - rest, 0.f, most);
    }
    p->sink += gm_clampf(want - p->sink, -SINK_SPEED * OSK_PLAYER_STEP_DT, SINK_SPEED * OSK_PLAYER_STEP_DT);
}

static void substep(OskPlayer *p, const OskInput *in, const OskCollisionWorld *w) {
    const OskGameSettings *s = p->settings;
    const f32 dt = OSK_PLAYER_STEP_DT;
    const f32 walk_cos = cosf(s->max_slope);
    platform_carry(p, w, walk_cos);
    gm_copy(p->prev_pos, p->pos);

    /* streaming not caught up: hold still rather than fall through the world */
    if (osk_collision_is_blocked_unloaded(w, p->pos[0], p->pos[1])) {
        gm_set(p->vel, 0, 0, 0);
        return;
    }

    u32 pressed = p->pending_pressed;
    p->pending_pressed = 0;
    if (p->swimming) { /* (that button dives; nobody crouches in the water, who did under a low ceiling stops now) */
        if (p->sneaking && has_headroom(p, w)) p->sneaking = 0;
    } else if (pressed & s->btn_sneak) {
        if (!p->sneaking) p->sneaking = 1;
        else if (has_headroom(p, w)) p->sneaking = 0;
    }

    OskCapsule cap = osk_player_capsule(p);
    osk_collision_depenetrate(w, &cap, p->pos, s->skin);
    if (p->blocker_count) blockers_push(p, w, &cap, walk_cos);

    f32 water = 0.f, depth = -1e30f;
    const f32 under = p->swimming && p->water_depth > 0.f ? p->pos[2] + p->water_depth : -1e30f; /* the surface over him */
    int has_water = osk_collision_water_height_in(w, p->pos, under, &water);
    if (has_water) depth = water - p->pos[2];
    p->water_depth = (has_water && depth > 0.f) ? depth : 0.f;
    p->submersion = cap.height > 0.f ? p->water_depth / cap.height : 0.f;
    f32 swim_depth = s->swim_depth * p->height_scale;
    if (p->water_walk && has_water && depth > -8.f && p->swimming) { /* it lifts him out */
        p->pos[2] += gm_minf(gm_maxf(depth, 0.f), 300.f * dt);
        p->fall_peak_z = p->pos[2];
        if (water - p->pos[2] < 1.f) {
            p->swimming = 0;
            p->vel[2] = 0;
            set_grounded(p);
        }
    } else if (!p->swimming && depth > swim_depth) {
        p->swimming = 1;
        p->grounded = 0;
        p->in_jump = p->falling = p->flung = 0;
        /* Only un-sneak on water entry if there is headroom above the capsule. */
        if (p->sneaking && has_headroom(p, w)) p->sneaking = 0;
        cap = osk_player_capsule(p);
    } else if (p->swimming && depth < swim_depth - 8.0f && p->climb_t <= 0.f) {
        p->swimming = 0;
        p->vel[2] = 0;
        p->air_steps = 0;
        p->fall_peak_z = p->pos[2];
    }

    f32 target[2];
    desired_velocity(p, in, target);
    f32 speed2 = target[0] * target[0] + target[1] * target[1];
    f32 rate = p->swimming ? s->ground_accel
             : speed2 > p->vel[0] * p->vel[0] + p->vel[1] * p->vel[1] ? s->ground_accel : s->ground_decel;
    if (p->grounded && speed2 <= 0.f) p->vel[0] = p->vel[1] = 0.f; /* the stick let go: he stands, the very next frame, as in the original */
    else if (p->grounded || p->swimming) approach_velocity(p->vel, target, rate, dt);
    else if (!p->flung) { /* he steers in the air as fast as he runs, and hangs still once the stick is let go (0xdb7c00: fJumpMoveMult of the way each step) */
        const f32 k = 1.f - expf(-s->air_steer * dt);
        p->vel[0] += (target[0] - p->vel[0]) * k, p->vel[1] += (target[1] - p->vel[1]) * k;
    }
    if (p->dash_t > 0.f) { /* T-QUEST6: Whirlwind Sprint owns the horizontal velocity: dash_v for its whole steps, then a stand */
        const int on = p->dash_t > 0.5f * dt;
        p->vel[0] = on ? p->dash_v[0] : 0.f;
        p->vel[1] = on ? p->dash_v[1] : 0.f;
        p->dash_t = on ? gm_maxf(p->dash_t - dt, 0.25f * dt) : 0.f;
    }

    if (p->swimming) {
        /* 3D swimming & diving: pitch steers up/down while moving forward, jump rises, sneak dives;
         * with no vertical input near the surface, float gently at swim_depth. */
        f32 right = 0.f, fwd = 0.f;
        f32 mag = in ? move_stick(s, in, &right, &fwd) : 0.f;
        f32 dz = 0.f;
        int manual_z = 0;
        if (in && (in->buttons & s->btn_jump)) {
            dz = s->swim_rise_speed * dt;
            manual_z = 1;
        } else if (in && (in->buttons & s->btn_sneak)) {
            dz = -s->swim_rise_speed * dt;
            manual_z = 1;
        } else if (mag > 0.f && fabsf(fwd) > 0.1f && fabsf(p->view_pitch) > 0.05f) {
            f32 swim_v = sqrtf(p->vel[0] * p->vel[0] + p->vel[1] * p->vel[1]);
            dz = sinf(p->view_pitch) * swim_v * (fwd >= 0.f ? 1.f : -1.f) * dt;
            manual_z = 1;
        }
        f32 surf_z = water - swim_depth;
        if (p->climb_t > 0.f) { /* on his way up: nothing pulls him down, and he is over as soon as he stands */
            p->climb_t = mag > 0.f ? p->climb_t - dt : 0.f;
            dz = gm_clampf(p->climb_z - p->pos[2], 0.f, CLIMB_SPEED * dt);
        } else if (!manual_z) {
            if (p->pos[2] > surf_z - 16.f) {
                f32 want = surf_z - p->pos[2];
                dz = gm_clampf(want, -s->swim_rise_speed * dt, s->swim_rise_speed * dt);
            }
        } else if (p->pos[2] + dz > surf_z) {
            dz = gm_maxf(0.f, surf_z - p->pos[2]);
        }
        f32 move[3] = { p->vel[0] * dt, p->vel[1] * dt, dz };
        if (p->blocker_count) blockers_clip(p, &cap, move);
        p->vel[2] = dt > 0.f ? dz / dt : 0.f;
        const f32 level[3] = { move[0], move[1], 0.f }, want2 = move[0] * move[0] + move[1] * move[1];
        f32 start[3], slid[3];
        gm_copy(start, p->pos);
        osk_collision_move_slide(w, &cap, p->pos, move, s->skin, walk_cos, 0, NULL);
        gm_copy(slid, p->pos);
        /* what he steps over on foot he gets over in the water too: a pool's stairs and rims start below his feet */
        if (p->climb_t <= 0.f && want2 > 0.f && dz >= 0.f && horizontal_dist2(slid, start) < want2 * 0.999f &&
            (step_up(p, w, &cap, start, slid, level, walk_cos, s->step_height, 0) || large_step_up(p, w, &cap, start, slid, level, walk_cos))) {
            p->grounded = 0; /* how deep it is there tells the next frame whether he stands */
            if (p->pos[2] <= start[2]) gm_copy(p->pos, slid);
        }
        p->fall_peak_z = p->pos[2];
        p->air_steps = 0;
        if (p->climb_t > 0.f) {
            OskSweepHit h;
            if (p->pos[2] >= p->climb_z - 1.f && horizontal_dist2(p->pos, start) > 0.f && osk_collision_ground_probe(w, &cap, p->pos, 4.f, s->skin, &h) && ground_hit(w, &h, walk_cos)) {
                p->climb_t = 0.f;
                p->swimming = 0;
                set_grounded(p);
            }
        } else if (mag > 0.3f && want2 > 1e-4f && horizontal_dist2(p->pos, start) < 0.16f * want2 && p->pos[2] > surf_z - 24.f && swim_ledge(p, w, &cap, water, walk_cos, &p->climb_z)) {
            p->climb_t = 1.f;
        }
    } else {
        if (p->grounded && p->jump_cd > 0.f) p->jump_cd = gm_maxf(0.f, p->jump_cd - dt);
        if (p->grounded && p->jump_cd <= 0.f && (pressed & s->btn_jump) && can_jump(p, w, walk_cos)) {
            /* Skyrim LE: jumping while sneaking keeps sneaking instead of forcing stand-up. */
            p->grounded = 0;
            p->in_jump = 1;
            p->wedged = 0;
            p->jumped = 1;
            p->jump_cd = s->jump_delay > 0.f ? s->jump_delay : 0.f;
            p->vel[2] = sqrtf(2.0f * s->gravity * s->jump_height);
            p->fall_peak_z = p->pos[2];
        }
        if (p->grounded) {
            f32 move[3] = { p->vel[0] * dt, p->vel[1] * dt, 0 }, down[3];
            if (p->blocker_count) blockers_clip(p, &cap, move);
            along_ground(p, move, down);
            ground_move(p, w, move, walk_cos);
            /* Over an edge's corner he comes off it going down already (the original at a run from Valtheim's bridge: 391 units in 0.73 s, 941 in 1.23). */
            if (!p->grounded) p->vel[2] = gm_clampf(down[2] / dt, -0.75f * sqrtf(p->vel[0] * p->vel[0] + p->vel[1] * p->vel[1]), 0.f);
        } else {
            air_move(p, w, dt, walk_cos);
        }
        if (p->water_walk && !(p->jumped && p->vel[2] > 0.f)) { /* the water is ground to him, whatever lies below it */
            f32 top;
            if (osk_collision_water_height_in(w, p->pos, has_water ? water : -1e30f, &top) && p->pos[2] < top && (p->prev_pos[2] > top - 48.f || p->grounded)) {
                p->pos[2] = gm_minf(top, p->pos[2] + (p->prev_pos[2] >= top - 1.f ? 1e30f : 300.f * dt));
                if (!p->grounded) set_grounded(p);
            }
        }
    }

    /* Update post-move water depth, underwater state, breath meter & drowning damage */
    if (osk_collision_water_height_in(w, p->pos, p->swimming && has_water ? water : -1e30f, &water)) {
        f32 d2 = water - p->pos[2];
        p->water_depth = d2 > 0.f ? d2 : 0.f;
        p->submersion = cap.height > 0.f ? p->water_depth / cap.height : 0.f;
        p->underwater = (u8)(d2 >= osk_player_eye_height(p));
    } else {
        p->water_depth = 0.f;
        p->submersion = 0.f;
        p->underwater = 0;
    }
    f32 bmax = s->breath_max > 0.f ? s->breath_max : OSK_SWIM_BREATH_BASE;
    if (p->underwater && !p->waterbreathing) {
        p->breath = gm_maxf(0.f, p->breath - dt);
        if (p->breath <= 0.f) {
            /* Skyrim LE: fActorSwimBreathDamage (0.08) x maximum health per second, so drowning takes 12.5 s at any
             * level (a flat 15 HP/s killed a level-1 character in 7 s and a level-50 one in 30+ s) */
            const f32 dps = p->health_max > 0.f ? s->swim_breath_damage * p->health_max
                                                : (s->drown_dps > 0.f ? s->drown_dps : 15.0f);
            p->drown_damage += dps * dt;
        }
    } else {
        p->breath = gm_minf(bmax, p->breath + bmax * 0.5f * dt);
    }

    if (!p->grounded) p->ground_owner = OSK_COL_OWNER_NONE;

    /* do not walk into cells whose terrain is not resident */
    if (osk_collision_is_blocked_unloaded(w, p->pos[0], p->pos[1])) {
        p->pos[0] = p->prev_pos[0];
        p->pos[1] = p->prev_pos[1];
        p->vel[0] = p->vel[1] = 0;
    }

    /* safety net: the capsule axis is never below the heightfield */
    f32 ground; /* (not in land the game does not draw: a cave mouth or a city's sunken floor lies below it) */
    if (osk_collision_terrain_height(w, p->pos[0], p->pos[1], &ground, NULL) && p->pos[2] < ground - 2.0f &&
        !osk_collision_terrain_hole(w, p->pos[0], p->pos[1])) {
        p->pos[2] = ground + s->skin;
        set_grounded(p);
    }
    feet_down(p, w);
}

void osk_player_dash(OskPlayer *p, f32 heading, f32 speed, f32 seconds) {
    p->dash_v[0] = sinf(heading) * speed;
    p->dash_v[1] = cosf(heading) * speed;
    p->dash_t = seconds > 0.f ? seconds : 0.f;
}

void osk_player_update(OskPlayer *p, const OskInput *input, f32 dt, const OskCollisionWorld *w) {
    p->jumped = p->landed = 0;
    p->last_land_vz = 0.f;
    p->drown_damage = 0.f;
    if (input) p->pending_pressed |= input->pressed;
    if (!(dt > 0)) return;
    p->accumulator += gm_minf(dt, OSK_PLAYER_MAX_SUBSTEPS * OSK_PLAYER_STEP_DT);
    /* the tolerance keeps 1/30 frames at exactly two substeps despite float rounding */
    for (int i = 0; i < OSK_PLAYER_MAX_SUBSTEPS && p->accumulator >= OSK_PLAYER_STEP_DT - 1e-5f; i++) {
        p->accumulator = gm_maxf(0, p->accumulator - OSK_PLAYER_STEP_DT);
        substep(p, input, w);
    }
    if (p->accumulator > OSK_PLAYER_STEP_DT) p->accumulator = 0;
}
