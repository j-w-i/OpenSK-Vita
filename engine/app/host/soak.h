/* Long runs of osk-sim that save, load and watch themselves (host/soak.c). */
#ifndef OSK_APP_HOST_SOAK_H
#define OSK_APP_HOST_SOAK_H

#include "app/app.h"

/* OSK_SOAK="DIR [key=value ...]": on for this run. After osk_app_init.
 *   every=S    a save and a load of it about every S played seconds (0 = none), at any moment, doors and fights included
 *   health=S   a "soak: health" line every S played seconds (60): memory, script tables, handles, frame time
 *   burst=N    every tenth load is N loads in a row (0 = never), with the memory after each
 *   seed=N     of the moments */
typedef struct SoakHost {
    u32 (*save)(u8 **image);            /* serialises the game: size, 0 = failed */
    int (*load)(const char *path);      /* loads a file and runs until the player is there: 0 = fine */
} SoakHost;
void soak_init(const SoakHost *host);
void soak_frame(const OskAppFrame *F, f32 dt, u32 frame_us);
void soak_report(void);

#endif
