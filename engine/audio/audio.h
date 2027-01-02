/* OpenSK audio runtime (public API).
 *
 * Threading: every function here is called from ONE thread (the game/main thread) except
 * osk_audio_render and osk_audio_pump_io, which belong to the mixer and IO threads (call them
 * yourself only when OskAudioConfig.threaded == 0, e.g. tests). The mixer never allocates, logs,
 * locks or touches files; it is fed through a single-producer command queue.
 *
 * All memory comes from one block (OSK_MEM_AUDIO): tables, stream buffers, resident sound cache.
 */
#ifndef OSK_AUDIO_AUDIO_H
#define OSK_AUDIO_AUDIO_H

#include <osk/audio.h>
#include <osk/soundscape.h>
#include "audio/spatial.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_AUDIO_RATE 48000u
#define OSK_AUDIO_DEFAULT_SEND 30u /* % of a world sound the room hears when nothing says otherwise (most of Skyrim's output models) */
#define OSK_AUDIO_VOICES 32u
#define OSK_AUDIO_MAX_STREAMS 8u
#define OSK_AUDIO_MAX_GRAIN 1024u
#define OSK_AUDIO_MAX_PAKS 8u
#define OSK_AUDIO_CACHE_SLOTS 256u

typedef u32 OskVoice; /* 0 = none */

typedef struct OskAudioConfig {
    u32 grain;              /* output frames per buffer, multiple of 64; 0 = 512 */
    u32 memory_bytes;       /* total audio budget; 0 = 6 MiB */
    u32 streams;            /* concurrent streams; 0 = 6 */
    u32 stream_chunk_bytes; /* 0 = 16 KiB */
    u32 stream_chunks;      /* per stream; 0 = 4 */
    u32 stream_threshold;   /* payloads larger than this are streamed; 0 = 192 KiB */
    int threaded;           /* 1 = create mixer + IO threads and open the output device */
} OskAudioConfig;

typedef struct OskPlayParams {
    f32 volume;   /* 0..1 */
    f32 pitch;    /* 1 = original; clamped so the resample step stays <= 4 */
    f32 pan;      /* -1..1, non-positional sounds only */
    f32 fade_in;  /* seconds */
    u8 category;  /* OSK_SCAT_* */
    u8 priority;  /* higher survives voice stealing */
    s8 loop;      /* -1 = as authored, 0 = once, 1 = loop */
    u8 stream;    /* 1 = force streaming */
    u8 positional;
    u8 reverb_send_enc; /* 0 = default (OSK_AUDIO_DEFAULT_SEND % world, 0 % music/UI); 1..101 = explicit (pct + 1) */
    u8 pad_p[2];
    f32 pos[3];
    OskAttenuation atten; /* used when positional */
    /* Optional MUST LNAM mid-track loop cue points (0 = disabled/full track). */
    f32 loop_start_sec;
    f32 loop_end_sec;
    u32 loop_count;       /* 0 = infinite when looping; >0 = finite repeat count then outro */
    u32 snct_form_id;     /* optional SNCT form_id for hierarchical category volume/ducking */
} OskPlayParams;

typedef struct OskAudioStats {
    u32 active_voices, active_streams;
    u32 underruns, dropped_commands, rejected_plays, stolen_voices, load_errors, device_errors;
    u32 grains;
    u32 mix_us_last, mix_us_peak; /* time spent in one osk_audio_render call */
    u64 mix_us_total;
    u32 cache_bytes, cache_sounds, memory_used, memory_bytes;
    u32 healed; /* voices and rooms found in an impossible state and started afresh; 0 unless something is wrong */
    u32 clip_header_reads; /* synchronous header reads by osk_audio_clip_duration */
} OskAudioStats;

OskResult osk_audio_init(const OskAudioConfig *cfg); /* NULL = defaults, threaded */
void osk_audio_shutdown(void);

/* Mounts sounds.osk / music.osk / voices.osk (reads the TOC, and the descriptor bank if present).
 * Call at load time, before playing from that pack. Later mounts take precedence. */
OskResult osk_audio_mount(const char *pak_path);

/* Once per frame: applies the listener to positional voices. `listener` may be NULL (unchanged). */
void osk_audio_update(const OskAudioListener *listener);

void osk_audio_default_params(OskPlayParams *p);
/* Starts a resident load without playing. */
OskResult osk_audio_prefetch(u64 key);
/* Returns 0 if the key is unknown, no voice/stream is available, or a one-shot is out of range.
 * The sound starts as soon as its data has arrived (never blocks). */
