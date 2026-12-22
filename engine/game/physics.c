/* engine/game/physics: see physics.h. */
#include "game/physics.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "core/profile.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#include "core/neon_cmp.h"
#define PHYS_NEON 1
#endif
#ifdef OSK_PHYS_DEBUG
#include <stdio.h>
#endif

#define SUBSTEP (1.f / 120.f)
#define MAX_SUBSTEPS 6
#define GRAVITY 686.7f  /* 9.81 m/s^2 at 70 units/m (unified with player/ragdoll) */
#define SLOP 0.4f       /* a corner may sink this far before it is pushed out (no jitter at rest) */
#define SPEC 3.f        /* contact planes are looked for this much beyond where a corner will be */
#define SLEEP_V 5.f
#define SLEEP_W 0.25f
#define SLEEP_S 0.5f
#define MAX_TRIS 768
#define SPHERE_PL 3u     /* a ball keeps this many contact planes (the ground and a wall, a crate's floor and walls) */
#define CACHE_TRIS 32    /* triangles kept about an awake body */
#define CORNERS 16       /* of a hull's corners, the ones that touch the world */
/* Work a frame, by count: the Vita's clock is a system call (~50 us), too dear to time each body with */
#define GATHER_TRIS 320u /* triangles gathered a frame, at least one gather (over it a body keeps its old triangles; one with none waits) */
#define FIND_MAX 12u     /* contact findings a frame (over it a body keeps last frame's planes) */
#define FIND_US 600u     /* and the time for them (Vita): over it the rest keep their planes, or wait (none yet) */
#define MAX_V 2400.f    /* units/s */
#define MAX_W 40.f      /* rad/s */
#define BOUNCE_V 90.f   /* slower than this nothing bounces */
#define WORLD_FRIC 0.5f /* the world's material (havok's hkpMaterial default, what Skyrim's statics and land have) */
#define WORLD_REST 0.4f
#define IMPACT_V 150.f

typedef struct Body {
    const OskPhysBody *def;
    u64 user;
    u16 gen;
    u8 used, awake, sphere, nc;
    u8 touch;           /* lying on another body this frame */
    u8 layer;           /* SkyrimLayer (OSK_PHYS_LAYER_*) */
    u8 keyframed;       /* 1 = MOTION_KEYFRAMED/FIXED (ObjectReference.SetMotionType): immovable, never wakes */
    f32 x[3], q[4], v[3], w[3];
    f32 px[3], pq[4];
    f32 fx[3], fq[4];   /* where it was when the frame began (rest is judged by the whole frame) */
    f32 cx[3], cq[4];   /* where it was when its contact planes were found */
    u8 cage;            /* frames since */
    s8 cache;           /* its triangle cache (P.cache), -1 none */
    u8 hold;            /* no contacts yet this frame: it waits */
    f32 im, ii[3];      /* inverse mass, inverse principal moments (inertia frame) */
    f32 rot[9];         /* inertia frame -> object space */
    f32 com[3];         /* object space */
    f32 scale, r, rr;   /* placement scale; bounding radius about x; corner radius */
    f32 fric, rest, lin_damp, ang_damp;
    f32 wfric, wrest;   /* against the world: havok's mix (geometric mean) with a static's default material */
    f32 buoyancy;       /* Archimedes buoyancy ratio (> 1 floats, < 1 sinks; default 1.15) */
    f32 still, age, impact_t;
    u32 material;
    u32 pmask;          /* corners with a contact plane this frame */
    f32 c[OSK_PHYS_MAX_VERTS][3];   /* corners, inertia frame, scaled */
    f32 pl[OSK_PHYS_MAX_VERTS][4];  /* their contact plane: n.p >= d keeps them out */
    f32 vn[OSK_PHYS_MAX_VERTS];     /* approach speed along it when found (restitution) */
} Body;

/* A triangle near an awake body, ready for its corners: plane (n.p = d) and the planes of its edges (e.p <= w inside). */
typedef struct CTri {
    f32 n[3], d;
    f32 e[3][4];
    f32 mn[3], mx[3];
    u8 terrain, pad[3];
} CTri;
typedef struct TriCache {
    u32 owner;          /* handle of the body it is for */
    f32 mn[3], mx[3];   /* the box gathered: good while the body's reach stays inside it */
    u32 n;
    CTri t[CACHE_TRIS];
} TriCache;

typedef struct PhysConstraint {
    u8 used, broken, kind, pad;
    u16 gen, pad2;
    OskPhysConstraintDef def;
} PhysConstraint;

typedef struct PhysTrap {
    u8 used, pad[3];
    u16 gen, pad2;
    f32 cd_left;
    OskTrapDef def;
} PhysTrap;

static struct {
    const OskPhysHeader *h;
    const OskPhysBody *defs;
    const f32 *verts, *planes;
    const u32 *fixed_bases, *fixed_refs;
    u32 nfixed_bases, nfixed_refs;
    Body b[OSK_PHYS_SLOTS];
    u16 gen;
    f32 carry;
    OskPhysStats st;
    OskPhysImpactFn impact;
    void *impact_user;
    OskPhysBreakFn break_fn;
    void *break_user;
    OskTrapHitFn trap_fn;
    void *trap_user;
    PhysConstraint cons[OSK_PHYS_MAX_CONSTRAINTS];
    u32 ncon;
    u16 con_gen;
    PhysTrap traps[OSK_PHYS_MAX_TRAPS];
    u32 ntraps;
    u16 trap_gen;
    f32 water_flow[3];
    OskColTri tris[MAX_TRIS];
    f32 tscore[MAX_TRIS];
    u16 tidx[MAX_TRIS];
    TriCache cache[OSK_PHYS_AWAKE];
    u32 gathers, finds;       /* this frame */
    u64 step_t0;              /* start timestamp of current osk_phys_step (for FIND_US budget) */
    const OskCollisionWorld *col;
    u32 frame_n;
    u8 in_step;  /* inside the substep loop: make_room defers (a body integrated this substep must not be put to sleep) */
    u32 keybits[512];         /* 16384 bits: osk_phys_def's quick no */
} P;

/* ---------------------------------------------------------------- math */
static inline f32 dot3(const f32 *a, const f32 *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void cross3(const f32 *a, const f32 *b, f32 *o) {
    const f32 x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}
static inline f32 norm3(f32 *a) {
    const f32 l = sqrtf(dot3(a, a));
    if (l > 1e-8f) a[0] /= l, a[1] /= l, a[2] /= l;
    return l;
}
static void qnorm(f32 *q) {
    const f32 l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-8f) for (int k = 0; k < 4; k++) q[k] /= l;
    else q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
}
static void q_to_mat(const f32 *q, f32 m[9]) {
    const f32 x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - z * w), m[2] = 2 * (x * z + y * w);
    m[3] = 2 * (x * y + z * w), m[4] = 1 - 2 * (x * x + z * z), m[5] = 2 * (y * z - x * w);
    m[6] = 2 * (x * z - y * w), m[7] = 2 * (y * z + x * w), m[8] = 1 - 2 * (x * x + y * y);
}
static void mat_to_q(const f32 m[9], f32 *q) {
    const f32 t = m[0] + m[4] + m[8];
    if (t > 0.f) {
        const f32 s = sqrtf(t + 1.f) * 2.f;
        q[3] = 0.25f * s, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const f32 s = sqrtf(1.f + m[0] - m[4] - m[8]) * 2.f;
        q[3] = (m[7] - m[5]) / s, q[0] = 0.25f * s, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        const f32 s = sqrtf(1.f + m[4] - m[0] - m[8]) * 2.f;
        q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = 0.25f * s, q[2] = (m[5] + m[7]) / s;
    } else {
        const f32 s = sqrtf(1.f + m[8] - m[0] - m[4]) * 2.f;
        q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = 0.25f * s;
    }
    qnorm(q);
}
static inline void mv(const f32 m[9], const f32 *v, f32 *o) { /* o = m v */
    const f32 x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2], y = m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
              z = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
    o[0] = x, o[1] = y, o[2] = z;
}
static inline void mtv(const f32 m[9], const f32 *v, f32 *o) { /* o = m^T v */
    const f32 x = m[0] * v[0] + m[3] * v[1] + m[6] * v[2], y = m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
              z = m[2] * v[0] + m[5] * v[1] + m[8] * v[2];
    o[0] = x, o[1] = y, o[2] = z;
}
/* q turned by the small world rotation d (axis * angle) */
static void qturn(f32 *q, f32 dx, f32 dy, f32 dz) {
    const f32 x = q[0], y = q[1], z = q[2], w = q[3];
    q[0] += 0.5f * (dx * w + dy * z - dz * y);
    q[1] += 0.5f * (dy * w + dz * x - dx * z);
    q[2] += 0.5f * (dz * w + dx * y - dy * x);
    q[3] += 0.5f * (-dx * x - dy * y - dz * z);
    qnorm(q);
}

/* ---------------------------------------------------------------- table */
/* a bit per hashed mesh key: a cell's every ref asks, and almost none have a body */
static inline u32 key_bit(u64 k) { return (u32)((k ^ (k >> 29) ^ (k >> 47)) & 16383u); }

int osk_phys_set_table(const void *payload, u32 size) {
    memset(&P.h, 0, sizeof P.h), P.defs = NULL, P.verts = P.planes = NULL;
    P.fixed_bases = P.fixed_refs = NULL, P.nfixed_bases = P.nfixed_refs = 0u;
    const OskPhysHeader *h = (const OskPhysHeader *)payload;
    if (!h || size < sizeof *h || h->magic != OSK_PHYSICS_MAGIC ||
        (h->version != 2u && h->version != OSK_PHYSICS_VERSION))
        return 0;
    const u32 nfb = h->version >= 3u ? h->fixed_base_count : 0u;
    const u32 nfr = h->version >= 3u ? h->fixed_ref_count : 0u;
    const u64 need = sizeof *h + (u64)h->body_count * sizeof(OskPhysBody) + (u64)h->vert_count * 12u +
                     (u64)h->plane_count * 16u + (u64)nfb * 4u + (u64)nfr * 4u;
    if (need > size) return 0;
    P.h = h;
    P.defs = (const OskPhysBody *)(h + 1);
    P.verts = (const f32 *)(const void *)(P.defs + h->body_count);
    P.planes = P.verts + h->vert_count * 3u;
    P.fixed_bases = (const u32 *)(const void *)(P.planes + h->plane_count * 4u);
    P.fixed_refs = P.fixed_bases + nfb;
    P.nfixed_bases = nfb, P.nfixed_refs = nfr;
    for (u32 i = 0; i < h->body_count; i++) {
        const OskPhysBody *d = &P.defs[i];
        if (d->vert_first + d->vert_count > h->vert_count || d->plane_first + d->plane_count > h->plane_count ||
            d->vert_count > OSK_PHYS_MAX_VERTS || !d->vert_count) {
            P.h = NULL;
            P.fixed_bases = P.fixed_refs = NULL, P.nfixed_bases = P.nfixed_refs = 0u;
            return 0;
        }
    }
    memset(P.keybits, 0, sizeof P.keybits);
    for (u32 i = 0; i < h->body_count; i++) {
        const u32 k = key_bit(P.defs[i].mesh_key);
        P.keybits[k >> 5] |= 1u << (k & 31u);
    }
    return 1;
}
static int u32_sorted_has(const u32 *arr, u32 n, u32 v) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        const u32 m = (lo + hi) >> 1;
        if (arr[m] < v) lo = m + 1;
        else hi = m;
    }
    return lo < n && arr[lo] == v;
}
int osk_phys_is_fixed_base(u32 base_form) { return P.h ? u32_sorted_has(P.fixed_bases, P.nfixed_bases, base_form) : 0; }
int osk_phys_is_fixed_ref(u32 ref_form) { return P.h ? u32_sorted_has(P.fixed_refs, P.nfixed_refs, ref_form) : 0; }
static int layer_mass_char_pushable(u8 layer, f32 mass) {
    /* TESV.exe 0x00d1a206 & 0x00d635c1 (fMoveLimitMass = 95 kg), 0x00d313e0 (bhkCollisionFilter:
     * L_DEBRIS_SMALL does not collide with CHARCONTROLLER), 0x00d1a21c (L_PROJECTILE mult = 0). */
    if (mass <= 0.f || mass >= OSK_PHYS_MOVE_LIMIT_MASS) return 0;
    if (layer == OSK_PHYS_LAYER_DEBRIS_SMALL || layer == OSK_PHYS_LAYER_PROJECTILE ||
        layer == OSK_PHYS_LAYER_NONCOLLIDABLE)
        return 0;
    return 1;
}
int osk_phys_char_can_push(const OskPhysBody *def) { return def ? layer_mass_char_pushable(def->layer, def->mass) : 0; }
f32 osk_phys_def_low(const OskPhysBody *def, const f32 m[12]) {
    f32 low = 1e9f;
    for (u32 i = 0; def && i < def->vert_count; i++) low = fminf(low, dot3(m + 8, P.verts + (def->vert_first + i) * 3u));
    return low < 1e9f ? low : 0.f;
}
u32 osk_phys_def_count(void) { return P.h ? P.h->body_count : 0u; }
const OskPhysBody *osk_phys_def(u64 key) {
    if (!P.h) return NULL;
    const u32 kb = key_bit(key);
    if (!(P.keybits[kb >> 5] >> (kb & 31u) & 1u)) return NULL; /* (most meshes a cell asks about have none) */
    u32 lo = 0, hi = P.h->body_count;
    while (lo < hi) {
        const u32 m = (lo + hi) / 2;
        if (P.defs[m].mesh_key < key) lo = m + 1;
        else hi = m;
    }
    return lo < P.h->body_count && P.defs[lo].mesh_key == key ? &P.defs[lo] : NULL;
}

