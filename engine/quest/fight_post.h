#pragma once
#include <osk/packages.h>
#include <osk/records_ai.h>
#include <osk/records_quest.h>

/* Values of OskQuestFightOrder.local_post. A boss may close for a melee
 * attack without inheriting the targeting and movement rules for archers. */
enum { OSK_POST_FIXED, OSK_POST_NPC, OSK_POST_BOSS_MELEE };

/* Recognise a short, unconditional hold around the fighter's initial
 * position. An explicit destination, a scripted package or a different
 * role in the very same quest must keep the original order. */
static inline int osk_boss_melee_post(const OskRecQuestAlias *role, u32 boss,
                                     const OskRecPkai *p, const OskRecPkaiLeaf *hold,
                                     const OskRecPkaiInput *in) {
    return boss && role && role->kind == OSK_QALIAS_REF && role->fill == OSK_QFILL_LOC_ALIAS_REF &&
           role->ref_type == boss && !p->quest && !(p->flags & (OSK_PKAI_F_QUEST | OSK_PKAI_F_HAS_FRAGMENTS)) &&
           p->pkdt_flags == 0x800000u /* weapon drawn only */ && !p->cond.count &&
           p->leaves.count == 1 && hold->proc == OSK_AIPROC_HOLD_POSITION && !hold->cond.count &&
           p->inputs.count == 1 && !hold->input_first && hold->input_count == 1 &&
           !in->role && in->kind == OSK_AIIN_LOCATION && in->sub == OSK_PLOC_NEAR_CURRENT &&
           !in->a && in->b > 0 && in->b <= 256;
}
