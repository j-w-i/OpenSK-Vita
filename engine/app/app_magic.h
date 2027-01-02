/* App glue for engine/magic (Agent M1), internal to engine/app: player spells + shout on top of G1 combat.
 * app.c calls these from its combat section (combat_init / combat_filter_input / combat_frame / save + load); the
 * combat bookkeeping that lives in app.c (hostility, death, quest kill events, enemy bar) is reached through the
 * on_hit callback, so this file never touches app.c state.
 *
 * Controls (main_vita.c header): a hand holding a spell casts it with that hand's button (R right / L left) instead of
 * attacking / blocking; SQUARE tap = draw / sheathe (raise hands), SQUARE hold >= 0.25 s = shout (hold longer for
 * more words); SELECT + SQUARE opens the magic menu (D-pad up/down pick, L / R put the spell in that hand,
 * CROSS = right hand (shout entry: sets the shout, "Sword and shield" restores melee), CIRCLE / START / SELECT close).
 * Starting loadout: sword and shield in hand (G1), Player NPC_ (0x00000007) starting spells (Flames, Healing) plus
 * the chosen RACE's starting spell (Breton: Conjure Familiar, Dark Elf: Sparks, High Elf: Fury), abilities and powers,
 * and Unrelenting Force in the voice slot.
 *
 * Capture mode: <data_root>automagic.txt ("flames|sparks|firebolt|healing|force|candle|all [seconds_per_step]")
 * together with autocombat.txt (spawn + approach the nearest actor) scripts casting for emulator captures. */
#ifndef OSK_APP_MAGIC_H
#define OSK_APP_MAGIC_H

#include "common/draw.h"
#include "combat/combat.h"
#include "game/settings.h"
#include "hud/hud.h"
#include "inventory/inventory.h"
#include "magic/magic.h"
#include "platform/input.h"
#include "save/save.h"
#include <osk/records_dialogue.h>

struct OskCollisionWorld;

/* NPC hit by a player spell (after the magic module applied damage): hostility, stagger / death reactions, quest
 * kill event, enemy health bar. stagger = the hit carried a Stagger effect. */
typedef void (*AppMagicHitFn)(u32 ref, u32 npc_id, const OskMagicHitEvent *e);

