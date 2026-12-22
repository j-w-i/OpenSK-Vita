/* Is a piece of a body or of its clothes outside the view?
 *
 * Bodies are tested against the view by the sphere around the whole figure. Someone standing close, or half beyond the edge
 * of the picture, had every boot and glove drawn: 6 to 11 % of the triangles of bodies in the cart ride and in Helgen. When a
 * skinned mesh arrives, osk_skin_view_build keeps a sphere around what each bone moves of each piece. A vertex lies between
 * the places its bones put it, so when all of a piece's spheres are beyond one side of the view, all of the piece is. */
#ifndef OSK_ASSET_SKIN_VIEW_H
#define OSK_ASSET_SKIN_VIEW_H

#include <osk/types.h>

#include "asset/mesh_runs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_SKIN_VIEW_SPARE 12.f /* units around each sphere: expressions and body weight move vertices a little afterwards */

typedef struct OskSkinView {
    u32 bytes;     /* of the whole block */
    u32 submeshes; /* u32 first[submeshes + 1], then f32 sphere[][4]: centre in the mesh's bind pose, radius (< 0 = bone not used) */
} OskSkinView;

/* From a whole, valid skinned OSKM payload in cached memory, NULL otherwise (free() it). IO thread. */
OskSkinView *osk_skin_view_build(const void *payload, u32 size);

/* 1 = all of the submesh is outside. sides = the view in the world (osk_run_sides), world = row-major 3x4 (NULL = identity),
 * bones = the submesh's palette, 3x4 row-major each. */
int osk_skin_view_outside(const OskSkinView *s, u32 submesh, const OskRunView *sides, const f32 *world, const f32 *bones);

#ifdef __cplusplus
}
#endif

#endif
