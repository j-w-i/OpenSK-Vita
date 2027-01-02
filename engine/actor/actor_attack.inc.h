/* Part of actor.c. The clip of every attack (osk/anim_attacks.h: event of the behaviour graph -> clip), read when its kind first
 * fights, and what comes of it: when the blow lands (each of them, a combination has several), how far it carries whom makes
 * it, how fast it runs. While a clip is not there yet the set's plain attack stands in for it. */
#define ATK_CLIPS 56
typedef struct AtkRow { u32 event; u16 table; u8 clip, held; f32 advance; u8 bound; } AtkRow;
typedef struct AtkSet { AtkRow r[ATK_CLIPS]; FurnClip c[ATK_CLIPS]; u8 n, nc; f32 longest; } AtkSet;
typedef struct HitScan { f32 after, at; } HitScan;

static void hit_frame(void *user, const OskAnimEvent *ev, const char *text) {
    HitScan *h = (HitScan *)user;
    if (text && h->at <= 0.f && ev->time > h->after + 0.01f && (!strcmp(text, "HitFrame") || !strcmp(text, "hitframe"))) h->at = ev->time;
}
/* When the next blow lands after `t` (0: none, or no more). */
static f32 hit_time(const OskAnimClip *c, f32 t) {
    HitScan h = {t, 0.f};
    osk_anim_events(c, 0.f, 60.f, 0, hit_frame, &h);
    return h.at;
}
/* People decide on a blow a moment before its clip begins; measured in the original, from the decision to the hit less the clip's
 * own time to it: 0.04 to 0.13 s from standing, 0.20 to 0.24 s while the blow before it still runs. */
#define ATK_LEAD 0.08f
#define ATK_LEAD_CHAINED 0.22f
/* A frostbite spider, large or small, takes as much again round each of its blows (measured: hits 0.2 s after its clips', ready 0.63 s after
 * their end); chaurus, wolves, sabre cats, trolls, skeevers and draugr keep to their clips. */
#define ATK_LEAD_SPIDER 0.2f
#define ATK_REST_SPIDER 0.43f
static int is_spider(const AnimSet *S) { return set_of(S, "frostbitespider"); }
static void window_opens(void *user, const OskAnimEvent *ev, const char *text) {
    f32 *t = (f32 *)user;
    if (text && *t <= 0.f && (!strcmp(text, "AttackWinStart") || !strcmp(text, "AttackWinStartLeft"))) *t = ev->time;
}
static AtkSet *atk_set(AnimSet *S) {
    if (S->atk) return S->atk;
    if (!(S->atk = (AtkSet *)calloc(1, sizeof(AtkSet)))) return NULL;
    track((ptrdiff_t)sizeof(AtkSet));
    AtkSet *k = S->atk;
    for (u32 i = 0; i < OSK_ATTACK_CLIP_ROWS && k->n < ATK_CLIPS; i++) {
        const OskAttackClip *t = &kOskAttackClips[i];
        if (!set_of(S, t->dir)) continue;
        char path[160];
        snprintf(path, sizeof path, "meshes/actors/%s/animations/%s%s.hkx", t->dir, t->clip, t->flags & OSK_ATKC_MIRRORED ? OSK_ATKC_MIRROR_SUFFIX : "");
        const u64 key = osk_path_key(path);
        AtkRow *r = &k->r[k->n++];
        r->event = osk_attack_event_id(t->event), r->table = (u16)i, r->held = t->held;
        for (r->clip = 0; r->clip < k->nc && k->c[r->clip].key != key; r->clip++) {}
        if (r->clip < k->nc) continue;
        k->nc++;
        if (osk_assets_find(key, NULL)) k->c[r->clip].key = key; /* (else: data from before these clips) */
    }
    return k;
}
static void atk_drop(AnimSet *S) {
    for (int i = 0; S->atk && i < S->atk->nc; i++) lazy_drop(&S->atk->c[i]);
    for (int i = 0; S->atk && i < S->atk->n; i++) S->atk->r[i].bound = 0;
}
static int atk_busy(const AnimSet *S) {
    for (int i = 0; S->atk && i < S->atk->nc; i++) if (S->atk->c[i].pend_state == FP_FLIGHT) return 1;
    return 0;
}
/* Row `i` of the set with its clip there; NULL while that is being read, or missing. */
static AtkRow *atk_row(AnimSet *S, int i) {
    AtkRow *r = &S->atk->r[i];
    FurnClip *fc = lazy_clip(S, &S->atk->c[r->clip]);
    if (!fc) return NULL;
    if (!r->bound) {
        const f32 hit = hit_time(&fc->clip, 0.f), end = hit > 0.f ? hit : fc->clip.duration * 0.45f;
        f32 d[3], yaw;
        osk_anim_root_motion(&fc->clip, &S->skel, 0.f, end, 0, d, &yaw);
        r->advance = sqrtf(d[0] * d[0] + d[1] * d[1]);
        const int running = kOskAttackClips[r->table].flags & OSK_ATKC_RUNNING;
        if (running && r->advance < 20.f) r->advance = S->run_speed * end;
        if (running) r->advance *= 0.9f; /* fCombatAttackMovingAttackReachMult */
        if (r->advance > S->atk->longest) S->atk->longest = r->advance;
        r->bound = 1;
        if (chase_trace()) OSK_LOGI("attack %s %s: hit %.2f of %.2f advance %.0f", kOskAttackClips[r->table].dir, kOskAttackClips[r->table].clip, (double)hit, (double)fc->clip.duration, (double)r->advance);
    }
    return r;
}
/* The row for `event` (osk_attack_event_id) with what is held (OSK_ATKH_*): number + 1; 0 its kind makes no such attack; -1 it
 * has clips of its own for none (a kind that is not in the table). `alt`: which one of several. */