typedef struct AppMagicInit {
    const char *data_root;
    const OskGpuApi *gpu;    /* NULL: no visuals */
    OskActorValues *player_av;
    u32 player_race;         /* RACE form (skills, abilities) */
    int audio_ok;
    AppMagicHitFn on_hit;
    /* T-QUEST5 (optional): quest events. on_cast: the player cast `spell` (shouts: the level's SPEL); on_effect: an
     * effect of a player spell reached `ref` (0x14 = the player); on_equip_shout: a shout went into the voice slot;
     * shout_words: how many words of the shout (WOOP forms in order) the player has unlocked, 0..3. 0 (also without the
     * callback) = the shout can be neither equipped nor shouted */
    void (*on_cast)(u32 spell);
    void (*on_effect)(u32 ref, u32 spell, u32 mgef);
    void (*on_equip_shout)(u32 shout);
    int (*shout_words)(const u32 words[3]);
    /* T-QUEST6 (optional): a shout fired (Whirlwind Sprint dash, Dragonrend forcing dragons down, Clear Skies weather:
     * the app's own systems); level 1..3, spell = that level's SPEL, dir = aim. Returns the refs its effect reached outside the magic module's
     * capsule targets (airborne dragons, quest-only conjured actors): they get on_effect for every effect of the level's
     * spell. */
    u32 (*on_shout)(u32 shout, u32 level, u32 spell, const f32 dir[3], u32 *reached, u32 cap);
    /* Optional perk predicate (Skyrim PERK FormID -> 1 if owned): gates dual casting, spell cost perks, etc. */
    int (*has_perk)(u32 perk);
    /* Optional Dragon Soul shout word unlock: spends 1 soul & unlocks next learned word of `shout_form`. 1 on success. */
    int (*unlock_shout)(u32 shout_form, const u32 words[3]);
    /* Optional special magic effect callback (Summon, Reanimate, Bound, Paralyze, Illusion, Turn Undead, Soul Trap, Hazard). */
    void (*on_special)(u32 target_ref, const OskMagicSpecialEvent *e);
    /* Optional notification when a dynamic ability is learned or unlearned (Standing Stones, Shrines, Diseases). */
    void (*on_ability_changed)(u32 spell, int added);
    /* Optional HUD notice callback (e.g., osk_ui_notice) for special magic events (Soul Trap, Cure, Dispel, etc.). */
    void (*on_notice)(const char *msg);
    /* Optional (appended): what lies under the crosshair for unlock, Telekinesis, reanimation and corpse feeding spells:
     * the nearest reference of `kinds` (OSK_MREF_*) along the aim. 1 when found. */
    int (*aim_ref)(u32 kinds, const f32 from[3], const f32 dir[3], f32 range, OskMagicRefInfo *out);
    /* Optional (appended): Clairvoyance: navmesh corner points from `from` to the tracked quest target; 0 = none. At most
     * twice a second, only while the spell is held. */
    u32 (*guide_path)(const f32 from[3], f32 (*out)[3], u32 cap);
    /* Optional (appended): extra OSK_MTGT_* bits of an actor the records cannot tell (OSK_MTGT_SUMMONED). */
    u32 (*actor_flags)(u32 ref);
    /* Optional (appended): a spell's projectile went off at `pos`; area: one that reaches around it (Fireball). */
    void (*on_blast)(const f32 pos[3], int area);
    /* Optional (appended): the player knows a word of the shout, unlocked or not (a word wall taught it): the menu lists
     * it, greyed out until a dragon soul unlocks its first word. */
    int (*shout_learned)(const u32 words[3]);
    /* Optional (appended): a dragon soul unlocked the next word of the shout (story event New Voice Power). */
    void (*on_word_unlocked)(u32 shout);
    /* Optional (appended): on_effect with who cast it (0x14 = the player, 0 = not known), its seconds (0 = none of its own)
     * and its magnitude; takes on_effect's place. An effect of archetype Script comes once each time it takes hold of
     * somebody, so that its ActiveMagicEffect script starts, and finishes when the duration is over. */
    void (*on_effect_ex)(u32 ref, u32 spell, u32 mgef, u32 caster, f32 duration, f32 magnitude);
    void (*on_effect_over)(u32 ref, u32 mgef); /* it has left them, its time up or not */
    /* Optional (appended): a spell leaves its mark where it lands at `at`, flying along dir. id: not 0 = one that stays (a rune)
     * until it is called with the same id and no mark. 1 = there is something it lies on: `lies` (NULL: not asked for) is how,
     * Z off the surface, Y the way it flew. */
    int (*on_mark)(const OskMagicMark *mark, const f32 at[3], const f32 dir[3], u32 id, f32 lies[12]);
    /* Optional (appended): OskMagicHooks.foe */
    int (*foe)(void *user, u32 caster, u32 ref);
    /* Optional (appended): a bolt or a rune ends in this EXPL. */
    void (*on_explosion)(u32 expl, const f32 pos[3], u32 by); /* by: a ref, 0 = nobody's */
    /* Optional (appended): a spell strikes somebody (who: 0x14 the player), or the world (0), flying along dir: what that does
     * to what is struck there, seen and (loud) heard. below: it is the ground under a wave. by: whose spell (0 the player) that
     * lasts so many seconds, for the fire or ice it leaves there; < 0: none. 0: not known (an older conversion). */
    int (*on_impact)(u32 ipds, const f32 at[3], const f32 dir[3], u32 who, int below, int loud, u32 by, f32 lasts);
} AppMagicInit;

typedef struct AppMagicFrame {
    f32 dt;                  /* the player's clock */
    f32 world;               /* how fast the world runs beside it (0 = 1) */
    int controllable;        /* player in control: not frozen / free camera / dialogue / dead */
    int ready;               /* hands raised (G1 weapon_drawn) */
    int dead;
    int swimming;            /* player swimming: blocks casting/shouting */
    int unarmored;           /* 0 worn armor pieces (Mage Armor perk) */
    f32 absorb_chance;       /* player Spell Absorption % */
    f32 school_cost_pct[5];  /* Fortify <School> enchantment cost reductions (%) */
    f32 fade;                /* location fade (magic lights darken with it) */
    f32 feet[3], heading, eye_height;
    f32 eye[3], fwd[3], right[3]; /* camera */
    const struct OskCollisionWorld *col;
    const OskCombatCapsule *caps;
    const u32 *cap_ref;
    u32 cap_n;
    int interior;            /* appended: in an interior cell (Detect Life range, Storm Call, Clear Skies) */
    int free;                /* spells cost nothing (tgm) */
} AppMagicFrame;

