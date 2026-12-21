/* People and creatures from levelled lists: who each one is at its level (osk_quest_person), and from that one pick its
 * name, body, clothes, weapon and loot (a records pak with 'BODY'; an older one shows the converter's one draw for all that
 * share a base, as before). Game thread. */
#ifndef OSK_APP_PEOPLE_H
#define OSK_APP_PEOPLE_H

#include <osk/types.h>

struct OskActorPerson;
struct OskCombatStyle;

/* Once the quests run (after every osk_quest_init). */
void app_people_init(void);
/* Who a reference of the base is now and what it wears and holds (osk_actors_set_person_fn); met: it is there, and stays
 * that one. 0 = always the same, as the converter has it. */
int app_person_dress(u32 ref, u32 npc, int met, struct OskActorPerson *out);
/* The name of somebody; npc: the NPC_ the actor module knows it by. 0 = nameless. */
int app_person_name(u32 ref, u32 npc, char *out, u32 cap);
/* The records of what somebody is (race, sex), of its spells, and its level; unchanged when they are its own. */
void app_person_records(u32 ref, u32 npc, u32 *traits, u32 *spells, s32 *level);
/* Its combat style (the CSTY of the NPC_ it takes its AI from): 0 = none, keep the default. */
int app_person_combat_style(u32 ref, u32 npc, struct OskCombatStyle *out);
/* NPC_ whose race, sex and voice it has. 0 = not known. */
u32 app_person_traits(u32 ref);

#endif
