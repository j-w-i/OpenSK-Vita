/* Rigid bodies of movable objects (osk/physics.h: clutter, props, weapons, debris) and loose rigid things (a severed
 * head). Position based, small substeps (like actor/ragdoll.c): contacts are found once a frame against the static
 * collision world (terrain + fixed shapes) as one plane per hull corner, other bodies and character capsules push.
 *
 * Cost: nothing for a body that sleeps; a body sleeps once it has lain still for SLEEP_S, and never more than
 * OSK_PHYS_AWAKE are awake at once (the oldest is put to sleep first). No allocation; main thread. */
#ifndef OSK_GAME_PHYSICS_H
#define OSK_GAME_PHYSICS_H

#include <osk/physics.h>
#include <osk/types.h>

#include "game/collision.h"

#define OSK_PHYS_SLOTS 96   /* bodies in the world at once (awake or asleep) */
#define OSK_PHYS_AWAKE 24   /* simulated at once */
#define OSK_PHYS_NONE 0u

/* The movable-body table (physics.osk), or NULL / 0 without it. */
int osk_phys_set_table(const void *payload, u32 size);
const OskPhysBody *osk_phys_def(u64 mesh_key);
u32 osk_phys_def_count(void);
f32 osk_phys_def_low(const OskPhysBody *def, const f32 m[12]); /* its lowest point under that matrix, from the origin (0 without one) */
/* Native Skyrim LE immovable overrides carried in physics.osk v3 (0 when absent / v2):
 * - fixed_base: STAT/SCOL base formIDs whose NIF has a dynamic body (TESV.exe 0x004e522c forces MOTION_FIXED).
 * - fixed_ref:  REFR formIDs with defaultDisableHavokOnLoad script (keyframed on load).
 * - char_can_push: whether a character capsule can push this body (TESV.exe 0x00d1a160 / 0x00d63540 / 0x00d313e0). */
int osk_phys_is_fixed_base(u32 base_form);
int osk_phys_is_fixed_ref(u32 ref_form);
int osk_phys_char_can_push(const OskPhysBody *def);

/* A body of `def` placed by `world` (3x4, uniform scale), asleep unless `wake`. user: the caller's (e.g. ref).
 * Returns a handle, OSK_PHYS_NONE when every slot is taken by an awake body. */
u32 osk_phys_add(const OskPhysBody *def, const f32 world[12], u64 user, int wake);
/* A loose sphere (e.g. a severed head): radius, mass in kg, its centre placed at world[3,7,11]. */
u32 osk_phys_add_sphere(f32 radius, f32 mass, const f32 world[12], u64 user);
void osk_phys_remove(u32 h);
void osk_phys_clear(void);
u32 osk_phys_find(u64 user);
u64 osk_phys_user(u32 h);
/* Speed (units/s) at `at` more; wakes it. at NULL: through the centre of mass. */
void osk_phys_push(u32 h, const f32 at[3], const f32 vel[3]);
void osk_phys_spin(u32 h, const f32 w[3]); /* rad/s more */
/* Havok's damping (1/s) of a body (a ball that is no ball, e.g. a head, rolls only a little: high angular damping). */
void osk_phys_set_damping(u32 h, f32 lin, f32 ang);
/* Object -> world now (the mesh's own space, as placed). 0: no such body. */
int osk_phys_matrix(u32 h, f32 world[12]);
int osk_phys_awake(u32 h);
/* Switch a body's motion type between dynamic (keyframed == 0) and keyframed/fixed (keyframed != 0),
 * matching Papyrus ObjectReference.SetMotionType (e.g. MQ101 cart stopping, DisableHavokOnLoad).
 * Looks up by ref_form_id (matching body->user); returns 1 if a matching body was updated. */
int osk_phys_set_motion_type(u32 ref_form_id, int keyframed);
int osk_phys_is_keyframed(u32 h);
/* Centre of mass and bounding radius (scaled). */
int osk_phys_sphere(u32 h, f32 c[3], f32 *r);

/* Characters push bodies about (not the other way round). */
typedef struct OskPhysChar {
    f32 feet[3], radius, height, vel[3];
} OskPhysChar;

typedef struct OskPhysStats {
    u32 bodies, awake, contacts, tris, woke, slept;
    u32 kept;                /* triangles near enough to test corners against */
    u32 reused;              /* bodies that kept last frame's contact planes (they hardly moved) */
    u32 held;                /* bodies that waited a frame for their triangles (gather budget) */
    u32 stale;               /* bodies that kept triangles they had outgrown a frame longer (gather budget) */
    f32 us;                  /* last step */
    f32 gather_us, find_us;  /* of which: triangles gathered, contact planes found */
} OskPhysStats;

