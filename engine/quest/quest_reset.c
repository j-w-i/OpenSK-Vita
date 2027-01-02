/* Places that are as new again after a while, and dungeons that are cleared.
 *
 * TESObjectCELL::AttachReset (0x4cd5e0), when a cell is attached: more than iHoursToRespawnCell (240) hours after it was
 * detached, or iHoursToRespawnCellCleared (720) when its location is cleared, its things are what they were placed as
 * (which ones: engine/inventory/cell_reset.c). With an encounter zone the zone's hours count, and a zone may say never.
 * Actors go by when they themselves were last about (0x6ab020), and come back only when their NPC_ says "respawn" or a
 * levelled list says who it is (0x6c5660).
 *
 * BGSLocation (0x4b15b0): a location is cleared while every one of its references of the type Boss that is not switched
 * off is dead. It is asked when one of them dies, or gets up again. The first time after that a "clearable" location
 * plays the dungeon music, and "Cleared" stands on the map from then on, whoever comes back. */
#include "quest/quest_internal.h"

#include <math.h>

#include <osk/actors.h>
#include <osk/records_dobj.h>
#include <osk/records_ext.h>

#include "core/log.h"
#include "game/rec_lookup.h"
#include "game/stats.h"

enum { CLR_NOW = 1u, CLR_EVER = 2u };

int osk_quest_location_cleared(const OskQuestSys *qs, u32 loc, int ever) {
    const u32 *k = qs && loc ? osk_q_kv((OskQuestSys *)qs, KV_CLEARED, loc, 0, 0) : NULL;
    return k && (ever || *k & CLR_NOW);
}
void osk_q_location_set_cleared(OskQuestSys *qs, u32 loc, int on) {
    u32 *k = osk_q_kv(qs, KV_CLEARED, loc, 0, on);
    if (k) *k = on ? CLR_NOW | CLR_EVER : CLR_EVER;
}
int osk_quest_location_clearable(const OskQuestSys *qs, u32 loc) {
    const OskRecLctn *l = loc && qs->t.lctn ? (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc) : NULL;
    const u32 *kw = l ? osk_q_list(qs->t.lctn, l->keywords, 1) : NULL, want = osk_rec_dobj(OSK_DOBJ_KEYWORD_CLEARABLELOCATION);
    for (u32 i = 0; l && i < l->keywords.count; i++)
        if (kw[i] == want) return 1;
    return 0;
}
int osk_quest_location_shows_cleared(const OskQuestSys *qs, u32 loc) { return osk_quest_location_cleared(qs, loc, 1) && osk_quest_location_clearable(qs, loc); }
void osk_q_boss_state(OskQuestSys *qs, u32 ref) { /* it died, or lives again */
    const u32 boss = osk_rec_dobj(OSK_DOBJ_LOCREFTYPE_BOSS);
    if (!qs->t.lctn) return;
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.lctn;
    const u32 *key = (const u32 *)((const u8 *)h + h->keys_offset);
    for (u32 i = 0; i < h->count; i++) {
        const OskRecLctn *l = (const OskRecLctn *)((const u8 *)h + h->rows_offset) + i;
        const u32 *e = osk_q_list(qs->t.lctn, l->refs, 2);
        int of = 0;
        u32 all = 0, dead = 0;
        for (u32 k = 0; k < l->refs.count; k++) {
            if (e[2 * k] != boss) continue;
            of |= e[2 * k + 1] == ref;
            if (osk_quest_ref_disabled(qs, e[2 * k + 1])) continue;
            all++, dead += osk_q_ref_dead(qs, e[2 * k + 1]) != 0;
        }
        if (!of || !all) continue;
        const int now = dead >= all;
        if (now == osk_quest_location_cleared(qs, key[i], 0)) continue;
        osk_q_location_set_cleared(qs, key[i], now);
        OSK_LOGI("quest: location %08x is %s (%u of %u bosses dead)", (unsigned)key[i], now ? "cleared" : "no longer cleared", (unsigned)dead, (unsigned)all);
        if (!now || !osk_quest_location_clearable(qs, key[i])) continue;
        osk_stat_add("Dungeons Cleared", 1);
        const u32 tune = osk_rec_dobj(OSK_DOBJ_DUNGEON_CLEARED_MUSIC);
        if (tune && qs->cfg.hooks.music) qs->cfg.hooks.music(qs->cfg.hooks.user, tune, 1);
    }
}

