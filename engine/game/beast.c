#include "game/beast.h"

#include <math.h>
#include <string.h>

#define OSK_BEAST_CLIP(id, file, len) file,
const char *const osk_beast_clip_name[OSK_BEAST_CLIPS] = {
#include "game/beast_clips.inc.h"
};
#undef OSK_BEAST_CLIP
#define OSK_BEAST_CLIP(id, file, len) len,
const f32 osk_beast_clip_len[OSK_BEAST_CLIPS] = {
#include "game/beast_clips.inc.h"
};
#undef OSK_BEAST_CLIP

#include "game/beast_events.inc.h"
#define OSK_BEAST_EVENT(id, at, k, text) {OSK_BEAST_##id, K_##k, at, text},
static const ClipEvent kEvents[] = {
#include "game/beast_clips.inc.h"
};
#undef OSK_BEAST_EVENT

#define CLIP_LEN(c) osk_beast_clip_len[c]
#define CLIP_LOOPS(c) osk_beast_loops(c)
#include "game/beast_parts.inc.h"

/* The blend trees' marks */
#define V_WALK 70.075f
#define V_RUN 303.04f
#define V_UPPER 335.f  /* howling and the backhand: from here on the legs just run */
#define V_ATTACK_0 50.f /* a claw's blow, standing .. running */
#define V_ATTACK_1 325.f
#define MIN_SPEED 5.f
#define V_DIRECTIONAL 10.f /* a jump: to where he goes */
#define VZ_FALL (-350.f)
#define VZ_LAND (-250.f)
#define DEG 57.29578f
#define TURN_MIN 6.f /* degrees/s */

/* damage, strike angle, stagger, stamina, spell, type, power, knocks: RACE 000CDD84's ATKD */
static const OskBeastBlow kBlows[OSK_BEAST_ATTACKS] = {
    [OSK_BEAST_ATK_NONE] = {"", 1.f, 50.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_LEFT] = {"attackStartLeft", 1.f, 50.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_RIGHT] = {"attackStartRight", 1.f, 50.f, 0.f, 0.f, 0, 0, 0, 0},
    [OSK_BEAST_ATK_LEFT_POWER] = {"AttackStartLeftPower", 1.f, 50.f, 1.f, 1.f, 0, 0x000914E5u, 1, 0},
    [OSK_BEAST_ATK_RIGHT_POWER] = {"attackStartRightPower", 1.f, 50.f, 1.f, 1.f, 0, 0x000914E5u, 1, 0},
    [OSK_BEAST_ATK_LEFT_RUN_POWER] = {"AttackStartLeftRunningPower", 1.3f, 50.f, 1.25f, 1.f, 0x000F3F0Au, 0x000914E6u, 1, 0},
    [OSK_BEAST_ATK_RIGHT_RUN_POWER] = {"AttackStartRightRunningPower", 1.3f, 50.f, 1.25f, 1.f, 0x000F3F0Au, 0x000914E6u, 1, 0},
    [OSK_BEAST_ATK_BACKHAND] = {"AttackStartBackHand", 0.3f, 50.f, 0.5f, 3.f, 0x000F3F0Au, 0x000914E5u, 1, 0},
    [OSK_BEAST_ATK_LEFT_SPRINT] = {"AttackStartLeftSprinting", 2.f, 50.f, 0.f, 0.f, 0, 0, 0, 1},
    [OSK_BEAST_ATK_RIGHT_SPRINT] = {"AttackStartRightSprinting", 2.f, 50.f, 0.f, 0.f, 0, 0, 0, 1},
    [OSK_BEAST_ATK_DUAL_SPRINT] = {"AttackStartDualSprinting", 1.f, 50.f, 0.f, 0.f, 0, 0, 0, 0},
};
const OskBeastBlow *osk_beast_blow(u32 a) { return &kBlows[a < OSK_BEAST_ATTACKS ? a : 0]; }

