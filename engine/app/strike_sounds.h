/* The sounds of fights and feet (osk/combatsnd.h): what a weapon makes when it is swung, drawn and put away, what a blow
 * sounds like on what it lands on, and whose foot on what ground. Game thread. Without combatsnd.osk all is silent. */
#ifndef OSK_APP_STRIKE_SOUNDS_H
#define OSK_APP_STRIKE_SOUNDS_H

#include "game/collision.h"

#include <osk/combatsnd.h>

void osk_strike_sounds_init(void); /* the paks are mounted */

const OskCsndWeapon *osk_strike_weapon(u32 form); /* 0 = fists; NULL: not known */
const OskCsndRace *osk_strike_race(u32 form);
u16 osk_strike_armor_mat(u32 armo);               /* the material of a shield (OSK_CSND_NONE) */
u16 osk_strike_arrow_set(void);

void osk_strike_play(u16 sound, const f32 *pos, f32 gain);              /* index into the table's sounds */
void osk_strike_hit(u16 set, u16 mat, const f32 *pos, f32 gain);        /* what does it, what it lands on */
/* What is seen there (combatsnd v3); NULL: nothing, or an older conversion (osk_strike_seen). */
const OskCsndImpact *osk_strike_impact(u16 set, u16 mat);
u32 osk_strike_hazard(const OskCsndImpact *k); /* v6: what it leaves there (HAZD), 0 nothing */
int osk_strike_seen(void);
const OskCsndLook *osk_strike_look(u16 look, u64 texture); /* v5: a mark's, by its number (OskCsndImpact.look) or, 0, its picture; NULL not known */
u16 osk_strike_blood_set(void);
u16 osk_strike_spell_set(u32 ipds); /* v4: what a magic effect or an explosion does to what it strikes */
/* A loose thing of Havok material `crc` (its collision's) lands on material `on` (combatsnd v2: MATT HNAM). */
void osk_strike_object(u32 crc, u16 on, const f32 *pos, f32 gain);
/* A foot comes down: the event of the clip ("FootLeft"), gait 0 walk 1 run 2 sprint 3 sneak. Returns 0 when the clip's
 * event is no step of those feet. */
int osk_strike_step(u16 feet, u32 gait, const char *event, u16 mat, const f32 *pos, f32 gain);
u16 osk_strike_feet(const OskCsndRace *r, int shod);
u16 osk_strike_feet_ex(const OskCsndRace *r, int armor_weight); /* 0 bare, 1 light, 2 heavy */

/* The material of what is struck or stood on (OSK_CSND_NONE: not known), and of the ground under a point. */
#define OSK_STRIKE_NOTHING 0xfffeu /* osk_strike_mat_of: a material that is none, no blow on it is heard or seen */
u16 osk_strike_mat_of(const OskCollisionWorld *w, const OskRayHit *h);
u16 osk_strike_plain(int terrain); /* where the material is not known: earth, or stone */
u16 osk_strike_ground(const OskCollisionWorld *w, const f32 pos[3]);
u32 osk_strike_ground_crc(u16 mat); /* the Havok material the soundscape's own footsteps go by, 0 none */

#endif
