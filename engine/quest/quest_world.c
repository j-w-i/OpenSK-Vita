/* Quest <-> world integration (Q3): live positions and actor traits from the game, deaths from combat, the game
 * clock globals, objective text and quest marker targets. See quest.h ("Q3"). */
#include "quest/quest_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

static const OskRecTableHeader *hdr(const void *t) { return (const OskRecTableHeader *)t; }

void osk_quest_sys_set_world_fns(OskQuestSys *qs, const OskQuestWorldFns *fns) {
    if (fns) qs->wf = *fns;
    else memset(&qs->wf, 0, sizeof qs->wf);
}

void osk_quest_sys_set_item_fns(OskQuestSys *qs, const OskQuestItemFns *fns) {
    if (!qs) return;
    if (fns) qs->itf = *fns;
    else memset(&qs->itf, 0, sizeof qs->itf);
}

void osk_quest_sys_set_av_fns(OskQuestSys *qs, const OskQuestAvFns *fns) {
    if (!qs) return;
    if (fns) qs->avf = *fns;
    else memset(&qs->avf, 0, sizeof qs->avf);
}

int osk_q_is_objref(OskQuestSys *qs, u32 form) {
    if (!form || form == OSK_PLAYER_REF) return 0;
    if (osk_q_refl(qs, form)) return 1;
    const RefState *r = osk_q_ref(qs, form, 0);
    return r && (r->flags & RS_DYNAMIC);
}
u32 osk_q_ref_container(OskQuestSys *qs, u32 ref) {
    const u32 *k = ref ? osk_q_kv(qs, KV_INCONT, ref, 0, 0) : NULL;
    return k ? *k : 0;
}
void osk_q_ref_set_container(OskQuestSys *qs, u32 ref, u32 container) {
    u32 *k = ref ? osk_q_kv(qs, KV_INCONT, ref, 0, container != 0) : NULL;
    if (k) *k = container;
}

static u32 dropped_ref(OskQuestSys *qs, u32 base) { /* the reference the player dropped as a plain pile */
    for (u32 i = 0; i < OSK_ARRAY_COUNT(qs->dropped_ref); i++) {
        const u32 ref = qs->dropped_ref[i];
        if (!ref || osk_q_ref_base(qs, ref) != base) continue;
        qs->dropped_ref[i] = 0;
        return ref;
    }
    return 0;
}

/* a reference of `base` that `container` holds (a quest item); 0 = none */
u32 osk_q_carried_ref(const OskQuestSys *qs, u32 container, u32 base) {
    for (u32 i = osk_q_kv_next(qs, 0, KV_INCONT); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_INCONT)) {
        u32 a;
        if (!qs->kv[i].kind || qs->kv[i].val != container || !osk_q_kv_slot_a0(&qs->kv[i], KV_INCONT, &a)) continue;
        if (osk_q_ref_base(qs, a) == base) return a;
    }
    return 0;
}

/* A thing whose base has scripts is a reference in the game wherever it is: here the player's gets one once it matters (given by
 * a script, bought, made, or in a save of before: Hircine's Ring gave no power). 0 = its base has none. */
static u32 scripted_ref(OskQuestSys *qs, u32 base) {
    const OskScrBindForm *bf = qs->bind && base && base != 0xFu ? osk_script_bindings_find(qs->bind, base) : NULL;
    const u32 ref = bf && bf->attach_count ? osk_q_place(qs, base, OSK_PLAYER_REF) : 0;
    RefState *r = ref ? osk_q_ref(qs, ref, 1) : NULL;
    if (!r) return 0;
    r->flags |= RS_DISABLED_SET | RS_DISABLED;
    osk_q_bump_enable_ref(qs, ref);
    osk_q_ref_set_container(qs, ref, OSK_PLAYER_REF); /* T-QUEST4: GetInContainer(Player) */
    return ref;
}
u32 osk_q_own_ref(OskQuestSys *qs, u32 actor, u32 base) {
    const u32 ref = osk_q_carried_ref(qs, actor, base);
    return ref || actor != OSK_PLAYER_REF ? ref : scripted_ref(qs, base);
}

/* T-QUEST6: the actor equips / reads an item it carries (the Elder Scroll at the Time-Wound, MQ206 20): OnObjectEquipped
 * on the actor, OnEquipped(actor) and OnRead on the item reference. Without a ref the carried reference of that base is
 * looked up (osk_q_own_ref). Returns the reference that got the events (0: only the actor's). */
u32 osk_quest_item_equipped(OskQuestSys *qs, u32 actor, u32 base, u32 ref) {
    if (!qs || !actor || !base) return 0;
    if (!ref) ref = osk_q_own_ref(qs, actor, base);
    u32 *k = osk_q_kv(qs, KV_EQUIP, actor, base, 1); /* (the game's inventory knows better: OskQuestItemFns.equipped) */
    if (k) *k = 1u;
    osk_quest_object_equipped(qs, actor, base, ref, 0);
    if (!ref) return 0;
    OskScriptValue who = osk_script_obj(actor, 0);
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, ref, 0);
    osk_q_ref_event(qs, ref, osk_script_name(qs->vm, "onequipped"), &who, 1); /* T-QUEST8: the alias scripts too (the Nightingale armour, TG08A) */
    osk_q_ref_event(qs, ref, osk_script_name(qs->vm, "onread"), NULL, 0);
    return ref;
}

int osk_q_is_equipped(OskQuestSys *qs, u32 actor, u32 item) {
    if (!actor || !item) return 0;
    if (osk_quest_equipped_shout(qs, actor) == item) return 1;
    if (osk_q_is_objref(qs, item)) item = osk_q_ref_base(qs, item);
    const u32 *k = osk_q_kv(qs, KV_EQUIP, actor, item, 0);
    if (k && actor != OSK_PLAYER_REF) return *k != 0; /* (scripts have the last word on anybody else) */
    if (qs->itf.equipped) {
        int e = qs->itf.equipped(qs->itf.user, actor, item);
        if (e >= 0) return e;
    }
    return k && *k;
}