/* Steps the awake bodies by dt (s). Impacts (a body hitting something faster than ~150 units/s) are reported. */
typedef void (*OskPhysImpactFn)(void *user, u32 h, u64 body_user, const f32 at[3], f32 speed, u32 material);
void osk_phys_set_impact_fn(OskPhysImpactFn fn, void *user);
void osk_phys_step(const OskCollisionWorld *col, f32 dt, const OskPhysChar *chars, u32 nchar);
const OskPhysStats *osk_phys_stats(void);
/* Handles of the bodies awake or asleep (for drawing), returns count. */
u32 osk_phys_list(u32 *out, u32 max);
/* Returns current linear and angular velocity of a rigid body (0 if invalid handle). */
int osk_phys_velocity(u32 h, f32 vel[3], f32 ang_vel[3]);

/* ============================================================================
 * RIGID-BODY CONSTRAINTS (Fixed-Pool PBD, 0 Cost When Empty/Asleep)
 * ============================================================================ */
#define OSK_PHYS_MAX_CONSTRAINTS 32u

typedef enum OskPhysConstraintKind {
    OSK_PCON_BALL_SOCKET   = 1, /* 3-DOF point-to-point pivot (chains, chandeliers) */
    OSK_PCON_HINGE         = 2, /* 1-DOF revolute hinge about axis (hanging signs, doors) */
    OSK_PCON_LIMITED_HINGE = 3, /* 1-DOF hinge clamped to [min_limit, max_limit] radians (gates, shutters) */
    OSK_PCON_PRISMATIC     = 4, /* 1-DOF linear slide along axis within [min_limit, max_limit] units */
    OSK_PCON_STIFF_SPRING  = 5, /* damped spring maintaining rest_length between anchors */
    OSK_PCON_BREAKABLE     = 6  /* ball-socket / stiff tether that snaps when impulse > break_impulse */
} OskPhysConstraintKind;

typedef struct OskPhysConstraintDef {
    u8 kind;            /* OskPhysConstraintKind */
    u8 pad[3];
    u32 body_a;         /* required rigid body handle */
    u32 body_b;         /* optional second rigid body handle (OSK_PHYS_NONE = fixed world anchor) */
    f32 pivot_a[3];     /* local anchor on body_a (inertia/object space) */
    f32 pivot_b[3];     /* local anchor on body_b, or world-space anchor when body_b == OSK_PHYS_NONE */
    f32 axis_a[3];      /* unit hinge/slide axis in body_a space (or world space for world-anchored) */
    f32 axis_b[3];      /* unit reference axis in body_b/world space */
    f32 min_limit;      /* LIMITED_HINGE (rad) or PRISMATIC (units) */
    f32 max_limit;      /* LIMITED_HINGE (rad) or PRISMATIC (units) */
    f32 rest_length;    /* STIFF_SPRING rest distance (units) */
    f32 stiffness;      /* 0..1 compliance weight (default 0.85) */
    f32 damping;        /* velocity damping along constraint (default 0.15) */
    f32 break_impulse;  /* > 0: breaks when constraint correction impulse exceeds threshold */
} OskPhysConstraintDef;

typedef void (*OskPhysBreakFn)(void *user, u32 constraint_handle, u32 body_a, u32 body_b);
void osk_phys_set_break_fn(OskPhysBreakFn fn, void *user);
u32 osk_phys_add_constraint(const OskPhysConstraintDef *def);
void osk_phys_remove_constraint(u32 ch);
void osk_phys_clear_constraints(void);
int osk_phys_constraint_broken(u32 ch);
u32 osk_phys_constraint_count(void);

/* ============================================================================
 * PHYSICS TRAPS (bhkTrapListener Contact Trigger System, 0 Cost When Empty)
 * ============================================================================ */
#define OSK_PHYS_MAX_TRAPS 32u

typedef enum OskTrapKind {
    OSK_TRAP_TRIPWIRE        = 1,
    OSK_TRAP_PRESSURE_PLATE  = 2,
    OSK_TRAP_PENDULUM_BLADE  = 3,
    OSK_TRAP_SPIKE_WALL      = 4,
    OSK_TRAP_BATTERING_RAM   = 5,
    OSK_TRAP_FALLING_BOULDER = 6
} OskTrapKind;