f32 app_magic_charge_time(u32 spell); /* s to hold a spell the player knows before it is ready (0: he does not know it) */
int app_magic_concentration(u32 spell); /* a spell the player knows that streams for as long as it is held */
/* What casts by itself in the player's hand (0 left, 1 right), with that hand's button instead of a swing: a staff (WEAP animation
 * type 8; ench its ENCH, paid from its charge) or a scroll (ench 0; one is used up). item 0 = none. Returns 1 when the hand holds it. */
int app_magic_set_item(int hand, u32 item, u32 ench);
/* NPC combat magic. app_magic_npc_combat: every frame for an NPC that fights: hands its combat AI the spells it knows (its
 * NPC_ and race spell lists, leveled lists at its level, the staff in its hand), its combat style (CSTY) and its health
 * and magicka (av). Returns the far edge of a caster's optimal range (where it stops closing in), *near the near edge
 * (nearer, it backs away); 0: no stand-off (it closes to its reach: `stand` has its blade and how far off its target is). app_magic_npc_cast: the actor combat event of a spell
 * leaving its hand (OSK_ACTOR_CEV_CAST / HEAL / STAFF, at = the target's feet): cast through engine/magic. */
struct OskCombatStand;
f32 app_magic_npc_combat(u32 ref, u32 npc, const OskActorValues *av, struct OskCombatStand *stand, f32 *near);
f32 app_magic_hand_range(void); /* how far the attack spells in the player's hands reach, 0 none */
int app_magic_npc_cast(u32 ref, u32 ev, u32 form, const f32 at[3]);
/* `ref` breathes on the player for `dt` seconds: the spell of the shout's first word (a dragon's three are the same),
 * with its damage a second, what it drains, slows and is resisted by. first: the breath has just reached the player. */
int app_magic_breath(u32 ref, u32 shout, u32 target, f32 dt, const f32 at[3], const f32 dir[3], int first); /* target: 0 the player */
const u32 *app_magic_shout_sounds(u32 shout); /* its spell's (OSK_MGEF_SND_*), NULL unknown */
int app_magic_npc_shout(u32 ref, u32 shout, const f32 from[3], const f32 dir[3]); /* lets go a shout that flies (a dragon's ball of fire) */
void app_magic_init(const AppMagicInit *init);
void app_magic_shutdown(void);
int app_magic_cast_now(u32 spell, const f32 pos[3]); /* the player's spell takes effect at pos (tests, console): effects applied */
f32 app_magic_timed_av(u32 target, s32 skyrim_av); /* only what effects at work add for their time */
void app_magic_spare_drains(u32 target, s32 skyrim_av, f32 rest); /* osk_magic_spare_drains */
f32 app_magic_disease_chance(u32 spell); /* percent, as its records say; below 0: it is no disease */
u32 app_magic_cure_diseases(void);       /* all he has; how many */
int app_magic_learn(u32 spell);   /* T-QUEST8: a script taught the player a spell: it joins the magic menu */
int app_magic_unlearn(u32 spell); /* Actor.RemoveSpell / chargen race change: removes a known spell */
int app_magic_equip_spell(int hand, u32 spell); /* a spell he knows into a hand (0 left, 1 right); 0: the weapon again (tests: the side-quest run) */
int app_magic_unlock_shout(u32 shout); /* a dragon soul for its next word; 0 = none to unlock, or no soul */
int app_magic_equip_shout(u32 shout); /* into the voice slot when the player can shout it (tests: the main-quest run); 1 = it is there */
void app_magic_set_race(u32 race); /* updates racial resistances, powers, abilities, and racial starting spell */
void app_magic_new_game(u32 race); /* resets known/equipped spells to NPC_ Player + race starting spells */
int app_magic_autoplay(void); /* automagic.txt present */
int app_magic_showcase_third(void); /* automagic.txt "showcase3": the showcase in 3rd person */
/* Raw pad -> casting state. Runs on the (possibly autoplay) input before osk_pcombat_filter_input: removes the
 * attack / block bits of spell hands and the SQUARE hold, injects the draw press on a SQUARE tap, owns all input while
 * the menu is open. autoplay: scripted input (G1 autocombat), SQUARE passes through untouched. */