s32 osk_q_item_count(OskQuestSys *qs, u32 container, u32 item) {
    /* T-QUEST4: GetItemCount(reference): 1 while that container holds it (Favor018: "do you have my item already?") */
    if (osk_q_is_objref(qs, item) && osk_q_ref_container(qs, item)) return osk_q_ref_container(qs, item) == container;
    if (qs->itf.count) {
        s32 n = qs->itf.count(qs->itf.user, container, item);
        if (n >= 0) return n;
    }
    u32 *k = osk_q_kv(qs, KV_ITEM, container, item, 0);
    return k && (s32)*k > 0 ? (s32)*k : 0;
}
s32 osk_quest_item_count(OskQuestSys *qs, u32 who, u32 item) { return qs && who && item ? osk_q_item_count(qs, who, item) : 0; }

#define ROLL_MAX 32
u32 osk_q_item_base(OskQuestSys *qs, u32 ref, s32 *count) {
    if (count) *count = 1;
    const u32 base = osk_q_ref_base(qs, ref);
    RefState *r = osk_q_ref(qs, ref, 0);
    if (qs->itf.roll && r && (r->flags & RS_DYNAMIC) && base) {
        u32 form[ROLL_MAX];
        s32 n[ROLL_MAX];
        if (qs->itf.roll(qs->itf.user, base, 1, form, n, ROLL_MAX) > 0) {
            r->base = form[0];
            u32 *k = n[0] > 1 ? osk_q_kv(qs, KV_REFCOUNT, ref, 0, 1) : NULL;
            if (k) *k = (u32)n[0];
        }
    }
    const u32 *k = osk_q_kv(qs, KV_REFCOUNT, ref, 0, 0);
    if (count && k && *k) *count = (s32)*k;
    return osk_q_ref_base(qs, ref);
}

void osk_q_item_add(OskQuestSys *qs, u32 container, u32 item, s32 count) {
    if (!container) return; /* AddItem / RemoveItem on None (an empty alias): nothing moves */
    if (osk_q_is_objref(qs, item)) { /* T-QUEST4: a reference moves; its base is what the inventory counts */
        s32 many;
        u32 base = osk_q_item_base(qs, item, &many);
        if (count > 0) {
            osk_q_ref_set_container(qs, item, container);
            RefState *r = osk_q_ref(qs, item, 1);
            if (r) {
                r->flags |= RS_DISABLED_SET | RS_DISABLED; /* out of the world */
                osk_q_ref_said(qs, item);
            }
        } else if (osk_q_ref_container(qs, item) == container) osk_q_ref_set_container(qs, item, 0);
        else return;
        if (!base) return;
        item = base;
        count = count > 0 ? many : -many;
    }
    if (count > 0 && qs->itf.roll) { /* issue #29: a levelled list is what it gives */
        u32 form[ROLL_MAX];
        s32 n[ROLL_MAX];
        const int k = qs->itf.roll(qs->itf.user, item, count, form, n, ROLL_MAX);
        for (int i = 0; i < k; i++) osk_q_item_add(qs, container, form[i], n[i]);
        if (k >= 0) return;
    }
    if (qs->itf.add && qs->itf.add(qs->itf.user, container, item, count) >= 0) return;
    u32 *v = osk_q_kv(qs, KV_ITEM, container, item, 1);
    if (v) *v = (u32)((s32)*v + count);
}

int osk_quest_ref_dead(const OskQuestSys *qs, u32 actor) { return qs && osk_q_ref_dead((OskQuestSys *)qs, actor); }
u32 osk_quest_held_items(const OskQuestSys *qs, u32 ref, u32 *items, s32 *counts, u32 cap) {
    u32 n = 0;
    for (u32 i = osk_q_kv_next(qs, 0, KV_ITEM); ref && i < qs->kv_cap && n < cap; i = osk_q_kv_next(qs, i + 1, KV_ITEM)) {
        u32 b;
        if (!qs->kv[i].kind || !qs->kv[i].val || !osk_q_kv_slot_ab(&qs->kv[i], KV_ITEM, ref, &b) || !b) continue;
        items[n] = b, counts[n++] = (s32)qs->kv[i].val;
    }
    return n;
}

void osk_quest_item_owner(OskQuestSys *qs, u32 owner) {
    if (qs) qs->item_owner = owner && osk_q_form_type(qs, owner) != OSK_FOURCC('A', 'C', 'H', 'R') ? osk_q_unique_ref(qs, owner) : owner;
}
u32 osk_quest_item_acquired(OskQuestSys *qs, u32 item, s32 count, u32 owner, u32 container, s32 acquire_type) {
    if (!qs) return 0;
    OskStoryEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = OSK_FOURCC('A', 'I', 'P', 'L');
    ev.ref1 = owner;
    ev.ref2 = container;
    ev.loc1 = osk_quest_player_location(qs);
    ev.keyword = item;
    ev.value1 = acquire_type;
    ev.value2 = count;
    return osk_quest_story_event(qs, &ev);
}

/* Does the inventory event filter set of a script object let `item` through? No filter (left): every item. Else the item
 * itself, or a FLST filter containing it (filters are few: the lists are tried only when the direct test fails). */
static void inv_filter_rebuild_flst(OskQuestSys *qs) {
    qs->invfilt_flst_n = 0;
    qs->invfilt_flst_full = 0;
    qs->invfilt_flst_dirty = 0;
    if (!qs->t.flst) return;
    for (u32 i = osk_q_kv_next(qs, 0, KV_INVFILT); i < qs->kv_cap; i = osk_q_kv_next(qs, i + 1, KV_INVFILT)) {
        if (qs->kv[i].kind != KV_INVFILT || !qs->kv[i].val) continue;
        const u32 al = qs->kv[i].val - 1u;
        const u32 f = qs->kv[i].b ^ (al * 0x9E3779B1u);
        if (!f || !osk_rec_find(qs->t.flst, f)) continue;
        u32 j = 0;
        while (j < qs->invfilt_flst_n && qs->invfilt_flst[j] != f) j++;
        if (j == qs->invfilt_flst_n) {
            if (qs->invfilt_flst_n < OSK_ARRAY_COUNT(qs->invfilt_flst)) qs->invfilt_flst[qs->invfilt_flst_n++] = f;
            else { qs->invfilt_flst_full = 1; break; }
        }
    }
}

