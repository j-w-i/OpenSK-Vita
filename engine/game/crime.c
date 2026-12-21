/* Crime, Hold Bounties, Witnesses, Guard Arrest, Yield, Jail & Pickpocketing (Skyrim LE). */
#include "game/crime.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "game/num.h"
#include "game/play_perks.h"
#include "game/rec_lookup.h"

static const struct {
    const char *name;
    u32 faction_form;
    u32 jail_cell;
    f32 jail_pos[3];
    u32 jail_door;
    u32 escape_door;
    u32 evidence_chest;
    u32 belongings_chest;
    u8 cell_lock;
    u8 has_secret;
} kHolds[OSK_HOLD_COUNT] = {
    /* Vanilla Skyrim LE 9-Hold Crime Factions, Jail Cells, Doors, Secret Escapes & Physical Chests */
    {"Whiterun",   OSK_CRIME_FACTION_WHITERUN,   0x000165A6u, { 128.f, -256.f, 0.f}, 0x0006E8B3u, 0x0006E8B4u, 0x000370B0u, 0x000370B1u, 1, 1},
    {"Falkreath",  OSK_CRIME_FACTION_FALKREATH,  0x00013A70u, {  64.f, -128.f, 0.f}, 0x0006E8B5u, 0x00000000u, 0x000370B2u, 0x000370B3u, 1, 0},
    {"Haafingar",  OSK_CRIME_FACTION_HAAFINGAR,  0x00016A0Du, { 256.f, -320.f, 0.f}, 0x0006E8B6u, 0x0006E8B7u, 0x000370B4u, 0x000370B5u, 2, 1},
    {"Eastmarch",  OSK_CRIME_FACTION_EASTMARCH,  0x0001677Cu, { 192.f, -192.f, 0.f}, 0x0006E8B8u, 0x00000000u, 0x000370B6u, 0x000370B7u, 2, 0},
    {"The Rift",   OSK_CRIME_FACTION_RIFT,       0x00016BDAu, {-128.f,  160.f, 0.f}, 0x0006E8B9u, 0x0006E8BAu, 0x000370B8u, 0x000370B9u, 1, 1},
    {"The Reach",  OSK_CRIME_FACTION_REACH,      0x00016EE7u, {   0.f,  512.f, 0.f}, 0x0006E8BBu, 0x0006E8BCu, 0x000370BAu, 0x000370BBu, 3, 1},
    {"Hjaalmarch", OSK_CRIME_FACTION_HJAALMARCH, 0x000138CEu, {  32.f,  -64.f, 0.f}, 0x0006E8BDu, 0x00000000u, 0x000370BCu, 0x000370BDu, 1, 0},
    {"The Pale",   OSK_CRIME_FACTION_PALE,       0x00013A73u, {  96.f,  -96.f, 0.f}, 0x0006E8BEu, 0x00000000u, 0x000370BEu, 0x000370BFu, 1, 0},
    {"Winterhold", OSK_CRIME_FACTION_WINTERHOLD, 0x0001521Au, {   0.f, -200.f, 0.f}, 0x0006E8BFu, 0x0006E8C0u, 0x000370C0u, 0x000370C1u, 3, 1},
};

static const struct { const char *name; u32 at; f32 def; } kPick[] = {
#define PICK(n, f, d) {"fPickPocket" n, (u32)offsetof(OskCrimeGmst, f), d}
    PICK("MinChance", pickpocket_min_chance, 0.f),      PICK("MaxChance", pickpocket_max_chance, 90.f),
    PICK("ActorSkillBase", pick_actor_base, 20.f),      PICK("ActorSkillMult", pick_actor_mult, 1.f),
    PICK("TargetSkillBase", pick_target_base, 20.f),    PICK("TargetSkillMult", pick_target_mult, -.25f),
    PICK("AmountBase", pick_amount_base, 0.f),          PICK("AmountMult", pick_amount_mult, -.1f),
    PICK("WeightBase", pick_weight_base, 0.f),          PICK("WeightMult", pick_weight_mult, -4.f),
    PICK("Detected", pick_detected, 25.f),
#undef PICK
};
static f32 *pick_field(OskCrimeGmst *g, u32 i) { return (f32 *)((u8 *)g + kPick[i].at); }

void osk_crime_gmst_defaults(OskCrimeGmst *g) {
    if (!g) return;
    memset(g, 0, sizeof *g);
    g->gold_attack           = OSK_BOUNTY_ASSAULT;            /* iCrimeGoldAttack = 40 */
    g->gold_escape           = OSK_BOUNTY_JAILBREAK;          /* iCrimeGoldEscape = 100 */
    g->gold_min_value        = 10u;                           /* iCrimeGoldMinValue = 10 */
    g->gold_murder           = OSK_BOUNTY_MURDER;             /* iCrimeGoldMurder = 1000 */
    g->gold_pickpocket       = OSK_BOUNTY_PICKPOCKET;         /* iCrimeGoldPickpocket = 25 */
    g->gold_steal_horse      = OSK_BOUNTY_HORSE_THEFT;        /* iCrimeGoldStealHorse = 100 (Skyrim.esm) */
    g->gold_trespass         = OSK_BOUNTY_TRESPASS;           /* iCrimeGoldTrespass = 5 */
    g->gold_werewolf         = OSK_BOUNTY_WEREWOLF_TRANSFORM; /* iCrimeGoldWerewolf = 1000 */
    g->gold_steal_mult       = 0.5f;                          /* fCrimeGoldSteal = 0.5 */
    g->skill_penalty_mult    = 0.1f;                          /* fCrimeGoldSkillPenaltyMult = 0.1 */
    g->bribe_base            = 10.0f;                         /* fBribeBase = 10.0 */
    g->bribe_mult            = 0.3f;                          /* fBribeMult = 0.3 */
    g->bribe_scale           = 0.5f;                          /* fBribeScale = 0.5 (Skyrim.esm) */
    g->bribe_cost_curve      = 1.4f;                          /* fBribeCostCurve = 1.4 (Skyrim.esm) */
    g->bribe_speech_mult     = 0.1f;                          /* fBribeSpeechcraftMult = 0.1 (Skyrim.esm) */
    for (u32 i = 0; i < sizeof kPick / sizeof kPick[0]; i++) *pick_field(g, i) = kPick[i].def;
}

