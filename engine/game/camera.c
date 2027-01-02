#include "game/camera.h"

#include <string.h>

#include "game/game_math.h"

void osk_camera_init(OskCamera *c, const OskGameSettings *s, f32 yaw) {
    memset(c, 0, sizeof(*c));
    c->settings = s;
    c->yaw = yaw;
    c->zoom = c->distance = s->third_dist_default;
    c->actor_fade = 1.0f;
}

void osk_camera_basis(const OskCamera *c, f32 forward[3], f32 right[3], f32 up[3]) {
    f32 eff_yaw = c->yaw + (c->mode != OSK_CAMERA_FREE && c->vanity_active ? c->vanity_yaw : 0.f) + (c->mode == OSK_CAMERA_THIRD ? c->orbit : 0.f);
    f32 sy = sinf(eff_yaw), cy = cosf(eff_yaw), sp = sinf(c->pitch), cp = cosf(c->pitch);
    f32 f[3] = { sy * cp, cy * cp, sp };
    f32 r[3] = { cy, -sy, 0 }, u[3];
    gm_cross(u, r, f);
    if (c->roll != 0.f) {
        const f32 cr = cosf(c->roll), sr = sinf(c->roll);
        for (int k = 0; k < 3; k++) {
            const f32 x = r[k], z = u[k];
            r[k] = x * cr - z * sr;
            u[k] = z * cr + x * sr;
        }
    }
    if (forward) gm_copy(forward, f);
    if (right) gm_copy(right, r);
    if (up) gm_copy(up, u);
}

static f32 look_curve(const OskGameSettings *s, f32 v) {
    f32 a = fabsf(v);
    if (!(a > s->stick_deadzone)) return 0;
    a = gm_minf((a - s->stick_deadzone) / (1.0f - s->stick_deadzone), 1.0f);
    a = powf(a, s->look_response);
    return v < 0 ? -a : a;
}

static int has_any_input(const OskGameSettings *s, const OskInput *in) {
    if (!in) return 0;
    if (in->buttons || in->pressed) return 1;
    f32 dz = s ? s->stick_deadzone : 0.2f;
    return fabsf(in->lx) > dz || fabsf(in->ly) > dz || fabsf(in->rx) > dz || fabsf(in->ry) > dz;
}

static void vanity_exit(OskCamera *c) {
    if (!c->vanity_active) return;
    c->vanity_active = 0;
    c->vanity_yaw = 0.f;
    c->mode = (OskCameraMode)c->vanity_saved_mode;
}

void osk_camera_vanity_reset(OskCamera *c, int restore_mode) {
    if (!c) return;
    c->idle_t = 0.f;
    if (c->vanity_active) {
        c->vanity_active = 0;
        c->vanity_yaw = 0.f;
        if (restore_mode && c->mode != OSK_CAMERA_FREE) c->mode = (OskCameraMode)c->vanity_saved_mode;
    }
}

void osk_camera_vanity_tick(OskCamera *c, const OskInput *in, f32 dt) {
    if (!c || !c->settings || c->mode == OSK_CAMERA_FREE) return;
    const OskGameSettings *s = c->settings;
    if (has_any_input(s, in)) {
        c->idle_t = 0.f;
        vanity_exit(c);
        return;
    }
    if (!(dt > 0.f) || !(s->vanity_delay > 0.f)) return;
    c->idle_t += dt;
    if (!c->vanity_active && c->idle_t >= s->vanity_delay) {
        c->vanity_saved_mode = (u8)c->mode;
        c->vanity_active = 1;
        c->vanity_yaw = 0.f;
        c->mode = OSK_CAMERA_THIRD;
    }
    if (c->vanity_active) {
        f32 spd = s->vanity_speed > 0.f ? s->vanity_speed : 0.25f;
        c->vanity_yaw += spd * dt;
        c->vanity_yaw -= floorf((c->vanity_yaw + GM_PI) / (2.f * GM_PI)) * (2.f * GM_PI);
    }
}

#define VIEW_HOLD_S 0.2f /* a tap is shorter: the stick zooms after this long */