/* ---------------------------------------------------------------- bodies */
static Body *body_of(u32 h) {
    const u32 i = (h & 0xFFFFu) - 1u;
    if (!h || i >= OSK_PHYS_SLOTS || !P.b[i].used || P.b[i].gen != (u16)(h >> 16)) return NULL;
    return &P.b[i];
}
static u32 handle_of(const Body *b) { return (u32)b->gen << 16 | (u32)(b - P.b + 1); }

static u32 awake_count(void) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) n += P.b[i].used && P.b[i].awake;
    return n;
}
static void sleep_body(Body *b) {
    b->awake = 0, b->still = 0.f;
    memset(b->v, 0, sizeof b->v), memset(b->w, 0, sizeof b->w);
    P.st.slept++;
}
/* Room for one more awake body: the one awake longest goes to sleep. */
static void make_room(void) {
    /* wake_with_contacts runs inside the substep loop: sleeping the oldest body there zeroed the velocity of a body
     * that had already integrated this substep (x moved, v = 0, its own end-of-substep velocity pass skipped). The
     * cap is enforced once the step is over instead (osk_phys_step: over-cap bodies sleep after their final pose). */
    if (P.in_step) return;
    if (awake_count() < OSK_PHYS_AWAKE) return;
    Body *old = NULL;
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++)
        if (P.b[i].used && P.b[i].awake && (!old || P.b[i].age > old->age)) old = &P.b[i];
    if (old) sleep_body(old);
}
static int layers_collide(u8 la, u8 lb) {
    /* Skyrim LE bhkCollisionFilter: L_NONCOLLIDABLE never collides; L_DEBRIS_SMALL does not collide with
     * dynamic clutter/props/weapons/other dynamic bodies (only static world/terrain). */
    if (la == OSK_PHYS_LAYER_NONCOLLIDABLE || lb == OSK_PHYS_LAYER_NONCOLLIDABLE) return 0;
    if (la == OSK_PHYS_LAYER_DEBRIS_SMALL || lb == OSK_PHYS_LAYER_DEBRIS_SMALL) return 0;
    return 1;
}

static void wake(Body *b) {
    if (b->awake || b->keyframed) return;
    make_room();
    b->awake = 1, b->still = 0.f, b->age = 0.f, b->cage = 0, b->pmask = 0, b->hold = 0;
    memcpy(b->px, b->x, sizeof b->px), memcpy(b->pq, b->q, sizeof b->pq);
    memcpy(b->fx, b->x, sizeof b->fx), memcpy(b->fq, b->q, sizeof b->fq);
    P.st.woke++;
}

static Body *new_slot(void) {
    Body *free_b = NULL, *sleeper = NULL;
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        if (!P.b[i].used) { free_b = &P.b[i]; break; }
        if (!P.b[i].awake && (!sleeper || P.b[i].age > sleeper->age)) sleeper = &P.b[i];
    }
    Body *b = free_b ? free_b : sleeper; /* full: the longest asleep gives its slot up (it keeps its last pose
                                            through the caller, who owns where things lie) */
    if (!b) return NULL;
    const u16 g = (u16)(++P.gen ? P.gen : ++P.gen);
    memset(b, 0, offsetof(Body, c));
    b->gen = g;
    b->used = 1;
    b->cache = -1;
    return b;
}

static void place(Body *b, const f32 world[12]) {
    const f32 s = sqrtf(world[0] * world[0] + world[4] * world[4] + world[8] * world[8]);
    b->scale = s > 1e-4f ? s : 1.f;
    f32 Rw[9], R[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) Rw[i * 3 + j] = world[i * 4 + j] / b->scale;
    /* R(q) = Rw * rot (object rotation times inertia frame) */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) R[i * 3 + j] = Rw[i * 3] * b->rot[j] + Rw[i * 3 + 1] * b->rot[3 + j] + Rw[i * 3 + 2] * b->rot[6 + j];
    mat_to_q(R, b->q);
    for (int i = 0; i < 3; i++)
        b->x[i] = world[i * 4] * b->com[0] + world[i * 4 + 1] * b->com[1] + world[i * 4 + 2] * b->com[2] + world[i * 4 + 3];
    memcpy(b->px, b->x, sizeof b->px), memcpy(b->pq, b->q, sizeof b->pq);
}

u32 osk_phys_add(const OskPhysBody *def, const f32 world[12], u64 user, int wake_it) {
    if (!def || !P.h) return OSK_PHYS_NONE;
    Body *b = new_slot();
    if (!b) return OSK_PHYS_NONE;
    b->def = def, b->user = user;
    memcpy(b->rot, def->rot, sizeof b->rot), memcpy(b->com, def->com, sizeof b->com);
    place(b, world);
    const f32 s = b->scale, m = def->mass > 0.05f ? def->mass : 0.05f;
    b->im = 1.f / m;
    for (int k = 0; k < 3; k++) {
        f32 I = def->inertia[k] * s * s;
        const f32 lo = m * def->radius * def->radius * s * s * 0.02f; /* a sliver spins, but not wildly */
        b->ii[k] = 1.f / (I > lo ? I : (lo > 1e-6f ? lo : 1e-6f));
    }
    const f32 *v = P.verts + def->vert_first * 3u;
    f32 all[OSK_PHYS_MAX_VERTS][3];
    const u32 nv = def->vert_count;
    for (u32 i = 0; i < nv; i++) {
        const f32 o[3] = {v[i * 3] - def->com[0], v[i * 3 + 1] - def->com[1], v[i * 3 + 2] - def->com[2]};
        mtv(b->rot, o, all[i]);
        for (int k = 0; k < 3; k++) all[i][k] *= s;
    }
    /* at most CORNERS of them touch the world: the extremes along each axis, then the farthest from those taken (the
     * hull's shape, at half the cost of every corner on the Vita) */
    u32 take[OSK_PHYS_MAX_VERTS], nt = 0;
    u8 used[OSK_PHYS_MAX_VERTS] = {0};
    if (nv <= CORNERS) for (u32 i = 0; i < nv; i++) take[nt++] = i;
    else {
        for (int a = 0; a < 6; a++) {
            u32 m = 0;
            for (u32 i = 1; i < nv; i++)
                if ((a & 1) ? all[i][a >> 1] < all[m][a >> 1] : all[i][a >> 1] > all[m][a >> 1]) m = i;
            if (!used[m]) used[m] = 1, take[nt++] = m;
        }
        while (nt < CORNERS) {
            u32 m = 0;
            f32 md = -1.f;
            for (u32 i = 0; i < nv; i++) {
                if (used[i]) continue;
                f32 dmin = 1e30f;
                for (u32 k = 0; k < nt; k++) {
                    const f32 dx = all[i][0] - all[take[k]][0], dy = all[i][1] - all[take[k]][1], dz = all[i][2] - all[take[k]][2];
                    const f32 d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 < dmin) dmin = d2;
                }
                if (dmin > md) md = dmin, m = i;
            }
            used[m] = 1, take[nt++] = m;
        }
    }
    b->nc = (u8)nt;
    for (u32 i = 0; i < nt; i++) memcpy(b->c[i], all[take[i]], 12);
    b->r = def->radius * s, b->rr = 0.25f;
    b->fric = def->friction > 0.05f ? def->friction : 0.05f;
    b->rest = def->restitution < 0.f ? 0.f : def->restitution > 0.9f ? 0.9f : def->restitution;
    b->lin_damp = def->lin_damp, b->ang_damp = def->ang_damp > 0.01f ? def->ang_damp : 0.01f;
    b->wfric = sqrtf(b->fric * WORLD_FRIC), b->wrest = sqrtf(b->rest * WORLD_REST);
    b->buoyancy = m > 25.f ? 0.65f : 1.15f;
    b->material = def->material;
    b->layer = def->layer ? def->layer : (u8)OSK_PHYS_LAYER_CLUTTER;
    if (wake_it) wake(b);
    return handle_of(b);
}

u32 osk_phys_add_sphere(f32 radius, f32 mass, const f32 world[12], u64 user) {
    Body *b = new_slot();
    if (!b) return OSK_PHYS_NONE;
    b->user = user, b->sphere = 1, b->nc = SPHERE_PL; /* one point; its "corners" are the planes it touches at once */
    const f32 I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    memcpy(b->rot, I, sizeof I);
    place(b, world);
    b->scale = 1.f;
    const f32 r_safe = (isfinite(radius) && radius > 0.05f) ? radius : 0.05f;
    const f32 m = (isfinite(mass) && mass > 0.05f) ? mass : 0.05f;
    const f32 ii = 1.f / (0.4f * m * r_safe * r_safe);
    b->im = 1.f / m, b->ii[0] = b->ii[1] = b->ii[2] = ii;
    b->r = b->rr = r_safe;
    b->fric = 0.6f, b->rest = 0.15f, b->lin_damp = 0.05f, b->ang_damp = 0.4f;
    b->wfric = sqrtf(b->fric * WORLD_FRIC), b->wrest = sqrtf(b->rest * WORLD_REST);
    b->buoyancy = m > 25.f ? 0.65f : 1.15f;
    b->layer = (u8)OSK_PHYS_LAYER_CLUTTER;
    wake(b);
    return handle_of(b);
}

void osk_phys_remove(u32 h) {
    Body *b = body_of(h);
    if (b) b->used = 0, b->awake = 0;
}
void osk_phys_clear(void) {
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) P.b[i].used = P.b[i].awake = 0;
    osk_phys_clear_constraints();
    osk_phys_clear_traps();
}
u32 osk_phys_find(u64 user) {
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++)
        if (P.b[i].used && P.b[i].user == user) return handle_of(&P.b[i]);
    return OSK_PHYS_NONE;
}
u64 osk_phys_user(u32 h) {
    const Body *b = body_of(h);
    return b ? b->user : 0u;
}
int osk_phys_awake(u32 h) {
    const Body *b = body_of(h);
    return b && b->awake;
}
int osk_phys_is_keyframed(u32 h) {
    const Body *b = body_of(h);
    return b && b->keyframed;
}
int osk_phys_set_motion_type(u32 ref_form_id, int keyframed) {
    if (!ref_form_id) return 0;
    int updated = 0;
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        Body *b = &P.b[i];
        if (!b->used || b->user != (u64)ref_form_id) continue;
        if (keyframed) {
            b->keyframed = 1;
            b->awake = 0;
            b->still = 0.f;
            memset(b->v, 0, sizeof b->v);
            memset(b->w, 0, sizeof b->w);
        } else {
            b->keyframed = 0;
            wake(b);
        }
        updated = 1;
    }
    return updated;
}

void osk_phys_push(u32 h, const f32 at[3], const f32 vel[3]) {
    Body *b = body_of(h);
    if (!b || b->keyframed) return;
    wake(b);
    for (int k = 0; k < 3; k++) b->v[k] += vel[k];
    if (at && !b->sphere) { /* an off-centre blow turns it: as an impulse m * vel at `at` */
        f32 r[3] = {at[0] - b->x[0], at[1] - b->x[1], at[2] - b->x[2]}, L[3], R[9], lb[3];
        const f32 m = 1.f / b->im, J[3] = {vel[0] * m, vel[1] * m, vel[2] * m};
        cross3(r, J, L);
        q_to_mat(b->q, R);
        mtv(R, L, lb);
        for (int k = 0; k < 3; k++) lb[k] *= b->ii[k];
        mv(R, lb, L);
        for (int k = 0; k < 3; k++) b->w[k] += L[k];
    }
}
void osk_phys_set_damping(u32 h, f32 lin, f32 ang) {
    Body *b = body_of(h);
    if (b) b->lin_damp = lin > 0.f ? lin : 0.f, b->ang_damp = ang > 0.01f ? ang : 0.01f;
}
void osk_phys_spin(u32 h, const f32 w[3]) {
    Body *b = body_of(h);
    if (!b || b->keyframed) return;
    wake(b);
    for (int k = 0; k < 3; k++) b->w[k] += w[k];
}

int osk_phys_matrix(u32 h, f32 world[12]) {
    const Body *b = body_of(h);
    if (!b) return 0;
    f32 R[9], M[9];
    q_to_mat(b->q, R);
    /* object -> world rotation = R(q) * rot^T, scaled */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            M[i * 3 + j] = (R[i * 3] * b->rot[j * 3] + R[i * 3 + 1] * b->rot[j * 3 + 1] + R[i * 3 + 2] * b->rot[j * 3 + 2]) * b->scale;
    for (int i = 0; i < 3; i++) {
        world[i * 4] = M[i * 3], world[i * 4 + 1] = M[i * 3 + 1], world[i * 4 + 2] = M[i * 3 + 2];
        world[i * 4 + 3] = b->x[i] - (M[i * 3] * b->com[0] + M[i * 3 + 1] * b->com[1] + M[i * 3 + 2] * b->com[2]);
    }
    return 1;
}
int osk_phys_sphere(u32 h, f32 c[3], f32 *r) {
    const Body *b = body_of(h);
    if (!b) return 0;
    memcpy(c, b->x, 12);
    *r = b->r;
    return 1;
}
u32 osk_phys_list(u32 *out, u32 max) {
    u32 n = 0;
    for (u32 i = 0; i < OSK_PHYS_SLOTS && n < max; i++)
        if (P.b[i].used) out[n++] = handle_of(&P.b[i]);
    return n;
}
void osk_phys_set_impact_fn(OskPhysImpactFn fn, void *user) { P.impact = fn, P.impact_user = user; }
const OskPhysStats *osk_phys_stats(void) { return &P.st; }