typedef struct OskTrapDef {
    u32 ref_id;
    u8 kind;            /* OskTrapKind */
    u8 armed;           /* 1 = active */
    u8 one_shot;        /* 1 = disarms after triggering once (tripwire) */
    u8 pad;
    u32 body_handle;    /* optional linked rigid body (boulder/blade/ram; 0 = static volume at pos) */
    f32 pos[3];         /* trigger center (updated from body_handle when linked) */
    f32 half_extents[3];/* AABB half-size */
    f32 vel_threshold;  /* minimum impact speed (units/s) to fire ProcessTrapHit (0 = default by kind) */
    f32 damage;         /* base trap damage */
    f32 stagger;        /* stagger magnitude */
    f32 cooldown;       /* seconds between repeated hits */
} OskTrapDef;

typedef void (*OskTrapHitFn)(void *user, u32 trap_ref, u8 kind, u32 victim_idx,
                             const f32 hit_pos[3], f32 impact_speed, f32 damage, f32 stagger);
void osk_phys_set_trap_fn(OskTrapHitFn fn, void *user);
u32 osk_phys_add_trap(const OskTrapDef *def);
void osk_phys_remove_trap(u32 th);
void osk_phys_clear_traps(void);
int osk_phys_trap_set_armed(u32 th, int armed);
u32 osk_phys_trap_count(void);

/* ============================================================================
 * WATER BUOYANCY & RIVER CURRENTS (0 Cost Outdoors on Dry Land)
 * ============================================================================ */
/* Sets global river/waterfall current velocity (units/s); default {0, 0, 0}. */
void osk_phys_set_water_flow(const f32 flow_vel[3]);
/* Sets per-body buoyancy ratio (1.0 = neutral, > 1.0 floats like wood, < 1.0 sinks like iron; default 1.15). */
void osk_phys_set_buoyancy(u32 h, f32 ratio);

/* ============================================================================
 * MQ101 / WAGON CART TETHER PHYSICS (cart_physics_defaults.json 1:1)
 * ============================================================================ */
typedef struct OskCartPhysParams {
    f32 horse_offset[3];   /* fHorseOffsetX/Y/Z:Cart (0, 200, 0) */
    f32 cart_pivot[3];     /* fCartPivotX/Y/Z:Cart (0, 3, 0.7) */
    f32 horse_pivot[3];    /* fHorsePivotX/Y/Z:Cart (0, 0, 0) */
    f32 cart_limit_min;    /* fCartLimitMin:Cart (-0.75 rad) */
    f32 cart_limit_max;    /* fCartLimitMax:Cart (0.75 rad) */
    f32 tether_offset[3];  /* fTetherOffsetX/Y/Z:Cart (50, 163, 13) */
    f32 pole_z_offset;     /* fPoleZOffset:Cart (-20) */
    f32 grav_mult;         /* fGravMult:Cart (3.5) */
    f32 friction;          /* fFriction:Cart (100.0) */
    f32 mass;              /* fMass:Cart (130.0) */
    f32 wheel_ang_damp;    /* fWheelAngDamp:Cart (0.01) */
    f32 tip_impulse;       /* fTipImpulse:Cart (500.0) */
    f32 wheel_radius;      /* 48.0 units */
} OskCartPhysParams;

typedef struct OskCartTetherState {
    f32 pos[3];            /* cart front axle world position */
    f32 vel[3];
    f32 heading;           /* cart yaw (rad, 0 = +Y cw) */
    f32 pitch, roll;
    f32 hitch_angle;       /* horse-to-cart yaw angle clamped to [limit_min, limit_max] */
    f32 wheel_spin;        /* accumulated wheel rotation (rad) */
    f32 wheel_omega;       /* wheel angular velocity (rad/s) */
    f32 harness_left[3];   /* sHarnessBoneLeft world position */
    f32 harness_right[3];  /* sHarnessBoneRight world position */
    f32 harness_cart[3];   /* sHarnessBoneCart world position */
    u8 keyframed;          /* 1 = Motion_Keyframed / stopped */
    u8 pad[3];
} OskCartTetherState;

void osk_phys_cart_defaults(OskCartPhysParams *p);
/* Deterministic two-body damped tether & wheel/harness step for wagons/MQ101 carts. */
void osk_phys_cart_tether_step(OskCartTetherState *st, const OskCartPhysParams *p,
                               const f32 horse_pos[3], f32 horse_heading, f32 ground_z, f32 dt);

#endif
