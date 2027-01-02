/* Props that move: PlayAnimation / PlayGamebryoAnimation and TranslateTo on any placed reference of a ready cell (ACTI,
 * DOOR, MSTT, STAT, ...), what one bumps into while they do, and picking references along a ray. Main thread only.
 * Nothing here knows a form id: the mesh's OSPA payload (osk/world_prop.h), else parametric motion (prop_clip.h).
 *
 * Wiring (engine/app):
 *   osk_world_prop_set_event_fn      completions -> OnAnimationEvent / PlayAnimationAndWait / OnTranslationComplete
 *   osk_world_prop_set_clip_fn       OSPA payload of a mesh (or osk_prop_anim_from_door of its doors.osk row)
 *   osk_world_prop_set_motion_fn     optional: what a base without a payload is (osk_prop_class_of(model path or edid))
 *   osk_world_prop_set_collider      osk_world_prop_col_bind (world/world_prop_col.h) fills it in for an OskCollisionWorld
 *   osk_world_pick_set_kind_fn       optional: the record type of a base (FURN, TACT, MSTT, ... see OSK_PICK_*)
 * The motion itself runs in osk_world_update by osk_world_set_frame_dt's step; callbacks come from there, not from
 * inside a call below (unless more than 64 events wait). The code that adds a cell's static collision must leave out the references for which
 * osk_world_prop_owns_collision is 1. */
#ifndef OSK_WORLD_WORLD_PROP_H
#define OSK_WORLD_WORLD_PROP_H

#include "world/prop_clip.h"
#include "world/world.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_WORLD_PROPS 256      /* references that move or stand moved at once */
#define OSK_PROP_NAME 48

/* ---- animation ---- */
enum { OSK_PROP_PLAY_NONE = 0 /* not loaded, or the model has no such animation: nothing happens, no event comes */,
       OSK_PROP_PLAY_TRACK = 1 /* the model's own keys */, OSK_PROP_PLAY_MOTION = 2 /* parametric */,
       OSK_PROP_PLAY_TIMED = 3 /* no motion known for it; the events still come, after a second */ };
enum { OSK_PROP_PLAYF_INSTANT = 1u << 0 /* at its end at once (a save, a script's OnLoad); the events still come */ };
/* Starts `anim` on a placed reference. wait_event (may be NULL): the event a script waits for; it is reported at the end
 * unless one of the sequence's text keys is called so and came before. Playing over a running animation starts the new
 * one and reports "interrupted" for the old. speed: 1 = as it is. Returns OSK_PROP_PLAY_*. */
int osk_world_prop_play(u32 ref_id, const char *anim, const char *wait_event, f32 speed, u32 flags);

/* How much is seen of a thing whose clip hides it (world_prop_seen.h, `blend`), 0..1: it comes to that in about a second, or `now`. */
void osk_world_prop_show(u32 ref_id, f32 to, int now);
f32 osk_world_prop_seen(u32 ref_id); /* how much of it is drawn now: 1 = as it was placed */

/* ---- TranslateTo ----
 * Glides the reference in a straight line to pos at `speed` units a second while it turns to rot (REFR Euler RADIANS, as
 * OskCellRef.rot; NULL = as it is turned) at no more than rot_speed radians a second (0 = as long as the way takes).
 * speed <= 0: there at once. It stays there after. An animation on the same reference goes on on top of it.
 * Papyrus has degrees: convert. Returns 0 when the reference is not in a ready cell. */
int osk_world_ref_translate_to(u32 ref_id, const f32 pos[3], const f32 rot[3], f32 speed, f32 rot_speed);
/* Stays where it is now; reports OSK_PROP_EV_STOPPED. */
int osk_world_ref_stop_translation(u32 ref_id);

/* ---- what hangs on it ----
 * References that a machine carries (REFR XATR: a tower's bridge on the helper that turns it). The original hangs the 3D of
 * `ref` on the node REF_ATTACH_NODE of `on`, where it was placed (TESV.exe 0x4ea500): from then on it goes wherever that
 * goes, and so does what hangs on it in turn. Here it keeps its placement until `on` moves. The list is not copied. */
typedef struct OskWorldPropAttach { u32 ref, on; } OskWorldPropAttach;
void osk_world_prop_set_attached(const OskWorldPropAttach *list, u32 count);

/* ---- events ----
 * What comes, in this order, for an animation: its text keys as they pass, the wait_event, then "end". A looping
 * sequence never ends: its wait_event comes the first time round. Translation: anim_name OSK_PROP_TRANSLATE, event_name
 * OSK_PROP_EV_ARRIVED or OSK_PROP_EV_STOPPED. A cell that unloads finishes what moves in it: its events come, so that
 * no script waits for ever. The handler may call anything here. */
