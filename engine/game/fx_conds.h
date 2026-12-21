/* Conditions of magic effects ('FXCN', osk/records_ext.h): an effect of a spell, enchantment, potion or ability acts only while
 * the conditions on it there and those of its MGEF hold. Magic Resistance (1) is off once (2) is taken, Well Fitted asks for a
 * whole set, Reflect Blows for luck: without the conditions every one of them acts all the time.
 *
 * TESV.exe works out the conditions of what is on an actor again every fActiveEffectConditionUpdateInterval seconds. */
#ifndef OSK_GAME_FX_CONDS_H
#define OSK_GAME_FX_CONDS_H

#include <osk/records_dialogue.h>
#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A condition run (OR / AND as in the original), e.g. osk_quest_cond_eval_list with a context: 1 = holds. */
typedef int (*OskFxCondFn)(void *user, const OskRecCond *c, u32 n);

int osk_fx_conds_known(void); /* the table is there (a records.osk since format 11) */
/* How many conditions effect `index` of `spell` (SPEL, ENCH, ALCH, SCRL, INGR) has, its MGEF's not among them. */
u32 osk_fx_cond_count(u32 spell, u32 index);
/* Does effect `index` of `spell`, whose magic effect is `mgef`, act now? fn NULL: only without conditions. Without the table 1: the
 * caller has OskRecSpel.cond_mask and OskRecMgef.conditions then. */
int osk_fx_conds_hold(u32 spell, u32 index, u32 mgef, OskFxCondFn fn, void *user);

#ifdef __cplusplus
}
#endif

#endif
