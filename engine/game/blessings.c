/* Standing Stones, Divine Shrines, Diseases, Vampirism, Lycanthropy & Sleep Bonuses (Skyrim LE). */
#include "game/blessings.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include <osk/records.h>
#include <osk/records_magic.h>

#include "game/num.h"
#include "game/rec_lookup.h"
#include "game/stats.h"

OSK_STATIC_ASSERT(offsetof(OskBlessingsSave, custom_count) == OSK_BLESSINGS_SAVE_V1, "BLES v1 prefix");

#define MGEF_SANGUINARE 0x000B8778u /* DisDamageHealthVampire: marks every variant of Sanguinare Vampiris */
#define BASE_HEALTH_RATE 0.7f       /* a person's NPC_/RACE regeneration, percent a second: flat rates -> percent */
#define BASE_MAGICKA_RATE 3.f
#define BASE_STAMINA_RATE 5.f

static const OskStoneInfo kStones[OSK_STONE_COUNT] = {
    {OSK_STONE_NONE,       "None",                 0,                       0,                    0},
    {OSK_STONE_WARRIOR,    "The Warrior Stone",    OSK_STONE_AB_WARRIOR,    OSK_STONE_PK_WARRIOR, 0},
    {OSK_STONE_MAGE,       "The Mage Stone",       OSK_STONE_AB_MAGE,       OSK_STONE_PK_MAGE,    0},
    {OSK_STONE_THIEF,      "The Thief Stone",      OSK_STONE_AB_THIEF,      OSK_STONE_PK_THIEF,   0},
    {OSK_STONE_LOVER,      "The Lover Stone",      OSK_STONE_AB_LOVER,      OSK_STONE_PK_LOVER,   0},
    {OSK_STONE_APPRENTICE, "The Apprentice Stone", OSK_STONE_AB_APPRENTICE, 0,                    0},
    {OSK_STONE_ATRONACH,   "The Atronach Stone",   OSK_STONE_AB_ATRONACH,   0,                    0},
    {OSK_STONE_LADY,       "The Lady Stone",       OSK_STONE_AB_LADY,       0,                    0},
    {OSK_STONE_LORD,       "The Lord Stone",       OSK_STONE_AB_LORD,       0,                    0},
    {OSK_STONE_RITUAL,     "The Ritual Stone",     0,                       0,                    OSK_STONE_PW_RITUAL},
    {OSK_STONE_SERPENT,    "The Serpent Stone",    0,                       0,                    OSK_STONE_PW_SERPENT},
    {OSK_STONE_SHADOW,     "The Shadow Stone",     0,                       0,                    OSK_STONE_PW_SHADOW},
    {OSK_STONE_STEED,      "The Steed Stone",      OSK_STONE_AB_STEED,      0,                    0},
    {OSK_STONE_TOWER,      "The Tower Stone",      0,                       0,                    OSK_STONE_PW_TOWER},
};

static const OskShrineInfo kShrines[OSK_SHRINE_COUNT] = {
    {OSK_SHRINE_NONE,     "None",                 0},
    {OSK_SHRINE_AKATOSH,  "Blessing of Akatosh",  OSK_SHRINE_SPEL_AKATOSH},
    {OSK_SHRINE_ARKAY,    "Blessing of Arkay",    OSK_SHRINE_SPEL_ARKAY},
    {OSK_SHRINE_DIBELLA,  "Blessing of Dibella",  OSK_SHRINE_SPEL_DIBELLA},
    {OSK_SHRINE_JULIANOS, "Blessing of Julianos", OSK_SHRINE_SPEL_JULIANOS},
    {OSK_SHRINE_KYNARETH, "Blessing of Kynareth", OSK_SHRINE_SPEL_KYNARETH},
    {OSK_SHRINE_MARA,     "Blessing of Mara",     OSK_SHRINE_SPEL_MARA},
    {OSK_SHRINE_STENDARR, "Blessing of Stendarr", OSK_SHRINE_SPEL_STENDARR},
    {OSK_SHRINE_TALOS,    "Blessing of Talos",    OSK_SHRINE_SPEL_TALOS},
    {OSK_SHRINE_ZENITHAR, "Blessing of Zenithar", OSK_SHRINE_SPEL_ZENITHAR},
};

static const OskDiseaseInfo kDiseases[OSK_DISEASE_COUNT] = {
    {OSK_DISEASE_ROCKJOINT,           "Rockjoint",           OSK_DISEASE_SPEL_ROCKJOINT},
    {OSK_DISEASE_WITBANE,             "Witbane",             OSK_DISEASE_SPEL_WITBANE},
    {OSK_DISEASE_ATAXIA,              "Ataxia",              OSK_DISEASE_SPEL_ATAXIA},
    {OSK_DISEASE_BONE_BREAK_FEVER,    "Bone Break Fever",    OSK_DISEASE_SPEL_BONE_BREAK_FEVER},
    {OSK_DISEASE_BRAIN_ROT,           "Brain Rot",           OSK_DISEASE_SPEL_BRAIN_ROT},
    {OSK_DISEASE_RATTLES,             "Rattles",             OSK_DISEASE_SPEL_RATTLES},
    {OSK_DISEASE_SANGUINARE_VAMPIRIS, "Sanguinare Vampiris", OSK_DISEASE_SPEL_SANGUINARE},
};

static int finite_in(f32 v, f32 lo, f32 hi) { return v == v && v >= lo && v <= hi; }
static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

/* SPELs that are the same disease under another form: the trap variants */
static const struct { u32 form; u8 id; } kDiseaseAlias[] = {
    {0x0010A24Au, OSK_DISEASE_ATAXIA},    {0x0010A24Cu, OSK_DISEASE_BONE_BREAK_FEVER}, {0x0010A24Du, OSK_DISEASE_BRAIN_ROT},
    {0x0010A24Eu, OSK_DISEASE_RATTLES},   {0x0010A24Fu, OSK_DISEASE_ROCKJOINT},        {0x0010A250u, OSK_DISEASE_WITBANE},
};
static struct { OskDiseaseDef def[OSK_DISEASE_MAX_DEFS]; u32 count; } g_defs;