/* The view button. Returns 1 while the right stick zooms (up / down) and goes round him (left / right) instead of looking. */
static int view_button(OskCamera *c, const OskInput *in, f32 side, f32 up, f32 dt) {
    const OskGameSettings *s = c->settings;
    if (in->pressed & s->btn_view) {
        c->view_hold_t = 0.f;
        if (c->mode == OSK_CAMERA_FIRST) {
            c->mode = OSK_CAMERA_THIRD;
            c->distance = 0; /* ease out from the head */
            c->view_held = 2;
        } else {
            c->view_held = 1;
        }
    } else if (!(in->buttons & s->btn_view)) {
        if (c->view_held == 1 && c->mode == OSK_CAMERA_THIRD) c->mode = OSK_CAMERA_FIRST, c->distance = 0;
        c->view_held = 0;
    }
    if (!c->view_held || c->mode != OSK_CAMERA_THIRD) return c->orbit = 0.f, 0;
    c->view_hold_t += dt;
    if (c->view_hold_t < VIEW_HOLD_S) return 0;
    if (up != 0.f) {
        c->zoom -= up * s->zoom_speed * dt;
        c->view_held = 2;
    }
    if (side != 0.f) {
        c->orbit = remainderf(c->orbit + side * s->look_speed_x * dt, 2.f * GM_PI);
        c->view_held = 2;
    }
    return 1;
}

void osk_camera_look(OskCamera *c, const OskInput *in, f32 dt) {
    const OskGameSettings *s = c->settings;
    if (!in || !(dt > 0.f)) { /* a menu or a loading screen came up: whatever happens to the button there is not for us */
        osk_camera_view_cancel(c);
        c->orbit = 0.f;
        return;
    }
    if (has_any_input(s, in)) {
        c->idle_t = 0.f;
        vanity_exit(c);
    }
    f32 x = look_curve(s, in->rx);
    f32 y = look_curve(s, s->stick_y_down_positive ? -in->ry : in->ry);
    if (c->mode != OSK_CAMERA_FREE && view_button(c, in, x, y, dt)) x = y = 0;
    if (s->invert_y) y = -y;
    c->yaw += x * s->look_speed_x * dt;
    c->yaw -= floorf((c->yaw + GM_PI) / (2 * GM_PI)) * (2 * GM_PI);
    c->pitch = gm_clampf(c->pitch + y * s->look_speed_y * dt, -s->pitch_limit, s->pitch_limit);

    if (c->mode == OSK_CAMERA_FREE) return;
    if (c->mode == OSK_CAMERA_THIRD) {
        if (in->buttons & s->btn_zoom_in) c->zoom -= s->zoom_speed * dt;
        if (in->buttons & s->btn_zoom_out) c->zoom += s->zoom_speed * dt;
        c->zoom = gm_clampf(c->zoom, s->third_dist_min, s->third_dist_max);
    }
}

/* ------------------------------------------------------------------ shake */
#define SHAKE_YAW 0.018f   /* radians at strength 1 */
#define SHAKE_PITCH 0.022f
#define SHAKE_ROLL 0.012f
#define SHAKE_MAX 0.08f    /* whatever adds up */

static f32 shake_level(const OskCameraShake *k, int i) {
    if (k->s[i].t <= 0.f) return 0.f;
    const f32 r = k->s[i].t / k->s[i].len, age = k->s[i].len - k->s[i].t;
    return k->s[i].strength * r * r * gm_minf(age / 0.04f, 1.f); /* (no jump on the first frame) */
}

void osk_camera_shake_add(OskCamera *c, f32 strength, f32 seconds) {
    if (!(strength > 0.f) || !(seconds > 0.f)) return;
    int at = 0;
    f32 low = 1e9f;
    for (int i = 0; i < OSK_CAMERA_SHAKES; i++) { /* over the one with the least left to give */
        const f32 r = c->shake.s[i].t > 0.f ? c->shake.s[i].t / c->shake.s[i].len : 0.f, v = c->shake.s[i].strength * r * r;
        if (v < low) low = v, at = i;
    }
    strength = gm_minf(strength, 1.f);
    if (low > strength) return;
    c->shake.s[at].strength = strength;
    c->shake.s[at].t = c->shake.s[at].len = seconds;
}

void osk_camera_shake_at(OskCamera *c, const f32 at[3], f32 radius, f32 strength, f32 seconds) {
    f32 d[3];
    gm_sub(d, at, c->pos);
    const f32 r = radius > 0.f ? gm_len(d) / radius : 1.f;
    if (r < 1.f) osk_camera_shake_add(c, strength * (1.f - r), seconds);
}

f32 osk_camera_hit_strength(f32 damage_frac, int heavy, int stagger, int blocked) {
    f32 k = 1.5f * gm_clampf(damage_frac, 0.f, 0.35f);
    if (k < 0.09f) k = 0.f; /* a scratch */
    if (heavy) k += 0.3f;
    if (stagger) k += 0.15f;
    if (blocked) k *= 0.5f;
    return gm_minf(k, 0.8f);
}

