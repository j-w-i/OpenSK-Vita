/* See people.h. */
#include "app/people.h"
#include "app/combat_style.h"

#include <osk/records_ext.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actor/actor.h"
#include "app/app.h"
#include "core/log.h"
#include "game/rec_lookup.h"
#include "inventory/inventory.h"
#include "quest/quest.h"
#include "ui/ui.h"

static struct { int on; OskRecLookup npc, csty, clas; } P;

static int npc_row(u32 f, OskRecNpc *n) { return f && osk_rec_lookup_row(&P.npc, f, n, sizeof *n); }

/* A bow first: the combat style says so; where it does not care, an archer's class does. */
static int likes_bows(u32 ai, const OskRecNpc *stats) {
    f32 melee = 1.f, ranged = 1.f;
    OskRecNpc a;
    OskRecCsty s;
    OskRecClas c;
    if (npc_row(ai, &a) && a.combat_style && osk_rec_lookup_row(&P.csty, a.combat_style, &s, sizeof s)) melee = s.equip_melee, ranged = s.equip_ranged;
    if (melee != ranged) return ranged > melee;
    return osk_rec_lookup_row(&P.clas, stats->klass, &c, sizeof c) && c.skill_weights[2] >= c.skill_weights[0] && c.skill_weights[2] > c.skill_weights[1];
}

/* Who somebody is, and whether the lists leave anything open about it. */
static int who(u32 ref, u32 npc, int met, OskQuestPerson *p) {
    OskQuestSys *qs = osk_quest_app_sys();
    return P.on && qs && osk_quest_person(qs, ref, npc, met, p) && (p->entry || osk_items_levelled_gear(p->inventory));
}

/* Whom a race that scripts gave him looks like (Actor.SetRace): Farkas in Dustman's Cairn, Aela and Skjor in the Underforge, Sinding.
 * They are werewolves only. */
