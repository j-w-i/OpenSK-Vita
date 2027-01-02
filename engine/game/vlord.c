#include "game/vlord.h"

#include <math.h>
#include <string.h>

#define OSK_VLORD_CLIP(id, file, len) file,
const char *const osk_vlord_clip_name[OSK_VLORD_CLIPS] = {
#include "game/vlord_clips.inc.h"
};
#undef OSK_VLORD_CLIP
#define OSK_VLORD_CLIP(id, file, len) len,
const f32 osk_vlord_clip_len[OSK_VLORD_CLIPS] = {
#include "game/vlord_clips.inc.h"
};
#undef OSK_VLORD_CLIP

#include "game/beast_events.inc.h"
#define OSK_VLORD_EVENT(id, at, k, text) {OSK_VLORD_##id, K_##k, at, text},
static const ClipEvent kEvents[] = {
#include "game/vlord_clips.inc.h"
};
#undef OSK_VLORD_EVENT

#define CLIP_LEN(c) osk_vlord_clip_len[c]
#define CLIP_LOOPS(c) osk_vlord_loops(c)
#include "game/beast_parts.inc.h"

/* The blend trees' marks */
#define V_WALK 82.4f
#define V_RUN 351.f
#define V_GLIDE 385.7f
#define V_ATTACK_0 50.f
#define V_ATTACK_1 325.f
#define MIN_SPEED 5.f
#define V_DIRECTIONAL 10.f
#define VZ_FALL (-350.f)
#define DEG 57.29578f
#define TURN_MIN 6.f
#define CHANGE_OVER 8.833f /* transformStop */
#define LIFT_OVER 1.0f     /* 00NextClip */
#define DROP_OVER 1.167f

/* damage, strike angle, stagger, stamina, spell, type, power, knocks */
#define TALONS 0x020059A1u /* DLC1PoisonTalons: its own condition asks for the perk */
static const OskBeastBlow kBlows[5] = {
    [OSK_BEAST_ATK_NONE] = {"", 1.f, 45.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_LEFT] = {"attackStartLeft", 1.f, 45.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_RIGHT] = {"attackStartRight", 1.f, 45.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_LEFT_POWER] = {"attackPowerStartLeft", 1.5f, 45.f, 1.5f, 1.f, TALONS, 0x000914E5u, 1, 0},
    [OSK_BEAST_ATK_RIGHT_POWER] = {"attackPowerStartRight", 1.5f, 45.f, 1.5f, 1.f, TALONS, 0x000914E5u, 1, 0},
};
const OskBeastBlow *osk_vlord_blow(u32 a) { return &kBlows[a < OSK_ARRAY_COUNT(kBlows) ? a : 0]; }

int osk_vlord_loops(u32 c) {
    return c <= OSK_VLORD_RUN_FORWARDLEFT || (c >= OSK_VLORD_TURN_LEFT && c <= OSK_VLORD_COMBAT_TURN_RIGHT) || c == OSK_VLORD_FALL || c == OSK_VLORD_SPRINT ||
           (c >= OSK_VLORD_AIR_IDLE && c <= OSK_VLORD_AIR_RUN_L) || c == OSK_VLORD_AIR_FALL || c == OSK_VLORD_CHARGE_L || c == OSK_VLORD_CHARGE_R ||
           c == OSK_VLORD_STREAM_L || c == OSK_VLORD_STREAM_R;
}

void osk_vlord_begin(OskVlord *v, u32 seed, int change, int air) {
    memset(v, 0, sizeof *v);
    OskBeast *b = &v->b;
    b->rnd = seed | 1u;
    b->fade = b->rate = 1.f;
    v->air = (u8)(air && !change);
    b->state = (u8)(change ? OSK_VLORD_ST_CHANGE : OSK_BEAST_ST_STAND);
    b->clip = (u8)(change ? OSK_VLORD_TRANSFORM : v->air ? OSK_VLORD_AIR_IDLE : OSK_VLORD_IDLE);
    b->t = -1.f; /* (its first step says what the clip says at 0) */
    b->pose.n = 1, b->pose.l[0].clip = b->clip, b->pose.l[0].w = 1.f;
    v->shown = b->pose;
}

