/* The seams between quadrants of land (osk/world.h OskTerrainQuad).
 *
 * A quadrant keeps five textures. Where the game painted more, the converter leaves the weakest out and their share goes to
 * the base, so along the line to the next quadrant, which has kept them, one ground ends and another begins as if cut with a
 * knife: the vegetable garden of Kynesgrove, and about every eighth line between quadrants of Skyrim. Here both sides of such
 * a line get the same mix, of the textures both have, and it fades into what each has painted over two rows of vertices. Only
 * the weights in the loaded payload change; lines where nothing was left out stay as they were painted. */
#pragma once
#include <osk/world.h>

/* The four lines inside a cell. */
void osk_land_seams_inside(OskTerrainHeader *h);
/* The line between two cells: b lies east of a, or north of it. */
void osk_land_seams_between(OskTerrainHeader *a, OskTerrainHeader *b, int north);
/* The point where four cells meet: {SW, SE, NW, NE} of it, NULL = not there (yet). */
void osk_land_seams_corner(OskTerrainHeader *const c[4]);