int osk_crime_gmst_set(OskCrimeSys *c, const char *name, f32 value) {
    if (!c || !name) return 0;
    OskCrimeGmst *g = &c->gmst;
    const u32 uval = osk_u32_of(value + 0.5f);
    if (!strcmp(name, "iCrimeGoldAttack"))           { g->gold_attack = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldEscape"))           { g->gold_escape = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldMinValue"))         { g->gold_min_value = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldMurder"))           { g->gold_murder = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldPickpocket"))       { g->gold_pickpocket = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldStealHorse"))       { g->gold_steal_horse = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldTrespass"))         { g->gold_trespass = uval; g->loaded++; return 1; }
    if (!strcmp(name, "iCrimeGoldWerewolf"))         { g->gold_werewolf = uval; g->loaded++; return 1; }
    if (!strcmp(name, "fCrimeGoldSteal"))            { g->gold_steal_mult = value; g->loaded++; return 1; }
    if (!strcmp(name, "fCrimeGoldSkillPenaltyMult")) { g->skill_penalty_mult = value; g->loaded++; return 1; }
    if (!strcmp(name, "fBribeBase"))                 { g->bribe_base = value; g->loaded++; return 1; }
    if (!strcmp(name, "fBribeMult"))                 { g->bribe_mult = value; g->loaded++; return 1; }
    if (!strcmp(name, "fBribeScale"))                { g->bribe_scale = value; g->loaded++; return 1; }
    if (!strcmp(name, "fBribeCostCurve"))            { g->bribe_cost_curve = value; g->loaded++; return 1; }
    if (!strcmp(name, "fBribeSpeechcraftMult"))      { g->bribe_speech_mult = value; g->loaded++; return 1; }
    for (u32 i = 0; i < sizeof kPick / sizeof kPick[0]; i++)
        if (!strcmp(name, kPick[i].name)) {
            *pick_field(g, i) = value;
            g->loaded++;
            return 1;
        }
    return 0;
}

static u16 crva_gold(u32 v) { return (u16)(v < 0xFFFFu ? v : 0xFFFFu); }

static void init_default_crva(OskCrimeSys *c) {
    for (int i = 0; i < OSK_HOLD_COUNT; i++) {
        OskCrimeFactCrva *v = &c->crva[i];
        memset(v, 0, sizeof *v);
        v->faction_form         = kHolds[i].faction_form;
        v->arrest               = 1;
        v->attack_on_sight      = 1;
        v->cell_lock_level      = kHolds[i].cell_lock;
        v->has_secret_escape    = kHolds[i].has_secret;
        v->murder               = crva_gold(c->gmst.gold_murder);
        v->assault              = crva_gold(c->gmst.gold_attack);
        v->trespass             = crva_gold(c->gmst.gold_trespass);
        v->pickpocket           = crva_gold(c->gmst.gold_pickpocket);
        v->escape               = crva_gold(c->gmst.gold_escape);
        v->werewolf             = crva_gold(c->gmst.gold_werewolf);
        v->steal_mult           = c->gmst.gold_steal_mult;
        v->jail_cell_form       = kHolds[i].jail_cell;
        memcpy(v->jail_pos, kHolds[i].jail_pos, 12);
        v->jail_door_ref        = kHolds[i].jail_door;
        v->escape_door_ref      = kHolds[i].escape_door;
        v->evidence_chest_ref   = kHolds[i].evidence_chest;
        v->belongings_chest_ref = kHolds[i].belongings_chest;
    }
}

static int bad_hold(OskHold hold) { return (u32)hold >= (u32)OSK_HOLD_COUNT; }

const char *osk_crime_hold_name(OskHold hold) {
    return bad_hold(hold) ? "Unknown" : kHolds[hold].name;
}

u32 osk_crime_hold_faction(OskHold hold) {
    return bad_hold(hold) ? 0u : kHolds[hold].faction_form;
}

int osk_crime_hold_from_faction(u32 faction_form) {
    if (!faction_form) return -1;
    for (int i = 0; i < OSK_HOLD_COUNT; i++)
        if (kHolds[i].faction_form == faction_form) return i;
    return -1;
}

int osk_crime_kind_is_violent(OskCrimeKind kind) {
    return kind == OSK_CRIME_ASSAULT || kind == OSK_CRIME_MURDER || kind == OSK_CRIME_WEREWOLF_TRANSFORM;
}

u32 osk_crime_default_bounty(OskCrimeKind kind, u32 item_value) {
    switch (kind) {
    case OSK_CRIME_THEFT:              return item_value >= 2u ? item_value / 2u : 1u;
    case OSK_CRIME_PICKPOCKET:         return OSK_BOUNTY_PICKPOCKET;
    case OSK_CRIME_TRESPASS:           return OSK_BOUNTY_TRESPASS;
    case OSK_CRIME_ASSAULT:            return OSK_BOUNTY_ASSAULT;
    case OSK_CRIME_HORSE_THEFT:        return OSK_BOUNTY_HORSE_THEFT;
    case OSK_CRIME_MURDER:             return OSK_BOUNTY_MURDER;
    case OSK_CRIME_JAILBREAK:          return OSK_BOUNTY_JAILBREAK;
    case OSK_CRIME_WEREWOLF_TRANSFORM: return OSK_BOUNTY_WEREWOLF_TRANSFORM;
    default:                           return 0u;
    }
}

void osk_crime_init(OskCrimeSys *c) {
    if (!c) return;
    memset(c, 0, sizeof *c);
    osk_crime_gmst_defaults(&c->gmst);
    init_default_crva(c);
}

void osk_crime_reset(OskCrimeSys *c) {
    if (!c) return;
    OskCrimeGmst gmst = c->gmst;
    OskCrimeFactCrva crva[OSK_HOLD_COUNT];
    memcpy(crva, c->crva, sizeof crva);
    memset(c, 0, sizeof *c);
    c->gmst = gmst;
    memcpy(c->crva, crva, sizeof crva);
}

