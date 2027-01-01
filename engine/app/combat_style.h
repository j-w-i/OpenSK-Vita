#ifndef OSK_APP_COMBAT_STYLE_H
#define OSK_APP_COMBAT_STYLE_H
#include "actor/actor.h"
#include "quest/combat_fields.h"
#include <stddef.h>
#include <math.h>
static inline f32 app_style_unit(f32 x) { return fminf(1.f, fmaxf(0.f, x)); }
static inline void app_style_from_record(OskCombatStyle *out, const OskRecCsty c, const f32 *melee, u32 bytes) {
    osk_actors_default_combat_style(out);
    /* CSGD: the general offensive / defensive mults (0..1), and the equipment score mults: magic against the weapon */
    out->offensive = c.offensive_mult, out->defensive = c.defensive_mult, out->group_offensive = c.group_offensive_mult;
    out->melee_mult = c.equip_melee, out->ranged_mult = c.equip_ranged, out->shout_mult = c.equip_shout, out->unarmed_mult = c.equip_unarmed, out->magic_mult = c.equip_magic;
    if (c.equip_staff > 0.f) out->staff_mult = c.equip_staff; /* (a CSGD without it: the default) */
    /* Prefer a complete CSME. Some legacy builds packed melee into
     * CSTY itself. Never mistake a short magic row for melee settings. */
    if (!melee && (c.melee[3] > 0.f || c.melee[4] > 0.f || c.melee[5] > 0.f || c.melee[6] > 0.f || c.melee[7] > 0.f))
        melee = c.melee;
    if (melee) {
        out->attack_staggered_mult = melee[OSK_CSTY_MELEE_ATTACK_STAGGERED], out->power_attack_staggered_mult = melee[OSK_CSTY_MELEE_POWER_ATTACK_STAGGERED];
        out->power_attack_blocking_mult = melee[OSK_CSTY_MELEE_POWER_ATTACK_BLOCKING], out->bash_mult = melee[OSK_CSTY_MELEE_BASH];
        out->bash_recoiled_mult = melee[OSK_CSTY_MELEE_BASH_RECOIL], out->bash_attack_mult = melee[OSK_CSTY_MELEE_BASH_ATTACK];
        out->bash_power_attack_mult = melee[OSK_CSTY_MELEE_BASH_POWER_ATTACK], out->special_attack_mult = melee[OSK_CSTY_MELEE_SPECIAL_ATTACK];
    }
    out->magic = c.equip_magic + c.equip_melee > 0.f ? c.equip_magic / (c.equip_magic + c.equip_melee) : 0.5f;
    out->offensive = app_style_unit(out->offensive);
    out->defensive = app_style_unit(out->defensive);
    out->group_offensive = app_style_unit(out->group_offensive);
    if (bytes >= offsetof(OskRecCsty, flight)) {
        out->avoid_threat_chance = app_style_unit(c.avoid_threat_chance);
        out->strafe = app_style_unit(c.close_circle_mult);
        out->fallback_mult = app_style_unit(c.close_fallback_mult);
        out->long_range_strafe_mult = app_style_unit(c.long_range_strafe_mult);
        /* The SSE fields are fractions. Do not take a fraction for a world
         * distance or a duration. Bound movement to a short engagement. */
        out->flank_distance = 96.f + 192.f * app_style_unit(c.close_flank_distance);
        out->stalk_time = .5f + 2.f * app_style_unit(c.close_stalk_time);
    }
    if (bytes >= sizeof c) {
        out->flank = (c.flags & OSK_CSTY_F_FLANKING) != 0;
        out->allow_dual_wield = (c.flags & OSK_CSTY_F_ALLOW_DUAL_WIELDING) != 0;
    }
}
#endif