static int inv_filter_pass(OskQuestSys *qs, OskScriptValue obj, u32 item) {
    const u32 *has = osk_q_kv(qs, KV_INVFILT, obj.v.u, osk_q_invfilt_key(obj.aux, 0), 0);
    if ((!has || !*has) && obj.aux) { /* a save made before every alias had filters of its own: its quest's */
        obj.aux = 0;
        has = osk_q_kv(qs, KV_INVFILT, obj.v.u, 0, 0);
    }
    if (!has || !*has) return 1;
    const u32 *k = osk_q_kv(qs, KV_INVFILT, obj.v.u, osk_q_invfilt_key(obj.aux, item), 0);
    if (k && *k == obj.aux + 1u) return 1;
    if (!qs->t.flst) return 1;
    if (qs->invfilt_flst_dirty) inv_filter_rebuild_flst(qs);
    if (!qs->invfilt_flst_full) {
        for (u32 i = 0; i < qs->invfilt_flst_n; i++) {
            const u32 fk = qs->invfilt_flst[i];
            k = osk_q_kv(qs, KV_INVFILT, obj.v.u, osk_q_invfilt_key(obj.aux, fk), 0);
            if (k && *k == obj.aux + 1u && osk_q_form_in_list(qs, fk, item)) return 1;
        }
        return 0;
    }
    const OskRecTableHeader *h = (const OskRecTableHeader *)qs->t.flst;
    const u32 *keys = (const u32 *)((const u8 *)qs->t.flst + h->keys_offset);
    for (u32 i = 0; i < h->count; i++) {
        k = osk_q_kv(qs, KV_INVFILT, obj.v.u, osk_q_invfilt_key(obj.aux, keys[i]), 0);
        if (k && *k == obj.aux + 1u && osk_q_form_in_list(qs, keys[i], item)) return 1;
    }
    return 0;
}

/* OnItemAdded / OnItemRemoved(akBaseItem, aiItemCount, akItemReference, akSourceContainer / akDestContainer) to the scripts
 * of who got or lost it, of the aliases that hold them and of the magic effects on them, each past its own filters */
static void item_event(OskQuestSys *qs, u32 who, const char *event, u32 base, s32 count, u32 ref, u32 other) {
    const u32 name = osk_script_name(qs->vm, event);
    if (name == OSK_SCR_NONE || !who) return;
    OskScriptValue a[4];
    memset(a, 0, sizeof a);
    a[0] = osk_script_obj(base, 0);
    a[1] = osk_script_int(count);
    a[2] = osk_script_obj(ref, 0);
    a[3] = osk_script_obj(other, 0);
    if (who != OSK_PLAYER_REF) osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, who, 0);
    OskScriptValue to = osk_script_obj(who, 0);
    if (inv_filter_pass(qs, to, base)) osk_script_send_event(qs->vm, to, name, a, 4);
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *al = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++) {
            if (al[i].kind != OSK_QALIAS_REF || qs->alias_fill[q->aliases.first + i] != who) continue;
            to = osk_script_obj(qs->qkeys[qi], (u16)(al[i].id + 1));
            if (inv_filter_pass(qs, to, base)) osk_script_send_event(qs->vm, to, name, a, 4);
        }
    }
    for (u32 i = 0; qs->nfx_scripted && i < OSK_Q_FX_RECENT; i++) {
        if (!qs->fx_recent[i].scripted || qs->fx_recent[i].target != who) continue;
        to = osk_q_fx_object(qs, i);
        if (inv_filter_pass(qs, to, base)) osk_script_send_event(qs->vm, to, name, a, 4);
    }
}
/* The last one of something a script had dressed him in has left him: it is off (the armour taken from a mannequin stayed on it,
 * and its script, which had not heard of that, gave it another each time the player came home). */
static void worn_gone(OskQuestSys *qs, u32 who, u32 base, u32 ref) {
    const u32 *k = who && who != OSK_PLAYER_REF && base ? osk_q_kv(qs, KV_EQUIP, who, base, 0) : NULL;
    if (!k || !*k || osk_q_item_count(qs, who, base) > 0) return;
    osk_q_kv_remove(qs, KV_EQUIP, who, base);
    osk_quest_object_unequipped(qs, who, base, ref);
    if (qs->cb.action) qs->cb.action(qs->cb.user, OSK_QDO_BODY, who, 0, 0, NULL, 0, NULL);
}
/* T-QUEST8: an item went from one container to another (0 = none): the events of the move. `ref`: the item's reference
 * (0: a plain item). Its OnContainerChanged, OnItemRemoved on the one, OnItemAdded on the other. */