void app_magic_filter_input(OskInput *in, const OskGameSettings *s, f32 dt, int ready, int autoplay);
/* SELECT + SQUARE (main_vita; SELECT alone held = I1 inventory): toggles the magic menu. */
void app_magic_menu_toggle(void);
int app_magic_menu_open(void);
void app_magic_weapon_taken(void); /* a weapon came into the right hand: the spell there goes */
u32 app_magic_held(int hand); /* the spell in it, 0 none */
void app_magic_hand_taken(int hand); /* the same for either (OSK_APP_HAND_*) */
/* The weapon a Bound Weapon spell on the player conjures (WEAP), 0 none; which hands cast it (bit 0 left, 1 right; 0 unknown). */
u32 app_magic_bound(u32 *spell, u32 *hands);
/* Split-frame update (zero 1-frame hand/FX lag): call app_magic_pre_body() before osk_body_update() so the skeleton
 * poses the new cast state on frame 0, then app_magic_post_body() after osk_body_update() so FX anchor to the fresh
 * hand bone positions. app_magic_frame() runs both sequentially for callers without a split body pass. */
void app_magic_pre_body(const AppMagicFrame *f);
void app_magic_post_body(const AppMagicFrame *f, OskFrameView *view, OskDrawList *draws);
/* Simulation + visuals + magic point lights (merged into view->point_lights, max 4). */
void app_magic_frame(const AppMagicFrame *f, OskFrameView *view, OskDrawList *draws);
/* Equipped spell names, shout cooldown, menu (appended to the G1 HUD list). */
void app_magic_hud(OskHudList *list);
/* T-HUD2: what the baked HUD needs from magic: shout recharge (1 = ready) and one-shot events since the last call
 * (not enough magicka in a hand -> magicka bar flash, shout pressed while recharging -> shout meter flash). */
typedef struct AppMagicHudState { f32 shout; u8 has_shout, flash_magicka, shout_flash, pad; } AppMagicHudState;
void app_magic_hud_state(AppMagicHudState *out);
void app_magic_save(OskSaveWriter *w);
void app_magic_load(const OskSaveImage *img); /* no MAGC chunk = starting loadout */
/* One-line summary for logs / osk-sim (valid until the next call). */
const char *app_magic_status(void);
const OskMagic *app_magic_state(void);
struct OskPerkOwner;
void app_magic_set_perks(const struct OskPerkOwner *o);
/* The perk entries of anybody else, and how a condition is asked (the abilities that go by what is worn). */
void app_magic_set_people(const struct OskPerkOwner *(*perks)(u32 ref), int (*cond)(const OskRecCond *c, u32 n, u32 subject, u32 target));
/* The worn armour or the perks changed: which of the player's abilities count now. */
void app_magic_abilities_refresh(void);
/* Once a second: do the conditions of his abilities' effects still hold (in the water, under the rain, in a place)? told
 * hears each effect that has some; 1 = something changed. _hurt: health, magicka and stamina they eat a second, or NULL. */
int app_magic_abilities_tick(void (*told)(u32 mgef, int on));
const f32 *app_magic_abilities_hurt(void);
/* The perks that effects at work on somebody bring (MGEF DATA perk: Berserker Rage, Dragonhide, the Blades' blessing). */
u32 app_magic_effect_perks(u32 ref, u32 *out, u32 cap);
f32 app_magic_ward_absorb(f32 incoming_damage, int *ward_broke, f32 *magicka_restored);
f32 app_magic_av_bonus(u32 target, s32 skyrim_av);
/* Regen AVs an NPC's race and own abilities change, in this order: HealRate, MagickaRate, StaminaRate,
 * CombatHealthRegenMult, HealRateMult, MagickaRateMult, StaminaRateMult, UnarmedDamage, DamageResist. 0 while its spell list is still on the way. */
#define APP_MAGIC_REGEN_AVS 10
void app_magic_npc_added(u32 ref); /* a script gave him a spell: what it does to his resistances */
int app_magic_npc_regen(u32 ref, f32 out[APP_MAGIC_REGEN_AVS]);
u32 app_magic_worn_fx(u32 ench, s32 *av, f32 *v, u32 cap); /* what an enchantment does as long as it is worn: actor values and by how much */
f32 app_magic_npc_resists(u32 ref, int av); /* what its race and its own abilities have it resist, percent (AV 40..45); 0 until they are known */
/* The player's own abilities and magic effects on one of those AVs (stones and blessings come through OskBlessings). */
f32 app_magic_player_regen_av(s32 skyrim_av);
/* Player only: app_magic_av_bonus without what stones, shrines, the base diseases and vampire / werewolf abilities give:
 * use this one wherever the OskBlessings bonuses are added as well, else those count twice. */
