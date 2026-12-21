/* Orders to a follower (engine/app/orders.c): they go there, do it once, and wait for the next until they have had enough. */
#include "app/orders.h"
#include <stdio.h>

static int s_fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fails++; } } while (0)

static int walk(f32 at[3], const f32 player[3], f32 speed, f32 seconds) { /* what the step says first, 0 = nothing in that time */
    for (f32 t = 0.f; t < seconds; t += 0.1f) {
        f32 g[3], r;
        if (osk_orders_goal(0x10, g, &r) && g[0] > at[0]) at[0] += speed * 0.1f;
        const int s = osk_orders_step(0.1f, at, player, 0);
        if (s) return s;
    }
    return 0;
}
int main(void) {
    const f32 player[3] = {0, 0, 0};
    f32 at[3] = {100, 0, 0}, g[3], r;
    const OskOrder far_off = {OSK_ORDER_USE, 0x20, 0x30, {1000, 0, 0}, 130.f}, stay = {OSK_ORDER_GO, 0, 0, {1500, 0, 0}, 70.f};
    osk_orders_give(&far_off);
    CHECK(!osk_orders_who() && !osk_orders_current()); /* nobody waits for orders */

    osk_orders_begin(0x10, 40.f, 4000.f);
    CHECK(osk_orders_who() == 0x10 && !osk_orders_goal(0x10, g, &r));
    CHECK(walk(at, player, 150.f, 30.f) == 0);
    osk_orders_give(&far_off);
    CHECK(osk_orders_goal(0x10, g, &r) && g[0] == 1000.f && r < 130.f && !osk_orders_goal(0x11, g, &r));
    CHECK(walk(at, player, 150.f, 20.f) == OSK_ORDERS_THERE && at[0] > 860.f);
    CHECK(!osk_orders_current() && !osk_orders_goal(0x10, g, &r) && osk_orders_who() == 0x10); /* once, and ready for more */
    osk_orders_give(&stay);
    CHECK(walk(at, player, 150.f, 20.f) == OSK_ORDERS_THERE);
    CHECK(osk_orders_goal(0x10, g, &r) && g[0] == 1500.f); /* stays where they were sent */
    CHECK(walk(at, player, 0.f, 39.f) == 0);               /* the wait began anew */
    CHECK(walk(at, player, 0.f, 3.f) == OSK_ORDERS_OVER && !osk_orders_who());

    osk_orders_begin(0x10, 40.f, 4000.f); /* no way there: says so and waits for another */
    osk_orders_give(&far_off);
    at[0] = 100.f;
    CHECK(walk(at, player, 0.f, 20.f) == OSK_ORDERS_GAVE_UP && osk_orders_who() == 0x10 && !osk_orders_goal(0x10, g, &r));
    osk_orders_give(&far_off); /* left behind by the player on an errand, and a fight */
    CHECK(osk_orders_step(0.1f, at, (const f32[3]){0, 5000, 0}, 0) == OSK_ORDERS_OVER && !osk_orders_who());
    osk_orders_begin(0x10, 40.f, 4000.f);
    CHECK(osk_orders_step(0.1f, at, player, 1) == OSK_ORDERS_OVER && !osk_orders_who());

    CHECK(osk_orders_willing(0, 1, 1) && !osk_orders_willing(1, 1, 0) && !osk_orders_willing(1, 0, 1));
    CHECK(osk_orders_willing(2, 1, 0) && !osk_orders_willing(2, 0, 1) && !osk_orders_willing(3, 1, 0) && osk_orders_willing(3, 0, 0));
    printf(s_fails ? "orders: %d failed\n" : "orders ok\n", s_fails);
    return s_fails != 0;
}
