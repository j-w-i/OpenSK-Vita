/* The test player on a quest line (OSK_BOT=mq:DA01,DA02,...): where he goes when the quest's markers do not tell him. */
#ifndef OSK_APP_BOT_LINES_H
#define OSK_APP_BOT_LINES_H
#include "quest/quest.h"

/* `t` holds the quests' open targets (n of them): keeps those of the line (`mine`), without the plain places he has stood at
 * already. None left: the living foes of `quest`, then its people with something new to say (`says`), then where the quest
 * begins. `me` is where he is, `now` the run's clock in seconds. Returns the new count. */
u32 osk_bot_line_targets(OskQuestSys *qs, u32 quest, int (*mine)(const OskQuestSys *qs, u32 quest), int (*says)(void *user, u32 ref),
                         const f32 me[3], f32 now, OskQuestTarget *t, u32 n, u32 cap);
/* The place `quest` begins at (0 = not known), for one that has not begun. */
u32 osk_bot_line_begins(const OskQuestSys *qs, u32 quest);
#endif
