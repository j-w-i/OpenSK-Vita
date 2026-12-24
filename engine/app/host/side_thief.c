/* The test player as a thief (side_thief.h): the goods of a city's palace and shops one by one, crouched; a pocket picked. */
#include "app/host/side_thief.h"

#include <string.h>

#include "core/log.h"
#include "inventory/inventory.h"
#include "ui/ui_data.h"
#include "world/world.h"

#define TGRNT 0x60990u
/* {city, a thing in its palace, a thing in one of its shops} */
static const u32 k_rich[][3] = {{0x18A56u, 0x4A39Du, 0xC7329u}, {0x18A59u, 0x10B0F1u, 0xC7320u}, {0x18A58u, 0xE61AAu, 0xC7346u}, {0x18A5Au, 0x103376u, 0xC7322u}, {0x18A57u, 0x103378u, 0xC7319u}};
static u32 s_had[256], s_nhad; /* what he has been at */

static int had(u32 ref) {
    for (u32 i = 0; i < s_nhad; i++) if (s_had[i] == ref) return 1;
    return 0;
}
static int belongs(OskQuestSys *qs, u32 ref, u32 cell) {
    OskRecOwn o = {0};
    if (!osk_quest_owner(qs, ref, &o.owner) && !ui_row("UOWN", ref, &o, sizeof o) && !osk_quest_owner(qs, cell, &o.owner) && !ui_row("UOWN", cell, &o, sizeof o)) return 0;
    return o.owner && o.owner != 7u && !osk_quest_in_faction(qs, OSK_PLAYER_REF, o.owner);
}
int side_steal(OskQuestSys *qs, u32 quest, s32 stage, OskSideGoal *g) {
    if (quest != TGRNT || stage != 10 || s_nhad == OSK_ARRAY_COUNT(s_had)) return 0;
    const u32 city = osk_quest_alias_ref(qs, quest, 7);
    const u32 *rich = NULL;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_rich); i++) if (k_rich[i][0] == city) rich = k_rich[i];
    if (!rich) return 0;
    const OskWorldCell *cells[64];
    const u32 nc = osk_world_ready_cells(cells, 64);
    f32 pp[3], best = 1e30f;
    u32 w = 0, c = 0;
    if (!osk_quest_ref_position(qs, OSK_PLAYER_REF, pp, &w, &c)) return 0;
    const int guild = c == 0x16BCFu || c == 0x16BD0u; /* (not from the guild itself: they throw him out for it) */
    for (u32 k = 0; c && !guild && k < nc; k++)
        for (u32 i = 0; i < cells[k]->ref_count; i++) {
            const OskCellRef *r = &cells[k]->refs[i];
            OskItemInfo it;
            if (!osk_items_get(r->base_form_id, &it) || it.value < 10 || osk_witems_is_taken(r->form_id) || osk_quest_ref_disabled(qs, r->form_id) || had(r->form_id) || !belongs(qs, r->form_id, c)) continue;
            const f32 dx = r->pos[0] - pp[0], dy = r->pos[1] - pp[1], dz = 3.f * (r->pos[2] - pp[2]), d = dx * dx + dy * dy + dz * dz;
            if (d < best) best = d, g->ref = r->form_id, memcpy(g->pos, r->pos, 12);
        }
    if (best < 1e29f) {
        s_had[s_nhad++] = g->ref, g->how = OSK_SIDE_TAKE, g->item = 1, g->cell = c, g->more = 1;
        return 1;
    }
    for (u32 k = 1; k < 3; k++) {
        if (had(rich[k])) continue;
        s_had[s_nhad++] = rich[k];
        g->how = OSK_SIDE_VISIT, g->ref = rich[k];
        if (osk_quest_ref_position(qs, rich[k], g->pos, &w, &c)) { g->world = c ? 0 : w, g->cell = c; return 1; }
    }
    return 0;
}
int side_rob(OskQuestSys *qs, u32 quest, OskSideGoal *g) {
    const int qi = osk_q_index(qs, quest);
    if (qi < 0 || !osk_quest_is_running(qs, quest)) return 0;
    for (u32 i = 0; i < qs->qrows[qi].aliases.count; i++) {
        const u32 f = qs->alias_fill[qs->qrows[qi].aliases.first + i], who = f && f != OSK_PLAYER_REF ? osk_q_ref_container(qs, f) : 0;
        u32 w = 0, c = 0;
        if (!who || who == OSK_PLAYER_REF || !osk_quest_ref_is_actor(qs, who) || osk_quest_ref_dead(qs, who) || osk_quest_ref_disabled(qs, who) || had(who ^ f) || s_nhad == OSK_ARRAY_COUNT(s_had)) continue;
        if (!osk_quest_ref_position(qs, who, g->pos, &w, &c)) continue;
        s_had[s_nhad++] = who ^ f;
        g->how = OSK_SIDE_ROB, g->ref = who, g->item = osk_q_ref_base(qs, f), g->world = c ? 0 : w, g->cell = c;
        return 1;
    }
    return 0;
}