/* ---- movement */
static u32 locomotion(OskBeast *b, OskBeastPose *p, f32 w, f32 dt) {
    const f32 v = b->speed > MIN_SPEED ? b->speed : MIN_SPEED, walk = CLIP_LEN(OSK_VLORD_WALK_FORWARD), run = CLIP_LEN(OSK_VLORD_RUN_FORWARD);
    const f32 k = clampf((v - V_WALK) / (V_RUN - V_WALK), 0.f, 1.f);
    const f32 len = v < V_WALK ? walk * V_WALK / v : v > V_RUN ? run * V_RUN / v : walk + (run - walk) * k;
    b->phase += dt / len;
    const f32 ph = b->phase - floorf(b->phase);
    const u32 a = k < 1.f ? eighths(p, OSK_VLORD_WALK_FORWARD, b->vel, ph * walk, w * (1.f - k)) : 0;
    const u32 r = k > 0.f ? eighths(p, OSK_VLORD_RUN_FORWARD, b->vel, ph * run, w * k) : 0;
    return k > 0.5f ? r : a;
}
/* first: ahead; right, back and left follow. */
static u32 quarters(OskBeastPose *p, u32 first, const f32 v[2], f32 t, f32 w) {
    const f32 d = direction(v) * 4.f, k = d - floorf(d);
    const u32 a = (u32)d & 3u, z = (a + 1u) & 3u;
    put(p, first + a, 0, fminf(t, CLIP_LEN(first + a)), w * (1.f - k));
    put(p, first + z, 0, fminf(t, CLIP_LEN(first + z)), w * k);
    return first + (k > 0.5f ? z : a);
}
static void glide(OskBeast *b, OskBeastPose *p, f32 dt) { /* from hanging there to flying, the way it goes */
    const f32 w = clampf(b->speed / V_GLIDE, 0.f, 1.f), len = CLIP_LEN(OSK_VLORD_AIR_RUN_F);
    b->phase += dt / len;
    b->phase -= floorf(b->phase);
    put(p, OSK_VLORD_AIR_COMBAT, 0, b->phase * CLIP_LEN(OSK_VLORD_AIR_COMBAT), 1.f - w);
    (void)quarters(p, OSK_VLORD_AIR_RUN_F, b->vel, b->phase * len, w);
}

