/* engine/game/fx_conds: see fx_conds.h. */
#include "game/fx_conds.h"

#include "game/rec_lookup.h"

#include <osk/hash.h>
#include <osk/records_ext.h>

#define RUN_MAX 32u /* conditions of one effect; Skyrim.esm has at most 16 */

static const OskRecLookup *table(void) { return osk_rec_shared(OSK_FOURCC('F', 'X', 'C', 'N')); }
int osk_fx_conds_known(void) { return table() != NULL; }

/* The conditions of one effect, in order; returns how many there are (more than RUN_MAX: cut). */
static u32 run_of(u32 form, u32 index, OskRecCond out[RUN_MAX]) {
    OskRecFxConds x;
    const OskRecLookup *t = table();
    if (!t || !form || !osk_rec_lookup_row(t, form, &x, sizeof x)) return 0;
    u32 n = 0;
    OskRecPerkCond c[RUN_MAX * 2u];
    const u32 k = osk_rec_lookup_list(t, x.conds, 9, (u32 *)c, OSK_ARRAY_COUNT(c));
    for (u32 i = 0; i < k && n < RUN_MAX; i++)
        if (c[i].tab == index) out[n++] = c[i].cond;
    return n;
}
u32 osk_fx_cond_count(u32 spell, u32 index) {
    OskRecCond c[RUN_MAX];
    return run_of(spell, index, c);
}

int osk_fx_conds_hold(u32 spell, u32 index, u32 mgef, OskFxCondFn fn, void *user) {
    OskRecCond c[RUN_MAX];
    u32 n = run_of(spell, index, c);
    if (n && (!fn || !fn(user, c, n))) return 0;
    n = run_of(mgef, 0, c);
    return !n || (fn && fn(user, c, n));
}