static void item_moved_events(OskQuestSys *qs, u32 ref, u32 base, s32 count, u32 from, u32 to) {
    OskScriptValue a[4];
    memset(a, 0, sizeof a);
    if (ref) {
        a[0] = osk_script_obj(to, 0);
        a[1] = osk_script_obj(from, 0);
        osk_q_ref_event(qs, ref, osk_script_name(qs->vm, "oncontainerchanged"), a, 2);
    }
    item_event(qs, from, "onitemremoved", base, count, ref, to);
    item_event(qs, to, "onitemadded", base, count, ref, from);
}
void osk_q_item_move(OskQuestSys *qs, u32 item, s32 count, u32 from, u32 to) {
    u32 ref = osk_q_is_objref(qs, item) ? item : 0;
    if (!ref && !from && to && item) { /* AddItem: a form list gives each of its items, a levelled list what it rolls */
        u32 form[ROLL_MAX];
        s32 many[ROLL_MAX];
        const int list = osk_q_is_flst(qs, item);
        for (u32 i = 0, f; list && (f = osk_q_flst_at(qs, item, (s32)i)) != 0; i++) if (f != item) osk_q_item_move(qs, f, count, 0, to);
        if (list) return;
        const int k = qs->itf.roll ? qs->itf.roll(qs->itf.user, item, count, form, many, ROLL_MAX) : -1;
        for (int i = 0; i < k; i++) osk_q_item_move(qs, form[i], many[i], 0, to);
        if (k >= 0) return;
    }
    const u32 base = ref ? osk_q_item_base(qs, ref, &count) : item;
    if (ref && !from) from = osk_q_ref_container(qs, ref);
    if (ref && from == to && to) return; /* it is there already */
    if (!ref && from && to && base) { /* the reference of it in there goes along (a quest's item) */
        ref = osk_q_carried_ref(qs, from, base);
        if (ref) osk_q_ref_set_container(qs, ref, to);
    }
    if (from && from != to) osk_q_item_add(qs, from, base, -count);
    if (from && from != to) worn_gone(qs, from, base, ref);
    if (to) osk_q_item_add(qs, to, ref == item && ref ? ref : base, count);
    if (!ref && to == OSK_PLAYER_REF && from != to && count > 0 && !osk_q_carried_ref(qs, to, base)) ref = scripted_ref(qs, base); /* (hears that it has a new owner) */
    if (base) item_moved_events(qs, ref, base, count, from, to);
    /* 'REMP'. V1, the kind of removal, stays 0: the calls that end here do not say */
    if (base && count > 0 && from == OSK_PLAYER_REF && to != OSK_PLAYER_REF) osk_quest_story_item_removed(qs, OSK_PLAYER_REF, ref, 0, base, 0);
}
void osk_quest_item_given(OskQuestSys *qs, u32 base, s32 count, u32 container) {
    if (qs && base && container && count > 0) osk_q_item_move(qs, base, count, OSK_PLAYER_REF, container);
}
void osk_quest_item_stored(OskQuestSys *qs, u32 base, s32 count, u32 container) {
    if (!qs || !base || !container || count <= 0) return;
    const u32 ref = osk_q_carried_ref(qs, OSK_PLAYER_REF, base);
    if (ref) osk_q_ref_set_container(qs, ref, container);
    item_moved_events(qs, ref, base, count, OSK_PLAYER_REF, container);
}
u32 osk_quest_item_dropped_ref(const OskQuestSys *qs, u32 base) {
    for (u32 i = 0; qs && base && i < OSK_ARRAY_COUNT(qs->dropped_ref); i++)
        if (qs->dropped_ref[i] && osk_q_ref_base(qs, qs->dropped_ref[i]) == base) return qs->dropped_ref[i];
    return 0;
}
u32 osk_quest_item_taken(OskQuestSys *qs, u32 ref, u32 base, s32 count, u32 container, s32 acquire_type) {
    if (!qs || !base) return 0;
    if (!ref && !container) ref = dropped_ref(qs, base);
    /* T-QUEST8: taken out of a container by its base form (the loot screen knows no references). A quest's own item in
     * there (an alias created in it, an item a script put there) is that reference. Any other item whose base has scripts
     * gets a reference now, as the game gives scripted items one: OnContainerChanged runs (the Glenmoril witches' heads). */
    if (!ref && container) ref = osk_q_carried_ref(qs, container, base);
    if (!ref) ref = scripted_ref(qs, base);
    OskScriptVM *vm = qs->vm;
    OskScriptValue a[4];
    memset(a, 0, sizeof a);
    if (ref) {
        if (!container) osk_q_thing_taken(qs, ref);
        RefState *r = osk_q_ref(qs, ref, 1);
        if (r) {
            r->flags |= RS_DISABLED_SET | RS_DISABLED;
            osk_q_ref_said(qs, ref);
        }
        osk_q_ref_set_container(qs, ref, OSK_PLAYER_REF); /* T-QUEST4: GetInContainer(Player) */
        a[0] = osk_script_obj(OSK_PLAYER_REF, 0); /* OnContainerChanged(akNewContainer, akOldContainer) */
        a[1] = osk_script_obj(container, 0);
        osk_q_ref_event(qs, ref, osk_script_name(vm, "oncontainerchanged"), a, 2);
    }
    { /* what a script had put in there is out: it does not lie there again once the cell was reset */
        u32 *k = container ? osk_q_kv(qs, KV_ITEM, container, base, 0) : NULL;
        if (k && (s32)*k > 0) *k = (s32)*k > count ? *k - (u32)count : 0u;
    }
    worn_gone(qs, container, base, ref);
    item_event(qs, container, "onitemremoved", base, count, ref, OSK_PLAYER_REF);
    item_event(qs, OSK_PLAYER_REF, "onitemadded", base, count, ref, container);
    qs->q3.items_taken++;
    const u32 owner = qs->item_owner;
    qs->item_owner = 0;
    return osk_quest_item_acquired(qs, base, count, owner, container, acquire_type);
}
void osk_quest_item_left(OskQuestSys *qs, u32 base, s32 count, u32 container) {
    if (!qs || !base || count <= 0) return;
    const u32 ref = osk_q_carried_ref(qs, OSK_PLAYER_REF, base);
    if (ref) osk_q_ref_set_container(qs, ref, container);
    if (ref && !container) qs->dropped_ref[qs->ndropped_ref++ % OSK_ARRAY_COUNT(qs->dropped_ref)] = ref;
    item_moved_events(qs, ref, base, count, OSK_PLAYER_REF, container);
    if (!container) osk_quest_story_item_removed(qs, OSK_PLAYER_REF, ref, 0, base, 4);
}
int osk_quest_item_is_quest_object(OskQuestSys *qs, u32 container, u32 base) {
    for (u32 qi = 0; qs && container && base && qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *al = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; al && i < q->aliases.count; i++) {
            const u32 ref = al[i].kind == OSK_QALIAS_REF && al[i].flags & OSK_QALIAS_F_QUEST_OBJECT ? qs->alias_fill[q->aliases.first + i] : 0;
            if (ref && osk_q_ref_container(qs, ref) == container && osk_q_ref_base(qs, ref) == base) return 1;
        }
    }
    return 0;
}

