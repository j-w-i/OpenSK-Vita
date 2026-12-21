/* Music the game itself asks for (the rest is by place, engine/audio/soundscape.h), internal to engine/app:
 *   places found, words of power learned, the question for a new level, the skills menu, death.
 *   save: 'MUSC' chunk, the music types scripts added and have not taken back; absent = none. */
#ifndef OSK_APP_SOUND_H
#define OSK_APP_SOUND_H

#include "save/save.h"

void app_sound_frame(int player_dead); /* before osk_soundscape_update, in menus too */
void app_sound_reset(void);            /* another game begins */
void app_sound_save(OskSaveWriter *w);
void app_sound_load(const OskSaveImage *img);

#endif