/* ---------------------------------------------------------------- solver */
/* Moves b so that its point at arm r (world, from x) goes `d` (world); returns the generalised inverse mass used. */
static void shift(Body *b, const f32 R[9], const f32 *r, const f32 *n, f32 lambda) {
    f32 rn[3], t[3];
    for (int k = 0; k < 3; k++) b->x[k] += n[k] * lambda * b->im;
    cross3(r, n, rn);
    mtv(R, rn, t);
    for (int k = 0; k < 3; k++) t[k] *= b->ii[k] * lambda;
    mv(R, t, rn);
    qturn(b->q, rn[0], rn[1], rn[2]);
}
/* Split-impulse mirror of shift() on (px, pq): resolves pre-existing static overlap without turning it into
 * spurious velocity (v = (x - px) / h) when a body wakes slightly sunk into cobblestones/floors. */
static void shift_prev(Body *b, const f32 Rp[9], const f32 *r, const f32 *n, f32 lambda) {
    f32 rn[3], t[3];
    for (int k = 0; k < 3; k++) b->px[k] += n[k] * lambda * b->im;
    cross3(r, n, rn);
    mtv(Rp, rn, t);
    for (int k = 0; k < 3; k++) t[k] *= b->ii[k] * lambda;
    mv(Rp, t, rn);
    qturn(b->pq, rn[0], rn[1], rn[2]);
}
static f32 inv_mass_at(const Body *b, const f32 R[9], const f32 *r, const f32 *n) {
    f32 rn[3], t[3];
    cross3(r, n, rn);
    mtv(R, rn, t);
    return b->im + t[0] * t[0] * b->ii[0] + t[1] * t[1] * b->ii[1] + t[2] * t[2] * b->ii[2];
}
static void corner_world(const Body *b, const f32 R[9], u32 i, f32 r[3], f32 p[3]) {
    if (b->sphere) r[0] = r[1] = r[2] = 0.f;
    else mv(R, b->c[i], r);
    for (int k = 0; k < 3; k++) p[k] = b->x[k] + r[k];
}

static u32 handle_of(const Body *b);

/* Gathers the triangles about b into a cache (the nearest CACHE_TRIS), with their planes and edge planes. */
static int cache_fill(Body *b, f32 dt) {
    TriCache *tc = NULL;
    const u32 me = handle_of(b);
    if (b->cache >= 0 && P.cache[b->cache].owner == me) tc = &P.cache[b->cache];
    for (u32 k = 0; k < OSK_PHYS_AWAKE && !tc; k++) { /* a free one: its owner is gone or asleep */
        const u32 o = P.cache[k].owner, oi = (o & 0xFFFFu) - 1u;
        if (!o || oi >= OSK_PHYS_SLOTS || !P.b[oi].used || !P.b[oi].awake || P.b[oi].gen != (u16)(o >> 16) || P.b[oi].cache != (s8)k)
            tc = &P.cache[k], b->cache = (s8)k;
    }
    if (!tc) return 0;
    tc->owner = me;
    /* the box it can reach in the next three frames (stretched along its motion only, so a fast one does not
     * gather a big cube) with some room to spare */
    const f32 T = 3.f * dt, ext = b->r + b->rr + SPEC + 12.f;
    f32 mn[3], mx[3], go[3] = {b->v[0] * T, b->v[1] * T, b->v[2] * T - 0.5f * GRAVITY * T * T};
    for (int k = 0; k < 3; k++)
        mn[k] = b->x[k] - ext + (go[k] < 0.f ? go[k] : 0.f), mx[k] = b->x[k] + ext + (go[k] > 0.f ? go[k] : 0.f);
    const f32 Rq = ext + sqrtf(dot3(go, go)); /* no corner gets further than this from x before it gathers again */
    const u64 tg0 = osk_time_us();
    const u32 nt = osk_collision_gather(P.col, mn, mx, P.tris, MAX_TRIS);
    const u64 tg1 = osk_time_us();
    P.st.gather_us += (f32)(tg1 - tg0);
    P.st.tris += nt;
    u32 nk = 0;
    for (u32 t = 0; t < nt; t++) {
        const f32 *a = P.tris[t].v[0], *bb = P.tris[t].v[1], *c = P.tris[t].v[2];
        f32 e1[3] = {bb[0] - a[0], bb[1] - a[1], bb[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]}, n[3];
        cross3(e1, e2, n);
        const f32 nn = dot3(n, n); /* (unnormalised: compared squared, no root) */
        if (nn < 1e-12f) continue;
        const f32 sx = n[0] * (b->x[0] - a[0]) + n[1] * (b->x[1] - a[1]) + n[2] * (b->x[2] - a[2]);
        const f32 rs = Rq + (P.tris[t].owner == OSK_COL_OWNER_NONE ? 24.f : 0.f);
        if (sx * sx > rs * rs * nn) continue;
        /* nearest first: how far the body's centre is from the triangle's box (and the box is in the gathered one) */
        f32 dd = 0.f;
        int out = 0;
        for (int k = 0; k < 3; k++) {
            const f32 lo = fminf(a[k], fminf(bb[k], c[k])), hi = fmaxf(a[k], fmaxf(bb[k], c[k]));
            out |= lo > mx[k] || hi < mn[k];
            const f32 o = b->x[k] < lo ? lo - b->x[k] : b->x[k] > hi ? b->x[k] - hi : 0.f;
            dd += o * o;
        }
        if (out || dd > Rq * Rq) continue;
        P.tidx[nk] = (u16)t, P.tscore[nk] = dd, nk++;
    }
    if (nk > CACHE_TRIS) { /* keep the nearest (quickselect: the first CACHE_TRIS end up the nearest, in no order) */
        u32 lo = 0, hi = nk - 1;
        const u32 want = CACHE_TRIS - 1;
        while (lo < hi) {
            const f32 pv = P.tscore[(lo + hi) >> 1];
            u32 i = lo, j = hi;
            while (i <= j) {
                while (P.tscore[i] < pv) i++;
                while (P.tscore[j] > pv) j--;
                if (i <= j) {
                    const f32 sc = P.tscore[i];
                    const u16 ix = P.tidx[i];
                    P.tscore[i] = P.tscore[j], P.tidx[i] = P.tidx[j];
                    P.tscore[j] = sc, P.tidx[j] = ix;
                    i++;
                    if (j == 0) break;
                    j--;
                }
            }
            if (want <= j) hi = j;
            else if (want >= i) lo = i;
            else break;
        }
        nk = CACHE_TRIS;
    }
    for (u32 k = 0; k < nk; k++) {
        const OskColTri *src = &P.tris[P.tidx[k]];
        CTri *ct = &tc->t[k];
        const f32 *v[3] = {src->v[0], src->v[1], src->v[2]};
        f32 e1[3] = {v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]}, e2[3] = {v[2][0] - v[0][0], v[2][1] - v[0][1], v[2][2] - v[0][2]};
        /* the face normal and the three edge normals (in the face, across each edge) all from the unnormalised
         * normal, then normalised together: one reciprocal square root for the four */
        f32 n[3], en[3][3], l2[4] __attribute__((aligned(16))), il[4] __attribute__((aligned(16)));
        cross3(e1, e2, n);
        for (int e = 0; e < 3; e++) {
            const f32 *u = v[e], *w = v[(e + 1) % 3];
            const f32 ed[3] = {w[0] - u[0], w[1] - u[1], w[2] - u[2]};
            cross3(ed, n, en[e]);
            l2[1 + e] = dot3(en[e], en[e]);
        }
        l2[0] = dot3(n, n);
#ifdef PHYS_NEON
        {
            const float32x4_t x = vmaxq_f32(vld1q_f32(l2), vdupq_n_f32(1e-30f));
            float32x4_t r = vrsqrteq_f32(x);
            r = vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
            r = vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
            vst1q_f32(il, r);
        }
#else
        for (int q = 0; q < 4; q++) il[q] = l2[q] > 1e-30f ? 1.f / sqrtf(l2[q]) : 0.f;
#endif
        for (int k2 = 0; k2 < 3; k2++) ct->n[k2] = n[k2] * il[0];
        ct->terrain = src->owner == OSK_COL_OWNER_NONE;
        if (ct->terrain && ct->n[2] < 0.f) ct->n[0] = -ct->n[0], ct->n[1] = -ct->n[1], ct->n[2] = -ct->n[2]; /* terrain faces up */
        ct->d = dot3(ct->n, v[0]);
        for (int e = 0; e < 3; e++) {
            const f32 *u = v[e], *o = v[(e + 2) % 3];
            f32 *E = ct->e[e];
            E[0] = en[e][0] * il[1 + e], E[1] = en[e][1] * il[1 + e], E[2] = en[e][2] * il[1 + e];
            f32 eo = dot3(E, u);
            if (dot3(E, o) - eo > 0.f) E[0] = -E[0], E[1] = -E[1], E[2] = -E[2], eo = -eo; /* outwards */
            E[3] = eo;
        }
        for (int a = 0; a < 3; a++) {
            ct->mn[a] = fminf(v[0][a], fminf(v[1][a], v[2][a]));
            ct->mx[a] = fmaxf(v[0][a], fmaxf(v[1][a], v[2][a]));
        }
    }
    tc->n = nk;
    memcpy(tc->mn, mn, 12), memcpy(tc->mx, mx, 12);
    P.st.kept += nk;
    return 1;
}

/* Contact planes for b's corners from the triangles near it (once a frame; the triangles from its cache, gathered
 * again when it has gone too far from where they were). Returns 0 when it has to wait for a gather. */
static int find_contacts(Body *b, f32 dt) {
    const f32 la = 2.f * dt; /* planes look two frames ahead: a body may keep them a frame (budget, slow) */
    const f32 sp = sqrtf(dot3(b->v, b->v)) + sqrtf(dot3(b->w, b->w)) * b->r, reach = sp * la + SPEC + b->rr;
    TriCache *tc = b->cache >= 0 && P.cache[b->cache].owner == handle_of(b) ? &P.cache[b->cache] : NULL;
    int stale = 0;
    if (tc) {
        /* where its corners can get to before the next find (they look la ahead) must be inside the box */
        const f32 ext = b->r + b->rr + SPEC;
        for (int k = 0; k < 3 && !stale; k++) {
            const f32 go = b->v[k] * la - (k == 2 ? 0.5f * GRAVITY * la * la : 0.f);
            stale = b->x[k] - ext + (go < 0.f ? go : 0.f) < tc->mn[k] || b->x[k] + ext + (go > 0.f ? go : 0.f) > tc->mx[k];
        }
    }
    if (stale && P.gathers && P.st.tris >= GATHER_TRIS) { /* over budget: the old ones a frame longer */
        P.st.stale++;
        stale = 0;
    }
    if (!tc || stale) {
        if (!tc && P.gathers && P.st.tris >= GATHER_TRIS) return 0;
        P.gathers++;
        const int ok = cache_fill(b, dt);
        if (!ok) return 0;
        tc = &P.cache[b->cache];
    }
    f32 Rm[9], p[OSK_PHYS_MAX_VERTS][3], vc[OSK_PHYS_MAX_VERTS][3], best[OSK_PHYS_MAX_VERTS];
    f32 sx4[OSK_PHYS_MAX_VERTS] __attribute__((aligned(16))), sy4[OSK_PHYS_MAX_VERTS] __attribute__((aligned(16))),
        sz4[OSK_PHYS_MAX_VERTS] __attribute__((aligned(16)));
    q_to_mat(b->q, Rm);
    f32 lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, vmax2 = 0.f;
    const u32 ncp = b->sphere ? 1u : b->nc; /* (a ball: its middle, once) */
    f32 spl[SPHERE_PL][4], svn[SPHERE_PL], sbest[SPHERE_PL];
    u32 ns = 0;
    for (u32 i = 0; i < ncp; i++) {
        f32 r[3];
        corner_world(b, Rm, i, r, p[i]);
        cross3(b->w, r, vc[i]);
        for (int k = 0; k < 3; k++) vc[i][k] += b->v[k];
        vc[i][2] -= GRAVITY * dt;
        const f32 v2 = dot3(vc[i], vc[i]);
        if (v2 > vmax2) vmax2 = v2;
        best[i] = 1e30f;
        sx4[i] = p[i][0], sy4[i] = p[i][1], sz4[i] = p[i][2];
        for (int k = 0; k < 3; k++) lo[k] = fminf(lo[k], p[i][k]), hi[k] = fmaxf(hi[k], p[i][k]);
    }
    const u32 n4 = (ncp + 3u) & ~3u;
    for (u32 i = ncp; i < n4; i++) sx4[i] = sx4[0], sy4[i] = sy4[0], sz4[i] = sz4[0]; /* (padding lanes, ignored) */
    /* a corner further than this above a plane cannot reach it this frame */
    const f32 bound = b->rr + SPEC + sqrtf(vmax2) * la, deep = b->rr + 24.f, pad = bound > deep ? bound : deep;
    for (int k = 0; k < 3; k++) lo[k] -= pad, hi[k] += pad;
    const f32 Rb = b->r + reach;
    for (u32 t = 0; t < tc->n; t++) {
        const CTri *ct = &tc->t[t];
        const f32 sxc = dot3(ct->n, b->x) - ct->d;
        if (sxc > Rb || sxc < -Rb - (ct->terrain ? 24.f : 0.f)) continue;
        if (hi[0] < ct->mn[0] || lo[0] > ct->mx[0] || hi[1] < ct->mn[1] || lo[1] > ct->mx[1] || hi[2] < ct->mn[2] || lo[2] > ct->mx[2])
            continue;
        /* corners near enough to the plane, four at a time */
        const f32 slo = ct->terrain ? -deep : -pad, shi = ct->terrain ? bound : pad;
        const f32 slack = b->rr + 0.5f;
        for (u32 g = 0; g < n4; g += 4) {
            u32 lanes = 0xFu; /* which of the four may touch it (plane and edges, as below) */
#ifdef PHYS_NEON
            const float32x4_t X = vld1q_f32(sx4 + g), Y = vld1q_f32(sy4 + g), Z = vld1q_f32(sz4 + g);
            const float32x4_t s4 = vsubq_f32(vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(X, ct->n[0]), Y, ct->n[1]), Z, ct->n[2]), vdupq_n_f32(ct->d));
            uint32x4_t m4 = vandq_u32(osk_vcgeq_f32(s4, vdupq_n_f32(slo)), osk_vcleq_f32(s4, vdupq_n_f32(shi)));
            const float32x4_t sl4 = vdupq_n_f32(slack);
            for (int e = 0; e < 3; e++) {
                const float32x4_t d4 = vsubq_f32(vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(X, ct->e[e][0]), Y, ct->e[e][1]), Z, ct->e[e][2]),
                                                 vdupq_n_f32(ct->e[e][3]));
                m4 = vandq_u32(m4, osk_vcleq_f32(d4, sl4));
            }
            const uint32x2_t m2 = vorr_u32(vget_low_u32(m4), vget_high_u32(m4));
            if (!(vget_lane_u32(m2, 0) | vget_lane_u32(m2, 1))) continue;
            u32 mk[4];
            vst1q_u32(mk, m4);
            lanes = (mk[0] & 1u) | (mk[1] & 2u) | (mk[2] & 4u) | (mk[3] & 8u);