void osk_quest_q3_stats(const OskQuestSys *qs, OskQuestQ3Stats *out) { *out = qs->q3; }

const OskRecNpc *osk_q_traits_npc(const OskQuestSys *qs, u32 ref) {
    if (!qs->t.npc || !ref) return NULL;
    if (qs->people && ref != OSK_PLAYER_REF) return osk_q_actor_npc_part(qs, ref, OSK_TPL_TRAITS);
    if (qs->wf.actor_traits_npc && ref != OSK_PLAYER_REF) {
        u32 n = qs->wf.actor_traits_npc(qs->wf.user, ref);
        const OskRecNpc *row = n ? (const OskRecNpc *)osk_rec_find(qs->t.npc, n) : NULL;
        if (row) return row;
    }
    u32 base = osk_q_ref_base(qs, ref);
    const OskRecNpc *n = base ? (const OskRecNpc *)osk_rec_find(qs->t.npc, base) : NULL;
    for (int d = 0; n && d < 8; d++) { /* TPLT "use traits" (0x1) */
        if (!n->template_form || !(n->template_flags & 0x1)) break;
        const OskRecNpc *t = (const OskRecNpc *)osk_rec_find(qs->t.npc, n->template_form);
        if (!t) break;
        n = t;
    }
    return n;
}

/* ---------------------------------------------------------------- deaths */
void osk_q_actor_died(OskQuestSys *qs, u32 victim, u32 killer) {
    if (osk_q_ref_dead(qs, victim)) return;
    RefState *r = osk_q_ref(qs, victim, 1);
    if (!r) return;
    r->flags = (r->flags | RS_DEAD) & ~(u32)RS_ALIVE_SET;
    osk_q_x_set(qs, victim, OSK_QX_DEATH_MINUTE, (u32)(qs->game_days * 1440.0) + 1u); /* GetTimeDead */
    u32 base = osk_q_ref_base(qs, victim);
    if (base) {
        u32 *k = osk_q_kv(qs, KV_ITEM, 0xDEADu, base, 1); /* GetDeadCount (ActorBase) */
        if (k) (*k)++;
    }
    osk_q_combat_over(qs, victim);
    osk_q_boss_state(qs, victim);
    if (qs->n_ondeath == OSK_SCR_NONE && qs->n_ondying == OSK_SCR_NONE) return;
    OskScriptValue who = osk_script_obj(killer, 0);
    osk_quest_vm_attach_on_demand(&(OskQuestVmUser){qs}, qs->vm, victim, 0);
    /* T-QUEST8: OnDying (the fight is over) before OnDeath, both at once here */
    if (qs->n_ondying != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(victim, 0), qs->n_ondying, &who, 1);
    if (qs->n_ondeath != OSK_SCR_NONE) osk_script_send_event(qs->vm, osk_script_obj(victim, 0), qs->n_ondeath, &who, 1);
    /* ReferenceAlias scripts receive the events of the reference they hold */
    for (u32 qi = 0; qi < qs->nquest; qi++) {
        if (!(qs->qstate[qi].flags & QS_RUNNING)) continue;
        const OskRecQust *q = &qs->qrows[qi];
        const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
        for (u32 i = 0; i < q->aliases.count; i++)
            if (a[i].kind == OSK_QALIAS_REF && qs->alias_fill[q->aliases.first + i] == victim) {
                if (qs->qstate[qi].flags & QS_STARTING) osk_q_start_complete(qs, (int)qi); /* T-QSPIKE: scripts attach */
                const OskScriptValue as = osk_script_obj(qs->qkeys[qi], (u16)(a[i].id + 1));
                if (qs->n_ondying != OSK_SCR_NONE) osk_script_send_event(qs->vm, as, qs->n_ondying, &who, 1);
                if (qs->n_ondeath != OSK_SCR_NONE) osk_script_send_event(qs->vm, as, qs->n_ondeath, &who, 1);
            }
    }
    osk_q_effect_event(qs, victim, qs->n_ondying, &who, 1); /* what is on it (the ash pile comes of OnDying) */
    osk_q_effect_event(qs, victim, qs->n_ondeath, &who, 1);
}

/* who killed whom, lately (the ragdoll takes the blow from the killer's side) */
static struct { u32 victim, killer, source; } s_kills[16];
static u32 s_kill_n;
void osk_q_kills_forget(void) { memset(s_kills, 0, sizeof s_kills), s_kill_n = 0; } /* (a save is loaded: whoever died since lives) */
u32 osk_quest_ref_killer(u32 victim) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_kills); i++)
        if (s_kills[i].victim == victim) return s_kills[i].killer;
    return 0;
}

u32 osk_q_kill_source(u32 victim) {
    for (u32 i = 0; i < OSK_ARRAY_COUNT(s_kills); i++)
        if (s_kills[i].victim == victim) return s_kills[i].source;
    return 0;
}

