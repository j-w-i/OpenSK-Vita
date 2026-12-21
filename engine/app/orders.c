#include "app/orders.h"
#include <math.h>
#include <string.h>

#define STUCK_S 12.f /* this long without coming nearer: no way there */
static struct {
    u32 who;
    f32 wait_s, radius, left; /* left: seconds of waiting before they have had enough */
    OskOrder o;               /* under way (kind), or done: a place they stay at until the next (GO) */
    int busy;
    f32 best, best_t;
} O;

void osk_orders_begin(u32 who, f32 wait_s, f32 radius) {
    memset(&O, 0, sizeof O);
    O.who = who, O.wait_s = O.left = wait_s, O.radius = radius;
}
void osk_orders_end(void) { memset(&O, 0, sizeof O); }
u32 osk_orders_who(void) { return O.who; }
void osk_orders_give(const OskOrder *o) {
    if (!O.who || !o || !o->kind) return;
    O.o = *o, O.busy = 1, O.best = 1e30f, O.best_t = 0.f;
}
const OskOrder *osk_orders_current(void) { return O.busy ? &O.o : NULL; }

int osk_orders_step(f32 dt, const f32 who[3], const f32 player[3], int cannot) {
    if (!O.who) return OSK_ORDERS_IDLE;
    if (cannot) { osk_orders_end(); return OSK_ORDERS_OVER; }
    const f32 px = who[0] - player[0], py = who[1] - player[1], pz = who[2] - player[2];
    /* without an order only the clock counts, on an errand only the distance */
    if (O.busy ? px * px + py * py + pz * pz > O.radius * O.radius : (O.left -= dt) < 0.f) { osk_orders_end(); return OSK_ORDERS_OVER; }
    if (!O.busy) return OSK_ORDERS_IDLE;
    const f32 d = hypotf(O.o.pos[0] - who[0], O.o.pos[1] - who[1]);
    if (d <= O.o.reach && fabsf(O.o.pos[2] - who[2]) < 200.f) { O.busy = 0, O.left = O.wait_s; return OSK_ORDERS_THERE; }
    if (d < O.best - 24.f) O.best = d, O.best_t = 0.f;
    else if ((O.best_t += dt) > STUCK_S) { O.busy = 0, O.left = O.wait_s, O.o.kind = OSK_ORDER_NONE; return OSK_ORDERS_GAVE_UP; }
    return OSK_ORDERS_IDLE;
}
int osk_orders_goal(u32 ref, f32 goal[3], f32 *radius) {
    if (!O.who || ref != O.who || (!O.busy && O.o.kind != OSK_ORDER_GO)) return 0;
    memcpy(goal, O.o.pos, 12);
    *radius = O.o.reach * 0.8f;
    return 1;
}
int osk_orders_willing(int morality, int theft, int assault) {
    return !(theft && (morality == 1 || morality >= 3)) && !(assault && morality >= 1);
}