#define PB(p) (1u << (p))
static const OskFormPerkInfo kWolfPerks[OSK_WP_COUNT] = { /* [DLC, UESP Skyrim:Beast Form] */
    {"Bestial Strength", "Do 25% more damage as a werewolf.", 0x59A4u, 0},
    {"Bestial Strength", "Do 50% more damage as a werewolf.", 0x7A3Fu, PB(OSK_WP_BESTIAL_STRENGTH_1)},
    {"Bestial Strength", "Do 75% more damage as a werewolf.", 0x11CFAu, PB(OSK_WP_BESTIAL_STRENGTH_2)},
    {"Bestial Strength", "Do 100% more damage as a werewolf.", 0x11CFBu, PB(OSK_WP_BESTIAL_STRENGTH_3)},
    {"Animal Vigor", "100 point bonus to health and stamina in beast form.", 0x59A5u, PB(OSK_WP_BESTIAL_STRENGTH_1)},
    {"Gorging", "Feeding heals twice as much health.", 0x59A7u, PB(OSK_WP_ANIMAL_VIGOR)},
    {"Savage Feeding", "Able to feed off most dead creatures, for half the extended time.", 0x59A6u, PB(OSK_WP_GORGING)},
    {"Totem of Ice Brothers", "Totem of Brotherhood howl calls Ice Wolves.", 0x59AAu, PB(OSK_WP_BESTIAL_STRENGTH_1)},
    {"Totem of the Moon", "Totem of Brotherhood howl calls werewolves.", 0x59ABu, PB(OSK_WP_TOTEM_ICE_BROTHERS)},
    {"Totem of Terror", "Howl of Terror affects even higher level creatures.", 0x59A8u, PB(OSK_WP_BESTIAL_STRENGTH_1)},
    {"Totem of the Predator", "Totem of the Hunt howl has extended range, and shows whether the targets are in combat.", 0x59A9u,
     PB(OSK_WP_BESTIAL_STRENGTH_1)},
};
static const OskFormPerkInfo kLordPerks[OSK_LP_COUNT] = { /* [DLC, UESP Skyrim:Vampire Lord] */
    {"Power of the Grave", "50 point bonus to health, magicka and stamina as Vampire Lord.", 0x5998u, 0},
    {"Blood Healing", "Killing a person with a power attack bite restores all your health.", 0x5994u, PB(OSK_LP_POWER_OF_THE_GRAVE)},
    {"Unearthly Will", "Night Powers and Blood Magic cost 33% less.", 0x5995u, PB(OSK_LP_POWER_OF_THE_GRAVE)},
    {"Poison Talons", "Melee attacks do 20 points of poison damage.", 0x5996u, PB(OSK_LP_BLOOD_HEALING) | PB(OSK_LP_UNEARTHLY_WILL)},
    {"Night Cloak", "In combat you are surrounded by a cloud of bats that feed on enemies within melee range.", 0x5997u,
     PB(OSK_LP_POISON_TALONS)},
    {"Detect All Creatures", "Night Power: Detect all creatures, even Dwarven Automatons.", 0x599Bu, PB(OSK_LP_POWER_OF_THE_GRAVE)},
    {"Mist Form", "Night Power: Transform into an invulnerable mist, while health, magicka, and stamina regenerate.", 0x599Cu,
     PB(OSK_LP_DETECT_ALL)},
    {"Supernatural Reflexes", "Night Power: Everything slows down while you move faster.", 0x599Eu, PB(OSK_LP_MIST_FORM)},
    {"Vampiric Grip", "Blood Magic: Can pull a creature to you from a distance, and do choking damage once it's close.", 0x599Au,
     PB(OSK_LP_POWER_OF_THE_GRAVE)},
    {"Summon Gargoyle", "Blood Magic: Can conjure a gargoyle to fight for you.", 0x16908u, PB(OSK_LP_VAMPIRIC_GRIP)},
    {"Corpse Curse", "Blood Magic: Target is paralyzed.", 0x8A70u, PB(OSK_LP_SUMMON_GARGOYLE)},
};
/* "Vampire Claws", Raise Dead and Vampiric Drain by level 1, 11, 16, 21, 26, 31, 36, 41, 46 [DLC, UESP] */
static const OskLordTier kLordTier[9] = {
    {0.f, 50.f, 40.f, 0.f, 100.f, 8.f, 15.f, 50.f},       {5.f, 75.f, 60.f, 10.f, 125.f, 16.f, 17.5f, 70.f},
    {10.f, 100.f, 80.f, 20.f, 150.f, 16.f, 17.5f, 70.f},  {15.f, 125.f, 100.f, 30.f, 175.f, 24.f, 20.f, 90.f},
    {20.f, 150.f, 120.f, 40.f, 200.f, 24.f, 20.f, 90.f},  {25.f, 175.f, 150.f, 50.f, 225.f, 30.f, 22.5f, 120.f},
    {30.f, 200.f, 160.f, 60.f, 250.f, 30.f, 22.5f, 120.f}, {35.f, 225.f, 180.f, 80.f, 275.f, 36.f, 25.f, 150.f},
    {40.f, 250.f, 200.f, 100.f, 300.f, 36.f, 25.f, 150.f},
};
/* Costs other than the Bats' 25 and the durations of Mist Form, Reflexes and Corpse Curse: [ASSUMED], no source here. */
static const OskLordPowerInfo kLordPower[OSK_VLP_COUNT] = {
    {"Vampiric Drain", OSK_MGEF_ARCH_ABSORB, 0, -1, 0, 0.f, 15.f, 1.f},
    {"Raise Dead", OSK_MGEF_ARCH_REANIMATE, 0, -1, 0, 75.f, 8.f, 60.f},
    {"Vampiric Grip", OSK_MGEF_ARCH_GRAB_ACTOR, 0, OSK_LP_VAMPIRIC_GRIP, 0, 25.f, 20.f, 0.f},
    {"Summon Gargoyle", OSK_MGEF_ARCH_SUMMON, 0, OSK_LP_SUMMON_GARGOYLE, 0, 150.f, 0.f, 60.f},
    {"Corpse Curse", OSK_MGEF_ARCH_PARALYSIS, 0, OSK_LP_CORPSE_CURSE, 0, 100.f, 0.f, 10.f},
    {"Bats", OSK_MGEF_ARCH_ETHEREALIZE, 1, -1, 0, OSK_VL_BATS_COST, 0.f, OSK_VL_BATS_S},
    {"Mist Form", OSK_MGEF_ARCH_ETHEREALIZE, 1, OSK_LP_MIST_FORM, 0, 50.f, 0.f, 10.f},
    {"Supernatural Reflexes", OSK_MGEF_ARCH_SLOW_TIME, 1, OSK_LP_SUPERNATURAL_REFLEXES, 0, 50.f, 0.5f, 10.f},
    {"Detect All Creatures", OSK_MGEF_ARCH_DETECT_LIFE, 1, OSK_LP_DETECT_ALL, 0, 25.f, 100.f, 10.f},
};

const OskStoneInfo *osk_blessings_stone_info(OskStandingStone stone) {
    if ((u32)stone >= (u32)OSK_STONE_COUNT) return &kStones[OSK_STONE_NONE];
    return &kStones[stone];
}

OskStandingStone osk_blessings_stone_from_form(u32 form_id) {
    if (!form_id) return OSK_STONE_NONE;
    for (int i = 1; i < OSK_STONE_COUNT; i++) {
        if (kStones[i].ability_form == form_id || kStones[i].perk_form == form_id || kStones[i].power_form == form_id)
            return kStones[i].id;
    }
    return OSK_STONE_NONE;
}

const OskShrineInfo *osk_blessings_shrine_info(OskShrineDivine shrine) {
    if ((u32)shrine >= (u32)OSK_SHRINE_COUNT) return &kShrines[OSK_SHRINE_NONE];
    return &kShrines[shrine];
}

OskShrineDivine osk_blessings_shrine_from_form(u32 form_id) {
    if (!form_id) return OSK_SHRINE_NONE;
    for (int i = 1; i < OSK_SHRINE_COUNT; i++)
        if (kShrines[i].spell_form == form_id) return kShrines[i].id;
    return OSK_SHRINE_NONE;
}

const OskDiseaseInfo *osk_blessings_disease_info(OskDisease disease) {
    if ((u32)disease >= (u32)OSK_DISEASE_COUNT) return NULL;
    return &kDiseases[disease];
}

void osk_blessings_init(OskBlessings *b) {
    if (!b) return;
    memset(b, 0, sizeof *b);
}

int osk_blessings_has_stone(const OskBlessings *b, OskStandingStone stone) {
    if (!b || stone <= OSK_STONE_NONE || stone >= OSK_STONE_COUNT) return 0;
    if (b->active_stone == (u8)stone) return 1;
    if (b->aetherial_crown_equipped && b->crown_stone == (u8)stone) return 1;
    return 0;
}

int osk_blessings_activate_stone(OskBlessings *b, OskStandingStone stone) {
    if (!b || stone <= OSK_STONE_NONE || stone >= OSK_STONE_COUNT) return 0;
    const u16 bit = (u16)(1u << (unsigned)stone);
    const int newly_discovered = (b->stones_discovered_mask & bit) == 0;
    b->stones_discovered_mask |= bit;

    if (b->active_stone != (u8)stone) {
        if (b->aetherial_crown_equipped && b->active_stone != OSK_STONE_NONE) {
            /* Aetherial Crown stores the previously active stone in its second slot. */
            b->crown_stone = b->active_stone, b->crown_k = b->stone_k;
        }
        b->active_stone = (u8)stone, b->stone_k = 0.f;
        if (b->crown_stone == b->active_stone) b->crown_stone = OSK_STONE_NONE;
    }

    /* Lover Stone is mutually exclusive with Rested sleep bonuses. */
    if (osk_blessings_has_stone(b, OSK_STONE_LOVER)) {
        b->rested_tier = OSK_SKILL_RESTED_NONE;
        b->rested_hours_left = 0.f;
    }
    b->rev++;
    return newly_discovered;
}

void osk_blessings_set_aetherial_crown(OskBlessings *b, int equipped) {
    if (!b) return;
    b->aetherial_crown_equipped = (u8)(equipped ? 1 : 0);
    if (b->aetherial_crown_equipped && b->crown_stone == b->active_stone) b->crown_stone = OSK_STONE_NONE;
    if (osk_blessings_has_stone(b, OSK_STONE_LOVER)) {
        b->rested_tier = OSK_SKILL_RESTED_NONE;
        b->rested_hours_left = 0.f;
    }
    b->rev++;
}

OskDisease osk_blessings_disease_from_form(u32 form) {
    if (!form) return OSK_DISEASE_COUNT;
    for (int i = 0; i < OSK_DISEASE_COUNT; i++)
        if (kDiseases[i].spell_form == form) return kDiseases[i].id;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(kDiseaseAlias); i++)
        if (kDiseaseAlias[i].form == form) return (OskDisease)kDiseaseAlias[i].id;
    return OSK_DISEASE_COUNT;
}

f32 osk_blessings_disease_chance(OskDisease d) {
    switch (d) {
    case OSK_DISEASE_ATAXIA: case OSK_DISEASE_ROCKJOINT: return 2.f;
    case OSK_DISEASE_RATTLES: case OSK_DISEASE_WITBANE: case OSK_DISEASE_BONE_BREAK_FEVER: return 5.f;
    case OSK_DISEASE_BRAIN_ROT: case OSK_DISEASE_SANGUINARE_VAMPIRIS: return 10.f;
    default: return 0.f;
    }
}

int osk_blessings_owns_spell(u32 f) {
    if (!f) return 0;
    if (osk_blessings_stone_from_form(f) != OSK_STONE_NONE || osk_blessings_shrine_from_form(f) != OSK_SHRINE_NONE ||
        osk_blessings_disease_from_form(f) != OSK_DISEASE_COUNT)
        return 1;
    static const u32 k[] = {
        OSK_VAMP_AB_CHAMPION, OSK_VAMP_AB_NIGHTSTALKER, OSK_VAMP_AB_RESIST_DISEASE, OSK_VAMP_AB_RESIST_POISON,
        0x0002E1C3u, 0x000ED099u, 0x000ED09Du, 0x000ED09Eu, /* Resist Frost by stage */
        0x0010F1EBu, 0x0010F1EAu, 0x0010F1E9u, 0x0010F1E8u, /* Weakness to Fire */
        0x000C1E8Bu, 0x000ED09Au, 0x000ED09Bu, 0x000ED09Cu, /* Weakness to Sunlight */
        OSK_LYCAN_AB_WEREWOLF,
    };
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (k[i] == f) return 1;
    return 0;
}