u32 osk_quest_actor_killed(OskQuestSys *qs, u32 victim, u32 killer) {
    if (!victim) return 0;
    if (osk_q_ref_dead(qs, victim)) return 0;
    if (!killer && osk_quest_actor_state(qs, victim) & OSK_QAS_DEFERRED_KILL) { /* whose blow it was, for EndDeferredKill */
        const QLive *hit = osk_q_live(qs, victim, OSK_QLIVE_HIT);
        killer = hit && !osk_quest_ref_killer(victim) ? hit->a : 0u;
    }
    if (killer) {
        s_kills[s_kill_n % OSK_ARRAY_COUNT(s_kills)].victim = victim;
        s_kills[s_kill_n % OSK_ARRAY_COUNT(s_kills)].killer = killer;
        const QLive *hit = osk_q_live(qs, victim, OSK_QLIVE_HIT);
        s_kills[s_kill_n % OSK_ARRAY_COUNT(s_kills)].source = hit && hit->a == killer ? hit->src : 0;
        s_kill_n++;
    }
    if (osk_quest_actor_state(qs, victim) & OSK_QAS_DEFERRED_KILL) { /* Actor.StartDeferredKill: it dies at EndDeferredKill */
        osk_quest_set_actor_state(qs, victim, OSK_QAS_DEFERRED_DEAD, 1);
        return 0;
    }
    osk_q_actor_died(qs, victim, killer);
    QLive *body = victim != OSK_PLAYER_REF ? osk_q_live_set(qs, victim, OSK_QLIVE_BODY, OSK_Q_LIVE_STAYS) : NULL; /* until somebody finds it ('DEAD') */
    if (body) body->a = killer;
    qs->q3.kills++;
    const OskRecRefLoc *l = osk_q_refl(qs, victim);
    u32 loc = l && l->location ? l->location : qs->player_location;
    /* 'KILL' event data (CK "Kill Actor"): R1 victim, R2 killer, L1 location; V1 crime status (1: the killing was a
     * crime: the victim was no enemy of the killer and not fighting them), V2 the victim's relationship rank to the
     * killer */
    OskStoryEvent ev = {OSK_FOURCC('K', 'I', 'L', 'L'), victim, killer, loc, 0, 0, 0, 0};
    if (killer) {
        const u32 *rel = osk_q_kv(qs, KV_REL, victim, killer, 0);
        ev.value2 = rel ? (s32)*rel - 1000 : 0;
        const u32 *tgt = osk_q_kv(qs, KV_COMBAT, victim, 0, 0);
        const int fighting = tgt && *tgt == killer;
        const int enemy = (killer == OSK_PLAYER_REF && osk_quest_actor_hostile(qs, victim)) || ev.value2 <= -3;
        ev.value1 = !fighting && !enemy && killer == OSK_PLAYER_REF;
        if (ev.value1) osk_q_crime_note(qs, osk_q_crime_faction(qs, victim), 0, 1, OSK_QC_MURDER);
    }
    qs->q3.kill_events++;
    u32 n = osk_quest_story_event(qs, &ev);
    qs->q3.kill_quests_started += n;
    OSK_LOGI("quest: %08x killed by %08x (location %08x): KILL event started %u quests", (unsigned)victim, (unsigned)killer,
             (unsigned)loc, (unsigned)n);
    return n;
}

/* ---------------------------------------------------------------- clock */
static const u8 k_month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

static f32 rec_glob(const OskQuestSys *qs, int k, f32 def) {
    if (qs->clock_glob[k] < 0) return def;
    const OskRecGlob *g = (const OskRecGlob *)((const u8 *)qs->t.glob + hdr(qs->t.glob)->rows_offset);
    return g[qs->clock_glob[k]].value;
}
static f32 cur_glob(const OskQuestSys *qs, int k) { return qs->clock_glob[k] >= 0 ? qs->glob_val[qs->clock_glob[k]] : 0.f; }
static void put_glob(OskQuestSys *qs, int k, f32 v) {
    if (qs->clock_glob[k] < 0) return;
    qs->glob_val[qs->clock_glob[k]] = v;
    qs->clock_written[k] = v;
}

double osk_quest_game_days(const OskQuestSys *qs) { return qs->game_days; }

int osk_quest_sys_sync_clock(OskQuestSys *qs, double *game_days) {
    int first = !qs->clock_external, script = 0;
    qs->clock_external = 1;
    qs->q3.clock_syncs++;
    if (!first) {
        /* scripts wrote the clock (GameHour.SetValue / GameDaysPassed.SetValue): the game follows them */
        f32 dp = cur_glob(qs, QCLK_DAYS_PASSED), hr = cur_glob(qs, QCLK_HOUR);
        int dp_w = qs->clock_glob[QCLK_DAYS_PASSED] >= 0 && dp != qs->clock_written[QCLK_DAYS_PASSED];
        int hr_w = qs->clock_glob[QCLK_HOUR] >= 0 && hr != qs->clock_written[QCLK_HOUR];
        if (dp_w || hr_w) {
            double d = dp_w ? (double)dp : *game_days;
            if (hr_w && hr >= 0.f && hr < 24.f) d = floor(d) + (double)hr / 24.0;
            if (d < 0) d = 0;
            qs->q3.clock_script_writes++;
            OSK_LOGI("quest: scripts set the clock (GameHour %.2f, GameDaysPassed %.3f) -> days %.4f", (double)hr, (double)dp, d);
            *game_days = d;
            script = 1;
            /* write the full calendar for the new time below (counts as ours, not a new script write) */
        }
    }
    double d = *game_days < 0 ? 0 : *game_days;
    qs->game_days = d;
    double whole = floor(d);
    put_glob(qs, QCLK_HOUR, (f32)((d - whole) * 24.0));
    put_glob(qs, QCLK_DAYS_PASSED, (f32)d);
    /* calendar: GLOB record date (17 Last Seed 4E 201 in Skyrim.esm) = day 0 of the clock */
    s32 day = (s32)rec_glob(qs, QCLK_DAY, 17.f), month = (s32)rec_glob(qs, QCLK_MONTH, 7.f), year = (s32)rec_glob(qs, QCLK_YEAR, 201.f);
    if (month < 0 || month > 11) month = 0;
    if (day < 1) day = 1;
    u32 left = whole > 4.0e6 ? 4000000u : (u32)whole;
    while (left) {
        u32 room = (u32)(k_month_days[month] - day); /* days until the last day of this month */
        if (left <= room) { day += (s32)left; break; }
        left -= room + 1;
        day = 1;
        if (++month == 12) { month = 0; year++; }
    }
    put_glob(qs, QCLK_DAY, (f32)day);
    put_glob(qs, QCLK_MONTH, (f32)month);
    put_glob(qs, QCLK_YEAR, (f32)year);
    return script;
}