#define BEAST_RACE 0x000CDD84u /* WerewolfBeastRace */
#define BEAST_NPC 0x00023ABCu  /* EncWerewolf01: nothing on it but the race's own skin */
/* What the lists give somebody (p; b: whose body, may be NULL), with a bow in hand if it has one or not. */
#define GIVEN 48
/* What was handed to somebody: what lies marked among its things, and what scripts put there before anybody looked. */
static u32 given(u32 ref, u32 *form) {
    u32 item[32], n = osk_loot_given(ref, form, GIVEN);
    s32 count[32];
    const u32 k = osk_quest_held_items(osk_quest_app_sys(), ref, item, count, 32);
    for (u32 i = 0; i < k && n < GIVEN; i++)
        if (count[i] > 0 && osk_loot_has(ref, item[i]) && !osk_loot_laid(ref, item[i])) form[n++] = item[i];
    return n;
}
/* What scripts put on somebody, or took off (on = 0). */
#define SCRIPTED 16
static u32 scripted(u32 ref, int on, u32 *form) {
    OskQuestSys *qs = osk_quest_app_sys();
    u32 item[32], n = 0;
    const u32 k = !qs ? 0 : on ? osk_quest_script_worn(qs, ref, item, 32) : osk_quest_script_off(qs, ref, item, 32);
    for (u32 i = 0; i < k && n < SCRIPTED; i++)
        if (osk_items_kind(item[i]) == OSK_ITEM_ARMOR && (!on || osk_quest_item_count(qs, ref, item[i]) > 0)) form[n++] = item[i];
    return n;
}
static u32 outfit_fn(u32 ref) { return osk_quest_app_sys() ? osk_quest_actor_outfit(osk_quest_app_sys(), ref, 0) : 0; }
/* Sent home it keeps on what it was given, until it is out of sight. */
static int follows(u32 ref) {
    const OskActorPerson *a;
    return osk_quest_is_teammate(osk_quest_app_sys(), ref) || (osk_actors_person(ref, &a) && a->gifts);
}
static void dress(u32 ref, const OskQuestPerson *p, const OskRecNpcLook *b, int bow, int left, OskDress *d) {
    OskRecNpc st, inv;
    memset(&st, 0, sizeof st);
    npc_row(p->stats, &st);
    const u32 own = st.acbs_flags & 0x80u || st.level < 1 ? 1u : (u32)st.level;
    const u32 things = npc_row(p->inventory, &inv) && !(inv.acbs_flags & 0x80u) && inv.level > (s16)own ? (u32)inv.level : own;
    u32 gift[GIVEN];
    const u32 gifts = given(ref, gift);
    u32 on[SCRIPTED], off[SCRIPTED];
    const OskDressWho w = {ref, p->inventory, (u32)p->level, things, b ? b->race : 0u, b ? b->pad0 : 0u, b ? b->weight : 100.f,
                           b && (b->flags & OSK_LOOK_F_FEMALE), (u8)(bow < 0 ? likes_bows(p->ai, &st) : bow), (u8)left, gift, gifts, (u8)follows(ref), on, off, scripted(ref, 1, on), scripted(ref, 0, off)};
    osk_loot_dress(&w, d);
}
int app_person_arm(u32 ref, u32 npc, int bow, u32 (*held)[4], u32 *n, u32 *weapon, u32 *ammo) {
    OskQuestPerson p;
    OskDress d;
    OskItemInfo it;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!P.on || !qs || !osk_quest_person(qs, ref, npc, 1, &p)) return 0;
    dress(ref, &p, osk_actors_body(p.traits), bow, osk_loot_robbed(ref) == 2, &d);
    if (!d.weapon || !osk_items_get(d.weapon, &it) || (it.anim_type == 7 || it.anim_type == 9) != (bow != 0) || (bow && !d.ammo)) return 0;
    memcpy(held, d.held, sizeof d.held), *n = d.held_n;
    *weapon = d.weapon, *ammo = d.ammo;
    return 1;
}
int app_person_dress(u32 ref, u32 npc, int met, OskActorPerson *out) {
    if (P.on && ref != 0x14u && osk_quest_ref_race_set(osk_quest_app_sys(), ref) == BEAST_RACE && osk_actors_body(BEAST_NPC)) {
        memset(out, 0, sizeof *out);
        out->npc = npc, out->traits = BEAST_NPC;
        return 1;
    }
    OskQuestPerson p;
    OskDress d;
    memset(&p, 0, sizeof p);
    /* one who is always the same is asked about only when something was taken from it: from a body (by whomever), or by the player */
    const int open = who(ref, npc, met, &p), robbed = osk_loot_robbed(ref), left = robbed == 2 || (robbed && osk_quest_ref_dead(osk_quest_app_sys(), ref));
    u32 gift[GIVEN];
    const int other = osk_actors_dressed(ref) /* (in what it does not have any more, maybe) */
                      || outfit_fn(ref) || scripted(ref, 1, gift) || scripted(ref, 0, gift);
    if (!open && ((!left && !other && !given(ref, gift)) || !P.on || !p.base)) return 0;
    const OskRecNpcLook *b = osk_actors_body(p.traits);
    if (!b) return 0;
    dress(ref, &p, b, -1, left, &d);
    if (!open && !other && !d.missing && !d.gained) return 0;
    memset(out, 0, sizeof *out);
    out->npc = p.entry && p.traits != p.base ? p.entry : p.base;
    out->traits = p.traits;
    out->covered = d.covered;
    out->gifts = (u8)follows(ref);
    OSK_STATIC_ASSERT(sizeof out->worn == sizeof d.worn && sizeof out->held == sizeof d.held, "OskDress");
    memcpy(out->worn, d.worn, sizeof d.worn), out->worn_n = d.worn_n;
    memcpy(out->held, d.held, sizeof d.held), out->held_n = d.held_n;
    if (getenv("OSK_PEOPLE_LOG")) {
        char nm[64];
        app_person_name(ref, out->npc, nm, sizeof nm);
        OSK_LOGI("people: %08x base %08x is %08x \"%s\" at level %d: body %08x, things %08x, %u pieces (%x), weapon %08x shield %08x ammo %08x",
                 (unsigned)ref, (unsigned)p.base, (unsigned)p.entry, nm, (int)p.level, (unsigned)p.traits, (unsigned)p.inventory,
                 (unsigned)d.worn_n, (unsigned)d.covered, (unsigned)d.weapon, (unsigned)d.shield, (unsigned)d.ammo);
    }
    return 1;
}

/* What somebody wears and holds, as scripts and conditions ask: ARMO, WEAP and AMMO forms. */
int app_person_wears(u32 ref, u32 npc, OskDress *d) {
    OskQuestPerson p;
    memset(&p, 0, sizeof p);
    who(ref, npc, 1, &p);
    if (!P.on || !p.base) return 0;
    const int robbed = osk_loot_robbed(ref);
    dress(ref, &p, osk_actors_body(p.traits), -1, robbed == 2 || (robbed && osk_quest_ref_dead(osk_quest_app_sys(), ref)), d);
    return 1;
}

static int person_fn(void *user, u32 ref, u32 npc, OskActorPerson *out) {
    (void)user;
    return app_person_dress(ref, npc, 1, out);
}

static int loot_fn(u32 ref, u32 base, OskLootPerson *out) {
    OskQuestPerson p;
    const OskActorPerson *a;
    const int open = who(ref, base, 0, &p);
    if (!P.on || !p.base) return 0;
    out->level = (u32)p.level; /* its zone's, not the player's of the moment */
    if (!open) return 1;
    out->base = p.base, out->entry = p.entry, out->inventory = p.inventory;
    if (!osk_actors_person(ref, &a)) return 1;
    /* What a quest put on it comes into the bag from the quest (loot_extra), also when it is what it fights with. */
    u32 quest[32];
    s32 count[32];
    const u32 qn = osk_quest_held_items(osk_quest_app_sys(), ref, quest, count, 32);
    for (u32 i = 0; i < a->held_n; i++) {
        const u8 k = osk_items_kind(a->held[i][3]);
        u32 q = 0;
        while (q < qn && (quest[q] != a->held[i][3] || count[q] <= 0)) q++;
        if (q < qn) continue;
        if (k == OSK_ITEM_WEAPON) out->weapon = a->held[i][3];
        else if (k == OSK_ITEM_ARMOR) out->shield = a->held[i][3];
    }
    return 1;
}