static int immune(const OskBlessings *b) { return b->vampire_stage > 0 || b->is_werewolf; }

static int custom_at(const OskBlessings *b, u32 form) {
    for (u32 i = 0; i < b->custom_count && i < OSK_DISEASE_MAX_ACTIVE; i++)
        if (b->custom[i].spell_form == form) return (int)i;
    return -1;
}
static void custom_remove(OskBlessings *b, u32 i) {
    b->custom_count--;
    if (i < b->custom_count) memmove(&b->custom[i], &b->custom[i + 1], (b->custom_count - i) * sizeof b->custom[0]);
    memset(&b->custom[b->custom_count], 0, sizeof b->custom[0]);
}
static void clear_diseases(OskBlessings *b) {
    b->disease_mask = 0;
    b->sanguinare_hours = 0.f;
    if (b->custom_count) memset(b->custom, 0, sizeof b->custom);
    b->custom_count = 0;
}
/* Skyrim: 100 - resistance percent of the attacks that carry a disease pass it on. */
static int caught(f32 resist_pct, f32 roll_01) {
    if (resist_pct != resist_pct) resist_pct = 0.f;
    if (roll_01 != roll_01) roll_01 = 1.f;
    const f32 res = clampf(resist_pct, 0.f, 100.f);
    return res < 100.f && roll_01 < (100.f - res) * 0.01f;
}

int osk_blessings_cure_diseases(OskBlessings *b) {
    if (!b) return 0;
    const int cured = (int)osk_blessings_disease_count(b);
    clear_diseases(b);
    if (cured > 0) {
        b->events |= OSK_BEV_DISEASE_CURED;
        b->rev++;
    }
    return cured;
}

int osk_blessings_disease_register(const OskDiseaseDef *d) {
    if (!d || !d->spell_form || d->payload_count > OSK_DISEASE_MAX_PAYLOAD) return 0;
    if (osk_blessings_disease_from_form(d->spell_form) != OSK_DISEASE_COUNT) return 0;
    if (!finite_in(d->incubation_h, 0.f, 1e6f) || !finite_in(d->duration_h, 0.f, 1e6f)) return 0;
    for (u32 i = 0; i < d->payload_count; i++)
        if (!finite_in(d->payload[i].delta, -1e6f, 1e6f)) return 0;
    u32 i = 0;
    while (i < g_defs.count && g_defs.def[i].spell_form != d->spell_form) i++;
    if (i >= OSK_DISEASE_MAX_DEFS) return 0;
    if (i == g_defs.count) g_defs.count++;
    g_defs.def[i] = *d;
    g_defs.def[i].name[sizeof d->name - 1] = 0;
    return 1;
}
const OskDiseaseDef *osk_blessings_disease_def(u32 form) {
    for (u32 i = 0; i < g_defs.count; i++)
        if (g_defs.def[i].spell_form == form) return &g_defs.def[i];
    return NULL;
}
void osk_blessings_disease_clear_defs(void) { memset(&g_defs, 0, sizeof g_defs); }

int osk_blessings_disease_load(u32 form, OskDiseaseDef *out) {
    if (!out || !form) return 0;
    memset(out, 0, sizeof *out);
    OskRecLookup sp, mg, st;
    OskRecSpel r;
    if (!osk_rec_lookup_open(&sp, OSK_FOURCC('S', 'P', 'E', 'L'))) return 0;
    int ok = osk_rec_lookup_row(&sp, form, &r, sizeof r) && r.type == OSK_SPEL_DISEASE;
    if (ok && osk_rec_lookup_open(&mg, OSK_FOURCC('M', 'G', 'E', 'F'))) {
        u32 e[8 * 4];
        const u32 n = osk_rec_lookup_list(&sp, r.effects, 4, e, 8);
        out->spell_form = form;
        for (u32 i = 0; i < n; i++) {
            OskRecMgef m;
            f32 mag;
            if (!osk_rec_lookup_row(&mg, e[i * 4], &m, sizeof m)) continue;
            memcpy(&mag, &e[i * 4 + 1], 4);
            if (e[i * 4] == MGEF_SANGUINARE) {
                out->becomes_vampire = 1;
                out->incubation_h = OSK_VAMP_INCUBATION_H;
            }
            const f32 sign = (m.flags & OSK_MGEF_F_DETRIMENTAL) ? -1.f : 1.f;
            const int dual = m.archetype == OSK_MGEF_ARCH_DUAL_VALUE_MOD;
            if (m.archetype != OSK_MGEF_ARCH_VALUE_MOD && m.archetype != OSK_MGEF_ARCH_PEAK_VALUE_MOD && !dual) continue;
            if (m.actor_value >= 0 && out->payload_count < OSK_DISEASE_MAX_PAYLOAD) {
                OskDiseasePayload *p = &out->payload[out->payload_count++];
                p->av = (s16)m.actor_value;
                p->delta = sign * mag;
            }
            if (dual && m.second_av >= 0 && out->payload_count < OSK_DISEASE_MAX_PAYLOAD) {
                OskDiseasePayload *p = &out->payload[out->payload_count++];
                p->av = (s16)m.second_av;
                p->delta = sign * mag * m.second_av_weight;
            }
        }
        osk_rec_lookup_close(&mg);
        if (r.name && osk_rec_lookup_open(&st, OSK_FOURCC('S', 'T', 'R', 'P'))) {
            osk_rec_lookup_str(&st, r.name, out->name, sizeof out->name);
            osk_rec_lookup_close(&st);
        }
    } else {
        ok = 0;
    }
    osk_rec_lookup_close(&sp);
    return ok;
}

int osk_blessings_contract(OskBlessings *b, const OskDiseaseDef *d, f32 resist_pct, f32 roll_01) {
    if (!b || !d || !d->spell_form || d->payload_count > OSK_DISEASE_MAX_PAYLOAD) return 0;
    const OskDisease known = osk_blessings_disease_from_form(d->spell_form);
    if (known != OSK_DISEASE_COUNT) return osk_blessings_contract_disease(b, known, resist_pct, roll_01);
    if (immune(b) || custom_at(b, d->spell_form) >= 0 || b->custom_count >= OSK_DISEASE_MAX_ACTIVE) return 0;
    if (d->becomes_vampire && osk_blessings_has_disease(b, OSK_DISEASE_SANGUINARE_VAMPIRIS)) return 0;
    if (!caught(resist_pct, roll_01)) return 0;
    OskDiseaseActive *a = &b->custom[b->custom_count++];
    memset(a, 0, sizeof *a);
    a->spell_form = d->spell_form;
    a->incubation_h = d->incubation_h;
    a->duration_h = d->duration_h;
    a->becomes_form = d->becomes_form;
    a->becomes_vampire = d->becomes_vampire;
    a->payload_count = d->payload_count;
    memcpy(a->payload, d->payload, sizeof a->payload);
    b->diseases_contracted++;
    osk_stat_add("Diseases Contracted", 1);
    b->events |= OSK_BEV_DISEASE_GAINED;
    b->rev++;
    return 1;
}

int osk_blessings_contract_form(OskBlessings *b, u32 form, f32 resist_pct, f32 roll_01) {
    if (!b || !form) return 0;
    const OskDisease known = osk_blessings_disease_from_form(form);
    if (known != OSK_DISEASE_COUNT) return osk_blessings_contract_disease(b, known, resist_pct, roll_01);
    if (immune(b) || custom_at(b, form) >= 0 || !caught(resist_pct, roll_01)) return 0;
    const OskDiseaseDef *d = osk_blessings_disease_def(form);
    OskDiseaseDef tmp;
    if (!d) {
        if (!osk_blessings_disease_load(form, &tmp)) return 0;
        osk_blessings_disease_register(&tmp);
        d = &tmp;
    }
    return osk_blessings_contract(b, d, 0.f, 0.f);
}

int osk_blessings_has_disease_form(const OskBlessings *b, u32 form) {
    if (!b || !form) return 0;
    const OskDisease known = osk_blessings_disease_from_form(form);
    return known != OSK_DISEASE_COUNT ? osk_blessings_has_disease(b, known) : custom_at(b, form) >= 0;
}

int osk_blessings_cure_disease_form(OskBlessings *b, u32 form) {
    if (!osk_blessings_has_disease_form(b, form)) return 0;
    const OskDisease known = osk_blessings_disease_from_form(form);
    if (known != OSK_DISEASE_COUNT) {
        b->disease_mask &= ~(1u << (unsigned)known);
        if (known == OSK_DISEASE_SANGUINARE_VAMPIRIS) b->sanguinare_hours = 0.f;
    } else {
        custom_remove(b, (u32)custom_at(b, form));
    }
    b->events |= OSK_BEV_DISEASE_CURED;
    b->rev++;
    return 1;
}

u32 osk_blessings_disease_count(const OskBlessings *b) {
    if (!b) return 0;
    u32 n = b->custom_count;
    for (u32 m = b->disease_mask; m; m &= m - 1u) n++;
    return n;
}

