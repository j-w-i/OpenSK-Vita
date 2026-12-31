/* What the game hides although it is in plain view (host/holes.c, scripts/holes_sweep.py). */
#ifndef OSK_APP_HOST_HOLES_H
#define OSK_APP_HOST_HOLES_H

#include "app/app.h"

/* OSK_HOLES=FILE, lines "P WORLD CELL X Y Z NAME" (hex, one of the two 0) and after each its eyes, "S X Y Z". From every eye the
 * whole room is looked at twice: as the game draws it, and with nothing hidden (rooms and portals, hiding shapes, the table of
 * the walled cities). Prints a line for each thing that covers part of a picture only in the second:
 *   HOLE cell eye yaw pitch pixels-in-a-thousand  x y z of the thing
 *   VOID cell eye yaw pitch pixels-in-a-thousand  where nothing stands at all, with nothing hidden either
 * step: runs the game one frame. Returns 0 = nothing hidden wrongly, 1 = something, 2 = no such file. */
int holes_run(const char *file, const OskAppFrame *(*step)(void));

#endif
