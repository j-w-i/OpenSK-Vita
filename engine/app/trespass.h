/* Being where one has no business: a house that is locked up, or a shop that closes with the player still in it.
 * The original's rules (osk_quest_off_limits): who opened the place decides, not the clock. Somebody of the house who sees
 * the player comes up to them and says so, iTrespassWarnings times, fAITrespassWarningTimer apart; who stays is reported.
 * Where the house was open and shuts now, whoever is there to lock up asks them to leave first. */
#ifndef OSK_APP_TRESPASS_H
#define OSK_APP_TRESPASS_H
#include <osk/types.h>
#include "quest/quest.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskTrespassCb {
    void *user;
    int (*here)(void *user, u32 ref, f32 pos[3]);   /* that person is in the player's place, alive, awake and at peace */
    int (*notices)(void *user, u32 ref);            /* ... and aware of the player */
    void (*come)(void *user, u32 ref, int on);      /* walks up to the player, stays with them; off: back to their day */
    int (*say)(void *user, u32 ref, u32 subtype);   /* a line of that subtype (osk_dialogue_bark) */
    void (*crime)(void *user, u32 ref);             /* the trespass is reported by that person */
} OskTrespassCb;

void osk_trespass_reset(void);
/* cell: the interior the player is in (0 outdoors, or while nobody minds: jail, a black screen, a conversation). */
void osk_trespass_frame(OskQuestSys *qs, const OskTrespassCb *cb, u32 cell, const f32 player[3], f32 dt);
int osk_trespassing(void); /* the player is where they should not be, now: no waiting, no sleeping */
u32 osk_trespass_warner(void); /* who walks after the player for it, 0 = nobody */
#ifdef __cplusplus
}
#endif
#endif
