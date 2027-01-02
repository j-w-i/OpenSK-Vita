/* Between world.c (cells, draws) and the props (world_prop_anim.c, world_pick.c). Not for other modules. */
#ifndef OSK_WORLD_PROP_INT_H
#define OSK_WORLD_PROP_INT_H

#include "world/world_prop.h"

/* ---- world_prop_anim.c ---- */
void wp_shutdown(void);
void wp_cell_event(const OskWorldCell *c, int ready); /* after READY is set / before the cell goes */
void wp_update(f32 dt);
typedef struct WpDraw {
    OskResMesh mesh;
    const f32 *world;
    f32 sphere[4];
    u32 form, look;
    u16 ref_flags;
    u8 part;             /* 1 = a mesh of the prop's own (kept in memory by it) */
    f32 clock;           /* seconds its material's animation has run, < 0 = goes by the world's clock */
    u8 fade;             /* OskDrawItem.dither_fade: 0 = all of it is seen */
} WpDraw;
/* The moved references of this build; matrices live until the build after the next. */
u32 wp_build(u32 flip, const WpDraw **out);
u32 wp_draws(const WpDraw **out); /* what the last wp_build gave */
int wp_draws_form(u32 form);      /* the prop draws this one, wherever a script or a placement has it */
/* A moved reference's matrix, 0 = it is not moved. *whole: 0 = it is drawn in parts (wp_moved_parts). *solid: 0 = nothing of
 * it is in the collision now (an open door), so only its bounds can be met. */
int wp_moved(u32 cell_id, u32 ref_index, f32 world[12], int *whole, int *solid);
/* mesh 0: a part one passes through */
u32 wp_moved_parts(u32 cell_id, u32 ref_index, OskWorldPropPart *out, f32 (*sphere)[4], u32 max);
u32 wp_moved_list(u32 (*cell_ref)[2], u32 max);

/* ---- world_pick.c ---- */
void wp_pick_collider(const OskWorldPropCollider *c);

/* ---- world.c ---- */
int w_ref_find(u32 form, u32 *cell_id, u32 *ref_index);
OskResMesh w_ref_mesh(u32 cell_id, u32 ref_index);
int w_ref_set_prop(u32 cell_id, u32 ref_index, int on); /* hides the placement; 0 = no memory */
void w_ref_unbatch(u32 cell_id, u32 ref_index);
void w_cell_lights_mark(u32 cell_id); /* which of its lights are asked about */
int w_script_moved(u32 form, f32 pos[3], f32 rot[3]);   /* osk_world_set_moved_refs has it */
int w_moved_to(u32 form, f32 pos[3]);                   /* where it stands or glides now; 0 = at its placement */
int w_script_moved_at(u32 i, u32 *form, f32 pos[3], f32 rot[3]); /* 0 past the last; form 0 = dropped */
void w_euler_matrix(const f32 pos[3], const f32 rot[3], f32 scale, f32 out[12]);
int w_door_shown(u32 form);                             /* osk_world_set_doors draws it */
typedef struct WCellRefs { /* a ready cell's drawable references */
    const OskWorldCell *cell;
    const f32 *x, *y, *z, *r;
    const u16 *src;          /* OskCellRef index */
    u32 n4;                  /* padding has r < 0 */
    const u32 *bits[2];      /* references that are somewhere else (props, physics); may be NULL */
    f32 bmin[3], bmax[3];
} WCellRefs;
u32 w_cell_slots(void);
int w_cell_refs(u32 slot, WCellRefs *out);
int w_phys_moved(u32 i, u32 *cell_id, u32 *ref_index, const f32 **world); /* 0 past the last */

#endif
