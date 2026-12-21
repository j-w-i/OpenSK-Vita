/* engine/magic records loader (Agent M1): resolves OskMagicSpell / OskMagicShout from the records.osk magic tables
 * (osk/records_magic.h) with on-demand row reads (game/rec_lookup.h: key columns resident, rows read when asked).
 * Load time only (equip, menu, NPC registration); never per frame. */
#ifndef OSK_MAGIC_DATA_H
#define OSK_MAGIC_DATA_H

#include "game/rec_lookup.h"
#include "magic/magic.h"

typedef struct OskMagicData {
    OskRecLookup spel, mgef, proj, ligh, shou, woop, strp, arto, expl, ipds; /* arto, expl, ipds: issue #4 art (optional) */
    int ok;                  /* SPEL + MGEF tables found */
    OskRecLookup ench;       /* appended: staff enchantments (optional) */
} OskMagicData;

int osk_magic_data_open(OskMagicData *d);   /* 1 when the magic tables are mounted (records.osk v1.5) */
void osk_magic_data_close(OskMagicData *d);
/* Fills `out` from SPEL `form` (effects, MGEF data, projectile, lights, sounds, fx family). Returns 1 on success. */
int osk_magic_load_spell(OskMagicData *d, u32 form, OskMagicSpell *out);
/* ENCH `form` (a staff's enchantment) as a spell: ENIT cast type, delivery and charge time, cost = the charge a use
 * takes; staff = 1. Returns 1 on success. */
int osk_magic_load_ench(OskMagicData *d, u32 form, OskMagicSpell *out);
/* SHOU `form`: names, word names, recovery and the three level spells. Returns 1 on success. */
int osk_magic_load_shout(OskMagicData *d, u32 form, OskMagicShout *out);
/* Resistances granted by ability spells (SPEL type 4, e.g. race abilities "Resist Frost 50%"): sums non-detrimental
 * value modifiers on AV 41..44 into resist[] (percent). Returns the number of effects used. */
u32 osk_magic_resist_from_spells(OskMagicData *d, const u32 *spells, u32 n, f32 resist[OSK_MAGIC_RES_COUNT]);
/* The compiled conditions of a Skyrim.esm magic effect. 0 = none known (a conditioned effect is then skipped). */
int osk_magic_gate_lookup(u32 mgef, OskMagicGate *out);
/* Hazard definition with its payload spell (a fixed cache, the pointer stays valid). NULL when unknown. */
const OskMagicHazardDef *osk_magic_load_hazard(OskMagicData *d, u32 form);
/* Refills what a save does not hold (keywords, shader, detected types) of a restored active effect. */
void osk_magic_describe_active(OskMagicData *d, OskMagicActive *a);
/* Light record -> light def (sRGB colour to linear, * FNAM fade, like world lights). */
int osk_magic_load_light(OskMagicData *d, u32 form, OskMagicLightDef *out);

#endif
