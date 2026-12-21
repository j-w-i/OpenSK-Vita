/* engine/actor: how a creature moves in a fight (included by actor.c). Which attacks it has, how likely, at what angle and
 * how hard they are is its race's 'ATKD' (an NPC's own, or of the race its ATKR names); the clip of each, mirrored or not,
 * and the clips of its stance, side steps, staggers and recoils are osk/anim_moves.h. Clips are read when a fight first
 * wants them and dropped with the location (bleed_drop). */

/* Everything the folder of a set can do; made when its first fight starts, freed at shutdown (reads may be under way). */
typedef struct MoveSet {
    const OskAnimMoveSet *d;
    const OskAnimMirror *m;
    u8 swap[MAX_BONES];      /* the bone whose place each takes in a mirrored pose */
    f32 fix[MAX_BONES][4];   /* what its bind rotation is short of the mirror image of the other's */
    u32 mirrored;            /* swap and fix are for this many bones, 0 = the set cannot mirror */
    struct MoveRow {
        u32 ev;              /* osk_rec_edid_hash of the event */
        f32 speed;           /* over the ground, units/s at scale 1 (0 = not measured) */
        u8 own;              /* the row that owns the clip (several events may play one) */
    } *row;
    FurnClip clip[];         /* [d->n] */
} MoveSet;

static f32 *qmul(const f32 a[4], const f32 b[4], f32 o[4]) { /* a * b, xyzw */
    const f32 x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const f32 z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
    return o;
}
/* A pose is mirrored in model space: bone b takes the mirror image (x -> -x) of its partner p, M'_b = mirror(M_p) * fix_b,
 * where fix_b makes the bind pose its own mirror image. Told by local transforms, with the partner of b's parent being p's
 * parent: q'_b = inv(fix_parent) * mirror(q_p) * fix_b, t'_b = inv(fix_parent) * mirror(t_p). */
static void mirror_make(const AnimSet *S, MoveSet *M) {
    f32 bind[MAX_BONES][4];
    const u32 n = S->skel.bone_count;
    M->mirrored = 0;
    if (!M->m || n < M->m->bones || n > MAX_BONES) return;
    for (u32 b = 0; b < n; b++) M->swap[b] = (u8)b;
    for (u32 i = 0; i < M->m->pairs; i++) {
        const u8 l = M->m->pair[i * 2], r = M->m->pair[i * 2 + 1];
        if (l < n && r < n) M->swap[l] = r, M->swap[r] = l;
    }
    for (u32 b = 0; b < n; b++) {
        const f32 *B = S->skel.bind;
        const u32 st = S->skel.bone_stride;
        const f32 q[4] = {B[b], B[st + b], B[2 * st + b], B[3 * st + b]};
        const s16 p = S->skel.parent[b];
        if (p < 0) memcpy(bind[b], q, sizeof q);
        else qmul(bind[p], q, bind[b]);
    }
    for (u32 b = 0; b < n; b++) { /* a pair under two parents that are none mirrors each in place */
        const s16 p = S->skel.parent[b], o = S->skel.parent[M->swap[b]];
        if (M->swap[b] != b && (p < 0 || o < 0 || M->swap[p] != o)) M->swap[M->swap[b]] = M->swap[b], M->swap[b] = (u8)b;
    }
    for (u32 b = 0; b < n; b++) {
        const f32 *q = bind[M->swap[b]], inv[4] = {-q[0], q[1], q[2], q[3]}; /* inverse of the mirror image (x, -y, -z, w) */
        qmul(inv, bind[b], M->fix[b]);
    }
    M->mirrored = n;
}
static void mirror_pose(const AnimSet *S, OskAnimPose *p) {
    const MoveSet *M = S->mv;
    const u32 n = M->mirrored;
    f32 q[MAX_BONES][4], t[MAX_BONES][3], s[MAX_BONES];
    for (u32 b = 0; b < n; b++) {
        const u32 o = M->swap[b];
        q[b][0] = p->qx[o], q[b][1] = -p->qy[o], q[b][2] = -p->qz[o], q[b][3] = p->qw[o];
        t[b][0] = -p->tx[o], t[b][1] = p->ty[o], t[b][2] = p->tz[o], s[b] = p->s[o];
    }
    for (u32 b = 0; b < n; b++) {
        const s16 up = S->skel.parent[b];
        f32 r[4];
        qmul(q[b], M->fix[b], r);
        if (up >= 0) {
            const f32 *f = M->fix[up], inv[4] = {-f[0], -f[1], -f[2], f[3]}, v[4] = {t[b][0], t[b][1], t[b][2], 0.f};
            f32 h[4];
            qmul(inv, r, r);
            qmul(qmul(inv, v, h), f, h);
            t[b][0] = h[0], t[b][1] = h[1], t[b][2] = h[2];
        }
        p->qx[b] = r[0], p->qy[b] = r[1], p->qz[b] = r[2], p->qw[b] = r[3];
        p->tx[b] = t[b][0], p->ty[b] = t[b][1], p->tz[b] = t[b][2], p->s[b] = s[b];
    }
}