#define OSK_PROP_EV_END "end"
#define OSK_PROP_EV_INTERRUPTED "interrupted"
#define OSK_PROP_TRANSLATE "TranslateTo"
#define OSK_PROP_EV_ARRIVED "OnTranslationComplete"
#define OSK_PROP_EV_STOPPED "OnTranslationFailed"
typedef void (*OskWorldPropEventFn)(u32 ref_id, const char *anim_name, const char *event_name, void *user);
void osk_world_prop_set_event_fn(OskWorldPropEventFn fn, void *user);

/* ---- state ---- */
typedef struct OskWorldPropState {
    const char *anim;       /* last one played, "" = none */
    f32 time, duration;     /* of it, s */
    f32 value;              /* parametric: where it stands (prop_clip.h) */
    u8 source;              /* OSK_PROP_PLAY_* of it */
    u8 animating, translating;
    u8 moved;               /* not where (or as) it was placed */
    u8 owns_collision;
    u8 last;                /* that was OSK_PROP_SEQ_LAST: a claw door that goes down, or is */
} OskWorldPropState;
int osk_world_prop_state(u32 ref_id, OskWorldPropState *out); /* 0 = never moved */
u32 osk_world_prop_part_sets(u32 *of);                /* how many props have parts of their own in play, of so many */
/* Object -> world of a loaded reference as it is now (of the whole mesh: a sequence of several parts moves them on top). */
int osk_world_ref_matrix(u32 ref_id, f32 out[12]);
/* Its model's bounds (object space); 0 = the model is not in yet. */
int osk_world_ref_bounds(u32 cell_id, u32 ref_index, f32 mn[3], f32 mx[3]);
u64 osk_world_ref_model(u32 ref_id); /* the model a loaded reference was placed with, 0 = none, or not loaded */
/* Back to its placement / all of them (a new game, a save that loads). No events. State outlives its cell otherwise:
 * a gate left open is open when one comes back. */
void osk_world_prop_clear(u32 ref_id);
void osk_world_prop_clear_all(void);

/* ---- what it is drawn with ----
 * Another model in place of the placement's: a destruction stage's (doors.osk 'DMDL', osk/records_door.h: the torn web,
 * the oil pool, the barricade's last stage). It is drawn where the reference is now (moved, gliding, or animated as a
 * whole), shadow included. OSK_PROP_MESHF_SOLID: what one bumps into is the new model's collision (under its mesh's
 * collision key), else nothing of it is in the way. mesh_key 0: nothing is drawn (it is gone). A sequence that moves parts
 * of their own still draws those.
 * Like the rest of a prop's state it outlives its cell and comes back with it; a reference whose cell is not loaded takes
 * it when the cell comes. osk_world_ref_restore_mesh, osk_world_prop_clear and osk_world_prop_clear_all (a new game, a save
 * that loads, a Reset) give it its own model again. A save keeps what osk_world_ref_mesh_swaps lists and sets it again
 * after loading. Returns 0 = no room (OSK_WORLD_PROPS references are moved or swapped already). */
enum { OSK_PROP_MESHF_SOLID = 1u << 0 };
int osk_world_ref_set_mesh(u32 ref_id, u64 mesh_key, u32 flags);
int osk_world_ref_restore_mesh(u32 ref_id);                   /* 0 = it had its own */
int osk_world_ref_mesh(u32 ref_id, u64 *mesh_key, u32 *flags); /* 1 = drawn with another model; outputs may be NULL */
typedef struct OskWorldMeshSwap { u32 ref_id, flags; u64 mesh; } OskWorldMeshSwap;
u32 osk_world_ref_mesh_swaps(OskWorldMeshSwap *out, u32 max); /* how many there are; at most max written (out may be NULL) */

/* The meshes of the last frame's draws whose material runs with their sequence (OSK_PROP_TRACK_LIT), and where it is:
 * osk_gfx_mesh_anim_time wants them. Two references with one model share the later one's. */
typedef struct OskWorldPropClock { OskGpuMesh mesh; f32 seconds; } OskWorldPropClock;
u32 osk_world_prop_clocks(OskWorldPropClock *out, u32 max);

/* ---- sources ---- */
/* OSPA payload of the mesh a reference is drawn with, NULL = none. It must stay valid while the reference's cell is
 * loaded (asked again when the cell comes back). */
