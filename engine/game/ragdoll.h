/* Ragdolls: an actor's body falling limp (osk/ragdoll.h). One OskRagdoll per body that is still moving; once it lies
 * still its bones are done and the object can go. No allocation; thread safe per object (animation jobs).
 *
 * Like Skyrim's Havok ragdolls: rigid capsules tied by the skeleton's joints and limits, each starting with the speed
 * its bone had in the animation (a runner's momentum carries into the fall), a blow at the struck body, real contact
 * with the world's triangles (terrain and static shapes, osk_collision_gather) with friction, the limbs colliding with
 * each other, and rest once nothing moves (by speed, not by time).
 *
 * Cost (bounded): one gather of at most OSK_RAG_TRIS triangles a frame, OSK_RAG_CONTACTS contact planes per body found
 * once a frame, at most OSK_RAG_PAIRS self-collision pairs; 120 Hz substeps, at most 6 a frame. */
#ifndef OSK_RAGDOLL_RUNTIME_H
#define OSK_RAGDOLL_RUNTIME_H

#include <osk/ragdoll.h>

#include "anim/anim.h"
#include "game/collision.h"

#define OSK_RAGDOLL_BONES 128
#define OSK_RAG_CONTACTS 4   /* contact planes per body, found once a frame */
#define OSK_RAG_TRIS 96      /* triangles gathered under and around the body a frame */
#define OSK_RAG_PAIRS 128    /* limb pairs that may collide with each other */

typedef struct OskRagContact {
    f32 n[3], d;   /* n . p >= d + radius keeps the capsule out */
    f32 l[3];      /* the point on the capsule's axis that touches, in the body's frame (from its centre of mass) */
} OskRagContact;

typedef struct OskRagBody {
    f32 x[3], q[4], v[3], w[3]; /* centre of mass, rotation (bone -> world), velocities */
    f32 px[3], pq[4];           /* at the start of the substep */
    f32 im, ii;                 /* 1 / mass, 1 / moment of inertia */
    f32 ball[2][3], r, half;    /* the capsule's ends from the centre of mass, its radius; half its length + r */
    u8 balls, nc, touch, pad;   /* how many ends count; contacts this frame; which of them touched (bits) */
    OskRagContact c[OSK_RAG_CONTACTS];
    f32 jc[3], jp[3];           /* joint from this body's / the parent's centre of mass */
    f32 com[3], scale;          /* centre of mass from the bone; the bone's scale */
    s16 bone, parent;
} OskRagBody;

typedef struct OskRagdollStats {
    u32 tris, contacts, touching, pairs, substeps; /* last step */
    u32 us, steps, us_max;      /* the caller's timing (OSK_RAG_TRACE), all its steps */
} OskRagdollStats;

typedef struct OskRagdoll {
    const OskRagdollBody *def;
    u32 n, bones, frame, npair;
    f32 t, still, carry, avg_v, avg_w; /* seconds limp; still for; substep time left over; recent top speeds */
    u8 touch;                   /* another limp body touched it since the last step */
    f32 grip;                   /* added to the friction against the world (0: Skyrim's) */
    f32 pull_at[3], pull_to[3], pull_most; /* osk_ragdoll_hold: the held point in the body, where it is wanted, the force */
    u8 pull_body;               /* 1 + the held body, 0 none */
    f32 safe[3];                /* where the root was last known to be outside everything */
    OskRagdollStats st;
    u8 pair[OSK_RAG_PAIRS][2];  /* bodies that collide with each other */
    OskRagBody b[OSK_RAGDOLL_MAX_BODIES];
    s8 body_of[OSK_RAGDOLL_BONES];
    OskAnimMat34 local[OSK_RAGDOLL_BONES]; /* the pose it died in, each bone in its parent */
} OskRagdoll;

/* How the body was moving when it went limp. */
typedef struct OskRagdollMotion {
    const OskAnimMat34 *prev; /* model matrices of the bodies' bones (in body order, [count]) a moment before, with
                               * prev_world; NULL: no history (everything moves at vel) */
    f32 prev_world[12];
    f32 dt;                   /* seconds from prev to now */
    f32 vel[3];               /* added to every body (a shove, a knockback; the whole speed without prev) */
    f32 blow_at[3], blow[3];  /* an impulse (kg * units/s) where it was struck (world); blow 0: none */
} OskRagdollMotion;

/* Goes limp in the pose model[] (model space) at `world` (3x4, uniform scale). mo NULL: from rest. 0 = bones missing. */
int osk_ragdoll_start(OskRagdoll *r, const OskRagdollBody *def, u32 count, const OskAnimSkeleton *skel,
                      const OskAnimMat34 *model, const f32 world[12], const OskRagdollMotion *mo);
/* A placed body as the level designers left it (osk/ragdoll.h, the payload `poses`, checked by osk_ragdoll_poses_ok): model[] (any
 * pose, for what hangs on it: fingers) becomes that, its root bone at `at` (model space). 0: none for `ref` on this skeleton. */