f32 app_magic_av_bonus_own(s32 skyrim_av);
f32 app_magic_ability_bonus(s32 skyrim_av); /* the same of his abilities alone */
f32 app_magic_time_scale(void);
f32 app_magic_player_time_scale(void); /* the player's, in his own Slow Time */
int app_magic_has_status(u32 target, u8 archetype);
int app_magic_player_hurting(void); /* something is eating at the player's health (fire, poison) */
void app_magic_break_invisibility(u32 target);
/* ---- live effects per actor (ref 0 or 0x14 = the player, whose abilities count too) ---- */
int app_magic_actor_has_effect(u32 ref, u32 mgef);      /* HasMagicEffect */
int app_magic_actor_has_spell(u32 ref, u32 spell);      /* an active effect of it, or an ability / disease */
int app_magic_actor_has_keyword(u32 ref, u32 kywd);     /* HasMagicEffectKeyword */
f32 app_magic_actor_active_magnitude(u32 ref, u32 mgef);
u32 app_magic_actor_shader(u32 ref, f32 *age);          /* EFSH on the actor now, 0 none */
u32 app_magic_detects(u32 ref, f32 dist);               /* Detect Life / Dead shows this actor: its EFSH, 0 no */
f32 app_magic_weapon_speed_mult(u32 ref, int ranged, int enchanted); /* Elemental Fury */
f32 app_magic_night_eye(void);                          /* 0..1 weight for the night eye grade */
f32 app_magic_light_mult(u32 ref);                      /* Darkness: light level on the actor */
f32 app_magic_camera_shake(f32 out[3]);                 /* Concussion: pitch, yaw, roll offsets */
/* Creature type of an actor as the spell conditions see it (OSK_MTGT_*; TYPED when its race is known). */
void app_magic_spell_name(u32 spell, char *out, u32 cap);
u8 app_magic_actor_type(u32 ref);
/* Vampirism and the two forms: the stage's powers join the list (Sight, Servant, Seduction, Embrace, Vampiric Drain), the
 * ones of another stage leave it, spells that hit the player see their resistances, and the transformation powers know
 * whether to start or end a form. Call it after any change of the blessings state and once after a load. */
struct OskBlessings;
void app_magic_sync_afflictions(const struct OskBlessings *b);
/* Dynamic ability / power queries (Standing Stones, Shrines, Quest powers, Diseases). */
int app_magic_has_ability(u32 form);
int app_magic_knows(u32 spell); /* a spell, power, ability or disease the player has */
u32 app_magic_race(void); /* whose abilities the player has (app_magic_set_race) */
u32 app_magic_abilities(u32 *out, u32 cap);
int app_magic_has_power(u32 form);
u32 app_magic_powers(u32 *out, u32 cap);
f32 app_magic_player_resists(s32 av); /* what is left of something harmful he eats that `av` (40..45, -1: magic alone) resists */
const f32 *app_magic_player_resist(void); /* OSK_MAGIC_RES_COUNT floats: Fire, Shock, Frost, Magic (%) */
int app_magic_is_soul_trapped(u32 ref); /* a Soul Trap is on them now */
int app_magic_outlasts_death(u32 mgef);
void app_magic_died(u32 ref); /* what magic was on them ends, but for the effects that outlast a death (OSK_MGEF_F_NO_DEATH_DISPEL) */
/* issue #4: SHOU `form` breathes fire (a spell of it does fire damage). 1 when it cannot be told, so no breath is lost. */
int app_magic_shout_is_fire(u32 form);

/* What scripts and the console do with magic. Refs: 0x14 (or 0) = the player. */
enum { OSK_APP_HAND_LEFT = 0, OSK_APP_HAND_RIGHT = 1, OSK_APP_HAND_VOICE = 2 };
/* Puts a spell, power or shout (learnt first when needed) into a hand or the voice slot, or takes it out: form 0 =
 * whatever is there. 1 when the slot is now as asked. */
int app_magic_hold(u32 form, int slot, int on);
/* A werewolf howls: the shout button only asks (app_magic_howl_asked, once), the first word leaves at app_magic_howl, and no
 * human voice says it. */
void app_magic_howls(int on);
int app_magic_howl_asked(void);
void app_magic_howl(void);
/* Ends what `spell` (0 = every spell) does to the actor now; abilities stay. Returns how many effects. */
u32 app_magic_dispel(u32 ref, u32 spell);
/* A spell of a script reaches `target` at once (Spell.RemoteCast, DoCombatSpellApply). Nothing is told to the quests:
 * the caller does. hit: what the app makes of it, in place of AppMagicInit.on_hit. Conjurations are left out (the quest
 * system makes those). Returns the number of effects applied. */