static int atk_find(AnimSet *S, u32 event, int held, int running, u32 alt) {
    AtkSet *k = atk_set(S);
    if (!k || !k->n) return -1;
    if (held == OSK_ATKH_FISTS && S->set_flags & OSK_ASET_HUMAN && S->desc && strstr(S->desc->skeleton, "beast")) held = OSK_ATKH_CLAWS;
    int found[8], n = 0;
    for (int i = 0; i < k->n && n < 8; i++) {
        const AtkRow *r = &k->r[i];
        if (r->event == event && (r->held == OSK_ATKH_ANY || held == OSK_ATKH_ANY || r->held == held) &&
            !running == !(kOskAttackClips[r->table].flags & OSK_ATKC_RUNNING)) found[n++] = i;
    }
    return n ? found[alt % (u32)n] + 1 : 0;
}
int osk_actors_attack_clip(u32 ref, u32 event, int held, f32 *advance) {
    Actor *a = find_actor(ref);
    if (advance) *advance = 0.f;
    if (!a) return 1;
    AnimSet *S = &G.sets[a->set];
    const int running = a->run_w > 0.6f && S->set_flags & OSK_ASET_HUMAN;
    int k = running ? atk_find(S, event, held, 1, a->atk_n) : 0;
    if (k <= 0) k = atk_find(S, event, held, 0, a->atk_n);
    if (k < 0) return 1;
    if (!k) return 0;
    const AtkRow *r = atk_row(S, k - 1);
    if (r && advance) *advance = r->advance * a->scale;
    return 1;
}
static const OskAnimClip *atk_clip_of(const Actor *a, const AnimSet *S) { /* NULL: the set's plain one */
    if (a->warn_clip) return S->warn[a->warn_clip - 1].ok ? &S->warn[a->warn_clip - 1].clip : NULL;
    return a->atk_row && S->atk && a->atk_row <= S->atk->n && S->atk->c[S->atk->r[a->atk_row - 1].clip].ok ? &S->atk->c[S->atk->r[a->atk_row - 1].clip].clip : NULL;
}
/* It strikes: `event` 0 is any attack its kind has. */
static void atk_begin(Actor *a, AnimSet *S, u32 event, int held, f32 pace, f32 side) {
    a->atk_clip = 0, a->atk_row = 0, a->warn_clip = 0, a->arrives = 0, a->atk_pace = 1.f, a->atk_side = side;
    if (a->arm_kind && a->arm_out && !a->by_hand) {
        int k = ARM_CLIP(a->arm_kind, AC_ATK1);
        if (!SHOOTS(a->arm_kind) && a->atk_n & 1u && S->have[k + 1]) k++;
        if (S->have[k]) a->atk_clip = (u8)k;
    }
    const int shoots = a->atk_clip == ARM_CLIP(AK_BOW, AC_ATK1) || a->atk_clip == ARM_CLIP(AK_XBOW, AC_ATK1);
    if (event && !shoots) {
        const int running = a->run_w > 0.6f && S->set_flags & OSK_ASET_HUMAN;
        int k = running ? atk_find(S, event, held, 1, a->atk_n) : 0;
        if (k <= 0) k = atk_find(S, event, held, 0, a->atk_n);
        if (k > 0 && atk_row(S, k - 1)) a->atk_row = (u8)k, a->atk_pace = (f32)kOskAttackClips[S->atk->r[k - 1].table].pace * 0.01f;
    }
    if (pace > 0.f && S->set_flags & OSK_ASET_HUMAN && !shoots) a->atk_pace *= pace; /* (only their graph has weaponSpeedMult) */
    a->atk_n++;
    a->combat = 3, a->combat_t = 0.f, a->combat_hit_fired = 0, a->atk_win = 0.f, a->atk_open = 0;
    const OskAnimClip *c = atk_clip_of(a, S);
    if (c && S->set_flags & OSK_ASET_HUMAN) osk_anim_events(c, 0.f, 60.f, 0, window_opens, &a->atk_win);
    a->hit_at = hit_time(c ? c : &S->clip[a->atk_clip ? a->atk_clip : CLIP_ATTACK], 0.f);
}
/* The attack carries it on: the clip's own way over the ground, or on at a run, up to whom it strikes. */
static void atk_moves(Actor *a, const AnimSet *S, const OskCollisionWorld *col, f32 dt) {
    const OskAnimClip *c = atk_clip_of(a, S);
    if (!c || !(dt > 0.f)) return;
    const f32 dx = a->combat_target[0] - a->pos[0], dy = a->combat_target[1] - a->pos[1], d = sqrtf(dx * dx + dy * dy);
    const f32 near = a->combat_reach > 0.f ? fmaxf(body_clear(a, 1) + 22.f, a->combat_reach * 0.5f) : 0.f;
    f32 m[3], yaw, ux, uy, v;
    osk_anim_root_motion(c, &S->skel, a->combat_t, dt * a->atk_pace, 0, m, &yaw);
    if (fabsf(a->atk_side) >= 45.f) a->heading = wrap_pi(a->heading - yaw); /* (it turns with a blow to the side) */
    v = sqrtf(m[0] * m[0] + m[1] * m[1]) * a->scale / dt;
    if (v > 1.f) {
        const f32 s = sinf(a->heading), k = cosf(a->heading), l = a->scale / (v * dt);
        ux = (k * m[0] + s * m[1]) * l, uy = (k * m[1] - s * m[0]) * l;
    } else if (a->atk_row && kOskAttackClips[S->atk->r[a->atk_row - 1].table].flags & OSK_ATKC_RUNNING && d > 1.f && near > 0.f) {
        const f32 left = 1.f - a->combat_t / fmaxf(c->duration, 0.1f);
        ux = dx / d, uy = dy / d, v = S->run_speed * a->scale * (a->combat_hit_fired ? fmaxf(left, 0.f) : 1.f);
    } else return;
    if (near > 0.f && ux * dx + uy * dy > 0.f && d - v * dt < near) return; /* he stands there */
    (void)cs_step(a, col, ux, uy, v / speed_k(a), dt); /* (the clip's own way: SpeedMult has no part in it) */
}
int osk_actors_attack_now(u32 ref, const char **clip, f32 *t) {
    const Actor *a = find_actor(ref);
    if (clip) *clip = NULL;
    if (!a || a->combat != 3 || a->combat_dead || a->warn_clip) return 0;
    const AnimSet *S = &G.sets[a->set];
    if (clip && atk_clip_of(a, S)) *clip = kOskAttackClips[S->atk->r[a->atk_row - 1].table].clip;
    if (t) *t = a->combat_t;
    return 1;
}