int osk_ragdoll_poses_ok(const void *poses, u32 size);
int osk_ragdoll_lay(const void *poses, u32 ref, u64 skel_key, const OskAnimSkeleton *skel, const f32 at[3], OskAnimMat34 *model);
/* Returns 1 once it lies still. */
int osk_ragdoll_step(OskRagdoll *r, const OskCollisionWorld *col, f32 dt);
/* Where its root is now, above the lowest point of the body. */
void osk_ragdoll_place(const OskRagdoll *r, f32 pos[3]);
/* The body nearest the world point `at` (-1 none). */
int osk_ragdoll_nearest(const OskRagdoll *r, const f32 at[3]);
/* A shove: this much speed more. */
void osk_ragdoll_push(OskRagdoll *r, const f32 vel[3]);
/* Every body away from a point at `speed` (units/s) more; below 0 towards it. */
void osk_ragdoll_push_from(OskRagdoll *r, const f32 from[3], f32 speed);
int osk_ragdoll_creeps(const OskRagdoll *r); /* down, and only stirring a little */
/* A blow: impulse J (kg * units/s) at the world point `at`, on the body nearest it. */
void osk_ragdoll_blow(OskRagdoll *r, const f32 at[3], const f32 J[3]);
/* A hand holds the body nearest `at` there and wants that point at `to` (game/pull.h), until told otherwise; `at` NULL: the one held
 * already. to NULL: lets go. */
void osk_ragdoll_hold(OskRagdoll *r, const f32 at[3], const f32 to[3]);
int osk_ragdoll_held(const OskRagdoll *r, f32 at[3]); /* where the held point is now; 0: none */
f32 osk_ragdoll_mass(const OskRagdoll *r);
/* model[] again, for an actor standing at `world`. */
void osk_ragdoll_pose(const OskRagdoll *r, const OskAnimSkeleton *skel, const f32 world[12], OskAnimMat34 *model);
/* Fastest body (units/s) and spin (rad/s) now. */
void osk_ragdoll_speed(const OskRagdoll *r, f32 *v, f32 *w);

/* ---- Powered Ragdoll: Hit Flinch (bEnableHavokHit), Get-Up Blend (hkbGetUpModifier),
 *      Ragdoll-vs-Ragdoll / Clutter Contacts & Water Buoyancy ---- */

/* Spring-damped hit-reaction upper-body flinch (bEnableHavokHit) for living animated actors. */
typedef struct OskRagFlinch {
    u8 active;
    u8 pad;
    s16 bone;
    f32 disp[3];
    f32 vel[3];
    f32 t, dur;
} OskRagFlinch;

void osk_ragdoll_flinch_trigger(OskRagFlinch *f, s16 bone, const f32 impulse[3], f32 duration);
int osk_ragdoll_flinch_step(OskRagFlinch *f, f32 dt);
void osk_ragdoll_flinch_apply(const OskRagFlinch *f, const OskAnimSkeleton *skel, OskAnimMat34 *model);

/* Ragdoll-to-animation get-up blend (hkbGetUpModifier): captures final ragdoll pose & blends into GetUpFromBack/Front. */
typedef struct OskRagGetUp {
    u8 active;
    u8 face_up;   /* 1 = GetUpFromBack (face-up), 0 = GetUpFromFront (face-down) */
    u8 pad[2];
    f32 t, duration;
    u32 bones;
    OskAnimMat34 from[OSK_RAGDOLL_BONES];
} OskRagGetUp;

/* Returns 1 if the ragdoll's torso/pelvis is facing upward (GetUpFromBack), 0 if face-down (GetUpFromFront). */
int osk_ragdoll_is_face_up(const OskRagdoll *r);
/* Captures the ragdoll's current pose in actor model space and initializes a smooth get-up blend. */
void osk_ragdoll_begin_getup(const OskRagdoll *r, const OskAnimSkeleton *skel, const f32 world[12],
                             f32 blend_duration, OskRagGetUp *out);
/* Smoothly blends `anim_model` from `g->from` to `anim_model` over `g->duration`. Returns 1 while blending, 0 when done. */
int osk_ragdoll_blend_getup(OskRagGetUp *g, OskAnimMat34 *anim_model, u32 bone_count, f32 dt);

/* Lightweight ragdoll-vs-ragdoll capsule separation (broadphase AABB reject first; call only for awake ragdolls).
 * Returns number of capsule contacts resolved. */
u32 osk_ragdoll_collide_ragdoll(OskRagdoll *a, OskRagdoll *b);
/* Lightweight ragdoll-vs-clutter sphere contact for awake ragdolls; writes world push delta for the clutter sphere. */
int osk_ragdoll_collide_sphere(OskRagdoll *r, const f32 center[3], f32 radius, f32 inv_mass, f32 out_push[3]);

/* Global water river-current velocity (units/s) applied to submerged ragdolls (0 on dry land). */
void osk_ragdoll_set_water_flow(const f32 flow_vel[3]);

#endif