int osk_crime_register_faction_crva(OskCrimeSys *c, OskHold hold, const OskCrimeFactCrva *crva) {
    if (!c || bad_hold(hold) || !crva) return 0;
    OskCrimeFactCrva *dst = &c->crva[hold];
    const OskCrimeFactCrva prev = *dst;
    *dst = *crva;
    if (!dst->faction_form) dst->faction_form = prev.faction_form;
    if (!dst->jail_cell_form) {
        dst->jail_cell_form = prev.jail_cell_form;
        memcpy(dst->jail_pos, prev.jail_pos, 12);
    }
    if (!dst->jail_door_ref) dst->jail_door_ref = prev.jail_door_ref;
    if (!dst->evidence_chest_ref) dst->evidence_chest_ref = prev.evidence_chest_ref;
    if (!dst->belongings_chest_ref) dst->belongings_chest_ref = prev.belongings_chest_ref;
    if (!(dst->steal_mult > 0.f) || !isfinite(dst->steal_mult)) dst->steal_mult = c->gmst.gold_steal_mult;
    c->rev++;
    return 1;
}

const OskCrimeFactCrva *osk_crime_hold_crva(const OskCrimeSys *c, OskHold hold) {
    if (!c || bad_hold(hold)) return NULL;
    return &c->crva[hold];
}

u32 osk_crime_bounty_for_hold(const OskCrimeSys *c, OskHold hold, OskCrimeKind kind, u32 item_value) {
    if (!c || bad_hold(hold)) return osk_crime_default_bounty(kind, item_value);
    const OskCrimeFactCrva *v = &c->crva[hold];
    const OskCrimeGmst *g = &c->gmst;
    switch (kind) {
    case OSK_CRIME_THEFT: {
        const f32 mult = v->steal_mult > 0.f ? v->steal_mult : g->gold_steal_mult;
        const u32 b = mult == 0.5f ? item_value / 2u : osk_u32_of((f32)item_value * mult); /* a float has 24 bits */
        return b >= 1u ? b : 1u;
    }
    case OSK_CRIME_PICKPOCKET:         return v->pickpocket ? v->pickpocket : g->gold_pickpocket;
    case OSK_CRIME_TRESPASS:           return v->trespass ? v->trespass : g->gold_trespass;
    case OSK_CRIME_ASSAULT:            return v->assault ? v->assault : g->gold_attack;
    case OSK_CRIME_HORSE_THEFT:        return g->gold_steal_horse;
    case OSK_CRIME_MURDER:             return v->murder ? v->murder : g->gold_murder;
    case OSK_CRIME_JAILBREAK:          return v->escape ? v->escape : g->gold_escape;
    case OSK_CRIME_WEREWOLF_TRANSFORM: return v->werewolf ? v->werewolf : g->gold_werewolf;
    default:                           return 0u;
    }
}

static void clear_hold_incidents(OskCrimeSys *c, OskHold hold) {
    for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
        if (c->incidents[i].active && c->incidents[i].hold == (u8)hold) {
            memset(&c->incidents[i], 0, sizeof c->incidents[i]);
        }
    }
}

static int alloc_incident(OskCrimeSys *c) {
    for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
        if (!c->incidents[i].active) return (int)i;
    }
    /* Evict oldest slot 0 by shifting left so recent witness tracking stays bounded with zero allocation. */
    memmove(&c->incidents[0], &c->incidents[1], (OSK_CRIME_MAX_INCIDENTS - 1u) * sizeof c->incidents[0]);
    memset(&c->incidents[OSK_CRIME_MAX_INCIDENTS - 1u], 0, sizeof c->incidents[0]);
    return (int)(OSK_CRIME_MAX_INCIDENTS - 1u);
}

int osk_crime_report(OskCrimeSys *c, OskHold hold, OskCrimeKind kind, u32 amount, u32 witness_ref) {
    if (!c || bad_hold(hold) || (u32)kind >= (u32)OSK_CRIME_KIND_COUNT) return -1;
    OskHoldCrime *h = &c->holds[hold];

    /* Update crime counters regardless of witness (matching Skyrim's Crime stats page). */
    switch (kind) {
    case OSK_CRIME_THEFT:       h->stolen_count++; break;
    case OSK_CRIME_TRESPASS:    h->trespasses++; break;
    case OSK_CRIME_ASSAULT:     h->assaults++; break;
    case OSK_CRIME_HORSE_THEFT: h->horse_thefts++; break;
    case OSK_CRIME_MURDER:      h->murders++; break;
    default: break;
    }

    if (witness_ref == 0u) {
        c->rev++;
        return -1; /* unwitnessed: no bounty */
    }

    u32 bounty_add = 0u;
    if (kind == OSK_CRIME_THEFT) {
        bounty_add = osk_crime_bounty_for_hold(c, hold, OSK_CRIME_THEFT, amount);
    } else {
        bounty_add = amount > 0u ? amount : osk_crime_bounty_for_hold(c, hold, kind, 0u);
    }
    const u32 violent_add = osk_crime_kind_is_violent(kind) ? bounty_add : 0u;

    h->bounty = osk_u32_add(h->bounty, bounty_add);
    h->violent_bounty = osk_u32_add(h->violent_bounty, violent_add);
    h->lifetime_bounty = osk_u32_add(h->lifetime_bounty, bounty_add);
    if (kind == OSK_CRIME_MURDER) h->has_active_murder = 1;
    if (h->bounty > c->largest_bounty) c->largest_bounty = h->bounty;

    const int idx = alloc_incident(c);
    OskCrimeIncident *inc = &c->incidents[idx];
    memset(inc, 0, sizeof *inc);
    inc->active = 1;
    inc->hold = (u8)hold;
    inc->kind = (u8)kind;
    inc->bounty_added = bounty_add;
    inc->violent_added = violent_add;
    inc->witnesses[0] = witness_ref;
    inc->witness_count = 1;

    c->rev++;
    return idx;
}

