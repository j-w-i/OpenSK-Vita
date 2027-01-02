#ifndef OSK_QUEST_AMBUSH_MORALE_H
#define OSK_QUEST_AMBUSH_MORALE_H

#include "quest/quest.h"

/* Combat only. For detection and hostility use osk_quest_confidence. */
int osk_quest_combat_confidence(OskQuestSys *qs, u32 actor, u32 npc);

#endif