int osk_blessings_disease_at(const OskBlessings *b, u32 i, u32 *form, f32 *hours) {
    if (!b) return 0;
    for (u32 k = 0; k < OSK_DISEASE_COUNT; k++) {
        if (!(b->disease_mask & (1u << k))) continue;
        if (i-- == 0) {
            if (form) *form = kDiseases[k].spell_form;
            if (hours) *hours = k == OSK_DISEASE_SANGUINARE_VAMPIRIS ? b->sanguinare_hours : 0.f;
            return 1;
        }
    }
    if (i >= b->custom_count) return 0;
    if (form) *form = b->custom[i].spell_form;
    if (hours) *hours = b->custom[i].hours;
    return 1;
}

f32 osk_blessings_disease_av(const OskBlessings *b, int av) {
    static const struct { u8 id; s16 av; f32 delta; } k[] = { /* Skyrim.esm payloads of the built-in ones */
        {OSK_DISEASE_ROCKJOINT, 96, -25.f}, {OSK_DISEASE_ROCKJOINT, 97, -25.f}, {OSK_DISEASE_WITBANE, 28, -0.5f},
        {OSK_DISEASE_RATTLES, 29, -2.5f}, {OSK_DISEASE_ATAXIA, 104, -25.f}, {OSK_DISEASE_ATAXIA, 103, -25.f},
        {OSK_DISEASE_BONE_BREAK_FEVER, 26, -25.f}, {OSK_DISEASE_BRAIN_ROT, 25, -25.f},
        {OSK_DISEASE_SANGUINARE_VAMPIRIS, 24, -25.f},
    };
    f32 v = 0.f;
    if (!b) return 0.f;
    if (b->disease_mask)
        for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
            if (k[i].av == av && (b->disease_mask & (1u << k[i].id))) v += k[i].delta;
    for (u32 i = 0; i < b->custom_count; i++)
        for (u32 j = 0; j < b->custom[i].payload_count; j++)
            if (b->custom[i].payload[j].av == av) v += b->custom[i].payload[j].delta;
    return v;
}

u32 osk_blessings_take_events(OskBlessings *b) {
    if (!b) return 0;
    const u32 e = b->events;
    b->events = 0;
    return e;
}

void osk_blessings_set_dawnguard(OskBlessings *b, int on) {
    if (!b || b->dawnguard == (u8)(on != 0)) return;
    b->dawnguard = (u8)(on != 0);
    b->rev++;
}

int osk_blessings_activate_shrine(OskBlessings *b, OskShrineDivine shrine) {
    if (!b || shrine <= OSK_SHRINE_NONE || shrine >= OSK_SHRINE_COUNT) return 0;
    const int cured = osk_blessings_cure_diseases(b);
    b->active_shrine = (u8)shrine;
    b->shrine_time_left_s = OSK_SHRINE_DURATION_S, b->shrine_k = 0.f;
    b->rev++;
    return cured;
}

int osk_blessings_has_disease(const OskBlessings *b, OskDisease disease) {
    if (!b || (u32)disease >= (u32)OSK_DISEASE_COUNT) return 0;
    return (b->disease_mask & (1u << (unsigned)disease)) != 0;
}

int osk_blessings_contract_disease(OskBlessings *b, OskDisease disease, f32 disease_resist_pct, f32 roll_01) {
    if (!b || (u32)disease >= (u32)OSK_DISEASE_COUNT) return 0;
    if (immune(b) || osk_blessings_has_disease(b, disease)) return 0; /* vampires and werewolves resist disease 100% */
    if (!caught(disease_resist_pct, roll_01)) return 0;

    b->disease_mask |= (1u << (unsigned)disease);
    if (disease == OSK_DISEASE_SANGUINARE_VAMPIRIS) b->sanguinare_hours = 0.f;
    b->diseases_contracted++;
    osk_stat_add("Diseases Contracted", 1);
    b->events |= OSK_BEV_DISEASE_GAINED;
    b->rev++;
    return 1;
}

static void become_vampire(OskBlessings *b, u32 stage, f32 hours_unfed) {
    clear_diseases(b); /* 100% disease resistance from here on */
    b->vampire_stage = (u8)stage;
    b->vampire_hours_unfed = hours_unfed;
    b->affliction_hours = 0.f;
    b->events |= OSK_BEV_VAMPIRE_TURNED | OSK_BEV_VAMPIRE_STAGE;
    b->rev++;
}

int osk_blessings_vampire_infect(OskBlessings *b, u32 stage) {
    if (!b || stage < 1u || stage > 4u || b->vampire_stage > 0) return 0;
    if (b->is_werewolf) osk_blessings_set_werewolf(b, 0);
    become_vampire(b, stage, (f32)(stage - 1u) * OSK_VAMP_STAGE_STEP_H);
    return 1;
}

void osk_blessings_set_scripted(OskBlessings *b, int on) { if (b) b->scripted = (u8)(on != 0); }
void osk_blessings_vampire_follow(OskBlessings *b, u32 stage) {
    if (!b || stage > 4u || stage == b->vampire_stage) return;
    if (!b->vampire_stage) { become_vampire(b, stage, 0.f); return; }
    if (!stage) osk_blessings_lord_end(b);
    b->vampire_stage = (u8)stage;
    b->vampire_hours_unfed = 0.f;
    b->events |= stage ? OSK_BEV_VAMPIRE_STAGE : OSK_BEV_VAMPIRE_CURED;
    b->rev++;
}
int osk_blessings_lose_disease(OskBlessings *b, OskDisease disease) {
    if (!osk_blessings_has_disease(b, disease)) return 0;
    b->disease_mask &= ~(1u << (unsigned)disease);
    if (disease == OSK_DISEASE_SANGUINARE_VAMPIRIS) b->sanguinare_hours = 0.f;
    b->events |= OSK_BEV_DISEASE_CURED;
    b->rev++;
    return 1;
}

int osk_blessings_vampire_can_feed(const OskBlessings *b, int is_person, int sleeping, int seduced, int in_combat) {
    return b && b->vampire_stage > 0 && !b->lord_active && is_person && !in_combat && (sleeping || seduced);
}

int osk_blessings_vampire_feed(OskBlessings *b) {
    if (!b || b->vampire_stage == 0) return 0;
    if (b->vampire_stage != 1) b->events |= OSK_BEV_VAMPIRE_STAGE;
    b->vampire_stage = 1;
    b->vampire_hours_unfed = 0.f;
    b->vampire_feeds++;
    osk_stat_add("Necks Bitten", 1);
    b->rev++;
    return 1;
}

int osk_blessings_cure_vampirism(OskBlessings *b) {
    if (!b) return 0;
    const int was = b->vampire_stage > 0;
    if (was) osk_blessings_lord_end(b);
    const int had = was || osk_blessings_has_disease(b, OSK_DISEASE_SANGUINARE_VAMPIRIS);
    b->vampire_stage = 0;
    b->vampire_hours_unfed = 0.f;
    b->disease_mask &= ~(1u << (unsigned)OSK_DISEASE_SANGUINARE_VAMPIRIS);
    b->sanguinare_hours = 0.f;
    for (u32 i = b->custom_count; i-- > 0;)
        if (b->custom[i].becomes_vampire) custom_remove(b, i);
    if (was) {
        osk_stat_add("Vampirism Cures", 1);
        b->events |= OSK_BEV_VAMPIRE_CURED;
    }
    if (had) b->rev++;
    return had ? 1 : 0;
}

void osk_blessings_set_werewolf(OskBlessings *b, int enabled) {
    if (!b) return;
    if (!enabled) osk_blessings_beast_form_end(b);
    if ((b->is_werewolf != 0) != (enabled != 0)) b->affliction_hours = 0.f;
    b->is_werewolf = (u8)(enabled ? 1 : 0);
    if (b->is_werewolf) {
        /* Beast Blood cures vampirism and every disease, and blocks sleep bonuses. */
        osk_blessings_lord_end(b);
        if (b->vampire_stage) b->events |= OSK_BEV_VAMPIRE_CURED;
        b->vampire_stage = 0;
        b->vampire_hours_unfed = 0.f;
        clear_diseases(b);
        b->rested_tier = OSK_SKILL_RESTED_NONE;
        b->rested_hours_left = 0.f;
    }
    b->rev++;
}

void osk_blessings_set_player(OskBlessings *b, u32 level, int in_combat, int hold_revert) {
    if (!b) return;
    b->in_combat = (u8)(in_combat != 0);
    b->hold_revert = (u8)(hold_revert != 0);
    if (b->player_level != level) {
        b->player_level = level;
        b->rev++;
    }
}

f32 osk_blessings_beast_claw_bonus(u32 level) {
    static const struct { u8 to, bonus; } k[] = {{10, 0}, {15, 5}, {20, 15}, {25, 25}, {30, 30}, {35, 35}, {40, 40}, {45, 50}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k); i++)
        if (level <= k[i].to) return (f32)k[i].bonus;
    return 60.f;
}

f32 osk_blessings_revert_health(f32 health, f32 max_health) {
    f32 h = health < OSK_BEAST_REVERT_HEALTH ? OSK_BEAST_REVERT_HEALTH : health;
    return max_health > 0.f && h > max_health ? max_health : h;
}