static u8 zone_flags(const OskQuestSys *qs, u32 zone) {
    const OskRecEczn *z = zone && qs->t.eczn ? (const OskRecEczn *)osk_rec_find(qs->t.eczn, zone) : NULL;
    return z ? z->flags : 0;
}
static f32 hours(const OskQuestSys *qs, int cleared) {
    return cleared ? osk_quest_game_setting_f(qs, "iHoursToRespawnCellCleared", 720.f) : osk_quest_game_setting_f(qs, "iHoursToRespawnCell", 240.f);
}
f32 osk_quest_cell_reset_hours(const OskQuestSys *qs, u32 cell, u32 world, s32 gx, s32 gy, u32 *zone) {
    const u32 *z = qs->t.czon ? (const u32 *)osk_rec_find(qs->t.czon, cell) : NULL;
    if (!z && qs->t.czon && world) z = (const u32 *)osk_rec_find(qs->t.czon, world);
    *zone = z ? *z : 0;
    if (zone_flags(qs, *zone) & OSK_ECZN_F_NEVER_RESETS) return 0.f;
    const f32 at[3] = {((f32)gx + 0.5f) * OSK_CELL_SIZE, ((f32)gy + 0.5f) * OSK_CELL_SIZE, 0.f};
    u32 loc = world ? osk_quest_exterior_location(qs, world, gx, gy) : qs->wf.location ? qs->wf.location(qs->wf.user, at, 0, cell) : 0;
    return hours(qs, osk_quest_location_cleared(qs, loc, 0));
}

/* An NPC_ made from a levelled list is a new one each time. */
static int comes_back(const OskQuestSys *qs, u32 base) {
    const OskRecNpc *own = osk_q_npc_part(qs, base, OSK_TPL_BASE_DATA);
    if (own && own->acbs_flags & 0x8u) return 1;
    const OskRecNpc *n = base && qs->t.npc ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
    for (int d = 0; n && d < 8 && n->template_form; d++) {
        if (qs->t.lvln && osk_rec_find(qs->t.lvln, n->template_form)) return 1;
        n = (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form);
    }
    return 0;
}
f32 osk_quest_actor_respawn_hours(const OskQuestSys *qs, u32 ref) {
    if (!qs || !ref || ref == OSK_PLAYER_REF || ref >= OSK_DYN_REF_BASE) return 0.f;
    const OskRecActorLevel *l = qs->t.alvl ? (const OskRecActorLevel *)osk_rec_find(qs->t.alvl, ref) : NULL;
    if (l && l->zone_flags & OSK_ECZN_F_NEVER_RESETS) return 0.f;
    const OskRecRefLoc *r = osk_q_refl(qs, ref);
    if ((r && r->flags & OSK_REFL_STARTS_DEAD) || !comes_back(qs, osk_q_ref_base(qs, ref))) return 0.f;
    return hours(qs, osk_quest_location_cleared(qs, osk_q_editor_location(qs, ref), 0));
}
void osk_quest_actor_respawned(OskQuestSys *qs, u32 ref) {
    if (!qs || !osk_q_ref_dead(qs, ref)) return;
    osk_quest_ref_resurrect(qs, ref);
    osk_quest_body_whole(qs, ref);
    osk_q_scripts_anew(qs, ref);
    if (osk_quest_ref_hears_reset(qs, ref)) osk_quest_ref_reset(qs, ref);
    osk_q_boss_state(qs, ref);
}

/* A thing somebody took lies in its place again: 1. One that a quest holds, or that has scripts of its own, went along as itself
 * (the original keeps that reference in the bag): it is not placed a second time: 0. */
int osk_quest_ref_placed_again(OskQuestSys *qs, u32 ref) {
    RefState *r = ref ? osk_q_ref(qs, ref, 0) : NULL;
    if (osk_q_in_running_alias(qs, ref)) return 0;
    if (qs->bind && (osk_script_bindings_find(qs->bind, ref) || osk_script_bindings_find(qs->bind, osk_q_ref_base(qs, ref)))) return 0;
    if (!r || (r->flags & (RS_DISABLED_SET | RS_DISABLED)) != (RS_DISABLED_SET | RS_DISABLED)) return 1;
    r->flags &= ~(u32)(RS_DISABLED_SET | RS_DISABLED);
    osk_q_ref_set_container(qs, ref, 0);
    osk_q_bump_enable_ref(qs, ref);
    return 1;
}

int osk_quest_ref_lock_moved(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    return r && r->flags & (RS_LOCKED_SET | RS_LOCK_BROKEN);
}
/* A door or a chest that was made with a lock has it again. */
void osk_quest_ref_relock(OskQuestSys *qs, u32 ref) {
    RefState *r = ref ? osk_q_ref(qs, ref, 0) : NULL;
    if (!r || !(r->flags & (RS_LOCKED | RS_LOCKED_SET | RS_LOCK_BROKEN))) return;
    const u32 was = r->flags;
    r->flags &= ~(u32)(RS_LOCKED | RS_LOCKED_SET | RS_LOCK_BROKEN);
    if (!osk_q_ref_is_locked(qs, ref)) r->flags = was; /* it had none */
    else osk_quest_ref_lock_changed(qs, ref);
}