/* ---- what it does next */
static void tells(OskBeastEventFn fn, void *user, const char *event) { if (fn) fn(user, OSK_VLORD_EV_SCRIPT, event); }
static f32 ends_at(u32 clip) {
    switch (clip) {
    case OSK_VLORD_STAGGER_SMALL: return CLIP_LEN(clip) - 0.4f;
    case OSK_VLORD_STAGGER_LARGE: return CLIP_LEN(clip) - 0.6f;
    case OSK_VLORD_AIR_STAGGER_SMALL: case OSK_VLORD_AIR_STAGGER_LARGE: return CLIP_LEN(clip) - 0.167f;
    default: break;
    }
    const f32 t = when(clip, K_STOP);
    return t > 0.f ? t : CLIP_LEN(clip);
}
int osk_vlord_free(const OskVlord *v) {
    const u8 s = v->b.state;
    return s == OSK_BEAST_ST_STAND || s == OSK_BEAST_ST_TURN || s == OSK_BEAST_ST_MOVE || s == OSK_BEAST_ST_SPRINT;
}
int osk_vlord_can(const OskVlord *v, u32 wish) {
    const OskBeast *b = &v->b;
    if (!wish || v->air) return 0;
    if (osk_vlord_free(v) || b->state == OSK_BEAST_ST_LAND) return 1;
    if (b->state != OSK_BEAST_ST_ATTACK || b->attack > OSK_BEAST_ATK_RIGHT) return 0;
    const int left = wish == OSK_BEAST_W_LEFT || wish == OSK_BEAST_W_LEFT_POWER;
    if (wish == OSK_BEAST_W_LEFT_POWER || wish == OSK_BEAST_W_RIGHT_POWER) return 1; /* AttackPowerStart_..: out of a swing at once */
    const f32 at = when(b->heard_n ? b->heard_n - 1u : b->clip, left ? K_NEXT_L : K_NEXT_R);
    return at > 0.f && b->t >= at;
}
static void strike(OskVlord *v, u32 wish) {
    OskBeast *b = &v->b;
    const int left = wish == OSK_BEAST_W_LEFT || wish == OSK_BEAST_W_LEFT_POWER || (wish == OSK_BEAST_W_BOTH && b->attack != OSK_BEAST_ATK_LEFT);
    const int power = wish == OSK_BEAST_W_LEFT_POWER || wish == OSK_BEAST_W_RIGHT_POWER;
    leave(b, OSK_BEAST_ST_ATTACK, 0.2f);
    b->heard_n = 0;
    b->attack = (u8)(power ? (left ? OSK_BEAST_ATK_LEFT_POWER : OSK_BEAST_ATK_RIGHT_POWER) : left ? OSK_BEAST_ATK_LEFT : OSK_BEAST_ATK_RIGHT);
    plays(b, power ? (left ? OSK_VLORD_POWER_LEFT : OSK_VLORD_POWER_RIGHT) : left ? OSK_VLORD_ATTACK_LEFT : OSK_VLORD_ATTACK_RIGHT);
    if (power) b->rate = 0.9f, b->t = left ? 0.2f : 0.3f;
}
static u32 at_rest(const OskVlord *v, const OskBeastIn *in) {
    const OskBeast *b = &v->b;
    if (b->speed >= MIN_SPEED) return in->sprint ? OSK_BEAST_ST_SPRINT : OSK_BEAST_ST_MOVE;
    if (v->air) return OSK_BEAST_ST_STAND; /* (it has no clip for turning up there) */
    return fabsf(b->turn) * DEG > (b->state == OSK_BEAST_ST_TURN ? TURN_MIN : 2.f * TURN_MIN) ? OSK_BEAST_ST_TURN : OSK_BEAST_ST_STAND;
}
static void grounds(OskVlord *v, OskBeastEventFn fn, void *user) { v->air = 0, v->lifts = 0; tells(fn, user, "GroundStart"); }
static void decide(OskVlord *v, const OskVlordIn *vi, OskBeastEventFn fn, void *user) {
    OskBeast *b = &v->b;
    const OskBeastIn *in = &vi->b;
    const u8 was = b->state;
    if (was == OSK_BEAST_ST_PAIR) {
        if (b->t >= b->until) leave(b, at_rest(v, in), 0.2f);
        return;
    }
    if (was == OSK_VLORD_ST_CHANGE) {
        if (b->t < CHANGE_OVER) return;
        leave(b, at_rest(v, in), 0.5f);
        grounds(v, fn, user);
        return;
    }
    if (was == OSK_VLORD_ST_BATS) {
        if (b->t < CLIP_LEN(b->clip)) return;
        leave(b, in->grounded ? at_rest(v, in) : OSK_BEAST_ST_FALL, 0.25f);
        if (!in->grounded) plays(b, v->air ? OSK_VLORD_AIR_FALL : OSK_VLORD_FALL);
        tells(fn, user, "BatSprintOff");
        return;
    }
    if (vi->bats && (osk_vlord_free(v) || was == OSK_VLORD_ST_LIFT || was == OSK_VLORD_ST_DROP)) {
        if (was == OSK_VLORD_ST_LIFT) v->air = 1, tells(fn, user, "LevitateStart");
        if (was == OSK_VLORD_ST_DROP) grounds(v, fn, user);
        const u32 q = b->speed > V_DIRECTIONAL ? quarter(b->vel) : 0u;
        leave(b, OSK_VLORD_ST_BATS, 0.1f);
        plays(b, (v->air ? OSK_VLORD_AIR_BATS_F : OSK_VLORD_BATS_F) + q);
        tells(fn, user, "BatSprintOn");
        return;
    }
    if (in->stagger) {
        if (was == OSK_VLORD_ST_LIFT) v->air = 1, tells(fn, user, "LevitateStart");
        if (was == OSK_VLORD_ST_DROP) grounds(v, fn, user);
        leave(b, OSK_BEAST_ST_STAGGER, 0.066f);
        plays(b, (v->air ? OSK_VLORD_AIR_STAGGER_SMALL : OSK_VLORD_STAGGER_SMALL) + (in->stagger > 1));
        return;
    }
    if (was == OSK_VLORD_ST_LIFT) { /* who goes on the way glides at once, the wings still beating (Levitate_Start_Locomotion) */
        const int moves = b->speed >= MIN_SPEED;
        if (!moves && b->t < LIFT_OVER) return;
        v->air = 1;
        if (moves) v->lifts = 1, v->lift_t = b->t;
        leave(b, at_rest(v, in), moves ? 0.5f : 1.f);
        tells(fn, user, "LevitateStart");
        return;
    }
    if (was == OSK_VLORD_ST_DROP) {
        if (b->speed < MIN_SPEED && b->t < DROP_OVER) return;
        leave(b, at_rest(v, in), 0.5f);
        grounds(v, fn, user);
        return;
    }
    if (vi->toggle && osk_vlord_free(v)) {
        if (!v->air) {
            leave(b, OSK_VLORD_ST_LIFT, 0.5f);
            plays(b, OSK_VLORD_LIFT);
            tells(fn, user, "LiftoffStart");
        } else if (b->speed >= MIN_SPEED) { /* LevitationToggleMoving: down in its stride */
            tells(fn, user, "LandStart");
            leave(b, at_rest(v, in), 0.5f);
            grounds(v, fn, user);
        } else {
            leave(b, OSK_VLORD_ST_DROP, 0.5f);
            plays(b, OSK_VLORD_DROP);
            tells(fn, user, "LandStart");
        }
        return;
    }
    if (in->jumped && was != OSK_BEAST_ST_ATTACK && was != OSK_BEAST_ST_STAGGER) {
        leave(b, OSK_BEAST_ST_JUMP, 0.2f);
        plays(b, v->air ? OSK_VLORD_AIR_JUMP : OSK_VLORD_JUMP);
        return;
    }
    if (was == OSK_BEAST_ST_ATTACK || was == OSK_BEAST_ST_STAGGER) {
        if (in->wish && in->ready && osk_vlord_can(v, in->wish)) { strike(v, in->wish); return; }
        if (b->t < ends_at(was == OSK_BEAST_ST_ATTACK && b->heard_n ? b->heard_n - 1u : b->clip)) return;
        leave(b, at_rest(v, in), 0.5f);
        return;
    }
    if (!in->grounded) {
        if (was == OSK_BEAST_ST_JUMP) {
            if (b->t < (v->air ? CLIP_LEN(OSK_VLORD_AIR_JUMP) - 0.2f : 0.233f)) return;
        } else if (was == OSK_BEAST_ST_FALL || in->vz > VZ_FALL) return;
        leave(b, OSK_BEAST_ST_FALL, 0.333f);
        plays(b, v->air ? OSK_VLORD_AIR_FALL : OSK_VLORD_FALL);
        return;
    }
    if (was == OSK_BEAST_ST_JUMP || was == OSK_BEAST_ST_FALL) {
        if (was == OSK_BEAST_ST_JUMP && b->t < 0.1f) return;
        leave(b, OSK_BEAST_ST_LAND, 0.1f);
        plays(b, v->air ? OSK_VLORD_AIR_LAND : OSK_VLORD_LAND);
        return;
    }
    if (in->wish && in->ready && osk_vlord_can(v, in->wish)) { strike(v, in->wish); return; }
    if (was == OSK_BEAST_ST_LAND) {
        if (b->t >= (b->speed > V_DIRECTIONAL ? 0.1f : v->air ? 0.4f : 0.2f)) leave(b, at_rest(v, in), 0.4f);
        return;
    }
    const u32 to = at_rest(v, in);
    if (to != was) leave(b, to, (was == OSK_BEAST_ST_SPRINT || to == OSK_BEAST_ST_SPRINT) ? 0.5f : v->air ? 0.5f : was == OSK_BEAST_ST_TURN || to == OSK_BEAST_ST_TURN ? 0.35f : 0.25f);
}

