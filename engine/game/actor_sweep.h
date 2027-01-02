#ifndef OSK_GAME_ACTOR_SWEEP_H
#define OSK_GAME_ACTOR_SWEEP_H
#include "game/collision.h"

/* Grounded actors track their floor separately. Sweep the body horizontally
 * against steep faces that rise above the permitted step, in either winding. */
int osk_actor_sweep_wall(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                         const f32 motion[3], f32 step_height, OskSweepHit *hit);
/* Test the lower volume at the proposed landing. The optional horizontal
 * normal points away from the blocking face. */
int osk_actor_descent_blocked(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                              const f32 from[3], f32 step_height, f32 normal[2]);
/* Only a grounded uphill chase supplies a nav height query. */
typedef int (*OskStairNav)(const f32 pos[3], f32 *z);
int osk_actor_sweep_ascent(const OskCollisionWorld *w, const OskCapsule *cap, const f32 feet[3],
                           const f32 motion[3], f32 step_height, OskStairNav nav, OskSweepHit *hit);
/* Only for a verified overlap with a tabletop above a separate floor. */
int osk_actor_clear_table(const OskCollisionWorld *w,const OskCapsule *cap,const f32 feet[3],
                          const f32 motion[3],const OskRayHit *top);
/* For a proven overlap with a low, sloping edge. Test the outward path
 * against every other obstacle, including adjacent faces on this mesh. */
int osk_actor_clear_rim(const OskCollisionWorld *w,const OskCapsule *cap,const f32 feet[3],
                        const f32 motion[3],const OskRayHit *rim,f32 top);
#endif