#endif
            const u32 ge = g + 4u < ncp ? g + 4u : ncp;
            for (u32 i = g; i < ge; i++) {
                if (!(lanes >> (i - g) & 1u)) continue;
                f32 s = dot3(ct->n, p[i]) - ct->d, sg = 1.f;
                if (s < slo || s > shi) continue;
                /* two-sided: the side the corner is on (a little behind still counts as in front: it sank, it did
                 * not pass through); terrain only from above. A ball: its middle (one coming at a wall's back face is
                 * not sunk through the front) */
                if (s < -(b->sphere ? 2.f : b->rr + 2.f) && !ct->terrain) s = -s, sg = -1.f;
                if (s < -deep || s >= best[i]) continue;
                /* over the triangle (with the corner's radius to spare)? Not below its plane and past an edge: that corner
                 * is beside the face, not on it (a head rolled against a block's side is not under its top: the
                 * side's own face holds it; with the top's plane it went up 12 units in a substep) */
                const f32 sk = s >= 0.f ? slack : 0.5f;
                u32 ek = 3u;
                f32 emax = 0.f;
                for (u32 e = 0; e < 3u; e++) {
                    const f32 ex = dot3(ct->e[e], p[i]) - ct->e[e][3];
                    if (ex > emax) emax = ex, ek = e;
                }
                if (emax > sk) continue;
                f32 nn[3] = {ct->n[0] * sg, ct->n[1] * sg, ct->n[2] * sg}, dist = s;
                if (ek < 3u && s >= 0.f) { /* past an edge, above the face: it touches the edge, from the edge out (a ball
                                            * rolls over a table's edge once its middle is past it) */
                    dist = sqrtf(s * s + emax * emax);
                    if (dist >= best[i]) continue;
                    if (dist > 1e-6f) {
                        const f32 id = 1.f / dist;
                        for (int k = 0; k < 3; k++) nn[k] = (nn[k] * s + ct->e[ek][k] * emax) * id;
                    }
                }
                const f32 vn = dot3(vc[i], nn);
                if (dist > b->rr + SPEC + (vn < 0.f ? -vn * la : 0.f)) continue;
                if (b->sphere) { /* the nearest planes that face different ways (one per wall it can touch) */
                    u32 k = 0;
                    while (k < ns && dot3(spl[k], nn) < 0.9f) k++;
                    if (k == ns) { /* a new way: in place of the farthest when full */
                        if (ns < SPHERE_PL) k = ns++;
                        else {
                            k = 0;
                            for (u32 q = 1; q < ns; q++)
                                if (sbest[q] > sbest[k]) k = q;
                            if (dist >= sbest[k]) continue;
                        }
                    } else if (dist >= sbest[k]) continue;
                    sbest[k] = dist, svn[k] = vn;
                    spl[k][0] = nn[0], spl[k][1] = nn[1], spl[k][2] = nn[2], spl[k][3] = dot3(nn, p[i]) - dist + b->rr;
                    if (ns == SPHERE_PL) { /* the farthest kept bounds what is still worth a look */
                        f32 far = sbest[0];
                        for (u32 q = 1; q < ns; q++) far = sbest[q] > far ? sbest[q] : far;
                        best[i] = far;
                    }
                    continue;
                }
                best[i] = dist;
                b->pl[i][0] = nn[0], b->pl[i][1] = nn[1], b->pl[i][2] = nn[2];
                b->pl[i][3] = dot3(nn, p[i]) - dist + b->rr;
                b->vn[i] = vn;
            }
        }
    }
    b->pmask = 0;
    if (b->sphere) {
        for (u32 k = 0; k < ns; k++) memcpy(b->pl[k], spl[k], sizeof spl[k]), b->vn[k] = svn[k], b->pmask |= 1u << k;
        return 1;
    }
    for (u32 i = 0; i < b->nc; i++)
        if (best[i] < 1e29f) b->pmask |= 1u << i;
    return 1;
}

/* Is the point l (b's object space; a corner of radius rr) inside the convex planes pl[0..n)? Then the way out (on, unit,
 * object space) and how deep.
 * - The point outside some faces (within rr of them): it touches an edge or a corner, and the way out is from the
 *   nearest point there, not along a face. (Each plane pushed out by rr makes a ball a cube: a head 11 units from a
 *   crate wall's top edge sat on it.) For each two faces it is outside, the distance to their wedge (to the edge line
 *   when it is between them): the most of those is the distance to the hull, or less, so a contact is never missed.
 * - The centre inside every face: the face it came in by when lp (where it was a substep ago) shows one, else the
 *   nearest. (A box's corner low on the ground driven into another's side is nearest that one's bottom and would be
 *   pushed down, and the other box would drive over it.) */
static int hull_in(const f32 *pl0, u32 n, const f32 l[3], const f32 *lp, f32 scale, f32 rr, f32 on[3], f32 *depth) {
    f32 most = -1e30f, g[OSK_PHYS_MAX_PLANES];
    u32 m = 0, out[8], nout = 0;
    for (u32 j = 0; j < n && j < OSK_PHYS_MAX_PLANES; j++) {
        const f32 *pl = pl0 + j * 4u;
        g[j] = (pl[0] * l[0] + pl[1] * l[1] + pl[2] * l[2] - pl[3]) * scale; /* the centre's height over face j */
        if (g[j] >= rr) return 0;
        if (g[j] > most) most = g[j], m = j;
        if (g[j] > 0.f && nout < 8u) out[nout++] = j;
    }
    if (nout) {
        const f32 *pm = pl0 + m * 4u;
        f32 dist = most, v[3] = {pm[0] * most, pm[1] * most, pm[2] * most};
        for (u32 a = 0; a < nout; a++)
            for (u32 b = a + 1u; b < nout; b++) {
                const f32 *p1 = pl0 + out[a] * 4u, *p2 = pl0 + out[b] * 4u, g1 = g[out[a]], g2 = g[out[b]];
                const f32 c = p1[0] * p2[0] + p1[1] * p2[1] + p1[2] * p2[2], s2 = 1.f - c * c;
                if (s2 < 1e-4f) continue;
                const f32 ka = (g1 - c * g2) / s2, kb = (g2 - c * g1) / s2; /* v = ka n1 + kb n2: n1.v = g1, n2.v = g2 */
                if (ka <= 0.f || kb <= 0.f) continue;                        /* not between them: a face is nearest */
                const f32 w[3] = {ka * p1[0] + kb * p2[0], ka * p1[1] + kb * p2[1], ka * p1[2] + kb * p2[2]};
                const f32 d = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
                if (d > dist) dist = d, v[0] = w[0], v[1] = w[1], v[2] = w[2];
            }
        if (dist >= rr) return 0;
        const f32 iv = 1.f / dist;
        on[0] = v[0] * iv, on[1] = v[1] * iv, on[2] = v[2] * iv;
        *depth = rr - dist;
        return 1;
    }
    const f32 *pm = pl0 + m * 4u;
    on[0] = pm[0], on[1] = pm[1], on[2] = pm[2], *depth = rr - most;
    if (lp) { /* the face it crossed last on its way in: of those it moved inwards through, where it went in latest in
               * the substep (sp / (sp - sn): the fraction of the move at which it crossed) */
        f32 late = -1e30f;
        u32 ej = n;
        for (u32 j = 0; j < n; j++) {
            const f32 *pl = pl0 + j * 4u, sp = (pl[0] * lp[0] + pl[1] * lp[1] + pl[2] * lp[2] - pl[3]) * scale - rr,
                      sn = (pl[0] * l[0] + pl[1] * l[1] + pl[2] * l[2] - pl[3]) * scale - rr, ds = sp - sn;
            if (ds < 0.05f || sp < -1.5f) continue; /* (not going in through this one, or deep behind it before) */
            const f32 t = sp / ds;
            if (t > late) late = t, ej = j;
        }
        if (ej < n) {
            const f32 *pl = pl0 + ej * 4u;
            on[0] = pl[0], on[1] = pl[1], on[2] = pl[2];
            *depth = -((pl[0] * l[0] + pl[1] * l[1] + pl[2] * l[2] - pl[3]) * scale - rr);
        }
    }
    return 1;
}

/* Wakes a sleeping body mid-step and immediately gathers its static world contact planes so it never falls
 * through the floor with pmask == 0 on the frame it is struck, while respecting FIND_MAX / FIND_US budget. */
static void wake_with_contacts(Body *b, f32 dt) {
    if (b->awake || b->keyframed) return;
    wake(b);
    const int over_budget = P.finds >= FIND_MAX || (P.finds && (u32)(osk_time_us() - P.step_t0) > FIND_US);
    if (!over_budget && P.col) {
        P.finds++;
        if (find_contacts(b, dt)) {
            memcpy(b->cx, b->x, sizeof b->cx), memcpy(b->cq, b->q, sizeof b->cq);
            b->cage = 1;
            return;
        }
    }
    b->hold = 1;
    P.st.held++;
}

