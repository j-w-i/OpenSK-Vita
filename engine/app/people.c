/* See people.h. */
#include "app/people.h"

#include <osk/records_ext.h>

#include <stdlib.h>
#include <string.h>

#include "actor/actor.h"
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

int app_person_dress(u32 ref, u32 npc, int met, OskActorPerson *out) {
    OskQuestPerson p;
    OskRecNpc st, inv;
    OskDress d;
    if (!who(ref, npc, met, &p)) return 0;
    const OskRecNpcLook *b = osk_actors_body(p.traits);
    if (!b) return 0;
    memset(&st, 0, sizeof st);
    npc_row(p.stats, &st);
    const u32 own = st.acbs_flags & 0x80u || st.level < 1 ? 1u : (u32)st.level;
    const u32 things = npc_row(p.inventory, &inv) && !(inv.acbs_flags & 0x80u) && inv.level > (s16)own ? (u32)inv.level : own;
    const OskDressWho w = {ref, p.inventory, (u32)p.level, things, b->race, b->pad0, b->weight, (b->flags & OSK_LOOK_F_FEMALE) != 0,
                           (u8)likes_bows(p.ai, &st)};
    osk_loot_dress(&w, &d);
    memset(out, 0, sizeof *out);
    out->npc = p.entry && p.traits != p.base ? p.entry : p.base;
    out->traits = p.traits;
    out->covered = d.covered;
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
    for (u32 i = 0; i < a->held_n; i++) {
        const u8 k = osk_items_kind(a->held[i][3]);
        if (k == OSK_ITEM_WEAPON) out->weapon = a->held[i][3];
        else if (k == OSK_ITEM_ARMOR) out->shield = a->held[i][3];
    }
    return 1;
}

int app_person_name(u32 ref, u32 npc, char *out, u32 cap) {
    OskQuestPerson p;
    OskQuestSys *qs = osk_quest_app_sys();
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
    osk_actors_default_combat_style(out);
    /* CSGD: the general offensive / defensive mults (0..1), and the equipment score mults: magic against the weapon */
    out->offensive = c.offensive_mult, out->defensive = c.defensive_mult, out->group_offensive = c.group_offensive_mult;
    out->melee_mult = c.equip_melee, out->shout_mult = c.equip_shout, out->unarmed_mult = c.equip_unarmed;
    if (c.equip_staff > 0.f) out->staff_mult = c.equip_staff; /* (a CSGD without it: the default) */
    for (u32 i = 0; i < OSK_CSTY_FLIGHT_COUNT; i++) /* CSFL: how a dragon fights from the air (all zero: it has none) */
        if (c.flight[i] != 0.f) {
            const f32 *f = c.flight;
            out->flight_hover_chance = f[OSK_CSTY_FLIGHT_HOVER_CHANCE], out->flight_dive_bomb_chance = f[OSK_CSTY_FLIGHT_DIVE_BOMB_CHANCE];
            out->flight_ground_attack_chance = f[OSK_CSTY_FLIGHT_GROUND_ATTACK_CHANCE], out->flight_perch_attack_chance = f[OSK_CSTY_FLIGHT_PERCH_ATTACK_CHANCE];
            out->flight_flying_attack_chance = f[OSK_CSTY_FLIGHT_FLYING_ATTACK_CHANCE], out->flight_hover_time = f[OSK_CSTY_FLIGHT_HOVER_TIME];
            out->flight_ground_time = f[OSK_CSTY_FLIGHT_GROUND_ATTACK_TIME], out->flight_perch_time = f[OSK_CSTY_FLIGHT_PERCH_ATTACK_TIME];
            break;
        }
    out->magic = c.equip_magic + c.equip_melee > 0.f ? c.equip_magic / (c.equip_magic + c.equip_melee) : 0.5f;
    return 1;
}
u32 app_person_traits(u32 ref) {
    OskQuestPerson p;
    OskQuestSys *qs = osk_quest_app_sys();
    if (P.on && qs && osk_quest_person(qs, ref, 0, 0, &p)) return p.traits;
    return osk_actors_traits_npc(ref);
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
}
