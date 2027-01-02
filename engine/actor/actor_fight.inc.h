/* Part of actor.c. When somebody in a fight strikes, raises the guard and bashes, as TESV.exe's behaviour trees "Melee" (0x8144e0) and
 * "Block" (0x7f4bf0) have it: chance nodes, thought over again after an idle of a quarter of a second; the chances are the
 * exe's own settings (fCombat*), Skyrim.esm changes only the bash's reach. */
#define FT_THINK 0.25f
#define FT_ATTACK_MIN 0.05f          /* fCombatAttackChanceMin, Max 1 */
#define FT_BONUS 1.5f                /* fCombatAttackChanceLastAttackBonus, that long after the last one: */
#define FT_BONUS_S 5.f               /* fCombatAttackChanceLastAttackBonusTime */
#define FT_BLOCKING_MIN 0.2f         /* fCombatAttackChanceBlockingMultMin, Max: out of its own guard */
#define FT_BLOCKING_MAX 0.67f
#define FT_GROUP_MIN 0.1f            /* fCombatGroupOffensiveMultMin */
#define FT_BASH_MIN 0.025f           /* fCombatBashChanceMin, Max: out of its guard */
#define FT_BASH_MAX 0.2f
#define FT_BASH_OFFENSIVE 0.05f      /* fCombatOffensiveBashChanceMax */
#define FT_BASH_REACH 141.f          /* fCombatBashReach: 128 in the exe, 141 in Skyrim.esm */
#define FT_BLOCK_WEAPON 0.25f        /* fCombatBlockChanceWeaponMult: without a shield */
#define FT_GUARD_EASE 0.2f           /* [ASSUMED] s the pose takes to come and go */