/* Corners of a inside b's hull (or sphere) push both apart. */
static void pair(Body *a, Body *b, f32 dt, f32 h) {
    f32 Ra[9], Rb[9];
    q_to_mat(a->q, Ra), q_to_mat(b->q, Rb);
    const f32 *bp = b->def ? P.planes + b->def->plane_first * 4u : NULL;
    const u32 bn = b->def ? b->def->plane_count : 0u;
    /* a hollow shape's pieces: a corner (a ball) may touch several at once (a crate's floor and a wall) */
    u32 pfirst[8], pcount[8], npc = 1u;
    pfirst[0] = 0u, pcount[0] = bn;
    if (b->def && b->def->pieces > 1) {
        npc = 0u;
        for (u32 g = 0; g < bn && npc < 8u;) {
            const u32 cnt = (u32)bp[g * 4u + 3];
            if (!cnt || g + 1u + cnt > bn) break;
            pfirst[npc] = g + 1u, pcount[npc++] = cnt;
            g += 1u + cnt;
        }
    }
    for (u32 i = 0; i < (a->sphere ? 1u : a->nc); i++)
    for (u32 pc = 0; pc < (b->sphere ? 1u : npc); pc++) {
        f32 r[3], p[3], l[3], d[3] = {0};
        corner_world(a, Ra, i, r, p);
        f32 n[3], depth;
        if (b->sphere) {
            for (int k = 0; k < 3; k++) n[k] = p[k] - b->x[k];
            const f32 len = norm3(n);
            depth = b->r + a->rr - len;
            if (depth <= 0.f || len < 1e-4f) continue;
        } else {
            /* the point in b's object space: p_o = rot * (R^T (p - x)) / scale + com */
            f32 rel[3] = {p[0] - b->x[0], p[1] - b->x[1], p[2] - b->x[2]}, li[3];
            mtv(Rb, rel, li);
            mv(b->rot, li, l);
            for (int k = 0; k < 3; k++) l[k] = l[k] / b->scale + b->com[k];
            f32 lp[3];
            const int have_lp = !a->sphere;
            if (have_lp) { /* where it was a substep ago, against b then (the face it came in by, below) */
                f32 Rpa[9], Rpb[9], ra[3], pp[3];
                if (a->awake) q_to_mat(a->pq, Rpa);
                else memcpy(Rpa, Ra, sizeof Rpa);
                mv(Rpa, a->c[i], ra);
                const f32 *ax = a->awake ? a->px : a->x;
                const f32 *bx = b->awake ? b->px : b->x;
                if (b->awake) q_to_mat(b->pq, Rpb);
                else memcpy(Rpb, Rb, sizeof Rpb);
                for (int k = 0; k < 3; k++) pp[k] = ax[k] + ra[k] - bx[k];
                mtv(Rpb, pp, ra);
                mv(b->rot, ra, lp);
                for (int k = 0; k < 3; k++) lp[k] = lp[k] / b->scale + b->com[k];
            }
            /* inside the hull, or inside this piece of a hollow shape */
            f32 on[3];
            if (!hull_in(bp + pfirst[pc] * 4u, pcount[pc], l, have_lp ? lp : NULL, b->scale, a->rr, on, &depth)) continue;
            mtv(b->rot, on, d); /* object -> inertia frame (rot^T n) */
            mv(Rb, d, n);
        }
        if (depth > 6.f) depth = 6.f;
        f32 rb[3] = {p[0] - b->x[0], p[1] - b->x[1], p[2] - b->x[2]};
        const int a_mob = a->awake && !a->hold && !a->keyframed, b_mob = b->awake && !b->hold && !b->keyframed;
        const f32 wa = a_mob ? inv_mass_at(a, Ra, r, n) : 0.f;
        const f32 wb = b_mob ? inv_mass_at(b, Rb, rb, n) : 0.f;
        if (wa + wb <= 0.f) {
            if (!a->awake && !a->keyframed && depth > 1.f) wake_with_contacts(a, dt);
            if (!b->awake && !b->keyframed && depth > 1.f) wake_with_contacts(b, dt);
            continue;
        }
        const f32 lam = depth / (wa + wb);
        if (a_mob) shift(a, Ra, r, n, lam);
        else if (!a->awake && !a->keyframed && depth > 1.f) wake_with_contacts(a, dt);
        if (b_mob) {
            const f32 m[3] = {-n[0], -n[1], -n[2]};
            shift(b, Rb, rb, m, lam);
        } else if (!b->awake && !b->keyframed && depth > 1.f) {
            /* A light object landing straight down onto a heavier body's floor is absorbed by the ground beneath it;
             * only wake a sleeping body when struck laterally or by comparable mass. */
            if (!(n[2] > 0.7f && a->im > b->im * 1.5f)) wake_with_contacts(b, dt);
        }
        if (a_mob) q_to_mat(a->q, Ra);
        if (b_mob) q_to_mat(b->q, Rb);
        if (n[2] > 0.5f) a->touch = 1;
        if (n[2] < -0.5f) b->touch = 1;
        /* friction: a's touching point may slip over b's surface no further than mu * depth */
        {
            f32 Rpa[9], Rpb[9], ra0[3], p0a[3], pb0[3], li[3], sl[3];
            if (a_mob) q_to_mat(a->pq, Rpa);
            else memcpy(Rpa, Ra, sizeof Rpa);
            if (a->sphere) {
                const f32 down[3] = {-n[0] * a->rr, -n[1] * a->rr, -n[2] * a->rr};
                f32 lo[3];
                memcpy(ra0, down, sizeof ra0);
                mtv(Rpa, down, lo);
                mv(Ra, lo, r);
                for (int k = 0; k < 3; k++) p[k] = a->x[k] + r[k];
            } else {
                mv(Rpa, a->c[i], ra0);
                corner_world(a, Ra, i, r, p);
            }
            const f32 *ax0 = a_mob ? a->px : a->x;
            for (int k = 0; k < 3; k++) p0a[k] = ax0[k] + ra0[k];
            /* the point of b under it, where that point of b was a substep ago */
            const f32 rel[3] = {p[0] - b->x[0], p[1] - b->x[1], p[2] - b->x[2]};
            mtv(Rb, rel, li);
            if (b_mob) {
                q_to_mat(b->pq, Rpb);
                mv(Rpb, li, pb0);
                for (int k = 0; k < 3; k++) pb0[k] += b->px[k];
            } else memcpy(pb0, p, sizeof pb0);
            for (int k = 0; k < 3; k++) sl[k] = p0a[k] - pb0[k]; /* undo (a's move) - (b's move) */
            const f32 sn = dot3(sl, n);
            for (int k = 0; k < 3; k++) sl[k] -= n[k] * sn;
            f32 l = norm3(sl);
            const f32 mu = sqrtf(a->fric * b->fric), most = mu * (depth + GRAVITY * h * h * 0.5f) * 1.6f;
            if (l > 1e-6f) {
                if (l > most) l = most;
                rb[0] = p[0] - b->x[0], rb[1] = p[1] - b->x[1], rb[2] = p[2] - b->x[2];
                const f32 fa = a_mob ? inv_mass_at(a, Ra, r, sl) : 0.f;
                const f32 fb = b_mob ? inv_mass_at(b, Rb, rb, sl) : 0.f;
                if (fa + fb > 0.f) {
                    const f32 lt = l / (fa + fb);
                    if (a_mob) {
                        shift(a, Ra, r, sl, lt);
                        q_to_mat(a->q, Ra);
                    }
                    if (b_mob) {
                        const f32 m[3] = {-sl[0], -sl[1], -sl[2]};
                        shift(b, Rb, rb, m, lt);
                        q_to_mat(b->q, Rb);
                    }
                }
            }
        }
    }
}

/* Native Skyrim LE character-object interaction (TESV.exe 0x00d1a160 objectInteractionCallback,
 * 0x00d63540 processConstraintsCallback, 0x00d313e0 bhkCollisionFilter):
 * - Layers 19 (DEBRIS_SMALL), 6 (PROJECTILE), 15 (NONCOLLIDABLE) are never pushed by characters.
 * - Bodies with mass >= fMoveLimitMass (95.0 kg) get zero impulse and are not woken.
 * - A single velocity impulse is applied along the outward normal ONLY when the character approaches
 *   the body (no per-substep corner pinning, no velocity dragging, so objects never stick to the player). */
static int shove(Body *b, const OskPhysChar *c, int apply) {
    if (b->keyframed) return 0;
    const f32 mass = b->im > 0.f ? 1.f / b->im : 1e9f;
    if (!layer_mass_char_pushable(b->layer, mass)) return 0;
    const f32 hspd2 = c->vel[0] * c->vel[0] + c->vel[1] * c->vel[1];
    const f32 spd2 = hspd2 + c->vel[2] * c->vel[2];
    if (spd2 < 25.f) return 0; /* standing still: never wake or push */
    const f32 lo = c->feet[2] + c->radius, hi = c->feet[2] + c->height - c->radius;
    const f32 dx0 = b->x[0] - c->feet[0], dy0 = b->x[1] - c->feet[1];
    const f32 br = b->r + c->radius;
    if (dx0 * dx0 + dy0 * dy0 > br * br || b->x[2] + b->r < c->feet[2] || b->x[2] - b->r > c->feet[2] + c->height)
        return 0;
    f32 R[9];
    q_to_mat(b->q, R);
    f32 best_depth = 0.f, best_p[3] = {b->x[0], b->x[1], b->x[2]};
    const u32 npts = b->sphere ? 1u : b->nc;
    for (u32 i = 0; i < npts; i++) {
        f32 r[3], p[3];
        corner_world(b, R, i, r, p);
        const f32 z = p[2] < lo ? lo : p[2] > hi ? hi : p[2];
        const f32 dx = p[0] - c->feet[0], dy = p[1] - c->feet[1], dz = p[2] - z;
        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        const f32 depth = c->radius + b->rr - dist;
        if (depth > best_depth) {
            best_depth = depth;
            memcpy(best_p, p, sizeof best_p);
        }
    }
    /* Also test COM against capsule (catches hollow bodies like crates/baskets straddling the capsule). */
    {
        const f32 z = b->x[2] < lo ? lo : b->x[2] > hi ? hi : b->x[2];
        const f32 dx = b->x[0] - c->feet[0], dy = b->x[1] - c->feet[1], dz = b->x[2] - z;
        const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
        const f32 depth = c->radius + b->r * 0.5f - dist;
        if (depth > best_depth) {
            best_depth = depth;
            memcpy(best_p, b->x, sizeof best_p);
        }
    }
    if (best_depth <= 0.f) return 0;

    f32 n[3] = {dx0, dy0, 0.f};
    const f32 nlen = norm3(n);
    f32 v_char_n = 0.f;
    if (hspd2 >= 25.f) {
        const f32 hspd = sqrtf(hspd2);
        const f32 vdir[2] = {c->vel[0] / hspd, c->vel[1] / hspd};
        if (nlen < 1e-3f) {
            n[0] = -vdir[1], n[1] = vdir[0], n[2] = 0.f;
        } else {
            /* Gentle sideways glance on dead-on hits so clutter clears off to the side of the capsule. */
            const f32 side = vdir[0] * n[1] - vdir[1] * n[0];
            if (fabsf(side) < 0.35f && (vdir[0] * n[0] + vdir[1] * n[1]) > 0.f) {
                const f32 sgn = side >= 0.f ? 1.f : -1.f;
                n[0] += -vdir[1] * sgn * 0.35f;
                n[1] += vdir[0] * sgn * 0.35f;
                norm3(n);
            }
        }
        /* Only push when the character is actually moving toward the object (never drag/pull behind). */
        v_char_n = c->vel[0] * n[0] + c->vel[1] * n[1];
    } else if (nlen < 1e-3f) {
        n[0] = 1.f, n[1] = 0.f, n[2] = 0.f;
    }
    /* Include vertical velocity when jumping up into or falling onto clutter. */
    {
        const f32 cz = b->x[2] < lo ? lo : b->x[2] > hi ? hi : b->x[2];
        const f32 dz0 = b->x[2] - cz;
        if (c->vel[2] * dz0 > 0.f && fabsf(c->vel[2]) > 10.f) {
            n[2] = dz0 >= 0.f ? 0.5f : -0.25f;
            norm3(n);
            const f32 v3 = c->vel[0] * n[0] + c->vel[1] * n[1] + c->vel[2] * n[2];
            if (v3 > v_char_n) v_char_n = v3;
            if (fabsf(c->vel[2]) * 0.5f > v_char_n) v_char_n = fabsf(c->vel[2]) * 0.5f;
        }
    }
    if (v_char_n <= 10.f) return 0;
    if (!apply) return 1;

    /* TESV.exe 0x00d1a219..0x00d1a264 layer multipliers (relative to L_CLUTTER/L_WEAPON = 2.0f). */
    f32 lmult = 1.0f;
    if (b->layer == OSK_PHYS_LAYER_TRAP) lmult = 0.05f;
    else if (b->layer == OSK_PHYS_LAYER_PROPS) lmult = mass > (OSK_PHYS_MOVE_LIMIT_MASS * 0.5f) ? 0.05f : 1.5f;

    f32 r_arm[3] = {(best_p[0] - b->x[0]) * 0.5f, (best_p[1] - b->x[1]) * 0.5f, (best_p[2] - b->x[2]) * 0.5f};
    f32 v_at[3];
    cross3(b->w, r_arm, v_at);
    for (int k = 0; k < 3; k++) v_at[k] += b->v[k];
    const f32 v_obj_n = dot3(v_at, n);

    const f32 m_scale = 1.f - mass / OSK_PHYS_MOVE_LIMIT_MASS;
    f32 target_v = v_char_n * (0.35f + 0.65f * m_scale) * lmult;
    if (target_v > v_char_n) target_v = v_char_n; /* never overshoot character approach speed */
    if (v_obj_n >= target_v) return 1; /* already moving away fast enough */

    const f32 w_obj = inv_mass_at(b, R, r_arm, n);
    const f32 char_im = 1.f / OSK_PHYS_MOVE_LIMIT_MASS;
    if (w_obj <= 0.f) return 1;
    f32 jn = (target_v - v_obj_n) / (w_obj + char_im);
    const f32 max_dv = fminf(target_v, 450.f);
    if (jn * b->im > max_dv) jn = max_dv / b->im;

    for (int k = 0; k < 3; k++) b->v[k] += n[k] * jn * b->im;
    if (!b->sphere) {
        f32 rn[3], t[3];
        cross3(r_arm, n, rn);
        mtv(R, rn, t);
        for (int k = 0; k < 3; k++) t[k] *= b->ii[k] * jn;
        mv(R, t, rn);
        for (int k = 0; k < 3; k++) b->w[k] += rn[k];
    }
    b->still = 0.f;
    return 1;
}