/* The set's moves, NULL = its folder has none. */
static MoveSet *moves_of(AnimSet *S) {
    if (S->mv || S->mv_none) return S->mv;
    const OskAnimMoveSet *d = S->desc ? osk_anim_moves(S->desc->skeleton) : NULL;
    MoveSet *M = d ? (MoveSet *)calloc(1, sizeof *M + d->n * sizeof(FurnClip)) : NULL;
    if (M) M->row = (struct MoveRow *)calloc(d->n, sizeof *M->row);
    if (!M || !M->row) { free(M); S->mv_none = 1; return NULL; }
    M->d = d, M->m = osk_anim_mirror(S->desc->skeleton);
    const char *e = strstr(S->desc->skeleton, "/character assets"), *sex = strstr(S->desc->skeleton, "female") ? "female/" : "male/";
    for (u32 i = 0; i < d->n; i++) {
        u32 own = 0;
        while (strcmp(d->mv[own].clip, d->mv[i].clip)) own++;
        M->row[i].own = (u8)own;
        M->row[i].ev = d->mv[i].event ? osk_rec_edid_hash(d->mv[i].event) : 0;
        if (own != i || !e) continue;
        char path[160];
        const char *c = d->mv[i].clip;
        snprintf(path, sizeof path, "%.*s/animations/%s%s.hkx", (int)(e - S->desc->skeleton), S->desc->skeleton, *c == '@' ? sex : "", c + (*c == '@'));
        const u64 key = osk_path_key(path);
        if (osk_assets_find(key, NULL)) M->clip[i].key = key;
    }
    track((ptrdiff_t)(sizeof *M + d->n * (sizeof(FurnClip) + sizeof *M->row)));
    mirror_make(S, M);
    S->mv = M;
    return M;
}
static void moves_drop(AnimSet *S) {
    for (u32 i = 0; S->mv && i < S->mv->d->n; i++) lazy_drop(&S->mv->clip[i]), S->mv->row[i].speed = 0.f;
}
static int moves_reading(const AnimSet *S) {
    for (u32 i = 0; S->mv && i < S->mv->d->n; i++) if (S->mv->clip[i].pend_state == FP_FLIGHT) return 1;
    return 0;
}
static void moves_free(AnimSet *S) {
    if (!S->mv) return;
    track(-(ptrdiff_t)(sizeof *S->mv + S->mv->d->n * (sizeof(FurnClip) + sizeof *S->mv->row)));
    free(S->mv->row);
    free(S->mv);
    S->mv = NULL;
}
/* The clip of a row (its read is started here), NULL while it is not there. */
static const OskAnimClip *move_clip(AnimSet *S, u32 row) {
    MoveSet *M = S->mv;
    if (M->d->mv[row].mirror && !M->mirrored) return NULL;
    const FurnClip *fc = lazy_clip(S, &M->clip[M->row[row].own]);
    if (!fc) return NULL;
    if (M->row[row].speed <= 0.f) M->row[row].speed = clip_speed(&fc->clip, &S->skel) * (f32)M->d->mv[row].speed * 0.01f + 1e-3f;
    return &fc->clip;
}
/* ... of a row that is playing (1 + row), as the animation jobs may ask */
static const OskAnimClip *move_now(const AnimSet *S, u32 row1) {
    if (!row1 || !S->mv) return NULL;
    const FurnClip *fc = &S->mv->clip[S->mv->row[row1 - 1].own];
    return fc->ok ? &fc->clip : NULL;
}
static void move_sample(const AnimSet *S, u32 row1, f32 t, OskAnimPose *p) {
    osk_anim_pose_bind(&S->skel, p);
    osk_anim_sample(move_now(S, row1), t, p);
    if (S->mv->d->mv[row1 - 1].mirror) mirror_pose(S, p);
}

