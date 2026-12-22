/* osk-sim HOST analysis: how many of the submitted triangles of large meshes lie outside the view, and how many a split of
 * their index lists into runs of neighbouring triangles would skip. OSK_OFFVIEW=out.csv: one row per analysed frame (every
 * 30th) and draw category. Counts only, no timing. */
#ifndef OSK_APP_OFFVIEW_STATS_H
#define OSK_APP_OFFVIEW_STATS_H

#include "common/draw.h"

#ifdef __cplusplus
extern "C" {
#endif

void offview_frame(const OskFrameView *view); /* before the draws of a frame are replayed */
/* A static mesh's draw: its OSKM payload and the detail level drawn (0 = full). */
void offview_draw(const void *payload, const OskDrawItem *it, u32 mesh_lod);
void offview_fx(const OskFrameView *v, const void *payload, const OskDrawItem *it); /* OSK_FXCOVER */

#ifdef __cplusplus
}
#endif

#endif