int osk_crime_add_witness(OskCrimeSys *c, int incident_id, u32 witness_ref) {
    if (!c || witness_ref == 0u || incident_id < 0 || (u32)incident_id >= OSK_CRIME_MAX_INCIDENTS) return 0;
    OskCrimeIncident *inc = &c->incidents[incident_id];
    if (!inc->active) return 0;
    for (u8 i = 0; i < inc->witness_count; i++) {
        if (inc->witnesses[i] == witness_ref) return 0; /* already tracked */
    }
    if (inc->witness_count >= OSK_CRIME_MAX_WITNESSES) return 0;
    inc->witnesses[inc->witness_count++] = witness_ref;
    c->rev++;
    return 1;
}

static void refresh_active_murder(OskCrimeSys *c, OskHold hold) {
    OskHoldCrime *h = &c->holds[hold];
    if (h->bounty == 0u || h->violent_bounty < OSK_BOUNTY_MURDER) {
        int any_murder = 0;
        for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
            if (c->incidents[i].active && c->incidents[i].hold == (u8)hold && c->incidents[i].kind == OSK_CRIME_MURDER) {
                any_murder = 1;
                break;
            }
        }
        if (!any_murder) h->has_active_murder = 0;
    }
}

u32 osk_crime_witness_killed(OskCrimeSys *c, u32 witness_ref, char *out_msg, size_t out_msg_cap) {
    if (out_msg && out_msg_cap > 0) out_msg[0] = '\0';
    if (!c || witness_ref == 0u) return 0u;

    u32 removed_per_hold[OSK_HOLD_COUNT];
    memset(removed_per_hold, 0, sizeof removed_per_hold);
    u32 total_removed = 0u;

    for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
        OskCrimeIncident *inc = &c->incidents[i];
        if (!inc->active || inc->hold >= OSK_HOLD_COUNT) continue;
        int found = -1;
        for (u8 w = 0; w < inc->witness_count; w++) {
            if (inc->witnesses[w] == witness_ref) {
                found = (int)w;
                break;
            }
        }
        if (found < 0) continue;

        /* Remove this witness from the incident. */
        inc->witnesses[found] = inc->witnesses[--inc->witness_count];
        inc->witnesses[inc->witness_count] = 0u;

        /* If no witnesses remain, erase this incident's bounty. */
        if (inc->witness_count == 0) {
            OskHoldCrime *h = &c->holds[inc->hold];
            const u32 rem_b = inc->bounty_added <= h->bounty ? inc->bounty_added : h->bounty;
            const u32 rem_v = inc->violent_added <= h->violent_bounty ? inc->violent_added : h->violent_bounty;
            h->bounty -= rem_b;
            h->violent_bounty -= rem_v;
            if (h->violent_bounty > h->bounty) h->violent_bounty = h->bounty;
            removed_per_hold[inc->hold] = osk_u32_add(removed_per_hold[inc->hold], rem_b);
            total_removed = osk_u32_add(total_removed, rem_b);
            const OskHold hold = (OskHold)inc->hold;
            memset(inc, 0, sizeof *inc);
            refresh_active_murder(c, hold);
            if (h->bounty == 0u) h->resisted_arrest = 0;
        }
    }

    if (total_removed > 0u) {
        c->last_message[0] = '\0';
        for (int h = 0; h < OSK_HOLD_COUNT; h++) {
            if (removed_per_hold[h] > 0u) {
                snprintf(c->last_message, sizeof c->last_message, "Last witness killed. %u bounty removed from %s.",
                         (unsigned)removed_per_hold[h], kHolds[h].name);
                break;
            }
        }
        if (out_msg && out_msg_cap > 0) snprintf(out_msg, out_msg_cap, "%s", c->last_message);
        c->rev++;
    }
    return total_removed;
}

OskGuardReaction osk_crime_guard_check(const OskCrimeSys *c, OskHold hold) {
    if (!c || bad_hold(hold)) return OSK_GUARD_IGNORE;
    const OskHoldCrime *h = &c->holds[hold];
    const OskCrimeFactCrva *v = &c->crva[hold];
    const u32 murder_thr = v->murder ? v->murder : (c->gmst.gold_murder ? c->gmst.gold_murder : OSK_BOUNTY_MURDER);
    const u32 assault_thr = v->assault ? v->assault : (c->gmst.gold_attack ? c->gmst.gold_attack : OSK_BOUNTY_ASSAULT);
    if (h->bounty == 0u) return OSK_GUARD_IGNORE;
    if (h->resisted_arrest || (v->attack_on_sight && (h->has_active_murder || h->bounty >= murder_thr)))
        return OSK_GUARD_ATTACK;
    if (v->arrest && (h->bounty >= assault_thr || h->violent_bounty > 0u)) return OSK_GUARD_ARREST;
    return OSK_GUARD_WARN;
}

void osk_crime_resist_arrest(OskCrimeSys *c, OskHold hold) {
    if (!c || bad_hold(hold)) return;
    if (c->holds[hold].bounty > 0u) {
        c->holds[hold].resisted_arrest = 1;
        c->rev++;
    }
}

int osk_crime_yield(OskCrimeSys *c, OskHold hold) {
    if (!c || bad_hold(hold)) return 0;
    OskHoldCrime *h = &c->holds[hold];
    if (h->bounty == 0u) return 0;
    const u32 murder_thr = c->crva[hold].murder ? c->crva[hold].murder
                                                : (c->gmst.gold_murder ? c->gmst.gold_murder : OSK_BOUNTY_MURDER);
    /* Skyrim LE: sheathing weapon when guards attack with non-murder bounty yields into arrest dialog;
     * active murder bounty (or >= murder bounty threshold) causes guards to reject yield and keep fighting. */
    if (h->has_active_murder || h->bounty >= murder_thr) return 0;
    h->resisted_arrest = 0;
    c->rev++;
    return 1;
}

int osk_crime_pay_fine(OskCrimeSys *c, OskHold hold, u32 player_gold, u32 *out_gold_paid, int *out_confiscate_stolen) {
    if (out_gold_paid) *out_gold_paid = 0u;
    if (out_confiscate_stolen) *out_confiscate_stolen = 0;
    if (!c || bad_hold(hold)) return 0;
    OskHoldCrime *h = &c->holds[hold];
    if (h->bounty == 0u || player_gold < h->bounty) return 0;

    const u32 paid = h->bounty;
    h->bounty = 0u;
    h->violent_bounty = 0u;
    h->resisted_arrest = 0;
    h->has_active_murder = 0;
    clear_hold_incidents(c, hold);
    c->fines_paid++;
    c->rev++;

    if (out_gold_paid) *out_gold_paid = paid;
    if (out_confiscate_stolen) *out_confiscate_stolen = 1;
    return 1;
}

