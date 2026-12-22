/* osk-sim with the real renderer on gxmcheck (built as osk-sim-gxm): what engine/app/vita/main_vita.c does around
 * SceGxm, called from host/main_host.c. Without the option these are empty. */
#ifndef OSK_GXC_SIM_H
#define OSK_GXC_SIM_H

#include "app/app.h"
#include "app/quality.h"

#ifdef OSK_GXMCHECK
int gxs_init(OskAppConfig *cfg, const OskQuality *q); /* before osk_app_init: the renderer, its GPU functions and budgets */
void gxs_start(const char *data);                     /* after it */
void gxs_frame(const OskAppFrame *F, u32 frame);
int gxs_finish(void);                                 /* after osk_app_shutdown: the report; the exit code */
#else
static inline int gxs_init(OskAppConfig *cfg, const OskQuality *q) { (void)cfg, (void)q; return 0; }
static inline void gxs_start(const char *data) { (void)data; }
static inline void gxs_frame(const OskAppFrame *F, u32 frame) { (void)F, (void)frame; }
static inline int gxs_finish(void) { return 0; }
#endif

#endif