void osk_camera_shake_update(OskCamera *c, f32 dt, const f32 extra[3]) {
    OskCameraShake *k = &c->shake;
    if (!(dt > 0.f)) return;
    f32 level = 0.f;
    for (int i = 0; i < OSK_CAMERA_SHAKES; i++) {
        if (k->s[i].t <= 0.f) continue;
        k->s[i].t -= dt;
        level = gm_maxf(level, shake_level(k, i));
    }
    k->clock = level > 0.f ? k->clock + dt : 0.f;
    const f32 t = k->clock; /* 5 to 8 times a second, never in step */
    k->pitch = level * SHAKE_PITCH * (0.7f * sinf(t * 47.f) + 0.3f * sinf(t * 31.f + 1.f));
    k->yaw = level * SHAKE_YAW * (0.7f * sinf(t * 37.f + 2.f) + 0.3f * sinf(t * 53.f));
    k->roll = level * SHAKE_ROLL * sinf(t * 33.f + 4.f);
    if (extra) k->pitch += extra[0], k->yaw += extra[1], k->roll += extra[2];
    k->pitch = gm_clampf(k->pitch, -SHAKE_MAX, SHAKE_MAX);
    k->yaw = gm_clampf(k->yaw, -SHAKE_MAX, SHAKE_MAX);
    k->roll = gm_clampf(k->roll, -SHAKE_MAX, SHAKE_MAX);
}

void osk_camera_shake_stop(OskCamera *c) { memset(&c->shake, 0, sizeof c->shake); }

/* Fraction of `motion` a camera-sized sphere centred on `from` can travel. */
static f32 sphere_cast(const OskCollisionWorld *w, f32 radius, const f32 from[3], const f32 motion[3]) {
    if (!w) return 1.0f;
    OskCapsule cap = { radius, 2 * radius };
    f32 feet[3] = { from[0], from[1], from[2] - radius };
    OskSweepHit h;
    return osk_collision_sweep_capsule(w, &cap, feet, motion, 0.5f, &h) ? h.t : 1.0f;
}

/* The third-person view: over the shoulder of whoever stands at `pivot`, `dist` behind, nearer where a wall is in the way. */
static void behind(OskCamera *c, const f32 pivot[3], f32 side, f32 above, f32 dist, const OskCollisionWorld *w, f32 dt) {
    const OskGameSettings *s = c->settings;
    f32 fwd[3], right[3], up[3];
    osk_camera_basis(c, fwd, right, up);
    f32 off[3];
    gm_scale(off, right, side);
    off[2] += above;
    f32 shoulder[3];
    gm_madd(shoulder, pivot, off, sphere_cast(w, s->camera_radius, pivot, off));

    f32 back[3];
    gm_scale(back, fwd, -dist);
    f32 allowed = dist * sphere_cast(w, s->camera_radius, shoulder, back);
    if (allowed < c->distance) c->distance = allowed; /* pull in at once, never show through walls */
    else c->distance += (allowed - c->distance) * (1.0f - expf(-s->camera_ease_out * dt));
    gm_madd(c->pos, shoulder, fwd, -c->distance);

    /* Close-proximity 3rd-person player actor fade (Skyrim fActorFadeOutLimit = 30, sitting = 45):
     * fades smoothly from 1.0 at 2*limit down to 0.0 at limit so backing into a wall never clips an opaque head. */
    f32 d_vec[3];
    gm_sub(d_vec, c->pos, pivot);
    f32 eff_d = gm_minf(gm_len(d_vec), c->distance);
    f32 limit = c->sitting
        ? (s->actor_fade_sitting > 0.f ? s->actor_fade_sitting : 45.0f)
        : (s->actor_fade_limit > 0.f ? s->actor_fade_limit : 30.0f);
    if (eff_d <= limit) c->actor_fade = 0.0f;
    else if (eff_d >= 2.0f * limit) c->actor_fade = 1.0f;
    else c->actor_fade = (eff_d - limit) / limit;
}