static u32 s_sentence_gold; /* crime gold of the sentence served last: what its skill penalty is reckoned from */

int osk_crime_go_to_jail(OskCrimeSys *c, OskHold hold, u32 *out_days_served, f32 *out_skill_xp_lost) {
    if (out_days_served) *out_days_served = 0u;
    if (out_skill_xp_lost) *out_skill_xp_lost = 0.f;
    if (!c || bad_hold(hold)) return 0;
    OskHoldCrime *h = &c->holds[hold];
    if (h->bounty == 0u) return 0;

    /* Skyrim LE: 1 day per 100 gold, clamped to [1, 7] days. */
    u32 days = h->bounty / 100u + (h->bounty % 100u != 0u);
    if (days > 7u) days = 7u;
    const f32 xp_lost_frac = (f32)days / 7.0f;
    s_sentence_gold = h->bounty;

    h->bounty = 0u;
    h->violent_bounty = 0u;
    h->resisted_arrest = 0;
    h->has_active_murder = 0;
    clear_hold_incidents(c, hold);
    c->times_jailed++;
    c->days_jailed += days;
    c->rev++;

    if (out_days_served) *out_days_served = days;
    if (out_skill_xp_lost) *out_skill_xp_lost = xp_lost_frac;
    return 1;
}

u32 osk_crime_jail_skill_penalty(OskPlayerSkills *skills, u32 crime_gold, f32 penalty_mult) {
    if (!skills || !(penalty_mult > 0.f)) return 0u;
    const f32 want = floorf((f32)crime_gold * penalty_mult);
    u32 n = 0u;
    while ((f32)n < want) {
        int low = -1;
        for (int i = 0; i < OSK_SKILL_COUNT; i++)
            if (skills->xp[i] > 0.f && (low < 0 || skills->xp[i] < skills->xp[low])) low = i;
        if (low < 0) break;
        skills->xp[low] = 0.f;
        n++;
    }
    if (n) skills->rev++;
    return n;
}

void osk_crime_apply_jail_xp_loss(OskPlayerSkills *skills, u32 days_served) {
    static OskRecGmstCache mult;
    if (!skills || days_served == 0u) return;
    const u32 gold = s_sentence_gold ? s_sentence_gold : days_served * 100u;
    s_sentence_gold = 0u;
    osk_crime_jail_skill_penalty(skills, gold, osk_rec_gmst_f32_cached(&mult, "fCrimeGoldSkillPenaltyMult", 0.1f));
}

/* ---- Pickpocketing ---- */
void osk_crime_pickpocket_fill_perks(OskPickpocketParams *p, OskPerkHasFn has_perk, void *user) {
    if (!p) return;
    static const u32 kLightFingers[5] = {
        OSK_PERK_LIGHT_FINGERS_1, OSK_PERK_LIGHT_FINGERS_2, OSK_PERK_LIGHT_FINGERS_3,
        OSK_PERK_LIGHT_FINGERS_4, OSK_PERK_LIGHT_FINGERS_5
    };
    p->light_fingers_rank = (u8)osk_perk_rank_count(has_perk, user, kLightFingers, 5);
    p->perk_night_thief = (u8)(has_perk && has_perk(user, OSK_PERK_NIGHT_THIEF) ? 1 : 0);
    p->perk_cutpurse = (u8)(has_perk && has_perk(user, OSK_PERK_CUTPURSE) ? 1 : 0);
    p->perk_keymaster = (u8)(has_perk && has_perk(user, OSK_PERK_KEYMASTER) ? 1 : 0);
    p->perk_misdirection = (u8)(has_perk && has_perk(user, OSK_PERK_MISDIRECTION) ? 1 : 0);
    p->perk_perfect_touch = (u8)(has_perk && has_perk(user, OSK_PERK_PERFECT_TOUCH) ? 1 : 0);
    p->perk_poisoned = (u8)(has_perk && has_perk(user, OSK_PERK_POISONED) ? 1 : 0);
}

f32 osk_crime_pickpocket_chance(const OskPickpocketParams *p) { return osk_crime_pickpocket_chance_ex(p, NULL, NULL, 0u, 0u); }

static f32 at_least_0(f32 v) { return osk_f32_in(v, 0.f, 1e9f); }

f32 osk_crime_pickpocket_chance_ex(const OskPickpocketParams *p, const OskCrimeGmst *g, const OskPerkOwner *thief,
                                   u32 target_ref, u32 item_form) {
    OskCrimeGmst loaded;
    if (!p) return 0.f;
    if (!g) {
        static OskRecGmstCache c[sizeof kPick / sizeof kPick[0]];
        memset(&loaded, 0, sizeof loaded);
        for (u32 i = 0; i < sizeof kPick / sizeof kPick[0]; i++) *pick_field(&loaded, i) = osk_rec_gmst_f32_cached(&c[i], kPick[i].name, kPick[i].def);
        g = &loaded;
    }
    /* what cannot be taken or placed at all */
    if (thief) {
        if ((p->is_equipped_weapon || p->is_equipped_armor) && !osk_pperk_can_steal_worn(thief, target_ref, item_form)) return 0.f;
        if (p->is_poison_plant && !osk_pperk_applies_placed(thief, target_ref, item_form)) return 0.f;
    } else {
        if (p->is_equipped_weapon && !p->perk_misdirection) return 0.f;
        if (p->is_equipped_armor && !p->perk_perfect_touch) return 0.f;
        if (p->is_poison_plant && !p->perk_poisoned) return 0.f;
    }

    f32 chance = g->pick_actor_base + g->pick_actor_mult * at_least_0(p->player_skill) +
                 g->pick_target_base + g->pick_target_mult * at_least_0(p->target_skill) +
                 g->pick_amount_base + g->pick_amount_mult * at_least_0(p->item_value) +
                 g->pick_weight_base + g->pick_weight_mult * at_least_0(p->item_weight) -
                 (p->target_detected ? g->pick_detected : 0.f) - at_least_0(p->disease_penalty_pct);
    if (thief) {
        chance = osk_perk_value3(thief, OSK_EP_MODIFY_PICKPOCKET_CHANCE, target_ref, item_form, chance);
    } else { /* Skyrim.esm's entries of the same perks */
        chance += 20.f * (f32)(p->light_fingers_rank > 5u ? 5u : p->light_fingers_rank);
        if (p->is_gold && p->perk_cutpurse) chance += 50.f;
        if (p->target_sleeping && p->perk_night_thief) chance += 25.f;
        if (p->is_key && p->perk_keymaster) chance = 100.f;
    }
    return osk_f32_in(chance, g->pickpocket_min_chance, g->pickpocket_max_chance);
}