int osk_beast_loops(u32 c) {
    return c <= OSK_BEAST_RUN_FORWARD_LEFT || (c >= OSK_BEAST_SWIM_FORWARD && c <= OSK_BEAST_SWIM_LEFT) || c == OSK_BEAST_SWIM_TREAD || c == OSK_BEAST_FALL ||
           c == OSK_BEAST_FALL_LEFT || c == OSK_BEAST_FALL_RIGHT || c == OSK_BEAST_SPRINT || c == OSK_BEAST_SPRINT_LEFT || c == OSK_BEAST_SPRINT_RIGHT ||
           (c >= OSK_BEAST_TURN_LEFT_180 && c <= OSK_BEAST_TURN_RIGHT_60);
}

void osk_beast_begin(OskBeast *b, u32 seed) {
    memset(b, 0, sizeof *b);
    b->rnd = seed | 1u;
    b->fade = b->rate = 1.f;
    b->pose.n = 1, b->pose.l[0].w = 1.f;
}
static u32 rnd(OskBeast *b, u32 n) {
    b->rnd = b->rnd * 1664525u + 1013904223u;
    return (b->rnd >> 16) % n;
}
/* Walking and running. Both cycles are as long as the blend of the two; beyond the run's own speed the steps come quicker. */
static u32 locomotion(OskBeast *b, OskBeastPose *p, f32 w, f32 dt, f32 *cycle) {
    const f32 v = b->speed > MIN_SPEED ? b->speed : MIN_SPEED, walk = osk_beast_clip_len[OSK_BEAST_WALK_FORWARD], run = osk_beast_clip_len[OSK_BEAST_RUN_FORWARD];
    const f32 k = clampf((v - V_WALK) / (V_RUN - V_WALK), 0.f, 1.f);
    const f32 len = v < V_WALK ? walk * V_WALK / v : v > V_RUN ? run * V_RUN / v : walk + (run - walk) * k;
    b->phase += dt / len;
    *cycle = len;
    const f32 ph = b->phase - floorf(b->phase);
    const u32 a = k < 1.f ? eighths(p, OSK_BEAST_WALK_FORWARD, b->vel, ph * walk, w * (1.f - k)) : 0;
    const u32 r = k > 0.f ? eighths(p, OSK_BEAST_RUN_FORWARD, b->vel, ph * run, w * k) : 0;
    return k > 0.5f ? r : a;
}
/* ---- what it does next */
static int busy(const OskBeast *b) { return b->state == OSK_BEAST_ST_ATTACK || b->state == OSK_BEAST_ST_STAGGER || b->state == OSK_BEAST_ST_HOWL || b->state == OSK_BEAST_ST_FEED; }
static f32 ends_at(u32 clip) {
    if (clip >= OSK_BEAST_STAGGER_MEDIUM && clip <= OSK_BEAST_STAGGER_SMALL_R) return clip == OSK_BEAST_STAGGER_MEDIUM ? 1.5f : 1.f; /* 00NextClip */
    if (clip == OSK_BEAST_HOWL_FORWARD) return 2.333f; /* AttackStop */
    const f32 t = when(clip, K_STOP);
    return t > 0.f ? t : osk_beast_clip_len[clip];
}
int osk_beast_can(const OskBeast *b, u32 wish) {
    if (!wish) return 0;
    if (b->state == OSK_BEAST_ST_JUMP || b->state == OSK_BEAST_ST_FALL || b->state == OSK_BEAST_ST_SWIM || b->state == OSK_BEAST_ST_STAGGER ||
        b->state == OSK_BEAST_ST_HOWL || b->state == OSK_BEAST_ST_FEED || b->state == OSK_BEAST_ST_PAIR) return 0;
    if (b->state != OSK_BEAST_ST_ATTACK) return 1;
    if (b->attack >= OSK_BEAST_ATK_LEFT_RUN_POWER) return 0;
    if ((wish == OSK_BEAST_W_LEFT_POWER || wish == OSK_BEAST_W_RIGHT_POWER) && b->attack != OSK_BEAST_ATK_LEFT_POWER && b->attack != OSK_BEAST_ATK_RIGHT_POWER)
        return 1; /* AttackStart..Power: out of a swing at once */
    const f32 l = when(b->clip, K_NEXT_L), r = when(b->clip, K_NEXT_R);
    if (wish == OSK_BEAST_W_LEFT || wish == OSK_BEAST_W_LEFT_POWER) return l > 0.f && b->t >= l;
    if (wish == OSK_BEAST_W_RIGHT || wish == OSK_BEAST_W_RIGHT_POWER) return r > 0.f && b->t >= r;
    return l > 0.f && r > 0.f && b->t >= fmaxf(l, r);
}
static void strike(OskBeast *b, u32 wish) {
    const int sprints = b->state == OSK_BEAST_ST_SPRINT, moves = b->speed >= 1.f;
    const int left = wish == OSK_BEAST_W_LEFT || wish == OSK_BEAST_W_LEFT_POWER;
    leave(b, OSK_BEAST_ST_ATTACK, 0.1f);
    if (sprints) {
        b->attack = wish == OSK_BEAST_W_BOTH ? OSK_BEAST_ATK_DUAL_SPRINT : left ? OSK_BEAST_ATK_LEFT_SPRINT : OSK_BEAST_ATK_RIGHT_SPRINT;
        plays(b, wish != OSK_BEAST_W_BOTH ? (left ? OSK_BEAST_SPRINT_ATTACK_BOTH_LEFT : OSK_BEAST_SPRINT_ATTACK_BOTH_RIGHT) : rnd(b, 2) ? OSK_BEAST_SPRINT_ATTACK_BOTH_OUT : OSK_BEAST_SPRINT_ATTACK_BOTH);
    } else if (wish == OSK_BEAST_W_BOTH) {
        b->attack = OSK_BEAST_ATK_BACKHAND;
        plays(b, rnd(b, 2) ? OSK_BEAST_ATTACK_LEFT_BACKHAND_L : OSK_BEAST_ATTACK_LEFT_BACKHAND_R);
    } else if (wish == OSK_BEAST_W_LEFT) {
        b->attack = OSK_BEAST_ATK_LEFT;
        plays(b, rnd(b, 2) ? OSK_BEAST_ATTACK_LEFT_FAST : OSK_BEAST_ATTACK_LEFT_FAST_LOW);
    } else if (wish == OSK_BEAST_W_RIGHT) {
        b->attack = OSK_BEAST_ATK_RIGHT;
        plays(b, rnd(b, 2) ? OSK_BEAST_ATTACK_RIGHT_FAST : OSK_BEAST_ATTACK_RIGHT_FAST_LOW);
    } else if (moves) {
        b->attack = left ? OSK_BEAST_ATK_LEFT_RUN_POWER : OSK_BEAST_ATK_RIGHT_RUN_POWER;
        plays(b, left ? OSK_BEAST_RUN_FORWARD_ATTACK_LEFT_SYNC_POWER : OSK_BEAST_RUN_FORWARD_ATTACK_RIGHT_SYNC_POWER);
    } else if (left) {
        b->attack = OSK_BEAST_ATK_LEFT_POWER;
        plays(b, rnd(b, 2) ? OSK_BEAST_ATTACK_LEFT_POWER_COMBO : OSK_BEAST_ATTACK_LEFT_POWER_COMBO_BACKHAND);
    } else {
        const u32 k = rnd(b, 3);
        b->attack = OSK_BEAST_ATK_RIGHT_POWER;
        plays(b, k == 0 ? OSK_BEAST_ATTACK_RIGHT : k == 1 ? OSK_BEAST_ATTACK_RIGHT_POWER_COMBO : OSK_BEAST_ATTACK_RIGHT_POWER_COMBO_BACKHAND_DRIVEN);
        if (k == 0) b->rate = 1.1f;
    }
}
/* On its feet, with nothing else to do. */
static u32 at_rest(const OskBeast *b, const OskBeastIn *in) {
    if (in->swim) return OSK_BEAST_ST_SWIM;
    if (b->speed >= MIN_SPEED) return in->sprint ? OSK_BEAST_ST_SPRINT : OSK_BEAST_ST_MOVE;
    /* turning: begun at 12 degrees a second, over under 6 */
    return fabsf(b->turn) * DEG > (b->state == OSK_BEAST_ST_TURN ? TURN_MIN : 2.f * TURN_MIN) ? OSK_BEAST_ST_TURN : OSK_BEAST_ST_STAND;
}
void osk_beast_pairs(OskBeast *b, u32 clip, f32 until) {
    leave(b, OSK_BEAST_ST_PAIR, 0.2f);
    plays(b, clip);
    b->until = until;
}
static void decide(OskBeast *b, const OskBeastIn *in) {
    const u8 was = b->state;
    if (was == OSK_BEAST_ST_PAIR) {
        if (b->t >= b->until) leave(b, at_rest(b, in), 0.2f);
        return;
    }
    if (in->swim) { /* water ends everything but its own */
        if (was != OSK_BEAST_ST_SWIM) leave(b, OSK_BEAST_ST_SWIM, 0.5f);
        return;
    }
    if (in->stagger && was != OSK_BEAST_ST_FEED) {
        leave(b, OSK_BEAST_ST_STAGGER, 0.066f);
        plays(b, in->stagger > 1 ? OSK_BEAST_STAGGER_MEDIUM : rnd(b, 2) ? OSK_BEAST_STAGGER_SMALL_L : OSK_BEAST_STAGGER_SMALL_R);
        return;
    }
    if (in->feed && in->grounded && was != OSK_BEAST_ST_FEED) {
        leave(b, OSK_BEAST_ST_FEED, 0.25f);
        plays(b, rnd(b, 2) ? OSK_BEAST_SPECIAL_FEEDING_LEFT : OSK_BEAST_SPECIAL_FEEDING_RIGHT);
        return;
    }
    if (in->howl && was != OSK_BEAST_ST_FEED && was != OSK_BEAST_ST_STAGGER) {
        leave(b, OSK_BEAST_ST_HOWL, 0.2f);
        plays(b, OSK_BEAST_HOWL_FORWARD);
        return;
    }
    if (in->jumped && !busy(b)) {
        b->dir4 = (u8)(b->speed > V_DIRECTIONAL ? 1u + quarter(b->vel) : 0u);
        leave(b, OSK_BEAST_ST_JUMP, was == OSK_BEAST_ST_SPRINT ? 0.1f : 0.2f);
        plays(b, was == OSK_BEAST_ST_SPRINT ? OSK_BEAST_SPRINT_JUMP : b->dir4 == 2 ? OSK_BEAST_JUMP_RIGHT : b->dir4 == 4 ? OSK_BEAST_JUMP_LEFT : OSK_BEAST_JUMP);
        return;
    }
    if (busy(b)) {
        if (in->wish && b->state == OSK_BEAST_ST_ATTACK && in->ready && osk_beast_can(b, in->wish)) { strike(b, in->wish); return; }
        if (b->t < ends_at(b->clip)) return;
        leave(b, at_rest(b, in), 0.5f); /* AttackStop */
        return;
    }
    if (!in->grounded) {
        if (was == OSK_BEAST_ST_JUMP) {
            if (b->clip == OSK_BEAST_SPRINT_JUMP && b->t < ends_at(OSK_BEAST_SPRINT_JUMP)) return;
            if (b->clip != OSK_BEAST_SPRINT_JUMP && b->t < 0.2f) return;
        } else if (was == OSK_BEAST_ST_FALL || in->vz > VZ_FALL) return; /* (a step down is no fall) */
        else b->dir4 = (u8)(b->speed > V_DIRECTIONAL ? 1u + quarter(b->vel) : 0u);
        leave(b, OSK_BEAST_ST_FALL, 1.f);
        plays(b, b->dir4 == 2 ? OSK_BEAST_FALL_RIGHT : b->dir4 == 4 ? OSK_BEAST_FALL_LEFT : OSK_BEAST_FALL);
        return;
    }
    if (was == OSK_BEAST_ST_JUMP && b->clip == OSK_BEAST_SPRINT_JUMP) {
        if (b->t < 0.2f) return; /* (it gathers itself) */
        leave(b, at_rest(b, in), 0.1f);
        return;
    }
    if (was == OSK_BEAST_ST_JUMP || was == OSK_BEAST_ST_FALL) {
        if (was == OSK_BEAST_ST_JUMP && b->t < 0.1f) return;
        leave(b, OSK_BEAST_ST_LAND, 0.1f);
        plays(b, b->dir4 == 2 ? OSK_BEAST_JUMP_LAND_RIGHT : b->dir4 == 4 ? OSK_BEAST_JUMP_LAND_LEFT : OSK_BEAST_JUMP_LAND);
        return;
    }
    if (in->wish && in->ready && osk_beast_can(b, in->wish)) { strike(b, in->wish); return; }
    if (was == OSK_BEAST_ST_LAND) { /* JumpFastEnd at once, JumpStandingEnd at 0.2 s */
        if (b->t >= (b->speed > V_DIRECTIONAL ? 0.1f : 0.2f)) leave(b, at_rest(b, in), b->speed > V_DIRECTIONAL ? 0.333f : 0.5f);
        return;
    }
    const u32 to = at_rest(b, in);
    if (to != was) leave(b, to, (was == OSK_BEAST_ST_SPRINT || to == OSK_BEAST_ST_SPRINT) ? 0.5f : was == OSK_BEAST_ST_TURN || to == OSK_BEAST_ST_TURN ? 0.35f : 0.2f);
}

