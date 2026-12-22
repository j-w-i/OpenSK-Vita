#ifndef OSK_APP_MQ_LINE_H
#define OSK_APP_MQ_LINE_H
#include "quest/quest.h"
/* Test player (OSK_BOT=mq:Q1,Q2,..): who has something to say that moves a quest on, as a player asking round would find
 * out, and when nobody has: which condition holds their lines back. Lines count when a script hangs on them and they are
 * of the quest, or their script knows it (a town's own dialogue quest gives many of the small ones). */
typedef struct OskMqGiver {
    u32 ref, info, topic;  /* who says it, the line, its topic (the first one a talk can begin with, when that is known) */
    int ready;             /* 1: they would say it (or its way in) now */
    u32 func, p1, p2;      /* not ready: the condition that fails first, its parameters */
    int run_on;
    f32 value, want;       /* what it gave, what it is compared with */
    u32 op;
    u32 item;              /* the only thing missing is this item (or list) in the player's bag, ... */
    s32 count;             /* ... that many of it */
} OskMqGiver;
/* Those of `quest`, ready ones first. `skip(user, ref)` leaves out what somebody has ready to say. */
u32 osk_mq_givers(OskQuestSys *qs, u32 quest, int (*skip)(void *user, u32 ref), void *user, OskMqGiver *out, u32 cap);
/* Places of the quest worth a look when nobody has anything to say and no marker shows: volumes whose script knows it (the
 * lowest stage first), then its people and things (before it runs: those known from the data). `been`: refs seen already. */
u32 osk_mq_givers_left(void); /* people the last osk_mq_givers call left out though they have such a line (skip) */
typedef struct OskMqLead { u32 ref; f32 pos[3]; u32 world, cell; int volume; } OskMqLead;
int osk_mq_lead(OskQuestSys *qs, u32 quest, const u32 *been, u32 nbeen, OskMqLead *out);
#endif