typedef const void *(*OskWorldPropClipFn)(void *user, u64 mesh_key, u32 base_form_id, u32 *size);
void osk_world_prop_set_clip_fn(OskWorldPropClipFn fn, void *user);
/* Parametric motion of a base: fill in cls (and what else is known) and return 1, or 0 = go by the animation's name. */
typedef int (*OskWorldPropMotionFn)(void *user, const OskCellRef *ref, u64 mesh_key, OskPropMotion *out);
void osk_world_prop_set_motion_fn(OskWorldPropMotionFn fn, void *user);

/* ---- collision ----
 * While a reference is away from its placement its collision goes where it is, every step: the whole shape, or that of
 * each part of its sequence. What people walk through once it is open (a hinged door, OSK_PROP_TRACK_PASSABLE) is out
 * while it is open. Back at rest the placement's collision is in again before the step ends. */
typedef struct OskWorldPropPart { u64 mesh; f32 world[12]; } OskWorldPropPart;
typedef struct OskWorldPropSolid { f32 dist, normal[3]; u32 cell_id, ref_index; /* cell_id 0: terrain, or nobody's */ } OskWorldPropSolid;
typedef struct OskWorldPropCollider {
    void *user;
    /* Puts `count` solid parts in place of all the reference had (slot: 0 .. OSK_WORLD_PROPS - 1, its own while it is
     * moved). Returns 0 to be asked again next step, having changed nothing (a shape still loads). */
    int (*place)(void *user, u32 slot, u32 cell_id, u32 ref_index, const OskWorldPropPart *parts, u32 count);
    /* Takes the parts out again. `at_rest`: the reference is where it was placed, its static collision must go back in
     * now; mesh = its mesh key, world = its placement. 0: it is gone (its cell unloads). */
    void (*release)(void *user, u32 slot, u32 cell_id, u32 ref_index, int at_rest, u64 mesh, const f32 world[12]);
    /* Picking: the first solid thing along the ray, 1 = hit. NULL = picking by bounds alone, without walls. */
    int (*ray)(void *user, const f32 origin[3], const f32 dir[3], f32 max_dist, OskWorldPropSolid *hit);
    /* 1 = the mesh has a collision shape in memory: the ray above answers for it, not its bounds. */
    int (*solid)(void *user, u64 mesh);
} OskWorldPropCollider;
void osk_world_prop_set_collider(const OskWorldPropCollider *c); /* copied; NULL = none */
int osk_world_prop_owns_collision(u32 cell_id, u32 ref_index);

/* ---- picking ---- */
enum {
    OSK_PICK_ACTI = 1u << 0, OSK_PICK_DOOR = 1u << 1, OSK_PICK_CONT = 1u << 2, OSK_PICK_FURN = 1u << 3,
    OSK_PICK_TACT = 1u << 4, OSK_PICK_MSTT = 1u << 5, OSK_PICK_STAT = 1u << 6, OSK_PICK_DEST = 1u << 7,
    OSK_PICK_FLOR = 1u << 8 /* FLOR and TREE */, OSK_PICK_LIGH = 1u << 9, OSK_PICK_ITEM = 1u << 10,
    OSK_PICK_OTHER = 1u << 11, /* no kind function, or it does not know: FURN, MSTT, STAT and items look alike in a cell */
    OSK_PICK_INTERACTIVE = OSK_PICK_ACTI | OSK_PICK_DOOR | OSK_PICK_CONT | OSK_PICK_FURN | OSK_PICK_TACT | OSK_PICK_MSTT |
                           OSK_PICK_FLOR | OSK_PICK_ITEM,
    OSK_PICK_ANY = 0xFFFu
};
/* One OSK_PICK_* bit for a base, 0 = unknown: then its cell flags say DOOR, ACTI (TACT too), CONT, FLOR, LIGH or OTHER. */
typedef u32 (*OskWorldPickKindFn)(void *user, u32 base_form_id);
void osk_world_pick_set_kind_fn(OskWorldPickKindFn fn, void *user);
typedef struct OskWorldPickHit {
    u32 ref_id, base_form_id, cell_id, ref_index;
    u32 kind;               /* OSK_PICK_* */
    f32 dist, pos[3], normal[3];
    u8 exact;               /* 1 = its collision was hit, 0 = its bounds (it has none) */
    const OskCellRef *ref;  /* valid until its cell unloads */
} OskWorldPickHit;
/* The first reference along the ray whose kind is in filter_mask, within max_dist units (dir need not be normalised).
 * Enabled references only, where they are now. Anything solid in front of it (a wall, the ground, a thing of another
 * kind) hides it. Returns 1 on a hit. */
int osk_world_pick_ref(const f32 origin[3], const f32 dir[3], f32 max_dist, u32 filter_mask, OskWorldPickHit *out);

#ifdef __cplusplus
}
#endif
#endif