void osk_beast_step(OskBeast *b, const OskBeastIn *in, f32 dt, OskBeastEventFn fn, void *user) {
    dt = clampf(dt, 0.f, 0.1f);
    const f32 k = fminf(dt * 12.f, 1.f);
    const u8 was = b->state;
    for (int i = 0; i < 2; i++) b->vel[i] += (in->vel[i] - b->vel[i]) * k;
    b->speed = sqrtf(b->vel[0] * b->vel[0] + b->vel[1] * b->vel[1]);
    b->turn += (in->turn - b->turn) * k;
    const u8 stood = b->clip;
    const f32 t_was = b->t;
    decide(b, in);
    const int fresh = b->state != was || b->clip != stood || b->t < t_was;
    f32 t0 = fresh ? -1.f : b->t; /* (what a clip says at 0 is said) */
    b->t += dt * b->rate;
    fades(b, dt);
    OskBeastPose p;
    p.n = 0;
    f32 cycle = 1.f;
    const f32 clip_t = fminf(b->t, osk_beast_clip_len[b->clip]);
    switch (b->state) {
    case OSK_BEAST_ST_STAND: {
        const int calm = b->clip == OSK_BEAST_IDLE;
        if (fresh || calm == (in->ready != 0)) {
            if (!fresh) leave(b, OSK_BEAST_ST_STAND, 0.5f);
            plays(b, in->ready ? OSK_BEAST_IDLE_COMBAT : OSK_BEAST_IDLE);
            b->loops = 0, t0 = -1.f;
        } else if (b->t >= osk_beast_clip_len[b->clip] && !calm) { /* every third time it is restless, to either side in turn */
            const int rest = b->clip == OSK_BEAST_IDLE_COMBAT;
            if (rest && ++b->loops < 3) b->t -= osk_beast_clip_len[b->clip];
            else {
                leave(b, OSK_BEAST_ST_STAND, 0.25f);
                plays(b, !rest ? OSK_BEAST_IDLE_COMBAT : (b->excited ^= 1) ? OSK_BEAST_IDLE_COMBAT_EXCITED_LEFT : OSK_BEAST_IDLE_COMBAT_EXCITED_RIGHT);
                b->loops = 0;
            }
            t0 = -1.f;
        } else if (b->t >= osk_beast_clip_len[b->clip]) b->t -= osk_beast_clip_len[b->clip], t0 = -1.f;
        say(b->clip, t0, b->t, 0.f, fn, user);
        put(&p, b->clip, 0, b->t, 1.f);
        break;
    }
    case OSK_BEAST_ST_TURN: {
        const f32 rate = clampf(fabsf(b->turn) * DEG, TURN_MIN, 360.f), w = clampf((rate - 60.f) / 120.f, 0.f, 1.f);
        const u32 slow = b->turn < 0.f ? OSK_BEAST_TURN_LEFT_60 : OSK_BEAST_TURN_RIGHT_60, fast = b->turn < 0.f ? OSK_BEAST_TURN_LEFT_180 : OSK_BEAST_TURN_RIGHT_180;
        const f32 ph0 = b->phase;
        b->phase += dt * rate / (60.f + 120.f * w);
        steps(b, w > 0.5f ? fast : slow, ph0, fn, user);
        put(&p, slow, 0, b->phase * osk_beast_clip_len[slow], 1.f - w);
        put(&p, fast, 0, b->phase * osk_beast_clip_len[fast], w);
        break;
    }
    case OSK_BEAST_ST_MOVE: {
        const f32 ph0 = b->phase;
        steps(b, locomotion(b, &p, 1.f, dt, &cycle), ph0, fn, user);
        break;
    }
    case OSK_BEAST_ST_SPRINT: {
        const f32 len = osk_beast_clip_len[OSK_BEAST_SPRINT], side = clampf(b->turn * DEG / 180.f, -1.f, 1.f);
        const f32 ph0 = b->phase;
        b->phase += dt / len;
        steps(b, OSK_BEAST_SPRINT, ph0, fn, user);
        put(&p, OSK_BEAST_SPRINT, 0, b->phase * len, 1.f - fabsf(side));
        put(&p, side < 0.f ? OSK_BEAST_SPRINT_LEFT : OSK_BEAST_SPRINT_RIGHT, 0, b->phase * len, fabsf(side));
        break;
    }
    case OSK_BEAST_ST_SWIM: {
        static const u8 kSwim[4] = {OSK_BEAST_SWIM_FORWARD, OSK_BEAST_SWIM_RIGHT, OSK_BEAST_SWIM_BACKWARD, OSK_BEAST_SWIM_LEFT};
        const f32 w = clampf(b->speed / 40.f, 0.f, 1.f), d = direction(b->vel) * 4.f, q = d - floorf(d), rate = clampf(b->speed / 120.f, 0.5f, 1.f);
        b->phase += dt * rate;
        const f32 tread = osk_beast_clip_len[OSK_BEAST_SWIM_TREAD];
        put(&p, OSK_BEAST_SWIM_TREAD, 0, fmodf(b->t, tread), 1.f - w);
        for (u32 i = 0; i < 2; i++) {
            const u32 c = kSwim[((u32)d + i) & 3u];
            put(&p, c, 0, fmodf(b->phase, osk_beast_clip_len[c]), w * (i ? q : 1.f - q));
        }
        if (b->phase > 150.f) b->phase -= 150.f; /* (a whole number of each) */
        break;
    }
    case OSK_BEAST_ST_ATTACK: {
        u32 heard = b->clip;
        const f32 stand = 1.f - clampf((b->speed - V_ATTACK_0) / (V_ATTACK_1 - V_ATTACK_0), 0.f, 1.f);
        if (b->attack == OSK_BEAST_ATK_LEFT || b->attack == OSK_BEAST_ATK_RIGHT) {
            put(&p, b->clip, 0, clip_t, stand);
            const u32 r = stand < 1.f ? eighths(&p, b->attack == OSK_BEAST_ATK_LEFT ? OSK_BEAST_RUN_FORWARD_ATTACK_LEFT_SYNC : OSK_BEAST_RUN_FORWARD_ATTACK_RIGHT_SYNC, b->vel, clip_t, 1.f - stand) : heard;
            if (!b->heard_n || fresh) b->heard_n = (u8)(1u + (stand < 0.5f ? r : heard)); /* the same one to its end: no blow twice or never */
            heard = b->heard_n - 1u;
            if (heard >= OSK_BEAST_RUN_FORWARD_ATTACK_LEFT_SYNC && heard <= OSK_BEAST_RUN_FORWARD_LEFT_ATTACK_RIGHT_SYNC && t0 < 0.f)
                say(b->clip, -1.f, 0.05f, 0.f, fn, user); /* (its growl: the running clips have none) */
        } else if (b->attack == OSK_BEAST_ATK_BACKHAND && b->speed >= MIN_SPEED) {
            const f32 legs = clampf(b->speed / V_UPPER, 0.f, 1.f);
            put(&p, b->clip, 0, clip_t, 1.f - legs);
            (void)locomotion(b, &p, legs, dt, &cycle);
            b->phase -= floorf(b->phase);
            put(&p, b->clip, 1, clip_t, 1.f);
        } else put(&p, b->clip, 0, clip_t, 1.f);
        say(heard, t0, b->t, 0.f, fn, user);
        break;
    }
    case OSK_BEAST_ST_HOWL: {
        const f32 legs = b->speed >= MIN_SPEED ? clampf(b->speed / V_UPPER, 0.f, 1.f) : 0.f;
        put(&p, b->clip, 0, clip_t, 1.f - legs);
        if (legs > 0.f) {
            (void)locomotion(b, &p, legs, dt, &cycle);
            b->phase -= floorf(b->phase);
            put(&p, b->clip, 1, clip_t, 1.f);
        }
        if (fn && t0 < 0.f) fn(user, K_SOUND, "NPCWerewolfShout");
        if (fn && t0 < OSK_BEAST_HOWL_CAST_S && b->t >= OSK_BEAST_HOWL_CAST_S) fn(user, OSK_BEAST_EV_HOWL, NULL);
        break;
    }
    case OSK_BEAST_ST_FALL: put(&p, b->clip, 0, fmodf(b->t, osk_beast_clip_len[b->clip]), 1.f); break;
    case OSK_BEAST_ST_JUMP: case OSK_BEAST_ST_LAND:
        if (fn && t0 < 0.f) fn(user, K_FOOT, b->state == OSK_BEAST_ST_JUMP ? "JumpUp" : "JumpDown");
        /* fall through */
    default: /* a stagger, a meal: the clip, once */
        if (b->state != OSK_BEAST_ST_JUMP && b->state != OSK_BEAST_ST_LAND) say(b->clip, t0, b->t, 0.f, fn, user);
        put(&p, b->clip, 0, clip_t, 1.f);
        break;
    }
    mixes(b, &p);
}