static void contacts(Body *b, f32 h, u32 pass) {
    (void)h;
    f32 R[9], Rp[9];
    q_to_mat(b->q, R);
    q_to_mat(b->pq, Rp);
    f32 press[OSK_PHYS_MAX_VERTS], lam[OSK_PHYS_MAX_VERTS]; /* each corner's depth, its share of the push out */
    { /* the patch first: corners in (two or more) out together, at their depth-weighted middle, as havok's manifold
       * does (one at a time, the first pushed tips it and a flat landing comes up tilted).
       * Split-impulse: any overlap that already existed before this substep (e.g. a crate placed slightly sunk into
       * cobblestones) is shifted on (px, pq) too so depenetration never injects phantom upward launch velocity. */
        f32 ra[3] = {0}, ra0[3] = {0}, na[3] = {0}, ws = 0.f, ws2 = 0.f, ws0 = 0.f;
        u32 nin = 0;
        for (u32 i = 0; i < b->nc; i++) {
            press[i] = lam[i] = 0.f;
            if (!(b->pmask & (1u << i))) continue;
            f32 r[3], p[3], rp[3], pp[3];
            corner_world(b, R, i, r, p);
            const f32 *n = b->pl[i], pen = n[3] - dot3(n, p);
            if (pen <= 0.f) continue;
            if (b->sphere) rp[0] = rp[1] = rp[2] = 0.f;
            else mv(Rp, b->c[i], rp);
            for (int k = 0; k < 3; k++) pp[k] = b->px[k] + rp[k];
            const f32 pen0 = n[3] - dot3(n, pp);
            const f32 dep = pen0 > 0.f ? (pen0 < pen ? pen0 : pen) : 0.f;
            press[i] = pen;
            for (int k = 0; k < 3; k++) ra[k] += r[k] * pen, ra0[k] += rp[k] * pen, na[k] += n[k] * pen;
            ws += pen, ws2 += pen * pen, ws0 += pen * dep, nin++;
        }
        if (nin >= 2 && norm3(na) > 1e-6f) {
            const f32 iw = 1.f / ws, depth = ws2 * iw, pre = ws0 * iw;
            for (int k = 0; k < 3; k++) ra[k] *= iw, ra0[k] *= iw;
            const f32 w = inv_mass_at(b, R, ra, na);
            if (w > 0.f) {
                const f32 dcap = depth > 8.f ? 8.f : depth;
                const f32 pcap = pre > dcap ? dcap : pre;
                const f32 L = dcap / w;
                shift(b, R, ra, na, L);
                q_to_mat(b->q, R);
                if (pcap > 0.f) {
                    const f32 w0 = inv_mass_at(b, Rp, ra0, na);
                    if (w0 > 0.f) {
                        shift_prev(b, Rp, ra0, na, pcap / w0);
                        q_to_mat(b->pq, Rp);
                    }
                }
                const f32 Lvel = (dcap - pcap) / w;
                for (u32 i = 0; i < b->nc; i++) lam[i] = Lvel * press[i] * iw;
            }
        }
    }
    for (u32 ii = 0; ii < b->nc; ii++) {
        const u32 i = pass & 1u ? b->nc - 1u - ii : ii; /* each way in turn: one way only leans it */
        if (!(b->pmask & (1u << i))) continue;
        f32 r[3], p[3];
        corner_world(b, R, i, r, p);
        const f32 *n = b->pl[i];
        const f32 pen = n[3] - dot3(n, p);
        if (pen <= -SLOP) continue;
        if (pen > 0.f) { /* all the way out each substep; pre-existing overlap split onto (px, pq) */
            f32 rp[3], pp[3];
            if (b->sphere) rp[0] = rp[1] = rp[2] = 0.f;
            else mv(Rp, b->c[i], rp);
            for (int k = 0; k < 3; k++) pp[k] = b->px[k] + rp[k];
            const f32 pen0 = n[3] - dot3(n, pp);
            const f32 dcap = pen > 8.f ? 8.f : pen;
            const f32 pcap = pen0 > 0.f ? (pen0 < dcap ? pen0 : dcap) : 0.f;
            const f32 w = inv_mass_at(b, R, r, n);
            if (w > 0.f) {
                shift(b, R, r, n, dcap / w);
                q_to_mat(b->q, R);
                if (pcap > 0.f) {
                    const f32 w0 = inv_mass_at(b, Rp, rp, n);
                    if (w0 > 0.f) {
                        shift_prev(b, Rp, rp, n, pcap / w0);
                        q_to_mat(b->pq, Rp);
                    }
                }
                lam[i] += (dcap - pcap) / w;
            }
        }
        /* friction: the touching point may slide no further than mu * (how hard it was pressed) */
        f32 r0[3], p0[3], sl[3];
        if (b->sphere) { /* the material point that touched last substep, where it is now */
            const f32 down[3] = {-n[0] * b->rr, -n[1] * b->rr, -n[2] * b->rr};
            f32 lo[3];
            memcpy(r0, down, sizeof r0);
            mtv(Rp, down, lo);
            mv(R, lo, r);
            for (int k = 0; k < 3; k++) p[k] = b->x[k] + r[k];
        } else {
            mv(Rp, b->c[i], r0);
            corner_world(b, R, i, r, p);
        }
        for (int k = 0; k < 3; k++) p0[k] = b->px[k] + r0[k];
        for (int k = 0; k < 3; k++) sl[k] = p0[k] - p[k];
        const f32 sn = dot3(sl, n);
        for (int k = 0; k < 3; k++) sl[k] -= n[k] * sn;
        f32 l = norm3(sl);
        /* coulomb, as havok: the corner's friction is at most mu times its share of the push out of the surface (a box
         * stays on a slope while tan(slope) < mu and slides down it, slowing at mu g cos, above) */
        if (l < 1e-6f) continue;
        const f32 w = inv_mass_at(b, R, r, sl);
        if (w <= 0.f) continue;
        const f32 most = b->wfric * lam[i] * w;
        if (l > most) l = most;
        shift(b, R, r, sl, l / w);
        q_to_mat(b->q, R);
    }
}

static void solve_constraints(f32 h);
static void step_traps(const OskPhysChar *chars, u32 nchar, f32 dt);

void osk_phys_step(const OskCollisionWorld *col, f32 dt, const OskPhysChar *chars, u32 nchar) {
    const u64 t0 = osk_time_us();
    P.st.contacts = P.st.tris = 0;
    P.st.gather_us = P.st.find_us = 0.f;
    P.st.kept = P.st.reused = P.st.held = P.st.stale = 0;
    P.gathers = P.finds = 0;
    P.step_t0 = t0;
    P.frame_n++;
    P.col = col;
    if (dt <= 0.f || !col) return;
    if (dt > 0.1f) dt = 0.1f;
    /* sleeping bodies a character walks into wake, then take a single velocity impulse this frame */
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        Body *b = &P.b[i];
        if (!b->used) continue;
        b->age += dt;
        if (b->awake) continue;
        for (u32 c = 0; c < nchar; c++) {
            if (shove(b, &chars[c], 0)) { wake(b); break; }
        }
    }
    /* Apply character impulses once per frame (velocity-based, matching Havok hkpCharacterRigidBody). */
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        Body *b = &P.b[i];
        if (!b->used || !b->awake) continue;
        for (u32 c = 0; c < nchar; c++) shove(b, &chars[c], 1);
    }
    u32 n_awake = 0;
    static u32 turn; /* who gathers first goes round (the budget is shared fairly) */
    turn = (turn + 7u) % OSK_PHYS_SLOTS;
    for (u32 ii = 0; ii < OSK_PHYS_SLOTS; ii++) {
        Body *b = &P.b[(ii + turn) % OSK_PHYS_SLOTS];
        if (!b->used || !b->awake) continue;
        n_awake++;
        memcpy(b->fx, b->x, sizeof b->fx), memcpy(b->fq, b->q, sizeof b->fq);
        b->touch = 0;
        /* the world does not move: planes found while it lies (nearly) where it is now still hold, for a few frames */
        const f32 dx = b->x[0] - b->cx[0], dy = b->x[1] - b->cx[1], dz = b->x[2] - b->cx[2];
        const f32 cqd = fabsf(b->q[0] * b->cq[0] + b->q[1] * b->cq[1] + b->q[2] * b->cq[2] + b->q[3] * b->cq[3]);
        const f32 spd2 = dot3(b->v, b->v) * dt * dt;
        b->hold = 0;
        /* over budget (count, or time on a slow CPU): last frame's planes, for a frame (or a few when out of time) */
        const int late = P.finds && (u32)(osk_time_us() - t0) > FIND_US;
        if (late && (!b->cage || b->cage >= 4)) { /* none fit to keep: it waits a frame where it is */
            b->hold = 1, P.st.held++;
            for (u32 k = 0; k < b->nc; k++) P.st.contacts += (b->pmask >> k) & 1u;
            continue;
        }
        const int over = (P.finds >= FIND_MAX && b->cage == 1) || late;
        /* slow ones (resting, sliding, rolling) find their planes every other frame, half of them each frame */
        const int slow = b->cage && b->cage < 2 && spd2 < 4.f && ((u32)(b - P.b) + P.frame_n) % 2u;
        if (over || slow || (b->cage && b->cage < 8 && dx * dx + dy * dy + dz * dz < 1.5f && spd2 < 0.6f && cqd > 0.99992f)) {
            b->cage++;
            P.st.reused++;
        } else {
            P.finds++;
            if (find_contacts(b, dt)) {
                memcpy(b->cx, b->x, sizeof b->cx), memcpy(b->cq, b->q, sizeof b->cq);
                b->cage = 1;
            } else b->hold = 1, P.st.held++;
        }
        for (u32 k = 0; k < b->nc; k++) P.st.contacts += (b->pmask >> k) & 1u;
    }
    const u64 t_found = n_awake ? osk_time_us() : t0;
    P.st.find_us = (f32)(t_found - t0);
    if (isfinite(dt) && dt > 0.f) P.carry += dt;
    if (!(P.carry > -0.5f * SUBSTEP) || !isfinite(P.carry)) P.carry = 0.f;
    const f32 nf = floorf(P.carry / SUBSTEP + 0.5f);
    u32 n = nf > 0.f ? (u32)nf : 0u;
    f32 h = SUBSTEP;
    if (n > MAX_SUBSTEPS) {
        /* Preserve 1.0x physics speed below 20 FPS instead of dropping elapsed time into slow-motion,
         * capping h <= 1/60 s for solver stability. */
        h = fminf(P.carry / (f32)MAX_SUBSTEPS, 1.f / 60.f);
        n = MAX_SUBSTEPS;
        P.carry = 0.f;
    } else {
        P.carry -= (f32)n * SUBSTEP;
    }
    /* Pre-check water height once per awake body (0 cost outdoors on dry land!). */
    f32 body_wz[OSK_PHYS_SLOTS];
    u8 body_has_w[OSK_PHYS_SLOTS];
    if (n_awake) {
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
            const Body *b = &P.b[i];
            if (b->used && b->awake && osk_collision_water_height(col, b->x[0], b->x[1], &body_wz[i]))
                body_has_w[i] = 1;
            else
                body_has_w[i] = 0;
        }
    }
    P.in_step = 1;
    for (u32 s = 0; s < n && n_awake; s++) {
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
            Body *b = &P.b[i];
            if (!b->used || !b->awake) continue;
            memcpy(b->px, b->x, sizeof b->px), memcpy(b->pq, b->q, sizeof b->pq);
            if (b->hold) continue;
            b->v[2] -= GRAVITY * h;
            /* Archimedes buoyancy + water drag + river flow (single float check when dry -> 0 cost on land!). */
            if (body_has_w[i] && b->x[2] - b->r < body_wz[i]) {
                const f32 diam = b->r > 0.5f ? 2.f * b->r : 1.f;
                f32 sub = (body_wz[i] - (b->x[2] - b->r)) / diam;
                if (sub > 1.f) sub = 1.f;
                const f32 buoy = b->buoyancy > 0.f ? b->buoyancy : 1.15f;
                b->v[2] += GRAVITY * buoy * sub * h;
                const f32 wdrag = fminf(1.f, 4.5f * sub * h);
                const f32 adrag = fminf(1.f, 3.5f * sub * h);
                for (int k = 0; k < 3; k++) {
                    b->v[k] += (P.water_flow[k] - b->v[k]) * wdrag;
                    b->w[k] *= (1.f - adrag);
                }
            }
            for (int k = 0; k < 3; k++) b->x[k] += b->v[k] * h;
            qturn(b->q, b->w[0] * h, b->w[1] * h, b->w[2] * h);
        }
        /* Pass 0: fixed-pool PBD rigid-body constraints (strictly 0 cost when P.ncon == 0!). */
        if (P.ncon) solve_constraints(h);
        /* Pass 1: body-body pair constraints. Never test a hollow/convex hull's outer corners against a sphere
         * redundantly (sphere-vs-hull already tests exact faces/pieces; hull-vs-sphere lifts a hollow crate by its rim). */
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
            Body *a = &P.b[i];
            if (!a->used || !a->awake || a->hold) continue;
            for (u32 j = 0; j < OSK_PHYS_SLOTS; j++) {
                Body *b = &P.b[j];
                if (j == i || !b->used || (b->awake && j < i)) continue;
                if (!layers_collide(a->layer, b->layer)) continue;
                const f32 d[3] = {a->x[0] - b->x[0], a->x[1] - b->x[1], a->x[2] - b->x[2]}, rr = a->r + b->r + 1.f;
                if (dot3(d, d) > rr * rr) continue;
                if (a->sphere && b->sphere) {
                    pair(a, b, dt, h);
                } else if (a->sphere) {
                    pair(a, b, dt, h);
                } else if (b->sphere) {
                    pair(b, a, dt, h);
                } else {
                    pair(a, b, dt, h);
                    if (b->awake && !b->hold) pair(b, a, dt, h);
                }
            }
        }
        /* Pass 2: body-world static contacts for ALL awake bodies AFTER pair(), so no body ends a substep pushed
         * below the ground by another body. */
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
            Body *a = &P.b[i];
            if (!a->used || !a->awake || a->hold) continue;
            contacts(a, h, s);
        }
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
            Body *b = &P.b[i];
            if (!b->used || !b->awake || b->hold) continue;
            for (int k = 0; k < 3; k++) b->v[k] = (b->x[k] - b->px[k]) / h;
            const f32 *q = b->q, *p = b->pq;
            const f32 dw = q[3] * p[3] + q[0] * p[0] + q[1] * p[1] + q[2] * p[2];
            const f32 dq[3] = {-q[3] * p[0] + q[0] * p[3] - q[1] * p[2] + q[2] * p[1], -q[3] * p[1] + q[1] * p[3] - q[2] * p[0] + q[0] * p[2],
                               -q[3] * p[2] + q[2] * p[3] - q[0] * p[1] + q[1] * p[0]};
            const f32 k2 = (dw < 0.f ? -2.f : 2.f) / h;
            for (int k = 0; k < 3; k++) b->w[k] = dq[k] * k2;
            /* bounce: the corners that came in fast leave at restitution times that speed, as one impulse at the
             * middle of the patch they touch (havok solves a contact manifold together: a flat landing comes straight
             * back up, a corner landing turns it; corners one at a time would set it spinning, and averaging each
             * corner's own impulse loses most of the bounce) */
            f32 R[9], ra[3] = {0}, na[3] = {0}, wsum = 0.f;
            q_to_mat(b->q, R);
            u32 nb = 0;
            for (u32 c = 0; c < b->nc; c++) {
                if (!(b->pmask & (1u << c))) continue;
                f32 r[3], pc[3];
                corner_world(b, R, c, r, pc);
                const f32 *pl = b->pl[c];
                if (pl[3] - dot3(pl, pc) < -SLOP) continue;
                const f32 vin = b->vn[c];
                if (vin < -IMPACT_V && P.impact && b->impact_t <= 0.f) {
                    P.impact(P.impact_user, handle_of(b), b->user, pc, -vin, b->material);
                    b->impact_t = 0.15f;
                }
                if (vin < -BOUNCE_V) {
                    for (int k = 0; k < 3; k++) ra[k] += r[k], na[k] += pl[k];
                    wsum += -vin * b->wrest;
                    nb++;
                    b->vn[c] = 0.f; /* once */
                }
            }
            if (nb) {
                const f32 f = 1.f / (f32)nb;
                for (int k = 0; k < 3; k++) ra[k] *= f;
                if (norm3(na) > 1e-6f) {
                    f32 vc[3];
                    cross3(b->w, ra, vc);
                    for (int k = 0; k < 3; k++) vc[k] += b->v[k];
                    const f32 want = wsum * f, vn = dot3(vc, na), w = inv_mass_at(b, R, ra, na);
                    if (vn < want && w > 0.f) {
                        const f32 jn = (want - vn) / w;
                        f32 rn[3], t[3];
                        for (int k = 0; k < 3; k++) b->v[k] += na[k] * jn * b->im;
                        cross3(ra, na, rn);
                        mtv(R, rn, t);
                        for (int k = 0; k < 3; k++) t[k] *= b->ii[k] * jn;
                        mv(R, t, rn);
                        for (int k = 0; k < 3; k++) b->w[k] += rn[k];
                    }
                }
            }
            /* havok's damping (per second), clamped >= 0 so large damping never inverts velocity */
            const f32 lk = fmaxf(0.f, 1.f - b->lin_damp * h), ak = fmaxf(0.f, 1.f - b->ang_damp * h);
            f32 vv = 0.f, ww = 0.f;
            for (int k = 0; k < 3; k++) b->v[k] *= lk, b->w[k] *= ak, vv += b->v[k] * b->v[k], ww += b->w[k] * b->w[k];
            if (vv < 1e-6f) b->v[0] = b->v[1] = b->v[2] = 0.f; /* (no denormals: the Vita's VFP traps on them) */
            if (ww < 1e-8f) b->w[0] = b->w[1] = b->w[2] = 0.f;
            if (vv > MAX_V * MAX_V) for (int k = 0; k < 3; k++) b->v[k] *= MAX_V / sqrtf(vv);
            if (ww > MAX_W * MAX_W) for (int k = 0; k < 3; k++) b->w[k] *= MAX_W / sqrtf(ww);
        }
    }
    P.in_step = 0;
    /* bhkTrapListener trigger pass (strictly 0 cost when P.ntraps == 0!). */
    if (P.ntraps) step_traps(chars, nchar, dt);
    /* rest */
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        Body *b = &P.b[i];
        if (!b->used || !b->awake) continue;
        if (b->impact_t > 0.f) b->impact_t -= dt;
        /* how far it went this frame, not how the last substep left it (the solver's two directions of pass
         * cancel over a frame and would keep it awake forever) */
        const f32 d[3] = {b->x[0] - b->fx[0], b->x[1] - b->fx[1], b->x[2] - b->fx[2]};
        const f32 cq = fabsf(b->q[0] * b->fq[0] + b->q[1] * b->fq[1] + b->q[2] * b->fq[2] + b->q[3] * b->fq[3]);
        const f32 ang = 2.f * acosf(cq > 1.f ? 1.f : cq), vv = dot3(d, d) / (dt * dt), ww = ang * ang / (dt * dt);
        const int resting = b->pmask != 0 || b->touch;
        if (b->hold) continue; /* it waited: nothing to judge */
        b->still = vv < SLEEP_V * SLEEP_V && ww < SLEEP_W * SLEEP_W && resting ? b->still + dt : 0.f;
        /* lying on something, hardly moving, for a long time: rest (a sliver that rocks forever) */
        if (b->still > SLEEP_S || (b->age > 10.f && resting && vv < 30.f * 30.f) || b->age > 30.f) sleep_body(b);
        /* fell out of the world */
        if (b->x[2] < -60000.f) b->used = 0, b->awake = 0;
    }
    /* bodies woken mid-substep may have taken the count over the cap: the oldest sleep now, at their final pose */
    while (awake_count() > OSK_PHYS_AWAKE) {
        Body *old = NULL;
        for (u32 i = 0; i < OSK_PHYS_SLOTS; i++)
            if (P.b[i].used && P.b[i].awake && (!old || P.b[i].age > old->age)) old = &P.b[i];
        if (!old) break;
        sleep_body(old);
    }
    P.st.bodies = 0, P.st.awake = 0;
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) P.st.bodies += P.b[i].used, P.st.awake += P.b[i].used && P.b[i].awake;
    P.st.us = (f32)(osk_time_us() - t0);