/* ---- OSKV Save Chunk 'CRIM' ---- */
void osk_crime_save_fill(const OskCrimeSys *c, OskCrimeSave *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!c) return;
    out->version = OSK_CRIME_SAVE_VERSION;
    memcpy(out->holds, c->holds, sizeof out->holds);
    memcpy(out->incidents, c->incidents, sizeof out->incidents);
    out->times_jailed = c->times_jailed;
    out->days_jailed = c->days_jailed;
    out->fines_paid = c->fines_paid;
    out->largest_bounty = c->largest_bounty;
    out->jail_phase = osk_crime_jail_pending(c, NULL) ? (u8)OSK_JAIL_IN_CELL : c->jail_phase;
    out->jail_hold = c->jail_hold;
    out->tg_member = c->tg_member;
    out->tg_guildmaster = c->tg_guildmaster;
    out->tg_influence_mask = c->tg_influence_mask;
    out->jail_escapes = c->jail_escapes;
    for (u32 h = 0; h < OSK_HOLD_COUNT; h++) { /* only what is in them: a looted chest's old rows stay out of the file */
        const u32 ne = c->evidence_count[h] < OSK_CRIME_CHEST_CAP ? c->evidence_count[h] : OSK_CRIME_CHEST_CAP;
        const u32 nb = c->belongings_count[h] < OSK_CRIME_CHEST_CAP ? c->belongings_count[h] : OSK_CRIME_CHEST_CAP;
        out->evidence_count[h] = ne;
        out->belongings_count[h] = nb;
        memcpy(out->evidence_chest[h], c->evidence_chest[h], ne * sizeof(OskConfiscatedItem));
        memcpy(out->belongings_chest[h], c->belongings_chest[h], nb * sizeof(OskConfiscatedItem));
    }
}

int osk_crime_save_apply(OskCrimeSys *c, const void *chunk, u32 size) {
    if (!c || !chunk || size < OSK_CRIME_SAVE_V1) return 0;
    OskCrimeSave v;
    u32 ver;
    memcpy(&ver, chunk, sizeof ver);
    if (ver < 1u || (ver >= 2u && size < sizeof v)) return 0; /* v2 says it has the jail and the chests */
    memset(&v, 0, sizeof v);
    memcpy(&v, chunk, ver >= 2u ? sizeof v : OSK_CRIME_SAVE_V1);
    if (v.jail_phase > OSK_JAIL_SERVED || v.jail_hold >= OSK_HOLD_COUNT) return 0;

    for (u32 i = 0; i < OSK_HOLD_COUNT; i++) {
        if (v.holds[i].violent_bounty > v.holds[i].bounty) return 0;
        if (v.evidence_count[i] > OSK_CRIME_CHEST_CAP || v.belongings_count[i] > OSK_CRIME_CHEST_CAP) return 0;
    }
    for (u32 i = 0; i < OSK_CRIME_MAX_INCIDENTS; i++) {
        if (v.incidents[i].active) {
            if (v.incidents[i].hold >= OSK_HOLD_COUNT || v.incidents[i].kind >= OSK_CRIME_KIND_COUNT ||
                v.incidents[i].witness_count > OSK_CRIME_MAX_WITNESSES)
                return 0;
        }
    }

    memcpy(c->holds, v.holds, sizeof c->holds);
    memcpy(c->incidents, v.incidents, sizeof c->incidents);
    c->times_jailed = v.times_jailed;
    c->days_jailed = v.days_jailed;
    c->fines_paid = v.fines_paid;
    c->largest_bounty = v.largest_bounty;
    c->jail_resume = (u8)(v.jail_phase == OSK_JAIL_IN_CELL);
    c->jail_phase = c->jail_resume ? (u8)OSK_JAIL_NONE : v.jail_phase;
    c->jail_hold = v.jail_hold;
    c->tg_member = v.tg_member;
    c->tg_guildmaster = v.tg_guildmaster;
    c->tg_influence_mask = v.tg_influence_mask;
    c->jail_escapes = v.jail_escapes;
    memcpy(c->evidence_count, v.evidence_count, sizeof c->evidence_count);
    memcpy(c->belongings_count, v.belongings_count, sizeof c->belongings_count);
    memcpy(c->evidence_chest, v.evidence_chest, sizeof c->evidence_chest);
    memcpy(c->belongings_chest, v.belongings_chest, sizeof c->belongings_chest);
    c->last_message[0] = '\0';
    c->rev++;
    return 1;
}

/* ---- Playable Jail State Machine & Physical Evidence / Belongings Chests ---- */
/* 0 when it is full: the player keeps what does not go in. */
static int chest_push(OskConfiscatedItem *chest, u32 *count, const OskConfiscatedItem *it) {
    if (!it || !it->form_id || !it->count) return 0;
    for (u32 i = 0; i < *count; i++) {
        if (chest[i].form_id == it->form_id && chest[i].stolen == it->stolen) {
            chest[i].count = osk_u32_add(chest[i].count, it->count);
            return 1;
        }
    }
    if (*count >= OSK_CRIME_CHEST_CAP) return 0;
    chest[(*count)++] = *it;
    return 1;
}

/* Takes the first rows out, as many as there is room for; the rest stays in the chest. NULL: all of it, unseen. */
static u32 chest_take(OskConfiscatedItem *chest, u32 *count, OskConfiscatedItem *out, u32 max) {
    const u32 n = !out || *count < max ? *count : max;
    if (!n) return 0u;
    if (out) memcpy(out, chest, n * sizeof *chest);
    *count -= n;
    memmove(chest, chest + n, *count * sizeof *chest);
    return n;
}

