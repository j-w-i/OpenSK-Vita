/* The 3D model a menu shows: the selected item in the inventory, container, barter and crafting menus, a spell's sign in the magic
 * menu. Placed as Skyrim places it (ui_records.osk 'INVM'); drawn after the backdrop and before the movie. Without
 * that table nothing is shown. Game thread. */
#ifndef OSK_UI_MODEL_H
#define OSK_UI_MODEL_H

#include <osk/records_ui.h>

#include "common/draw.h"
#include "platform/input.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Once a frame after osk_ui_swf_tick: which model, the right stick turns it, keeps it streaming. game: the frame's view;
 * the light around the player falls on the item too. */
void osk_ui_model_tick(const OskInput *in, const OskFrameView *game, f32 dt);
void osk_ui_model_shutdown(void);
/* A model on black with the fog around it, for a camera at the origin looking along -y (right is -x): the loading screens;
 * the title has its own. Kept by the caller, NULL = none. model 0: only the fog. */
typedef struct OskUiScene {
    int shown;   /* 0 = only bring the model in */
    u64 model;
    f32 half_tan, world[12], fog[12];
} OskUiScene;
void osk_ui_model_scene(const OskUiScene *s);
/* What to draw, as osk_gfx_submit takes it. 0 = nothing (or not loaded yet). */
int osk_ui_model_alone(void); /* 1 = it stands on black (the title, a loading screen), nothing else behind it */
int osk_ui_model_draws(const OskFrameView **view, OskDrawList **list);

/* The lock being picked (ui_swf_lock.c): the pick's angle in degrees; the rest 0..1: how far the lock is round, how far it and the
 * pick have come in, how worn the pick is, how far it has fallen out broken (0 = whole). skeleton: the Skeleton Key is used. */
typedef struct OskUiLockPose { f32 pick, turn, lock_in, pick_in, worn, broken; int skeleton; } OskUiLockPose;
void osk_ui_lock_pose(OskUiLockPose *p);

/* The book being read (ui_swf_book.c); opened: seconds since. A place on its page (u, v 0..1 from the top left; right = the
 * second one) on the 960x544 screen; shown: it is there. */
typedef struct OskUiBookPose { u64 model; int note, journal; f32 opened; } OskUiBookPose;
void osk_ui_book_pose(OskUiBookPose *p);
int osk_ui_book_shown(void);
void osk_ui_book_point(int right, f32 u, f32 v, f32 *x, f32 *y);

/* The camera of the item menus, and an item's object -> world matrix in front of it (turn: 3x3, row-major). */
typedef struct OskUiModelPlace { f32 pos[3], scale; } OskUiModelPlace;
void osk_ui_model_camera(OskFrameView *v);
void osk_ui_model_matrix(const OskRecInvm *m, const OskUiModelPlace *p, const f32 turn[9], f32 out[12]);
/* A note or book (its box mn..mx) whose edge the viewer would see is turned to him. */
void osk_ui_model_sheet(OskRecInvm *m, const f32 mn[3], const f32 mx[3]);
/* The matrix of a submesh that faces the viewer, in a model standing at `world`. */
void osk_ui_model_face(const OskRecInvmFace *f, const f32 world[12], f32 out[12]);

#ifdef __cplusplus
}
#endif
#endif