int osk_beast_rooted(const OskBeast *b, f32 *ahead) {
    *ahead = 0.f;
    if (b->state == OSK_BEAST_ST_FEED || b->state == OSK_BEAST_ST_STAGGER || b->state == OSK_BEAST_ST_PAIR) return 1;
    if (b->state != OSK_BEAST_ST_ATTACK || (b->attack != OSK_BEAST_ATK_LEFT_POWER && b->attack != OSK_BEAST_ATK_RIGHT_POWER)) return 0;
    if (b->clip == OSK_BEAST_ATTACK_RIGHT_POWER_COMBO_BACKHAND_DRIVEN) *ahead = 58.26f / 1.333f;
    return 1;
}

u32 osk_beast_hands(OskBeastHands *h, int left, int right, f32 power_s, f32 dt) {
    const u8 down = (u8)((left ? 1 : 0) | (right ? 2 : 0)), fresh = (u8)(down & ~h->down);
    u8 who = 0;
    u32 wish = OSK_BEAST_W_NONE;
    h->down = down;
    if ((h->hold & down) != h->hold || (h->hold & fresh)) h->hold = 0;
    if (h->hold && (h->held += dt) > power_s + OSK_BEAST_POWER_AGAIN_S * (f32)h->n) {
        h->n++;
        if (h->hold != 3) wish = h->hold == 1 ? OSK_BEAST_W_LEFT_POWER : OSK_BEAST_W_RIGHT_POWER;
    }
    if (fresh) {
        h->wait |= fresh, h->wait_t = 0.f;
        if (h->wait == 3) who = 3;
    } else if (h->wait && ((h->wait_t += dt) > OSK_BEAST_CHORD_S || !(down & h->wait))) who = h->wait;
    if (!who) return wish;
    h->wait = 0;
    if (!h->hold) h->hold = who, h->held = h->wait_t, h->n = 0;
    return who == 3 ? OSK_BEAST_W_BOTH : who == 1 ? OSK_BEAST_W_LEFT : OSK_BEAST_W_RIGHT;
}