OskVoice osk_audio_play(u64 key, const OskPlayParams *p);
void osk_audio_stop(OskVoice v, f32 fade_seconds);
void osk_audio_set_volume(OskVoice v, f32 volume);
void osk_audio_set_pitch(OskVoice v, f32 pitch);
void osk_audio_set_position(OskVoice v, const f32 pos[3]);
/* Moving emitter/listener velocities for Doppler pitch shift (Skyrim units/s). */
void osk_audio_set_velocity(OskVoice v, const f32 vel[3]);
void osk_audio_set_listener_velocity(const f32 vel[3]);
void osk_audio_set_doppler_scale(f32 scale);
int osk_audio_is_playing(OskVoice v);

/* The echo of the room the player is in (REVB records; room.h makes the sound). All 0 = none. */
#define OSK_REVERB_DECAY_MAX 8.0f
typedef struct OskAudioReverb {
    f32 wet;            /* 0..1 level of the tail: 1 = as much of it, all together, as went in */
    f32 decay;          /* seconds until the tail is 60 dB down, at most OSK_REVERB_DECAY_MAX */
    f32 damping;        /* 0..1 how much of the sound above hf_ref_hz the room swallows */
    f32 delay_ms;       /* 0..140 when the tail begins */
    f32 early_wet;      /* 0..1 level of the first reflections */
    f32 early_delay_ms; /* 0..70 when they begin */
    f32 diffusion;      /* 0..1 */
    f32 density;        /* 0..1 (kept, not used) */
    f32 transition_sec; /* time the change to this room takes */
    f32 hf_ref_hz;      /* 0 = 5000 */
    f32 hf_decay;       /* 0.1..1: how long the tail lasts above hf_ref_hz, as a part of decay; 0 = 1 */
} OskAudioReverb;
void osk_audio_reverb_from_ssc(const OskSscReverb *src, OskAudioReverb *dst);
void osk_audio_set_reverb(const OskAudioReverb *rev);
void osk_audio_set_reverb_ssc(const OskSscReverb *revb, f32 transition_sec);
void osk_audio_get_reverb(OskAudioReverb *out);
void osk_audio_set_reverb_transition_time(f32 seconds);

/* Optional wall/door occlusion callback for positional voices: returns 0.0 (clear) .. 1.0 (fully occluded). */
typedef f32 (*OskAudioOcclusionFn)(void *user, const f32 listener_pos[3], const f32 emitter_pos[3]);
void osk_audio_set_occlusion_fn(OskAudioOcclusionFn fn, void *user);

/* Interior room-portal acoustic occlusion helper (combines with occ_fn automatically). */
void osk_audio_set_portal_occlusion(u32 portal_id, const f32 pos[3], f32 radius, f32 occlusion);
void osk_audio_clear_portal_occlusions(void);
f32 osk_audio_eval_portal_occlusion(const f32 listener_pos[3], const f32 emitter_pos[3]);

/* Hierarchical SNCT sound category tree & SOPM/SNDR metadata links (loaded from soundscape.osk OSX1). */
void osk_audio_set_snct_tree(const OskSscSoundCategory *cats, u32 count);
void osk_audio_set_snct_duck(u32 snct_form_id, f32 scale);
f32 osk_audio_snct_effective_volume(u32 snct_form_id);
void osk_audio_set_sndr_links(const OskSscSndrLink *links, u32 link_count,
                              const OskSscSoundOutput *sopms, u32 sopm_count);

/* Speech overlap / highlight attenuation (Skyrim.ini fNonHighlightSpeechAtten, fHighlightSpeechOverlap). */
void osk_audio_set_highlight_voice(OskVoice v);
void osk_audio_set_speech_atten(f32 non_highlight_db, f32 overlap_seconds);

/* Life cycle of a voice handle (H3). PENDING: accepted, data not arrived yet (nothing audible). PLAYING: the mixer
 * started it. DONE: it played out, was stopped or stolen, or its data failed to load (a handle whose slot was reused
 * is DONE too). NONE: handle 0. Stays DONE for that handle forever, so polling once per frame is enough. */
enum { OSK_VOICE_NONE = 0, OSK_VOICE_PENDING = 1, OSK_VOICE_PLAYING = 2, OSK_VOICE_DONE = 3 };
int osk_audio_voice_state(OskVoice v);
/* Issue 4 lip sync: peak of an OSK_SCAT_VOICE voice's signal over the last mixed grain (before volume and fades),
 * 0..1; 0 for other categories, silent (unheard) voices and finished handles. Game thread. */
