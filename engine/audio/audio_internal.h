/* PRIVATE shared state of the audio module (audio.c = game side, mixer.c = mixer thread,
 * io.c = IO thread and paks). Ownership rules are noted per field. */
#ifndef OSK_AUDIO_INTERNAL_H
#define OSK_AUDIO_INTERNAL_H

#include "audio/audio.h"
#include "audio/stream_ring.h"
#include "core/heap.h"
#include "platform/file.h"
#include "platform/thread.h"
#include "platform/vmem.h"

#include <stdatomic.h>

#define OSK_AUDIO_QUEUE 512u /* commands, power of two */
#define OSK_AUDIO_DUR_CACHE 128u /* clip-duration cache entries, power of two */
#define OSK_AUDIO_SCRATCH (OSK_AUDIO_MAX_GRAIN * 4u + 8u)

/* What the audio needs of an OskPakEntry, in half the room: 33,000 entries stay in memory. */
typedef struct OskAudioEntry {
    u64 key;
    u32 block; /* offset / OSK_PAK_DATA_ALIGN */
    u32 size;
} OskAudioEntry;
static inline u64 osk_audio_entry_offset(const OskAudioEntry *e) { return (u64)e->block * OSK_PAK_DATA_ALIGN; }

typedef struct OskAudioPak {
    OskFile file;
    OskAudioEntry *toc;
    u32 count;
} OskAudioPak;

/* Resident sound. Main thread owns allocation/eviction; IO writes data while LOADING; the mixer
 * reads data while READY and drops its reference when done. */
enum { CACHE_FREE = 0, CACHE_LOADING, CACHE_READY, CACHE_FAILED };
typedef struct OskCacheEntry {
    atomic_int state;
    atomic_int refs;
    u64 key;
    u8 *data;
    u32 size;
    u32 stamp;
    OskAudioPak *pak;
    u64 offset;
} OskCacheEntry;

/* Stream slot life cycle: main FREE->REQUESTED, IO REQUESTED->ACTIVE|FAILED, mixer sets `released`,
 * IO then returns the slot to FREE. */
enum { STREAM_FREE = 0, STREAM_REQUESTED, STREAM_ACTIVE, STREAM_FAILED };
typedef struct OskStream {
    atomic_int state;
    atomic_int released;
    OskAudioPak *pak;
    u64 offset;
    u32 size;
    int loop_override;
    f32 loop_start_sec;
    f32 loop_end_sec;
    u32 loop_count;
    OskSoundHeader hdr;
    OskStreamRing ring;
    u8 *buf;
} OskStream;

enum { CMD_START, CMD_STOP, CMD_GAIN, CMD_PITCH, CMD_PAUSE, CMD_REVERB };
typedef struct OskCmd {
    u8 type, slot, category, reverb_send_pct;
    s8 loop;
    u8 pad_c[3];
    u32 gen;
    u32 loop_count;
    s16 cache, stream; /* index or -1 */
    f32 a, b, c, d;    /* START: vol, pan, pitch, fade_in. STOP: fade. GAIN: vol, pan, lpf. REVERB: wet, decay, damp, delay_ms */
    f32 e, f, g, h;    /* START: loop_start_sec, loop_end_sec. REVERB: early_wet, early_delay_ms, diffusion, transition_sec */
} OskCmd;

enum { VOICE_IDLE = 0, VOICE_WAIT, VOICE_PLAY };
typedef struct OskMixVoice { /* mixer thread only */
    u8 state, category, channels, reverb_send_pct;
    s8 loop_req;
    int loop;
    u32 gen;
    OskCacheEntry *cache;
    OskStream *stream;
    const u8 *data; /* resident block data */
    const u8 *blk;  /* current block group */
    u32 block, block_bytes, block_frames, rate;
    u32 frame, end, total_frames, loop_start, loop_remaining;
    f32 loop_start_sec, loop_end_sec;
    int decoded;
    u64 phase, step;
    f32 volume, pan, pitch, lpf;
    f32 fade, fade_target, fade_rate; /* rate per output frame */
    s32 gl, gr;                       /* current Q15 gains */
    s32 tl, tr;                       /* target Q15 gains before fade */
    s32 lpf_state[2];                 /* 1-pole occlusion low-pass state */
    f32 lpf_cur;                      /* low-pass amount reached at the end of the last grain */
    s32 fold;                         /* Q15: how far a panned stereo source is folded to mono */
    s32 last[2];                      /* last sample this voice put on the buses (declick) */
    u32 ncarry;
    s16 carry[2][2];
    u8 blk_copy[OSK_SOUND_MAX_CHANNELS * OSK_SOUND_BLOCK_BYTES];
    s16 pcm[OSK_SOUND_MAX_CHANNELS][OSK_SOUND_BLOCK_FRAMES];
} OskMixVoice;

typedef struct OskGameVoice { /* main thread only */
    u32 gen;
    u8 category, priority, positional, stopping;
    u8 reverb_send_pct;
    u8 stop_pending; /* CMD_STOP did not fit in the queue: osk_audio_update sends it again */
    u8 pad_gv[2];
    f32 stop_fade;
    u32 snct_form_id;
    f32 volume, pan, pitch;
    f32 pos[3], vel[3];
    OskAttenuation atten;
    f32 sent_volume, sent_pan, sent_lpf, sent_pitch;
} OskGameVoice;

#define OSK_AUDIO_REVERB_SAMPLES 4096u /* power-of-two ring (~85.3 ms @ 48 kHz), zero modulo divisions */
#define OSK_AUDIO_REVERB_MASK (OSK_AUDIO_REVERB_SAMPLES - 1u)
#define OSK_AUDIO_MAX_PORTALS 32u
#define OSK_AUDIO_MAX_SNCT 64u