/* ---- the hands, over all that */
static void hands(OskVlord *v, const OskVlordIn *in, f32 dt) {
    static const u8 kClip[2][4] = {{0, OSK_VLORD_CHARGE_L, OSK_VLORD_STREAM_L, OSK_VLORD_LOOSE_L}, {0, OSK_VLORD_CHARGE_R, OSK_VLORD_STREAM_R, OSK_VLORD_LOOSE_R}};
    const u8 s = v->b.state;
    const int may = v->air && (osk_vlord_free(v) || s == OSK_BEAST_ST_JUMP || s == OSK_BEAST_ST_FALL || s == OSK_BEAST_ST_LAND) && s != OSK_BEAST_ST_SPRINT;
    const int still = s == OSK_BEAST_ST_STAND;
    v->shown = v->b.pose;
    for (int h = 0; h < 2; h++) {
        u32 does = may ? in->hand[h] & 3u : OSK_VLORD_H_NONE;
        if (v->hand[h].does == OSK_VLORD_H_LOOSE && does != OSK_VLORD_H_CHARGE && may && v->hand[h].t < CLIP_LEN(OSK_VLORD_LOOSE_L)) does = OSK_VLORD_H_LOOSE; /* to its end */
        else if (v->hand[h].does == OSK_VLORD_H_LOOSE && does == OSK_VLORD_H_LOOSE) does = OSK_VLORD_H_NONE;
        if (does != v->hand[h].does) {
            v->hand[h].does = (u8)does;
            if (does) v->hand[h].clip = kClip[h][does], v->hand[h].t = 0.f;
        } else v->hand[h].t += dt;
        const f32 to = does ? 1.f : 0.f, k = dt / 0.2f;
        v->hand[h].w += clampf(to - v->hand[h].w, -k, k);
    }
    for (int h = 0; h < 2; h++) {
        const f32 w = v->hand[h].w, other = v->hand[!h].w;
        if (w <= 0.f) continue;
        const u32 c = v->hand[h].clip;
        const f32 t = CLIP_LOOPS(c) ? fmodf(v->hand[h].t, CLIP_LEN(c)) : fminf(v->hand[h].t, CLIP_LEN(c));
        put(&v->shown, c, (int)(h ? OSK_VLORD_RIGHT : OSK_VLORD_LEFT), t, w);
        put(&v->shown, c, (int)(OSK_VLORD_TRUNK | (still ? OSK_VLORD_LEGS : 0u)), t, h && other > 0.f ? w / (w + other) : w); /* the body between them */
    }
}

