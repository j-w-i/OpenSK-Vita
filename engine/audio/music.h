/* Music types (MUSC) and tracks (MUST) as the original plays them, on top of the audio API. Main thread only.
 *
 * Wanted types sit in a list by priority (lower number first, the newest first among equals); the first one sounds.
 *  - A type that ducks (combat, stingers, rewards) starts at once and lowers the one under it, which plays on and
 *    comes back up afterwards from wherever it has got to.
 *  - Any other type takes over: a track without cue points fades out over its type's own time while the new one starts;
 *    combat tracks go on to the next cue point and end with their finale, palettes with the rest of their time in
 *    silence, and the new one waits for that.
 *  - Within a type: "cycle" goes round a shuffled list, others pick at random but not the same twice; "plays one" leaves
 *    the list after one track. Pauses are tracks too (silent ones).
 *  - A palette plays up to three layers at once, each picking at random from its own list. */
#ifndef OSK_AUDIO_MUSIC_H
#define OSK_AUDIO_MUSIC_H

#include <osk/soundscape.h>
#include "audio/audio.h"

typedef struct OskMusicTable {
    const OskSscMusicType *types;
    const OskSscTrack *tracks;
    const u32 *refs;
    const OskSscTrackLoop *loops; /* sorted by track_index */
    const OskSscMusicCues *cues;  /* sorted by track_index */
    const f32 *cue_times;
    u32 type_count, track_count, ref_count, loop_count, cue_count, cue_time_count;
} OskMusicTable;

void osk_music_init(const OskMusicTable *t, u64 seed); /* forgets everything that plays */
void osk_music_shutdown(void);                         /* stops it */
void osk_music_add(u32 type);                          /* index into types; one already wanted only moves up */
void osk_music_remove(u32 type);
int osk_music_wants(u32 type);
/* hour_bit: osk_ssc_hour_bit; dragon: the player's opponent is a dragon. */
void osk_music_update(f32 dt, u64 hour_bit, int dragon);

typedef struct OskMusicStats {
    u32 type, track;       /* the one sounding (OSK_SSC_NONE: none); track is a silence too */
    u32 tracks_started, silences;
    u32 under;             /* types playing on under it */
} OskMusicStats;
void osk_music_get_stats(OskMusicStats *out);

#endif
