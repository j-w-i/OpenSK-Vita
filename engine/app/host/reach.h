/* Could a person with a controller go on from here? (host/reach.c) */
#ifndef OSK_APP_HOST_REACH_H
#define OSK_APP_HOST_REACH_H

#include "app/app.h"

/* OSK_REACH="PLACE X Y Z  GX GY GZ [doors][,walk][,from=X/Y/Z][,use=REF+REF..]": PLACE = an interior CELL, or wWORLD (hex). Goes there, then tries everything a
 * player can do with the stick, sprint and jump from X Y Z on, with the player's own controller in the game's collision,
 * until he stands within 150 units of G or there is nowhere left to go. doors: the doors that swing are
 * opened first, locked ones too. walk: no jumps. use: the player uses these first, 6 s
 * for each. from: he comes in there, and is put at X Y Z once the place has loaded. Prints "reach:" lines. step: runs the game one frame. Returns 0 = reached, 1 = not, 2 = bad arguments. */
int reach_run(const char *spec, const OskAppFrame *(*step)(void));

#endif
