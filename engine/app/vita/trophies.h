/* The game's trophies as the Vita's own (SceNpTrophy). The set is sce_sys/trophy/OSKV00001_00/TROPHY.TRP in the VPK
 * (scripts/trophy_set), unsigned as a homebrew's is: the system takes it only with the plugin NoTrpDrm. Without the plugin
 * there are no trophies, and the game is as it was. */
#ifndef OSK_APP_TROPHIES_H
#define OSK_APP_TROPHIES_H

#include <osk/types.h>

/* Once, when pictures are shown: the system installs the set (the first time; it shows a dialog of its own over them). */
void osk_trophies_start(void);
/* osk_app_on_trophy. Never waits: a thread tells the system. Before the set is ready the trophy is kept until it is. */
void osk_trophies_unlock(u32 id);

#endif