void osk_camera_update(OskCamera *c, const OskPlayer *player, const OskCollisionWorld *w, f32 dt) {
    const OskGameSettings *s = c->settings;
    if (c->mode == OSK_CAMERA_FREE) {
        c->actor_fade = 1.0f;
        return;
    }

    f32 feet[3];
    osk_player_render_pos(player, feet);
    /* smooth the vertical jumps of stair steps; follow directly when airborne or teleported. The slope he walks on is no jump: what
     * it lifts him by goes straight into it (in the original the camera stays 118 to 124 units above the feet on any hillside). */
    if (!c->has_smooth || !player->grounded || fabsf(feet[2] - c->smooth_z) > 2 * s->step_height) {
        c->smooth_z = feet[2];
        c->has_smooth = 1;
    } else {
        const f32 *n = player->ground_n, dx = feet[0] - c->smooth_at[0], dy = feet[1] - c->smooth_at[1], up = feet[2] - c->smooth_at[2];
        if (n[2] > 0.1f) {
            const f32 rise = -(n[0] * dx + n[1] * dy) / n[2];
            if (rise * up > 0.f) c->smooth_z += up > 0.f ? gm_minf(rise, up) : gm_maxf(rise, up);
        }
        c->smooth_z += (feet[2] - c->smooth_z) * (1.0f - expf(-s->step_smooth_rate * dt));
    }
    gm_copy(c->smooth_at, feet);
    f32 pivot[3] = { feet[0], feet[1], c->smooth_z + osk_player_eye_height(player) };
    if (player->seat_eye[2] > 0.f) { /* seated: where the clip has his head */
        const f32 ch = cosf(player->heading), sh = sinf(player->heading);
        pivot[0] += player->seat_eye[0] * ch + player->seat_eye[1] * sh;
        pivot[1] += player->seat_eye[1] * ch - player->seat_eye[0] * sh;
    }

    if (c->mode == OSK_CAMERA_FIRST) {
        gm_copy(c->pos, pivot);
        c->actor_fade = 1.0f;
        c->has_over = 0;
        return;
    }

    const f32 to[3] = {c->combat ? s->combat_x : s->shoulder_x, c->combat ? s->combat_y : 0.f, c->combat ? s->combat_z : s->shoulder_z};
    const f32 k = c->has_over ? gm_minf(1.f, s->dolly_speed * dt) : 1.f;
    for (int i = 0; i < 3; i++) c->over[i] += (to[i] - c->over[i]) * k;
    c->has_over = 1;
    /* looking down on him it is farther away */
    behind(c, pivot, c->over[0], c->over[2], c->zoom - c->over[1] + s->pitch_zoom_out * gm_maxf(0.f, -c->pitch) / (0.5f * GM_PI), w, dt);
}

void osk_camera_ride(OskCamera *c, const f32 pivot[3], f32 side, f32 up, f32 dist, const OskCollisionWorld *w, f32 dt) {
    c->has_smooth = 0;
    behind(c, pivot, side, up, dist, w, dt);
}

void osk_camera_free_move(OskCamera *c, const OskInput *in, f32 dt) {
    const OskGameSettings *s = c->settings;
    if (c->mode != OSK_CAMERA_FREE || !in) return;
    f32 x = look_curve(s, in->lx);
    f32 y = look_curve(s, s->stick_y_down_positive ? -in->ly : in->ly);
    f32 z = ((in->buttons & s->btn_free_up) ? 1.0f : 0) - ((in->buttons & s->btn_free_down) ? 1.0f : 0);
    f32 step = s->free_speed * ((in->buttons & s->btn_free_fast) ? s->free_fast_mult : 1.0f) * dt;
    f32 fwd[3], right[3];
    osk_camera_basis(c, fwd, right, NULL);
    gm_madd(c->pos, c->pos, fwd, y * step);
    gm_madd(c->pos, c->pos, right, x * step);
    c->pos[2] += z * step;
}

void osk_camera_set_head(OskCamera *c, const f32 rot[9], const f32 off[3]) {
    memset(c->head_look, 0, sizeof c->head_look), memset(c->head_pos, 0, sizeof c->head_pos);
    if (!rot || !off || c->mode != OSK_CAMERA_FIRST) return;
    OskCamera base = *c, turned = *c;
    f32 f[3], r[3], u[3], nf[3], nr[3], r0[3], u0[3];
    base.roll = 0.f;
    osk_camera_basis(&base, f, r, u);
    for (int k = 0; k < 3; k++) {
        nr[k] = r[k] * rot[0] + f[k] * rot[3] + u[k] * rot[6];
        nf[k] = r[k] * rot[1] + f[k] * rot[4] + u[k] * rot[7];
        c->head_pos[k] = r[k] * off[0] + f[k] * off[1] + u[k] * off[2];
    }
    turned.yaw = atan2f(nf[0], nf[1]), turned.pitch = asinf(gm_clampf(nf[2], -1.f, 1.f)), turned.roll = 0.f;
    osk_camera_basis(&turned, NULL, r0, u0);
    c->head_look[0] = turned.pitch - c->pitch;
    c->head_look[1] = remainderf(turned.yaw - c->yaw, 6.28318531f);
    c->head_look[2] = atan2f(-gm_dot(nr, u0), gm_dot(nr, r0));
}

