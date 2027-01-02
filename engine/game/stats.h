/* The journal's General Stats page: the original's statistics by name, counted as they happen and saved. Game thread only. */
#ifndef OSK_GAME_STATS_H
#define OSK_GAME_STATS_H

#include <osk/types.h>


#define OSK_STATS_CHUNK OSK_FOURCC('S', 'T', 'A', 'T')

void osk_stat_add(const char *name, s32 n); /* unknown names are ignored */
s32 osk_stat_get(const char *name);
void osk_stat_max(const char *name, s32 v);
void osk_stat_lower(const char *name, s32 v); /* no more than that (what an older version counted twice) */
void osk_stat_set(const char *name, s32 v);   /* what goes up and down: the bounty in a hold */
/* In the page's order. category 0 general, 1 quest, 2 combat, 3 magic, 4 crafting, 5 crime; -1 past the last listed one */
int osk_stat_at(u32 i, const char **name, s32 *value);
int osk_stat_line(u32 i, const char **name, s32 *value); /* every line, those the page does not list as well; 0 past the last one */
void osk_stats_reset(void);
const s32 *osk_stats_data(u32 *bytes); /* to save */
void osk_stats_load(const void *data, u32 bytes);

/* Typed Combat stat helpers (category 2: People/Animals/Creatures/Undead/Daedra/Automatons/Bunnies Killed,
 * Critical Strikes, Sneak Attacks, Backstabs, Weapons Disarmed, Brawls Won). */
typedef enum OskStatKillKind {
    OSK_STAT_KILL_PERSON = 0,
    OSK_STAT_KILL_ANIMAL,
    OSK_STAT_KILL_CREATURE,
    OSK_STAT_KILL_UNDEAD,
    OSK_STAT_KILL_DAEDRA,
    OSK_STAT_KILL_AUTOMATON,
    OSK_STAT_KILL_BUNNY,
} OskStatKillKind;

void osk_stat_record_kill(OskStatKillKind kind);
void osk_stat_record_hit(int critical, int sneak_attack, int backstab, int disarmed);
void osk_stat_record_brawl_won(void);
void osk_stat_record_maul(void); /* a werewolf killing move */

/* Persuasions / Intimidations / Bribes. The vanilla dialogue scripts count these themselves (Game.IncrementStat): only
 * for speech checks resolved without a script. */
typedef enum OskStatSpeech { OSK_STAT_PERSUADE = 0, OSK_STAT_INTIMIDATE, OSK_STAT_BRIBE } OskStatSpeech;
void osk_stat_record_speech(OskStatSpeech kind);
/* Game hours passed: "Days Passed" (hours_acc is the caller's remainder), and "Hours Slept" / "Hours Waiting". */
void osk_stat_record_time(f32 *hours_acc, f32 hours, int slept, int waited);
void osk_stat_record_bounty(s32 added);

/* "Favorite Weapon / Spell / School / Shout": counted by form id (schools by actor value), saved with the rest. */
typedef enum OskStatFav { OSK_STAT_FAV_WEAPON = 0, OSK_STAT_FAV_SPELL, OSK_STAT_FAV_SCHOOL, OSK_STAT_FAV_SHOUT } OskStatFav;
#define OSK_STAT_FAV_COUNT 4u
#define OSK_STAT_FAV_SLOTS 24u
void osk_stat_used(OskStatFav kind, u32 form);
u32 osk_stat_favorite(OskStatFav kind, s32 *uses); /* 0 = nothing used yet */

#endif
