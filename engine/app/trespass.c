#include "app/trespass.h"

#include <math.h>
#include <string.h>

#define TICK_S 0.25f
#define NEAR_U 400.f /* the radius of the warner's package in the original */

static struct {
    u32 cell, warner;
    f32 tick, since; /* since: seconds since the last warning */
    u8 off;          /* off limits now */
    u8 was_open;     /* it was open to all while the player was in it */
    u8 closing;      /* "time to go" was said */
    u8 warned;       /* warnings given */
    u8 reported;
} S;

void osk_trespass_reset(void) { memset(&S, 0, sizeof S); }
int osk_trespassing(void) { return S.off; }
u32 osk_trespass_warner(void) { return S.warner; }

static void let_go(const OskTrespassCb *cb) {
    if (S.warner) cb->come(cb->user, S.warner, 0);
    S.warner = 0;
}
static f32 away(const f32 a[3], const f32 b[3]) {
    const f32 x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
/* The nearest of the house. One who shuts up shop looks through the rooms; the others have to see the player. */
static u32 pick(OskQuestSys *qs, const OskTrespassCb *cb, const f32 player[3], int looks) {
    u32 who[16], best = 0;
    f32 bd = 1e9f, p[3];
    const u32 n = osk_quest_household(qs, S.cell, who, 16);
    for (u32 i = 0; i < n; i++) {
        if (!cb->here(cb->user, who[i], p) || (!looks && !cb->notices(cb->user, who[i]))) continue;
        const f32 d = away(p, player);
        if (d < bd) bd = d, best = who[i];
    }
    return best;
}

void osk_trespass_frame(OskQuestSys *qs, const OskTrespassCb *cb, u32 cell, const f32 player[3], f32 dt) {
    if (!qs || cell != S.cell) {
        let_go(cb);
        osk_trespass_reset();
        S.cell = qs ? cell : 0;
        S.tick = TICK_S; /* (looked at at once) */
    }
    if (!S.cell) return;
    S.since += dt;
    if ((S.tick += dt) < TICK_S) return;
    S.tick = 0.f;
    S.off = (u8)osk_quest_off_limits(qs, S.cell, 0x14u);
    if (!S.off) {
        let_go(cb);
        S.was_open = 1, S.closing = S.warned = S.reported = 0;
        return;
    }
    if (S.reported) return;
    const f32 gap = osk_quest_game_setting_f(qs, "fAITrespassWarningTimer", 10.f);
    f32 p[3];
    if (S.warner && !cb->here(cb->user, S.warner, p)) let_go(cb);
    if (!S.warner) {
        S.warner = pick(qs, cb, player, S.was_open);
        if (!S.warner) return;
        cb->come(cb->user, S.warner, 1);
        cb->here(cb->user, S.warner, p);
    }
    if (away(p, player) > NEAR_U || ((S.closing || S.warned) && S.since < gap)) return;
    if (S.was_open && !S.closing) {
        if (cb->say(cb->user, S.warner, OSK_FOURCC('T', 'I', 'T', 'G'))) S.closing = 1, S.since = 0.f;
        return;
    }
    if (!S.closing && !S.warned && !cb->notices(cb->user, S.warner)) return;
    if (S.warned < (u8)osk_quest_game_setting_f(qs, "iTrespassWarnings", 2.f)) {
        osk_quest_trespass_warned(qs, S.warner, 0x14u); /* the line depends on which warning it is */
        cb->say(cb->user, S.warner, OSK_FOURCC('T', 'R', 'E', 'S'));
        S.warned++, S.since = 0.f;
        return;
    }
    cb->crime(cb->user, S.warner);
    cb->say(cb->user, S.warner, OSK_FOURCC('T', 'R', 'E', 'S'));
    S.reported = 1;
    let_go(cb);
}