void osk_camera_frame_view(const OskCamera *c, OskFrameView *v) {
    const OskGameSettings *s = c->settings;
    f32 f[3], r[3], u[3], pos[3];
    gm_copy(pos, c->pos);
    if (c->mode == OSK_CAMERA_FREE) {
        osk_camera_basis(c, f, r, u);
    } else {
        OskCamera shaken = *c;
        shaken.yaw += c->shake.yaw;
        shaken.pitch += c->shake.pitch;
        shaken.roll += c->shake.roll;
        if (c->mode == OSK_CAMERA_FIRST) {
            shaken.pitch += c->head_look[0], shaken.yaw += c->head_look[1], shaken.roll += c->head_look[2];
            for (int k = 0; k < 3; k++) pos[k] += c->head_pos[k];
        }
        osk_camera_basis(&shaken, f, r, u);
    }

    const f32 view[16] = {
        r[0],  r[1],  r[2],  -gm_dot(r, pos),
        u[0],  u[1],  u[2],  -gm_dot(u, pos),
        -f[0], -f[1], -f[2], gm_dot(f, pos),
        0,     0,     0,     1,
    };
    /* the FOV setting is horizontal at 4:3; wider screens keep the vertical FOV (Hor+).
     * Supports separate 1st-person FOV (fov_1st_4_3) and temporary zoom multiplier (fov_mult, e.g. Eagle Eye). */
    f32 fov_4_3 = (c->mode == OSK_CAMERA_FIRST && s->fov_1st_4_3 > 0.f) ? s->fov_1st_4_3 : s->fov_4_3;
    if (c->fov_mult > 0.05f && c->fov_mult < 2.0f) fov_4_3 *= c->fov_mult;
    f32 tan_y = tanf(fov_4_3 * 0.5f) * 0.75f;
    f32 tan_x = tan_y * s->aspect;
    f32 n = s->z_near, far = s->z_far;
    f32 a, b;
    if (c->depth_zero_to_one) {
        a = far / (n - far);
        b = n * far / (n - far);
    } else {
        a = (far + n) / (n - far);
        b = 2 * far * n / (n - far);
    }
    const f32 proj[16] = {
        1.0f / tan_x, 0,            0,  0,
        0,            1.0f / tan_y, 0,  0,
        0,            0,            a,  b,
        0,            0,            -1, 0,
    };
    memcpy(v->view, view, sizeof(view));
    memcpy(v->proj, proj, sizeof(proj));
    gm_mat4_mul(v->view_proj, proj, view);
    gm_copy(v->cam_pos, pos);
    v->fov_y = 2.0f * atanf(tan_y);
    v->z_near = n;
    v->z_far = far;
}

int osk_camera_activate_ray(const OskCamera *c, const OskPlayer *p, const OskCollisionWorld *w, OskRayHit *hit) {
    f32 fwd[3], eye[3];
    osk_camera_basis(c, fwd, NULL, NULL);
    f32 reach = c->settings->activate_length;
    gm_copy(eye, p->pos);
    eye[2] += osk_player_eye_height(p);
    if (c->mode == OSK_CAMERA_THIRD) {
        /* Aim along the crosshair from the plane of the player's head, but clamp the ray origin so it
         * can never originate inside a wall (either along camera->start or player_eye->start). */
        f32 rel[3], start[3];
        gm_sub(rel, eye, c->pos);
        f32 along = gm_maxf(0.f, gm_dot(rel, fwd));
        gm_madd(start, c->pos, fwd, along);
        OskRayHit wall;
        if (w && along > 1e-3f && osk_collision_raycast(w, c->pos, fwd, along, &wall)) {
            f32 safe = gm_maxf(0.f, wall.distance - 0.5f);
            gm_madd(start, c->pos, fwd, safe);
        } else if (w) {
            f32 side[3];
            gm_sub(side, start, eye);
            f32 slen = gm_len(side);
            if (slen > 1e-3f) {
                f32 sdir[3];
                gm_scale(sdir, side, 1.f / slen);
                if (osk_collision_raycast(w, eye, sdir, slen, &wall)) {
                    f32 safe = gm_maxf(0.f, wall.distance - 0.5f);
                    gm_madd(start, eye, sdir, safe);
                }
            }
        }
        gm_copy(eye, start);
    }
    return osk_collision_raycast(w, eye, fwd, reach, hit);
}