/* A door stands as it was placed: open or closed (0x44bcf0). */
void osk_quest_door_as_placed(OskQuestSys *qs, u32 ref) {
    RefState *r = ref ? osk_q_ref(qs, ref, 0) : NULL;
    if (!r || !(r->flags & (RS_OPEN_SET | RS_OPEN))) return;
    r->flags &= ~(u32)(RS_OPEN_SET | RS_OPEN);
    qs->door_gen++;
}
int osk_quest_door_moved(const OskQuestSys *qs, u32 ref) {
    const RefState *r = osk_q_ref((OskQuestSys *)qs, ref, 0);
    if (!r || !(r->flags & (RS_OPEN_SET | RS_OPEN))) return 0;
    return ((r->flags & RS_OPEN) != 0) != (qs->t.drop && osk_rec_find(qs->t.drop, ref) != NULL);
}

/* ---- OnReset (0x4cb1c0): what a script put on a thing or on somebody does when the place is as new. It fills the ore vein,
 * sets the trap, puts the lever back and lays the ambush again. Only who has scripts that ran can have changed. */
static int hears(OskQuestSys *qs, const RefState *r) {
    if (!r || !qs->vm || !(r->flags & (1u << 31)) || r->flags & (RS_DYNAMIC | RS_DELETED)) return 0;
    return osk_script_handles(qs->vm, osk_script_obj(r->form, 0), osk_script_name(qs->vm, "onreset"));
}
int osk_quest_ref_hears_reset(OskQuestSys *qs, u32 ref) { return qs && ref && hears(qs, osk_q_ref(qs, ref, 0)); }
/* The people whose place this is (their references are not among the cell's things). say: they are told; else 1 as soon as one would be. */
u32 osk_quest_people_reset(OskQuestSys *qs, u32 cell, u32 world, s32 gx, s32 gy, int say) {
    u32 n = 0, who[64];
    for (u32 i = 0; i < qs->ref_cap && n < OSK_ARRAY_COUNT(who); i++) {
        const RefState *r = &qs->refs[i];
        if (!r->form || !(r->flags & (1u << 31)) || r->flags & RS_DEAD) continue;
        const OskRecRefLoc *l = osk_q_refl(qs, r->form);
        if (!l || !(l->flags & OSK_REFL_ACTOR)) continue;
        if (world ? l->cell || l->world != world || (s32)floorf(l->pos[0] / OSK_CELL_SIZE) != gx || (s32)floorf(l->pos[1] / OSK_CELL_SIZE) != gy : l->cell != cell) continue;
        if (!hears(qs, r)) continue;
        if (!say) return 1;
        who[n++] = r->form;
    }
    for (u32 i = 0; i < n; i++) osk_quest_ref_reset(qs, who[i]); /* (the table may move meanwhile) */
    return n;
}

/* ---- Cell.Reset: a script wants the place as new (the Companions' CR05: its leader lives again). Who died there is back at
 * once; the things in it are when somebody comes in the next time (OSK_QDO_CELL_RESET). */
u32 osk_quest_ref_home_cell(OskQuestSys *qs, u32 ref) {
    const OskRecRefLoc *l = qs && ref ? osk_q_refl(qs, ref) : NULL;
    return !l ? 0 : l->cell || !l->world ? l->cell : qs->wf.exterior_cell ? qs->wf.exterior_cell(qs->wf.user, l->world, l->pos) : 0;
}
static u32 player_cell(OskQuestSys *qs) {
    f32 p[3];
    u32 w = 0, c = 0;
    if (!osk_q_ref_loc(qs, OSK_PLAYER_REF, p, NULL, &w, &c)) return 0;
    return c || !w ? c : qs->wf.exterior_cell ? qs->wf.exterior_cell(qs->wf.user, w, p) : 0;
}
u32 osk_q_cell_reset(OskQuestSys *qs, u32 cell) {
    if (!cell || cell == player_cell(qs)) return 0; /* (not around the player: the game waits until he is gone) */
    u32 n = 0;
    for (u32 i = 0; i < qs->ref_cap; i++) {
        const RefState r = qs->refs[i];
        const OskRecRefLoc *l = r.form && r.flags & RS_DEAD && !(r.flags & (RS_DYNAMIC | RS_DELETED)) ? osk_q_refl(qs, r.form) : NULL;
        if (!l || !(l->flags & OSK_REFL_ACTOR) || l->flags & OSK_REFL_STARTS_DEAD || !comes_back(qs, osk_q_ref_base(qs, r.form)) || osk_quest_ref_home_cell(qs, r.form) != cell) continue;
        osk_quest_actor_respawned(qs, r.form);
        RefState *w = osk_q_ref(qs, r.form, 0);
        if (w) w->flags = RS_PLACE_NEXT(w->flags & ~(u32)(RS_MOVED | RS_ALIVE_SET)); /* where and as it was placed */
        osk_q_x_set(qs, r.form, OSK_QX_DEATH_MINUTE, 0);
        if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_RESPAWN, r.form, 0, 0, NULL, 0, NULL);
        n++;
    }
    OSK_LOGI("quest: cell %08x reset, %u of the dead are back", (unsigned)cell, (unsigned)n);
    return n;
}