int app_person_name(u32 ref, u32 npc, char *out, u32 cap) {
    OskQuestPerson p;
    OskQuestSys *qs = osk_quest_app_sys();
    const char *shown = qs ? osk_quest_display_name(qs, ref) : "";
    if (shown[0]) return snprintf(out, cap, "%s", shown) > 0;
    if (P.on && qs && osk_quest_person(qs, ref, npc, 0, &p) && p.entry && p.named) npc = p.named;
    return osk_items_npc_name(npc, out, cap);
}
void app_person_records(u32 ref, u32 npc, u32 *traits, u32 *spells, s32 *level) {
    OskQuestPerson p;
    OskQuestActorStats st;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!P.on || !qs || !osk_quest_person(qs, ref, npc, 0, &p)) return;
    *traits = p.traits;
    if (p.spells) *spells = p.spells;
    if (osk_quest_actor_stats(qs, ref, npc, &st)) *level = st.level;
}
int app_person_combat_style(u32 ref, u32 npc, OskCombatStyle *out) {
    OskQuestPerson p;
    OskRecNpc a;
    OskRecCsty c;
    OskQuestSys *qs = osk_quest_app_sys();
    const u32 ai = P.on && qs && osk_quest_person(qs, ref, npc, 0, &p) && p.ai ? p.ai : npc;
    if (!npc_row(ai, &a) || !a.combat_style || !osk_rec_lookup_row(&P.csty, a.combat_style, &c, sizeof c)) return 0;
    app_style_from_record(out, c, osk_quest_combat_melee(a.combat_style), P.csty.hdr.row_size);
    return 1;
}
u32 app_person_traits(u32 ref) {
    OskQuestPerson p;
    OskQuestSys *qs = osk_quest_app_sys();
    if (P.on && qs && osk_quest_person(qs, ref, 0, 0, &p)) return p.traits;
    return osk_actors_traits_npc(ref);
}

/* What scripts have put on somebody and made its model do. */
static void body_fn(void *user, u32 ref, u32 race, OskActorBody *out) {
    (void)user;
    OskQuestSys *qs = osk_quest_app_sys();
    if (!qs) return;
    if (!out) { osk_quest_body_whole(qs, ref); return; }
    u32 item[8], name[OSK_ACTOR_EVENTS];
    f32 ago[OSK_ACTOR_EVENTS];
    int female = 0;
    u32 n = osk_app_beast_worn(ref, item, 8, &female);
    const int form = n != 0;
    if (form) out->female = (u32)female;
    else n = osk_quest_script_worn(qs, ref, item, 8);
    for (u32 i = 0; i < n; i++) {
        const u32 was = out->covered, k = osk_items_worn_by(item[i], race, out->female != 0, out->piece + out->pieces, OSK_ACTOR_PIECES - out->pieces, &out->covered);
        if (!k && form) out->covered = was; /* (a man's clothes are not on the beast) */
        out->pieces += k;
    }
    out->events = osk_quest_body_events(qs, ref, name, ago, OSK_ACTOR_EVENTS);
    for (u32 i = 0; i < out->events; i++) out->event[i].name = name[i], out->event[i].age = ago[i];
}
void app_people_init(void) {
    osk_rec_lookup_close(&P.npc), osk_rec_lookup_close(&P.csty), osk_rec_lookup_close(&P.clas);
    const int npc_ok = osk_rec_lookup_open(&P.npc, OSK_FOURCC('N', 'P', 'C', '_'));
    osk_rec_lookup_open(&P.csty, OSK_FOURCC('C', 'S', 'T', 'Y')); /* (combat styles whoever draws the people) */
    osk_rec_lookup_open(&P.clas, OSK_FOURCC('C', 'L', 'A', 'S'));
    P.on = osk_quest_app_sys() && osk_actors_have_bodies() && npc_ok;
    if (P.on) {
        osk_quest_people_follow(osk_quest_app_sys(), 1);
    } else OSK_LOGI("people: no bodies in the actor tables (records from before format 10): everybody as the converter drew them");
    osk_actors_set_person_fn(P.on ? person_fn : NULL, NULL);
    osk_loot_set_person_fn(P.on ? loot_fn : NULL);
    osk_loot_set_outfit_fn(P.on ? outfit_fn : NULL);
    osk_actors_set_body_fn(osk_quest_app_sys() ? body_fn : NULL, NULL);
}