/* What is in hand (OSK_MV_*). */
static u32 move_kind(Actor *a) {
    u32 k = a->shield ? OSK_MV_SHIELD : OSK_MV_NOSHIELD;
    if (!a->arm_kind || a->by_hand || (a->q_dir && a->q_unarmed)) return k | OSK_MV_H2H;
    if (a->arm_kind == AK_2H) {
        if (!a->two_hand) { /* a sword or an axe: looked up once */
            OskRecWeap w;
            static OskRecLookup t;
            static int open;
            if (!open) open = osk_rec_lookup_open(&t, OSK_FOURCC('W', 'E', 'A', 'P')) ? 1 : -1;
            a->two_hand = open > 0 && osk_rec_lookup_row(&t, a->weapon, &w, sizeof w) && w.anim_type == 6 ? 2 : 1;
        }
        return k | (a->two_hand == 2 ? OSK_MV_2HA : OSK_MV_2HS);
    }
    return k | (a->arm_kind == AK_BOW ? OSK_MV_BOW : OSK_MV_1H);
}
static int move_fits(const OskAnimMove *m, u32 kind) {
    const u32 held = m->kinds & 31u, sh = m->kinds & (OSK_MV_SHIELD | OSK_MV_NOSHIELD);
    return (!held || held & kind) && (!sh || sh & kind);
}
/* 1 + the row of a stance clip that is there, 0 = none (yet). */
static u32 move_slot(Actor *a, AnimSet *S, u32 slot) {
    const MoveSet *M = moves_of(S);
    if (!M) return 0;
    const u32 kind = move_kind(a);
    for (u32 i = 0; i < M->d->n; i++)
        if (M->d->mv[i].slot == slot && move_fits(&M->d->mv[i], kind)) return move_clip(S, i) ? i + 1 : 0;
    return 0;
}