#ifdef OSK_PHYS_DEBUG
    for (u32 i = 0; i < OSK_PHYS_SLOTS; i++) {
        const Body *b = &P.b[i];
        if (b->used && b->awake && ((u32)(b->age * 60.f + 0.5f) % 30u) == 0u)
            printf("  body %u age %.2f x %.2f %.2f %.2f v %.2f %.2f %.2f w %.3f %.3f %.3f mask %x still %.2f\n", i, (double)b->age,
                   (double)b->x[0], (double)b->x[1], (double)b->x[2], (double)b->v[0], (double)b->v[1], (double)b->v[2],
                   (double)b->w[0], (double)b->w[1], (double)b->w[2], (unsigned)b->pmask, (double)b->still);
    }
#endif
}

/* ============================================================================
 * Velocity Query, Water Buoyancy, PBD Constraints, Traps & Cart Tether
 * ============================================================================ */

int osk_phys_velocity(u32 h, f32 vel[3], f32 ang_vel[3]) {
    const Body *b = body_of(h);
    if (!b) return 0;
    if (vel) memcpy(vel, b->v, 12);
    if (ang_vel) memcpy(ang_vel, b->w, 12);
    return 1;
}

void osk_phys_set_water_flow(const f32 flow_vel[3]) {
    if (flow_vel) memcpy(P.water_flow, flow_vel, 12);
    else P.water_flow[0] = P.water_flow[1] = P.water_flow[2] = 0.f;
}

void osk_phys_set_buoyancy(u32 h, f32 ratio) {
    Body *b = body_of(h);
    if (b && isfinite(ratio) && ratio > 0.f) b->buoyancy = ratio;
}

/* ---- Fixed-Pool PBD Rigid-Body Constraints ---- */
void osk_phys_set_break_fn(OskPhysBreakFn fn, void *user) { P.break_fn = fn, P.break_user = user; }

u32 osk_phys_add_constraint(const OskPhysConstraintDef *def) {
    if (!def || !def->kind || !body_of(def->body_a)) return OSK_PHYS_NONE;
    for (u32 i = 0; i < OSK_PHYS_MAX_CONSTRAINTS; i++) {
        if (P.cons[i].used) continue;
        PhysConstraint *c = &P.cons[i];
        memset(c, 0, sizeof *c);
        c->used = 1;
        c->kind = def->kind;
        c->gen = ++P.con_gen ? P.con_gen : ++P.con_gen;
        c->def = *def;
        if (c->def.stiffness <= 0.f || c->def.stiffness > 1.f) c->def.stiffness = 0.85f;
        if (c->def.damping < 0.f) c->def.damping = 0.15f;
        if (norm3(c->def.axis_a) < 1e-4f) c->def.axis_a[0] = 0.f, c->def.axis_a[1] = 0.f, c->def.axis_a[2] = 1.f;
        if (norm3(c->def.axis_b) < 1e-4f) memcpy(c->def.axis_b, c->def.axis_a, 12);
        P.ncon++;
        return ((u32)c->gen << 16) | (i + 1u);
    }
    return OSK_PHYS_NONE;
}

static PhysConstraint *con_of(u32 ch) {
    const u32 i = (ch & 0xFFFFu) - 1u;
    if (!ch || i >= OSK_PHYS_MAX_CONSTRAINTS || !P.cons[i].used || P.cons[i].gen != (u16)(ch >> 16)) return NULL;
    return &P.cons[i];
}

void osk_phys_remove_constraint(u32 ch) {
    PhysConstraint *c = con_of(ch);
    if (!c) return;
    c->used = 0;
    if (P.ncon > 0u) P.ncon--;
}

void osk_phys_clear_constraints(void) {
    memset(P.cons, 0, sizeof P.cons);
    P.ncon = 0u;
}

int osk_phys_constraint_broken(u32 ch) {
    const PhysConstraint *c = con_of(ch);
    return !c || c->broken;
}

u32 osk_phys_constraint_count(void) { return P.ncon; }

static void con_apply_pos(Body *a, const f32 Ra[9], const f32 ra[3],
                          Body *b, const f32 Rb[9], const f32 rb[3],
                          const f32 err[3], f32 stiff, f32 *out_impulse_mag, f32 h) {
    f32 dir[3] = {err[0], err[1], err[2]};
    const f32 dist = norm3(dir);
    if (out_impulse_mag) *out_impulse_mag = 0.f;
    if (dist < 1e-5f) return;
    const f32 wa = (a && !a->keyframed) ? inv_mass_at(a, Ra, ra, dir) : 0.f;
    const f32 wb = (b && !b->keyframed) ? inv_mass_at(b, Rb, rb, dir) : 0.f;
    const f32 wsum = wa + wb;
    if (wsum <= 1e-8f) return;
    const f32 lam = (dist * stiff) / wsum;
    if (out_impulse_mag) *out_impulse_mag = lam / (h > 1e-5f ? h : SUBSTEP);
    if (a && !a->keyframed) {
        const f32 nd[3] = {-dir[0], -dir[1], -dir[2]};
        shift(a, Ra, ra, nd, lam);
    }
    if (b && !b->keyframed) {
        shift(b, Rb, rb, dir, lam);
    }
}