f32 osk_audio_voice_level(OskVoice v);

/* The voices that go on until they are stopped and are not fading out: at most `cap` of them, returns how many there are. For the
 * checks: each must belong to something. Game thread. */
typedef struct OskAudioLoop { OskVoice voice; u32 sndr; f32 pos[3]; u8 category, positional; } OskAudioLoop;
u32 osk_audio_loops(OskAudioLoop *out, u32 cap);

/* Length in seconds of a sound in a mounted pack (num_frames / sample_rate of its OskSoundHeader; no decode, loops
 * not expanded). < 0 if the key is in no mounted pack or its header is invalid. Answered from the resident cache when
 * the sound is loaded, else by one synchronous 48-byte read of the payload header (pread; the result is cached in a
 * small table), so it is cheap enough to call once per dialogue line. Game thread. */
f32 osk_audio_clip_duration(u64 key);
/* T-QUEST3: the same without the header read: answers only from the duration table or the resident cache, else < 0.
 * For lines nobody hears (off-screen scene lines), which must not cost the game thread a file read. */
f32 osk_audio_clip_duration_cached(u64 key);
/* The clip is in a mounted pack (index lookup only, no IO). */
int osk_audio_clip_exists(u64 key);

/* Descriptor playback (Skyrim SNDR/SOUN): random variant, pitch/volume variance, attenuation,
 * looping and category come from the record. `pos` NULL = non-positional. */
const OskSoundDesc *osk_audio_find_desc(u32 sndr_or_soun_form_id);
const OskSoundDesc *osk_audio_find_desc_by_name(const char *editor_id);
OskVoice osk_audio_play_desc(const OskSoundDesc *d, const f32 pos[3], f32 volume);
/* Heard once, whatever the record says: for who has no use for the handle. A loop that nobody can stop would never end. */
OskVoice osk_audio_play_desc_once(const OskSoundDesc *d, const f32 pos[3], f32 volume);
/* Same as osk_audio_play_desc with a fade-in in seconds. */
OskVoice osk_audio_play_desc_ex(const OskSoundDesc *d, const f32 pos[3], f32 volume, f32 fade_in);

/* One music track at a time; the previous one fades out while the new one fades in (equal power).
 * Playing the current key again does nothing. `loop` repeats the track until replaced (converted
 * music carries no loop points: Skyrim sequences tracks through MUSC/MUST records). */
OskVoice osk_audio_music_play(u64 key, f32 crossfade_seconds, int loop);
/* Asymmetric music crossfade: new track fades in over fade_in_seconds, old track fades out over fade_out_seconds. */
OskVoice osk_audio_music_play_ex(u64 key, f32 fade_in_seconds, f32 fade_out_seconds, int loop);
/* Music playback with MUST LNAM mid-track loop cue points (seconds; loop_count=0 -> infinite). */
OskVoice osk_audio_music_play_looped(u64 key, f32 fade_in_seconds, f32 fade_out_seconds,
                                     f32 loop_start_sec, f32 loop_end_sec, u32 loop_count);
void osk_audio_music_stop(f32 fade_seconds);

void osk_audio_set_master_volume(f32 v);
void osk_audio_set_category_volume(u32 category, f32 v);
/* Runtime mix modifiers layered on top of user category volumes (soundscape menu fade, dialogue ducking, underwater). */
void osk_audio_set_category_duck(u32 category, f32 scale);
void osk_audio_set_underwater(f32 depth_0_to_1);
/* Bit per OSK_SCAT_*; set bits are frozen (e.g. everything but UI while a menu is open). */
void osk_audio_set_paused(u32 category_mask);

void osk_audio_get_stats(OskAudioStats *out);
/* The sounds that began last, the newest first (at most `cap`, at most 32); returns how many have begun in all. */
u32 osk_audio_started(u64 *keys, u32 cap);
/* A descriptor's i-th file, 0 = none. */
u64 osk_audio_desc_key(const OskSoundDesc *d, u32 i);

/* Mixer thread entry points. Output is interleaved 48 kHz stereo. */
void osk_audio_render(s16 *stereo, u32 frames);
/* Performs pending loads and stream refills; returns the number of reads done. */
int osk_audio_pump_io(void);

#ifdef __cplusplus
}
#endif

#endif