int osk_blessings_beast_form_start(OskBlessings *b) {
    if (!b || !b->is_werewolf || b->beast_form_active) return 0;
    b->beast_form_active = 1;
    b->beast_form_time_left_s = OSK_BEAST_FORM_BASE_S;
    b->beast_warned = 0;
    b->beast_transformations++;
    osk_stat_add("Werewolf Transformations", 1);
    b->events |= OSK_BEV_BEAST_START;
    b->rev++;
    return 1;
}

int osk_blessings_beast_form_feed(OskBlessings *b) { return osk_blessings_beast_feed_corpse(b, 1, 0, NULL); }

u32 osk_blessings_form_perk_cost(u32 earned) {
    return earned < OSK_FORM_PERK_COUNT ? OSK_FORM_PERK_FIRST + OSK_FORM_PERK_STEP * earned : 0u;
}
/* One feeding or kill: returns 1 when it earned a perk point. */
static int form_xp(u16 *xp, u16 *earned, u16 *points) {
    const u32 need = osk_blessings_form_perk_cost(*earned);
    if (!need) return 0;
    if (++*xp < need) return 0;
    *xp = 0;
    ++*earned;
    ++*points;
    return 1;
}

u32 osk_blessings_old_meals(OskBlessings *b) {
    u32 n = b->wolf_feed_xp;
    for (u32 i = 0; i < b->wolf_earned; i++) n += osk_blessings_form_perk_cost(i);
    b->wolf_feed_xp = b->wolf_earned = b->wolf_points = 0;
    return n;
}

int osk_blessings_beast_feed_corpse(OskBlessings *b, int is_person, int is_edible_creature, f32 *heal) {
    if (heal) *heal = 0.f;
    if (!b || !b->beast_form_active) return 0;
    if (!is_person && !(is_edible_creature && osk_blessings_has_wolf_perk(b, OSK_WP_SAVAGE_FEEDING))) return 0;
    b->beast_form_time_left_s += is_person ? OSK_BEAST_FORM_FEED_S : OSK_BEAST_FORM_FEED_S * 0.5f;
    if (b->beast_form_time_left_s > OSK_BEAST_FORM_WARN_S) b->beast_warned = 0;
    if (heal) *heal = OSK_BEAST_FEED_HEALTH * (osk_blessings_has_wolf_perk(b, OSK_WP_GORGING) ? 2.f : 1.f);
    if (form_xp(&b->wolf_feed_xp, &b->wolf_earned, &b->wolf_points)) b->events |= OSK_BEV_WOLF_PERK;
    b->rev++;
    return 1;
}

void osk_blessings_beast_form_end(OskBlessings *b) {
    if (!b || !b->beast_form_active) return;
    b->beast_form_active = 0;
    b->beast_form_time_left_s = 0.f;
    b->events |= OSK_BEV_BEAST_END;
    b->rev++;
}

int osk_blessings_set_howl(OskBlessings *b, OskHowl howl) {
    if (!b || !b->is_werewolf || (u32)howl >= (u32)OSK_HOWL_COUNT) return 0;
    b->howl = (u8)howl;
    b->rev++;
    return 1;
}

void osk_blessings_howl(const OskBlessings *b, OskHowlInfo *out) {
    memset(out, 0, sizeof *out);
    if (!b) return;
    switch ((OskHowl)b->howl) { /* word spells 0xCF791.. / 0xCE217 / 0xCF79D; the perks reach the stronger words */
    case OSK_HOWL_HUNT: {
        const int far_ = osk_blessings_has_wolf_perk(b, OSK_WP_TOTEM_PREDATOR);
        out->name = "Totem of the Hunt";
        out->shout_form = OSK_LYCAN_HOWL_HUNT;
        out->spell_form = OSK_LYCAN_HOWL_HUNT_SPEL;
        out->radius_ft = far_ ? 300.f : 100.f;
        out->duration = far_ ? 180.f : 60.f;
        out->detect = 1;
        out->shows_state = (u8)far_;
        break;
    }
    case OSK_HOWL_BROTHERHOOD:
        out->name = "Totem of Brotherhood";
        out->shout_form = OSK_LYCAN_HOWL_BROTHERHOOD;
        out->spell_form = OSK_LYCAN_HOWL_BROTHERHOOD_SPEL;
        out->duration = 60.f;
        out->summon_count = 2;
        out->summons = osk_blessings_has_wolf_perk(b, OSK_WP_TOTEM_MOON) ? 2 : osk_blessings_has_wolf_perk(b, OSK_WP_TOTEM_ICE_BROTHERS) ? 1 : 0;
        break;
    default: {
        const int strong = osk_blessings_has_wolf_perk(b, OSK_WP_TOTEM_TERROR);
        out->name = "Howl of Terror";
        out->shout_form = OSK_LYCAN_HOWL_TERROR;
        out->spell_form = OSK_LYCAN_HOWL_TERROR_SPEL;
        out->max_level = strong ? 40.f : 25.f; /* 25: the record; 40 with the Dawnguard perk is [ASSUMED] */
        out->radius_ft = 75.f;
        out->duration = 30.f;
        out->fear = 1;
        break;
    }
    }
}

/* ---- Vampire Lord */
void osk_blessings_set_vampire_lord(OskBlessings *b, int enabled) {
    if (!b) return;
    if (!enabled) osk_blessings_lord_end(b);
    if (enabled && !b->vampire_stage) osk_blessings_vampire_infect(b, 1);
    b->is_vampire_lord = (u8)(enabled != 0); /* perks stay when the form is lost and regained */
    b->rev++;
}

int osk_blessings_lord_start(OskBlessings *b) {
    if (!b || !b->is_vampire_lord || !b->vampire_stage || b->lord_active) return 0;
    b->lord_active = 1;
    b->lord_stance = OSK_VL_HOVER;
    b->lord_blood = OSK_VLP_RAISE_DEAD;
    b->lord_night = OSK_VLP_BATS;
    b->lord_transformations++;
    b->events |= OSK_BEV_LORD_START;
    b->rev++;
    return 1;
}

void osk_blessings_lord_end(OskBlessings *b) {
    if (!b || !b->lord_active) return;
    b->lord_active = 0;
    b->lord_stance = OSK_VL_GROUND;
    b->events |= OSK_BEV_LORD_END;
    b->rev++;
}

int osk_blessings_lord_toggle_stance(OskBlessings *b) {
    if (!b || !b->lord_active) return -1;
    b->lord_stance = b->lord_stance == OSK_VL_HOVER ? OSK_VL_GROUND : OSK_VL_HOVER;
    b->events |= OSK_BEV_LORD_STANCE;
    b->rev++;
    return b->lord_stance;
}

const OskLordTier *osk_blessings_lord_tier(u32 level) {
    const u32 i = level <= 10u ? 0u : (level - 6u) / 5u; /* 11-15: 1, 16-20: 2 ... 46+: 8 */
    return &kLordTier[i > 8u ? 8u : i];
}

const OskLordPowerInfo *osk_blessings_lord_power_info(OskLordPower p) {
    return (u32)p < (u32)OSK_VLP_COUNT ? &kLordPower[p] : NULL;
}

int osk_blessings_lord_power(const OskBlessings *b, OskLordPower p, OskLordPowerInfo *out) {
    if (!b || (u32)p >= (u32)OSK_VLP_COUNT) return 0;
    OskLordPowerInfo v = kLordPower[p];
    const OskLordTier *t = osk_blessings_lord_tier(b->player_level);
    if (p == OSK_VLP_DRAIN_LIFE) v.magnitude = t->drain_per_s;
    if (p == OSK_VLP_RAISE_DEAD) v.magnitude = t->raise_level;
    if (p != OSK_VLP_DRAIN_LIFE && osk_blessings_has_lord_perk(b, OSK_LP_UNEARTHLY_WILL)) v.cost *= 0.67f;
    if (out) *out = v;
    if (!b->lord_active || (v.perk >= 0 && !osk_blessings_has_lord_perk(b, (OskLordPerk)v.perk))) return 0;
    return v.night_power || b->lord_stance == OSK_VL_HOVER;
}

int osk_blessings_lord_select(OskBlessings *b, OskLordPower p) {
    if (!b || !b->lord_active || (u32)p >= (u32)OSK_VLP_COUNT || p == OSK_VLP_DRAIN_LIFE) return 0;
    if (kLordPower[p].perk >= 0 && !osk_blessings_has_lord_perk(b, (OskLordPerk)kLordPower[p].perk)) return 0;
    if (kLordPower[p].night_power) b->lord_night = (u8)p;
    else b->lord_blood = (u8)p;
    b->rev++;
    return 1;
}

int osk_blessings_lord_kill(OskBlessings *b, int bite, int is_person, int counts_xp) {
    if (!b || !b->lord_active) return 0;
    if (bite) b->lord_bites++;
    if (counts_xp && form_xp(&b->lord_feed_xp, &b->lord_earned, &b->lord_points)) b->events |= OSK_BEV_LORD_PERK;
    b->rev++;
    return bite && is_person && osk_blessings_has_lord_perk(b, OSK_LP_BLOOD_HEALING);
}