/* ---- attacks */
/* 'ATKD' and, beside its list, the hash of each attack's event */
static void attacks_load(void) {
    u32 size = 0, ss = 0;
    G.atkd = load_payload(rtab(OSK_FOURCC('A', 'T', 'K', 'D')), &size);
    void *strp = G.atkd ? load_payload(rtab(OSK_FOURCC('S', 'T', 'R', 'P')), &ss) : NULL;
    const OskRecTableHeader *h = (const OskRecTableHeader *)G.atkd, *sh = (const OskRecTableHeader *)strp;
    u32 n = 0;
    if (h && h->row_size == sizeof(OskRecAtkd)) {
        const OskRecAtkd *r = (const OskRecAtkd *)((const u8 *)h + h->rows_offset);
        for (u32 i = 0; i < h->count; i++) if (r[i].attacks.first + r[i].attacks.count > n) n = r[i].attacks.first + r[i].attacks.count;
    }
    if (n && sh && (u64)h->lists_offset + (u64)n * sizeof(OskRecAttack) <= size) G.atk_ev = (u32 *)malloc(n * sizeof(u32));
    if (G.atk_ev) {
        const OskRecAttack *at = (const OskRecAttack *)((const u8 *)h + h->lists_offset);
        for (u32 i = 0; i < n; i++)
            G.atk_ev[i] = at[i].event < sh->count ? osk_rec_edid_hash((const char *)sh + sh->rows_offset + at[i].event) : 0;
        G.tracked += n * sizeof(u32);
    } else if (G.atkd) {
        G.tracked -= size;
        free(G.atkd);
        G.atkd = NULL;
    }
    if (strp) G.tracked -= ss; /* (load_payload counts what it loads) */
    free(strp);
}
static const OskRecAttack *attacks_of(const Actor *a, const u32 **ev, u32 *n) {
    const OskRecAtkd *r = G.atkd ? (const OskRecAtkd *)osk_rec_find(G.atkd, a->npc_id) : NULL;
    if (G.atkd && (!r || !r->attacks.count)) r = (const OskRecAtkd *)osk_rec_find(G.atkd, r && r->attack_race ? r->attack_race : a->race);
    if (!r || !r->attacks.count) return NULL;
    *ev = G.atk_ev + r->attacks.first, *n = r->attacks.count;
    return (const OskRecAttack *)osk_rec_list(G.atkd, r->attacks, sizeof(OskRecAttack) / 4);
}
static f32 deg_off(f32 rel, f32 angle) { return fabsf(wrap_pi(rel - angle * 0.01745329f)) * 57.29578f; }
typedef struct HitTimes { f32 first, from, to; u32 n; } HitTimes;
static void hit_times(void *user, const OskAnimEvent *ev, const char *text) {
    HitTimes *h = (HitTimes *)user;
    if (!text || (strcmp(text, "HitFrame") && strcmp(text, "hitframe"))) return;
    if (h->first < 0.f) h->first = ev->time;
    if (ev->time >= h->from && ev->time < h->to) h->n++;
}
static void hits_in(const OskAnimClip *c, f32 from, f32 to, HitTimes *h) {
    h->first = -1.f, h->from = from, h->to = to, h->n = 0;
    osk_anim_events(c, 0.f, c->duration, 0, hit_times, h);
}
enum { ATK_ANY = 0, ATK_POWER, ATK_POWER_FWD, ATK_BASH };
/* Starts one of its attacks on a target `d` away and `rel` (radians, + = to its right) off its nose. 1 = done, 0 = none of
 * them would hit now, -1 = it has none (then the set's own attack clip has to do). */
