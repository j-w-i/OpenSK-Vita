/* Orders to a follower: "I need you to do something" (Actor.SetDoingFavor). While it lasts, what the crosshair is on, up to
 * fFavorRequestPickDistance away, is what the follower is told to take, use, open, attack or go to, not what the player does.
 * It ends when the player speaks to them, when no order came for fFavorRequestWaitTimer seconds, or when they are further
 * off than fFavorRequestRadius on an errand (TESV.exe 0x6c2870 begins and ends it, 0x6ca870 is its step). */
#pragma once
#include <osk/types.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { OSK_ORDER_NONE = 0, OSK_ORDER_GO, OSK_ORDER_TAKE, OSK_ORDER_USE, OSK_ORDER_DOOR, OSK_ORDER_OPEN, OSK_ORDER_ATTACK };
typedef struct OskOrder { u32 kind, ref, base; f32 pos[3], reach; } OskOrder; /* reach: how near they go before they do it */
enum { OSK_ORDERS_IDLE = 0, OSK_ORDERS_THERE /* do it now */, OSK_ORDERS_GAVE_UP /* no way there */, OSK_ORDERS_OVER };

void osk_orders_begin(u32 who, f32 wait_s, f32 radius);
void osk_orders_end(void);
u32 osk_orders_who(void);                    /* 0 = nobody waits for orders */
void osk_orders_give(const OskOrder *o);     /* in place of the one before */
const OskOrder *osk_orders_current(void);    /* NULL = none under way */
/* Once a frame: where they and the player are; `cannot`: dead, fighting or gone. */
int osk_orders_step(f32 dt, const f32 who[3], const f32 player[3], int cannot);
/* Where they have to be for the order under way or the place they were sent to; 0 = nowhere (they do as ever). */
int osk_orders_goal(u32 ref, f32 goal[3], f32 *radius);
/* Whether one of that Morality does it: 0 anything, 1 no theft, violence only against enemies, 2 theft but no murder, 3 no crime. */
int osk_orders_willing(int morality, int theft, int assault);
#ifdef __cplusplus
}
#endif