/* ---- perk trees */
const OskFormPerkInfo *osk_blessings_wolf_perk_info(OskWolfPerk p) { return (u32)p < (u32)OSK_WP_COUNT ? &kWolfPerks[p] : NULL; }
const OskFormPerkInfo *osk_blessings_lord_perk_info(OskLordPerk p) { return (u32)p < (u32)OSK_LP_COUNT ? &kLordPerks[p] : NULL; }
int osk_blessings_has_wolf_perk(const OskBlessings *b, OskWolfPerk p) { return b && (u32)p < (u32)OSK_WP_COUNT && (b->wolf_perks >> p & 1u); }
int osk_blessings_has_lord_perk(const OskBlessings *b, OskLordPerk p) { return b && (u32)p < (u32)OSK_LP_COUNT && (b->lord_perks >> p & 1u); }
static int perk_take(OskBlessings *b, const OskFormPerkInfo *t, u32 p, u16 *owned, u16 *points) {
    if (!*points || (*owned >> p & 1u) || (t[p].req_any && !(*owned & t[p].req_any))) return 0;
    *owned |= (u16)(1u << p);
    --*points;
    b->rev++;
    return 1;
}
int osk_blessings_wolf_perk_take(OskBlessings *b, OskWolfPerk p) {
    return b && (u32)p < (u32)OSK_WP_COUNT && perk_take(b, kWolfPerks, (u32)p, &b->wolf_perks, &b->wolf_points);
}
int osk_blessings_lord_perk_take(OskBlessings *b, OskLordPerk p) {
    return b && (u32)p < (u32)OSK_LP_COUNT && perk_take(b, kLordPerks, (u32)p, &b->lord_perks, &b->lord_points);
}

int osk_blessings_on_sleep(OskBlessings *b, int owned_bed, int spouse_present) {
    if (!b) return OSK_SKILL_RESTED_NONE;
    if (b->is_werewolf || osk_blessings_has_stone(b, OSK_STONE_LOVER)) {
        b->rested_tier = OSK_SKILL_RESTED_NONE;
        b->rested_hours_left = 0.f;
        b->rev++;
        return OSK_SKILL_RESTED_NONE;
    }
    int tier = OSK_SKILL_RESTED;
    if (spouse_present) tier = OSK_SKILL_LOVERS_COMFORT;
    else if (owned_bed) tier = OSK_SKILL_WELL_RESTED;
    b->rested_tier = (u8)tier;
    b->rested_hours_left = OSK_RESTED_DURATION_H;
    b->rev++;
    return tier;
}

void osk_blessings_update_real_time(OskBlessings *b, f32 dt_s) {
    if (!b || !(dt_s > 0.f) || dt_s != dt_s) return;
    if (b->active_shrine != OSK_SHRINE_NONE) {
        b->shrine_time_left_s -= dt_s;
        if (b->shrine_time_left_s <= 0.f) {
            b->active_shrine = OSK_SHRINE_NONE;
            b->shrine_time_left_s = 0.f;
            b->rev++;
        }
    }
    if (b->beast_form_active) {
        b->beast_form_time_left_s -= dt_s;
        if (b->beast_form_time_left_s <= 0.f) {
            b->beast_form_time_left_s = 0.f;
            if (!b->hold_revert) osk_blessings_beast_form_end(b);
        } else if (!b->beast_warned && b->beast_form_time_left_s <= OSK_BEAST_FORM_WARN_S) {
            b->beast_warned = 1;
            b->events |= OSK_BEV_BEAST_WARN;
        }
    }
}

void osk_blessings_advance_game_hours(OskBlessings *b, f32 game_hours) {
    if (!b || !(game_hours > 0.f)) return;
    game_hours = osk_f32_in(game_hours, 0.f, 1e6f); /* 114 years */

    /* Sleep rested bonus decays over 8 in-game hours. */
    if (b->rested_tier != OSK_SKILL_RESTED_NONE) {
        b->rested_hours_left -= game_hours;
        if (b->rested_hours_left <= 0.f) {
            b->rested_tier = OSK_SKILL_RESTED_NONE;
            b->rested_hours_left = 0.f;
            b->rev++;
        }
    }

    /* "Days as a Vampire" / "Days as a Werewolf" */
    if (immune(b)) {
        b->affliction_hours += game_hours;
        const u32 days = osk_u32_of(b->affliction_hours / 24.f);
        if (days) {
            b->affliction_hours = fmodf(b->affliction_hours, 24.f);
            if (b->is_werewolf) b->werewolf_days += days, osk_stat_add("Days as a Werewolf", (s32)days);
            else b->vampire_days += days, osk_stat_add("Days as a Vampire", (s32)days);
        }
    }

    /* Incubation and expiry of the other diseases */
    for (u32 i = b->custom_count; i-- > 0;) {
        OskDiseaseActive *a = &b->custom[i];
        a->hours += game_hours;
        if (a->incubation_h > 0.f && a->hours >= a->incubation_h && !b->in_combat) {
            const f32 over = a->hours - a->incubation_h;
            const u32 next = a->becomes_form;
            if (a->becomes_vampire) {
                become_vampire(b, 1, over);
                break; /* every disease is gone; the stage below may already move on */
            }
            custom_remove(b, i);
            b->rev++;
            if (next) osk_blessings_contract_form(b, next, 0.f, 0.f);
        } else if (a->duration_h > 0.f && a->hours >= a->duration_h) {
            custom_remove(b, i);
            b->events |= OSK_BEV_DISEASE_CURED;
            b->rev++;
        }
    }

    if (b->scripted) return;
    /* Sanguinare Vampiris: 72 hours to Stage 1 (the original waits for the end of a fight, then plays the change) */
    if (b->vampire_stage == 0) {
        if (!osk_blessings_has_disease(b, OSK_DISEASE_SANGUINARE_VAMPIRIS)) return;
        b->sanguinare_hours += game_hours;
        if (b->sanguinare_hours < OSK_VAMP_INCUBATION_H || b->in_combat) return;
        become_vampire(b, 1, b->sanguinare_hours - OSK_VAMP_INCUBATION_H);
        game_hours = 0.f;
    }

    /* Hunger: +1 stage a day unfed, up to Stage 4, never in combat. */
    b->vampire_hours_unfed += game_hours;
    if (b->in_combat) return;
    const u32 stage = 1u + (u32)osk_f32_in(b->vampire_hours_unfed / OSK_VAMP_STAGE_STEP_H, 0.f, 3.f);
    if (stage > b->vampire_stage) {
        b->vampire_stage = (u8)stage;
        b->events |= OSK_BEV_VAMPIRE_STAGE;
        b->rev++;
    }
}

/* An active disease's payload on the bonus fields; actor values without one: osk_blessings_disease_av. */
static void apply_av(OskBlessingBonuses *o, int av, f32 d) {
    if (av >= OSK_AV_FIRST_SKILL && av < OSK_AV_FIRST_SKILL + OSK_SKILL_COUNT) {
        o->skill_bonus[av - OSK_AV_FIRST_SKILL] += d;
        return;
    }
    switch (av) {
    case 24: o->health_bonus += d; break;
    case 25: o->magicka_bonus += d; break;
    case 26: o->stamina_bonus += d; break;
    case 27: o->health_regen_pct += d / BASE_HEALTH_RATE * 100.f; break;
    case 28: o->magicka_regen_pct += d / BASE_MAGICKA_RATE * 100.f; break;
    case 29: o->stamina_regen_pct += d / BASE_STAMINA_RATE * 100.f; break;
    case 155: o->health_regen_pct += d; break; /* ...RateMult */
    case 156: o->magicka_regen_pct += d; break;
    case 157: o->stamina_regen_pct += d; break;
    case 32: o->carry_weight_bonus += d; break;
    case 39: o->armor_rating_bonus += d; break;
    case 40: o->poison_resist_pct += d; break;
    case 41: o->fire_resist_pct += d; break;
    case 42: o->shock_resist_pct += d; break;
    case 43: o->frost_resist_pct += d; break;
    case 44: o->magic_resist_pct += d; break;
    case 45: o->disease_resist_pct += d; break;
    case 83: o->spell_absorb_pct += d; break;
    case 96: o->melee_damage_pct += d; break; /* OneHandedMod; 97 comes with it in Rockjoint-like pairs */
    case 99: o->block_pct += d; break;
    case 103: o->pickpocket_penalty_pct -= d; break;
    case 104: o->lockpick_penalty_pct -= d; break;
    case 105: o->sneak_bonus_pct += d; break;
    case 107: o->barter_bonus_pct += d; break;
    default: break;
    }
}