static int attack_start(Actor *a, AnimSet *S, f32 d, f32 rel, int want) {
    const u32 *ev;
    u32 n = 0;
    const MoveSet *M = moves_of(S);
    const OskRecAttack *at = M ? attacks_of(a, &ev, &n) : NULL;
    if (!at) return -1;
    const u32 kind = move_kind(a);
    const int human = S->armed && !S->arm_built_in; /* those who pick power attacks and bashes by their combat style */
    f32 sum = 0.f;
    u32 pick = 0, pick_at = 0;
    int any = 0;
    for (u32 pass = want == ATK_ANY ? 1 : 0; pass < 2 && !pick; pass++) /* (without a fitting power attack or bash: any) */
        for (u32 i = 0; i < n; i++) {
            const u32 bash = at[i].flags & OSK_ATK_BASH, power = at[i].flags & OSK_ATK_POWER;
            if (at[i].chance <= 0.f && !(human && (bash || power))) continue;
            if (pass == 0 ? (want == ATK_BASH ? !bash || power : !power || bash) : bash || (human && power)) continue;
            u32 r_pick = 0, r_n = 0;
            for (u32 r = 0; r < M->d->n; r++) {
                if (M->row[r].ev != ev[i] || !M->row[r].ev || !move_fits(&M->d->mv[r], kind)) continue;
                const OskAnimClip *c = move_clip(S, r);
                if (!c) continue;
                any = 1;
                if (strstr(M->d->mv[r].clip, "swim")) continue; /* (nobody fights from the water yet) */
                const int ahead = strstr(M->d->mv[r].event, "forward") != NULL;
                if (pass == 0 && want != ATK_BASH && ahead != (want == ATK_POWER_FWD)) continue;
                u32 late = 0;
                for (u32 k = 0; k < ATK_RESTS; k++) late |= a->atk_rest[k].row == i + 1 && a->atk_rest[k].until > G.clock;
                if (late || deg_off(rel, at[i].attack_angle) > (at[i].strike_angle > 5.f ? at[i].strike_angle : 5.f)) continue;
                HitTimes h;
                f32 dp[3] = {0.f, 0.f, 0.f}, yaw = 0.f;
                hits_in(c, 0.f, 0.f, &h);
                osk_anim_root_motion(c, &S->skel, 0.f, h.first > 0.f ? h.first : c->duration * 0.45f, 0, dp, &yaw);
                if (d > a->combat_reach + (dp[1] > 0.f ? dp[1] : 0.f) * a->scale) continue;
                if (rng_f(&a->rng) * (f32)++r_n < 1.f) r_pick = r + 1; /* several clips of one event: any of them */
            }
            if (!r_pick) continue;
            const f32 w = at[i].chance > 0.f ? at[i].chance : 0.01f;
            sum += w;
            if (rng_f(&a->rng) * sum < w) pick = r_pick, pick_at = i;
        }
    if (!pick) return any ? 0 : -1;
    const OskRecAttack *k = &at[pick_at];
    a->mv_row = (u8)pick;
    a->atk = k;
    a->combat = 3;
    a->combat_t = 0.f;
    a->combat_hit_fired = 0;
    a->atk_clip = 0;
    if (k->recovery_time > 0.f) {
        u32 o = 0;
        for (u32 i = 1; i < ATK_RESTS; i++) if (a->atk_rest[i].until < a->atk_rest[o].until) o = i;
        a->atk_rest[o].row = (u8)(pick_at + 1);
        a->atk_rest[o].until = G.clock + move_now(S, pick)->duration + k->recovery_time;
    }
    static int trace = -1;
    if (trace < 0) trace = getenv("OSK_ATTACK_TRACE") != NULL;
    if (trace)
        OSK_LOGI("actor: f%u %08x attacks: %s (%s%s) target %.0f away, %.0f deg, reach %.0f at %.0f %.0f", (unsigned)G.frame, (unsigned)a->ref_id, M->d->mv[pick - 1].event,
                 M->d->mv[pick - 1].clip, M->d->mv[pick - 1].mirror ? ", mirrored" : "", (double)d, (double)(rel * 57.29578f), (double)a->combat_reach, (double)a->combat_target[0], (double)a->combat_target[1]);
    return 1;
}
/* Has the clips of its attacks and stance read before the first blow. */
static void moves_ready(Actor *a, AnimSet *S) {
    static const u8 kSoon[] = {OSK_MVS_CIDLE, OSK_MVS_STAG_S, OSK_MVS_BLOCK, OSK_MVS_LEFT, OSK_MVS_RIGHT, OSK_MVS_BACK};
    const u32 *ev;
    u32 n = 0;
    const MoveSet *M = moves_of(S);
    if (!M) return;
    const u32 kind = move_kind(a);
    for (u32 i = 0; i < sizeof kSoon; i++) (void)move_slot(a, S, kSoon[i]);
    const OskRecAttack *at = attacks_of(a, &ev, &n);
    for (u32 i = 0; at && i < n; i++)
        for (u32 r = 0; r < M->d->n; r++)
            if (M->row[r].ev == ev[i] && (at[i].chance > 0.f || S->armed) && move_fits(&M->d->mv[r], kind)) (void)move_clip(S, r);
}

static Actor *find_actor(u32 ref);
static f32 approach(f32 v, f32 target, f32 k);
/* ---- walking backwards and sideways, facing the target */
static int cs_step(Actor *a, const OskCollisionWorld *col, f32 ux, f32 uy, f32 v, f32 dt);
static f32 cs_face(Actor *a, f32 tx, f32 ty, f32 rate, f32 dt);
/* One frame of going along (ux, uy) with the eyes on `at`, at a walk or a run. 1 = it went, 0 = it cannot go there,
 * -1 = it has no clip for that way: it has to turn and go. */