u32 osk_crime_confiscate_stolen_to_evidence(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *items, u32 count) {
    if (!c || bad_hold(hold) || !items || !count) return 0u;
    u32 moved = 0u;
    for (u32 i = 0; i < count; i++) {
        if (!items[i].stolen || !items[i].form_id || !items[i].count) continue;
        moved += (u32)chest_push(c->evidence_chest[hold], &c->evidence_count[hold], &items[i]);
    }
    if (moved) c->rev++;
    return moved;
}

int osk_crime_confiscate(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *it) {
    if (!c || bad_hold(hold) || !it) return 0;
    const int ok = it->stolen ? chest_push(c->evidence_chest[hold], &c->evidence_count[hold], it)
                              : chest_push(c->belongings_chest[hold], &c->belongings_count[hold], it);
    c->rev += (u32)ok;
    return ok;
}

int osk_crime_enter_jail(OskCrimeSys *c, OskHold hold, const OskConfiscatedItem *player_items, u32 item_count,
                         OskJailInfo *out_info) {
    if (out_info) memset(out_info, 0, sizeof *out_info);
    if (!c || bad_hold(hold) || c->holds[hold].bounty == 0u) return 0;

    u32 ev_moved = 0u, bel_moved = 0u;
    int kept_lockpick = 0;
    if (player_items && item_count > 0u) {
        for (u32 i = 0; i < item_count; i++) {
            OskConfiscatedItem it = player_items[i];
            if (!it.form_id || !it.count) continue;
            if (it.stolen) {
                ev_moved += (u32)chest_push(c->evidence_chest[hold], &c->evidence_count[hold], &it);
            } else {
                /* Skyrim LE: prisoner always keeps 1 lockpick in their cell to pick the cell door! */
                if (!kept_lockpick && it.form_id == OSK_LOCKPICK_FORM_ID) {
                    kept_lockpick = 1;
                    if (it.count <= 1u) continue;
                    it.count -= 1u;
                }
                bel_moved += (u32)chest_push(c->belongings_chest[hold], &c->belongings_count[hold], &it);
            }
        }
    }

    c->jail_phase = OSK_JAIL_IN_CELL;
    c->jail_hold = (u8)hold;
    c->jail_resume = 0;
    c->holds[hold].resisted_arrest = 0;
    c->rev++;

    if (out_info) {
        const OskCrimeFactCrva *v = &c->crva[hold];
        out_info->hold = hold;
        out_info->phase = OSK_JAIL_IN_CELL;
        out_info->jail_cell_form = v->jail_cell_form;
        memcpy(out_info->jail_pos, v->jail_pos, 12);
        out_info->jail_door_ref = v->jail_door_ref;
        out_info->escape_door_ref = v->escape_door_ref;
        out_info->evidence_chest_ref = v->evidence_chest_ref;
        out_info->belongings_chest_ref = v->belongings_chest_ref;
        out_info->cell_lock_level = v->cell_lock_level;
        out_info->has_secret_escape = v->has_secret_escape;
        out_info->evidence_moved = ev_moved;
        out_info->belongings_moved = bel_moved;
    }
    return 1;
}

int osk_crime_sleep_in_jail_bed(OskCrimeSys *c, u32 *out_days_served, f32 *out_skill_xp_lost,
                                OskConfiscatedItem *out_returned, u32 max_items, u32 *out_returned_count) {
    if (out_returned_count) *out_returned_count = 0u;
    if (!c || c->jail_phase != OSK_JAIL_IN_CELL || bad_hold((OskHold)c->jail_hold)) return 0;
    const OskHold hold = (OskHold)c->jail_hold;
    if (!osk_crime_go_to_jail(c, hold, out_days_served, out_skill_xp_lost)) return 0;

    /* Return Prisoner's Belongings Chest items; stolen items remain in the Hold Evidence Chest! */
    const u32 n = chest_take(c->belongings_chest[hold], &c->belongings_count[hold], out_returned, max_items);
    if (out_returned_count) *out_returned_count = out_returned ? n : 0u;
    c->jail_phase = OSK_JAIL_SERVED;
    c->rev++;
    return 1;
}

int osk_crime_escape_jail(OskCrimeSys *c, int used_secret_route, u32 witness_ref) {
    if (!c || c->jail_phase != OSK_JAIL_IN_CELL || bad_hold((OskHold)c->jail_hold)) return 0;
    const OskHold hold = (OskHold)c->jail_hold;
    const u32 escape_bounty = osk_crime_bounty_for_hold(c, hold, OSK_CRIME_JAILBREAK, 0u);
    /* Skyrim LE: escaping jail ALWAYS adds the escape bounty (even via secret route if guards notice you missing),
     * while items stay in the Evidence & Belongings chests so the player can steal them back. */
    if (witness_ref != 0u) {
        osk_crime_report(c, hold, OSK_CRIME_JAILBREAK, escape_bounty, witness_ref);
    } else {
        OskHoldCrime *h = &c->holds[hold];
        h->bounty = osk_u32_add(h->bounty, escape_bounty);
        h->lifetime_bounty = osk_u32_add(h->lifetime_bounty, escape_bounty);
        if (h->bounty > c->largest_bounty) c->largest_bounty = h->bounty;
    }
    c->jail_escapes++;
    c->jail_phase = OSK_JAIL_ESCAPED;
    snprintf(c->last_message, sizeof c->last_message, "Escaped %s jail%s (+%u bounty).",
             kHolds[hold].name, used_secret_route ? " via secret route" : "", (unsigned)escape_bounty);
    c->rev++;
    return 1;
}

u32 osk_crime_loot_chest(OskCrimeSys *c, OskHold hold, int is_evidence_chest,
                         OskConfiscatedItem *out_items, u32 max_items) {
    if (!c || bad_hold(hold)) return 0u;
    const u32 n = is_evidence_chest ? chest_take(c->evidence_chest[hold], &c->evidence_count[hold], out_items, max_items)
                                    : chest_take(c->belongings_chest[hold], &c->belongings_count[hold], out_items, max_items);
    if (n) c->rev++;
    return n;
}