static void solve_constraints(f32 h) {
    for (u32 i = 0; i < OSK_PHYS_MAX_CONSTRAINTS; i++) {
        PhysConstraint *c = &P.cons[i];
        if (!c->used || c->broken) continue;
        Body *a = body_of(c->def.body_a);
        Body *b = c->def.body_b ? body_of(c->def.body_b) : NULL;
        if (!a || (c->def.body_b && !b)) continue;
        if (!a->awake && (!b || !b->awake)) continue; /* 0 work when both ends are asleep */
        if (a->hold || (b && b->hold)) continue;

        f32 Ra[9], Rb[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        q_to_mat(a->q, Ra);
        if (b) q_to_mat(b->q, Rb);

        f32 ra[3], pa[3], rb[3] = {0, 0, 0}, pb[3];
        mv(Ra, c->def.pivot_a, ra);
        for (int k = 0; k < 3; k++) pa[k] = a->x[k] + ra[k];
        if (b) {
            mv(Rb, c->def.pivot_b, rb);
            for (int k = 0; k < 3; k++) pb[k] = b->x[k] + rb[k];
        } else {
            memcpy(pb, c->def.pivot_b, 12);
        }

        f32 imp_mag = 0.f;
        const f32 stiff = c->def.stiffness;
        switch (c->kind) {
        case OSK_PCON_BALL_SOCKET:
        case OSK_PCON_BREAKABLE: {
            const f32 err[3] = {pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2]};
            con_apply_pos(a, Ra, ra, b, Rb, rb, err, stiff, &imp_mag, h);
            break;
        }
        case OSK_PCON_STIFF_SPRING: {
            f32 d[3] = {pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2]};
            const f32 len = sqrtf(dot3(d, d));
            if (len > 1e-4f) {
                const f32 diff = len - c->def.rest_length;
                const f32 err[3] = {d[0] / len * diff, d[1] / len * diff, d[2] / len * diff};
                con_apply_pos(a, Ra, ra, b, Rb, rb, err, stiff * 0.5f, &imp_mag, h);
            }
            break;
        }
        case OSK_PCON_HINGE:
        case OSK_PCON_LIMITED_HINGE: {
            /* 1. Keep hinge anchor points coincident */
            const f32 err[3] = {pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2]};
            con_apply_pos(a, Ra, ra, b, Rb, rb, err, stiff, &imp_mag, h);
            /* 2. Align hinge axes (remove angular DOF perpendicular to hinge axis) */
            q_to_mat(a->q, Ra);
            if (b) q_to_mat(b->q, Rb);
            f32 ax_a[3], ax_b[3], corr[3];
            mv(Ra, c->def.axis_a, ax_a);
            if (b) mv(Rb, c->def.axis_b, ax_b);
            else memcpy(ax_b, c->def.axis_b, 12);
            cross3(ax_a, ax_b, corr);
            const f32 sin_e = sqrtf(dot3(corr, corr));
            if (sin_e > 1e-4f) {
                const f32 k = stiff * 0.5f;
                if (!a->keyframed) qturn(a->q, corr[0] * k, corr[1] * k, corr[2] * k);
                if (b && !b->keyframed) qturn(b->q, -corr[0] * k, -corr[1] * k, -corr[2] * k);
            }
            /* 3. Limited hinge angle clamp around hinge axis */
            if (c->kind == OSK_PCON_LIMITED_HINGE && c->def.max_limit > c->def.min_limit) {
                q_to_mat(a->q, Ra);
                if (b) q_to_mat(b->q, Rb);
                /* Measure swing angle using local +X perpendicular reference */
                f32 ref_l[3] = {1.f, 0.f, 0.f};
                if (fabsf(c->def.axis_a[0]) > 0.9f) ref_l[0] = 0.f, ref_l[1] = 1.f;
                f32 wa_r[3], wb_r[3], cr[3];
                mv(Ra, ref_l, wa_r);
                if (b) mv(Rb, ref_l, wb_r);
                else memcpy(wb_r, ref_l, 12);
                cross3(wb_r, wa_r, cr);
                const f32 ang = atan2f(dot3(cr, ax_b), dot3(wa_r, wb_r));
                f32 over = 0.f;
                if (ang > c->def.max_limit) over = ang - c->def.max_limit;
                else if (ang < c->def.min_limit) over = ang - c->def.min_limit;
                if (fabsf(over) > 1e-4f) {
                    const f32 k = -over * stiff;
                    if (!a->keyframed) qturn(a->q, ax_b[0] * k, ax_b[1] * k, ax_b[2] * k);
                    if (b && !b->keyframed) qturn(b->q, -ax_b[0] * k, -ax_b[1] * k, -ax_b[2] * k);
                }
            }
            break;
        }
        case OSK_PCON_PRISMATIC: {
            /* Constrain displacement perpendicular to slide axis to 0, and clamp slide along axis to [min, max]. */
            f32 ax[3];
            if (b) mv(Rb, c->def.axis_b, ax);
            else memcpy(ax, c->def.axis_b, 12);
            norm3(ax);
            const f32 d[3] = {pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2]};
            const f32 along = dot3(d, ax);
            f32 clamp_along = along;
            if (c->def.max_limit >= c->def.min_limit) {
                if (clamp_along < c->def.min_limit) clamp_along = c->def.min_limit;
                if (clamp_along > c->def.max_limit) clamp_along = c->def.max_limit;
            }
            const f32 err[3] = {
                d[0] - ax[0] * clamp_along,
                d[1] - ax[1] * clamp_along,
                d[2] - ax[2] * clamp_along
            };
            con_apply_pos(a, Ra, ra, b, Rb, rb, err, stiff, &imp_mag, h);
            break;
        }
        default:
            break;
        }

        /* Breakable constraint impulse check */
        if (c->def.break_impulse > 0.f && imp_mag > c->def.break_impulse) {
            c->broken = 1;
            const u32 ch = ((u32)c->gen << 16) | (i + 1u);
            if (P.break_fn) P.break_fn(P.break_user, ch, c->def.body_a, c->def.body_b);
        }
    }
}

/* ---- bhkTrapListener Contact Trigger System ---- */
void osk_phys_set_trap_fn(OskTrapHitFn fn, void *user) { P.trap_fn = fn, P.trap_user = user; }

u32 osk_phys_add_trap(const OskTrapDef *def) {
    if (!def || !def->kind) return OSK_PHYS_NONE;
    for (u32 i = 0; i < OSK_PHYS_MAX_TRAPS; i++) {
        if (P.traps[i].used) continue;
        PhysTrap *t = &P.traps[i];
        memset(t, 0, sizeof *t);
        t->used = 1;
        t->gen = ++P.trap_gen ? P.trap_gen : ++P.trap_gen;
        t->def = *def;
        if (t->def.vel_threshold <= 0.f) {
            t->def.vel_threshold = (def->kind == OSK_TRAP_TRIPWIRE || def->kind == OSK_TRAP_PRESSURE_PLATE) ? 5.f : 120.f;
        }
        if (t->def.cooldown <= 0.f) t->def.cooldown = 0.75f;
        P.ntraps++;
        return ((u32)t->gen << 16) | (i + 1u);
    }
    return OSK_PHYS_NONE;
}

static PhysTrap *trap_of(u32 th) {
    const u32 i = (th & 0xFFFFu) - 1u;
    if (!th || i >= OSK_PHYS_MAX_TRAPS || !P.traps[i].used || P.traps[i].gen != (u16)(th >> 16)) return NULL;
    return &P.traps[i];
}

void osk_phys_remove_trap(u32 th) {
    PhysTrap *t = trap_of(th);
    if (!t) return;
    t->used = 0;
    if (P.ntraps > 0u) P.ntraps--;
}

void osk_phys_clear_traps(void) {
    memset(P.traps, 0, sizeof P.traps);
    P.ntraps = 0u;
}

int osk_phys_trap_set_armed(u32 th, int armed) {
    PhysTrap *t = trap_of(th);
    if (!t) return 0;
    t->def.armed = (u8)(armed ? 1 : 0);
    return 1;
}

u32 osk_phys_trap_count(void) { return P.ntraps; }

static void step_traps(const OskPhysChar *chars, u32 nchar, f32 dt) {
    for (u32 i = 0; i < OSK_PHYS_MAX_TRAPS; i++) {
        PhysTrap *t = &P.traps[i];
        if (!t->used) continue;
        if (t->cd_left > 0.f) {
            t->cd_left -= dt;
            if (t->cd_left < 0.f) t->cd_left = 0.f;
        }
        f32 tpos[3], tvel[3] = {0.f, 0.f, 0.f};
        memcpy(tpos, t->def.pos, 12);
        if (t->def.body_handle) {
            const Body *tb = body_of(t->def.body_handle);
            if (tb) {
                memcpy(tpos, tb->x, 12);
                memcpy(tvel, tb->v, 12);
                memcpy(t->def.pos, tb->x, 12);
            }
        }
        if (!t->def.armed || t->cd_left > 0.f || !chars || !nchar) continue;
        const int is_trigger = (t->def.kind == OSK_TRAP_TRIPWIRE || t->def.kind == OSK_TRAP_PRESSURE_PLATE);
        for (u32 c = 0; c < nchar; c++) {
            if (!osk_collision_capsule_overlaps_aabb(chars[c].feet, chars[c].radius, chars[c].height,
                                                     tpos, t->def.half_extents))
                continue;
            const f32 rv[3] = {tvel[0] - chars[c].vel[0], tvel[1] - chars[c].vel[1], tvel[2] - chars[c].vel[2]};
            const f32 speed = sqrtf(dot3(rv, rv));
            if (!is_trigger && speed < t->def.vel_threshold) continue;
            if (is_trigger && speed < t->def.vel_threshold && t->def.vel_threshold > 5.f) continue;
            const f32 scale = is_trigger ? 1.f : fminf(2.5f, speed / (t->def.vel_threshold > 1.f ? t->def.vel_threshold : 120.f));
            if (P.trap_fn) {
                P.trap_fn(P.trap_user, t->def.ref_id, t->def.kind, c, tpos, speed, t->def.damage * scale, t->def.stagger);
            }
            t->cd_left = t->def.cooldown;
            if (t->def.one_shot) t->def.armed = 0;
            break;
        }
    }
}

/* ---- MQ101 / Wagon Cart Tether Physics (cart_physics_defaults.json 1:1) ---- */
void osk_phys_cart_defaults(OskCartPhysParams *p) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    p->horse_offset[0]  = 0.0f;   /* fHorseOffsetX:Cart */
    p->horse_offset[1]  = 200.0f; /* fHorseOffsetY:Cart */
    p->horse_offset[2]  = 0.0f;   /* fHorseOffsetZ:Cart */
    p->cart_pivot[0]    = 0.0f;   /* fCartPivotX:Cart */
    p->cart_pivot[1]    = 3.0f;   /* fCartPivotY:Cart */
    p->cart_pivot[2]    = 0.7f;   /* fCartPivotZ:Cart */
    p->horse_pivot[0]   = 0.0f;   /* fHorsePivotX:Cart */
    p->horse_pivot[1]   = 0.0f;
    p->horse_pivot[2]   = 0.0f;
    p->cart_limit_min   = -0.75f; /* fCartLimitMin:Cart */
    p->cart_limit_max   = 0.75f;  /* fCartLimitMax:Cart */
    p->tether_offset[0] = 50.0f;  /* fTetherOffsetX:Cart */
    p->tether_offset[1] = 163.0f; /* fTetherOffsetY:Cart */
    p->tether_offset[2] = 13.0f;  /* fTetherOffsetZ:Cart */
    p->pole_z_offset    = -20.0f; /* fPoleZOffset:Cart */
    p->grav_mult        = 3.5f;   /* fGravMult:Cart */
    p->friction         = 100.0f; /* fFriction:Cart */
    p->mass             = 130.0f; /* fMass:Cart */
    p->wheel_ang_damp   = 0.01f;  /* fWheelAngDamp:Cart */
    p->tip_impulse      = 500.0f; /* fTipImpulse:Cart */
    p->wheel_radius     = 48.0f;
}

void osk_phys_cart_tether_step(OskCartTetherState *st, const OskCartPhysParams *p_in,
                               const f32 horse_pos[3], f32 horse_heading, f32 ground_z, f32 dt) {
    if (!st || !horse_pos || !(dt > 0.f) || !isfinite(dt)) return;
    if (st->keyframed) {
        st->vel[0] = st->vel[1] = st->vel[2] = 0.f;
        st->wheel_omega = 0.f;
        return;
    }
    OskCartPhysParams def;
    const OskCartPhysParams *p = p_in ? p_in : (osk_phys_cart_defaults(&def), &def);
    const f32 tow = p->horse_offset[1] > 1.f ? p->horse_offset[1] : 200.f;
    const f32 prev_x = st->pos[0], prev_y = st->pos[1];

    /* Two-body damped tether: pull cart front axle to maintain `tow` behind horse, heading aligned to hitch line */
    const f32 dx = horse_pos[0] - st->pos[0], dy = horse_pos[1] - st->pos[1];
    const f32 dist = sqrtf(dx * dx + dy * dy);
    if (dist > 1e-3f) {
        const f32 nx = dx / dist, ny = dy / dist;
        const f32 target_x = horse_pos[0] - nx * tow;
        const f32 target_y = horse_pos[1] - ny * tow;
        const f32 w = 18.f * (130.f / (p->mass > 10.f ? p->mass : 130.f));
        const f32 alpha = 1.f - expf(-w * dt);
        st->pos[0] += (target_x - st->pos[0]) * alpha;
        st->pos[1] += (target_y - st->pos[1]) * alpha;
        st->heading = atan2f(nx, ny);
    }

    /* Vertical ground suspension weighted by fGravMult (3.5) */
    const f32 gz_w = 14.f * sqrtf(p->grav_mult > 0.1f ? p->grav_mult / 3.5f : 1.f);
    st->pos[2] += (ground_z - st->pos[2]) * (1.f - expf(-gz_w * dt));

    st->vel[0] = (st->pos[0] - prev_x) / dt;
    st->vel[1] = (st->pos[1] - prev_y) / dt;
    st->vel[2] = 0.f;

    /* Clamp horse-to-cart hitch yaw to [fCartLimitMin, fCartLimitMax] = [-0.75, +0.75] rad */
    f32 ha = horse_heading - st->heading;
    while (ha > 3.14159265f) ha -= 6.2831853f;
    while (ha < -3.14159265f) ha += 6.2831853f;
    if (ha > p->cart_limit_max) ha = p->cart_limit_max;
    else if (ha < p->cart_limit_min) ha = p->cart_limit_min;
    st->hitch_angle = ha;

    /* Wheel spin & angular damping (fWheelAngDamp = 0.01) */
    const f32 sy = sinf(st->heading), cy = cosf(st->heading);
    const f32 fwd_v = st->vel[0] * sy + st->vel[1] * cy;
    const f32 wr = p->wheel_radius > 1.f ? p->wheel_radius : 48.f;
    if (fabsf(fwd_v) > 0.5f) {
        st->wheel_omega = fwd_v / wr;
    } else {
        st->wheel_omega *= expf(-(p->wheel_ang_damp * 60.f + p->friction * 0.02f) * dt);
        if (fabsf(st->wheel_omega) < 1e-4f) st->wheel_omega = 0.f;
    }
    st->wheel_spin += st->wheel_omega * dt;

    /* Harness bone world coordinates (sHarnessBoneLeft, sHarnessBoneRight, sHarnessBoneCart) */
    const f32 rx = cy, ry = -sy; /* right = (cos h, -sin h), fwd = (sin h, cos h) */
    const f32 tx = p->tether_offset[0], ty = p->tether_offset[1], tz = p->tether_offset[2];
    st->harness_left[0]  = st->pos[0] - rx * tx + sy * ty;
    st->harness_left[1]  = st->pos[1] - ry * tx + cy * ty;
    st->harness_left[2]  = st->pos[2] + tz;
    st->harness_right[0] = st->pos[0] + rx * tx + sy * ty;
    st->harness_right[1] = st->pos[1] + ry * tx + cy * ty;
    st->harness_right[2] = st->pos[2] + tz;
    st->harness_cart[0]  = st->pos[0] + sy * (ty * 0.5f);
    st->harness_cart[1]  = st->pos[1] + cy * (ty * 0.5f);
    st->harness_cart[2]  = st->pos[2] + tz + p->pole_z_offset;
}