u32 app_magic_script_cast(u32 caster, u32 spell, u32 target, AppMagicHitFn hit);
/* The same as it really goes: `spell` leaves `from` (a trap, a marker, a person) at o along dir and strikes what is in its way,
 * and what it does is told as any cast is. aims: 1 = it is one that flies. A stream lasts until app_magic_thing_stop. */
int app_magic_cast_aims(u32 spell);
int app_magic_thing_cast(u32 from, u32 caster, u32 spell, const f32 o[3], const f32 dir[3], int person);
void app_magic_thing_stop(u32 ref);
void app_magic_ref_hand(u32 ref, f32 out[3]); /* where a person's spell leaves */
/* The same for a spell that comes of a blow or a perk: nobody else tells the quests, so its effects' scripts start here. */
u32 app_magic_spell_reaches(u32 caster, u32 spell, u32 target, AppMagicHitFn hit);
/* What an enchanted weapon (ENCH) does to whom it strikes, on top of the blow; caster and hit as above. */
u32 app_magic_enchant_strike(u32 caster, u32 ench, u32 target, AppMagicHitFn hit);
u32 app_magic_item_strike(u32 item, const OskItemEffect *fx, u32 n, u32 target, AppMagicHitFn hit); /* the player's enchanted or poisoned weapon */
u64 app_magic_effect_art(u32 mgef); /* what an effect shows where it strikes (hit art), 0 = nothing */
u64 app_magic_enchant_art(u32 ench); /* the model an enchantment puts on its weapon, 0 = none */
u32 app_magic_enchant_shader(u32 ench); /* the effect shader (EFSH) it lays over it, 0 = none */
int app_magic_hand_spell(int hand); /* 1 = the player has a spell (no staff) in that hand (0 left, 1 right) */
void app_magic_count_use(u32 spell); /* the player cast it: the statistics' favorite spell and school (TESV.exe 0x8a6070) */
f32 app_magic_spell_damage(u32 spell); /* what it takes from a thing it strikes: its strongest effect that takes health */
f32 app_magic_summon_time(u32 form); /* how many seconds whom a spell or shout conjures stays, 0 it does not say */
int app_magic_cast_sound(u32 spell); /* how loud the player casts it: 0 loud, 1 normal, 2 silent, 3 very loud, -1 unheard (Quiet Casting) */
u32 app_magic_streams(void); /* the spell that streams from the player's hand (flames, sparks), 0 none */
int app_magic_casting(void); /* the player: 0 not, 1 casts, 2 the same spell with both hands */
/* A hazard that was placed in the world (record PHZD). known: 1 = its record and spell are there (read now, at the start).
 * stands: it burns on for a moment at pos, nobody's in particular; call it again at least every second. */
int app_magic_hazard_known(u32 hazd);
void app_magic_hazard_stands(u32 hazd, const f32 pos[3]);
void app_magic_hazard_left(u32 hazd, u32 by, const f32 pos[3], const f32 normal[3], f32 lasts); /* by what struck a surface with that normal there */
f32 app_magic_hazard_life(u32 hazd); /* seconds one lasts, 0 = till it is taken away (after app_magic_hazard_known) */
int app_magic_channelled(u32 spell);
int app_magic_hurts(u32 spell, u32 mgef); /* this effect of it is felt as pain */
u32 app_magic_cast_imod(u32 spell); /* the IMAD of its costliest effect, 0 none */
int app_magic_explosion(u32 expl, OskRecExpl *out); /* the EXPL record, 0 = it is none */
void app_magic_interrupt(void);               /* the player's cast breaks off */
void app_magic_place_left(void);              /* what flew or lay about is gone, with its sounds */
void app_magic_time_passes(f32 seconds); /* waiting, sleeping, a journey */
void app_magic_set_voice_recovery(f32 seconds); /* until the next shout */

/* The player's missiles in flight (not cones, not runes): number 0 asks for the newest, else for that one. Returns its number, 0 = gone. */
u32 app_magic_missile(u32 number, f32 pos[3], f32 vel[3]);
int app_magic_missile_kills(u32 number, u32 ref); /* it will kill whom it strikes, if that is ref */
f32 app_magic_level_of(u32 ref);
#endif
