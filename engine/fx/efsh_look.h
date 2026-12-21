/* How an effect shader (EFSH) looks at a moment: the light its membrane puts on a body and how much of the body its
 * holes have left. The two alphas (fill, edge) run as in the original: up over the fade-in, held, then down to the
 * persistent alpha, and once the effect is told to end, on down to nothing at persistent / fade-out per second
 * (TESV.exe 0x497A70, 0x499220). The renderer has one film per body, not a rim: the edge counts for as much of the body
 * as its falloff covers. The holes (its hole texture against a threshold: 255 the whole body, 0 nothing of it) are a body
 * that is there in part. Its particles are not here. */
#ifndef OSK_FX_EFSH_LOOK_H
#define OSK_FX_EFSH_LOOK_H

#include <osk/records_parity.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskEfshLook { f32 t, fill, edge; } OskEfshLook; /* one that plays: its age and alphas; starts at 0 */
typedef struct OskEfshShow {
    f32 light[3];  /* what is added to the body, 0..1 */
    f32 body;      /* how much of the body is still there, 0..1 (the holes) */
} OskEfshShow;

/* dt further; ending: its time is over or it was stopped. 0 = it is over, nothing of it shows any more. */
int osk_efsh_look_step(const OskRecEfsh *e, OskEfshLook *s, f32 dt, int ending, OskEfshShow *out);
/* Several on one body: the lights add up, the least body counts. */
void osk_efsh_show_add(OskEfshShow *all, const OskEfshShow *one);

#ifdef __cplusplus
}
#endif

#endif
