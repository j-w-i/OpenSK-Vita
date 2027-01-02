#pragma once
#include "quest/quest.h"
#include "quest/fight_post.h"
#include "combat/combat.h"

/* Melee-only sentries and archers who switch to a blade can follow a
 * player downstairs once combat starts. Keep its original post and allow only a short
 * pursuit of that player. A little hysteresis avoids a repeated turn at
 * the edge. Only a verified encounter boss may leave an alias hold. */
static inline int post_can_pursue(const OskQuestFightOrder *order, const OskCombatant *c,
                                  int player_fight, int scripted, const f32 self[3], const f32 player[3]) {
    if (!player_fight || scripted || order->kind!=OSK_QFO_HOLDS || !order->local_post ||
        (c->arms!=2 && !(c->arms==1 && (c->flags & OSK_CBT_F_IN_COMBAT))) || c->ranged || c->flees || c->searches || c->brawls ||
        /* A pillar should not reset pursuit earlier than combat loses the player.
         * An idle sentry still needs a fresh sighting to leave the post. */
        c->lost_t >= OSK_LOST_AFTER_S || (c->lost_t > 1.f && !(c->flags & OSK_CBT_F_IN_COMBAT)) ||
        c->spell_best>0.f || c->mood & (OSK_MOOD_FEAR|OSK_MOOD_CALM|OSK_MOOD_FRENZY)) return 0;
    if (order->local_post == OSK_POST_BOSS_MELEE &&
        (!(c->flags & OSK_CBT_F_IN_COMBAT) || (!order->pursues && c->lost_t > 0.f))) return 0;
    const f32 range = order->pursues ? 960.f : 768.f;
    const f32 leash = order->radius + range;
    f32 apart=0.f, away=0.f;
    /* A tower can put the player within a short run horizontally but
     * several floors below a boss. Bound height independently for this
     * role, both from the fighter and from its original post. Only the
     * order changes. Navigation still has to find a walkable route. */
    const int boss = order->local_post == OSK_POST_BOSS_MELEE;
    int detour = 0;
    if (boss) {
        const f32 height = leash + range;
        const f32 dz = player[2] - self[2], home_dz = player[2] - order->pos[2];
        if (!(dz >= -height && dz <= height && home_dz >= -height && home_dz <= height)) return 0;
        /* The first flight of a switchback can lead away from the
         * player. Allow one post radius of extra separation only during
         * an existing chase across floors, with the player still nearby. */
        detour = order->pursues && (dz < -order->radius || dz > order->radius);
    }
    for (int k=0;k<(boss ? 2 : 3);k++) {
        const f32 a=player[k]-self[k], b=player[k]-order->pos[k];
        apart+=a*a; away+=b*b;
    }
    const f32 limit = detour && away <= range*range ? leash : range;
    return apart <= limit*limit && away <= leash*leash;
}

/* Runtime fight-order state. The package centre is still the home point
 * once combat ends. No change to a save record or to a quest assignment. */
enum { POST_NORMAL, POST_MELEE, POST_BOW_AIM, POST_BOW_MOVE, POST_BOW_WAIT };

static inline int post_bow_eligible(const OskQuestFightOrder *o, const OskCombatant *c, int active, int sent) {
    return active && !sent && o && o->local_post == OSK_POST_NPC && o->kind == OSK_QFO_HOLDS &&
           c->ranged && !c->flees && !c->searches && !c->brawls &&
           c->lost_t < OSK_LOST_AFTER_S && c->spell_best <= 0.f &&
           !(c->mood & (OSK_MOOD_CALM | OSK_MOOD_FEAR | OSK_MOOD_FRENZY));
}

static inline int post_bow_plan(const OskQuestFightOrder *o, const f32 self[3], const f32 target[3],
                                int clear, f32 range) {
    const f32 x=target[0]-self[0], y=target[1]-self[1], d2=x*x+y*y;
    if (clear && d2<=range*range) return POST_BOW_AIM;
    const f32 dx=self[0]-o->pos[0], dy=self[1]-o->pos[1], dz=self[2]-o->pos[2];
    const f32 leash=o->radius+768.f;
    /* Stop looking for a lane at the limit. Running home here made
     * the same corner trigger the same search over and over. */
    if ((d2<=48.f*48.f && target[2]-self[2]<48.f && self[2]-target[2]<48.f) ||
        (dx*dx+dy*dy+dz*dz>=leash*leash && dx*x+dy*y>=0.f)) return POST_BOW_WAIT;
    return POST_BOW_MOVE;
}