static void apply_stone(OskStandingStone stone, f32 k, OskBlessingBonuses *out, int is_crown) {
    if (!(k > 0.f)) k = 1.f;
    if (stone <= OSK_STONE_NONE || stone >= OSK_STONE_COUNT) return;
    const OskStoneInfo *info = &kStones[stone];
    if (info->power_form) {
        if (is_crown) out->crown_power_form = info->power_form;
        else out->active_power_form = info->power_form;
    }
    switch (stone) {
    case OSK_STONE_WARRIOR:    out->skill_stone_mask |= OSK_SKILL_STONE_WARRIOR; break;
    case OSK_STONE_THIEF:      out->skill_stone_mask |= OSK_SKILL_STONE_THIEF; break;
    case OSK_STONE_MAGE:       out->skill_stone_mask |= OSK_SKILL_STONE_MAGE; break;
    case OSK_STONE_LOVER:      out->skill_stone_mask |= OSK_SKILL_STONE_LOVER; break;
    case OSK_STONE_APPRENTICE:
        out->magicka_regen_pct += 100.f * k;
        out->magic_resist_pct -= 100.f; /* an ability by itself, of no school */
        break;
    case OSK_STONE_ATRONACH:
        out->magicka_bonus += 50.f * k;
        out->spell_absorb_pct += 50.f * k;
        out->magicka_regen_pct -= 50.f * k;
        break;
    case OSK_STONE_LADY:
        out->health_regen_pct += 25.f * k;
        out->stamina_regen_pct += 25.f * k;
        break;
    case OSK_STONE_LORD:
        out->armor_rating_bonus += 50.f * k;
        out->magic_resist_pct += 25.f * k;
        break;
    case OSK_STONE_STEED:
        out->carry_weight_bonus += 100.f * k;
        out->weightless_equipped_armor = 1;
        break;
    default:
        break;
    }
}

void osk_blessings_compute(const OskBlessings *b, int in_sunlight, OskBlessingBonuses *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->shout_cooldown_mult = 1.0f;
    out->spell_cost_mult = 1.f;
    if (!b) return;

    /* 1. Standing Stones (primary + optional Aetherial Crown slot) */
    apply_stone((OskStandingStone)b->active_stone, b->stone_k, out, 0);
    if (b->aetherial_crown_equipped && b->crown_stone != OSK_STONE_NONE && b->crown_stone != b->active_stone) {
        apply_stone((OskStandingStone)b->crown_stone, b->crown_k, out, 1);
    }

    /* 2. 9 Divines Shrine Blessing */
    const f32 k = b->shrine_k > 0.f ? b->shrine_k : 1.f;
    switch ((OskShrineDivine)b->active_shrine) {
    case OSK_SHRINE_AKATOSH:  out->magicka_regen_pct += 10.f * k; break;
    case OSK_SHRINE_ARKAY:    out->health_bonus += 25.f * k; break;
    case OSK_SHRINE_DIBELLA:  out->skill_bonus[OSK_AV_SPEECHCRAFT - OSK_AV_FIRST_SKILL] += 10.f * k; break;
    case OSK_SHRINE_JULIANOS: out->magicka_bonus += 25.f * k; break;
    case OSK_SHRINE_KYNARETH: out->stamina_bonus += 25.f * k; break;
    case OSK_SHRINE_MARA:     out->restoration_mag_pct += 10.f * k; break;
    case OSK_SHRINE_STENDARR: out->block_pct += 10.f * k; break;
    case OSK_SHRINE_TALOS:    out->shout_cooldown_mult *= fmaxf(0.f, 1.f - 0.20f * k); break;
    case OSK_SHRINE_ZENITHAR: out->barter_bonus_pct += 10.f * k; break; /* SpeechcraftMod (AV 107) +10 */
    default: break;
    }

    /* 3. Active Diseases */
    if (osk_blessings_has_disease(b, OSK_DISEASE_ROCKJOINT)) out->melee_damage_pct -= 25.f;
    if (osk_blessings_has_disease(b, OSK_DISEASE_WITBANE)) out->magicka_regen_pct -= 50.f;
    if (osk_blessings_has_disease(b, OSK_DISEASE_ATAXIA)) {
        out->lockpick_penalty_pct += 25.f;
        out->pickpocket_penalty_pct += 25.f;
    }
    if (osk_blessings_has_disease(b, OSK_DISEASE_BONE_BREAK_FEVER)) out->stamina_bonus -= 25.f;
    if (osk_blessings_has_disease(b, OSK_DISEASE_BRAIN_ROT)) out->magicka_bonus -= 25.f;
    if (osk_blessings_has_disease(b, OSK_DISEASE_RATTLES)) out->stamina_regen_pct -= 50.f;
    if (osk_blessings_has_disease(b, OSK_DISEASE_SANGUINARE_VAMPIRIS)) out->health_bonus -= 25.f;

    for (u32 i = 0; i < b->custom_count; i++)
        for (u32 j = 0; j < b->custom[i].payload_count; j++)
            apply_av(out, b->custom[i].payload[j].av, b->custom[i].payload[j].delta);

    /* 4. Vampirism (Stages 1..4) */
    if (b->vampire_stage >= 1 && b->vampire_stage <= 4) {
        static const u32 kServant[4] = {
            OSK_VAMP_POWER_SERVANT_1, OSK_VAMP_POWER_SERVANT_2,
            OSK_VAMP_POWER_SERVANT_3, OSK_VAMP_POWER_SERVANT_4
        };
        const f32 stage = (f32)b->vampire_stage;
        out->disease_resist_pct += 100.f;
        out->poison_resist_pct += 100.f;
        out->frost_resist_pct += 25.f * stage;
        out->fire_resist_pct -= 25.f * stage;
        /* (stronger illusions and the sneaking: VampireSkillsPerk and -Perk02) */
        out->vampire_servant_form = kServant[b->vampire_stage - 1];
        out->vampire_sight_form = OSK_VAMP_POWER_SIGHT;
        out->vampire_drain_form = OSK_VAMP_DRAIN_1 + (b->vampire_stage - 1u);
        out->vampire_drain_dps = 1.f + stage;
        if (b->vampire_stage >= 2) out->vampire_seduction_form = OSK_VAMP_POWER_SEDUCTION;
        if (b->vampire_stage >= 4) out->vampire_embrace_form = OSK_VAMP_POWER_EMBRACE;
        out->vampire_hated = (u8)(b->vampire_stage >= 4 && !b->dawnguard ? 1 : 0);
        if (out->vampire_hated) out->attacked_on_sight |= OSK_HOSTILE_VAMPIRE;
        if (in_sunlight) {
            const f32 sun_pen = 15.f * stage;
            out->health_bonus -= sun_pen;
            out->magicka_bonus -= sun_pen;
            out->stamina_bonus -= sun_pen;
            const f32 regen = b->lord_active ? 90.f : 100.f; /* [DLC, UESP] the Lord keeps a tenth */
            out->health_regen_pct -= regen;
            out->magicka_regen_pct -= regen;
            out->stamina_regen_pct -= regen;
            out->sunlight_no_regen = (u8)!b->lord_active;
        }
        if (b->lord_active) {
            const OskLordTier *t = osk_blessings_lord_tier(b->player_level);
            const f32 grave = osk_blessings_has_lord_perk(b, OSK_LP_POWER_OF_THE_GRAVE) ? 50.f : 0.f;
            out->vampire_lord_active = 1;
            out->forced_unarmed = 1;
            out->waterwalking = 1;
            out->health_bonus += t->health + grave;
            out->magicka_bonus += t->magicka + grave;
            out->stamina_bonus += t->stamina + grave;
            out->armor_rating_bonus += t->armor;
            out->magicka_regen_pct += 2.f;
            out->claw_damage = 10.f + t->claws;
            out->claw_poison = osk_blessings_has_lord_perk(b, OSK_LP_POISON_TALONS) ? OSK_VL_TALONS_DAMAGE : 0.f;
            out->melee_reach = OSK_VL_REACH;
            if (osk_blessings_has_lord_perk(b, OSK_LP_UNEARTHLY_WILL)) out->spell_cost_mult = 0.67f;
            out->attacked_on_sight |= OSK_HOSTILE_VAMPIRE_LORD;
            /* the ordinary powers are put away, Vampire's Sight stays */
            out->vampire_servant_form = out->vampire_seduction_form = out->vampire_embrace_form = out->vampire_drain_form = 0;
            out->vampire_drain_dps = t->drain_per_s;
        }
    }

    /* 5. Lycanthropy & Beast Form */
    if (b->is_werewolf) {
        out->disease_resist_pct += 100.f;
        if (b->beast_form_active) {
            out->beast_form_active = 1;
            out->health_bonus += 50.f; /* AbWerewolf (seen in the original: 100 -> 150, 100 -> 200, 2200 with the race's 200) */
            out->stamina_bonus += 100.f;
            out->carry_weight_bonus += 2000.f;
            if (osk_blessings_has_wolf_perk(b, OSK_WP_ANIMAL_VIGOR)) {
                out->health_bonus += 100.f;
                out->stamina_bonus += 100.f;
            }
            const u32 rank = (u32)(osk_blessings_has_wolf_perk(b, OSK_WP_BESTIAL_STRENGTH_1) + osk_blessings_has_wolf_perk(b, OSK_WP_BESTIAL_STRENGTH_2) +
                                   osk_blessings_has_wolf_perk(b, OSK_WP_BESTIAL_STRENGTH_3) + osk_blessings_has_wolf_perk(b, OSK_WP_BESTIAL_STRENGTH_4));
            OskHowlInfo hw;
            osk_blessings_howl(b, &hw);
            out->howl_form = hw.shout_form;
            out->claw_damage = (OSK_BEAST_UNARMED + osk_blessings_beast_claw_bonus(b->player_level)) * (1.f + 0.25f * (f32)rank);
            out->melee_reach = OSK_BEAST_REACH;
            out->run_speed = OSK_BEAST_RUN_SPEED;
            out->sprint_speed = OSK_BEAST_SPRINT_SPEED;
            out->health_regen_pct -= 100.f; /* AbDamageHealRate: feeding is the only healing */
            out->forced_unarmed = 1;
            out->attacked_on_sight |= OSK_HOSTILE_WEREWOLF;
        }
    }

    /* 6. Effective Sleep Rested Tier */
    if (!b->is_werewolf && !(out->skill_stone_mask & OSK_SKILL_STONE_LOVER) && b->rested_hours_left > 0.f) {
        out->rested_tier = b->rested_tier <= OSK_SKILL_LOVERS_COMFORT ? b->rested_tier : 0;
    } else {
        out->rested_tier = OSK_SKILL_RESTED_NONE;
    }
}

