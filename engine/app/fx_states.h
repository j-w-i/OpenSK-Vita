/* What placed models with a behaviour graph do when something happens to them (osk/fx_states.h): a forge flames up while
 * the smith works the bellows, a magic barrier comes up, a standing stone lights. The placed mesh and its particles are the
 * resting state; a state's own model is an effect model on its own clock (app/fx_art.h) on top of it or in its place.
 *
 * A state stays with its reference when the cell goes, and through a save. */
#ifndef OSK_APP_FX_STATES_H
#define OSK_APP_FX_STATES_H

#include "common/draw.h"
#include <osk/pak.h>
#include <osk/types.h>

#define OSK_SAVE_CHUNK_FXST OSK_FOURCC('F', 'X', 'S', 'T')

/* After fxstates.osk is mounted / at the end. */
void osk_fx_states_init(void);
void osk_fx_states_shutdown(void);
/* The graph of a placed reference hears `event` (a script's PlayAnimation, the clip of who uses it) or is told to play the
 * sequence of that name. Seconds of the state it goes to; 0 = it has no graph or does not know the word. */
f32 osk_fx_states_event(u32 ref, const char *event);
/* Once a frame while the game runs, before osk_art_frame. */
void osk_fx_states_frame(f32 dt, const OskFrameView *view);
/* osk_particles_set_enable_query: 0 for a reference whose particles its state replaces. */
int osk_fx_states_particles(u32 cell_id, u32 ref_index);
/* All as placed (a new game, a save that loads). */
void osk_fx_states_reset(void);
/* The save's rows: bytes written (dst NULL: needed), and back. */
u32 osk_fx_states_save(void *dst, u32 room);
int osk_fx_states_load(const void *src, u32 size);

#endif