static f32 ft_lerp(f32 k, f32 a, f32 b) { return a + k * (b - a); }
/* How much it goes for its target (0x8368a0): less, the more of them are at the player. */
static f32 ft_offence(const Actor *a, const OskCombatStyle *cs) {
    f32 o = cs->offensive;
    if (a->foe.others > 1 && cs->group_offensive < 1.f) o *= fmaxf(powf(cs->group_offensive, (f32)a->foe.others - 1.f), FT_GROUP_MIN);
    return o;
}
static f32 ft_attack_chance(const Actor *a, const OskCombatStyle *cs) { /* 0x837630 */
    f32 p = ft_lerp(ft_offence(a, cs), FT_ATTACK_MIN, 1.f);
    if (a->foe.staggered) p *= fmaxf(cs->attack_staggered_mult, cs->power_attack_staggered_mult);
    else if (a->blocking) p *= a->foe.swings ? 0.f : ft_lerp(cs->defensive, FT_BLOCKING_MAX, FT_BLOCKING_MIN);
    if (a->atk_n) p *= ft_lerp(fminf(a->atk_since / FT_BONUS_S, 1.f), 1.f, FT_BONUS);
    return p;
}
static f32 ft_bash_mult(const Actor *a, const OskCombatStyle *cs) { /* 0x837ae0 */
    const f32 k = cs->bash_mult;
    /* (its style's multiplier for a target that recoils is for a swing that bounced off, which nobody here does; a stagger is none) */
    return a->foe.swings == 2 ? k * cs->bash_power_attack_mult : a->foe.swings ? k * cs->bash_attack_mult : a->foe.blocking ? 0.f : k; /* (fCombatBashTargetBlockingMult 0) */
}
static int ft_held(const Actor *a) { return a->shield && a->foe.held != OSK_ATKH_2H && a->foe.held != OSK_ATKH_GREATSWORD ? OSK_ATKH_SHIELD : a->foe.held; }
static int ft_guards(const Actor *a) { return has_melee(a) && a->arm_out && !a->by_hand; }
/* The clip of its guard: `event` "blockstart" the pose, "blockhit" when a blow lands on it. */
static const OskAnimClip *ft_clip(Actor *a, AnimSet *S, const char *event) {
    const int k = atk_find(S, osk_attack_event_id(event), ft_held(a), 0, 0);
    if (k <= 0) return NULL;
    FurnClip *fc = lazy_clip(S, &S->atk->c[S->atk->r[k - 1].clip]);
    return fc ? &fc->clip : NULL;
}
static int combat_strikes(Actor *a, AnimSet *S, f32 d, f32 dx, f32 dy);
/* `level`: on its target's floor, nothing between them. 1: it strikes, 0: not now, -1: it has not thought. */
static int fight_strikes(Actor *a, AnimSet *S, f32 d, f32 dx, f32 dy, int level, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    a->atk_since += dt;
    if ((a->fight_think -= dt) > 0.f) return -1;
    a->fight_think = FT_THINK;
    if (level && rng_f(&a->rng) < ft_attack_chance(a, cs)) {
        const AtkSet *k = atk_set(S);
        const f32 on = k && k->n ? (k->longest > 0.f ? k->longest * a->scale : 200.f) : 0.f;
        if (d <= a->combat_reach || (a->chase_direct && d <= a->combat_reach + on)) {
            if (combat_strikes(a, S, d, dx, dy) > 0) return 1;
        }
    }
    return 0;
}
static int fight_thinks(Actor *a, AnimSet *S, f32 d, f32 dx, f32 dy, int level, f32 dt) {
    const OskCombatStyle *cs = style_of(a);
    const int went = fight_strikes(a, S, d, dx, dy, level, dt);
    if (went) return went > 0;
    if (!ft_guards(a)) return 0;
    const f32 body = body_of(a)->radius * a->scale, near = body + a->foe.radius;
    if (level && d <= FT_BASH_REACH + near && fabsf(wrap_pi(atan2f(dx, dy) - a->heading)) < 0.6f) {
        const f32 p = (a->blocking ? ft_lerp(cs->defensive, FT_BASH_MIN, FT_BASH_MAX) : ft_offence(a, cs) * FT_BASH_OFFENSIVE) * ft_bash_mult(a, cs);
        const u32 ev = osk_attack_event_id("bashstart");
        if (rng_f(&a->rng) < p && atk_find(S, ev, ft_held(a), 0, 0) > 0) {
            a->tactic = OSK_TACTIC_BASH;
            cev(a, OSK_ACTOR_CEV_BASH, 0u, a->combat_target);
            atk_begin(a, S, ev, ft_held(a), 1.f, 0.f);
            a->atk_since = 0.f;
            return 1;
        }
    }
    /* the guard goes up when somebody with something to strike with is near and does not back away (0x7f4290), and down when he is
     * farther off (0x7f4490) or after a while: the time goes by how much it guards itself (0x837a80) */
    const f32 from = near + a->foe.reach;
    if (a->blocking) {
        if (d > from + ft_lerp(cs->defensive, 128.f, 384.f)) block_end(a);
    } else if (a->foe.melee && a->foe.faces && d <= from + ft_lerp(cs->defensive, 32.f, 192.f) && rng_f(&a->rng) < cs->defensive * (a->shield ? 1.f : FT_BLOCK_WEAPON)) {
        const f32 k = 2.f * cs->defensive - 1.f;
        block_begin(a, k > 0.f ? ft_lerp(k, 8.f, 10000.f) : ft_lerp(k + 1.f, 4.f, 8.f));
    }
    return 0;
}
static void guard_step(Actor *a, f32 dt) {
    if (a->blocking) a->block_t -= dt;
    a->guard_w = approach(a->guard_w, guard_up(a) ? 1.f : 0.f, dt / FT_GUARD_EASE);
    if (a->guard_hit > 0.f) a->guard_hit += dt;
}
/* The guard over the rest of the pose: all of it standing, from the spine up on the move. */
static void guard_pose(Actor *a, AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    if (a->guard_w < 0.01f) return;
    if (a->q_dir == 2 && a->qi_slot >= 0) return; /* half of a finishing move, a scene's clip: that is all of it, blocking or not when it began */
    const OskAnimClip *c = a->guard_hit > 0.f ? ft_clip(a, S, "blockhit") : NULL;
    f32 t = a->guard_hit;
    if (c && t >= c->duration) a->guard_hit = 0.f, c = NULL;
    if (!c && !(c = ft_clip(a, S, "blockstart"))) return;
    if (a->guard_hit <= 0.f) t = osk_anim_time(c, a->t_idle, 1);
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, c, t, pb);
    const f32 w = a->guard_w * a->guard_w * (3.f - 2.f * a->guard_w), legs = w * (1.f - fminf(a->walk_w, 1.f));
    if (legs > 0.f && S->spine_bone < 0) { osk_anim_blend(pa, pa, pb, legs, S->skel.bone_count); return; }
    for (u32 i = 0; i < S->skel.bone_count && i < MAX_BONES; i++) {
        const f32 k = S->trunk[i] ? w : legs;
        if (k <= 0.f) continue;
        const f32 g = pa->qx[i] * pb->qx[i] + pa->qy[i] * pb->qy[i] + pa->qz[i] * pb->qz[i] + pa->qw[i] * pb->qw[i] < 0.f ? -1.f : 1.f;
        const f32 x = pa->qx[i] + (g * pb->qx[i] - pa->qx[i]) * k, y = pa->qy[i] + (g * pb->qy[i] - pa->qy[i]) * k;
        const f32 z = pa->qz[i] + (g * pb->qz[i] - pa->qz[i]) * k, q = pa->qw[i] + (g * pb->qw[i] - pa->qw[i]) * k, l = sqrtf(x * x + y * y + z * z + q * q);
        if (l > 1e-4f) pa->qx[i] = x / l, pa->qy[i] = y / l, pa->qz[i] = z / l, pa->qw[i] = q / l;
        if (legs > 0.f) pa->tx[i] += (pb->tx[i] - pa->tx[i]) * legs, pa->ty[i] += (pb->ty[i] - pa->ty[i]) * legs, pa->tz[i] += (pb->tz[i] - pa->tz[i]) * legs;
    }
}
/* An axe or a hammer in both hands is held otherwise than the greatsword the set stands, walks and runs with. */
static void axe_pose(Actor *a, AnimSet *S, OskAnimPose *pa, OskAnimPose *pb) {
    if (a->arm_kind != AK_2H || !a->arm_out || a->foe.held != OSK_ATKH_2H || a->arm_w <= 0.01f) return;
    const f32 walk = fminf(a->walk_w, 1.f), w = a->arm_w > 1.f ? 1.f : a->arm_w;
    const OskAnimClip *c = walk < 1.f ? ft_clip(a, S, "stand") : NULL;
    if (c) {
        osk_anim_pose_bind(&S->skel, pb);
        pose_sample(a, S, c, osk_anim_time(c, a->arm_it, 1), pb);
        osk_anim_blend(pa, pa, pb, w * (1.f - walk), S->skel.bone_count);
    }
    if (walk <= 0.01f || !(c = ft_clip(a, S, a->run_w > 0.5f ? "runarms" : "walkarms"))) return;
    osk_anim_pose_bind(&S->skel, pb);
    pose_sample(a, S, c, a->phase * c->duration, pb);
    arm_toward(S, pa, pb, w * walk, 1), arm_toward(S, pa, pb, w * walk, 2);
}
/* A blow has landed on its guard. */
void osk_actors_guard_hit(u32 ref) {
    Actor *a = find_actor(ref);
    if (a && guard_up(a)) a->guard_hit = 1e-3f;
}
void osk_actors_set_foe(u32 ref, const OskActorFoe *f) {
    Actor *a = find_actor(ref);
    if (!a) return;
    if (f) a->foe = *f; else memset(&a->foe, 0, sizeof a->foe);
    a->target_in_water = a->foe.in_water, a->target_staggered = a->foe.staggered, a->target_blocking = a->foe.blocking;
}
void osk_actors_as_foe(u32 ref, OskActorFoe *f) { /* what whom fights `ref` sees of it */
    const Actor *a = find_actor(ref);
    if (!a) return;
    f->staggered = a->combat == 1 || a->knocked_down;
    f->swings = a->combat == 3 ? a->tactic == OSK_TACTIC_POWER_ATTACK ? 2 : 1 : 0;
    f->blocking = (u8)guard_up(a), f->in_water = a->swimming;
    f->melee = !(SHOOTS(a->arm_kind) && !a->by_hand);
    f->radius = body_of(a)->radius * a->scale;
}