/* ---------------------------------------------------------------- objectives */
static const OskRecQust *qrow(const OskQuestSys *qs, u32 quest) {
    int i = osk_q_index(qs, quest);
    return i < 0 ? NULL : &qs->qrows[i];
}
static const OskRecQuestObjective *objective(const OskQuestSys *qs, const OskRecQust *q, u32 index) {
    const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
    for (u32 i = 0; i < q->objectives.count; i++) if (o[i].index == index) return &o[i];
    return NULL;
}

int osk_quest_objective_text(const OskQuestSys *qs, u32 quest, u32 index, char *buf, u32 cap) {
    if (!cap) return 0;
    buf[0] = 0;
    const OskRecQust *q = qrow(qs, quest);
    const OskRecQuestObjective *o = q ? objective(qs, q, index) : NULL;
    if (!o) return 0;
    osk_q_subst_aliases(qs, quest, osk_q_str(qs, o->text), buf, cap);
    return 1;
}
int osk_quest_objective_line(const OskQuestSys *qs, u32 quest, u32 index, char *buf, u32 cap) { /* TESV.exe 0x862790, 0x8a543d */
    const OskRecQust *q = qrow(qs, quest);
    const OskRecQuestObjective *o = q ? objective(qs, q, index) : NULL;
    if (!cap || !o || !(o->flags & 1u)) return osk_quest_objective_text(qs, quest, index, buf, cap);
    f32 f = 0.f;
    s32 i = 0;
    const char *word = NULL;
    if (qs->cb.game_setting) qs->cb.game_setting(qs->cb.user, "sOr", &f, &i, &word);
    const int n = snprintf(buf, cap, "%s ", word && word[0] ? word : "OR");
    return n < 0 || (u32)n >= cap ? 1 : osk_quest_objective_text(qs, quest, index, buf + n, cap - (u32)n);
}

/* Marker of a location (walking up the parents): its world location marker ref, placed in an exterior. */
static int location_marker(const OskQuestSys *qs, u32 loc, f32 pos[3], u32 *world) {
    for (int d = 0; loc && qs->t.lctn && d < 12; d++) {
        const OskRecLctn *l = (const OskRecLctn *)osk_rec_find(qs->t.lctn, loc);
        if (!l) return 0;
        const OskRecRefLoc *m = l->marker ? osk_q_refl(qs, l->marker) : NULL;
        if (m && m->world && !m->cell) {
            memcpy(pos, m->pos, 12);
            *world = m->world;
            return 1;
        }
        loc = l->parent;
    }
    return 0;
}

static int in_player_space(const OskQuestSys *qs, u32 world, u32 cell) {
    if (qs->player_cell) return cell == qs->player_cell;
    return !cell && world && world == qs->player_world;
}

/* Location of a ref for markers: moved refs keep the REFL location when they stay in the same cell. */
static u32 ref_location(const OskQuestSys *qs, u32 ref) {
    const OskRecRefLoc *l = osk_q_refl(qs, ref);
    return l ? l->location : 0;
}

static int resolve_target(OskQuestSys *qs, const OskRecQust *q, s32 alias_id, int ignore_locks, OskQuestTarget *t) {
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    const OskRecQuestAlias *al = NULL;
    u32 fill = 0;
    for (u32 i = 0; i < q->aliases.count; i++)
        if ((s32)a[i].id == alias_id) { al = &a[i]; fill = qs->alias_fill[q->aliases.first + i]; break; }
    if (!al || !fill) return 0;
    t->alias_ref = fill;
    t->approx = 0;
    if (al->kind == OSK_QALIAS_LOC) {
        if (!location_marker(qs, fill, t->pos, &t->world)) return 0;
        t->cell = 0;
        t->approx = 1;
    } else {
        if (fill == OSK_PLAYER_REF) return 0;
        u32 cont = osk_q_ref_container(qs, fill); /* T-QUEST4: an item in a container: the marker is on the container */
        if (cont == OSK_PLAYER_REF) return 0;     /* the player has it */
        /* a disabled target keeps its marker, as in Skyrim (MQ105Ustengrav's "Retrieve the Horn" points at the
         * horn activator, which stays disabled for good: without it the quest had no marker at all) */
        if (cont) { t->container = cont; fill = cont; }
        const RefState *r = osk_q_ref(qs, fill, 0);
        if (r && (r->flags & (RS_DEAD | RS_DELETED)) && !(al->flags & OSK_QALIAS_F_ALLOW_DISABLED)) {
            /* Skyrim still points at bodies; keep dead actors (loot quests), drop deleted refs */
            if (r->flags & RS_DELETED) return 0;
        }
        int live = qs->wf.ref_position && qs->wf.ref_position(qs->wf.user, fill, t->pos, &t->world, &t->cell);
        if (!live && !osk_q_ref_loc(qs, fill, t->pos, NULL, &t->world, &t->cell)) return 0;
        /* the target, else the door on the way to it (Skyrim's markers do), else its location's world marker */
        f32 p[3];
        u32 w = 0;
        if (t->cell) t->world = 0;
        if (!osk_q_route(qs, ignore_locks, t) && location_marker(qs, ref_location(qs, fill), p, &w)) {
            memcpy(t->pos, p, 12);
            t->world = w;
            t->cell = 0;
            t->approx = 1;
            t->nway = 0;
        }
    }
    if (!t->nway && !t->cell) {
        t->nway = 1;
        t->way[0].world = t->world;
        memcpy(t->way[0].pos, t->pos, 12);
    }
    t->in_player_space = (u8)in_player_space(qs, t->world, t->cell);
    return 1;
}