u32 osk_crime_chest_count(const OskCrimeSys *c, OskHold hold, int is_evidence_chest) {
    if (!c || bad_hold(hold)) return 0u;
    return is_evidence_chest ? c->evidence_count[hold] : c->belongings_count[hold];
}

OskJailPhase osk_crime_jail_phase(const OskCrimeSys *c, OskHold *out_hold) {
    if (!c) return OSK_JAIL_NONE;
    if (out_hold) *out_hold = (OskHold)c->jail_hold;
    return (OskJailPhase)c->jail_phase;
}

int osk_crime_jail_pending(const OskCrimeSys *c, OskHold *out_hold) {
    /* no bounty left (paid, pardoned, bribed): there is no sentence to go back to */
    if (!c || !c->jail_resume || c->jail_phase != OSK_JAIL_NONE || bad_hold((OskHold)c->jail_hold) ||
        c->holds[c->jail_hold].bounty == 0u)
        return 0;
    if (out_hold) *out_hold = (OskHold)c->jail_hold;
    return 1;
}

int osk_crime_jail_resume(OskCrimeSys *c) {
    const int go = osk_crime_jail_pending(c, NULL);
    if (!c) return 0;
    c->jail_resume = 0;
    if (!go) return 0;
    c->jail_phase = OSK_JAIL_IN_CELL;
    c->rev++;
    return 1;
}

/* ---- Thane Immunity & Thieves Guild Guard Bribe / Guildmaster Discount ---- */
void osk_crime_set_thane(OskCrimeSys *c, OskHold hold, int is_thane) {
    if (!c || bad_hold(hold)) return;
    c->holds[hold].is_thane = (u8)(is_thane ? 1 : 0);
    c->rev++;
}

int osk_crime_can_use_thane(const OskCrimeSys *c, OskHold hold) {
    if (!c || bad_hold(hold)) return 0;
    const OskHoldCrime *h = &c->holds[hold];
    /* Skyrim LE: Thane immunity works once per hold for bounties up to 3000 gold. */
    return h->is_thane && !h->thane_used && h->bounty > 0u && h->bounty <= 3000u;
}

int osk_crime_use_thane_immunity(OskCrimeSys *c, OskHold hold) {
    if (!osk_crime_can_use_thane(c, hold)) return 0;
    OskHoldCrime *h = &c->holds[hold];
    h->bounty = 0u;
    h->violent_bounty = 0u;
    h->resisted_arrest = 0;
    h->has_active_murder = 0;
    h->thane_used = 1;
    clear_hold_incidents(c, hold);
    snprintf(c->last_message, sizeof c->last_message, "Thane immunity invoked in %s. Bounty cleared.", kHolds[hold].name);
    c->rev++;
    return 1;
}

void osk_crime_set_thieves_guild(OskCrimeSys *c, int is_member, int is_guildmaster, u32 influence_hold_mask) {
    if (!c) return;
    c->tg_member = (u8)(is_member || is_guildmaster ? 1 : 0);
    c->tg_guildmaster = (u8)(is_guildmaster ? 1 : 0);
    c->tg_influence_mask = influence_hold_mask;
    c->rev++;
}

u32 osk_crime_bribe_cost(const OskCrimeSys *c, OskHold hold, f32 speech_skill, int use_thieves_guild) {
    if (!c || bad_hold(hold)) return 0u;
    const u32 bounty = c->holds[hold].bounty;
    if (bounty == 0u) return 0u;
    if (use_thieves_guild) {
        if (!c->tg_member) return bounty;
        const int has_influence = (c->tg_influence_mask & (1u << (u32)hold)) != 0u;
        if (c->tg_guildmaster && has_influence) {
            /* Guildmaster in an influenced hold: half of regular TG bribe (25% of bounty), min 1 (0 if <= 100). */
            return bounty <= 100u ? 0u : (bounty / 4u);
        }
        if (c->tg_guildmaster || has_influence) {
            /* Guildmaster or Hold Influence restored: 25% of bounty (min 1) */
            const u32 cost = bounty / 4u;
            return cost > 0u ? cost : 1u;
        }
        /* Standard Thieves Guild member: 50% of bounty */
        const u32 cost = bounty / 2u;
        return cost > 0u ? cost : 1u;
    }
    /* The speech term of the dialogue bribe (osk_speech_bribe_cost: 1 + points short of 100 x fBribeSpeechcraftMult, to
     * the power fBribeCostCurve) as a share of what it is without any skill, on the bounty instead of the levels. */
    const f32 sk = osk_f32_in(speech_skill, 0.f, 100.f), sm = c->gmst.bribe_speech_mult > 0.f ? c->gmst.bribe_speech_mult : 0.f;
    const f32 speech_disc = powf((1.f + (100.f - sk) * sm) / (1.f + 100.f * sm), c->gmst.bribe_cost_curve);
    const f32 raw = (c->gmst.bribe_base + (f32)bounty * (1.0f + c->gmst.bribe_mult)) * c->gmst.bribe_scale * speech_disc;
    const u32 out = osk_u32_of(raw + 0.5f);
    return out > 0u ? out : 1u;
}

int osk_crime_pay_bribe(OskCrimeSys *c, OskHold hold, u32 player_gold, f32 speech_skill, int use_thieves_guild,
                        u32 *out_gold_paid) {
    if (out_gold_paid) *out_gold_paid = 0u;
    if (!c || bad_hold(hold) || c->holds[hold].bounty == 0u) return 0;
    if (use_thieves_guild && !c->tg_member) return 0;
    const u32 cost = osk_crime_bribe_cost(c, hold, speech_skill, use_thieves_guild);
    if (player_gold < cost) return 0;
    OskHoldCrime *h = &c->holds[hold];
    h->bounty = 0u;
    h->violent_bounty = 0u;
    h->resisted_arrest = 0;
    h->has_active_murder = 0;
    clear_hold_incidents(c, hold);
    c->fines_paid++;
    c->rev++;
    if (out_gold_paid) *out_gold_paid = cost;
    return 1;
}