static int side_step(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 ux, f32 uy, const f32 at[3], int fast, f32 dt) {
    const f32 ah = atan2f(at[0] - a->pos[0], at[1] - a->pos[1]), off = wrap_pi(atan2f(ux, uy) - ah);
    if (fabsf(off) < 0.6f) return -1; /* that is ahead */
    const u32 way = fabsf(off) > 2.2f ? 0u : off < 0.f ? 1u : 2u;
    u32 r = fast ? move_slot(a, S, OSK_MVS_FBACK + way) : 0;
    if (!r) r = move_slot(a, S, OSK_MVS_BACK + way);
    if (!r) return -1;
    const OskAnimClip *c = move_now(S, r);
    const f32 rate = (f32)S->mv->d->mv[r - 1].speed * 0.01f;
    if (cs_face(a, at[0], at[1], 6.f, dt) > 0.8f) { /* turns to it first */
        a->walk_w = approach(a->walk_w, 0.f, dt * 6.f);
        a->speed = 0.f;
        return 1;
    }
    a->go_row = (u8)r;
    a->walk_w = approach(a->walk_w, 1.f, dt * 4.f);
    a->run_w = 0.f;
    a->phase += c->duration > 0.f ? dt * rate / c->duration : 0.f;
    a->phase -= floorf(a->phase);
    a->t_walk = a->phase * S->clip[CLIP_WALK].duration;
    f32 v = S->mv->row[r - 1].speed;
    if (v < 10.f) v = S->walk_speed;
    return cs_step(a, col, ux, uy, v * a->walk_w * a->scale, dt);
}

/* The clip's own way over the ground from t0 on for dt: a lunge goes forward, a stagger back. It stops short of who it is at. */
static void move_carries(Actor *a, AnimSet *S, const OskCollisionWorld *col, f32 t0, f32 dt) {
    const OskAnimClip *c = move_now(S, a->mv_row);
    f32 dp[3] = {0.f, 0.f, 0.f}, yaw = 0.f;
    if (!c || !col || t0 >= c->duration) return;
    osk_anim_root_motion(c, &S->skel, t0, t0 + dt > c->duration ? c->duration - t0 : dt, 0, dp, &yaw);
    if (S->mv->d->mv[a->mv_row - 1].mirror) dp[0] = -dp[0], yaw = -yaw;
    const f32 sh = sinf(a->heading), ch = cosf(a->heading);
    f32 x = (dp[0] * ch + dp[1] * sh) * a->scale, y = (dp[1] * ch - dp[0] * sh) * a->scale;
    a->heading = wrap_pi(a->heading - yaw);
    f32 l = sqrtf(x * x + y * y);
    if (l < 1e-3f) return;
    if (a->combat == 3 && a->combat_reach > 0.f) {
        const f32 tx = a->combat_target[0] - a->pos[0], ty = a->combat_target[1] - a->pos[1], d = sqrtf(tx * tx + ty * ty);
        const f32 room = d - a->combat_reach * 0.8f; /* (nearer it stands in who it bites) */
        if (x * tx + y * ty > 0.f && l > room) {
            if (room <= 0.f) return;
            x *= room / l, y *= room / l, l = room;
        }
    }
    const f32 was = a->speed;
    (void)cs_step(a, col, x / l, y / l, l / dt, dt);
    a->speed = was;
}