static u32 objective_targets(OskQuestSys *qs, u32 quest, u32 index, int hidden, OskQuestTarget *out, u32 cap) {
    const OskRecQust *q = qrow(qs, quest);
    const OskRecQuestObjective *o = q ? objective(qs, q, index) : NULL;
    if (!o || !cap) return 0;
    const OskRecQuestTarget *tg = (const OskRecQuestTarget *)osk_q_list(qs->t.qust, q->targets, 2);
    const OskRecQcnd *qc = osk_q2_qcnd(qs, quest);
    const OskRecQuestTargetCond *tc = qc ? (const OskRecQuestTargetCond *)osk_rec_list(qs->t.qcnd, qc->targets, 4) : NULL;
    u32 n = 0;
    for (u32 k = 0; k < o->target_count && n < cap; k++) {
        u32 ti = o->target_first + k;
        if (ti >= q->targets.count) break;
        /* QSTA target conditions (CTDA after QSTA), run on the target ref */
        int pass = 1;
        for (u32 c = 0; !hidden && tc && c < qc->targets.count; c++)
            if (tc[c].objective == index && tc[c].target == k) {
                u32 subj = osk_quest_alias_ref(qs, quest, (u32)tg[ti].alias);
                OskCondCtx ctx = {quest, subj, OSK_PLAYER_REF, NULL, 0, 0, 0, NULL};
                pass = osk_quest_cond_eval(qs, tc[c].cond, &ctx);
                break;
            }
        if (!pass) continue;
        OskQuestTarget *t = &out[n];
        memset(t, 0, sizeof *t);
        t->quest = quest;
        t->objective = index;
        if (resolve_target(qs, q, tg[ti].alias, (int)(tg[ti].flags & 1u), t)) n++;
    }
    return n;
}

u32 osk_quest_objective_targets(OskQuestSys *qs, u32 quest, u32 index, OskQuestTarget *out, u32 cap) {
    return objective_targets(qs, quest, index, 0, out, cap);
}
u32 osk_quest_objective_targets_hidden(OskQuestSys *qs, u32 quest, u32 index, OskQuestTarget *out, u32 cap) {
    return objective_targets(qs, quest, index, 1, out, cap);
}

u32 osk_quest_alias_targets(OskQuestSys *qs, u32 quest, int (*want)(void *user, u32 ref), void *user, OskQuestTarget *out, u32 cap) {
    const OskRecQust *q = qrow(qs, quest);
    if (!q || !out || !cap) return 0;
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_q_list(qs->t.qust, q->aliases, 16);
    u32 n = 0;
    osk_q_route_budget(1);
    for (u32 i = 0; i < q->aliases.count && n < cap; i++) {
        const u32 fill = qs->alias_fill[q->aliases.first + i];
        if (a[i].kind == OSK_QALIAS_LOC || !fill || fill == OSK_PLAYER_REF || (want && !want(user, fill))) continue;
        OskQuestTarget *t = &out[n];
        memset(t, 0, sizeof *t);
        t->quest = quest;
        if (resolve_target(qs, q, (s32)a[i].id, 0, t) && t->alias_ref == fill) n++;
    }
    osk_q_route_budget(~0u);
    return n;
}

u32 osk_quest_ref_container(OskQuestSys *qs, u32 ref) { return osk_q_ref_container(qs, ref); }
int osk_quest_ref_target(OskQuestSys *qs, u32 ref, OskQuestTarget *t) {
    memset(t, 0, sizeof *t);
    t->alias_ref = ref;
    if (!ref || ref == OSK_PLAYER_REF) return 0;
    const u32 cont = osk_q_ref_container(qs, ref), at = cont ? cont : ref;
    if (cont == OSK_PLAYER_REF) return 0;
    t->container = cont;
    const int live = qs->wf.ref_position && qs->wf.ref_position(qs->wf.user, at, t->pos, &t->world, &t->cell);
    if (!live && !osk_q_ref_loc(qs, at, t->pos, NULL, &t->world, &t->cell)) return 0;
    if (t->cell) t->world = 0;
    osk_q_route(qs, 1, t);
    t->in_player_space = (u8)in_player_space(qs, t->world, t->cell);
    return 1;
}

u32 osk_quest_active_targets(OskQuestSys *qs, OskQuestTarget *out, u32 cap) {
    u32 hud_quest = 0;
    char tmp[8];
    osk_quest_active_objective(qs, tmp, sizeof tmp, &hud_quest);
    u32 n = 0;
    int marked = 0; /* quests the player marked active in the journal; none = all of them */
    osk_q_open_objectives(qs);
    if (!qs->nopen) return 0;
    osk_q_route_budget(1);
    /* (a completed quest that still runs is no longer tracked: it used to hide every other quest's markers) */
    for (u32 qi = 0; qi < qs->nquest && !marked; qi++)
        marked = (qs->qstate[qi].flags & (QS_RUNNING | QS_ACTIVE | QS_COMPLETED | QS_FAILED)) == (QS_RUNNING | QS_ACTIVE);
    for (int pass = 0; pass < 2 && n < cap; pass++) {
        for (u32 e = 0; e < qs->nopen && n < cap; e++) {
            u32 qi = qs->open[e].qi, quest = qs->qkeys[qi];
            if (marked && !(qs->qstate[qi].flags & QS_ACTIVE)) continue;
            if ((pass == 0) != (quest == hud_quest)) continue;
            const OskRecQust *q = &qs->qrows[qi];
            if (!q->targets.count) continue;
            const OskRecQuestObjective *o = (const OskRecQuestObjective *)osk_q_list(qs->t.qust, q->objectives, 8);
            u32 got = osk_quest_objective_targets(qs, quest, o[qs->open[e].obj].index, out + n, cap - n);
            for (u32 k = 0; k < got; k++) out[n + k].active = (u8)(quest == hud_quest);
            n += got;
        }
    }
    osk_q_route_budget(~0u);
    return n;
}