typedef struct OskAudioPortal {
    u32 id;
    f32 pos[3];
    f32 radius;
    f32 occlusion;
    u8 active;
} OskAudioPortal;

typedef struct OskAudio {
    OskAudioConfig cfg;
    OskVmemBlock block;
    OskHeap *heap; /* main thread only */

    OskAudioPak paks[OSK_AUDIO_MAX_PAKS];
    u32 pak_count;
    u8 *bank; /* descriptor bank payload */

    OskCacheEntry cache[OSK_AUDIO_CACHE_SLOTS];
    u32 stamp;
    OskStream streams[OSK_AUDIO_MAX_STREAMS];

    OskCmd queue[OSK_AUDIO_QUEUE];
    atomic_uint qhead, qtail;

    OskGameVoice game[OSK_AUDIO_VOICES];
    atomic_uint done_gen[OSK_AUDIO_VOICES]; /* mixer: last finished generation per slot */
    atomic_uint start_gen[OSK_AUDIO_VOICES]; /* mixer: last generation that reached PLAY per slot */
    atomic_uint level[OSK_AUDIO_VOICES];     /* mixer: OSK_SCAT_VOICE peak of the last grain, 0..32767 (issue 4 lip sync) */
    struct { u64 key; f32 seconds; } dur_cache[OSK_AUDIO_DUR_CACHE]; /* main thread: clip durations */
    u32 dur_reads; /* main thread: header reads done by osk_audio_clip_duration */
    OskVoice music;
    u64 music_key;
    f32 master, category_volume[OSK_SCAT_COUNT];
    OskAudioListener listener;
    f32 listener_vel[3];
    f32 doppler_scale;
    OskAudioReverb reverb_game;
    u32 pause_game;                     /* last requested pause mask */
    u8 reverb_pending, pause_pending;   /* command did not fit in the queue: sent again by osk_audio_update */
    f32 reverb_transition_sec;
    OskAudioOcclusionFn occ_fn;
    void *occ_user;
    OskAudioPortal portals[OSK_AUDIO_MAX_PORTALS];
    u32 portal_active_count;
    /* Hierarchical SNCT tree & SOPM/SNDR metadata links (game thread) */
    const OskSscSoundCategory *snct;
    u32 snct_count;
    f32 snct_duck[OSK_AUDIO_MAX_SNCT];
    const OskSscSndrLink *sndr_links;
    u32 sndr_link_count;
    const OskSscSoundOutput *sopms;
    u32 sopm_count;
    /* Speech overlap / highlight attenuation (Skyrim.ini fNonHighlightSpeechAtten / fHighlightSpeechOverlap) */
    OskVoice highlight_voice;
    f32 speech_atten_linear;
    f32 speech_overlap_sec;
    f32 speech_overlap_rem;
    u64 last_update_us;
    u32 rng;

    OskMixVoice mix[OSK_AUDIO_VOICES];
    u32 pause_mask; /* mixer */
    /* mixer-thread multi-tap early-reflection + diffuse late-tail reverb (fixed storage, 0 alloc, 0 div) */
    OskAudioReverb reverb_mix;
    s16 rev_buf[2][OSK_AUDIO_REVERB_SAMPLES];
    s32 rev_lpf[2];
    s32 rev_wet_q15;       /* current smoothed late wet gain (Q15) */
    s32 rev_early_q15;     /* current smoothed early reflection wet gain (Q15) */
    s32 rev_wet_step_q15;  /* per-sample Q15 ramp step (Q15.8 fixed) */
    s32 rev_wet_acc;       /* Q15.8 accumulator for smooth multi-grain crossfade */
    s32 rev_early_acc;     /* Q15.8 accumulator for early reflection crossfade */
    s32 rev_early_step;
    u32 rev_pos;
    u32 rev_late_d, rev_early_d;        /* tap delays in use (frames); a new room crossfades to its own */
    s32 rev_dec_q15, rev_xfeed_q15;     /* feedback and cross-feed in use, ramped to the room's over a grain */
    u32 rev_flat;                       /* frames the ring has held nothing but one value (mixer.c) */
    u8 rev_running;                     /* 0 = skipped: the ring holds an old room's sound, clear before use */
    s32 declick[2];                     /* Q8 residual of voices cut mid-wave, decaying to 0 */
    s16 src[2][OSK_AUDIO_SCRATCH];
    s16 res[2][OSK_AUDIO_MAX_GRAIN];
    s32 acc[2][OSK_AUDIO_MAX_GRAIN];     /* reverb-eligible buses (SFX, Ambient, Voice) */
    s32 acc_dry[2][OSK_AUDIO_MAX_GRAIN]; /* dry-only buses excluded from interior reverb (Music, UI, dry split) */
    s16 *out[2];

    OskThread *mix_thread, *io_thread;
    OskSemaphore io_wake;
    atomic_int quit;

    atomic_uint underruns, dropped, rejected, stolen, load_errors, device_errors, grains;
    atomic_uint healed;    /* voices and rooms the mixer found in an impossible state and started afresh */
    atomic_uint room_lost; /* mixer: the room itself was one of them; osk_audio_update sends it again */
    atomic_uint mix_last, mix_peak, active;
    atomic_ullong mix_total;
} OskAudio;

extern OskAudio *osk_audio_state;

int osk_audio_io_thread(void *arg);
const OskAudioEntry *osk_audio_pak_find(u64 key, OskAudioPak **pak);
/* Load time, main thread: reads a whole payload into the audio heap (16-byte aligned). NULL if absent. */
void *osk_audio_load_blob(u64 key, u32 *size);
void osk_audio_free_blob(void *blob);
int osk_audio_header_valid(const OskSoundHeader *h, u32 payload_size);

#endif