void osk_blessings_sync_skills(const OskBlessings *b, OskPlayerSkills *skills) {
    if (!b || !skills) return;
    OskBlessingBonuses bon;
    osk_blessings_compute(b, 0, &bon);
    osk_skills_set_xp_flags(skills, bon.skill_stone_mask, (int)bon.rested_tier, (int)b->is_werewolf);
    for (int i = 0; i < OSK_SKILL_COUNT; i++) skills->bless_mod[i] = bon.skill_bonus[i];
    skills->rev++;
}

/* ---- OSKV Save Chunk 'BLES' ---- */
void osk_blessings_save_fill(const OskBlessings *b, OskBlessingsSave *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!b) return;
    out->version = OSK_BLESSINGS_SAVE_VERSION;
    out->active_stone = b->active_stone;
    out->crown_stone = b->crown_stone;
    out->aetherial_crown_equipped = b->aetherial_crown_equipped;
    out->active_shrine = b->active_shrine;
    out->shrine_time_left_s = b->shrine_time_left_s;
    out->disease_mask = b->disease_mask;
    out->sanguinare_hours = b->sanguinare_hours;
    out->vampire_stage = b->vampire_stage;
    out->is_werewolf = b->is_werewolf;
    out->beast_form_active = b->beast_form_active;
    out->rested_tier = b->rested_tier;
    out->vampire_hours_unfed = b->vampire_hours_unfed;
    out->beast_form_time_left_s = b->beast_form_time_left_s;
    out->rested_hours_left = b->rested_hours_left;
    out->stones_discovered_mask = b->stones_discovered_mask;
    out->vampire_feeds = b->vampire_feeds;
    out->diseases_contracted = b->diseases_contracted;
    out->beast_transformations = b->beast_transformations;
    out->custom_count = b->custom_count;
    memcpy(out->custom, b->custom, sizeof out->custom);
    out->affliction_hours = b->affliction_hours;
    out->dawnguard = b->dawnguard, out->howl = b->howl, out->is_vampire_lord = b->is_vampire_lord;
    out->lord_active = b->lord_active, out->lord_stance = b->lord_stance, out->lord_blood = b->lord_blood, out->lord_night = b->lord_night;
    out->wolf_perks = b->wolf_perks, out->lord_perks = b->lord_perks;
    out->wolf_points = b->wolf_points, out->lord_points = b->lord_points;
    out->wolf_earned = b->wolf_earned, out->lord_earned = b->lord_earned;
    out->wolf_feed_xp = b->wolf_feed_xp, out->lord_feed_xp = b->lord_feed_xp;
    out->vampire_days = b->vampire_days, out->werewolf_days = b->werewolf_days;
    out->lord_transformations = b->lord_transformations, out->lord_bites = b->lord_bites;
    out->stone_k = b->stone_k, out->crown_k = b->crown_k, out->shrine_k = b->shrine_k;
}

int osk_blessings_save_apply(OskBlessings *b, const void *chunk, u32 size) {
    if (!b || !chunk || size < OSK_BLESSINGS_SAVE_V1) return 0;
    OskBlessingsSave v;
    memset(&v, 0, sizeof v);
    memcpy(&v, chunk, size < sizeof v ? size : sizeof v);
    if (v.version < 1u) return 0;
    if (v.version == 1u) memset((u8 *)&v + OSK_BLESSINGS_SAVE_V1, 0, sizeof v - OSK_BLESSINGS_SAVE_V1);
    else if (size < (v.version == 2u ? OSK_BLESSINGS_SAVE_V2 : (u32)sizeof v)) return 0;
    if (v.version <= 2u) v.stone_k = v.crown_k = v.shrine_k = 0.f;
    if (!finite_in(v.stone_k, 0.f, 1e6f) || !finite_in(v.crown_k, 0.f, 1e6f) || !finite_in(v.shrine_k, 0.f, 1e6f)) return 0;
    if (v.custom_count > OSK_DISEASE_MAX_ACTIVE || v.howl >= OSK_HOWL_COUNT || v.lord_stance > OSK_VL_HOVER ||
        v.lord_blood >= OSK_VLP_COUNT || v.lord_night >= OSK_VLP_COUNT || (v.wolf_perks >> OSK_WP_COUNT) || (v.lord_perks >> OSK_LP_COUNT) ||
        v.wolf_earned > OSK_FORM_PERK_COUNT || v.lord_earned > OSK_FORM_PERK_COUNT || !finite_in(v.affliction_hours, 0.f, 24.f))
        return 0;
    for (u32 i = 0; i < v.custom_count; i++) {
        const OskDiseaseActive *a = &v.custom[i];
        if (!a->spell_form || a->payload_count > OSK_DISEASE_MAX_PAYLOAD || !finite_in(a->hours, 0.f, 1e7f) ||
            !finite_in(a->incubation_h, 0.f, 1e6f) || !finite_in(a->duration_h, 0.f, 1e6f))
            return 0;
        for (u32 j = 0; j < a->payload_count; j++)
            if (!finite_in(a->payload[j].delta, -1e6f, 1e6f)) return 0;
    }
    if (v.active_stone >= OSK_STONE_COUNT || v.crown_stone >= OSK_STONE_COUNT) return 0;
    if (v.active_shrine >= OSK_SHRINE_COUNT) return 0;
    if (v.vampire_stage > 4u || v.rested_tier > OSK_SKILL_LOVERS_COMFORT) return 0;
    if (!finite_in(v.shrine_time_left_s, 0.f, OSK_SHRINE_DURATION_S * 2.f)) return 0;
    if (!finite_in(v.sanguinare_hours, 0.f, 1e5f)) return 0;
    if (!finite_in(v.vampire_hours_unfed, 0.f, 1e6f)) return 0;
    if (!finite_in(v.beast_form_time_left_s, 0.f, 1e5f)) return 0;
    if (!finite_in(v.rested_hours_left, 0.f, OSK_RESTED_DURATION_H * 2.f)) return 0;

    b->active_stone = v.active_stone;
    b->crown_stone = v.crown_stone;
    b->aetherial_crown_equipped = (u8)(v.aetherial_crown_equipped ? 1 : 0);
    b->active_shrine = v.active_shrine;
    b->shrine_time_left_s = v.shrine_time_left_s;
    b->disease_mask = v.disease_mask & ((1u << OSK_DISEASE_COUNT) - 1u);
    b->sanguinare_hours = v.sanguinare_hours;
    b->vampire_stage = v.vampire_stage;
    b->is_werewolf = (u8)(v.is_werewolf ? 1 : 0);
    b->beast_form_active = (u8)(v.beast_form_active && b->is_werewolf ? 1 : 0);
    b->rested_tier = v.rested_tier;
    b->vampire_hours_unfed = v.vampire_hours_unfed;
    b->beast_form_time_left_s = b->beast_form_active ? v.beast_form_time_left_s : 0.f;
    b->rested_hours_left = v.rested_hours_left;
    b->stones_discovered_mask = v.stones_discovered_mask;
    b->vampire_feeds = v.vampire_feeds;
    b->diseases_contracted = v.diseases_contracted;
    b->beast_transformations = v.beast_transformations;
    b->custom_count = v.custom_count;
    memcpy(b->custom, v.custom, sizeof b->custom);
    b->affliction_hours = v.affliction_hours;
    b->dawnguard = v.dawnguard, b->howl = v.howl, b->is_vampire_lord = v.is_vampire_lord;
    b->lord_active = (u8)(v.lord_active && v.is_vampire_lord && v.vampire_stage ? 1 : 0);
    b->lord_stance = v.lord_stance, b->lord_blood = v.lord_blood, b->lord_night = v.lord_night;
    b->wolf_perks = v.wolf_perks, b->lord_perks = v.lord_perks;
    b->wolf_points = v.wolf_points, b->lord_points = v.lord_points;
    b->wolf_earned = v.wolf_earned, b->lord_earned = v.lord_earned;
    b->wolf_feed_xp = v.wolf_feed_xp, b->lord_feed_xp = v.lord_feed_xp;
    b->vampire_days = v.vampire_days, b->werewolf_days = v.werewolf_days;
    b->lord_transformations = v.lord_transformations, b->lord_bites = v.lord_bites;
    b->stone_k = v.stone_k, b->crown_k = v.crown_k, b->shrine_k = v.shrine_k;
    b->beast_warned = 0;
    b->events = 0;
    b->rev++;
    return 1;
}