void osk_vlord_step(OskVlord *v, const OskVlordIn *vi, f32 dt, OskBeastEventFn fn, void *user) {
    OskBeast *b = &v->b;
    const OskBeastIn *in = &vi->b;
    dt = clampf(dt, 0.f, 0.1f);
    const f32 k = fminf(dt * 12.f, 1.f);
    for (int i = 0; i < 2; i++) b->vel[i] += (in->vel[i] - b->vel[i]) * k;
    b->speed = sqrtf(b->vel[0] * b->vel[0] + b->vel[1] * b->vel[1]);
    b->turn += (in->turn - b->turn) * k;
    const u8 was = b->state, stood = b->clip;
    const int began = b->t < 0.f;
    if (began) b->t = 0.f;
    const f32 t_was = b->t;
    decide(v, vi, fn, user);
    const int fresh = began || b->state != was || b->clip != stood || b->t < t_was;
    f32 t0 = fresh ? -1.f : b->t;
    b->t += dt * b->rate;
    fades(b, dt);
    OskBeastPose p;
    p.n = 0;
    const f32 clip_t = fminf(b->t, CLIP_LEN(b->clip));
    switch (b->state) {
    case OSK_BEAST_ST_STAND: {
        const u32 want = v->air ? (in->ready ? OSK_VLORD_AIR_COMBAT : OSK_VLORD_AIR_IDLE) : in->ready ? OSK_VLORD_IDLE_COMBAT : OSK_VLORD_IDLE;
        if (fresh && b->clip != want) plays(b, want), t0 = -1.f;
        else if (b->clip == OSK_VLORD_READY && b->t < CLIP_LEN(OSK_VLORD_READY) && in->ready) {} /* the claws come out */
        else if (b->clip != want) {
            const int claws = !v->air && in->ready && b->clip == OSK_VLORD_IDLE;
            leave(b, OSK_BEAST_ST_STAND, claws ? 0.2f : 0.5f);
            plays(b, claws ? OSK_VLORD_READY : want);
            t0 = -1.f;
        } else if (b->t >= CLIP_LEN(b->clip)) b->t -= CLIP_LEN(b->clip), t0 = -1.f;
        say(b->clip, t0, b->t, 0.f, fn, user);
        put(&p, b->clip, 0, fminf(b->t, CLIP_LEN(b->clip)), 1.f);
        break;
    }
    case OSK_BEAST_ST_TURN: {
        const f32 rate = clampf(fabsf(b->turn) * DEG, TURN_MIN, 360.f), ph0 = b->phase;
        const u32 c = (in->ready ? OSK_VLORD_COMBAT_TURN_LEFT : OSK_VLORD_TURN_LEFT) + (b->turn >= 0.f);
        b->phase += dt * fminf(rate / 60.f, 3.f) * 0.5f; /* sixty degrees a second for two seconds: a hundred and twenty a round */
        steps(b, c, ph0, fn, user);
        put(&p, c, 0, b->phase * CLIP_LEN(c), 1.f);
        break;
    }
    case OSK_BEAST_ST_MOVE: {
        if (v->air) { glide(b, &p, dt); break; }
        const f32 ph0 = b->phase;
        steps(b, locomotion(b, &p, 1.f, dt), ph0, fn, user);
        break;
    }
    case OSK_BEAST_ST_SPRINT: {
        const f32 ph0 = b->phase;
        b->phase += dt / CLIP_LEN(OSK_VLORD_SPRINT);
        steps(b, OSK_VLORD_SPRINT, ph0, fn, user);
        put(&p, OSK_VLORD_SPRINT, 0, b->phase * CLIP_LEN(OSK_VLORD_SPRINT), 1.f);
        break;
    }
    case OSK_BEAST_ST_ATTACK: {
        u32 heard = b->clip;
        if (b->attack <= OSK_BEAST_ATK_RIGHT) {
            const f32 stand = 1.f - clampf((b->speed - V_ATTACK_0) / (V_ATTACK_1 - V_ATTACK_0), 0.f, 1.f);
            put(&p, b->clip, 0, clip_t, stand);
            const u32 r = stand < 1.f ? quarters(&p, b->attack == OSK_BEAST_ATK_LEFT ? OSK_VLORD_RUN_ATTACK_LEFT_F : OSK_VLORD_RUN_ATTACK_RIGHT_F, b->vel, b->t, 1.f - stand) : heard;
            if (!b->heard_n || fresh) b->heard_n = (u8)(1u + (stand < 0.5f ? r : heard)); /* the same one to its end */
            heard = b->heard_n - 1u;
        } else b->heard_n = 0, put(&p, b->clip, 0, clip_t, 1.f);
        say(heard, t0, b->t, 0.f, fn, user);
        break;
    }
    case OSK_BEAST_ST_FALL: put(&p, b->clip, 0, fmodf(b->t, CLIP_LEN(b->clip)), 1.f); break;
    default:
        say(b->clip, t0, b->t, 0.f, fn, user);
        put(&p, b->clip, 0, clip_t, 1.f);
        break;
    }
    mixes(b, &p);
    hands(v, vi, dt);
    if (v->lifts) { /* the wings' beat */
        v->lift_t += dt;
        const f32 left = LIFT_OVER - v->lift_t;
        if (!v->air || left <= 0.f) v->lifts = 0;
        else put(&v->shown, OSK_VLORD_LIFT, OSK_VLORD_TRUNK | OSK_VLORD_LEFT | OSK_VLORD_RIGHT, v->lift_t, fminf(left / 0.4f, 1.f));
    }
}

int osk_vlord_driven(const OskVlord *v, f32 vel[2]) {
    const OskBeast *b = &v->b;
    vel[0] = vel[1] = 0.f;
    if (b->state == OSK_VLORD_ST_CHANGE || b->state == OSK_BEAST_ST_STAGGER || b->state == OSK_BEAST_ST_PAIR) return 1;
    if (b->state == OSK_BEAST_ST_ATTACK && b->attack > OSK_BEAST_ATK_RIGHT) { /* the clip's own way */
        vel[1] = (b->attack == OSK_BEAST_ATK_LEFT_POWER ? 68.6f : 76.1f) * b->rate / CLIP_LEN(b->clip);
        return 1;
    }
    if (b->state == OSK_VLORD_ST_BATS) {
        static const f32 kFar[2][4] = {{1750.f, 1000.f, -1000.f, -1000.f}, {1388.f, 1000.f, -1000.f, -1000.f}};
        const u32 q = (b->clip - (v->air ? OSK_VLORD_AIR_BATS_F : OSK_VLORD_BATS_F)) & 3u;
        vel[q & 1u ? 0 : 1] = kFar[v->air][q] / CLIP_LEN(b->clip);
        return 1;
    }
    return 0;
}