/* Once a frame, before anything it does in a fight: on its guard while it has a target, the guard up while it blocks. */
static void guard_step(Actor *a, AnimSet *S, f32 dt) {
    a->go_row = 0; /* (side_step sets it again) */
    const int fights = a->combat_reach > 0.f && !a->combat_soft && !a->combat_dead;
    if (fights && !a->arm_out && !a->ci_row) a->ci_row = (u8)move_slot(a, S, OSK_MVS_CIDLE), a->ci_t = 0.f;
    a->ci_w = approach(a->ci_w, fights && !a->arm_out && move_now(S, a->ci_row) ? 1.f : 0.f, dt * 4.f);
    if (a->ci_w < 0.01f && !(fights && !a->arm_out)) a->ci_w = 0.f, a->ci_row = 0;
    else if (move_now(S, a->ci_row)) a->ci_t = osk_anim_time(move_now(S, a->ci_row), a->ci_t + dt, 1);
    if (a->blocking) {
        const u32 up = move_slot(a, S, OSK_MVS_BLOCK), hit = a->blk_hit >= 0.f && up ? move_slot(a, S, OSK_MVS_BLOCKHIT) : 0;
        if (a->blk_row != (hit ? hit : up)) a->blk_row = (u8)(hit ? hit : up), a->blk_t = 0.f;
        if (a->blk_hit >= 0.f && (!hit || a->blk_t + dt >= move_now(S, hit)->duration)) a->blk_hit = -1.f;
    } else a->blk_hit = -1.f;
    a->blk_w = approach(a->blk_w, a->blocking && a->combat != 1 && move_now(S, a->blk_row) ? 1.f : 0.f, dt * 6.f);
    if (a->blk_w < 0.01f && !a->blocking) a->blk_w = 0.f, a->blk_row = 0;
    if (move_now(S, a->blk_row)) a->blk_t = osk_anim_time(move_now(S, a->blk_row), a->blk_t + dt, 1);
}
/* A blow has landed on the guard of `ref`. */
void osk_actors_guard_hit(u32 ref) {
    Actor *a = find_actor(ref);
    if (a && a->blocking) a->blk_hit = 0.f;
}

int osk_actors_attack_now(u32 ref, OskActorAttack *o) {
    const Actor *a = find_actor(ref);
    if (!a || a->combat != 3 || !a->mv_row || !a->atk) return 0;
    const OskRecAttack *k = a->atk;
    o->damage_mult = k->damage_mult, o->stagger = k->stagger, o->knockdown = k->knockdown;
    o->angle = k->attack_angle, o->spell = k->spell, o->flags = k->flags;
    return 1;
}
int osk_actors_attack_reaches(u32 ref, const f32 at[3]) {
    const Actor *a = find_actor(ref);
    if (!a || a->combat != 3 || !a->mv_row || !a->atk) return 1;
    const f32 dx = at[0] - a->pos[0], dy = at[1] - a->pos[1], strike = a->atk->strike_angle;
    if (strike <= 0.f || strike >= 180.f || dx * dx + dy * dy < 1.f) return 1;
    return deg_off(wrap_pi(atan2f(dx, dy) - a->heading), a->atk->attack_angle) <= strike;
}
/* Staggers it by `size` (0..1), forward when the blow came from behind; a recoil is the bounce off a guard. */
static int stagger_with(Actor *a, u32 row1) {
    if (a->combat_dead || a->combat == 2) return 0;
    a->combat = 1, a->combat_t = 0.f, a->mv_row = (u8)row1, a->atk = NULL;
    return 1;
}
int osk_actors_stagger(u32 ref, f32 size, const f32 from[3]) {
    Actor *a = find_actor(ref);
    if (!a || G.sets[a->set].set_flags & OSK_ASET_DRAGON) return 0;
    AnimSet *S = &G.sets[a->set];
    static const u8 kBy[3] = {OSK_MVS_STAG_S, OSK_MVS_STAG_M, OSK_MVS_STAG_L};
    int k = size < 0.3f ? 0 : size < 0.7f ? 1 : 2;
    u32 r = 0;
    if (from && fabsf(wrap_pi(atan2f(from[0] - a->pos[0], from[1] - a->pos[1]) - a->heading)) > 1.5708f) r = move_slot(a, S, OSK_MVS_STAG_F);
    for (; !r && k >= 0; k--) r = move_slot(a, S, kBy[k]);
    return stagger_with(a, r);
}
int osk_actors_recoil(u32 ref) {
    Actor *a = find_actor(ref);
    if (!a || a->combat != 3 || !a->mv_row || G.sets[a->set].set_flags & OSK_ASET_DRAGON) return 0;
    AnimSet *S = &G.sets[a->set];
    const char *e = S->mv->d->mv[a->mv_row - 1].clip;
    const int left = strstr(e, "left") != NULL;
    u32 r = move_slot(a, S, left ? OSK_MVS_RECOIL_L : OSK_MVS_RECOIL_R);
    if (!r) r = move_slot(a, S, left ? OSK_MVS_RECOIL_R : OSK_MVS_RECOIL_L);
    return r ? stagger_with(a, r) : 0;
}
